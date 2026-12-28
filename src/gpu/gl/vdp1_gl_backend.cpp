#include "vdp1_gl_backend.hpp"

#include "gl_context_probe.hpp"
#include "gl_resources.hpp"

#include "gpu/shaders/generated_gl/vdp1_batch_range.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_bucket.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_bucket_sums.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_erase.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write_clear.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write_mark.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_scatter.glsl.h"
// N x (stage 4b)
#include "gpu/shaders/generated_gl/vdp1_bucket_sums_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_bucket_sums_nx_add.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_cover_erase.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_cover_fb_write.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_crack_fill.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_erase_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_fb_write_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_filter_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx_hybrid.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx_overwrite.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx_cover.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx_hybrid_cover.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_raster_nx_overwrite_cover.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_rebuild_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve_fast_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve_large.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve_large_nx.glsl.h"
#include "gpu/shaders/generated_gl/vdp1_resolve_nx.glsl.h"
#include "gpu/vdp1/vdp1_bindings.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

namespace brimir::gpu::gl {

using namespace vdp1;

namespace {

struct BufferDesc {
    const char *name;
    GLsizeiptr size;
};

// In Buffer order: the sizes Vdp1VulkanBackend::Init allocates.
constexpr std::array<BufferDesc, Vdp1GlBackend::kBufferCount> kBuffers{{
    {"commands", kCommandBufferSize},
    {"spans", kSpanBufferSize},
    {"VDP1 VRAM", kVRAMBufferSize},
    {"CPU write records", kFbWriteBufferSize},
    {"fragments", kFragmentBufferSize},
    {"unit counts", kUnitCountsBufferSize},
    {"bucket", kBucketBufferSize},
    {"scan sums", kScanSumsBufferSize},
    {"unit offsets", kUnitOffsetsBufferSize},
    {"batch state", kBatchStateBufferSize},
    {"CPU write winners", kFbWinnersBufferSize},
}};

constexpr GLsizeiptr LargestBuffer() {
    GLsizeiptr largest = kFbramBufferSize;
    for (const BufferDesc &buffer : kBuffers) {
        largest = std::max(largest, buffer.size);
    }
    return largest;
}
static_assert(LargestBuffer() == Vdp1GlBackend::kRequiredStorageBlockSize,
              "the block size VDP1 needs is its largest buffer's, bound whole");

// The Vulkan binding of each owned buffer, in Buffer order (FBRAM, not owned, is kBindingFbram).
constexpr std::array<uint32_t, Vdp1GlBackend::kBufferCount> kBufferBindings{
    kBindingCommands,  kBindingSpans,    kBindingVRAM,        kBindingFbWrites,   kBindingFragments, kBindingUnitCounts,
    kBindingBucket,    kBindingScanSums, kBindingUnitOffsets, kBindingBatchState, kBindingFbWinners};

// Uploads start on 16-byte boundaries of the arena, as in Vdp1VulkanBackend's upload blocks.
constexpr GLsizeiptr kUploadAlignment = 16;

constexpr GLsizeiptr AlignUp(GLsizeiptr value, GLsizeiptr alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

constexpr uint32_t Groups(uint32_t count, uint32_t perGroup) {
    return (count + perGroup - 1) / perGroup;
}

} // namespace

std::string Vdp1GlBackend::CheckLimits(const GlFunctions &gl) {
    // A 64-bit state: glGetIntegerv would clamp it to the largest GLint.
    GLint64 blockSize = 0;
    gl.glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &blockSize);
    if (blockSize >= kRequiredStorageBlockSize) {
        return {};
    }
    return "VDP1 on the GPU needs GL_MAX_SHADER_STORAGE_BLOCK_SIZE of " + std::to_string(kRequiredStorageBlockSize) +
           " bytes; this context has " + std::to_string(blockSize) + ": VDP1 stays in software";
}

Vdp1GlBackend::Vdp1GlBackend(const GlFunctions &gl, uint32_t contexts, GLuint fbram,
                             std::function<void(const std::string &)> log)
    : m_gl(gl), m_log(std::move(log)), m_contexts(contexts), m_fbram(fbram), m_context(CurrentGlContextId()),
      m_readbacks(contexts) {
    m_error = Init();
    if (!m_error.empty()) {
        Log("OpenGL VDP1 back half: " + m_error);
        Destroy();
    }
}

Vdp1GlBackend::~Vdp1GlBackend() {
    if (!HoldsObjects()) {
        return;
    }
    if (DeleteOnOwnContext(m_context, m_log, "OpenGL VDP1 back half")) {
        Destroy();
    } else {
        Abandon();
    }
}

double Vdp1GlBackend::CompileSeconds() const {
    double seconds = NxCompileSeconds();
    for (const auto &program : m_programs) {
        seconds += program ? program->CompileSeconds() : 0.0;
    }
    return seconds;
}

double Vdp1GlBackend::NxCompileSeconds() const {
    double seconds = 0.0;
    for (const auto &program : m_nxPrograms) {
        seconds += program ? program->CompileSeconds() : 0.0;
    }
    for (const auto &program : m_coverPrograms) {
        seconds += program ? program->CompileSeconds() : 0.0;
    }
    return seconds;
}

void Vdp1GlBackend::Info(const std::string &text) const {
    if (m_infoLog) {
        m_infoLog(text);
    } else {
        Log(text);
    }
}

std::string Vdp1GlBackend::CreateNxPrograms() {
    if (m_nxPrograms[0]) {
        return {};
    }
    // In NxProgram order (Vdp1VulkanBackend::CreateNxPipelines')
    static_assert(kNxProgramCount == kNxPipelineBindings.size(), "kNxPipelineBindings lists every N x pass, in order");
    const std::array<const shaders::GlProgramSource *, kNxProgramCount> sources{
        &shaders::kVdp1RasterNxGl,          &shaders::kVdp1BucketSumsNxGl,  &shaders::kVdp1BucketSumsNxAddGl,
        &shaders::kVdp1ResolveNxGl,         &shaders::kVdp1EraseNxGl,       &shaders::kVdp1FbWriteNxGl,
        &shaders::kVdp1RebuildNxGl,         &shaders::kVdp1ResolveFastNxGl, &shaders::kVdp1FilterNxGl,
        &shaders::kVdp1RasterNxOverwriteGl, &shaders::kVdp1RasterNxHybridGl, &shaders::kVdp1ResolveLargeNxGl};
    const auto start = std::chrono::steady_clock::now();
    for (uint32_t p = 0; p < kNxProgramCount; ++p) {
        std::string error;
        m_nxPrograms[p] = GlProgram::Create(m_gl, *sources[p], error);
        if (!m_nxPrograms[p]) {
            // None or all: the next N > 1 compiles them again
            for (auto &program : m_nxPrograms) {
                program.reset();
            }
            return error;
        }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    Info("OpenGL VDP1: the " + std::to_string(kNxProgramCount) + " VDP1 upscaling programs compiled in " +
         std::to_string(std::lround(ms)) + " ms");
    return {};
}

std::string Vdp1GlBackend::AllocateNx(uint32_t scale) {
    // In NxBuffer order
    const std::array<GlBufferSpec, kNxBufferCount> buffers{{
        {Vdp1NxUnitCountsBufferSize(scale), GL_DYNAMIC_COPY},
        {Vdp1NxUnitOffsetsBufferSize(scale), GL_DYNAMIC_COPY},
        {Vdp1NxScanSumsBufferSize(scale), GL_DYNAMIC_COPY},
        {Vdp1NxFbramBufferSize(scale), GL_DYNAMIC_COPY},
    }};
    uint64_t total = 0;
    for (const GlBufferSpec &buffer : buffers) {
        total += static_cast<uint64_t>(buffer.size);
    }
    // Vulkan's order: the test limit, the programs, the buffers
    if (m_nxAllocationLimit != 0 && total > m_nxAllocationLimit) {
        return "GL_OUT_OF_MEMORY";
    }
    if (std::string error = CreateNxPrograms(); !error.empty()) {
        return error;
    }
    // Out of memory is checked before the zero fills, which would fail on a buffer without storage
    if (std::string error = AllocateGlStorage(m_gl, buffers, m_nxBuffers, {}, {}); !error.empty()) {
        return error;
    }
    // The N x unit counts start zeroed (the raster counts into them, the resolve clears what it consumed); the offsets
    // and sums are written before they are read, zeroed so nothing reads uninitialised memory. The passes that read
    // them come after: the GL orders them.
    const GLuint zero = 0;
    for (const NxBuffer b : {kNxUnitCounts, kNxUnitOffsets, kNxScanSums}) {
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_nxBuffers[b]);
        m_gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, 0, buffers[b].size, GL_RED_INTEGER, GL_UNSIGNED_INT,
                                  &zero);
    }
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    return {};
}

