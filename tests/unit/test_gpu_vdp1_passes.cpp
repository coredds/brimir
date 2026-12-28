// The VDP1 compute passes (src/gpu/shaders/vdp1/cs_vdp1_*.hlsl) on a device against the CPU reference of the GPU back
// half (vdp1_raster_reference.hpp), pass by pass:
// - raster: the fragment buffer (every slot of the batch: the reference's fragment at its key, 0 elsewhere) and the
//   per-unit counts equal the reference's RasterSpan output;
// - bucket and scatter: each unit's bucket starts at the exclusive prefix of the counts and holds exactly its slots;
// - resolve: FBRAM (main, alternate fields, meshes) equals the reference's Resolve, and the counts are zero again;
// - erase and CPU framebuffer writes: FBRAM equals the reference's Erase and ApplyFbWrites.
// Inputs: hand-made span lists (one command, spans built here), synthetic fragment sets on few words (up to 50,000
// fragments on one word, every resolve window size), the front half's op lists for hand-made scenes (apex stacks of
// more than 8,000 fragments per word, every draw mode, 8 bpp, meshes, double interlace, erases) and for seeded random
// command tables (vdp1_scenario.hpp). Every op of an op list is replayed on both, FBRAM compared after each one; each
// scene's final FBRAM is also compared with the software renderer's.
// The expectations, comparisons and inputs are API-neutral (vdp1_pass_checks.hpp; test_gl_vdp1_passes.cpp runs the
// raster and resolve cases on OpenGL). [gpu]: SKIP without a device. The random tables default to 40 seeds (10 on a CPU device such as lavapipe);
// BRIMIR_VDP1_GPU_SEEDS=N runs N and prints the totals. The [timing] case is hidden ([.]): run it explicitly. With BRIMIR_VK_SYNC_VALIDATION=1 synchronization validation runs too.
#include "catch_amalgamated.hpp"

#include "gpu_test_device.hpp"
#include "vdp1_pass_checks.hpp"
#include "vdp1_raster_reference.hpp"
#include "vdp1_scenario.hpp"

#include <gpu/shaders/generated/vdp1_batch_range.spv.h>
#include <gpu/shaders/generated/vdp1_bucket.spv.h>
#include <gpu/shaders/generated/vdp1_bucket_sums.spv.h>
#include <gpu/shaders/generated/vdp1_erase.spv.h>
#include <gpu/shaders/generated/vdp1_fb_write.spv.h>
#include <gpu/shaders/generated/vdp1_fb_write_clear.spv.h>
#include <gpu/shaders/generated/vdp1_fb_write_mark.spv.h>
#include <gpu/shaders/generated/vdp1_raster.spv.h>
#include <gpu/shaders/generated/vdp1_resolve.spv.h>
#include <gpu/shaders/generated/vdp1_resolve_large.spv.h>
#include <gpu/shaders/generated/vdp1_scatter.spv.h>
#include <gpu/vdp1/vdp1_bindings.hpp>
#include <gpu/vdp1/vdp1_front.hpp>
#include <gpu/vk_util.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace brimir::test::vdp1scene;
namespace vu = brimir::gpu::vk_util;
namespace sh = brimir::gpu::shaders;
using brimir::gpu::VulkanDevice;
using brimir::test::CloseAndCheckValidation;
using brimir::test::OpenDevice;

enum class Pass : uint32 {
    Raster, BatchRange, Bucket, BucketSums, Scatter, Resolve, ResolveLarge, Erase, FbWriteMark, FbWrite, FbWriteClear,
    Count
};
constexpr uint32 kPassCount = static_cast<uint32>(Pass::Count);
constexpr const char *kPassNames[kPassCount] = {"raster", "batch_range", "bucket", "bucket_sums", "scatter",
                                                "resolve", "resolve_large", "erase", "fb_write_mark",
                                                "fb_write", "fb_write_clear"};

struct Timings {
    std::array<double, kPassCount> ms{};
    std::array<uint64, kPassCount> dispatches{};
    void Clear() {
        ms.fill(0);
        dispatches.fill(0);
    }
    double Total() const {
        double t = 0;
        for (double v : ms) {
            t += v;
        }
        return t;
    }
    std::string Format() const {
        std::string out;
        char buf[96];
        for (uint32 p = 0; p < kPassCount; ++p) {
            if (dispatches[p] != 0) {
                std::snprintf(buf, sizeof(buf), "%s%s %.3f ms (%llu)", out.empty() ? "" : ", ", kPassNames[p], ms[p],
                              static_cast<unsigned long long>(dispatches[p]));
                out += buf;
            }
        }
        return out;
    }
};

// What a test can look at between the passes of a batch (the buffers are host-visible)
struct Inspect {
    std::function<void()> afterRaster;
    std::function<void()> afterScatter;
};

// The VDP1 passes with their buffers (all host-visible, device-local when the device has such memory), one descriptor
// set per pipeline. Every submit starts with a barrier from host and earlier compute writes and ends with one to host
// reads; consecutive passes are separated by compute-to-compute barriers.
class GpuVdp1 {
public:
    enum Buf : uint32 {
        Commands, Spans, Vram, FbWrites, Fragments, UnitCounts, Bucket, Fbram, ScanSums, UnitOffsets, BatchState, FbWinners,
        kBufCount
    };

    // Memory for the buffers: host-cached (fast readback for the comparisons; the GPU reads and writes system memory) or
    // device-local and host-visible (for the timings, when the device has such memory)
    enum class Memory { HostCached, DeviceLocal };

    explicit GpuVdp1(VulkanDevice &device, Memory memory = Memory::HostCached)
        : m_device(device) {
        m_ok = Init(memory);
    }
    ~GpuVdp1() {
        const auto &vk = m_device.Table();
        for (Pipe &p : m_pipes) {
            vk.vkDestroyPipeline(m_device.Device(), p.pipeline, nullptr);
            vk.vkDestroyPipelineLayout(m_device.Device(), p.layout, nullptr);
            vk.vkDestroyDescriptorSetLayout(m_device.Device(), p.setLayout, nullptr);
        }
        vk.vkDestroyDescriptorPool(m_device.Device(), m_pool, nullptr);
        vk.vkDestroyFence(m_device.Device(), m_fence, nullptr);
        vk.vkDestroyCommandPool(m_device.Device(), m_cmdPool, nullptr);
        if (m_queries != VK_NULL_HANDLE) {
            vk.vkDestroyQueryPool(m_device.Device(), m_queries, nullptr);
        }
        for (vu::Buffer &b : m_buffers) {
            vu::DestroyBuffer(m_device, b);
        }
    }

