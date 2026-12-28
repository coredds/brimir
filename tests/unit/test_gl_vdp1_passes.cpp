// The native VDP1 compute passes on OpenGL (the generated GLSL of src/gpu/shaders/vdp1/cs_vdp1_*.hlsl) against the CPU
// reference of the GPU back half, with the Vulkan pass suite's inputs and comparisons (vdp1_pass_checks.hpp):
// - raster: the hand-made span lists; every fragment slot, the per-unit counts and the batch's unit range equal the
//   reference's, then the bucket and scatter output, and FBRAM after the resolve;
// - resolve: the synthetic fragment sets of up to 50,000 per word through the bucket to resolve passes; FBRAM equal to
//   the reference's Resolve and the counts zero again.
// [gl]: SKIP without a GL 4.3 core context, FAIL with BRIMIR_REQUIRE_GL=1; any debug-output error fails.
#include "catch_amalgamated.hpp"

#include "gl_test_context.hpp"
#include "vdp1_pass_checks.hpp"

#include <gpu/gl/gl_functions.hpp>
#include <gpu/gl/gl_program.hpp>
#include <gpu/shaders/generated_gl/vdp1_batch_range.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_bucket.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_bucket_sums.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_raster.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_resolve.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_resolve_large.glsl.h>
#include <gpu/shaders/generated_gl/vdp1_scatter.glsl.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace brimir::test::vdp1scene;
using brimir::gpu::gl::GlFunctions;
using brimir::gpu::gl::GlProgram;
using brimir::test::CloseAndCheckGlErrors;
using brimir::test::OpenGlContext;
namespace shaders = brimir::gpu::shaders;

// The native VDP1 buffers (research §2.1's sizes, zeroed at creation) and the raster, batch_range, bucket, bucket_sums,
// scatter and resolve programs, dispatched with the Vulkan runner's push blocks and group counts (bucket and resolve
// indirectly from the batch state). Every pass is followed by a barrier from its storage writes to the next pass's
// storage accesses and indirect arguments; uploads, clears and readbacks after a pass's writes are preceded by one to
// buffer updates. Needs the context current throughout.
class GlVdp1Passes {
public:
    enum Buf : uint32 {
        Commands, Spans, Vram, FbWrites, Fragments, UnitCounts, Bucket, Fbram, ScanSums, UnitOffsets, BatchState, FbWinners,
        kBufCount
    };
    enum class Pass : uint32 { Raster, BatchRange, Bucket, BucketSums, Scatter, Resolve, ResolveLarge, Count };

    explicit GlVdp1Passes(const GlFunctions &gl)
        : m_gl(gl) {
        m_error = Init();
    }
    ~GlVdp1Passes() {
        for (auto &program : m_programs) {
            program.reset();
        }
        m_gl.glDeleteBuffers(kBufCount, m_buffers.data());
    }
    GlVdp1Passes(const GlVdp1Passes &) = delete;
    GlVdp1Passes &operator=(const GlVdp1Passes &) = delete;

    bool Ok() const {
        return m_error.empty();
    }
    std::string Error() const {
        return m_error;
    }

    // Fresh state: VRAM zero, FBRAM from `fb`, counts zero (they must be zero between batches anyway)
    void Reset(const ref::Fbram &fb) {
        Clear(Vram);
        Clear(UnitCounts);
        std::vector<uint8> bytes(gpu::kFbramBufferSize);
        FbramToBytes(fb, bytes);
        Upload(Fbram, bytes.data(), bytes.size());
    }

    // `size` bytes at byte `offset` of the buffer (glBufferSubData)
    void Upload(Buf b, const void *data, size_t size, size_t offset = 0) {
        REQUIRE(offset + size <= static_cast<size_t>(kSizes[b]));
        if (size == 0) {
            return;
        }
        m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
        m_gl.glBufferSubData(GL_COPY_WRITE_BUFFER, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(size), data);
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    }

