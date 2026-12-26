#pragma once

// The Vulkan VDP renderer: VDP2 on the GPU (stage 1), VDP1 in software or on the GPU (stage 2). Installed with
// VDP::UseExternalRenderer (type External).
//
// - VDP2 runs in the front half (Vdp2FrontEnd, CPU, always) and, while a device is attached, the back half
//   (Vdp2VulkanBackend). Each frame is recorded by the front half; the caller replays it into its command buffer with
//   RecordPendingFrame and presents CompositeBuffer(). Without a device the front half still runs (VDPState stays
//   current) and its frames are dropped at VDP2EndFrame.
// - VDP1 has two modes (Vdp1Mode; SetVdp1Mode, applied at AttachDevice):
//   - Software (the stage 1 path, and always while detached): VDP1 runs in an inner SoftwareVDPRenderer (the software
//     VDP1 backend), which gets the VDP1 calls, resolution changes, resets, save-state calls and enhancements
//     (docs/ymir-hw-renderer-notes/stage1-hybrid-renderer.md section 1.2). Its threaded VDP2 is never enabled; VDP1
//     threading follows EnableThreadedVDP1. Its callbacks stay empty: this renderer fires Callbacks itself. The display
//     framebuffer's sprite slices (main; alt with deinterlacing in double density; mesh with transparent meshes) are
//     copied into the frame record at the frame's first VDP2 line, after the framebuffer is synchronized when VDP1
//     erased it without a swap since the last capture (section 1.5).
//   - Gpu (while attached): the VDP1 front half (Vdp1FrontEnd, emulator thread) turns the VDP1 calls into op lists and
//     the VDP1 back half (Vdp1VulkanBackend) replays them into the VDP2 back half's sprite framebuffer, which is the
//     GPU FBRAM (no sprite slices; stage2-vdp1-research.md sections 2.3 and 5). The ops before a VDP2 frame's end are
//     replayed before that frame's VDP2 work and the ops after it (the BlankingAndSync display erase) after it, in the
//     same command buffer; RecordPendingVdp1Work replays pending ops without a frame. Entering Gpu mode uploads the
//     CPU's FBRAM (VDPState main, the inner renderer's alt and mesh); leaving it (DetachDevice) syncs the GPU into
//     VDPState and the inner renderer (main, alt, mesh, doubleV).
//
// The API-neutral part (the front halves, the work queue, the CPU shadow, save states, scales, and the order of the
// attach, with its internal resolution fallback, and of the detach) is GpuVdpRendererCore; this class implements its
// back-half hooks with the Vulkan back halves.
// rules 1-8: gpu/common/gpu_vdp_renderer_core.hpp

#include "gpu/common/gpu_vdp_renderer_core.hpp"
#include "gpu/vdp1/vdp1_vulkan_backend.hpp"
#include "gpu/vdp2/vdp2_vulkan_backend.hpp"
#include "gpu/vk_device.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace brimir::gpu {

class VulkanVDPRenderer final : public GpuVdpRendererCore {
public:
    VulkanVDPRenderer(ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &vdp2DebugRenderOptions,
                      const ymir::vdp::config::VDP2AccessPatternsConfig &vdp2AccessPatternsConfig);
    ~VulkanVDPRenderer() override;

    // -------------------------------------------------------------------------
    // Device