    bool Ok() const {
        return m_ok;
    }
    bool DeviceLocal() const {
        return m_deviceLocal;
    }
    template <typename T>
    T *Map(Buf b) {
        return static_cast<T *>(m_buffers[b].mapped);
    }
    // The whole buffer as Ts
    template <typename T>
    std::span<const T> Words(Buf b) {
        return {Map<const T>(b), static_cast<size_t>(m_buffers[b].size / sizeof(T))};
    }
    Timings &Times() {
        return m_timings;
    }

    // Fresh state: VRAM zero, FBRAM from `fb`, counts zero (they must be zero between batches anyway)
    void Reset(const ref::Fbram &fb) {
        std::memset(Map<uint8>(Vram), 0, gpu::kVRAMBufferSize);
        std::memset(Map<uint8>(UnitCounts), 0, gpu::kUnitCountsBufferSize);
        SetFbram(fb);
    }
    void SetFbram(const ref::Fbram &fb) {
        FbramToBytes(fb, {Map<uint8>(Fbram), gpu::kFbramBufferSize});
    }
    void GetFbram(ref::Fbram &fb) {
        FbramFromBytes(Words<uint8>(Fbram), fb);
    }
    bool CountsZero() {
        return brimir::test::vdp1scene::CountsZero(Words<uint32>(UnitCounts));
    }

    // The op list's commands, spans and CPU writes go to the buffers whole when they fit (the passes then use the real
    // offsets), else per op at 0
    void BeginOpList(const gpu::Vdp1OpList &ops) {
        m_whole = ops.commands.size() <= gpu::kMaxCommandsPerBatch && ops.spans.size() <= gpu::kMaxSpansPerBatch &&
                  ops.fbWrites.size() <= gpu::kMaxFbWritesPerBatch;
        if (m_whole) {
            Copy(Commands, ops.commands.data(), ops.commands.size() * sizeof(gpu::Vdp1CommandParams));
            Copy(Spans, ops.spans.data(), ops.spans.size() * sizeof(gpu::Vdp1Span));
            Copy(FbWrites, ops.fbWrites.data(), ops.fbWrites.size() * sizeof(gpu::Vdp1FbWrite));
        }
    }

    // Op i of the list (after BeginOpList)
    bool RunOp(const gpu::Vdp1OpList &ops, size_t i, const Inspect *inspect = nullptr) {
        const gpu::Vdp1Op &op = ops.ops[i];
        switch (op.kind) {
        case gpu::Vdp1OpKind::Draw: {
            const gpu::Vdp1DrawBatch &b = ops.batches[op.index];
            uint8 *vram = Map<uint8>(Vram);
            for (uint32 k = 0; k < b.copyCount; ++k) {
                const gpu::Vdp1VramCopy &c = ops.vramCopies[b.firstCopy + k];
                std::memcpy(vram + c.vramOffset, ops.arena.data() + c.arenaOffset, c.size);
            }
            gpu::Vdp1BatchPushConstants pc = gpu::Vdp1BatchConstants(b);
            if (!m_whole) {
                Copy(Commands, ops.commands.data() + b.cmdOffset, b.cmdCount * sizeof(gpu::Vdp1CommandParams));
                Copy(Spans, ops.spans.data() + b.spanOffset, b.spanCount * sizeof(gpu::Vdp1Span));
                pc.cmdOffset = 0;
                pc.spanOffset = 0;
            }
            return DrawBatch(pc, inspect);
        }
        case gpu::Vdp1OpKind::Erase: return Erase(ops.erases[op.index]);
        case gpu::Vdp1OpKind::FbWrites: {
            gpu::Vdp1FbWritePushConstants run = ops.fbWriteRuns[op.index];
            if (!m_whole) {
                Copy(FbWrites, ops.fbWrites.data() + run.offset, run.count * sizeof(gpu::Vdp1FbWrite));
                run.offset = 0;
            }
            return FbWrite(run);
        }
        }
        return false;
    }

    bool DrawBatch(const gpu::Vdp1BatchPushConstants &pc, const Inspect *inspect = nullptr) {
        const uint32 rasterGroups = (pc.spanCount + kWorkgroupSize - 1) / kWorkgroupSize;
        auto raster = [&](VkCommandBuffer cmd) {
            if (rasterGroups != 0) {
                Dispatch(cmd, Pass::Raster, &pc, rasterGroups);
            }
        };
        auto bucket = [&](VkCommandBuffer cmd) {
            Dispatch(cmd, Pass::BatchRange, nullptr, 1);
            DispatchIndirect(cmd, Pass::Bucket, nullptr, gpu::kBatchStateBucketArgs);
            Dispatch(cmd, Pass::BucketSums, nullptr, 1);
            const uint32 scatterGroups = (pc.fragmentCount + gpu::kScatterSlotsPerGroup - 1) / gpu::kScatterSlotsPerGroup;
            if (scatterGroups != 0) {
                Dispatch(cmd, Pass::Scatter, &pc, scatterGroups);
            }
        };
        auto resolve = [&](VkCommandBuffer cmd) {
            DispatchIndirect(cmd, Pass::Resolve, &pc, gpu::kBatchStateResolveArgs);
            DispatchIndirect(cmd, Pass::ResolveLarge, &pc, gpu::kBatchStateLargeArgs);
        };
        if (inspect == nullptr) {
            return Submit([&](VkCommandBuffer cmd) {
                raster(cmd);
                bucket(cmd);
                resolve(cmd);
            });
        }
        if (!Submit(raster)) {
            return false;
        }
        if (inspect->afterRaster) {
            inspect->afterRaster();
        }
        if (!Submit(bucket)) {
            return false;
        }
        if (inspect->afterScatter) {
            inspect->afterScatter();
        }
        return Submit(resolve);
    }

    // The bucket, scatter and resolve passes over a fragment buffer written here (the counts computed here, as the
    // raster pass would)
    bool ResolveFragments(const std::vector<gpu::Vdp1Fragment> &slots, uint32 drawFB) {
        Copy(Fragments, slots.data(), slots.size() * sizeof(gpu::Vdp1Fragment));
        uint32 *counts = Map<uint32>(UnitCounts);
        uint32 lo = ~0u, hi = 0;
        for (const gpu::Vdp1Fragment &f : slots) {
            if (gpu::Vdp1FragLive(f.target)) {
                const uint32 unit = gpu::Vdp1FragUnit(f.target);
                ++counts[unit];
                lo = std::min(lo, unit);
                hi = std::max(hi, unit + 1);
            }
        }
        uint32 *state = Map<uint32>(BatchState);
        state[gpu::kBatchStateAccLoInv] = hi != 0 ? ~lo : 0;
        state[gpu::kBatchStateAccHi] = hi;
        const gpu::Vdp1BatchPushConstants pc{0, 0, 0, static_cast<uint32>(slots.size()), drawFB, 1};
        return Submit([&](VkCommandBuffer cmd) {
            Dispatch(cmd, Pass::BatchRange, nullptr, 1);
            DispatchIndirect(cmd, Pass::Bucket, nullptr, gpu::kBatchStateBucketArgs);
            Dispatch(cmd, Pass::BucketSums, nullptr, 1);
            Dispatch(cmd, Pass::Scatter, &pc,
                     (pc.fragmentCount + gpu::kScatterSlotsPerGroup - 1) / gpu::kScatterSlotsPerGroup);
            DispatchIndirect(cmd, Pass::Resolve, &pc, gpu::kBatchStateResolveArgs);
            DispatchIndirect(cmd, Pass::ResolveLarge, &pc, gpu::kBatchStateLargeArgs);
        });
    }

