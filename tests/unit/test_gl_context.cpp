// brimir-gl headless contexts: a real GL 4.3 core context ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1), the
// context probe on it (also through a get_proc_address with the platform's symbols hidden), and the version and limit
// check against fake queries ([gl-loader], no GL needed).
#include "catch_amalgamated.hpp"

#include "gl_test_context.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_version.hpp>
#include <gpu/gl/headless_gl_context.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using brimir::gpu::gl::CurrentGlContextId;
using brimir::gpu::gl::GlContextCurrent;
using brimir::gpu::gl::GlContextId;
using brimir::gpu::gl::GlCurrentContextHandle;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlMaxInternalScale;
using brimir::gpu::gl::HeadlessGlContext;
using brimir::gpu::gl::HidePlatformGlProbeForTest;
using brimir::gpu::gl::IsCurrentGlContext;
using brimir::gpu::gl::SetGlContextProbeProcAddress;
using brimir::gpu::gl::kRequiredGlLimits;
using brimir::gpu::gl::MaxInternalScaleForBlockSize;
using brimir::gpu::gl::UnmetGlRequirement;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::OpenGlContext;

namespace {

const char *GlString(const GlFunctions &gl, GLenum name) {
    const GLubyte *value = gl.glGetString(name);
    return value != nullptr ? reinterpret_cast<const char *>(value) : "(null)";
}

// The fake context's answers: its GL_VERSION, its GL_CONTEXT_PROFILE_MASK (glGetIntegerv), and the limits
// (glGetInteger64v) at their minimums but one answered with g_overrideValue (g_overrideLimit 0: none).
const char *g_version = "4.6.0";
GLint g_profileMask = GL_CONTEXT_CORE_PROFILE_BIT;
GLenum g_overrideLimit = 0;
GLint64 g_overrideValue = 0;

const GLubyte *BRIMIR_GL_APIENTRY FakeGetString(GLenum name) {
    return name == GL_VERSION ? reinterpret_cast<const GLubyte *>(g_version) : nullptr;
}

void BRIMIR_GL_APIENTRY FakeGetIntegerv(GLenum pname, GLint *data) {
    if (pname == GL_CONTEXT_PROFILE_MASK) {
        *data = g_profileMask;
    }
}

void BRIMIR_GL_APIENTRY FakeGetInteger64v(GLenum pname, GLint64 *data) {
    if (pname == g_overrideLimit) {
        *data = g_overrideValue;
        return;
    }
    for (const auto &limit : kRequiredGlLimits) {
        if (pname == limit.pname) {
            *data = limit.minimum;
            return;
        }
    }
}

GlFunctions FakeGl() {
    GlFunctions gl;
    gl.glGetString = FakeGetString;
    gl.glGetIntegerv = FakeGetIntegerv;
    gl.glGetInteger64v = FakeGetInteger64v;
    return gl;
}

} // namespace

TEST_CASE("GL context: a headless 4.3 core context loads every function", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    INFO("GL_VERSION " << GlString(gl, GL_VERSION));
    INFO("GL_RENDERER " << GlString(gl, GL_RENDERER));
#define BRIMIR_GL_CHECK_LOADED(type, name, tier) CHECK(gl.name != nullptr);
    BRIMIR_GL_FUNCTIONS(BRIMIR_GL_CHECK_LOADED)
#undef BRIMIR_GL_CHECK_LOADED
    CHECK(UnmetGlRequirement(gl).empty());

    CHECK(GlContextCurrent());
    context->ReleaseCurrent();
    CHECK_FALSE(GlContextCurrent());
    REQUIRE(context->MakeCurrent());
    CHECK(GlContextCurrent());

    CloseAndCheckGlErrors(context);
    // The destructor released the context.
    CHECK_FALSE(GlContextCurrent());
}

// What the GL back half compares to delete its objects only on their own context.
TEST_CASE("GL context: the current context's handle tells two contexts apart", "[gl]") {
    auto context = OpenGlContext();
    void *const first = GlCurrentContextHandle();
    CHECK(first != nullptr);
    {
        // Current from its creation on
        std::string reason;
        auto second = HeadlessGlContext::Create(reason);
        INFO(reason);
        REQUIRE(second != nullptr);
        void *const handle = GlCurrentContextHandle();
        CHECK(handle != nullptr);
        CHECK(handle != first);
        CHECK(second->IsCurrent());
        CHECK_FALSE(context->IsCurrent());
        second->ReleaseCurrent();
        CHECK(GlCurrentContextHandle() == nullptr);
        CHECK_FALSE(second->IsCurrent());
        CHECK_FALSE(context->IsCurrent());
    }
    REQUIRE(context->MakeCurrent());
    CHECK(GlCurrentContextHandle() == first);
    CHECK(context->IsCurrent());
    CloseAndCheckGlErrors(context);
}

