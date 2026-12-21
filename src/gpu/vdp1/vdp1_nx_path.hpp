#pragma once

// The path of a VDP1 draw batch's N x sub-batches (GPU stage 3's overwrite-class and hybrid fast paths), shared by the
// Vulkan and OpenGL back halves. Header-only: the functions are inline, so each back half's code is compiled into its
// own units and code section (src/core/CMakeLists.txt, BRIMIR_CORE_CODE_SECTION). No graphics API header may be
// included here.

#include "gpu/vdp1/vdp1_hw_params.hpp"

#include <cstdint>
#include <span>

namespace brimir::gpu::vdp1 {

// A command's fast-path key: 0 when its fragments may read what they write (MSB-on, shadow, half-transparency, mesh
// framebuffer writes), else kNxKeyOverwrite with kNxKeyPixel8 (8 bpp) and kNxKeyMeshes (transparent meshes). A draw
// batch whose commands all have one non-zero key is overwrite-class (kBatchOverwrite).
inline constexpr uint8_t kNxKeyOverwrite = 1, kNxKeyPixel8 = 2, kNxKeyMeshes = 4;

inline uint8_t Vdp1NxOverwriteKey(const Vdp1CommandParams &c) {
    // Every fragment of the command replaces the bits it writes whatever they held (ApplyFragment without a read of the
    // destination): no MSB-on, 16 bpp replace or half-luminance (8 bpp ignores the colour calculation), no write to
    // the mesh framebuffer (transparent meshes with a mesh command). Commands with one key write (and clear) the same
    // bits of a unit, so its last fragment decides it.
    const uint32_t calc = Vdp1CmdColorCalc(c.drawFlags);
    const bool pixel8 = Vdp1RasPixel8(c.rasterFlags);
    const bool transparentMeshes = Vdp1RasTransparentMeshes(c.rasterFlags);
    if (Vdp1CmdMsbOn(c.drawFlags) || (transparentMeshes && Vdp1CmdMesh(c.drawFlags)) ||
        (!pixel8 && calc != 0 && calc != 2)) {
        return 0;
    }
    return static_cast<uint8_t>(kNxKeyOverwrite | (pixel8 ? kNxKeyPixel8 : 0u) |
                                (transparentMeshes ? kNxKeyMeshes : 0u));
}

// The path of a draw batch's N x sub-batches: ordered, overwrite-class (the common key), or hybrid (kBatchHybrid:
// one pixel depth and transparent-meshes setting, some overwrite-class command)
enum class Vdp1NxPath : uint8_t { Ordered, Overwrite, OverwriteOddBytes, Hybrid, HybridPixel8 };

inline Vdp1NxPath ClassifyNx(std::span<const Vdp1CommandParams> commands) {
    // One path for all of a draw's sub-batches. (Cutting sub-batches where the commands' key changes was measured
    // slower: smaller raster dispatches and more resolves.)
    if (commands.empty()) {
        return Vdp1NxPath::Ordered;
    }
    const uint8_t first = Vdp1NxOverwriteKey(commands.front());
    bool same = first != 0;
    bool anyOverwrite = false;
    // Hybrid: one pixel depth and transparent-meshes setting, so an overwrite-class fragment replaces every bit any
    // fragment of the batch writes at its word (8 bpp: its byte): the main word's, and with transparent meshes on also
    // the mesh word's (it clears them; mesh framebuffer writes, possible only then, count as fragments that read)
    bool hybrid = true;
    const bool pixel8 = Vdp1RasPixel8(commands.front().rasterFlags);
    const bool transparentMeshes = Vdp1RasTransparentMeshes(commands.front().rasterFlags);
    for (const Vdp1CommandParams &c : commands) {
        const uint8_t key = Vdp1NxOverwriteKey(c);
        same = same && key == first;
        anyOverwrite = anyOverwrite || key != 0;
        hybrid = hybrid && Vdp1RasPixel8(c.rasterFlags) == pixel8 &&
                 Vdp1RasTransparentMeshes(c.rasterFlags) == transparentMeshes;
    }
    if (same) {
        return (first & kNxKeyPixel8) != 0 ? Vdp1NxPath::OverwriteOddBytes : Vdp1NxPath::Overwrite;
    }
    if (hybrid && anyOverwrite) {
        return pixel8 ? Vdp1NxPath::HybridPixel8 : Vdp1NxPath::Hybrid;
    }
    return Vdp1NxPath::Ordered;
}

// N x sub-batches recorded since creation: on the fast path (of them 8 bpp) and ordered (tests).
struct Vdp1NxPathTotals {
    uint64_t overwrite = 0, overwriteOddBytes = 0, hybrid = 0, hybridPixel8 = 0, ordered = 0;
};

} // namespace brimir::gpu::vdp1
