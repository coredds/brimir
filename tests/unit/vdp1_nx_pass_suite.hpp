#pragma once

// The N x VDP1 pass suite's runner-independent part (test_gpu_vdp1_nx_passes.cpp on Vulkan, test_gl_vdp1_nx_passes.cpp
// on OpenGL): the reference's expectations for an N x sub-batch, the comparisons of the passes' buffers with them, the
// op-list replay through the passes and the references, the hand-made scenes, and the bodies of the hand-made scene,
// resolve and consistency cases as templates over a runner G:
//   enum Buf { Commands, Spans, Vram, FbWrites, Fragments, UnitCounts, Bucket, Fbram, ScanSums, UnitOffsets,
//              BatchState, FbramNx };
//   bool Ok(); uint32 Scale(); uint32 UnitCount();
//   template <class T> const T *Map(Buf);  // the buffer's words once the passes before wrote them; valid until the
//                                          // next call
//   void Copy(Buf, const void *, size_t, size_t offset = 0);
//   Reset, SetFbram, SetSurface, CompareSurface, CompareUnits, CountsZero, SubBatch(pc, afterRaster, afterScatter),
//   ResolveFragments, Erase, FbWrite, Rebuild (each pass's submit; false when it failed), Times().
// Every Map use here is a read: VDP1 VRAM is written with Copy.

#include "catch_amalgamated.hpp"

#include "nx_test_scale.hpp"
#include "vdp1_nx_reference.hpp"
#include "vdp1_raster_reference.hpp"
#include "vdp1_scenario.hpp"

#include <gpu/vdp1/vdp1_bindings.hpp>
#include <gpu/vdp1/vdp1_front.hpp>
#include <gpu/vdp1/vdp1_nx_front.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace brimir::test::vdp1nxpass {

using namespace brimir::test::vdp1scene;
namespace nx = brimir::test::vdp1nx;

enum class Pass : uint32 {
    Raster, BatchRange, Bucket, BucketSums, BucketSumsAdd, Scatter, Resolve, ResolveLarge, Erase, FbWrite, Rebuild, Count
};
inline constexpr uint32 kPassCount = static_cast<uint32>(Pass::Count);
inline constexpr const char *kPassNames[kPassCount] = {"raster_nx",  "batch_range", "bucket",   "bucket_sums_nx",
                                                       "bucket_sums_nx_add", "scatter", "resolve_nx",
                                                       "resolve_large_nx", "erase_nx",
                                                       "fb_write_nx", "rebuild_nx"};

struct Timings {
    std::array<double, kPassCount> ms{};
    std::array<uint64, kPassCount> dispatches{};
    void Clear() {
        ms.fill(0);
        dispatches.fill(0);
    }
    double Total() const;
    std::string Format() const;
};

vdp::SpriteFB &Slice(ref::Fbram &fb, uint32 slice);
const vdp::SpriteFB &Slice(const ref::Fbram &fb, uint32 slice);

// -----------------------------------------------------------------------------
// Reference expectations

// raster_nx's expected output for a sub-batch: every slot, the counts per N x unit, the hull of the units; and the
// reference's fragments for its resolve
struct NxRasterExpectation {
    std::vector<gpu::Vdp1Fragment> slots;
    std::vector<nx::NxFragment> fragments;
    std::map<uint32, std::vector<uint32>> units; // N x unit -> its slots, ascending
    uint32 maxPerUnit = 0;
    uint32 unitLo = 0, unitHi = 0;
};

NxRasterExpectation ExpectedRaster(uint32 n, const gpu::Vdp1OpList &ops, const gpu::Vdp1DrawBatch &b,
                                   const gpu::Vdp1NxArena &arena, const gpu::Vdp1NxSubBatch &sb, const uint8 *vram);

