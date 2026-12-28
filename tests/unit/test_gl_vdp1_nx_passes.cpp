// The N x VDP1 compute passes on OpenGL (the generated GLSL of src/gpu/shaders/vdp1/cs_vdp1_raster_nx, bucket_sums_nx
// (_add), resolve_nx, erase_nx, fb_write_nx, rebuild_nx, with the native batch_range, bucket and scatter) against the
// CPU reference of the N x rasteriser, with the Vulkan N x pass suite's inputs and comparisons
// (vdp1_nx_pass_suite.hpp):
// - the hand-made scenes inspected pass by pass (raster_nx's slots, counts and range, the bucket chain's output, the
//   units' words after resolve_nx, the whole surface after every erase and write run and at the end);
// - the synthetic fragment sets on few N x units with one deep unit, the range over every N x unit;
// - erase_nx, fb_write_nx and rebuild_nx against the CPU model.
// At N = 2, 3, 4; on a CPU device (llvmpipe) N = 2 and 4 for the scenes and the resolve sets, whose deep unit then has
// 40,000 fragments at 4x too. [gl]: SKIP without a GL 4.3 core context, FAIL with BRIMIR_REQUIRE_GL=1; any debug-output
// error fails.
#include "catch_amalgamated.hpp"

#include "gl_test_context.hpp"
#include "vdp1_nx_pass_suite.hpp"

#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_program.hpp>
#include <gpu/shaders/generated_gl/vdp1_batch_range.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_bucket.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_bucket_sums_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_bucket_sums_nx_add.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_erase_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_fb_write_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_raster_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_rebuild_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_resolve_large_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_resolve_nx.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_scatter.glsl.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace brimir::test::vdp1nxpass;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlProgram;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::OpenGlContext;
namespace shaders = brimir::gpu::shaders;

bool IsCpuRenderer(const GlFunctions &gl) {
    const auto *renderer = reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER));
    return renderer != nullptr && std::strstr(renderer, "llvmpipe") != nullptr;
}

// The programs, in Pass order, compiled once per case and shared by its runners
class GlNxPrograms {
public:
    explicit GlNxPrograms(const GlFunctions &gl) {
        for (uint32 p = 0; p < kPassCount; ++p) {
            m_programs[p] = GlProgram::Create(gl, *kSources[p], m_error);
            if (!m_programs[p]) {
                return;
            }
        }
    }
    bool Ok() const {
        return m_error.empty();
    }
    const std::string &Error() const {
        return m_error;
    }
    const GlProgram &Get(Pass pass) const {
        return *m_programs[static_cast<uint32>(pass)];
    }

private:
    static inline const std::array<const shaders::GlProgramSource *, kPassCount> kSources{
        &shaders::kVdp1RasterNxGl,   &shaders::kVdp1BatchRangeGl,     &shaders::kVdp1BucketGl,
        &shaders::kVdp1BucketSumsNxGl, &shaders::kVdp1BucketSumsNxAddGl, &shaders::kVdp1ScatterGl,
        &shaders::kVdp1ResolveNxGl,  &shaders::kVdp1ResolveLargeNxGl, &shaders::kVdp1EraseNxGl, &shaders::kVdp1FbWriteNxGl,
        &shaders::kVdp1RebuildNxGl};

    std::array<std::unique_ptr<GlProgram>, kPassCount> m_programs{};
    std::string m_error;
};

// The N x passes at one scale on GL buffers (zeroed at creation), the N x pass suite's runner: the Vulkan runner's
// buffers, push blocks and group counts (bucket and resolve indirectly from the batch state). Uploads with
// glBufferSubData; Map reads the whole buffer into a shadow (glMapBufferRange), read again only after later GL work.
// Every dispatch is followed by a barrier from its storage writes to the next pass's storage accesses and indirect
// arguments; uploads, clears and reads after a pass's writes are preceded by one to buffer updates. Times() counts the
// dispatches (0 ms: no GPU timing). Needs the context current throughout.
class GlVdp1Nx {
public:
    enum Buf : uint32 {
        Commands, Spans, Vram, FbWrites, Fragments, UnitCounts, Bucket, Fbram, ScanSums, UnitOffsets, BatchState,
        FbramNx, kBufCount
    };

