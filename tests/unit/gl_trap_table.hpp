// GL function tables whose GL 4.x functions (tier 43 of BRIMIR_GL_FUNCTIONS: the ones a GL 3.3 context lacks) trap:
// a call is counted (TrappedGlCalls, the last one's name in LastTrappedGlCall) and does nothing, answering 0. For the
// paths that must run on a GL 3.3 context (the presentation draw, the DrawOnly output).
#pragma once

#include <gpu/gl/gl_functions.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace brimir::test {

inline std::atomic<uint64_t> &TrappedGlCalls() {
    static std::atomic<uint64_t> calls{0};
    return calls;
}

inline std::atomic<const char *> &LastTrappedGlCall() {
    static std::atomic<const char *> name{nullptr};
    return name;
}

namespace gl_trap_tags {
#define BRIMIR_GL_TRAP_TAG(type, name, tier)                                                                          \
    struct name {                                                                                                     \
        static constexpr const char *kName = #name;                                                                   \
    };
BRIMIR_GL_FUNCTIONS(BRIMIR_GL_TRAP_TAG)
#undef BRIMIR_GL_TRAP_TAG
} // namespace gl_trap_tags

template <typename Pfn, typename Tag>
struct TrappedGl;

template <typename R, typename... Args, typename Tag>
struct TrappedGl<R(BRIMIR_GL_APIENTRY *)(Args...), Tag> {
    static R BRIMIR_GL_APIENTRY Call(Args...) {
        ++TrappedGlCalls();
        LastTrappedGlCall() = Tag::kName;
        if constexpr (!std::is_void_v<R>) {
            return R{};
        }
    }
};

// `real` with every function of tier 43 trapping.
inline gpu::gl::GlFunctions TrappingTable(const gpu::gl::GlFunctions &real) {
    gpu::gl::GlFunctions table = real;
#define BRIMIR_GL_TRAP_ENTRY(type, name, tier)                                                                        \
    if constexpr (tier != 33) {                                                                                       \
        table.name = &TrappedGl<type, gl_trap_tags::name>::Call;                                                      \
    }
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_TRAP_ENTRY)
#undef BRIMIR_GL_TRAP_ENTRY
    return table;
}

// The trap for `name` when it is a function of tier 43, else null (a getter answering it hands out the trap).
inline void *TrappedGlAddress(const char *name) {
#define BRIMIR_GL_TRAP_ADDRESS(type, fn, tier)                                                                        \
    if constexpr (tier != 33) {                                                                                       \
        if (std::strcmp(name, #fn) == 0) {                                                                            \
            return reinterpret_cast<void *>(&TrappedGl<type, gl_trap_tags::fn>::Call);                                \
        }                                                                                                             \
    }
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_TRAP_ADDRESS)
#undef BRIMIR_GL_TRAP_ADDRESS
    return nullptr;
}

} // namespace brimir::test
