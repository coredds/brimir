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
// arguments) and the CPU write winners, 68.3 MiB in all. Each is zeroed at creation (glClearBufferSubData), as the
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
//
// N x sprite surface (stage 4b; Vdp1VulkanBackend's, vdp1_vulkan_backend.hpp): with SetNxScale (N > 1) the back half
// also owns the N x surface (Vdp1NxFbramBufferSize) and its N x unit counts, offsets and scan sums (GL_DYNAMIC_COPY,
// the counts, offsets and sums zeroed at the allocation), and the 12 N x programs, compiled at the first N > 1 (D6).
// Every op is then issued at N x too, in the same Record and right after its native passes: a draw batch's generator
// sub-batches (vdp1_nx_front.hpp; the N x spans copied into the span buffer), an erase's erase_nx, a CPU write run's
// fb_write_nx. RecordFbramUpload rebuilds the uploaded slices (rebuild_nx); a new surface is rebuilt whole from the GPU
// FBRAM by the next Record or RecordFbramUpload, or by RecordPendingWork.
//
// VDP1 crack fill (SetCrackFill; Vdp1VulkanBackend's): while there is an N x surface, a cover map per framebuffer and
// the 6 programs that mark, update and fill (compiled at the first use of the option, then kept). Off, there are no
// maps and CrackFill ops do nothing.

#include "gl_context_probe.hpp"
#include "gl_functions.hpp"
#include "gl_program.hpp"
#include "gl_resources.hpp"
#include "gl_timestamps.hpp"

