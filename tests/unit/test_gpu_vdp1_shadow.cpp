// The VDP1 CPU shadow and its readback bookkeeping (gpu/common/vdp1_shadow.hpp, brimir-gpu-common): the slice states
// Valid / Pending / GpuNewer and rules 1-4 of gpu/common/gpu_vdp_renderer_core.hpp, driven without a GPU (the readback
// bytes come from a pattern buffer per context). No Vulkan: these run in every build.
#include <gpu/common/vdp1_shadow.hpp>
#if defined(VK_VERSION_1_0) || defined(VOLK_H_)
#error "vdp1_shadow.hpp must not pull in Vulkan"
#endif

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

using namespace brimir::gpu;
using brimir::gpu::vdp1::kFbramSliceSize;

namespace {

// A shadow over its own VDPState, and readback buffers filled with one byte per context.
struct Fixture {
    explicit Fixture(uint8_t pattern0 = 0xAA, uint8_t pattern1 = 0x22) {
        buffers[0].assign(kFbramSliceSize, pattern0);
        buffers[1].assign(kFbramSliceSize, pattern1);
    }
    Fixture(const Fixture &) = delete;
    Fixture &operator=(const Fixture &) = delete;

    // Proposes the readback of `mask` with a command buffer on `context` covering every emission so far, and commits it.
    void CommitSlices(uint32_t context, uint32_t mask) {
        shadow.BeginProposal(context, shadow.Seq());
        shadow.ProposeReadback(mask);
        shadow.Commit(context);
    }

    std::unique_ptr<ymir::vdp::VDPState> state = std::make_unique<ymir::vdp::VDPState>();
    Vdp1Shadow shadow{*state};
    std::array<std::vector<uint8_t>, 2> buffers;
    uint32_t calls = 0;
    Vdp1Shadow::ReadbackSource src = [this](uint32_t context, uint32_t) -> const uint8_t * {
        ++calls;
        return buffers[context].data();
    };
};

bool AllBytes(const ymir::vdp::SpriteFB &fb, uint8_t value) {
    return std::all_of(fb.begin(), fb.end(), [value](uint8_t b) { return b == value; });
}

} // namespace

TEST_CASE("Vdp1 shadow: a touched slice needs a readback once a command buffer covers its op",
          "[gpu-common][vdp1-shadow]") {
    Fixture f;
    const uint32_t fb = 0;
    f.shadow.Emit();
    f.shadow.Touch(vdp1::Vdp1MainSlice(fb));
    CHECK_FALSE(f.shadow.NeedsReadback(0, f.shadow.Seq() - 1));
    CHECK(f.shadow.NeedsReadback(0, f.shadow.Seq()));
    CHECK(f.shadow.ReadbackMask(Vdp1Shadow::kMainSlices | Vdp1Shadow::kMeshSlices, 0, f.shadow.Seq()) == 0x01);
    CHECK_FALSE(f.shadow.Valid(0));
}

TEST_CASE("Vdp1 shadow: a committed readback is Pending; its merge makes the slice Valid",
          "[gpu-common][vdp1-shadow]") {
    Fixture f;
    f.shadow.Emit();
    f.shadow.Touch(0);
    f.CommitSlices(0, 0x01);
    CHECK_FALSE(f.shadow.NeedsReadback(0, f.shadow.Seq()));
    CHECK_FALSE(f.shadow.Valid(0));
    f.shadow.MergeContext(0, f.src);
    CHECK(AllBytes(f.state->mem1.FBRAM[0], 0xAA));
    CHECK(f.shadow.Valid(0));
    CHECK(f.shadow.Stats().readbackSlices == 1);
    CHECK(f.shadow.Stats().mergedSlices == 1);
}

TEST_CASE("Vdp1 shadow: CPU writes after the commit keep their bytes in the merge", "[gpu-common][vdp1-shadow]") {
    Fixture f;
    f.shadow.Emit();
    f.shadow.Touch(0);
    f.CommitSlices(0, 0x01);
    auto &fbram = f.state->mem1.FBRAM[0];
    fbram[0x100] = 0x12;
    f.shadow.CpuWrite(0, 0x100, 1, false);
    fbram[5] = 0x34;
    f.shadow.CpuWrite(0, kFbramSliceSize + 5, 1, false); // the address wraps to the slice
    f.shadow.MergeContext(0, f.src);
    CHECK(fbram[0x100] == 0x12);
    CHECK(fbram[5] == 0x34);
    CHECK(fbram[0x101] == 0xAA);
    CHECK(fbram[4] == 0xAA);
    CHECK(f.shadow.Valid(0));
}

