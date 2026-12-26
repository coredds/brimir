// The API-neutral VDP renderer (gpu/common/gpu_vdp_renderer_core.hpp, brimir-gpu-common) driven through a fake back
// half (fake_gpu_vdp_renderer.hpp): no graphics API, so these run in every build.
#include <gpu/common/gpu_vdp_renderer_core.hpp>
#if defined(VK_VERSION_1_0) || defined(VOLK_H_)
#error "gpu_vdp_renderer_core.hpp must not pull in Vulkan"
#endif

#include "fake_gpu_vdp_renderer.hpp"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <sstream>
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

    REQUIRE(fake->Attach(1, true));
    REQUIRE(fake->GpuVdp1());
    CHECK_FALSE(fake->Record(0)); // no VDP2 frame pending
    CHECK(fake->RecordedVdp1Work());
    CHECK(fake->uploads == std::vector<uint32_t>{0xFF});
    fake->Submit(0, 0);
    CHECK_FALSE(fake->HasPendingVdp1Work());
    CHECK(fake->completionViolations == 0);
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
    CHECK(fake->completionViolations == 0);
}

namespace {

using brimir::gpu::Vdp1SyncKind;

// Gpu VDP1 mode with one frame context (the sync context is 1), drawing and displaying framebuffer 0: an erase makes
// main slice 0 GpuNewer (rule 1). The entry upload (every slice) waits for the first command buffer.
// Every test on the rig ends with the fake's completion model checked: no readback was read, and no context begun
// again, before its work had completed (a test that does so on purpose says how often).
struct GpuVdp1Rig {
    std::unique_ptr<vdp::VDPState> state = std::make_unique<vdp::VDPState>();
    vdp::config::VDP2DebugRender debug{};
    vdp::config::VDP2AccessPatternsConfig access{};
    std::unique_ptr<FakeGpuVdpRenderer> fake = std::make_unique<FakeGpuVdpRenderer>(*state, debug, access);
    uint32_t expectedCompletionViolations = 0;

    GpuVdp1Rig() {
        state->fbIndex.draw = state->fbIndex.display = 0;
        REQUIRE(fake->Attach(1, true));
        REQUIRE(fake->GpuVdp1()); // a failed attach would run the test in the wrong mode
    }
    ~GpuVdp1Rig() {
        if (std::uncaught_exceptions() == 0) { // not while a failed REQUIRE unwinds
            CHECK(fake->completionViolations == expectedCompletionViolations);
        }
    }
    GpuVdp1Rig(const GpuVdp1Rig &) = delete;
    GpuVdp1Rig &operator=(const GpuVdp1Rig &) = delete;
    void Erase() { fake->VDP1EraseFramebuffer(100000); }
    // The entry upload in a submitted command buffer that has completed.
    void SubmitEntryUpload() {
        fake->Record(0);
        fake->Submit(0, 0);
    }
    // After the entry upload, a read whose sync submit is issued while its wait fails: the readback of main slice 0
    // (the GPU's, all `fill`) is Pending on the sync context with fake->syncFence. Leaves waitOk false and the log
    // discarded.
    void IncompleteSync(uint8_t fill) {
        fake->SetLog([](const std::string &) {});
        SubmitEntryUpload();
        std::fill(fake->gpu[0].begin(), fake->gpu[0].end(), fill);
        Erase();
        fake->syncMode = FakeGpuVdpRenderer::SyncMode::IssueOnly;
        fake->waitOk = false;
        fake->VDP1SyncFB();
        REQUIRE(fake->Vdp1Sync().incompleteSyncs == 1);
    }
    size_t Calls(const char *name) const {
        return static_cast<size_t>(std::count(fake->calls.begin(), fake->calls.end(), name));
    }
    // The index of the last call of `name` in fake->calls (-1: none).
    std::ptrdiff_t LastCall(const char *name) const {
        const auto it = std::find(fake->calls.rbegin(), fake->calls.rend(), name);
        return it == fake->calls.rend() ? -1 : (fake->calls.rend() - it) - 1;
    }
};

uint32_t Kind(Vdp1SyncKind kind) {
    return static_cast<uint32_t>(kind);
}

uint64_t FenceWaits(const FakeGpuVdpRenderer &fake) {
    uint64_t total = 0;
    for (const uint64_t n : fake.Vdp1Sync().fenceWaits) {
        total += n;
    }
    return total;
}

// What a detach logs when a context's work cannot be waited for: the wait's line, then the detach's.
const char *const kWaitFailedLine = "VDP1: waiting for a framebuffer readback failed; the CPU copy stays behind";
const char *const kDetachFailedLine =
    "VDP1: reading the GPU framebuffers back failed; VDP1 continues in software from older ones";

// std::cerr writes to `to` while this lives (its buffer is restored on a throw too).
class CerrRedirect {
public:
    explicit CerrRedirect(std::streambuf *to) : m_previous(std::cerr.rdbuf(to)) {}
    ~CerrRedirect() { std::cerr.rdbuf(m_previous); }
    CerrRedirect(const CerrRedirect &) = delete;
    CerrRedirect &operator=(const CerrRedirect &) = delete;

private:
    std::streambuf *m_previous;
};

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
    fake.syncMode = FakeGpuVdpRenderer::SyncMode::Refuse;
    rig.Erase();

    fake.PreSaveStateSync();
    fake.PreSaveStateSync();
    CHECK(fake.SaveSyncFailed());
    CHECK(fake.Vdp1Sync().refusedSyncs == 2);
    REQUIRE(log.size() == 1);
    CHECK(log[0].find("could not be read back before a save") != std::string::npos);
}

