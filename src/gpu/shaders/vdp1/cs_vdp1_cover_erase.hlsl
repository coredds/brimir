// Brimir: a VDP1 erase on the cover map (VDP1 crack fill), after erase_nx: nothing covers the erased native words'
// blocks any more, in the erased framebuffer (its map is bound) and in the alternate field with its flag. The region,
// word order, write limit and dispatch are erase_nx's (cs_vdp1_erase_nx.hlsl). Specified by the CPU reference's Erase
// of a cover map (tests/unit/vdp1_nx_reference.cpp). Brimir only.
// Bindings (vdp1_bindings.hpp kCoverEraseBindings): cover map (25). Push constants: EraseNxParams (scale = N, 2 to 4).

#include "vdp1_cover_nx.hlsli"

[[vk::push_constant]] EraseNxParams g_params;

RWStructuredBuffer<uint> g_coverMap : register(u9);

// The blocks of a native word's two bytes: 2 * N * N entries from `first` on. The counts are constants so that
// the compiler can merge the stores.
void EraseWord(uint first, uint scale) {
    if (scale == 4) {
        [unroll] for (uint k = 0; k < 32; ++k) {
            g_coverMap[first + k] = 0;
        }
    } else if (scale == 3) {
        [unroll] for (uint k = 0; k < 18; ++k) {
            g_coverMap[first + k] = 0;
        }
    } else {
        [unroll] for (uint k = 0; k < 8; ++k) {
            g_coverMap[first + k] = 0;
        }
    }
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const EraseParams e = g_params.erase;
    const uint scale = g_params.scale;
    if (e.x3 <= e.x1 || e.y3 < e.y1 || scale < 2 || scale > kMaxNxScale) {
        return;
    }
    const uint width = e.x3 - e.x1;
    if (id.x >= width || id.y >= e.y3 - e.y1 + 1 || id.y * width + id.x >= e.writeLimit) {
        return;
    }
    const uint byte = ((((e.y1 + id.y) << e.offsetShift) + e.x1 + id.x) & kWordIndexMask) * 2;
    // One field after the other: stores that alternate between the two are far slower (4x: 1.5 ms)
    EraseWord(Vdp1NxCoverIndex(false, byte, 0, scale), scale);
    if (Vdp1EraseMirrorAlt(e.flags)) {
        EraseWord(Vdp1NxCoverIndex(true, byte, 0, scale), scale);
    }
}