template <class G>
std::string CompareRaster(const NxRasterExpectation &e, G &g) {
    const auto *slots = g.template Map<gpu::Vdp1Fragment>(G::Fragments);
    for (size_t i = 0; i < e.slots.size(); ++i) {
        if (slots[i].target != e.slots[i].target || slots[i].color != e.slots[i].color) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "slot %zu: GPU %08X/%04X, reference %08X/%04X", i, slots[i].target,
                          slots[i].color, e.slots[i].target, e.slots[i].color);
            return buf;
        }
    }
    // The range accumulated by raster_nx is the hull of the units it counted, so equal ranges and equal counts inside
    // the range mean equal counts everywhere (the counts are zero between sub-batches)
    const uint32 *state = g.template Map<uint32>(G::BatchState);
    const uint32 hi = state[gpu::kBatchStateAccHi];
    const uint32 lo = hi != 0 ? ~state[gpu::kBatchStateAccLoInv] : 0;
    if (lo != e.unitLo || hi != e.unitHi) {
        return "unit range: GPU [" + std::to_string(lo) + ", " + std::to_string(hi) + "), reference [" +
               std::to_string(e.unitLo) + ", " + std::to_string(e.unitHi) + ")";
    }
    const uint32 *counts = g.template Map<uint32>(G::UnitCounts);
    auto it = e.units.begin();
    for (uint32 u = lo; u < hi && u < g.UnitCount(); ++u) {
        uint32 expected = 0;
        if (it != e.units.end() && it->first == u) {
            expected = static_cast<uint32>(it->second.size());
            ++it;
        }
        if (counts[u] != expected) {
            return "N x unit " + std::to_string(u) + " count: GPU " + std::to_string(counts[u]) + ", reference " +
                   std::to_string(expected);
        }
    }
    return {};
}

// After the scatter pass: the range, the accumulator reset, the indirect arguments, and each unit's bucket at the
// exclusive prefix of the range's counts holding exactly its slots
template <class G>
std::string CompareBuckets(const std::map<uint32, std::vector<uint32>> &units, uint32 unitLo, uint32 unitHi, G &g) {
    const uint32 *sums = g.template Map<uint32>(G::ScanSums);
    const uint32 *offsets = g.template Map<uint32>(G::UnitOffsets);
    const uint32 *bucket = g.template Map<uint32>(G::Bucket);
    const uint32 *state = g.template Map<uint32>(G::BatchState);
    const uint32 lo = state[gpu::kBatchStateUnitLo], hi = state[gpu::kBatchStateUnitHi];
    if (lo != unitLo || hi != unitHi) {
        return "batch range [" + std::to_string(lo) + ", " + std::to_string(hi) + ") differs from the hull";
    }
    if (state[gpu::kBatchStateAccLoInv] != 0 || state[gpu::kBatchStateAccHi] != 0) {
        return "the range accumulator was not reset";
    }
    const uint32 blocks = ((hi + 63) >> 6) - (lo >> 6);
    if (state[gpu::kBatchStateBucketArgs] != (blocks + 63) / 64 || state[gpu::kBatchStateBucketArgs + 1] != 1 ||
        state[gpu::kBatchStateResolveArgs] != std::min(hi - lo, gpu::kResolveGroupCount)) {
        return "indirect dispatch arguments do not match the range";
    }
    uint32 prefix = 0;
    for (const auto &[unit, slots] : units) {
        const uint32 end = sums[unit >> 6] + offsets[unit];
        if (end != prefix + slots.size()) {
            return "N x unit " + std::to_string(unit) + " bucket ends at " + std::to_string(end) + ", expected " +
                   std::to_string(prefix + slots.size());
        }
        std::vector<uint32> got(bucket + prefix, bucket + end);
        std::sort(got.begin(), got.end());
        if (got != slots) {
            return "N x unit " + std::to_string(unit) + " bucket holds other slots";
        }
        prefix = end;
    }
    return {};
}

// Op i of `ops` as an op list of its own (offsets rebased), for the native reference to replay op by op
gpu::Vdp1OpList SingleOp(const gpu::Vdp1OpList &ops, size_t i);

