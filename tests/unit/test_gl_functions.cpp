// brimir-gl foundation: the GL function loader (a fake get_proc_address, no GL needed) and the current-context probe.
#include "catch_amalgamated.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_functions.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <istream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using brimir::gpu::gl::GlContextCurrent;
using brimir::gpu::gl::GlFunctions;

namespace {

const char *const kNames[] = {
#define BRIMIR_GL_NAME(type, name, tier) #name,
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_NAME)
#undef BRIMIR_GL_NAME
};

const int kTiers[] = {
#define BRIMIR_GL_TIER(type, name, tier) tier,
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_TIER)
#undef BRIMIR_GL_TIER
};

// The fake getter answers no function of tier 43 (a GL 3.3 driver's).
bool g_without4x = false;

// The fake getter's answer for a name of the list: distinct per name, non-null and none of wglGetProcAddress' error
// values (1, 2, 3, -1).
void *FakeAddress(size_t index) {
    return reinterpret_cast<void *>(uintptr_t{0x10000} + 16 * index);
}

// A name the fake getter answers with `value` instead of its FakeAddress.
struct Special {
    const char *name = nullptr;
    void *value = nullptr;
};
Special g_specials[2];

void *FakeGetProcAddress(const char *name) {
    for (const Special &special : g_specials) {
        if (special.name != nullptr && std::strcmp(name, special.name) == 0) {
            return special.value;
        }
    }
    for (size_t i = 0; i < std::size(kNames); ++i) {
        if (std::strcmp(name, kNames[i]) == 0) {
            return g_without4x && kTiers[i] != 33 ? nullptr : FakeAddress(i);
        }
    }
    return nullptr;
}

// Loads with the names of `specials` (at most two) answered by their values.
bool LoadWith(std::initializer_list<Special> specials, GlFunctions &gl, std::string &missing) {
    std::copy(specials.begin(), specials.end(), std::begin(g_specials));
    const bool loaded = gl.Load(FakeGetProcAddress, missing);
    std::fill(std::begin(g_specials), std::end(g_specials), Special{});
    return loaded;
}

void *Address(uintptr_t value) {
    return reinterpret_cast<void *>(value);
}

// The GL version (major * 10 + minor) of the first GL_VERSION_x_y section of glcorearb.h that declares each function
// (`GLAPI <type> APIENTRY <name> (`). Every `#ifndef GL_...` line at the start of a line opens a section; the
// extension sections (GL_ARB_..., GL_KHR_...) count for nothing.
std::map<std::string, int> CoreFunctionVersions(std::istream &header) {
    constexpr std::string_view kSection = "#ifndef GL_";
    constexpr std::string_view kVersionSection = "#ifndef GL_VERSION_";
    constexpr std::string_view kEntry = "APIENTRY ";
    std::map<std::string, int> versions;
    int section = 0; // 0: not a version section
    std::string line;
    while (std::getline(header, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.starts_with(kVersionSection)) {
            const std::string_view version = std::string_view(line).substr(kVersionSection.size()); // "4_3"
            section = version.size() == 3 && version[1] == '_' ? (version[0] - '0') * 10 + (version[2] - '0') : 0;
            continue;
        }
        if (line.starts_with(kSection)) {
            section = 0;
            continue;
        }
        if (section == 0 || !line.starts_with("GLAPI ")) {
            continue;
        }
        const size_t entry = line.find(kEntry);
        const size_t open = entry == std::string::npos ? std::string::npos : line.find(" (", entry);
        if (open != std::string::npos) {
            const size_t name = entry + kEntry.size();
            versions.emplace(line.substr(name, open - name), section); // the sections are in version order
        }
    }
    return versions;
}

} // namespace

