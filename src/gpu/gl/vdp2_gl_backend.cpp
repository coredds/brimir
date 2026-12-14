#include "vdp2_gl_backend.hpp"

#include "gl_context_probe.hpp"

#include "gpu/shaders/generated_gl/vdp2_compose.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_nbg_fetch.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_bgs.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_sprite.glsl.h"
#include "gpu/vdp2/vdp2_bindings.hpp"

#include <algorithm>
#include <cstdio>

namespace brimir::gpu::gl {

using namespace vdp2;

namespace {

struct TextureDesc {
    const char *name;
    GLenum target; // GL_TEXTURE_2D_ARRAY, or GL_TEXTURE_2D (one layer)
    GLenum format;
    GLsizei width, height, layers;
};

// In Texture order.
constexpr std::array<TextureDesc, Vdp2GlBackend::kTextureCount> kTextures{{
    {"sprite layers", GL_TEXTURE_2D_ARRAY, GL_RGBA8UI, kMaxResH, kMaxResV, kSpriteLayerImageLayers},
    {"sprite attributes", GL_TEXTURE_2D_ARRAY, GL_R32UI, kMaxResH, kMaxResV, kSpriteAttrImageLayers},
    {"RBG line colours", GL_TEXTURE_2D_ARRAY, GL_RGBA8UI, kRBGLineColorWidth, kMaxResV, kRBGLineColorLayers},
    {"colour calculation window", GL_TEXTURE_2D, GL_R32UI, kMaxResH, kMaxResV, 1},
    {"background layers", GL_TEXTURE_2D_ARRAY, GL_RGBA8UI, ScaledResH(1), ScaledResV(1), kBGLayerImageLayers},
}};

// glGetError flags to read at most after the creation (a lost context may keep answering one).
constexpr int kMaxErrorFlags = 16;

} // namespace

Vdp2GlBackend::Vdp2GlBackend(const GlFunctions &gl, std::function<void(const std::string &)> log)
    : m_gl(gl), m_log(std::move(log)) {
    m_error = Init();
    if (!m_error.empty()) {
        Log("OpenGL VDP2 back half: " + m_error);
        Destroy();
    }
}

Vdp2GlBackend::~Vdp2GlBackend() {
    if (!HoldsObjects()) {
        return;
    }
    if (GlContextCurrent()) {
        Destroy();
        return;
    }
    // Deleting needs the context (unload after a context loss, a renderer destroyed at deinit): left to its
    // destruction, which frees them.
    Log("OpenGL VDP2 back half destroyed without a current GL context; its objects are left to the context's "
        "destruction");
    Abandon();
}

std::string Vdp2GlBackend::Init() {
    // Parameter snapshots are kParamSnapshotAlignment-aligned within the arena, placed at a multiple of this, so every
    // snapshot offset is a valid glBindBufferRange offset (the GL caps the alignment at 256).
    GLint alignment = 0;
    m_gl.glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &alignment);
    m_paramAlignment = std::max<uint32_t>(kParamSnapshotAlignment, static_cast<uint32_t>(std::max(alignment, 1)));

    const std::array<const shaders::GlProgramSource *, kProgramCount> sources{
        &shaders::kVdp2RenderSpriteGl, &shaders::kVdp2RenderBgsGl, &shaders::kVdp2ComposeGl,
        &shaders::kVdp2NbgFetchGl};
    for (uint32_t p = 0; p < kProgramCount; ++p) {
        std::string error;
        m_programs[p] = GlProgram::Create(m_gl, *sources[p], error);
        if (!m_programs[p]) {
            return error;
        }
    }

