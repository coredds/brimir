#pragma once

// The OpenGL back half of the GPU VDP1 renderer (stage 3a): owns the VDP1 resources on a GL 4.3 context, as
// Vdp1VulkanBackend (gpu/vdp1/vdp1_vulkan_backend.hpp) does on a device, at native resolution: the ten native VDP1
// programs (raster, batch_range, bucket, bucket_sums, scatter, resolve, erase, fb_write_mark, fb_write and
// fb_write_clear; GlProgram) and the storage buffers they bind (gpu/vdp1/vdp1_bindings.hpp).
//
// Every GL call goes through the back half's own copy of the GlFunctions table it was created with (the caller's
// table need not outlive the constructor) and needs that table's context current, except at the end (below).
//
// Resources: storage buffers specified once with glBufferData(size, nullptr, GL_DYNAMIC_COPY), the sizes
// Vdp1VulkanBackend allocates: the commands, spans, VDP1 VRAM and CPU write records (copied in per op), the fragments,
// unit counts, bucket, scan sums, unit offsets, batch state (also the bucket and resolve passes' indirect dispatch
// arguments) and the CPU write winners, 67.8 MiB in all. Each is zeroed at creation (glClearBufferSubData), as the
// bindings contract wants. FBRAM is not owned: it is the VDP2 back half's sprite framebuffer
// (Vdp2GlBackend::SpriteFBBuffer, set external there), which the VDP2 sprite pass reads at the display framebuffer.
// The fragment buffer needs a storage block size of 32 MiB, above GL 4.3's guaranteed 16 MiB: CheckLimits says
// whether the context has it, and the caller keeps VDP1 in software when it does not.
//
// Records: the GL executes work in the order it is issued, so a record call issues it at once (Vdp1VulkanBackend
// records a command buffer the owner submits). Record issues an op list, RecordFbramUpload copies FBRAM slices in and
// RecordReadback copies them out, each in the order of Vdp1VulkanBackend's native path (research §2.2) with its global
// barriers as glMemoryBarrier bits (research §2.3; named at each in the .cpp). Uploads go through one upload arena of
// this back half's own (decision 2): re-specified per call with glBufferData(nullptr, GL_STREAM_DRAW) at the largest
// size so far (orphaning: the work issued before keeps the old storage), filled with glBufferSubData and copied out
// with glCopyBufferSubData where Vulkan copies from its upload block. Contexts play no part in uploads; they key the
// readback buffers (decision 3): per context a kFbramBufferSize GL_STREAM_READ buffer, created at its first readback,
// mapped by the first ReadbackData after a readback and unmapped by that context's BeginContext, before the next copy
// into it (a copy into a mapped buffer is GL_INVALID_OPERATION) and at destruction.
//
// GL state: each pass binds its program and every storage buffer it reads, so a frontend's leftovers do not matter;
// a record call leaves GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER and GL_DISPATCH_INDIRECT_BUFFER unbound, also when it
// has nothing to do or cannot get its buffers (the program and the storage buffer units stay as the last pass set
// them). Calls on a back half that is not Ok() make no GL call at all.
//
// The end: the destructor deletes the objects only while the context they were created on is current (its identity,
// CurrentGlContextId at creation: the handle, or without one the creating thread; IsCurrentGlContext,
// gl_context_probe.hpp); with no context or another one current it forgets them and logs it (their context's
// destruction frees them; on another context the names would be that context's objects). Abandon forgets them without
// a GL call (a lost context).

#include "gl_context_probe.hpp"
#include "gl_functions.hpp"
#include "gl_program.hpp"

#include "gpu/vdp1/vdp1_front.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace brimir::gpu::gl {

class Vdp1GlBackend {
public:
    // The fragment buffer's size (vdp1::kFragmentBufferSize), the largest range a VDP1 program binds.
    static constexpr GLint64 kRequiredStorageBlockSize = 33554432;
    // Empty when the current context's GL_MAX_SHADER_STORAGE_BLOCK_SIZE (gl.glGetInteger64v) is at least
    // kRequiredStorageBlockSize, else "VDP1 on the GPU needs GL_MAX_SHADER_STORAGE_BLOCK_SIZE of 33554432 bytes; this
    // context has <N>: VDP1 stays in software".
    static std::string CheckLimits(const GlFunctions &gl);

