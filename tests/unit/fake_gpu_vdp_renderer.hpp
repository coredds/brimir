#pragma once

// A GpuVdpRendererCore without a GPU (test-only): every hook records its name in `calls`, the GPU FBRAM is `gpu` (eight
// 256 KiB slices) and a readback snapshots its slices per context. Drives the core's record, submit and attach paths
// with no graphics API.
//
// The fake's bytes are ready at record time, so what a real back half would get wrong is counted instead:
// - completionViolations: a context's readback was read (Vdp1ReadbackData), or the context was begun again
//   (Vdp1BeginContext), while the fence of its last submitted work had not signaled. A back half whose readback
//   buffers are written by the GPU would have handed out bytes that are not there yet.
// - finalViolations, with issuedWorkIsFinal (an API that executes work when it is issued, e.g. OpenGL): a recorded
//   command buffer was dropped, or an op list was recorded a second time. The ops would have run twice.

#include <gpu/common/gpu_vdp_renderer_core.hpp>
#include <gpu/vdp2/vdp2_bindings.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace brimir::gpu::test {

class FakeGpuVdpRenderer final : public GpuVdpRendererCore {
public:
    FakeGpuVdpRenderer(ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &debug,
                       const ymir::vdp::config::VDP2AccessPatternsConfig &access)
        : GpuVdpRendererCore(state, debug, access, "[fake] ") {
        for (auto &slice : gpu) {
            slice.assign(vdp1::kFbramSliceSize, 0);
        }
    }
    ~FakeGpuVdpRenderer() override { DestroyGpuVdp1(); }

    // Test API
    using BackendCreateResult = GpuVdpRendererCore::BackendCreateResult;

    // Attached with `frameContexts` frame contexts, in Gpu VDP1 mode or not: the core's attach loop, as a back half
    // attaches (the create hooks answer as configured; on their defaults, at the requested internal resolution).
    // AttachBackHalves' result: false when no VDP2 back half could be created (a failed VDP1 one still answers true:
    // check GpuVdp1()).
    bool Attach(uint32_t frameContexts, bool gpuVdp1) {
        SetVdp1Mode(gpuVdp1 ? Vdp1Mode::Gpu : Vdp1Mode::Software);
        return AttachBackHalves(frameContexts, vdp2::kMaxRenderScale);
    }
    // The core's attach loop with the caller's cap, through the create hooks (vdp2MaxScale, vdp2CreateOk, vdp1Results).
    bool AttachWithFallback(uint32_t frameContexts, uint32_t maxScale) {
        return AttachBackHalves(frameContexts, maxScale);
    }
    bool Record(uint32_t context) { return RecordPending(context); }
    bool RecordOps(uint32_t context) { return RecordPendingVdp1(context); }
    // The last record call's work was submitted with fence `id` (0: it has completed). After a record call that did
    // not begin `context` nothing was issued: the context's earlier work, and that work's fence, are still its last.
    void Submit(uint32_t context, uint64_t id) {
        if (begunContexts.erase(context) != 0) {
            WorkIssued(context, id);
        }
        Submitted(context, GpuFence{id});
    }
    void Abandon() {
        AbandonGpuState();
        ForgetWork(); // no hook says so
    }
    void Detach(bool discard) { LeaveGpuVdp1(!discard); }
    // The core's detach: both back halves go (Detach leaves the VDP2 one).
    void DetachBoth(bool discard) { DetachBackHalves(discard); }
    bool Grow(uint32_t frameContexts) { return GrowFrameContexts(frameContexts); }
    uint32_t FrameContexts() const { return GpuVdpRendererCore::FrameContexts(); }

    // What SubmitSync answers: the work completed; refused (`record` not called); issued, the wait for it failed.
    enum class SyncMode { Complete, Refuse, IssueOnly };

