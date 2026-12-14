#include "gl_program.hpp"

#include <array>
#include <cassert>
#include <chrono>
#include <cstring>

namespace brimir::gpu::gl {

namespace {

// A shader's or program's info log without the trailing NUL and newlines.
template <typename GetIv, typename GetLog>
std::string InfoLog(GLuint object, GetIv getIv, GetLog getLog) {
    GLint length = 0;
    getIv(object, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1) {
        return {};
    }
    std::string log(static_cast<size_t>(length), '\0');
    GLsizei written = 0;
    getLog(object, length, &written, log.data());
    log.resize(static_cast<size_t>(std::max<GLsizei>(written, 0)));
    while (!log.empty() && (log.back() == '\n' || log.back() == '\r' || log.back() == '\0')) {
        log.pop_back();
    }
    return log;
}

} // namespace

std::unique_ptr<GlProgram> GlProgram::Create(const GlFunctions &gl, const shaders::GlProgramSource &source,
                                             std::string &error) {
    const std::string name = source.name != nullptr ? source.name : "(unnamed)";
    if (source.pushVec4Count > kMaxPushVec4Count) {
        error = name + ": a push array of " + std::to_string(source.pushVec4Count) + " uvec4, above " +
                std::to_string(kMaxPushVec4Count);
        return nullptr;
    }

    const auto start = std::chrono::steady_clock::now();
    const GLuint shader = gl.glCreateShader(GL_COMPUTE_SHADER);
    if (shader == 0) {
        error = name + ": glCreateShader failed";
        return nullptr;
    }
    gl.glShaderSource(shader, static_cast<GLsizei>(source.chunkCount), source.chunks, nullptr);
    gl.glCompileShader(shader);
    GLint status = GL_FALSE;
    gl.glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    const std::string compileLog = InfoLog(shader, gl.glGetShaderiv, gl.glGetShaderInfoLog);
    if (status != GL_TRUE) {
        gl.glDeleteShader(shader);
        error = name + ": compile failed: " + compileLog;
        return nullptr;
    }

    const GLuint program = gl.glCreateProgram();
    if (program == 0) {
        gl.glDeleteShader(shader);
        error = name + ": glCreateProgram failed";
        return nullptr;
    }
    gl.glAttachShader(program, shader);
    gl.glLinkProgram(program);
    // Flagged for deletion; freed with the program.
    gl.glDeleteShader(shader);
    gl.glGetProgramiv(program, GL_LINK_STATUS, &status);
    const std::string linkLog = InfoLog(program, gl.glGetProgramiv, gl.glGetProgramInfoLog);
    if (status != GL_TRUE) {
        gl.glDeleteProgram(program);
        error = name + ": link failed: " + linkLog;
        return nullptr;
    }
    const auto end = std::chrono::steady_clock::now();

    std::unique_ptr<GlProgram> result(new GlProgram(gl, source, program));
    result->m_compileSeconds = std::chrono::duration<double>(end - start).count();
    if (!compileLog.empty()) {
        result->m_log = "compile: " + compileLog;
    }
    if (!linkLog.empty()) {
        result->m_log += (result->m_log.empty() ? "link: " : "\nlink: ") + linkLog;
    }
    // -1 when the program has no push block, or the driver dropped an unused one: glProgramUniform* ignores it.
    if (source.pushName != nullptr) {
        result->m_pushLocation = gl.glGetUniformLocation(program, source.pushName);
    }
    gl.glObjectLabel(GL_PROGRAM, program, -1, name.c_str());
    return result;
}

GlProgram::GlProgram(const GlFunctions &gl, const shaders::GlProgramSource &source, GLuint program)
    : m_gl(gl), m_source(source), m_program(program) {}

GlProgram::~GlProgram() {
    if (m_program != 0) {
        m_gl.glDeleteProgram(m_program);
    }
}

void GlProgram::Use() const {
    m_gl.glUseProgram(m_program);
}

const shaders::GlBinding *GlProgram::Find(uint32_t vulkanBinding, shaders::GlResourceKind kind) const {
    for (uint32_t i = 0; i < m_source.bindingCount; ++i) {
        const shaders::GlBinding &binding = m_source.bindings[i];
        if (binding.vulkanBinding == vulkanBinding) {
            assert(binding.kind == kind && "the Vulkan binding is another kind of resource in this program");
            return binding.kind == kind ? &binding : nullptr;
        }
    }
    assert(false && "the Vulkan binding is not in this program's binding table");
    return nullptr;
}

void GlProgram::BindStorageBuffer(uint32_t vulkanBinding, GLuint buffer, GLintptr offset, GLsizeiptr size) const {
    const shaders::GlBinding *binding = Find(vulkanBinding, shaders::GlResourceKind::StorageBuffer);
    if (binding == nullptr) {
        return;
    }
    if (size == 0) {
        m_gl.glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding->unit, buffer);
    } else {
        m_gl.glBindBufferRange(GL_SHADER_STORAGE_BUFFER, binding->unit, buffer, offset, size);
    }
}

void GlProgram::BindImage(uint32_t vulkanBinding, GLuint texture, GLint layer, GLboolean layered, GLenum access,
                          GLenum format) const {
    const shaders::GlBinding *binding = Find(vulkanBinding, shaders::GlResourceKind::Image);
    if (binding == nullptr) {
        return;
    }
    m_gl.glBindImageTexture(binding->unit, texture, 0, layered, layer, access, format);
}

void GlProgram::BindTexture(uint32_t vulkanBinding, GLuint texture, GLenum target) const {
    const shaders::GlBinding *binding = Find(vulkanBinding, shaders::GlResourceKind::Texture);
    if (binding == nullptr) {
        return;
    }
    m_gl.glActiveTexture(GL_TEXTURE0 + binding->unit);
    m_gl.glBindTexture(target, texture);
}

void GlProgram::SetPush(const void *data, size_t bytes) const {
    assert(m_source.pushVec4Count > 0 && "the program has no push-constant block");
    assert(bytes <= size_t{16} * m_source.pushVec4Count && "larger than the program's push-constant block");
    if (m_source.pushVec4Count == 0 || bytes > size_t{16} * m_source.pushVec4Count) {
        return;
    }
    std::array<GLuint, 4 * kMaxPushVec4Count> words{};
    if (bytes != 0) { // `data` may be null then
        std::memcpy(words.data(), data, bytes);
    }
    m_gl.glProgramUniform4uiv(m_program, m_pushLocation, static_cast<GLsizei>(m_source.pushVec4Count), words.data());
}

} // namespace brimir::gpu::gl
