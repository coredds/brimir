// brimir-gl foundation: the GL function loader (a fake get_proc_address, no GL needed) and the current-context probe.
#include "catch_amalgamated.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_functions.hpp>

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>

using brimir::gpu::gl::GlContextCurrent;
using brimir::gpu::gl::GlFunctions;

namespace {

const char *const kNames[] = {
#define BRIMIR_GL_NAME(type, name) #name,
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_NAME)
#undef BRIMIR_GL_NAME
};

// The fake getter's answer for a name of the list: distinct per name, non-null and none of wglGetProcAddress' error
// values (1, 2, 3, -1).
void *FakeAddress(size_t index) {
    return reinterpret_cast<void *>(uintptr_t{0x10000} + 16 * index);
}

// One name the fake getter answers with g_specialValue instead (nullptr: none).
const char *g_specialName = nullptr;
void *g_specialValue = nullptr;

void *FakeGetProcAddress(const char *name) {
    if (g_specialName != nullptr && std::strcmp(name, g_specialName) == 0) {
        return g_specialValue;
    }
    for (size_t i = 0; i < std::size(kNames); ++i) {
        if (std::strcmp(name, kNames[i]) == 0) {
            return FakeAddress(i);
        }
    }
    return nullptr;
}

// Loads with `name` answered by `value`.
bool LoadWith(const char *name, void *value, GlFunctions &gl, std::string &missing) {
    g_specialName = name;
    g_specialValue = value;
    const bool loaded = gl.Load(FakeGetProcAddress, missing);
    g_specialName = nullptr;
    g_specialValue = nullptr;
    return loaded;
}

} // namespace

TEST_CASE("GL loader: every function loads from a getter that knows them", "[gl-loader]") {
    GlFunctions gl;
    std::string missing = "stale";
    REQUIRE(gl.Load(FakeGetProcAddress, missing));
    CHECK(missing.empty());

    // Each member holds its own name's address (so none is null and none got another's).
    size_t index = 0;
#define BRIMIR_GL_CHECK(type, name)                                                                                   \
    CHECK(reinterpret_cast<void *>(gl.name) == FakeAddress(index));                                                  \
    ++index;
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_CHECK)
#undef BRIMIR_GL_CHECK
    CHECK(index == std::size(kNames));
}

TEST_CASE("GL loader: a missing function is named", "[gl-loader]") {
    GlFunctions gl;
    std::string missing;
    CHECK_FALSE(LoadWith("glDispatchCompute", nullptr, gl, missing));
    CHECK(missing == "glDispatchCompute");
    CHECK(gl.glDispatchCompute == nullptr);
    // The others still load.
    CHECK(gl.glGetString != nullptr);
}

TEST_CASE("GL loader: wglGetProcAddress' error values count as missing", "[gl-loader]") {
    for (const uintptr_t value : {uintptr_t{1}, uintptr_t{2}, uintptr_t{3}, ~uintptr_t{0}}) {
        CAPTURE(value);
        GlFunctions gl;
        std::string missing;
        CHECK_FALSE(LoadWith("glGetString", reinterpret_cast<void *>(value), gl, missing));
        CHECK(missing == "glGetString");
        CHECK(gl.glGetString == nullptr);
    }
}

TEST_CASE("GL context probe: no context is current in a plain test process", "[gl-loader]") {
    CHECK_FALSE(GlContextCurrent());
}