    // The core's attach (GpuVdpRendererCore::AttachBackHalves) with the back halves on `device`. It creates the back
    // half (frameContexts upload contexts, see Vdp2VulkanBackend) at the requested internal resolution
    // (RequestedInternalScale, at most maxScale: what the caller can present), allocated for it directly. When that
    // cannot be allocated it tries the previous effective scale (if lower), then 1, each allocated directly (never 1
    // then another), and logs the effective one; the request is kept (the next attach tries it again). The next frame
    // uploads all of VRAM and CRAM and starts from a cleared composite. Attached() is false if the back half failed.
    // When already attached, Gpu VDP1 mode is left first (with a sync, as DetachDevice) and the old back half is
    // destroyed immediately: Vulkan objects in use cannot be destroyed, so the caller must have waited for the device
    // to be idle first (as for DetachDevice).
    // With Vdp1Mode::Gpu requested it also creates the VDP1 back half (one more upload context, the sync submits')
    // and enters Gpu mode, uploading the CPU's FBRAM with the next command buffer. While the VDP1 back half is out of
    // memory (VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY) both back halves are created again one
    // internal resolution lower; at 1, or after any other failure, VDP1 stays in software.
    void AttachDevice(VulkanDevice &device, uint32_t frameContexts, uint32_t maxScale = 4);
    // The core's detach (GpuVdpRendererCore::DetachBackHalves): drops the pending frame and destroys the GPU
    // resources. The caller has waited for the device to be idle. In Gpu VDP1 mode the pending VDP1 ops are replayed
    // and FBRAM is read back first (a sync submit, see SetSyncSubmit, on the still valid device), so VDP1 continues in
    // software from the GPU's framebuffers. With `discardState` (the emulation state is being thrown away, as when the
    // content is unloaded) there is no sync submit: VDP1 continues from the shadow as of the last merge, and nothing
    // is logged about it.
    void DetachDevice(bool discardState = false);
    // Grows the back half's frame contexts to at least `frameContexts` in place (a larger sync index mask): the
    // composite (the other field when weaving), the GPU copies of VRAM/CRAM and the pending frame are kept. The work of
    // every context whose index changes meaning must have completed. False when detached, or when the core could not
    // complete the sync context (GpuVdpRendererCore::GrowFrameContexts).
    bool EnsureFrameContexts(uint32_t frameContexts);
    // Forgets the back half without any Vulkan call (its device may already be gone): leaks its objects. In Gpu VDP1
    // mode VDP1 continues in software from the CPU shadow (rule 8, gpu/common/gpu_vdp_renderer_core.hpp).
    void AbandonDevice();

    // The back half, for tests (nullptr while detached).
    vdp2::Vdp2VulkanBackend *Backend() { return m_backend.get(); }

    // Replays the pending frame into cmd (see Vdp2VulkanBackend::Record) and consumes it. When recording fails, the
    // next frame uploads everything again. Returns false when there was nothing to record or recording failed.
    // In Gpu VDP1 mode it also replays the pending VDP1 ops (whether or not a frame is pending): those before the
    // frame's end first, then the frame, then the ops after it (RecordedVdp1Work says whether any were recorded).
    bool RecordPendingFrame(uint32_t context, VkCommandBuffer cmd);
    // The command buffer of the last RecordPendingFrame or RecordPendingVdp1Work for `context` was submitted; `fence`
    // signals its completion (VK_NULL_HANDLE: it has already completed). The caller must call this for every such
    // command buffer it submits (Gpu VDP1 mode: it commits the command buffer's readbacks, rule 2). The fence must stay
    // valid, and not be reset, until the context's next Vdp1BeginContext or OwnWorkCompleted
    // (GpuVdpRendererCore::Submitted). The next record call with `context` polls the fence first, and waits for it if
    // it has not signaled; only then does it begin the context. If that wait fails the call records nothing (false,
    // and RecordedVdp1Work() is false) and the fence is still the renderer's: it must not be reset then either.
    void FrameSubmitted(uint32_t context, VkFence fence);

    // Gpu VDP1 mode: the caller's sync submit (rules 4, 5 and 8 of gpu/common/gpu_vdp_renderer_core.hpp). `submit`
    // begins a command buffer of its own (a pool and fence of its own; the renderer records into its sync context),
    // calls `record` (false: nothing to submit, end it without submitting), submits it under the queue lock and waits
    // for its fence. It returns true only when the command buffer was submitted and has completed. It refuses (false)
    // where GPU work is not allowed (outside retro_run and the context callbacks). Kept across AttachDevice. Unset: no
    // sync submits (a read or save that needs newer GPU data gets the CPU's older copy, logged).
    using SyncRecord = std::function<bool(VkCommandBuffer)>;
    void SetSyncSubmit(std::function<bool(const SyncRecord &record)> submit) { m_syncSubmit = std::move(submit); }

