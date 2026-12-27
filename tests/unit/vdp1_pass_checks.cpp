#include "vdp1_pass_checks.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>

namespace brimir::test::vdp1scene {

// -----------------------------------------------------------------------------
// Reference expectations

gpu::Vdp1OpList SingleOp(const gpu::Vdp1OpList &ops, size_t i) {
    gpu::Vdp1OpList out;
    const gpu::Vdp1Op &op = ops.ops[i];
    out.ops.push_back({op.kind, 0});
    out.segments.push_back({0, 1});
    switch (op.kind) {
    case gpu::Vdp1OpKind::Draw: {
        gpu::Vdp1DrawBatch b = ops.batches[op.index];
        out.commands.assign(ops.commands.begin() + b.cmdOffset, ops.commands.begin() + b.cmdOffset + b.cmdCount);
        out.spans.assign(ops.spans.begin() + b.spanOffset, ops.spans.begin() + b.spanOffset + b.spanCount);
        for (uint32 k = 0; k < b.copyCount; ++k) {
            gpu::Vdp1VramCopy c = ops.vramCopies[b.firstCopy + k];
            const uint32 at = static_cast<uint32>(out.arena.size());
            out.arena.insert(out.arena.end(), ops.arena.begin() + c.arenaOffset,
                             ops.arena.begin() + c.arenaOffset + c.size);
            c.arenaOffset = at;
            out.vramCopies.push_back(c);
        }
        b.cmdOffset = 0;
        b.spanOffset = 0;
        b.firstCopy = 0;
        out.batches.push_back(b);
        break;
    }
    case gpu::Vdp1OpKind::Erase: out.erases.push_back(ops.erases[op.index]); break;
    case gpu::Vdp1OpKind::CrackFill: out.crackFills.push_back(ops.crackFills[op.index]); break;
    case gpu::Vdp1OpKind::FbWrites: {
        const gpu::Vdp1FbWritePushConstants run = ops.fbWriteRuns[op.index];
        out.fbWrites.assign(ops.fbWrites.begin() + run.offset, ops.fbWrites.begin() + run.offset + run.count);
        out.fbWriteRuns.push_back({0, run.count});
        break;
    }
    }
    return out;
}

RasterExpectation ExpectedRaster(const gpu::Vdp1OpList &ops, const gpu::Vdp1DrawBatch &b, const uint8 *vram) {
    RasterExpectation e;
    e.slots.assign(b.fragmentCount, gpu::Vdp1Fragment{0, 0});
    e.counts.assign(gpu::kUnitCount, 0);
    std::vector<ref::Fragment> fragments;
    uint32 keys = 0;
    for (uint32 s = 0; s < b.spanCount; ++s) {
        const ref::Span span = ref::DecodeSpan(ops.spans[b.spanOffset + s]);
        const gpu::Vdp1CommandParams &c = ops.commands[b.cmdOffset + span.cmdIndex];
        const size_t before = fragments.size();
        ref::RasterSpan(ref::DecodeRasterState(c.rasterFlags, b.drawFB), ref::DecodeCommand(c), span, vram, {},
                        fragments);
        // The shader writes a span's fragments one after the other from its fragBase, in the keys' order
        uint32 slot = span.fragBase;
        for (size_t f = before; f < fragments.size(); ++f) {
            if (f > before && keys >= fragments[f].key) {
                throw std::logic_error("ExpectedRaster: a span's keys not in order");
            }
            keys = fragments[f].key;
            fragments[f].key = slot++;
        }
    }
    for (const ref::Fragment &f : fragments) {
        if (f.key >= b.fragmentCount) {
            throw std::logic_error("ExpectedRaster: a fragment key outside the batch's slots");
        }
        e.slots[f.key] = {f.target | gpu::kFragLiveBit, f.color};
        const uint32 unit = f.target & gpu::kFragUnitMask;
        e.maxPerUnit = std::max(e.maxPerUnit, ++e.counts[unit]);
        e.unitLo = e.unitHi == 0 ? unit : std::min(e.unitLo, unit);
        e.unitHi = std::max(e.unitHi, unit + 1);
    }
    return e;
}

std::string CompareRaster(const RasterExpectation &e, std::span<const gpu::Vdp1Fragment> slots,
                          std::span<const uint32> counts, std::span<const uint32> batchState) {
    if (slots.size() < e.slots.size() || counts.size() < gpu::kUnitCount || batchState.size() < gpu::kBatchStateWords) {
        return "a buffer smaller than the batch's";
    }
    for (size_t i = 0; i < e.slots.size(); ++i) {
        if (slots[i].target != e.slots[i].target || slots[i].color != e.slots[i].color) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "slot %zu: GPU %08X/%04X, reference %08X/%04X", i, slots[i].target,
                          slots[i].color, e.slots[i].target, e.slots[i].color);
            return buf;
        }
    }
    for (uint32 u = 0; u < gpu::kUnitCount; ++u) {
        if (counts[u] != e.counts[u]) {
            return "unit " + std::to_string(u) + " count: GPU " + std::to_string(counts[u]) + ", reference " +
                   std::to_string(e.counts[u]);
        }
    }
    // The batch's unit range accumulated by the raster pass is the hull of the reference's fragments: every fragment
    // lies inside it (the bucket and resolve passes cover only it) and it is no wider than needed
    const uint32 hi = batchState[gpu::kBatchStateAccHi];
    const uint32 lo = hi != 0 ? ~batchState[gpu::kBatchStateAccLoInv] : 0;
    if (lo != e.unitLo || hi != e.unitHi) {
        return "unit range: GPU [" + std::to_string(lo) + ", " + std::to_string(hi) + "), reference [" +
               std::to_string(e.unitLo) + ", " + std::to_string(e.unitHi) + ")";
    }
    return {};
}

