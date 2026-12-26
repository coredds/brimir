// Brimir - libretro OpenGL hardware context (BRIMIR_OPENGL builds only)
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "libretro_gl.hpp"

#include <gpu/common/output_policy.hpp>
#include <gpu/common/vdp1_sync_summary.hpp>
#include <gpu/gl/gl_blit.hpp>
#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_frame_output.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_resources.hpp>
#include <gpu/gl/gl_state.hpp>
#include <gpu/gl/gl_timestamps.hpp>
#include <gpu/gl/gl_vdp_renderer.hpp>
#include <gpu/gl/gl_version.hpp>
#include <gpu/vdp2/vdp2_bindings.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <utility>
#include <vector>

namespace brimir::libretro {

namespace {

using gpu::gl::GlBlit;
using gpu::gl::GlFrameOutput;
using gpu::gl::GlFunctions;

retro_log_printf_t g_log = nullptr;

void Log(retro_log_level level, const std::string &text) {
    if (g_log) {
        g_log(level, "[Brimir] %s\n", text.c_str());
    }
}

// The frontend writes get_current_framebuffer and get_proc_address into this struct at SET_HW_RENDER and keeps
// pointers to it: static storage only.
retro_hw_render_callback g_hwRender{};

// GlFunctions::Load's getter: the frontend's get_proc_address, read from g_hwRender at each call.
void *ProcAddress(const char *name) {
    const retro_hw_get_proc_address_t get = g_hwRender.get_proc_address;
    return get != nullptr ? reinterpret_cast<void *>(get(name)) : nullptr;
}

// The light gun crosshairs drawn at most (one per port).
constexpr size_t kMaxCrosshairs = 2;

std::string GlString(const GlFunctions &gl, GLenum name) {
    const auto *text = reinterpret_cast<const char *>(gl.glGetString(name));
    return text != nullptr ? text : "";
}

gpu::OutputSettings OutputSettingsOf(const GlFrameSettings &settings) {
    return {settings.cropH, settings.cropV, settings.rotation};
}

double MillisecondsSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

std::string FrameSizeText(uint32_t w, uint32_t h) {
    return "frame " + std::to_string(w) + "x" + std::to_string(h) + " cannot be presented";
}

// What a record call answers after the renderer was dropped for a failed fence wait.
constexpr const char *kRendererDroppedText = "the OpenGL VDP renderer was dropped (a GPU fence wait failed)";

// What PresentRenderer answers when an internal resolution change (ApplyInternalScale, FallBackOutput) lost the
// renderer's back half.
constexpr const char *kBackHalfLostText =
    "the OpenGL VDP2 renderer lost its resources at an internal resolution change";

} // namespace

GlRequest RequestGlContext(retro_environment_t environment, retro_hw_context_reset_t contextReset,
                           retro_hw_context_reset_t contextDestroy, retro_log_printf_t log, std::string &reason) {
    g_log = log;
    if (!environment) {
        reason = "no environment callback";
        return GlRequest::Refused;
    }

    // Never make the frontend switch video drivers: only when the frontend cannot say which driver it runs is
    // SET_HW_RENDER tried with another one (it refuses what it cannot provide). RETRO_HW_CONTEXT_OPENGL is RetroArch's
    // gl driver, which also makes core contexts.
    unsigned preferred = RETRO_HW_CONTEXT_NONE;
    if (environment(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred) &&
        preferred != RETRO_HW_CONTEXT_OPENGL_CORE && preferred != RETRO_HW_CONTEXT_OPENGL) {
        reason = "the frontend's video driver is not OpenGL (preferred context " + std::to_string(preferred) + ")";
        return GlRequest::NotGlDriver;
    }

    g_hwRender = {};
    g_hwRender.context_type = RETRO_HW_CONTEXT_OPENGL_CORE;
    g_hwRender.context_reset = contextReset;
    g_hwRender.context_destroy = contextDestroy;
    g_hwRender.version_major = static_cast<unsigned>(gpu::gl::kRequiredGlMajor);
    g_hwRender.version_minor = static_cast<unsigned>(gpu::gl::kRequiredGlMinor);
    g_hwRender.depth = false;
    g_hwRender.stencil = false;
    g_hwRender.cache_context = false;
    g_hwRender.bottom_left_origin = true;
    if (!environment(RETRO_ENVIRONMENT_SET_HW_RENDER, &g_hwRender)) {
        reason = "the frontend refused an OpenGL 4.3 core context (SET_HW_RENDER); use the glcore video driver";
        return GlRequest::Refused;
    }
    return GlRequest::Accepted;
}

bool FrontendPrefersGl(retro_environment_t environment) {
    unsigned preferred = RETRO_HW_CONTEXT_NONE;
    return environment && environment(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred) &&
           (preferred == RETRO_HW_CONTEXT_OPENGL_CORE || preferred == RETRO_HW_CONTEXT_OPENGL);
}

// ---------------------------------------------------------------------------------------------------------------

struct GlOutput::Impl {
    GlOutputMode mode = GlOutputMode::None;
    ContextInfo info;
    // The context's functions (loaded at ContextReset); the frame output, the blit and the renderer's back half keep
    // copies of their own
    GlFunctions gl;
    std::unique_ptr<GlFrameOutput> frameOutput;
    std::unique_ptr<GlBlit> blit;
    gpu::gl::GlVDPRenderer *renderer = nullptr;
    // The renderer's composite holds a frame (recorded since its attach): it can be presented again
    bool compositeValid = false;
    std::array<brimir::Crosshair, kMaxCrosshairs> crosshairs{};
    uint32_t crosshairCount = 0;
    bool gpuWorkAllowed = false;
    // The frontend's error flags were logged (once per context)
    bool frontendErrorsLogged = false;
    // The converted frame of PresentCopy (packed XBGR)
    std::vector<uint32_t> converted;
    // Program compilation at the last ContextReset (its own programs), logged with the renderer's attach after it
    double outputCompileMs = 0.0;
    bool compileLogPending = false;
    // VDP1 on the GPU: the frame context the next record call takes (round robin), and since the attach the ops-only
    // records and the sync submits the gate refused (the statistics line's)
    uint32_t nextContext = 0;
    uint64_t opsOnlyRecords = 0;
    uint64_t refusedSyncSubmits = 0;
    // Diagnostics (brimir_vkhost checks; logged at the detach, D13): VulkanOutput's N x counts, of the record calls
    // since the attach, a shown frame's (PresentRenderer) or a hidden one's (SubmitHidden, and FinishRun's records):
    // those whose VDP2 work decoded the N x sprite surface, and the VDP1 N x passes they carried
    gpu::NxFrameCounts nxShown, nxHidden;
    // The renderer's sync recordings at this run's last neutral reset: one since then left the core's bindings
    uint64_t syncRecordsAtReset = 0;
    // The renderer was dropped after a failed fence wait (until the next ContextReset)
    bool rendererLost = false;