    bool Erase(const gpu::Vdp1ErasePushConstants &pc) {
        if (pc.x3 <= pc.x1 || pc.y3 < pc.y1) {
            return true;
        }
        const uint32 gx = (pc.x3 - pc.x1 + gpu::kEraseGroupSize - 1) / gpu::kEraseGroupSize;
        const uint32 gy = (pc.y3 - pc.y1 + 1 + gpu::kEraseGroupSize - 1) / gpu::kEraseGroupSize;
        return Submit([&](VkCommandBuffer cmd) { Dispatch(cmd, Pass::Erase, &pc, gx, gy); });
    }

    bool FbWrite(const gpu::Vdp1FbWritePushConstants &pc) {
        const uint32 groups = (pc.count + kWorkgroupSize - 1) / kWorkgroupSize;
        if (groups == 0) {
            return true;
        }
        return Submit([&](VkCommandBuffer cmd) {
            Dispatch(cmd, Pass::FbWriteMark, &pc, groups);
            Dispatch(cmd, Pass::FbWrite, &pc, groups);
            Dispatch(cmd, Pass::FbWriteClear, &pc, groups);
        });
    }

    void Copy(Buf b, const void *data, size_t size) {
        REQUIRE(size <= m_buffers[b].size);
        if (size != 0) {
            std::memcpy(m_buffers[b].mapped, data, size);
        }
    }

private:
    static constexpr uint32 kWorkgroupSize = gpu::kWorkgroupSize;
    static constexpr uint32 kMaxQueries = 64;

    struct Pipe {
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        uint32 pushSize = 0;
    };

    bool Init(Memory memory) {
        const auto &vk = m_device.Table();
        static constexpr std::array<uint32, kBufCount> kBindings{
            gpu::kBindingCommands, gpu::kBindingSpans,  gpu::kBindingVRAM,     gpu::kBindingFbWrites,
            gpu::kBindingFragments, gpu::kBindingUnitCounts, gpu::kBindingBucket, gpu::kBindingFbram,
            gpu::kBindingScanSums, gpu::kBindingUnitOffsets, gpu::kBindingBatchState, gpu::kBindingFbWinners};
        static constexpr std::array<uint32, kBufCount> kSizes{
            gpu::kCommandBufferSize,  gpu::kSpanBufferSize,       gpu::kVRAMBufferSize,   gpu::kFbWriteBufferSize,
            gpu::kFragmentBufferSize, gpu::kUnitCountsBufferSize, gpu::kBucketBufferSize, gpu::kFbramBufferSize,
            gpu::kScanSumsBufferSize, gpu::kUnitOffsetsBufferSize, gpu::kBatchStateBufferSize,
            gpu::kFbWinnersBufferSize};
        constexpr VkMemoryPropertyFlags kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        const VkMemoryPropertyFlags preferred =
            kHost | (memory == Memory::DeviceLocal ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        m_deviceLocal = memory == Memory::DeviceLocal;
        for (uint32 b = 0; b < kBufCount; ++b) {
            m_bindingOf[b] = kBindings[b];
            // the batch state is also the bucket and resolve passes' indirect dispatch arguments
            const VkBufferUsageFlags usage =
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | (b == BatchState ? VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT : 0u);
            VkResult r = vu::CreateBuffer(m_device, kSizes[b], usage, preferred, m_buffers[b]);
            if (r != VK_SUCCESS) {
                m_deviceLocal = false;
                r = vu::CreateBuffer(m_device, kSizes[b], usage, kHost, m_buffers[b]);
            }
            if (r != VK_SUCCESS || m_buffers[b].mapped == nullptr) {
                return false;
            }
            std::memset(m_buffers[b].mapped, 0, kSizes[b]); // zero at creation (the fragment buffer contract)
        }

        struct PassDesc {
            std::span<const uint32_t> spirv;
            std::span<const gpu::Binding> bindings;
            uint32 pushSize;
        };
        const std::array<PassDesc, kPassCount> passes{{
            {sh::kVdp1RasterSpv, gpu::kRasterBindings, sizeof(gpu::Vdp1BatchPushConstants)},
            {sh::kVdp1BatchRangeSpv, gpu::kBatchRangeBindings, 0},
            {sh::kVdp1BucketSpv, gpu::kBucketBindings, 0},
            {sh::kVdp1BucketSumsSpv, gpu::kBucketSumsBindings, 0},
            {sh::kVdp1ScatterSpv, gpu::kScatterBindings, sizeof(gpu::Vdp1BatchPushConstants)},
            {sh::kVdp1ResolveSpv, gpu::kResolveBindings, sizeof(gpu::Vdp1BatchPushConstants)},
            {sh::kVdp1ResolveLargeSpv, gpu::kResolveBindings, sizeof(gpu::Vdp1BatchPushConstants)},
            {sh::kVdp1EraseSpv, gpu::kEraseBindings, sizeof(gpu::Vdp1ErasePushConstants)},
            {sh::kVdp1FbWriteMarkSpv, gpu::kFbWriteMarkBindings, sizeof(gpu::Vdp1FbWritePushConstants)},
            {sh::kVdp1FbWriteSpv, gpu::kFbWriteBindings, sizeof(gpu::Vdp1FbWritePushConstants)},
            {sh::kVdp1FbWriteClearSpv, gpu::kFbWriteClearBindings, sizeof(gpu::Vdp1FbWritePushConstants)},
        }};
        uint32 descriptors = 0;
        for (const PassDesc &p : passes) {
            descriptors += static_cast<uint32>(p.bindings.size());
        }
        const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, descriptors};
        if (vu::CreateDescriptorPool(m_device, {&poolSize, 1}, kPassCount, m_pool) != VK_SUCCESS) {
            return false;
        }
        for (uint32 i = 0; i < kPassCount; ++i) {
            const PassDesc &p = passes[i];
            Pipe &pipe = m_pipes[i];
            std::vector<VkDescriptorSetLayoutBinding> bindings;
            for (const gpu::Binding &b : p.bindings) {
                bindings.push_back({b.binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
            }
            const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, p.pushSize};
            pipe.pushSize = p.pushSize;
            if (vu::CreateDescriptorSetLayout(m_device, bindings, pipe.setLayout) != VK_SUCCESS ||
                vu::CreatePipelineLayout(m_device, {&pipe.setLayout, 1},
                                         p.pushSize != 0 ? std::span(&range, 1) : std::span<const VkPushConstantRange>(),
                                         pipe.layout) != VK_SUCCESS ||
                vu::CreateComputePipeline(m_device, p.spirv, pipe.layout, pipe.pipeline) != VK_SUCCESS ||
                vu::AllocateDescriptorSet(m_device, m_pool, pipe.setLayout, pipe.set) != VK_SUCCESS) {
                return false;
            }
            for (const gpu::Binding &b : p.bindings) {
                for (uint32 k = 0; k < kBufCount; ++k) {
                    if (m_bindingOf[k] == b.binding) {
                        vu::WriteStorageBuffer(m_device, pipe.set, b.binding, m_buffers[k]);
                    }
                }
            }
        }

        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = m_device.QueueFamily();
        if (vk.vkCreateCommandPool(m_device.Device(), &poolInfo, nullptr, &m_cmdPool) != VK_SUCCESS) {
            return false;
        }
        VkCommandBufferAllocateInfo allocInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocInfo.commandPool = m_cmdPool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        const VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vk.vkAllocateCommandBuffers(m_device.Device(), &allocInfo, &m_cmd) != VK_SUCCESS ||
            vk.vkCreateFence(m_device.Device(), &fenceInfo, nullptr, &m_fence) != VK_SUCCESS) {
            return false;
        }

        // Timestamps, when the queue has them
        uint32 families = 0;
        volk::vkGetPhysicalDeviceQueueFamilyProperties(m_device.Physical(), &families, nullptr);
        std::vector<VkQueueFamilyProperties> props(families);
        volk::vkGetPhysicalDeviceQueueFamilyProperties(m_device.Physical(), &families, props.data());
        if (m_device.QueueFamily() < families && props[m_device.QueueFamily()].timestampValidBits != 0) {
            VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = kMaxQueries;
            if (vk.vkCreateQueryPool(m_device.Device(), &info, nullptr, &m_queries) != VK_SUCCESS) {
                m_queries = VK_NULL_HANDLE;
            }
            m_timestampBits = props[m_device.QueueFamily()].timestampValidBits;
        }
        return true;
    }

