// Brimir: the VDP1 crack fill (vdp1_hw_params.hpp "N x cover map"), one of its two passes over the framebuffer about to
// be shown: across (down = 0), then down (down = 1). Specified by the CPU reference's CrackFill
// (tests/unit/vdp1_nx_reference.cpp). Brimir only.
//
// One thread per sub-pixel of the picture. An uncovered one looks for the nearest covered sub-pixels before and after
// it in its row (column); when both exist, their commands differ and the run between them is under N sub-pixels, it
// takes the nearer one's colour (the one before on a tie) and its entry that command with the pass's flag. A pass
// treats the sub-pixels it writes as uncovered whatever it wrote (across: every flagged entry; down: kCoverDown), and
// never writes a covered one, so the threads do not depend on each other. The across pass also clears the flagged
// entries it does not fill: fills of an earlier picture that was not erased.
// Dispatch: ceil(width N / 8) x ceil(lines N / 8) groups of 8 x 8, the part the commands could draw to.
// Bindings (vdp1_bindings.hpp kCrackFillBindings): N x surface (24), the cover map of framebuffer `fb` (25). Push
// constants: CrackFillParams (scale = N, 2 to 4).

#include "vdp1_cover_nx.hlsli"

[[vk::push_constant]] CrackFillParams g_params;

RWByteAddressBuffer g_fbramNx : register(u8);
RWStructuredBuffer<uint> g_coverMap : register(u9);

#include "vdp1_fbram_nx.hlsli"

static const uint kScale = g_params.scale;
static const bool kPixel8 = Vdp1RasPixel8(g_params.rasterFlags);
static const bool kFields = Vdp1CrackFillFields(g_params.rasterFlags);
static const uint kPitch = Vdp1RasFbSizeH(g_params.rasterFlags);

struct Place {
    bool alt;
    uint byte;
    uint sub;
};

// v / N for v below 3 * 2^15, without the division
uint Native(uint v) {
    return kScale == 3 ? (v * 43691) >> 17 : v >> (kScale >> 1);
}

Place PlaceOf(uint2 pos) {
    const uint x = Native(pos.x);
    const uint y = Native(pos.y);
    const uint pixel = (kFields ? y >> 1 : y) * kPitch + x;
    Place p;
    p.alt = kFields && (y & 1) != 0;
    p.byte = kPixel8 ? pixel : pixel * 2;
    p.sub = (pos.y - y * kScale) * kScale + (pos.x - x * kScale);
    return p;
}

uint EntryIndex(Place p) {
    return Vdp1NxCoverIndex(p.alt, p.byte, p.sub, kScale);
}

// The command covering `pos` in this pass, 0: none. The odd byte's entry of a 16 bpp pixel (a CPU write) is never
// filled, so it counts whatever the fill does with the pixel's own.
uint CoverId(uint2 pos) {
    const uint at = EntryIndex(PlaceOf(pos));
    const uint e = g_coverMap[at];
    const uint covering = (e & (g_params.down != 0 ? kCoverDown : kCoverAcross | kCoverDown)) != 0 ? 0 : e >> 2;
    return kPixel8 ? covering : max(covering, g_coverMap[at + kScale * kScale] >> 2);
}

uint WordAddress(Place p) {
    const uint slice = p.alt ? Vdp1AltSlice(g_params.fb) : Vdp1MainSlice(g_params.fb);
    return Vdp1NxFbramByteAddress(slice, (p.byte >> 1) * kScale * kScale + p.sub, kScale);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    if (kScale < 2 || kScale > kMaxNxScale) {
        return;
    }
    const uint2 size = uint2(g_params.width, g_params.lines) * kScale;
    const uint2 pos = id.xy;
    if (any(pos >= size) || CoverId(pos) != 0) {
        return;
    }
    const bool down = g_params.down != 0;
    const uint2 step = down ? uint2(0, 1) : uint2(1, 0);
    const uint at = down ? pos.y : pos.x;
    const uint length = down ? size.y : size.x;
    // The distances to the covered sub-pixels before and after (their sum is the run + 1), at most N - 1 each
    uint before = 1, after = 1;
    uint idBefore = 0, idAfter = 0;
    for (; before < kScale && before <= at; ++before) {
        idBefore = CoverId(pos - step * before);
        if (idBefore != 0) {
            break;
        }
    }
    for (; idBefore != 0 && before + after <= kScale && at + after < length; ++after) {
        idAfter = CoverId(pos + step * after);
        if (idAfter != 0) {
            break;
        }
    }
    const uint own = EntryIndex(PlaceOf(pos));
    if (idAfter == 0 || idBefore == idAfter) {
        if (!down && g_coverMap[own] != 0) {
            g_coverMap[own] = 0;
        }
        return;
    }
    const bool fromBefore = before <= after;
    const Place to = PlaceOf(pos);
    const Place from = PlaceOf(fromBefore ? pos - step * before : pos + step * after);
    uint colour = NxReadWordAt(WordAddress(from));
    uint mask = 0xFFFF;
    if (kPixel8) {
        colour = ((from.byte & 1) != 0 ? colour & 0xFF : colour >> 8) * 0x0101;
        mask = (to.byte & 1) != 0 ? 0x00FF : 0xFF00;
    }
    NxWriteWordMaskedAt(WordAddress(to), colour, mask);
    g_coverMap[own] = ((fromBefore ? idBefore : idAfter) << 2) | (down ? kCoverDown : kCoverAcross);
}