struct NxSceneStats {
    uint64 ops = 0, batches = 0, splitBatches = 0, subBatches = 0, slots = 0, fragments = 0, erases = 0,
           fbWriteRuns = 0;
    std::array<uint64, 3> spans{};
    uint32 maxPerUnit = 0;
    void Merge(const NxSceneStats &o);
};

// -----------------------------------------------------------------------------
// The replay

// Replays op lists at N x on the GPU (the production generator's sub-batches through the N x passes; erases and CPU
// write runs through erase_nx and fb_write_nx) and, op by op, on the references: native FBRAM (ReferenceVDP1, which the
// CPU write runs read) and the N x surface (RasterSpan over the same spans, Resolve, Erase, ApplyFbWrites). With
// `inspect`, each sub-batch's raster and bucket output and its units' words after its resolve, and the whole surface
// after every erase and write run; always the whole surface at the end of each list.
template <class G>
class NxRunner {
public:
    NxRunner(G &g, const ref::Fbram &initial, bool inspect, gpu::Vdp1NxLimits limits = {})
        : m_gpu(g)
        , m_n(g.Scale())
        , m_native(std::make_unique<ref::Fbram>(initial))
        , m_reference(*m_native)
        , m_surface(std::make_unique<nx::NxFbram>(g.Scale()))
        , m_vram(gpu::kVRAMBufferSize, 0)
        , m_inspect(inspect) {
        m_arena.limits = limits;
        m_surface->ReplicateFrom(initial);
        // The GPU surface starts from garbage and is rebuilt from native FBRAM by rebuild_nx
        nx::NxFbram garbage(m_n);
        for (auto &slice : garbage.slices) {
            for (size_t k = 0; k < slice.size(); ++k) {
                slice[k] = static_cast<uint16>(k * 0x9E37u + 0x1234u);
            }
        }
        g.Reset(initial, garbage);
        m_rebuildOk = g.Rebuild(0xFF);
    }

    std::string Replay(const gpu::Vdp1OpList &ops) {
        if (!m_rebuildOk) {
            return "rebuild_nx submit failed";
        }
        if (m_verify && stats.ops == 0) {
            const std::string d = m_gpu.CompareSurface(*m_surface);
            if (!d.empty()) {
                return "after rebuild_nx: " + d;
            }
        }
        for (size_t i = 0; i < ops.ops.size(); ++i) {
            const gpu::Vdp1Op &op = ops.ops[i];
            const std::string where = "op " + std::to_string(stats.ops++);
            if (m_verify) {
                m_reference.Replay(SingleOp(ops, i));
            }
            std::string diff;
            switch (op.kind) {
            case gpu::Vdp1OpKind::Draw: diff = Draw(ops, ops.batches[op.index]); break;
            case gpu::Vdp1OpKind::Erase: {
                ++stats.erases;
                const gpu::Vdp1ErasePushConstants &e = ops.erases[op.index];
                if (m_verify) {
                    nx::Erase(e, *m_surface);
                }
                if (!m_gpu.Erase(e)) {
                    diff = "erase_nx submit failed";
                }
                break;
            }
            case gpu::Vdp1OpKind::FbWrites: {
                ++stats.fbWriteRuns;
                const gpu::Vdp1FbWritePushConstants &run = ops.fbWriteRuns[op.index];
                const auto writes = std::span(ops.fbWrites).subspan(run.offset, run.count);
                if (m_verify) {
                    nx::ApplyFbWrites(writes, *m_surface);
                    m_gpu.SetFbram(*m_native); // the native run's result, as the native passes leave it
                }
                m_gpu.Copy(G::FbWrites, writes.data(), writes.size_bytes());
                if (!m_gpu.FbWrite({0, run.count})) {
                    diff = "fb_write_nx submit failed";
                }
                break;
            }
            }
            if (!diff.empty()) {
                return where + " " + diff;
            }
            // The whole surface at the end of the list and, when inspecting, after every erase and write run (a draw's
            // units are compared after each of its sub-batches)
            if (!m_verify || (i + 1 < ops.ops.size() && (!m_inspect || op.kind == gpu::Vdp1OpKind::Draw))) {
                continue;
            }
            if (!m_gpu.CountsZero()) {
                return where + ": unit counts not zero after the resolve";
            }
            const std::string d = m_gpu.CompareSurface(*m_surface);
            if (!d.empty()) {
                static constexpr const char *kKinds[] = {"draw", "erase", "CPU writes"};
                return where + " (" + kKinds[static_cast<uint32>(op.kind)] + "): " + d;
            }
        }
        return {};
    }

