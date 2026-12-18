#include "vdp2_gl_backend.hpp"

#include "gl_context_probe.hpp"

#include "gpu/shaders/generated_gl/vdp2_compose.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_nbg_fetch.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_bgs.glsl.h"
#include "gpu/shaders/generated_gl/vdp2_render_sprite.glsl.h"
#include "gpu/vdp2/vdp2_bindings.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <string>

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

// glGetError flags to take at most (a lost context may keep answering one).
constexpr int kMaxErrorFlags = 16;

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

Vdp2GlBackend::Vdp2GlBackend(const GlFunctions &gl, std::function<void(const std::string &)> log)
    : m_gl(gl), m_log(std::move(log)), m_context(CurrentGlContextId()) {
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
    if (IsCurrentGlContext(m_context)) {
        Destroy();
        return;
    }
    // Deleting needs their own context (unload after a context loss, a renderer destroyed at deinit, or a re-attach on
    // a new context without abandoning the old one first, where the names are the new context's objects): left to its
    // destruction, which frees them. The handle check cannot tell a new context that has the lost one's handle value:
    // after a context loss, abandoning first (GlVDPRenderer::AbandonContext) is required.
    // With a thread-only identity on another thread the probe finds no context there either: "without".
    const bool none = CurrentGlContextId().handle == nullptr;
    Log(none ? "OpenGL VDP2 back half destroyed without a current GL context; its objects are left to the context's "
               "destruction"
             : "OpenGL VDP2 back half destroyed while another GL context is current; its objects are left to their own "
               "context's destruction");
    Abandon();
}

bool Vdp2GlBackend::TakeErrors(std::string *flags) const {
    bool outOfMemory = false;
    for (int i = 0; i < kMaxErrorFlags; ++i) {
        const GLenum error = m_gl.glGetError();
        if (error == GL_NO_ERROR) {
            break;
        }
        outOfMemory = outOfMemory || error == GL_OUT_OF_MEMORY;
        if (flags != nullptr) {
            char hex[16];
            std::snprintf(hex, sizeof(hex), "0x%04X", static_cast<unsigned>(error));
            *flags += (flags->empty() ? "" : " ") + std::string(hex);
        }
    }
    return outOfMemory;
}

std::string Vdp2GlBackend::Init() {
    // Error flags left set before the creation are the caller's, not a failure of it: taken now, so the check after
    // the allocations sees only theirs.
    std::string stale;
    TakeErrors(&stale);
    if (!stale.empty()) {
        Log("OpenGL VDP2 back half: GL error flags left set before its creation (" + stale + "), taken");
    }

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
    if (TakeErrors()) {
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

void Vdp2GlBackend::Info(const std::string &text) const {
    if (m_infoLog) {
        m_infoLog(text);
    } else {
        Log(text);
    }
}

void Vdp2GlBackend::BindPass(Program program, GLintptr paramsOffset) const {
    const GlProgram &glProgram = *m_programs[program];
    glProgram.Use();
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
            case kBindingNBGChars:
            case kBindingNBGCharsOut: buffer = m_buffers[kNBGChars]; break;
            // 23: the sprite framebuffer, as in Vulkan's sets without N x sprites (the shader never reads it at 1x)
            case kBindingSpriteFB:
            case kBindingSpriteFBNx: buffer = m_buffers[kSpriteFB]; break;
            default: assert(false && "a storage buffer the VDP2 back half does not have"); continue;
            }
            glProgram.BindStorageBuffer(b.vulkanBinding, buffer, offset, size);
            break;
        }
        case shaders::GlResourceKind::Image: {
            // The access the GLSL declares: writeonly, except bgs' g_layerOut (read-write)
            Texture texture = kBGLayers;
            GLenum access = GL_WRITE_ONLY;
            switch (b.vulkanBinding) {
            case kBindingLayerOut: texture = kBGLayers, access = GL_READ_WRITE; break;
            case kBindingSpriteAttrsOut: texture = kSpriteAttrs; break;
            case kBindingRBGLineColorOut: texture = kRBGLineColor; break;
            case kBindingColorCalcWindowOut: texture = kColorCalcWindow; break;
            case kBindingSpriteLayerOut: texture = kSpriteLayers; break;
            default: assert(false && "an image the VDP2 back half does not have"); continue;
            }
            const TextureDesc &desc = kTextures[texture];
            glProgram.BindImage(b.vulkanBinding, m_textures[texture], 0,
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
            glProgram.BindTexture(b.vulkanBinding, m_textures[texture], kTextures[texture].target);
            // A sampler object on the unit (a frontend's) would replace the texture's NEAREST filters, and an integer
            // texture with LINEAR ones is incomplete.
            m_gl.glBindSampler(b.unit, 0);
            break;
        }
        }
    }
}

