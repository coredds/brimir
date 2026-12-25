#pragma once

// The API-neutral part of a GPU VDP renderer (GpuVdpRendererCore): the VDP2 and VDP1 front halves, the inner software
// VDP1 renderer, the VDP1 work queue, the CPU shadow of a GPU-authoritative FBRAM, save states, internal resolution and
// VDP1 upscaling bookkeeping, and the diagnostics. A graphics API's renderer (the back half; e.g. Vulkan:
// VulkanVDPRenderer) derives from it and implements the back-half hooks (the protected pure virtuals): the core calls
// only those for GPU work. Nothing here includes a graphics API header.
//
// Three words mean the same for every graphics API here. A command buffer is the GPU work one record call issues, in
// order. It is submitted when it is handed to the GPU (on an API that executes work when it is issued, e.g. OpenGL:
// when it is issued). It has completed when its fence has signaled.
//
// GPU-authoritative FBRAM with a lazily synchronised CPU shadow (stage2-vdp1-research.md section 3.5; m_shadow,
// gpu/common/vdp1_shadow.hpp). The shadow is VDPState's main fb0/fb1 (which the CPU reads and the save state stores),
// m_shadow.Mesh() (the save state's meshFBRAM) and, while the deinterlace enhancement is on, m_shadow.Alt() (the save
// state extension's altFBRAM, as software's; it is also kept so a lost device keeps it, rule 8). Each shadowed slice
// is, against the emulated FBRAM:
// - Valid: the CPU copy holds every GPU op emitted so far (and every CPU write);
// - Pending: a readback committed with a submitted command buffer holds every GPU op emitted so far;
// - GpuNewer: a GPU op was emitted after the latest readback.
// Rules:
// 1. Every op that changes FBRAM on the GPU (a draw command: main and, with transparent meshes, mesh of the draw
//    framebuffer, alt too with deinterlacing; an erase: the same of the display framebuffer) makes its slices
//    GpuNewer when it is emitted.
// 2. Every command buffer the renderer records (frame, hidden, ops-only, sync) ends with a copy of each GpuNewer
//    shadowed slice whose ops (and CPU writes) it covers into the context's readback buffer (CPU-readable);
//    Submitted (called by the back half; e.g. Vulkan: VulkanVDPRenderer::FrameSubmitted) commits it (Pending, with
//    the context's fence). A slice keeps every committed readback not merged yet (one per context at most), each with
//    the CPU writes made since its commit (its write mask), so the newest one that has completed can always be merged.
// 3. A CPU framebuffer write (VDPState already holds it) is an op with its value and sets the bit of every committed
//    readback's write mask; it mirrors to alt as software does (an op) and never touches the meshes. No wait: the
//    main slice does not become GpuNewer.
// 4. VDP1SyncFB (a CPU read of the draw framebuffer): Valid returns at once; Pending waits for the newest readback's
//    fence and merges (byte i keeps the CPU's value when the readback's write mask has it, else takes the
//    readback's); GpuNewer makes a sync submit (every pending op, the pending VDP2 frame ordered with them, the
//    readbacks), waits and merges. So a burst of reads costs one sync submit, the first. A sync submit whose work was
//    issued but whose wait failed leaves its readbacks Pending on the sync context (the SubmitSync hook's contract,
//    IssuedIncomplete): the read gets the older copy, and nothing is replayed.
// 5. PreSaveStateSync: rule 4 for main and mesh. Between retro_run calls every slice is Valid or Pending (rule 2 and
//    the ops-only submit), so retro_serialize only waits for fences.
// 6. PostLoadStateSync: main and mesh uploaded from the loaded state, Valid; alt left as it is (as software). A slice
//    that was Valid before the load (PreLoadState) and whose loaded bytes equal its shadow is not uploaded: the GPU
//    already holds those bytes (after the queued ops), and the N x surface keeps its detail instead of being rebuilt
//    from native (run-ahead and netplay load a state every frame).
// 7. Reset: main (hard reset), alt and mesh uploaded as the reset left them, after the ops so far.
// 8. Detaching (LeaveGpuVdp1 with a sync; e.g. Vulkan: VulkanVDPRenderer::DetachDevice) waits for every command buffer
//    that has not completed, syncs (every slice, alt included) and hands the framebuffers to the inner renderer
//    (SetAltFBRAM, SetMeshFBRAM). AbandonGpuState (the device lost) makes no GPU API call (no hook): the inner
//    renderer continues from the shadow (main, mesh, and alt while deinterlacing) as of the last merge. Merges happen
//    at PollVdp1Readbacks (the start of each retro_run: every readback whose command buffer has completed, no wait)
//    and whenever a context is reused (its previous command buffer has completed: the core polls its fence, and waits
//    for it if its owner did not), so what is lost is the VDP1 work of every retro_run the GPU had not completed when
//    last polled: at most as many runs as the caller has frame contexts (e.g. Vulkan: sync slots plus hidden contexts;
//    typically 1-3 frames). Avoiding it would need waits.
// Completion is checked, not assumed: the core keeps the fence of each context's last submitted command buffer and
// reads a readback only once that fence has signaled (a poll, or a wait), the command buffer was submitted as
// completed (GpuFence::None; a sync submit that answered Completed) or the owner said so (OwnWorkCompleted).

#include "gpu/common/vdp1_shadow.hpp"
#include "gpu/vdp1/vdp1_front.hpp"
#include "gpu/vdp1/vdp1_op_dump.hpp"
#include "gpu/vdp2/vdp2_front.hpp"

#include <ymir/hw/vdp/renderer/vdp_renderer_hw_base.hpp>
#include <ymir/hw/vdp/renderer/vdp_renderer_sw.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace brimir::gpu {

enum class Vdp1Mode { Software, Gpu };

// An opaque per-context completion token of the graphics API (e.g. Vulkan: a VkFence). None: completed, or nothing
// outstanding. The core merges the readbacks of a command buffer submitted with None at once, so a back half that
// cannot create a fence waits for the work to complete before it calls Submitted(context, None).
enum class GpuFence : uint64_t { None = 0 };

// What a back half's sync submit did with the work it recorded (the SubmitSync hook, which has the contract).
enum class SyncSubmitResult { NotIssued, Completed, IssuedIncomplete };
struct SyncSubmitOutcome {
    SyncSubmitResult result = SyncSubmitResult::NotIssued;
    GpuFence fence = GpuFence::None; // IssuedIncomplete only: the issued work's fence, never None
};

