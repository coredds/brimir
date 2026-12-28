// Derived from Ymir libs/ymir-core/res/shaders/src/vdp/vdp2_common_params.hlsli at 8cdf0a53.
// Host mirror: VDP2CommonRenderParams in src/gpu/vdp2/vdp2_hw_params.hpp (offsets checked against the reflection).
#ifndef YMIR_VDP_VDP2_COMMON_PARAMS_HLSLI
#define YMIR_VDP_VDP2_COMMON_PARAMS_HLSLI

// See C++ code for documentation on the fields

struct CommonRenderParams {
    // Brimir: the dispatch's rows: the first in bits 0-15, the one after the last in bits 16-31 (FirstRow, EndRow).
    uint startY;
    uint displayParams;
    uint layerParams;
    uint rotParams;
    uint spriteParams;
    // Brimir: latched TVMD.BDCLMD (VDP2Regs::borderColorModeLatch), used by software for display-off lines. It fills
    // the std430 hole before the 8-byte aligned uint2.
    uint borderColorModeLatch;
    uint2 spritePriosRatios;
    uint vcellScroll;
    uint windows;
    uint enhancements;
    // Brimir: the frame's output size (VDP2SetResolution), HRes in bits 0-15 and VRes in bits 16-31: the composite
    // pitch and the bounds every shader checks before touching its outputs. Set per dispatch by the back half, like
    // startY.
    uint outputSize;
    // Brimir: the internal resolution N (1-4) of the bgs and compose dispatches (0 reads as 1); the sprite and NBG
    // fetch passes are native.
    uint renderScale;
    // Brimir: VDP1 upscaling (GPU stage 3): N (2-4, equal to renderScale) in the N x sprite pass, which decodes the
    // N x VDP1 surface into the N x sprite layers, and in compose when it reads them; 0 everywhere else (the native
    // sprite layers).
    uint spriteScale;
    // Brimir: the layer each dispatch z of a backgrounds pass draws, 3 bits each from bit 0 (vdp2_bgs.hlsli). Set per
    // dispatch; 0 elsewhere.
    uint bgLayers;
    // Brimir: bit n: NBGn is drawn and read at the native size in its layer of the N x background image, as its dots
    // have no detail between the native pixels (N > 1). The block is 64 bytes.
    uint nativeNBGs;
};

// Brimir: the workgroup of the sprite, backgrounds and compose passes (kPixelGroupWidth and kPixelGroupHeight in
// vdp2_bindings.hpp). 128 threads: Adreno 7xx runs that many at once, and groups of 32 left most of it idle. The last
// row of groups can reach past the dispatch's rows: the shaders stop at EndRow.
#define VDP2_GROUP_X 64
#define VDP2_GROUP_Y 2

uint FirstRow(const CommonRenderParams params) {
    return params.startY & 0xFFFF;
}

uint EndRow(const CommonRenderParams params) {
    return params.startY >> 16;
}

#endif