TEST_CASE("GPU VDP core: an issued sync whose wait failed is neither replayed nor merged",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    std::vector<std::string> log;
    fake.SetLog([&](const std::string &line) { log.push_back(line); });
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0x5A});
    rig.Erase();
    fake.syncMode = FakeGpuVdpRenderer::SyncMode::IssueOnly;
    fake.waitOk = false;
    const size_t recorded = fake.recordedOps.size();

    fake.VDP1SyncFB();
    CHECK(rig.Calls("SubmitSync") == 1);
    CHECK(fake.recordedOps.size() == recorded + 1);      // issued once
    CHECK_FALSE(fake.HasPendingVdp1Work());              // not queued for a replay
    CHECK(rig.state->mem1.FBRAM[0][0] != 0x5A);          // not merged
    CHECK(fake.Vdp1Sync().incompleteSyncs == 1);
    CHECK(fake.Vdp1Sync().syncSubmits[Kind(Vdp1SyncKind::Read)] == 0);
    CHECK(fake.Vdp1Sync().refusedSyncs == 0);
    CHECK(std::any_of(log.begin(), log.end(), [](const std::string &line) {
        return line.find("could not be read back here") != std::string::npos;
    }));

    // Its readback is merged once its fence signals
    fake.signaled.insert(fake.syncFence);
    fake.PollVdp1Readbacks();
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x5A);
    CHECK(fake.recordedOps.size() == recorded + 1);
}

TEST_CASE("GPU VDP core: the next sync waits for an incomplete one, and is refused while that wait fails",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    fake.SetLog([](const std::string &) {});
    rig.SubmitEntryUpload();
    rig.Erase();
    fake.syncMode = FakeGpuVdpRenderer::SyncMode::IssueOnly;
    fake.waitOk = false;
    fake.VDP1SyncFB();
    CHECK(rig.Calls("WaitFence") == 0);                  // the fence whose wait just failed is not waited for again

    fake.syncMode = FakeGpuVdpRenderer::SyncMode::Complete;
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0x77});
    rig.Erase();
    fake.VDP1SyncFB();
    CHECK(rig.Calls("SubmitSync") == 1);                 // refused before the hook
    CHECK(fake.Vdp1Sync().refusedSyncs == 1);
    CHECK(rig.Calls("WaitFence") == 1);

    fake.waitOk = true;
    fake.VDP1SyncFB();
    CHECK(rig.Calls("SubmitSync") == 2);
    CHECK(fake.Vdp1Sync().syncSubmits[Kind(Vdp1SyncKind::Read)] == 1);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x77);
}

TEST_CASE("GPU VDP core: a save after an incomplete sync fails", "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    fake.SetLog([](const std::string &) {});
    fake.syncMode = FakeGpuVdpRenderer::SyncMode::IssueOnly;
    fake.waitOk = false;
    rig.Erase();
    fake.PreSaveStateSync();
    CHECK(fake.SaveSyncFailed());
    CHECK(fake.Vdp1Sync().incompleteSyncs == 1);
}

TEST_CASE("GPU VDP core: a state load after an incomplete sync keeps the loaded bytes", "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    fake.SetLog([](const std::string &) {});
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0x5A});
    rig.Erase();
    fake.syncMode = FakeGpuVdpRenderer::SyncMode::IssueOnly;
    fake.waitOk = false;
    fake.VDP1SyncFB();
    REQUIRE(fake.Vdp1Sync().incompleteSyncs == 1);

    auto saved = std::make_unique<ymir::savestate::VDPSaveState::VDPRendererSaveState>();
    fake.SaveState(*saved);

    fake.PreLoadState();
    rig.state->mem1.FBRAM[0].fill(0x33);
    fake.LoadState(*saved);
    fake.PostLoadStateSync();

    // The readback issued before the load is not merged over the loaded framebuffer
    fake.signaled.insert(fake.syncFence);
    fake.PollVdp1Readbacks();
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x33);
}

TEST_CASE("GPU VDP core: abandoning with an incomplete sync outstanding calls no hook", "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    fake.SetLog([](const std::string &) {});
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0x5A});
    rig.Erase();
    fake.syncMode = FakeGpuVdpRenderer::SyncMode::IssueOnly;
    fake.waitOk = false;
    fake.VDP1SyncFB();
    REQUIRE(fake.Vdp1Sync().incompleteSyncs == 1);

    fake.calls.clear();
    fake.Abandon();
    CHECK(fake.calls.empty());
    CHECK_FALSE(fake.GpuVdp1());
    CHECK(rig.state->mem1.FBRAM[0][0] != 0x5A); // its readback was never merged
}

TEST_CASE("GPU VDP core: a read while an incomplete sync is outstanding waits for its fence and replays nothing",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.IncompleteSync(0x5A);
    const size_t recorded = fake.recordedOps.size();

    fake.VDP1SyncFB(); // the wait fails: not current
    CHECK(rig.Calls("WaitFence") == 1);
    CHECK(rig.state->mem1.FBRAM[0][0] != 0x5A);

    fake.waitOk = true;
    fake.VDP1SyncFB(); // merged
    CHECK(rig.Calls("WaitFence") == 2);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x5A);
    CHECK(fake.Vdp1Sync().fenceWaits[Kind(Vdp1SyncKind::Read)] == 2);

    CHECK(rig.Calls("SubmitSync") == 1);
    CHECK(fake.recordedOps.size() == recorded);
    CHECK(fake.Vdp1Sync().refusedSyncs == 0);
    CHECK_FALSE(fake.HasPendingVdp1Work());
}

TEST_CASE("GPU VDP core: a CPU write after an incomplete sync keeps its byte when the sync is merged (rule 3)",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.IncompleteSync(0xAA);

    rig.state->mem1.FBRAM[0][0x10] = 0x12;
    fake.VDP1WriteFB(0x10, uint8_t{0x12});

    fake.signaled.insert(fake.syncFence);
    fake.PollVdp1Readbacks();
    CHECK(rig.state->mem1.FBRAM[0][0x10] == 0x12);
    CHECK(rig.state->mem1.FBRAM[0][0x11] == 0xAA);
}