    void Dispatch(VkCommandBuffer cmd, Pass pass, const void *push, uint32 x, uint32 y = 1) {
        Record(cmd, pass, push, x, y, ~0u);
    }

    // vkCmdDispatchIndirect with the arguments at word `argsWord` of the batch state
    void DispatchIndirect(VkCommandBuffer cmd, Pass pass, const void *push, uint32 argsWord) {
        Record(cmd, pass, push, 0, 0, argsWord);
    }

    void Record(VkCommandBuffer cmd, Pass pass, const void *push, uint32 x, uint32 y, uint32 argsWord) {
        const auto &vk = m_device.Table();
        const Pipe &p = m_pipes[static_cast<uint32>(pass)];
        vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
        vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &p.set, 0, nullptr);
        if (p.pushSize != 0) {
            vk.vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, p.pushSize, push);
        }
        const bool timed = m_queries != VK_NULL_HANDLE && m_queryCount + 2 <= kMaxQueries;
        if (timed) {
            vk.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_queries, m_queryCount);
        }
        if (argsWord == ~0u) {
            vk.vkCmdDispatch(cmd, x, y, 1);
        } else {
            vk.vkCmdDispatchIndirect(cmd, m_buffers[BatchState].buffer, argsWord * sizeof(uint32));
        }
        if (timed) {
            vk.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_queries, m_queryCount + 1);
            m_queryPass[m_queryCount / 2] = pass;
            m_queryCount += 2;
        }
        // compute writes before the next pass's shader accesses and indirect argument reads
        vu::GlobalBarrier(m_device, cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    }

    bool Submit(const std::function<void(VkCommandBuffer)> &record) {
        const auto &vk = m_device.Table();
        const VkDevice dev = m_device.Device();
        m_queryCount = 0;
        // One command buffer and fence, reused (a pool and fence per submit cost more than the passes of a small batch)
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vk.vkResetCommandBuffer(m_cmd, 0) != VK_SUCCESS || vk.vkBeginCommandBuffer(m_cmd, &begin) != VK_SUCCESS) {
            return false;
        }
        if (m_queries != VK_NULL_HANDLE) {
            vk.vkCmdResetQueryPool(m_cmd, m_queries, 0, kMaxQueries);
        }
        vu::GlobalBarrier(m_device, m_cmd, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                          VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        record(m_cmd);
        vu::GlobalBarrier(m_device, m_cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT);
        if (vk.vkEndCommandBuffer(m_cmd) != VK_SUCCESS) {
            return false;
        }
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &m_cmd;
        if (m_device.Submit(submit, m_fence) != VK_SUCCESS ||
            vk.vkWaitForFences(dev, 1, &m_fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS ||
            vk.vkResetFences(dev, 1, &m_fence) != VK_SUCCESS) {
            return false;
        }
        if (m_queryCount != 0) {
            std::array<uint64_t, kMaxQueries> stamps{};
            if (vk.vkGetQueryPoolResults(m_device.Device(), m_queries, 0, m_queryCount, sizeof(stamps), stamps.data(),
                                         sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) ==
                VK_SUCCESS) {
                const uint64_t mask = m_timestampBits >= 64 ? ~0ull : ((1ull << m_timestampBits) - 1);
                const double period = m_device.Properties().limits.timestampPeriod;
                for (uint32 q = 0; q < m_queryCount; q += 2) {
                    const uint64_t ticks = (stamps[q + 1] - stamps[q]) & mask;
                    const uint32 pass = static_cast<uint32>(m_queryPass[q / 2]);
                    m_timings.ms[pass] += static_cast<double>(ticks) * period * 1e-6;
                    ++m_timings.dispatches[pass];
                }
            }
        }
        return true;
    }

    VulkanDevice &m_device;
    bool m_ok = false;
    bool m_deviceLocal = false;
    bool m_whole = false;
    std::array<vu::Buffer, kBufCount> m_buffers{};
    std::array<uint32, kBufCount> m_bindingOf{};
    std::array<Pipe, kPassCount> m_pipes{};
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    VkCommandPool m_cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer m_cmd = VK_NULL_HANDLE;
    VkFence m_fence = VK_NULL_HANDLE;
    VkQueryPool m_queries = VK_NULL_HANDLE;
    uint32 m_timestampBits = 0;
    uint32 m_queryCount = 0;
    std::array<Pass, kMaxQueries / 2> m_queryPass{};
    Timings m_timings;
};

bool IsCpuDevice(const VulkanDevice &device) {
    return device.Properties().deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
}

