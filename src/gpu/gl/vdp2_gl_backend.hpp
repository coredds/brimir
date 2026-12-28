#pragma once

// The OpenGL back half of the GPU VDP2 renderer (stage 2b): owns the VDP2 resources on a GL 4.3 context, as
// Vdp2VulkanBackend (gpu/vdp2/vdp2_vulkan_backend.hpp) does on a device, and replays a Vdp2FrameRecord from the front
// half (vdp2_front.hpp) with the VDP2 programs (sprite, NBG fetch, the three backgrounds
// ones, compose; GlProgram) and the rescale program. The frame lands in the persistent composite buffer (packed XBGR, pitch N * HRes). Internal resolution N
// (1 to kMaxRenderScale, stage 4a): the background layer texture and the composite are N x (the scaled resources,
// ScaledResourceBytes), the other resources native. VDP1 upscaling (stage 4b, SetSpriteSurfaceNx): an N x sprite pass
// also decodes the VDP1 back half's N x surface into N x sprite layer and attribute textures, which compose reads.
//
// Every GL call goes through the back half's own copy of the GlFunctions table it was created with (the caller's
// table need not outlive the constructor) and needs that table's context current, except at the end (below).
//
// Resources (bindings in gpu/vdp2/vdp2_bindings.hpp): storage buffers specified once with glBufferData(size, nullptr,
// GL_DYNAMIC_COPY), the sizes Vdp2VulkanBackend allocates: VRAM, the CRAM colours and coefficients, the per-line arrays
// (rotation parameter bases, LNCL/back colours, NBG lines), the sprite framebuffer, the NBG character table and the
// composite. The arena buffer, which each Record re-specifies with the frame's snapshots, starts without storage. The
// images are immutable integer textures (glTexStorage2D/3D, one level, GL_TEXTURE_MAX_LEVEL 0) with NEAREST min and
// mag filters set at creation, so they are complete when a pass reads them with texelFetch; they are bound as images
// where a pass writes them and as textures where one reads them. A new back half clears its composite (to black) and
// zeroes its sprite framebuffer with its first Record, unless the sprite framebuffer is external by then (the GPU
// FBRAM of the VDP1 back half, which initializes it: SetSpriteFBExternal).
//
// Record replays a frame as Vdp2VulkanBackend::Record does (the same passes, order, dispatch sizes, push blocks, copies
// and clears; research §1.3 of docs/superpowers/research/2026-12-13-opengl-stage2-research.md), translated where GL
// differs: the uploads go into the arena, re-specified each Record (glBufferData(nullptr): buffer orphaning, so the
// earlier frames' commands keep their data) and grown to the largest frame so far, then copied with
// glCopyBufferSubData at the points Vulkan copies; the parameter snapshots are bound as ranges of the arena; fills are
// glClearBufferSubData; Vulkan's barriers become glMemoryBarrier with the bits of the accesses each one orders (none
// where the GL orders the work itself: a copy or clear before a shader reads); layout transitions are nothing. One
// arena serves every frame context: the GL executes the frames' work in order. Every pass first sets the GL state it
// reads (program, storage buffer ranges, image units, texture units with no sampler object), whatever a frontend left.
// A scale change (SetScale) keeps the previous composite until the next Record, which rescales it into the new one
// first; that composite is deleted right after the rescale is issued (the GL deletes it once the work is done), so no
// frame context keeps it: a recorded frame is submitted, never dropped.
//
// The end: the destructor deletes the objects only while the context they were created on is current (its identity,
// CurrentGlContextId at creation: the handle, or without one the creating thread; IsCurrentGlContext,
// gl_context_probe.hpp); with no context or another one current it forgets them and logs it (their context's
// destruction frees them; on another context the names would be that context's objects). Abandon forgets them without
// a GL call (a lost context).

#include "gl_context_probe.hpp"
#include "gl_functions.hpp"
#include "gl_program.hpp"
#include "gl_resources.hpp"

#include "gpu/vdp2/vdp2_front.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace brimir::gpu::gl {

class Vdp2GlBackend {
public:
    // Creates the programs and the resources on the current context (`gl`'s, copied). Check Ok(): on failure Error()
    // says what failed (logged too: to `log`, stderr when empty) and nothing is left of what was created. GL error
    // flags the caller left set are taken first (logged), so a GL_OUT_OF_MEMORY flag after the creation is its own.
    // The scaled resources at internal resolution `scale` (clamped to 1-kMaxRenderScale), else `fallbackScale` when
    // 1 < fallbackScale < scale, else 1: each candidate allocated directly, each failure but the last logged
    // ("VDP2 internal resolution Nx: allocating M MiB failed (GL_OUT_OF_MEMORY); trying Kx", or the failure's own text
    // for one that is not out of memory).
    Vdp2GlBackend(const GlFunctions &gl, std::function<void(const std::string &)> log, uint32_t scale = 1,
                  uint32_t fallbackScale = 1);
    // See the top of this file.
    ~Vdp2GlBackend();
    // The programs refer to the back half's table: neither copied nor moved.
    Vdp2GlBackend(const Vdp2GlBackend &) = delete;
    Vdp2GlBackend &operator=(const Vdp2GlBackend &) = delete;