std::string Vdp1GlBackend::AllocateCover() {
    const GLsizeiptr size = Vdp1NxCoverBufferSize(m_nxScale);
    if (m_nxAllocationLimit != 0 && NxMemoryBytes() + 2 * static_cast<uint64_t>(size) > m_nxAllocationLimit) {
        return "GL_OUT_OF_MEMORY";
    }
    if (!m_coverPrograms[0]) {
        // In CoverProgram order
        static_assert(kCoverProgramCount == kCoverPipelineBindings.size(), "kCoverPipelineBindings lists every pass");
        const std::array<const shaders::GlProgramSource *, kCoverProgramCount> sources{
            &shaders::kVdp1RasterNxCoverGl, &shaders::kVdp1RasterNxOverwriteCoverGl,
            &shaders::kVdp1RasterNxHybridCoverGl, &shaders::kVdp1CoverEraseGl,
            &shaders::kVdp1CoverFbWriteGl, &shaders::kVdp1CrackFillGl};
        const auto start = std::chrono::steady_clock::now();
        for (uint32_t p = 0; p < kCoverProgramCount; ++p) {
            std::string error;
            m_coverPrograms[p] = GlProgram::Create(m_gl, *sources[p], error);
            if (!m_coverPrograms[p]) {
                for (auto &program : m_coverPrograms) {
                    program.reset();
                }
                return error;
            }
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        Info("OpenGL VDP1: the " + std::to_string(kCoverProgramCount) + " VDP1 crack fill programs compiled in " +
             std::to_string(std::lround(ms)) + " ms");
    }
    const std::array<GlBufferSpec, 2> buffers{{{size, GL_DYNAMIC_COPY}, {size, GL_DYNAMIC_COPY}}};
    if (std::string error = AllocateGlStorage(m_gl, buffers, m_coverBuffers, {}, {}); !error.empty()) {
        DestroyCover();
        return error;
    }
    ReserveCover(kCoverSlices); // what the surface holds now was drawn by no command the map knows
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    m_coverIds = {};
    return {};
}

void Vdp1GlBackend::DestroyCover() {
    m_gl.glDeleteBuffers(static_cast<GLsizei>(m_coverBuffers.size()), m_coverBuffers.data()); // names 0 are ignored
    m_coverBuffers.fill(0);
}

bool Vdp1GlBackend::SetCrackFill(bool enabled) {
    if (!Ok()) {
        return false;
    }
    m_crackFillWanted = enabled;
    if (!enabled) {
        if (CrackFill()) {
            DestroyCover();
        }
        return true;
    }
    if (m_nxScale == 0 || CrackFill()) {
        return true;
    }
    std::string stale;
    TakeGlErrors(m_gl, &stale); // the caller's, as SetNxScale
    if (!stale.empty()) {
        Log("OpenGL VDP1: GL error flags left set before the crack fill's allocation (" + stale + "), taken");
    }
    m_crackFillFailure = AllocateCover();
    return m_crackFillFailure.empty();
}

void Vdp1GlBackend::ReserveCover(uint32_t sliceMask) const {
    const GLsizeiptr half = Vdp1NxCoverBufferSize(m_nxScale) / 2;
    const GLuint reserved = kCoverReservedId << 2;
    m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT); // the passes' writes of the maps before the fills
    for (uint32_t slice = 0; slice < 4; ++slice) {
        if ((sliceMask >> slice) & 1u) {
            m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_coverBuffers[slice & 1]);
            m_gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, slice >= 2 ? half : 0, half, GL_RED_INTEGER,
                                      GL_UNSIGNED_INT, &reserved);
        }
    }
}

void Vdp1GlBackend::DestroyNxResources() {
    if (CrackFill()) {
        DestroyCover();
    }
    m_gl.glDeleteBuffers(kNxBufferCount, m_nxBuffers.data()); // names 0 are ignored
    m_nxBuffers.fill(0);
    m_nxScale = 0;
    m_nxPendingRebuild = 0;
    m_nxOffsetsDirty = m_nxOddWinnersDirty = false; // new buffers are zeroed at their allocation
}