TEST_CASE("GPU VDP core: an incomplete sync the poll saw complete is not waited for before the next sync",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.IncompleteSync(0x5A);
    fake.signaled.insert(fake.syncFence);
    fake.PollVdp1Readbacks();
    REQUIRE(rig.state->mem1.FBRAM[0][0] == 0x5A);

    // waitOk is still false: a wait for a fence that has not signaled would fail
    fake.syncMode = FakeGpuVdpRenderer::SyncMode::Complete;
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0x77});
    rig.Erase();
    fake.VDP1SyncFB();
    CHECK(rig.Calls("SubmitSync") == 2);
    CHECK(fake.Vdp1Sync().refusedSyncs == 0);
    CHECK(rig.Calls("WaitFence") == 0);
    CHECK(fake.Vdp1Sync().fenceWaits[Kind(Vdp1SyncKind::Read)] == 0);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x77);
}

TEST_CASE("GPU VDP core: growing the frame contexts waits for an incomplete sync and merges it",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.IncompleteSync(0x5A);

    fake.waitOk = true;
    fake.Grow(2); // the sync context moves from 1 to 2
    CHECK(rig.Calls("WaitFence") == 1);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x5A);

    // Nothing of it is left on the old index: the next sync submit goes to the hook, with no wait
    fake.syncMode = FakeGpuVdpRenderer::SyncMode::Complete;
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0x77});
    rig.Erase();
    fake.VDP1SyncFB();
    CHECK(rig.Calls("SubmitSync") == 2);
    CHECK(rig.Calls("WaitFence") == 1);
    CHECK(fake.Vdp1Sync().refusedSyncs == 0);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x77);
}

TEST_CASE("GPU VDP core: growing the frame contexts reports a failed wait for an incomplete sync",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.IncompleteSync(0x5A); // waitOk stays false

    CHECK_FALSE(fake.Grow(2));
    CHECK(rig.Calls("WaitFence") == 1);
    CHECK(fake.FrameContexts() == 1); // nothing changed: the sync context is still 1
    CHECK(fake.Vdp1Sync().incompleteSyncs == 1);
    CHECK(rig.state->mem1.FBRAM[0][0] != 0x5A);

    // The sync context kept its fence: once the wait succeeds the growth completes it and merges its readback
    fake.waitOk = true;
    CHECK(fake.Grow(2));
    CHECK(rig.Calls("WaitFence") == 2);
    CHECK(fake.FrameContexts() == 2);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x5A);
}

TEST_CASE("GPU VDP core: a VDP2 frame an incomplete sync recorded is reported as recorded by a sync",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    fake.SetLog([](const std::string &) {});
    rig.SubmitEntryUpload();
    fake.VDP2BeginFrame();
    fake.VDP2RenderLine(0);
    fake.VDP2EndFrame();
    REQUIRE(fake.HasPendingFrame());
    rig.Erase(); // an op after the frame's end: a sync submit records the frame before it
    fake.syncMode = FakeGpuVdpRenderer::SyncMode::IssueOnly;
    fake.waitOk = false;

    fake.VDP1SyncFB();
    REQUIRE(fake.Vdp1Sync().incompleteSyncs == 1);
    CHECK(rig.Calls("Vdp2Record") == 1);
    CHECK_FALSE(fake.HasPendingFrame());
    CHECK(fake.TakeFrameRecordedBySync()); // the composite holds the frame: it was issued
    CHECK_FALSE(fake.TakeFrameRecordedBySync());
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
    REQUIRE(fake->Attach(1, true));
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
    CHECK(fake->completionViolations == 0);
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

    REQUIRE(fake.Attach(1, true));
    REQUIRE(fake.GpuVdp1());
    rig.Erase();
    const size_t syncs = rig.Calls("SubmitSync");
    fake.Detach(true);
    CHECK(rig.Calls("SubmitSync") == syncs);
    CHECK_FALSE(fake.GpuVdp1());
}

TEST_CASE("GPU VDP core: a missing readback fails the save and is read back again", "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    fake.SetLog([](const std::string &) {});
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0x5A});
    rig.Erase();
    fake.readbackOk = false; // the back half cannot hand its readback buffers out
    fake.Record(0);
    fake.Submit(0, 0);
    CHECK(rig.state->mem1.FBRAM[0][0] != 0x5A);

    fake.PreSaveStateSync(); // its sync submit reads the slice back again, and gets nothing either
    CHECK(fake.SaveSyncFailed());
    CHECK(rig.state->mem1.FBRAM[0][0] != 0x5A);

    fake.readbackOk = true;
    const size_t readbacks = rig.Calls("Vdp1RecordReadback");
    fake.Record(0); // no new op: only the readback of the slice that is still behind
    CHECK(rig.Calls("Vdp1RecordReadback") == readbacks + 1);
    fake.Submit(0, 0);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x5A);
    fake.PreSaveStateSync();
    CHECK_FALSE(fake.SaveSyncFailed());
}

