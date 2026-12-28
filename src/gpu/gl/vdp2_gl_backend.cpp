#include "vdp2_gl_backend.hpp"

#include "gl_context_probe.hpp"
#include "gl_resources.hpp"

#include "gpu/shaders/generated_gl/vdp2_compose.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_compose_mesh.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_nbg_fetch.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_nbgs.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_nbgs_bitmap.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_nbgs_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_nbgs_nx_bitmap.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_nbgs_fx.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_rbgs.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_rbgs_bitmap.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_sprite.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_sprite_mixed.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_sprite_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_sprite_nx_mixed.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_rescale.glsl.h"
#include "gpu/vdp2/vdp2_bgs_passes.hpp"
#include "gpu/vdp2/vdp2_mesh_rows.hpp"
#include "gpu/vdp2/vdp2_bindings.hpp"

#include <algorithm>
#include <cassert>
#include <string>
#include <vector>

namespace brimir::gpu::gl {

using namespace vdp2;

namespace {

// In Texture order: GL_TEXTURE_2D_ARRAY, or GL_TEXTURE_2D (one layer). The background layers at 1x (BGLayersSpec).
constexpr std::array<GlTextureSpec, Vdp2GlBackend::kTextureCount> kTextures{{
    {GL_TEXTURE_2D_ARRAY, GL_RGBA8UI, kMaxResH, kMaxResV, kSpriteLayerImageLayers},
    {GL_TEXTURE_2D_ARRAY, GL_R32UI, kMaxResH, kMaxResV, kSpriteAttrImageLayers},
    {GL_TEXTURE_2D_ARRAY, GL_RGBA8UI, kRBGLineColorWidth, kMaxResV, kRBGLineColorLayers},
    {GL_TEXTURE_2D, GL_R32UI, kMaxResH, kMaxResV, 1},
    {GL_TEXTURE_2D_ARRAY, GL_RGBA8UI, ScaledResH(1), ScaledResV(1), kBGLayerImageLayers},
}};

// The background layer texture at internal resolution n.
constexpr GlTextureSpec BGLayersSpec(uint32_t n) {
    GlTextureSpec spec = kTextures.back();
    spec.width = static_cast<GLsizei>(ScaledResH(n));
    spec.height = static_cast<GLsizei>(ScaledResV(n));
    return spec;
}
// VDP1 upscaling: the N x sprite layer and attribute textures at internal resolution n (the native ones' formats)
constexpr std::array<GlTextureSpec, 2> SpriteNxSpecs(uint32_t n) {
    const auto width = static_cast<GLsizei>(ScaledResH(n)), height = static_cast<GLsizei>(ScaledResV(n));
    return {{{GL_TEXTURE_2D_ARRAY, GL_RGBA8UI, width, height, kSpriteLayerImageLayers},
             {GL_TEXTURE_2D_ARRAY, GL_R32UI, width, height, kSpriteAttrImageLayers}}};
}
constexpr std::array<const char *, Vdp2GlBackend::kTextureCount> kTextureNames{
    "sprite layers", "sprite attributes", "RBG line colours", "colour calculation window", "background layers"};

// The per-line arrays, at the start of the arena (the lines block of Vdp2VulkanBackend::Record)
constexpr GLsizeiptr kRotBasesBytes = sizeof(Vdp2FrameRecord::rotBases);
constexpr GLsizeiptr kLnclBackBytes = sizeof(Vdp2FrameRecord::lnclBack);
constexpr GLsizeiptr kNBGLinesBytes = sizeof(Vdp2FrameRecord::nbgLines);
constexpr GLsizeiptr kLinesBytes = kRotBasesBytes + kLnclBackBytes + kNBGLinesBytes;

// Start of each sprite slice in the framebuffer buffer (Ymir's layout: main, alt, mesh0, mesh1, each display FB 0/1).
constexpr std::array<GLintptr, 4> kSpriteSliceBase{0, 2 * kSpriteSliceSize, 4 * kSpriteSliceSize,
                                                   6 * kSpriteSliceSize};
static_assert(8 * kSpriteSliceSize == kSpriteFBBufferSize);

constexpr GLintptr AlignUp(GLintptr value, GLintptr alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

} // namespace

Vdp2GlBackend::Vdp2GlBackend(const GlFunctions &gl, std::function<void(const std::string &)> log, uint32_t scale,
                             uint32_t fallbackScale)
    : m_gl(gl), m_log(std::move(log)), m_context(CurrentGlContextId()) {
    m_error = Init(std::clamp<uint32_t>(scale, 1, kMaxRenderScale), fallbackScale);
    if (!m_error.empty()) {
        Log("OpenGL VDP2 back half: " + m_error);
        Destroy();
    }
}

Vdp2GlBackend::~Vdp2GlBackend() {
    if (!HoldsObjects()) {
        return;
    }
    if (DeleteOnOwnContext(m_context, m_log, "OpenGL VDP2 back half")) {
        Destroy();
    } else {
        Abandon();
    }
}

std::string Vdp2GlBackend::Init(uint32_t scale, uint32_t fallbackScale) {
    // Error flags left set before the creation are the caller's, not a failure of it: taken now, so the check after
    // the allocations sees only theirs.
    std::string stale;
    TakeGlErrors(m_gl, &stale);
    if (!stale.empty()) {
        Log("OpenGL VDP2 back half: GL error flags left set before its creation (" + stale + "), taken");
    }

    // Parameter snapshots are kParamSnapshotAlignment-aligned within the arena, placed at a multiple of this, so every
    // snapshot offset is a valid glBindBufferRange offset (the GL caps the alignment at 256).
    GLint alignment = 0;
    m_gl.glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &alignment);
    m_paramAlignment = std::max<uint32_t>(kParamSnapshotAlignment, static_cast<uint32_t>(std::max(alignment, 1)));