    // Internal resolution: requested (brimir_internal_resolution), whether a change waits for the next shown frame with
    // a VDP2 frame, VDP1 upscaling requested (applied with the internal resolution's changes), the highest scale the
    // context's storage blocks allow (D3; its line logged once per output) and the scale of the last frame drawn.
    uint32_t requestedScale = 1;
    bool vdp1Upscaling = false;
    bool vdp1CrackFill = false; // brimir_vdp1_crack_fill, as vdp1Upscaling
    bool scaleChangePending = false;
    uint32_t scaleCap = GlFrameOutput::kMaxScale;
    bool scaleCapLogged = false;
    uint32_t presentedScale = 1;
    // retro_run calls (BeginRun): the clock of the backoff and of the restore schedule.
    uint64_t runs = 0;
    // The native output size of the last renderer frame (ComputeOutputSize at 1x): the texture is made for it.
    gpu::OutputSize nativeOutput{320, 224};
    // Restoring the requested internal resolution after the output ran below it (attempts counted per request), the
    // native output size of the previous renderer frame (a change triggers an attempt), the texture retry backoff and
    // the counts (logged at context_destroy): restores that succeeded, glFinish calls of option changes
    // (ApplyInternalScale) and fallbacks (FallBackOutput), textures made by earlier contexts' frame outputs.
    gpu::ScaleRestoreSchedule restore;
    gpu::OutputSize restoreNative{};
    gpu::OutputRetryBackoff backoff;
    uint64_t restoresSucceeded = 0;
    uint64_t optionChangeWaits = 0;
    uint64_t fallBackWaits = 0;
    uint64_t texturesCreatedBefore = 0;
    // Diagnostics (SetFrameProbe, D9): the frame probe is on; its spans on this context; this context has no
    // timestamps (not asked again until the next one), said once per output
    bool frameProbe = false;
    gpu::gl::GlTimestamps frameTimestamps;
    bool frameTimestampsUnavailable = false;
    bool frameTimestampsLogged = false;

    bool HoldsAnything() const { return mode != GlOutputMode::None || renderer || frameOutput || blit; }
    bool Compute() const { return mode == GlOutputMode::Compute; }

    uint32_t NextContext() {
        const uint32_t context = nextContext;
        nextContext = (nextContext + 1) % kFrameContexts;
        return context;
    }

    // The renderer's sync submits in which the work was recorded (whatever they answered: completed, incomplete, or
    // NotIssued after a recording that failed): each may leave the core's bindings behind.
    uint64_t SyncRecords() const { return renderer ? renderer->SyncRecordCalls() : 0; }

    // The N x work of the record call just made (VulkanOutput::Impl::CountNx's, after a submit)
    void CountNx(gpu::NxFrameCounts &counts) const {
        const auto s = renderer->LastNxRecordStats();
        counts.frames += s.spritePasses != 0 ? 1 : 0;
        counts.vdp1Passes += s.vdp1Passes;
    }

    // The bindings of the core's GL work reset (no framebuffer bound): what the renderer recorded so far is covered.
    void ResetBindings() {
        gpu::gl::ResetBindingsToNeutral(gl, true);
        syncRecordsAtReset = SyncRecords();
    }

    // Detaches the renderer (with VDP1 on the GPU its sync first, which needs the gate, then the statistics lines) and
    // lets it go, its gate cleared.
    void Detach(bool discardState) {
        if (renderer == nullptr) {
            return;
        }
        const bool gpuVdp1 = renderer->GpuVdp1();
        // Only with VDP1 on the GPU does a detach record GPU work (its sync submit) or delete a program the core may
        // have left current; and only on our context does it make GL calls (else it forgets)
        const bool resetAfter = gpuVdp1 && renderer->OurContextCurrent();
        renderer->DetachContext(discardState);
        if (resetAfter) {
            gpu::gl::ResetBindingsToNeutral(gl, true);
        }
        if (gpuVdp1) {
            // Diagnostics (brimir_vkhost checks, tools/perf): the VDP1 work since the renderer was created, with this
            // output's ops-only records and refusals since the attach, and its N x work since the attach
            // (gpu/common/vdp1_sync_summary.hpp)
            const gpu::Vdp1SyncStats &stats = renderer->Vdp1Sync();
            Log(RETRO_LOG_INFO,
                gpu::FormatVdp1SyncSummary(opsOnlyRecords, refusedSyncSubmits, renderer->Vdp1SyncSubmits(), stats));
            Log(RETRO_LOG_INFO, gpu::FormatVdp1StateLoads(stats));
            Log(RETRO_LOG_INFO, gpu::FormatNxRecordCounts(nxShown, nxHidden));
        }
        nxShown = {};
        nxHidden = {};
        renderer->SetSyncSubmitGate(nullptr);
        renderer = nullptr;
        compositeValid = false;
    }

    // Forgets the renderer without a GL call, its gate cleared first.
    void ForgetRenderer() {
        if (renderer == nullptr) {
            return;
        }
        renderer->SetSyncSubmitGate(nullptr);
        renderer->AbandonContext();
        renderer = nullptr;
        compositeValid = false;
    }

    // Decision 6 of plan 3b: a fence wait of the renderer failed (a hung GPU), so its context is treated as lost: the
    // renderer is forgotten (logged once), before another wait can stall the emulation. True when it was dropped now.
    bool DropIfFenceFailed() {
        if (renderer == nullptr || !renderer->FenceWaitFailed()) {
            return false;
        }
        Log(RETRO_LOG_ERROR, "OpenGL: a GPU fence wait failed or timed out; the OpenGL VDP renderer is dropped and the "
                             "software renderer continues (the context is treated as lost)");
        // A sync submit since the last reset (a CPU read's, whose wait failed) left the core's bindings: reset now, as
        // the record calls that would have reset them return early once the renderer is gone (the output's own call
        // on the live context)
        if (SyncRecords() != syncRecordsAtReset) {
            ResetBindings();
        }
        ForgetRenderer();
        rendererLost = true;
        return true;
    }

