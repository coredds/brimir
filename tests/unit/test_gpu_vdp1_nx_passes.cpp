// The N x VDP1 compute passes (GPU stage 3: src/gpu/shaders/vdp1/cs_vdp1_raster_nx, bucket_sums_nx(_add), resolve_nx,
// erase_nx, fb_write_nx, rebuild_nx, with the native batch_range, bucket and scatter) on a device against the CPU
// reference of the N x rasteriser (vdp1_nx_reference.hpp), pass by pass, at N = 2, 3 and 4:
// - raster_nx: every slot of each N x sub-batch (the reference's fragment at its key with its N x target, 0 elsewhere),
//   the per-N x-unit counts and the unit range equal the reference's RasterSpan over the production generator's spans
//   (vdp1_nx_front.hpp GenerateNx);
// - bucket chain: the range, the indirect arguments, each unit's bucket at the exclusive prefix of the counts holding
//   exactly its slots (ranges up to all N^2 * 262,144 units: bucket groups over many blocks, two-level sums);
// - resolve_nx: the N x surface (all eight slices) equals the reference's Resolve, the counts are zero again, also for
//   more than 250,000 fragments on one N x unit;
// - erase_nx, fb_write_nx, rebuild_nx: the N x surface equals the CPU model of research section 2 (the reference's N x
//   Erase and ApplyFbWrites; replication of the native slices of a mask).
// Inputs: hand-made scenes through the front half (every span kind, rect directions, HSS and end codes, Gouraud, 8 bpp
// with MSB-on, meshes, double interlace, 13-bit wraps), seeded random tables (vdp1_scenario.hpp; some with small N x
// sub-batch capacities), synthetic fragment sets, and the Task 1 captures ([.captures], BRIMIR_VDP1_CAPTURES). Each
// scene's final N x surface also equals the reference driver's own replay (ReferenceNx: its generator and driver).
// [gpu]: SKIP without a device. The random tables default to 60 seeds (6 on a CPU device such as lavapipe);
// BRIMIR_VDP1_NX_GPU_SEEDS=N runs N. With BRIMIR_VK_SYNC_VALIDATION=1 synchronization validation runs too.
// The expectations, the replay, the hand-made scenes and the hand-made scene, resolve and consistency cases' bodies are
// the N x pass suite's (vdp1_nx_pass_suite.hpp), which test_gl_vdp1_nx_passes.cpp runs on OpenGL.
#include "catch_amalgamated.hpp"

#include "gpu_test_device.hpp"
#include "vdp1_nx_pass_suite.hpp"
#include "vdp1_nx_reference.hpp"
#include "vdp1_raster_reference.hpp"
#include "vdp1_scenario.hpp"

#include <gpu/shaders/generated/vdp1_batch_range.spv.h>
#include <gpu/shaders/generated/vdp1_bucket.spv.h>
#include <gpu/shaders/generated/vdp1_bucket_sums_nx.spv.h>
#include <gpu/shaders/generated/vdp1_bucket_sums_nx_add.spv.h>
#include <gpu/shaders/generated/vdp1_erase_nx.spv.h>
#include <gpu/shaders/generated/vdp1_fb_write_nx.spv.h>
#include <gpu/shaders/generated/vdp1_raster_nx.spv.h>
#include <gpu/shaders/generated/vdp1_rebuild_nx.spv.h>
#include <gpu/shaders/generated/vdp1_resolve_nx.spv.h>
#include <gpu/shaders/generated/vdp1_scatter.spv.h>
#include <gpu/vdp1/vdp1_bindings.hpp>
#include <gpu/vdp1/vdp1_front.hpp>
#include <gpu/vdp1/vdp1_nx_front.hpp>
#include <gpu/vdp1/vdp1_op_dump.hpp>
#include <gpu/vk_util.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace brimir::test::vdp1scene;
using namespace brimir::test::vdp1nxpass;
namespace vu = brimir::gpu::vk_util;
namespace sh = brimir::gpu::shaders;
using brimir::gpu::VulkanDevice;
using brimir::test::CloseAndCheckValidation;
using brimir::test::MaxNxTestScale;
using brimir::test::OpenDevice;