    mutable std::vector<std::string> calls;
    std::array<std::vector<uint8_t>, 8> gpu;                          // the fake GPU FBRAM
    std::map<uint32_t, std::array<std::vector<uint8_t>, 8>> readbacks; // per context: the slices read back
    std::vector<size_t> recordedOps;                                  // ops.ops.size() per Vdp1RecordOps
    std::vector<uint32_t> uploads;                                    // sliceMask per Vdp1RecordFbramUpload
    std::set<uint64_t> signaled;                                      // fences FenceSignaled reports complete
    // WaitFence signals the fence; false: the wait fails, unless the fence has signaled already
    bool waitOk = true;
    SyncMode syncMode = SyncMode::Complete;
    uint64_t syncFence = 100;                                         // IssueOnly: the issued work's fence
    bool readbackOk = true;                                           // false: Vdp1ReadbackData answers nullptr
    bool issuedWorkIsFinal = false;                                   // drops and replays count in finalViolations
    mutable uint32_t completionViolations = 0;                        // see the top of this file
    uint32_t finalViolations = 0;
    bool vdp2 = false; // Vdp2Attached
    // The create hooks. Vdp2CreateBackend creates `scale` if it fits (at most vdp2MaxScale), else `fallbackScale` if
    // it fits, else 1; nothing when !vdp2CreateOk, or when vdp2Results says so for that call.
    uint32_t vdp2MaxScale = 4;
    bool vdp2CreateOk = true;
    std::vector<bool> vdp2Results;                       // Vdp2CreateBackend's answers, front to back (empty: Ok)
    uint32_t vdp2Scale = 0;                              // Vdp2Scale: the scale created (0: none)
    std::vector<BackendCreateResult> vdp1Results;        // Vdp1CreateBackend's answers, front to back (empty: Ok)
    std::vector<std::array<uint32_t, 3>> vdp2Creates;    // contexts, scale, fallbackScale per Vdp2CreateBackend
    std::vector<uint32_t> vdp1Creates;                   // contexts per Vdp1CreateBackend
    std::vector<bool> vdp1CreateGpuVdp1;                 // GpuVdp1() inside each Vdp1CreateBackend
    // VDP1's N x surface (nxModel: Vdp1SetNxScale makes it; else there is never one) and the crack fill's cover maps
    // with it. !spriteNxFitsBesideMaps: VDP2's N x sprite images fit only without the maps.
    bool nxModel = false;
    uint32_t nxScale = 0;
    bool crackFillWanted = false;
    bool coverMaps = false;
    bool spriteNxFitsBesideMaps = true;

private:
    // The completion model. submittedFence: per context, the fence of its last submitted work (0: completed).
    // recordedLists: the op lists recorded since the last submit, by the address of their op storage. The core keeps
    // a list (its Vdp1Work, only ever moved) from the record call until the command buffer is submitted, so until
    // then the address names the list; a submit forgets them, since the core frees the lists there and a later list
    // may get the same address. Op counts or contents would not do: two lists can hold the same ops.
    std::map<uint32_t, uint64_t> submittedFence;
    std::set<const vdp1::Vdp1Op *> recordedLists;
    uint32_t begunContext = 0;        // the last Vdp1BeginContext's
    std::set<uint32_t> begunContexts; // begun, and not submitted since

