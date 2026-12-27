// Brimir: N x VDP1 raster pass, one thread per N x span (GPU stage 3; docs/ymir-hw-renderer-notes/stage3-research.md
// section 1.4). Written from the CPU reference's RasterSpan (tests/unit/vdp1_nx_reference.cpp: RasterRect, RasterQuad,
// RasterReplicate and the PixelWriter), which is the specification: the chosen rules R1 + T2 + L2, the direction-aware
// clamp-and-phase sub-steps of rect spans, 32-bit N x steppers for quad spans. Brimir only.
//
// Thread i (i < spanCount) takes N x span spanOffset + i (Vdp1NxSpan) and its command (cmdOffset + cmdIndex). Its slots
// are [slotBase, the next span's slotBase) (the last span's end at fragmentCount, the sub-batch's slot count); every slot
// is written once, in increasing order: a fragment, or 0. A fragment's target is the N x one (vdp1_hw_params.hpp): N x
// unit (native unit) * N^2 + j * N + i, the native target's flags in bits 28-22. By kind:
// - Rect (a row that is not horizontal is skipped and counted in g_batchState[kBatchStateBadRectSpans], as the reference throws): N x row N * y + subRow of the native row (x0, y0) - (x1, y1): the native LineStepper and SystemClip; native
//   pixel p gives N sub-steps (textures and Gouraud by K = clamp(phase((N P + s) num / (N den)), c(P), c(P + 1)), phase
//   floor forwards and ceil backwards) and its N x N block's row: slot N p + s is sub-texel i = s forwards, and
//   backwards i = 0 for s = 0 and i = N - s (sub-step s of the previous pixel; pixel 0 repeats itself) otherwise;
// - Quad: the 32-bit LineStepper over the N x end points, SystemClip over the N x extent of the clip area, antialiased
//   as the span says; texture and Gouraud steppers over the N x length, HSS from the native-equivalent length dmaj / N;
//   slot 2 * step + isAA;
// - Replicate: the native raster's line loop (include/vdp1_raster_line.hlsli), each native fragment written as its
//   N x N block at slots N^2 * (2 * step + isAA) + j * N + i.
// Clipping, mesh, double interlace, the alternate field and the FB address come from the native coordinates
// (floor(X / N), floor(Y / N)) of each N x pixel.
// Bindings (src/gpu/vdp1/vdp1_bindings.hpp kRasterNxBindings): commands (0), N x spans (1), VDP1 VRAM (2), fragments
// (16), unit counts (17, N^2 * 262,144), batch state (22). Push constants: BatchParams (scale = N, 2 to 4).
//
// Variants (VDP1_NX_RASTER_MODE; the overwrite-class fast path of research section 1.6, vdp1_hw_params.hpp
// kBatchOverwrite*, kBatchHybrid): 0 (this file) counts every fragment for the ordered resolve; 1
// (cs_vdp1_raster_nx_overwrite.hlsl) keeps each unit's highest slot + 1 instead (8 bpp odd bytes in the second half of
// the unit offsets, Vdp1NxWinnerIndex), which resolve_fast_nx applies; 2 (cs_vdp1_raster_nx_hybrid.hlsl) keeps each
// byte's last overwrite-class slot + 1 in the unit offsets, for filter_nx. Variants 1 and 2 also bind the unit offsets
// (21; kRasterNxWinnersBindings), and 2 no unit counts (kRasterNxHybridBindings).
// VDP1_NX_COVER 1 (cs_vdp1_raster_nx_cover.hlsl, .._overwrite_cover and .._hybrid_cover: VDP1 crack fill) also marks
// the draw framebuffer's cover map (25) with the command's number (CoverRasterParams::coverBase + its index): every
// fragment for the main framebuffer, and the transparent and end-code texels and mesh holes the command steps on.

#ifndef VDP1_NX_RASTER_MODE
#define VDP1_NX_RASTER_MODE 0
#endif

#ifndef VDP1_NX_COVER
#define VDP1_NX_COVER 0
#endif

#define VDP1_RASTER_NX 1

#include "vdp1_defs.hlsli"
#if VDP1_NX_RASTER_MODE != 0
#include "vdp1_overwrite_nx.hlsli"
#endif
#include "vdp1_params.hlsli"