    // Gpu mode: replays the pending VDP1 ops into cmd without a VDP2 frame (the ops-only submit; with a frame pending,
    // only the ops before its end). False when nothing was recorded or recording failed (the ops stay pending).
    bool RecordPendingVdp1Work(uint32_t context, VkCommandBuffer cmd);
    // Test hook: the VDP1 crack fill's next command number (Vdp1VulkanBackend::SetCoverIdForTest; attached only).
    void SetVdp1CoverIdForTest(uint32_t next) { m_vdp1Backend->SetCoverIdForTest(next); }
    // Test hook: the VDP1 back half's N x resources fail to allocate above `bytes` (0: no limit), kept across attaches.
    void SetVdp1NxAllocationLimitForTest(VkDeviceSize bytes);
    // The VDP1 back half's overwrite-class fast path at N x (Vdp1VulkanBackend::SetNxOverwritePath; on by default),
    // kept across back halves. Diagnostics and tests (BRIMIR_VDP1_NX_OVERWRITE=0).
    void SetVdp1OverwritePath(bool enabled);
    // Test hook: the VDP1 back half "fails" with this result at the next attaches (VK_SUCCESS: no failure).
    void SetVdp1BackendFailureForTest(VkResult result) { m_vdp1FailureForTest = result; }

    // The VDP1 back half (nullptr unless GpuVdp1()), for tests.
    vdp1::Vdp1VulkanBackend *Vdp1Backend() { return m_vdp1Backend.get(); }
    // The persistent composite (VK_NULL_HANDLE while detached): InternalScale() x the frame size FrameReady reports,
    // pitch InternalScale() * HRes.
    VkBuffer CompositeBuffer() const;

    // Test hook: every back half this renderer creates (and SetInternalScale) fails to allocate the resources of an
    // internal resolution that need more than `bytes` (0: no limit), as
    // Vdp2VulkanBackend::SetScaleAllocationLimitForTest.
    void SetScaleAllocationLimitForTest(VkDeviceSize bytes);

private:
    // Vdp1CreateBackend's work. False (failure: the VDP1 back half's VkResult) when the back half cannot be created.
    bool EnterGpuVdp1(VulkanDevice &device, uint32_t contexts, VkResult &failure);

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

    std::unique_ptr<vdp2::Vdp2VulkanBackend> m_backend;
    std::unique_ptr<vdp1::Vdp1VulkanBackend> m_vdp1Backend;
    std::unique_ptr<GpuPassProfile> m_passProfile; // PassProfileProbe, with the VDP1 back half
    VulkanDevice *m_device = nullptr;       // the VDP1 back half's (the fences'): set while it exists
    VulkanDevice *m_attachDevice = nullptr; // AttachDevice's, for the create hooks: set for its duration
    std::function<bool(const SyncRecord &record)> m_syncSubmit;
    VkDeviceSize m_vdp1NxAllocationLimit = 0;
    bool m_vdp1OverwritePath = true;
    VkResult m_vdp1FailureForTest = VK_SUCCESS;
    VkDeviceSize m_scaleAllocationLimit = 0;
    bool m_readbackMemoryLogged = false;     // the VDP1 back half's readback memory choice (its only log line)
    // The command buffer being recorded: set for the duration of RecordPendingFrame, RecordPendingVdp1Work and the
    // SubmitSync lambda (the record hooks record into it)
    VkCommandBuffer m_cmd = VK_NULL_HANDLE;
};

} // namespace brimir::gpu
