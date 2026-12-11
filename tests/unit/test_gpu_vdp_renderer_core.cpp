// The API-neutral VDP renderer (gpu/common/gpu_vdp_renderer_core.hpp, brimir-gpu-common) driven through a fake back
// half (fake_gpu_vdp_renderer.hpp): no graphics API, so these run in every build.
#include <gpu/common/gpu_vdp_renderer_core.hpp>
#if defined(VK_VERSION_1_0) || defined(VOLK_H_)
#error "gpu_vdp_renderer_core.hpp must not pull in Vulkan"
#endif

#include "fake_gpu_vdp_renderer.hpp"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using brimir::gpu::test::FakeGpuVdpRenderer;
namespace vdp = ymir::vdp;

TEST_CASE("GPU VDP core: entering Gpu VDP1 mode uploads every slice with the next command buffer",
          "[gpu-common][core-renderer]") {
    auto state = std::make_unique<vdp::VDPState>();
    vdp::config::VDP2DebugRender debug{};
    vdp::config::VDP2AccessPatternsConfig access{};
    auto fake = std::make_unique<FakeGpuVdpRenderer>(*state, debug, access);

    fake->Attach(1, true);
    REQUIRE(fake->GpuVdp1());
    CHECK_FALSE(fake->Record(0)); // no VDP2 frame pending
    CHECK(fake->RecordedVdp1Work());
    CHECK(fake->uploads == std::vector<uint32_t>{0xFF});
    fake->Submit(0, 0);
    CHECK_FALSE(fake->HasPendingVdp1Work());
}

TEST_CASE("GPU VDP core: detached, the front half runs and frames are dropped", "[gpu-common][core-renderer]") {
    auto state = std::make_unique<vdp::VDPState>();
    vdp::config::VDP2DebugRender debug{};
    vdp::config::VDP2AccessPatternsConfig access{};
    auto fake = std::make_unique<FakeGpuVdpRenderer>(*state, debug, access);

    uint32_t frames = 0, width = 0, height = 0;
    fake->FrameReady = [&](uint32_t w, uint32_t h) {
        ++frames;
        width = w;
        height = h;
    };
    fake->VDP2BeginFrame();
    fake->VDP2RenderLine(0);
    fake->VDP2EndFrame();
    CHECK(frames == 1);
    CHECK(width == vdp::kDefaultResH);
    CHECK(height == vdp::kDefaultResV);
    CHECK_FALSE(fake->HasPendingFrame());
    CHECK_FALSE(fake->calls.empty());
    for (const std::string &call : fake->calls) {
        CHECK(call == "Vdp2Attached");
    }
}

namespace {

using brimir::gpu::Vdp1SyncKind;

// Gpu VDP1 mode with one frame context (the sync context is 1), drawing and displaying framebuffer 0: an erase makes
// main slice 0 GpuNewer (rule 1). The entry upload (every slice) waits for the first command buffer.
struct GpuVdp1Rig {
    std::unique_ptr<vdp::VDPState> state = std::make_unique<vdp::VDPState>();
    vdp::config::VDP2DebugRender debug{};
    vdp::config::VDP2AccessPatternsConfig access{};
    std::unique_ptr<FakeGpuVdpRenderer> fake = std::make_unique<FakeGpuVdpRenderer>(*state, debug, access);

    GpuVdp1Rig() {
        state->fbIndex.draw = state->fbIndex.display = 0;
        fake->Attach(1, true);
    }
    void Erase() { fake->VDP1EraseFramebuffer(100000); }
    // The entry upload in a submitted command buffer that has completed.
    void SubmitEntryUpload() {
        fake->Record(0);
        fake->Submit(0, 0);
    }
    size_t Calls(const char *name) const {
        return static_cast<size_t>(std::count(fake->calls.begin(), fake->calls.end(), name));
    }
};

uint32_t Kind(Vdp1SyncKind kind) {
    return static_cast<uint32_t>(kind);
}

} // namespace

