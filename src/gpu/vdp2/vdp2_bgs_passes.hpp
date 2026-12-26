#pragma once

// Which backgrounds shader draws which layer of a batch (cs_vdp2_render_nbgs.hlsl, cs_vdp2_render_nbgs_fx.hlsl,
// cs_vdp2_render_rbgs.hlsl), shared by the Vulkan and OpenGL back halves. The layers are NBG0-3 (0-3), RBG0-1 (4-5)
// and the colour calculation window (6).

#include "vdp2_front.hpp"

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
    BgsPass nbgs;   // NBGs without effects, and the colour calculation window
    BgsPass nbgsFx; // NBGs with effects (NBGNeedsEffects)
    BgsPass rbgs;
};

/// @brief The dispatches that draw the layers compose reads (cs_vdp2_compose.hlsl GetBGLayerIndex of the layers in
/// layerEnabled). The other layers' images keep what an earlier batch or frame left in them: the front half closes the
/// layer and the compose rows together when the common parameters change, so no compose reads them.
inline BgsPasses SelectBgsPasses(const Vdp2Batch &batch) {
    const auto &params = batch.common.layerParams;
    BgsPasses passes;
    const auto addNBG = [&](uint32_t index) {
        (((batch.nbgEffects >> index) & 1u) != 0 ? passes.nbgsFx : passes.nbgs).Add(index);
    };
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
        passes.rbgs.Add(4);
    }
    if (shown(2) && rbg1) {
        passes.rbgs.Add(5);
    }
    passes.nbgs.Add(kBgLayerColorCalcWindow);
    return passes;
}

} // namespace brimir::gpu::vdp2
