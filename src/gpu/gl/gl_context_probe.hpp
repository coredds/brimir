#pragma once

// Is a GL context current on the calling thread, and which? Asked of the platform's context API without linking it
// (decision 6 of docs/superpowers/specs/2026-12-13-opengl-stage2-decisions.md): GL objects may only be deleted, and GL
// called at all, with a context current, and deleted only on their own context. Windows: opengl32.dll's
// wglGetCurrentContext, when the process has opengl32.dll loaded (a process without it has no context). Linux:
// eglGetCurrentContext, then glXGetCurrentContext, when the process's global symbols have them
// (dlsym(RTLD_DEFAULT)). When the platform's symbols answer no context, the same functions from the frontend's
// get_proc_address (SetGlContextProbeProcAddress): a frontend that loads its GL library privately (decision 22 of
// docs/superpowers/specs/2026-12-17-opengl-stage3-decisions.md). Other platforms do not compile (brimir-gl is not built
// there).

#include "gl_functions.hpp"

#include <thread>

namespace brimir::gpu::gl {

// The current context's handle (HGLRC, EGLContext or GLXContext: the first API that answers one), null when none is
// current or none can be found. Two contexts have different handles while both exist.
void *GlCurrentContextHandle();

inline bool GlContextCurrent() {
    return GlCurrentContextHandle() != nullptr;
}

// The frontend's get_proc_address (GlOutput::ContextReset sets it, with its context current, before anything is
// created; ContextDestroy and Forget clear it): the first of eglGetCurrentContext, glXGetCurrentContext and, on
// Windows, wglGetCurrentContext it answers is looked up now, and asked when the platform's symbols answer no context
// (only that one: a get_proc_address may answer a GL dispatch stub for a name of another API). Null clears it.
void SetGlContextProbeProcAddress(GlGetProcAddress proc);

// Which context a GL object belongs to, for the classes that call GL outside retro_run only on their own context
// (GlVDPRenderer, Vdp1GlBackend, Vdp2GlBackend): its handle, and the thread it was taken on. A default one (no handle,
// no thread) is never current.
struct GlContextId {
    void *handle = nullptr;
    std::thread::id thread{};
};

// The current context's handle (GlCurrentContextHandle, or the test seam's answer) and this thread.
GlContextId CurrentGlContextId();

// Whether `ours` is current: with a handle, the current context's handle equals it; without one (the context could
// not be identified when `ours` was taken), this thread is the one it was taken on, whatever context is current there
// (what a frontend that runs the core on one thread gives, decision 22). False for a default one.
bool IsCurrentGlContext(const GlContextId &ours);

// Test seams, process-wide. What CurrentGlContextId takes as the current context's handle instead of
// GlCurrentContextHandle (null restores it), e.g. a function that answers null as for a context that cannot be
// identified; and whether the platform's symbols are left out of GlCurrentContextHandle (false restores them), as for
// a frontend that loads its GL library privately.
void SetGlContextHandleForTest(void *(*handle)());
void HidePlatformGlProbeForTest(bool hide);

} // namespace brimir::gpu::gl
