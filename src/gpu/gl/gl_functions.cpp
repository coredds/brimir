#include "gl_functions.hpp"

#include <cstdint>

namespace brimir::gpu::gl {

namespace {

// wglGetProcAddress answers 1, 2, 3 or -1 instead of null for some functions it does not have.
bool IsFunctionAddress(void *address) {
    const auto value = reinterpret_cast<uintptr_t>(address);
    return value > 3 && value != ~uintptr_t{0};
}

} // namespace

bool GlFunctions::Load(GlGetProcAddress get, std::string &missing) {
    missing.clear();
#define BRIMIR_GL_LOAD(type, name)                                                                                    \
    if (void *address = get(#name); IsFunctionAddress(address)) {                                                    \
        name = reinterpret_cast<type>(address);                                                                      \
    } else {                                                                                                         \
        name = nullptr;                                                                                              \
        if (missing.empty()) {                                                                                       \
            missing = #name;                                                                                         \
        }                                                                                                            \
    }
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_LOAD)
#undef BRIMIR_GL_LOAD
    return missing.empty();
}

} // namespace brimir::gpu::gl