    bool Ok() const { return m_error.empty(); }
    std::string Error() const { return m_error; }
    // Internal resolution n (1 to kMaxRenderScale) from the next Record on (Vdp2VulkanBackend::SetScale, in its order):
    // the old background layers are deleted first (the largest allocation: a GPU short of memory can then still take
    // a lower scale), then the layers and the composite of n are allocated and checked (GL_OUT_OF_MEMORY). The old
    // composite is kept until the next Record, which first rescales it into the new one (nearest: the sample points
    // (n x, n y) keep the old (m x, m y)), so a woven field survives the change; that rescale replaces the clear a new
    // composite would get, and the frame's own clears come after it. Without anything recorded yet, or with a clear
    // already pending, there is nothing to keep and the new composite is cleared (to black, or the pending colour)
    // instead. A second SetScale before that Record keeps rescaling from the composite of the last Record.
    // When the new resources cannot be allocated, the previous scale is kept (its layers allocated again), the failure
    // is logged ("... staying at Kx") and false is returned. Also false (nothing changes) for an n out of range or a
    // back half that is not Ok; true for the current n. When even the previous scale's layers cannot be allocated
    // again (logged), the back half is no longer Ok: it records nothing, and the owner must replace it
    // (GpuVdpRendererCore::BackHalfLost). Needs the back half's context current; error flags left set before the call
    // are taken first (logged), as at the creation, so a stale GL_OUT_OF_MEMORY fails no change. The N x sprite layers,
    // if any (SetSpriteSurfaceNx), are freed first (the caller sets them up again for n).
    bool SetScale(uint32_t n);
    uint32_t Scale() const { return m_scale; }
    // GPU memory the scaled resources take at internal resolution n (Vdp2VulkanBackend::ScaledResourceBytes).
    static uint64_t ScaledResourceBytes(uint32_t n);

    // VDP1 upscaling (Vdp2VulkanBackend::SetSpriteSurfaceNx): `surface` is the N x VDP1 surface
    // (Vdp1GlBackend::NxSurfaceBuffer at N = Scale() > 1). From the next Record on, every batch with layer lines also
    // runs the N x sprite pass, which decodes it into the N x sprite layer and attribute textures (RGBA8UI and R32UI,
    // 704N x 512N, 2 layers each), and compose reads those at the N x pixel (spriteScale N); the native sprite pass
    // still runs and feeds the sprite window of bgs and the fetch pass. 0 frees the N x textures: compose reads the
    // native sprite layers again. The textures are allocated here (the old ones freed first) and checked
    // (GL_OUT_OF_MEMORY); on failure nothing N x is left, the failure is logged ("VDP1 upscaling: the Nx sprite layers
    // (M MiB) could not be allocated (...)") and false returned. The same surface again: true while its textures exist
    // (nothing allocated). Also false at Scale() 1 or for a back half that is not Ok. Needs the back half's context
    // current; error flags left set before the allocation are taken first (logged).
    bool SetSpriteSurfaceNx(GLuint surface);
    // The N x VDP1 surface the N x sprite pass decodes (0: none, native sprite layers).
    GLuint SpriteSurfaceNx() const { return m_spriteSurfaceNx; }
    // GPU memory of the N x sprite layer and attribute textures at internal resolution n.
    static uint64_t SpriteNxImageBytes(uint32_t n);
    // The N x surface dies (the VDP1 back half's destruction): the N x textures are deleted while the back half's own
    // context is current, else forgotten with no line of their own (their context's destruction frees them; the back
    // half's own destruction, which follows, logs it once), with no surface after.
    void DropSpriteSurfaceNx();
    // Test hook: SetSpriteSurfaceNx's allocations fail (as GL_OUT_OF_MEMORY).
    void FailSpriteNxAllocationForTest(bool fail) { m_failSpriteNx = fail; }
    // The N x sprite layer and attribute textures, for tests (0: none).
    std::array<GLuint, 2> SpriteNxTexturesForTest() const { return m_spriteNxTextures; }