bool Vdp1GlBackend::SetNxScale(uint32_t scale) {
    if (scale <= 1) {
        scale = 0;
    }
    if (!Ok() || scale > kMaxNxScale) {
        return false;
    }
    if (scale == m_nxScale) {
        return true;
    }
    // Free first, allocate second: the contents are regenerable from the GPU FBRAM, so the peak is the larger of them
    DestroyNxResources();
    if (scale == 0) {
        return true;
    }
    // Error flags left set before the call are the caller's: taken now, so the check after the allocations sees only
    // theirs (as the creation)
    std::string stale;
    TakeGlErrors(m_gl, &stale);
    if (!stale.empty()) {
        Log("OpenGL VDP1: GL error flags left set before the N x allocation (" + stale + "), taken");
    }
    if (std::string failure = AllocateNx(scale); !failure.empty()) {
        DestroyNxResources();
        m_nxFailure = std::move(failure);
        return false;
    }
    m_nxScale = scale;
    m_nxPendingRebuild = (1u << kFbramSliceCount) - 1;
    if (m_crackFillWanted) {
        m_crackFillFailure = AllocateCover(); // without the maps the N x path works as with the option off
    }
    return true;
}

uint64_t Vdp1GlBackend::NxMemoryBytes() const {
    if (m_nxScale == 0) {
        return 0;
    }
    return uint64_t{Vdp1NxUnitCountsBufferSize(m_nxScale)} + Vdp1NxUnitOffsetsBufferSize(m_nxScale) +
           Vdp1NxScanSumsBufferSize(m_nxScale) + Vdp1NxFbramBufferSize(m_nxScale) +
           (CrackFill() ? 2ull * Vdp1NxCoverBufferSize(m_nxScale) : 0);
}

bool Vdp1GlBackend::RecordPendingWork(uint32_t context) {
    if (!Ok() || context >= m_contexts || !HasPendingWork()) {
        return false;
    }
    const GlTimestampScope timed(m_timestamps, m_gl); // the GPU time (--probe): Vulkan's span, Prologue to Epilogue
    Prologue();
    UnbindCopyAndIndirect();
    WorkBarrier(); // Epilogue
    return true;
}

void Vdp1GlBackend::Prologue() {
    WorkBarrier();
    if (m_nxPendingRebuild != 0) {
        // A new surface: rebuilt from the GPU FBRAM as the work before left it. The pass's barrier orders its surface
        // writes before the N x passes'; an upload's copy after it overwrites FBRAM the pass only read (the GL orders
        // that).
        RecordNxRebuild(m_nxPendingRebuild);
        m_nxPendingRebuild = 0;
    }
}

void Vdp1GlBackend::RecordNxRebuild(uint32_t sliceMask) {
    const Vdp1RebuildNxPushConstants pc{sliceMask, m_nxScale};
    DispatchNx(kNxRebuild, &pc, sizeof(pc), Vdp1RebuildNxGroups(m_nxScale), kFbramSliceCount);
    ++m_stats.nxRebuilds;
}

std::vector<uint8_t> Vdp1GlBackend::ReadNxSurfaceForTest() const {
    if (!Ok() || m_nxScale == 0) {
        return {};
    }
    const GLsizeiptr size = Vdp1NxFbramBufferSize(m_nxScale);
    std::vector<uint8_t> bytes;
    m_gl.glBindBuffer(GL_COPY_READ_BUFFER, m_nxBuffers[kNxSurface]);
    if (const void *mapped = m_gl.glMapBufferRange(GL_COPY_READ_BUFFER, 0, size, GL_MAP_READ_BIT); mapped != nullptr) {
        bytes.assign(static_cast<const uint8_t *>(mapped), static_cast<const uint8_t *>(mapped) + size);
        m_gl.glUnmapBuffer(GL_COPY_READ_BUFFER);
    }
    m_gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
    return bytes;
}

std::string Vdp1GlBackend::Init() {
    if (m_contexts == 0) {
        return "no contexts";
    }
    if (m_fbram == 0) {
        return "no FBRAM buffer";
    }

    // Error flags left set before the creation are the caller's, not a failure of it: taken now, so the check after
    // the allocations sees only theirs.
    std::string stale;
    TakeGlErrors(m_gl, &stale);
    if (!stale.empty()) {
        Log("OpenGL VDP1 back half: GL error flags left set before its creation (" + stale + "), taken");
    }

    // In Program order
    const std::array<const shaders::GlProgramSource *, kProgramCount> sources{
        &shaders::kVdp1RasterGl,      &shaders::kVdp1BatchRangeGl, &shaders::kVdp1BucketGl,
        &shaders::kVdp1BucketSumsGl,  &shaders::kVdp1ScatterGl,    &shaders::kVdp1ResolveGl,
        &shaders::kVdp1EraseGl,       &shaders::kVdp1FbWriteMarkGl, &shaders::kVdp1FbWriteGl,
        &shaders::kVdp1FbWriteClearGl, &shaders::kVdp1ResolveLargeGl};
    for (uint32_t p = 0; p < kProgramCount; ++p) {
        std::string error;
        m_programs[p] = GlProgram::Create(m_gl, *sources[p], error);
        if (!m_programs[p]) {
            return error;
        }
    }

    std::array<GlBufferSpec, kBufferCount> buffers{};
    for (uint32_t b = 0; b < kBufferCount; ++b) {
        buffers[b] = {kBuffers[b].size, GL_DYNAMIC_COPY};
    }
    // Out of memory is checked before the zero fills, which would fail on a buffer without storage.
    const std::string error = AllocateGlStorage(m_gl, buffers, m_buffers, {}, {}, &m_outOfMemory);
    if (m_outOfMemory) {
        return "allocating the VDP1 buffers failed (GL_OUT_OF_MEMORY)";
    }
    if (!error.empty()) {
        return error;
    }

    // Every buffer starts zeroed (the bindings contract, vdp1_bindings.hpp): the sizes are multiples of 4, as
    // glClearBufferSubData with GL_R32UI needs. The passes that later read them come after: the GL orders them.
    const GLuint zero = 0;
    for (uint32_t b = 0; b < kBufferCount; ++b) {
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
        m_gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, 0, kBuffers[b].size, GL_RED_INTEGER,
                                  GL_UNSIGNED_INT, &zero);
    }
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    return {};
}

void Vdp1GlBackend::Destroy() {
    DestroyNxResources();
    for (auto &program : m_coverPrograms) {
        program.reset();
    }
    for (auto &program : m_nxPrograms) {
        program.reset();
    }
    for (auto &program : m_programs) {
        program.reset();
    }
    m_gl.glDeleteBuffers(kBufferCount, m_buffers.data()); // names 0 are ignored
    m_buffers.fill(0);
    for (uint32_t c = 0; c < m_readbacks.size(); ++c) {
        Unmap(c);
        m_gl.glDeleteBuffers(1, &m_readbacks[c].buffer);
        m_readbacks[c] = {};
    }
    m_gl.glDeleteBuffers(1, &m_arena);
    m_arena = 0;
    m_arenaSize = 0;
    m_timestamps.Delete(m_gl);
}

