#pragma once

// Is a GL context current on the calling thread? Asked of the platform's context API without linking it (decision 6 of
// docs/superpowers/specs/2026-12-13-opengl-stage2-decisions.md): GL objects may only be deleted, and GL called at all,
// with a context current. Windows: opengl32.dll's wglGetCurrentContext, when the process has opengl32.dll loaded (a
// process without it has no context). Linux: eglGetCurrentContext and glXGetCurrentContext, when the process's global
// symbols have them (dlsym(RTLD_DEFAULT)). Other platforms do not compile (brimir-gl is not built there).

namespace brimir::gpu::gl {

bool GlContextCurrent();

} // namespace brimir::gpu::gl
