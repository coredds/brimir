#pragma once

// The OpenGL VDP renderer (stages 2b, 3a, 4a and 4b): VDP2 on the GPU through the GL back half (Vdp2GlBackend) at
// internal resolution 1x-4x, VDP1 in software or on the GPU (Vdp1GlBackend), there with VDP1 upscaling at the internal
// resolution (the core's SetVdp1Upscaling). An External renderer (VDP::UseExternalRenderer) as VulkanVDPRenderer is:
// the libretro core installs it (CoreWrapper::InstallGlRenderer) and attaches it to the frontend's context through
// GlOutput (src/libretro/libretro_gl.hpp) while that context's compute frame output is live (stage 2c).
//
// The API-neutral part (the front halves, the work queue, the CPU shadow, save states, scales, the order of the attach
// and of the detach) is GpuVdpRendererCore; this class implements its back-half hooks for GL, an API that executes
// work when it is issued (the core's duties for one): a record call (RecordPendingFrame, RecordPendingVdp1Work) is the
// submit and reports it at once (Submitted), and RecordedFrameDropped is never called.
// - VDP1 in the mode the caller set before AttachContext (SetVdp1Mode; Software until set). In Gpu mode the attach
//   creates the VDP1 back half (its programs are compiled then) on the VDP2 back half's sprite framebuffer, which
//   becomes external (the GPU FBRAM, which the first record call uploads and VDP2 then never zeroes); it stays in
//   software (logged; VDP2 stays on the GPU) when the context's storage block size is below the 32 MiB VDP1 needs
//   (logged once per renderer) or when the back half cannot be created.
// - Fences (Gpu mode): one GLsync per context (the frame contexts and the sync context), created with glFenceSync and
//   glFlush right after a record call in which the back half's BeginContext(context) succeeded, and passed to
//   Submitted (never GpuFence::None, unless the GL cannot create a fence: then after glFinish); deleted in that
//   context's next Vdp1BeginContext (the core has forgotten it by then), and every one at the detach and at
//   destruction. A fence wait polls glClientWaitSync in 100 ms steps, 10 s at most, then fails, and FenceWaitFailed()
//   stays true until the next attach (the owner then abandons the context: GlOutput, src/libretro/libretro_gl.hpp).
//   Until then every fence wait fails at once, with no glClientWaitSync (a hang costs one stall; polls still ask,
//   without waiting).
// - Sync submits (Gpu mode, SubmitSync): refused (NotIssued, the work not recorded) unless the gate (SetSyncSubmitGate)
//   allows GPU work, our context is current and no fence wait has failed since the attach; else the work is recorded
//   and issued, and waited for: Completed, or IssuedIncomplete with its fence when the wait fails (the work cannot be
//   taken back: it is never replayed). That fence is the sync context's until the detach (that failed wait refuses the
//   later sync submits).
// - Internal resolution (the core's scales): the attach creates the VDP2 back half at the requested scale, capped by
//   AttachContext's maxScale, else at the previous effective one, else 1x (Vdp2GlBackend's candidates); a change while
//   attached is the back half's SetScale (a failure keeps the scale, or loses the back half: BackHalfLost).
// - VDP1 upscaling (Gpu VDP1 mode; VulkanVDPRenderer's hooks): the core's N x scale is the VDP1 back half's N x
//   surface (Vdp1GlBackend::SetNxScale; its rebuild is the pending work of the next record call), which the VDP2 back
//   half's N x sprite layers decode (Vdp2GlBackend::SetSpriteSurfaceNx). The VDP1 back half's destruction drops those
//   layers first (deleted on their own context, else forgotten), so VDP2 never holds layers of a deleted surface.
//
// The GL table: the back halves keep their own copies of AttachContext's `gl`, and so does the renderer for its fences
// (Gpu mode), so the caller's table need not outlive the call. GL is called by AttachContext, DetachContext and the
// record calls while attached, and by the destructor while attached: each needs that table's context current, except
// the destructor (and the back halves destroyed by a re-attach), which without that context current forgets the back
// halves' objects and the fences (logged once per back half). "Our context" is the one current at the attach that
// created the VDP1 back half, by its identity (CurrentGlContextId, gl_context_probe.hpp; the back halves keep theirs):
// its handle, or, when the probe finds none, the thread that ran the attach (logged once per renderer; decision 22 of
// the stage 3 addendum). The hooks the core can call outside retro_run and the context callbacks (FenceSignaled,
// WaitFence, Vdp1ReadbackData, SubmitSync, Vdp1DestroyBackend; a save, a destructor) make no GL call unless it is
// current (IsCurrentGlContext), and answer false, false, nullptr, NotIssued, and forget. AbandonContext makes no GL
// call; neither does SetInternalScale while detached (while attached it allocates: the context is current).
// rules and duties: gpu/common/gpu_vdp_renderer_core.hpp