    const ref::Fbram &Native() const {
        return *m_native;
    }

    // GPU passes only (timings): no reference, no comparison
    void TimingOnly() {
        m_verify = false;
    }

    // VRAM before the first list (the N x expectation's and the GPU's)
    void SeedVram(const std::vector<uint8> &vram) {
        const size_t size = std::min(vram.size(), m_vram.size());
        std::copy_n(vram.begin(), size, m_vram.begin());
        m_gpu.Copy(G::Vram, vram.data(), size);
    }

    NxSceneStats stats;

private:
    std::string Draw(const gpu::Vdp1OpList &ops, const gpu::Vdp1DrawBatch &b) {
        ++stats.batches;
        for (uint32 k = 0; k < b.copyCount; ++k) {
            const gpu::Vdp1VramCopy &c = ops.vramCopies[b.firstCopy + k];
            std::memcpy(m_vram.data() + c.vramOffset, ops.arena.data() + c.arenaOffset, c.size);
            m_gpu.Copy(G::Vram, ops.arena.data() + c.arenaOffset, c.size, c.vramOffset);
        }
        m_gpu.Copy(G::Commands, ops.commands.data() + b.cmdOffset, b.cmdCount * sizeof(gpu::Vdp1CommandParams));
        const uint32 batchIndex = static_cast<uint32>(&b - ops.batches.data());
        m_arena.Clear();
        const auto subs = gpu::GenerateNx(ops, batchIndex, m_n, m_arena);
        stats.splitBatches += subs.size() > 1;
        for (size_t s = 0; s < subs.size(); ++s) {
            const gpu::Vdp1NxSubBatch &sb = subs[s];
            ++stats.subBatches;
            stats.slots += sb.slotCount;
            for (uint32 i = 0; i < sb.spanCount; ++i) {
                ++stats.spans[std::min<uint32>(gpu::Vdp1NxSpanKind(m_arena.spans[sb.spanOffset + i].flags), 2)];
            }
            m_gpu.Copy(G::Spans, m_arena.spans.data() + sb.spanOffset, sb.spanCount * sizeof(gpu::Vdp1NxSpan));
            const gpu::Vdp1BatchPushConstants pc{0, sb.spanCount, 0, sb.slotCount, b.drawFB & 1, m_n};
            if (!m_verify) {
                if (!m_gpu.SubBatch(pc)) {
                    return "sub-batch " + std::to_string(s) + ": submit failed";
                }
                continue;
            }
            NxRasterExpectation e = ExpectedRaster(m_n, ops, b, m_arena, sb, m_vram.data());
            stats.fragments += e.fragments.size();
            stats.maxPerUnit = std::max(stats.maxPerUnit, e.maxPerUnit);
            std::string passDiff;
            bool ok;
            if (m_inspect) {
                ok = m_gpu.SubBatch(
                    pc,
                    [&] {
                        const std::string d = CompareRaster(e, m_gpu);
                        passDiff = d.empty() ? "" : "raster_nx: " + d;
                    },
                    [&] {
                        if (passDiff.empty()) {
                            const std::string d = CompareBuckets(e.units, e.unitLo, e.unitHi, m_gpu);
                            passDiff = d.empty() ? "" : "bucket chain: " + d;
                        }
                    });
            } else {
                ok = m_gpu.SubBatch(pc);
            }
            nx::Resolve(b.drawFB & 1, std::move(e.fragments), *m_surface);
            if (!ok) {
                return "sub-batch " + std::to_string(s) + ": submit failed";
            }
            if (!passDiff.empty()) {
                return "sub-batch " + std::to_string(s) + " " + passDiff;
            }
            if (m_inspect) {
                const std::string d = m_gpu.CompareUnits(e.units, b.drawFB & 1, *m_surface);
                if (!d.empty()) {
                    return "sub-batch " + std::to_string(s) + " resolve_nx: " + d;
                }
            }
        }
        return {};
    }