void Vdp1GlBackend::Abandon() {
    const auto forget = [](auto &programs) {
        for (auto &program : programs) {
            if (program) {
                program->Abandon();
                program.reset();
            }
        }
    };
    forget(m_programs);
    forget(m_nxPrograms);
    forget(m_coverPrograms);
    m_buffers.fill(0);
    m_nxBuffers.fill(0);
    m_coverBuffers.fill(0);
    m_nxScale = 0;
    m_nxPendingRebuild = 0;
    // A lost context's mappings are not unmapped: forgotten with the buffers
    for (Readback &readback : m_readbacks) {
        readback = {};
    }
    m_arena = 0;
    m_arenaSize = 0;
    m_timestamps.Forget();
    m_error = "abandoned (its GL context was lost)";
}

bool Vdp1GlBackend::HoldsObjects() const {
    return std::any_of(m_programs.begin(), m_programs.end(), [](const auto &program) { return program != nullptr; }) ||
           std::any_of(m_nxPrograms.begin(), m_nxPrograms.end(),
                       [](const auto &program) { return program != nullptr; }) ||
           std::any_of(m_buffers.begin(), m_buffers.end(), [](GLuint buffer) { return buffer != 0; }) ||
           std::any_of(m_nxBuffers.begin(), m_nxBuffers.end(), [](GLuint buffer) { return buffer != 0; }) ||
           std::any_of(m_coverPrograms.begin(), m_coverPrograms.end(),
                       [](const auto &program) { return program != nullptr; }) ||
           std::any_of(m_coverBuffers.begin(), m_coverBuffers.end(), [](GLuint buffer) { return buffer != 0; }) ||
           std::any_of(m_readbacks.begin(), m_readbacks.end(),
                       [](const Readback &readback) { return readback.buffer != 0; }) ||
           m_arena != 0 || m_timestamps.HoldsObjects();
}

bool Vdp1GlBackend::SpecifyArena(GLsizeiptr size) {
    if (m_arena == 0) {
        m_gl.glGenBuffers(1, &m_arena);
        if (m_arena == 0) {
            UnbindCopyAndIndirect();
            return false;
        }
    }
    // Re-specified (orphaned: the work issued before keeps its old storage) at the largest size so far.
    const GLsizeiptr needed = std::max<GLsizeiptr>(size, kUploadAlignment);
    const bool grows = needed > m_arenaSize;
    m_gl.glBindBuffer(GL_COPY_READ_BUFFER, m_arena); // the copies' source, until the end of the record call
    m_gl.glBufferData(GL_COPY_READ_BUFFER, std::max(m_arenaSize, needed), nullptr, GL_STREAM_DRAW);
    // GL_OUT_OF_MEMORY is checked only when the arena grows, as the VDP2 back half's (vdp2_gl_backend.cpp, Record):
    // glGetError every call would force a sync with the driver on drivers with threaded optimisation; a failure at the
    // same size goes unnoticed there too.
    if (grows) {
        if (TakeGlErrors(m_gl)) {
            m_arenaSize = 0; // no storage: specified again by the next call
            UnbindCopyAndIndirect();
            if (!m_arenaFailureLogged) {
                Log("OpenGL VDP1: the upload arena of " + std::to_string(needed >> 10) +
                    " KiB could not be allocated (GL_OUT_OF_MEMORY); VDP1 work is not recorded until it can be");
                m_arenaFailureLogged = true;
            }
            return false;
        }
        m_arenaSize = needed;
        m_arenaFailureLogged = false;
    }
    return true;
}

void Vdp1GlBackend::CopyFromArena(GLuint target, GLintptr source, GLintptr destination, GLsizeiptr size) const {
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, target);
    m_gl.glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, source, destination, size);
}

void Vdp1GlBackend::UnbindCopyAndIndirect() const {
    // Also a frontend's buffers there (Review Focus 2), whether or not this call used the binding
    m_gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    m_gl.glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
}

void Vdp1GlBackend::WorkBarrier() const {
    // Vulkan's Prologue and Epilogue: compute and transfer writes before every later compute and transfer access. The
    // shader writes before here (earlier VDP1 passes; FBRAM for the VDP2 sprite pass) before later shaders' storage
    // accesses, and before buffer commands: an FBRAM upload's copy over shader-written FBRAM, a readback's copy.
    // Copies before shader reads need nothing: the GL orders them.
    m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
}

void Vdp1GlBackend::BindPass(const GlProgram &glProgram, bool nx, uint32_t coverFb) const {
    glProgram.Use();
    const shaders::GlProgramSource &source = glProgram.Source();
    for (uint32_t i = 0; i < source.bindingCount; ++i) {
        const shaders::GlBinding &b = source.bindings[i];
        GLuint buffer = 0;
        if (b.vulkanBinding == kBindingFbram) {
            buffer = m_fbram;
        } else if (b.vulkanBinding == kBindingFbramNx) {
            buffer = m_nxBuffers[kNxSurface];
        } else if (b.vulkanBinding == kBindingCoverMap) {
            buffer = m_coverBuffers[coverFb];
        } else if (nx && b.vulkanBinding == kBindingUnitCounts) {
            buffer = m_nxBuffers[kNxUnitCounts];
        } else if (nx && b.vulkanBinding == kBindingUnitOffsets) {
            buffer = m_nxBuffers[kNxUnitOffsets];
        } else if (nx && b.vulkanBinding == kBindingScanSums) {
            buffer = m_nxBuffers[kNxScanSums];
        } else {
            const auto it = std::find(kBufferBindings.begin(), kBufferBindings.end(), b.vulkanBinding);
            assert(it != kBufferBindings.end() && "a storage buffer the VDP1 back half does not have");
            if (it == kBufferBindings.end()) {
                continue;
            }
            buffer = m_buffers[static_cast<size_t>(it - kBufferBindings.begin())];
        }
        // Whole buffers: the shaders bound-check with .length()
        glProgram.BindStorageBuffer(b.vulkanBinding, buffer, 0, 0);
    }
}

void Vdp1GlBackend::Dispatch(const GlProgram &program, bool nx, const void *push, size_t pushBytes, uint32_t x,
                             uint32_t y, uint32_t coverFb) const {
    BindPass(program, nx, coverFb);
    if (pushBytes != 0) {
        program.SetPush(push, pushBytes);
    }
    m_gl.glDispatchCompute(x, y, 1);
    // Vulkan's PassBarrier: the pass's storage writes before the next pass's storage accesses and its indirect
    // arguments (the batch_range pass writes the bucket and resolve passes' group counts).
    m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
}