class GpuVdpRendererCore : public ymir::vdp::HardwareVDPRendererBase {
public:
    // `logPrefix`: what Log writes before each line on stderr when no log sink is set (the back half's; e.g. Vulkan:
    // "[vulkan] ").
    GpuVdpRendererCore(ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &vdp2DebugRenderOptions,
                       const ymir::vdp::config::VDP2AccessPatternsConfig &vdp2AccessPatternsConfig,
                       std::string_view logPrefix);
    ~GpuVdpRendererCore() override;

    // Fired at the end of every VDP2 frame, after Callbacks.VDP2DrawFinished, with the frame's (native) size.
    std::function<void(uint32_t w, uint32_t h)> FrameReady;
    // Diagnostics (brimir_vkhost --probe): when set, fired at the end of every VDP2 frame, before FrameReady, with the
    // front half's feature counters and the CPU time the frame took in the front half (VDP2BeginFrame, the lines with
    // their sprite captures, VDP2EndFrame; register and memory writes, which only mark state dirty, are not timed).
    // In Gpu VDP1 mode also the VDP1 times since the previous call (Vdp1ProbeTimes).
    struct Vdp1ProbeTimes {
        // CPU time in the VDP1 front half: commands, erases, CPU framebuffer writes, frame begin/boundary and taking the
        // ops (VRAM writes, which only mark chunks dirty, are not timed)
        double frontSeconds = 0;
        // CPU time recording the VDP1 work into command buffers (uploads, passes, readbacks; Record* of the back half)
        double recordSeconds = 0;
        // GPU time of the VDP1 work (timestamps; collected when a context's command buffer is reused, so it trails)
        double gpuSeconds = 0;
    };
    std::function<void(const vdp2::Vdp2FeatureCounters &features, double frontSeconds, const Vdp1ProbeTimes &vdp1)>
        FrameProbe;
    // Diagnostics (brimir_vkhost --probe-passes): when set before Gpu VDP1 mode starts, the back halves time every
    // pass (e.g. Vulkan: GpuPassProfile) and this is fired at the end of every VDP2 frame with "GPU passes:" and the
    // microseconds per pass kind collected since the previous call ("name value" pairs, then "overflow" stamps that
    // did not fit).
    std::function<void(const std::string &line)> PassProfileProbe;
    // Diagnostics (brimir_vkhost --dump-vdp1-ops): in Gpu VDP1 mode, captures the VDP1 work of VDP2 frame `frame`
    // (counting VDP2EndFrame calls from this call, from 0) into the file `path` (vdp1_op_dump.hpp): at the end of frame
    // frame - 1 a Dump sync makes every slice current (the start state), the op lists taken until the end of `frame`
    // are kept, and a second Dump sync gives the end state. An FBRAM upload in between (reset, state load, mode change)
    // abandons the capture. Logged either way.
    void SetVdp1OpDump(uint32_t frame, std::string path);

    // A VDP2 back half exists (attached).
    bool Attached() const { return Vdp2Attached(); }
    // Attached, but the VDP2 back half can no longer record (a failed internal resolution change could not allocate
    // the previous scale's resources again): the owner must detach the renderer (e.g. Vulkan: DetachDevice; VDP1 is
    // synced as usual) and attach it again or use the software renderer.
    bool BackHalfLost() const { return Vdp2Attached() && !Vdp2Ok(); }

    // The front half, for tests.
    const vdp2::Vdp2FrontEnd &FrontEnd() const { return m_front; }

    void EnableThreadedVDP1(bool enable);
    // The last EnableThreadedVDP1 value (VDP1 starts unthreaded).
    bool ThreadedVDP1() const { return m_threadedVDP1; }

    // A recorded frame waits for the back half's record call (RecordPending; e.g. Vulkan: RecordPendingFrame), only
    // while attached.
    bool HasPendingFrame() const;
    // The command buffer of the last successful RecordPending (or RecordPendingVdp1) will not be submitted (submission
    // failed, or the frame was abandoned): its uploads and one-time work (composite clear) are redone with the next
    // frame, and the VDP1 ops it carried are pending again (replayed before any later op). The caller must call this
    // whenever a recorded command buffer does not reach the queue. Never on an API that executes work when it is
    // issued (the back half's duties, below): the ops have run, and the replay would run them a second time.
    void RecordedFrameDropped();
    // Every command buffer whose fence the core holds has completed: those the caller submitted, and a sync submit
    // the back half answered IssuedIncomplete (the SubmitSync hook). So the caller has waited for that sync's fence
    // too, not only for its own (e.g. Vulkan never answers IssuedIncomplete: its owner waits for its frame fences).
    // It may destroy or reset the fences now. The core takes the caller's word: it forgets every fence and merges
    // every readback without a poll.
    void OwnWorkCompleted();
    // Gpu VDP1 mode: polls each context's fence once (FenceSignaled, no wait; a fence seen signaled is forgotten, so
    // the record call that reuses the context does not poll it again) and merges the readbacks whose command buffers
    // have completed into the CPU shadow. The owner's duties in each retro_run:
    // - At its start it calls this, which bounds what AbandonGpuState (e.g. Vulkan: AbandonDevice) loses.
    // - At its end no VDP1 work is left pending (HasPendingVdp1Work): what no frame's command buffer took goes in an
    //   ops-only submit (RecordPendingVdp1). Rule 5 rests on it: between runs a save only waits. Where it is missed, a
    //   save between runs needs a sync submit and fails (SaveSyncFailed) if that is refused: never a wrong state.
    void PollVdp1Readbacks();

    // Why the renderer made a sync submit or a fence wait, and the counts (gpu/common/vdp1_shadow.hpp).
    using Vdp1SyncKind = gpu::Vdp1SyncKind;
    static constexpr uint32_t kVdp1SyncKinds = gpu::kVdp1SyncKinds;
    using Vdp1SyncStats = gpu::Vdp1SyncStats;
    const Vdp1SyncStats &Vdp1Sync() const { return m_shadow.Stats(); }
    uint64_t Vdp1SyncSubmits() const;