TEST_CASE("Vdp1 shadow: a CPU write never makes main GpuNewer; mirrored it touches alt", "[gpu-common][vdp1-shadow]") {
    Fixture f;
    f.shadow.CpuWrite(1, 0, 2, true);
    CHECK(f.shadow.Valid(1));
    CHECK_FALSE(f.shadow.Valid(3));
    CHECK(f.shadow.Seq() == 1);
}

TEST_CASE("Vdp1 shadow: merging a context drops it and every older readback", "[gpu-common][vdp1-shadow]") {
    Fixture f(0x11, 0x22);
    f.shadow.Emit();
    f.shadow.Touch(0);
    f.CommitSlices(0, 0x01);
    f.shadow.Emit();
    f.shadow.Touch(0);
    f.CommitSlices(1, 0x01);
    f.shadow.MergeContext(1, f.src);
    CHECK(AllBytes(f.state->mem1.FBRAM[0], 0x22));
    CHECK(f.shadow.Valid(0));
    const uint32_t calls = f.calls;
    f.shadow.MergeContext(0, f.src);
    CHECK(f.calls == calls);
    CHECK(AllBytes(f.state->mem1.FBRAM[0], 0x22));
}

TEST_CASE("Vdp1 shadow: a readback no newer than the Valid point is dropped without copying",
          "[gpu-common][vdp1-shadow]") {
    Fixture f;
    f.shadow.Emit();
    f.shadow.Touch(0);
    f.CommitSlices(0, 0x01);
    f.shadow.MarkValid(0x01);
    f.shadow.MergeContext(0, f.src);
    CHECK(f.calls == 0);
    CHECK(f.shadow.CoveringContext(0) == -1);

    // Two readbacks of the same emissions: once the older one is merged, the newer one adds nothing and is not read.
    f.shadow.Emit();
    f.shadow.Touch(0);
    f.CommitSlices(0, 0x01);
    f.CommitSlices(1, 0x01);
    f.shadow.MergeCompleted([](uint32_t context) { return context == 0; }, f.src);
    CHECK(f.calls == 1);
    CHECK(f.shadow.CoveringContext(0) == 1);
    f.shadow.MergeContext(1, f.src);
    CHECK(f.calls == 1);
    CHECK(f.shadow.CoveringContext(0) == -1);
    CHECK(AllBytes(f.state->mem1.FBRAM[0], 0xAA));
}

TEST_CASE("Vdp1 shadow: Behind asks for a sync submit only for GpuNewer slices", "[gpu-common][vdp1-shadow]") {
    Fixture f;
    f.shadow.Emit();
    f.shadow.Touch(0);
    f.shadow.Touch(4);
    f.CommitSlices(0, 0x01);
    bool need = false;
    CHECK(f.shadow.Behind(0x11, need) == 0x11);
    CHECK(need);
    CHECK(f.shadow.Behind(0x01, need) == 0x01);
    CHECK_FALSE(need);
    CHECK(f.shadow.CoveringContext(0) == 0);
    CHECK(f.shadow.CoveringContext(4) == -1);
    CHECK(f.shadow.Behind(0x02, need) == 0);
    CHECK_FALSE(need);
}

TEST_CASE("Vdp1 shadow: MergeCompleted takes the newest completed readback per slice", "[gpu-common][vdp1-shadow]") {
    Fixture f(0x11, 0x22);
    f.shadow.Emit();
    f.shadow.Touch(0);
    f.CommitSlices(0, 0x01);
    f.shadow.Emit();
    f.shadow.Touch(0);
    f.CommitSlices(1, 0x01);
    f.shadow.MergeCompleted([](uint32_t context) { return context == 0; }, f.src);
    CHECK(AllBytes(f.state->mem1.FBRAM[0], 0x11));
    CHECK_FALSE(f.shadow.Valid(0));
    f.shadow.MergeCompleted([](uint32_t) { return true; }, f.src);
    CHECK(AllBytes(f.state->mem1.FBRAM[0], 0x22));
    CHECK(f.shadow.Valid(0));
}

TEST_CASE("Vdp1 shadow: Reset makes every slice Valid and drops the proposal", "[gpu-common][vdp1-shadow]") {
    Fixture f;
    f.shadow.Emit();
    for (uint32_t slice = 0; slice < 8; ++slice) {
        f.shadow.Touch(slice);
    }
    f.CommitSlices(1, 0x02);
    f.shadow.BeginProposal(0, f.shadow.Seq());
    f.shadow.ProposeReadback(0x01);
    CHECK(f.shadow.ProposedMask() == 0x01);
    f.shadow.Reset();
    CHECK(f.shadow.ProposedMask() == 0);
    for (uint32_t slice = 0; slice < 8; ++slice) {
        CHECK(f.shadow.Valid(slice));
        CHECK(f.shadow.CoveringContext(slice) == -1);
    }
}
