#include "gl_functions.hpp"

#include <cstdint>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace brimir::gpu::gl {

namespace {

// wglGetProcAddress answers 1, 2, 3 or -1 instead of null for some functions it does not have.
bool IsFunctionAddress(void *address) {
    const auto value = reinterpret_cast<uintptr_t>(address);
    return value > 3 && value != ~uintptr_t{0};
}

// `get`'s answer for `name`. On Windows, a getter built on wglGetProcAddress (RetroArch's answers wglGetProcAddress'
// value when it is not null) has no GL 1.1 function: the driver answers null or an error value for them, and
// opengl32.dll exports them itself. GetModuleHandle takes no reference: a process with a GL context has it loaded.
void *Resolve(GlGetProcAddress get, const char *name) {
    void *address = get(name);
#if defined(_WIN32)
    if (!IsFunctionAddress(address)) {
        if (const HMODULE opengl32 = GetModuleHandleW(L"opengl32.dll"); opengl32 != nullptr) {
            address = reinterpret_cast<void *>(GetProcAddress(opengl32, name));
        }
    }
#endif
    return address;
}

} // namespace

bool GlFunctions::Load(GlGetProcAddress get, std::string &missing, std::string &missing4x) {
    missing.clear();
    missing4x.clear();
    if (get == nullptr) {
        *this = GlFunctions{};
        missing = "get_proc_address";
        return false;
    }
#define BRIMIR_GL_LOAD(type, name, tier)                                                                              \
    if (void *address = Resolve(get, #name); IsFunctionAddress(address)) {                                           \
        name = reinterpret_cast<type>(address);                                                                      \
    } else {                                                                                                         \
        name = nullptr;                                                                                              \
        if constexpr (tier != 33) {                                                                                  \
            missing4x += (missing4x.empty() ? "" : ", ") + std::string(#name);                                       \
        } else if (missing.empty()) {                                                                                \
            missing = #name;                                                                                         \
        }                                                                                                            \
    }
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_LOAD)
#undef BRIMIR_GL_LOAD
    return missing.empty();
}

bool GlFunctions::Load(GlGetProcAddress get, std::string &missing) {
    std::string missing4x;
    if (!Load(get, missing, missing4x)) {
        return false;
    }
    if (!missing4x.empty()) {
        missing = missing4x.substr(0, missing4x.find(','));
        return false;
    }
    return true;
}

bool GlFunctions::ComputeLoaded() const {
    bool loaded = true;
#define BRIMIR_GL_LOADED(type, name, tier) loaded = loaded && (tier == 33 || name != nullptr);
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_LOADED)
#undef BRIMIR_GL_LOADED
    return loaded;
}

} // namespace brimir::gpu::gl