    // VDP1 on the GPU (see the top of this file). The mode applies at the next attach (e.g. Vulkan: AttachDevice;
    // Software until set; the libretro core sets Gpu unless BRIMIR_VDP1_GPU=0); GpuVdp1() is the effective mode: Gpu
    // only while attached with a VDP1 back half.
    void SetVdp1Mode(Vdp1Mode mode) { m_vdp1Mode = mode; }
    Vdp1Mode RequestedVdp1Mode() const { return m_vdp1Mode; }
    bool GpuVdp1() const { return m_gpuVdp1; }
    // Gpu mode: VDP1 ops (or the readback of a slice they changed, rule 2) wait for a command buffer
    // (RecordPending or RecordPendingVdp1; e.g. Vulkan: RecordPendingFrame or RecordPendingVdp1Work).
    bool HasPendingVdp1Work() const;
    // The last RecordPending or RecordPendingVdp1 recorded VDP1 work: a command buffer that is not submitted must then
    // be reported with RecordedFrameDropped even without a frame.
    bool RecordedVdp1Work() const {
        return !m_vdp1Recorded.empty() || m_shadow.ProposedMask() != 0 || m_vdp1OneTimeRecorded;
    }
    // A VDP2 frame was recorded and submitted by a VDP1 sync submit (ordered with the ops after it) since the last
    // call: the composite holds it (the caller presents the composite as it is).
    bool TakeFrameRecordedBySync();
    // Gpu VDP1 mode: the last PreSaveStateSync could not bring the CPU copy of main and mesh current (the sync submit
    // refused, failed or not complete, the readback buffer not allocated, ops left pending): a state saved now would
    // hold older framebuffers, and the caller must not use it (CoreWrapper::SaveState fails). Logged once per renderer.
    bool SaveSyncFailed() const { return m_saveSyncFailed; }
    // Test hook: every PreSaveStateSync fails as above.
    void FailSaveSyncForTest(bool fail) { m_failSaveSync = fail; }
    // VDP1 upscaling (GPU stage 3): in Gpu VDP1 mode at an internal resolution N > 1, the VDP1 back half also draws the
    // N x sprite surface (the Vdp1SetNxScale hook; the native FBRAM, the CPU shadow, save states and readbacks stay
    // native), and the VDP2 back half decodes it (the Vdp2ShowSpriteSurfaceNx hook: an N x sprite pass that compose
    // reads; the native sprite pass still feeds the sprite windows). Off until set (the libretro core option
    // brimir_vdp1_upscaling, through the GPU API's output; e.g. Vulkan: VulkanOutput::SetVdp1Upscaling). Applies at
    // once while attached, with SetInternalScale's contract; the N x resources (the VDP2 N x sprite images, then the
    // VDP1 surface) are freed before the VDP2 resources of a new scale are allocated and allocated after them. When
    // they cannot be allocated VDP1 upscaling stays off at that scale (logged); the renderer is unaffected. In Software
    // VDP1 mode there is no N x surface: compose reads the native sprite layer.
    void SetVdp1Upscaling(bool enabled);
    bool Vdp1UpscalingRequested() const { return m_vdp1Upscaling; }
    // The effective N x scale of the sprite surface (0: none).
    uint32_t Vdp1UpscaleScale() const;
    // VDP1 crack fill (vdp1_hw_params.hpp "N x cover map"; the libretro core option brimir_vdp1_crack_fill): while the
    // N x sprite surface exists, thin gaps between polygons in it are filled when a framebuffer is swapped to the
    // display. Off until set. Applies at once while attached, with SetInternalScale's contract. When its resources
    // cannot be made it stays off at that scale (logged) and upscaling goes on. Native FBRAM never changes.
    void SetVdp1CrackFill(bool enabled);
    bool Vdp1CrackFillRequested() const { return m_vdp1CrackFill; }
    bool Vdp1CrackFillActive() const { return GpuVdp1() && Vdp1CrackFill(); }
    // VDP1 exact corners (the libretro core option brimir_vdp1_exact_corners): the N x sprite surface has the distorted
    // sprites and polygons at the corners the game calculated, as far as the tracker knows them. Null (the default): at
    // the whole VDP1 pixels it rounded them to. From the next command on. The tracker must outlive the renderer, or be
    // taken away before it goes (CoreWrapper::SetVertexTracking does). Native FBRAM never changes.
    void SetVertexTracker(const ymir::sh2::VertexTracker *tracker) { m_vdp1Front.SetVertexTracker(tracker); }
    // VDP2 decodes the N x sprite surface (the frames show N x sprites).
    bool Vdp2NxSprites() const;
    // Test hook: VDP2 keeps the native sprite layers even with an N x surface (the surface is drawn, not shown).
    void SetVdp2NxSpritesForTest(bool enabled);
    // N x work of the last record call (RecordPending / RecordPendingVdp1): VDP2 N x sprite passes and VDP1 N x
    // sub-batches, erases, CPU write runs and rebuilds (diagnostics: hidden frames render N x).
    struct NxRecordStats {
        uint32_t spritePasses = 0;
        uint32_t vdp1Passes = 0;
    };
    NxRecordStats LastNxRecordStats() const { return m_lastNxStats; }
    // Test hook: what the GPU replayed, reported when its command buffer is submitted (Submitted; a dropped one is
    // reported when it is submitted again), and every change of the N x surface (Rescale: the surface was (re)created
    // at `scale` and is rebuilt from the GPU FBRAM before any later work; 0 when it is gone), and of the crack fill's
    // cover maps (CrackFill: new ones, or gone with scale 0; a Rescale drops them too).
    struct Vdp1WorkEvent {
        enum class Kind { Ops, Upload, Rescale, CrackFill } kind = Kind::Ops;
        const vdp1::Vdp1OpList *ops = nullptr;  // Ops
        std::span<const uint8_t> fbram;          // Upload: all eight slices
        uint32_t sliceMask = 0;                  // Upload
        uint32_t scale = 0;                      // Rescale, CrackFill
    };
    void SetVdp1WorkObserverForTest(std::function<void(const Vdp1WorkEvent &)> observer) {
        m_vdp1WorkObserver = std::move(observer);
    }

    // The inner software renderer (VDP1 in Software mode and while detached), for tests.
    const ymir::vdp::SoftwareVDPRenderer &InnerVdp1ForTest() const { return *m_vdp1; }
    // The VDP1 front half, for tests.
    const vdp1::Vdp1FrontEnd &Vdp1Front() const { return m_vdp1Front; }
    // Test hook: the VDP1 front half's batch capacities.
    void SetVdp1BatchLimitsForTest(const vdp1::Vdp1BatchLimits &limits) { m_vdp1Front.SetBatchLimitsForTesting(limits); }
    // Test hook: VRAM hazard tracking off (wrong output: shows that a test notices).
    void SetVdp1HazardTrackingForTest(bool enabled) { m_vdp1Front.SetHazardTrackingForTesting(enabled); }