void Vdp1GlBackend::DispatchIndirect(const GlProgram &program, bool nx, const void *push, size_t pushBytes,
                                     uint32_t argsWord) const {
    BindPass(program, nx);
    if (pushBytes != 0) {
        program.SetPush(push, pushBytes);
    }
    m_gl.glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, m_buffers[kBatchState]);
    m_gl.glDispatchComputeIndirect(static_cast<GLintptr>(argsWord * sizeof(uint32_t)));
    m_gl.glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    // PassBarrier, as Dispatch
    m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
}

void Vdp1GlBackend::Malformed(const char *what, uint32_t index) {
    ++m_stats.malformed;
    if (m_malformedTotal++ == 0) {
        Log(std::string("VDP1: skipped a malformed op (") + what + " " + std::to_string(index) +
            ": data out of range); later ones are only counted");
    }
}

void Vdp1GlBackend::Unmap(uint32_t context) const {
    const Readback &readback = m_readbacks[context];
    if (readback.mapped == nullptr) {
        return;
    }
    m_gl.glBindBuffer(GL_COPY_READ_BUFFER, readback.buffer);
    m_gl.glUnmapBuffer(GL_COPY_READ_BUFFER);
    m_gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
    readback.mapped = nullptr;
}

bool Vdp1GlBackend::BeginContext(uint32_t context) {
    if (!Ok() || context >= m_contexts) {
        return false;
    }
    // The context's previous record call has completed and its readback was read: the next copy into the buffer
    // needs it unmapped.
    Unmap(context);
    m_stats = {};
    // The GPU time (--probe) of the record calls whose spans have completed (no wait; none without timestamps)
    for (const double seconds : m_timestamps.Collect(m_gl)) {
        m_gpuSeconds += seconds;
    }
    return true;
}