uint64 SeedCount(const VulkanDevice &device, uint64 gpuCount, uint64 cpuCount) {
    if (const char *env = std::getenv("BRIMIR_VDP1_GPU_SEEDS")) {
        return std::strtoull(env, nullptr, 10);
    }
    return IsCpuDevice(device) ? cpuCount : gpuCount;
}

struct SceneStats {
    uint64 ops = 0, batches = 0, fragments = 0, erases = 0, fbWriteRuns = 0;
    uint32 maxPerUnit = 0;
    void Merge(const SceneStats &o) {
        ops += o.ops;
        batches += o.batches;
        fragments += o.fragments;
        erases += o.erases;
        fbWriteRuns += o.fbWriteRuns;
        maxPerUnit = std::max(maxPerUnit, o.maxPerUnit);
    }
};

// Replays op lists on the GPU and, op by op, on the reference; with `inspect`, checks each batch's raster and scatter
// output too. Returns the first difference (empty: none).
class SceneRunner {
public:
    SceneRunner(GpuVdp1 &g, const ref::Fbram &initial, bool inspect)
        : m_gpu(g)
        , m_fb(std::make_unique<ref::Fbram>(initial))
        , m_gpuFb(std::make_unique<ref::Fbram>())
        , m_reference(*m_fb)
        , m_vram(gpu::kVRAMBufferSize, 0)
        , m_inspect(inspect) {
        g.Reset(initial);
    }

    std::string Replay(const gpu::Vdp1OpList &ops) {
        m_gpu.BeginOpList(ops);
        for (size_t i = 0; i < ops.ops.size(); ++i) {
            const gpu::Vdp1Op &op = ops.ops[i];
            ++stats.ops;
            std::string where = "op " + std::to_string(stats.ops - 1);
            std::string passDiff;
            Inspect inspect;
            RasterExpectation expect;
            if (op.kind == gpu::Vdp1OpKind::Draw) {
                const gpu::Vdp1DrawBatch &b = ops.batches[op.index];
                ++stats.batches;
                stats.fragments += b.fragmentCount;
                for (uint32 k = 0; k < b.copyCount; ++k) {
                    const gpu::Vdp1VramCopy &c = ops.vramCopies[b.firstCopy + k];
                    std::memcpy(m_vram.data() + c.vramOffset, ops.arena.data() + c.arenaOffset, c.size);
                }
                if (m_inspect) {
                    expect = ExpectedRaster(ops, b, m_vram.data());
                    stats.maxPerUnit = std::max(stats.maxPerUnit, expect.maxPerUnit);
                    inspect.afterRaster = [&] {
                        if (passDiff.empty()) {
                            const std::string d =
                                CompareRaster(expect, m_gpu.Words<gpu::Vdp1Fragment>(GpuVdp1::Fragments),
                                              m_gpu.Words<uint32>(GpuVdp1::UnitCounts),
                                              m_gpu.Words<uint32>(GpuVdp1::BatchState));
                            passDiff = d.empty() ? "" : "raster: " + d;
                        }
                    };
                    inspect.afterScatter = [&] {
                        if (passDiff.empty()) {
                            const std::string d = CompareBuckets(
                                expect, m_gpu.Words<uint32>(GpuVdp1::ScanSums), m_gpu.Words<uint32>(GpuVdp1::UnitOffsets),
                                m_gpu.Words<uint32>(GpuVdp1::Bucket), m_gpu.Words<uint32>(GpuVdp1::BatchState));
                            passDiff = d.empty() ? "" : "bucket/scatter: " + d;
                        }
                    };
                }
            } else if (op.kind == gpu::Vdp1OpKind::Erase) {
                ++stats.erases;
            } else {
                ++stats.fbWriteRuns;
            }
            m_reference.Replay(SingleOp(ops, i));
            if (!m_gpu.RunOp(ops, i, m_inspect ? &inspect : nullptr)) {
                return where + ": submit failed";
            }
            if (!passDiff.empty()) {
                return where + " " + passDiff;
            }
            // Without inspection FBRAM is compared at the end of the list only
            if (!m_inspect && i + 1 < ops.ops.size()) {
                continue;
            }
            if (!m_gpu.CountsZero()) {
                return where + ": unit counts not zero after the resolve";
            }
            m_gpu.GetFbram(*m_gpuFb);
            const std::string d = CompareFbram(*m_fb, *m_gpuFb, "reference", "GPU");
            if (!d.empty()) {
                static constexpr const char *kKinds[] = {"draw", "erase", "CPU writes"};
                return where + " (" + kKinds[static_cast<uint32>(op.kind)] + "): " + d;
            }
        }
        return {};
    }

    const ref::Fbram &GpuFbram() {
        m_gpu.GetFbram(*m_gpuFb);
        return *m_gpuFb;
    }

    SceneStats stats;

private:
    GpuVdp1 &m_gpu;
    std::unique_ptr<ref::Fbram> m_fb; // the reference's
    std::unique_ptr<ref::Fbram> m_gpuFb;
    ref::ReferenceVDP1 m_reference;
    std::vector<uint8> m_vram;
    bool m_inspect;
};

// A scenario through the front half; its op lists replayed on the GPU and the reference op by op; the final GPU FBRAM
// against software too
std::string RunScene(GpuVdp1 &g, const Scenario &s, bool inspect, SceneStats *stats = nullptr) {
    const std::vector<gpu::Vdp1OpList> lists = CaptureOpLists(s);
    const auto initial = InitialFbram(s);
    SceneRunner runner(g, *initial, inspect);
    for (size_t l = 0; l < lists.size(); ++l) {
        const std::string d = runner.Replay(lists[l]);
        if (!d.empty()) {
            return "list " + std::to_string(l) + " " + d;
        }
    }
    if (stats != nullptr) {
        stats->Merge(runner.stats);
    }
    const auto sw = RunSoftware(s);
    const std::string d = CompareFbram(*sw, runner.GpuFbram());
    return d.empty() ? std::string{} : "against software: " + d;
}

} // namespace

// =====================================================================================================================