    GlVdp1Nx(const GlFunctions &gl, const GlNxPrograms &programs, uint32 scale)
        : m_gl(gl)
        , m_programs(programs)
        , m_scale(scale)
        , m_sizes{gpu::kCommandBufferSize,  gpu::kSpanBufferSize,
                  gpu::kVRAMBufferSize,     gpu::kFbWriteBufferSize,
                  gpu::kFragmentBufferSize, gpu::Vdp1NxUnitCountsBufferSize(scale),
                  gpu::kBucketBufferSize,   gpu::kFbramBufferSize,
                  gpu::Vdp1NxScanSumsBufferSize(scale), gpu::Vdp1NxUnitCountsBufferSize(scale),
                  gpu::kBatchStateBufferSize, gpu::Vdp1NxFbramBufferSize(scale)} {
        m_error = Init();
    }
    ~GlVdp1Nx() {
        m_gl.glDeleteBuffers(kBufCount, m_buffers.data());
    }
    GlVdp1Nx(const GlVdp1Nx &) = delete;
    GlVdp1Nx &operator=(const GlVdp1Nx &) = delete;

    bool Ok() const {
        return m_error.empty();
    }
    const std::string &Error() const {
        return m_error;
    }
    uint32 Scale() const {
        return m_scale;
    }
    uint32 UnitCount() const {
        return gpu::Vdp1NxUnitCount(m_scale);
    }
    // The buffer's words once the passes before wrote them; valid until the next call
    template <typename T>
    const T *Map(Buf b) {
        std::vector<uint8> &shadow = m_shadows[b];
        if (!m_current[b]) {
            shadow.resize(m_sizes[b]);
            m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
            m_gl.glBindBuffer(GL_COPY_READ_BUFFER, m_buffers[b]);
            const void *mapped = m_gl.glMapBufferRange(GL_COPY_READ_BUFFER, 0, m_sizes[b], GL_MAP_READ_BIT);
            if (mapped != nullptr) {
                std::memcpy(shadow.data(), mapped, shadow.size());
                m_gl.glUnmapBuffer(GL_COPY_READ_BUFFER);
            } else {
                FAIL("glMapBufferRange failed on buffer " << b);
            }
            m_gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
            m_current[b] = true;
        }
        return reinterpret_cast<const T *>(shadow.data());
    }
    Timings &Times() {
        return m_timings;
    }

    // `size` bytes at byte `offset` of the buffer (glBufferSubData)
    void Copy(Buf b, const void *data, size_t size, size_t offset = 0) {
        REQUIRE(offset + size <= static_cast<size_t>(m_sizes[b]));
        if (size == 0) {
            return;
        }
        Written();
        m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
        m_gl.glBufferSubData(GL_COPY_WRITE_BUFFER, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(size), data);
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    }