TEST_CASE("GPU VDP core: a CPU write after a committed readback keeps its byte (rule 3)",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.SubmitEntryUpload();
    rig.Erase();

    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0xAA});
    fake.Record(0);
    fake.Submit(0, 7);

    rig.state->mem1.FBRAM[0][0x10] = 0x12;
    fake.VDP1WriteFB(0x10, uint8_t{0x12});

    fake.signaled.insert(7);
    fake.PollVdp1Readbacks();
    CHECK(rig.state->mem1.FBRAM[0][0x10] == 0x12);
    CHECK(rig.state->mem1.FBRAM[0][0x11] == 0xAA);
    CHECK(fake.Vdp1Sync().mergedSlices >= 1);
}

TEST_CASE("GPU VDP core: a burst of reads makes one sync submit (rule 4)", "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    // The entry upload first, so the sync submit's readback holds the fill, not the uploaded FBRAM
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0x5A});
    rig.Erase();

    fake.VDP1SyncFB();
    fake.VDP1SyncFB();
    fake.VDP1SyncFB();
    CHECK(rig.Calls("SubmitSync") == 1);
    CHECK(fake.Vdp1Sync().syncSubmits[Kind(Vdp1SyncKind::Read)] == 1);
    REQUIRE(fake.gpu[0].size() == rig.state->mem1.FBRAM[0].size());
    CHECK(std::equal(fake.gpu[0].begin(), fake.gpu[0].end(), rig.state->mem1.FBRAM[0].begin()));
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x5A);
}

TEST_CASE("GPU VDP core: between runs a save only waits for fences (rule 5)", "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 9); // not signaled

    fake.PreSaveStateSync();
    CHECK(rig.Calls("SubmitSync") == 0);
    CHECK(rig.Calls("WaitFence") == 1);
    CHECK(fake.Vdp1Sync().fenceWaits[Kind(Vdp1SyncKind::Save)] == 1);
    CHECK_FALSE(fake.SaveSyncFailed());
}

TEST_CASE("GPU VDP core: a refused sync fails the save and logs once", "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    std::vector<std::string> log;
    fake.SetLog([&](const std::string &line) { log.push_back(line); });
    fake.syncAllowed = false;
    rig.Erase();

    fake.PreSaveStateSync();
    fake.PreSaveStateSync();
    CHECK(fake.SaveSyncFailed());
    CHECK(fake.Vdp1Sync().refusedSyncs == 2);
    REQUIRE(log.size() == 1);
    CHECK(log[0].find("could not be read back before a save") != std::string::npos);
}

TEST_CASE("GPU VDP core: a dropped command buffer's VDP1 work is replayed before newer work",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    // One CPU write per run: three writes make three ops, an erase one
    brimir::gpu::vdp1::Vdp1BatchLimits limits{};
    limits.fbWrites = 1;
    fake.SetVdp1BatchLimitsForTest(limits);

    rig.Erase(); // list A
    fake.Record(0);
    REQUIRE_FALSE(fake.recordedOps.empty());
    const size_t nA = fake.recordedOps.back();
    fake.RecordedFrameDropped();
    fake.recordedOps.clear();

    for (const uint32_t address : {0x100u, 0x200u, 0x300u}) { // list B
        rig.state->mem1.FBRAM[0][address] = 0x12;
        rig.state->mem1.FBRAM[0][address + 1] = 0x34;
        fake.VDP1WriteFB(address, uint16_t{0x1234});
    }
    const size_t nB = 3;
    REQUIRE(nB != nA);
    fake.Record(0);
    CHECK(fake.recordedOps == std::vector<size_t>{nA, nB});
}