#include "gl_context_probe.hpp"
#include "gl_functions.hpp"
#include "vdp1_gl_backend.hpp"
#include "vdp2_gl_backend.hpp"

#include "gpu/common/gpu_vdp_renderer_core.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace brimir::gpu::gl {

class GlVDPRenderer final : public GpuVdpRendererCore {
public:
    GlVDPRenderer(ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &vdp2DebugRenderOptions,
                  const ymir::vdp::config::VDP2AccessPatternsConfig &vdp2AccessPatternsConfig);
    ~GlVDPRenderer() override;

    // -------------------------------------------------------------------------
    // Context

    // The core's attach (GpuVdpRendererCore::AttachBackHalves) with the back halves on the current context (`gl`'s):
    // VDP1 in the requested mode (RequestedVdp1Mode; see the top of this file), the requested internal resolution at
    // most `maxScale` (what the caller can present; see the top of this file).
    // `frameContexts` as the core takes it (one arena serves them all; in Gpu VDP1 mode each has its readback buffer
    // and its fence, and the sync context is added). The next frame uploads all of VRAM and CRAM and starts from a
    // cleared composite. When already attached the old back halves are destroyed first (Gpu VDP1 mode left with a
    // sync): their objects are deleted if their own context is current, else forgotten (logged).
    // On a new context (a context loss without context_destroy) AbandonContext() first is required, not a matter of
    // order: the new context may have the lost one's handle value, and the handle check would then delete the old
    // names on it, which are the new context's objects (GlOutput::ContextReset, src/libretro/libretro_gl.cpp, abandons
    // first). False, with the back half's failure in `error` (logged too), when the back half cannot be created:
    // Attached() is false then.
    bool AttachContext(const GlFunctions &gl, uint32_t frameContexts, std::string &error,
                       uint32_t maxScale = vdp2::kMaxRenderScale);
    // The core's detach (GpuVdpRendererCore::DetachBackHalves): drops the pending frame and deletes the GL objects (the
    // context is current).
    void DetachContext(bool discardState = false);
    // The context is lost: forgets the back halves and the fences without any GL call (the core's AbandonGpuState,
    // then the back halves' Abandon). Attached() is false afterwards.
    void AbandonContext();

    // Replays the pending frame (see Vdp2GlBackend::Record) and consumes it, in Gpu VDP1 mode with the pending VDP1
    // work around it (GpuVdpRendererCore::RecordPending), then reports the work as submitted (Submitted; in Gpu VDP1
    // mode with the context's new fence): GL has it, and it cannot be taken back. When recording fails, the next frame
    // uploads everything again. Returns false when there was no frame to record or recording it failed.
    bool RecordPendingFrame(uint32_t context);
    // Gpu VDP1 mode: the ops-only submit (GpuVdpRendererCore::RecordPendingVdp1), reported as RecordPendingFrame
    // reports its work. False when nothing was recorded or recording failed (the ops stay pending).
    bool RecordPendingVdp1Work(uint32_t context);

    // Whether GPU work is allowed now (e.g. inside retro_run and the context callbacks), asked by every sync submit
    // before any GL call: unset, or false, refuses it (the GPU API's output sets it).
    void SetSyncSubmitGate(std::function<bool()> allowed);

