// SceneGpu on a Vulkan device (scene_gpu.hpp VulkanSceneGpu), and the harness's Vulkan helpers (vdp2_scene.hpp
// ReadbackBuffer, InstallSyncSubmit).

#include "scene_gpu.hpp"

#include "gpu_test_device.hpp"
#include "vdp2_scene.hpp"

#include <gpu/vdp/vulkan_vdp_renderer.hpp>
#include <gpu/vdp1/vdp1_hw_params.hpp>
#include <gpu/vdp2/vdp2_bindings.hpp>
#include <gpu/vk_util.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

namespace brimir::test {

namespace {

// The harness's fence wait: vk_util::WaitForFence (a bounded, yielding poll, then a blocking wait), bounded overall:
// a device that never finishes fails the scene with this error instead of hanging the test run. The bound is 60 s on
// a GPU and 600 s on a CPU device: on lavapipe, a submit of thousands of small VDP1 batches (fuzzer programs with tiny
// batch limits) takes over 60 s when several test processes share the CPU.
VkResult WaitBounded(gpu::VulkanDevice &device, VkFence fence) {
    const bool cpu = device.Properties().deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    const uint64_t seconds = cpu ? 600 : 60;
    const VkResult result = gpu::vk_util::WaitForFence(device, fence, 2000, seconds * 1'000'000'000ull);
    if (result == VK_TIMEOUT) {
        std::fprintf(stderr, "vdp2_scene: a submit did not complete within %llu s (VK_TIMEOUT)\n",
                     static_cast<unsigned long long>(seconds));
    }
    return result;
}
// One command pool, command buffer and fence, reused by every submit (each recorded, submitted and waited for with
// WaitBounded): the first submit of a newly allocated command buffer costs milliseconds on some drivers (about 2.5 ms
// on the RX 9060 XT on Windows, against 0.05 ms for a reused one).
class PolledSubmitter {
public:
    explicit PolledSubmitter(gpu::VulkanDevice &device)
        : m_device(device) {
        const auto &vk = device.Table();
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = device.QueueFamily();
        m_ok = vk.vkCreateCommandPool(device.Device(), &poolInfo, nullptr, &m_pool) == VK_SUCCESS;
        if (m_ok) {
            VkCommandBufferAllocateInfo allocInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            allocInfo.commandPool = m_pool;
            allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocInfo.commandBufferCount = 1;
            m_ok = vk.vkAllocateCommandBuffers(device.Device(), &allocInfo, &m_cmd) == VK_SUCCESS;
        }
        if (m_ok) {
            const VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            m_ok = vk.vkCreateFence(device.Device(), &fenceInfo, nullptr, &m_fence) == VK_SUCCESS;
        }
    }
    ~PolledSubmitter() {
        const auto &vk = m_device.Table();
        vk.vkDestroyFence(m_device.Device(), m_fence, nullptr);
        vk.vkDestroyCommandPool(m_device.Device(), m_pool, nullptr); // frees m_cmd
    }
    PolledSubmitter(const PolledSubmitter &) = delete;
    PolledSubmitter &operator=(const PolledSubmitter &) = delete;

    // vk_util::SubmitOneShot's contract: records, submits and waits.
    VkResult Submit(const std::function<void(VkCommandBuffer)> &record) {
        return SubmitIf([&](VkCommandBuffer cmd) {
            record(cmd);
            return true;
        });
    }
    // The same, but nothing is submitted when `record` returns false (VK_SUCCESS then).
    VkResult SubmitIf(const std::function<bool(VkCommandBuffer)> &record) {
        if (!m_ok) {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        const auto &vk = m_device.Table();
        VkResult result = vk.vkResetCommandBuffer(m_cmd, 0);
        if (result == VK_SUCCESS) {
            VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            result = vk.vkBeginCommandBuffer(m_cmd, &beginInfo);
        }
        bool recorded = false;
        if (result == VK_SUCCESS) {
            recorded = record(m_cmd);
            result = vk.vkEndCommandBuffer(m_cmd);
        }
        if (result != VK_SUCCESS || !recorded) {
            return result;
        }
        result = vk.vkResetFences(m_device.Device(), 1, &m_fence);
        if (result == VK_SUCCESS) {
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &m_cmd;
            result = m_device.Submit(submit, m_fence);
            if (result == VK_SUCCESS) {
                result = WaitBounded(m_device, m_fence);
            }
        }
        return result;
    }

private:
    gpu::VulkanDevice &m_device;
    VkCommandPool m_pool = VK_NULL_HANDLE;
    VkCommandBuffer m_cmd = VK_NULL_HANDLE;
    VkFence m_fence = VK_NULL_HANDLE;
    bool m_ok = false;
};

VkResult SubmitPolled(gpu::VulkanDevice &device, const std::function<void(VkCommandBuffer)> &record) {
    PolledSubmitter submitter(device);
    return submitter.Submit(record);
}

} // namespace

std::vector<uint32_t> ReadbackBuffer(gpu::VulkanDevice &device, VkBuffer buffer, uint32_t words) {
    namespace vu = gpu::vk_util;
    std::vector<uint32_t> out;
    vu::Buffer host;
    const VkDeviceSize bytes = VkDeviceSize{words} * sizeof(uint32_t);
    // Host-cached memory where there is some (uncached reads are slow)
    const auto create = [&](VkMemoryPropertyFlags extra) {
        return vu::CreateBuffer(device, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | extra,
                                host) == VK_SUCCESS;
    };
    if (words == 0 || (!create(VK_MEMORY_PROPERTY_HOST_CACHED_BIT) && !create(0))) {
        return out;
    }
    const VkResult result = SubmitPolled(device, [&](VkCommandBuffer cmd) {
        vu::GlobalBarrier(device, cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy region{0, 0, bytes};
        device.Table().vkCmdCopyBuffer(cmd, buffer, host.buffer, 1, &region);
        vu::GlobalBarrier(device, cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    });
    if (result == VK_SUCCESS && host.mapped != nullptr) {
        const auto *words32 = static_cast<const uint32_t *>(host.mapped);
        out.assign(words32, words32 + words);
    }
    vu::DestroyBuffer(device, host);
    return out;
}

void InstallSyncSubmit(gpu::VulkanVDPRenderer &renderer, gpu::VulkanDevice &device, SyncSubmitCounter *counter) {
    // One submitter for the renderer's lifetime (it holds the callback; the device must outlive the renderer)
    auto submitter = std::make_shared<PolledSubmitter>(device);
    renderer.SetSyncSubmit([submitter, counter](const gpu::VulkanVDPRenderer::SyncRecord &record) {
        if (counter != nullptr && !counter->allowed) {
            ++counter->refused;
            return false;
        }
        bool recorded = false;
        const VkResult result = submitter->SubmitIf([&](VkCommandBuffer cmd) {
            recorded = record(cmd);
            return recorded;
        });
        const bool ok = result == VK_SUCCESS && recorded;
        if (counter != nullptr && (ok || recorded)) {
            ++(ok ? counter->submits : counter->refused);
        }
        return ok;
    });
}

namespace {

// Records a command buffer and destroys it without submitting it.
bool RecordWithoutSubmit(gpu::VulkanDevice &device, const std::function<void(VkCommandBuffer)> &record) {
    const auto &vk = device.Table();
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.queueFamilyIndex = device.QueueFamily();
    VkCommandPool pool = VK_NULL_HANDLE;
    if (vk.vkCreateCommandPool(device.Device(), &poolInfo, nullptr, &pool) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferAllocateInfo allocInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocInfo.commandPool = pool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    bool ok = vk.vkAllocateCommandBuffers(device.Device(), &allocInfo, &cmd) == VK_SUCCESS;
    if (ok) {
        const VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        ok = vk.vkBeginCommandBuffer(cmd, &beginInfo) == VK_SUCCESS;
    }
    if (ok) {
        record(cmd);
        ok = vk.vkEndCommandBuffer(cmd) == VK_SUCCESS;
    }
    vk.vkDestroyCommandPool(device.Device(), pool, nullptr);
    return ok;
}

} // namespace

// What Attach prepares for one RenderBoth run: the frames' and checkpoints' submitter, the FBRAM and N x surface
// readback buffers, the timestamps and poison.
struct VulkanSceneGpu::Run {
    explicit Run(gpu::VulkanDevice &device)
        : device(device)
        , submitter(device) {}
    ~Run() {
        gpu::vk_util::DestroyBuffer(device, fbramHost);
        gpu::vk_util::DestroyBuffer(device, nxHost);
    }
    Run(const Run &) = delete;
    Run &operator=(const Run &) = delete;

    gpu::VulkanDevice &device;
    const RenderBothOptions *options = nullptr;
    PolledSubmitter submitter; // the frames' and checkpoints' submits
    // One host buffer for every ReadFbram of the run (checkpoints can come after every op of a scene), and one for
    // every ReadNxSurface (made again for another scale)
    gpu::vk_util::Buffer fbramHost;
    gpu::vk_util::Buffer nxHost;
    // Optional GPU timing: two timestamps per submitted frame.
    struct QueryPool {
        const VolkDeviceTable *table = nullptr;
        VkDevice device = VK_NULL_HANDLE;
        VkQueryPool pool = VK_NULL_HANDLE;
        ~QueryPool() {
            if (pool != VK_NULL_HANDLE) {
                table->vkDestroyQueryPool(device, pool, nullptr);
            }
        }
    } timestamps;
    double timestampPeriod = 0;
    bool poisonImages = false;
};

// SubmitUnwaited's command pool, command buffer and fence per context, as a frontend has them (VulkanOutput): each
// context's fence is waited for only before the context is reused, in WaitUnwaited, and before they are destroyed.
struct VulkanSceneGpu::Unwaited {
    struct Context {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        bool pending = false; // submitted, not waited for
    };

    explicit Unwaited(gpu::VulkanDevice &device)
        : device(device) {}
    ~Unwaited() {
        Wait(std::nullopt);
        const auto &t = device.Table();
        for (Context &c : contexts) {
            t.vkDestroyFence(device.Device(), c.fence, nullptr);
            t.vkDestroyCommandPool(device.Device(), c.pool, nullptr); // frees c.cmd
        }
    }
    Unwaited(const Unwaited &) = delete;
    Unwaited &operator=(const Unwaited &) = delete;

    // `context`'s objects, created at its first use (nullptr when that failed).
    Context *Get(uint32_t context) {
        const auto &t = device.Table();
        while (contexts.size() <= context) {
            Context &c = contexts.emplace_back();
            VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            poolInfo.queueFamilyIndex = device.QueueFamily();
            if (t.vkCreateCommandPool(device.Device(), &poolInfo, nullptr, &c.pool) != VK_SUCCESS) {
                c.pool = VK_NULL_HANDLE;
            }
            VkCommandBufferAllocateInfo allocInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            allocInfo.commandPool = c.pool;
            allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocInfo.commandBufferCount = 1;
            if (c.pool != VK_NULL_HANDLE &&
                t.vkAllocateCommandBuffers(device.Device(), &allocInfo, &c.cmd) != VK_SUCCESS) {
                c.cmd = VK_NULL_HANDLE;
            }
            const VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            if (t.vkCreateFence(device.Device(), &fenceInfo, nullptr, &c.fence) != VK_SUCCESS) {
                c.fence = VK_NULL_HANDLE;
            }
        }
        Context &c = contexts[context];
        return c.cmd != VK_NULL_HANDLE && c.fence != VK_NULL_HANDLE ? &c : nullptr;
    }

    void Wait(std::optional<uint32_t> context) {
        for (uint32_t i = 0; i < contexts.size(); ++i) {
            Context &c = contexts[i];
            if (c.pending && (!context || *context == i)) {
                device.Table().vkWaitForFences(device.Device(), 1, &c.fence, VK_TRUE, UINT64_MAX);
                c.pending = false;
            }
        }
    }

    gpu::VulkanDevice &device;
    std::vector<Context> contexts;
};

VulkanSceneGpu::VulkanSceneGpu(gpu::VulkanDevice &device)
    : m_device(&device) {}

VulkanSceneGpu::VulkanSceneGpu(std::unique_ptr<gpu::VulkanDevice> device)
    : m_ownedDevice(std::move(device))
    , m_device(m_ownedDevice.get()) {}

VulkanSceneGpu::~VulkanSceneGpu() = default;

bool VulkanSceneGpu::IsCpuDevice() const {
    return m_device->Properties().deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
}

uint32_t VulkanSceneGpu::MaxScale() const {
    return gpu::vdp2::kMaxRenderScale;
}

std::unique_ptr<gpu::GpuVdpRendererCore> VulkanSceneGpu::CreateRenderer(
    ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &debug,
    const ymir::vdp::config::VDP2AccessPatternsConfig &access) {
    return std::make_unique<gpu::VulkanVDPRenderer>(state, debug, access);
}

gpu::VulkanVDPRenderer &VulkanSceneGpu::Renderer(gpu::GpuVdpRendererCore &renderer) {
    return static_cast<gpu::VulkanVDPRenderer &>(renderer);
}

bool VulkanSceneGpu::Attach(gpu::GpuVdpRendererCore &renderer, const RenderBothOptions &options, std::string &error) {
    gpu::VulkanVDPRenderer &vulkan = Renderer(renderer);
    gpu::VulkanDevice &device = *m_device;
    m_run.reset();
    InstallSyncSubmit(vulkan, device, options.syncCounter);
    vulkan.AttachDevice(device, options.frameContexts);
    if (!vulkan.Attached()) {
        error = "AttachDevice failed";
        return false;
    }
    if (options.uploadBlockSize != 0) {
        vulkan.Backend()->ForceUploadBlockSizeForTest(options.uploadBlockSize);
    }
    auto run = std::make_unique<Run>(device);
    run->options = &options;
    // BRIMIR_VDP2_POISON=1 runs every scene with poisoned layer images (read-before-write check).
    const char *poison = std::getenv("BRIMIR_VDP2_POISON");
    run->poisonImages = options.poisonImages || (poison && std::string(poison) == "1");
    if (options.gpuMilliseconds != nullptr) {
        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(device.Physical(), &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(device.Physical(), &familyCount, families.data());
        if (device.QueueFamily() < familyCount && families[device.QueueFamily()].timestampValidBits != 0) {
            VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = 2;
            run->timestamps.table = &device.Table();
            run->timestamps.device = device.Device();
            if (device.Table().vkCreateQueryPool(device.Device(), &info, nullptr, &run->timestamps.pool) !=
                VK_SUCCESS) {
                run->timestamps.pool = VK_NULL_HANDLE;
            }
            run->timestampPeriod = device.Properties().limits.timestampPeriod;
        }
    }
    m_run = std::move(run);
    return true;
}

bool VulkanSceneGpu::RecordAndSubmit(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                                     std::string &error) {
    gpu::VulkanVDPRenderer &vulkan = Renderer(renderer);
    gpu::VulkanDevice &device = *m_device;
    Run &run = *m_run;
    const bool hasFrame = vulkan.HasPendingFrame();
    vulkan.Backend()->SetPoisonImagesForTest(run.poisonImages); // the back half may be new (re-attached)
    bool recorded = false;
    // The frame (with the VDP1 ops around it), or the VDP1 ops alone (no VDP2 frame ended: the ops-only submit)
    const auto record = [&](VkCommandBuffer cmd) {
        recorded = hasFrame ? vulkan.RecordPendingFrame(context, cmd) : vulkan.RecordPendingVdp1Work(context, cmd);
    };
    const VkResult submit = run.submitter.Submit([&](VkCommandBuffer cmd) {
        if (run.timestamps.pool != VK_NULL_HANDLE) {
            device.Table().vkCmdResetQueryPool(cmd, run.timestamps.pool, 0, 2);
            device.Table().vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, run.timestamps.pool, 0);
        }
        record(cmd);
        if (run.timestamps.pool != VK_NULL_HANDLE) {
            device.Table().vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, run.timestamps.pool, 1);
        }
    });
    if (submit != VK_SUCCESS || !recorded) {
        error = "frame " + std::to_string(frame) + ": recording or submission failed";
        return false;
    }
    vulkan.FrameSubmitted(context, VK_NULL_HANDLE); // completed (Submit waits)
    if (hasFrame && vulkan.Backend()->LastRecordStatsForTest().scale != vulkan.InternalScale()) {
        error = "frame " + std::to_string(frame) + " recorded at " +
                std::to_string(vulkan.Backend()->LastRecordStatsForTest().scale) + "x, expected " +
                std::to_string(vulkan.InternalScale()) + "x";
        return false;
    }
    if (run.timestamps.pool != VK_NULL_HANDLE) {
        uint64_t ticks[2] = {};
        if (device.Table().vkGetQueryPoolResults(device.Device(), run.timestamps.pool, 0, 2, sizeof(ticks), ticks,
                                                 sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) ==
            VK_SUCCESS) {
            run.options->gpuMilliseconds->push_back(static_cast<double>(ticks[1] - ticks[0]) * run.timestampPeriod *
                                                    1e-6);
        }
    }
    return true;
}

bool VulkanSceneGpu::RecordAndDrop(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                                   std::string &error) {
    gpu::VulkanVDPRenderer &vulkan = Renderer(renderer);
    const bool hasFrame = vulkan.HasPendingFrame();
    vulkan.Backend()->SetPoisonImagesForTest(m_run->poisonImages); // the back half may be new (re-attached)
    bool recorded = false;
    const auto record = [&](VkCommandBuffer cmd) {
        recorded = hasFrame ? vulkan.RecordPendingFrame(context, cmd) : vulkan.RecordPendingVdp1Work(context, cmd);
    };
    if (!RecordWithoutSubmit(*m_device, record) || !recorded) {
        error = "frame " + std::to_string(frame) + ": recording failed";
        return false;
    }
    vulkan.RecordedFrameDropped();
    return true;
}

bool VulkanSceneGpu::SubmitUnwaited(gpu::GpuVdpRendererCore &renderer, uint32_t frame, uint32_t context,
                                    std::string &error) {
    gpu::VulkanVDPRenderer &vulkan = Renderer(renderer);
    if (!m_unwaited) {
        m_unwaited = std::make_unique<Unwaited>(*m_device);
    }
    Unwaited::Context *c = m_unwaited->Get(context);
    if (c == nullptr) {
        error = "frame " + std::to_string(frame) + ": no command buffer or fence for context " + std::to_string(context);
        return false;
    }
    const auto &t = m_device->Table();
    const bool hasFrame = vulkan.HasPendingFrame();
    m_unwaited->Wait(context);
    t.vkResetCommandPool(m_device->Device(), c->pool, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    t.vkBeginCommandBuffer(c->cmd, &begin);
    const bool recorded =
        hasFrame ? vulkan.RecordPendingFrame(context, c->cmd) : vulkan.RecordPendingVdp1Work(context, c->cmd);
    t.vkEndCommandBuffer(c->cmd);
    if (!recorded && !vulkan.RecordedVdp1Work()) {
        error = "frame " + std::to_string(frame) + ": recording failed";
        return false;
    }
    t.vkResetFences(m_device->Device(), 1, &c->fence);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &c->cmd;
    if (m_device->Submit(submit, c->fence) != VK_SUCCESS) {
        vulkan.RecordedFrameDropped();
        error = "frame " + std::to_string(frame) + ": submission failed";
        return false;
    }
    vulkan.FrameSubmitted(context, c->fence);
    c->pending = true;
    return true;
}

void VulkanSceneGpu::WaitUnwaited(std::optional<uint32_t> context) {
    if (m_unwaited) {
        m_unwaited->Wait(context);
    }
}

void VulkanSceneGpu::Abandon(gpu::GpuVdpRendererCore &renderer) {
    Renderer(renderer).AbandonDevice();
    m_abandoned = true;
}

VkResult VulkanSceneGpu::Submit(const std::function<void(VkCommandBuffer)> &record) {
    return m_run->submitter.Submit(record);
}

uint32_t VulkanSceneGpu::BackHalfScale(gpu::GpuVdpRendererCore &renderer) {
    gpu::VulkanVDPRenderer &vulkan = Renderer(renderer);
    return vulkan.Backend() != nullptr ? vulkan.Backend()->Scale() : 0;
}

std::vector<uint32_t> VulkanSceneGpu::ReadComposite(gpu::GpuVdpRendererCore &renderer, uint32_t words) {
    return ReadbackBuffer(*m_device, Renderer(renderer).CompositeBuffer(), words);
}

std::vector<uint8_t> VulkanSceneGpu::ReadFbram(gpu::GpuVdpRendererCore &renderer) {
    namespace vu = gpu::vk_util;
    gpu::VulkanVDPRenderer &vulkan = Renderer(renderer);
    gpu::VulkanDevice &device = *m_device;
    std::vector<uint8_t> out;
    if (!m_run || vulkan.Backend() == nullptr) {
        return out;
    }
    Run &run = *m_run;
    constexpr VkDeviceSize kBytes = gpu::vdp1::kFbramBufferSize;
    // Host-cached memory where there is some (the CPU reads all of it at every checkpoint)
    const auto create = [&](VkMemoryPropertyFlags extra) {
        return vu::CreateBuffer(device, kBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | extra,
                                run.fbramHost) == VK_SUCCESS;
    };
    if (run.fbramHost.buffer == VK_NULL_HANDLE && !create(VK_MEMORY_PROPERTY_HOST_CACHED_BIT) && !create(0)) {
        return out;
    }
    const VkResult result = run.submitter.Submit([&](VkCommandBuffer cmd) {
        vu::GlobalBarrier(device, cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy region{0, 0, kBytes};
        device.Table().vkCmdCopyBuffer(cmd, vulkan.Backend()->SpriteFBBuffer(), run.fbramHost.buffer, 1, &region);
        vu::GlobalBarrier(device, cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    });
    if (result == VK_SUCCESS && run.fbramHost.mapped != nullptr) {
        const auto *bytes = static_cast<const uint8_t *>(run.fbramHost.mapped);
        out.assign(bytes, bytes + kBytes);
    }
    return out;
}

std::vector<uint8_t> VulkanSceneGpu::ReadNxSurface(gpu::GpuVdpRendererCore &renderer, uint32_t scale) {
    const auto *vdp1 = Renderer(renderer).Vdp1Backend();
    if (vdp1 == nullptr || scale < 2 || vdp1->NxScale() != scale) {
        return {};
    }
    return ReadNxBuffer(vdp1->NxSurfaceBuffer(), gpu::vdp1::Vdp1NxFbramBufferSize(scale));
}

std::vector<uint8_t> VulkanSceneGpu::ReadNxCover(gpu::GpuVdpRendererCore &renderer, uint32_t scale, uint32_t fb) {
    const auto *vdp1 = Renderer(renderer).Vdp1Backend();
    if (vdp1 == nullptr || !vdp1->CrackFill() || vdp1->NxScale() != scale) {
        return {};
    }
    return ReadNxBuffer(vdp1->CoverBuffer(fb), gpu::vdp1::Vdp1NxCoverBufferSize(scale));
}

std::vector<uint8_t> VulkanSceneGpu::ReadNxBuffer(VkBuffer buffer, VkDeviceSize bytes) {
    namespace vu = gpu::vk_util;
    gpu::VulkanDevice &device = *m_device;
    std::vector<uint8_t> out;
    if (!m_run) {
        return out;
    }
    Run &run = *m_run;
    if (run.nxHost.size != bytes) {
        vu::DestroyBuffer(device, run.nxHost);
        // Host-cached memory where there is some (the CPU reads all of it at every N x comparison)
        const auto create = [&](VkMemoryPropertyFlags extra) {
            return vu::CreateBuffer(device, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | extra,
                                    run.nxHost) == VK_SUCCESS;
        };
        if (!create(VK_MEMORY_PROPERTY_HOST_CACHED_BIT) && !create(0)) {
            return out;
        }
    }
    const VkResult result = run.submitter.Submit([&](VkCommandBuffer cmd) {
        vu::GlobalBarrier(device, cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy region{0, 0, bytes};
        device.Table().vkCmdCopyBuffer(cmd, buffer, run.nxHost.buffer, 1, &region);
        vu::GlobalBarrier(device, cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    });
    if (result == VK_SUCCESS && run.nxHost.mapped != nullptr) {
        const auto *mapped = static_cast<const uint8_t *>(run.nxHost.mapped);
        out.assign(mapped, mapped + bytes);
    }
    return out;
}

SceneNxStats VulkanSceneGpu::NxStats(gpu::GpuVdpRendererCore &renderer) {
    gpu::VulkanVDPRenderer &vulkan = Renderer(renderer);
    SceneNxStats stats;
    if (vulkan.Backend() != nullptr) {
        stats.vdp2NxComposes = vulkan.Backend()->LastRecordStatsForTest().nxComposes;
    }
    if (const auto *vdp1 = vulkan.Vdp1Backend(); vdp1 != nullptr) {
        // (no count of the unit offsets' fills: vdp1NxOffsetFills stays 0)
        const auto &s = vdp1->StatsForTest();
        stats.vdp1NxScale = vdp1->NxScale();
        stats.vdp1NxMemoryBytes = vdp1->NxMemoryBytes();
        stats.vdp1NxSurface = vdp1->NxSurfaceBuffer() != VK_NULL_HANDLE;
        stats.vdp1Batches = s.batches;
        stats.vdp1NxPasses = s.nxSubBatches + s.nxErases + s.nxFbWriteRuns + s.nxRebuilds;
        stats.vdp1NxSubBatches = s.nxSubBatches;
        stats.vdp1NxMaxSubBatchesPerBatch = s.nxMaxSubBatchesPerBatch;
        stats.vdp1CrackFills = s.crackFills;
        stats.pathTotals = vdp1->NxPathTotalsForTest();
    }
    return stats;
}

void VulkanSceneGpu::SetCoverId(gpu::GpuVdpRendererCore &renderer, uint32_t next) {
    Renderer(renderer).SetVdp1CoverIdForTest(next);
}

void VulkanSceneGpu::SetNxFaults(gpu::GpuVdpRendererCore &renderer, uint64_t vdp1NxBytes, bool failVdp2SpriteNx) {
    gpu::VulkanVDPRenderer &vulkan = Renderer(renderer);
    vulkan.SetVdp1NxAllocationLimitForTest(vdp1NxBytes);
    if (vulkan.Backend() != nullptr) {
        vulkan.Backend()->FailSpriteNxAllocationForTest(failVdp2SpriteNx);
    }
}

bool VulkanSceneGpu::Reattach(gpu::GpuVdpRendererCore &renderer, std::string &error,
                              const std::function<void()> &detached) {
    gpu::VulkanVDPRenderer &vulkan = Renderer(renderer);
    if (!m_run) {
        error = "Reattach outside a run";
        return false;
    }
    WaitUnwaited(std::nullopt); // as a frontend waits for its own submits before a detach
    vulkan.DetachDevice();
    if (detached) {
        detached();
    }
    vulkan.AttachDevice(*m_device, m_run->options->frameContexts);
    if (!vulkan.Attached()) {
        error = "AttachDevice failed";
        return false;
    }
    if (m_run->options->uploadBlockSize != 0) {
        vulkan.Backend()->ForceUploadBlockSizeForTest(m_run->options->uploadBlockSize);
    }
    return true;
}

void VulkanSceneGpu::Detach(gpu::GpuVdpRendererCore &renderer, SceneDetach how) {
    // At the end of a run the renderer keeps its back halves until it is destroyed (VulkanVDPRenderer's destructor),
    // as before the harness had SceneGpu: only the run's submitter and timestamps go then.
    if (how != SceneDetach::EndOfRun) {
        Renderer(renderer).DetachDevice(how == SceneDetach::Discard);
    }
    m_run.reset();
}

void VulkanSceneGpu::CloseAndCheck() {
    m_run.reset();
    m_unwaited.reset(); // waits for its submits
    if (m_ownedDevice) {
        if (m_abandoned) {
            // An abandoned renderer leaked its objects on purpose: the validation errors so far, before the device is
            // destroyed (which reports the leak).
            const bool validation = m_ownedDevice->ValidationEnabled();
            const uint32_t errors = m_ownedDevice->ValidationErrors()->load();
            m_ownedDevice.reset();
            if (validation) {
                CHECK(errors == 0);
            }
        } else {
            CloseAndCheckValidation(m_ownedDevice);
        }
        m_device = nullptr;
    }
}

} // namespace brimir::test