    // An internal resolution change lost the renderer's back half: nothing of this run is recorded, the bindings are
    // reset and the caller sees the renderer detached (it attaches it again). True, with error, when it was lost.
    bool BackHalfLostAtChange(std::string &error) {
        if (!renderer->BackHalfLost()) {
            return false;
        }
        ResetBindings();
        error = kBackHalfLostText;
        return true;
    }

    // The frame probe's spans collected so far (no wait), one DEBUG line each. No GL call without a span waiting.
    void LogFrameSpans() {
        for (const double seconds : frameTimestamps.Collect(gl)) {
            char text[64];
            std::snprintf(text, sizeof(text), "OpenGL probe: frame_gpu_us %.1f", seconds * 1e6);
            Log(RETRO_LOG_DEBUG, text);
        }
    }

    // Before a frame's work: with the frame probe on, the timestamps turned on (the first time on this context) and
    // the earlier frames' spans logged; true when this frame is to be stamped. Off: false, no GL call.
    bool FrameProbeReady() {
        if (!frameProbe) {
            return false;
        }
        if (!frameTimestamps.Enabled() && !frameTimestampsUnavailable) {
            frameTimestampsUnavailable = !frameTimestamps.Enable(gl);
            if (frameTimestampsUnavailable && !frameTimestampsLogged) {
                frameTimestampsLogged = true;
                Log(RETRO_LOG_WARN, "OpenGL probe: no GPU timestamps on this context (GL_QUERY_COUNTER_BITS 0); the "
                                    "frame GPU time is not measured");
            }
        }
        LogFrameSpans();
        return frameTimestamps.Enabled();
    }

    // Forgets every object without a GL call: the renderer's back half first, then the output's own.
    void Forget() {
        ForgetRenderer();
        frameTimestamps.Forget();
        frameTimestampsUnavailable = false;
        gpu::gl::SetGlContextProbeProcAddress(nullptr);
        if (frameOutput) {
            frameOutput->Abandon();
            texturesCreatedBefore += frameOutput->TexturesCreated();
            frameOutput.reset();
        }
        if (blit) {
            blit->Abandon();
            blit.reset();
        }
        compositeValid = false;
        compileLogPending = false;
        mode = GlOutputMode::None;
    }

    // Takes the error flags left set before the core's frame work (decision 10), logged once per context.
    void TakeFrontendErrors() {
        std::string flags;
        gpu::gl::TakeGlErrors(gl, &flags);
        if (!flags.empty() && !frontendErrorsLogged) {
            frontendErrorsLogged = true;
            Log(RETRO_LOG_WARN, "OpenGL: error flags the frontend left set (" + flags +
                                    ") taken before the core's frame work; not logged again for this context");
        }
    }

    // "OpenGL programs compiled in N ms": the output's programs at the last ContextReset, with the renderer's attach
    // when given (rendererMs >= 0), of which VDP1's programs when given (vdp1Ms >= 0: VDP1 on the GPU).
    void LogCompileTime(double rendererMs, double vdp1Ms = -1.0) {
        if (!compileLogPending) {
            return;
        }
        compileLogPending = false;
        char text[200];
        if (rendererMs >= 0.0 && vdp1Ms >= 0.0) {
            std::snprintf(text, sizeof(text),
                          "OpenGL programs compiled in %.0f ms (frame output and blit %.0f ms, VDP2 renderer %.0f ms, "
                          "VDP1 renderer %.0f ms)",
                          outputCompileMs + rendererMs, outputCompileMs, std::max(rendererMs - vdp1Ms, 0.0), vdp1Ms);
        } else if (rendererMs >= 0.0) {
            std::snprintf(text, sizeof(text),
                          "OpenGL programs compiled in %.0f ms (frame output and blit %.0f ms, VDP2 renderer %.0f ms)",
                          outputCompileMs + rendererMs, outputCompileMs, rendererMs);
        } else {
            std::snprintf(text, sizeof(text), "OpenGL programs compiled in %.0f ms (frame output and blit)",
                          outputCompileMs);
        }
        Log(RETRO_LOG_INFO, text);
    }

    // Builds the frame output (with the pass when `compute`) and the blit: empty when both are usable, else what failed
    // (nothing kept then).
    std::string BuildOutput(bool compute) {
        frameOutput = std::make_unique<GlFrameOutput>(gl, compute);
        frameOutput->SetLog([](const std::string &text) { Log(RETRO_LOG_WARN, text); });
        blit = std::make_unique<GlBlit>(gl);
        std::string error = !frameOutput->Ok() ? frameOutput->Error() : blit->Error();
        if (!error.empty()) {
            frameOutput.reset(); // the context is current: deleted
            blit.reset();
        }
        return error;
    }

    // The crosshairs, then the blit of the frame output's w x h texture into the frontend's framebuffer; the neutral
    // state after.
    bool Draw(uint32_t w, uint32_t h, std::string &error) {
        if (crosshairCount != 0) {
            std::array<brimir::OverlayRect, kMaxCrosshairs * brimir::kMaxCrosshairRects> rects;
            size_t count = 0;
            for (uint32_t i = 0; i < crosshairCount; ++i) {
                std::array<brimir::OverlayRect, brimir::kMaxCrosshairRects> some;
                const size_t n = brimir::CrosshairRects(crosshairs[i], w, h, some);
                std::copy_n(some.begin(), n, rects.begin() + static_cast<ptrdiff_t>(count));
                count += n;
            }
            gpu::gl::DrawCrosshairs(gl, frameOutput->Texture(), std::span(rects.data(), count), w, h);
        }
        // Fetched every frame: it may change.
        const auto framebuffer = static_cast<GLuint>(
            g_hwRender.get_current_framebuffer != nullptr ? g_hwRender.get_current_framebuffer() : 0);
        const bool drawn = blit->Draw(frameOutput->Texture(), w, h, framebuffer);
        gpu::gl::ResetToNeutral(gl, framebuffer, Compute());
        if (!drawn) {
            error = "the presentation draw failed";
        }
        return drawn;
    }

    // The internal resolution targeted: the requested one, at most the context's cap (D3).
    uint32_t TargetScale() const { return std::min(requestedScale, scaleCap); }