    // Requests internal resolution n (1 to 4) of the VDP2 background layers and the composite, from the next recorded
    // frame on (the Vdp2SetScale hook: the previous composite is rescaled into the new one by that frame, so a woven
    // field survives). Contract while attached: every submitted command buffer that used the renderer's resources has
    // completed (the caller waited for their fences) and no command buffer recorded by RecordPending is still waiting
    // to be submitted (report a dropped one with RecordedFrameDropped first): the back half rebinds its resources (e.g.
    // Vulkan: rewrites the descriptor sets) and destroys the old ones here. While detached it is kept for the next
    // attach. The request is remembered either way; false, with the previous effective scale kept and the failure
    // logged, when the resources cannot be allocated; false (nothing changes) for an n out of range. When not even the
    // previous scale's resources can be allocated again, BackHalfLost() is true from then on (logged).
    bool SetInternalScale(uint32_t n);
    // The effective internal resolution (the back half's while attached; while detached the last effective one, or
    // the request made while detached).
    uint32_t InternalScale() const { return m_internalScale; }
    // The last internal resolution requested with SetInternalScale (1 until then).
    uint32_t RequestedInternalScale() const { return m_requestedScale; }
    // Changes the effective internal resolution only (as SetInternalScale, same contract), keeping the request: for a
    // caller that cannot present the requested one (its output images could not be allocated).
    bool FallBackInternalScale(uint32_t n);
    // A caller short of memory at the current internal resolution (same contract as FallBackInternalScale): frees the
    // VDP1 upscaling resources and keeps upscaling off at this scale (until SetInternalScale or SetVdp1Upscaling; the
    // lower scales of later fallbacks still try it). False when upscaling is not active (nothing freed).
    bool SuspendVdp1Upscaling();
    // Whether recording VDP1 ops failed for upload space since the last call (a GPU short of memory: the caller may
    // free VDP1 upscaling's memory, SuspendVdp1Upscaling).
    bool TakeVdp1RecordFailed() {
        const bool failed = m_vdp1RecordFailed;
        m_vdp1RecordFailed = false;
        return failed;
    }
    // Where the back half logs its allocation failures and the renderer the effective scale after a fallback (when
    // unset: std::cerr, each line after the constructor's logPrefix); kept across attaches.
    void SetLog(std::function<void(const std::string &)> log);

    // -------------------------------------------------------------------------
    // IVDPRenderer

    bool IsValid() const override { return true; }
    void Reset(bool hard) override;

    void PreSaveStateSync() override;
    void PreLoadState() override;
    void PostLoadStateSync() override;
    void SaveState(ymir::savestate::VDPSaveState::VDPRendererSaveState &state) override;
    bool ValidateState(const ymir::savestate::VDPSaveState::VDPRendererSaveState &state) const override;
    void LoadState(const ymir::savestate::VDPSaveState::VDPRendererSaveState &state) override;
    void SaveBrimirState(ymir::savestate::BrimirSaveState::VDPRenderer &state) override;
    void LoadBrimirState(const ymir::savestate::BrimirSaveState::VDPRenderer &state) override;

    void VDP1WriteVRAM(uint32_t address, uint8_t value) override;
    void VDP1WriteVRAM(uint32_t address, uint16_t value) override;
    void VDP1SyncFB() override;
    void VDP1DebugSyncFB() override;
    void VDP1WriteFB(uint32_t address, uint8_t value) override;
    void VDP1WriteFB(uint32_t address, uint16_t value) override;
    void VDP1WriteReg(uint32_t address, uint16_t value) override;

    void VDP2WriteVRAM(uint32_t address, uint8_t value) override;
    void VDP2WriteVRAM(uint32_t address, uint16_t value) override;
    void VDP2WriteCRAM(uint32_t address, uint8_t value) override;
    void VDP2WriteCRAM(uint32_t address, uint16_t value) override;
    void VDP2WriteReg(uint32_t address, uint16_t value) override;

    void VDP1EraseFramebuffer(uint64_t cycles) override;
    void VDP1SwapFramebuffer() override;
    void VDP1BeginFrame() override;
    void VDP1ExecuteCommand(uint32_t cmdAddress, ymir::vdp::VDP1Command::Control control) override;
    void VDP1EndFrame() override;

    void VDP2SetResolution(uint32_t h, uint32_t v, bool exclusive) override;
    void VDP2SetField(bool odd) override;
    void VDP2LatchTVMD() override;
    void VDP2BeginFrame() override;
    void VDP2RenderLine(uint32_t y) override;
    void VDP2EndFrame() override;

    void UpdateEnabledLayers() override;

    // Gpu VDP1 mode (debug only): one Dump sync submit makes main, mesh and alt current, then alt and mesh are written
    // as software writes them. VDP::DumpVDP1Framebuffers writes main (VDPState) before calling this, so its main is
    // the shadow as of the last merge: call VDP1SyncFB (or PreSaveStateSync) first for current main framebuffers. No
    // Brimir caller dumps framebuffers.
    void DumpExtraVDP1Framebuffers(std::ostream &out) const override;

protected:
    void UpdateEnhancements() override;

    // -------------------------------------------------------------------------
    // For the back halves: record and submit

    // Replays the pending frame into the command buffer being recorded (Vdp2Record) and consumes it. When recording
    // fails, the next frame uploads everything again. Returns false when there was nothing to record or recording
    // failed. In Gpu VDP1 mode it also replays the pending VDP1 ops (whether or not a frame is pending): those before
    // the frame's end first, then the frame, then the ops after it (RecordedVdp1Work says whether any were recorded).
    // Gpu VDP1 mode, for both record calls: `context`'s previous command buffer must have completed before the
    // context is reused. The core checks it with that command buffer's fence: a poll (FenceSignaled), and a wait
    // (WaitFence) only if it has not signaled (counted in Vdp1Sync().reuseWaits). If that wait fails the call records
    // nothing (false, logged once per renderer; no Vdp1BeginContext) and the pending work stays pending.
    bool RecordPending(uint32_t context);
    // Gpu mode: replays the pending VDP1 ops without a VDP2 frame (the ops-only submit; with a frame pending, only the
    // ops before its end). False when nothing was recorded or recording failed (the ops stay pending).
    bool RecordPendingVdp1(uint32_t context);
    // The command buffer of the last RecordPending or RecordPendingVdp1 for `context` was submitted; `fence` signals
    // its completion (None: it has already completed). Gpu VDP1 mode: it commits the command buffer's readbacks
    // (rule 2), and the core keeps the fence to ask about it (FenceSignaled, WaitFence). One rule for every fence
    // passed here, whatever the record call did: it must stay valid, and must not be reset, until the context's next
    // Vdp1BeginContext (the record call has polled or waited for the context's fence by then, and the core has
    // forgotten it), or OwnWorkCompleted, DestroyGpuVdp1 or AbandonGpuState. A context that still carries an earlier
    // fence has not been begun since (RecordPendingVdp1 had nothing pending, or the record call failed at that wait):
    // this call then changes nothing, the earlier fence stays the context's and `fence` is never asked about. The
    // caller is not told which of the two the core holds, so both stay valid until one of those calls.
    void Submitted(uint32_t context, GpuFence fence);

