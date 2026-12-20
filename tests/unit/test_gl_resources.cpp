// The GL helpers the back halves, the frame output and the libretro output share (gpu/gl/gl_resources.hpp) on a
// headless context ([gl]: SKIP without one, FAIL with BRIMIR_REQUIRE_GL=1; any GL error fails): the error flags taken
// (through gl_counting_table.hpp's faulting table, and a table whose glGetError never answers GL_NO_ERROR), the
// allocations (one call each), their out-of-memory check and the name spans' check, and the end on the own context.
#include "catch_amalgamated.hpp"

#include "gl_counting_table.hpp"
#include "gl_test_context.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_resources.hpp>

#include <array>
#include <span>
#include <string>
#include <vector>

using brimir::gpu::gl::AllocateGlStorage;
using brimir::gpu::gl::CurrentGlContextId;
using brimir::gpu::gl::DeleteOnOwnContext;
using brimir::gpu::gl::GlBufferSpec;
using brimir::gpu::gl::GlContextId;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlTextureSpec;
using brimir::gpu::gl::kMaxGlErrorFlags;
using brimir::gpu::gl::LogGl;
using brimir::gpu::gl::TakeGlErrors;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::CountingTable;
using brimir::test::FaultingTable;
using brimir::test::g_faults;
using brimir::test::g_glCalls;
using brimir::test::OpenGlContext;

namespace {

// A lost context's glGetError: never GL_NO_ERROR.
GLenum BRIMIR_GL_APIENTRY AlwaysInvalidOperation() {
    ++g_glCalls;
    return GL_INVALID_OPERATION;
}

} // namespace

