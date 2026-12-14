#pragma once

// A compute program built from a generated GlProgramSource (src/gpu/shaders/generated_gl, decisions 1-3 of
// docs/superpowers/specs/2026-12-13-opengl-stage2-decisions.md): resources are bound by their Vulkan binding through
// the program's binding table (per program and per kind units, so a dispatch binds them again), and the push-constant
// block is set from the same bytes Vulkan pushes. Every call needs the program's context current.

#include "gl_functions.hpp"

#include "gpu/shaders/gl_program_source.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace brimir::gpu::gl {

// What a program needs of the context's limits: its storage buffers, images and textures (binding points and units,
// per kind), its output resources (storage buffers and images) and its workgroup size in invocations.
struct GlProgramUsage {
    uint32_t storageBuffers = 0;
    uint32_t images = 0;
    uint32_t textures = 0;
    uint32_t outputResources = 0;
    uint32_t invocations = 0;
};

constexpr GlProgramUsage UsageOf(const shaders::GlProgramSource &source) {
    GlProgramUsage usage;
    for (uint32_t i = 0; i < source.bindingCount; ++i) {
        switch (source.bindings[i].kind) {
        case shaders::GlResourceKind::StorageBuffer: ++usage.storageBuffers; break;
        case shaders::GlResourceKind::Image: ++usage.images; break;
        case shaders::GlResourceKind::Texture: ++usage.textures; break;
        }
    }
    usage.outputResources = usage.storageBuffers + usage.images;
    usage.invocations = source.localSize[0] * source.localSize[1] * source.localSize[2];
    return usage;
}

// The largest need of each kind over `programs`.
template <typename Programs>
constexpr GlProgramUsage MaxUsage(const Programs &programs) {
    GlProgramUsage most;
    for (const shaders::GlProgramSource *source : programs) {
        const GlProgramUsage usage = UsageOf(*source);
        most.storageBuffers = std::max(most.storageBuffers, usage.storageBuffers);
        most.images = std::max(most.images, usage.images);
        most.textures = std::max(most.textures, usage.textures);
        most.outputResources = std::max(most.outputResources, usage.outputResources);
        most.invocations = std::max(most.invocations, usage.invocations);
    }
    return most;
}

class GlProgram {
public:
    // The largest push-constant block: Vulkan's guaranteed maxPushConstantsSize (128 bytes).
    static constexpr uint32_t kMaxPushVec4Count = 8;

    // Compiles the source's chunks as one compute shader and links it. Null on failure, with `error` as
    // "<name>: compile failed: <info log>" or "<name>: link failed: <info log>". The program keeps `gl` and `source`.
    static std::unique_ptr<GlProgram> Create(const GlFunctions &gl, const shaders::GlProgramSource &source,
                                             std::string &error);

    // Deletes the program (its context must be current), unless it was abandoned.
    ~GlProgram();
    // Forgets the program without a GL call (its context is lost, or not current): the destructor then makes none, and
    // nothing else may be called.
    void Abandon() { m_program = 0; }
    GlProgram(const GlProgram &) = delete;
    GlProgram &operator=(const GlProgram &) = delete;

    void Use() const;
    // The storage buffer at `vulkanBinding`: [offset, offset + size) of `buffer` (glBindBufferRange), the whole buffer
    // for size 0 (glBindBufferBase). The caller keeps `offset` a multiple of the context's
    // GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT (at most 256), or glBindBufferRange fails with GL_INVALID_VALUE.
    void BindStorageBuffer(uint32_t vulkanBinding, GLuint buffer, GLintptr offset, GLsizeiptr size) const;
    // The image at `vulkanBinding` (glBindImageTexture at its unit; `format` is the shader's declared format).
    void BindImage(uint32_t vulkanBinding, GLuint texture, GLint layer, GLboolean layered, GLenum access,
                   GLenum format) const;
    // The sampled texture at `vulkanBinding` on its texture unit (leaves that unit active). Integer textures read with
    // texelFetch must have NEAREST min and mag filters, or they are incomplete.
    void BindTexture(uint32_t vulkanBinding, GLuint texture, GLenum target) const;
    // The push-constant block's bytes (bytes <= 16 * pushVec4Count), zero-padded to the push array.
    void SetPush(const void *data, size_t bytes) const;

    GLuint Handle() const { return m_program; }
    const shaders::GlProgramSource &Source() const { return m_source; }
    // Wall time of the compile and link.
    double CompileSeconds() const { return m_compileSeconds; }
    // The compile and link info logs of a successful build (empty when the driver had nothing to say), for the caller
    // to log.
    std::string Log() const { return m_log; }

private:
    GlProgram(const GlFunctions &gl, const shaders::GlProgramSource &source, GLuint program);

    // The table entry of `vulkanBinding`, null (and an assert) when it is not one of `kind`.
    const shaders::GlBinding *Find(uint32_t vulkanBinding, shaders::GlResourceKind kind) const;

    const GlFunctions &m_gl;
    const shaders::GlProgramSource &m_source;
    GLuint m_program = 0;
    GLint m_pushLocation = -1;
    double m_compileSeconds = 0.0;
    std::string m_log;
};

} // namespace brimir::gpu::gl