TEST_CASE("GPU VDP core: issued work is final: the record-then-submit flow never replays or drops",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    fake.issuedWorkIsFinal = true;

    SECTION("every record call is submitted at once") {
        rig.SubmitEntryUpload();
        rig.Erase();
        fake.Record(0);
        fake.Submit(0, 0);
        rig.Erase();
        fake.VDP1SyncFB(); // a CPU read
        rig.Erase();
        fake.RecordOps(0); // the ops-only submit
        fake.Submit(0, 0);
        rig.Erase();
        fake.PreSaveStateSync(); // a save inside a run
        CHECK_FALSE(fake.SaveSyncFailed());

        auto saved = std::make_unique<ymir::savestate::VDPSaveState::VDPRendererSaveState>();
        fake.SaveState(*saved);
        fake.PreLoadState();
        rig.state->mem1.FBRAM[0][0] ^= 0xFF;
        fake.LoadState(*saved);
        fake.PostLoadStateSync();
        fake.Record(0);
        fake.Submit(0, 0);

        rig.Erase();
        fake.Detach(false);
        CHECK(fake.Vdp1Sync().syncSubmits[Kind(Vdp1SyncKind::Read)] == 1);
        CHECK(fake.Vdp1Sync().syncSubmits[Kind(Vdp1SyncKind::Save)] == 1);
        CHECK(fake.Vdp1Sync().syncSubmits[Kind(Vdp1SyncKind::Detach)] == 1);
        CHECK(fake.recordedOps.size() == 5); // the five erases, each once
        CHECK(fake.finalViolations == 0);
    }
    SECTION("control: a dropped command buffer and its replay are counted") {
        rig.Erase();
        fake.Record(0);
        fake.RecordedFrameDropped();
        CHECK(fake.finalViolations == 1);
        fake.Record(0);
        CHECK(fake.finalViolations == 2);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Completion: the core holds each context's fence, so it does not rely on its owner having waited

TEST_CASE("GPU VDP core: a context reused before its work completed is waited for, not merged early",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0xAA});
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 7); // not signaled: the readback of 0xAA is not there yet

    // The next run's work goes into the same context
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0xBB});
    rig.Erase();
    fake.Record(0);
    CHECK(rig.Calls("WaitFence") == 1);
    CHECK(rig.LastCall("WaitFence") < rig.LastCall("Vdp1ReadbackData"));
    CHECK(rig.LastCall("WaitFence") < rig.LastCall("Vdp1BeginContext"));
    CHECK(rig.state->mem1.FBRAM[0][0] == 0xAA); // merged before its buffer is reused
    CHECK(FenceWaits(fake) == 0);               // no sync's wait: not counted
    CHECK(fake.completionViolations == 0);

    fake.Submit(0, 0);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0xBB);
}

TEST_CASE("GPU VDP core: a context whose work has completed is reused after a poll, and its fence is forgotten",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0xAA});
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 7);
    fake.signaled.insert(7); // the owner waited for it, as Vulkan's output does before it reuses a slot

    rig.Erase();
    fake.Record(0);
    CHECK(rig.Calls("FenceSignaled") == 1);
    CHECK(rig.Calls("WaitFence") == 0);
    CHECK(FenceWaits(fake) == 0);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0xAA);

    // The command buffer is not submitted, and the owner may have reset the fence for its next submit: it is not the
    // core's any more, so the context is recorded again without a poll
    fake.RecordedFrameDropped();
    const size_t recorded = fake.recordedOps.size();
    fake.Record(0);
    CHECK(fake.recordedOps.size() == recorded + 1); // the dropped list again
    CHECK(rig.Calls("FenceSignaled") == 1);
    CHECK(rig.Calls("WaitFence") == 0);
}

TEST_CASE("GPU VDP core: a fence the start-of-run poll saw signaled is not polled again by the next record",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0xAA});
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 7);
    fake.signaled.insert(7);
    fake.PollVdp1Readbacks();
    REQUIRE(rig.state->mem1.FBRAM[0][0] == 0xAA);

    fake.calls.clear();
    rig.Erase();
    fake.Record(0);
    CHECK(rig.Calls("FenceSignaled") == 0);
    CHECK(rig.Calls("WaitFence") == 0);
    CHECK(rig.Calls("Vdp1BeginContext") == 1);
}

TEST_CASE("GPU VDP core: a wait at a context's reuse counts as a reuse wait and logs once when it fails",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    std::vector<std::string> log;
    fake.SetLog([&](const std::string &line) { log.push_back(line); });
    rig.SubmitEntryUpload();
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 9); // not signaled

    rig.Erase();
    fake.waitOk = false;
    CHECK_FALSE(fake.Record(0));
    CHECK_FALSE(fake.Record(0));
    fake.waitOk = true;
    fake.Record(0);
    CHECK(rig.Calls("WaitFence") == 3);
    CHECK(fake.Vdp1Sync().reuseWaits == 3);
    CHECK(FenceWaits(fake) == 0);
    CHECK(std::count(log.begin(), log.end(), std::string(kWaitFailedLine)) == 1);
    CHECK(log.size() == 1);
}

TEST_CASE("GPU VDP core: without a log sink the core writes with its back half's prefix",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig; // no log sink
    auto &fake = *rig.fake;
    rig.SubmitEntryUpload();
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 9); // not signaled

    rig.Erase();
    fake.waitOk = false;
    std::ostringstream captured;
    bool recorded = true;
    {
        const CerrRedirect redirect(captured.rdbuf());
        recorded = fake.Record(0); // the failed wait at the context's reuse is logged
    }
    CHECK_FALSE(recorded);
    CHECK(captured.str() == std::string("[fake] ") + kWaitFailedLine + "\n");
}

TEST_CASE("GPU VDP core: a record on a context whose earlier work cannot be waited for fails",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    fake.SetLog([](const std::string &) {});
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0xAA});
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 7); // not signaled

    rig.Erase();
    fake.waitOk = false;
    const size_t recorded = fake.recordedOps.size();
    const size_t begun = rig.Calls("Vdp1BeginContext");
    const size_t read = rig.Calls("Vdp1ReadbackData");
    CHECK_FALSE(fake.Record(0));
    CHECK_FALSE(fake.RecordedVdp1Work());
    CHECK_FALSE(fake.RecordOps(0));
    CHECK_FALSE(fake.RecordedVdp1Work());
    CHECK(fake.recordedOps.size() == recorded);
    CHECK(rig.Calls("Vdp1BeginContext") == begun);
    CHECK(rig.Calls("Vdp1ReadbackData") == read);
    CHECK(rig.state->mem1.FBRAM[0][0] != 0xAA);
    CHECK(fake.HasPendingVdp1Work());
    CHECK(fake.completionViolations == 0);

    // Once the wait succeeds the pending work is recorded, once
    fake.waitOk = true;
    fake.Record(0);
    CHECK(fake.recordedOps.size() == recorded + 1);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0xAA);
    fake.Submit(0, 0);
    CHECK_FALSE(fake.HasPendingVdp1Work());
}