namespace {

// While alive, the platform's symbols are left out of the probe (a frontend that loads its GL library privately); at
// the end they are back and no get_proc_address is set.
struct HiddenPlatformProbe {
    HiddenPlatformProbe() {
        HidePlatformGlProbeForTest(true);
    }
    ~HiddenPlatformProbe() {
        SetGlContextProbeProcAddress(nullptr);
        HidePlatformGlProbeForTest(false);
    }
    HiddenPlatformProbe(const HiddenPlatformProbe &) = delete;
    HiddenPlatformProbe &operator=(const HiddenPlatformProbe &) = delete;
};

// A frontend's get_proc_address answering the context queries with fakes: an EGL one that finds no context, and a GLX
// one (counted) that answers a handle, as a dispatch stub of another API might answer anything.
int g_fakeGlxQueries = 0;

void *BRIMIR_GL_APIENTRY FakeEglGetCurrentContext() {
    return nullptr;
}

void *BRIMIR_GL_APIENTRY FakeGlxGetCurrentContext() {
    ++g_fakeGlxQueries;
    return &g_fakeGlxQueries;
}

void *FakeEglAndGlxQueries(const char *name) {
    if (std::strcmp(name, "eglGetCurrentContext") == 0) {
        return reinterpret_cast<void *>(&FakeEglGetCurrentContext);
    }
    if (std::strcmp(name, "glXGetCurrentContext") == 0) {
        return reinterpret_cast<void *>(&FakeGlxGetCurrentContext);
    }
    return nullptr;
}

void *FakeGlxQuery(const char *name) {
    return std::strcmp(name, "glXGetCurrentContext") == 0 ? reinterpret_cast<void *>(&FakeGlxGetCurrentContext)
                                                           : nullptr;
}

} // namespace

// Decision 22 of stage 3: a frontend that loads its GL library privately leaves the platform's symbols out of the
// process's global scope; its get_proc_address then gives the same functions. They answer the context current at each
// call, not the one current when they were set; only the first one the getter answers is asked (fakes).
TEST_CASE("GL context probe: the frontend's get_proc_address identifies the context when the platform symbol is hidden",
          "[gl]") {
    auto context = OpenGlContext();
    const GlContextId unhidden = CurrentGlContextId();
    REQUIRE(unhidden.handle != nullptr);
    CHECK(unhidden.thread == std::this_thread::get_id());
    {
        HiddenPlatformProbe hidden;
        CHECK(CurrentGlContextId().handle == nullptr);
        CHECK(GlCurrentContextHandle() == nullptr);
        CHECK_FALSE(IsCurrentGlContext(unhidden));

        SetGlContextProbeProcAddress(context->ProcAddress());
        CHECK(CurrentGlContextId().handle == unhidden.handle);
        CHECK(IsCurrentGlContext(unhidden));
        context->ReleaseCurrent();
        CHECK(CurrentGlContextId().handle == nullptr);
        CHECK_FALSE(IsCurrentGlContext(unhidden));
        REQUIRE(context->MakeCurrent());
        CHECK(CurrentGlContextId().handle == unhidden.handle);

        SetGlContextProbeProcAddress(nullptr);
        CHECK(CurrentGlContextId().handle == nullptr);

        // Only the first query the getter answers is ever asked, in the order EGL, GLX (WGL on Windows)
        g_fakeGlxQueries = 0;
        SetGlContextProbeProcAddress(FakeEglAndGlxQueries);
        CHECK(CurrentGlContextId().handle == nullptr);
        CHECK(g_fakeGlxQueries == 0);
        SetGlContextProbeProcAddress(FakeGlxQuery);
        CHECK(CurrentGlContextId().handle == &g_fakeGlxQueries);
        CHECK(g_fakeGlxQueries == 1);
    }
    CHECK(CurrentGlContextId().handle == unhidden.handle);
    CHECK_FALSE(IsCurrentGlContext(GlContextId{}));
    CloseAndCheckGlErrors(context);
}