TEST_CASE("GL resources: TakeGlErrors takes the flags, at most 16, and names them", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    {
        const GlFunctions faulting = FaultingTable(gl);
        std::string flags;
        g_faults.error = GL_OUT_OF_MEMORY;
        CHECK(TakeGlErrors(faulting, &flags));
        CHECK(flags == "0x0505");

        flags.clear();
        g_faults.error = GL_OUT_OF_MEMORY;
        CHECK(TakeGlErrors(faulting, &flags, false));
        CHECK(flags.empty());

        g_faults.error = GL_OUT_OF_MEMORY;
        CHECK(TakeGlErrors(faulting));

        // A flag set the way a frontend's stray call would (debug output off: not one of the core's errors)
        gl.glDisable(GL_DEBUG_OUTPUT);
        gl.glEnable(0); // GL_INVALID_ENUM
        gl.glEnable(GL_DEBUG_OUTPUT);
        CHECK_FALSE(TakeGlErrors(faulting, &flags));
        CHECK(flags == "0x0500");
        CHECK(gl.glGetError() == GL_NO_ERROR); // taken

        // Two flags, space-separated, the first appended to what `flags` holds
        g_faults.error = GL_OUT_OF_MEMORY;
        gl.glDisable(GL_DEBUG_OUTPUT);
        gl.glEnable(0);
        gl.glEnable(GL_DEBUG_OUTPUT);
        CHECK(TakeGlErrors(faulting, &flags));
        CHECK(flags == "0x0500 0x0505 0x0500");

        GlFunctions lost = CountingTable(gl);
        lost.glGetError = AlwaysInvalidOperation;
        flags.clear();
        g_glCalls = 0;
        CHECK_FALSE(TakeGlErrors(lost, &flags));
        CHECK(g_glCalls == kMaxGlErrorFlags);
        CHECK(kMaxGlErrorFlags == 16);
        std::string expected = "0x0502";
        for (int i = 1; i < kMaxGlErrorFlags; ++i) {
            expected += " 0x0502";
        }
        CHECK(flags == expected);
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL resources: AllocateGlStorage allocates every name, checks once and reports out of memory", "[gl]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    // Not in the loader's list (the classes never ask)
    const auto isBuffer = reinterpret_cast<PFNGLISBUFFERPROC>(context->ProcAddress()("glIsBuffer"));
    const auto isTexture = reinterpret_cast<PFNGLISTEXTUREPROC>(context->ProcAddress()("glIsTexture"));
    const auto bufferParameter =
        reinterpret_cast<PFNGLGETBUFFERPARAMETERI64VPROC>(context->ProcAddress()("glGetBufferParameteri64v"));
    REQUIRE(isBuffer != nullptr);
    REQUIRE(isTexture != nullptr);
    REQUIRE(bufferParameter != nullptr);

    const std::array<GlBufferSpec, 2> buffers{{{65536, GL_DYNAMIC_COPY}, {0, GL_DYNAMIC_COPY}}};
    const std::array<GlTextureSpec, 2> textures{{
        {GL_TEXTURE_2D, GL_R32UI, 64, 64, 1},
        {GL_TEXTURE_2D_ARRAY, GL_RGBA8UI, 64, 64, 2},
    }};
    auto textureParameter = [&](const GlTextureSpec &spec, GLuint texture, GLenum name) {
        GLint value = -1;
        gl.glBindTexture(spec.target, texture);
        gl.glGetTexParameteriv(spec.target, name, &value);
        gl.glBindTexture(spec.target, 0);
        return value;
    };
    auto bound = [&](GLenum binding) {
        GLint value = -1;
        gl.glGetIntegerv(binding, &value);
        return value;
    };

    SECTION("allocated") {
        std::array<GLuint, 2> bufferNames{};
        std::array<GLuint, 2> textureNames{};
        const GlFunctions faulting = FaultingTable(gl);
        bool outOfMemory = true;
        CHECK(AllocateGlStorage(faulting, buffers, bufferNames, textures, textureNames, &outOfMemory).empty());
        CHECK_FALSE(outOfMemory);
        // One call each, for every name
        CHECK(g_faults.genBuffersCalls == 1);
        CHECK(g_faults.genTexturesCalls == 1);
        CHECK(g_faults.buffers.size() == 2);
        CHECK(g_faults.textures.size() == 2);
        for (const GLuint buffer : bufferNames) {
            CHECK(buffer != 0);
            CHECK(isBuffer(buffer));
        }
        GLint64 size = -1;
        gl.glBindBuffer(GL_COPY_READ_BUFFER, bufferNames[0]);
        bufferParameter(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &size);
        CHECK(size == 65536);
        gl.glBindBuffer(GL_COPY_READ_BUFFER, bufferNames[1]);
        bufferParameter(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &size);
        CHECK(size == 0);
        gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
        for (size_t t = 0; t < textures.size(); ++t) {
            INFO("texture " << t);
            CHECK(textureNames[t] != 0);
            CHECK(isTexture(textureNames[t]));
            CHECK(textureParameter(textures[t], textureNames[t], GL_TEXTURE_MIN_FILTER) == GL_NEAREST);
            CHECK(textureParameter(textures[t], textureNames[t], GL_TEXTURE_MAG_FILTER) == GL_NEAREST);
            CHECK(textureParameter(textures[t], textureNames[t], GL_TEXTURE_MAX_LEVEL) == 0);
            CHECK(textureParameter(textures[t], textureNames[t], GL_TEXTURE_IMMUTABLE_FORMAT) == GL_TRUE);
        }
        CHECK(bound(GL_COPY_WRITE_BUFFER_BINDING) == 0);
        gl.glDeleteBuffers(2, bufferNames.data());
        gl.glDeleteTextures(2, textureNames.data());
    }
    SECTION("out of memory") {
        std::array<GLuint, 2> bufferNames{};
        std::array<GLuint, 2> textureNames{};
        const GlFunctions faulting = FaultingTable(gl);
        g_faults.texStorage2DOutOfMemory = true;
        bool outOfMemory = false;
        CHECK(AllocateGlStorage(faulting, buffers, bufferNames, textures, textureNames, &outOfMemory) ==
              "GL_OUT_OF_MEMORY");
        g_faults.texStorage2DOutOfMemory = false;
        CHECK(outOfMemory);
        CHECK(gl.glGetError() == GL_NO_ERROR); // taken
        CHECK(bound(GL_COPY_WRITE_BUFFER_BINDING) == 0);
        CHECK(bound(GL_TEXTURE_BINDING_2D) == 0);
        CHECK(bound(GL_TEXTURE_BINDING_2D_ARRAY) == 0);
        // The names made stay for the caller's delete
        for (const GLuint name : bufferNames) {
            CHECK(name != 0);
        }
        for (const GLuint name : textureNames) {
            CHECK(name != 0);
        }
        gl.glDeleteBuffers(2, bufferNames.data());
        gl.glDeleteTextures(2, textureNames.data());
        for (const GLuint name : bufferNames) {
            CHECK_FALSE(isBuffer(name));
        }
        for (const GLuint name : textureNames) {
            CHECK_FALSE(isTexture(name));
        }
    }
    // A caller's mistake a release build would otherwise read past: refused before any GL call
    SECTION("name spans shorter than the specs") {
        std::array<GLuint, 2> names{};
        const GlFunctions counting = CountingTable(gl);
        bool outOfMemory = true;
        g_glCalls = 0;
        CHECK(AllocateGlStorage(counting, buffers, std::span(names).first(1), {}, {}, &outOfMemory) ==
              "name spans shorter than the specs");
        CHECK_FALSE(outOfMemory);
        CHECK(AllocateGlStorage(counting, {}, {}, textures, std::span(names).first(1)) ==
              "name spans shorter than the specs");
        CHECK(g_glCalls == 0);
        CHECK(names == std::array<GLuint, 2>{});
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL resources: DeleteOnOwnContext deletes on its own context, else logs and forgets", "[gl]") {
    auto context = OpenGlContext();
    {
        std::vector<std::string> lines;
        const auto sink = [&](const std::string &line) { lines.push_back(line); };

        CHECK(DeleteOnOwnContext(CurrentGlContextId(), sink, "The owner"));
        CHECK(lines.empty());

        CHECK_FALSE(DeleteOnOwnContext(GlContextId{}, sink, "The owner"));
        REQUIRE(lines.size() == 1);
        CHECK(lines[0] == "The owner destroyed while another GL context is current; its objects are left to their own "
                          "context's destruction");

        const GlContextId ours = CurrentGlContextId();
        context->ReleaseCurrent();
        CHECK_FALSE(DeleteOnOwnContext(ours, sink, "The owner"));
        REQUIRE(context->MakeCurrent());
        REQUIRE(lines.size() == 2);
        CHECK(lines[1] == "The owner destroyed without a current GL context; its objects are left to the context's "
                          "destruction");

        LogGl(sink, "a line");
        REQUIRE(lines.size() == 3);
        CHECK(lines[2] == "a line");
    }
    CloseAndCheckGlErrors(context);
}