    // The buffer's first `count` Ts, once the passes before wrote them (glMapBufferRange)
    template <typename T>
    std::vector<T> Read(Buf b, size_t count) {
        REQUIRE(count * sizeof(T) <= static_cast<size_t>(kSizes[b]));
        std::vector<T> out;
        if (count == 0) {
            return out;
        }
        m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        m_gl.glBindBuffer(GL_COPY_READ_BUFFER, m_buffers[b]);
        const void *mapped = m_gl.glMapBufferRange(GL_COPY_READ_BUFFER, 0, static_cast<GLsizeiptr>(count * sizeof(T)),
                                                   GL_MAP_READ_BIT);
        if (mapped != nullptr) {
            out.resize(count);
            std::memcpy(out.data(), mapped, count * sizeof(T));
            m_gl.glUnmapBuffer(GL_COPY_READ_BUFFER);
        }
        m_gl.glBindBuffer(GL_COPY_READ_BUFFER, 0);
        REQUIRE(out.size() == count);
        return out;
    }

    void GetFbram(ref::Fbram &fb) {
        FbramFromBytes(Read<uint8>(Fbram, gpu::kFbramBufferSize), fb);
    }
    bool CountsZero() {
        return brimir::test::vdp1scene::CountsZero(Read<uint32>(UnitCounts, gpu::kUnitCount));
    }

    void Raster(const gpu::Vdp1BatchPushConstants &pc) {
        const uint32 groups = (pc.spanCount + gpu::kWorkgroupSize - 1) / gpu::kWorkgroupSize;
        if (groups != 0) {
            Dispatch(Pass::Raster, &pc, groups);
        }
    }
    void BucketAndScatter(const gpu::Vdp1BatchPushConstants &pc) {
        Dispatch(Pass::BatchRange, nullptr, 1);
        DispatchIndirect(Pass::Bucket, nullptr, gpu::kBatchStateBucketArgs);
        Dispatch(Pass::BucketSums, nullptr, 1);
        const uint32 groups = (pc.fragmentCount + gpu::kScatterSlotsPerGroup - 1) / gpu::kScatterSlotsPerGroup;
        if (groups != 0) {
            Dispatch(Pass::Scatter, &pc, groups);
        }
    }
    void Resolve(const gpu::Vdp1BatchPushConstants &pc) {
        DispatchIndirect(Pass::Resolve, &pc, gpu::kBatchStateResolveArgs);
        DispatchIndirect(Pass::ResolveLarge, &pc, gpu::kBatchStateLargeArgs);
    }

    // The bucket, scatter and resolve passes over a fragment buffer written here (the counts and the batch's unit
    // range computed here, as the raster pass would)
    void ResolveFragments(const std::vector<gpu::Vdp1Fragment> &slots, uint32 drawFB) {
        Upload(Fragments, slots.data(), slots.size() * sizeof(gpu::Vdp1Fragment));
        std::vector<uint32> counts(gpu::kUnitCount, 0);
        uint32 lo = ~0u, hi = 0;
        for (const gpu::Vdp1Fragment &f : slots) {
            if (gpu::Vdp1FragLive(f.target)) {
                const uint32 unit = gpu::Vdp1FragUnit(f.target);
                ++counts[unit];
                lo = std::min(lo, unit);
                hi = std::max(hi, unit + 1);
            }
        }
        Upload(UnitCounts, counts.data(), counts.size() * sizeof(uint32));
        static_assert(gpu::kBatchStateAccHi == gpu::kBatchStateAccLoInv + 1);
        const uint32 range[2] = {hi != 0 ? ~lo : 0, hi};
        Upload(BatchState, range, sizeof(range), gpu::kBatchStateAccLoInv * sizeof(uint32));
        const gpu::Vdp1BatchPushConstants pc{0, 0, 0, static_cast<uint32>(slots.size()), drawFB, 1};
        BucketAndScatter(pc);
        Resolve(pc);
    }

private:
    static constexpr std::array<uint32, kBufCount> kBindings{
        gpu::kBindingCommands,  gpu::kBindingSpans,      gpu::kBindingVRAM,   gpu::kBindingFbWrites,
        gpu::kBindingFragments, gpu::kBindingUnitCounts, gpu::kBindingBucket, gpu::kBindingFbram,
        gpu::kBindingScanSums,  gpu::kBindingUnitOffsets, gpu::kBindingBatchState, gpu::kBindingFbWinners};
    static constexpr std::array<GLsizeiptr, kBufCount> kSizes{
        gpu::kCommandBufferSize,  gpu::kSpanBufferSize,       gpu::kVRAMBufferSize,   gpu::kFbWriteBufferSize,
        gpu::kFragmentBufferSize, gpu::kUnitCountsBufferSize, gpu::kBucketBufferSize, gpu::kFbramBufferSize,
        gpu::kScanSumsBufferSize, gpu::kUnitOffsetsBufferSize, gpu::kBatchStateBufferSize, gpu::kFbWinnersBufferSize};
    static constexpr uint32 kPassCount = static_cast<uint32>(Pass::Count);

