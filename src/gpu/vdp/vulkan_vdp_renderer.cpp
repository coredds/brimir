#include "vulkan_vdp_renderer.hpp"

#include "gpu/vdp2/vdp2_bindings.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <type_traits>

namespace brimir::gpu {

using namespace ymir;
using namespace ymir::vdp;

namespace {

// GpuFence holds a VkFence: its pointer bits (64-bit builds), else its value (32-bit builds: a uint64_t handle).
template <typename Handle>
GpuFence ToGpuFence(Handle fence) {
    if constexpr (std::is_pointer_v<Handle>) {
        return static_cast<GpuFence>(reinterpret_cast<std::uintptr_t>(fence));
    } else {
        return static_cast<GpuFence>(fence);
    }
}

template <typename Handle>
Handle FromGpuFence(GpuFence fence) {
    if constexpr (std::is_pointer_v<Handle>) {
        return reinterpret_cast<Handle>(static_cast<std::uintptr_t>(fence));
    } else {
        return static_cast<Handle>(fence);
    }
}

// Sets the command buffer being recorded for the scope, then restores the previous one.
class CommandBufferScope {
public:
    CommandBufferScope(VkCommandBuffer &slot, VkCommandBuffer cmd) : m_slot(slot), m_previous(slot) { m_slot = cmd; }
    ~CommandBufferScope() { m_slot = m_previous; }
    CommandBufferScope(const CommandBufferScope &) = delete;
    CommandBufferScope &operator=(const CommandBufferScope &) = delete;

private:
    VkCommandBuffer &m_slot;
    VkCommandBuffer m_previous;
};

} // namespace

VulkanVDPRenderer::VulkanVDPRenderer(VDPState &state, config::VDP2DebugRender &vdp2DebugRenderOptions,
                                     const config::VDP2AccessPatternsConfig &vdp2AccessPatternsConfig)
    : GpuVdpRendererCore(state, vdp2DebugRenderOptions, vdp2AccessPatternsConfig) {}

VulkanVDPRenderer::~VulkanVDPRenderer() {
    // The owner waited for the device (or abandoned it) before destroying the renderer.
    DestroyGpuVdp1();
}

// -----------------------------------------------------------------------------
// Device

void VulkanVDPRenderer::AttachDevice(VulkanDevice &device, uint32_t frameContexts, uint32_t maxScale) {
    if (m_backend) {
        LeaveGpuVdp1(true);
    }
    m_backend.reset();
    // The requested scale (capped), else the previous effective one, else 1: the back half tries them in that order,
    // each allocated directly (failures logged by it).
    const uint32_t cap = std::clamp<uint32_t>(maxScale, 1, vdp2::kMaxRenderScale);
    uint32_t wanted = std::min(RequestedInternalScale(), cap);
    const uint32_t previous = std::min(InternalScale(), cap);
    const bool gpuVdp1 = RequestedVdp1Mode() == Vdp1Mode::Gpu;
    // Gpu VDP1 mode: one more upload context, the sync submits'
    const uint32_t contexts = frameContexts + (gpuVdp1 ? 1u : 0u);
    for (;;) {
        auto backend = std::make_unique<vdp2::Vdp2VulkanBackend>(device, contexts, wanted, m_scaleAllocationLimit,
                                                                 LogSink(), previous < wanted ? previous : 1);
        if (!backend->Ok()) {
            return;
        }
        SetEffectiveInternalScale(backend->Scale());
        m_backend = std::move(backend);
        SetFrameContexts(frameContexts);
        // A new back half has none of the state: everything is uploaded with the next frame, and its composite starts
        // cleared (Vdp2VulkanBackend clears it on first use).
        ResetVdp2Front();
        VkResult failure = VK_SUCCESS;
        if (!gpuVdp1 || EnterGpuVdp1(device, contexts, failure)) {
            break;
        }
        // Only a GPU short of memory tries a lower internal resolution; any other failure keeps this one with VDP1 in
        // software
        const bool outOfMemory = failure == VK_ERROR_OUT_OF_DEVICE_MEMORY || failure == VK_ERROR_OUT_OF_HOST_MEMORY;
        if (InternalScale() <= 1 || !outOfMemory) {
            Log("VDP1 on the GPU unavailable; VDP1 stays in software");
            break;
        }
        // The VDP1 back half did not fit next to this internal resolution's resources (a GPU short of memory): a lower
        // internal resolution, so VDP1 stays on the GPU (nothing was recorded with this back half yet)
        Log("VDP1 on the GPU unavailable at " + std::to_string(InternalScale()) + "x; trying " +
            std::to_string(InternalScale() - 1) + "x");
        wanted = InternalScale() - 1;
        m_backend.reset();
    }
    if (InternalScale() != RequestedInternalScale()) {
        Log("VDP2 internal resolution: requested " + std::to_string(RequestedInternalScale()) + "x, using " +
            std::to_string(InternalScale()) + "x");
    }
}

void VulkanVDPRenderer::DetachDevice(bool discardState) {
    LeaveGpuVdp1(!discardState);
    ResetVdp2Front();
    m_backend.reset();
}

bool VulkanVDPRenderer::EnsureFrameContexts(uint32_t frameContexts) {
    if (!m_backend) {
        return false;
    }
    // The sync context moves up with the caller's count (its work has always completed and been merged: every sync
    // waits).
    const uint32_t extra = GpuVdp1() ? 1u : 0u;
    m_backend->EnsureContexts(frameContexts + extra);
    if (m_vdp1Backend) {
        m_vdp1Backend->EnsureContexts(frameContexts + extra);
    }
    GrowFrameContexts(frameContexts);
    return true;
}

void VulkanVDPRenderer::AbandonDevice() {
    AbandonGpuState();
    // No Vulkan call: the objects are leaked (their device may be gone).
    (void)m_vdp1Backend.release();
    (void)m_passProfile.release();
    if (m_backend) {
        m_backend->SetPassProfile(nullptr);
    }
    m_device = nullptr;
    (void)m_backend.release();
}

bool VulkanVDPRenderer::RecordPendingFrame(uint32_t context, VkCommandBuffer cmd) {
    CommandBufferScope scope(m_cmd, cmd);
    return RecordPending(context);
}

bool VulkanVDPRenderer::RecordPendingVdp1Work(uint32_t context, VkCommandBuffer cmd) {
    CommandBufferScope scope(m_cmd, cmd);
    return RecordPendingVdp1(context);
}

void VulkanVDPRenderer::FrameSubmitted(uint32_t context, VkFence fence) {
    Submitted(context, ToGpuFence(fence));
}

VkBuffer VulkanVDPRenderer::CompositeBuffer() const {
    return m_backend ? m_backend->CompositeBuffer() : VK_NULL_HANDLE;
}

void VulkanVDPRenderer::SetVdp1NxAllocationLimitForTest(VkDeviceSize bytes) {
    m_vdp1NxAllocationLimit = bytes;
    if (m_vdp1Backend) {
        m_vdp1Backend->SetNxAllocationLimitForTest(bytes);
    }
}

void VulkanVDPRenderer::SetVdp1OverwritePath(bool enabled) {
    m_vdp1OverwritePath = enabled;
    if (m_vdp1Backend) {
        m_vdp1Backend->SetNxOverwritePath(enabled);
    }
}

void VulkanVDPRenderer::SetScaleAllocationLimitForTest(VkDeviceSize bytes) {
    m_scaleAllocationLimit = bytes;
    if (m_backend) {
        m_backend->SetScaleAllocationLimitForTest(bytes);
    }
}

// -----------------------------------------------------------------------------
// Gpu VDP1 mode

bool VulkanVDPRenderer::EnterGpuVdp1(VulkanDevice &device, uint32_t contexts, VkResult &failure) {
    if (m_vdp1FailureForTest != VK_SUCCESS) {
        failure = m_vdp1FailureForTest;
        return false;
    }
    auto backend = std::make_unique<vdp1::Vdp1VulkanBackend>(device, contexts, m_backend->SpriteFBBuffer());
    if (!backend->Ok()) {
        failure = backend->Result();
        return false;
    }
    backend->SetLog([this](const std::string &text) {
        if (!m_readbackMemoryLogged) { // once per renderer, not per back half
            m_readbackMemoryLogged = true;
            Log(text);
        }
    });
    m_device = &device;
    m_vdp1Backend = std::move(backend);
    m_backend->SetSpriteFBExternal(true);
    if (PassProfileProbe) {
        auto profile = std::make_unique<GpuPassProfile>(device);
        if (profile->Ok()) {
            m_passProfile = std::move(profile);
            m_vdp1Backend->SetPassProfile(m_passProfile.get());
            m_backend->SetPassProfile(m_passProfile.get());
        } else {
            Log("GPU pass profile: no timestamps on this queue");
        }
    }
    // Only stored by the back half (used from the N x surface on, which BeginGpuVdp1 sets up)
    m_vdp1Backend->SetNxAllocationLimitForTest(m_vdp1NxAllocationLimit);
    m_vdp1Backend->SetNxOverwritePath(m_vdp1OverwritePath);
    BeginGpuVdp1(contexts);
    return true;
}

// -----------------------------------------------------------------------------
// GpuVdpRendererCore hooks: VDP2

bool VulkanVDPRenderer::Vdp2Attached() const {
    return m_backend != nullptr;
}

bool VulkanVDPRenderer::Vdp2Ok() const {
    return m_backend != nullptr && m_backend->Ok();
}

uint32_t VulkanVDPRenderer::Vdp2Scale() const {
    return m_backend->Scale();
}

bool VulkanVDPRenderer::Vdp2Record(const vdp2::Vdp2FrameRecord &frame, uint32_t context) {
    assert(m_cmd != VK_NULL_HANDLE);
    return m_backend->Record(frame, context, m_cmd);
}

bool VulkanVDPRenderer::Vdp2SetScale(uint32_t n) {
    return m_backend->SetScale(n);
}

void VulkanVDPRenderer::Vdp2ReleaseSpriteSurfaceNx() {
    m_backend->SetSpriteSurfaceNx(VK_NULL_HANDLE);
}

bool VulkanVDPRenderer::Vdp2ShowSpriteSurfaceNx(bool show) {
    const VkBuffer surface = show ? m_vdp1Backend->NxSurfaceBuffer() : VK_NULL_HANDLE;
    if (m_backend->SpriteSurfaceNx() == surface) {
        return true;
    }
    return m_backend->SetSpriteSurfaceNx(surface);
}

bool VulkanVDPRenderer::Vdp2ShowsNxSprites() const {
    return m_backend->SpriteSurfaceNx() != VK_NULL_HANDLE;
}

// -----------------------------------------------------------------------------
// GpuVdpRendererCore hooks: VDP1 (only in Gpu mode: the back half exists)

bool VulkanVDPRenderer::Vdp1BeginContext(uint32_t context) {
    if (!m_vdp1Backend->BeginContext(context)) {
        return false;
    }
    if (m_passProfile) {
        m_passProfile->Begin(context);
    }
    return true;
}

bool VulkanVDPRenderer::Vdp1RecordOps(const vdp1::Vdp1OpList &ops, uint32_t context) {
    assert(m_cmd != VK_NULL_HANDLE);
    const vdp1::Vdp1Segment all{0, static_cast<uint32_t>(ops.ops.size())};
    return m_vdp1Backend->Record(ops, all, context, m_cmd);
}

bool VulkanVDPRenderer::Vdp1RecordFbramUpload(std::span<const uint8_t> fbram, uint32_t sliceMask, uint32_t context) {
    assert(m_cmd != VK_NULL_HANDLE);
    return m_vdp1Backend->RecordFbramUpload(fbram, sliceMask, context, m_cmd);
}

bool VulkanVDPRenderer::Vdp1RecordReadback(uint32_t context, uint32_t sliceMask) {
    assert(m_cmd != VK_NULL_HANDLE);
    return m_vdp1Backend->RecordReadback(context, sliceMask, m_cmd);
}

const uint8_t *VulkanVDPRenderer::Vdp1ReadbackData(uint32_t context, uint32_t slice) const {
    return m_vdp1Backend->ReadbackData(context, slice);
}

bool VulkanVDPRenderer::Vdp1NxWorkPending() const {
    return m_vdp1Backend->HasPendingWork();
}

bool VulkanVDPRenderer::Vdp1RecordNxWork(uint32_t context) {
    assert(m_cmd != VK_NULL_HANDLE);
    return m_vdp1Backend->RecordPendingWork(context, m_cmd);
}

uint32_t VulkanVDPRenderer::Vdp1NxScale() const {
    return m_vdp1Backend ? m_vdp1Backend->NxScale() : 0;
}

bool VulkanVDPRenderer::Vdp1SetNxScale(uint32_t scale) {
    return m_vdp1Backend->SetNxScale(scale);
}

std::string VulkanVDPRenderer::Vdp1NxFailureName() const {
    return vk_util::ResultName(m_vdp1Backend->NxFailure());
}

uint64_t VulkanVDPRenderer::Vdp1NxMemoryBytes() const {
    return m_vdp1Backend->NxMemoryBytes();
}

bool VulkanVDPRenderer::Vdp1EnableTimestamps() {
    return m_vdp1Backend->EnableTimestamps();
}

double VulkanVDPRenderer::Vdp1TakeGpuSeconds() {
    return m_vdp1Backend->TakeGpuSeconds();
}

void VulkanVDPRenderer::Vdp1DestroyBackend() {
    if (m_backend) {
        m_backend->SetSpriteSurfaceNx(VK_NULL_HANDLE); // the N x surface dies with the VDP1 back half
        m_backend->SetPassProfile(nullptr);
    }
    m_vdp1Backend.reset();
    m_passProfile.reset();
    m_device = nullptr;
    if (m_backend) {
        m_backend->SetSpriteFBExternal(false);
    }
}

// -----------------------------------------------------------------------------
// GpuVdpRendererCore hooks: both halves

GpuVdpRendererCore::NxRecordStats VulkanVDPRenderer::CollectNxRecordStats(bool frameRecorded) const {
    NxRecordStats stats{};
    if (frameRecorded && m_backend) {
        stats.spritePasses = m_backend->LastRecordStatsForTest().nxSpritePasses;
    }
    if (m_vdp1Backend && m_vdp1Backend->NxScale() != 0) {
        const auto &s = m_vdp1Backend->StatsForTest();
        stats.vdp1Passes = s.nxSubBatches + s.nxErases + s.nxFbWriteRuns + s.nxRebuilds;
    }
    return stats;
}

void VulkanVDPRenderer::BackendsFrameDropped(bool vdp2FrameRecorded) {
    if (m_backend && vdp2FrameRecorded) {
        m_backend->FrameDropped();
    }
    if (m_vdp1Backend) {
        m_vdp1Backend->FrameDropped();
    }
    if (m_passProfile) {
        m_passProfile->Dropped();
    }
}

SyncSubmitOutcome VulkanVDPRenderer::SubmitSync(const std::function<bool()> &record) {
    if (!m_syncSubmit) {
        return {SyncSubmitResult::NotIssued}; // refused: no sync submits
    }
    const bool completed = m_syncSubmit([&](VkCommandBuffer cmd) {
        CommandBufferScope scope(m_cmd, cmd);
        return record();
    });
    // Never IssuedIncomplete: a submit whose wait failed is false too (a lost device, whose work is gone anyway)
    return {completed ? SyncSubmitResult::Completed : SyncSubmitResult::NotIssued};
}

bool VulkanVDPRenderer::FenceSignaled(GpuFence fence) {
    return m_device->Table().vkGetFenceStatus(m_device->Device(), FromGpuFence<VkFence>(fence)) == VK_SUCCESS;
}

bool VulkanVDPRenderer::WaitFence(GpuFence fence) {
    return vk_util::WaitForFence(*m_device, FromGpuFence<VkFence>(fence)) == VK_SUCCESS; // polled, then blocking
}

void VulkanVDPRenderer::BackendLogChanged() {
    if (m_backend) {
        m_backend->SetLog(LogSink());
    }
}

void VulkanVDPRenderer::ReportPassProfile() {
    if (!m_passProfile) {
        return;
    }
    const auto micros = m_passProfile->Take();
    std::string line = "GPU passes:";
    char value[32];
    for (uint32_t i = GpuPassProfile::kBoundary + 1; i < GpuPassProfile::kLabelCount; ++i) {
        std::snprintf(value, sizeof(value), " %.1f", micros[i]);
        line += std::string(" ") + GpuPassProfile::Name(static_cast<GpuPassProfile::Label>(i)) + value;
    }
    line += " overflow " + std::to_string(m_passProfile->TakeOverflow());
    PassProfileProbe(line);
}

} // namespace brimir::gpu