    // VRAM zero, counts zero, native FBRAM and the N x surface as given
    void Reset(const ref::Fbram &native, const nx::NxFbram &surface) {
        Clear(Vram);
        Clear(UnitCounts);
        SetFbram(native);
        SetSurface(surface);
    }
    void SetFbram(const ref::Fbram &fb) {
        std::vector<uint8> bytes(gpu::kFbramBufferSize);
        for (uint32 slice = 0; slice < 8; ++slice) {
            std::memcpy(bytes.data() + slice * gpu::kFbramSliceSize, Slice(fb, slice).data(), gpu::kFbramSliceSize);
        }
        Copy(Fbram, bytes.data(), bytes.size());
    }
    // The surface's words big-endian, as FBRAM stores them
    void SetSurface(const nx::NxFbram &s) {
        REQUIRE(s.scale == m_scale);
        std::vector<uint8> bytes(gpu::Vdp1NxFbramBufferSize(m_scale));
        for (uint32 slice = 0; slice < 8; ++slice) {
            const std::vector<uint16> &words = s.slices[slice];
            uint8 *out = bytes.data() + gpu::Vdp1NxFbramByteAddress(slice, 0, m_scale);
            for (size_t k = 0; k < words.size(); ++k) {
                out[2 * k] = static_cast<uint8>(words[k] >> 8);
                out[2 * k + 1] = static_cast<uint8>(words[k]);
            }
        }
        Copy(FbramNx, bytes.data(), bytes.size());
    }
    // First difference of the GL surface from `s`, or ""
    std::string CompareSurface(const nx::NxFbram &s) {
        static constexpr const char *kSlices[8] = {"main fb0",    "main fb1",    "alt fb0",     "alt fb1",
                                                   "mesh[0] fb0", "mesh[0] fb1", "mesh[1] fb0", "mesh[1] fb1"};
        const uint8 *p = Map<uint8>(FbramNx);
        const uint32 sub = m_scale * m_scale;
        uint64 differing = 0;
        std::string first;
        for (uint32 slice = 0; slice < 8; ++slice) {
            const std::vector<uint16> &words = s.slices[slice];
            const uint8 *in = p + gpu::Vdp1NxFbramByteAddress(slice, 0, m_scale);
            for (size_t k = 0; k < words.size(); ++k) {
                const uint16 got = static_cast<uint16>((in[2 * k] << 8) | in[2 * k + 1]);
                if (got != words[k] && differing++ == 0) {
                    char buf[200];
                    const uint32 w = static_cast<uint32>(k / sub);
                    std::snprintf(buf, sizeof(buf),
                                  "%s native word 0x%05X (x %u, y %u at 512) sub %u: GL %04X, reference %04X",
                                  kSlices[slice], w, w % 512, w / 512, static_cast<uint32>(k % sub), got, words[k]);
                    first = buf;
                }
            }
        }
        return differing == 0 ? std::string{} : first + " (" + std::to_string(differing) + " words differ)";
    }
    // The words of N x units `units` of draw framebuffer `fb` (the main or alternate slice and the field's mesh slice)
    // against `s`, and their counts zero; "" when equal
    std::string CompareUnits(const std::map<uint32, std::vector<uint32>> &units, uint32 fb, const nx::NxFbram &s) {
        const uint8 *p = Map<uint8>(FbramNx);
        const uint32 *counts = Map<uint32>(UnitCounts);
        const uint32 sub = m_scale * m_scale;
        for (const auto &[unit, slots] : units) {
            if (counts[unit] != 0) {
                return "N x unit " + std::to_string(unit) + ": count not zero after the resolve";
            }
            const uint32 native = unit / sub;
            const uint32 index = (native & gpu::kWordIndexMask) * sub + unit % sub;
            const uint32 alt = (native >> 17) & 1;
            for (const uint32 slice :
                 {alt != 0 ? gpu::Vdp1AltSlice(fb) : gpu::Vdp1MainSlice(fb), gpu::Vdp1MeshSlice(alt, fb)}) {
                const uint8 *in = p + gpu::Vdp1NxFbramByteAddress(slice, index, m_scale);
                const uint16 got = static_cast<uint16>((in[0] << 8) | in[1]);
                if (got != s.slices[slice][index]) {
                    char buf[160];
                    std::snprintf(buf, sizeof(buf),
                                  "N x unit %u (slice %u, native word 0x%05X, sub %u): GL %04X, reference %04X", unit,
                                  slice, native & gpu::kWordIndexMask, unit % sub, got, s.slices[slice][index]);
                    return buf;
                }
            }
        }
        return {};
    }
    bool CountsZero() {
        const uint32 *c = Map<uint32>(UnitCounts);
        return std::all_of(c, c + UnitCount(), [](uint32 v) { return v == 0; });
    }

    // One N x sub-batch: raster_nx, then the bucket chain, then resolve_nx; `afterRaster` / `afterScatter` between
    bool SubBatch(const gpu::Vdp1BatchPushConstants &pc, const std::function<void()> &afterRaster = {},
                  const std::function<void()> &afterScatter = {}) {
        const uint32 rasterGroups = (pc.spanCount + gpu::kWorkgroupSize - 1) / gpu::kWorkgroupSize;
        if (rasterGroups != 0) {
            Dispatch(Pass::Raster, &pc, rasterGroups);
        }
        if (afterRaster) {
            afterRaster();
        }
        BucketChain(pc);
        if (afterScatter) {
            afterScatter();
        }
        DispatchIndirect(Pass::Resolve, &pc, gpu::kBatchStateResolveArgs);
        DispatchIndirect(Pass::ResolveLarge, &pc, gpu::kBatchStateLargeArgs);
        return NoError();
    }

    // The bucket chain and resolve_nx over a fragment buffer written here (counts and range computed here, as raster_nx
    // would; the counts are zero before), finished before it returns
    bool ResolveFragments(const std::vector<gpu::Vdp1Fragment> &slots, uint32 drawFB) {
        Copy(Fragments, slots.data(), slots.size() * sizeof(gpu::Vdp1Fragment));
        std::vector<uint32> counts(UnitCount(), 0);
        uint32 lo = ~0u, hi = 0;
        for (const gpu::Vdp1Fragment &f : slots) {
            if (gpu::Vdp1FragLive(f.target)) {
                const uint32 unit = gpu::Vdp1NxFragUnit(f.target);
                ++counts[unit];
                lo = std::min(lo, unit);
                hi = std::max(hi, unit + 1);
            }
        }
        Copy(UnitCounts, counts.data(), counts.size() * sizeof(uint32));
        static_assert(gpu::kBatchStateAccHi == gpu::kBatchStateAccLoInv + 1);
        const uint32 range[2] = {hi != 0 ? ~lo : 0, hi};
        Copy(BatchState, range, sizeof(range), gpu::kBatchStateAccLoInv * sizeof(uint32));
        const gpu::Vdp1BatchPushConstants pc{0, 0, 0, static_cast<uint32>(slots.size()), drawFB, m_scale};
        BucketChain(pc);
        DispatchIndirect(Pass::Resolve, &pc, gpu::kBatchStateResolveArgs);
        DispatchIndirect(Pass::ResolveLarge, &pc, gpu::kBatchStateLargeArgs);
        m_gl.glFinish(); // the case's wall-time bound covers the passes
        return NoError();
    }