TEST_CASE("GPU VDP core: leaving Gpu VDP1 mode waits for outstanding work", "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    std::vector<std::string> log;
    fake.SetLog([&](const std::string &line) { log.push_back(line); });
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0x5A});
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 9); // not signaled
    const size_t read = rig.Calls("Vdp1ReadbackData");

    SECTION("with a sync its fence is waited for and its readback merged") {
        fake.Detach(false);
        CHECK(rig.Calls("WaitFence") == 1);
        CHECK(fake.Vdp1Sync().fenceWaits[Kind(Vdp1SyncKind::Detach)] == 1);
        CHECK(rig.Calls("SubmitSync") == 0); // the readback holds every op
        CHECK(rig.state->mem1.FBRAM[0][0] == 0x5A);
        CHECK(log.empty());
    }
    SECTION("a failed wait leaves its readback unread, makes no sync submit and drops the pending ops") {
        rig.Erase(); // GpuNewer, with a pending op: a detach that can wait makes a sync submit for it
        const size_t recorded = fake.recordedOps.size();
        fake.waitOk = false;
        fake.Detach(false);
        CHECK(rig.Calls("WaitFence") == 1);
        CHECK(fake.Vdp1Sync().fenceWaits[Kind(Vdp1SyncKind::Detach)] == 1);
        CHECK(rig.Calls("SubmitSync") == 0);
        CHECK(fake.Vdp1Sync().refusedSyncs == 0);
        CHECK(fake.recordedOps.size() == recorded);
        CHECK_FALSE(fake.HasPendingVdp1Work());
        CHECK(rig.Calls("Vdp1ReadbackData") == read);
        CHECK(rig.state->mem1.FBRAM[0][0] != 0x5A); // as of the last merge
        REQUIRE(log.size() == 2); // nothing else
        CHECK(log[0] == kWaitFailedLine);
        CHECK(log[1] == kDetachFailedLine);
    }
    SECTION("with a sync, work that has completed is merged after a poll: no wait, counted or timed") {
        fake.signaled.insert(9); // the owner waited for the device, not for this fence (Vulkan at context_destroy)
        fake.Detach(false);
        CHECK(rig.Calls("WaitFence") == 0);
        CHECK(fake.Vdp1Sync().fenceWaits[Kind(Vdp1SyncKind::Detach)] == 0);
        CHECK(fake.Vdp1Sync().waitSeconds == 0.0);
        CHECK(rig.Calls("SubmitSync") == 0);
        CHECK(rig.state->mem1.FBRAM[0][0] == 0x5A);
        CHECK(log.empty());
    }
    SECTION("the same detach, when the wait succeeds, makes the sync submit for the pending op") {
        rig.Erase();
        const size_t recorded = fake.recordedOps.size();
        fake.Detach(false);
        CHECK(rig.Calls("WaitFence") == 1);
        CHECK(rig.Calls("SubmitSync") == 1);
        CHECK(fake.recordedOps.size() == recorded + 1);
        CHECK(log.empty());
    }
    SECTION("discarding the state makes no wait: an incomplete readback stays unread") {
        fake.Detach(true);
        CHECK(rig.Calls("WaitFence") == 0);
        CHECK(rig.Calls("Vdp1ReadbackData") == read);
        CHECK(rig.state->mem1.FBRAM[0][0] != 0x5A);
        CHECK(log.empty());
    }
    SECTION("discarding the state merges what has completed") {
        fake.signaled.insert(9);
        fake.Detach(true);
        CHECK(rig.Calls("WaitFence") == 0);
        CHECK(rig.state->mem1.FBRAM[0][0] == 0x5A);
        CHECK(log.empty());
    }
    CHECK_FALSE(fake.GpuVdp1());
    CHECK(fake.completionViolations == 0);
}

TEST_CASE("GPU VDP core: leaving Gpu VDP1 mode waits for an incomplete sync", "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    rig.IncompleteSync(0x5A);

    fake.waitOk = true;
    fake.syncMode = FakeGpuVdpRenderer::SyncMode::Complete;
    fake.Detach(false);
    CHECK(rig.Calls("WaitFence") == 1);
    CHECK(rig.Calls("SubmitSync") == 1); // the incomplete one: nothing newer to read back
    CHECK(rig.state->mem1.FBRAM[0][0] == 0x5A);
    CHECK_FALSE(fake.GpuVdp1());
    CHECK(fake.completionViolations == 0);
}

TEST_CASE("GPU VDP core: leaving Gpu VDP1 mode stops waiting at the first wait that fails",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    std::vector<std::string> log;
    fake.SetLog([&](const std::string &line) { log.push_back(line); });
    fake.Grow(2); // frame contexts 0 and 1, the sync context is 2
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0xAA});
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 7); // not signaled
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0xBB});
    rig.Erase();
    fake.Record(1);
    fake.Submit(1, 8); // not signaled
    const size_t polled = rig.Calls("FenceSignaled");
    const size_t read = rig.Calls("Vdp1ReadbackData");

    SECTION("the first context's wait fails: the second is polled, not waited for, and nothing is read") {
        fake.waitOk = false;
        fake.Detach(false);
        CHECK(rig.Calls("WaitFence") == 1);
        CHECK(rig.Calls("FenceSignaled") == polled + 2);
        CHECK(fake.Vdp1Sync().fenceWaits[Kind(Vdp1SyncKind::Detach)] == 1);
        CHECK(rig.Calls("SubmitSync") == 0);
        CHECK(rig.Calls("Vdp1ReadbackData") == read);
        CHECK(rig.state->mem1.FBRAM[0][0] != 0xAA);
        CHECK(rig.state->mem1.FBRAM[0][0] != 0xBB);
        REQUIRE(log.size() == 2);
        CHECK(log[0] == kWaitFailedLine);
        CHECK(log[1] == kDetachFailedLine);
    }
    SECTION("both waits succeed: both are waited for and the newest readback is the shadow") {
        fake.Detach(false);
        CHECK(rig.Calls("WaitFence") == 2);
        CHECK(fake.Vdp1Sync().fenceWaits[Kind(Vdp1SyncKind::Detach)] == 2);
        CHECK(rig.state->mem1.FBRAM[0][0] == 0xBB);
        CHECK(log.empty());
    }
    CHECK_FALSE(fake.GpuVdp1());
    CHECK(fake.completionViolations == 0);
}