// Unit u of the range's bucket is [prefix(u), prefix(u) + count(u)) of the exclusive prefix of the range's counts,
// holding exactly the unit's live slots (units outside the range have no fragment and stale offsets)
std::string CompareBuckets(const RasterExpectation &e, std::span<const uint32> sums, std::span<const uint32> offsets,
                           std::span<const uint32> bucket, std::span<const uint32> state) {
    if (sums.size() < gpu::kScanSumsBufferSize / 4 || offsets.size() < gpu::kUnitCount ||
        state.size() < gpu::kBatchStateWords) {
        return "a buffer smaller than the batch's";
    }
    std::map<uint32, std::vector<uint32>> expected;
    for (uint32 i = 0; i < e.slots.size(); ++i) {
        if (gpu::Vdp1FragLive(e.slots[i].target)) {
            expected[gpu::Vdp1FragUnit(e.slots[i].target)].push_back(i);
        }
    }
    const uint32 lo = state[gpu::kBatchStateUnitLo], hi = state[gpu::kBatchStateUnitHi];
    if (lo != e.unitLo || hi != e.unitHi) {
        return "batch range [" + std::to_string(lo) + ", " + std::to_string(hi) + ") differs from the hull";
    }
    if (state[gpu::kBatchStateAccLoInv] != 0 || state[gpu::kBatchStateAccHi] != 0) {
        return "the range accumulator was not reset";
    }
    if (state[gpu::kBatchStateBucketArgs] != ((hi + 63) >> 6) - (lo >> 6) ||
        state[gpu::kBatchStateBucketArgs + 1] != (hi != lo ? 1u : 0u) ||
        state[gpu::kBatchStateResolveArgs] != std::min(hi - lo, gpu::kResolveGroupCount)) {
        return "indirect dispatch arguments do not match the range";
    }
    uint32 prefix = 0;
    for (uint32 u = (lo >> 6) << 6; u < hi; ++u) {
        const uint32 end = sums[u >> 6] + offsets[u];
        if (end != prefix + e.counts[u]) {
            return "unit " + std::to_string(u) + " bucket ends at " + std::to_string(end) + ", expected " +
                   std::to_string(prefix + e.counts[u]);
        }
        if (e.counts[u] != 0) {
            if (end > bucket.size()) {
                return "unit " + std::to_string(u) + " bucket ends past the buffer";
            }
            std::vector<uint32> got(bucket.begin() + prefix, bucket.begin() + end);
            std::sort(got.begin(), got.end());
            if (got != expected[u]) {
                return "unit " + std::to_string(u) + " bucket holds other slots";
            }
        }
        prefix = end;
    }
    return {};
}