    void WorkIssued(uint32_t context, uint64_t fence) {
        submittedFence[context] = fence;
        recordedLists.clear();
    }
    void ForgetWork() {
        submittedFence.clear();
        recordedLists.clear();
        begunContexts.clear();
    }
    // `context`'s last submitted work has not completed: its fence has not signaled (a successful wait signals it).
    bool Incomplete(uint32_t context) const {
        const auto it = submittedFence.find(context);
        return it != submittedFence.end() && it->second != 0 && signaled.count(it->second) == 0;
    }

protected:
    // VDP2
    bool Vdp2Attached() const override {
        calls.emplace_back("Vdp2Attached");
        return vdp2;
    }
    bool Vdp2Ok() const override {
        calls.emplace_back("Vdp2Ok");
        return true;
    }
    bool Vdp2CreateBackend(uint32_t contexts, uint32_t scale, uint32_t fallbackScale) override {
        calls.emplace_back("Vdp2CreateBackend");
        vdp2Creates.push_back({contexts, scale, fallbackScale});
        bool ok = vdp2CreateOk;
        if (!vdp2Results.empty()) {
            ok = ok && vdp2Results.front();
            vdp2Results.erase(vdp2Results.begin());
        }
        if (!ok) {
            return false;
        }
        vdp2Scale = scale <= vdp2MaxScale ? scale : fallbackScale <= vdp2MaxScale ? fallbackScale : 1;
        vdp2 = true;
        return true;
    }
    void Vdp2DestroyBackend() override {
        calls.emplace_back("Vdp2DestroyBackend");
        vdp2 = false;
        vdp2Scale = 0;
    }
    uint32_t Vdp2Scale() const override {
        calls.emplace_back("Vdp2Scale");
        return vdp2Scale;
    }
    bool Vdp2Record(const vdp2::Vdp2FrameRecord &, uint32_t) override {
        calls.emplace_back("Vdp2Record");
        return true;
    }
    bool Vdp2SetScale(uint32_t) override {
        calls.emplace_back("Vdp2SetScale");
        return true;
    }
    void Vdp2ReleaseSpriteSurfaceNx() override { calls.emplace_back("Vdp2ReleaseSpriteSurfaceNx"); }
    bool Vdp2ShowSpriteSurfaceNx(bool show) override {
        calls.emplace_back("Vdp2ShowSpriteSurfaceNx");
        return !show || !coverMaps || spriteNxFitsBesideMaps;
    }
    bool Vdp2ShowsNxSprites() const override {
        calls.emplace_back("Vdp2ShowsNxSprites");
        return false;
    }