    // Replays the frame into the composite (see the top of this file); the work is issued, and later GL commands see
    // the composite complete (shader and buffer reads). False when nothing was issued (not Ok, a parameter snapshot at
    // an offset the context cannot bind, or the arena could not be allocated): the frame's clears are kept for the
    // next Record (the last one inside the frame as a whole-composite clear) and the caller uploads everything again.
    // The GL state a recorded frame leaves; its owner restores what a frontend sharing the context needs. The texture
    // units, storage buffer bindings (indexed and generic) and image units its passes bound hold the back half's
    // objects, those texture units' sampler bindings are 0, the last pass's program is current and the active texture
    // unit is the last one it bound. After compose (the last pass of a frame that composes): GL_TEXTURE4 is active,
    // units 0-4 hold the back half's textures (2D arrays; the colour calculation window, 2D, on unit 3) and the
    // compose program is current. GL_COPY_READ_BUFFER and GL_COPY_WRITE_BUFFER end unbound.
    bool Record(const vdp2::Vdp2FrameRecord &frame);

    // The persistent composite: uint[704N * 512N] of packed XBGR (0xAABBGGRR), pitch N * HRes (0: none). A new one
    // after each SetScale that changes the scale.
    GLuint CompositeBuffer() const { return m_buffers[kComposite]; }
    // The native frame size the composite holds (the last batch of the last successful Record; 0 before any).
    uint32_t CompositeWidth() const { return m_compositeWidth; }
    uint32_t CompositeHeight() const { return m_compositeHeight; }

    // The sprite framebuffer (kSpriteFBBufferSize bytes in Ymir's slice layout), which the sprite pass reads at the
    // display framebuffer. In GPU VDP1 mode it is the GPU FBRAM: the VDP1 back half writes it (Vdp1GlBackend) and the
    // frames carry no sprite slices.
    GLuint SpriteFBBuffer() const { return m_buffers[kSpriteFB]; }
    // External: someone else (the VDP1 back half) initializes and writes the sprite framebuffer, so this back half
    // never zeroes it (call before the first Record; a pending zero fill is dropped). Not external again: the sprite
    // framebuffer is this back half's once more, zeroed with the next Record as a new back half's.
    void SetSpriteFBExternal(bool external) { m_pending.zeroSpriteFB = !external; }

    // Where failures are logged; stderr when unset.
    void SetLog(std::function<void(const std::string &)> log) { m_log = std::move(log); }
    // Where information is logged (the upload path, with the first Record); the failures' log when unset.
    void SetInfoLog(std::function<void(const std::string &)> log) { m_infoLog = std::move(log); }

    // Forgets every object without a GL call (its context is lost): the back half is no longer Ok() and its destructor
    // makes no GL call.
    void Abandon();

    // The textures, for tests: what each holds, its target and name.
    struct TextureForTest {
        const char *name;
        GLenum target;
        GLuint texture;
    };
    static constexpr uint32_t kTextureCount = 5;
    std::array<TextureForTest, kTextureCount> TexturesForTest() const;
    // The upload arena's size, for tests: the largest Record's so far (0 before the first).
    GLsizeiptr ArenaSizeForTest() const { return m_arenaSize; }
    // A composite clear will be issued by the next Record.
    bool CompositeClearPendingForTest() const { return m_pending.clearComposite; }
    // A rescale of the previous composite will be issued by the next Record.
    bool RescalePendingForTest() const { return m_pending.rescale; }
    // What the last successful Record did: its internal resolution, whether it rescaled the previous composite and
    // whether it issued a pending composite clear; with VDP1 upscaling its N x sprite passes and the compose
    // dispatches that read the N x sprite layers.
    struct RecordStatsForTest {
        uint32_t scale = 0;
        bool rescaled = false;
        bool pendingClear = false;
        uint32_t nativeSpritePasses = 0, nxSpritePasses = 0, nxComposes = 0;
    };
    const RecordStatsForTest &LastRecordStatsForTest() const { return m_lastStats; }

private:
    enum Program : uint32_t {
        kSprite,
        kNbgs,
        kNbgsFx,
        kRbgs,
        kCompose,
        kNBGFetch,
        kRescale,
        kSpriteNx,
        kComposeMesh,
        kNbgBitmaps,
        kRbgBitmaps,
        kSpriteMixed,
        kSpriteNxMixed,
        kNbgsNx, // at internal resolution N
        kNbgBitmapsNx,
        kProgramCount
    };
    // The native buffers first (AllocateGlStorage makes them in one call), then the scaled one.
    enum Buffer : uint32_t {
        kVRAM,
        kCRAMColors,
        kCRAMCoeffs,
        kRotBases,
        kLnclBack,
        kNBGLines,
        kSpriteFB,
        kNBGChars,
        kArena,     // the frame's snapshots: no storage until the first Record
        kComposite, // uint[704N * 512N]
        kBufferCount
    };
    enum Texture : uint32_t {
        kSpriteLayers,    // RGBA8UI 704x512, 2 layers (sprite, mesh)
        kSpriteAttrs,     // R32UI 704x512, 2 layers
        kRBGLineColor,    // RGBA8UI 352x512, 2 layers
        kColorCalcWindow, // R32UI 704x512 (2D)
        kBGLayers,        // RGBA8UI 704Nx512N, 6 layers (NBG0-3, RBG0-1)
    };
    static_assert(kBGLayers + 1 == kTextureCount && kComposite + 1 == kBufferCount);