    bool Erase(const gpu::Vdp1ErasePushConstants &e) {
        if (e.x3 <= e.x1 || e.y3 < e.y1) {
            return true;
        }
        const gpu::Vdp1EraseNxPushConstants pc{e, m_scale};
        const uint32 gx = (e.x3 - e.x1 + gpu::kEraseGroupSize - 1) / gpu::kEraseGroupSize;
        const uint32 gy = (e.y3 - e.y1 + 1 + gpu::kEraseGroupSize - 1) / gpu::kEraseGroupSize;
        Dispatch(Pass::Erase, &pc, gx, gy);
        return NoError();
    }

    // fb_write_nx over records [run.offset, + run.count) of the FbWrite buffer (native FBRAM holds the run's result)
    bool FbWrite(const gpu::Vdp1FbWritePushConstants &run) {
        const uint32 groups = (run.count + gpu::kWorkgroupSize - 1) / gpu::kWorkgroupSize;
        if (groups == 0) {
            return true;
        }
        const gpu::Vdp1FbWriteNxPushConstants pc{run, m_scale};
        Dispatch(Pass::FbWrite, &pc, groups);
        return NoError();
    }

    bool Rebuild(uint32 sliceMask) {
        const gpu::Vdp1RebuildNxPushConstants pc{sliceMask, m_scale};
        Dispatch(Pass::Rebuild, &pc, gpu::Vdp1RebuildNxGroups(m_scale), 8);
        return NoError();
    }

private:
    static constexpr std::array<uint32, kBufCount> kBindings{
        gpu::kBindingCommands,  gpu::kBindingSpans,      gpu::kBindingVRAM,   gpu::kBindingFbWrites,
        gpu::kBindingFragments, gpu::kBindingUnitCounts, gpu::kBindingBucket, gpu::kBindingFbram,
        gpu::kBindingScanSums,  gpu::kBindingUnitOffsets, gpu::kBindingBatchState, gpu::kBindingFbramNx};
    static constexpr std::array<uint32, kPassCount> kPushSizes{
        sizeof(gpu::Vdp1BatchPushConstants),      0, 0, sizeof(gpu::Vdp1BatchPushConstants),
        sizeof(gpu::Vdp1BatchPushConstants),      sizeof(gpu::Vdp1BatchPushConstants),
        sizeof(gpu::Vdp1BatchPushConstants),      sizeof(gpu::Vdp1BatchPushConstants),
        sizeof(gpu::Vdp1EraseNxPushConstants),
        sizeof(gpu::Vdp1FbWriteNxPushConstants), sizeof(gpu::Vdp1RebuildNxPushConstants)};

    std::string Init() {
        if (!m_programs.Ok()) {
            return m_programs.Error();
        }
        m_gl.glGenBuffers(kBufCount, m_buffers.data());
        for (uint32 b = 0; b < kBufCount; ++b) {
            if (m_buffers[b] == 0) {
                return "glGenBuffers failed";
            }
            // GL_COPY_WRITE_BUFFER: no binding a pass uses (the back half's way). GL_DYNAMIC_READ: read back often, as
            // the Vulkan runner's host-cached memory
            m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
            m_gl.glBufferData(GL_COPY_WRITE_BUFFER, m_sizes[b], nullptr, GL_DYNAMIC_READ);
        }
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        for (uint32 b = 0; b < kBufCount; ++b) {
            Clear(static_cast<Buf>(b)); // zero at creation (the bindings contract)
        }
        return m_gl.glGetError() == GL_NO_ERROR ? std::string{} : "a buffer's allocation failed";
    }

    // Later GL work: every shadow is read again
    void Written() {
        m_current.fill(false);
    }