    // VDP1
    BackendCreateResult Vdp1CreateBackend(uint32_t contexts) override {
        calls.emplace_back("Vdp1CreateBackend");
        vdp1Creates.push_back(contexts);
        vdp1CreateGpuVdp1.push_back(GpuVdp1());
        BackendCreateResult result = BackendCreateResult::Ok;
        if (!vdp1Results.empty()) {
            result = vdp1Results.front();
            vdp1Results.erase(vdp1Results.begin());
        }
        return result; // on Ok the core begins Gpu VDP1 mode
    }
    bool Vdp1BeginContext(uint32_t context) override {
        calls.emplace_back("Vdp1BeginContext");
        if (Incomplete(context)) {
            ++completionViolations;
        }
        begunContext = context;
        begunContexts.insert(context);
        return true;
    }
    bool Vdp1RecordOps(const vdp1::Vdp1OpList &ops, uint32_t) override {
        calls.emplace_back("Vdp1RecordOps");
        recordedOps.push_back(ops.ops.size());
        if (!recordedLists.insert(ops.ops.data()).second && issuedWorkIsFinal) {
            ++finalViolations; // a replay
        }
        return true;
    }
    bool Vdp1RecordFbramUpload(std::span<const uint8_t> fbram, uint32_t sliceMask, uint32_t) override {
        calls.emplace_back("Vdp1RecordFbramUpload");
        uploads.push_back(sliceMask);
        for (uint32_t slice = 0; slice < 8; ++slice) {
            if ((sliceMask >> slice) & 1u) {
                std::memcpy(gpu[slice].data(), fbram.data() + size_t{slice} * vdp1::kFbramSliceSize,
                            vdp1::kFbramSliceSize);
            }
        }
        return true;
    }
    bool Vdp1RecordReadback(uint32_t context, uint32_t sliceMask) override {
        calls.emplace_back("Vdp1RecordReadback");
        auto &slices = readbacks[context];
        for (uint32_t slice = 0; slice < 8; ++slice) {
            if ((sliceMask >> slice) & 1u) {
                slices[slice] = gpu[slice];
            }
        }
        return true;
    }
    const uint8_t *Vdp1ReadbackData(uint32_t context, uint32_t slice) const override {
        calls.emplace_back("Vdp1ReadbackData");
        if (Incomplete(context)) {
            ++completionViolations;
        }
        const auto it = readbacks.find(context);
        if (!readbackOk || it == readbacks.end() || slice >= 8 || it->second[slice].empty()) {
            return nullptr;
        }
        return it->second[slice].data();
    }
    bool Vdp1NxWorkPending() const override {
        calls.emplace_back("Vdp1NxWorkPending");
        return false;
    }
    bool Vdp1RecordNxWork(uint32_t) override {
        calls.emplace_back("Vdp1RecordNxWork");
        return true;
    }
    uint32_t Vdp1NxScale() const override {
        calls.emplace_back("Vdp1NxScale");
        return nxScale;
    }
    bool Vdp1SetNxScale(uint32_t scale) override {
        calls.emplace_back("Vdp1SetNxScale");
        if (nxModel) {
            nxScale = scale;
            coverMaps = crackFillWanted && scale != 0;
        }
        return true;
    }
    std::string Vdp1NxFailureName() const override {
        calls.emplace_back("Vdp1NxFailureName");
        return {};
    }
    uint64_t Vdp1NxMemoryBytes() const override {
        calls.emplace_back("Vdp1NxMemoryBytes");
        return 0;
    }
    // The crack fill's hooks are not in `calls`: the core asks for them at every detach
    bool Vdp1SetCrackFill(bool enabled) override {
        crackFillWanted = enabled;
        coverMaps = enabled && nxScale != 0;
        return true;
    }
    bool Vdp1CrackFill() const override { return coverMaps; }
    std::string Vdp1CrackFillFailureName() const override { return {}; }
    bool Vdp1EnableTimestamps() override {
        calls.emplace_back("Vdp1EnableTimestamps");
        return true;
    }
    double Vdp1TakeGpuSeconds() override {
        calls.emplace_back("Vdp1TakeGpuSeconds");
        return 0;
    }
    void Vdp1DestroyBackend() override {
        calls.emplace_back("Vdp1DestroyBackend");
        ForgetWork();
    }

    // Both halves
    NxRecordStats CollectNxRecordStats(bool) const override {
        calls.emplace_back("CollectNxRecordStats");
        return {};
    }
    void BackendsFrameDropped(bool) override {
        calls.emplace_back("BackendsFrameDropped");
        if (issuedWorkIsFinal) {
            ++finalViolations;
        }
    }
    SyncSubmitOutcome SubmitSync(const std::function<bool()> &record) override {
        calls.emplace_back("SubmitSync");
        if (syncMode == SyncMode::Refuse || !record()) {
            return {SyncSubmitResult::NotIssued};
        }
        // `record` began the sync context
        begunContexts.erase(begunContext);
        if (syncMode == SyncMode::IssueOnly) {
            WorkIssued(begunContext, syncFence);
            return {SyncSubmitResult::IssuedIncomplete, GpuFence{syncFence}};
        }
        WorkIssued(begunContext, 0);
        return {SyncSubmitResult::Completed};
    }
    bool FenceSignaled(GpuFence fence) override {
        calls.emplace_back("FenceSignaled");
        return signaled.count(static_cast<uint64_t>(fence)) != 0;
    }
    bool WaitFence(GpuFence fence) override {
        calls.emplace_back("WaitFence");
        if (waitOk) {
            signaled.insert(static_cast<uint64_t>(fence));
        }
        return signaled.count(static_cast<uint64_t>(fence)) != 0; // a signaled fence needs no wait
    }
    void BackendLogChanged() override { calls.emplace_back("BackendLogChanged"); }
    void ReportPassProfile() override { calls.emplace_back("ReportPassProfile"); }
};

} // namespace brimir::gpu::test