bool CountsZero(std::span<const uint32> counts) {
    return std::all_of(counts.begin(), counts.end(), [](uint32 v) { return v == 0; });
}

// -----------------------------------------------------------------------------
// FBRAM

vdp::SpriteFB &FbramSlice(ref::Fbram &fb, uint32 slice) {
    switch (slice) {
    case 0: return fb.main[0];
    case 1: return fb.main[1];
    case 2: return fb.alt[0];
    case 3: return fb.alt[1];
    default: return fb.mesh[(slice - 4) >> 1][slice & 1];
    }
}

const vdp::SpriteFB &FbramSlice(const ref::Fbram &fb, uint32 slice) {
    return FbramSlice(const_cast<ref::Fbram &>(fb), slice);
}

void FbramToBytes(const ref::Fbram &fb, std::span<uint8> bytes) {
    if (bytes.size() < gpu::kFbramBufferSize) {
        throw std::logic_error("FbramToBytes: fewer bytes than the FBRAM buffer's");
    }
    for (uint32 slice = 0; slice < gpu::kFbramSliceCount; ++slice) {
        std::memcpy(bytes.data() + slice * gpu::kFbramSliceSize, FbramSlice(fb, slice).data(), gpu::kFbramSliceSize);
    }
}

void FbramFromBytes(std::span<const uint8> bytes, ref::Fbram &fb) {
    if (bytes.size() < gpu::kFbramBufferSize) {
        throw std::logic_error("FbramFromBytes: fewer bytes than the FBRAM buffer's");
    }
    for (uint32 slice = 0; slice < gpu::kFbramSliceCount; ++slice) {
        std::memcpy(FbramSlice(fb, slice).data(), bytes.data() + slice * gpu::kFbramSliceSize, gpu::kFbramSliceSize);
    }
}

// -----------------------------------------------------------------------------
// Hand-made op lists

void AddSpan(gpu::Vdp1OpList &ops, gpu::Vdp1DrawBatch &batch, CoordS32 a, CoordS32 b, uint32 quadStep, sint32 texV,
             uint16 gL, uint16 gR, uint32 cmdIndex) {
    gpu::Vdp1Span span{static_cast<uint32>(a.x()), static_cast<uint32>(a.y()), static_cast<uint32>(b.x()),
                       static_cast<uint32>(b.y()), cmdIndex, batch.fragmentCount, gpu::Vdp1Pack16(gL, gR),
                       gpu::Vdp1Pack16(quadStep, static_cast<uint32>(texV) & 0xFFFF)};
    const gpu::Vdp1CommandParams &c = ops.commands[batch.cmdOffset + cmdIndex];
    const uint32 slots = ref::SpanSlots(ref::DecodeRasterState(c.rasterFlags, batch.drawFB), ref::DecodeCommand(c),
                                        ref::DecodeSpan(span));
    if (slots == 0) {
        return; // the front half emits no span for a rejected line
    }
    ops.spans.push_back(span);
    ++batch.spanCount;
    batch.fragmentCount += slots;
}

gpu::Vdp1CommandParams HandCommand(uint16 pmod, uint16 ctrl, bool textured, bool aa, uint16 color, uint32 rasterFlags) {
    gpu::Vdp1CommandParams c{};
    c.drawFlags = gpu::Vdp1MakeDrawFlags(pmod, ctrl, textured, aa);
    c.rasterFlags = rasterFlags;
    c.color = color;
    c.sysClip = gpu::Vdp1Pack16(352, 255);
    c.userClip0 = gpu::Vdp1Pack16(20, 10);
    c.userClip1 = gpu::Vdp1Pack16(300, 200);
    return c;
}

void CloseList(gpu::Vdp1OpList &ops) {
    ops.segments = {{0, static_cast<uint32>(ops.ops.size())}};
}