    // -------------------------------------------------------------------------
    // For the back halves: attach and detach

    // What Vdp1CreateBackend answers. OutOfMemory is the only failure a lower internal resolution can cure.
    enum class BackendCreateResult { Ok, OutOfMemory, Failed };
    // Attaches the back halves through the create hooks (e.g. Vulkan: AttachDevice). Over an attached renderer it
    // first leaves Gpu VDP1 mode with a sync (LeaveGpuVdp1, which waits for the outstanding work itself) and destroys
    // the VDP2 back half (Vdp2DestroyBackend). Then it creates the VDP2 back half (Vdp2CreateBackend) at the requested
    // internal resolution (RequestedInternalScale, at most maxScale: what the caller can present), else at the
    // previous effective one (if lower), else at 1; the next frame uploads everything. With Vdp1Mode::Gpu requested
    // it creates the VDP1 back half next (Vdp1CreateBackend) and, when that answers Ok, begins Gpu VDP1 mode
    // (BeginGpuVdp1); both back halves get one more context than `frameContexts`, the sync submits'. While the VDP1
    // back half is out of memory the VDP2 back half is destroyed and both are created again one internal resolution
    // lower, so VDP1 stays on the GPU; at 1, or after any other failure, the VDP2 back half stays and VDP1 stays in
    // software (logged). The request is kept (the next attach tries it again) and an effective scale other than it is
    // logged. False when no VDP2 back half could be created (Attached() is false).
    bool AttachBackHalves(uint32_t frameContexts, uint32_t maxScale);
    // Detaches (e.g. Vulkan: DetachDevice), in the order the back halves need: Gpu VDP1 mode is left (LeaveGpuVdp1:
    // with a sync, unless `discardState`: the emulation state is being thrown away), the pending frame is dropped,
    // and only then the VDP2 back half is destroyed (Vdp2DestroyBackend).
    void DetachBackHalves(bool discardState);
    // The caller's frame contexts (Gpu mode adds the sync context, index FrameContexts()).
    uint32_t FrameContexts() const { return m_frameContexts; }
    // The frame contexts grow to at least `frameContexts` (with the sync context's fence slot in Gpu mode). The sync
    // context moves up with them, so a sync submit that was issued but is not complete (SubmitSync's IssuedIncomplete)
    // is completed first: the core polls its fence and waits for it if it has not signaled (FenceSignaled, WaitFence),
    // then merges its readbacks. It reads them inside this call, under the sync context's index before the growth
    // (Vdp1ReadbackData): the back half calls this before that index's readback buffer is reused or stands for
    // another context (contexts it has added above the existing ones do not matter). False when that wait failed
    // (logged): nothing changed (the frame contexts, the sync context and its fence stay as they were), and the back
    // half must not use the larger count; it detaches or abandons the GPU state (AbandonGpuState). The simplest order
    // for a back half: call this before growing its own contexts, and grow them only after a true (Vulkan grows its
    // own first: it adds contexts above the existing ones, and its sync submits always complete).
    bool GrowFrameContexts(uint32_t frameContexts);
    // Leaves Gpu VDP1 mode (when in it), then DestroyGpuVdp1. The caller need not have waited for the submitted
    // command buffers: the core polls every context's fence and merges the readbacks of those that have completed.
    // With `sync` it waits for the others too, then reads the GPU's framebuffers back (a sync submit), and VDP1
    // continues in software from them. When an outstanding context cannot be waited for (a lost device or context)
    // it makes no further wait and no sync submit: that context's readbacks stay unread, the pending VDP1 ops are
    // dropped, and VDP1 continues from the shadow as of the last merge (logged: the wait's line, then the detach's).
    // Without `sync` nothing is waited for and nothing logged: VDP1 continues from the shadow as it is. Either way it
    // needs GPU access (the hooks, below), the fences must still be valid, and Vdp1DestroyBackend follows whether or
    // not the submitted work has completed.
    void LeaveGpuVdp1(bool sync);
    // Vdp1DestroyBackend, then the VDP1 work, fences and proposal are dropped.
    void DestroyGpuVdp1();
    // The device is lost: no hook (no GPU API call). In Gpu VDP1 mode VDP1 continues in software from the CPU shadow
    // (rule 8); the VDP1 work, fences and proposal are dropped. The back half then forgets its objects.
    void AbandonGpuState();

    // -------------------------------------------------------------------------
    // For the back halves: logging

    void Log(const std::string &text) const;
    const std::function<void(const std::string &)> &LogSink() const { return m_log; }