    // nativeOutput at internal resolution `scale` (ComputeOutputSize's size of the frame at `scale`).
    gpu::OutputSize ScaledOutput(uint32_t scale) const {
        return {nativeOutput.width * scale, nativeOutput.height * scale};
    }

    // The frame output's texture is that of a frame of ScaledOutput(scale).
    bool TextureFits(uint32_t scale) const {
        return frameOutput && frameOutput->Texture() != 0 && frameOutput->Size() == ScaledOutput(scale);
    }

    // Makes the texture fit (TextureFits) unless the retry backoff refuses the request; false with error when it could
    // not be made (no texture then: GlFrameOutput::Fit deletes the old one first). A new failure is logged. No wait.
    bool FitTexture(uint32_t scale, std::string &error) {
        if (TextureFits(scale)) {
            return true;
        }
        const gpu::OutputSize size = ScaledOutput(scale);
        const std::string what = "creating the " + std::to_string(size.width) + "x" + std::to_string(size.height) +
                                 " output texture failed";
        if (!backoff.MayTry(size, scale, runs)) {
            error = what + " (retried later)";
            return false;
        }
        if (!frameOutput->Fit(size)) {
            error = what + ": GL_OUT_OF_MEMORY";
            if (backoff.Failed(size, scale, runs)) {
                Log(RETRO_LOG_WARN, "OpenGL frame output: " + error + " at " + std::to_string(scale) +
                                        "x; the same request is retried after a backoff");
            }
            return false;
        }
        backoff.Succeeded();
        return true;
    }

    // VulkanOutput::Impl::ApplyInternalScale's steps, with a pending VDP2 frame and nothing of this run recorded yet
    // (SetInternalScale's contract): the change of internal resolution and VDP1 upscaling requested, all or nothing,
    // logged when it cannot be made. The texture of a larger scale comes first (D4).
    void ApplyInternalScale() {
        const uint32_t target = TargetScale();
        const uint32_t before = renderer->InternalScale();
        const bool upscalingChanges = renderer->Vdp1UpscalingRequested() != vdp1Upscaling;
        const bool crackFillChanges = renderer->Vdp1CrackFillRequested() != vdp1CrackFill;
        scaleChangePending = false;
        if (before == target && !upscalingChanges && !crackFillChanges) {
            return;
        }
        if (before == 1 && target == 1 && renderer->Vdp1UpscaleScale() == 0) {
            // Only VDP1 upscaling or its crack fill changes, at 1x: no N x resources either way, so nothing to wait for
            renderer->SetVdp1Upscaling(vdp1Upscaling);
            renderer->SetVdp1CrackFill(vdp1CrackFill);
            return;
        }
        // D5: the core's work on the resources a change frees is done first (the GL defers deleting objects that
        // queued work uses; this bounds the memory both scales hold to one frame's)
        ++optionChangeWaits;
        gl.glFinish();
        // 0. VDP1 upscaling or its crack fill turned off: their N x resources go first
        if (upscalingChanges && !vdp1Upscaling) {
            renderer->SetVdp1Upscaling(false);
        }
        if (crackFillChanges && !vdp1CrackFill) {
            renderer->SetVdp1CrackFill(false);
        }
        const auto turnOn = [&] {
            if (upscalingChanges && vdp1Upscaling) {
                renderer->SetVdp1Upscaling(true);
            }
            if (crackFillChanges && vdp1CrackFill) {
                renderer->SetVdp1CrackFill(true);
            }
        };
        // 1. The texture of a larger scale, before anything changes: without it the renderer stays where it is.
        // GlFrameOutput::Fit deletes the old texture first, so a failed grow needs one more allocation to get the old
        // size back (the frame's fit, PresentRenderer): short of memory, GL can end one scale lower than Vulkan, which
        // keeps its old images.
        if (target > before) {
            std::string textureError;
            if (!FitTexture(target, textureError)) {
                Log(RETRO_LOG_WARN, "Internal resolution " + std::to_string(target) + "x: " + textureError +
                                        "; staying at " + std::to_string(before) + "x");
                turnOn();
                return;
            }
        }
        // 2. The renderer (its new resources before its old ones go; a failure keeps the previous scale, logged)
        if (before != target && !renderer->SetInternalScale(target)) {
            Log(RETRO_LOG_WARN, "Internal resolution " + std::to_string(target) +
                                    "x could not be allocated; staying at " + std::to_string(before) + "x");
        }
        // ... and VDP1 upscaling and its crack fill turned on: at the new scale only
        turnOn();
        if (renderer->BackHalfLost()) {
            return; // the caller detaches it
        }
        // 3. The texture follows the renderer (a failure is retried by the frame's fit)
        const uint32_t effective = renderer->InternalScale();
        std::string followError;
        (void)FitTexture(effective, followError);
        if (effective != before) {
            compositeValid = false; // rescaled by this run's record
        }
    }

    // VulkanOutput::Impl::FallBackOutput's steps, when the texture of `scale` (above 1) could not be made for a frame
    // to record: waits for the core's work (glFinish), then VDP1 upscaling's memory goes first (this scale tried
    // again), then the first lower scale whose texture and renderer resources can be made is used (the renderer's
    // FallBackInternalScale; the pending frame is recorded at it). False (nothing changed) when none can, and with no
    // wait while every lower scale's texture is backed off; false at once when a scale lost the back half (the caller
    // answers BackHalfLostAtChange).
    bool FallBackOutput(uint32_t scale, const std::string &reason) {
        bool anyTry = renderer->Vdp1UpscaleScale() != 0;
        for (uint32_t n = scale - 1; n >= 1 && !anyTry; --n) {
            anyTry = backoff.WouldTry(ScaledOutput(n), n, runs);
        }
        if (!anyTry) {
            return false;
        }
        ++fallBackWaits;
        gl.glFinish();
        if (renderer->SuspendVdp1Upscaling()) {
            backoff.Forget(scale); // memory was freed: this scale's texture is tried again at once
            std::string textureError;
            if (FitTexture(scale, textureError)) {
                Log(RETRO_LOG_WARN, "Internal resolution " + std::to_string(scale) + "x: " + reason + "; using " +
                                        std::to_string(scale) + "x without VDP1 upscaling");
                return true;
            }
        }
        for (uint32_t n = scale - 1; n >= 1; --n) {
            std::string textureError;
            if (!FitTexture(n, textureError) || !renderer->FallBackInternalScale(n)) {
                if (renderer->BackHalfLost()) {
                    return false; // not even the old scale's resources again: nothing lower is tried (the caller)
                }
                continue; // the renderer keeps its scale when its resources cannot be allocated
            }
            compositeValid = false; // rescaled by this run's record
            Log(RETRO_LOG_WARN, "Internal resolution " + std::to_string(scale) + "x: " + reason + "; using " +
                                    std::to_string(n) + "x");
            return true;
        }
        return false;
    }

