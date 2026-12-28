#pragma once

// The rows of a batch that can show transparent mesh pixels, shared by the Vulkan and OpenGL back halves. The mesh
// layer of the sprite passes and the compositor with meshes (cs_vdp2_compose_mesh.hlsl) cost about as much again as the
// ones without, and the meshes of most games cover a few rows (shadows) or none.

#include "vdp2_front.hpp"

#include <algorithm>
#include <cstdint>

namespace brimir::gpu::vdp2 {

/// @brief Dispatch rows [first, end).
struct MeshRows {
    uint32_t first = 0, end = 0;
};

/// @brief The dispatch rows of `batch` whose dots can read a word of Vdp2FrameRecord::meshWords. The mesh layer of the
/// others is blank: a mesh framebuffer word of 0 shows nothing in every sprite type.
inline MeshRows FindMeshRows(const Vdp2FrameRecord &frame, const Vdp2Batch &batch) {
    using ymir::vdp::InterlaceMode;
    constexpr uint32_t kSliceWords = static_cast<uint32_t>(kSpriteSliceSize / 2);

    const VDP2CommonRenderParams &common = batch.common;
    const auto &sprite = common.spriteParams;
    const auto &display = common.displayParams;
    if (!common.enhancements.transparentMeshes) {
        return {};
    }
    // As cs_vdp2_render_sprite.hlsl MakeSpritePixel: which rows are a line's two fields, and which framebuffers they
    // read
    const bool interlaced =
        display.interlaceMode >= static_cast<uint32_t>(InterlaceMode::SingleDensity) && !display.exclusiveMonitor;
    const bool doubled = common.enhancements.deinterlace && interlaced;
    const bool alternate = doubled && display.interlaceMode == static_cast<uint32_t>(InterlaceMode::DoubleDensity);
    Vdp2MeshWords words{1, 0};
    for (uint32_t alt = 0; alt < (alternate ? 2u : 1u); ++alt) {
        const Vdp2MeshWords &field = frame.meshWords[alt * 2 + sprite.displayFB];
        if (!field.Empty()) {
            words = words.Empty() ? field
                                  : Vdp2MeshWords{std::min(words.first, field.first), std::max(words.last, field.last)};
        }
    }
    if (words.Empty()) {
        return {};
    }

    // As LocateSpriteDot: a line's dots read `reach` words from its framebuffer row's first (more than a row in some
    // modes). Offsets that wrap around the framebuffer, rotation and words read at twice the byte offset: all rows.
    const uint32_t byteShift = sprite.pixel8Bits ? 1 : 0;
    const uint32_t pitch = (512u << sprite.fbSizeH) >> byteShift;
    const uint32_t dots = sprite.inHalfResH ? batch.hres * 2 : sprite.outHalfResH ? batch.hres / 2 : batch.hres;
    const uint32_t reach = dots >> byteShift;
    const uint32_t lines = std::max(interlaced ? batch.vres / 2 : batch.vres, 1u);
    if (sprite.rotate || (sprite.mixedFormat && sprite.pixel8Bits) || (lines - 1) * pitch + reach >= kSliceWords) {
        return {0, kMaxResV};
    }
    const uint32_t first = words.first > reach ? (words.first - reach + pitch - 1) / pitch : 0;
    const uint32_t end = words.last / pitch + 1;
    return {std::min(first << (doubled ? 1 : 0), kMaxResV), std::min(end << (doubled ? 1 : 0), kMaxResV)};
}

/// @brief Splits the rows [start, start + lines) at the mesh rows: up to three calls of draw(start, lines, mesh).
template <typename Draw>
void ForMeshRows(const MeshRows &rows, uint32_t start, uint32_t lines, Draw &&draw) {
    const uint32_t end = start + lines;
    const uint32_t first = std::clamp(rows.first, start, end), last = std::clamp(rows.end, first, end);
    if (first > start) {
        draw(start, first - start, false);
    }
    if (last > first) {
        draw(first, last - first, true);
    }
    if (end > last) {
        draw(last, end - last, false);
    }
}

} // namespace brimir::gpu::vdp2