// Vdp1VulkanBackend::Record's native path (vdp1_vulkan_backend.cpp), in its order: the sizing and one allocation for
// every op (all or nothing), the Prologue, per op its copies and passes, the Epilogue. Its barriers become the
// glMemoryBarrier bits of the later accesses they order (named at each); its beforeCopies (earlier passes' reads of the
// commands, spans, VRAM and CPU write records before a copy overwrites them) and afterCopies (the copies before the
// passes' reads) have none: the GL orders a copy after a shader's reads and before a later shader's reads, and no
// shader writes those four buffers.
bool Vdp1GlBackend::Record(const Vdp1OpList &ops, uint32_t context) {
    if (!Ok() || context >= m_contexts) {
        return false;
    }
    if (ops.ops.empty()) {
        UnbindCopyAndIndirect();
        return true;
    }
    // Ops whose data is out of range are skipped (Vdp1VulkanBackend's checks)
    const auto batchOk = [&](const Vdp1DrawBatch &b) {
        return uint64_t{b.cmdOffset} + b.cmdCount <= ops.commands.size() && b.cmdCount <= kMaxCommandsPerBatch &&
               uint64_t{b.spanOffset} + b.spanCount <= ops.spans.size() && b.spanCount <= kMaxSpansPerBatch &&
               b.fragmentCount <= kMaxFragmentsPerBatch && uint64_t{b.firstCopy} + b.copyCount <= ops.vramCopies.size();
    };
    const auto copyOk = [&](const Vdp1VramCopy &c) {
        return uint64_t{c.arenaOffset} + c.size <= ops.arena.size() && uint64_t{c.vramOffset} + c.size <= kVRAMBufferSize;
    };
    const auto runOk = [&](const Vdp1FbWritePushConstants &r) {
        return uint64_t{r.offset} + r.count <= ops.fbWrites.size() && r.count <= kMaxFbWritesPerBatch;
    };
    const auto drawOk = [&](const Vdp1Op &op) { return op.index < ops.batches.size() && batchOk(ops.batches[op.index]); };
    const auto fbWritesOk = [&](const Vdp1Op &op) {
        return op.index < ops.fbWriteRuns.size() && runOk(ops.fbWriteRuns[op.index]);
    };

    // At N x: the N x sub-batches of every draw first (their spans are staged after the draw's native spans)
    const uint32_t nx = m_nxScale;
    const uint64_t malformedSpansBefore = m_nxArena.stats.malformedSpans;
    const uint64_t oversizedSpansBefore = m_nxArena.stats.oversizedSpans;
    if (nx != 0) {
        m_nxArena.Clear();
        m_nxDraws.assign(ops.ops.size(), NxDraw{});
    }

    // Everything the ops copy, staged in the order the copies below take it, then uploaded in one piece before
    // anything is issued.
    m_staging.clear();
    const auto stage = [&](const void *data, size_t size) {
        const size_t offset = m_staging.size();
        m_staging.resize(offset + static_cast<size_t>(AlignUp(static_cast<GLsizeiptr>(size), kUploadAlignment)));
        if (size != 0) {
            std::memcpy(m_staging.data() + offset, data, size);
        }
    };
    for (size_t i = 0; i < ops.ops.size(); ++i) {
        const Vdp1Op &op = ops.ops[i];
        if (op.kind == Vdp1OpKind::Draw && drawOk(op)) {
            const Vdp1DrawBatch &b = ops.batches[op.index];
            for (uint32_t k = 0; k < b.copyCount; ++k) {
                const Vdp1VramCopy &c = ops.vramCopies[b.firstCopy + k];
                if (c.size != 0 && copyOk(c)) {
                    stage(ops.arena.data() + c.arenaOffset, c.size);
                }
            }
            stage(ops.commands.data() + b.cmdOffset, size_t{b.cmdCount} * sizeof(Vdp1CommandParams));
            stage(ops.spans.data() + b.spanOffset, size_t{b.spanCount} * sizeof(Vdp1Span));
            if (nx != 0) {
                const std::span<const Vdp1NxSubBatch> subs = GenerateNx(ops, op.index, nx, m_nxArena);
                NxDraw &draw = m_nxDraws[i];
                draw.firstSubBatch = static_cast<uint32_t>(m_nxArena.subBatches.size() - subs.size());
                draw.subBatches = static_cast<uint32_t>(subs.size());
                draw.path = m_nxOverwritePath
                                ? ClassifyNx(std::span(ops.commands).subspan(b.cmdOffset, b.cmdCount))
                                : Vdp1NxPath::Ordered;
                for (const Vdp1NxSubBatch &sb : subs) {
                    stage(m_nxArena.spans.data() + sb.spanOffset, size_t{sb.spanCount} * sizeof(Vdp1NxSpan));
                }
            }
        } else if (op.kind == Vdp1OpKind::FbWrites && fbWritesOk(op) && ops.fbWriteRuns[op.index].count != 0) {
            const Vdp1FbWritePushConstants &run = ops.fbWriteRuns[op.index];
            stage(ops.fbWrites.data() + run.offset, size_t{run.count} * sizeof(Vdp1FbWrite));
        }
    }
    const auto staged = static_cast<GLsizeiptr>(m_staging.size());
    if (staged != 0) {
        if (!SpecifyArena(staged)) {
            return false;
        }
        m_gl.glBufferSubData(GL_COPY_READ_BUFFER, 0, staged, m_staging.data());
        m_stats.uploadBytes += staged;
    }
    // The generator's skipped native spans count as malformed data (the first logged); a lone N x span above a
    // sub-batch's slot capacity (unreachable with 13-bit coordinates) is counted in the stats
    if (const uint64_t skipped = m_nxArena.stats.malformedSpans - malformedSpansBefore; skipped != 0) {
        m_stats.malformed += static_cast<uint32_t>(skipped);
        if (m_malformedTotal == 0) {
            Log("VDP1: skipped " + std::to_string(skipped) +
                " malformed native span(s) at N x (data out of range); later ones are only counted");
        }
        m_malformedTotal += skipped;
    }
    m_stats.nxOversizedSpans += static_cast<uint32_t>(m_nxArena.stats.oversizedSpans - oversizedSpansBefore);
    // The arena offsets, taken in the staging order
    GLintptr cursor = 0;
    const auto take = [&](size_t size) {
        const GLintptr offset = cursor;
        cursor += AlignUp(static_cast<GLsizeiptr>(size), kUploadAlignment);
        return offset;
    };

    const GlTimestampScope timed(m_timestamps, m_gl); // the GPU time (--probe): Vulkan's span, Prologue to Epilogue
    Prologue();
    for (size_t i = 0; i < ops.ops.size(); ++i) {
        const Vdp1Op &op = ops.ops[i];
        switch (op.kind) {
        case Vdp1OpKind::Draw: {
            if (!drawOk(op)) {
                Malformed("draw batch", op.index);
                break;
            }
            const Vdp1DrawBatch &b = ops.batches[op.index];
            // The chunks of one batch are disjoint (whole dirty 256-byte chunks, each once)
            for (uint32_t k = 0; k < b.copyCount; ++k) {
                const Vdp1VramCopy &c = ops.vramCopies[b.firstCopy + k];
                if (c.size == 0) {
                    continue;
                }
                if (!copyOk(c)) {
                    Malformed("VRAM copy", b.firstCopy + k);
                    continue;
                }
                CopyFromArena(m_buffers[kVRAM], take(c.size), c.vramOffset, c.size);
            }
            const size_t cmdBytes = size_t{b.cmdCount} * sizeof(Vdp1CommandParams);
            const size_t spanBytes = size_t{b.spanCount} * sizeof(Vdp1Span);
            const GLintptr cmdSource = take(cmdBytes);
            const GLintptr spanSource = take(spanBytes);
            if (cmdBytes != 0) {
                CopyFromArena(m_buffers[kCommands], cmdSource, 0, static_cast<GLsizeiptr>(cmdBytes));
            }
            if (spanBytes != 0) {
                CopyFromArena(m_buffers[kSpans], spanSource, 0, static_cast<GLsizeiptr>(spanBytes));
            }

            // The batch's commands and spans at offset 0 of their buffers
            Vdp1BatchPushConstants pc = Vdp1BatchConstants(b);
            assert(pc.scale == kRasterScale && pc.scale == 1); // the native scatter reads scale > 1 as N x units
            pc.cmdOffset = 0;
            pc.spanOffset = 0;
            if (const uint32_t groups = Groups(pc.spanCount, kWorkgroupSize); groups != 0) {
                Dispatch(kRaster, &pc, sizeof(pc), groups);
            }
            Dispatch(kBatchRange, nullptr, 0, 1);
            DispatchIndirect(kBucket, nullptr, 0, kBatchStateBucketArgs);
            Dispatch(kBucketSums, nullptr, 0, 1);
            if (const uint32_t groups = Groups(pc.fragmentCount, kScatterSlotsPerGroup); groups != 0) {
                Dispatch(kScatter, &pc, sizeof(pc), groups);
            }
            DispatchIndirect(kResolve, &pc, sizeof(pc), kBatchStateResolveArgs);
            DispatchIndirect(kResolveLarge, &pc, sizeof(pc), kBatchStateLargeArgs);
            ++m_stats.batches;
            if (nx != 0) {
                // The same batch at N x: its sub-batches in order (each resolves on its own; a continuation has none)
                const NxDraw &draw = m_nxDraws[i];
                // The overwrite-class fast path (research section 1.6): a unit's last fragment is its result
                const bool overwrite = draw.path == Vdp1NxPath::Overwrite || draw.path == Vdp1NxPath::OverwriteOddBytes;
                const bool oddBytes = draw.path == Vdp1NxPath::OverwriteOddBytes;
                const bool hybrid = draw.path == Vdp1NxPath::Hybrid || draw.path == Vdp1NxPath::HybridPixel8;
                const bool oddWinners = oddBytes || draw.path == Vdp1NxPath::HybridPixel8;
                const uint32_t drawFB = (b.drawFB & kBatchDrawFbMask) | (overwrite ? kBatchOverwrite : 0u) |
                                        (oddBytes ? kBatchOverwriteOddBytes : 0u) | (hybrid ? kBatchHybrid : 0u);
                const NxProgram raster = overwrite ? kNxRasterOverwrite : hybrid ? kNxRasterHybrid : kNxRaster;
                Vdp1CoverIds::Batch cover{};
                if (CrackFill()) {
                    cover = m_coverIds.Next(b.cmdCount, Vdp1FirstCommandContinues(ops, op.index));
                    if (cover.restart) {
                        ReserveCover(kCoverSlices);
                    }
                }
                for (uint32_t s = 0; s < draw.subBatches; ++s) {
                    const Vdp1NxSubBatch &sb = m_nxArena.subBatches[draw.firstSubBatch + s];
                    // The N x spans over the native ones in the span buffer, after the passes that read those
                    const size_t nxSpanBytes = size_t{sb.spanCount} * sizeof(Vdp1NxSpan);
                    const GLintptr nxSpanSource = take(nxSpanBytes);
                    if (nxSpanBytes != 0) {
                        CopyFromArena(m_buffers[kSpans], nxSpanSource, 0, static_cast<GLsizeiptr>(nxSpanBytes));
                    }
                    // The winners in the unit offsets start from zero
                    const GLsizeiptr half = Vdp1NxUnitCountsBufferSize(nx);
                    const bool fillFirst = hybrid && m_nxOffsetsDirty;
                    const bool fillSecond = oddWinners && m_nxOddWinnersDirty;
                    if (fillFirst || fillSecond) {
                        // Decision 5 of plan 4b: the bucket and filter passes' shader writes of the offsets before
                        // the fills (the passes' own barriers order shader accesses and indirect arguments only)
                        m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
                        const GLuint zero = 0;
                        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_nxBuffers[kNxUnitOffsets]);
                        if (fillFirst) {
                            m_gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, 0, half, GL_RED_INTEGER,
                                                      GL_UNSIGNED_INT, &zero);
                            m_nxOffsetsDirty = false;
                            ++m_stats.nxOffsetFills;
                        }
                        if (fillSecond) {
                            m_gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, half, half, GL_RED_INTEGER,
                                                      GL_UNSIGNED_INT, &zero);
                            m_nxOddWinnersDirty = false;
                            ++m_stats.nxOffsetFills;
                        }
                    }
                    const Vdp1BatchPushConstants npc{0, sb.spanCount, 0, sb.slotCount, drawFB, nx};
                    if (const uint32_t groups = Groups(sb.spanCount, kWorkgroupSize); groups != 0) {
                        if (CrackFill()) {
                            const CoverProgram variant = overwrite ? kCoverRasterOverwrite
                                                         : hybrid  ? kCoverRasterHybrid
                                                                   : kCoverRaster;
                            const Vdp1CoverRasterPushConstants cpc{npc, cover.base};
                            DispatchCover(variant, b.drawFB, &cpc, sizeof(cpc), groups);
                        } else {
                            DispatchNx(raster, &npc, sizeof(npc), groups);
                        }
                    }
                    Dispatch(kBatchRange, nullptr, 0, 1);
                    ++m_stats.nxSubBatches;
                    m_stats.nxSpans += sb.spanCount;
                    m_stats.nxSlots += sb.slotCount;
                    if (overwrite) {
                        DispatchIndirect(*m_nxPrograms[kNxResolveFast], true, &npc, sizeof(npc),
                                         kBatchStateResolveArgs);
                        ++m_stats.nxOverwriteSubBatches;
                        m_stats.nxOverwriteOddBytes += oddBytes ? 1 : 0;
                        ++m_nxPathTotals.overwrite;
                        m_nxPathTotals.overwriteOddBytes += oddBytes ? 1 : 0;
                        continue;
                    }
                    if (hybrid) {
                        // Only each unit's last overwrite-class fragment and the later ones are counted
                        if (const uint32_t groups = Groups(sb.slotCount, kScatterSlotsPerGroup); groups != 0) {
                            DispatchNx(kNxFilter, &npc, sizeof(npc), groups);
                        }
                        ++m_stats.nxHybridSubBatches;
                        ++m_nxPathTotals.hybrid;
                        m_nxPathTotals.hybridPixel8 += oddWinners ? 1 : 0;
                        // filter_nx leaves the odd bytes' winners
                        m_nxOddWinnersDirty = m_nxOddWinnersDirty || oddWinners;
                    } else {
                        ++m_nxPathTotals.ordered;
                    }
                    m_nxOffsetsDirty = true; // the bucket pass writes the range's offsets
                    DispatchIndirect(*m_programs[kBucket], true, nullptr, 0, kBatchStateBucketArgs);
                    DispatchNx(kNxBucketSums, &npc, sizeof(npc), nx * nx);
                    DispatchNx(kNxBucketSumsAdd, &npc, sizeof(npc), nx * nx);
                    if (const uint32_t groups = Groups(sb.slotCount, kScatterSlotsPerGroup); groups != 0) {
                        Dispatch(*m_programs[kScatter], true, &npc, sizeof(npc), groups);
                    }
                    DispatchIndirect(*m_nxPrograms[kNxResolve], true, &npc, sizeof(npc), kBatchStateResolveArgs);
                    DispatchIndirect(*m_nxPrograms[kNxResolveLarge], true, &npc, sizeof(npc), kBatchStateLargeArgs);
                }
                m_stats.nxMaxSubBatchesPerBatch = std::max(m_stats.nxMaxSubBatchesPerBatch, draw.subBatches);
            }
            break;
        }
        case Vdp1OpKind::Erase: {
            if (op.index >= ops.erases.size()) {
                Malformed("erase", op.index);
                break;
            }
            const Vdp1ErasePushConstants &e = ops.erases[op.index];
            if (e.x3 > e.x1 && e.y3 >= e.y1) {
                const uint32_t gx = Groups(e.x3 - e.x1, kEraseGroupSize), gy = Groups(e.y3 - e.y1 + 1, kEraseGroupSize);
                Dispatch(kErase, &e, sizeof(e), gx, gy);
                if (nx != 0) {
                    // The same region, value and write limit on the N x blocks
                    const Vdp1EraseNxPushConstants npc{e, nx};
                    DispatchNx(kNxErase, &npc, sizeof(npc), gx, gy);
                    if (CrackFill()) {
                        DispatchCover(kCoverErase, Vdp1EraseFb(e.flags), &npc, sizeof(npc), gx, gy);
                    }
                    ++m_stats.nxErases;
                }
            }
            ++m_stats.erases;
            break;
        }
        case Vdp1OpKind::FbWrites: {
            if (!fbWritesOk(op)) {
                Malformed("framebuffer write run", op.index);
                break;
            }
            const Vdp1FbWritePushConstants &run = ops.fbWriteRuns[op.index];
            if (run.count == 0) {
                break;
            }
            const size_t recordBytes = size_t{run.count} * sizeof(Vdp1FbWrite);
            CopyFromArena(m_buffers[kFbWrites], take(recordBytes), 0, static_cast<GLsizeiptr>(recordBytes));
            const Vdp1FbWritePushConstants pc{0, run.count};
            const uint32_t groups = Groups(run.count, kWorkgroupSize);
            Dispatch(kFbWriteMark, &pc, sizeof(pc), groups);
            Dispatch(kFbWrite, &pc, sizeof(pc), groups);
            Dispatch(kFbWriteClear, &pc, sizeof(pc), groups);
            if (nx != 0) {
                // After the native run: each record's N x blocks take its mask's bits of the final native word
                const Vdp1FbWriteNxPushConstants npc{pc, nx};
                DispatchNx(kNxFbWrite, &npc, sizeof(npc), groups);
                for (uint32_t fb = 0; CrackFill() && fb < 2; ++fb) {
                    if (Vdp1FbWritesReach(std::span(ops.fbWrites).subspan(run.offset, run.count), fb)) {
                        const Vdp1CoverFbWritePushConstants cpc{pc, nx, fb};
                        DispatchCover(kCoverFbWrite, fb, &cpc, sizeof(cpc), groups);
                    }
                }
                ++m_stats.nxFbWriteRuns;
            }
            ++m_stats.fbWriteRuns;
            break;
        }
        case Vdp1OpKind::CrackFill: {
            if (op.index >= ops.crackFills.size()) {
                Malformed("crack fill", op.index);
                break;
            }
            if (!CrackFill()) {
                break;
            }
            const Vdp1CrackFill &fill = ops.crackFills[op.index];
            const uint32_t gx = Groups(fill.width * nx, kCrackFillGroupSize);
            const uint32_t gy = Groups(fill.lines * nx, kCrackFillGroupSize);
            for (const uint32_t down : {0u, 1u}) {
                const Vdp1CrackFillPushConstants fpc{fill.fb & 1u, fill.rasterFlags, nx,
                                                     down, fill.width, fill.lines};
                DispatchCover(kCoverCrackFill, fill.fb, &fpc, sizeof(fpc), gx, gy);
            }
            ++m_stats.crackFills;
            break;
        }
        }
    }
    assert(cursor == staged);
    UnbindCopyAndIndirect();
    WorkBarrier(); // Epilogue
    return true;
}

