#include "vdp1_gl_backend.hpp"

#include "gl_context_probe.hpp"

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
#include "gpu/vdp1/vdp1_bindings.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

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

// glGetError flags to take at most (a lost context may keep answering one).
constexpr int kMaxErrorFlags = 16;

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
    Log(none ? "OpenGL VDP1 back half destroyed without a current GL context; its objects are left to the context's "
               "destruction"
             : "OpenGL VDP1 back half destroyed while another GL context is current; its objects are left to their own "
               "context's destruction");
    Abandon();
}

double Vdp1GlBackend::CompileSeconds() const {
    double seconds = 0.0;
    for (const auto &program : m_programs) {
        seconds += program ? program->CompileSeconds() : 0.0;
    }
    return seconds;
}

bool Vdp1GlBackend::TakeErrors(std::string *flags) const {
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
    TakeErrors(&stale);
    if (!stale.empty()) {
        Log("OpenGL VDP1 back half: GL error flags left set before its creation (" + stale + "), taken");
    }

    // In Program order
    const std::array<const shaders::GlProgramSource *, kProgramCount> sources{
        &shaders::kVdp1RasterGl,      &shaders::kVdp1BatchRangeGl, &shaders::kVdp1BucketGl,
        &shaders::kVdp1BucketSumsGl,  &shaders::kVdp1ScatterGl,    &shaders::kVdp1ResolveGl,
        &shaders::kVdp1EraseGl,       &shaders::kVdp1FbWriteMarkGl, &shaders::kVdp1FbWriteGl,
        &shaders::kVdp1FbWriteClearGl};
    for (uint32_t p = 0; p < kProgramCount; ++p) {
        std::string error;
        m_programs[p] = GlProgram::Create(m_gl, *sources[p], error);
        if (!m_programs[p]) {
            return error;
        }
    }

    m_gl.glGenBuffers(kBufferCount, m_buffers.data());
    for (uint32_t b = 0; b < kBufferCount; ++b) {
        if (m_buffers[b] == 0) {
            return "glGenBuffers failed";
        }
        // GL_COPY_WRITE_BUFFER: no binding a pass uses
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
        m_gl.glBufferData(GL_COPY_WRITE_BUFFER, kBuffers[b].size, nullptr, GL_DYNAMIC_COPY);
    }

    // The GL reports a failed allocation as an error flag (the others are not this back half's concern here). Checked
    // before the zero fills, which would fail on a buffer without storage.
    if (TakeErrors()) {
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        m_outOfMemory = true;
        return "allocating the VDP1 buffers failed (GL_OUT_OF_MEMORY)";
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
}

void Vdp1GlBackend::Abandon() {
    for (auto &program : m_programs) {
        if (program) {
            program->Abandon();
            program.reset();
        }
    }
    m_buffers.fill(0);
    // A lost context's mappings are not unmapped: forgotten with the buffers
    for (Readback &readback : m_readbacks) {
        readback = {};
    }
    m_arena = 0;
    m_arenaSize = 0;
    m_error = "abandoned (its GL context was lost)";
}

bool Vdp1GlBackend::HoldsObjects() const {
    return std::any_of(m_programs.begin(), m_programs.end(), [](const auto &program) { return program != nullptr; }) ||
           std::any_of(m_buffers.begin(), m_buffers.end(), [](GLuint buffer) { return buffer != 0; }) ||
           std::any_of(m_readbacks.begin(), m_readbacks.end(),
                       [](const Readback &readback) { return readback.buffer != 0; }) ||
           m_arena != 0;
}

void Vdp1GlBackend::Log(const std::string &text) const {
    if (m_log) {
        m_log(text);
    } else {
        std::fprintf(stderr, "[opengl] %s\n", text.c_str());
    }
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
        if (TakeErrors()) {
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

void Vdp1GlBackend::BindPass(Program program) const {
    const GlProgram &glProgram = *m_programs[program];
    glProgram.Use();
    const shaders::GlProgramSource &source = glProgram.Source();
    for (uint32_t i = 0; i < source.bindingCount; ++i) {
        const shaders::GlBinding &b = source.bindings[i];
        GLuint buffer = 0;
        if (b.vulkanBinding == kBindingFbram) {
            buffer = m_fbram;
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

void Vdp1GlBackend::Dispatch(Program program, const void *push, size_t pushBytes, uint32_t x, uint32_t y) const {
    BindPass(program);
    if (pushBytes != 0) {
        m_programs[program]->SetPush(push, pushBytes);
    }
    m_gl.glDispatchCompute(x, y, 1);
    // Vulkan's PassBarrier: the pass's storage writes before the next pass's storage accesses and its indirect
    // arguments (the batch_range pass writes the bucket and resolve passes' group counts).
    m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
}

void Vdp1GlBackend::DispatchIndirect(Program program, const void *push, size_t pushBytes, uint32_t argsWord) const {
    BindPass(program);
    if (pushBytes != 0) {
        m_programs[program]->SetPush(push, pushBytes);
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
    for (const Vdp1Op &op : ops.ops) {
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
    // The arena offsets, taken in the staging order
    GLintptr cursor = 0;
    const auto take = [&](size_t size) {
        const GLintptr offset = cursor;
        cursor += AlignUp(static_cast<GLsizeiptr>(size), kUploadAlignment);
        return offset;
    };

    WorkBarrier(); // Prologue
    for (const Vdp1Op &op : ops.ops) {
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
            ++m_stats.batches;
            break;
        }
        case Vdp1OpKind::Erase: {
            if (op.index >= ops.erases.size()) {
                Malformed("erase", op.index);
                break;
            }
            const Vdp1ErasePushConstants &e = ops.erases[op.index];
            if (e.x3 > e.x1 && e.y3 >= e.y1) {
                Dispatch(kErase, &e, sizeof(e), Groups(e.x3 - e.x1, kEraseGroupSize),
                         Groups(e.y3 - e.y1 + 1, kEraseGroupSize));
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
            ++m_stats.fbWriteRuns;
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
    // copies overwrite it
    WorkBarrier();
    taken = 0;
    for (uint32_t slice = 0; slice < kFbramSliceCount; ++slice) {
        if ((mask >> slice) & 1u) {
            CopyFromArena(m_fbram, GLintptr{taken++} * kFbramSliceSize, GLintptr{slice} * kFbramSliceSize,
                          kFbramSliceSize);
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
        if (TakeErrors()) {
            UnbindCopyAndIndirect();
            m_gl.glDeleteBuffers(1, &buffer);
            return false;
        }
        readback.buffer = buffer;
    }
    // Vulkan's barrier before the copy (compute and transfer writes before transfer reads): the shader writes of FBRAM
    // before the copy reads it. Its barrier after the copy (transfer writes before host reads) is the map in
    // ReadbackData, which waits for the copy, after the owner's fence.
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

Vdp1GlBackend::TestBuffer Vdp1GlBackend::BufferForTest(uint32_t index) const {
    assert(index < kBufferCount);
    return {kBuffers[index].name, m_buffers[index], kBuffers[index].size};
}

} // namespace brimir::gpu::gl