#if VDP1_NX_COVER
#include "vdp1_cover_nx.hlsli"
[[vk::push_constant]] CoverRasterParams g_coverBatch;
#define g_batch g_coverBatch.batch
#else
[[vk::push_constant]] BatchParams g_batch;
#endif

StructuredBuffer<CommandParams> g_commands : register(t0);
StructuredBuffer<NxSpan> g_spans : register(t1);
ByteAddressBuffer g_vram : register(t2);
RWStructuredBuffer<Fragment> g_fragments : register(u0);
#if VDP1_NX_RASTER_MODE != 2
RWStructuredBuffer<uint> g_unitCounts : register(u1);
#endif
#if VDP1_NX_RASTER_MODE != 0
RWStructuredBuffer<uint> g_unitOffsets : register(u5);
#endif
RWStructuredBuffer<uint> g_batchState : register(u6);
#if VDP1_NX_COVER
RWStructuredBuffer<uint> g_coverMap : register(u9);

static uint s_coverId = 0; // the span's command

// N x unit `unit` of the N x target `target` is covered by the command
void NxCover(uint unit, uint target) {
    const uint native = Vdp1NxFragNativeTarget(target);
    if (!Vdp1FragMesh(native)) {
        const uint sub = g_batch.scale * g_batch.scale;
        const uint block = unit / sub;
        InterlockedMax(g_coverMap[(block * 2 + (Vdp1FragOddByte(native) ? 1 : 0)) * sub + (unit - block * sub)],
                       s_coverId << 2);
    }
}
#endif

#if VDP1_NX_RASTER_MODE != 0
// The span's command: 1 when its fragments are overwrite-class (Vdp1NxFragOverwrite); and what an odd byte adds to
// Vdp1NxWinnerIndex (0: both bytes share the entry). The same for every fragment, so worked out once per span
static uint s_overwrite = 0;
static uint s_oddByteBase = 0;

void SetWinnerClass(CommandParams cmd, uint n) {
    const bool mesh = Vdp1CmdMesh(cmd.drawFlags) && Vdp1RasTransparentMeshes(cmd.rasterFlags);
    const uint native = Vdp1MakeFragmentTarget(0, false, true, Vdp1CmdColorCalc(cmd.drawFlags), mesh,
                                               Vdp1CmdMsbOn(cmd.drawFlags), Vdp1RasPixel8(cmd.rasterFlags), false);
    s_overwrite = Vdp1NxFragOverwrite(native) ? 1 : 0;
    s_oddByteBase = Vdp1NxWinnerIndex(0, native, n);
}

// A fragment at absolute `slot` of N x unit `unit` (N x target `target`), in place of the ordered count
// (vdp1_raster_line.hlsli WriteSlot)
void NxCountFragment(uint unit, uint slot, uint target) {
    const uint oddByte = (target >> (18 + kNxFragFlagShift)) & 1;
#if VDP1_NX_RASTER_MODE == 1
    if (oddByte * s_oddByteBase == 0) {
        InterlockedMax(g_unitCounts[unit], slot + 1);
    } else {
        InterlockedMax(g_unitOffsets[unit + s_oddByteBase], slot + 1);
    }
#else
    if (s_overwrite != 0) {
        InterlockedMax(g_unitOffsets[unit + oddByte * s_oddByteBase], slot + 1);
    }
#endif
}
#endif
#include "vdp1_raster_line.hlsli"

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID, uint3 tid : SV_GroupThreadID) {
    RasterMain(id, tid);
}

// VDP1PlotPixel up to the write at the native coordinates of an N x pixel (the reference's PixelWriter).
// What the command fixes for all its pixels is kept as integers combined with the pixel's own bits, not as bools:
// Adreno 740's driver (0676.53) loses such a bool inside the pixel loops (it took the mesh branch of commands without
// mesh, so about every third dot of a rectangle was missing).
struct NxPlotter {
    ClipRect clip;
    uint userClip, clipInside; // 1: user clipping on; 1: it is the inside that is left out
    uint meshHoles;            // 1: pixels with an odd x ^ y are left out
    uint oneField, drawLine;   // 1: only rows of drawLine's parity are drawn
    uint altRows;              // 1: odd rows go to the alternate framebuffer
    uint rowShift;             // 1: two rows per framebuffer row
    uint fbSizeH, wordShift;   // wordShift 1: a word per pixel, 0: a byte
    uint targetFlags;          // the fragment target without word, alternate and odd-byte bits
    uint colorMask, blendMask; // the bits taken from the colour, and from the colour after Gouraud
    uint coverMeshOff;         // 1: the command draws into the mesh framebuffer, which has no cover map
    bool gouraudEnable;
    uint n;
    uint lastX, lastY; // the last N x column and row inside the system clip
    uint inverse;      // of n, in 1/65536: exact for the coordinates inside the clip
};