gpu::Vdp1OpList HandSpanLists() {
    gpu::Vdp1OpList ops;
    TestRng rng{4242};
    {
        gpu::Vdp1DrawBatch b{};
        b.cmdOffset = 0;
        ops.commands.push_back(HandCommand(0x00C4, 4, false, true, 0x83E0, 0));
        ops.commands.push_back(HandCommand(0x05C3, 4, false, true, 0xFC00, 0));              // user clip, half-tr.
        ops.commands.push_back(HandCommand(0x01C0, 4, false, true, 0x801F, 0x80));            // mesh, TM on
        ops.commands.push_back(HandCommand(0x00C0, 6, false, false, 0x00A5, 0x01));           // 8 bpp line
        ops.commands.push_back(HandCommand(0x03C0, 4, false, true, 0x801F, 0x24 | (1u << 8))); // DIE, doubleV
        b.cmdCount = static_cast<uint32>(ops.commands.size());
        for (int n = 0; n < 600; ++n) {
            const CoordS32 a{rng.Range(-60, 400), rng.Range(-60, 300)};
            const CoordS32 e{rng.Chance(80) ? a.x() + rng.Range(-120, 120) : rng.Range(-2000, 2000),
                             rng.Chance(80) ? a.y() + rng.Range(-120, 120) : rng.Range(-2000, 2000)};
            AddSpan(ops, b, a, e, static_cast<uint32>(n), 0, static_cast<uint16>(rng.Next()),
                    static_cast<uint16>(rng.Next()), static_cast<uint32>(rng.Range(0, b.cmdCount - 1)));
        }
        ops.ops.push_back({gpu::Vdp1OpKind::Draw, 0});
        ops.batches.push_back(b);
    }
    {
        gpu::Vdp1DrawBatch b{};
        b.cmdOffset = static_cast<uint32>(ops.commands.size());
        b.spanOffset = static_cast<uint32>(ops.spans.size());
        b.drawFB = 1;
        // texture: 16 x 16 colour mode 5 at 0x4000 with transparent and end-code texels; a look-up table at 0x6000
        std::vector<uint8> tex = RGBTexture(16, 16, 3);
        for (uint32 i = 0; i < 256; ++i) {
            const uint32 r = static_cast<uint32>(rng.Range(0, 99));
            if (r < 10) {
                tex[i * 2] = 0x00; // transparent (MSB clear)
            } else if (r < 14) {
                tex[i * 2] = 0x7F;
                tex[i * 2 + 1] = 0xFF; // end code
            }
        }
        std::vector<uint8> lut(32);
        for (auto &v : lut) {
            v = static_cast<uint8>(rng.Next() | 0x80);
        }
        std::vector<uint8> tex4(16 * 16 / 2);
        for (auto &v : tex4) {
            v = static_cast<uint8>(rng.Next());
        }
        ops.vramCopies.push_back({0, 0x4000, static_cast<uint32>(tex.size())});
        ops.arena.insert(ops.arena.end(), tex.begin(), tex.end());
        ops.vramCopies.push_back({static_cast<uint32>(ops.arena.size()), 0x6000, 32});
        ops.arena.insert(ops.arena.end(), lut.begin(), lut.end());
        ops.vramCopies.push_back({static_cast<uint32>(ops.arena.size()), 0x5000, static_cast<uint32>(tex4.size())});
        ops.arena.insert(ops.arena.end(), tex4.begin(), tex4.end());
        b.firstCopy = 0;
        b.copyCount = 3;
        auto textured = [&](uint16 pmod, uint16 ctrl, uint32 charAddr, uint32 colorBank, uint32 rasterFlags) {
            gpu::Vdp1CommandParams c = HandCommand(pmod, ctrl, true, true, 0, rasterFlags);
            c.charAddr = charAddr;
            c.colorBank = colorBank;
            c.charSize = gpu::Vdp1Pack16(16, 16);
            return c;
        };
        ops.commands.push_back(textured(0x00EC, 2, 0x4000, 0, 0));          // mode 5, Gouraud, half-lum
        ops.commands.push_back(textured(0x10E8, 0x12, 0x4000, 0, 0x10));    // HSS, flip H, EOS
        ops.commands.push_back(textured(0x0088, 2, 0x5000, 0x6000, 0));     // mode 1 (look-up table), end codes on
        ops.commands.push_back(textured(0x0048, 2, 0x4000, 0, 0x01));       // TPD, 8 bpp
        ops.commands.push_back(textured(0x0208, 2, 0x4000, 0, 0));          // clipping mode 1
        b.cmdCount = 5;
        for (int n = 0; n < 500; ++n) {
            const CoordS32 a{rng.Range(-20, 340), rng.Range(-20, 240)};
            const sint32 len = rng.Chance(30) ? rng.Range(0, 7) : rng.Range(8, 90);
            const CoordS32 e{a.x() + (rng.Chance(50) ? len : -len), a.y() + rng.Range(-20, 20)};
            const sint32 texV = rng.Chance(5) ? -1 : rng.Range(0, 15);
            AddSpan(ops, b, a, e, static_cast<uint32>(n % 4096), texV, static_cast<uint16>(rng.Next()),
                    static_cast<uint16>(rng.Next()), static_cast<uint32>(rng.Range(0, 4)));
        }
        ops.ops.push_back({gpu::Vdp1OpKind::Draw, 1});
        ops.batches.push_back(b);
    }
    CloseList(ops);
    return ops;
}

