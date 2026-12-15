// Brimir - libretro OpenGL hardware context (BRIMIR_OPENGL builds only)
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "libretro_gl.hpp"

#include <gpu/common/output_policy.hpp>
#include <gpu/gl/gl_blit.hpp>
#include <gpu/gl/gl_frame_output.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_state.hpp>
#include <gpu/gl/gl_vdp_renderer.hpp>
#include <gpu/gl/gl_version.hpp>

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

// glGetError flags to take at most (a lost context may keep answering one).
constexpr int kMaxErrorFlags = 16;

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

    bool HoldsAnything() const { return mode != GlOutputMode::None || renderer || frameOutput || blit; }
    bool Compute() const { return mode == GlOutputMode::Compute; }

    // Forgets every object without a GL call: the renderer's back half first, then the output's own.
    void Forget() {
        if (renderer) {
            renderer->AbandonContext();
            renderer = nullptr;
        }
        if (frameOutput) {
            frameOutput->Abandon();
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
        for (int i = 0; i < kMaxErrorFlags; ++i) {
            const GLenum error = gl.glGetError();
            if (error == GL_NO_ERROR) {
                break;
            }
            char hex[16];
            std::snprintf(hex, sizeof(hex), "0x%04X", static_cast<unsigned>(error));
            flags += (flags.empty() ? "" : " ") + std::string(hex);
        }
        if (!flags.empty() && !frontendErrorsLogged) {
            frontendErrorsLogged = true;
            Log(RETRO_LOG_WARN, "OpenGL: error flags the frontend left set (" + flags +
                                    ") taken before the core's frame work; not logged again for this context");
        }
    }

    // "OpenGL programs compiled in N ms": the output's programs at the last ContextReset, with the renderer's attach
    // when given (rendererMs >= 0).
    void LogCompileTime(double rendererMs) {
        if (!compileLogPending) {
            return;
        }
        compileLogPending = false;
        char text[160];
        if (rendererMs >= 0.0) {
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

    if (g_hwRender.get_proc_address == nullptr) {
        m.gl = {};
        reason = "the frontend provided no get_proc_address";
        return false;
    }
    std::string missing;
    std::string missing4x;
    if (!m.gl.Load(ProcAddress, missing, missing4x)) {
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
            return false;
        }
        if (std::string error = m.BuildOutput(false); !error.empty()) {
            reason = computeIssue + "; the frame output failed too: " + error;
            m.info.computeIssue = computeIssue;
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
    if (m.renderer) {
        m.renderer->DetachContext(false);
        m.renderer = nullptr;
    }
    m.frameOutput.reset();
    m.blit.reset();
    m.compositeValid = false;
    m.compileLogPending = false;
    m.mode = GlOutputMode::None;
}

void GlOutput::Abandon() {
    m_impl->Forget();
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
    if (m.renderer != nullptr && m.renderer != &renderer) {
        m.renderer->DetachContext(false);
    }
    m.renderer = nullptr;
    m.compositeValid = false;
    // The attach's creation binds textures on the active unit: one the neutral state covers, not the frontend's (which
    // may be past them)
    m.gl.glActiveTexture(GL_TEXTURE0);
    const auto start = std::chrono::steady_clock::now();
    // One frame context: GL executes the frames' work in order (one arena serves them all)
    const bool attached = renderer.AttachContext(m.gl, 1, error);
    m.LogCompileTime(MillisecondsSince(start));
    // The attach's creation binds as it goes
    gpu::gl::ResetBindingsToNeutral(m.gl, true);
    if (!attached) {
        return false;
    }
    m.renderer = &renderer;
    return true;
}

void GlOutput::DetachRenderer(bool discardState) {
    Impl &m = *m_impl;
    if (m.renderer == nullptr) {
        return;
    }
    m.renderer->DetachContext(discardState);
    m.renderer = nullptr;
    m.compositeValid = false;
}

bool GlOutput::RendererAttached() const {
    const Impl &m = *m_impl;
    return m.renderer != nullptr && m.renderer->Attached() && !m.renderer->BackHalfLost();
}

bool GlOutput::PresentRenderer(uint32_t w, uint32_t h, const GlFrameSettings &settings, unsigned &outW,
                               unsigned &outH, std::string &error) {
    Impl &m = *m_impl;
    error.clear();
    if (!m.Compute() || !RendererAttached()) {
        error = "the OpenGL VDP renderer is not attached";
        return false;
    }
    if (w == 0 || h == 0 || w > GlFrameOutput::kMaxSourceWidth || h > GlFrameOutput::kMaxSourceHeight) {
        error = FrameSizeText(w, h);
        return false;
    }
    m.TakeFrontendErrors();
    // This retro_run's VDP2 frame, if one ended; else the composite as it is (the last frame). A failed record keeps
    // the composite's earlier frame (the next record uploads everything again).
    if (m.renderer->RecordPendingFrame(0)) {
        m.compositeValid = true;
    }
    if (!m.compositeValid) {
        // A fresh back half: nothing to show until its first frame
        gpu::gl::ResetBindingsToNeutral(m.gl, true);
        return false;
    }
    const gpu::OutputSettings output = OutputSettingsOf(settings);
    if (!m.frameOutput->Run(m.renderer->CompositeBuffer(), w, h, output)) {
        gpu::gl::ResetBindingsToNeutral(m.gl, true);
        error = FrameSizeText(w, h);
        return false;
    }
    const gpu::OutputSize size = gpu::ComputeOutputSize(w, h, output);
    if (!m.Draw(size.width, size.height, error)) {
        return false;
    }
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
    return m.Draw(w, h, error);
}

bool GlOutput::SubmitHidden(std::string &error) {
    Impl &m = *m_impl;
    if (!m.Compute() || !RendererAttached() || !m.renderer->HasPendingFrame()) {
        return true;
    }
    m.TakeFrontendErrors();
    const bool recorded = m.renderer->RecordPendingFrame(0);
    // Bindings only: nothing was drawn, and the frontend's framebuffer stays as it is
    gpu::gl::ResetBindingsToNeutral(m.gl, true);
    if (!recorded) {
        error = "recording a hidden VDP2 frame failed";
        return false;
    }
    m.compositeValid = true;
    return true;
}

void GlOutput::BeginRun() {
    // A Compute context whose renderer never attached: its own compile time alone
    m_impl->LogCompileTime(-1.0);
}

void GlOutput::SetGpuWorkAllowed(bool allowed) {
    m_impl->gpuWorkAllowed = allowed;
}

uint32_t GlOutput::PresentedScale() const {
    return 1;
}

void GlOutput::SetCrosshairs(std::span<const brimir::Crosshair> crosshairs) {
    Impl &m = *m_impl;
    m.crosshairCount = static_cast<uint32_t>(std::min(crosshairs.size(), m.crosshairs.size()));
    std::copy_n(crosshairs.begin(), m.crosshairCount, m.crosshairs.begin());
}

} // namespace brimir::libretro
