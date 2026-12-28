#pragma once

// Which backgrounds shader draws which layer of a batch (cs_vdp2_render_nbgs.hlsl, cs_vdp2_render_nbgs_bitmap.hlsl,
// cs_vdp2_render_nbgs_nx.hlsl, cs_vdp2_render_nbgs_nx_bitmap.hlsl,
// cs_vdp2_render_nbgs_fx.hlsl, cs_vdp2_render_rbgs.hlsl, cs_vdp2_render_rbgs_bitmap.hlsl), shared by the Vulkan and
// OpenGL back halves. The layers are NBG0-3 (0-3), RBG0-1 (4-5)
// and the colour calculation window (6).

#include "vdp2_front.hpp"

#include <algorithm>
#include <cstdint>

namespace brimir::gpu::vdp2 {

inline constexpr uint32_t kBgLayerColorCalcWindow = 6;
inline constexpr uint32_t kBgLayerBits = 3; // per dispatch z in VDP2CommonRenderParams::bgLayers

/// @brief One backgrounds dispatch: `count` workgroups in z, the z-th drawing the layer in bits 3z to 3z + 2 of
/// `layers`. No dispatch when `count` is 0.
struct BgsPass {
    uint32_t layers = 0;
    uint32_t count = 0;

    void Add(uint32_t layer) {
        layers |= layer << (count++ * kBgLayerBits);
    }
};

/// @brief A batch's backgrounds dispatches. They write different layers, so they need no barrier between them.
struct BgsPasses {
    BgsPass nbgs;         // scroll NBGs without effects, and the colour calculation window
    BgsPass nbgBitmaps;   // bitmap NBGs without effects
    BgsPass nbgsNx;       // the same two, for the NBGs with N x N dots per native pixel
    BgsPass nbgBitmapsNx;
    BgsPass nbgsFx;       // NBGs with effects (NBGNeedsEffects)
    BgsPass rbgs;         // scroll RBGs
    BgsPass rbgBitmaps;
};

/// @brief The dispatches that draw the layers compose reads (cs_vdp2_compose.hlsl GetBGLayerIndex of the layers in
/// layerEnabled). The other layers' images keep what an earlier batch or frame left in them: the front half closes the
/// layer and the compose rows together when the common parameters change, so no compose reads them. `nativeNBGs`: the
/// NBGs with one dot per native pixel (NativeDetailNBGs; all of them at internal resolution 1).
inline BgsPasses SelectBgsPasses(const Vdp2Batch &batch, uint32_t nativeNBGs = 0b1111) {
    const auto &params = batch.common.layerParams;
    BgsPasses passes;
    const auto bitmap = [&](uint32_t layer) { return ((batch.bitmapLayers >> layer) & 1u) != 0; };
    const auto addNBG = [&](uint32_t index) {
        const bool native = ((nativeNBGs >> index) & 1u) != 0;
        BgsPass &pass = ((batch.nbgEffects >> index) & 1u) != 0 ? passes.nbgsFx
                        : bitmap(index) ? (native ? passes.nbgBitmaps : passes.nbgBitmapsNx)
                                        : (native ? passes.nbgs : passes.nbgsNx);
        pass.Add(index);
    };
    const auto addRBG = [&](uint32_t layer) { (bitmap(layer) ? passes.rbgBitmaps : passes.rbgs).Add(layer); };
    const bool rbg1 = ((params.bgEnabled >> 5) & 1u) != 0;
    const auto shown = [&](uint32_t layer) { return ((params.layerEnabled >> layer) & 1u) != 0; };
    if (shown(2) && !rbg1) {
        addNBG(0);
    }
    for (uint32_t index = 1; index < 4; ++index) {
        if (shown(index + 2)) {
            addNBG(index);
        }
    }
    if (shown(1)) {
        addRBG(4);
    }
    if (shown(2) && rbg1) {
        addRBG(5);
    }
    passes.nbgs.Add(kBgLayerColorCalcWindow);
    return passes;
}

/// @brief At internal resolution `scale`, the NBGs (bit n: NBGn) whose N x N dots per native pixel are the same in every
/// row the frame draws: no zoom, no effects, and no scroll fraction that takes a sub-pixel (vdp2_bgs.hlsli
/// NBGSubPosition) into the next dot. The back half draws them at the native size, once per pixel, in their own layer of
/// the background image (VDP2CommonRenderParams::nativeNBGs). For the whole frame, since a compose dispatch may cover
/// rows of several batches.
inline uint32_t NativeDetailNBGs(const Vdp2FrameRecord &frame, uint32_t scale) {
    if (scale <= 1) {
        return 0;
    }
    uint32_t native = 0b1111;
    for (const Vdp2Batch &batch : frame.batches) {
        if (batch.layerLines == 0) {
            continue;
        }
        if (uint64_t{batch.layerParamsOffset} + sizeof(VDP2LayerRenderParams) > frame.arena.size()) {
            return 0;
        }
        const auto &params =
            *reinterpret_cast<const VDP2LayerRenderParams *>(frame.arena.data() + batch.layerParamsOffset);
        const BgsPasses passes = SelectBgsPasses(batch);
        const auto drawn = [](const BgsPass &pass, uint32_t layer) {
            for (uint32_t z = 0; z < pass.count; ++z) {
                if (((pass.layers >> (z * kBgLayerBits)) & ((1u << kBgLayerBits) - 1)) == layer) {
                    return true;
                }
            }
            return false;
        };
        const auto &display = batch.common.displayParams;
        const bool halfRows = display.interlaceMode == static_cast<uint32_t>(ymir::vdp::InterlaceMode::SingleDensity) &&
                              !display.exclusiveMonitor;
        const uint32_t spanY = halfRows ? 2 * scale : scale;
        for (uint32_t n = 0; n < 4; ++n) {
            const uint32_t bit = 1u << n;
            if (drawn(passes.nbgsFx, n)) {
                native &= ~bit;
            }
            const NBGParams &nbg = params.nbg[n];
            if ((native & bit) == 0 || !(drawn(passes.nbgs, n) || drawn(passes.nbgBitmaps, n)) || !nbg.base.enabled) {
                continue;
            }
            const uint32_t lastSubY = ((spanY - 1) * nbg.scrollInc.y) / spanY;
            const uint32_t endY = std::min(batch.layerStartY + batch.layerLines, kMaxResV);
            for (uint32_t y = batch.layerStartY; y < endY; ++y) {
                const VDP2NBGLine &line = frame.nbgLines[n * kMaxResV + y];
                const uint32_t incH = static_cast<uint32_t>(line.scrollIncH);
                const uint32_t fracX = (static_cast<uint32_t>(line.fracScrollX) + nbg.scrollAmount.x) & 0xFF;
                const uint32_t fracY = (static_cast<uint32_t>(line.fracScrollY) + nbg.scrollAmount.y) & 0xFF;
                if ((incH & 0xFF) != 0 || fracX + ((scale - 1) * incH) / scale > 0xFF || fracY + lastSubY > 0xFF) {
                    native &= ~bit;
                    break;
                }
            }
        }
    }
    return native;
}

} // namespace brimir::gpu::vdp2