NxPlotter MakePlotter(CommandParams cmd, uint n) {
    const uint df = cmd.drawFlags;
    const uint rf = cmd.rasterFlags;
    const bool mesh = Vdp1CmdMesh(df);
    const bool transparentMeshes = Vdp1RasTransparentMeshes(rf);
    const bool bothFields = Vdp1RasDeinterlace(rf) && Vdp1RasDoubleDensity(rf);
    const bool interlaced = Vdp1RasDblInterlace(rf);
    const bool pixel8 = Vdp1RasPixel8(rf);
    const bool msbOn = Vdp1CmdMsbOn(df);
    NxPlotter p;
    p.clip = EffectiveClip(cmd, Vdp1RasDoubleV(rf));
    p.userClip = Vdp1CmdUserClip(df) ? 1 : 0;
    p.clipInside = Vdp1CmdClippingMode(df) ? 1 : 0;
    p.meshHoles = mesh && !transparentMeshes ? 1 : 0;
    p.oneField = Vdp1RasDoubleDensity(rf) && !Vdp1RasDeinterlace(rf) && interlaced ? 1 : 0;
    p.drawLine = Vdp1RasDblInterlaceDrawLine(rf) ? 1 : 0;
    p.altRows = bothFields ? 1 : 0;
    p.rowShift = bothFields || interlaced ? 1 : 0;
    p.fbSizeH = Vdp1RasFbSizeH(rf);
    p.wordShift = pixel8 ? 0 : 1;
    p.targetFlags = Vdp1MakeFragmentTarget(0, false, false, Vdp1CmdColorCalc(df), transparentMeshes && mesh, msbOn,
                                           pixel8, transparentMeshes);
    p.gouraudEnable = Vdp1CmdGouraud(df);
    const uint mask = msbOn ? 0 : pixel8 ? 0xFF : 0xFFFF;
    p.blendMask = p.gouraudEnable && !pixel8 ? mask : 0;
    p.colorMask = mask & ~p.blendMask;
    p.coverMeshOff = transparentMeshes && mesh ? 1 : 0;
    p.n = n;
    p.lastX = n * uint(p.clip.sysH + 1) - 1;
    p.lastY = n * uint(p.clip.sysV + 1) - 1;
    p.inverse = n == 2 ? 32768 : n == 3 ? 21846 : 16384;
    return p;
}

// The fragment colour of VDP1PlotPixel, `blended` the colour after Gouraud
uint PlotColor(NxPlotter p, uint color, uint blended) {
    return (color & p.colorMask) | (blended & p.blendMask);
}

// VDP1IsPixelClipped
bool NxClipped(NxPlotter p, int x, int y) {
    const ClipRect c = p.clip;
    const uint user = x < c.userX0 || x > c.userX1 || y < c.userY0 || y > c.userY1 ? 1 : 0;
    return x < 0 || x > c.sysH || y < 0 || y > c.sysV || ((user ^ p.clipInside) & p.userClip) != 0;
}

// Whether native row y belongs to the field that is not drawn
bool NxOtherField(NxPlotter p, int y) {
    return ((uint(y) ^ p.drawLine) & p.oneField) != 0;
}

// The native target's word, alternate and odd-byte bits (a mask of kFragUnitMask and bit 18) of native pixel (x, y)
uint NxFbPlace(NxPlotter p, int x, int y) {
    const uint alt = uint(y) & p.altRows;
    const uint fbOffset = (((uint(y) >> p.rowShift) * p.fbSizeH + uint(x)) << p.wordShift) & 0x3FFFF;
    return (fbOffset >> 1) | (alt << 17) | ((fbOffset & 1) << 18);
}

