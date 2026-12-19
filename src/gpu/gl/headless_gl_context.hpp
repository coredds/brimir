#pragma once

// A GL 4.3 core-profile context with no window shown, for tests and tools only (target brimir-gl-headless, decision 5
// of docs/superpowers/specs/2026-12-13-opengl-stage2-decisions.md; the core gets its context from the frontend).
// Windows: a hidden window, a dummy legacy context to get wglCreateContextAttribsARB, then the 4.3 core context with
// the debug flag. Linux: libEGL.so.1 (dlopen'ed with RTLD_GLOBAL, so GlContextCurrent() sees it), the Mesa surfaceless
// platform, a 4.3 core debug context made current without a surface. A context is current per thread: use one from
// the thread that made it current.

#include "gl_functions.hpp"

#include <memory>
#include <string>

namespace brimir::gpu::gl {

class HeadlessGlContext {
public:
    // A new context, current on the calling thread, its functions loaded and UnmetGlRequirement met. Null with
    // `reason` when the machine has no such context (no 4.3 core, no surfaceless EGL, a missing function, an unmet
    // requirement); never throws. A context already current on the calling thread is replaced and never made current
    // again: on Windows a failure leaves none current once the dummy context was made current (the window and its
    // pixel format were created), on Linux a failure before the new context is made current keeps the earlier one, and
    // on either a failure after it (a missing function, an unmet requirement) leaves none current. debug false: no debug
    // flag, as a frontend's context (timing runs).
    static std::unique_ptr<HeadlessGlContext> Create(std::string &reason, bool debug = true);

    // Releases the context if it is current on the calling thread, and destroys it.
    ~HeadlessGlContext();

    HeadlessGlContext(const HeadlessGlContext &) = delete;
    HeadlessGlContext &operator=(const HeadlessGlContext &) = delete;

    // The platform's getter: wglGetProcAddress with opengl32.dll's exports for what it does not answer (the GL 1.1
    // functions), or eglGetProcAddress.
    GlGetProcAddress ProcAddress() const;

    // The functions, loaded at creation.
    const GlFunctions &Gl() const {
        return m_gl;
    }

    // Makes the context current on the calling thread. False when the platform refuses.
    bool MakeCurrent();

    // Makes no context current on the calling thread if this one is.
    void ReleaseCurrent();

    // This context is the one current on the calling thread.
    bool IsCurrent() const;

private:
    struct Native;

    HeadlessGlContext();

    std::unique_ptr<Native> m_native;
    GlFunctions m_gl;
};

} // namespace brimir::gpu::gl