bool Vdp1GlBackend::RecordFbramUpload(std::span<const uint8_t> slices, uint32_t mask, uint32_t context) {
    if (!Ok() || context >= m_contexts || slices.size() < kFbramBufferSize) {
        return false;
    }
    mask &= (1u << kFbramSliceCount) - 1;
    if (mask == 0) {
        UnbindCopyAndIndirect();
        return true;
    }
    const uint32_t count = static_cast<uint32_t>(std::popcount(mask));
    if (!SpecifyArena(GLsizeiptr{count} * kFbramSliceSize)) {
        return false;
    }
    // The slices in mask order at the start of the arena
    uint32_t taken = 0;
    for (uint32_t slice = 0; slice < kFbramSliceCount; ++slice) {
        if ((mask >> slice) & 1u) {
            m_gl.glBufferSubData(GL_COPY_READ_BUFFER, GLintptr{taken++} * kFbramSliceSize, kFbramSliceSize,
                                 slices.data() + size_t{slice} * kFbramSliceSize);
        }
    }
    // Prologue: the shader writes of FBRAM before (earlier VDP1 passes) and its reads (the VDP2 sprite pass) before the
    // copies overwrite it; a new N x surface's rebuild from the FBRAM before them
    const GlTimestampScope timed(m_timestamps, m_gl); // the GPU time (--probe): Vulkan's span, Prologue to Epilogue
    Prologue();
    taken = 0;
    for (uint32_t slice = 0; slice < kFbramSliceCount; ++slice) {
        if ((mask >> slice) & 1u) {
            CopyFromArena(m_fbram, GLintptr{taken++} * kFbramSliceSize, GLintptr{slice} * kFbramSliceSize,
                          kFbramSliceSize);
        }
    }
    if (m_nxScale != 0) {
        // The uploaded slices' N x blocks become their native words (the copies before the pass's reads: the GL orders
        // them)
        RecordNxRebuild(mask);
        if (CrackFill()) {
            ReserveCover(mask & kCoverSlices);
        }
    }
    UnbindCopyAndIndirect();
    WorkBarrier(); // Epilogue
    m_stats.uploadBytes += GLsizeiptr{count} * kFbramSliceSize;
    ++m_stats.uploads;
    return true;
}

