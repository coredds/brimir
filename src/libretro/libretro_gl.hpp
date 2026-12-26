// Brimir - libretro OpenGL hardware context (BRIMIR_OPENGL builds only)
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// The frontend side of the OpenGL renderer, as libretro_vulkan.hpp is for Vulkan (what stage 2 needs of it: plan
// docs/superpowers/plans/2026-12-14-opengl-stage2c-core-on-gl.md, decisions 3-8 and 10): asks the frontend for an
// OpenGL 4.3 core context at content load (SET_HW_RENDER), builds the frame output on the context the frontend hands
// over in context_reset, and draws each frame into the frontend's framebuffer (get_current_framebuffer).

#pragma once

#include "libretro.h"

#include <brimir/peripheral_input.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace brimir::gpu::gl {
class GlVDPRenderer;
} // namespace brimir::gpu::gl

namespace brimir::libretro {

struct GlFrameSettings {
    uint32_t cropH = 0;
    uint32_t cropV = 0;
    uint32_t rotation = 0;
};

enum class GlRequest {
    Accepted,    // SET_HW_RENDER accepted: the frontend calls context_reset after retro_load_game
    NotGlDriver, // GET_PREFERRED_HW_RENDER reports a driver other than OpenGL: SET_HW_RENDER is not even tried
    Refused,     // SET_HW_RENDER refused
};

// Unless GET_PREFERRED_HW_RENDER reports a driver other than OpenGL (RETRO_HW_CONTEXT_OPENGL_CORE or _OPENGL: the
// frontend is never made to switch drivers), calls SET_HW_RENDER with RETRO_HW_CONTEXT_OPENGL_CORE 4.3, no depth or
// stencil, cache_context false and bottom_left_origin true (the core draws GL's way up: gl_blit.hpp). The struct is
// static: the frontend writes get_current_framebuffer and get_proc_address into it, and GlOutput reads them from there
// for as long as the context lives. Call from retro_load_game only. Anything but Accepted sets reason; the core then
// stays on software. log (GlOutput's log too) may be null.
GlRequest RequestGlContext(retro_environment_t environment, retro_hw_context_reset_t contextReset,
                           retro_hw_context_reset_t contextDestroy, retro_log_printf_t log, std::string &reason);

// True when GET_PREFERRED_HW_RENDER answers RETRO_HW_CONTEXT_OPENGL_CORE or _OPENGL (the frontend runs an OpenGL video
// driver); false when it is unanswered, answers another context, or environment is null. No other environment call.
bool FrontendPrefersGl(retro_environment_t environment);

enum class GlOutputMode {
    None,     // no context, or none the core can draw with: nothing presented (the frontend repeats its frame)
    Compute,  // GL 4.3 core meeting gl_version.hpp's requirements: the renderer can attach; frames through the frame
              // output pass (cs_frame_output) and the blit
    DrawOnly, // GL 3.3 or later without compute (older, a limit short, a 4.x function missing): the bridge's converted
              // frame uploaded and drawn by the blit
};

// The frame output on the frontend's GL context: a GlFrameOutput (an r32ui texture of the frame) and a GlBlit drawing
// it into get_current_framebuffer(), fetched every frame. Every call must come from the libretro thread (retro_run,
// context_reset or context_destroy) with the frontend's context current.
//
// Modes (ContextReset): the functions are loaded through the frontend's get_proc_address in two tiers
// (GlFunctions::Load). Compute when every GL 4.x function loaded and UnmetGlRequirement is empty and the frame output
// pass and the blit build; else DrawOnly when the context is GL 3.3 or later (either profile: the blit's GLSL 330 core
// is valid in both) and the blit builds; else None. Context() keeps what the reset saw for the device report.
//
// The GL state contract (decision 5): the frontend shares the context, with no state isolation. The core owns every GL
// state change it makes, sets what each draw and pass needs whatever the frontend left (the blit and the VDP2 passes
// do: gl_blit.hpp, vdp2_gl_backend.hpp), and after its frame work leaves the neutral state of
// gpu::gl::ResetToNeutral (gl_state.hpp): no program; GL_TEXTURE0 active with units 0-7 holding no 2D or 2D array
// texture and no sampler object; in Compute mode image units 0-7 and storage buffer bindings 0-7 (indexed and generic)
// and the dispatch indirect binding empty; no buffer on the array, copy read and write, pixel pack and unpack and
// uniform bindings; vertex array 0; the framebuffer it drew into bound (GL_FRAMEBUFFER: read and draw; libretro's
// contract); scissor, blend, depth, cull, stencil, dither, sRGB writes and rasterizer discard disabled (GL_DITHER is
// on in a new context; off is what the blit draws with, and dithering has no effect on 8-bit colour); colour writes on
// for every channel; the viewport the blit set (the frame's w x h at the origin). The pixel unpack state (alignment 4,
// row length, skip rows and skip pixels 0, no byte swap: GL's initial values) after a frame that uploaded (a new frame
// texture, a software frame in DrawOnly mode, crosshairs), else as the frontend left it; the pixel pack state is not
// touched. A frame that stops before the blit (a hidden frame, nothing to show yet, a failed pass or upload) leaves the
// same bindings and binds no framebuffer (gpu::gl::ResetBindingsToNeutral); a failed blit binds the framebuffer all
// the same (the neutral state, with the viewport as it was). Neither set nor reset: polygon mode, logic op, clip
// distances and the sample mask, which would change the blit's picture: a frontend is expected not to leave them set
// (fill, off, off, all samples) when it calls retro_run (RetroArch's glcore driver leaves none set). Nor what the draw
// does not depend on with the tests above off (blend equation and colour, depth and stencil functions, primitive
// restart, provoking vertex): left as the frontend set it.
//
// Context loss (decision 6): a context_reset with no context_destroy before it means the old context is gone and the
// new one may reuse its handle value, so GL objects are only forgotten: the attached renderer's AbandonContext()
// first, then the output's own objects, before anything is created on the new context. The renderer is detached then:
// attach it again. Error flags (decision 10): the GL error flags left set before the core's frame work (by the
// frontend or anything else on the context) are taken then (and logged once per context), so the core's own
// out-of-memory checks see only theirs.
//
// VDP1 on the GPU (the renderer in Gpu VDP1 mode; plan 3b, decisions 2-4 and 6-8), the duties GpuVdpRendererCore puts
// on the owner (gpu/common/gpu_vdp_renderer_core.hpp):
// - kFrameContexts frame contexts. One round-robin counter gives every record call (a shown frame, a hidden frame,
//   the ops-only record) the next one, so a run's ops-only record never waits for the same run's frame record; the
//   renderer's sync context is the one after them.
// - BeginRun polls the VDP1 readbacks; FinishRun, at the end of every retro_run, records the VDP1 work no frame record
//   took (the ops-only record; with a frame no record took, that frame with it, as a hidden one): between runs every
//   slice is then Valid or Pending, and a save only waits.
// - A frame a VDP1 sync submit recorded (a CPU read inside the run) is in the composite: presented as recorded.
// - The sync gate: the renderer's sync submits are allowed while SetGpuWorkAllowed(true) (inside retro_run and the
//   context callbacks), else refused and counted. The gate is installed at each attach and cleared whenever the
//   renderer is let go, after its detach (whose sync needs it).
// - A fence wait that fails (GlVDPRenderer::FenceWaitFailed: a hung GPU) drops the renderer as for a lost context
//   (AbandonContext, logged once; the neutral bindings first when a sync submit since the last reset left the
//   core's), checked in BeginRun, FinishRun and around every record call: RendererLost() (and
//   AttachRenderer refused) until the next ContextReset, and the caller continues with the software renderer.
// - At every detach of a renderer that had VDP1 on the GPU the three VDP1 statistics lines (gpu/common/
//   vdp1_sync_summary.hpp) with this output's ops-only records and refusals since the attach, and its N x work since
//   the attach (D13: shown frames' record calls, and hidden ones' with FinishRun's records); none at an abandon.
//
// Internal resolution (plan 4a, decisions D3-D5; VulkanOutput's live changes with the frame output texture for the
// output images): the renderer renders at N and the frame output presents N x frames. The texture of the new scale is
// made before the renderer changes scale (D4; without it the renderer stays where it is); a change that frees
// resources waits for the core's work with one glFinish (D5); a texture the frame size cannot get above 1x falls back
// to a lower scale, with the request tried again on gpu::ScaleRestoreSchedule; failed texture requests are backed off
// (gpu::OutputRetryBackoff, clocked by BeginRun). A scale change is applied only with a VDP2 frame to record in the
// same call, so a composite nothing was written to is never presented.
class GlOutput {
public:
    // The renderer's frame contexts (its sync context is one more).
    static constexpr uint32_t kFrameContexts = 3;