    void Clear(Buf b) {
        Written();
        const GLuint zero = 0;
        m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
        m_gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, 0, m_sizes[b], GL_RED_INTEGER, GL_UNSIGNED_INT,
                                  &zero);
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        // Finished before anything else: on AMD (driver 32.0.32031.5009) a later glBufferSubData of the buffer could
        // land before the pending clear, which then zeroed it (VDP1 VRAM read as zero by raster_nx)
        m_gl.glFinish();
    }

    // The pass's program with every buffer it uses bound by its Vulkan binding, and its push block
    void Bind(Pass pass, const void *push) {
        const GlProgram &program = m_programs.Get(pass);
        program.Use();
        const shaders::GlProgramSource &source = program.Source();
        for (uint32 i = 0; i < source.bindingCount; ++i) {
            const uint32 binding = source.bindings[i].vulkanBinding;
            const auto it = std::find(kBindings.begin(), kBindings.end(), binding);
            if (it == kBindings.end()) {
                FAIL("binding " << binding << " is not an N x pass buffer");
            }
            program.BindStorageBuffer(binding, m_buffers[it - kBindings.begin()], 0, 0);
        }
        const uint32 pushSize = kPushSizes[static_cast<uint32>(pass)];
        if (pushSize != 0) {
            program.SetPush(push, pushSize);
        }
        Written();
        ++m_timings.dispatches[static_cast<uint32>(pass)];
    }

    void Dispatch(Pass pass, const void *push, uint32 x, uint32 y = 1) {
        Bind(pass, push);
        m_gl.glDispatchCompute(x, y, 1);
        PassBarrier();
    }

    // The group counts at word `argsWord` of the batch state, written by the batch_range pass
    void DispatchIndirect(Pass pass, const void *push, uint32 argsWord) {
        Bind(pass, push);
        m_gl.glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, m_buffers[BatchState]);
        m_gl.glDispatchComputeIndirect(static_cast<GLintptr>(argsWord * sizeof(uint32)));
        m_gl.glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
        PassBarrier();
    }

    void BucketChain(const gpu::Vdp1BatchPushConstants &pc) {
        Dispatch(Pass::BatchRange, nullptr, 1);
        DispatchIndirect(Pass::Bucket, nullptr, gpu::kBatchStateBucketArgs);
        Dispatch(Pass::BucketSums, &pc, m_scale * m_scale);
        Dispatch(Pass::BucketSumsAdd, &pc, m_scale * m_scale);
        const uint32 scatterGroups = (pc.fragmentCount + gpu::kScatterSlotsPerGroup - 1) / gpu::kScatterSlotsPerGroup;
        if (scatterGroups != 0) {
            Dispatch(Pass::Scatter, &pc, scatterGroups);
        }
    }

    // Storage writes before the next pass's storage accesses and its indirect arguments (Vulkan's PassBarrier)
    void PassBarrier() {
        m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    }

    // The GL's error flag clear: the passes were issued (a failed one shows in the debug output too)
    bool NoError() {
        return m_gl.glGetError() == GL_NO_ERROR;
    }

    const GlFunctions &m_gl;
    const GlNxPrograms &m_programs;
    uint32 m_scale;
    std::array<GLsizeiptr, kBufCount> m_sizes;
    std::string m_error;
    std::array<GLuint, kBufCount> m_buffers{};
    std::array<std::vector<uint8>, kBufCount> m_shadows{};
    std::array<bool, kBufCount> m_current{};
    Timings m_timings;
};

} // namespace

TEST_CASE("GL VDP1 N x passes: hand-made scenes equal the reference pass by pass at N = 2, 3, 4",
          "[gl][vdp1][nx][passes]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    INFO("GL_RENDERER " << reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
    {
        const GlNxPrograms programs(gl);
        INFO(programs.Error());
        REQUIRE(programs.Ok());
        CheckNxHandScenes<GlVdp1Nx>([&](uint32 n) { return std::make_unique<GlVdp1Nx>(gl, programs, n); },
                                    IsCpuRenderer(gl));
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL VDP1 N x resolve: synthetic fragment sets and a deep N x unit", "[gl][vdp1][nx][passes]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    INFO("GL_RENDERER " << reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
    {
        const GlNxPrograms programs(gl);
        INFO(programs.Error());
        REQUIRE(programs.Ok());
        const bool cpu = IsCpuRenderer(gl);
        CheckNxResolveSets<GlVdp1Nx>([&](uint32 n) { return std::make_unique<GlVdp1Nx>(gl, programs, n); }, cpu,
                                     cpu);
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL VDP1 N x consistency passes: erase_nx, fb_write_nx and rebuild_nx equal the CPU model",
          "[gl][vdp1][nx][passes]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    INFO("GL_RENDERER " << reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
    {
        const GlNxPrograms programs(gl);
        INFO(programs.Error());
        REQUIRE(programs.Ok());
        CheckNxConsistencyPasses<GlVdp1Nx>(
            [&](uint32 n) { return std::make_unique<GlVdp1Nx>(gl, programs, n); });
    }
    CloseAndCheckGlErrors(context);
}
