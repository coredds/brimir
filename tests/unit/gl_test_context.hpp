// Headless GL 4.3 core context for [gl] tests, with debug output on: SKIP when the machine has no such context (FAIL
// instead with BRIMIR_REQUIRE_GL=1, the gl-llvmpipe CI job and the maintainer's machine).
#pragma once

#include "catch_amalgamated.hpp"

#include <gpu/gl/gl_context_probe.hpp>
#include <gpu/gl/headless_gl_context.hpp>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace brimir::test {

inline bool RequireGl() {
    const char *env = std::getenv("BRIMIR_REQUIRE_GL");
    return env && std::strcmp(env, "1") == 0;
}

// What the debug output of the open context reported: errors (GL_DEBUG_TYPE_ERROR) are counted, those of the shader
// compiler (a failed compile, which some drivers report there too) apart, and every message above notification severity
// is kept for the test's log.
struct GlDebugLog {
    std::mutex mutex;
    uint32_t errors = 0;
    uint32_t compilerErrors = 0;
    std::vector<std::string> messages;
};

inline GlDebugLog &DebugLog() {
    static GlDebugLog log;
    return log;
}

inline void BRIMIR_GL_APIENTRY RecordGlDebugMessage(GLenum source, GLenum type, GLuint id, GLenum severity,
                                                     GLsizei length, const GLchar *message, const void *userParam) {
    (void)length;
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION) {
        return;
    }
    auto &log = *static_cast<GlDebugLog *>(const_cast<void *>(userParam));
    std::lock_guard lock{log.mutex};
    if (type == GL_DEBUG_TYPE_ERROR) {
        ++(source == GL_DEBUG_SOURCE_SHADER_COMPILER ? log.compilerErrors : log.errors);
    }
    log.messages.push_back((type == GL_DEBUG_TYPE_ERROR ? "error " : "message ") + std::to_string(id) + ": " +
                           message);
}

// A current context whose debug output reports synchronously into DebugLog() (cleared here).
inline std::unique_ptr<gpu::gl::HeadlessGlContext> OpenGlContext() {
    std::string reason;
    auto context = gpu::gl::HeadlessGlContext::Create(reason);
    if (!context) {
        if (RequireGl()) {
            FAIL("no OpenGL 4.3 core context: " << reason);
        }
        SKIP("no OpenGL 4.3 core context: " << reason);
    }
    const gpu::gl::GlFunctions &gl = context->Gl();
    GLint flags = 0;
    gl.glGetIntegerv(GL_CONTEXT_FLAGS, &flags);
    if (RequireGl() && (flags & GL_CONTEXT_FLAG_DEBUG_BIT) == 0) {
        FAIL("the OpenGL context is not a debug context");
    }
    {
        GlDebugLog &log = DebugLog();
        std::lock_guard lock{log.mutex};
        log.errors = 0;
        log.compilerErrors = 0;
        log.messages.clear();
    }
    gl.glEnable(GL_DEBUG_OUTPUT);
    gl.glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    gl.glDebugMessageCallback(RecordGlDebugMessage, &DebugLog());
    return context;
}

// While alive, CurrentGlContextId finds no handle for any context (SetGlContextHandleForTest), as on a frontend whose
// context cannot be identified: the GL classes then identify theirs by the thread that created them (decision 22).
struct NullGlContextHandle {
    NullGlContextHandle() {
        gpu::gl::SetGlContextHandleForTest([]() -> void * { return nullptr; });
    }
    ~NullGlContextHandle() {
        gpu::gl::SetGlContextHandleForTest(nullptr);
    }
    NullGlContextHandle(const NullGlContextHandle &) = delete;
    NullGlContextHandle &operator=(const NullGlContextHandle &) = delete;
};

// The first `words` words of a composite buffer (a VDP2 back half's), once the GL finished its work: mapped for
// reading. Empty for buffer 0, no words, or a failed map. Needs the buffer's context current.
inline std::vector<uint32_t> ReadGlComposite(const gpu::gl::GlFunctions &gl, GLuint buffer, uint32_t words) {
    std::vector<uint32_t> out;
    if (buffer == 0 || words == 0) {
        return out;
    }
    gl.glFinish();
    // The compose shader wrote the buffer; the map reads it.
    gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    gl.glBindBuffer(GL_COPY_READ_BUFFER, buffer);
    const void *mapped =
        gl.glMapBufferRange(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(words) * 4, GL_MAP_READ_BIT);
    if (mapped != nullptr) {
        out.resize(words);
        std::memcpy(out.data(), mapped, size_t{words} * 4);
        gl.glUnmapBuffer(GL_COPY_READ_BUFFER);
    }
    gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
    return out;
}

// Finishes the context's work, destroys it, and checks that its debug output reported no error and glGetError has none.
// With compileErrorsExpected (a test of a failed compile), the shader compiler's errors are not counted.
inline void CloseAndCheckGlErrors(std::unique_ptr<gpu::gl::HeadlessGlContext> &context,
                                  bool compileErrorsExpected = false) {
    REQUIRE(context->MakeCurrent());
    const gpu::gl::GlFunctions &gl = context->Gl();
    gl.glFinish();
    const GLenum error = gl.glGetError();
    gl.glDebugMessageCallback(nullptr, nullptr);
    context.reset();
    GlDebugLog &log = DebugLog();
    std::lock_guard lock{log.mutex};
    for (const std::string &message : log.messages) {
        UNSCOPED_INFO(message);
    }
    CHECK(error == GL_NO_ERROR);
    CHECK(log.errors == 0);
    if (!compileErrorsExpected) {
        CHECK(log.compilerErrors == 0);
    }
}

} // namespace brimir::test
