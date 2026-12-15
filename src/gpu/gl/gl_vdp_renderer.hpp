#pragma once

// The OpenGL VDP renderer (stage 2b): VDP2 on the GPU through the GL back half (Vdp2GlBackend), VDP1 in software,
// internal resolution 1x. An External renderer (VDP::UseExternalRenderer) as VulkanVDPRenderer is: the libretro core
// installs it (CoreWrapper::InstallGlRenderer) and attaches it to the frontend's context through GlOutput
// (src/libretro/libretro_gl.hpp) while that context's compute frame output is live (stage 2c).
//
// The API-neutral part (the front halves, the work queue, save states, scales, the order of the attach and of the
// detach) is GpuVdpRendererCore; this class implements its back-half hooks for GL, an API that executes work when it is
// issued (the core's duties for one): RecordPendingFrame is the submit and reports it at once (Submitted), and
// RecordedFrameDropped is never called.
// - VDP1 stays in software: AttachContext sets Vdp1Mode::Software before the attach, so the VDP1 hooks are reached only
//   by Vdp1DestroyBackend (no VDP1 back half) and Vdp1NxScale (0); Vdp1CreateBackend answers Failed.
// - 1x only: the attach caps the internal resolution at 1, and an internal resolution change to another one is
//   refused (logged; the renderer stays at 1x, attached). There are no N x sprite images.
//
// The GL table: the back half keeps its own copy of AttachContext's `gl` and makes every GL call through it, so the
// caller's table need not outlive the call. GL is called by AttachContext, DetachContext and RecordPendingFrame while
// attached, and by the destructor while attached: each needs that table's context current, except the destructor (and
// the back half destroyed by a re-attach), which without that context current forgets the back half's objects
// (logged once). AbandonContext makes no GL call; neither does SetInternalScale (1x only).
// rules and duties: gpu/common/gpu_vdp_renderer_core.hpp

#include "gl_functions.hpp"
#include "vdp2_gl_backend.hpp"

#include "gpu/common/gpu_vdp_renderer_core.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace brimir::gpu::gl {

class GlVDPRenderer final : public GpuVdpRendererCore {
public:
    GlVDPRenderer(ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &vdp2DebugRenderOptions,
                  const ymir::vdp::config::VDP2AccessPatternsConfig &vdp2AccessPatternsConfig);
    ~GlVDPRenderer() override;

    // -------------------------------------------------------------------------
    // Context

    // The core's attach (GpuVdpRendererCore::AttachBackHalves) with the back half on the current context (`gl`'s):
    // VDP1 mode Software, internal resolution 1x. `frameContexts` as the core takes it (one arena serves them all).
    // The next frame uploads all of VRAM and CRAM and starts from a cleared composite. When already attached the old
    // back half is destroyed first: its objects are deleted if its own context is current, else forgotten (logged).
    // On a new context (a context loss without context_destroy) AbandonContext() first is required, not a matter of
    // order: the new context may have the lost one's handle value, and the handle check would then delete the old
    // names on it, which are the new context's objects (GlOutput::ContextReset, src/libretro/libretro_gl.cpp, abandons
    // first). False, with the back half's failure in `error` (logged too), when the back half cannot be created:
    // Attached() is false then.
    bool AttachContext(const GlFunctions &gl, uint32_t frameContexts, std::string &error);
    // The core's detach (GpuVdpRendererCore::DetachBackHalves): drops the pending frame and deletes the GL objects (the
    // context is current).
    void DetachContext(bool discardState = false);
    // The context is lost: forgets the back half without any GL call (the core's AbandonGpuState, then the back half's
    // Abandon). Attached() is false afterwards.
    void AbandonContext();

    // Replays the pending frame (see Vdp2GlBackend::Record) and consumes it, then reports the work as submitted
    // (Submitted): GL has it, and it cannot be taken back. When recording fails, the next frame uploads everything
    // again. Returns false when there was nothing to record or recording failed.
    bool RecordPendingFrame(uint32_t context);

    // The persistent composite (0 while detached): the frame size FrameReady reports, pitch HRes.
    GLuint CompositeBuffer() const;

    // Where the back half logs information rather than failures (its upload path, with its first Record): SetLog's
    // sink when unset. Kept across attaches.
    void SetInfoLog(std::function<void(const std::string &)> log);

    // The back half, for tests (nullptr while detached).
    Vdp2GlBackend *Backend() { return m_backend.get(); }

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

    std::unique_ptr<Vdp2GlBackend> m_backend;
    std::function<void(const std::string &)> m_infoLog;
    // AttachContext's, for the create hook: set for its duration
    const GlFunctions *m_attachGl = nullptr;
    std::string m_attachError; // the create hook's failure, for AttachContext
};

} // namespace brimir::gpu::gl