void Vdp2GlBackend::Dispatch(Program program, GLintptr paramsOffset, const VDP2CommonRenderParams &common,
                             uint32_t startY, uint32_t lines, uint32_t groupsX, uint32_t groupsZ, uint32_t outputSize,
                             uint32_t scale, uint32_t spriteScale) const {
    VDP2CommonRenderParams push = common;
    push.startY = startY;
    push.outputSize = outputSize;
    push.renderScale = scale;
    push.spriteScale = spriteScale;
    BindPass(program, paramsOffset);
    m_programs[program]->SetPush(&push, sizeof(push));
    m_gl.glDispatchCompute(groupsX, lines, groupsZ);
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
        if (TakeErrors()) {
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

    // Pending one-time work: the composite clear, and zeroing the sprite framebuffer of a new back half so slots that
    // are never uploaded read zeros. (No rescale at 1x; no recorded-work bookkeeping: GL work issued is never dropped.)
    if (m_pending.clearComposite) {
        fill(kComposite, CompositeBufferSize(1), m_pending.clearColor);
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
    // shader's access). A clear of `words` native words clears whole native rows (pitch HRes); 1x only.
    constexpr uint32_t scale = 1;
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

    // Batches in record order: clears, copies, then sprite and backgrounds over the layer rows, then compose.
    for (size_t batchIndex = 0; batchIndex < frame.batches.size(); ++batchIndex) {
        const Vdp2Batch &batch = frame.batches[batchIndex];
        clearsBefore(batchIndex);
        const uint32_t hres = std::min(batch.hres, kMaxResH);
        const uint32_t vres = std::min(batch.vres, kMaxResV);
        const uint32_t outputSize = MakeOutputSize(hres, vres);
        const uint32_t groupsX = (hres + kWorkgroupWidth - 1) / kWorkgroupWidth;
        const uint32_t scaledGroupsX = (hres * scale + kWorkgroupWidth - 1) / kWorkgroupWidth;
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
            const uint32_t spriteLayers = batch.common.enhancements.transparentMeshes ? 2 : 1;
            Dispatch(kSprite, layerOffset, batch.common, batch.layerStartY, batch.layerLines, groupsX, spriteLayers,
                     outputSize, 1);
            // The sprite images it stored, then the fetch, bgs and compose passes' texelFetch of them (later image
            // stores of them wait for the bgs or compose barrier)
            m_gl.glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
            if (batch.needsFetchPass) {
                // After the sprite pass (the sprite window), before bgs (the character table).
                DispatchNBGFetch(layerOffset, batch.common, batch.layerStartY, batch.layerLines, outputSize);
                // The character table it stored, then bgs' storage buffer reads of it
                m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            }
            Dispatch(kBgs, layerOffset, batch.common, batch.layerStartY, batch.layerLines * scale, scaledGroupsX,
                     kBgsDispatchZ, outputSize, scale);
            // The layer, RBG line colour and colour calculation window images it stored, then compose's texelFetch of
            // them and the next bgs pass's image loads and stores; its reads (the character table, the sprite
            // attributes) before the next fetch pass's storage buffer stores and the next sprite pass's image stores
            m_gl.glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                                 GL_SHADER_STORAGE_BARRIER_BIT);
        }
        if (batch.composeLines > 0) {
            assert(arenaRangeOk(batch.composeParamsOffset, sizeof(VDP2ComposeParams)));
            Dispatch(kCompose, arenaBase + batch.composeParamsOffset, batch.common, batch.composeStartY,
                     batch.composeLines * scale, scaledGroupsX, 1, outputSize, scale, 0);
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
    return true;
}

std::array<Vdp2GlBackend::TextureForTest, Vdp2GlBackend::kTextureCount> Vdp2GlBackend::TexturesForTest() const {
    std::array<TextureForTest, kTextureCount> textures{};
    for (uint32_t t = 0; t < kTextureCount; ++t) {
        textures[t] = {kTextures[t].name, kTextures[t].target, m_textures[t]};
    }
    return textures;
}

} // namespace brimir::gpu::gl