#if VDP1_NX_COVER
// The command steps on sub-pixel (i, j) of native pixel (x, y) and leaves it out (a transparent or end-code texel, a
// mesh hole)
void NxLeaveOut(NxPlotter p, int x, int y, uint i, uint j) {
    if (p.coverMeshOff != 0 || NxOtherField(p, y) || NxClipped(p, x, y)) {
        return;
    }
    const uint place = NxFbPlace(p, x, y);
    const uint fbOffset = ((place & kWordIndexMask) << 1) | (place >> 18);
    InterlockedMax(g_coverMap[Vdp1NxCoverIndex((place & kFragAltBit) != 0, fbOffset, j * p.n + i, p.n)], s_coverId << 2);
}

void NxLeaveOutNative(CommandParams cmd, int x, int y) {
    const NxPlotter p = MakePlotter(cmd, s_scale);
    for (uint j = 0; j < p.n; ++j) {
        for (uint i = 0; i < p.n; ++i) {
            NxLeaveOut(p, x, y, i, j);
        }
    }
}
#endif

// Sub-pixel (i, j) of native pixel (x, y) at `slot`
void NxPlot(NxPlotter p, inout SlotWriter w, int x, int y, uint i, uint j, uint slot, uint color) {
    if ((uint(x ^ y) & p.meshHoles) != 0) {
#if VDP1_NX_COVER
        NxLeaveOut(p, x, y, i, j);
#endif
        return;
    }
    if (NxOtherField(p, y) || NxClipped(p, x, y)) {
        return;
    }
    const uint target = p.targetFlags | NxFbPlace(p, x, y);
    const uint unit = Vdp1NxUnit(Vdp1FragUnit(target), j * p.n + i, p.n);
    WriteSlot(w, slot, unit, Vdp1MakeNxFragmentTarget(unit, target), color);
}

// The native pixel (xy) and sub-pixel (zw) of a quad's N x pixel inside the system clip
uint4 NxSplit(NxPlotter p, int X, int Y) {
    const uint2 native = (uint2(X, Y) * p.inverse) >> 16;
    return uint4(native, uint2(X, Y) - native * p.n);
}

// N x pixel (X, Y) of a quad at `slot`
void NxPlotQuad(NxPlotter p, inout SlotWriter w, int X, int Y, uint slot, uint color) {
    if (uint(X) <= p.lastX && uint(Y) <= p.lastY) {
        const uint4 at = NxSplit(p, X, Y);
        NxPlot(p, w, int(at.x), int(at.y), at.z, at.w, slot, color);
    }
}

#if VDP1_NX_COVER
void NxLeaveOutQuad(NxPlotter p, int X, int Y) {
    if (uint(X) <= p.lastX && uint(Y) <= p.lastY) {
        const uint4 at = NxSplit(p, X, Y);
        NxLeaveOut(p, int(at.x), int(at.y), at.z, at.w);
    }
}
#endif
// ---------------------------------------------------------------------------------------------------------------------
// Rect sub-steps (the reference's PhaseCount, NextTexelCount and SubGouraud)

// floor (or ceil) of (N P + s) num / (N den), 32-bit unsigned as the reference
uint PhaseCount(uint num, uint den, uint n, uint P, uint s, bool ceilPhase) {
    if (den == 0) {
        return 0;
    }
    const uint numerator = (n * P + s) * num;
    const uint denominator = n * den;
    return (numerator + (ceilPhase ? denominator - 1 : 0)) / denominator;
}

// The native texture stepper's texel count at the next pixel, without changing `t`
uint NextTexelCount(TextureStepper t, uint count) {
    TextureStepPixel(t);
    while (TextureShouldStepTexel(t)) {
        TextureStepTexel(t);
        ++count;
    }
    return count;
}

// Gouraud sub-steps per channel: v(P) from the native stepper, U(P) = (v(P) - v0) * fracInc the steps from the value
// after setup, rate (|intInc| den + num) / den of the reduced channel:
//   U = clamp(phase((N P + s) rate), U(P), U(P + 1))
struct SubGouraudChannel {
    int v0, f;
    uint rateNum, rateDen;
};

SubGouraudChannel MakeSubGouraudChannel(GouraudChannel c) {
    SubGouraudChannel s;
    s.v0 = c.value;
    s.f = c.fracInc;
    s.rateNum = uint(abs(c.intInc) * c.den + c.num);
    s.rateDen = uint(c.den);
    return s;
}

