// Brimir: VDP1 erase pass, VDP1DoEraseFramebuffer (GPU stage 2; research section 4.2 #20). Written from the CPU
// reference's Erase (tests/unit/vdp1_raster_reference.cpp). Brimir only.
//
// Thread (x, y) of the dispatch writes the words of one buffer uint, x and x + 1 with x = (x1 & ~1) + 2 thread x, of
// row y1 + thread y of the region x1 <= x < x3, y1 <= y <= y3 (the front half computed it as software does, clamped
// and shifted): FBRAM word ((y << offsetShift) + x) & 0x1FFFF of the main
// framebuffer `fb` gets the erase value, and with the flags the alternate field too, and 0 in the mesh framebuffer(s).
// A write happens when its row-major index in the region is below writeLimit (a VBlank erase that runs out of cycles
// stops mid-row). Writes of rows that overlap (offset shift 8 with x >= 256) store the same value, so their order does
// not matter. A uint with both words erased is stored whole: atomic writes of its halves took eight times as long on a
// mobile GPU. Only one at the region's edge, shared with a word that stays, is written with atomics.
// Dispatch: ceil((x3 - x1) / 8) x ceil((y3 - y1 + 1) / 8) groups of 8 x 8 (more threads than uints: the rest end at
// once).
// Bindings (vdp1_bindings.hpp kEraseBindings): FBRAM (19). Push constants: EraseParams.

#include "vdp1_defs.hlsli"
#include "vdp1_params.hlsli"

[[vk::push_constant]] EraseParams g_erase;

RWByteAddressBuffer g_fbram : register(u3);

#include "vdp1_fbram.hlsli"

// The words of `mask` in the uint at byte address `at`
void EraseWords(uint at, uint bits, uint mask) {
    if (mask == 0xFFFFFFFFu) {
        g_fbram.Store(at, bits);
    } else if (mask != 0) {
        g_fbram.InterlockedAnd(at, ~mask);
        g_fbram.InterlockedOr(at, bits & mask);
    }
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    if (g_erase.x3 <= g_erase.x1 || g_erase.y3 < g_erase.y1) {
        return;
    }
    const uint width = g_erase.x3 - g_erase.x1;
    const uint rows = g_erase.y3 - g_erase.y1 + 1;
    const uint x = (g_erase.x1 & ~1u) + id.x * 2;
    if (x >= g_erase.x3 || id.y >= rows) {
        return;
    }
    const uint row = id.y * width;
    const bool first = x >= g_erase.x1 && row + (x - g_erase.x1) < g_erase.writeLimit;
    const bool second = x + 1 < g_erase.x3 && row + (x + 1 - g_erase.x1) < g_erase.writeLimit;
    const uint mask = (first ? 0xFFFFu : 0) | (second ? 0xFFFF0000u : 0);
    const uint y = g_erase.y1 + id.y;
    const uint word = ((y << g_erase.offsetShift) + x) & kWordIndexMask; // even: the uint's first word
    const uint fb = Vdp1EraseFb(g_erase.flags);
    const bool mirror = Vdp1EraseMirrorAlt(g_erase.flags);
    const uint value = ByteSwap16(g_erase.value & 0xFFFF);
    const uint bits = value | (value << 16);

    EraseWords(Vdp1FbramByteAddress(Vdp1MainSlice(fb), word), bits, mask);
    if (mirror) {
        EraseWords(Vdp1FbramByteAddress(Vdp1AltSlice(fb), word), bits, mask);
    }
    if (Vdp1EraseClearMesh(g_erase.flags)) {
        EraseWords(Vdp1FbramByteAddress(Vdp1MeshSlice(0, fb), word), 0, mask);
        if (mirror) {
            EraseWords(Vdp1FbramByteAddress(Vdp1MeshSlice(1, fb), word), 0, mask);
        }
    }
}
