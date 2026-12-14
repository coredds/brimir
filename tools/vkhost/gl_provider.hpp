// Brimir - brimir_vkhost: headless libretro host
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// The OpenGL side of the host (--opengl), standing in for RetroArch's glcore driver: a GL 4.3 core context of its own
// with the debug flag (none with --no-validation) (brimir-gl-headless: a hidden window with WGL, surfaceless EGL on Linux), current on the host's
// thread; an RGBA8 framebuffer object of the core's maximum geometry as the frontend's framebuffer
// (get_current_framebuffer; bound before every retro_run, as RetroArch's GL drivers leave it); and readback of each
// hardware frame with glReadPixels, rows in the order bottom_left_origin gives. It also checks the core's side of the
// contract through the functions get_proc_address hands out, each one wrapped (as the Vulkan host wraps vk*
// functions): GL calls only inside retro_run and the context callbacks, on the host's thread; no draw and no bind of
// the frontend's framebuffer in a frame with video disabled; and no error from the context's debug output (synchronous;
// GL_DEBUG_TYPE_ERROR and GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR). The host's own GL calls use the context's functions
// directly and are not counted.

#pragma once

#include "provider_common.hpp"

#include <libretro.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace brimir::gpu::gl {
class HeadlessGlContext;
}

namespace vkhost {

struct HostFrame;

// The core's GL calls through the wrapped functions, over every context of the run.
struct GlCallStats {
    uint64_t runCalls = 0;               // inside retro_run
    uint64_t contextCalls = 0;           // inside context_reset / context_destroy
    uint64_t outsideCalls = 0;           // anywhere else, from another thread or with no context: must stay 0
    uint64_t hiddenDraws = 0;            // glDrawArrays, glBlitFramebuffer, glClearBufferuiv with video disabled: 0
    uint64_t hiddenFramebufferBinds = 0; // glBindFramebuffer of the frontend's framebuffer with video disabled: 0
    uint64_t unwrappedFunctions = 0;     // get_proc_address names the host does not wrap (unchecked calls): 0
    // GL 4.x (tier 43) functions called while --fake-gl-version says the context is older than 4.3: 0
    uint64_t fakedOutCalls = 0;
    // Frames with video disabled in which the core made no GL call: 0 with the renderer on the compute output (it
    // records every frame's VDP2 work); every hidden frame of the draw-only output (the software renderer's frames)
    uint64_t hiddenFramesWithoutWork = 0;
};

class GlProvider {
public:
    // Creates the host's context (current on the calling thread, the one that drives the core), as a frontend's video
    // driver exists before the core is loaded. Throws GlUnavailable. fakeMajor.fakeMinor (--fake-gl-version; 0.0: off)
    // is the version the core's glGetString(GL_VERSION) and glGetIntegerv(GL_MAJOR_VERSION / GL_MINOR_VERSION) answer;
    // below 4.3 the GL 4.x functions are still handed out and work, but every call to one is a problem. debug false
    // (--no-validation): contexts without the debug flag and no debug output, as a frontend's (timing runs).
    explicit GlProvider(unsigned fakeMajor = 0, unsigned fakeMinor = 0, bool verbose = false, bool debug = true);
    ~GlProvider();
    GlProvider(const GlProvider&) = delete;
    GlProvider& operator=(const GlProvider&) = delete;

    // The context the core gets (after DestroyContext or LoseContext a new one) with the frontend's framebuffer of
    // width x height, bound. False (with Problems()) on failure.
    bool CreateContext(unsigned width, unsigned height);
    // Deletes the framebuffer and destroys the context, as a video driver reinit or the unload does. The core must have
    // run context_destroy before.
    void DestroyContext();
    // Context loss: the context destroyed with nothing deleted and without telling the core (no context_destroy); the
    // next CreateContext's context may get its handle value.
    void LoseContext();
    bool ContextLive() const { return m_live; }

    // SET_HW_RENDER's callbacks for the core (one provider per process).
    static uintptr_t RETRO_CALLCONV CurrentFramebuffer();
    static retro_proc_address_t RETRO_CALLCONV ProcAddress(const char* name);

    // GET_AUDIO_VIDEO_ENABLE's video bit for the frame about to run: while false, the core's draws and binds of the
    // frontend's framebuffer are problems.
    void SetVideoEnabled(bool enabled) { m_videoEnabled = enabled; }
    // The call into the core the next GL calls belong to; returns the previous phase (restore it after).
    CorePhase SetPhase(CorePhase phase) {
        const CorePhase previous = m_phase;
        m_phase = phase;
        return previous;
    }
    // Around each retro_run: binds the frontend's framebuffer, then the core's calls count as retro_run's until EndRun.
    void BeginRun();
    void EndRun();

    // A hardware frame (video_cb with RETRO_HW_FRAME_BUFFER_VALID, w x h) must fit the framebuffer.
    void CheckFrameExtent(unsigned w, unsigned h);
    // Reads the framebuffer's w x h frame back as XRGB8888, top row first: the framebuffer's bottom row is the frame's
    // top one when bottomLeftOrigin. False (with a problem) when it cannot.
    bool ReadFrame(unsigned w, unsigned h, bool bottomLeftOrigin, HostFrame& out);

    void AddProblem(const std::string& text);
    const std::vector<std::string>& Problems() const { return m_problems; }
    const GlCallStats& Calls() const { return m_calls; }
    // The context was made with the debug flag and the host's message callback is installed.
    bool DebugOutput() const { return m_debugOutput; }
    uint64_t DebugErrors() const { return m_debugErrors; }

    // Hooks behind the wrapped functions and the debug callback.
    enum class CallKind { Other, Draw, FrontendBind };
    // Counts a call of the core (`name`; computeTier: a GL 4.x function); false when it must not reach GL (no context,
    // or another thread).
    bool OnCoreCall(const char* name, CallKind kind, bool computeTier);
    void OnDebugMessage(unsigned type, unsigned severity, unsigned id, const char* message);
    // --fake-gl-version: the version string the core sees (null without the option).
    const char* FakeVersion() const { return m_fakeVersion.empty() ? nullptr : m_fakeVersion.c_str(); }
    unsigned FakeMajor() const { return m_fakeMajor; }
    unsigned FakeMinor() const { return m_fakeMinor; }
    unsigned Framebuffer() const { return m_framebuffer; }
    retro_proc_address_t UnwrappedFunction(const char* name);

private:
    std::unique_ptr<brimir::gpu::gl::HeadlessGlContext> m_context;
    unsigned m_framebuffer = 0; // GLuint
    unsigned m_texture = 0;     // GLuint
    unsigned m_width = 0;
    unsigned m_height = 0;
    bool m_live = false;
    unsigned m_fakeMajor = 0;
    unsigned m_fakeMinor = 0;
    bool m_fakeBelowCompute = false; // a fake version below 4.3: GL 4.x calls are problems
    bool m_fakedOutReported = false;
    std::string m_fakeVersion;
    bool m_verbose = false;
    bool m_debug = true;
    std::thread::id m_thread;
    bool m_videoEnabled = true;
    CorePhase m_phase = CorePhase::Other;
    bool m_debugOutput = false;
    uint64_t m_debugErrors = 0;
    GlCallStats m_calls;
    HiddenFrameWork m_hiddenWork;
    bool m_outsideReported[5] = {}; // per CorePhase
    bool m_noContextReported = false;
    std::atomic<bool> m_otherThreadReported{false};
    std::mutex m_problemMutex;
    std::vector<std::string> m_problems;
};

} // namespace vkhost