    G &m_gpu;
    uint32 m_n;
    std::unique_ptr<ref::Fbram> m_native;
    ref::ReferenceVDP1 m_reference;
    std::unique_ptr<nx::NxFbram> m_surface;
    std::vector<uint8> m_vram;
    gpu::Vdp1NxArena m_arena;
    bool m_inspect;
    bool m_verify = true;
    bool m_rebuildOk = false;
};

// A scenario's op lists through the GPU N x passes and the references op by op; the final GPU surface also against the
// reference driver's own replay (ReferenceNx: its generator, the default rules)
template <class G>
std::string RunScene(G &g, const Scenario &s, bool inspect, NxSceneStats *stats = nullptr,
                     gpu::Vdp1NxLimits limits = {}) {
    std::vector<gpu::Vdp1OpList> lists;
    RunReference(s, {}, 0, [&](const gpu::Vdp1OpList &ops) { lists.push_back(ops); });
    auto initial = std::make_unique<ref::Fbram>();
    FillMain(s, initial->main);
    NxRunner<G> runner(g, *initial, inspect, limits);
    for (size_t l = 0; l < lists.size(); ++l) {
        const std::string d = runner.Replay(lists[l]);
        if (!d.empty()) {
            return "list " + std::to_string(l) + " " + d;
        }
    }
    if (stats != nullptr) {
        stats->Merge(runner.stats);
    }
    auto native = std::make_unique<ref::Fbram>(*initial);
    auto surface = std::make_unique<nx::NxFbram>(g.Scale());
    surface->ReplicateFrom(*initial);
    nx::Options o;
    o.scale = g.Scale();
    o.subBatchSlots = limits.slots;
    o.subBatchSpans = limits.spans;
    nx::ReferenceNx r{*native, *surface, o};
    for (const gpu::Vdp1OpList &l : lists) {
        r.Replay(l);
    }
    const std::string d = g.CompareSurface(*surface);
    if (!d.empty()) {
        return "against ReferenceNx: " + d;
    }
    return CompareFbram(*native, runner.Native(), "ReferenceNx native", "op-by-op native").empty()
               ? std::string{}
               : "native references differ";
}

// colour mode 4 (8 bpp bank): transparent (0) and end-code (0xFF) texels among opaque ones
std::vector<uint8> CodeTexture(uint32 w, uint32 h, uint64 seed);

// Hand-made scenes: every span kind and the rect directions, flips, shrinks, HSS and end codes, Gouraud, half-
// transparency and shadow, 8 bpp with MSB-on, meshes with transparent meshes on and off, double interlace, the
// deinterlaced alternate field, 13-bit wraps (replicate), lines and polylines (parallel lines), thin quads, user clip
std::vector<std::pair<std::string, Scenario>> HandScenes();

// -----------------------------------------------------------------------------
// The cases' bodies. `make(n)`: a std::unique_ptr<G> at scale n. `cpu`: the device renders on the CPU.

// The hand-made scenes inspected pass by pass at N = 2, 3, 4 (2 and 4 on a CPU device), then one cut into many small
// sub-batches
template <class G, class Make>
void CheckNxHandScenes(Make make, bool cpu) {
    NxSceneStats total;
    // N = 3 only on a GPU (a CPU device such as lavapipe runs 2 and 4; the random tables cover 3 there)
    for (uint32 n = 2; n <= MaxNxTestScale(); n += cpu ? 2 : 1) {
        const std::unique_ptr<G> runner = make(n);
        G &g = *runner;
        REQUIRE(g.Ok());
        for (const auto &[name, s] : HandScenes()) {
            CAPTURE(n, name);
            NxSceneStats stats;
            CHECK(RunScene(g, s, true, &stats) == "");
            CHECK(stats.batches > 0);
            total.Merge(stats);
        }
        // a scene cut into many small sub-batches (capacities lowered)
        CAPTURE(n);
        NxSceneStats split;
        CHECK(RunScene(g, HandScenes()[0].second, true, &split, {4000, 16}) == "");
        CHECK(split.splitBatches > 0);
        total.Merge(split);
        UNSCOPED_INFO("N=" << n << " timings: " << g.Times().Format());
    }
    UNSCOPED_INFO("spans rect " << total.spans[0] << " quad " << total.spans[1] << " replicate " << total.spans[2]
                                << ", sub-batches " << total.subBatches << ", fragments " << total.fragments);
    CHECK(total.spans[0] > 0);
    CHECK(total.spans[1] > 0);
    CHECK(total.spans[2] > 0);
}