struct SubGouraud {
    GouraudStepper cur, next;
    SubGouraudChannel r, g, b;
    int value[3];
    uint n, P, s;
    bool ceilPhase;
};

int SubGouraudValue(SubGouraud sg, SubGouraudChannel c, GouraudChannel cur, GouraudChannel next) {
    if (sg.s == 0 || c.rateDen == 0) {
        return cur.value;
    }
    const int u0 = (cur.value - c.v0) * c.f;
    const int u1 = max(u0, (next.value - c.v0) * c.f);
    const int fl = int(PhaseCount(c.rateNum, c.rateDen, sg.n, sg.P, sg.s, sg.ceilPhase));
    return c.v0 + c.f * clamp(fl, u0, u1);
}

void SubGouraudUpdate(inout SubGouraud sg) {
    sg.value[0] = SubGouraudValue(sg, sg.r, sg.cur.r, sg.next.r);
    sg.value[1] = SubGouraudValue(sg, sg.g, sg.cur.g, sg.next.g);
    sg.value[2] = SubGouraudValue(sg, sg.b, sg.cur.b, sg.next.b);
}

// `setup`: the native stepper right after setup; `skip`: the native pixels skipped before the first one
SubGouraud MakeSubGouraud(GouraudStepper setup, uint n, uint skip, bool ceilPhase) {
    SubGouraud sg;
    sg.n = n;
    sg.P = skip;
    sg.s = 0;
    sg.ceilPhase = ceilPhase;
    sg.r = MakeSubGouraudChannel(setup.r);
    sg.g = MakeSubGouraudChannel(setup.g);
    sg.b = MakeSubGouraudChannel(setup.b);
    sg.cur = setup;
    GouraudSkip(sg.cur, skip);
    sg.next = sg.cur;
    GouraudStep(sg.next);
    sg.value[0] = 0;
    sg.value[1] = 0;
    sg.value[2] = 0;
    SubGouraudUpdate(sg);
    return sg;
}

void SubGouraudStep(inout SubGouraud sg) {
    if (++sg.s == sg.n) {
        sg.s = 0;
        ++sg.P;
        sg.cur = sg.next;
        GouraudStep(sg.next);
    }
    SubGouraudUpdate(sg);
}

uint SubGouraudBlend(SubGouraud sg, uint base) {
    const uint r = uint(clamp(sg.value[0] + int(base & 0x1F) - 16, 0, 31));
    const uint g = uint(clamp(sg.value[1] + int((base >> 5) & 0x1F) - 16, 0, 31));
    const uint b = uint(clamp(sg.value[2] + int((base >> 10) & 0x1F) - 16, 0, 31));
    return r | (g << 5) | (b << 10) | (base & 0x8000);
}

// ---------------------------------------------------------------------------------------------------------------------
// Rect

// The states of one native pixel's sub-steps (stepping order): drawn and the colour; `count` sub-steps reached
// Packed, not arrays: Adreno 740's driver keeps arrays with varying indices in slow memory (raster_nx took 1.7 x the
// time)
struct PixelStates {
    uint drawn;    // bit s: sub-step s
    uint color[2]; // 16 bits per sub-step, constant indices only
    uint count;
};

PixelStates NoStates() {
    PixelStates st;
    st.drawn = 0;
    st.color[0] = 0;
    st.color[1] = 0;
    st.count = 0;
    return st;
}

// Sub-step s, set once, in order
void AddState(inout PixelStates st, uint s, bool drawn, uint color) {
    st.drawn |= drawn ? 1u << s : 0;
    const uint part = (color & 0xFFFF) << ((s & 1) * 16);
    st.color[0] |= s < 2 ? part : 0;
    st.color[1] |= s < 2 ? 0 : part;
    st.count = s + 1;
}

bool StateDrawn(PixelStates st, uint s) {
    return ((st.drawn >> s) & 1) != 0;
}

uint StateColor(PixelStates st, uint s) {
    return ((s < 2 ? st.color[0] : st.color[1]) >> ((s & 1) * 16)) & 0xFFFF;
}

