// Brimir - brimir_vkhost: headless libretro host
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// The OpenGL side of the host (--opengl), standing in for RetroArch's glcore driver: a GL 4.3 core context of its own
// with the debug flag, none with --no-validation (brimir-gl-headless: a hidden window with WGL, surfaceless EGL on
// Linux), current on the host's thread; an RGBA8 framebuffer object of the core's maximum geometry as the frontend's
// framebuffer (get_current_framebuffer; bound before every retro_run, as RetroArch's GL drivers leave it); and
// readback of each hardware frame with glReadPixels, rows in the order bottom_left_origin gives. It also checks the
// core's side of the contract through the functions get_proc_address hands out, each one wrapped (as the Vulkan host
// wraps vk* functions): GL calls only inside retro_run and the context callbacks, on the host's thread with the host's
// context current, except fence waits and readback maps in retro_serialize (glClientWaitSync, glGetSynciv,
// glMapBufferRange, glUnmapBuffer, glBindBuffer, glGetError); no draw into and no bind of the frontend's
// framebuffer in a frame with video disabled; and no error from the context's debug output (synchronous;
// GL_DEBUG_TYPE_ERROR and GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR). The host's own GL calls use the context's functions
// directly and are not counted. --serialize-context releases the host's context, or makes a second one current, around
// every retro_serialize. The core's allocations are counted (its GL memory) and, under the Vulkan host's fault options
// (--fail-alloc-above and the like), refused as on a GPU short of memory.

#pragma once

#include "provider_common.hpp"

#include <libretro.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace brimir::gpu::gl {
class HeadlessGlContext;
}

namespace vkhost {

struct HostFrame;

// The core's GL calls through the wrapped functions, over every context of the run.
struct GlCallStats {
    uint64_t runCalls = 0;     // inside retro_run
    uint64_t contextCalls = 0; // inside context_reset / context_destroy
    // inside retro_serialize / retro_serialize_size, of the allowed ones (fence waits and readback maps, with the host's
    // context current); serializeWaits of them glClientWaitSync, serializeMaps glMapBufferRange
    uint64_t serializeCalls = 0;
    uint64_t serializeWaits = 0;
    uint64_t serializeMaps = 0;
    // anywhere else, from another thread, with no context, or with the host's context not current: must stay 0
    uint64_t outsideCalls = 0;
    // glDrawArrays, glBlitFramebuffer, glClearBufferuiv into the frontend's (or the default) framebuffer with video
    // disabled: 0
    uint64_t hiddenDraws = 0;
    uint64_t hiddenFramebufferBinds = 0; // glBindFramebuffer of the frontend's framebuffer with video disabled: 0
    uint64_t unwrappedFunctions = 0;     // get_proc_address names the host does not wrap (unchecked calls): 0
    uint64_t fakedOutCalls = 0;          // GL 4.x calls under an older fake version (--fake-gl-version below 4.3): 0
    uint64_t runDispatches = 0;          // glDispatchCompute / glDispatchComputeIndirect inside retro_run
    // Frames with video disabled in which the core dispatched no compute work: 0 with the renderer on the compute
    // output (it records every frame's VDP2 work); every hidden frame of the draw-only output (the software renderer's
    // frames)
    uint64_t hiddenFramesWithoutWork = 0;
};

class GlProvider {
public:
    // Creates the host's context (current on the calling thread, the one that drives the core), as a frontend's video
    // driver exists before the core is loaded. Throws GlUnavailable. fakeMajor.fakeMinor (--fake-gl-version; 0.0: off)
    // is the version the core's glGetString(GL_VERSION) and glGetIntegerv(GL_MAJOR_VERSION / GL_MINOR_VERSION) answer;
    // below 4.3 the GL 4.x functions are still handed out and work, but every call to one is a problem. debug false
    // (--no-validation): contexts without the debug flag and no debug output, as a frontend's (timing runs).
    // serializeContext (--serialize-context): what BeginSerialize makes current; Other creates the second context now.
    explicit GlProvider(unsigned fakeMajor = 0, unsigned fakeMinor = 0, bool verbose = false, bool debug = true,
                        SerializeContext serializeContext = SerializeContext::Current);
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
    // Around each retro_serialize (with retro_serialize_size), inside its phase: with --serialize-context, releases the
    // host's context or makes the second one current; EndSerialize makes the host's current again. Nothing without a
    // live context.
    void BeginSerialize();
    void EndSerialize();
    // --fail-serialize-waits: the core's glClientWaitSync in retro_serialize answers GL_WAIT_FAILED without reaching GL
    // (a hung GPU's fence: decision 6 of plan 3b). FailSerializeWait: the call being made must.
    void SetFailSerializeWaits(bool fail) { m_failSerializeWaits = fail; }
    bool FailSerializeWait() const { return m_failSerializeWaits && m_phase == CorePhase::Serialize; }

