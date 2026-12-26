// Brimir: CPU framebuffer writes on the cover map (VDP1 crack fill), after fb_write_nx: the written bytes' blocks
// belong to no command (kCoverReservedId). One thread per record of the run; records of the other framebuffer than `fb`
// (whose map is bound) are skipped. Records of one byte store the same value. Specified by the CPU reference's
// ApplyFbWrites of a cover map (tests/unit/vdp1_nx_reference.cpp). Brimir only.
// Bindings (vdp1_bindings.hpp kCoverFbWriteBindings): FbWrite records (3), cover map (25). Push constants:
// CoverFbWriteParams (scale = N, 2 to 4).

#include "vdp1_cover_nx.hlsli"

[[vk::push_constant]] CoverFbWriteParams g_params;

StructuredBuffer<FbWrite> g_fbWrites : register(t3);
RWStructuredBuffer<uint> g_coverMap : register(u9);

void Reserve(bool alt, uint byte, uint scale) {
    const uint first = Vdp1NxCoverIndex(alt, byte, 0, scale);
    for (uint k = 0; k < scale * scale; ++k) {
        g_coverMap[first + k] = kCoverReservedId << 2;
    }
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    const uint scale = g_params.scale;
    uint records, stride;
    g_fbWrites.GetDimensions(records, stride);
    const uint index = g_params.run.offset + id.x;
    if (id.x >= g_params.run.count || index < g_params.run.offset || index >= records || scale < 2 ||
        scale > kMaxNxScale) {
        return;
    }
    const FbWrite w = g_fbWrites[index];
    if (Vdp1FbWriteFb(w.address) != g_params.fb) {
        return;
    }
    for (uint odd = 0; odd < 2; ++odd) {
        if ((w.mask & (odd != 0 ? 0x00FFu : 0xFF00u)) != 0) {
            const uint byte = Vdp1FbWriteWord(w.address) * 2 + odd;
            Reserve(false, byte, scale);
            if (Vdp1FbWriteMirrorAlt(w.address)) {
                Reserve(true, byte, scale);
            }
        }
    }
}