    GlOutput();
    ~GlOutput();
    GlOutput(const GlOutput &) = delete;
    GlOutput &operator=(const GlOutput &) = delete;

    // context_reset: loads the functions through the frontend's get_proc_address (RequestGlContext's struct), hands it
    // to the context probe (SetGlContextProbeProcAddress, gpu/gl/gl_context_probe.hpp), decides the mode and builds
    // the frame output and the blit on the current context. A reset without a destroy first forgets the old context's
    // objects (above). Returns false (Live() false) with reason when no mode is possible; true with reason set when
    // the mode is DrawOnly (why not Compute). Logs the time its programs took to compile and link, with the renderer's
    // from the first attach after it ("OpenGL programs compiled in N ms"), once. Clears RendererLost(). In Compute mode
    // reads the internal resolution the context's storage blocks allow (D3: GlMaxInternalScale); below 4 it is logged
    // once per GlOutput ("OpenGL: internal resolution at most Nx on this context (...)").
    bool ContextReset(std::string &reason);
    // context_destroy: glFinish, the renderer detached (with VDP1 on the GPU its framebuffers read back first, which
    // needs SetGpuWorkAllowed(true); its back half deleted; it stays installed and is attached again after the next
    // context_reset), in Compute mode the counts line ("OpenGL frame output: output textures created N, ..."), the
    // output's objects deleted, the context probe's get_proc_address cleared. Safe to call when not live.
    void ContextDestroy();
    // Forgets the context's objects (and the renderer's back half) without any GL call: its context may be gone.
    void Abandon();
    // Forgets the renderer without any GL call (GlVDPRenderer::AbandonContext; the gate cleared first), keeping the
    // output's own objects: e.g. at an unload whose context_destroy did not come, when the context may be gone.
    void AbandonRenderer();