    // Allocation faults under the Vulkan host's option names (fault injection: a GPU short of memory). The core's
    // allocations are glBufferData, glTexStorage2D, glTexStorage3D and glTexImage2D (4 bytes a texel, one level, as
    // every format the core allocates); a refused one does not reach GL, and the core's next glGetError answers
    // GL_OUT_OF_MEMORY (TakeInjectedOutOfMemory). FailedAllocations() counts them.
    // --fail-alloc-above: those larger than `bytes` (0: never).
    void SetFailAllocAbove(uint64_t bytes) { m_failAllocAbove = bytes; }
    // --fail-alloc-runs A B: --fail-alloc-above applies only in runs A .. B - 1 (armed by the host per run).
    void SetFailAllocRuns(int first, int end) {
        m_failAllocFirst = first;
        m_failAllocEnd = end;
    }
    void ArmAllocFailure(int run) { m_failAllocArmed = run >= m_failAllocFirst && run < m_failAllocEnd; }
    // --fail-alloc-total-above: those that would take the live bytes (CoreMemoryLive) above `bytes`.
    void SetFailAllocTotalAbove(uint64_t bytes) { m_failAllocTotalAbove = bytes; }
    // --fail-output-images-above N: glTexImage2D (the frame output's texture, the set_image images' counterpart) of a
    // texture wider than 352 * N (0: never): the widest low-res frame at internal resolution N.
    void SetFailOutputImagesAbove(uint32_t scale) { m_failOutputImagesAbove = scale; }
    // --fail-output-images-runs A B: those textures fail only in runs A .. B - 1 (armed by the host per run): those
    // wider than the --fail-output-images-above limit, or all of them without one.
    void SetFailOutputImagesRuns(int first, int end) {
        m_failOutputImagesFirst = first;
        m_failOutputImagesEnd = end;
    }
    void ArmOutputImagesFailure(int run) {
        m_failOutputImagesArmed = run >= m_failOutputImagesFirst && run < m_failOutputImagesEnd;
    }
    // The core's GL memory (the allocations above, each object's latest; deleted with glDeleteBuffers /
    // glDeleteTextures, forgotten with the context): live bytes, the peak and the successful allocation calls (each
    // re-specification of an upload arena counts), over every context of the run.
    uint64_t CoreMemoryLive() const { return m_memoryBytes; }
    uint64_t CoreMemoryPeak() const { return m_memoryPeak; }
    uint64_t CoreMemoryAllocations() const { return m_memoryAllocations; }
    uint64_t FailedAllocations() const { return m_failedAllocations; }

    // A hardware frame (video_cb with RETRO_HW_FRAME_BUFFER_VALID, w x h) must fit the framebuffer.
    void CheckFrameExtent(unsigned w, unsigned h);
    // Reads the framebuffer's w x h frame back as XRGB8888, top row first: the framebuffer's bottom row is the frame's
    // top one when bottomLeftOrigin. False (with a problem) when it cannot.
    bool ReadFrame(unsigned w, unsigned h, bool bottomLeftOrigin, HostFrame& out);

    void AddProblem(const std::string& text);
    const std::vector<std::string>& Problems() const { return m_problems; }
    GlCallStats Calls() const;
    // The context was made with the debug flag and the host's message callback is installed.
    bool DebugOutput() const { return m_debugOutput; }
    uint64_t DebugErrors() const { return m_debugErrors; }