TEST_CASE("VDP1 raster pass: hand-made span lists equal the reference's fragments and counts", "[gpu][vdp1][passes]") {
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        GpuVdp1 g(*device);
        REQUIRE(g.Ok());

        // Two batches in one list (the second's commands and spans at non-zero offsets; HandSpanLists)
        const gpu::Vdp1OpList ops = HandSpanLists();
        const auto initial = HandSpanListsInitialFbram();
        SceneRunner runner(g, *initial, true);
        CHECK(runner.Replay(ops) == "");
        CHECK(runner.stats.batches == 2);
        CHECK(runner.stats.fragments > 10000);
        // and the whole list in one go through the reference equals the op-by-op replay
        auto whole = std::make_unique<ref::Fbram>(*initial);
        ref::ReferenceVDP1 reference{*whole};
        reference.Replay(ops);
        CHECK(CompareFbram(*whole, runner.GpuFbram(), "reference", "GPU") == "");
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 resolve pass: synthetic fragment sets of up to 50000 per word equal the reference", "[gpu][vdp1][passes]") {
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        GpuVdp1 g(*device);
        REQUIRE(g.Ok());
        // SyntheticFragmentSets: up to 50,000 fragments on one word, every resolve window size, both draw framebuffers
        for (const FragmentSet &set : SyntheticFragmentSets()) {
            const uint32 drawFB = set.drawFB;
            CAPTURE(drawFB);
            const auto &initial = set.initial;
            g.Reset(*initial);
            REQUIRE(g.ResolveFragments(set.slots, drawFB));

            const std::vector<ref::Fragment> fragments = LiveFragments(set.slots);
            auto expected = std::make_unique<ref::Fbram>(*initial);
            const ref::ResolveStats rs = ref::Resolve(drawFB, fragments, *expected);
            CHECK(rs.maxPerUnit == 50000);
            auto got = std::make_unique<ref::Fbram>();
            g.GetFbram(*got);
            CHECK(CompareFbram(*expected, *got, "reference", "GPU") == "");
            CHECK(g.CountsZero());
            // ... and in descending order the result differs (the sets are order-sensitive)
            auto reversed = std::make_unique<ref::Fbram>(*initial);
            ref::Resolve(drawFB, fragments, *reversed, ref::ResolveOrder::DescendingForTesting);
            CHECK(CompareFbram(*reversed, *got, "descending", "GPU") != "");
        }
        UNSCOPED_INFO("resolve timings: " << g.Times().Format());
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 resolve pass: more large words than resolve groups equal the reference", "[gpu][vdp1][passes]") {
    // 5000 words with 33 fragments (each takes a group of the large resolve pass, which has at most 4096) between words
    // with 32, the most one thread resolves; then a batch without large words after it
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        GpuVdp1 g(*device);
        REQUIRE(g.Ok());
        TestRng rng{5000};
        for (const uint32 deepest : {33u, 32u}) {
            CAPTURE(deepest);
            std::vector<gpu::Vdp1Fragment> slots;
            for (uint32 k = 0; k < deepest; ++k) {
                for (uint32 word = 0; word < 10000; ++word) {
                    if (k < 32 || word % 2 == 0) {
                        slots.push_back({gpu::Vdp1MakeFragmentTarget(word * 3, false, false,
                                                                     static_cast<uint32>(rng.Range(0, 3)), false, false,
                                                                     false, false),
                                         static_cast<uint32>(rng.Next() & 0xFFFF)});
                    }
                }
            }
            auto initial = ApexInitialFbram();
            g.Reset(*initial);
            REQUIRE(g.ResolveFragments(slots, 0));
            const uint32 *state = g.Map<uint32>(GpuVdp1::BatchState);
            CHECK(state[gpu::kBatchStateLargeCount] == (deepest > 32 ? 5000 : 0));
            CHECK(state[gpu::kBatchStateLargeArgs] == (deepest > 32 ? gpu::kResolveGroupCount : 0));
            auto expected = std::make_unique<ref::Fbram>(*initial);
            const ref::ResolveStats rs = ref::Resolve(0, LiveFragments(slots), *expected);
            CHECK(rs.maxPerUnit == deepest);
            auto got = std::make_unique<ref::Fbram>();
            g.GetFbram(*got);
            CHECK(CompareFbram(*expected, *got, "reference", "GPU") == "");
            CHECK(g.CountsZero());
        }
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 resolve pass: 250000 fragments on one word finish in bounded time and equal the reference",
          "[gpu][vdp1][passes]") {
    // The deep-stack worst case (one batch, every fragment on one word, order-sensitive half-transparency and shadow
    // with MSB-on, mesh and 8-bpp targets mixed in): bounded GPU time, no device loss. Device-local buffers where the
    // device has them, as the renderer's.
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        GpuVdp1 g(*device, GpuVdp1::Memory::DeviceLocal);
        REQUIRE(g.Ok());
        TestRng rng{250000};
        constexpr uint32 kCount = 250000;
        constexpr uint32 kUnit = 0x20000 | 54321;
        for (const bool overwriteLate : {false, true}) {
            CAPTURE(overwriteLate);
            std::vector<gpu::Vdp1Fragment> slots(kCount + 64, gpu::Vdp1Fragment{0, 0});
            for (uint32 k = 0; k < kCount; ++k) {
                const uint32 kind = static_cast<uint32>(rng.Range(0, 99));
                // overwriteLate: replace-mode fragments (calc 0) appear only in the last 1000, as a reset point late
                // in the stack
                const bool replace = overwriteLate && k + 1000 >= kCount && kind < 30;
                const uint32 calc = replace ? 0 : static_cast<uint32>(rng.Range(1, 3));
                const bool tm = rng.Chance(40);
                slots[32 + k] = {gpu::Vdp1MakeFragmentTarget(kUnit & gpu::kWordIndexMask, true, rng.Chance(50), calc,
                                                              tm && rng.Chance(40), kind < 3, kind >= 3 && kind < 10,
                                                              tm),
                                 static_cast<uint32>(rng.Next() & 0xFFFF)};
            }
            auto initial = ApexInitialFbram();
            g.Reset(*initial);
            g.Times().Clear();
            const auto start = std::chrono::steady_clock::now();
            REQUIRE(g.ResolveFragments(slots, 1));
            const auto end = std::chrono::steady_clock::now();
            const double wallMs = std::chrono::duration<double, std::milli>(end - start).count();
            const Timings t = g.Times();
            UNSCOPED_INFO("250000 fragments on one word: " << t.Format() << "; wall " << wallMs << " ms");
            if (std::getenv("BRIMIR_VDP1_TIMINGS") != nullptr) {
                std::printf("VDP1 GPU deep stack (%s, %s): 250000 fragments on one word, %s; wall %.1f ms\n",
                            device->Properties().deviceName, overwriteLate ? "replace fragments late" : "all blending",
                            t.Format().c_str(), wallMs);
            }
            // Bounded: the passes' GPU time (timestamps, where the queue has them) under 1 s on a GPU (107 ms on an
            // RX 9060 XT), and the whole submit, host writes included, well within any device-loss timeout
            const bool timed = t.dispatches[static_cast<uint32>(Pass::Resolve)] != 0;
            if (device->Properties().deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU && timed) {
                CHECK(t.Total() < 1000.0);
            }
            CHECK(wallMs < 20000.0);
            const std::vector<ref::Fragment> fragments = LiveFragments(slots);
            auto expected = std::make_unique<ref::Fbram>(*initial);
            const ref::ResolveStats rs = ref::Resolve(1, fragments, *expected);
            CHECK(rs.maxPerUnit == kCount);
            auto got = std::make_unique<ref::Fbram>();
            g.GetFbram(*got);
            CHECK(CompareFbram(*expected, *got, "reference", "GPU") == "");
            CHECK(g.CountsZero());
        }
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 passes: an apex stack of more than 8000 fragments on one word through the raster pass",
          "[gpu][vdp1][passes]") {
    // 9,000 spans (one half-transparent Gouraud command) all ending at the apex: one fragment per span on its word
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        GpuVdp1 g(*device);
        REQUIRE(g.Ok());
        for (const uint32 rasterFlags : {0u, 0x01u, 0x80u}) { // 16 bpp, 8 bpp, transparent meshes
            CAPTURE(rasterFlags);
            const gpu::Vdp1OpList ops = ApexList(rasterFlags, 9000);
            SceneRunner runner(g, *ApexInitialFbram(), true);
            CHECK(runner.Replay(ops) == "");
            CHECK(runner.stats.maxPerUnit > 8000);
        }
        UNSCOPED_INFO("apex timings: " << g.Times().Format());
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 passes: hand-made scenes through the front half (apex stacks; modes; erases; CPU writes)",
          "[gpu][vdp1][passes]") {
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        GpuVdp1 g(*device);
        REQUIRE(g.Ok());
        SceneStats stats;

        // HandScenes: the apex variants (every colour calculation with Gouraud, mesh and MSB-on, transparent meshes on
        // and off, 8 bpp, deinterlaced double density, double interlace), the erases, then swaps, CPU writes and erases
        // between draws
        for (const HandScene &h : HandScenes(HandSceneGroup::ApexStacks)) {
            CAPTURE(h.name);
            CHECK(RunScene(g, h.scenario, h.inspect, &stats) == "");
        }
        CHECK(stats.maxPerUnit > 256);

        for (const HandScene &h : HandScenes(HandSceneGroup::Erases)) {
            CAPTURE(h.name);
            CHECK(RunScene(g, h.scenario, h.inspect, &stats) == "");
        }
        CHECK(stats.erases > 0);

        for (const HandScene &h : HandScenes(HandSceneGroup::CpuWrites)) {
            CAPTURE(h.name);
            CHECK(RunScene(g, h.scenario, h.inspect, &stats) == "");
        }
        CHECK(stats.fbWriteRuns > 0);
        UNSCOPED_INFO("scene timings: " << g.Times().Format());
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 passes: CPU framebuffer write runs of overlapping records equal the reference", "[gpu][vdp1][passes]") {
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        GpuVdp1 g(*device);
        REQUIRE(g.Ok());
        // OverlappingFbWriteRuns: colliding records in two runs, both framebuffers, mirrored or not
        TestRng rng{kOverlappingFbWriteSeed};
        for (const uint32 count : kOverlappingFbWriteCounts) {
            CAPTURE(count);
            const FbWriteRunCase c = OverlappingFbWriteRuns(rng, count);
            SceneRunner runner(g, *c.initial, false);
            CHECK(runner.Replay(c.ops) == "");
        }
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 passes: random command tables through the front half equal the reference", "[gpu][vdp1][passes]") {
    // The reference test's seeded tables (every command type and colour mode, draw modes, Gouraud, meshes with
    // transparent meshes on and off, MSB-on, 8 bpp, double interlace, end codes, HSS, clipping, erases, swaps, register
    // writes between commands, VRAM and CPU writes, batch limits), FBRAM against the reference and at the end against
    // software (BRIMIR_VDP1_GPU_SEEDS=400 for the longer run)
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        GpuVdp1 g(*device);
        REQUIRE(g.Ok());
        const uint64 seeds = SeedCount(*device, 40, 10);
        const auto t0 = std::chrono::steady_clock::now();
        SceneStats stats;
        uint64 mismatches = 0;
        Coverage cov;
        for (uint64 seed = 1; seed <= seeds; ++seed) {
            const Scenario s = RandomScenario(seed, cov);
            // every other table: each batch's raster and scatter output and FBRAM after every op; the others FBRAM at
            // the end of each op list
            const std::string d = RunScene(g, s, seed % 2 == 1, &stats);
            if (!d.empty()) {
                if (mismatches++ < 5) {
                    UNSCOPED_INFO("seed " << seed << ": " << d);
                }
            }
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        UNSCOPED_INFO("seeds " << seeds << " in " << seconds << " s: ops " << stats.ops << ", batches " << stats.batches
                               << ", fragment slots " << stats.fragments << ", erases " << stats.erases
                               << ", write runs " << stats.fbWriteRuns << ", max per word " << stats.maxPerUnit);
        UNSCOPED_INFO("timings: " << g.Times().Format());
        CHECK(mismatches == 0);
        CHECK(stats.batches > seeds);
        CHECK(stats.erases > 0);
        CHECK(stats.fbWriteRuns > 0);
        if (std::getenv("BRIMIR_VDP1_GPU_SEEDS") != nullptr) { // an explicit (long) run reports its totals
            std::printf("VDP1 GPU random tables (%s): %llu seeds, %.1f s, %llu batches, %llu slots, max %u per word; %s\n",
                    device->Properties().deviceName, static_cast<unsigned long long>(seeds), seconds,
                    static_cast<unsigned long long>(stats.batches), static_cast<unsigned long long>(stats.fragments),
                    stats.maxPerUnit, g.Times().Format().c_str());
        }
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 passes: timings of a polygon-heavy batch and an apex stack", "[gpu][vdp1][passes][timing][.]") {
    // About a million fragment slots in one batch (128 overlapping Gouraud, textured and half-transparent quads, as
    // many as the scenario's command area holds, over a 320 x 224 screen), checked against the reference, with the
    // GPU time per pass printed
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        GpuVdp1 g(*device, GpuVdp1::Memory::DeviceLocal);
        REQUIRE(g.Ok());
        Scenario s;
        s.fbFill = {0x80, 0x10, 0x9C, 0xE7};
        TestRng rng{2026};
        const uint16 srca = s.AddTexture(RGBTexture(32, 32, 1));
        s.Op0(Op::Kind::BeginFrame);
        for (int n = 0; n < 800 && s.CanAddCommand(); ++n) {
            const uint16 grda = s.AddGouraud({static_cast<uint16>(rng.Next()), static_cast<uint16>(rng.Next()),
                                              static_cast<uint16>(rng.Next()), static_cast<uint16>(rng.Next())});
            const CoordS32 c{rng.Range(0, 320), rng.Range(0, 224)};
            const sint32 r = rng.Range(20, 70);
            const CoordS32 a{c.x() - r, c.y() - rng.Range(3, r)}, b{c.x() + rng.Range(3, r), c.y() - r};
            const CoordS32 cc{c.x() + r, c.y() + rng.Range(3, r)}, d{c.x() - rng.Range(3, r), c.y() + r};
            static constexpr uint16 kCalc[] = {0, 0, 3, 3, 1, 2};
            const uint16 pmod = static_cast<uint16>(0x00C4 | rng.Pick(kCalc));
            if (rng.Chance(40)) {
                s.Distorted(0, static_cast<uint16>(pmod | 0x0028), 0, srca, 0x0420, a, b, cc, d, grda);
            } else {
                s.Polygon(pmod, static_cast<uint16>(rng.Next() | 0x8000), a, b, cc, d, grda);
            }
        }
        s.Op0(Op::Kind::EndFrame);
        g.Times().Clear();
        SceneStats stats;
        CHECK(RunScene(g, s, false, &stats) == "");
        const Timings heavy = g.Times();
        std::printf("VDP1 GPU heavy batch (%s, %s memory): %llu batches, %llu slots; %s; total %.3f ms\n",
                    device->Properties().deviceName, g.DeviceLocal() ? "device-local" : "host",
                    static_cast<unsigned long long>(stats.batches), static_cast<unsigned long long>(stats.fragments),
                    heavy.Format().c_str(), heavy.Total());
        CHECK(stats.fragments > 500000);

        // 9,000 half-transparent fragments on one word (the large-unit path: windows of 2,048 keys)
        g.Times().Clear();
        SceneRunner runner(g, *ApexInitialFbram(), false);
        CHECK(runner.Replay(ApexList(0, 9000)) == "");
        const Timings apex = g.Times();
        std::printf("VDP1 GPU apex stack (%s): 9000 spans; %s; total %.3f ms\n", device->Properties().deviceName,
                    apex.Format().c_str(), apex.Total());

        // A batch's fixed cost: no fragment (a transparent textured line), one short line, and two fragments at the
        // two ends of the unit space (the cost of covering all 262,144 units, as before the unit range)
        {
            auto timeList = [&](const char *name, const gpu::Vdp1OpList &ops) {
                SceneRunner small(g, *ApexInitialFbram(), false);
                small.Replay(ops); // warm up
                g.Times().Clear();
                for (int rep = 0; rep < 20; ++rep) {
                    CHECK(small.Replay(ops) == "");
                }
                Timings t = g.Times();
                for (uint32 p = 0; p < kPassCount; ++p) {
                    t.ms[p] /= 20;
                    t.dispatches[p] /= 20;
                }
                std::printf("VDP1 GPU %s (%s): per batch %s; total %.4f ms\n", name, device->Properties().deviceName,
                            t.Format().c_str(), t.Total());
            };
            gpu::Vdp1OpList empty;
            {
                gpu::Vdp1DrawBatch b{};
                gpu::Vdp1CommandParams c = HandCommand(0x0028, 2, true, false, 0, 0); // colour mode 5, VRAM zero
                c.charAddr = 0x70000;
                c.charSize = gpu::Vdp1Pack16(16, 16);
                empty.commands.push_back(c);
                b.cmdCount = 1;
                AddSpan(empty, b, {100, 100}, {110, 100}, 0, 0, 0, 0);
                empty.ops.push_back({gpu::Vdp1OpKind::Draw, 0});
                empty.batches.push_back(b);
                CloseList(empty);
            }
            gpu::Vdp1OpList line;
            {
                gpu::Vdp1DrawBatch b{};
                line.commands.push_back(HandCommand(0x00C0, 4, false, false, 0x83E0, 0));
                b.cmdCount = 1;
                AddSpan(line, b, {100, 100}, {110, 100}, 0, 0, 0, 0);
                line.ops.push_back({gpu::Vdp1OpKind::Draw, 0});
                line.batches.push_back(b);
                CloseList(line);
            }
            gpu::Vdp1OpList ends;
            {
                gpu::Vdp1DrawBatch b{};
                // deinterlaced double density: (0, 0) is unit 0 of field 0; (511, 511) unit 0x1FFFF of field 1
                gpu::Vdp1CommandParams c = HandCommand(0x00C0, 4, false, false, 0x83E0, 0x60);
                c.sysClip = gpu::Vdp1Pack16(1023, 1023);
                ends.commands.push_back(c);
                b.cmdCount = 1;
                AddSpan(ends, b, {0, 0}, {0, 0}, 0, 0, 0, 0);
                AddSpan(ends, b, {511, 511}, {511, 511}, 1, 0, 0, 0);
                ends.ops.push_back({gpu::Vdp1OpKind::Draw, 0});
                ends.batches.push_back(b);
                CloseList(ends);
            }
            timeList("batch without fragments", empty);
            timeList("batch of one 11-pixel line", line);
            timeList("batch covering all units", ends);
        }

        // CPU framebuffer write runs: 71,680 words in sequence (a 320 x 224 framebuffer) and 131,072 byte writes
        for (const uint32 count : {71680u, 131072u}) {
            gpu::Vdp1OpList ops;
            for (uint32 k = 0; k < count; ++k) {
                const bool bytes = count == 131072u;
                ops.fbWrites.push_back({gpu::Vdp1MakeFbWriteAddress(bytes ? k / 2 : k, 0, false), k & 0xFFFF,
                                        bytes ? ((k & 1) != 0 ? 0x00FFu : 0xFF00u) : 0xFFFFu, 0});
            }
            ops.fbWriteRuns.push_back({0, count});
            ops.ops.push_back({gpu::Vdp1OpKind::FbWrites, 0});
            CloseList(ops);
            SceneRunner runner(g, *ApexInitialFbram(), false);
            g.Times().Clear();
            CHECK(runner.Replay(ops) == "");
            std::printf("VDP1 GPU CPU writes, %u records (%s): %s; total %.3f ms\n", count,
                        device->Properties().deviceName, g.Times().Format().c_str(), g.Times().Total());
        }

        // One word alone with 9,000 and 50,000 fragments (keys spread over 3 M slots), the bucket to resolve passes
        for (const uint32 perWord : {9000u, 50000u}) {
            std::vector<gpu::Vdp1Fragment> slots(3'000'000, gpu::Vdp1Fragment{0, 0});
            TestRng srng{perWord};
            for (uint32 k = 0; k < perWord;) {
                const uint32 slot = static_cast<uint32>(srng.Next() % slots.size());
                if (slots[slot].target == 0) {
                    slots[slot] = {gpu::Vdp1MakeFragmentTarget(1000, false, false, 3, false, false, false, false),
                                   static_cast<uint32>(srng.Next() & 0xFFFF)};
                    ++k;
                }
            }
            g.Times().Clear();
            REQUIRE(g.ResolveFragments(slots, 0));
            std::printf("VDP1 GPU one word, %u fragments (%s): %s\n", perWord, device->Properties().deviceName,
                        g.Times().Format().c_str());
        }
    }
    CloseAndCheckValidation(device);
}