// The N x passes at one scale with their buffers (host-visible; device-local when asked and available), one descriptor
// set per pipeline. Every submit starts with a barrier from host and earlier compute writes and ends with one to host
// reads; consecutive passes are separated by compute-to-compute barriers (indirect argument reads included).
class GpuVdp1Nx {
public:
    enum Buf : uint32 {
        Commands, Spans, Vram, FbWrites, Fragments, UnitCounts, Bucket, Fbram, ScanSums, UnitOffsets, BatchState, FbramNx,
        kBufCount
    };
    enum class Memory { HostCached, DeviceLocal };

    GpuVdp1Nx(VulkanDevice &device, uint32 scale, Memory memory = Memory::HostCached)
        : m_device(device)
        , m_scale(scale) {
        m_ok = Init(memory);
    }
    ~GpuVdp1Nx() {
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
    uint32 Scale() const {
        return m_scale;
    }
    uint32 UnitCount() const {
        return gpu::Vdp1NxUnitCount(m_scale);
    }
    template <typename T>
    T *Map(Buf b) {
        return static_cast<T *>(m_buffers[b].mapped);
    }
    Timings &Times() {
        return m_timings;
    }

    void Copy(Buf b, const void *data, size_t size, size_t offset = 0) {
        REQUIRE(offset + size <= m_buffers[b].size);
        if (size != 0) {
            std::memcpy(static_cast<uint8 *>(m_buffers[b].mapped) + offset, data, size);
        }
    }

    // VRAM zero, counts zero, native FBRAM and the N x surface as given
    void Reset(const ref::Fbram &native, const nx::NxFbram &surface) {
        std::memset(Map<uint8>(Vram), 0, gpu::kVRAMBufferSize);
        std::memset(Map<uint8>(UnitCounts), 0, gpu::Vdp1NxUnitCountsBufferSize(m_scale));
        SetFbram(native);
        SetSurface(surface);
    }
    void SetFbram(const ref::Fbram &fb) {
        uint8 *p = Map<uint8>(Fbram);
        for (uint32 slice = 0; slice < 8; ++slice) {
            std::memcpy(p + slice * gpu::kFbramSliceSize, Slice(fb, slice).data(), gpu::kFbramSliceSize);
        }
    }
    // The surface's words big-endian, as FBRAM stores them
    void SetSurface(const nx::NxFbram &s) {
        REQUIRE(s.scale == m_scale);
        uint8 *p = Map<uint8>(FbramNx);
        for (uint32 slice = 0; slice < 8; ++slice) {
            const std::vector<uint16> &words = s.slices[slice];
            uint8 *out = p + gpu::Vdp1NxFbramByteAddress(slice, 0, m_scale);
            for (size_t k = 0; k < words.size(); ++k) {
                out[2 * k] = static_cast<uint8>(words[k] >> 8);
                out[2 * k + 1] = static_cast<uint8>(words[k]);
            }
        }
    }
    // First difference of the GPU surface from `s`, or ""
    std::string CompareSurface(const nx::NxFbram &s) {
        static constexpr const char *kSlices[8] = {"main fb0",    "main fb1",    "alt fb0",     "alt fb1",
                                                   "mesh[0] fb0", "mesh[0] fb1", "mesh[1] fb0", "mesh[1] fb1"};
        const uint8 *p = Map<uint8>(FbramNx);
        const uint32 sub = m_scale * m_scale;
        uint64 differing = 0;
        std::string first;
        for (uint32 slice = 0; slice < 8; ++slice) {
            const std::vector<uint16> &words = s.slices[slice];
            const uint8 *in = p + gpu::Vdp1NxFbramByteAddress(slice, 0, m_scale);
            for (size_t k = 0; k < words.size(); ++k) {
                const uint16 got = static_cast<uint16>((in[2 * k] << 8) | in[2 * k + 1]);
                if (got != words[k] && differing++ == 0) {
                    char buf[200];
                    const uint32 w = static_cast<uint32>(k / sub);
                    std::snprintf(buf, sizeof(buf), "%s native word 0x%05X (x %u, y %u at 512) sub %u: GPU %04X, reference %04X",
                                  kSlices[slice], w, w % 512, w / 512, static_cast<uint32>(k % sub), got, words[k]);
                    first = buf;
                }
            }
        }
        return differing == 0 ? std::string{} : first + " (" + std::to_string(differing) + " words differ)";
    }
    // The words of N x units `units` of draw framebuffer `fb` (the main or alternate slice and the field's mesh slice)
    // against `s`, and their counts zero; "" when equal
    std::string CompareUnits(const std::map<uint32, std::vector<uint32>> &units, uint32 fb, const nx::NxFbram &s) {
        const uint8 *p = Map<uint8>(FbramNx);
        const uint32 *counts = Map<uint32>(UnitCounts);
        const uint32 sub = m_scale * m_scale;
        for (const auto &[unit, slots] : units) {
            if (counts[unit] != 0) {
                return "N x unit " + std::to_string(unit) + ": count not zero after the resolve";
            }
            const uint32 native = unit / sub;
            const uint32 index = (native & gpu::kWordIndexMask) * sub + unit % sub;
            const uint32 alt = (native >> 17) & 1;
            for (const uint32 slice : {alt != 0 ? gpu::Vdp1AltSlice(fb) : gpu::Vdp1MainSlice(fb), gpu::Vdp1MeshSlice(alt, fb)}) {
                const uint8 *in = p + gpu::Vdp1NxFbramByteAddress(slice, index, m_scale);
                const uint16 got = static_cast<uint16>((in[0] << 8) | in[1]);
                if (got != s.slices[slice][index]) {
                    char buf[160];
                    std::snprintf(buf, sizeof(buf), "N x unit %u (slice %u, native word 0x%05X, sub %u): GPU %04X, reference %04X",
                                  unit, slice, native & gpu::kWordIndexMask, unit % sub, got, s.slices[slice][index]);
                    return buf;
                }
            }
        }
        return {};
    }
    bool CountsZero() {
        const uint32 *c = Map<uint32>(UnitCounts);
        return std::all_of(c, c + UnitCount(), [](uint32 v) { return v == 0; });
    }

    // One N x sub-batch: raster_nx, then the bucket chain, then resolve_nx; with `afterRaster` / `afterScatter`, a submit
    // per stage and the callbacks between
    bool SubBatch(const gpu::Vdp1BatchPushConstants &pc, const std::function<void()> &afterRaster = {},
                  const std::function<void()> &afterScatter = {}) {
        const uint32 rasterGroups = (pc.spanCount + gpu::kWorkgroupSize - 1) / gpu::kWorkgroupSize;
        auto raster = [&](VkCommandBuffer cmd) {
            if (rasterGroups != 0) {
                Dispatch(cmd, Pass::Raster, &pc, rasterGroups);
            }
        };
        auto bucket = [&](VkCommandBuffer cmd) { BucketChain(cmd, pc); };
        auto resolve = [&](VkCommandBuffer cmd) { DispatchIndirect(cmd, Pass::Resolve, &pc, gpu::kBatchStateResolveArgs); };
        if (!afterRaster && !afterScatter) {
            return Submit([&](VkCommandBuffer cmd) {
                raster(cmd);
                bucket(cmd);
                resolve(cmd);
            });
        }
        if (!Submit(raster)) {
            return false;
        }
        if (afterRaster) {
            afterRaster();
        }
        if (!Submit(bucket)) {
            return false;
        }
        if (afterScatter) {
            afterScatter();
        }
        return Submit(resolve);
    }

    // The bucket chain and resolve_nx over a fragment buffer written here (counts and range computed here, as raster_nx
    // would)
    bool ResolveFragments(const std::vector<gpu::Vdp1Fragment> &slots, uint32 drawFB) {
        Copy(Fragments, slots.data(), slots.size() * sizeof(gpu::Vdp1Fragment));
        uint32 *counts = Map<uint32>(UnitCounts);
        uint32 lo = ~0u, hi = 0;
        for (const gpu::Vdp1Fragment &f : slots) {
            if (gpu::Vdp1FragLive(f.target)) {
                const uint32 unit = gpu::Vdp1NxFragUnit(f.target);
                ++counts[unit];
                lo = std::min(lo, unit);
                hi = std::max(hi, unit + 1);
            }
        }
        uint32 *state = Map<uint32>(BatchState);
        state[gpu::kBatchStateAccLoInv] = hi != 0 ? ~lo : 0;
        state[gpu::kBatchStateAccHi] = hi;
        const gpu::Vdp1BatchPushConstants pc{0, 0, 0, static_cast<uint32>(slots.size()), drawFB, m_scale};
        return Submit([&](VkCommandBuffer cmd) {
            BucketChain(cmd, pc);
            DispatchIndirect(cmd, Pass::Resolve, &pc, gpu::kBatchStateResolveArgs);
        });
    }

    bool Erase(const gpu::Vdp1ErasePushConstants &e) {
        if (e.x3 <= e.x1 || e.y3 < e.y1) {
            return true;
        }
        const gpu::Vdp1EraseNxPushConstants pc{e, m_scale};
        const uint32 gx = (e.x3 - e.x1 + gpu::kEraseGroupSize - 1) / gpu::kEraseGroupSize;
        const uint32 gy = (e.y3 - e.y1 + 1 + gpu::kEraseGroupSize - 1) / gpu::kEraseGroupSize;
        return Submit([&](VkCommandBuffer cmd) { Dispatch(cmd, Pass::Erase, &pc, gx, gy); });
    }

    // fb_write_nx over records [run.offset, + run.count) of the FbWrite buffer (native FBRAM holds the run's result)
    bool FbWrite(const gpu::Vdp1FbWritePushConstants &run) {
        const uint32 groups = (run.count + gpu::kWorkgroupSize - 1) / gpu::kWorkgroupSize;
        if (groups == 0) {
            return true;
        }
        const gpu::Vdp1FbWriteNxPushConstants pc{run, m_scale};
        return Submit([&](VkCommandBuffer cmd) { Dispatch(cmd, Pass::FbWrite, &pc, groups); });
    }

    bool Rebuild(uint32 sliceMask) {
        const gpu::Vdp1RebuildNxPushConstants pc{sliceMask, m_scale};
        return Submit([&](VkCommandBuffer cmd) { Dispatch(cmd, Pass::Rebuild, &pc, gpu::Vdp1RebuildNxGroups(m_scale), 8); });
    }

private:
    static constexpr uint32 kMaxQueries = 64;

    struct Pipe {
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        uint32 pushSize = 0;
    };

    void BucketChain(VkCommandBuffer cmd, const gpu::Vdp1BatchPushConstants &pc) {
        Dispatch(cmd, Pass::BatchRange, nullptr, 1);
        DispatchIndirect(cmd, Pass::Bucket, nullptr, gpu::kBatchStateBucketArgs);
        Dispatch(cmd, Pass::BucketSums, &pc, m_scale * m_scale);
        Dispatch(cmd, Pass::BucketSumsAdd, &pc, m_scale * m_scale);
        const uint32 scatterGroups = (pc.fragmentCount + gpu::kScatterSlotsPerGroup - 1) / gpu::kScatterSlotsPerGroup;
        if (scatterGroups != 0) {
            Dispatch(cmd, Pass::Scatter, &pc, scatterGroups);
        }
    }

    static std::span<const uint32_t> TrialSpv(std::span<const uint32_t> normal) {
        static std::vector<uint32_t> words;
        const char *path = std::getenv("TRIAL_SPV");
        if (path == nullptr) {
            return normal;
        }
        if (words.empty()) {
            std::FILE *f = std::fopen(path, "rb");
            REQUIRE(f != nullptr);
            uint32_t w = 0;
            while (std::fread(&w, 4, 1, f) == 1) {
                words.push_back(w);
            }
            std::fclose(f);
        }
        return words;
    }
    bool Init(Memory memory) {
        const auto &vk = m_device.Table();
        const std::array<uint32, kBufCount> bindings{
            gpu::kBindingCommands, gpu::kBindingSpans,    gpu::kBindingVRAM,    gpu::kBindingFbWrites,
            gpu::kBindingFragments, gpu::kBindingUnitCounts, gpu::kBindingBucket, gpu::kBindingFbram,
            gpu::kBindingScanSums, gpu::kBindingUnitOffsets, gpu::kBindingBatchState, gpu::kBindingFbramNx};
        const std::array<uint32, kBufCount> sizes{
            gpu::kCommandBufferSize,  gpu::kSpanBufferSize,       gpu::kVRAMBufferSize,   gpu::kFbWriteBufferSize,
            gpu::kFragmentBufferSize, gpu::Vdp1NxUnitCountsBufferSize(m_scale), gpu::kBucketBufferSize,
            gpu::kFbramBufferSize,    gpu::Vdp1NxScanSumsBufferSize(m_scale),   gpu::Vdp1NxUnitCountsBufferSize(m_scale),
            gpu::kBatchStateBufferSize, gpu::Vdp1NxFbramBufferSize(m_scale)};
        constexpr VkMemoryPropertyFlags kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        const VkMemoryPropertyFlags preferred =
            kHost | (memory == Memory::DeviceLocal ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        for (uint32 b = 0; b < kBufCount; ++b) {
            m_bindingOf[b] = bindings[b];
            const VkBufferUsageFlags usage =
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | (b == BatchState ? VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT : 0u);
            VkResult r = vu::CreateBuffer(m_device, sizes[b], usage, preferred, m_buffers[b]);
            if (r != VK_SUCCESS) {
                r = vu::CreateBuffer(m_device, sizes[b], usage, kHost, m_buffers[b]);
            }
            if (r != VK_SUCCESS || m_buffers[b].mapped == nullptr) {
                return false;
            }
            std::memset(m_buffers[b].mapped, 0, sizes[b]);
        }

        struct PassDesc {
            std::span<const uint32_t> spirv;
            std::span<const gpu::Binding> bindings;
            uint32 pushSize;
        };
        const std::array<PassDesc, kPassCount> passes{{
            {TrialSpv(sh::kVdp1RasterNxSpv), gpu::kRasterNxBindings, sizeof(gpu::Vdp1BatchPushConstants)},
            {sh::kVdp1BatchRangeSpv, gpu::kBatchRangeBindings, 0},
            {sh::kVdp1BucketSpv, gpu::kBucketBindings, 0},
            {sh::kVdp1BucketSumsNxSpv, gpu::kBucketSumsNxBindings, sizeof(gpu::Vdp1BatchPushConstants)},
            {sh::kVdp1BucketSumsNxAddSpv, gpu::kBucketSumsNxBindings, sizeof(gpu::Vdp1BatchPushConstants)},
            {sh::kVdp1ScatterSpv, gpu::kScatterBindings, sizeof(gpu::Vdp1BatchPushConstants)},
            {sh::kVdp1ResolveNxSpv, gpu::kResolveNxBindings, sizeof(gpu::Vdp1BatchPushConstants)},
            {sh::kVdp1EraseNxSpv, gpu::kEraseNxBindings, sizeof(gpu::Vdp1EraseNxPushConstants)},
            {sh::kVdp1FbWriteNxSpv, gpu::kFbWriteNxBindings, sizeof(gpu::Vdp1FbWriteNxPushConstants)},
            {sh::kVdp1RebuildNxSpv, gpu::kRebuildNxBindings, sizeof(gpu::Vdp1RebuildNxPushConstants)},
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
            std::vector<VkDescriptorSetLayoutBinding> layoutBindings;
            for (const gpu::Binding &b : p.bindings) {
                layoutBindings.push_back(
                    {b.binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
            }
            const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, p.pushSize};
            pipe.pushSize = p.pushSize;
            if (vu::CreateDescriptorSetLayout(m_device, layoutBindings, pipe.setLayout) != VK_SUCCESS ||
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
        vu::GlobalBarrier(m_device, cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    }

    bool Submit(const std::function<void(VkCommandBuffer)> &record) {
        const auto &vk = m_device.Table();
        const VkDevice dev = m_device.Device();
        m_queryCount = 0;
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
            if (vk.vkGetQueryPoolResults(dev, m_queries, 0, m_queryCount, sizeof(stamps), stamps.data(), sizeof(uint64_t),
                                         VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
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
    uint32 m_scale;
    bool m_ok = false;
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

} // namespace

// =====================================================================================================================

TEST_CASE("VDP1 N x passes: hand-made scenes equal the reference pass by pass at N = 2, 3, 4", "[gpu][vdp1][nx][passes]") {
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    CheckNxHandScenes<GpuVdp1Nx>([&](uint32 n) { return std::make_unique<GpuVdp1Nx>(*device, n); },
                                 IsCpuDevice(*device));
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 N x passes: random command tables through the generator equal the reference", "[gpu][vdp1][nx][passes]") {
    // The seeded tables of the native tests (every command type and colour mode, draw modes, Gouraud, meshes, MSB-on,
    // 8 bpp, double interlace, end codes, HSS, clipping, erases, CPU writes, swaps, batch limits), N cycling 2, 3, 4,
    // every fourth with small N x sub-batch capacities; every other table inspected pass by pass
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        std::array<std::unique_ptr<GpuVdp1Nx>, 3> gpus;
        const uint32 maxScale = MaxNxTestScale();
        for (uint32 n = 2; n <= maxScale; ++n) {
            gpus[n - 2] = std::make_unique<GpuVdp1Nx>(*device, n);
            REQUIRE(gpus[n - 2]->Ok());
        }
        uint64 seeds = IsCpuDevice(*device) ? 6 : 60;
        if (const char *env = std::getenv("BRIMIR_VDP1_NX_GPU_SEEDS")) {
            seeds = std::strtoull(env, nullptr, 10);
        }
        const auto t0 = std::chrono::steady_clock::now();
        NxSceneStats stats;
        uint64 mismatches = 0;
        Coverage cov;
        for (uint64 seed = 1; seed <= seeds; ++seed) {
            const Scenario s = RandomScenario(seed, cov);
            const uint32 n = 2 + static_cast<uint32>(seed % (maxScale - 1));
            const gpu::Vdp1NxLimits limits =
                seed % 4 == 0 ? gpu::Vdp1NxLimits{2000 + static_cast<uint32>(seed % 3000), 16 + static_cast<uint32>(seed % 48)}
                              : gpu::Vdp1NxLimits{};
            std::string d;
            try {
                d = RunScene(*gpus[n - 2], s, seed % 2 == 1, &stats, limits);
            } catch (const std::exception &e) {
                d = std::string("exception: ") + e.what();
            }
            if (!d.empty() && mismatches++ < 5) {
                UNSCOPED_INFO("seed " << seed << " N=" << n << ": " << d);
            }
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        UNSCOPED_INFO("seeds " << seeds << " in " << seconds << " s: ops " << stats.ops << ", batches " << stats.batches
                               << ", sub-batches " << stats.subBatches << ", slots " << stats.slots << ", fragments "
                               << stats.fragments << ", erases " << stats.erases << ", write runs "
                               << stats.fbWriteRuns << ", max per N x unit " << stats.maxPerUnit);
        CHECK(mismatches == 0);
        CHECK(stats.splitBatches > 0);
        CHECK(stats.erases > 0);
        CHECK(stats.fbWriteRuns > 0);
        CHECK(stats.spans[0] > 0);
        CHECK(stats.spans[1] > 0);
        CHECK(stats.spans[2] > 0);
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 N x resolve: synthetic fragment sets and more than 250000 fragments on one N x unit",
          "[gpu][vdp1][nx][passes]") {
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    CheckNxResolveSets<GpuVdp1Nx>([&](uint32 n) { return std::make_unique<GpuVdp1Nx>(*device, n); },
                                  IsCpuDevice(*device));
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 N x consistency passes: erase_nx, fb_write_nx and rebuild_nx equal the CPU model",
          "[gpu][vdp1][nx][passes]") {
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    CheckNxConsistencyPasses<GpuVdp1Nx>([&](uint32 n) { return std::make_unique<GpuVdp1Nx>(*device, n); });
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 N x passes on captured frames (BRIMIR_VDP1_CAPTURES)", "[gpu][vdp1][nx][passes][.captures]") {
    // Every vdp1ops_*.bin under the directory (the Task 1 captures) at N = 2, 3, 4: the lists through the GPU N x
    // passes and the references (host-cached memory); the final N x surface equals the op-by-op reference's and the
    // reference driver's own replay. Then the GPU passes alone on device-local memory (the second of two runs), the
    // GPU time per pass printed
    const char *dir = std::getenv("BRIMIR_VDP1_CAPTURES");
    if (dir == nullptr) {
        SKIP("BRIMIR_VDP1_CAPTURES not set");
    }
    std::vector<std::filesystem::path> paths;
    for (const auto &entry : std::filesystem::recursive_directory_iterator(dir)) {
        if (entry.path().extension() == ".bin" && entry.path().filename().string().rfind("vdp1ops_", 0) == 0) {
            paths.push_back(entry.path());
        }
    }
    std::sort(paths.begin(), paths.end());
    REQUIRE(!paths.empty());
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    for (const uint32 n : {2u, 3u, 4u}) {
        if (n > MaxNxTestScale()) {
            continue;
        }
        for (const auto &path : paths) {
            CAPTURE(n, path.string());
            gpu::Vdp1OpDump d;
            std::string error;
            REQUIRE(gpu::ReadVdp1OpDump(path.string(), d, &error));
            auto initial = std::make_unique<ref::Fbram>();
            for (uint32 slice = 0; slice < 8; ++slice) {
                std::memcpy(Slice(*initial, slice).data(), d.fbramStart.data() + slice * gpu::kFbramSliceSize,
                            gpu::kFbramSliceSize);
            }
            NxSceneStats stats;
            {
                // VRAM starts as captured (the N x expectation's and the GPU's; the native reference, which only the
                // CPU write runs read under their masks, starts zeroed)
                GpuVdp1Nx g(*device, n);
                REQUIRE(g.Ok());
                NxRunner runner(g, *initial, false);
                runner.SeedVram(d.vramStart);
                for (const auto &l : d.lists) {
                    CHECK(runner.Replay(l) == "");
                }
                stats = runner.stats;
                auto native = std::make_unique<ref::Fbram>(*initial);
                auto surface = std::make_unique<nx::NxFbram>(n);
                surface->ReplicateFrom(*initial);
                nx::ReferenceNx r{*native, *surface, nx::Options{.scale = n}, d.vramStart};
                for (const auto &l : d.lists) {
                    r.Replay(l);
                }
                CHECK(g.CompareSurface(*surface) == "");
            }
            GpuVdp1Nx g(*device, n, GpuVdp1Nx::Memory::DeviceLocal);
            REQUIRE(g.Ok());
            Timings t;
            for (int run = 0; run < 2; ++run) {
                NxRunner runner(g, *initial, false);
                runner.TimingOnly();
                runner.SeedVram(d.vramStart);
                g.Times().Clear();
                for (const auto &l : d.lists) {
                    CHECK(runner.Replay(l) == "");
                }
                t = g.Times();
            }
            std::printf("nx-passes: %-12s N=%u batches %llu sub-batches %llu slots %llu fragments %llu (max %u per "
                        "unit): GPU %.3f ms (%s)\n",
                        path.parent_path().filename().string().c_str(), n,
                        static_cast<unsigned long long>(stats.batches), static_cast<unsigned long long>(stats.subBatches),
                        static_cast<unsigned long long>(stats.slots), static_cast<unsigned long long>(stats.fragments),
                        stats.maxPerUnit, t.Total(), t.Format().c_str());
            std::fflush(stdout);
        }
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("VDP1 raster_nx skips a rect span whose native line is not horizontal and counts it", "[gpu][vdp1][nx][passes]") {
    // The reference throws on such a span (the generator never emits one); the shader writes its slots empty, draws
    // nothing for it and adds to g_batchState[kBatchStateBadRectSpans]; the valid rect row next to it is unaffected
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);
    {
        for (const uint32 n : {2u, 3u}) {
            if (n > MaxNxTestScale()) {
                continue;
            }
            CAPTURE(n);
            GpuVdp1Nx g(*device, n);
            REQUIRE(g.Ok());
            auto native = std::make_unique<ref::Fbram>();
            nx::NxFbram surface(n);
            g.Reset(*native, surface);
            gpu::Vdp1CommandParams c{};
            c.drawFlags = gpu::Vdp1MakeDrawFlags(0x00C0, 4, false, false);
            c.color = 0x83E0;
            c.sysClip = gpu::Vdp1Pack16(352, 255);
            g.Copy(GpuVdp1Nx::Commands, &c, sizeof(c));
            auto span = [&](CoordS32 a, CoordS32 b, uint32 slotBase) {
                return gpu::Vdp1NxSpan{static_cast<uint32>(a.x()), static_cast<uint32>(a.y()), static_cast<uint32>(b.x()),
                                       static_cast<uint32>(b.y()), 0, slotBase, 0,
                                       gpu::Vdp1MakeNxSpanFlags(gpu::kNxSpanRect, false, 0, 0)};
            };
            const uint32 slots = 16 * n;
            const gpu::Vdp1NxSpan spans[2] = {span({5, 10}, {20, 10}, 0), span({5, 5}, {5, 20}, slots)};
            g.Copy(GpuVdp1Nx::Spans, spans, sizeof(spans));
            const gpu::Vdp1BatchPushConstants pc{0, 2, 0, 2 * slots, 0, n};
            for (uint32 run = 1; run <= 2; ++run) {
                CAPTURE(run);
                REQUIRE(g.SubBatch(pc));
                const auto *fragments = g.Map<gpu::Vdp1Fragment>(GpuVdp1Nx::Fragments);
                if (std::getenv("TRIAL_DUMP") != nullptr) {
                    for (uint32 i = 0; i < 2 * slots; ++i) {
                        std::printf("%s%08X/%08X", i % 8 == 0 ? "\n" : " ", fragments[i].target, fragments[i].color);
                    }
                    std::printf("\n");
                    return;
                }
                for (uint32 i = 0; i < slots; ++i) {
                    CHECK(gpu::Vdp1FragLive(fragments[i].target));
                }
                for (uint32 i = slots; i < 2 * slots; ++i) {
                    CHECK(fragments[i].target == 0);
                }
                CHECK(g.Map<uint32>(GpuVdp1Nx::BatchState)[gpu::kBatchStateBadRectSpans] == run);
                CHECK(g.CountsZero());
            }
        }
    }
    CloseAndCheckValidation(device);
}