TEST_CASE("GPU VDP core: Submitted after a record that failed at the wait keeps the context's earlier fence",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    fake.SetLog([](const std::string &) {});
    rig.SubmitEntryUpload();
    std::fill(fake.gpu[0].begin(), fake.gpu[0].end(), uint8_t{0xAA});
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 7); // not signaled

    rig.Erase();
    fake.waitOk = false;
    REQUIRE_FALSE(fake.Record(0)); // nothing recorded, the context not begun
    const size_t read = rig.Calls("Vdp1ReadbackData");

    // Reported as submitted and completed all the same: the earlier readback is not merged on that word
    fake.Submit(0, 0);
    CHECK(rig.Calls("Vdp1ReadbackData") == read);
    CHECK(rig.state->mem1.FBRAM[0][0] != 0xAA);

    // Nor on a new fence that signals
    fake.Submit(0, 8);
    fake.signaled.insert(8);
    fake.PollVdp1Readbacks();
    CHECK(rig.Calls("Vdp1ReadbackData") == read);
    CHECK(rig.state->mem1.FBRAM[0][0] != 0xAA);
    CHECK(fake.completionViolations == 0);

    // The earlier fence is still the one the next record call waits for
    fake.waitOk = true;
    const size_t recorded = fake.recordedOps.size();
    fake.Record(0);
    CHECK(rig.Calls("WaitFence") == 2);
    CHECK(rig.state->mem1.FBRAM[0][0] == 0xAA);
    CHECK(fake.recordedOps.size() == recorded + 1);
    fake.Submit(0, 0);
    CHECK_FALSE(fake.HasPendingVdp1Work());
}

TEST_CASE("GPU VDP core: a record that failed at the wait keeps the VDP2 frame, recorded in order by the next",
          "[gpu-common][core-renderer]") {
    GpuVdp1Rig rig;
    auto &fake = *rig.fake;
    fake.SetLog([](const std::string &) {});
    rig.SubmitEntryUpload();
    rig.Erase();
    fake.Record(0);
    fake.Submit(0, 7); // not signaled

    rig.Erase(); // before the frame's end
    fake.VDP2BeginFrame();
    fake.VDP2RenderLine(0);
    fake.VDP2EndFrame();
    REQUIRE(fake.HasPendingFrame());
    rig.Erase(); // after it

    fake.waitOk = false;
    CHECK_FALSE(fake.Record(0));
    CHECK(rig.Calls("Vdp2Record") == 0);
    CHECK(fake.HasPendingFrame());
    CHECK(fake.HasPendingVdp1Work());

    fake.waitOk = true;
    const auto first = static_cast<std::ptrdiff_t>(fake.calls.size());
    CHECK(fake.Record(0));
    std::vector<std::string> order;
    for (auto it = fake.calls.begin() + first; it != fake.calls.end(); ++it) {
        if (*it == "Vdp1RecordOps" || *it == "Vdp2Record") {
            order.push_back(*it);
        }
    }
    CHECK(order == std::vector<std::string>{"Vdp1RecordOps", "Vdp2Record", "Vdp1RecordOps"});
    CHECK_FALSE(fake.HasPendingFrame());
    fake.Submit(0, 0);
    CHECK_FALSE(fake.HasPendingVdp1Work());
}

// ---------------------------------------------------------------------------------------------------------------------
// The attach loop: the core creates the back halves, and steps the internal resolution down while the VDP1 back half
// is out of memory

namespace {

using brimir::gpu::Vdp1Mode;
using CreateResult = FakeGpuVdpRenderer::BackendCreateResult;
using Vdp2Create = std::array<uint32_t, 3>; // contexts, scale, fallbackScale

const char *const kVdp1SoftwareLine = "VDP1 on the GPU unavailable; VDP1 stays in software";

// A detached fake whose log lines are kept. As on GpuVdp1Rig, every test ends with the completion model checked.
struct AttachRig {
    std::unique_ptr<vdp::VDPState> state = std::make_unique<vdp::VDPState>();
    vdp::config::VDP2DebugRender debug{};
    vdp::config::VDP2AccessPatternsConfig access{};
    std::vector<std::string> log;
    std::unique_ptr<FakeGpuVdpRenderer> fake = std::make_unique<FakeGpuVdpRenderer>(*state, debug, access);

    AttachRig() {
        fake->SetLog([this](const std::string &line) { log.push_back(line); });
    }
    ~AttachRig() {
        if (std::uncaught_exceptions() == 0) {
            CHECK(fake->completionViolations == 0);
        }
    }
    AttachRig(const AttachRig &) = delete;
    AttachRig &operator=(const AttachRig &) = delete;
    size_t Calls(const char *name) const {
        return static_cast<size_t>(std::count(fake->calls.begin(), fake->calls.end(), name));
    }
    // The index of the first call of `name` in fake->calls (-1: none).
    std::ptrdiff_t FirstCall(const char *name) const {
        const auto it = std::find(fake->calls.begin(), fake->calls.end(), name);
        return it == fake->calls.end() ? -1 : it - fake->calls.begin();
    }
};

} // namespace

TEST_CASE("GPU VDP core: attach: the requested scale when everything fits", "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetInternalScale(4);
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    CHECK(fake.AttachWithFallback(1, 4));
    CHECK(fake.vdp2Creates == std::vector<Vdp2Create>{Vdp2Create{2, 4, 1}}); // the sync context with the caller's
    CHECK(fake.vdp1Creates == std::vector<uint32_t>{2});
    CHECK(fake.Attached());
    CHECK(fake.InternalScale() == 4);
    CHECK(fake.GpuVdp1());
    CHECK(rig.log.empty());
}