// Order-sensitive targets (half-transparency, shadow, MSB-on, 8 bpp bytes, meshes) on few N x units: both sides of
// the small/large boundary, many windows, and one deep unit (260,000 at 4x, 40,000 below); plus units at both ends of
// the N x unit space so the range covers all N^2 * 262,144 units (bucket groups over 16 blocks, 16 sum chunks, 16
// resolve rounds at 4x). `cpu` drops the GPU time bound; `light` (OpenGL on a CPU device) runs N = 2 and 4 with
// 40,000 fragments on the deep unit at every N.
template <class G, class Make>
void CheckNxResolveSets(Make make, bool cpu, bool light = false) {
    TestRng rng{4242};
    for (uint32 n = 2; n <= MaxNxTestScale(); n += light ? 2 : 1) {
        CAPTURE(n);
        const std::unique_ptr<G> runner = make(n);
        G &g = *runner;
        REQUIRE(g.Ok());
        const uint32 units = g.UnitCount();
        const uint32 deep = n == 4 && !light ? 260000 : 40000;
        struct UnitLoad {
            uint32 unit, count;
        };
        const std::vector<UnitLoad> loads = {
            {0, 3},
            {units - 1, 2},
            {gpu::Vdp1NxUnit(0x20000 | 777, n * n - 1, n), 33},
            {gpu::Vdp1NxUnit(5000, 1, n), 2049},
            {gpu::Vdp1NxUnit(0x20000 | 54321, n + 1, n), deep},
            {gpu::Vdp1NxUnit(54321, n + 1, n), 32},
        };
        uint32 total = 0;
        for (const UnitLoad &l : loads) {
            total += l.count;
        }
        for (const uint32 drawFB : {0u, 1u}) {
            CAPTURE(drawFB);
            std::vector<gpu::Vdp1Fragment> slots(total + total / 4, gpu::Vdp1Fragment{0, 0});
            std::vector<uint32> order(slots.size());
            for (uint32 i = 0; i < order.size(); ++i) {
                order[i] = i;
            }
            for (size_t i = order.size(); i > 1; --i) {
                std::swap(order[i - 1], order[rng.Next() % i]);
            }
            size_t next = 0;
            for (const UnitLoad &l : loads) {
                for (uint32 k = 0; k < l.count; ++k) {
                    const uint32 kind = static_cast<uint32>(rng.Range(0, 99));
                    const bool tm = rng.Chance(40);
                    const uint32 nativeUnit = l.unit / (n * n);
                    const uint32 native =
                        gpu::Vdp1MakeFragmentTarget(nativeUnit & gpu::kWordIndexMask, (nativeUnit >> 17) != 0,
                                                    rng.Chance(50), static_cast<uint32>(rng.Range(1, 3)),
                                                    tm && rng.Chance(40), kind < 3, kind >= 3 && kind < 12, tm);
                    slots[order[next++]] = {gpu::Vdp1MakeNxFragmentTarget(l.unit, native),
                                            static_cast<uint32>(rng.Next() & 0xFFFF)};
                }
            }
            auto initial = std::make_unique<ref::Fbram>();
            for (uint32 s = 0; s < 2; ++s) {
                for (size_t i = 0; i < initial->main[s].size(); ++i) {
                    initial->main[s][i] = static_cast<uint8>(rng.Next() | (i % 2 == 0 ? 0x80 : 0));
                    initial->alt[s][i] = static_cast<uint8>(rng.Next());
                    initial->mesh[0][s][i] = static_cast<uint8>(rng.Next());
                    initial->mesh[1][s][i] = static_cast<uint8>(rng.Next());
                }
            }
            auto surface = std::make_unique<nx::NxFbram>(n);
            surface->ReplicateFrom(*initial);
            // sub-texels that differ from their native word, so a wrong sub-texel shows
            for (auto &slice : surface->slices) {
                for (size_t k = 0; k < slice.size(); k += 3) {
                    slice[k] ^= static_cast<uint16>(k * 0x2545u);
                }
            }
            g.Reset(*initial, *surface);
            g.Times().Clear();
            const auto start = std::chrono::steady_clock::now();
            REQUIRE(g.ResolveFragments(slots, drawFB));
            const double wallMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            UNSCOPED_INFO("N=" << n << " " << deep << " on one unit: " << g.Times().Format() << "; wall " << wallMs
                               << " ms");
            // Bounded: under 1 s of GPU time on a GPU; the submit well within any device-loss timeout
            if (!cpu && g.Times().dispatches[static_cast<uint32>(Pass::Resolve)] != 0) {
                CHECK(g.Times().Total() < 1000.0);
            }
            CHECK(wallMs < 30000.0);
            std::vector<nx::NxFragment> fragments;
            for (uint32 i = 0; i < slots.size(); ++i) {
                if (gpu::Vdp1FragLive(slots[i].target)) {
                    const uint32 unit = gpu::Vdp1NxFragUnit(slots[i].target);
                    const uint32 nativeUnit = unit / (n * n);
                    fragments.push_back({i, (gpu::Vdp1NxFragNativeTarget(slots[i].target) & ~gpu::kFragLiveBit) |
                                                nativeUnit,
                                         unit - nativeUnit * n * n, slots[i].color});
                }
            }
            const nx::NxResolveStats rs = nx::Resolve(drawFB, fragments, *surface);
            CHECK(rs.maxPerUnit == deep);
            CHECK(g.CompareSurface(*surface) == "");
            CHECK(g.CountsZero());
            const uint32 *state = g.template Map<uint32>(G::BatchState);
            CHECK(state[gpu::kBatchStateUnitLo] == 0);
            CHECK(state[gpu::kBatchStateUnitHi] == units);
            // ... and in descending key order the result differs (the sets are order-sensitive)
            auto reversed = std::make_unique<nx::NxFbram>(n);
            reversed->ReplicateFrom(*initial);
            for (auto &slice : reversed->slices) {
                for (size_t k = 0; k < slice.size(); k += 3) {
                    slice[k] ^= static_cast<uint16>(k * 0x2545u);
                }
            }
            nx::Resolve(drawFB, fragments, *reversed, nx::ResolveOrder::KeyDescendingForTesting);
            CHECK(g.CompareSurface(*reversed) != "");
        }
    }
}

