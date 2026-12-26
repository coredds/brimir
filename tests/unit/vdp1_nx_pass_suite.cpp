#include "vdp1_nx_pass_suite.hpp"

#include <cstdio>
#include <stdexcept>

namespace brimir::test::vdp1nxpass {

double Timings::Total() const {
    double t = 0;
    for (double v : ms) {
        t += v;
    }
    return t;
}

std::string Timings::Format() const {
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

vdp::SpriteFB &Slice(ref::Fbram &fb, uint32 slice) {
    switch (slice) {
    case 0: return fb.main[0];
    case 1: return fb.main[1];
    case 2: return fb.alt[0];
    case 3: return fb.alt[1];
    default: return fb.mesh[(slice - 4) >> 1][slice & 1];
    }
}
const vdp::SpriteFB &Slice(const ref::Fbram &fb, uint32 slice) {
    return Slice(const_cast<ref::Fbram &>(fb), slice);
}

// -----------------------------------------------------------------------------
// Reference expectations

namespace {

nx::NxSpan ToReference(const gpu::Vdp1NxSpan &s, uint32 slotEnd) {
    nx::NxSpan r;
    switch (gpu::Vdp1NxSpanKind(s.flags)) {
    case gpu::kNxSpanRect: r.kind = nx::SpanKind::Rect; break;
    case gpu::kNxSpanQuad: r.kind = nx::SpanKind::Quad; break;
    default: r.kind = nx::SpanKind::Replicate; break;
    }
    r.antiAlias = gpu::Vdp1NxSpanAntiAlias(s.flags);
    r.cmdIndex = s.cmdIndex;
    r.a = {static_cast<sint32>(s.x0), static_cast<sint32>(s.y0)};
    r.b = {static_cast<sint32>(s.x1), static_cast<sint32>(s.y1)};
    r.subRow = gpu::Vdp1NxSpanSubRow(s.flags);
    r.texV = static_cast<sint32>(gpu::Vdp1NxSpanTexV(s.flags));
    r.gouraudL.u16 = static_cast<uint16>(gpu::Vdp1Lo16(s.gouraudLR));
    r.gouraudR.u16 = static_cast<uint16>(gpu::Vdp1Hi16(s.gouraudLR));
    r.slotBase = s.slotBase;
    r.slots = slotEnd - s.slotBase;
    return r;
}

} // namespace

NxRasterExpectation ExpectedRaster(uint32 n, const gpu::Vdp1OpList &ops, const gpu::Vdp1DrawBatch &b,
                                   const gpu::Vdp1NxArena &arena, const gpu::Vdp1NxSubBatch &sb, const uint8 *vram) {
    NxRasterExpectation e;
    e.slots.assign(sb.slotCount, gpu::Vdp1Fragment{0, 0});
    for (uint32 i = 0; i < sb.spanCount; ++i) {
        const gpu::Vdp1NxSpan &span = arena.spans[sb.spanOffset + i];
        const uint32 end = i + 1 < sb.spanCount ? arena.spans[sb.spanOffset + i + 1].slotBase : sb.slotCount;
        const nx::NxSpan r = ToReference(span, end);
        const gpu::Vdp1CommandParams &c = ops.commands[b.cmdOffset + span.cmdIndex];
        const size_t before = e.fragments.size();
        nx::RasterSpan(n, ref::DecodeRasterState(c.rasterFlags, b.drawFB), ref::DecodeCommand(c), r, vram, e.fragments);
        for (size_t f = before; f < e.fragments.size(); ++f) {
            if (e.fragments[f].key < span.slotBase || e.fragments[f].key >= end) {
                throw std::logic_error("ExpectedRaster: a fragment key outside its span's slots");
            }
        }
    }
    for (const nx::NxFragment &f : e.fragments) {
        if (gpu::Vdp1FragLive(e.slots[f.key].target)) {
            throw std::logic_error("ExpectedRaster: two fragments in one slot");
        }
        const uint32 unit = gpu::Vdp1NxUnit(f.target & ref::kTargetUnitMask, f.sub, n);
        e.slots[f.key] = {gpu::Vdp1MakeNxFragmentTarget(unit, f.target), f.color};
        std::vector<uint32> &slots = e.units[unit];
        slots.push_back(f.key);
        e.maxPerUnit = std::max(e.maxPerUnit, static_cast<uint32>(slots.size()));
    }
    for (auto &[unit, slots] : e.units) {
        std::sort(slots.begin(), slots.end());
    }
    if (!e.units.empty()) {
        e.unitLo = e.units.begin()->first;
        e.unitHi = e.units.rbegin()->first + 1;
    }
    return e;
}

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

void NxSceneStats::Merge(const NxSceneStats &o) {
    ops += o.ops;
    batches += o.batches;
    subBatches += o.subBatches;
    splitBatches += o.splitBatches;
    slots += o.slots;
    fragments += o.fragments;
    erases += o.erases;
    fbWriteRuns += o.fbWriteRuns;
    for (uint32 k = 0; k < 3; ++k) {
        spans[k] += o.spans[k];
    }
    maxPerUnit = std::max(maxPerUnit, o.maxPerUnit);
}

// -----------------------------------------------------------------------------
// Hand-made scenes

std::vector<uint8> CodeTexture(uint32 w, uint32 h, uint64 seed) {
    std::vector<uint8> t(w * h);
    TestRng rng{seed};
    for (auto &v : t) {
        const uint32 r = static_cast<uint32>(rng.Range(0, 99));
        v = r < 8 ? 0x00 : r < 11 ? 0xFF : static_cast<uint8>(rng.Range(1, 254));
    }
    return t;
}

std::vector<std::pair<std::string, Scenario>> HandScenes() {
    std::vector<std::pair<std::string, Scenario>> out;
    auto base = [](uint64 seed) {
        Scenario s;
        TestRng rng{seed};
        s.fbFill = {0x80, 0x10, 0x9C, 0xE7, 0x00, 0x42, 0xFF, 0x7F, 0x12};
        s.clip.sysClipH = 352;
        s.clip.sysClipV = 255;
        for (uint32 i = Scenario::kTextureBase + 0x8000; i < Scenario::kVRAMSize; ++i) {
            s.vram[i] = static_cast<uint8>(rng.Next());
        }
        return s;
    };
    {
        Scenario s = base(1);
        const uint16 tex = s.AddTexture(RGBTexture(32, 24, 1));
        const uint16 g = s.AddGouraud({0x001F, 0x03E0, 0x7C00, 0x4210});
        s.Op0(Op::Kind::BeginFrame);
        for (const uint16 ctrl : {uint16{0x0000}, uint16{0x0010}, uint16{0x0020}, uint16{0x0030}}) {
            const uint16 off = static_cast<uint16>(ctrl * 2);
            s.AddCommand({ctrl, 0, 0x00EC, 0, tex, 0x0418, U(10 + off), 20, 0, 0, 0, 0, 0, 0, g, 0}); // normal
            s.AddCommand({static_cast<uint16>(0x0001 | ctrl), 0, 0x00EC, 0, tex, 0x0418, U(20 + off), 60, 50, 30, 0, 0,
                          0, 0, g, 0}); // scaled (zoom)
            s.AddCommand({static_cast<uint16>(0x0001 | ctrl), 0, 0x00C8, 0, tex, 0x0418, U(150), U(150 - off),
                          U(100 + off), U(40), 0, 0, 0, 0, 0, 0}); // scaled, reversed corners (rows up, right to left)
            s.AddCommand({static_cast<uint16>(0x0001 | ctrl), 0, 0x00CB, 0, tex, 0x0418, U(200 + off), 150,
                          U(213 + off), 159, 0, 0, 0, 0, 0, 0}); // shrink, half-transparency
        }
        s.Distorted(0, 0x00EC, 0, tex, 0x0418, {40, 120}, {140, 100}, {160, 200}, {30, 180}, g);
        s.Distorted(0x0030, 0x00C8, 0, tex, 0x0418, {200, 100}, {120, 100}, {120, 60}, {200, 60}); // reversed rect
        s.Polygon(0x00C4, 0x4210, {300, 140}, {269, 140}, {269, 109}, {300, 109}, g); // rect, right to left, up
        s.Polygon(0x00C7, 0x7FFF, {250, 10}, {310, 30}, {290, 90}, {240, 60}, g);      // Gouraud half-transparent quad
        s.Polygon(0x00C1, 0x7FFF, {230, 20}, {330, 50}, {280, 120}, {220, 70});        // shadow
        s.Polygon(0x00C4, 0x7FFF, {10, 200}, {80, 210}, {80, 210}, {10, 200}, g);       // thin (collinear)
        s.Polygon(0x00C0, 0x03FF, {100, 100}, {100, 100}, {100, 100}, {100, 100});      // point
        s.AddCommand({0x0005, 0, 0x00C4, 0x83E0, 0, 0, U(5), U(5), U(310), U(40), U(200), U(220), U(15), U(150), g, 0});
        s.AddCommand(
            {0x0007, 0, 0x00C0, 0x801F, 0, 0, U(60), U(70), U(160), U(70), U(160), U(120), U(60), U(120), 0, 0});
        s.AddCommand({0x0006, 0, 0x00C4, 0xFC00, 0, 0, U(300), U(200), U(20), U(30), 0, 0, 0, 0, g, 0}); // line
        s.AddCommand({0x0006, 0, 0x00C0, 0xFC00, 0, 0, U(40), U(150), U(40), U(60), 0, 0, 0, 0, 0, 0});   // line up
        s.Op0(Op::Kind::EndFrame);
        out.emplace_back("command types", s);
    }
    {
        Scenario s = base(2);
        const uint16 srca = s.AddTexture(CodeTexture(64, 32, 2));
        s.Op0(Op::Kind::BeginFrame);
        s.AddCommand({0x0001, 0, 0x1020, 0, srca, 0x0820, 10, 10, 20, 9, 0, 0, 0, 0, 0, 0});    // HSS shrink
        s.AddCommand({0x0001, 0, 0x0020, 0, srca, 0x0820, 40, 10, 150, 90, 0, 0, 0, 0, 0, 0});  // end codes, zoom
        s.AddCommand({0x0011, 0, 0x0020, 0, srca, 0x0820, 230, 10, 180, 70, 0, 0, 0, 0, 0, 0}); // flipped, end codes
        s.Distorted(0, 0x1020, 0, srca, 0x0820, {200, 10}, {230, 14}, {226, 30}, {198, 28});
        s.Distorted(0, 0x0020, 0, srca, 0x0820, {20, 120}, {300, 110}, {280, 210}, {30, 200});
        s.Distorted(0, 0x0060, 0, srca, 0x0820, {320, 120}, {250, 120}, {250, 180}, {320, 180}); // TPD, rect backward
        s.Op0(Op::Kind::EndFrame);
        out.emplace_back("HSS, end codes, transparent texels", s);
    }
    for (const bool meshes : {false, true}) {
        Scenario s = base(3);
        s.tvmr = 1;
        s.transparentMeshes = meshes;
        const uint16 tex = s.AddTexture(RGBTexture(16, 16, 3));
        s.Op0(Op::Kind::BeginFrame);
        for (sint32 x = 1; x < 200; x += 37) {
            s.AddCommand({0, 0, 0x80E8, 0, tex, 0x0210, U(x), U(x / 2 + 1), 0, 0, 0, 0, 0, 0, 0, 0}); // MSB on
            s.Polygon(0x01C0, 0x00AB, {x, 120}, {x + 21, 125}, {x + 25, 160}, {x + 3, 150});         // mesh
            s.Polygon(0x00C0, 0x00CD, {x + 1, 170}, {x + 22, 170}, {x + 22, 190}, {x + 1, 190});
        }
        s.Op0(Op::Kind::EndFrame);
        out.emplace_back(meshes ? "8 bpp, MSB-on, mesh (transparent meshes)" : "8 bpp, MSB-on, mesh", s);
    }
    {
        Scenario s = base(8);
        s.transparentMeshes = true;
        const uint16 g = s.AddGouraud({0x7FFF, 0x0000, 0x0000, 0x7C1F});
        s.Op0(Op::Kind::BeginFrame);
        s.Polygon(0x05C3, 0xFC1F, {30, 30}, {300, 40}, {280, 200}, {20, 190}, g); // user clip, half-transparent
        s.Polygon(0x07C4, 0x83E0, {10, 10}, {340, 15}, {330, 240}, {5, 230}, g);  // clipping mode 1
        s.Polygon(0x01C3, 0x801F, {60, 60}, {200, 70}, {190, 180}, {50, 170});    // transparent mesh
        s.Op0(Op::Kind::EndFrame);
        out.emplace_back("user clip, meshes, half-transparency", s);
    }
    for (const uint16 fbcr : {uint16{0x0008}, uint16{0x000C}}) {
        for (const bool deinterlace : {false, true}) {
            Scenario s = base(4);
            s.tvmd = 0x80C0;
            s.fbcr = deinterlace ? 0 : fbcr;
            s.deinterlace = deinterlace;
            s.vres = 448;
            const uint16 tex = s.AddTexture(RGBTexture(24, 24, 4));
            s.Op0(Op::Kind::BeginFrame);
            s.AddCommand({0, 0, 0x00E8, 0, tex, 0x0318, 30, 31, 0, 0, 0, 0, 0, 0, 0, 0});
            s.Polygon(0x00C0, 0x7C1F, {100, 21}, {200, 41}, {180, 161}, {90, 141});
            s.Distorted(0, 0x00E8, 0, tex, 0x0318, {20, 100}, {60, 100}, {60, 140}, {20, 140});
            s.AddCommand({0x0006, 0, 0x00C0, 0x83E0, 0, 0, U(10), U(201), U(300), U(211), 0, 0, 0, 0, 0, 0});
            s.Op0(Op::Kind::EndFrame);
            out.emplace_back(std::string("double interlace fbcr ") + std::to_string(fbcr) +
                                 (deinterlace ? " deinterlace" : ""),
                             s);
        }
    }
    {
        Scenario s = base(5);
        s.clip.sysClipH = 0x3FF;
        s.clip.sysClipV = 0x1FF;
        s.Op0(Op::Kind::BeginFrame);
        s.Polygon(0x00C0, 0x7FFF, {-4000, 10}, {300, 20}, {4000, 200}, {20, 100});  // edge delta > 4095
        s.Polygon(0x00C0, 0x7FE0, {10, 10}, {40, 10}, {60, 2100}, {5, 2090});       // major >= 2048
        s.Polygon(0x00C0, 0x03FF, {-800, 30}, {800, 30}, {800, 60}, {-800, 60});    // rect row > 1364
        s.Polygon(0x00C0, 0x001F, {-700, 100}, {700, 90}, {720, 130}, {-690, 140}); // quad lines > 1364
        s.AddCommand({0x0006, 0, 0x00C0, 0x83E0, 0, 0, U(-700), U(10), U(700), U(20), 0, 0, 0, 0, 0, 0});
        s.Op0(Op::Kind::EndFrame);
        out.emplace_back("13-bit wraps (replicate)", s);
    }
    return out;
}

} // namespace brimir::test::vdp1nxpass