    // The texture and restore counts (decision 6 of plan 4a: Vulkan's line's tail, one regex for both), at
    // context_destroy of a Compute output.
    void LogOutputCounts() const {
        const auto count = [](uint64_t n) { return std::to_string(n); };
        const uint64_t created = texturesCreatedBefore + (frameOutput ? frameOutput->TexturesCreated() : 0);
        Log(RETRO_LOG_INFO, "OpenGL frame output: output textures created " + count(created) + ", failed " +
                                count(backoff.Failures()) + ", retries backed off " + count(backoff.BackedOff()) +
                                "; internal resolution restores tried " + count(restore.Attempts()) + ", succeeded " +
                                count(restoresSucceeded) + "; waits for option changes " + count(optionChangeWaits) +
                                ", fallbacks " + count(fallBackWaits));
    }

    // D3: the internal resolution the context's storage blocks allow (the composite is one storage block), read at
    // each Compute context; below the largest, logged once per output.
    void ReadScaleCap() {
        scaleCap = gpu::gl::GlMaxInternalScale(gl);
        if (scaleCap >= GlFrameOutput::kMaxScale || scaleCapLogged) {
            return;
        }
        scaleCapLogged = true;
        GLint64 bytes = 0;
        gl.glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &bytes);
        Log(RETRO_LOG_INFO, "OpenGL: internal resolution at most " + std::to_string(scaleCap) +
                                "x on this context (GL_MAX_SHADER_STORAGE_BLOCK_SIZE " + std::to_string(bytes) + " < " +
                                std::to_string(gpu::vdp2::CompositeBufferSize(scaleCap + 1)) + " for " +
                                std::to_string(scaleCap + 1) + "x)");
    }
};

GlOutput::GlOutput() : m_impl(std::make_unique<Impl>()) {}

// The objects are deleted only while their context is current (their destructors check); a retro_deinit with a live
// output abandons it first.
GlOutput::~GlOutput() = default;

bool GlOutput::ContextReset(std::string &reason) {
    Impl &m = *m_impl;
    reason.clear();
    // A reset without a destroy: the old context is lost (libretro.h: its resources must not be freed), and the new
    // one may have its handle value, so nothing of it is touched: forgotten before anything is created.
    if (m.HoldsAnything()) {
        Log(RETRO_LOG_WARN, "OpenGL context reset without context_destroy: the lost context's objects are forgotten");
        m.Forget();
    }
    m.info = {};
    m.frontendErrorsLogged = false;
    m.rendererLost = false;

    if (g_hwRender.get_proc_address == nullptr) {
        m.gl = {};
        reason = "the frontend provided no get_proc_address";
        return false;
    }
    // The context probe asks the frontend's get_proc_address too (decision 22 of the stage 3 addendum), from before
    // anything is created on the context (the objects take its identity); cleared when no mode is possible
    gpu::gl::SetGlContextProbeProcAddress(ProcAddress);
    std::string missing;
    std::string missing4x;
    if (!m.gl.Load(ProcAddress, missing, missing4x)) {
        gpu::gl::SetGlContextProbeProcAddress(nullptr);
        reason = "the OpenGL context lacks " + missing;
        return false;
    }
    m.info.version = GlString(m.gl, GL_VERSION);
    m.info.renderer = GlString(m.gl, GL_RENDERER);
    m.TakeFrontendErrors();

    // Compute needs every GL 4.x function and the renderer's baseline (gl_version.hpp); the version is named first.
    std::string computeIssue = gpu::gl::UnmetGlRequirement(m.gl);
    if (computeIssue.empty() && !missing4x.empty()) {
        computeIssue = "the OpenGL context lacks " + missing4x;
    }
    const auto start = std::chrono::steady_clock::now();
    if (computeIssue.empty()) {
        if (std::string error = m.BuildOutput(true); error.empty()) {
            m.mode = GlOutputMode::Compute;
            m.ReadScaleCap();
        } else {
            computeIssue = "creating the compute frame output failed: " + error;
        }
    }
    if (!m.Compute()) {
        // The blit and an upload need GL 3.3 alone.
        int major = 0;
        int minor = 0;
        if (!gpu::gl::GlContextVersion(m.gl, major, minor) ||
            std::pair(major, minor) < std::pair(gpu::gl::kPresentGlMajor, gpu::gl::kPresentGlMinor)) {
            reason = computeIssue + "; presenting needs OpenGL " + std::to_string(gpu::gl::kPresentGlMajor) + "." +
                     std::to_string(gpu::gl::kPresentGlMinor) + " (the context's: " + m.info.version + ")";
            m.info.computeIssue = computeIssue;
            gpu::gl::SetGlContextProbeProcAddress(nullptr);
            return false;
        }
        if (std::string error = m.BuildOutput(false); !error.empty()) {
            reason = computeIssue + "; the frame output failed too: " + error;
            m.info.computeIssue = computeIssue;
            gpu::gl::SetGlContextProbeProcAddress(nullptr);
            return false;
        }
        m.mode = GlOutputMode::DrawOnly;
        reason = computeIssue;
    }
    m.info.computeIssue = computeIssue;
    m.outputCompileMs = MillisecondsSince(start);
    m.compileLogPending = true;
    if (!m.Compute()) {
        m.LogCompileTime(-1.0); // no renderer to wait for
    }
    return true;
}

void GlOutput::ContextDestroy() {
    Impl &m = *m_impl;
    if (!m.HoldsAnything()) {
        return;
    }
    // The context is current and still alive: wait for the core's work, then delete.
    if (m.gl.glFinish != nullptr) {
        m.gl.glFinish();
    }
    // With VDP1 on the GPU the detach reads the framebuffers back (a sync submit: context_destroy allows GPU work)
    m.Detach(false);
    if (m.Compute()) {
        m.LogOutputCounts();
    }
    // The frame probe's last spans (complete after the glFinish), then its queries
    m.LogFrameSpans();
    m.frameTimestamps.Delete(m.gl);
    m.frameTimestampsUnavailable = false;
    if (m.frameOutput) {
        m.texturesCreatedBefore += m.frameOutput->TexturesCreated();
    }
    m.frameOutput.reset();
    m.blit.reset();
    m.compositeValid = false;
    m.compileLogPending = false;
    m.mode = GlOutputMode::None;
    gpu::gl::SetGlContextProbeProcAddress(nullptr);
}