    // Buffers (the arena gets its storage from Record)
    constexpr std::array<GLsizeiptr, kBufferCount> kSizes{
        kVRAMBufferSize,
        kVDP2CRAMColorBufferSize,
        kVDP2CRAMRotCoeffBufferSize,
        sizeof(Vdp2FrameRecord::rotBases),
        sizeof(Vdp2FrameRecord::lnclBack),
        sizeof(Vdp2FrameRecord::nbgLines),
        kSpriteFBBufferSize,
        kNBGCharBufferSize,
        CompositeBufferSize(1),
        0,
    };
    static_assert(sizeof(Vdp2FrameRecord::rotBases) == kRotParamBaseCount * sizeof(VDP2RotParamBase));
    static_assert(sizeof(Vdp2FrameRecord::lnclBack) == kLnclBackCount * sizeof(uint32_t));
    static_assert(sizeof(Vdp2FrameRecord::nbgLines) == kNBGLineCount * sizeof(VDP2NBGLine));
    m_gl.glGenBuffers(kBufferCount, m_buffers.data());
    for (uint32_t b = 0; b < kBufferCount; ++b) {
        if (m_buffers[b] == 0) {
            return "glGenBuffers failed";
        }
        if (kSizes[b] != 0) {
            // GL_COPY_WRITE_BUFFER: no binding a pass uses
            m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
            m_gl.glBufferData(GL_COPY_WRITE_BUFFER, kSizes[b], nullptr, GL_DYNAMIC_COPY);
        }
    }
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);

    // Textures: integer formats read with texelFetch are complete only with NEAREST filters
    m_gl.glGenTextures(kTextureCount, m_textures.data());
    for (uint32_t t = 0; t < kTextureCount; ++t) {
        const TextureDesc &desc = kTextures[t];
        if (m_textures[t] == 0) {
            return "glGenTextures failed";
        }
        m_gl.glBindTexture(desc.target, m_textures[t]);
        if (desc.target == GL_TEXTURE_2D) {
            m_gl.glTexStorage2D(desc.target, 1, desc.format, desc.width, desc.height);
        } else {
            m_gl.glTexStorage3D(desc.target, 1, desc.format, desc.width, desc.height, desc.layers);
        }
        m_gl.glTexParameteri(desc.target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        m_gl.glTexParameteri(desc.target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        m_gl.glTexParameteri(desc.target, GL_TEXTURE_MAX_LEVEL, 0);
        m_gl.glBindTexture(desc.target, 0);
    }

    // The GL reports a failed allocation as an error flag (the others are not this back half's concern here).
    bool outOfMemory = false;
    for (int i = 0; i < kMaxErrorFlags; ++i) {
        const GLenum error = m_gl.glGetError();
        if (error == GL_NO_ERROR) {
            break;
        }
        outOfMemory = outOfMemory || error == GL_OUT_OF_MEMORY;
    }
    if (outOfMemory) {
        return "allocating the VDP2 buffers and textures failed (GL_OUT_OF_MEMORY)";
    }
    return {};
}

void Vdp2GlBackend::Destroy() {
    for (auto &program : m_programs) {
        program.reset();
    }
    m_gl.glDeleteBuffers(kBufferCount, m_buffers.data()); // names 0 are ignored
    m_buffers.fill(0);
    m_gl.glDeleteTextures(kTextureCount, m_textures.data());
    m_textures.fill(0);
}

void Vdp2GlBackend::Abandon() {
    for (auto &program : m_programs) {
        if (program) {
            program->Abandon();
            program.reset();
        }
    }
    m_buffers.fill(0);
    m_textures.fill(0);
    m_error = "abandoned (its GL context was lost)";
}

bool Vdp2GlBackend::HoldsObjects() const {
    return std::any_of(m_programs.begin(), m_programs.end(), [](const auto &program) { return program != nullptr; }) ||
           std::any_of(m_buffers.begin(), m_buffers.end(), [](GLuint buffer) { return buffer != 0; }) ||
           std::any_of(m_textures.begin(), m_textures.end(), [](GLuint texture) { return texture != 0; });
}

void Vdp2GlBackend::Log(const std::string &text) const {
    if (m_log) {
        m_log(text);
    } else {
        std::fprintf(stderr, "[opengl] %s\n", text.c_str());
    }
}

bool Vdp2GlBackend::Record(const vdp2::Vdp2FrameRecord &frame) {
    (void)frame;
    return false;
}

std::array<Vdp2GlBackend::TextureForTest, Vdp2GlBackend::kTextureCount> Vdp2GlBackend::TexturesForTest() const {
    std::array<TextureForTest, kTextureCount> textures{};
    for (uint32_t t = 0; t < kTextureCount; ++t) {
        textures[t] = {kTextures[t].name, kTextures[t].target, m_textures[t]};
    }
    return textures;
}

} // namespace brimir::gpu::gl