    const std::array<const shaders::GlProgramSource *, kProgramCount> sources{
        &shaders::kVdp2RenderSpriteGl, &shaders::kVdp2RenderNbgsGl, &shaders::kVdp2RenderNbgsFxGl,
        &shaders::kVdp2RenderRbgsGl,   &shaders::kVdp2ComposeGl,    &shaders::kVdp2NbgFetchGl,
        &shaders::kVdp2RescaleGl,      &shaders::kVdp2RenderSpriteNxGl,
        &shaders::kVdp2ComposeMeshGl,  &shaders::kVdp2RenderNbgsBitmapGl,
        &shaders::kVdp2RenderRbgsBitmapGl, &shaders::kVdp2RenderSpriteMixedGl,
        &shaders::kVdp2RenderSpriteNxMixedGl, &shaders::kVdp2RenderNbgsNxGl,
        &shaders::kVdp2RenderNbgsNxBitmapGl};
    for (uint32_t p = 0; p < kProgramCount; ++p) {
        std::string error;
        m_programs[p] = GlProgram::Create(m_gl, *sources[p], error);
        if (!m_programs[p]) {
            return error;
        }
    }

    // The native buffers (the arena gets its storage from Record) and textures
    constexpr std::array<GlBufferSpec, kComposite> kBuffers{{
        {kVRAMBufferSize, GL_DYNAMIC_COPY},
        {kVDP2CRAMColorBufferSize, GL_DYNAMIC_COPY},
        {kVDP2CRAMRotCoeffBufferSize, GL_DYNAMIC_COPY},
        {sizeof(Vdp2FrameRecord::rotBases), GL_DYNAMIC_COPY},
        {sizeof(Vdp2FrameRecord::lnclBack), GL_DYNAMIC_COPY},
        {sizeof(Vdp2FrameRecord::nbgLines), GL_DYNAMIC_COPY},
        {kSpriteFBBufferSize, GL_DYNAMIC_COPY},
        {kNBGCharBufferSize, GL_DYNAMIC_COPY},
        {0, GL_DYNAMIC_COPY},
    }};
    static_assert(sizeof(Vdp2FrameRecord::rotBases) == kRotParamBaseCount * sizeof(VDP2RotParamBase));
    static_assert(sizeof(Vdp2FrameRecord::lnclBack) == kLnclBackCount * sizeof(uint32_t));
    static_assert(sizeof(Vdp2FrameRecord::nbgLines) == kNBGLineCount * sizeof(VDP2NBGLine));
    bool outOfMemory = false;
    const std::string error =
        AllocateGlStorage(m_gl, kBuffers, std::span(m_buffers).first(kComposite), std::span(kTextures).first(kBGLayers),
                          std::span(m_textures).first(kBGLayers), &outOfMemory);
    if (outOfMemory) {
        return "allocating the VDP2 buffers and textures failed (GL_OUT_OF_MEMORY)";
    }
    if (!error.empty()) {
        return error;
    }