    // -------------------------------------------------------------------------
    // Back-half hooks: the core calls only these for GPU work. The Vdp1* hooks are called only while GpuVdp1(), except
    // Vdp1CreateBackend, after which the core starts it, and Vdp1DestroyBackend, which DestroyGpuVdp1 calls in every
    // mode (it must tolerate no VDP1 back half). The Vdp2* hooks are called only while attached, except Vdp2Attached
    // and the two that attach and detach (Vdp2CreateBackend, Vdp2DestroyBackend). Vdp2Attached, BackendLogChanged and
    // ReportPassProfile are called while detached too: they are cheap and make no GPU call. The record hooks
    // (Vdp2Record, Vdp1BeginContext, Vdp1Record*) run inside a RecordPending, RecordPendingVdp1 or SubmitSync call;
    // the create hooks inside AttachBackHalves.
    //
    // Outside retro_run and the context callbacks the core can still call FenceSignaled, WaitFence, Vdp1ReadbackData
    // and SubmitSync (a save: PreSaveStateSync in retro_serialize) and Vdp1DestroyBackend (the back half's destructor).
    // Where the graphics API cannot be used then (e.g. OpenGL: no context is current) they make no GPU call and answer
    // false, false, nullptr and NotIssued (`record` not called), and Vdp1DestroyBackend only forgets its objects. The
    // core then fails the save (SaveSyncFailed) rather than store older framebuffers. A detach (LeaveGpuVdp1, with or
    // without a sync) needs GPU access wherever it is called; an owner without it uses AbandonGpuState.
    //
    // Duties of the back half:
    // - Its destructor calls DestroyGpuVdp1(): the core's destructor calls no hook.
    // - It attaches with AttachBackHalves and detaches with DetachBackHalves. They keep the order of the two halves:
    //   BeginGpuVdp1 (after Vdp1CreateBackend) needs an attached VDP2 back half (Vdp2Attached()), and Gpu VDP1 mode is
    //   left before the VDP2 back half goes away. Two things go around them: the destructor's DestroyGpuVdp1 (above),
    //   and a lost device: AbandonGpuState, then the back half forgets its objects.
    // - On an API that executes work when it is issued (e.g. OpenGL) a record call is the submit, and issued work
    //   cannot be taken back. The back half never calls RecordedFrameDropped. Right after every record call that
    //   issued work (RecordPending, RecordPendingVdp1) it calls Submitted(context, fence), with a fence created after
    //   the call returned, so that it covers the readback copies. It may call it after a record call that issued
    //   nothing too, but Submitted's rule holds for that fence as for any other: the core may keep it, or keep the
    //   context's earlier one instead. The simplest way to meet the rule in Gpu VDP1 mode: call Submitted only when
    //   Vdp1BeginContext ran for `context` in that record call. Without it nothing was issued, and the context's
    //   earlier fence stays its last. With it the core has forgotten that fence before the hook, so the back half
    //   holds one fence per context: the earlier one may be deleted in the hook, and the one passed to Submitted
    //   replaces it. (In Software VDP1 mode Submitted keeps no fence and commits nothing.)
    //
    // Not a duty, as far as the readbacks go: waiting for a context's previous command buffer before the context is
    // reused, or for the submitted work before LeaveGpuVdp1. The core holds those fences and polls or waits for them
    // itself (RecordPending, LeaveGpuVdp1); a back half that has waited already only makes those polls succeed. The
    // back half's objects are its own concern: Vdp1DestroyBackend can come while submitted work has not completed
    // (LeaveGpuVdp1 without a sync, or after a wait that failed), so a back half whose API cannot destroy objects in
    // use (e.g. Vulkan) has its owner wait for that work before the detach.

    // VDP2
    virtual bool Vdp2Attached() const = 0;
    // Creates the VDP2 back half for `contexts` upload contexts at internal resolution `scale`, else at
    // `fallbackScale`, else at 1 (failures logged by the back half). True: Vdp2Attached(), and Vdp2Scale() is the
    // scale created; its composite starts cleared. False: none (Vdp2Attached() stays false). Called only without a
    // VDP2 back half.
    virtual bool Vdp2CreateBackend(uint32_t contexts, uint32_t scale, uint32_t fallbackScale) = 0;
    // Destroys the VDP2 back half (it must tolerate none). Gpu VDP1 mode has been left.
    virtual void Vdp2DestroyBackend() = 0;
    virtual bool Vdp2Ok() const = 0;
    virtual uint32_t Vdp2Scale() const = 0;
    virtual bool Vdp2Record(const vdp2::Vdp2FrameRecord &frame, uint32_t context) = 0;
    virtual bool Vdp2SetScale(uint32_t n) = 0;
    // VDP2 decodes no N x sprite surface any more (its N x sprite images are freed).
    virtual void Vdp2ReleaseSpriteSurfaceNx() = 0;
    // VDP2 decodes the VDP1 back half's N x surface (`show`) or none. True when nothing changes; false when the N x
    // sprite images cannot be allocated (logged by the back half).
    virtual bool Vdp2ShowSpriteSurfaceNx(bool show) = 0;
    virtual bool Vdp2ShowsNxSprites() const = 0;

    // VDP1
    // The record hooks (Vdp1RecordOps, Vdp1RecordFbramUpload, Vdp1RecordReadback, Vdp1RecordNxWork) are all or
    // nothing: one that returns false has issued nothing of its item (check capacity before the first GPU call),
    // because the core keeps the item and replays it in a later command buffer. Vdp2Record is the exception: on false
    // the frame is dropped and everything is uploaded again.

    // Creates the VDP1 back half next to the VDP2 one (called only while attached, in Software VDP1 mode) for
    // `contexts` upload contexts: AttachBackHalves' count, the caller's frame contexts plus the sync context, which
    // Vdp2CreateBackend got too. It does not enter Gpu VDP1 mode: on Ok the core calls BeginGpuVdp1(contexts) right
    // after it returns, so the hooks BeginGpuVdp1 calls (the N x surface's: Vdp1NxScale, Vdp1SetNxScale, ...) must
    // work by then. Otherwise nothing of it is left and the mode stays Software: OutOfMemory when the GPU or the host
    // is short of memory (AttachBackHalves tries a lower internal resolution), Failed for anything else. An API that
    // reports a memory shortage late (e.g. OpenGL: GL_OUT_OF_MEMORY at first use) will mostly answer Ok or Failed; a
    // late shortage then surfaces as record hooks that fail (the work stays pending; TakeVdp1RecordFailed).
    virtual BackendCreateResult Vdp1CreateBackend(uint32_t contexts) = 0;
    // Begins a command buffer of `context`. Its previous one has completed, and the core has forgotten that one's
    // fence: the back half may reset or delete it from here on.
    virtual bool Vdp1BeginContext(uint32_t context) = 0;
    // The whole list as one segment.
    virtual bool Vdp1RecordOps(const vdp1::Vdp1OpList &ops, uint32_t context) = 0;
    virtual bool Vdp1RecordFbramUpload(std::span<const uint8_t> fbram, uint32_t sliceMask, uint32_t context) = 0;
    virtual bool Vdp1RecordReadback(uint32_t context, uint32_t sliceMask) = 0;
    // The bytes of `slice` in `context`'s last readback (nullptr: none, or they cannot be handed out now). Called
    // only after the context's work has completed. The core copies the bytes inside the call and never keeps the
    // pointer; the back half may release it (e.g. unmap the buffer) no earlier than the context's next
    // Vdp1BeginContext. After a nullptr the core drops that pending readback, and the slice is read back again with
    // the next record call.
    virtual const uint8_t *Vdp1ReadbackData(uint32_t context, uint32_t slice) const = 0;
    // One-time work (zero fills, the rebuild of a new N x surface) waits for the next command buffer.
    virtual bool Vdp1NxWorkPending() const = 0;
    virtual bool Vdp1RecordNxWork(uint32_t context) = 0;
    // The N x scale of the sprite surface (0: none; 0 without a VDP1 back half).
    virtual uint32_t Vdp1NxScale() const = 0;
    virtual bool Vdp1SetNxScale(uint32_t scale) = 0;
    // Why the last Vdp1SetNxScale failed (for the log).
    virtual std::string Vdp1NxFailureName() const = 0;
    virtual uint64_t Vdp1NxMemoryBytes() const = 0;
    // The crack fill's cover maps next to the N x surface: made or freed (kept across Vdp1SetNxScale, which makes the
    // new scale's), false when they cannot be made; whether they exist (false without a VDP1 back half); why not.
    virtual bool Vdp1SetCrackFill(bool enabled) = 0;
    virtual bool Vdp1CrackFill() const = 0;
    virtual std::string Vdp1CrackFillFailureName() const = 0;
    virtual bool Vdp1EnableTimestamps() = 0;
    virtual double Vdp1TakeGpuSeconds() = 0;
    virtual void Vdp1DestroyBackend() = 0;