void GlOutput::Abandon() {
    m_impl->Forget();
}

void GlOutput::AbandonRenderer() {
    m_impl->ForgetRenderer();
}

bool GlOutput::Live() const {
    return m_impl->mode != GlOutputMode::None;
}

GlOutputMode GlOutput::Mode() const {
    return m_impl->mode;
}

const GlOutput::ContextInfo &GlOutput::Context() const {
    return m_impl->info;
}

bool GlOutput::AttachRenderer(gpu::gl::GlVDPRenderer &renderer, std::string &error) {
    Impl &m = *m_impl;
    if (!m.Compute()) {
        error = "the OpenGL compute frame output is not active";
        return false;
    }
    if (m.renderer == &renderer && RendererAttached()) {
        return true;
    }
    if (m.rendererLost) {
        // The GPU may still be hung: the software renderer continues until the context is reset
        error = std::string(kRendererDroppedText) + "; not attached again until the next context reset";
        return false;
    }
    // Another renderer, or this one with a lost back half: detached first (with VDP1 on the GPU, its sync)
    m.Detach(false);
    m.compositeValid = false;
    m.nextContext = 0;
    m.opsOnlyRecords = 0;
    m.refusedSyncSubmits = 0;
    // A renderer forgotten (a context loss, a failed fence wait) logged none of its counts
    m.nxShown = {};
    m.nxHidden = {};
    // Before the attach: an attach over an attached renderer leaves Gpu VDP1 mode with a sync submit
    Impl *impl = &m;
    renderer.SetSyncSubmitGate([impl] {
        if (impl->gpuWorkAllowed) {
            return true;
        }
        ++impl->refusedSyncSubmits;
        return false;
    });
    // The output texture first, at the internal resolution targeted or the highest one below it that can be made: the
    // renderer is then attached at most at its scale, so it never renders more than can be presented. The renderer
    // tries that scale, then its previous effective scale, then 1, each allocated directly (fallbacks logged by it).
    renderer.SetInternalScale(m.requestedScale);
    renderer.SetVdp1Upscaling(m.vdp1Upscaling);
    renderer.SetVdp1CrackFill(m.vdp1CrackFill);
    // A flag left set (the frontend's, a driver's late GL_OUT_OF_MEMORY) fails none of the fits below
    m.TakeFrontendErrors();
    const uint32_t target = m.TargetScale();
    uint32_t fitted = 1;
    std::string textureError;
    for (uint32_t n = target; n >= 1; --n) {
        std::string attemptError;
        if (m.FitTexture(n, attemptError)) {
            fitted = n;
            break;
        }
        if (textureError.empty()) {
            textureError = attemptError;
        }
    }
    if (fitted < target && !textureError.empty()) {
        Log(RETRO_LOG_WARN, "Internal resolution " + std::to_string(target) + "x: " + textureError + "; at most " +
                                std::to_string(fitted) + "x");
    }
    // The attach's creation binds textures on the active unit: one the neutral state covers, not the frontend's (which
    // may be past them)
    m.gl.glActiveTexture(GL_TEXTURE0);
    const auto start = std::chrono::steady_clock::now();
    // kFrameContexts frame contexts (one arena serves them all; with VDP1 on the GPU each has its readback buffer and
    // its fence)
    const bool attached = renderer.AttachContext(m.gl, kFrameContexts, error, fitted);
    const double attachMs = MillisecondsSince(start);
    m.LogCompileTime(attachMs, attached && renderer.GpuVdp1() ? renderer.Vdp1CompileSeconds() * 1e3 : -1.0);
    if (!attached) {
        renderer.SetSyncSubmitGate(nullptr);
        if (fitted > 1) {
            // The software renderer's frames are native: no N x texture for them (none if 1x cannot be made: the
            // first frame makes one)
            std::string nativeError;
            (void)m.FitTexture(1, nativeError);
        }
        gpu::gl::ResetBindingsToNeutral(m.gl, true);
        return false;
    }
    m.renderer = &renderer;
    m.scaleChangePending = false;
    // The renderer fell back lower: the texture follows (if it cannot be made now, the first frame tries again)
    std::string followError;
    (void)m.FitTexture(renderer.InternalScale(), followError);
    // The attach's creation (and the texture's) binds as it goes
    gpu::gl::ResetBindingsToNeutral(m.gl, true);
    m.syncRecordsAtReset = m.SyncRecords();
    return true;
}

void GlOutput::DetachRenderer(bool discardState) {
    m_impl->Detach(discardState);
}

bool GlOutput::RendererAttached() const {
    const Impl &m = *m_impl;
    return m.renderer != nullptr && m.renderer->Attached() && !m.renderer->BackHalfLost();
}

bool GlOutput::RendererLost() const {
    return m_impl->rendererLost;
}

