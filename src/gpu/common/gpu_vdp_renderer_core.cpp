#include "gpu_vdp_renderer_core.hpp"

#include "gpu/vdp2/vdp2_bindings.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <optional>
#include <span>

namespace brimir::gpu {

using namespace ymir;
using namespace ymir::vdp;

namespace {

// Adds the scope's duration to `seconds` when `on` (FrameProbe).
class ProbeTimer {
public:
    ProbeTimer(bool on, double &seconds) : m_seconds(on ? &seconds : nullptr) {
        if (m_seconds != nullptr) {
            m_start = std::chrono::steady_clock::now();
        }
    }
    ~ProbeTimer() {
        if (m_seconds != nullptr) {
            *m_seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count();
        }
    }
    ProbeTimer(const ProbeTimer &) = delete;
    ProbeTimer &operator=(const ProbeTimer &) = delete;

private:
    double *m_seconds;
    std::chrono::steady_clock::time_point m_start{};
};

constexpr uint32_t kSliceSize = vdp1::kFbramSliceSize;
static_assert(sizeof(SpriteFB) == kSliceSize);

} // namespace

GpuVdpRendererCore::GpuVdpRendererCore(VDPState &state, config::VDP2DebugRender &vdp2DebugRenderOptions,
                                       const config::VDP2AccessPatternsConfig &vdp2AccessPatternsConfig,
                                       std::string_view logPrefix)
    : HardwareVDPRendererBase(VDPRendererType::External)
    , m_state(state)
    , m_vdp1(std::make_unique<SoftwareVDPRenderer>(state, vdp2DebugRenderOptions, vdp2AccessPatternsConfig))
    , m_front(state, vdp2AccessPatternsConfig)
    , m_vdp1Front(state)
    , m_shadow(state)
    , m_readbackSource([this](uint32_t c, uint32_t s) { return GpuVdp1() ? Vdp1ReadbackData(c, s) : nullptr; })
    , m_logPrefix(logPrefix) {}

GpuVdpRendererCore::~GpuVdpRendererCore() = default;

// -----------------------------------------------------------------------------
// Attach and detach (for the back halves)

bool GpuVdpRendererCore::AttachBackHalves(uint32_t frameContexts, uint32_t maxScale) {
    if (Vdp2Attached()) {
        LeaveGpuVdp1(true);
    }
    Vdp2DestroyBackend();
    // The requested scale (capped), else the previous effective one, else 1: the back half tries them in that order,
    // each allocated directly (failures logged by it).
    const uint32_t cap = std::clamp<uint32_t>(maxScale, 1, vdp2::kMaxRenderScale);
    uint32_t wanted = std::min(RequestedInternalScale(), cap);
    const uint32_t previous = std::min(InternalScale(), cap);
    const bool gpuVdp1 = RequestedVdp1Mode() == Vdp1Mode::Gpu;
    // Gpu VDP1 mode: one more upload context, the sync submits'
    const uint32_t contexts = frameContexts + (gpuVdp1 ? 1u : 0u);
    for (;;) {
        if (!Vdp2CreateBackend(contexts, wanted, previous < wanted ? previous : 1)) {
            return false;
        }
        SetEffectiveInternalScale(Vdp2Scale());
        SetFrameContexts(frameContexts);
        // A new back half has none of the state: everything is uploaded with the next frame, and its composite starts
        // cleared (the back half clears it on first use).
        ResetVdp2Front();
        const BackendCreateResult vdp1 = gpuVdp1 ? Vdp1CreateBackend(contexts) : BackendCreateResult::Ok;
        if (vdp1 == BackendCreateResult::Ok) {
            if (gpuVdp1) {
                BeginGpuVdp1(contexts); // the VDP1 back half exists, next to an attached VDP2 one
            }
            break;
        }
        // Only a GPU short of memory tries a lower internal resolution; any other failure keeps this one with VDP1 in
        // software
        if (InternalScale() <= 1 || vdp1 != BackendCreateResult::OutOfMemory) {
            Log("VDP1 on the GPU unavailable; VDP1 stays in software");
            break;
        }
        // The VDP1 back half did not fit next to this internal resolution's resources (a GPU short of memory): a lower
        // internal resolution, so VDP1 stays on the GPU (nothing was recorded with this back half yet)
        Log("VDP1 on the GPU unavailable at " + std::to_string(InternalScale()) + "x; trying " +
            std::to_string(InternalScale() - 1) + "x");
        wanted = InternalScale() - 1;
        Vdp2DestroyBackend();
    }
    if (InternalScale() != RequestedInternalScale()) {
        Log("VDP2 internal resolution: requested " + std::to_string(RequestedInternalScale()) + "x, using " +
            std::to_string(InternalScale()) + "x");
    }
    return true;
}

void GpuVdpRendererCore::DetachBackHalves(bool discardState) {
    LeaveGpuVdp1(!discardState);
    ResetVdp2Front();
    Vdp2DestroyBackend();
}

void GpuVdpRendererCore::ResetVdp2Front() {
    m_front.ConsumeFrame();
    m_front.MarkAllDirty();
}

void GpuVdpRendererCore::SetFrameContexts(uint32_t n) {
    m_frameContexts = n;
}

bool GpuVdpRendererCore::GrowFrameContexts(uint32_t frameContexts) {
    const uint32_t extra = m_gpuVdp1 ? 1u : 0u;
    if (m_gpuVdp1 && frameContexts > m_frameContexts) {
        // The sync context moves up. A sync submit that was issued but is not complete would stay behind on an index
        // that becomes a frame context, with a fence the back half gives up at its next sync submit: it completes
        // first (a wait counted as a detach's: the owner is changing its contexts). When that wait fails nothing
        // changes (logged by the wait).
        if (!CompleteContext(m_frameContexts, Vdp1SyncKind::Detach)) {
            return false;
        }
    }
    m_frameContexts = std::max(m_frameContexts, frameContexts);
    if (m_contextFences.size() < m_frameContexts + extra) {
        m_contextFences.resize(m_frameContexts + extra, GpuFence::None);
    }
    return true;
}

void GpuVdpRendererCore::SetEffectiveInternalScale(uint32_t n) {
    m_internalScale = n;
}

void GpuVdpRendererCore::AbandonGpuState() {
    m_front.ConsumeFrame();
    m_front.MarkAllDirty();
    if (m_gpuVdp1) {
        // No GPU API call and no read of the readback buffers (their memory may be gone with the device): software
        // continues from the shadow as of the last merge (rule 8).
        HandToSoftware();
    }
    NotifyVdp1Rescale(0);
    m_gpuVdp1 = false;
    m_vdp1Queue.clear();
    m_vdp1Recorded.clear();
    m_vdp2FrameRecorded = false;
    m_vdp1BeforeFrame = 0;
    m_shadow.DropProposal();
    m_contextFences.clear();
    (void)m_vdp1Front.TakeOps();
}

void GpuVdpRendererCore::EnableThreadedVDP1(bool enable) {
    m_vdp1->EnableThreadedVDP1(enable);
    m_threadedVDP1 = enable;
}

bool GpuVdpRendererCore::HasPendingFrame() const {
    return Vdp2Attached() && m_front.HasFrame();
}

bool GpuVdpRendererCore::RecordPending(uint32_t context) {
    if (m_gpuVdp1) {
        bool frameRecorded = false;
        RecordVdp1Work(context, FramePolicy::Record, frameRecorded);
        return frameRecorded;
    }
    m_vdp1Recorded.clear();
    m_vdp2FrameRecorded = false;
    m_lastNxStats = {};
    if (!HasPendingFrame()) {
        return false;
    }
    const bool recorded = Vdp2Record(m_front.Frame(), context);
    m_lastNxStats = CollectNxRecordStats(recorded);
    m_vdp2FrameRecorded = recorded;
    m_front.ConsumeFrame();
    if (!recorded) {
        // The frame's snapshots never reached the GPU.
        m_front.MarkAllDirty();
    }
    return recorded;
}

bool GpuVdpRendererCore::HasPendingVdp1Work() const {
    if (!m_gpuVdp1) {
        return false;
    }
    if (!m_vdp1Queue.empty() || m_vdp1Front.HasPendingOps()) {
        return true;
    }
    // A new N x surface waiting for its rebuild
    if (Vdp1NxScale() != 0 && Vdp1NxWorkPending()) {
        return true;
    }
    // A GpuNewer slice whose readback no command buffer took yet (rule 2: none may outlive the retro_run)
    for (uint32_t slice = 0; slice < 8; ++slice) {
        if (((Vdp1Shadow::ShadowedSlices(m_enhancements.deinterlace) >> slice) & 1u) &&
            m_shadow.NeedsReadback(slice, m_shadow.Seq())) {
            return true;
        }
    }
    return false;
}

bool GpuVdpRendererCore::RecordPendingVdp1(uint32_t context) {
    if (!HasPendingVdp1Work()) {
        m_vdp1Recorded.clear();
        m_vdp1OneTimeRecorded = false;
        m_vdp2FrameRecorded = false;
        m_lastNxStats = {};
        return false;
    }
    bool frameRecorded = false;
    return RecordVdp1Work(context, FramePolicy::Keep, frameRecorded) && RecordedVdp1Work();
}

bool GpuVdpRendererCore::TakeFrameRecordedBySync() {
    const bool recorded = m_frameRecordedBySync;
    m_frameRecordedBySync = false;
    return recorded;
}

void GpuVdpRendererCore::RecordedFrameDropped() {
    // Only a dropped command buffer that holds a VDP2 frame re-arms its one-time work: after a frame a sync submit
    // recorded (and submitted), the backend's last Record is not the dropped one.
    BackendsFrameDropped(m_vdp2FrameRecorded);
    m_vdp2FrameRecorded = false;
    m_front.MarkAllDirty();
    m_shadow.DropProposal(); // its readbacks never happen
    m_vdp1OneTimeRecorded = false; // re-armed by the back half's FrameDropped
    if (!m_vdp1Recorded.empty()) {
        // The dropped ops come before everything still pending (they were recorded first).
        const size_t count = m_vdp1Recorded.size();
        m_vdp1Queue.insert(m_vdp1Queue.begin(), std::make_move_iterator(m_vdp1Recorded.begin()),
                           std::make_move_iterator(m_vdp1Recorded.end()));
        m_vdp1Recorded.clear();
        m_vdp1BeforeFrame += count;
    }
}

bool GpuVdpRendererCore::SetInternalScale(uint32_t n) {
    if (n < 1 || n > vdp2::kMaxRenderScale) {
        return false;
    }
    m_requestedScale = n;
    m_vdp1NxSuspendedAt = 0; // a new request: VDP1 upscaling is tried again
    return FallBackInternalScale(n);
}

bool GpuVdpRendererCore::FallBackInternalScale(uint32_t n) {
    if (n < 1 || n > vdp2::kMaxRenderScale) {
        return false;
    }
    if (BackHalfLost()) {
        return false; // logged when it was lost
    }
    if (Vdp2Attached()) {
        // VDP1 upscaling: the N x sprite surface of the old scale is freed before the VDP2 resources of the new one are
        // allocated, and the new one allocated after them (its contents are rebuilt from the GPU FBRAM).
        const bool nxChanges = GpuVdp1() && Vdp1NxScale() != Vdp1NxTarget(n);
        if (nxChanges) {
            ApplyVdp1NxScale(0);
        }
        if (!Vdp2SetScale(n)) {
            if (Vdp2Ok()) {
                if (nxChanges) {
                    ApplyVdp1NxScale(Vdp1NxTarget(m_internalScale));
                }
            } else {
                // Not even the previous scale's layers again: nothing can be recorded with this back half any more
                // (the N x sprite surface stays freed). The owner detaches the renderer (BackHalfLost).
                Log("VDP2 back half lost at the internal resolution change; the renderer has to be attached again");
            }
            return false; // logged by the back half, which keeps its scale
        }
        m_internalScale = n;
        if (nxChanges) {
            ApplyVdp1NxScale(Vdp1NxTarget(n));
        }
        return true;
    }
    m_internalScale = n;
    return true;
}

uint32_t GpuVdpRendererCore::Vdp1NxTarget(uint32_t n) const {
    return m_vdp1Upscaling && n > 1 && n != m_vdp1NxSuspendedAt ? n : 0;
}

bool GpuVdpRendererCore::SuspendVdp1Upscaling() {
    if (Vdp1UpscaleScale() == 0) {
        return false;
    }
    m_vdp1NxSuspendedAt = m_internalScale;
    ApplyVdp1NxScale(0);
    Log("VDP1 upscaling off at " + std::to_string(m_internalScale) + "x: the GPU is short of memory");
    return true;
}

uint32_t GpuVdpRendererCore::Vdp1UpscaleScale() const {
    return GpuVdp1() ? Vdp1NxScale() : 0;
}

void GpuVdpRendererCore::ApplyVdp1NxScale(uint32_t scale) {
    if (!GpuVdp1()) {
        return;
    }
    if (Vdp1NxScale() != scale) {
        // Free first: VDP2's N x sprite images, then the old surface (Vdp1SetNxScale)
        if (Vdp2Attached()) {
            Vdp2ReleaseSpriteSurfaceNx();
        }
        if (!Vdp1SetNxScale(scale)) {
            Log("VDP1 upscaling: the " + std::to_string(scale) + "x sprite surface could not be allocated (" +
                Vdp1NxFailureName() + "); VDP1 upscaling off at this internal resolution");
        } else if (scale != 0) {
            Log("VDP1 upscaling: sprite surface at " + std::to_string(scale) + "x (" +
                std::to_string(Vdp1NxMemoryBytes() / (1024 * 1024)) + " MiB)");
        }
        if (scale == 0) {
            Vdp1SetCrackFill(m_vdp1CrackFill); // maps given up for memory are tried again with the next surface
        }
        NotifyVdp1Rescale(Vdp1NxScale());
        SyncVdp1CrackFill();
    }
    SyncVdp2NxSprites();
}

void GpuVdpRendererCore::SetVdp1CrackFill(bool enabled) {
    if (m_vdp1CrackFill == enabled) {
        return;
    }
    m_vdp1CrackFill = enabled;
    if (GpuVdp1()) {
        Vdp1SetCrackFill(enabled);
        SyncVdp1CrackFill();
        if (!enabled && Vdp2Attached() && Vdp1NxScale() == 0) {
            // VDP1 upscaling given up for memory: without the maps it may fit
            m_vdp1NxSuspendedAt = 0;
            ApplyVdp1NxScale(Vdp1NxTarget(m_internalScale));
        }
    }
}

void GpuVdpRendererCore::SyncVdp1CrackFill(bool givenUp) {
    const bool active = Vdp1CrackFillActive();
    m_vdp1Front.SetCrackFill(active);
    if (m_vdp1CrackFill && !active && GpuVdp1() && Vdp1NxScale() != 0) {
        Log("VDP1 crack fill off at this internal resolution: " +
            (givenUp ? "the GPU is short of memory"
                     : "its cover maps could not be made (" + Vdp1CrackFillFailureName() + ")"));
    } else if (active) {
        Log("VDP1 crack fill: cover maps at " + std::to_string(Vdp1NxScale()) + "x (" +
            std::to_string(2 * vdp1::Vdp1NxCoverBufferSize(Vdp1NxScale()) / (1024 * 1024)) + " MiB)");
    }
    if (m_vdp1WorkObserver && (active || m_vdp1CrackFillNotified)) {
        Vdp1WorkEvent event;
        event.kind = Vdp1WorkEvent::Kind::CrackFill;
        event.scale = active ? Vdp1NxScale() : 0;
        m_vdp1WorkObserver(event);
    }
    m_vdp1CrackFillNotified = active;
}

void GpuVdpRendererCore::SyncVdp2NxSprites() {
    if (!Vdp2Attached()) {
        return;
    }
    const uint32_t nx = GpuVdp1() ? Vdp1NxScale() : 0;
    const bool show = m_vdp2NxSprites && nx > 1 && nx == Vdp2Scale();
    bool shown = Vdp2ShowSpriteSurfaceNx(show);
    if (!shown && Vdp1CrackFill()) {
        // The crack fill's maps go before VDP1 upscaling does
        Vdp1SetCrackFill(false);
        SyncVdp1CrackFill(true);
        shown = Vdp2ShowSpriteSurfaceNx(show);
    }
    if (!shown) {
        // Logged by the back half: no N x sprites at this scale, and no surface nobody shows
        Log("VDP1 upscaling off at this internal resolution");
        if (GpuVdp1()) {
            Vdp1SetNxScale(0);
        }
        NotifyVdp1Rescale(0);
        SyncVdp1CrackFill();
    }
}

bool GpuVdpRendererCore::Vdp2NxSprites() const {
    return Vdp2Attached() && Vdp2ShowsNxSprites();
}

void GpuVdpRendererCore::SetVdp2NxSpritesForTest(bool enabled) {
    m_vdp2NxSprites = enabled;
    SyncVdp2NxSprites();
}

void GpuVdpRendererCore::NotifyVdp1Rescale(uint32_t scale) {
    if (m_vdp1WorkObserver && (scale != 0 || m_vdp1NxNotified != 0)) {
        Vdp1WorkEvent event;
        event.kind = Vdp1WorkEvent::Kind::Rescale;
        event.scale = scale;
        m_vdp1WorkObserver(event);
    }
    m_vdp1NxNotified = scale;
}

void GpuVdpRendererCore::SetVdp1Upscaling(bool enabled) {
    m_vdp1Upscaling = enabled;
    m_vdp1NxSuspendedAt = 0;
    if (Vdp2Attached()) {
        ApplyVdp1NxScale(Vdp1NxTarget(m_internalScale));
    }
}

void GpuVdpRendererCore::SetLog(std::function<void(const std::string &)> log) {
    m_log = std::move(log);
    BackendLogChanged();
}

void GpuVdpRendererCore::Log(const std::string &text) const {
    if (m_log) {
        m_log(text);
    } else {
        // One write per line, through std::cerr (synchronised with stdio's stderr; a test can redirect it)
        std::cerr << (m_logPrefix + text + '\n') << std::flush;
    }
}

// -----------------------------------------------------------------------------
// Gpu VDP1 mode

void GpuVdpRendererCore::BeginGpuVdp1(uint32_t contexts) {
    // The software VDP1 state becomes the GPU's: FBRAM (VDPState main, the inner renderer's alt and mesh), doubleV,
    // and the front half's VRAM copy (uploaded whole with the first batch).
    m_vdp1->PreSaveStateSync();
    auto saved = std::make_unique<savestate::VDPSaveState::VDPRendererSaveState>();
    m_vdp1->SaveState(*saved);
    m_shadow.Mesh() = saved->vdp1State.meshFBRAM;
    m_vdp1Front.SetEnhancements(m_enhancements);
    m_vdp1Front.SetDoubleV(saved->vdp1State.doubleV != 0);
    (void)m_vdp1Front.TakeOps(); // the front half was not fed in Software mode
    m_vdp1Front.PostLoadStateSync();
    m_vdp1Queue.clear();
    m_vdp1Recorded.clear();
    m_vdp1BeforeFrame = 0;
    m_contextFences.assign(contexts, GpuFence::None);
    m_shadow.Reset();
    m_shadow.Alt()[0] = m_vdp1->GetAltFBRAM(0);
    m_shadow.Alt()[1] = m_vdp1->GetAltFBRAM(1);
    QueueFbramUpload(0xFF, &m_shadow.Alt()[0], &m_shadow.Alt()[1]);
    m_gpuVdp1 = true;
    m_frameRecordedBySync = false;
    if (m_vdp1CrackFill) {
        Vdp1SetCrackFill(true); // the N x surface's maps come with it
    }
    // VDP1 upscaling: the N x surface, rebuilt from the uploaded FBRAM
    ApplyVdp1NxScale(Vdp1NxTarget(m_internalScale));
}

void GpuVdpRendererCore::LeaveGpuVdp1(bool sync) {
    if (m_gpuVdp1) {
        // Every context's submitted work completes first. The core holds the fences: each is polled and, for a sync,
        // waited for if it has not signaled (counted as a detach's). A wait that fails ends the waiting: the GPU
        // cannot be relied on to complete work, so that context's readbacks stay unread and no sync submit is made
        // (the shadow stays as of the last merge, as after AbandonGpuState).
        bool completed = true;
        bool wait = sync;
        for (uint32_t context = 0; context < m_contextFences.size(); ++context) {
            if (!ContextCompleted(context) && !(wait && WaitContext(context, Vdp1SyncKind::Detach))) {
                completed = false;
                wait = false;
            }
        }
        // The newest completed readback of each slice (the others are behind it). Then one sync submit for what the
        // GPU holds beyond them (alt included, shadowed or not), so software continues from the GPU's framebuffers.
        m_shadow.MergeCompleted([this](uint32_t context) { return !ContextOutstanding(context); }, m_readbackSource);
        const uint32_t every = Vdp1Shadow::kMainSlices | Vdp1Shadow::kMeshSlices | Vdp1Shadow::kAltSlices;
        if (sync && !(completed && SyncShadow(every, Vdp1SyncKind::Detach, FramePolicy::Ignore))) {
            Log("VDP1: reading the GPU framebuffers back failed; VDP1 continues in software from older ones");
        }
        HandToSoftware();
    }
    DestroyGpuVdp1();
}

void GpuVdpRendererCore::HandToSoftware() {
    // VDPState holds main (the shadow); the inner renderer gets doubleV (its own section loaded back with it), mesh
    // and alt, then copies VDPState into a threaded VDP1's own state (PostLoadStateSync), as after a state load.
    m_vdp1->PreSaveStateSync();
    auto saved = std::make_unique<savestate::VDPSaveState::VDPRendererSaveState>();
    m_vdp1->SaveState(*saved);
    saved->vdp1State.doubleV = m_vdp1Front.DoubleV() ? 1 : 0;
    m_vdp1->LoadState(*saved);
    for (uint8_t fb = 0; fb < 2; ++fb) {
        m_vdp1->SetMeshFBRAM(false, fb, m_shadow.Mesh()[0][fb]);
        m_vdp1->SetMeshFBRAM(true, fb, m_shadow.Mesh()[1][fb]);
        m_vdp1->SetAltFBRAM(fb, m_shadow.Alt()[fb]);
    }
    m_vdp1->PostLoadStateSync();
}

void GpuVdpRendererCore::DestroyGpuVdp1() {
    Vdp1DestroyBackend();
    NotifyVdp1Rescale(0); // the N x surface dies with the back half
    m_gpuVdp1 = false;
    SyncVdp1CrackFill();
    m_vdp1Queue.clear();
    m_vdp1Recorded.clear();
    m_vdp1BeforeFrame = 0;
    m_shadow.DropProposal();
    m_contextFences.clear();
    (void)m_vdp1Front.TakeOps();
}

void GpuVdpRendererCore::QueueVdp1Ops() {
    if (m_vdp1Front.HasPendingOps()) {
        m_vdp1Queue.push_back({m_vdp1Front.TakeOps(), {}, 0, m_shadow.Seq()});
        if (m_opDumpCollecting) {
            m_opDump->lists.push_back(m_vdp1Queue.back().ops);
        }
    } else {
        (void)m_vdp1Front.TakeOps(); // op-less frame boundaries
    }
}

void GpuVdpRendererCore::QueueFbramUpload(uint32_t sliceMask, const SpriteFB *alt0, const SpriteFB *alt1) {
    QueueVdp1Ops(); // the ops so far come first
    if (m_opDumpCollecting) {
        Log("VDP1 op dump: abandoned (an FBRAM upload during the captured frame)");
        m_opDump.reset();
        m_opDumpCollecting = false;
    }
    Vdp1Work work;
    work.sliceMask = sliceMask;
    work.seq = m_shadow.Seq();
    work.fbram.assign(vdp1::kFbramBufferSize, 0);
    const auto put = [&](uint32_t slice, const SpriteFB *fb) {
        if (fb != nullptr && ((sliceMask >> slice) & 1u)) {
            std::memcpy(work.fbram.data() + size_t{slice} * kSliceSize, fb->data(), kSliceSize);
        }
    };
    put(vdp1::Vdp1MainSlice(0), &m_state.mem1.FBRAM[0]);
    put(vdp1::Vdp1MainSlice(1), &m_state.mem1.FBRAM[1]);
    put(vdp1::Vdp1AltSlice(0), alt0);
    put(vdp1::Vdp1AltSlice(1), alt1);
    for (uint32_t alt = 0; alt < 2; ++alt) {
        for (uint32_t fb = 0; fb < 2; ++fb) {
            put(vdp1::Vdp1MeshSlice(alt, fb), &m_shadow.Mesh()[alt][fb]);
            if (((sliceMask >> vdp1::Vdp1MeshSlice(alt, fb)) & 1u) != 0) {
                m_vdp1Front.SetMeshFB(alt, fb, m_shadow.Mesh()[alt][fb]);
            }
        }
    }
    m_vdp1Queue.push_back(std::move(work));
}

bool GpuVdpRendererCore::ReplayVdp1Work(const Vdp1Work &work, uint32_t context) {
    ProbeTimer timer(FrameProbe != nullptr, m_vdp1Times.recordSeconds);
    if (work.sliceMask != 0) {
        return Vdp1RecordFbramUpload(work.fbram, work.sliceMask, context);
    }
    return Vdp1RecordOps(work.ops, context);
}

bool GpuVdpRendererCore::RecordVdp1Work(uint32_t context, FramePolicy policy, bool &frameRecorded, uint32_t extra) {
    frameRecorded = false;
    m_vdp1OneTimeRecorded = false;
    m_vdp1Recorded.clear(); // the previous command buffer was submitted (or reported dropped)
    m_vdp2FrameRecorded = false;
    m_shadow.DropProposal();
    m_lastNxStats = {};
    if (FrameProbe && !Vdp1EnableTimestamps() && !m_timestampsLogged) {
        // Diagnostics: vdp1_gpu_us stays 0
        Log("VDP1 probe: no GPU timestamps on this queue; the VDP1 GPU time is not measured");
        m_timestampsLogged = true;
    }
    // This context's previous command buffer must have completed before its readbacks are merged and their buffer is
    // reused. The core holds its fence: a poll, and a wait only when the owner did not wait for it (no sync's wait: a
    // reuse wait). The fence is forgotten with the merge, so the back half may reset or delete it from here on.
    if (!CompleteContext(context, std::nullopt)) {
        return false; // logged (once); nothing is recorded and the pending work stays pending
    }
    if (!Vdp1BeginContext(context)) {
        return false;
    }
    // A new N x surface's rebuild, even without ops (the surface is current at the end of every command buffer)
    m_vdp1OneTimeRecorded = Vdp1NxScale() != 0 && Vdp1RecordNxWork(context);
    const bool framePending = m_front.HasFrame();
    const size_t before = framePending && policy != FramePolicy::Ignore
                              ? std::min(m_vdp1BeforeFrame, m_vdp1Queue.size())
                              : m_vdp1Queue.size();
    const bool after = m_vdp1Queue.size() > before || m_vdp1Front.HasPendingOps();
    const bool recordFrame =
        framePending && (policy == FramePolicy::Record || (policy == FramePolicy::Sync && after));
    // The ops after the frame's end (all of them without a frame) go in this command buffer too.
    const bool replayAfter = recordFrame || !framePending || policy == FramePolicy::Ignore;

    size_t done = 0;
    bool ok = true;
    const auto replay = [&](size_t end) {
        for (; ok && done < end; ++done) {
            ok = ReplayVdp1Work(m_vdp1Queue[done], context);
            if (!ok) {
                break;
            }
        }
    };
    replay(before);
    if (ok && recordFrame) {
        frameRecorded = Vdp2Record(m_front.Frame(), context);
        m_vdp2FrameRecorded = frameRecorded;
        m_front.ConsumeFrame();
        if (!frameRecorded) {
            m_front.MarkAllDirty(); // the frame's snapshots never reached the GPU
        }
    }
    if (ok && replayAfter) {
        QueueVdp1Ops();
        replay(m_vdp1Queue.size());
    }
    // The emissions this command buffer covers, with the earlier committed ones (one queue: they run first).
    uint64_t covered = m_shadow.SubmittedSeq();
    if (done > 0) {
        covered = std::max(covered, m_vdp1Queue[done - 1].seq);
    }
    if (done == m_vdp1Queue.size() && !m_vdp1Front.HasPendingOps()) {
        covered = m_shadow.Seq();
    }
    // What was recorded leaves the queue (RecordedFrameDropped puts it back); what failed stays, in order.
    m_vdp1Recorded.assign(std::make_move_iterator(m_vdp1Queue.begin()),
                          std::make_move_iterator(m_vdp1Queue.begin() + static_cast<std::ptrdiff_t>(done)));
    m_vdp1Queue.erase(m_vdp1Queue.begin(), m_vdp1Queue.begin() + static_cast<std::ptrdiff_t>(done));
    m_vdp1BeforeFrame = m_vdp1BeforeFrame > done ? m_vdp1BeforeFrame - done : 0;
    if (!ok) {
        Log("VDP1: recording the VDP1 ops failed (upload space); they stay pending");
        m_vdp1RecordFailed = true;
    }

    // Rule 2: the readbacks of the GpuNewer shadowed slices this command buffer covers, plus `extra` (whatever they
    // hold, when covered).
    const uint32_t mask =
        m_shadow.ReadbackMask(Vdp1Shadow::ShadowedSlices(m_enhancements.deinterlace), extra, covered);
    m_shadow.BeginProposal(context, covered);
    if (mask != 0) {
        ProbeTimer timer(FrameProbe != nullptr, m_vdp1Times.recordSeconds);
        if (Vdp1RecordReadback(context, mask)) {
            m_shadow.ProposeReadback(mask);
        } else {
            Log("VDP1: the framebuffer readback buffer cannot be allocated; the CPU copy falls behind");
        }
    }
    m_lastNxStats = CollectNxRecordStats(frameRecorded);
    return ok;
}

// -----------------------------------------------------------------------------
// CPU shadow

void GpuVdpRendererCore::MergeContext(uint32_t context) {
    if (!GpuVdp1()) {
        return;
    }
    m_shadow.MergeContext(context, m_readbackSource);
}

bool GpuVdpRendererCore::WaitContext(uint32_t context, std::optional<Vdp1SyncKind> kind) {
    const auto start = std::chrono::steady_clock::now();
    const GpuFence fence = context < m_contextFences.size() ? m_contextFences[context] : GpuFence::None;
    if (fence != GpuFence::None && GpuVdp1()) {
        const bool waited = WaitFence(fence); // polled, then blocking
        if (kind) {
            ++m_shadow.Stats().fenceWaits[static_cast<uint32_t>(*kind)];
        } else {
            ++m_shadow.Stats().reuseWaits;
        }
        if (!waited) {
            // A record call retries the reuse wait every run: its failure is logged once per renderer
            if (kind || !m_reuseWaitFailLogged) {
                m_reuseWaitFailLogged = m_reuseWaitFailLogged || !kind;
                Log("VDP1: waiting for a framebuffer readback failed; the CPU copy stays behind");
            }
            return false;
        }
        m_contextFences[context] = GpuFence::None;
    }
    MergeContext(context);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (kind) {
        m_shadow.Stats().waitSeconds += seconds;
        m_shadow.Stats().maxWaitSeconds = std::max(m_shadow.Stats().maxWaitSeconds, seconds);
    } else {
        m_shadow.Stats().reuseWaitSeconds += seconds;
    }
    return true;
}

void GpuVdpRendererCore::Submitted(uint32_t context, GpuFence fence) {
    m_vdp2FrameRecorded = false;
    if (!m_gpuVdp1) {
        return;
    }
    if (ContextOutstanding(context)) {
        // No record call has begun `context` since its last command buffer was submitted (a record call forgets the
        // fence before it begins the context): the last one had nothing pending (RecordPendingVdp1 returns before it
        // looks at the fence) or failed at the wait for that command buffer, and recorded nothing. That command
        // buffer's fence stays the context's: `fence`, or None, would have its readbacks merged unwaited.
        return;
    }
    if (context >= m_contextFences.size()) {
        m_contextFences.resize(context + 1, GpuFence::None);
    }
    m_contextFences[context] = fence;
    if (m_vdp1WorkObserver) {
        for (const Vdp1Work &work : m_vdp1Recorded) {
            Vdp1WorkEvent event;
            event.kind = work.sliceMask != 0 ? Vdp1WorkEvent::Kind::Upload : Vdp1WorkEvent::Kind::Ops;
            event.ops = &work.ops;
            event.fbram = work.fbram;
            event.sliceMask = work.sliceMask;
            m_vdp1WorkObserver(event);
        }
    }
    m_vdp1Recorded.clear(); // submitted: nothing to put back
    m_vdp1OneTimeRecorded = false;
    m_shadow.Commit(context);
    if (fence == GpuFence::None) {
        MergeContext(context);
    }
}

void GpuVdpRendererCore::OwnWorkCompleted() {
    if (!m_gpuVdp1) {
        return;
    }
    for (uint32_t context = 0; context < m_contextFences.size(); ++context) {
        m_contextFences[context] = GpuFence::None;
    }
    // Every readback is complete: the newest of each slice is merged (the others are behind it).
    m_shadow.MergeNewest(m_readbackSource);
}

void GpuVdpRendererCore::PollVdp1Readbacks() {
    if (!GpuVdp1()) {
        return;
    }
    // Each outstanding context is polled once (ContextCompleted): a fence seen signaled is forgotten, so the record
    // call that reuses the context does not poll it again.
    for (uint32_t context = 0; context < m_contextFences.size(); ++context) {
        (void)ContextCompleted(context);
    }
    // The newest completed readback of each slice
    m_shadow.MergeCompleted([this](uint32_t context) { return !ContextOutstanding(context); }, m_readbackSource);
}

bool GpuVdpRendererCore::ContextOutstanding(uint32_t context) const {
    return context < m_contextFences.size() && m_contextFences[context] != GpuFence::None;
}

bool GpuVdpRendererCore::ContextCompleted(uint32_t context) {
    if (ContextOutstanding(context) && FenceSignaled(m_contextFences[context])) {
        m_contextFences[context] = GpuFence::None;
    }
    return !ContextOutstanding(context);
}

bool GpuVdpRendererCore::CompleteContext(uint32_t context, std::optional<Vdp1SyncKind> kind) {
    if (ContextCompleted(context)) {
        // Nothing outstanding, or completed since (PollVdp1Readbacks may have merged it already): no wait to count
        MergeContext(context);
        return true;
    }
    return WaitContext(context, kind); // forgets the fence and merges, unless the wait fails (logged)
}

bool GpuVdpRendererCore::SyncSubmit(Vdp1SyncKind kind, FramePolicy policy, uint32_t extra) {
    if (!GpuVdp1()) {
        ++m_shadow.Stats().refusedSyncs;
        return false;
    }
    const uint32_t context = m_frameContexts; // the sync context
    // An earlier sync submit was issued but is not known to have completed (IssuedIncomplete): the record below reuses
    // its readback buffer, so it completes first (a wait counted as this sync's), or this sync is refused without
    // calling the hook.
    if (!CompleteContext(context, kind)) {
        ++m_shadow.Stats().refusedSyncs; // the wait failed (logged)
        return false;
    }
    const auto start = std::chrono::steady_clock::now();
    bool frameRecorded = false;
    bool called = false;
    bool recorded = false;
    const SyncSubmitOutcome outcome = SubmitSync([&]() {
        called = true;
        (void)RecordVdp1Work(context, policy, frameRecorded, extra);
        // A partial failure still submits what was recorded (in order; the rest stays queued).
        recorded = frameRecorded || RecordedVdp1Work();
        return recorded;
    });
    if (outcome.result == SyncSubmitResult::NotIssued) {
        if (recorded) {
            // Not submitted (refused, or a failed submit): the ops are queued again. Vulkan answers this for a submit
            // whose wait then failed too, which replays its ops twice; that only happens with a lost device, whose
            // work is gone anyway.
            RecordedFrameDropped();
        }
        if (!called || recorded) {
            ++m_shadow.Stats().refusedSyncs; // nothing recorded (a recording failure, logged) is not a refusal
        }
        return false;
    }
    m_frameRecordedBySync |= frameRecorded;
    if (outcome.result == SyncSubmitResult::IssuedIncomplete) {
        // Issued, and the wait for it failed: submitted with its fence. Nothing is replayed; its readbacks are Pending
        // and merged once the fence has signaled (PollVdp1Readbacks, a fence wait, CompleteContext).
        assert(outcome.fence != GpuFence::None); // None would merge them at once, complete or not
        Submitted(context, outcome.fence);
        ++m_shadow.Stats().incompleteSyncs;
        return false;
    }
    Submitted(context, GpuFence::None); // complete: commits and merges its readbacks
    ++m_shadow.Stats().syncSubmits[static_cast<uint32_t>(kind)];
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    m_shadow.Stats().syncSeconds += seconds;
    m_shadow.Stats().maxSyncSeconds = std::max(m_shadow.Stats().maxSyncSeconds, seconds);
    return true;
}

bool GpuVdpRendererCore::SyncShadow(uint32_t mask, Vdp1SyncKind kind, FramePolicy policy) {
    // GpuNewer slices need the sync submit (it also reads back every other covered GpuNewer slice); Pending ones a
    // wait for their fence.
    bool needSubmit = false;
    const uint32_t behind = m_shadow.Behind(mask, needSubmit);
    if (behind == 0) {
        return true;
    }
    bool submitted = true;
    if (needSubmit) {
        submitted = SyncSubmit(kind, policy, behind);
    }
    // A sync submit that left the sync context's fence outstanding waited for it in vain (issued but not complete, or
    // refused behind an earlier one): that fence is not waited for a second time in this call.
    const bool syncWaitFailed = !submitted && ContextOutstanding(m_frameContexts);
    bool current = true;
    for (uint32_t slice = 0; slice < 8; ++slice) {
        if (((behind >> slice) & 1u) == 0 || m_shadow.Valid(slice)) {
            continue;
        }
        const int32_t covering = m_shadow.CoveringContext(slice);
        if (covering >= 0 && !(syncWaitFailed && static_cast<uint32_t>(covering) == m_frameContexts)) {
            (void)WaitContext(static_cast<uint32_t>(covering), kind); // the slice's state says whether it merged
        }
        current = current && m_shadow.Valid(slice);
    }
    if (!current && kind != Vdp1SyncKind::Save) { // PreSaveStateSync logs its own (once)
        Log("VDP1: the GPU framebuffers could not be read back here; the CPU copy is older");
    }
    return current;
}

uint64_t GpuVdpRendererCore::Vdp1SyncSubmits() const {
    uint64_t total = 0;
    for (const uint64_t n : m_shadow.Stats().syncSubmits) {
        total += n;
    }
    return total;
}

// -----------------------------------------------------------------------------
// Basics and configuration

void GpuVdpRendererCore::Reset(bool hard) {
    m_vdp1->Reset(hard);
    m_front.Reset(hard);
    m_HRes = kDefaultResH;
    m_VRes = kDefaultResV;
    m_exclusiveMonitor = false;
    m_displayEraseSinceCapture = false;
    if (m_gpuVdp1) {
        // VDPState was reset first (VDP::Reset): a hard reset cleared main FBRAM (a soft one keeps it: the GPU's stays
        // authoritative). Software clears the alt and mesh framebuffers at every reset (sw:94-136). Rule 7: the ops so
        // far are replayed first, then the uploads of zeros (and main from VDPState); the erases after this use the
        // reset m_VRes above, as software's.
        m_vdp1Front.Reset(hard);
        for (auto &alt : m_shadow.Mesh()) {
            for (auto &fb : alt) {
                fb.fill(0);
            }
        }
        for (auto &fb : m_shadow.Alt()) {
            fb.fill(0);
        }
        const uint32_t slices =
            Vdp1Shadow::kAltSlices | Vdp1Shadow::kMeshSlices | (hard ? Vdp1Shadow::kMainSlices : 0u);
        QueueFbramUpload(slices, nullptr, nullptr);
        m_shadow.MarkValid(slices);
    }
}

void GpuVdpRendererCore::UpdateEnhancements() {
    m_vdp1->ConfigureEnhancements(m_enhancements);
    m_front.SetEnhancements(m_enhancements);
    m_vdp1Front.SetEnhancements(m_enhancements);
}

// -----------------------------------------------------------------------------
// Save states (the renderer section is the software renderer's, hybrid section 4; in Gpu VDP1 mode doubleV and the
// mesh framebuffers are the front half's and the shadow's)

void GpuVdpRendererCore::PreSaveStateSync() {
    m_vdp1->PreSaveStateSync();
    // Rule 5: fence waits in retro_serialize; a sync submit only for a save inside retro_run with newer GPU data.
    // The alt slices too while they are shadowed: the save state extension holds them (SaveBrimirState).
    const bool current =
        !m_gpuVdp1 || SyncShadow(Vdp1Shadow::kMainSlices | Vdp1Shadow::kMeshSlices |
                                     (Vdp1Shadow::ShadowedSlices(m_enhancements.deinterlace) & Vdp1Shadow::kAltSlices),
                                 Vdp1SyncKind::Save, FramePolicy::Sync);
    m_saveSyncFailed = !current || m_failSaveSync;
    if (m_saveSyncFailed && !m_saveSyncFailLogged) {
        Log("VDP1: the GPU framebuffers could not be read back before a save; a save state fails rather than hold "
            "older framebuffers");
        m_saveSyncFailLogged = true;
    }
}

void GpuVdpRendererCore::PostLoadStateSync() {
    m_vdp1->PostLoadStateSync();
    m_front.PostLoadStateSync();
    if (m_gpuVdp1) {
        // Rule 6: the ops before the load happened (their alt writes stay, as software's), then the loaded
        // framebuffers.
        QueueVdp1Ops();
        m_vdp1Front.PostLoadStateSync();
        if (m_stateLoaded) {
            // Rule 6: a slice whose loaded bytes equal what the GPU holds keeps its N x detail (no upload, no rebuild)
            uint32_t keep = m_preLoadValid;
            for (uint32_t fb = 0; fb < 2; ++fb) {
                const uint32_t slice = vdp1::Vdp1MainSlice(fb);
                if (((keep >> slice) & 1u) && m_state.mem1.FBRAM[fb] != (*m_preLoadMain)[fb]) {
                    keep &= ~(1u << slice);
                }
            }
            const uint32_t upload = (Vdp1Shadow::kMainSlices | Vdp1Shadow::kMeshSlices) & ~keep;
            // The state's alt framebuffers (LoadBrimirState), unless the GPU holds the same bytes
            const uint32_t altUpload = m_altLoaded ? Vdp1Shadow::kAltSlices & ~keep : 0u;
            if ((upload | altUpload) != 0) {
                QueueFbramUpload(upload | altUpload, &m_shadow.Alt()[0], &m_shadow.Alt()[1]);
            }
            m_shadow.MarkValid(
                Vdp1Shadow::kMainSlices | Vdp1Shadow::kMeshSlices |
                (m_altLoaded ? Vdp1Shadow::ShadowedSlices(m_enhancements.deinterlace) & Vdp1Shadow::kAltSlices : 0u));
            ++m_shadow.Stats().stateLoads;
            m_shadow.Stats().loadUploadedSlices += static_cast<uint32_t>(std::popcount(upload));
            m_shadow.Stats().loadKeptSlices +=
                static_cast<uint32_t>(std::popcount((Vdp1Shadow::kMainSlices | Vdp1Shadow::kMeshSlices) & keep));
        }
    }
    m_stateLoaded = false;
    m_altLoaded = false;
    m_preLoadValid = 0;
}

void GpuVdpRendererCore::PreLoadState() {
    // The inner software renderer's render threads first (VDP1 in software: they may still be drawing the frame just
    // run), as saves forward PreSaveStateSync.
    m_vdp1->PreLoadState();
    m_preLoadValid = 0;
    if (!m_gpuVdp1 || m_stateLoaded) {
        return; // (a LoadState without its PostLoadStateSync changed the mesh shadow)
    }
    // Valid: the shadow holds every op emitted so far and every CPU write, which is what the GPU holds once the
    // queued and submitted work has run (no wait here: GpuNewer and Pending slices are uploaded as before).
    const uint32_t candidates = Vdp1Shadow::kMainSlices | Vdp1Shadow::kMeshSlices |
                                (Vdp1Shadow::ShadowedSlices(m_enhancements.deinterlace) & Vdp1Shadow::kAltSlices);
    for (uint32_t slice = 0; slice < 8; ++slice) {
        if (((candidates >> slice) & 1u) && m_shadow.Valid(slice)) {
            m_preLoadValid |= 1u << slice;
        }
    }
    for (uint32_t fb = 0; fb < 2; ++fb) {
        if ((m_preLoadValid >> vdp1::Vdp1MainSlice(fb)) & 1u) {
            if (!m_preLoadMain) {
                m_preLoadMain = std::make_unique<std::array<SpriteFB, 2>>();
            }
            (*m_preLoadMain)[fb] = m_state.mem1.FBRAM[fb];
        }
    }
}

void GpuVdpRendererCore::SaveState(savestate::VDPSaveState::VDPRendererSaveState &state) {
    m_vdp1->SaveState(state);
    if (m_gpuVdp1) {
        state.vdp1State.doubleV = m_vdp1Front.DoubleV() ? 1 : 0;
        state.vdp1State.meshFBRAM = m_shadow.Mesh();
    }
    // The NBG fetchers are the front half's (the inner renderer draws no VDP2 lines).
    m_front.SaveFetchers(state);
}

bool GpuVdpRendererCore::ValidateState(const savestate::VDPSaveState::VDPRendererSaveState &state) const {
    return m_vdp1->ValidateState(state);
}

void GpuVdpRendererCore::LoadState(const savestate::VDPSaveState::VDPRendererSaveState &state) {
    m_vdp1->LoadState(state);
    m_front.LoadFetchers(state);
    if (m_gpuVdp1) {
        m_vdp1Front.SetDoubleV(state.vdp1State.doubleV != 0);
        if (m_stateLoaded) {
            m_preLoadValid = 0; // a second LoadState: the mesh shadow is the first one's
        }
        for (uint32_t alt = 0; alt < 2; ++alt) {
            for (uint32_t fb = 0; fb < 2; ++fb) {
                const uint32_t bit = 1u << vdp1::Vdp1MeshSlice(alt, fb);
                if ((m_preLoadValid & bit) && m_shadow.Mesh()[alt][fb] != state.vdp1State.meshFBRAM[alt][fb]) {
                    m_preLoadValid &= ~bit;
                }
            }
        }
        m_shadow.Mesh() = state.vdp1State.meshFBRAM;
        m_stateLoaded = true;
    }
}

void GpuVdpRendererCore::SaveBrimirState(savestate::BrimirSaveState::VDPRenderer &state) {
    if (m_gpuVdp1) {
        // PreSaveStateSync read the shadowed alt slices back; unshadowed (deinterlacing off) they are not drawn.
        for (size_t fb = 0; fb < 2; ++fb) {
            std::memcpy(state.altFBRAM[fb].data(), m_shadow.Alt()[fb].data(), kSliceSize);
        }
        // The main shadow holds every op so far (PreSaveStateSync): the draw framebuffer as drawn so far.
        std::memcpy(state.vdp1DrawFB.data(), m_state.mem1.FBRAM[m_state.fbIndex.draw].data(), kSliceSize);
    } else {
        m_vdp1->SaveBrimirState(state);
    }
}

void GpuVdpRendererCore::LoadBrimirState(const savestate::BrimirSaveState::VDPRenderer &state) {
    m_vdp1->LoadBrimirState(state);
    if (m_gpuVdp1) {
        // Rule 6, as for main and mesh: an alt slice whose loaded bytes equal what the GPU holds keeps its N x detail.
        for (size_t fb = 0; fb < 2; ++fb) {
            const uint32_t bit = 1u << vdp1::Vdp1AltSlice(static_cast<uint32_t>(fb));
            if (std::memcmp(m_shadow.Alt()[fb].data(), state.altFBRAM[fb].data(), kSliceSize) != 0) {
                m_preLoadValid &= ~bit;
                std::memcpy(m_shadow.Alt()[fb].data(), state.altFBRAM[fb].data(), kSliceSize);
            }
        }
        m_altLoaded = true; // uploaded by PostLoadStateSync unless kept
        // The GPU continues from the draw framebuffer as drawn so far (a state saved by a threaded software VDP1 in the
        // middle of a draw holds an older one in FBRAM); PostLoadStateSync uploads it with the main slices.
        std::memcpy(m_state.mem1.FBRAM[m_state.fbIndex.draw].data(), state.vdp1DrawFB.data(), kSliceSize);
    }
}

// -----------------------------------------------------------------------------
// VDP1 (software, or the front half in Gpu mode)

void GpuVdpRendererCore::VDP1WriteVRAM(uint32_t address, uint8_t value) {
    if (m_gpuVdp1) {
        m_vdp1Front.WriteVRAM(address);
        return;
    }
    m_vdp1->VDP1WriteVRAM(address, value);
}

void GpuVdpRendererCore::VDP1WriteVRAM(uint32_t address, uint16_t value) {
    if (m_gpuVdp1) {
        m_vdp1Front.WriteVRAM(address);
        return;
    }
    m_vdp1->VDP1WriteVRAM(address, value);
}

void GpuVdpRendererCore::VDP1SyncFB() {
    if (m_gpuVdp1) {
        // Rule 4: the CPU reads the draw framebuffer's main slice.
        (void)SyncShadow(1u << vdp1::Vdp1MainSlice(m_state.fbIndex.draw & 1u), Vdp1SyncKind::Read, FramePolicy::Sync);
        return;
    }
    m_vdp1->VDP1SyncFB();
}

void GpuVdpRendererCore::VDP1DebugSyncFB() {
    if (m_gpuVdp1) {
        return; // a no-op, as software's
    }
    m_vdp1->VDP1DebugSyncFB();
}

void GpuVdpRendererCore::VDP1WriteFB(uint32_t address, uint8_t value) {
    if (m_gpuVdp1) {
        ProbeTimer timer(FrameProbe != nullptr, m_vdp1Times.frontSeconds);
        m_vdp1Front.WriteFB8(address, value);
        // Rule 3 (VDPState wrote it already), mirrored to alt as software's VDP1WriteFB
        m_shadow.CpuWrite(m_state.fbIndex.draw & 1u, address, 1,
                          m_enhancements.deinterlace && m_state.regs2.TVMD.IsInterlaced());
        return;
    }
    m_vdp1->VDP1WriteFB(address, value);
}

void GpuVdpRendererCore::VDP1WriteFB(uint32_t address, uint16_t value) {
    if (m_gpuVdp1) {
        ProbeTimer timer(FrameProbe != nullptr, m_vdp1Times.frontSeconds);
        m_vdp1Front.WriteFB16(address, value);
        m_shadow.CpuWrite(m_state.fbIndex.draw & 1u, address & ~1u, 2,
                          m_enhancements.deinterlace && m_state.regs2.TVMD.IsInterlaced());
        return;
    }
    m_vdp1->VDP1WriteFB(address, value);
}

void GpuVdpRendererCore::VDP1WriteReg(uint32_t address, uint16_t value) {
    if (m_gpuVdp1) {
        return; // the front half reads the registers live at command time
    }
    m_vdp1->VDP1WriteReg(address, value);
}

void GpuVdpRendererCore::VDP1EraseFramebuffer(uint64_t cycles) {
    if (m_gpuVdp1) {
        ProbeTimer timer(FrameProbe != nullptr, m_vdp1Times.frontSeconds);
        // Rule 1: the display framebuffer's main, its alt mirror and its meshes, as VDP1DoEraseFramebuffer writes them
        m_shadow.Emit();
        const uint32_t fb = m_state.fbIndex.display & 1u;
        const bool mirror = m_enhancements.deinterlace && m_state.regs2.TVMD.LSMDn == InterlaceMode::DoubleDensity;
        m_shadow.Touch(vdp1::Vdp1MainSlice(fb));
        if (mirror) {
            m_shadow.Touch(vdp1::Vdp1AltSlice(fb));
        }
        if (m_enhancements.transparentMeshes) {
            m_shadow.Touch(vdp1::Vdp1MeshSlice(0, fb));
            if (mirror) {
                m_shadow.Touch(vdp1::Vdp1MeshSlice(1, fb));
            }
        }
        m_vdp1Front.Erase(cycles, m_VRes);
        return;
    }
    m_vdp1->VDP1EraseFramebuffer(cycles);
    // A threaded erase is queued, not waited for; the capture syncs unless a swap (which waits) comes first.
    m_displayEraseSinceCapture = true;
}

void GpuVdpRendererCore::VDP1SwapFramebuffer() {
    if (!m_gpuVdp1) {
        m_vdp1->VDP1SwapFramebuffer();
        m_displayEraseSinceCapture = false;
    } else {
        // Gpu mode: a swap is only fbIndex, which flips after this (the front half reads it live; batches close at a
        // draw framebuffer change). With the crack fill the framebuffer about to be shown is filled first.
        m_vdp1Front.SwapFramebuffer();
    }
    Callbacks.VDP1FramebufferSwap();
}

void GpuVdpRendererCore::VDP1BeginFrame() {
    if (m_gpuVdp1) {
        ProbeTimer timer(FrameProbe != nullptr, m_vdp1Times.frontSeconds);
        m_vdp1Front.BeginFrame();
        return;
    }
    m_vdp1->VDP1BeginFrame();
}

void GpuVdpRendererCore::VDP1ExecuteCommand(uint32_t cmdAddress, VDP1Command::Control control) {
    if (m_gpuVdp1) {
        ProbeTimer timer(FrameProbe != nullptr, m_vdp1Times.frontSeconds);
        if (static_cast<uint16_t>(control.command) <= 0x7) {
            // Rule 1: a draw command plots into the draw framebuffer's main (alt with deinterlacing, VDP1PlotPixel's
            // altFB) and, with transparent meshes, its meshes
            m_shadow.Emit();
            const uint32_t fb = m_state.fbIndex.draw & 1u;
            m_shadow.Touch(vdp1::Vdp1MainSlice(fb));
            if (m_enhancements.deinterlace) {
                m_shadow.Touch(vdp1::Vdp1AltSlice(fb));
            }
            if (m_enhancements.transparentMeshes) {
                m_shadow.Touch(vdp1::Vdp1MeshSlice(0, fb));
                if (m_enhancements.deinterlace) {
                    m_shadow.Touch(vdp1::Vdp1MeshSlice(1, fb));
                }
            }
        }
        m_vdp1Front.ExecuteCommand(cmdAddress, control);
        return;
    }
    m_vdp1->VDP1ExecuteCommand(cmdAddress, control);
}

void GpuVdpRendererCore::VDP1EndFrame() {
    if (!m_gpuVdp1) {
        m_vdp1->VDP1EndFrame();
    }
    Callbacks.VDP1DrawFinished();
}

void GpuVdpRendererCore::DumpExtraVDP1Framebuffers(std::ostream &out) const {
    if (!m_gpuVdp1) {
        m_vdp1->DumpExtraVDP1Framebuffers(out);
        return;
    }
    // Gpu mode (debug only): one sync of main, mesh and alt (as a CPU read; alt into its shadow), then software's
    // layout (sw:610-623)
    auto &self = const_cast<GpuVdpRendererCore &>(*this);
    (void)self.SyncShadow(Vdp1Shadow::kMainSlices | Vdp1Shadow::kMeshSlices | Vdp1Shadow::kAltSlices,
                          Vdp1SyncKind::Dump, FramePolicy::Sync);
    const uint8_t drawFB = m_state.fbIndex.draw & 1u;
    const uint8_t dispFB = m_state.fbIndex.display & 1u;
    if (m_enhancements.deinterlace) {
        out.write(reinterpret_cast<const char *>(m_shadow.Alt()[drawFB].data()), kSliceSize);
        out.write(reinterpret_cast<const char *>(m_shadow.Alt()[dispFB].data()), kSliceSize);
    }
    if (m_enhancements.transparentMeshes) {
        for (const uint32_t alt : {0u, 1u}) {
            out.write(reinterpret_cast<const char *>(m_shadow.Mesh()[alt][drawFB].data()), kSliceSize);
            out.write(reinterpret_cast<const char *>(m_shadow.Mesh()[alt][dispFB].data()), kSliceSize);
        }
    }
}

void GpuVdpRendererCore::SetVdp1OpDump(uint32_t frame, std::string path) {
    m_opDump = std::make_unique<vdp1::Vdp1OpDump>();
    m_opDump->frame = frame;
    m_opDumpPath = std::move(path);
    m_opDumpFrames = 0;
    m_opDumpCollecting = false;
}

std::vector<uint8_t> GpuVdpRendererCore::OpDumpSlices() {
    if (!SyncShadow(0xFF, Vdp1SyncKind::Dump, FramePolicy::Sync)) {
        return {};
    }
    std::vector<uint8_t> out(vdp1::kFbramBufferSize);
    const auto put = [&](uint32_t slice, const SpriteFB &fb) {
        std::memcpy(out.data() + size_t{slice} * kSliceSize, fb.data(), kSliceSize);
    };
    for (uint32_t fb = 0; fb < 2; ++fb) {
        put(vdp1::Vdp1MainSlice(fb), m_state.mem1.FBRAM[fb]);
        put(vdp1::Vdp1AltSlice(fb), m_shadow.Alt()[fb]);
        for (uint32_t alt = 0; alt < 2; ++alt) {
            put(vdp1::Vdp1MeshSlice(alt, fb), m_shadow.Mesh()[alt][fb]);
        }
    }
    return out;
}

void GpuVdpRendererCore::OpDumpFrameEnd() {
    const uint32_t frame = m_opDumpFrames++;
    vdp1::Vdp1OpDump &d = *m_opDump;
    if (!m_gpuVdp1) {
        if (m_opDumpCollecting || frame + 1 == d.frame) {
            Log("VDP1 op dump: abandoned (VDP1 is not on the GPU)");
            m_opDump.reset();
            m_opDumpCollecting = false;
        }
        return;
    }
    if (frame + 1 == d.frame) {
        d.fbramStart = OpDumpSlices();
        if (d.fbramStart.empty()) {
            Log("VDP1 op dump: abandoned (the start framebuffers could not be read back)");
            m_opDump.reset();
            return;
        }
        d.vramStart.assign(m_state.mem1.VRAM.begin(), m_state.mem1.VRAM.end());
        m_opDumpCollecting = true;
        return;
    }
    if (frame != d.frame || !m_opDumpCollecting) {
        return;
    }
    m_opDumpCollecting = false;
    d.fbramEnd = OpDumpSlices();
    if (d.fbramEnd.empty()) {
        Log("VDP1 op dump: abandoned (the end framebuffers could not be read back)");
        m_opDump.reset();
        return;
    }
    d.drawFB = m_state.fbIndex.draw & 1u;
    d.displayFB = m_state.fbIndex.display & 1u;
    d.hres = m_HRes;
    d.vres = m_VRes;
    d.exclusiveMonitor = m_exclusiveMonitor ? 1u : 0u;
    d.deinterlace = m_enhancements.deinterlace ? 1u : 0u;
    d.transparentMeshes = m_enhancements.transparentMeshes ? 1u : 0u;
    d.tvmr = m_state.regs1.ReadTVMR();
    d.fbcr = m_state.regs1.ReadFBCR();
    for (uint32_t i = 0; i < d.vdp2Regs.size(); ++i) {
        d.vdp2Regs[i] = m_state.regs2.Read<true>(i * 2u);
    }
    const uint32_t cramMode = m_state.regs2.vramControl.colorRAMMode;
    for (uint32_t i = 0; i < d.palette.size(); ++i) {
        if (cramMode == 2) {
            d.palette[i] = m_state.mem2.ReadCRAM<uint32>((i * 4u) & 0xFFC) & 0xFFFFFFu; // Color888: R low
        } else {
            const Color555 c{.u16 = m_state.mem2.ReadCRAM<uint16>((i * 2u) & (cramMode == 0 ? 0x7FE : 0xFFE))};
            const auto x8 = [](uint32_t v5) { return (v5 << 3) | (v5 >> 2); };
            d.palette[i] = x8(c.r) | (x8(c.g) << 8) | (x8(c.b) << 16);
        }
    }
    std::string error;
    if (vdp1::WriteVdp1OpDump(m_opDumpPath, d, &error)) {
        Log("VDP1 op dump: frame " + std::to_string(d.frame) + ", " + std::to_string(d.lists.size()) +
            " op lists written to " + m_opDumpPath);
    } else {
        Log("VDP1 op dump: " + error);
    }
    m_opDump.reset();
}

// -----------------------------------------------------------------------------
// VDP2 (front half, then the GPU)

void GpuVdpRendererCore::VDP2WriteVRAM(uint32_t address, uint8_t) {
    m_front.WriteVRAM(address);
}

void GpuVdpRendererCore::VDP2WriteVRAM(uint32_t address, uint16_t) {
    m_front.WriteVRAM(address);
}

void GpuVdpRendererCore::VDP2WriteCRAM(uint32_t address, uint8_t) {
    m_front.WriteCRAM(address);
}

void GpuVdpRendererCore::VDP2WriteCRAM(uint32_t address, uint16_t) {
    m_front.WriteCRAM(address);
}

void GpuVdpRendererCore::VDP2WriteReg(uint32_t address, uint16_t value) {
    m_front.WriteReg(address, value);
}

void GpuVdpRendererCore::VDP2SetResolution(uint32_t h, uint32_t v, bool exclusive) {
    // The software VDP1 erase clamps to the resolution (hybrid section 1.1); the GPU one is given m_VRes.
    m_vdp1->VDP2SetResolution(h, v, exclusive);
    m_front.SetResolution(h, v, exclusive);
    m_HRes = h;
    m_VRes = v;
    m_exclusiveMonitor = exclusive;
    m_resolutionChanged = true;
}

void GpuVdpRendererCore::VDP2SetField(bool) {}

void GpuVdpRendererCore::VDP2LatchTVMD() {}

void GpuVdpRendererCore::VDP2BeginFrame() {
    m_frontSeconds = 0;
    ProbeTimer timer(FrameProbe != nullptr, m_frontSeconds);
    m_front.BeginFrame();
    m_slicesCaptured = false;
    m_altSlicesCaptured = false;
}

void GpuVdpRendererCore::VDP2RenderLine(uint32_t y) {
    ProbeTimer timer(FrameProbe != nullptr, m_frontSeconds);
    m_front.RenderLine(y);
    if (!Vdp2Attached() || m_gpuVdp1) {
        // Without a device the frame is dropped, so nothing is copied; in Gpu VDP1 mode the sprite pass reads the GPU
        // FBRAM.
        return;
    }
    if (!m_slicesCaptured) {
        // The frame's first line (normally y = 0, after the VBlank swap): the display framebuffer is final for the
        // whole frame (VDP1 draws and the CPU writes into the draw framebuffer; erases happen in blanking).
        CaptureSpriteSlices();
        m_slicesCaptured = true;
    }
    // The sprite shader reads the alt slices on the alt field rows of lines rendered in double density with
    // deinterlacing (outside exclusive monitor modes, which never double rows), deciding per batch from the TVMD those
    // lines rendered with. TVMD can change mid-frame, so the decision is per line too: the first line that can read
    // them captures them (the display framebuffer is the same all frame; the slices upload before any batch).
    if (!m_altSlicesCaptured && m_enhancements.deinterlace && !m_exclusiveMonitor &&
        m_state.regs2.TVMD.LSMDn == InterlaceMode::DoubleDensity) {
        CaptureAltSpriteSlices();
        m_altSlicesCaptured = true;
    }
}

void GpuVdpRendererCore::VDP2EndFrame() {
    {
        ProbeTimer timer(FrameProbe != nullptr, m_frontSeconds);
        for (uint32_t slice = 0; m_gpuVdp1 && slice < 4; ++slice) {
            const vdp1::Vdp1MeshArea &area = m_vdp1Front.MeshArea(slice >> 1, slice & 1);
            m_front.SetMeshWords(slice >> 1, slice & 1,
                                 area.Empty() ? vdp2::Vdp2MeshWords{1, 0}
                                              : vdp2::Vdp2MeshWords{area.FirstWord(), area.LastWord()});
        }
        m_front.EndFrame();
    }
    if (m_gpuVdp1) {
        ProbeTimer timer(FrameProbe != nullptr, m_vdp1Times.frontSeconds);
        // Segment boundary: the ops so far are replayed before this frame's VDP2 work, later ones after it.
        m_vdp1Front.MarkFrameBoundary();
        QueueVdp1Ops();
        m_vdp1BeforeFrame = m_vdp1Queue.size();
    }
    if (m_opDump) {
        OpDumpFrameEnd();
    }
    if (FrameProbe) {
        if (GpuVdp1()) {
            m_vdp1Times.gpuSeconds = Vdp1TakeGpuSeconds();
        }
        FrameProbe(m_front.Frame().features, m_frontSeconds, m_vdp1Times);
        m_vdp1Times = {};
    }
    if (PassProfileProbe) {
        ReportPassProfile();
    }
    m_slicesCaptured = false;
    m_altSlicesCaptured = false;
    if (!Vdp2Attached()) {
        // No device: the record is dropped; AttachDevice uploads everything again.
        m_front.ConsumeFrame();
    }
    if (m_resolutionChanged) {
        m_resolutionChanged = false;
        Callbacks.VDP2ResolutionChanged(m_HRes, m_VRes);
    }
    Callbacks.VDP2DrawFinished();
    if (FrameReady) {
        FrameReady(m_HRes, m_VRes);
    }
}

void GpuVdpRendererCore::UpdateEnabledLayers() {
    // Debug layer toggles are not supported by the GPU path: the front half renders every layer.
}

void GpuVdpRendererCore::SyncDisplayErase() {
    if (m_displayEraseSinceCapture) {
        // An erase of the display framebuffer without a swap may still be running on the VDP1 thread.
        m_vdp1->VDP1SyncFB();
        m_displayEraseSinceCapture = false;
    }
}

using Slice = std::span<const uint8_t, vdp2::kSpriteSliceSize>;
static_assert(sizeof(SpriteFB) == vdp2::kSpriteSliceSize);

void GpuVdpRendererCore::CaptureSpriteSlices() {
    SyncDisplayErase();
    const uint8_t display = m_state.fbIndex.display & 1u;
    m_front.AddSpriteSlice(vdp2::kSpriteSliceMain, Slice{m_state.mem1.FBRAM[display]});
    if (m_enhancements.transparentMeshes) {
        m_front.AddSpriteSlice(vdp2::kSpriteSliceMesh0, Slice{m_vdp1->GetMeshFBRAM(false, display)});
    }
}

void GpuVdpRendererCore::CaptureAltSpriteSlices() {
    SyncDisplayErase();
    const uint8_t display = m_state.fbIndex.display & 1u;
    m_front.AddSpriteSlice(vdp2::kSpriteSliceAlt, Slice{m_vdp1->GetAltFBRAM(display)});
    if (m_enhancements.transparentMeshes) {
        m_front.AddSpriteSlice(vdp2::kSpriteSliceMesh1, Slice{m_vdp1->GetMeshFBRAM(true, display)});
    }
}

} // namespace brimir::gpu