    // The background layers and the composite at the requested internal resolution, else the fallback, else 1: each
    // candidate allocated directly.
    std::vector<uint32_t> candidates{scale};
    if (fallbackScale > 1 && fallbackScale < scale) {
        candidates.push_back(fallbackScale);
    }
    if (scale > 1) {
        candidates.push_back(1);
    }
    std::string scaledError;
    for (size_t i = 0; i < candidates.size(); ++i) {
        scaledError = CreateScaledResources(candidates[i], m_textures[kBGLayers], m_buffers[kComposite]);
        if (scaledError.empty()) {
            m_scale = candidates[i];
            return {};
        }
        if (i + 1 < candidates.size()) {
            Log("VDP2 internal resolution " + std::to_string(candidates[i]) + "x: allocating " +
                std::to_string(ScaledResourceBytes(candidates[i]) >> 20) + " MiB failed (" + scaledError +
                "); trying " + std::to_string(candidates[i + 1]) + "x");
        }
    }
    return "allocating the VDP2 buffers and textures failed (" + scaledError + ")";
}

void Vdp2GlBackend::Destroy() {
    for (auto &program : m_programs) {
        program.reset();
    }
    m_gl.glDeleteBuffers(kBufferCount, m_buffers.data()); // names 0 are ignored
    m_buffers.fill(0);
    m_gl.glDeleteTextures(kTextureCount, m_textures.data());
    m_textures.fill(0);
    DestroySpriteNx();
    m_gl.glDeleteBuffers(1, &m_rescaleSource.composite);
    m_rescaleSource = {};
    m_pending.rescale = false;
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
    m_spriteNxTextures.fill(0);
    m_spriteSurfaceNx = 0;
    m_rescaleSource = {};
    m_pending.rescale = false;
    m_error = "abandoned (its GL context was lost)";
}

bool Vdp2GlBackend::HoldsObjects() const {
    return std::any_of(m_programs.begin(), m_programs.end(), [](const auto &program) { return program != nullptr; }) ||
           std::any_of(m_buffers.begin(), m_buffers.end(), [](GLuint buffer) { return buffer != 0; }) ||
           std::any_of(m_textures.begin(), m_textures.end(), [](GLuint texture) { return texture != 0; }) ||
           std::any_of(m_spriteNxTextures.begin(), m_spriteNxTextures.end(),
                       [](GLuint texture) { return texture != 0; }) ||
           m_rescaleSource.composite != 0;
}

uint64_t Vdp2GlBackend::ScaledResourceBytes(uint32_t n) {
    const uint64_t layerBytes = uint64_t{ScaledResH(n)} * ScaledResV(n) * 4 * kBGLayerImageLayers;
    return layerBytes + CompositeBufferSize(n);
}

std::string Vdp2GlBackend::CreateScaledResources(uint32_t n, GLuint &layers, GLuint &composite) {
    const std::array<GlBufferSpec, 1> buffer{{{static_cast<GLsizeiptr>(CompositeBufferSize(n)), GL_DYNAMIC_COPY}}};
    const std::array<GlTextureSpec, 1> texture{BGLayersSpec(n)};
    std::array<GLuint, 1> bufferName{}, textureName{};
    const std::string error = AllocateGlStorage(m_gl, buffer, bufferName, texture, textureName);
    if (!error.empty()) {
        m_gl.glDeleteBuffers(1, bufferName.data()); // names 0 are ignored
        m_gl.glDeleteTextures(1, textureName.data());
        layers = composite = 0;
        return error;
    }
    layers = textureName[0];
    composite = bufferName[0];
    return {};
}

bool Vdp2GlBackend::SetScale(uint32_t n) {
    if (!Ok() || n < 1 || n > kMaxRenderScale) {
        return false;
    }
    if (n == m_scale) {
        return true;
    }
    // Error flags left set before the change are the caller's, as at the creation (Init): taken now, so the check after
    // the allocations sees only theirs.
    std::string stale;
    TakeGlErrors(m_gl, &stale);
    if (!stale.empty()) {
        Log("OpenGL VDP2 back half: GL error flags left set before an internal resolution change (" + stale +
            "), taken");
    }
    // Nothing uses the old resources any more but work already issued, which keeps them (the GL deletes an object once
    // no work uses it). The N x sprite layers belong to the old scale: freed first. The old layers go next (the largest
    // allocation; a GPU short of memory can then still take a lower scale); the old composite stays for the rescale.
    DestroySpriteNx();
    m_gl.glDeleteTextures(1, &m_textures[kBGLayers]);
    m_textures[kBGLayers] = 0;
    GLuint layers = 0, composite = 0;
    const std::string error = CreateScaledResources(n, layers, composite);
    if (!error.empty()) {
        Log("VDP2 internal resolution " + std::to_string(n) + "x: allocating " +
            std::to_string(ScaledResourceBytes(n) >> 20) + " MiB failed (" + error + "); staying at " +
            std::to_string(m_scale) + "x");
        // The previous scale's layers again (they fitted before the attempt)
        const std::array<GlTextureSpec, 1> previous{BGLayersSpec(m_scale)};
        const std::string restoreError =
            AllocateGlStorage(m_gl, {}, {}, previous, std::span(m_textures).subspan(kBGLayers, 1));
        if (!restoreError.empty()) {
            m_gl.glDeleteTextures(1, &m_textures[kBGLayers]);
            m_textures[kBGLayers] = 0;
            m_error = "VDP2 internal resolution " + std::to_string(m_scale) + "x: its layers could not be allocated " +
                      "again (" + restoreError + ")";
            Log(m_error + "; the back half is unusable");
        }
        return false;
    }
    m_textures[kBGLayers] = layers;
    if (m_pending.rescale) {
        // The current composite was never written: keep rescaling from the composite of the last Record.
        m_gl.glDeleteBuffers(1, &m_buffers[kComposite]);
    } else if (!m_pending.clearComposite && m_compositeWidth != 0 && m_compositeHeight != 0) {
        // The composite holds a frame (the other field when weaving): the next Record rescales it into the new one.
        m_rescaleSource = {m_buffers[kComposite], m_scale, m_compositeWidth, m_compositeHeight};
        m_pending.rescale = true;
    } else {
        // Nothing to keep: the new composite starts black, as a new back half's (a pending clear keeps its colour).
        m_gl.glDeleteBuffers(1, &m_buffers[kComposite]);
        if (!m_pending.clearComposite) {
            m_pending.clearComposite = true;
            m_pending.clearColor = 0xFF000000u;
        }
    }
    m_buffers[kComposite] = composite;
    m_scale = n;
    return true;
}

uint64_t Vdp2GlBackend::SpriteNxImageBytes(uint32_t n) {
    return uint64_t{ScaledResH(n)} * ScaledResV(n) * (4 * kSpriteLayerImageLayers + 4 * kSpriteAttrImageLayers);
}

void Vdp2GlBackend::DestroySpriteNx() {
    if (m_spriteNxTextures[0] != 0 || m_spriteNxTextures[1] != 0) {
        m_gl.glDeleteTextures(2, m_spriteNxTextures.data()); // names 0 are ignored
    }
    m_spriteNxTextures.fill(0);
    m_spriteSurfaceNx = 0;
}

bool Vdp2GlBackend::SetSpriteSurfaceNx(GLuint surface) {
    if (!Ok()) {
        return false;
    }
    if (surface == m_spriteSurfaceNx) {
        return surface == 0 || m_spriteNxTextures[0] != 0;
    }
    // Free first: nothing uses the old textures any more but work already issued, which keeps them
    DestroySpriteNx();
    if (surface == 0) {
        return true;
    }
    if (m_scale <= 1) {
        return false;
    }
    std::string error = "GL_OUT_OF_MEMORY"; // the test hook's failure
    if (!m_failSpriteNx) {
        // Error flags left set before the allocation are the caller's (as at the creation): taken now, so the check
        // after it sees only its own.
        std::string stale;
        TakeGlErrors(m_gl, &stale);
        if (!stale.empty()) {
            Log("OpenGL VDP2 back half: GL error flags left set before the N x sprite layers' allocation (" + stale +
                "), taken");
        }
        const std::array<GlTextureSpec, 2> specs = SpriteNxSpecs(m_scale);
        error = AllocateGlStorage(m_gl, {}, {}, specs, m_spriteNxTextures);
    }
    if (!error.empty()) {
        DestroySpriteNx();
        Log("VDP1 upscaling: the " + std::to_string(m_scale) + "x sprite layers (" +
            std::to_string(SpriteNxImageBytes(m_scale) >> 20) + " MiB) could not be allocated (" + error + ")");
        return false;
    }
    m_spriteSurfaceNx = surface;
    return true;
}

void Vdp2GlBackend::DropSpriteSurfaceNx() {
    m_spriteSurfaceNx = 0;
    if (m_spriteNxTextures[0] == 0 && m_spriteNxTextures[1] == 0) {
        return;
    }
    if (IsCurrentGlContext(m_context)) {
        DestroySpriteNx();
    } else {
        // Forgotten: their context's destruction frees them. Not logged here: the core destroys this back half right
        // after the VDP1 one, and its destructor's line covers them (one line per back half)
        m_spriteNxTextures.fill(0);
    }
}

void Vdp2GlBackend::Info(const std::string &text) const {
    if (m_infoLog) {
        m_infoLog(text);
    } else {
        Log(text);
    }
}

void Vdp2GlBackend::BindPass(Program program, GLintptr paramsOffset, bool nx) const {
    const GlProgram &glProgram = *m_programs[program];
    glProgram.Use();
    // With nx the sprite layer and attribute images and textures are the N x ones (the native targets and formats)
    const auto name = [&](Texture texture) {
        if (nx && (texture == kSpriteLayers || texture == kSpriteAttrs)) {
            return m_spriteNxTextures[texture == kSpriteLayers ? 0 : 1];
        }
        return m_textures[texture];
    };
    const shaders::GlProgramSource &source = glProgram.Source();
    for (uint32_t i = 0; i < source.bindingCount; ++i) {
        const shaders::GlBinding &b = source.bindings[i];
        switch (b.kind) {
        case shaders::GlResourceKind::StorageBuffer: {
            GLuint buffer = 0;
            GLintptr offset = 0;
            GLsizeiptr size = 0; // the whole buffer
            switch (b.vulkanBinding) {
            case kBindingLayerParams:
                buffer = m_buffers[kArena], offset = paramsOffset, size = sizeof(VDP2LayerRenderParams);
                break;
            case kBindingComposeParams:
                buffer = m_buffers[kArena], offset = paramsOffset, size = sizeof(VDP2ComposeParams);
                break;
            case kBindingVRAM: buffer = m_buffers[kVRAM]; break;
            case kBindingCRAMColor: buffer = m_buffers[kCRAMColors]; break;
            case kBindingCRAMRotCoeff: buffer = m_buffers[kCRAMCoeffs]; break;
            case kBindingRotParamBases: buffer = m_buffers[kRotBases]; break;
            case kBindingNBGLines: buffer = m_buffers[kNBGLines]; break;
            case kBindingLnclBack: buffer = m_buffers[kLnclBack]; break;
            case kBindingCompositeOut: buffer = m_buffers[kComposite]; break;
            case kBindingRescaleSource: buffer = m_rescaleSource.composite; break;
            case kBindingNBGChars:
            case kBindingNBGCharsOut: buffer = m_buffers[kNBGChars]; break;
            case kBindingSpriteFB: buffer = m_buffers[kSpriteFB]; break;
            case kBindingSpriteFBNx: buffer = m_spriteSurfaceNx; break;
            default: assert(false && "a storage buffer the VDP2 back half does not have"); continue;
            }
            glProgram.BindStorageBuffer(b.vulkanBinding, buffer, offset, size);
            break;
        }
        case shaders::GlResourceKind::Image: {
            // The access the GLSL declares: writeonly, except the NBG effects pass's g_layerOut (read-write)
            Texture texture = kBGLayers;
            GLenum access = GL_WRITE_ONLY;
            switch (b.vulkanBinding) {
            case kBindingLayerOut:
                texture = kBGLayers, access = program == kNbgsFx ? GL_READ_WRITE : GL_WRITE_ONLY;
                break;
            case kBindingSpriteAttrsOut: texture = kSpriteAttrs; break;
            case kBindingRBGLineColorOut: texture = kRBGLineColor; break;
            case kBindingColorCalcWindowOut: texture = kColorCalcWindow; break;
            case kBindingSpriteLayerOut: texture = kSpriteLayers; break;
            default: assert(false && "an image the VDP2 back half does not have"); continue;
            }
            const GlTextureSpec &desc = kTextures[texture];
            glProgram.BindImage(b.vulkanBinding, name(texture), 0,
                                desc.target == GL_TEXTURE_2D_ARRAY ? GL_TRUE : GL_FALSE, access, desc.format);
            break;
        }
        case shaders::GlResourceKind::Texture: {
            Texture texture = kBGLayers;
            switch (b.vulkanBinding) {
            case kBindingSpriteAttrsIn: texture = kSpriteAttrs; break;
            case kBindingLayerIn: texture = kBGLayers; break;
            case kBindingRBGLineColorIn: texture = kRBGLineColor; break;
            case kBindingColorCalcWindowIn: texture = kColorCalcWindow; break;
            case kBindingSpriteLayerIn: texture = kSpriteLayers; break;
            default: assert(false && "a texture the VDP2 back half does not have"); continue;
            }
            glProgram.BindTexture(b.vulkanBinding, name(texture), kTextures[texture].target);
            // A sampler object on the unit (a frontend's) would replace the texture's NEAREST filters, and an integer
            // texture with LINEAR ones is incomplete.
            m_gl.glBindSampler(b.unit, 0);
            break;
        }
        }
    }
}

void Vdp2GlBackend::Dispatch(Program program, GLintptr paramsOffset, const VDP2CommonRenderParams &common,
                             uint32_t startY, uint32_t lines, uint32_t dots, uint32_t groupsZ, uint32_t outputSize,
                             uint32_t scale, uint32_t spriteScale, bool nx) const {
    VDP2CommonRenderParams push = common;
    push.startY = MakeDispatchRows(startY, lines);
    push.outputSize = outputSize;
    push.renderScale = scale;
    push.spriteScale = spriteScale;
    BindPass(program, paramsOffset, nx);
    m_programs[program]->SetPush(&push, sizeof(push));
    m_gl.glDispatchCompute(PixelGroups((outputSize & 0xFFFF) * dots, kPixelGroupWidth),
                           PixelGroups(lines * dots, kPixelGroupHeight), groupsZ);
}

void Vdp2GlBackend::DispatchNBGFetch(GLintptr paramsOffset, const VDP2CommonRenderParams &common, uint32_t startY,
                                     uint32_t lines, uint32_t outputSize) const {
    // The pass is native at every internal resolution (Vdp2VulkanBackend::DispatchNBGFetch).
    assert((outputSize & 0xFFFFu) <= kMaxResH && (outputSize >> 16) <= kMaxResV);
    VDP2NBGFetchPushConstants push{};
    push.common = common;
    push.common.startY = startY;
    push.common.outputSize = outputSize;
    push.common.renderScale = 1;
    push.common.spriteScale = 0;
    push.rows = lines;
    BindPass(kNBGFetch, paramsOffset);
    m_programs[kNBGFetch]->SetPush(&push, sizeof(push));
    m_gl.glDispatchCompute(lines, 1, kNBGFetchDispatchZ);
}

// The steps of Vdp2VulkanBackend::Record (vdp2_vulkan_backend.cpp), in its order. Its barriers are global memory
// barriers from compute and transfer writes; each becomes the glMemoryBarrier bits of the later accesses it orders
// (named at each), and none where only copies and clears precede a shader read (the GL orders those, as it orders a
// copy or clear after a shader's reads).
bool Vdp2GlBackend::Record(const Vdp2FrameRecord &frame) {
    if (!Ok()) {
        return false;
    }
    // The frame's clear request becomes pending first, so a failed Record keeps it for the next frame (a newer clear
    // replaces an older one, as in the software framebuffer).
    if (frame.clearComposite) {
        m_pending.clearComposite = true;
        m_pending.clearColor = frame.clearColor;
    }
    // ... and so does the last clear inside it (as a whole-composite clear).
    const auto failed = [&] {
        if (!frame.clears.empty()) {
            m_pending.clearComposite = true;
            m_pending.clearColor = frame.clears.back().color;
        }
        return false;
    };

    // The arena: the per-line arrays, then the frame's arena (parameter snapshots, VRAM/CRAM snapshots, sprite slices)
    // at an offset where every parameter snapshot (kParamSnapshotAlignment-aligned) is a valid glBindBufferRange
    // offset, checked before anything is issued (it always is on a conformant GL, which caps the alignment at 256).
    const GLintptr arenaBase = AlignUp(kLinesBytes, m_paramAlignment);
    for (const Vdp2Batch &batch : frame.batches) {
        for (const uint32_t offset : {batch.layerLines > 0 ? batch.layerParamsOffset : 0u,
                                      batch.composeLines > 0 ? batch.composeParamsOffset : 0u}) {
            if ((arenaBase + offset) % m_paramAlignment != 0) {
                if (!m_alignmentFailureLogged) {
                    Log("OpenGL VDP2: a parameter snapshot at arena offset " + std::to_string(offset) +
                        " is not a multiple of the storage buffer offset alignment (" +
                        std::to_string(m_paramAlignment) + "); frames are not recorded");
                    m_alignmentFailureLogged = true;
                }
                return failed();
            }
        }
    }
    const auto arenaRangeOk = [&](uint64_t offset, uint64_t size) { return offset + size <= frame.arena.size(); };

    // Upload: the arena is re-specified (orphaned: the commands issued before keep its old storage) at the largest size
    // so far, then filled.
    const GLuint arena = m_buffers[kArena];
    const GLsizeiptr needed = arenaBase + std::max<GLsizeiptr>(static_cast<GLsizeiptr>(frame.arena.size()), 4);
    const bool grows = needed > m_arenaSize;
    m_gl.glBindBuffer(GL_COPY_READ_BUFFER, arena); // the copies' source, until the end
    m_gl.glBufferData(GL_COPY_READ_BUFFER, std::max(m_arenaSize, needed), nullptr, GL_STREAM_DRAW);
    // GL_OUT_OF_MEMORY is checked only when the arena grows: glGetError every frame would force a sync with the driver
    // on drivers with threaded optimisation. A failure at the same size (a new store for the orphaned one) goes
    // unnoticed: the GL state is undefined after it (GL 4.3 §2.3.1), so that frame's copies may read nothing or
    // garbage, Record still answers true and the caller does not upload everything again: the VRAM and CRAM ranges
    // that frame uploaded stay wrong on the GPU until the game writes them again.
    if (grows) {
        if (TakeGlErrors(m_gl)) {
            m_arenaSize = 0; // no storage: specified again by the next Record
            m_gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
            if (!m_arenaFailureLogged) {
                Log("OpenGL VDP2: the upload arena of " + std::to_string(needed >> 10) +
                    " KiB could not be allocated (GL_OUT_OF_MEMORY); frames are not recorded until it can be");
                m_arenaFailureLogged = true;
            }
            return failed();
        }
        m_arenaSize = needed;
        m_arenaFailureLogged = false;
    }
    if (!m_uploadPathLogged) {
        Info("OpenGL VDP2 uploads: buffer orphaning");
        m_uploadPathLogged = true;
    }
    m_gl.glBufferSubData(GL_COPY_READ_BUFFER, 0, kRotBasesBytes, frame.rotBases.data());
    m_gl.glBufferSubData(GL_COPY_READ_BUFFER, kRotBasesBytes, kLnclBackBytes, frame.lnclBack.data());
    m_gl.glBufferSubData(GL_COPY_READ_BUFFER, kRotBasesBytes + kLnclBackBytes, kNBGLinesBytes, frame.nbgLines.data());
    if (!frame.arena.empty()) {
        m_gl.glBufferSubData(GL_COPY_READ_BUFFER, arenaBase, static_cast<GLsizeiptr>(frame.arena.size()),
                             frame.arena.data());
    }

    const auto copyFromArena = [&](Buffer target, GLintptr source, GLintptr destination, GLsizeiptr size) {
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[target]);
        m_gl.glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, source, destination, size);
    };
    // vkCmdFillBuffer: the sizes are multiples of 4 (whole buffers and whole words), as glClearBufferSubData with
    // GL_R32UI needs.
    const auto fill = [&](Buffer target, GLsizeiptr size, uint32_t value) {
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[target]);
        m_gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, 0, size, GL_RED_INTEGER, GL_UNSIGNED_INT, &value);
    };

    // Earlier frames' shader writes (the composite) come before this frame's fills and copies overwrite them.
    m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);

    // Pending one-time work: the rescale, the composite clear, and zeroing the sprite framebuffer of a new back half so
    // slots that are never uploaded read zeros. (No recorded-work bookkeeping: GL work issued is never dropped.)
    RecordStatsForTest stats{.scale = m_scale, .pendingClear = m_pending.clearComposite};
    if (m_pending.rescale) {
        // First the previous composite into the new one (a woven field survives a scale change), so the clears below
        // (pending, or the frame's own) and the frame's compose writes come after it. The earlier frames' compose
        // writes it reads are visible to storage buffer reads (the barrier at the end of every Record).
        const RescaleSource &source = m_rescaleSource;
        const VDP2RescalePushConstants push{source.width, source.height, source.scale, m_scale};
        BindPass(kRescale, 0);
        m_programs[kRescale]->SetPush(&push, sizeof(push));
        m_gl.glDispatchCompute((source.width * m_scale + kWorkgroupWidth - 1) / kWorkgroupWidth,
                               source.height * m_scale, 1);
        stats.rescaled = true;
        // The composite it stored, then the pending clear's glClearBufferSubData and the frame's compose stores
        m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        m_compositeWidth = source.width;
        m_compositeHeight = source.height;
        // Deleted now: the GL keeps it until the rescale is done (no frame context retires it, unlike Vulkan's)
        m_gl.glDeleteBuffers(1, &m_rescaleSource.composite);
        m_rescaleSource = {};
    }
    if (m_pending.clearComposite) {
        fill(kComposite, CompositeBufferSize(m_scale), m_pending.clearColor);
    }
    if (m_pending.zeroSpriteFB) {
        fill(kSpriteFB, kSpriteFBBufferSize, 0);
        // The slice copies below overwrite parts of it: the GL orders them (Vulkan's transfer barrier).
    }
    m_pending = {};

    copyFromArena(kRotBases, 0, 0, kRotBasesBytes);
    copyFromArena(kLnclBack, kRotBasesBytes, 0, kLnclBackBytes);
    copyFromArena(kNBGLines, kRotBasesBytes + kLnclBackBytes, 0, kNBGLinesBytes);

    // Sprite slices of the display framebuffer, at their place in Ymir's slice layout.
    for (uint32_t i = 0; i < frame.spriteSliceOffset.size(); ++i) {
        const uint32_t offset = frame.spriteSliceOffset[i];
        if (offset == UINT32_MAX || !arenaRangeOk(offset, kSpriteSliceSize)) {
            continue;
        }
        copyFromArena(kSpriteFB, arenaBase + offset,
                      kSpriteSliceBase[i] + static_cast<GLintptr>((frame.spriteDisplayFB & 1u) * kSpriteSliceSize),
                      kSpriteSliceSize);
    }

    // The layer images start from UNDEFINED each frame in Vulkan: nothing to do on GL, which keeps their contents. The
    // test-only poison clears (Vulkan's poisonImages) have no GL 4.3 counterpart (glClearTexImage is 4.4) and are not
    // made. The copies and clears above come before the passes below read their targets: the GL orders them.

    // Composite clears inside the frame, in order between the batches: the compose writes of earlier batches come
    // first (the barrier); later compose writes and the frame's readers come after (the GL orders a clear before a
    // shader's access). A clear of `words` native words (whole native rows, pitch HRes) is N^2 times that at internal
    // resolution N (the same rows, pitch N * HRes).
    const uint32_t scale = m_scale;
    // VDP1 upscaling: the N x sprite layers of this frame (none without an N x surface)
    const bool nxSprites = m_spriteSurfaceNx != 0 && scale > 1;
    size_t nextClear = 0;
    const auto clearsBefore = [&](size_t batchIndex) {
        for (; nextClear < frame.clears.size() && frame.clears[nextClear].beforeBatch <= batchIndex; ++nextClear) {
            const Vdp2CompositeClear &clear = frame.clears[nextClear];
            const GLsizeiptr bytes =
                clear.words == 0
                    ? GLsizeiptr{CompositeBufferSize(scale)}
                    : std::min<GLsizeiptr>(GLsizeiptr{clear.words} * scale * scale * GLsizeiptr{sizeof(uint32_t)},
                                           CompositeBufferSize(scale));
            // Compose's shader writes of the composite, then this clear of it
            m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
            fill(kComposite, bytes, clear.color);
        }
    };

    const uint32_t nativeNBGs = NativeDetailNBGs(frame, scale);
    // Batches in record order: clears, copies, then sprite and backgrounds over the layer rows, then compose.
    for (size_t batchIndex = 0; batchIndex < frame.batches.size(); ++batchIndex) {
        const Vdp2Batch &batch = frame.batches[batchIndex];
        clearsBefore(batchIndex);
        const uint32_t hres = std::min(batch.hres, kMaxResH);
        const uint32_t vres = std::min(batch.vres, kMaxResV);
        // outputSize is native at every internal resolution; a thread of bgs, compose and the N x sprite pass draws
        // the N x N dots of its native pixel.
        const uint32_t outputSize = MakeOutputSize(hres, vres);
        const MeshRows meshRows = FindMeshRows(frame, batch);
        // VRAM, CRAM and coefficient snapshots, in order: each copy is its own command, so a later snapshot of the same
        // range lands after an earlier one, and all of them after the earlier dispatches' reads (the GL orders them;
        // Vulkan's region batching, flushes and transfer barriers have no counterpart).
        for (uint32_t i = 0; i < batch.copyCount && batch.firstCopy + i < frame.copies.size(); ++i) {
            const Vdp2Copy &c = frame.copies[batch.firstCopy + i];
            uint64_t limit = 0;
            Buffer target = kVRAM;
            switch (c.target) {
            case Vdp2Copy::Target::VRAM: limit = kVRAMBufferSize, target = kVRAM; break;
            case Vdp2Copy::Target::CRAMColors: limit = kVDP2CRAMColorBufferSize, target = kCRAMColors; break;
            case Vdp2Copy::Target::CRAMCoeffs: limit = kVDP2CRAMRotCoeffBufferSize, target = kCRAMCoeffs; break;
            }
            if (c.size == 0 || !arenaRangeOk(c.arenaOffset, c.size) || uint64_t{c.dstOffset} + c.size > limit) {
                continue;
            }
            copyFromArena(target, arenaBase + c.arenaOffset, c.dstOffset, c.size);
        }
        if (batch.layerLines > 0) {
            const GLintptr layerOffset = arenaBase + batch.layerParamsOffset;
            assert(arenaRangeOk(batch.layerParamsOffset, sizeof(VDP2LayerRenderParams)));
            const bool mixed = batch.common.spriteParams.mixedFormat != 0;
            // With N x sprites, compose reads theirs, and only the sprite windows need the native pass
            if (!nxSprites || batch.usesSpriteWindow) {
                ForMeshRows(meshRows, batch.layerStartY, batch.layerLines,
                            [&](uint32_t start, uint32_t lines, bool mesh) {
                                Dispatch(mixed ? kSpriteMixed : kSprite, layerOffset, batch.common, start, lines,
                                         1, mesh && !nxSprites ? 2 : 1, outputSize, 1);
                            });
                ++stats.nativeSpritePasses;
            }
            if (nxSprites) {
                // VDP1 upscaling: the N x sprite pass. It stores only the N x sprite images, which the native pass does
                // not touch: no barrier between the two.
                ForMeshRows(meshRows, batch.layerStartY, batch.layerLines,
                            [&](uint32_t start, uint32_t lines, bool mesh) {
                                Dispatch(mixed ? kSpriteNxMixed : kSpriteNx, layerOffset, batch.common, start, lines,
                                         scale, mesh ? 2 : 1, outputSize, scale, scale, true);
                            });
                ++stats.nxSpritePasses;
            }
            // The sprite images they stored, then the fetch, bgs and compose passes' texelFetch of them (later image
            // stores of them wait for the bgs or compose barrier)
            m_gl.glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
            if (batch.needsFetchPass) {
                // After the sprite pass (the sprite window), before bgs (the character table).
                DispatchNBGFetch(layerOffset, batch.common, batch.layerStartY, batch.layerLines, outputSize);
                // The character table it stored, then bgs' storage buffer reads of it
                m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            }
            // The passes write different layers: no barrier between them.
            const BgsPasses bgs = SelectBgsPasses(batch, scale > 1 ? nativeNBGs : 0b1111);
            const auto drawLayers = [&](Program program, const BgsPass &pass) {
                if (pass.count > 0) {
                    VDP2CommonRenderParams common = batch.common;
                    common.bgLayers = pass.layers;
                    common.nativeNBGs = nativeNBGs;
                    Dispatch(program, layerOffset, common, batch.layerStartY, batch.layerLines, 1, pass.count,
                             outputSize, scale);
                }
            };
            drawLayers(kNbgs, bgs.nbgs);
            drawLayers(kNbgBitmaps, bgs.nbgBitmaps);
            drawLayers(kNbgsNx, bgs.nbgsNx);
            drawLayers(kNbgBitmapsNx, bgs.nbgBitmapsNx);
            drawLayers(kNbgsFx, bgs.nbgsFx);
            drawLayers(kRbgs, bgs.rbgs);
            drawLayers(kRbgBitmaps, bgs.rbgBitmaps);
            // The layer, RBG line colour and colour calculation window images it stored, then compose's texelFetch of
            // them and the next bgs pass's image loads and stores; its reads (the character table, the sprite
            // attributes) before the next fetch pass's storage buffer stores and the next sprite pass's image stores
            m_gl.glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                                 GL_SHADER_STORAGE_BARRIER_BIT);
        }
        if (batch.composeLines > 0) {
            assert(arenaRangeOk(batch.composeParamsOffset, sizeof(VDP2ComposeParams)));
            // With N x sprites, on the N x sprite layers at the N x pixel
            VDP2CommonRenderParams common = batch.common;
            common.nativeNBGs = nativeNBGs;
            // Different rows, different pixels: no barrier between them
            ForMeshRows(meshRows, batch.composeStartY, batch.composeLines,
                        [&](uint32_t start, uint32_t lines, bool mesh) {
                            Dispatch(mesh ? kComposeMesh : kCompose, arenaBase + batch.composeParamsOffset, common,
                                     start, lines, scale, 1, outputSize, scale, nxSprites ? scale : 0,
                                     nxSprites);
                        });
            stats.nxComposes += nxSprites ? 1 : 0;
            // The composite it stored, then the next compose pass's stores; its texelFetch of the layer images before
            // the next sprite and bgs passes' image stores
            m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
        }
    }
    clearsBefore(frame.batches.size());
    if (!frame.batches.empty()) {
        m_compositeWidth = std::min(frame.batches.back().hres, kMaxResH);
        m_compositeHeight = std::min(frame.batches.back().vres, kMaxResV);
    }

    m_gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    // The composite is complete: readable by later shaders (the presenter's storage buffer reads) and by buffer
    // commands (copies, maps: readbacks).
    m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    m_lastStats = stats;
    return true;
}

std::array<Vdp2GlBackend::TextureForTest, Vdp2GlBackend::kTextureCount> Vdp2GlBackend::TexturesForTest() const {
    std::array<TextureForTest, kTextureCount> textures{};
    for (uint32_t t = 0; t < kTextureCount; ++t) {
        textures[t] = {kTextureNames[t], kTextures[t].target, m_textures[t]};
    }
    return textures;
}

} // namespace brimir::gpu::gl