// brimir_vkhost --opengl --no-validation: a context as a frontend's, without the debug flag (timing runs).
TEST_CASE("GL context: the debug flag is set by default and left out on request", "[gl]") {
    auto context = OpenGlContext();
    const auto flags = [](const HeadlessGlContext &c) {
        GLint value = 0;
        c.Gl().glGetIntegerv(GL_CONTEXT_FLAGS, &value);
        return value;
    };
    CHECK((flags(*context) & GL_CONTEXT_FLAG_DEBUG_BIT) != 0);
    {
        std::string reason;
        auto plain = HeadlessGlContext::Create(reason, false);
        INFO(reason);
        REQUIRE(plain != nullptr);
        CHECK((flags(*plain) & GL_CONTEXT_FLAG_DEBUG_BIT) == 0);
        plain->ReleaseCurrent();
    }
    REQUIRE(context->MakeCurrent());
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL context: a compute shader writes a storage buffer", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();

    static constexpr const char *kSource = R"(#version 430
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer Values {
    uint values[];
};
void main() {
    values[gl_GlobalInvocationID.x] = gl_GlobalInvocationID.x * 3u;
}
)";
    const GLuint shader = gl.glCreateShader(GL_COMPUTE_SHADER);
    gl.glShaderSource(shader, 1, &kSource, nullptr);
    gl.glCompileShader(shader);
    GLint status = GL_FALSE;
    gl.glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (status != GL_TRUE) {
        char log[1024] = {};
        gl.glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        FAIL("compile: " << log);
    }
    const GLuint program = gl.glCreateProgram();
    gl.glAttachShader(program, shader);
    gl.glLinkProgram(program);
    gl.glDeleteShader(shader);
    gl.glGetProgramiv(program, GL_LINK_STATUS, &status);
    if (status != GL_TRUE) {
        char log[1024] = {};
        gl.glGetProgramInfoLog(program, sizeof(log), nullptr, log);
        FAIL("link: " << log);
    }

    static constexpr uint32_t kCount = 256;
    const std::vector<uint32_t> initial(kCount, 0xDEADBEEFu);
    GLuint buffer = 0;
    gl.glGenBuffers(1, &buffer);
    gl.glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    gl.glBufferData(GL_SHADER_STORAGE_BUFFER, kCount * sizeof(uint32_t), initial.data(), GL_DYNAMIC_READ);
    gl.glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffer);

    gl.glUseProgram(program);
    gl.glDispatchCompute(kCount / 64, 1, 1);
    gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);

    const auto *values = static_cast<const uint32_t *>(
        gl.glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, kCount * sizeof(uint32_t), GL_MAP_READ_BIT));
    REQUIRE(values != nullptr);
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < kCount; ++i) {
        if (values[i] != i * 3u) {
            ++wrong;
            UNSCOPED_INFO("values[" << i << "] = " << values[i]);
        }
    }
    CHECK(wrong == 0);
    CHECK(gl.glUnmapBuffer(GL_SHADER_STORAGE_BUFFER) == GL_TRUE);

    gl.glUseProgram(0);
    gl.glDeleteProgram(program);
    gl.glDeleteBuffers(1, &buffer);
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL limits: an unmet minimum is named", "[gl-loader]") {
    const GlFunctions gl = FakeGl();

    SECTION("every requirement met") {
        CHECK(UnmetGlRequirement(gl).empty());
        // Mesa's and AMD's version strings: <major>.<minor>[.<release>] and vendor text after a space.
        g_version = "4.5 (Core Profile) Mesa 24.0.5-1ubuntu1";
        CHECK(UnmetGlRequirement(gl).empty());
        g_version = "4.6.0 Core Profile Context 25.10.1.251001";
        CHECK(UnmetGlRequirement(gl).empty());
    }
    SECTION("a limit below its minimum") {
        g_overrideLimit = GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS;
        g_overrideValue = 4;
        CHECK(UnmetGlRequirement(gl) == "GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS 4 < 7");
    }
    SECTION("7 combined output resources (GL 4.3 guarantees 8) are enough, 6 are not") {
        g_overrideLimit = GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES;
        g_overrideValue = 7;
        CHECK(UnmetGlRequirement(gl).empty());
        g_overrideValue = 6;
        CHECK(UnmetGlRequirement(gl) == "GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES 6 < 7");
    }
    SECTION("the storage block size is compared in 64 bits") {
        g_overrideLimit = GL_MAX_SHADER_STORAGE_BLOCK_SIZE;
        g_overrideValue = GLint64{1} << 32; // 4 GiB: 0 in 32 bits
        CHECK(UnmetGlRequirement(gl).empty());
        g_overrideValue = 4 << 20;
        CHECK(UnmetGlRequirement(gl) == "GL_MAX_SHADER_STORAGE_BLOCK_SIZE 4194304 < 5767168");
    }
    SECTION("a version below 4.3") {
        g_version = "4.1.0";
        CHECK(UnmetGlRequirement(gl) == "OpenGL 4.1 < 4.3");
    }
    SECTION("a compatibility-profile context") {
        g_profileMask = GL_CONTEXT_COMPATIBILITY_PROFILE_BIT;
        CHECK(UnmetGlRequirement(gl) == "not a core profile context");
    }

    g_version = "4.6.0";
    g_profileMask = GL_CONTEXT_CORE_PROFILE_BIT;
    g_overrideLimit = 0;
    g_overrideValue = 0;
}

TEST_CASE("GL limits: the internal resolution the storage block size allows", "[gl-loader]") {
    // The VDP2 composite at N x: 704N * 512N uints (5.5, 12.375 and 22 MiB at 2x, 3x and 4x).
    CHECK(MaxInternalScaleForBlockSize(5767167) == 1);
    CHECK(MaxInternalScaleForBlockSize(5767168) == 2);
    CHECK(MaxInternalScaleForBlockSize(12976127) == 2);
    CHECK(MaxInternalScaleForBlockSize(12976128) == 3);
    CHECK(MaxInternalScaleForBlockSize(23068671) == 3);
    CHECK(MaxInternalScaleForBlockSize(23068672) == 4);
    CHECK(MaxInternalScaleForBlockSize(GLint64{1} << 32) == 4);

    // GL 4.3's guaranteed 16 MiB
    const GlFunctions gl = FakeGl();
    g_overrideLimit = GL_MAX_SHADER_STORAGE_BLOCK_SIZE;
    g_overrideValue = 16 << 20;
    CHECK(GlMaxInternalScale(gl) == 3);
    g_overrideLimit = 0;
    g_overrideValue = 0;
}