    // Both halves
    virtual NxRecordStats CollectNxRecordStats(bool frameRecorded) const = 0;
    // The last record call's command buffer will not be submitted (`vdp2FrameRecorded`: it holds a VDP2 frame).
    virtual void BackendsFrameDropped(bool vdp2FrameRecorded) = 0;
    // One sync submit: begins a command buffer, calls `record` (false: nothing to submit, end it without submitting),
    // submits it and waits for it. The results, and what the core does with each:
    // - Completed: the work was issued and has completed. The core merges its readbacks at once (Vdp1ReadbackData), so
    //   answer it only after the wait succeeded.
    // - NotIssued: none of the recorded work will run. When `record` was not called (refused) or returned false,
    //   nothing is replayed. After `record` returned true the core calls RecordedFrameDropped and replays the recorded
    //   ops later: right when the submit itself failed.
    // - IssuedIncomplete: the work was issued but the wait for it failed; `fence` (never None) signals its completion.
    //   The core counts the work as submitted with that fence (Submitted for the sync context): nothing is replayed,
    //   and its readbacks are merged once the fence has signaled, not before. The sync's caller (a CPU read, a save, a
    //   detach) gets the older CPU copy, as after NotIssued. The fence must stay valid as Submitted's: until the next
    //   sync submit begins (the next call of this hook), or OwnWorkCompleted, DestroyGpuVdp1 or AbandonGpuState.
    //   Before the next sync submit the core polls it and, if it has not signaled, waits for it (FenceSignaled,
    //   WaitFence); while that wait fails, sync submits are refused without a call of this hook. GrowFrameContexts
    //   does the same before the sync context moves, and answers false while that wait fails (nothing changes): the
    //   back half then does not grow its frame contexts; it detaches or abandons the GPU state instead.
    // The rule for a back half whose API cannot take issued work back (e.g. OpenGL: a replay would run the ops
    // twice): NotIssued only when `record` was not called or returned false; after `record` returned true it answers
    // Completed or IssuedIncomplete. A back half whose submit can fail with nothing issued (e.g. Vulkan) answers
    // NotIssued for that too, as the NotIssued bullet says. Vulkan keeps answering it for a failed wait as well
    // (VulkanOutput's sync submit): there it means a lost device, whose work is gone anyway.
    virtual SyncSubmitOutcome SubmitSync(const std::function<bool()> &record) = 0;
    // `fence` has signaled (no wait).
    virtual bool FenceSignaled(GpuFence fence) = 0;
    // Waits for `fence` (blocking); false on failure.
    virtual bool WaitFence(GpuFence fence) = 0;
    // SetLog changed LogSink().
    virtual void BackendLogChanged() = 0;
    // Called only when PassProfileProbe is set, at the end of every VDP2 frame: fires it with the pass times.
    virtual void ReportPassProfile() = 0;

private:
    // Gpu mode: an op list of the front half, or an FBRAM upload (sliceMask != 0, fbram holds all eight slices). seq:
    // the emissions (m_shadow.Seq()) it and the work before it cover.
    struct Vdp1Work {
        vdp1::Vdp1OpList ops;
        std::vector<uint8_t> fbram;
        uint32_t sliceMask = 0;
        uint64_t seq = 0;
    };
    // What RecordVdp1Work does with a pending VDP2 frame: record it between the ops before and after its end; keep it
    // (only the ops before its end); record it only if ops after its end are pending, else keep it (a sync); ignore
    // it (every op; the caller drops the frame).
    enum class FramePolicy { Record, Keep, Sync, Ignore };

    void SyncDisplayErase();
    void CaptureSpriteSlices();
    void CaptureAltSpriteSlices();

    // Attach and detach (AttachBackHalves, DetachBackHalves)
    // A new VDP2 back half has none of the state: everything is uploaded with the next frame (ConsumeFrame and
    // MarkAllDirty).
    void ResetVdp2Front();
    // The caller's frame contexts (Gpu mode adds the sync context, index n).
    void SetFrameContexts(uint32_t n);
    // The effective internal resolution of a new VDP2 back half.
    void SetEffectiveInternalScale(uint32_t n);
    // The VDP1 back half exists: the software VDP1 state becomes the GPU's (FBRAM uploaded with the next command buffer)
    // and Gpu VDP1 mode starts, with `contexts` upload contexts (the caller's plus the sync context). AttachBackHalves
    // calls it once Vdp1CreateBackend answered Ok.
    void BeginGpuVdp1(uint32_t contexts);