TEST_CASE("GL loader: every function loads from a getter that knows them", "[gl-loader]") {
    GlFunctions gl;
    std::string missing = "stale";
    REQUIRE(gl.Load(FakeGetProcAddress, missing));
    CHECK(missing.empty());

    // Each member holds its own name's address (so none is null and none got another's).
    size_t index = 0;
#define BRIMIR_GL_CHECK(type, name, tier)                                                                             \
    CHECK(reinterpret_cast<void *>(gl.name) == FakeAddress(index));                                                  \
    ++index;
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_CHECK)
#undef BRIMIR_GL_CHECK
    CHECK(index == std::size(kNames));
}

TEST_CASE("GL loader: a null getter loads nothing", "[gl-loader]") {
    GlFunctions gl;
    std::string missing;
    REQUIRE(gl.Load(FakeGetProcAddress, missing));
    CHECK_FALSE(gl.Load(nullptr, missing));
    CHECK(missing == "get_proc_address");
    CHECK(gl.glGetString == nullptr);
    CHECK(gl.glDispatchCompute == nullptr);
}

// The baseline is GL 4.3 core: a later function (glBufferStorage, glClearTexImage, glBindTextureUnit ...) would load on
// a newer driver (llvmpipe answers it whatever the version override) and be missing on a 4.3 one, which then falls
// back to software. The list is checked against the vendored header instead.
TEST_CASE("GL loader: every listed function is core in OpenGL 4.3 (the vendored glcorearb.h)", "[gl-loader]") {
    std::ifstream header(BRIMIR_GLCOREARB_H);
    INFO(BRIMIR_GLCOREARB_H);
    REQUIRE(header.is_open());
    const std::map<std::string, int> versions = CoreFunctionVersions(header);
    // The parse sees the versions: a 1.0, a 4.3 and a 4.4 function
    REQUIRE(versions.size() > 300);
    CHECK(versions.at("glGetString") == 10);
    CHECK(versions.at("glDispatchCompute") == 43);
    CHECK(versions.at("glBufferStorage") == 44);

    size_t tier33 = 0;
    for (size_t i = 0; i < std::size(kNames); ++i) {
        const char *name = kNames[i];
        const auto it = versions.find(name);
        const int version = it == versions.end() ? 0 : it->second;
        INFO(name << ": " << (version == 0 ? "in no GL_VERSION section" : "GL " + std::to_string(version / 10) +
                                                                                  "." + std::to_string(version % 10))
                  << ", tier " << kTiers[i]);
        CHECK((version != 0 && version <= 43));
        // The tier is the version's: a GL 3.3 context has every function of tier 33 and none of tier 43.
        CHECK(kTiers[i] == (version <= 33 ? 33 : 43));
        tier33 += kTiers[i] == 33;
    }
    // Both tiers are used
    CHECK(tier33 > 0);
    CHECK(tier33 < std::size(kNames));
}

// A GL 3.3 driver answers none of the GL 4.x functions: the load succeeds (the context can still present), the
// compute tier is not loaded, and its missing functions are named.
TEST_CASE("GL loader: a getter without the GL 4.x functions loads with compute unavailable", "[gl-loader]") {
    GlFunctions gl;
    std::string missing = "stale";
    std::string missing4x = "stale";
    REQUIRE(gl.Load(FakeGetProcAddress, missing, missing4x));
    CHECK(missing.empty());
    CHECK(missing4x.empty());
    CHECK(gl.ComputeLoaded());

    g_without4x = true;
    const bool loaded = gl.Load(FakeGetProcAddress, missing, missing4x);
    std::string strictMissing;
    GlFunctions strict;
    const bool strictLoaded = strict.Load(FakeGetProcAddress, strictMissing);
    g_without4x = false;
    REQUIRE(loaded);
    CHECK(missing.empty());
    CHECK_FALSE(gl.ComputeLoaded());
    CHECK(gl.glDispatchCompute == nullptr);
    CHECK(gl.glTexStorage2D == nullptr);
    CHECK(gl.glGetString != nullptr);
    CHECK(gl.glBindSampler != nullptr); // GL 3.3
    // Every function of tier 43 is named, in list order
    std::string expected;
    for (size_t i = 0; i < std::size(kNames); ++i) {
        if (kTiers[i] != 33) {
            expected += (expected.empty() ? "" : ", ") + std::string(kNames[i]);
        }
    }
    CHECK(missing4x == expected);
    // The whole list (the headless context's load) fails, naming the first
    CHECK_FALSE(strictLoaded);
    CHECK(strictMissing == expected.substr(0, expected.find(',')));
}