    // Hooks behind the wrapped functions and the debug callback.
    enum class CallKind {
        Other,
        Draw,          // glDrawArrays, glBlitFramebuffer, glClearBufferuiv: into the bound draw framebuffer
        FrontendBind,  // glBindFramebuffer of the frontend's framebuffer
        Dispatch,      // glDispatchCompute, glDispatchComputeIndirect
        SerializeWait, // glClientWaitSync: allowed in retro_serialize, a serialize wait
        SerializeMap,  // glMapBufferRange: allowed in retro_serialize, a serialize map
        SerializeOther // glGetSynciv, glUnmapBuffer, glBindBuffer, glGetError: allowed in retro_serialize
    };
    // Counts a call of the core (`name`; computeTier: a GL 4.x function); false when it must not reach GL (another
    // thread, no context, or the host's context not current).
    bool OnCoreCall(const char* name, CallKind kind, bool computeTier);
    // A glBindFramebuffer of the core that reached GL: follows the draw framebuffer (the hidden-draw check).
    void OnFramebufferBound(unsigned target, unsigned framebuffer);
    // A glDeleteFramebuffers of the core that reached GL: deleting the tracked draw framebuffer leaves the default one.
    void OnFramebuffersDeleted(int count, const unsigned* framebuffers);
    // An allocation of the core (`name`, the GL function) of `bytes` for `object` (the name bound to the call's target)
    // about to reach GL; width x height: the texture's (0 x 0 for a buffer). False: refused (counted and logged; the
    // wrapper skips the call and the next glGetError answers GL_OUT_OF_MEMORY); true: made, tracked.
    enum class GlObject { Buffer, Texture };
    bool OnAllocate(const char* name, GlObject kind, unsigned object, uint64_t bytes, uint32_t width, uint32_t height);
    // A glDeleteBuffers / glDeleteTextures of the core that reached GL: their memory is no longer live.
    void OnDelete(GlObject kind, int count, const unsigned* objects);
    // Whether a refused allocation left GL_OUT_OF_MEMORY for the core's glGetError to answer (cleared).
    bool TakeInjectedOutOfMemory();
    void OnDebugMessage(unsigned type, unsigned severity, unsigned id, const char* message);
    // --fake-gl-version: the version string the core sees (null without the option).
    const char* FakeVersion() const { return m_fakeVersion.empty() ? nullptr : m_fakeVersion.c_str(); }
    unsigned FakeMajor() const { return m_fakeMajor; }
    unsigned FakeMinor() const { return m_fakeMinor; }
    unsigned Framebuffer() const { return m_framebuffer; }
    retro_proc_address_t UnwrappedFunction(const char* name);

private:
    std::unique_ptr<brimir::gpu::gl::HeadlessGlContext> m_context;
    // --serialize-context other: current around retro_serialize instead of m_context (made once, kept for the run)
    std::unique_ptr<brimir::gpu::gl::HeadlessGlContext> m_otherContext;
    SerializeContext m_serializeContext = SerializeContext::Current;
    bool m_serializeSwitched = false; // BeginSerialize changed the current context; EndSerialize restores it
    bool m_failSerializeWaits = false; // --fail-serialize-waits
    unsigned m_framebuffer = 0; // GLuint
    unsigned m_texture = 0;     // GLuint
    unsigned m_drawFramebuffer = 0; // GLuint: the draw framebuffer as the host and the core's binds left it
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
    GlCallStats m_calls; // the host thread's; calls from other threads are counted in m_otherThreadCalls
    HiddenFrameWork m_hiddenWork;
    std::array<bool, kCorePhaseCount> m_outsideReported = {};    // per CorePhase
    std::array<bool, kCorePhaseCount> m_notCurrentReported = {}; // per CorePhase: no context current
    std::array<bool, kCorePhaseCount> m_otherCurrentReported = {}; // per CorePhase: another context current
    bool m_noContextReported = false;
    // Allocation faults (SetFailAllocAbove ...) and the core's GL memory
    uint64_t m_failAllocAbove = 0;
    int m_failAllocFirst = -1;
    int m_failAllocEnd = -1;
    bool m_failAllocArmed = false;
    uint64_t m_failAllocTotalAbove = 0;
    uint32_t m_failOutputImagesAbove = 0;
    int m_failOutputImagesFirst = -1;
    int m_failOutputImagesEnd = -1;
    bool m_failOutputImagesArmed = false;
    uint64_t m_failedAllocations = 0;
    bool m_injectedOutOfMemory = false;
    std::map<std::pair<GlObject, unsigned>, uint64_t> m_memory; // live core objects of the context -> bytes
    uint64_t m_memoryBytes = 0;
    uint64_t m_memoryPeak = 0;
    uint64_t m_memoryAllocations = 0;
    std::atomic<uint64_t> m_otherThreadCalls{0};
    std::atomic<bool> m_otherThreadReported{false};
    std::mutex m_problemMutex;
    std::vector<std::string> m_problems;
};

} // namespace vkhost