#include "gpu/vdp1/vdp1_front.hpp"
#include "gpu/vdp1/vdp1_nx_front.hpp"
#include "gpu/vdp1/vdp1_nx_path.hpp"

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
    // Wall time of the programs' compiles and links, the N x programs' included.
    double CompileSeconds() const;

    // Where failures are logged; stderr when unset.
    void SetLog(std::function<void(const std::string &)> log) { m_log = std::move(log); }
    // Where information is logged (the N x programs' compile time); the failure log when unset.
    void SetInfoLog(std::function<void(const std::string &)> log) { m_infoLog = std::move(log); }

    // The N x sprite surface (the top of this file; Vdp1VulkanBackend::SetNxScale's semantics). N > 1 (up to
    // kMaxNxScale): frees the N x resources first, then makes them for N: the test limit (SetNxAllocationLimitForTest),
    // the N x programs at the first N > 1 (logged once: "OpenGL VDP1: the 12 VDP1 upscaling programs compiled in N
    // ms"), the four buffers (checked for GL_OUT_OF_MEMORY) and the zero fill; the surface's rebuild is then pending
    // work. 0 or 1: frees them (records are native only). The same N again keeps the surface. False for a back half
    // that is not Ok(), N above kMaxNxScale, or resources or programs that cannot be made: the N x path is then off
    // (NxScale() 0; NxFailure() says why; a failed compile deletes the N x programs made, the next N > 1 tries again);
    // the native path is unaffected. Needs the context current.
    bool SetNxScale(uint32_t scale);
    // The N x scale (0: no N x surface).
    uint32_t NxScale() const { return m_nxScale; }
    // The N x surface (0 without one): the layout of vdp1_hw_params.hpp (Vdp1NxFbramByteAddress).
    GLuint NxSurfaceBuffer() const { return m_nxBuffers[kNxSurface]; }
    // VDP1 crack fill (Vdp1VulkanBackend::SetCrackFill's semantics). Needs the context current.
    bool SetCrackFill(bool enabled);
    bool CrackFill() const { return m_coverBuffers[0] != 0; }
    // The last failure to make the maps or programs: NxFailure's texts.
    const std::string &CrackFillFailure() const { return m_crackFillFailure; }
    // Framebuffer fb's cover map (0 without one): uint[], Vdp1NxCoverIndex.
    GLuint CoverBuffer(uint32_t fb) const { return m_coverBuffers[fb & 1]; }
    // Test hook: the next draw batch's first command number (Vdp1CoverIds).
    void SetCoverIdForTest(uint32_t next) { m_coverIds.SetForTesting(next); }
    // The N x buffers' bytes, the cover maps included (0 without them).
    uint64_t NxMemoryBytes() const;
    // The last SetNxScale failure: "GL_OUT_OF_MEMORY" for an allocation (or the test limit), else the failure's text
    // (a program's GlProgram::Create error, "glGenBuffers failed").
    const std::string &NxFailure() const { return m_nxFailure; }
    // Wall time of the N x programs' compiles and links (0 before they are made).
    double NxCompileSeconds() const;
    // The rebuild of a new N x surface waits for the next record call. RecordPendingWork issues only it (with the
    // barriers of a Record), for a record call without ops; false when nothing was pending (nothing issued).
    bool HasPendingWork() const { return m_nxPendingRebuild != 0; }
    bool RecordPendingWork(uint32_t context);
    // Test hook: SetNxScale fails when its buffers need more than `bytes`, and the crack fill's maps when they do not
    // fit in it with those (0: no limit).
    void SetNxAllocationLimitForTest(uint64_t bytes) { m_nxAllocationLimit = bytes; }
    // The overwrite-class fast path (kBatchOverwrite; on by default): off, every N x sub-batch is resolved ordered.
    void SetNxOverwritePath(bool enabled) { m_nxOverwritePath = enabled; }
    // N x sub-batches issued since creation, by path (tests).
    const vdp1::Vdp1NxPathTotals &NxPathTotalsForTest() const { return m_nxPathTotals; }
    // The N x surface's bytes (mapped for reading: the work issued before has completed); empty without one. Needs the
    // context current.
    std::vector<uint8_t> ReadNxSurfaceForTest() const;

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
        uint32_t malformed = 0; // ops, VRAM copies and (at N x) native spans skipped as malformed (data out of range)
        // N x passes (Vdp1VulkanBackend::RecordStats')
        uint32_t nxSubBatches = 0;
        uint32_t nxMaxSubBatchesPerBatch = 0;
        uint64_t nxSpans = 0;
        uint64_t nxSlots = 0;
        uint32_t nxErases = 0;
        uint32_t nxFbWriteRuns = 0;
        uint32_t nxRebuilds = 0;            // rebuild_nx dispatches (new surface, uploads)
        uint32_t nxOverwriteSubBatches = 0; // N x sub-batches on the overwrite-class fast path (resolve_fast_nx)
        uint32_t nxOverwriteOddBytes = 0;   // ... of them 8 bpp (odd-byte winners in the unit offsets)
        uint32_t nxHybridSubBatches = 0;    // N x sub-batches on the hybrid path (filter_nx, then ordered)
        // N x spans whose slots alone exceed a sub-batch's slot capacity (Vdp1NxStats::oversizedSpans)
        uint32_t nxOversizedSpans = 0;
        uint32_t nxOffsetFills = 0; // zero fills of a half of the N x unit offsets (hybrid and 8 bpp sub-batches)
        uint32_t crackFills = 0;    // CrackFill ops issued (two passes each)
    };
    const RecordStats &StatsForTest() const { return m_stats; }
    // Ops and VRAM copies Record skipped as malformed since creation (the front half never produces one; the first is
    // logged).
    uint64_t MalformedTotal() const { return m_malformedTotal; }

    // GPU time (diagnostics: --probe's vdp1_gpu_us; Vdp1VulkanBackend's): EnableTimestamps turns GPU timestamps on
    // (GlTimestamps; false for a back half that is not Ok() or a context without timestamps, which is not asked again).
    // Then each record call (Record, RecordFbramUpload, RecordReadback, RecordPendingWork) is a span, and BeginContext
    // collects the spans whose results are available (no wait). TakeGpuSeconds: the seconds collected since the last
    // call. Never enabled, the spans make no GL call.
    bool EnableTimestamps();
    double TakeGpuSeconds();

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
        kResolveLarge,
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
    // The N x programs, in Vdp1VulkanBackend::NxPass order (vdp1_bindings.hpp kNxPipelineBindings); batch_range,
    // bucket and scatter are the native programs, bucket and scatter bound on the N x buffers.
    enum NxProgram : uint32_t {
        kNxRaster,
        kNxBucketSums,
        kNxBucketSumsAdd,
        kNxResolve,
        kNxErase,
        kNxFbWrite,
        kNxRebuild,
        kNxResolveFast,
        kNxFilter,
        kNxRasterOverwrite,
        kNxRasterHybrid,
        kNxResolveLarge,
        kNxProgramCount
    };
    enum NxBuffer : uint32_t { kNxUnitCounts, kNxUnitOffsets, kNxScanSums, kNxSurface, kNxBufferCount };
    // The crack fill's programs (vdp1_bindings.hpp kCoverPipelineBindings order)
    enum CoverProgram : uint32_t {
        kCoverRaster,
        kCoverRasterOverwrite,
        kCoverRasterHybrid,
        kCoverErase,
        kCoverFbWrite,
        kCoverCrackFill,
        kCoverProgramCount
    };

    // Empty when everything was created, else what failed.
    std::string Init();
    // Deletes every object (a context is current).
    void Destroy();
    bool HoldsObjects() const;
    void Log(const std::string &text) const { LogGl(m_log, text); }
    void Info(const std::string &text) const;

    // The N x programs (once; logged): empty, or the failure (every N x program made deleted).
    std::string CreateNxPrograms();
    // The N x buffers for `scale` after the test limit and the programs: empty, or the failure.
    std::string AllocateNx(uint32_t scale);
    // Deletes the N x buffers (a context is current; the programs stay).
    void DestroyNxResources();
    // The crack fill's programs (once; logged) and maps for the current N x scale: empty, or the failure (none left).
    std::string AllocateCover();
    void DestroyCover();
    // The maps' halves of the slices in `sliceMask` (0-3): covered by no command.
    void ReserveCover(uint32_t sliceMask) const;
    // A record call's start: the work barrier, then the pending rebuild of a new surface.
    void Prologue();
    void RecordNxRebuild(uint32_t sliceMask);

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
    // The program and every storage buffer it uses, bound by Vulkan binding: the GPU FBRAM, the N x surface, and with
    // `nx` the N x unit counts, offsets and scan sums for the native ones; `coverFb`'s cover map.
    void BindPass(const GlProgram &program, bool nx, uint32_t coverFb = 0) const;
    // A pass with its push block (none when pushBytes is 0), followed by its barrier; N x programs always on the N x
    // buffers.
    void Dispatch(const GlProgram &program, bool nx, const void *push, size_t pushBytes, uint32_t x, uint32_t y = 1,
                  uint32_t coverFb = 0) const;
    void Dispatch(Program program, const void *push, size_t pushBytes, uint32_t x, uint32_t y = 1) const {
        Dispatch(*m_programs[program], false, push, pushBytes, x, y);
    }
    void DispatchNx(NxProgram program, const void *push, size_t pushBytes, uint32_t x, uint32_t y = 1) const {
        Dispatch(*m_nxPrograms[program], true, push, pushBytes, x, y);
    }
    void DispatchCover(CoverProgram program, uint32_t fb, const void *push, size_t pushBytes, uint32_t x,
                       uint32_t y = 1) const {
        Dispatch(*m_coverPrograms[program], true, push, pushBytes, x, y, fb & 1);
    }
    // ... with the group counts at word `argsWord` of the batch state.
    void DispatchIndirect(const GlProgram &program, bool nx, const void *push, size_t pushBytes,
                          uint32_t argsWord) const;
    void DispatchIndirect(Program program, const void *push, size_t pushBytes, uint32_t argsWord) const {
        DispatchIndirect(*m_programs[program], false, push, pushBytes, argsWord);
    }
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
    std::function<void(const std::string &)> m_infoLog;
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

    // GPU time (EnableTimestamps): the record calls' spans, the context has none, the seconds collected
    GlTimestamps m_timestamps;
    bool m_timestampsUnavailable = false;
    double m_gpuSeconds = 0.0;

    // N x (SetNxScale)
    uint32_t m_nxScale = 0;
    std::array<std::unique_ptr<GlProgram>, kNxProgramCount> m_nxPrograms; // made once, at the first N > 1
    std::array<GLuint, kNxBufferCount> m_nxBuffers{};
    uint64_t m_nxAllocationLimit = 0;
    std::string m_nxFailure;
    uint32_t m_nxPendingRebuild = 0; // slices rebuilt from the GPU FBRAM by the next record call
    bool m_nxOverwritePath = true;
    vdp1::Vdp1NxPathTotals m_nxPathTotals;
    // The halves of the N x unit offsets may hold non-zero words (the bucket pass wrote the first, a hybrid sub-batch
    // left winners): a sub-batch that keeps winners in a half zeroes it first
    bool m_nxOffsetsDirty = false;
    bool m_nxOddWinnersDirty = false;
    vdp1::Vdp1NxArena m_nxArena;
    struct NxDraw {
        uint32_t firstSubBatch = 0; // into m_nxArena.subBatches
        uint32_t subBatches = 0;
        vdp1::Vdp1NxPath path = vdp1::Vdp1NxPath::Ordered;
    };
    std::vector<NxDraw> m_nxDraws; // per op of the Record

    // VDP1 crack fill (SetCrackFill)
    static constexpr uint32_t kCoverSlices = 0xF; // main and alternate, both framebuffers: no mesh map
    bool m_crackFillWanted = false;
    std::array<std::unique_ptr<GlProgram>, kCoverProgramCount> m_coverPrograms; // made once
    std::array<GLuint, 2> m_coverBuffers{};
    std::string m_crackFillFailure;
    vdp1::Vdp1CoverIds m_coverIds;
};

} // namespace brimir::gpu::gl
