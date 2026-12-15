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
class GlOutput {
public:
    GlOutput();
    ~GlOutput();
    GlOutput(const GlOutput &) = delete;
    GlOutput &operator=(const GlOutput &) = delete;

    // context_reset: loads the functions through the frontend's get_proc_address (RequestGlContext's struct), decides
    // the mode and builds the frame output and the blit on the current context. A reset without a destroy first
    // forgets the old context's objects (above). Returns false (Live() false) with reason when no mode is possible;
    // true with reason set when the mode is DrawOnly (why not Compute). Logs the time its programs took to compile
    // and link, with the renderer's from the first attach after it ("OpenGL programs compiled in N ms"), once.
    bool ContextReset(std::string &reason);
    // context_destroy: glFinish, the renderer detached (its back half deleted; it stays installed and is attached
    // again after the next context_reset), the output's objects deleted. Safe to call when not live.
    void ContextDestroy();
    // Forgets the context's objects (and the renderer's back half) without any GL call: its context may be gone.
    void Abandon();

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

    // Compute mode: attaches the OpenGL VDP renderer to the context (GlVDPRenderer::AttachContext: 1x, VDP1 in
    // software, one frame context; its objects created with GL_TEXTURE0 active), detaching another one first. Call
    // between frames. False (renderer not attached) with error otherwise.
    bool AttachRenderer(gpu::gl::GlVDPRenderer &renderer, std::string &error);
    // Detaches the renderer (GlVDPRenderer::DetachContext; its pending frame dropped). No-op without one. Call between
    // frames with the context current. `discardState`: the emulation state is being thrown away (content unloaded).
    void DetachRenderer(bool discardState = false);
    // A renderer is attached and its back half not lost.
    bool RendererAttached() const;

    // Renderer path: records the renderer's frame of this retro_run (RecordPendingFrame), or re-presents the composite
    // (no VDP2 frame ended in this run), as the w x h native frame with the output transforms (the frame output pass),
    // then the crosshairs and the blit into get_current_framebuffer(); the neutral state after. Sets outW/outH to the
    // size to report to video_cb. False when nothing was drawn: error is empty when there was just nothing to show yet
    // (a fresh composite), else says why.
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
    // Renderer path with video disabled (run-ahead, fast-forward without video): records the renderer's frame (its
    // VRAM copy and composite stay current) and draws nothing: no framebuffer is bound or drawn into. True when there
    // was nothing to record (no renderer, no frame).
    bool SubmitHidden(std::string &error);

    // The start of a retro_run, before the emulation.
    void BeginRun();
    // Whether GPU work outside the frame's own is allowed now (inside retro_run and the context callbacks): kept for
    // stage 3 (VDP1 sync work); nothing uses it yet. False until set.
    void SetGpuWorkAllowed(bool allowed);
    // The internal resolution of the frames drawn: 1 (OpenGL renders at 1x for now).
    uint32_t PresentedScale() const;
    // Light gun crosshairs (brimir/peripheral_input.hpp) drawn on the frames from now on, in every mode: written into
    // the frame's texture before the blit (never into the emulated frame or the composite). At most two; an empty span
    // draws none.
    void SetCrosshairs(std::span<const brimir::Crosshair> crosshairs);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace brimir::libretro