bool Vdp1GlBackend::RecordReadback(uint32_t context, uint32_t mask) {
    mask &= (1u << kFbramSliceCount) - 1;
    if (!Ok() || context >= m_contexts) {
        return false;
    }
    if (mask == 0) {
        UnbindCopyAndIndirect();
        return true;
    }
    Readback &readback = m_readbacks[context];
    // A copy into a mapped buffer is GL_INVALID_OPERATION
    Unmap(context);
    if (readback.buffer == 0) {
        // Read by the CPU: GL_STREAM_READ (the driver's choice of memory)
        GLuint buffer = 0;
        m_gl.glGenBuffers(1, &buffer);
        if (buffer == 0) {
            UnbindCopyAndIndirect();
            return false;
        }
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, buffer);
        m_gl.glBufferData(GL_COPY_WRITE_BUFFER, kFbramBufferSize, nullptr, GL_STREAM_READ);
        if (TakeGlErrors(m_gl)) {
            UnbindCopyAndIndirect();
            m_gl.glDeleteBuffers(1, &buffer);
            return false;
        }
        readback.buffer = buffer;
    }
    // Vulkan's barrier before the copy (compute and transfer writes before transfer reads): the shader writes of FBRAM
    // before the copy reads it. Its barrier after the copy (transfer writes before host reads) is the map in
    // ReadbackData, which waits for the copy, after the owner's fence.
    const GlTimestampScope timed(m_timestamps, m_gl); // the GPU time (--probe): Vulkan's span, the barrier and copies
    m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    m_gl.glBindBuffer(GL_COPY_READ_BUFFER, m_fbram);
    m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, readback.buffer);
    for (uint32_t slice = 0; slice < kFbramSliceCount; ++slice) {
        if ((mask >> slice) & 1u) {
            const GLintptr offset = GLintptr{slice} * kFbramSliceSize;
            m_gl.glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, offset, offset, kFbramSliceSize);
        }
    }
    UnbindCopyAndIndirect();
    readback.copied = true;
    return true;
}

const uint8_t *Vdp1GlBackend::ReadbackData(uint32_t context, uint32_t slice) const {
    if (!Ok() || context >= m_contexts || slice >= kFbramSliceCount) {
        return nullptr;
    }
    const Readback &readback = m_readbacks[context];
    if (!readback.copied) {
        return nullptr;
    }
    if (readback.mapped == nullptr) {
        // Once per readback (decision 3: no persistent map): on GL_COPY_READ_BUFFER, unbound after
        m_gl.glBindBuffer(GL_COPY_READ_BUFFER, readback.buffer);
        readback.mapped =
            static_cast<const uint8_t *>(m_gl.glMapBufferRange(GL_COPY_READ_BUFFER, 0, kFbramBufferSize, GL_MAP_READ_BIT));
        m_gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
        if (readback.mapped == nullptr) {
            return nullptr;
        }
    }
    return readback.mapped + size_t{slice} * kFbramSliceSize;
}

bool Vdp1GlBackend::EnableTimestamps() {
    if (m_timestamps.Enabled()) {
        return true;
    }
    if (!Ok() || m_timestampsUnavailable) {
        return false;
    }
    m_timestampsUnavailable = !m_timestamps.Enable(m_gl);
    return !m_timestampsUnavailable;
}

double Vdp1GlBackend::TakeGpuSeconds() {
    return std::exchange(m_gpuSeconds, 0.0);
}

Vdp1GlBackend::TestBuffer Vdp1GlBackend::BufferForTest(uint32_t index) const {
    assert(index < kBufferCount);
    return {kBuffers[index].name, m_buffers[index], kBuffers[index].size};
}

} // namespace brimir::gpu::gl
