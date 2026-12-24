#include "gl_context_probe.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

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

namespace {

// The context queries as a get_proc_address gives them (EGLAPIENTRY, WINAPI: KHRONOS_APIENTRY's convention).
using GetCurrentContextProc = void *(BRIMIR_GL_APIENTRY *)();

#if defined(_WIN32)
constexpr std::array<const char *, 3> kProcNames{"eglGetCurrentContext", "glXGetCurrentContext",
                                                 "wglGetCurrentContext"};
#else
constexpr std::array<const char *, 2> kProcNames{"eglGetCurrentContext", "glXGetCurrentContext"};
#endif

// The frontend's answer for the first of kProcNames it has (SetGlContextProbeProcAddress), null when none. Atomics: the
// probe may run on any thread.
std::atomic<GetCurrentContextProc> g_procQuery{nullptr};
std::atomic<void *(*)()> g_handleForTest{nullptr};
std::atomic<bool> g_platformHidden{false};

// wglGetProcAddress answers 1, 2, 3 or -1 instead of null for some functions it does not have.
bool IsFunctionAddress(void *address) {
    const auto value = reinterpret_cast<uintptr_t>(address);
    return value > 3 && value != ~uintptr_t{0};
}

void *PlatformContextHandle() {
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

} // namespace

void *GlCurrentContextHandle() {
    if (!g_platformHidden.load()) {
        if (void *context = PlatformContextHandle(); context != nullptr) {
            return context;
        }
    }
    const GetCurrentContextProc getCurrentContext = g_procQuery.load();
    return getCurrentContext != nullptr ? getCurrentContext() : nullptr;
}

void SetGlContextProbeProcAddress(GlGetProcAddress proc) {
    // The first name it answers only: a get_proc_address belongs to one window-system API, and may answer a GL dispatch
    // stub for any other name that starts with "gl" (Mesa's eglGetProcAddress does for glXGetCurrentContext), which
    // would call an unknown GL function on the current context
    GetCurrentContextProc query = nullptr;
    for (size_t i = 0; proc != nullptr && query == nullptr && i < kProcNames.size(); ++i) {
        if (void *const address = proc(kProcNames[i]); IsFunctionAddress(address)) {
            query = reinterpret_cast<GetCurrentContextProc>(address);
        }
    }
    g_procQuery.store(query);
}

GlContextId CurrentGlContextId() {
    const auto handleForTest = g_handleForTest.load();
    return {handleForTest != nullptr ? handleForTest() : GlCurrentContextHandle(), std::this_thread::get_id()};
}

bool IsCurrentGlContext(const GlContextId &ours) {
    if (ours.handle != nullptr) {
        return CurrentGlContextId().handle == ours.handle;
    }
    return ours.thread != std::thread::id{} && ours.thread == std::this_thread::get_id();
}

void SetGlContextHandleForTest(void *(*handle)()) {
    g_handleForTest.store(handle);
}

void HidePlatformGlProbeForTest(bool hide) {
    g_platformHidden.store(hide);
}

} // namespace brimir::gpu::gl
