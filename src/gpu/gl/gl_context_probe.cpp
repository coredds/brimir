#include "gl_context_probe.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#else
#error "GlCurrentContextHandle() knows Windows (WGL) and Linux (EGL, GLX) only: add this platform's context query"
#endif

namespace brimir::gpu::gl {

void *GlCurrentContextHandle() {
#if defined(_WIN32)
    // GetModuleHandle takes no reference: the probe never loads opengl32.dll.
    const HMODULE opengl32 = GetModuleHandleW(L"opengl32.dll");
    if (opengl32 == nullptr) {
        return nullptr;
    }
    using GetCurrentContext = void *(WINAPI *)();
    const auto getCurrentContext = reinterpret_cast<GetCurrentContext>(
        reinterpret_cast<void *>(GetProcAddress(opengl32, "wglGetCurrentContext")));
    return getCurrentContext != nullptr ? getCurrentContext() : nullptr;
#elif defined(__linux__)
    using GetCurrentContext = void *(*)();
    static constexpr const char *kGetCurrentContextNames[] = {"eglGetCurrentContext", "glXGetCurrentContext"};
    for (const char *name : kGetCurrentContextNames) {
        const auto getCurrentContext = reinterpret_cast<GetCurrentContext>(dlsym(RTLD_DEFAULT, name));
        if (getCurrentContext == nullptr) {
            continue;
        }
        if (void *context = getCurrentContext(); context != nullptr) {
            return context;
        }
    }
    return nullptr;
#endif
}

} // namespace brimir::gpu::gl