    bool Live() const;
    GlOutputMode Mode() const;

    // What the last ContextReset saw (kept until the next one; no GL call): GL_VERSION and GL_RENDERER (empty when the
    // functions could not be loaded), and why the mode is not Compute (empty in Compute mode).
    struct ContextInfo {
        std::string version;
        std::string renderer;
        std::string computeIssue;
    };
    const ContextInfo &Context() const;

    // Compute mode: attaches the OpenGL VDP renderer to the context (GlVDPRenderer::AttachContext: VDP1 in the mode the
    // caller set on it, kFrameContexts frame contexts; its objects created with GL_TEXTURE0 active), its sync gate
    // installed first; detaches the renderer attached before (another one, or this one with a lost back half) first.
    // The internal resolution requested (and VDP1 upscaling) is set on the renderer, whose scale is at most that of the
    // output texture made first, after the error flags left set are taken (the requested one capped, else the highest
    // below it that can be made, the first failure logged); the texture follows a renderer that fell back lower, and a
    // failed attach leaves a 1x texture. A pending change is taken (no wait). Call between frames. False (renderer not
    // attached) with error otherwise, and while RendererLost(). The compile line it completes names the VDP1 renderer's
    // share when VDP1 is on the GPU ("..., VDP2 renderer V ms, VDP1 renderer W ms)").
    bool AttachRenderer(gpu::gl::GlVDPRenderer &renderer, std::string &error);
    // Detaches the renderer (GlVDPRenderer::DetachContext; its pending frame dropped; with VDP1 on the GPU its
    // framebuffers read back first unless `discardState`, the statistics lines logged, and, when its context is
    // current, the neutral bindings left: gpu::gl::ResetBindingsToNeutral). No-op without one. Call
    // between frames with the context current. `discardState`: the emulation state is being thrown away (content
    // unloaded).
    void DetachRenderer(bool discardState = false);
    // A renderer is attached and its back half not lost.
    bool RendererAttached() const;
    // The renderer was dropped because a GPU fence wait failed (decision 6 of plan 3b; logged once): the caller uses
    // the software renderer. Until the next ContextReset.
    bool RendererLost() const;