std::unique_ptr<ref::Fbram> HandSpanListsInitialFbram() {
    auto initial = std::make_unique<ref::Fbram>();
    for (size_t i = 0; i < initial->main[0].size(); ++i) {
        initial->main[0][i] = static_cast<uint8>(i * 7);
        initial->main[1][i] = static_cast<uint8>(i * 13 + 1);
    }
    return initial;
}

gpu::Vdp1OpList ApexList(uint32 rasterFlags, uint32 spans) {
    gpu::Vdp1OpList ops;
    gpu::Vdp1DrawBatch b{};
    ops.commands.push_back(HandCommand(0x00C7, 4, false, rasterFlags == 0, 0x83E0, rasterFlags));
    ops.commands.push_back(HandCommand(0x01C3, 4, false, true, 0xFC1F, rasterFlags)); // mesh
    b.cmdCount = 2;
    const CoordS32 apex{200, 120};
    TestRng rng{99 + rasterFlags};
    for (uint32 n = 0; n < spans; ++n) {
        const CoordS32 start{rng.Range(0, 352), rng.Range(0, 255)};
        AddSpan(ops, b, start, apex, n % 4096, 0, static_cast<uint16>(rng.Next()), static_cast<uint16>(rng.Next()),
                n % 7 == 0 ? 1 : 0);
    }
    ops.ops.push_back({gpu::Vdp1OpKind::Draw, 0});
    ops.batches.push_back(b);
    CloseList(ops);
    return ops;
}

std::unique_ptr<ref::Fbram> ApexInitialFbram() {
    auto initial = std::make_unique<ref::Fbram>();
    for (size_t i = 0; i < initial->main[0].size(); ++i) {
        initial->main[0][i] = static_cast<uint8>(0x80 | (i * 5));
    }
    return initial;
}

FbWriteRunCase OverlappingFbWriteRuns(TestRng &rng, uint32 count) {
    FbWriteRunCase c;
    gpu::Vdp1OpList &ops = c.ops;
    for (uint32 k = 0; k < count; ++k) {
        // few words (so records collide inside and across chunks), both framebuffers, mirrored or not
        const uint32 word = rng.Chance(70) ? static_cast<uint32>(rng.Range(0, 40)) : static_cast<uint32>(rng.Next() & 0x1FFFF);
        static constexpr uint32 kMasks[] = {0xFF00, 0x00FF, 0xFFFF};
        ops.fbWrites.push_back({gpu::Vdp1MakeFbWriteAddress(word, static_cast<uint32>(rng.Range(0, 1)), rng.Chance(40)),
                                static_cast<uint32>(rng.Next() & 0xFFFF), rng.Pick(kMasks), 0});
    }
    // two runs: a prefix and the rest (non-zero offset)
    const uint32 split = count / 3;
    if (split != 0) {
        ops.fbWriteRuns.push_back({0, split});
        ops.ops.push_back({gpu::Vdp1OpKind::FbWrites, 0});
    }
    ops.fbWriteRuns.push_back({split, count - split});
    ops.ops.push_back({gpu::Vdp1OpKind::FbWrites, static_cast<uint32>(ops.fbWriteRuns.size() - 1)});
    CloseList(ops);
    c.initial = std::make_unique<ref::Fbram>();
    for (uint32 s = 0; s < 2; ++s) {
        for (size_t i = 0; i < c.initial->main[s].size(); ++i) {
            c.initial->main[s][i] = static_cast<uint8>(rng.Next());
            c.initial->alt[s][i] = static_cast<uint8>(rng.Next());
        }
    }
    return c;
}

