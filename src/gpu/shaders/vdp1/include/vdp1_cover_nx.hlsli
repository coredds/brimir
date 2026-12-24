// Brimir: the N x cover map of the VDP1 crack fill (src/gpu/vdp1/vdp1_hw_params.hpp "N x cover map"): its constants and
// index, the push constants of the passes that use it. Host mirror and documentation there. Brimir only.
#ifndef BRIMIR_VDP1_COVER_NX_HLSLI
#define BRIMIR_VDP1_COVER_NX_HLSLI

#include "vdp1_defs.hlsli"
#include "vdp1_params.hlsli"

static const uint kCoverAcross = 1;
static const uint kCoverDown = 2;
static const uint kCoverReservedId = 1;

uint Vdp1NxCoverIndex(bool alt, uint byte, uint sub, uint scale) {
    return ((alt ? kFbramSliceSize : 0u) + byte) * scale * scale + sub;
}

// Push constants of the raster_nx variants that mark the map
struct CoverRasterParams {
    BatchParams batch;
    uint coverBase;
};

// Push constants of the CPU framebuffer writes' pass
struct CoverFbWriteParams {
    FbWriteParams run;
    uint scale;
    uint fb;
};

// Push constants of the crack fill
struct CrackFillParams {
    uint fb;
    uint rasterFlags;
    uint scale;
    uint down;
};

bool Vdp1CrackFillFields(uint rasterFlags) {
    return Vdp1RasDeinterlace(rasterFlags) && Vdp1RasDoubleDensity(rasterFlags);
}
uint Vdp1CrackFillLines(uint rasterFlags) {
    return (kFbramSliceSize / (Vdp1RasFbSizeH(rasterFlags) * (Vdp1RasPixel8(rasterFlags) ? 1u : 2u)))
           << (Vdp1CrackFillFields(rasterFlags) ? 1 : 0);
}

#endif