TEST_CASE("GPU VDP core: abandoning calls no back-half hook and keeps the shadow of the last merge (rule 8)",
          "[gpu-common][core-renderer]") {
    // Transparent meshes: an erase also changes mesh slice (0, 0), which the inner renderer gets from the shadow
    auto state = std::make_unique<vdp::VDPState>();
    vdp::config::VDP2DebugRender debug{};
    vdp::config::VDP2AccessPatternsConfig access{};
    auto fake = std::make_unique<FakeGpuVdpRenderer>(*state, debug, access);
    vdp::config::Enhancements enhancements{};
    enhancements.transparentMeshes = true;
    fake->ConfigureEnhancements(enhancements);
    state->fbIndex.draw = state->fbIndex.display = 0;
    fake->Attach(1, true);
    REQUIRE(fake->GpuVdp1());
    const uint32_t mesh = brimir::gpu::vdp1::Vdp1MeshSlice(0, 0);
    // The entry upload first, so the readbacks hold the fills, not the uploaded FBRAM
    fake->Record(0);
    fake->Submit(0, 0);

    // A merged readback: the shadow holds 0x33
    fake->VDP1EraseFramebuffer(100000);
    std::fill(fake->gpu[0].begin(), fake->gpu[0].end(), uint8_t{0x33});
    std::fill(fake->gpu[mesh].begin(), fake->gpu[mesh].end(), uint8_t{0x33});
    fake->Record(0);
    fake->Submit(0, 11);
    fake->signaled.insert(11);
    fake->PollVdp1Readbacks();
    REQUIRE(state->mem1.FBRAM[0][0] == 0x33);

    // An unmerged readback of 0x55 in flight
    fake->VDP1EraseFramebuffer(100000);
    std::fill(fake->gpu[0].begin(), fake->gpu[0].end(), uint8_t{0x55});
    std::fill(fake->gpu[mesh].begin(), fake->gpu[mesh].end(), uint8_t{0x55});
    fake->Record(0);
    fake->Submit(0, 12);

    fake->calls.clear();
    fake->Abandon();
    CHECK(fake->calls.empty());
    CHECK_FALSE(fake->GpuVdp1());
    const auto &main = state->mem1.FBRAM[0];
    CHECK(main[0] == 0x33);
    CHECK(std::all_of(main.begin(), main.end(), [](uint8_t b) { return b == 0x33; }));
    const auto &innerMesh = fake->InnerVdp1ForTest().GetMeshFBRAM(false, 0);
    CHECK(innerMesh[0] == 0x33);
    CHECK(std::all_of(innerMesh.begin(), innerMesh.end(), [](uint8_t b) { return b == 0x33; }));
}

TEST_CASE("GPU VDP core: a state load keeps slices whose loaded bytes equal the shadow (rule 6)",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.SubmitEntryUpload();

    auto saved = std::make_unique<ymir::savestate::VDPSaveState::VDPRendererSaveState>();
    fake.SaveState(*saved);

    fake.PreLoadState();
    rig.state->mem1.FBRAM[0][0] ^= 0xFF; // the load changes main slice 0 only
    fake.LoadState(*saved);
    fake.PostLoadStateSync();
    CHECK(fake.Vdp1Sync().loadKeptSlices == 5);
    CHECK(fake.Vdp1Sync().loadUploadedSlices == 1);

    fake.Record(0);
    REQUIRE_FALSE(fake.uploads.empty());
    CHECK(fake.uploads.back() == 0x01);
}

TEST_CASE("GPU VDP core: detach syncs every slice and hands VDP1 to software; discarding makes no sync",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.Erase();
    fake.Detach(false);
    CHECK(fake.Vdp1Sync().syncSubmits[Kind(Vdp1SyncKind::Detach)] == 1);
    CHECK_FALSE(fake.GpuVdp1());

    fake.Attach(1, true);
    REQUIRE(fake.GpuVdp1());
    rig.Erase();
    const size_t syncs = rig.Calls("SubmitSync");
    fake.Detach(true);
    CHECK(rig.Calls("SubmitSync") == syncs);
    CHECK_FALSE(fake.GpuVdp1());
}