    // Empty when everything was created, else what failed.
    std::string Init(uint32_t scale, uint32_t fallbackScale);
    // The background layers and the composite of internal resolution n, allocated and checked (GL_OUT_OF_MEMORY):
    // empty, else what failed (AllocateGlStorage's answer), with neither left.
    std::string CreateScaledResources(uint32_t n, GLuint &layers, GLuint &composite);
    // Sets what pass `program` reads and writes, from its binding table: the program, its storage buffers (the
    // parameter snapshot at `paramsOffset` in the arena), images and textures (no sampler object on their units). With
    // `nx` (the N x sprite pass and the compose that reads its output; Vulkan's N x sets, by binding): 23 is the N x
    // surface and the sprite layer and attribute images and textures (9/17, 14/22) are the N x ones.
    void BindPass(Program program, GLintptr paramsOffset, bool nx = false) const;
    // Vdp2VulkanBackend::Dispatch: the push block is the batch's common parameters with startY, outputSize (native),
    // renderScale and spriteScale set; `dots` threads per native pixel along each axis. `nx`: BindPass's.
    void Dispatch(Program program, GLintptr paramsOffset, const vdp2::VDP2CommonRenderParams &common, uint32_t startY,
                  uint32_t lines, uint32_t dots, uint32_t groupsZ, uint32_t outputSize, uint32_t scale,
                  uint32_t spriteScale = 0, bool nx = false) const;
    // Deletes the N x sprite textures (names 0 are ignored), with no surface after.
    void DestroySpriteNx();
    // Vdp2VulkanBackend::DispatchNBGFetch: native, one workgroup per row and NBG (lines, 1, kNBGFetchDispatchZ).
    void DispatchNBGFetch(GLintptr paramsOffset, const vdp2::VDP2CommonRenderParams &common, uint32_t startY,
                          uint32_t lines, uint32_t outputSize) const;
    // Deletes every object (a context is current).
    void Destroy();
    bool HoldsObjects() const;
    void Log(const std::string &text) const { LogGl(m_log, text); }
    void Info(const std::string &text) const;

    GlFunctions m_gl; // before the programs, which refer to it
    std::function<void(const std::string &)> m_log;
    std::function<void(const std::string &)> m_infoLog;
    std::string m_error;
    // The context the objects were created on (CurrentGlContextId at creation): the only one they are deleted on
    GlContextId m_context{};
    // The arena's placement alignment: kParamSnapshotAlignment, or GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT if larger
    uint32_t m_paramAlignment = vdp2::kParamSnapshotAlignment;

    std::array<std::unique_ptr<GlProgram>, kProgramCount> m_programs;
    std::array<GLuint, kBufferCount> m_buffers{};
    std::array<GLuint, kTextureCount> m_textures{};
    uint32_t m_scale = 1;
    // VDP1 upscaling (SetSpriteSurfaceNx): the N x VDP1 surface (not owned) and the N x sprite layer and attribute
    // textures (RGBA8UI and R32UI 704Nx512N, 2 layers each)
    GLuint m_spriteSurfaceNx = 0;
    std::array<GLuint, 2> m_spriteNxTextures{};
    bool m_failSpriteNx = false;

    // One-time work for the next Record: a new back half clears its composite to black and zeroes the sprite
    // framebuffer (not an external one: SetSpriteFBExternal); after a scale change the previous composite is
    // rescaled into the new one, before any clear.
    struct PendingWork {
        bool clearComposite = false;
        uint32_t clearColor = 0xFF000000u;
        bool zeroSpriteFB = false;
        bool rescale = false;
    };
    PendingWork m_pending{.clearComposite = true, .zeroSpriteFB = true};
    // The previous composite while a rescale is pending: its scale and the native frame size it holds.
    struct RescaleSource {
        GLuint composite = 0;
        uint32_t scale = 1;
        uint32_t width = 0, height = 0;
    };
    RescaleSource m_rescaleSource;
    RecordStatsForTest m_lastStats{};
    // The arena's size: the largest frame's so far (never shrunk), 0 before the first Record
    GLsizeiptr m_arenaSize = 0;
    bool m_uploadPathLogged = false;
    bool m_alignmentFailureLogged = false;
    // An arena growth failed and was logged; reset when a growth succeeds
    bool m_arenaFailureLogged = false;
    // The native frame size the composite holds.
    uint32_t m_compositeWidth = 0, m_compositeHeight = 0;
};

} // namespace brimir::gpu::gl