// -----------------------------------------------------------------------------
// Synthetic fragment sets

std::vector<FragmentSet> SyntheticFragmentSets() {
    TestRng rng{777};
    auto randomTarget = [&](uint32 unit) {
        const uint32 kind = static_cast<uint32>(rng.Range(0, 99));
        const bool pixel8 = kind < 15;
        const bool msbOn = kind >= 15 && kind < 20;
        const bool tm = rng.Chance(40);
        const bool mesh = tm && rng.Chance(40);
        return gpu::Vdp1MakeFragmentTarget(unit & gpu::kWordIndexMask, (unit >> 17) != 0, rng.Chance(50),
                                           static_cast<uint32>(rng.Chance(30) ? 0 : rng.Range(1, 3)), mesh, msbOn,
                                           pixel8, tm);
    };
    // Units: per-word counts on both sides of each path boundary (32 / 33, 2048 / 2049) and well beyond (one window
    // and many, keys spread out or packed in runs that make the histogram narrow)
    struct UnitLoad {
        uint32 unit, count;
        bool packed;
    };
    const std::vector<UnitLoad> loads = {
        {5, 1, false},          {6, 32, false},        {7, 33, false},        {0x20000 | 7, 300, true},
        {1000, 2048, false},    {1001, 2049, true},    {1002, 5000, false},   {0x1FFFF, 8932, true},
        {0x20000 | 4096, 20000, false}, {77777, 50000, true}, {123, 1, false},
    };
    uint32 total = 0;
    for (const UnitLoad &l : loads) {
        total += l.count;
    }
    std::vector<FragmentSet> sets;
    for (const uint32 drawFB : {0u, 1u}) {
        FragmentSet &set = sets.emplace_back();
        set.drawFB = drawFB;
        const uint32 slotsCount = total * 3 + 1000; // with dead slots between
        std::vector<gpu::Vdp1Fragment> &slots = set.slots;
        slots.assign(slotsCount, gpu::Vdp1Fragment{0, 0});
        std::vector<uint32> freeSlots(slotsCount);
        for (uint32 i = 0; i < slotsCount; ++i) {
            freeSlots[i] = i;
        }
        for (size_t i = freeSlots.size(); i > 1; --i) {
            std::swap(freeSlots[i - 1], freeSlots[rng.Next() % i]);
        }
        size_t nextFree = 0;
        uint32 packedBase = 0;
        for (const UnitLoad &l : loads) {
            for (uint32 k = 0; k < l.count; ++k) {
                uint32 slot;
                if (l.packed && k < l.count * 3 / 4) {
                    // a dense run of slots (an apex stack), the rest spread
                    do {
                        slot = (packedBase + k) % slotsCount;
                        ++packedBase;
                    } while (slots[slot].target != 0);
                } else {
                    do {
                        slot = freeSlots[nextFree++ % freeSlots.size()];
                    } while (slots[slot].target != 0);
                }
                slots[slot] = {randomTarget(l.unit), static_cast<uint32>(rng.Next() & 0xFFFF)};
            }
            packedBase += static_cast<uint32>(rng.Range(1000, 20000));
        }
        set.initial = std::make_unique<ref::Fbram>();
        ref::Fbram &initial = *set.initial;
        for (uint32 s = 0; s < 2; ++s) {
            for (size_t i = 0; i < initial.main[s].size(); ++i) {
                initial.main[s][i] = static_cast<uint8>(rng.Next());
                initial.alt[s][i] = static_cast<uint8>(rng.Next());
                initial.mesh[0][s][i] = static_cast<uint8>(rng.Next());
                initial.mesh[1][s][i] = static_cast<uint8>(rng.Next());
            }
        }
    }
    return sets;
}

std::vector<ref::Fragment> LiveFragments(std::span<const gpu::Vdp1Fragment> slots) {
    std::vector<ref::Fragment> fragments;
    for (uint32 i = 0; i < slots.size(); ++i) {
        if (gpu::Vdp1FragLive(slots[i].target)) {
            fragments.push_back({i, slots[i].target & ~gpu::kFragLiveBit, slots[i].color});
        }
    }
    return fragments;
}

// -----------------------------------------------------------------------------
// Hand-made scenes