// Research section 2: a native word's change by an erase or CPU writes applies to its whole N x block, masked as the
// native change (erase: the write limit stopping mid-row, the alternate field and the meshes; CPU writes: byte
// masks, the alternate-field mirror, records of one run overlapping); rebuild_nx replicates the native slices of its
// mask and leaves the others
template <class G, class Make>
void CheckNxConsistencyPasses(Make make) {
    TestRng rng{2718};
    for (uint32 n = 2; n <= MaxNxTestScale(); ++n) {
        CAPTURE(n);
        const std::unique_ptr<G> runner = make(n);
        G &g = *runner;
        REQUIRE(g.Ok());
        auto native = std::make_unique<ref::Fbram>();
        for (uint32 slice = 0; slice < 8; ++slice) {
            for (auto &b : Slice(*native, slice)) {
                b = static_cast<uint8>(rng.Next());
            }
        }
        auto surface = std::make_unique<nx::NxFbram>(n);
        for (auto &slice : surface->slices) {
            for (auto &w : slice) {
                w = static_cast<uint16>(rng.Next());
            }
        }
        g.Reset(*native, *surface);

        // Erases
        struct EraseCase {
            uint32 x1, x3, y1, y3, shift, limit, flags;
        };
        const EraseCase erases[] = {
            {4, 12, 10, 10, 9, 0xFFFFFFFFu, gpu::Vdp1MakeEraseFlags(0, false, false)},
            {0, 400, 0, 223, 9, 0xFFFFFFFFu, gpu::Vdp1MakeEraseFlags(1, false, true)},
            {8, 300, 100, 300, 9, 1000, gpu::Vdp1MakeEraseFlags(0, true, true)},           // stops mid-row
            {296, 428, 200, 511, 8, 0xFFFFFFFFu, gpu::Vdp1MakeEraseFlags(1, true, false)}, // overlapping rows
            {3, 333, 7, 9, 9, 401, gpu::Vdp1MakeEraseFlags(0, false, true)},               // mid-row, odd start
            {10, 10, 0, 5, 9, 0xFFFFFFFFu, gpu::Vdp1MakeEraseFlags(0, false, false)},      // empty
        };
        for (const EraseCase &c : erases) {
            CAPTURE(c.x1, c.x3, c.y1, c.y3, c.shift, c.limit, c.flags);
            const gpu::Vdp1ErasePushConstants e{c.x1, c.x3, c.y1, c.y3, static_cast<uint32>(rng.Next() & 0xFFFF),
                                                c.shift, c.limit, c.flags};
            nx::Erase(e, *surface);
            REQUIRE(g.Erase(e));
            CHECK(g.CompareSurface(*surface) == "");
        }

        // CPU write runs: few words (records collide within and across groups), byte and word masks, both
        // framebuffers, mirrored or not; native FBRAM is the run's in-order result
        for (const uint32 count : {1u, 63u, 64u, 65u, 1000u, 20000u}) {
            CAPTURE(count);
            std::vector<gpu::Vdp1FbWrite> writes;
            for (uint32 k = 0; k < count; ++k) {
                const uint32 word = rng.Chance(70) ? static_cast<uint32>(rng.Range(0, 40))
                                                   : static_cast<uint32>(rng.Next() & 0x1FFFF);
                static constexpr uint32 kMasks[] = {0xFF00, 0x00FF, 0xFFFF};
                writes.push_back(
                    {gpu::Vdp1MakeFbWriteAddress(word, static_cast<uint32>(rng.Range(0, 1)), rng.Chance(40)),
                     static_cast<uint32>(rng.Next() & 0xFFFF), rng.Pick(kMasks), 0});
            }
            ref::ApplyFbWrites(writes, *native);
            nx::ApplyFbWrites(writes, *surface);
            g.SetFbram(*native);
            g.Copy(G::FbWrites, writes.data(), writes.size() * sizeof(gpu::Vdp1FbWrite));
            REQUIRE(g.FbWrite({0, count}));
            CHECK(g.CompareSurface(*surface) == "");
        }

        // Rebuild per slice mask
        for (const uint32 mask : {0x01u, 0x0Cu, 0xA5u, 0x00u, 0xFFu}) {
            CAPTURE(mask);
            for (uint32 slice = 0; slice < 8; ++slice) {
                for (auto &b : Slice(*native, slice)) {
                    b = static_cast<uint8>(rng.Next());
                }
            }
            g.SetFbram(*native);
            nx::NxFbram replicated(n);
            replicated.ReplicateFrom(*native);
            for (uint32 slice = 0; slice < 8; ++slice) {
                if ((mask >> slice) & 1) {
                    surface->slices[slice] = replicated.slices[slice];
                }
            }
            REQUIRE(g.Rebuild(mask));
            CHECK(g.CompareSurface(*surface) == "");
        }
        UNSCOPED_INFO("N=" << n << " timings: " << g.Times().Format());
    }
}

} // namespace brimir::test::vdp1nxpass
