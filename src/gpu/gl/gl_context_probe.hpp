#pragma once

// Is a GL context current on the calling thread, and which? Asked of the platform's context API without linking it
// (decision 6 of docs/superpowers/specs/2026-12-13-opengl-stage2-decisions.md): GL objects may only be deleted, and GL
// called at all, with a context current, and deleted only on their own context. Windows: opengl32.dll's
// wglGetCurrentContext, when the process has opengl32.dll loaded (a process without it has no context). Linux:
// eglGetCurrentContext, then glXGetCurrentContext, when the process's global symbols have them
// (dlsym(RTLD_DEFAULT)). Other platforms do not compile (brimir-gl is not built there).

namespace brimir::gpu::gl {

// The current context's handle (HGLRC, EGLContext or GLXContext: the first API that answers one), null when none is
// current. Two contexts have different handles while both exist.
void *GlCurrentContextHandle();

inline bool GlContextCurrent() {
    return GlCurrentContextHandle() != nullptr;
}

} // namespace brimir::gpu::gl