namespace {

std::vector<HandScene> ApexScenes() {
    struct Variant {
        uint16 pmod, tvmr, tvmd, fbcr;
        bool deinterlace, transparentMeshes;
    };
    std::vector<Variant> variants;
    for (const uint16 calc : {uint16{0}, uint16{1}, uint16{2}, uint16{3}}) {
        for (const uint16 extra : {uint16{0x0004}, uint16{0x0104}, uint16{0x8000}}) {
            variants.push_back({static_cast<uint16>(0x00C0 | calc | extra), 0, 0x8000, 0, false, calc % 2 == 1});
        }
    }
    variants.push_back({0x00C7, 1, 0x8000, 0, false, false});
    variants.push_back({0x01C3, 1, 0x8000, 0, false, true});
    variants.push_back({0x80C0, 1, 0x8000, 0, false, true});
    variants.push_back({0x01C7, 0, 0x80C0, 0, true, true});
    variants.push_back({0x00C7, 0, 0x80C0, 0x0008, false, false});
    variants.push_back({0x00C7, 0, 0x8000, 0x0008, false, false});
    std::vector<HandScene> scenes;
    for (const Variant &v : variants) {
        for (const bool textured : {false, true}) {
            HandScene &h = scenes.emplace_back();
            char name[160];
            std::snprintf(name, sizeof(name),
                          "apex: pmod %04X, tvmr %u, tvmd %04X, fbcr %04X, deinterlace %d, transparent meshes %d, "
                          "textured %d",
                          v.pmod, v.tvmr, v.tvmd, v.fbcr, v.deinterlace, v.transparentMeshes, textured);
            h.name = name;
            h.inspect = true;
            Scenario &s = h.scenario;
            s.tvmd = v.tvmd;
            s.tvmr = v.tvmr;
            s.fbcr = v.fbcr;
            s.deinterlace = v.deinterlace;
            s.transparentMeshes = v.transparentMeshes;
            s.vres = 448;
            s.clip.sysClipH = 352;
            s.clip.sysClipV = 255;
            s.fbFill = {0x80, 0x00, 0xC2, 0x10, 0x9F, 0xFF, 0x00, 0x01, 0xAB, 0xCD};
            const uint16 grda = s.AddGouraud({0x7FFF, 0x0000, 0x0000, 0x7C1F});
            const uint16 srca = s.AddTexture(RGBTexture(16, 64, 5));
            s.Op0(Op::Kind::BeginFrame);
            const uint16 pmod = textured ? static_cast<uint16>(v.pmod | 0x0028) : v.pmod;
            const CoordS32 apex{200, 120};
            if (textured) {
                s.Distorted(0, pmod, 0, srca, 0x0240, {20, -150}, apex, apex, {30, 400}, grda);
                s.Distorted(0x0010, pmod, 0, srca, 0x0240, {340, 380}, apex, apex, {320, -120}, grda);
            } else {
                s.Polygon(pmod, 0xC631, {20, -150}, apex, apex, {30, 400}, grda);
                s.Polygon(pmod, 0x83E0, {340, 380}, apex, apex, {320, -120}, grda);
            }
            s.Op0(Op::Kind::EndFrame);
        }
    }
    return scenes;
}

std::vector<HandScene> EraseScenes() {
    struct Region {
        uint16 x1, y1, x3, y3;
    };
    const Region regions[] = {{4, 10, 12, 10}, {4, 10, 4, 12}, {4, 13, 12, 10},
                              {0, 0, 1016, 511}, {8, 100, 600, 300}, {296, 200, 1016, 511}};
    std::vector<HandScene> scenes;
    for (const Region &rg : regions) {
        for (const uint64 cycles : {uint64{0}, uint64{37}, uint64{5000}}) {
            for (const uint16 tvmr : {uint16{0}, uint16{1}, uint16{2}, uint16{3}}) {
                for (const uint16 tvmd : {uint16{0x8000}, uint16{0x80C1}}) {
                    HandScene &h = scenes.emplace_back();
                    char name[160];
                    std::snprintf(name, sizeof(name), "erase: (%u, %u)-(%u, %u), cycles %llu, tvmr %u, tvmd %04X",
                                  rg.x1, rg.y1, rg.x3, rg.y3, static_cast<unsigned long long>(cycles), tvmr, tvmd);
                    h.name = name;
                    h.inspect = false;
                    Scenario &s = h.scenario;
                    s.tvmd = tvmd;
                    s.tvmr = tvmr;
                    s.deinterlace = true;
                    s.transparentMeshes = true;
                    s.vres = LSMD(tvmd) == 3 ? 480 : 240;
                    s.clip.sysClipH = 511;
                    s.clip.sysClipV = 511;
                    s.fbFill = {0x12, 0x34, 0x56, 0x78, 0x9A};
                    s.Op0(Op::Kind::BeginFrame);
                    s.Polygon(0x01C0, 0x8421, {0, 0}, {40, 0}, {40, 40}, {0, 40});
                    s.Polygon(0x01C0, 0x8421, {280, 8}, {440, 8}, {440, 30}, {280, 30});
                    s.Polygon(0x01C0, 0x8421, {380, 180}, {440, 180}, {440, 520}, {380, 520});
                    s.Polygon(0x00C0, 0xFC00, {100, 230}, {300, 230}, {300, 250}, {100, 250});
                    s.Op0(Op::Kind::EndFrame);
                    s.Op0(Op::Kind::Swap);
                    s.ops.push_back({.kind = Op::Kind::Erase,
                                     .value = 0xBEEF,
                                     .x1 = rg.x1,
                                     .y1 = rg.y1,
                                     .x3 = rg.x3,
                                     .y3 = rg.y3,
                                     .cycles = cycles});
                }
            }
        }
    }
    return scenes;
}

std::vector<HandScene> CpuWriteScenes() {
    std::vector<HandScene> scenes;
    HandScene &h = scenes.emplace_back();
    h.name = "swaps, CPU writes and erases between draws";
    h.inspect = true;
    Scenario &s = h.scenario;
    s.tvmd = 0x80C0;
    s.deinterlace = true;
    s.transparentMeshes = true;
    s.vres = 448;
    s.fbFill = {0x12, 0x34};
    s.Op0(Op::Kind::BeginFrame);
    s.Polygon(0x01C0, 0x83E0, {10, 10}, {60, 10}, {60, 60}, {10, 60});
    for (uint32 k = 0; k < 150; ++k) {
        // more than one 64-record chunk of writes, overlapping words and bytes
        const uint32 word = (20 + (k % 7)) * 512 + 20 + (k % 5);
        if (k % 3 == 0) {
            s.ops.push_back({.kind = Op::Kind::WriteFB16, .address = word * 2, .value = static_cast<uint16>(k * 0x111)});
        } else {
            s.ops.push_back({.kind = Op::Kind::WriteFB8,
                             .address = word * 2 + (k & 1),
                             .value = static_cast<uint16>(k * 7)});
        }
    }
    s.Polygon(0x00C3, 0x801F, {15, 15}, {50, 15}, {50, 50}, {15, 50});
    s.Op0(Op::Kind::Swap);
    s.Polygon(0x00C0, 0xFC00, {30, 30}, {90, 30}, {90, 90}, {30, 90});
    s.Op0(Op::Kind::FrameBoundary);
    s.ops.push_back({.kind = Op::Kind::Erase, .value = 0x8421, .x1 = 0, .y1 = 0, .x3 = 40, .y3 = 40});
    s.Polygon(0x01C0, 0x801F, {35, 35}, {85, 35}, {85, 85}, {35, 85});
    s.Op0(Op::Kind::EndFrame);
    return scenes;
}

} // namespace

std::vector<HandScene> HandScenes(HandSceneGroup group) {
    switch (group) {
    case HandSceneGroup::ApexStacks: return ApexScenes();
    case HandSceneGroup::Erases: return EraseScenes();
    case HandSceneGroup::CpuWrites: return CpuWriteScenes();
    }
    return {};
}

std::vector<gpu::Vdp1OpList> CaptureOpLists(const Scenario &s) {
    std::vector<gpu::Vdp1OpList> lists;
    RunReference(s, {}, 0, [&](const gpu::Vdp1OpList &ops) { lists.push_back(ops); });
    return lists;
}

std::unique_ptr<ref::Fbram> InitialFbram(const Scenario &s) {
    auto initial = std::make_unique<ref::Fbram>();
    FillMain(s, initial->main);
    return initial;
}

} // namespace brimir::test::vdp1scene