bool GlOutput::PresentRenderer(uint32_t w, uint32_t h, const GlFrameSettings &settings, unsigned &outW,
                               unsigned &outH, std::string &error) {
    Impl &m = *m_impl;
    error.clear();
    // A fence wait that failed since the last record call (a CPU read's sync submit) must not be followed by another
    m.DropIfFenceFailed();
    if (!m.Compute() || !RendererAttached()) {
        error = "the OpenGL VDP renderer is not attached";
        return false;
    }
    if (w == 0 || h == 0 || w > GlFrameOutput::kMaxSourceWidth || h > GlFrameOutput::kMaxSourceHeight) {
        error = FrameSizeText(w, h);
        return false;
    }
    // Before anything of the frame's: a flag left set (a driver's late GL_OUT_OF_MEMORY too) fails no allocation below
    m.TakeFrontendErrors();
    // The texture is made for this frame's size from here on (ApplyInternalScale, FitTexture)
    m.nativeOutput = gpu::ComputeOutputSize(w, h, OutputSettingsOf(settings));
    // Below the internal resolution targeted (a fallback): it is tried again as a change (ApplyInternalScale, all or
    // nothing) at the next native size change or after the schedule's delay, a few times per request.
    const bool sizeChanged = m.nativeOutput != m.restoreNative;
    m.restoreNative = m.nativeOutput;
    if (m.restore.Update(m.renderer->InternalScale() < m.TargetScale(), sizeChanged, m.runs)) {
        Log(RETRO_LOG_INFO, "Internal resolution: trying " + std::to_string(m.TargetScale()) + "x again (attempt " +
                                std::to_string(m.restore.AttemptsThisRequest()) + " of " +
                                std::to_string(gpu::ScaleRestoreSchedule::kMaxAttempts) + ")");
        m.scaleChangePending = true;
    }
    // A frame a VDP1 sync submit recorded in this run is in the composite already. Taken before a change below, which
    // makes the composite invalid again when the scale changes: a record that then fails presents nothing.
    if (m.renderer->TakeFrameRecordedBySync()) {
        m.compositeValid = true;
    }
    // VDP1 ops that could not be recorded for upload space (a GPU short of memory) while VDP1 upscaling is active: its
    // memory goes first (SuspendVdp1Upscaling's contract: the core's work is done; nothing of this run is recorded).
    if (m.renderer->TakeVdp1RecordFailed() && m.renderer->Vdp1UpscaleScale() != 0) {
        ++m.fallBackWaits;
        m.gl.glFinish();
        m.renderer->SuspendVdp1Upscaling();
    }
    // A change applies with a frame to record: that record writes the new composite (a re-present without one would
    // show a composite nothing was written to yet). Nothing of this run is recorded yet.
    if (m.scaleChangePending && m.renderer->HasPendingFrame()) {
        const bool degraded = m.restore.Degraded();
        m.ApplyInternalScale();
        if (m.BackHalfLostAtChange(error)) {
            return false;
        }
        if (degraded && m.renderer->InternalScale() == m.TargetScale()) {
            ++m.restoresSucceeded;
            Log(RETRO_LOG_INFO, "Internal resolution: restored " + std::to_string(m.TargetScale()) + "x");
        }
    }
    // The texture of this frame's size at the renderer's internal resolution, before anything is recorded. When it
    // cannot be made above 1x and there is a frame to record, a lower internal resolution is used (FallBackOutput);
    // otherwise nothing is drawn (the frontend repeats its frame).
    if (const uint32_t scale = m.renderer->InternalScale(); !m.TextureFits(scale)) {
        std::string fitError;
        if (!m.FitTexture(scale, fitError) &&
            (scale <= 1 || !m.renderer->HasPendingFrame() || !m.FallBackOutput(scale, fitError))) {
            // A fallback that lost the back half answers the loss, not the texture's failure
            if (m.BackHalfLostAtChange(error)) {
                return false;
            }
            m.ResetBindings();
            error = fitError;
            return false;
        }
        if (m.BackHalfLostAtChange(error)) {
            return false;
        }
    }
    // The frame probe (D9, --probe): the GPU time of the frame's work from its record to the draw, on every return
    const gpu::gl::GlTimestampScope frameSpan(m.frameTimestamps, m.gl, m.FrameProbeReady());
    // This retro_run's VDP2 frame, if one ended (with VDP1 on the GPU the pending VDP1 work around it, with or
    // without a frame); else the composite as it is (the last frame). A failed record keeps the composite's earlier
    // frame (the next record uploads everything again); after a scale change there is none (compositeValid false).
    if (m.renderer->RecordPendingFrame(m.NextContext())) {
        m.compositeValid = true;
    }
    m.CountNx(m.nxShown);
    if (m.DropIfFenceFailed()) {
        m.ResetBindings();
        error = kRendererDroppedText;
        return false;
    }
    if (!m.compositeValid) {
        // A fresh back half, or a rescaled one: nothing to show until its first frame
        m.ResetBindings();
        return false;
    }
    // The composite is at the renderer's internal resolution (a change is applied only together with a record)
    gpu::OutputSettings output = OutputSettingsOf(settings);
    output.scale = m.renderer->InternalScale();
    if (!m.frameOutput->Run(m.renderer->CompositeBuffer(), w, h, output)) {
        m.ResetBindings();
        error = FrameSizeText(w, h);
        return false;
    }
    const gpu::OutputSize size = gpu::ComputeOutputSize(w, h, output);
    const bool drawn = m.Draw(size.width, size.height, error);
    m.syncRecordsAtReset = m.SyncRecords(); // Draw left the neutral state, drawn or not
    if (!drawn) {
        return false;
    }
    m.presentedScale = output.scale;
    outW = size.width;
    outH = size.height;
    return true;
}

bool GlOutput::Present(const uint32_t *xbgr, uint32_t w, uint32_t h, const GlFrameSettings &settings, unsigned &outW,
                       unsigned &outH, std::string &error) {
    Impl &m = *m_impl;
    error.clear();
    if (!m.Compute()) {
        error = "the OpenGL compute frame output is not active";
        return false;
    }
    if (xbgr == nullptr || w == 0 || h == 0 || w > GlFrameOutput::kMaxSourceWidth ||
        h > GlFrameOutput::kMaxSourceHeight) {
        error = FrameSizeText(w, h);
        return false;
    }
    m.TakeFrontendErrors();
    const gpu::OutputSettings output = OutputSettingsOf(settings);
    if (!m.frameOutput->RunRaw(xbgr, w, h, output)) {
        gpu::gl::ResetBindingsToNeutral(m.gl, true);
        error = FrameSizeText(w, h);
        return false;
    }
    const gpu::OutputSize size = gpu::ComputeOutputSize(w, h, output);
    if (!m.Draw(size.width, size.height, error)) {
        return false;
    }
    m.presentedScale = 1;
    outW = size.width;
    outH = size.height;
    return true;
}