    // Renderer path: records the renderer's frame of this retro_run (RecordPendingFrame, on the next frame context),
    // or re-presents the composite (no VDP2 frame ended in this run, or a VDP1 sync submit recorded it already), as
    // the w x h native frame with the output transforms (the frame output pass), then the crosshairs and the blit
    // into get_current_framebuffer(); the neutral state after. Sets outW/outH to the size to report to video_cb (N x
    // the native output at the renderer's internal resolution N). Before the record: a pending internal resolution
    // change (or a restore attempt) is applied when there is a VDP2 frame to record; the texture is fitted to the frame
    // size at N, else a lower N is used (above 1x, with a frame to record). False when nothing was drawn: error is
    // empty when there was just nothing to show yet (a fresh composite), else says why ("the OpenGL VDP2 renderer lost
    // its resources at an internal resolution change": RendererAttached() is false, attach it again).
    bool PresentRenderer(uint32_t w, uint32_t h, const GlFrameSettings &settings, unsigned &outW, unsigned &outH,
                         std::string &error);
    // Compute mode, the software renderer's frames: the raw native frame (CoreWrapper::RawFrame: XBGR8888, tightly
    // packed) through the same frame output pass and blit. As PresentRenderer otherwise.
    bool Present(const uint32_t *xbgr, uint32_t w, uint32_t h, const GlFrameSettings &settings, unsigned &outW,
                 unsigned &outH, std::string &error);
    // DrawOnly mode (Compute too), the software renderer's frames as the bridge converted them (CoreWrapper::
    // GetFramebuffer: XRGB8888 rows `pitch` bytes apart, a multiple of 4, crop and rotation applied, w x h): converted
    // to packed XBGR on the CPU, uploaded and drawn by the blit (no compute; research §3.4's PresentCopy). False with
    // error when nothing was drawn.
    bool PresentCopy(const void *xrgb, uint32_t w, uint32_t h, size_t pitch, std::string &error);
    // Renderer path with video disabled (run-ahead, fast-forward without video): records the renderer's frame on the
    // next frame context (its VRAM copy and composite stay current) and draws nothing: no framebuffer is bound or
    // drawn into. True when there was nothing to record (no renderer, no frame; the VDP1 work alone is FinishRun's).
    bool SubmitHidden(std::string &error);

    // The start of a retro_run, before the emulation: counts it (the clock of the texture backoff and of the restore
    // schedule); with VDP1 on the GPU, polls the readbacks (GlVDPRenderer::PollVdp1Readbacks, no wait).
    void BeginRun();
    // The end of a retro_run, on every exit of its video output while the output is live (after PresentRenderer,
    // SubmitHidden, or neither): a frame a sync submit recorded is taken (the composite holds it); VDP1 work still
    // pending goes in the ops-only record on the next frame context, or, with a VDP2 frame no record took (the present
    // returned before its record), in that frame's record (RecordPendingFrame, as a hidden frame: VulkanOutput's end
    // of the run); the neutral bindings (gpu::gl::ResetBindingsToNeutral) follow when this run made core GL work no
    // present reset after (that record, or a sync submit). No GL call when there was nothing to do. False with error
    // when that record failed (what it did not take stays pending).
    bool FinishRun(std::string &error);
    // Whether GPU work outside the frame's own (VDP1 sync submits) is allowed now: inside retro_run and the context
    // callbacks (GpuWorkScope). The renderer's sync gate answers it; a refusal is counted. False until set.
    void SetGpuWorkAllowed(bool allowed);
    // Requests internal resolution n (brimir_internal_resolution; clamped to 1-GlFrameOutput::kMaxScale, at most the
    // context's storage block cap, ContextReset). A change waits for the next PresentRenderer with a VDP2 frame to
    // record (hidden frames never apply one) and the restore attempts start over; an attach takes it at once.
    void SetInternalScale(uint32_t n);
    // VDP1 upscaling (brimir_vdp1_upscaling), applied as an internal resolution change (with VDP1 on the GPU, the N x
    // sprite surface at the internal resolution above 1x; GlVDPRenderer).
    void SetVdp1Upscaling(bool enabled);
    // VDP1 crack fill (brimir_vdp1_crack_fill; GpuVdpRendererCore::SetVdp1CrackFill): kept and applied as VDP1
    // upscaling is; it has resources only while upscaling is active.
    void SetVdp1CrackFill(bool enabled);
    // The attached renderer's internal resolution, else 1.
    uint32_t InternalScale() const;
    // The internal resolution of the last frame drawn: PresentRenderer's renderer scale; 1 after Present and
    // PresentCopy.
    uint32_t PresentedScale() const;
    // Light gun crosshairs (brimir/peripheral_input.hpp) drawn on the frames from now on, in every mode: written into
    // the frame's texture before the blit (never into the emulated frame or the composite). At most two; an empty span
    // draws none.
    void SetCrosshairs(std::span<const brimir::Crosshair> crosshairs);
    // Diagnostics (D9: brimir_vkhost --probe, BRIMIR_VDP2_PROBE; off by default): while on, PresentRenderer stamps a
    // span of GPU timestamps (gpu::gl::GlTimestamps) from before its record to after the draw, on every return, and
    // each span collected (no wait: by a later PresentRenderer, or by ContextDestroy after its glFinish) is logged at
    // DEBUG as "OpenGL probe: frame_gpu_us N" (microseconds). A context without timestamps logs that once ("OpenGL
    // probe: no GPU timestamps on this context; ..."). ContextDestroy deletes the queries, a context loss forgets them.
    // Off, no GL call is made for it.
    void SetFrameProbe(bool enabled);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace brimir::libretro