    // Creates the programs and the buffers on the current context (`gl`'s, copied). `contexts`: the owner's contexts
    // (frame contexts and the sync context), at least one. `fbram`: the GPU FBRAM (vdp1::kFbramBufferSize bytes; the
    // VDP2 back half's sprite framebuffer), owned by the caller and alive as long as this back half. Check Ok(): on
    // failure Error() says what failed (logged too: to `log`, stderr when empty) and nothing is left of what was
    // created. GL error flags the caller left set are taken first (logged), so a GL_OUT_OF_MEMORY flag after the
    // allocations is their own: OutOfMemory().
    Vdp1GlBackend(const GlFunctions &gl, uint32_t contexts, GLuint fbram,
                  std::function<void(const std::string &)> log);
    // See the top of this file.
    ~Vdp1GlBackend();
    // The programs refer to the back half's table: neither copied nor moved.
    Vdp1GlBackend(const Vdp1GlBackend &) = delete;
    Vdp1GlBackend &operator=(const Vdp1GlBackend &) = delete;

    bool Ok() const { return m_error.empty(); }
    std::string Error() const { return m_error; }
    // The creation failed because the buffers could not be allocated (GL_OUT_OF_MEMORY).
    bool OutOfMemory() const { return m_outOfMemory; }
    uint32_t Contexts() const { return m_contexts; }
    // The GPU FBRAM it was created with.
    GLuint Fbram() const { return m_fbram; }
    // Wall time of the programs' compiles and links.
    double CompileSeconds() const;

    // Where failures are logged; stderr when unset.
    void SetLog(std::function<void(const std::string &)> log) { m_log = std::move(log); }

    // Forgets every object without a GL call (its context is lost): the back half is no longer Ok() and its destructor
    // makes no GL call.
    void Abandon();

    // A record call of `context` begins (its previous one has completed, or there was none): the context's readback
    // buffer is unmapped (the pointers ReadbackData returned for it are no longer valid) and the stats start again.
    // False for a context out of range.
    bool BeginContext(uint32_t context);
    // Issues every op of `ops`, in order (after BeginContext(context) for this record call). All or nothing: false, and
    // nothing issued, when the upload arena cannot grow (GL_OUT_OF_MEMORY; logged once until a Record or
    // RecordFbramUpload succeeds). An op whose data is out of range, and a VRAM copy out of range, is skipped and counted
    // (the first logged), as in Vdp1VulkanBackend.
    bool Record(const vdp1::Vdp1OpList &ops, uint32_t context);
    // Copies the slices in `mask` (bit i: slice i of vdp1_hw_params.hpp) from `slices` (kFbramBufferSize bytes, slice
    // i at i * kFbramSliceSize) into the GPU FBRAM, ordered with the work around it. All or nothing, as Record.
    bool RecordFbramUpload(std::span<const uint8_t> slices, uint32_t mask, uint32_t context);
    // Copies the slices in `mask` of the GPU FBRAM into `context`'s readback buffer (same offsets; ReadbackData once
    // the work is complete), after the work issued before it. False when the buffer cannot be created (nothing issued).
    bool RecordReadback(uint32_t context, uint32_t mask);
    // Slice `slice` (kFbramSliceSize bytes) of `context`'s readback buffer: the first call after a readback maps the
    // buffer (waiting for the copy if it has not completed), later ones return the same mapping. Null before the
    // context's first RecordReadback, or when the map fails.
    const uint8_t *ReadbackData(uint32_t context, uint32_t slice) const;

    // What the record calls since the last BeginContext issued.
    struct RecordStats {
        uint32_t batches = 0;
        uint32_t erases = 0;
        uint32_t fbWriteRuns = 0;
        uint32_t uploads = 0; // RecordFbramUpload calls
        GLsizeiptr uploadBytes = 0;
        uint32_t malformed = 0; // ops and VRAM copies skipped as malformed (data out of range)
    };
    const RecordStats &StatsForTest() const { return m_stats; }
    // Ops and VRAM copies Record skipped as malformed since creation (the front half never produces one; the first is
    // logged).
    uint64_t MalformedTotal() const { return m_malformedTotal; }