    // The time the VDP1 back half's programs took to compile and link at the attach that created it (0 without one).
    double Vdp1CompileSeconds() const;
    // A fence wait on our context (a sync submit's, or one the core asked for: a context's reuse, a CPU read, a save)
    // timed out or answered GL_WAIT_FAILED since the last AttachContext: the GPU may be hung (decision 24 of the stage
    // 3 addendum). From then on the renderer waits no more (its fence waits fail at once, its sync submits are
    // NotIssued without `record`), and the owner treats the context as lost (AbandonContext) at its next check point.
    bool FenceWaitFailed() const { return m_fenceWaitFailed; }
    // The sync submits in which the work was recorded (`record` called: it may have made GL calls and bound state,
    // whatever it answered), since the renderer was created: e.g. for an owner that resets the bindings after them.
    uint64_t SyncRecordCalls() const { return m_syncRecordCalls; }
    // Our context (the VDP1 back half's) is current: the only one the fences and the VDP1 objects belong to. False
    // without a VDP1 back half.
    bool OurContextCurrent() const;

    // The persistent composite (0 while detached): the frame size FrameReady reports, pitch HRes.
    GLuint CompositeBuffer() const;

    // Where the back halves log information rather than failures (VDP2's upload path, with its first Record; VDP1's
    // N x programs' compile time, at the first N > 1): SetLog's sink when unset. Kept across attaches.
    void SetInfoLog(std::function<void(const std::string &)> log);
    // Test hook: the VDP1 crack fill's next command number (Vdp1GlBackend::SetCoverIdForTest; attached only).
    void SetVdp1CoverIdForTest(uint32_t next) { m_vdp1Backend->SetCoverIdForTest(next); }
    // Test hook: the VDP1 back half's N x resources fail to allocate above `bytes` (0: no limit;
    // Vdp1GlBackend::SetNxAllocationLimitForTest), kept across back halves.
    void SetVdp1NxAllocationLimitForTest(uint64_t bytes);

    // The back half, for tests (nullptr while detached).
    Vdp2GlBackend *Backend() { return m_backend.get(); }
    // The VDP1 back half, for tests (nullptr outside Gpu VDP1 mode).
    Vdp1GlBackend *Vdp1Backend() { return m_vdp1Backend.get(); }
    // For tests: the fences the renderer holds (not deleted yet), the fence wait's time limit (10 s until set), and an
    // observer of every sync submit's outcome (refusals too).
    uint32_t LiveFencesForTest() const;
    // For tests: the fence the renderer holds for `context` (null when it holds none), e.g. to wait for a frontend's
    // last submit of that context.
    GLsync FenceForTest(uint32_t context) const { return context < m_fences.size() ? m_fences[context] : nullptr; }
    void SetFenceTimeoutForTest(std::chrono::milliseconds timeout) { m_fenceTimeout = timeout; }
    void SetSyncSubmitObserverForTest(std::function<void(const SyncSubmitOutcome &)> observer) {
        m_syncSubmitObserver = std::move(observer);
    }
    // For tests: the hooks the core can call outside retro_run, called as the core calls them.
    SyncSubmitOutcome SubmitSyncForTest(const std::function<bool()> &record) { return SubmitSync(record); }
    bool FenceSignaledForTest(GpuFence fence) { return FenceSignaled(fence); }
    bool WaitFenceForTest(GpuFence fence) { return WaitFence(fence); }
    const uint8_t *Vdp1ReadbackDataForTest(uint32_t context, uint32_t slice) const {
        return Vdp1ReadbackData(context, slice);
    }

private:
    // GpuVdpRendererCore hooks
    bool Vdp2Attached() const override;
    bool Vdp2CreateBackend(uint32_t contexts, uint32_t scale, uint32_t fallbackScale) override;
    void Vdp2DestroyBackend() override;
    bool Vdp2Ok() const override;
    uint32_t Vdp2Scale() const override;
    bool Vdp2Record(const vdp2::Vdp2FrameRecord &frame, uint32_t context) override;
    bool Vdp2SetScale(uint32_t n) override;
    void Vdp2ReleaseSpriteSurfaceNx() override;
    bool Vdp2ShowSpriteSurfaceNx(bool show) override;
    bool Vdp2ShowsNxSprites() const override;
    BackendCreateResult Vdp1CreateBackend(uint32_t contexts) override;
    bool Vdp1BeginContext(uint32_t context) override;
    bool Vdp1RecordOps(const vdp1::Vdp1OpList &ops, uint32_t context) override;
    bool Vdp1RecordFbramUpload(std::span<const uint8_t> fbram, uint32_t sliceMask, uint32_t context) override;
    bool Vdp1RecordReadback(uint32_t context, uint32_t sliceMask) override;
    const uint8_t *Vdp1ReadbackData(uint32_t context, uint32_t slice) const override;
    bool Vdp1NxWorkPending() const override;
    bool Vdp1RecordNxWork(uint32_t context) override;
    uint32_t Vdp1NxScale() const override;
    bool Vdp1SetNxScale(uint32_t scale) override;
    std::string Vdp1NxFailureName() const override;
    uint64_t Vdp1NxMemoryBytes() const override;
    bool Vdp1SetCrackFill(bool enabled) override;
    bool Vdp1CrackFill() const override;
    std::string Vdp1CrackFillFailureName() const override;
    bool Vdp1EnableTimestamps() override;
    double Vdp1TakeGpuSeconds() override;
    void Vdp1DestroyBackend() override;
    NxRecordStats CollectNxRecordStats(bool frameRecorded) const override;
    void BackendsFrameDropped(bool vdp2FrameRecorded) override;
    SyncSubmitOutcome SubmitSync(const std::function<bool()> &record) override;
    bool FenceSignaled(GpuFence fence) override;
    bool WaitFence(GpuFence fence) override;
    void BackendLogChanged() override;
    void ReportPassProfile() override;