    struct PassDesc {
        const shaders::GlProgramSource *source;
        std::span<const gpu::Binding> bindings;
        uint32 pushSize;
    };
    static inline const std::array<PassDesc, kPassCount> kPasses{{
        {&shaders::kVdp1RasterGl, gpu::kRasterBindings, sizeof(gpu::Vdp1BatchPushConstants)},
        {&shaders::kVdp1BatchRangeGl, gpu::kBatchRangeBindings, 0},
        {&shaders::kVdp1BucketGl, gpu::kBucketBindings, 0},
        {&shaders::kVdp1BucketSumsGl, gpu::kBucketSumsBindings, 0},
        {&shaders::kVdp1ScatterGl, gpu::kScatterBindings, sizeof(gpu::Vdp1BatchPushConstants)},
        {&shaders::kVdp1ResolveGl, gpu::kResolveBindings, sizeof(gpu::Vdp1BatchPushConstants)},
        {&shaders::kVdp1ResolveLargeGl, gpu::kResolveBindings, sizeof(gpu::Vdp1BatchPushConstants)},
    }};

    std::string Init() {
        for (uint32 p = 0; p < kPassCount; ++p) {
            std::string error;
            m_programs[p] = GlProgram::Create(m_gl, *kPasses[p].source, error);
            if (!m_programs[p]) {
                return error;
            }
        }
        m_gl.glGenBuffers(kBufCount, m_buffers.data());
        for (uint32 b = 0; b < kBufCount; ++b) {
            if (m_buffers[b] == 0) {
                return "glGenBuffers failed";
            }
            // GL_COPY_WRITE_BUFFER: no binding a pass uses (the back half's way)
            m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
            m_gl.glBufferData(GL_COPY_WRITE_BUFFER, kSizes[b], nullptr, GL_DYNAMIC_COPY);
        }
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        for (uint32 b = 0; b < kBufCount; ++b) {
            Clear(static_cast<Buf>(b)); // zero at creation (the bindings contract)
        }
        return {};
    }

    void Clear(Buf b) {
        const GLuint zero = 0;
        m_gl.glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, m_buffers[b]);
        m_gl.glClearBufferSubData(GL_COPY_WRITE_BUFFER, GL_R32UI, 0, kSizes[b], GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
        m_gl.glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    }

    // The pass's program with every buffer it uses bound by its Vulkan binding, and its push block
    const GlProgram &Bind(Pass pass, const void *push) {
        const PassDesc &desc = kPasses[static_cast<uint32>(pass)];
        const GlProgram &program = *m_programs[static_cast<uint32>(pass)];
        program.Use();
        for (const gpu::Binding &binding : desc.bindings) {
            const auto it = std::find(kBindings.begin(), kBindings.end(), binding.binding);
            REQUIRE(it != kBindings.end());
            program.BindStorageBuffer(binding.binding, m_buffers[it - kBindings.begin()], 0, 0);
        }
        if (desc.pushSize != 0) {
            program.SetPush(push, desc.pushSize);
        }
        return program;
    }

    void Dispatch(Pass pass, const void *push, uint32 groups) {
        Bind(pass, push);
        m_gl.glDispatchCompute(groups, 1, 1);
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

    // Storage writes before the next pass's storage accesses and its indirect arguments (Vulkan's PassBarrier)
    void PassBarrier() {
        m_gl.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT);
    }

    const GlFunctions &m_gl;
    std::string m_error;
    std::array<GLuint, kBufCount> m_buffers{};
    std::array<std::unique_ptr<GlProgram>, kPassCount> m_programs{};
};

} // namespace