    // The owned buffers, for tests: what buffer `index` (below kBufferCount) holds, its name and the size it was
    // specified with.
    struct TestBuffer {
        const char *name;
        GLuint buffer;
        GLsizeiptr size;
    };
    static constexpr uint32_t kBufferCount = 11;
    TestBuffer BufferForTest(uint32_t index) const;

private:
    enum Program : uint32_t {
        kRaster,
        kBatchRange,
        kBucket,
        kBucketSums,
        kScatter,
        kResolve,
        kErase,
        kFbWriteMark,
        kFbWrite,
        kFbWriteClear,
        kProgramCount
    };
    enum Buffer : uint32_t {
        kCommands,
        kSpans,
        kVRAM,
        kFbWrites,
        kFragments,
        kUnitCounts,
        kBucketBuffer,
        kScanSums,
        kUnitOffsets,
        kBatchState,
        kFbWinners,
    };
    static_assert(kFbWinners + 1 == kBufferCount);

    // Empty when everything was created, else what failed.
    std::string Init();
    // Takes the GL error flags set (glGetError until GL_NO_ERROR, 16 at most: a lost context may keep answering one):
    // whether one was GL_OUT_OF_MEMORY, and the flags taken, in hex, in `flags` when given.
    bool TakeErrors(std::string *flags = nullptr) const;
    // Deletes every object (a context is current).
    void Destroy();
    bool HoldsObjects() const;
    void Log(const std::string &text) const;

    // Specifies the upload arena for `size` bytes (created at the first call) and leaves it bound on
    // GL_COPY_READ_BUFFER for the caller's glBufferSubData and copies. False, with the copy and indirect bindings
    // unbound, when it cannot grow (GL_OUT_OF_MEMORY; logged once until a call succeeds).
    bool SpecifyArena(GLsizeiptr size);
    // [offset, + size) of the arena (bound on GL_COPY_READ_BUFFER) into `target` at `destination`.
    void CopyFromArena(GLuint target, GLintptr source, GLintptr destination, GLsizeiptr size) const;
    // The end of a record call: GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER and GL_DISPATCH_INDIRECT_BUFFER unbound.
    void UnbindCopyAndIndirect() const;
    // The barrier before and after a record call's work (Vdp1VulkanBackend's Prologue and Epilogue).
    void WorkBarrier() const;
    // The program and every storage buffer it uses, bound by Vulkan binding.
    void BindPass(Program program) const;
    // A pass with its push block (none when pushBytes is 0), followed by its barrier.
    void Dispatch(Program program, const void *push, size_t pushBytes, uint32_t x, uint32_t y = 1) const;
    // ... with the group counts at word `argsWord` of the batch state.
    void DispatchIndirect(Program program, const void *push, size_t pushBytes, uint32_t argsWord) const;
    void Malformed(const char *what, uint32_t index);
    // Unmaps `context`'s readback buffer when it is mapped (a context is current).
    void Unmap(uint32_t context) const;

    struct Readback {
        GLuint buffer = 0;
        bool copied = false;                     // a RecordReadback copied into it
        mutable const uint8_t *mapped = nullptr; // ReadbackData's mapping, until the next unmap
    };

    GlFunctions m_gl; // before the programs, which refer to it
    std::function<void(const std::string &)> m_log;
    std::string m_error;
    bool m_outOfMemory = false;
    uint32_t m_contexts = 0;
    // The GPU FBRAM: not owned
    GLuint m_fbram = 0;
    // The context the objects were created on (CurrentGlContextId at creation): the only one they are deleted on
    GlContextId m_context{};

    std::array<std::unique_ptr<GlProgram>, kProgramCount> m_programs;
    std::array<GLuint, kBufferCount> m_buffers{};
    // Per context, created at its first RecordReadback
    std::vector<Readback> m_readbacks;

    // The upload arena (0 until the first upload) and the size it was last specified with (0: not yet, or it failed)
    GLuint m_arena = 0;
    GLsizeiptr m_arenaSize = 0;
    bool m_arenaFailureLogged = false;
    // A Record's uploads in arena order, filled before the arena is specified
    std::vector<uint8_t> m_staging;

    RecordStats m_stats;
    uint64_t m_malformedTotal = 0;
};

} // namespace brimir::gpu::gl