// Native pixel p's N x N block row: slot N p + s. Forwards sub-texel s takes sub-step s of p; backwards sub-texel 0 is
// sub-step 0 of p and sub-texel N - s (s > 0) sub-step s of p - 1 (pixel 0: its own sub-step 0). `back`: 1 backwards
void EmitRectBlock(NxPlotter p, inout SlotWriter w, uint n, uint back, uint pixel, int x, int y, uint j, PixelStates cur,
                   PixelStates prev) {
    for (uint s = 0; s < n; ++s) {
        const uint later = min(s, 1) & back;         // 1: backwards, not the first sub-step
        const uint before = later & min(pixel, 1);   // 1: ... which the previous pixel has
        const uint k = before != 0 ? s : s * (1 - back);
        const uint i = later != 0 ? n - s : s;
        const bool has = before != 0 || k < cur.count;
        const bool drawn = before != 0 ? StateDrawn(prev, k) : StateDrawn(cur, k);
        const uint color = before != 0 ? StateColor(prev, k) : StateColor(cur, k);
        if (has && drawn) {
            NxPlot(p, w, x, y, i, j, n * pixel + s, color);
        }
#if VDP1_NX_COVER
        else if (has) {
            NxLeaveOut(p, x, y, i, j);
        }
#endif
    }
}
void RasterRect(NxSpan span, CommandParams cmd, inout SlotWriter w, uint n) {
    const NxPlotter p = MakePlotter(cmd, n);
    const int ax = asint(span.x0), ay = asint(span.y0), bx = asint(span.x1), by = asint(span.y1);
    if (LineSystemClipped(p.clip, ax, ay, bx, by)) {
        return;
    }
    const uint df = cmd.drawFlags;
    const uint rf = cmd.rasterFlags;
    LineStepper ln = MakeLineStepper(ax, ay, bx, by, Vdp1CmdAntiAlias(df));
    const uint skip = LineSystemClip(ln, p.clip.sysH, p.clip.sysV);
    if (ln.xMajInc == 0) {
        // not a horizontal row (the reference throws; the generator never emits one): skipped, counted
        uint words, stride;
        g_batchState.GetDimensions(words, stride);
        if (kBatchStateBadRectSpans < words) {
            InterlockedAdd(g_batchState[kBatchStateBadRectSpans], 1);
        }
        return;
    }
    const bool forward = ln.xMajInc > 0;
    const uint back = forward ? 0 : 1;
    const uint subRow = Vdp1NxSpanSubRow(span.flags);

    SubGouraud gouraud;
    if (p.gouraudEnable) {
        gouraud = MakeSubGouraud(MakeGouraudStepper(ln.dmaj + 1, Vdp1Lo16(span.gouraudLR), Vdp1Hi16(span.gouraudLR)),
                                 n, skip, !forward);
    } else {
        gouraud = MakeSubGouraud(MakeGouraudStepper(1, 0, 0), n, 0, false);
    }

    PixelStates prev = NoStates();
    uint pixel = 0;
    if (!Vdp1CmdTextured(df)) {
        const uint color = cmd.color & 0xFFFF;
        for (LineStep(ln); LineCanStep(ln); LineStep(ln)) {
            PixelStates cur = NoStates();
            for (uint s = 0; s < n; ++s) {
                AddState(cur, s, true, PlotColor(p, color, SubGouraudBlend(gouraud, color)));
                if (p.gouraudEnable) {
                    SubGouraudStep(gouraud);
                }
            }
            EmitRectBlock(p, w, n, back, pixel, ln.x, ay, subRow, cur, prev);
            prev = cur;
            ++pixel;
        }
        return;
    }

    const uint colorMode = Vdp1CmdColorMode(df);
    const bool endCodeDisable = Vdp1CmdEndCodeDisable(df);
    const uint leaveTransparent = Vdp1CmdTransparentPixelDisable(df) ? 0 : 1;
    const uint charSizeH = max(Vdp1Lo16(cmd.charSize), 1u);
    int uStart = 0;
    int uEnd = int(charSizeH) - 1;
    if (Vdp1CmdFlipH(df)) {
        const int t = uStart;
        uStart = uEnd;
        uEnd = t;
    }
    const bool hss = Vdp1CmdHighSpeedShrink(df) && ln.dmaj < charSizeH - 1; // decided natively
    TextureStepper u = MakeTextureStepper(ln.dmaj + 1, uStart, uEnd, hss, Vdp1RasEvenOddCoordSelect(rf) ? 1 : 0);
    TextureSkipPixels(u, skip);
    const int v0 = u.value;
    const uint v = Vdp1NxSpanTexV(span.flags);
    TexelState texel;
    texel.color = 0;
    texel.transparent = true;
    texel.hasEndCode = false;
    texel.endCodeCount = hss ? kIntMin : 0;
    ReadTexel(cmd, colorMode, endCodeDisable, uint(v0), v, charSizeH, texel);
    uint count = 0; // native texel steps (catch-up loops)
    uint read = 0;  // texels read
    bool ended = false;
    for (LineStep(ln); LineCanStep(ln) && !ended; LineStep(ln)) {
        const uint P = skip + ln.step - 1;
        while (TextureShouldStepTexel(u)) {
            TextureStepTexel(u);
            ++count;
        }
        const uint next = NextTexelCount(u, count);
        PixelStates cur = NoStates();
        for (uint s = 0; s < n; ++s) {
            const uint K = s == 0 ? count
                                  : clamp(PhaseCount(uint(u.num), uint(u.den), n, P, s, !forward), count, max(count, next));
            while (read < K) {
                ++read;
                ReadTexel(cmd, colorMode, endCodeDisable, uint(v0 + u.inc * int(read)), v, charSizeH, texel);
                if (texel.endCodeCount == 2) {
                    break;
                }
            }
            if (texel.endCodeCount == 2) {
                ended = true; // the line ends before this sub-step
                break;
            }
            AddState(cur, s, !texel.hasEndCode && ((texel.transparent ? 1 : 0) & leaveTransparent) == 0,
                     PlotColor(p, texel.color, SubGouraudBlend(gouraud, texel.color)));
            if (p.gouraudEnable) {
                SubGouraudStep(gouraud);
            }
        }
        TextureStepPixel(u);
        EmitRectBlock(p, w, n, back, pixel, ln.x, ay, subRow, cur, prev);
        prev = cur;
        ++pixel;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Quad

void RasterQuad(NxSpan span, CommandParams cmd, inout SlotWriter w, uint n) {
    const NxPlotter p = MakePlotter(cmd, n);
    const uint df = cmd.drawFlags;
    const uint rf = cmd.rasterFlags;
    // The N x extent of the system clip area: native pixel x covers N x columns N x .. N x + N - 1
    const int maxX = int(n) * (p.clip.sysH + 1) - 1;
    const int maxY = int(n) * (p.clip.sysV + 1) - 1;
    LineStepper ln = MakeLineStepperShifted(asint(span.x0), asint(span.y0), asint(span.x1), asint(span.y1),
                                            Vdp1NxSpanAntiAlias(span.flags), 0);
    const uint skip = LineSystemClip(ln, maxX, maxY);
    GouraudStepper gouraud = MakeGouraudStepper(1, 0, 0);
    if (p.gouraudEnable) {
        gouraud = MakeGouraudStepper(ln.dmaj + 1, Vdp1Lo16(span.gouraudLR), Vdp1Hi16(span.gouraudLR));
        GouraudSkip(gouraud, skip);
    }

    bool aa = false;
    if (!Vdp1CmdTextured(df)) {
        const uint color = cmd.color & 0xFFFF;
        for (LineStep(ln); LineCanStep(ln); aa = LineStep(ln)) {
            const uint c = PlotColor(p, color, GouraudBlend(gouraud, color));
            NxPlotQuad(p, w, ln.x, ln.y, 2 * (ln.step - 1), c);
            if (aa) {
                NxPlotQuad(p, w, ln.x + ln.aaXInc, ln.y + ln.aaYInc, 2 * (ln.step - 1) + 1, c);
            }
            if (p.gouraudEnable) {
                GouraudStep(gouraud);
            }
        }
        return;
    }

    const uint colorMode = Vdp1CmdColorMode(df);
    const bool endCodeDisable = Vdp1CmdEndCodeDisable(df);
    const uint leaveTransparent = Vdp1CmdTransparentPixelDisable(df) ? 0 : 1;
    const uint charSizeH = max(Vdp1Lo16(cmd.charSize), 1u);
    int uStart = 0;
    int uEnd = int(charSizeH) - 1;
    if (Vdp1CmdFlipH(df)) {
        const int t = uStart;
        uStart = uEnd;
        uEnd = t;
    }
    const bool hss = Vdp1CmdHighSpeedShrink(df) && ln.dmaj / n < charSizeH - 1; // the native-equivalent length
    TextureStepper u = MakeTextureStepper(ln.dmaj + 1, uStart, uEnd, hss, Vdp1RasEvenOddCoordSelect(rf) ? 1 : 0);
    TextureSkipPixels(u, skip);
    const uint v = Vdp1NxSpanTexV(span.flags);
    TexelState texel;
    texel.color = 0;
    texel.transparent = true;
    texel.hasEndCode = false;
    texel.endCodeCount = hss ? kIntMin : 0;
    ReadTexel(cmd, colorMode, endCodeDisable, uint(u.value), v, charSizeH, texel);

    for (LineStep(ln); LineCanStep(ln); aa = LineStep(ln)) {
        while (TextureShouldStepTexel(u)) {
            TextureStepTexel(u);
            ReadTexel(cmd, colorMode, endCodeDisable, uint(u.value), v, charSizeH, texel);
            if (texel.endCodeCount == 2) {
                break;
            }
        }
        if (texel.endCodeCount == 2) {
            return;
        }
        TextureStepPixel(u);
        if (!texel.hasEndCode && ((texel.transparent ? 1 : 0) & leaveTransparent) == 0) {
            const uint c = PlotColor(p, texel.color, GouraudBlend(gouraud, texel.color & 0xFFFF));
            NxPlotQuad(p, w, ln.x, ln.y, 2 * (ln.step - 1), c);
            if (aa) {
                NxPlotQuad(p, w, ln.x + ln.aaXInc, ln.y + ln.aaYInc, 2 * (ln.step - 1) + 1, c);
            }
        }
#if VDP1_NX_COVER
        else {
            NxLeaveOutQuad(p, ln.x, ln.y);
            if (aa) {
                NxLeaveOutQuad(p, ln.x + ln.aaXInc, ln.y + ln.aaYInc);
            }
        }
#endif
        if (p.gouraudEnable) {
            GouraudStep(gouraud);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------

void RasterSpan(uint3 id) {
    const uint n = g_batch.scale;
    if (id.x >= g_batch.spanCount || n < 2 || n > kMaxNxScale) {
        return;
    }
    s_scale = n;
    uint spanCount, spanStride, cmdCount, cmdStride, fragCapacity, fragStride;
    g_spans.GetDimensions(spanCount, spanStride);
    g_commands.GetDimensions(cmdCount, cmdStride);
    g_fragments.GetDimensions(fragCapacity, fragStride);
    const uint spanIndex = g_batch.spanOffset + id.x;
    if (spanIndex >= spanCount) {
        return;
    }
    const NxSpan span = g_spans[spanIndex];
    const uint cmdIndex = g_batch.cmdOffset + span.cmdIndex;
    if (cmdIndex >= cmdCount) {
        return;
    }
    const CommandParams cmd = g_commands[cmdIndex];
#if VDP1_NX_COVER
    s_coverId = g_coverBatch.coverBase + span.cmdIndex;
#endif

#if VDP1_NX_RASTER_MODE != 0
    SetWinnerClass(cmd, n);
#endif

    // The span's slots: up to the next span's first slot (the last span's: the sub-batch's slot count)
    const uint slotEnd = id.x + 1 < g_batch.spanCount && spanIndex + 1 < spanCount ? g_spans[spanIndex + 1].slotBase
                                                                                   : g_batch.fragmentCount;
    const uint limit = min(g_batch.fragmentCount, fragCapacity);
    const uint room = span.slotBase < limit ? limit - span.slotBase : 0;
    SlotWriter writer;
    writer.fragBase = span.slotBase;
    writer.next = 0;
    writer.end = min(slotEnd > span.slotBase ? slotEnd - span.slotBase : 0, room);

    switch (Vdp1NxSpanKind(span.flags)) {
    case kNxSpanRect: RasterRect(span, cmd, writer, n); break;
    case kNxSpanQuad: RasterQuad(span, cmd, writer, n); break;
    case kNxSpanReplicate:
        RasterNativeLine(cmd, asint(span.x0), asint(span.y0), asint(span.x1), asint(span.y1), span.gouraudLR,
                         Vdp1NxSpanTexV(span.flags), writer, false, 0);
        break;
    default: break;
    }

    // The slots after the last fragment
    ZeroSlotsUpTo(writer, writer.end);
}