bool GlOutput::PresentCopy(const void *xrgb, uint32_t w, uint32_t h, size_t pitch, std::string &error) {
    Impl &m = *m_impl;
    error.clear();
    if (m.mode == GlOutputMode::None) {
        error = "the OpenGL frame output is not active";
        return false;
    }
    // Either side up to 704 (a rotated frame), 704 x 512 pixels at most (GlFrameOutput::Upload); rows of whole 32-bit
    // words (read as uint32_t below)
    if (xrgb == nullptr || w == 0 || h == 0 || w > GlFrameOutput::kMaxSourceWidth ||
        h > GlFrameOutput::kMaxSourceWidth ||
        size_t{w} * h > size_t{GlFrameOutput::kMaxSourceWidth} * GlFrameOutput::kMaxSourceHeight ||
        pitch < size_t{w} * 4 || pitch % 4 != 0) {
        error = FrameSizeText(w, h);
        return false;
    }
    // XRGB8888 (0x00RRGGBB) rows to packed XBGR (0xAABBGGRR, opaque), the frame output's texel
    m.converted.resize(size_t{w} * h);
    const auto *rows = static_cast<const uint8_t *>(xrgb);
    for (uint32_t y = 0; y < h; ++y) {
        const auto *src = reinterpret_cast<const uint32_t *>(rows + y * pitch);
        uint32_t *dst = m.converted.data() + size_t{y} * w;
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t px = src[x];
            dst[x] = 0xFF000000u | ((px & 0xFFu) << 16) | (px & 0xFF00u) | ((px >> 16) & 0xFFu);
        }
    }
    m.TakeFrontendErrors();
    if (!m.frameOutput->Upload(m.converted.data(), w, h)) {
        gpu::gl::ResetBindingsToNeutral(m.gl, m.Compute());
        error = "uploading the " + std::to_string(w) + "x" + std::to_string(h) + " frame failed";
        return false;
    }
    if (!m.Draw(w, h, error)) {
        return false;
    }
    m.presentedScale = 1;
    return true;
}

bool GlOutput::SubmitHidden(std::string &error) {
    Impl &m = *m_impl;
    m.DropIfFenceFailed(); // as in PresentRenderer
    if (!m.Compute() || !RendererAttached()) {
        return true;
    }
    if (m.renderer->TakeFrameRecordedBySync()) {
        m.compositeValid = true;
    }
    if (!m.renderer->HasPendingFrame()) {
        return true; // VDP1 work alone: FinishRun's ops-only record
    }
    m.TakeFrontendErrors();
    const bool recorded = m.renderer->RecordPendingFrame(m.NextContext());
    m.CountNx(m.nxHidden);
    // Bindings only: nothing was drawn, and the frontend's framebuffer stays as it is
    m.ResetBindings();
    if (m.DropIfFenceFailed()) {
        error = kRendererDroppedText;
        return false;
    }
    if (!recorded) {
        error = "recording a hidden VDP2 frame failed";
        return false;
    }
    m.compositeValid = true;
    return true;
}

void GlOutput::BeginRun() {
    Impl &m = *m_impl;
    ++m.runs;
    // A Compute context whose renderer never attached: its own compile time alone
    m.LogCompileTime(-1.0);
    // The readbacks whose work has completed are merged now (no wait): what a context loss would lose is bounded
    if (m.Compute() && RendererAttached()) {
        m.renderer->PollVdp1Readbacks();
    }
    // A wait that failed between the runs (a save's) drops the renderer before this run's records wait again
    m.DropIfFenceFailed();
    m.syncRecordsAtReset = m.SyncRecords();
}

void GlOutput::SetGpuWorkAllowed(bool allowed) {
    m_impl->gpuWorkAllowed = allowed;
}

bool GlOutput::FinishRun(std::string &error) {
    Impl &m = *m_impl;
    error.clear();
    m.DropIfFenceFailed();
    if (!m.Compute() || !RendererAttached()) {
        return true;
    }
    if (m.renderer->TakeFrameRecordedBySync()) {
        m.compositeValid = true;
    }
    // Core GL work no present reset after: a sync submit since the last reset, or the record below
    bool reset = m.SyncRecords() != m.syncRecordsAtReset;
    bool ok = true;
    if (m.renderer->HasPendingVdp1Work()) {
        // Rule 5: nothing of this run waits for the next one (a save between the runs only waits for fences). A frame
        // no record took (PresentRenderer returned before its record) goes with the VDP1 work, as a hidden frame
        // (VulkanOutput's SubmitHidden at the end of the run): the ops-only record takes only the ops before it.
        m.TakeFrontendErrors();
        const bool frame = m.renderer->HasPendingFrame();
        const bool recorded = frame ? m.renderer->RecordPendingFrame(m.NextContext())
                                    : m.renderer->RecordPendingVdp1Work(m.NextContext());
        if (recorded || m.renderer->RecordedVdp1Work()) {
            if (!frame) {
                ++m.opsOnlyRecords; // issued, so submitted (a partial failure too)
            }
            m.CountNx(m.nxHidden);
        }
        if (frame && recorded) {
            m.compositeValid = true;
        }
        reset = true;
        if (!recorded) {
            error = frame ? "recording a hidden VDP2 frame failed" : "recording the pending VDP1 ops failed";
            ok = false;
        }
    }
    if (reset) {
        m.ResetBindings();
    }
    m.DropIfFenceFailed();
    return ok;
}

void GlOutput::SetInternalScale(uint32_t n) {
    Impl &m = *m_impl;
    n = std::clamp<uint32_t>(n, 1, GlFrameOutput::kMaxScale);
    if (n != m.requestedScale) {
        m.requestedScale = n;
        m.scaleChangePending = true;
        m.restore.Reset(); // a new request: its own restore attempts
    }
}

void GlOutput::SetVdp1Upscaling(bool enabled) {
    Impl &m = *m_impl;
    if (enabled != m.vdp1Upscaling) {
        m.vdp1Upscaling = enabled;
        m.scaleChangePending = true; // applied by ApplyInternalScale with the next recorded frame
    }
}

void GlOutput::SetVdp1CrackFill(bool enabled) {
    Impl &m = *m_impl;
    if (enabled != m.vdp1CrackFill) {
        m.vdp1CrackFill = enabled;
        m.scaleChangePending = true; // as SetVdp1Upscaling
    }
}

uint32_t GlOutput::InternalScale() const {
    return RendererAttached() ? m_impl->renderer->InternalScale() : 1;
}

uint32_t GlOutput::PresentedScale() const {
    return m_impl->presentedScale;
}

void GlOutput::SetCrosshairs(std::span<const brimir::Crosshair> crosshairs) {
    Impl &m = *m_impl;
    m.crosshairCount = static_cast<uint32_t>(std::min(crosshairs.size(), m.crosshairs.size()));
    std::copy_n(crosshairs.begin(), m.crosshairCount, m.crosshairs.begin());
}

void GlOutput::SetFrameProbe(bool enabled) {
    m_impl->frameProbe = enabled;
}

} // namespace brimir::libretro