TEST_CASE("GL loader: a missing GL 3.3 function fails the two-tier load", "[gl-loader]") {
    GlFunctions gl;
    std::string missing;
    std::string missing4x;
    g_specials[0] = {"glCreateShader", nullptr};
    const bool loaded = gl.Load(FakeGetProcAddress, missing, missing4x);
    g_specials[0] = {};
    CHECK_FALSE(loaded);
    CHECK(missing == "glCreateShader");
    CHECK(missing4x.empty());
    CHECK(gl.ComputeLoaded()); // the 4.x functions are there
}

TEST_CASE("GL loader: a missing function is named", "[gl-loader]") {
    GlFunctions gl;
    std::string missing;
    CHECK_FALSE(LoadWith({{"glDispatchCompute", nullptr}}, gl, missing));
    CHECK(missing == "glDispatchCompute");
    CHECK(gl.glDispatchCompute == nullptr);
    // The others still load.
    CHECK(gl.glGetString != nullptr);
}

// glDispatchCompute (GL 4.3) is not one of opengl32.dll's exports, so the Windows fallback below cannot find it either.
TEST_CASE("GL loader: wglGetProcAddress' error values count as missing", "[gl-loader]") {
    for (const uintptr_t value : {uintptr_t{1}, uintptr_t{2}, uintptr_t{3}, ~uintptr_t{0}}) {
        CAPTURE(value);
        GlFunctions gl;
        std::string missing;
        CHECK_FALSE(LoadWith({{"glDispatchCompute", Address(value)}}, gl, missing));
        CHECK(missing == "glDispatchCompute");
        CHECK(gl.glDispatchCompute == nullptr);
    }
}

TEST_CASE("GL loader: the values next to the error values are addresses", "[gl-loader]") {
    GlFunctions gl;
    std::string missing;
    REQUIRE(LoadWith({{"glDispatchCompute", Address(4)}, {"glMemoryBarrier", Address(~uintptr_t{1})}}, gl, missing));
    CHECK(missing.empty());
    CHECK(reinterpret_cast<void *>(gl.glDispatchCompute) == Address(4));
    CHECK(reinterpret_cast<void *>(gl.glMemoryBarrier) == Address(~uintptr_t{1}));
}

#if defined(_WIN32)
// RetroArch's getter answers wglGetProcAddress' value when it is not null, and drivers answer null or an error value
// for the GL 1.1 functions, which opengl32.dll exports itself. Loading opengl32.dll needs no GPU and no context.
TEST_CASE("GL loader: on Windows, a GL 1.1 function the getter cannot answer comes from opengl32.dll", "[gl-loader]") {
    const HMODULE opengl32 = LoadLibraryW(L"opengl32.dll");
    REQUIRE(opengl32 != nullptr);
    void *const exported = reinterpret_cast<void *>(GetProcAddress(opengl32, "glGetString"));
    REQUIRE(exported != nullptr);
    for (const uintptr_t value : {uintptr_t{0}, uintptr_t{1}, uintptr_t{2}, uintptr_t{3}, ~uintptr_t{0}}) {
        CAPTURE(value);
        GlFunctions gl;
        std::string missing;
        CHECK(LoadWith({{"glGetString", Address(value)}}, gl, missing));
        CHECK(missing.empty());
        CHECK(reinterpret_cast<void *>(gl.glGetString) == exported);
    }
    FreeLibrary(opengl32);
}
#endif

TEST_CASE("GL context probe: no context is current in a plain test process", "[gl-loader]") {
    CHECK_FALSE(GlContextCurrent());
}