    // Gpu VDP1 mode
    // VDP1 upscaling: the N x scale wanted at internal resolution n (0: none), and applying it to the VDP1 back half
    uint32_t Vdp1NxTarget(uint32_t n) const;
    void ApplyVdp1NxScale(uint32_t scale);
    void NotifyVdp1Rescale(uint32_t scale);
    // The crack fill after a change of it or of the N x surface: the front half emits its ops while the maps exist
    void SyncVdp1CrackFill(bool givenUp = false);
    // Points VDP2's N x sprite pass at the VDP1 back half's N x surface (or none), as m_vdp2NxSprites and the scales say
    void SyncVdp2NxSprites();
    // Replays the pending work into the command buffer being recorded (see FramePolicy), then the readbacks of rule 2
    // plus the slices of `extra` (when covered). False when recording failed (what was recorded is in m_vdp1Recorded,
    // the rest stays queued).
    bool RecordVdp1Work(uint32_t context, FramePolicy policy, bool &frameRecorded, uint32_t extra = 0);
    bool ReplayVdp1Work(const Vdp1Work &work, uint32_t context);
    void QueueVdp1Ops(); // the front half's pending ops, in order
    void QueueFbramUpload(uint32_t sliceMask, const ymir::vdp::SpriteFB *alt0, const ymir::vdp::SpriteFB *alt1);
    // CPU shadow (the top of this file)
    void MergeContext(uint32_t context);                 // its command buffer has completed (Gpu mode only)
    // Waits for `context`'s fence (none: no wait), forgets it and merges the context's readbacks. A sync's wait is
    // counted and timed as `kind`'s; without a kind it is a record call's wait at the context's reuse, the wait its
    // owner would have made (counted and timed as a reuse wait). False when the wait failed (logged, a reuse wait's
    // once per renderer; the fence stays and nothing is merged).
    bool WaitContext(uint32_t context, std::optional<Vdp1SyncKind> kind);
    // `context` carries the fence of submitted work that is not known to have completed.
    bool ContextOutstanding(uint32_t context) const;
    // `context`'s submitted work has completed: nothing outstanding, or its fence has signaled (FenceSignaled, no
    // wait), which forgets the fence. Nothing is merged.
    bool ContextCompleted(uint32_t context);
    // Completes `context`'s submitted work and merges its readbacks: a poll (ContextCompleted), and a wait
    // (WaitContext with `kind`) only if the fence has not signaled. False when that wait failed.
    bool CompleteContext(uint32_t context, std::optional<Vdp1SyncKind> kind);
    // Makes the slices in `mask` Valid (rule 4): fence waits, or a sync submit when the GPU holds newer data. False
    // when one stays behind (sync refused, failed or not complete; logged).
    bool SyncShadow(uint32_t mask, Vdp1SyncKind kind, FramePolicy policy);
    // One sync submit of the pending work with the readbacks, plus `extra` (alt slices for the inner renderer); its
    // readback buffer holds them until the next sync submit. False when refused or failed, and when the work was
    // issued but is not complete (SyncSubmitResult::IssuedIncomplete: its readbacks are Pending on the sync context).
    bool SyncSubmit(Vdp1SyncKind kind, FramePolicy policy, uint32_t extra);
    // Hands VDP1 to the inner renderer: doubleV, mesh and alt from the shadow (VDPState holds main).
    void HandToSoftware();
    // SetVdp1OpDump: at the end of every VDP2 frame in Gpu VDP1 mode
    void OpDumpFrameEnd();
    std::vector<uint8_t> OpDumpSlices(); // all eight slices after a Dump sync

    ymir::vdp::VDPState &m_state;
    std::unique_ptr<ymir::vdp::SoftwareVDPRenderer> m_vdp1; // the software VDP1 backend
    vdp2::Vdp2FrontEnd m_front;

    Vdp1Mode m_vdp1Mode = Vdp1Mode::Software;
    bool m_gpuVdp1 = false;
    vdp1::Vdp1FrontEnd m_vdp1Front;
    std::vector<Vdp1Work> m_vdp1Queue;        // pending, in emulation order
    size_t m_vdp1BeforeFrame = 0;             // m_vdp1Queue[0, this) precede the pending VDP2 frame's end
    std::vector<Vdp1Work> m_vdp1Recorded;     // what the last record call recorded (for RecordedFrameDropped)
    // Gpu mode: the CPU shadow (mesh and alt framebuffers, every slice's state, the readbacks) and its sync counts
    Vdp1Shadow m_shadow;
    Vdp1Shadow::ReadbackSource m_readbackSource; // the VDP1 back half's readback buffers (none without it)
    bool m_stateLoaded = false;               // LoadState since the last PostLoadStateSync
    bool m_altLoaded = false;                 // LoadBrimirState since the last PostLoadStateSync (Gpu mode)
    // PreLoadState: the main and mesh slices that were Valid (the GPU holds the shadow's bytes once the queued ops
    // run) and a copy of the Valid main slices (VDPState's, which the load overwrites before LoadState).
    uint32_t m_preLoadValid = 0;
    std::unique_ptr<std::array<ymir::vdp::SpriteFB, 2>> m_preLoadMain;
    bool m_frameRecordedBySync = false;
    bool m_vdp2FrameRecorded = false;         // the last record call recorded a VDP2 frame (for RecordedFrameDropped)
    uint32_t m_frameContexts = 0;             // the caller's; Gpu mode adds the sync context (index m_frameContexts)
    std::vector<GpuFence> m_contextFences;    // per context: its last committed command buffer's (None: completed)
    bool m_vdp1Upscaling = false;
    bool m_vdp1CrackFill = false;
    bool m_vdp1CrackFillNotified = false; // maps reported to m_vdp1WorkObserver
    bool m_vdp1RecordFailed = false;   // TakeVdp1RecordFailed
    uint32_t m_vdp1NxSuspendedAt = 0; // SuspendVdp1Upscaling: the internal resolution upscaling stays off at
    bool m_vdp2NxSprites = true; // SetVdp2NxSpritesForTest
    NxRecordStats m_lastNxStats{};
    bool m_vdp1OneTimeRecorded = false; // the last record call recorded the VDP1 back half's one-time work
    uint32_t m_vdp1NxNotified = 0; // the last scale reported to m_vdp1WorkObserver
    std::function<void(const Vdp1WorkEvent &)> m_vdp1WorkObserver;

    uint32_t m_HRes = ymir::vdp::kDefaultResH;
    uint32_t m_VRes = ymir::vdp::kDefaultResV;
    bool m_exclusiveMonitor = false;
    bool m_threadedVDP1 = false;
    uint32_t m_internalScale = 1;
    uint32_t m_requestedScale = 1;
    std::function<void(const std::string &)> m_log;
    std::string m_logPrefix; // stderr, without m_log
    bool m_resolutionChanged = false;
    bool m_displayEraseSinceCapture = false; // VDP1 erased a framebuffer without a swap since the last capture
    bool m_slicesCaptured = false;           // the open frame has its main (and mesh0) sprite slices
    bool m_altSlicesCaptured = false;        // the open frame has its alt (and mesh1) sprite slices
    double m_frontSeconds = 0;               // FrameProbe: front-half time of the open frame
    Vdp1ProbeTimes m_vdp1Times;              // FrameProbe: VDP1 times since the last report (Gpu VDP1 mode)
    bool m_timestampsLogged = false;         // FrameProbe: "no GPU timestamps" logged once
    bool m_saveSyncFailed = false;           // the last PreSaveStateSync left main or mesh behind
    bool m_saveSyncFailLogged = false;
    bool m_reuseWaitFailLogged = false;      // a failed wait at a context's reuse is logged once
    bool m_failSaveSync = false;             // FailSaveSyncForTest
    // SetVdp1OpDump
    std::unique_ptr<vdp1::Vdp1OpDump> m_opDump; // set while a capture is requested
    std::string m_opDumpPath;
    uint32_t m_opDumpFrames = 0;                // VDP2EndFrame calls since SetVdp1OpDump
    bool m_opDumpCollecting = false;
};

} // namespace brimir::gpu