TEST_CASE("GPU VDP core: short of memory, the crack fill goes before VDP1 upscaling", "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.nxModel = true;
    fake.spriteNxFitsBesideMaps = false;
    fake.SetInternalScale(4);
    fake.SetVdp1Upscaling(true);
    fake.SetVdp1CrackFill(true);
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    const auto logged = [&](const std::string &text) {
        return std::count_if(rig.log.begin(), rig.log.end(),
                             [&](const std::string &line) { return line.find(text) != std::string::npos; });
    };
    REQUIRE(fake.AttachWithFallback(1, 4));
    CHECK(fake.Vdp1UpscaleScale() == 4);
    CHECK_FALSE(fake.Vdp1CrackFillActive());
    CHECK(fake.Vdp1CrackFillRequested());
    CHECK(logged("VDP1 crack fill off at this internal resolution") == 1);
    CHECK(logged("VDP1 upscaling off") == 0);

    // Tried again with the next request for a surface
    fake.spriteNxFitsBesideMaps = true;
    fake.SetVdp1Upscaling(false);
    fake.SetVdp1Upscaling(true);
    CHECK(fake.Vdp1UpscaleScale() == 4);
    CHECK(fake.Vdp1CrackFillActive());

    // Upscaling suspended for memory: turning the fill off is a reason to try again, turning it on is not
    REQUIRE(fake.SuspendVdp1Upscaling());
    CHECK(fake.Vdp1UpscaleScale() == 0);
    fake.SetVdp1CrackFill(false);
    CHECK(fake.Vdp1UpscaleScale() == 4);
    CHECK_FALSE(fake.Vdp1CrackFillActive());
    REQUIRE(fake.SuspendVdp1Upscaling());
    fake.SetVdp1CrackFill(true);
    CHECK(fake.Vdp1UpscaleScale() == 0);
    // ... and off stays off when VDP1 upscaling is not wanted
    fake.SetVdp1Upscaling(false);
    fake.SetVdp1CrackFill(false);
    CHECK(fake.Vdp1UpscaleScale() == 0);
}

TEST_CASE("GPU VDP core: the core begins Gpu VDP1 mode after the VDP1 back half was created",
          "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    SECTION("Ok: Gpu VDP1 mode begins once the hook has returned") {
        CHECK(fake.AttachWithFallback(1, 4));
        CHECK(fake.vdp1CreateGpuVdp1 == std::vector<bool>{false});
        CHECK(fake.GpuVdp1());
        // The begin's hook calls (VDP2's N x sprite surface) follow the create hook's
        const std::ptrdiff_t created = rig.FirstCall("Vdp1CreateBackend");
        const std::ptrdiff_t begun = rig.FirstCall("Vdp2ShowSpriteSurfaceNx");
        REQUIRE(created >= 0);
        REQUIRE(begun >= 0);
        CHECK(created < begun);
    }
    SECTION("Failed: Software VDP1 mode") {
        fake.vdp1Results = {CreateResult::Failed};
        CHECK(fake.AttachWithFallback(1, 4));
        CHECK(fake.vdp1CreateGpuVdp1 == std::vector<bool>{false});
        CHECK_FALSE(fake.GpuVdp1());
        CHECK(rig.Calls("Vdp2ShowSpriteSurfaceNx") == 0);
    }
}

TEST_CASE("GPU VDP core: attach: steps down while the VDP1 back half is out of memory",
          "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetInternalScale(4);
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    fake.vdp1Results = {CreateResult::OutOfMemory, CreateResult::OutOfMemory};
    CHECK(fake.AttachWithFallback(1, 4));
    CHECK(fake.vdp2Creates ==
          std::vector<Vdp2Create>{Vdp2Create{2, 4, 1}, Vdp2Create{2, 3, 1}, Vdp2Create{2, 2, 1}});
    CHECK(fake.vdp1Creates == std::vector<uint32_t>{2, 2, 2});
    CHECK(rig.Calls("Vdp2DestroyBackend") == 3); // one before the first create
    CHECK(fake.InternalScale() == 2);
    CHECK(fake.RequestedInternalScale() == 4);
    CHECK(fake.GpuVdp1());
    CHECK(rig.log == std::vector<std::string>{"VDP1 on the GPU unavailable at 4x; trying 3x",
                                              "VDP1 on the GPU unavailable at 3x; trying 2x",
                                              "VDP2 internal resolution: requested 4x, using 2x"});
}

TEST_CASE("GPU VDP core: attach: another VDP1 failure keeps the scale with VDP1 in software",
          "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetInternalScale(4);
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    fake.vdp1Results = {CreateResult::Failed};
    CHECK(fake.AttachWithFallback(1, 4));
    CHECK(fake.vdp2Creates.size() == 1);
    CHECK(fake.InternalScale() == 4);
    CHECK_FALSE(fake.GpuVdp1());
    CHECK(fake.Attached());
    CHECK(rig.log == std::vector<std::string>{kVdp1SoftwareLine});
}

TEST_CASE("GPU VDP core: attach: out of memory at 1x keeps VDP1 in software", "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetInternalScale(1);
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    fake.vdp1Results = {CreateResult::OutOfMemory};
    CHECK(fake.AttachWithFallback(1, 4));
    CHECK(fake.vdp2Creates.size() == 1);
    CHECK_FALSE(fake.GpuVdp1());
    CHECK(fake.Attached());
    CHECK(rig.log == std::vector<std::string>{kVdp1SoftwareLine});
}

TEST_CASE("GPU VDP core: attach: no VDP2 back half: not attached, VDP1 not tried", "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetInternalScale(4);
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    fake.vdp2CreateOk = false;
    CHECK_FALSE(fake.AttachWithFallback(1, 4));
    CHECK(fake.vdp2Creates.size() == 1);
    CHECK_FALSE(fake.Attached());
    CHECK(fake.vdp1Creates.empty());
    CHECK_FALSE(fake.GpuVdp1());
    CHECK(rig.log.empty());
}