    // After a record call: reports it (Submitted), in Gpu VDP1 mode with a new fence when Vdp1BeginContext ran in it.
    void ReportSubmitted(uint32_t context);
    // A fence after the work issued so far, flushed (our context is current); null when the GL cannot create one.
    GLsync CreateFence();
    // Deletes `context`'s fence, if any (our context is current).
    void DeleteFence(uint32_t context);
    // Waits for `fence` (our context is current): glClientWaitSync in steps of at most 100 ms, m_fenceTimeout in all.
    // False on GL_WAIT_FAILED or at the time limit (FenceWaitFailed() from then on), and at once, with no call, while
    // FenceWaitFailed().
    bool WaitSync(GLsync fence);
    SyncSubmitOutcome SubmitSyncWork(const std::function<bool()> &record);

    std::unique_ptr<Vdp2GlBackend> m_backend;
    std::function<void(const std::string &)> m_infoLog;
    // AttachContext's, for the create hooks: set for its duration
    const GlFunctions *m_attachGl = nullptr;
    std::string m_attachError; // the create hook's failure, for AttachContext

    // Gpu VDP1 mode
    std::unique_ptr<Vdp1GlBackend> m_vdp1Backend;
    GlFunctions m_gl{};             // AttachContext's table, copied by Vdp1CreateBackend: the fences' calls
    GlContextId m_ourContext{};     // CurrentGlContextId() at Vdp1CreateBackend (default without a VDP1 back half)
    std::vector<GLsync> m_fences;   // per context (the sync context last): the last one created, until deleted
    bool m_begun = false;           // the back half's BeginContext succeeded in the current record call
    bool m_blockSizeLogged = false; // the storage block size refusal is logged once per renderer
    bool m_contextUnknownLogged = false; // so is an identity without a handle (the creating thread's)
    uint64_t m_vdp1NxAllocationLimit = 0; // SetVdp1NxAllocationLimitForTest
    std::function<bool()> m_syncSubmitGate;
    std::chrono::milliseconds m_fenceTimeout{10000};
    bool m_fenceWaitFailed = false; // sticky until the next AttachContext
    uint64_t m_syncRecordCalls = 0;
    std::function<void(const SyncSubmitOutcome &)> m_syncSubmitObserver;
};

} // namespace brimir::gpu::gl