TEST_CASE("GL VDP1 raster pass: hand-made span lists equal the reference's fragments and counts", "[gl][vdp1][passes]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    INFO("GL_RENDERER " << reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
    {
        GlVdp1Passes g(gl);
        INFO(g.Error());
        REQUIRE(g.Ok());

        // Two batches in one list (the second's commands and spans at non-zero offsets), replayed with the list's
        // commands and spans at their offsets, as the Vulkan case does
        const gpu::Vdp1OpList ops = HandSpanLists();
        const auto initial = HandSpanListsInitialFbram();
        g.Reset(*initial);
        g.Upload(GlVdp1Passes::Commands, ops.commands.data(), ops.commands.size() * sizeof(gpu::Vdp1CommandParams));
        g.Upload(GlVdp1Passes::Spans, ops.spans.data(), ops.spans.size() * sizeof(gpu::Vdp1Span));
        auto reference = std::make_unique<ref::Fbram>(*initial);
        ref::ReferenceVDP1 referenceVdp1{*reference};
        auto got = std::make_unique<ref::Fbram>();
        std::vector<uint8> vram(gpu::kVRAMBufferSize, 0);
        uint64 fragments = 0;
        uint32 batches = 0;
        for (size_t i = 0; i < ops.ops.size(); ++i) {
            CAPTURE(i);
            const gpu::Vdp1Op &op = ops.ops[i];
            REQUIRE(op.kind == gpu::Vdp1OpKind::Draw);
            const gpu::Vdp1DrawBatch &b = ops.batches[op.index];
            for (uint32 k = 0; k < b.copyCount; ++k) {
                const gpu::Vdp1VramCopy &c = ops.vramCopies[b.firstCopy + k];
                std::memcpy(vram.data() + c.vramOffset, ops.arena.data() + c.arenaOffset, c.size);
                g.Upload(GlVdp1Passes::Vram, ops.arena.data() + c.arenaOffset, c.size, c.vramOffset);
            }
            const RasterExpectation e = ExpectedRaster(ops, b, vram.data());
            const gpu::Vdp1BatchPushConstants pc = gpu::Vdp1BatchConstants(b);
            ++batches;
            fragments += b.fragmentCount;

            g.Raster(pc);
            CHECK(CompareRaster(e, g.Read<gpu::Vdp1Fragment>(GlVdp1Passes::Fragments, e.slots.size()),
                                g.Read<uint32>(GlVdp1Passes::UnitCounts, gpu::kUnitCount),
                                g.Read<uint32>(GlVdp1Passes::BatchState, gpu::kBatchStateWords)) == "");
            g.BucketAndScatter(pc);
            CHECK(CompareBuckets(e, g.Read<uint32>(GlVdp1Passes::ScanSums, gpu::kScanSumsBufferSize / 4),
                                 g.Read<uint32>(GlVdp1Passes::UnitOffsets, gpu::kUnitCount),
                                 g.Read<uint32>(GlVdp1Passes::Bucket, e.slots.size()),
                                 g.Read<uint32>(GlVdp1Passes::BatchState, gpu::kBatchStateWords)) == "");
            g.Resolve(pc);
            CHECK(g.CountsZero());
            referenceVdp1.Replay(SingleOp(ops, i));
            g.GetFbram(*got);
            CHECK(CompareFbram(*reference, *got, "reference", "GL") == "");
        }
        CHECK(batches == 2);
        CHECK(fragments > 10000);
    }
    CloseAndCheckGlErrors(context);
}

TEST_CASE("GL VDP1 resolve pass: synthetic fragment sets of up to 50000 per word equal the reference",
          "[gl][vdp1][passes]") {
    auto context = OpenGlContext();
    const GlFunctions &gl = context->Gl();
    INFO("GL_RENDERER " << reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
    {
        GlVdp1Passes g(gl);
        INFO(g.Error());
        REQUIRE(g.Ok());
        for (const FragmentSet &set : SyntheticFragmentSets()) {
            const uint32 drawFB = set.drawFB;
            CAPTURE(drawFB);
            g.Reset(*set.initial);
            g.ResolveFragments(set.slots, drawFB);

            const std::vector<ref::Fragment> fragments = LiveFragments(set.slots);
            auto expected = std::make_unique<ref::Fbram>(*set.initial);
            const ref::ResolveStats rs = ref::Resolve(drawFB, fragments, *expected);
            CHECK(rs.maxPerUnit == 50000);
            auto got = std::make_unique<ref::Fbram>();
            g.GetFbram(*got);
            CHECK(CompareFbram(*expected, *got, "reference", "GL") == "");
            CHECK(g.CountsZero());
            // ... and in descending order the result differs (the sets are order-sensitive)
            auto reversed = std::make_unique<ref::Fbram>(*set.initial);
            ref::Resolve(drawFB, fragments, *reversed, ref::ResolveOrder::DescendingForTesting);
            CHECK(CompareFbram(*reversed, *got, "descending", "GL") != "");
        }
    }
    CloseAndCheckGlErrors(context);
}