TEST_CASE("GPU VDP core: attach: no VDP2 back half after a step down: not attached", "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetInternalScale(4);
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    fake.vdp1Results = {CreateResult::OutOfMemory};
    fake.vdp2Results = {true, false};
    CHECK_FALSE(fake.AttachWithFallback(1, 4));
    CHECK(fake.vdp2Creates == std::vector<Vdp2Create>{Vdp2Create{2, 4, 1}, Vdp2Create{2, 3, 1}});
    CHECK(fake.vdp1Creates == std::vector<uint32_t>{2});
    CHECK_FALSE(fake.Attached());
    CHECK_FALSE(fake.GpuVdp1());
    CHECK(rig.log == std::vector<std::string>{"VDP1 on the GPU unavailable at 4x; trying 3x"});
}

TEST_CASE("GPU VDP core: attach: the cap limits the requested scale", "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetInternalScale(4);
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    CHECK(fake.AttachWithFallback(1, 2));
    REQUIRE(fake.vdp2Creates.size() == 1);
    CHECK(fake.vdp2Creates[0][1] == 2);
    CHECK(fake.InternalScale() == 2);
    CHECK(fake.RequestedInternalScale() == 4);
    CHECK(rig.log == std::vector<std::string>{"VDP2 internal resolution: requested 4x, using 2x"});
}

TEST_CASE("GPU VDP core: attach: software VDP1 mode asks for no sync context and no VDP1 back half",
          "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetInternalScale(2);
    fake.SetVdp1Mode(Vdp1Mode::Software);
    CHECK(fake.AttachWithFallback(3, 4));
    REQUIRE(fake.vdp2Creates.size() == 1);
    CHECK(fake.vdp2Creates[0][0] == 3);
    CHECK(fake.vdp1Creates.empty());
    CHECK(fake.Attached());
    CHECK_FALSE(fake.GpuVdp1());
    CHECK(rig.log.empty());
}

TEST_CASE("GPU VDP core: the fake's Attach without Gpu VDP1 requests Software and attaches",
          "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetVdp1Mode(Vdp1Mode::Gpu); // Attach's argument decides
    const bool attached = fake.Attach(1, false);
    CHECK((attached && fake.RequestedVdp1Mode() == Vdp1Mode::Software && !fake.GpuVdp1() && fake.Attached()));
}

TEST_CASE("GPU VDP core: attach: the previous effective scale is the VDP2 back half's fallback, and what it "
          "creates is the effective scale",
          "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    fake.SetInternalScale(4);
    fake.FallBackInternalScale(2); // detached: the last effective scale
    fake.vdp2MaxScale = 3;
    CHECK(fake.AttachWithFallback(1, 4));
    CHECK(fake.vdp2Creates == std::vector<Vdp2Create>{Vdp2Create{1, 4, 2}});
    CHECK(fake.InternalScale() == 2);
    CHECK(fake.RequestedInternalScale() == 4);
    CHECK(rig.log == std::vector<std::string>{"VDP2 internal resolution: requested 4x, using 2x"});
}

TEST_CASE("GPU VDP core: attach: attaching again leaves Gpu VDP1 mode first", "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    rig.state->fbIndex.draw = rig.state->fbIndex.display = 0;
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    REQUIRE(fake.AttachWithFallback(1, 4));
    REQUIRE(fake.GpuVdp1());
    fake.VDP1EraseFramebuffer(100000); // the GPU holds newer data: leaving with a sync makes a sync submit

    fake.calls.clear();
    CHECK(fake.AttachWithFallback(1, 4));
    const std::ptrdiff_t sync = rig.FirstCall("SubmitSync");
    const std::ptrdiff_t vdp1Destroyed = rig.FirstCall("Vdp1DestroyBackend");
    const std::ptrdiff_t vdp2Destroyed = rig.FirstCall("Vdp2DestroyBackend");
    const std::ptrdiff_t created = rig.FirstCall("Vdp2CreateBackend");
    REQUIRE(sync >= 0);
    REQUIRE(vdp1Destroyed >= 0);
    REQUIRE(vdp2Destroyed >= 0);
    REQUIRE(created >= 0);
    CHECK(sync < vdp1Destroyed);
    CHECK(vdp1Destroyed < vdp2Destroyed);
    CHECK(vdp2Destroyed < created);
    CHECK(fake.GpuVdp1());
    CHECK(rig.log.empty());
}

TEST_CASE("GPU VDP core: detach: Gpu VDP1 mode is left before the VDP2 back half goes away",
          "[gpu-common][core-renderer]") {
    AttachRig rig;
    auto &fake = *rig.fake;
    rig.state->fbIndex.draw = rig.state->fbIndex.display = 0;
    fake.SetVdp1Mode(Vdp1Mode::Gpu);
    REQUIRE(fake.AttachWithFallback(1, 4));
    REQUIRE(fake.GpuVdp1());
    fake.VDP1EraseFramebuffer(100000); // the GPU holds newer data: only a detach that keeps the state reads it back
    fake.VDP2BeginFrame();
    fake.VDP2RenderLine(0);
    fake.VDP2EndFrame();
    REQUIRE(fake.HasPendingFrame());

    fake.calls.clear();
    SECTION("keeping the state: one sync submit") {
        fake.DetachBoth(false);
        CHECK(rig.Calls("SubmitSync") == 1);
        CHECK(fake.Vdp1Sync().syncSubmits[Kind(Vdp1SyncKind::Detach)] == 1);
    }
    SECTION("discarding the state: no sync submit") {
        fake.DetachBoth(true);
        CHECK(rig.Calls("SubmitSync") == 0);
    }
    const std::ptrdiff_t vdp1Destroyed = rig.FirstCall("Vdp1DestroyBackend");
    const std::ptrdiff_t vdp2Destroyed = rig.FirstCall("Vdp2DestroyBackend");
    REQUIRE(vdp1Destroyed >= 0);
    REQUIRE(vdp2Destroyed >= 0);
    CHECK(vdp1Destroyed < vdp2Destroyed);
    CHECK(rig.Calls("Vdp2Record") == 0);
    CHECK_FALSE(fake.FrontEnd().HasFrame()); // the pending frame is dropped, not kept for the next attach
    CHECK_FALSE(fake.Attached());
    CHECK_FALSE(fake.GpuVdp1());
    CHECK(rig.log.empty());
}
