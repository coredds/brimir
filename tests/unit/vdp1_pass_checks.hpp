#pragma once

// The VDP1 pass suites' API-neutral part (test_gpu_vdp1_passes.cpp on Vulkan, test_gl_vdp1_passes.cpp on OpenGL): the
// reference's expectations for a batch's raster pass, the comparisons of the passes' buffers (taken as spans of their
// words, however the API reads them back) with those expectations, FBRAM as the eight slices of the buffer, and the
// inputs: hand-made span lists, synthetic fragment sets on few words, and the hand-made scenes through the front half
// with their op lists.

#include "vdp1_raster_reference.hpp"
#include "vdp1_scenario.hpp"

#include <gpu/vdp1/vdp1_bindings.hpp>
#include <gpu/vdp1/vdp1_front.hpp>

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace brimir::test::vdp1scene {

// -----------------------------------------------------------------------------
// Reference expectations

// Op i of `ops` as an op list of its own (offsets rebased), for the reference to replay op by op
gpu::Vdp1OpList SingleOp(const gpu::Vdp1OpList &ops, size_t i);

// The raster pass's expected output for a batch: every slot (the fragment, live, at its key; 0 elsewhere) and the
// per-unit counts
struct RasterExpectation {
    std::vector<gpu::Vdp1Fragment> slots;
    std::vector<uint32> counts;
    uint32 maxPerUnit = 0;
    uint32 unitLo = 0, unitHi = 0; // the hull of the fragments' units (0, 0 without fragments)
};

// `vram`: the VDP1 VRAM the batch draws from (its copies applied)
RasterExpectation ExpectedRaster(const gpu::Vdp1OpList &ops, const gpu::Vdp1DrawBatch &b, const uint8 *vram);

// After the raster pass: `slots` the fragment buffer (at least the batch's slots), `counts` the per-unit counts
// (kUnitCount words), `batchState` the batch state (kBatchStateWords). The first difference; empty when equal.
std::string CompareRaster(const RasterExpectation &e, std::span<const gpu::Vdp1Fragment> slots,
                          std::span<const uint32> counts, std::span<const uint32> batchState);

// After the scatter pass: the scan sums, unit offsets, bucket (at least the batch's live slots) and batch state
// buffers' words. The first difference; empty when equal.
std::string CompareBuckets(const RasterExpectation &e, std::span<const uint32> scanSums,
                           std::span<const uint32> unitOffsets, std::span<const uint32> bucket,
                           std::span<const uint32> batchState);

// Every per-unit count is zero (as the resolve pass leaves them)
bool CountsZero(std::span<const uint32> counts);

// -----------------------------------------------------------------------------
// FBRAM as the FBRAM buffer's eight slices (main 0, 1; alternate fields 0, 1; meshes [field][framebuffer])

vdp::SpriteFB &FbramSlice(ref::Fbram &fb, uint32 slice);
const vdp::SpriteFB &FbramSlice(const ref::Fbram &fb, uint32 slice);
// `bytes`: kFbramBufferSize bytes in slice order
void FbramToBytes(const ref::Fbram &fb, std::span<uint8> bytes);
void FbramFromBytes(std::span<const uint8> bytes, ref::Fbram &fb);

// -----------------------------------------------------------------------------
// Hand-made op lists

// Appends span (a, b) of command cmdIndex (relative to the batch's first command) with its slots
void AddSpan(gpu::Vdp1OpList &ops, gpu::Vdp1DrawBatch &batch, CoordS32 a, CoordS32 b, uint32 quadStep, sint32 texV,
             uint16 gL, uint16 gR, uint32 cmdIndex = 0);
gpu::Vdp1CommandParams HandCommand(uint16 pmod, uint16 ctrl, bool textured, bool aa, uint16 color, uint32 rasterFlags);
void CloseList(gpu::Vdp1OpList &ops);

// The raster case's list: two batches (the second's commands and spans at non-zero offsets), untextured polygon lines
// (Gouraud, antialiased, user clip, mesh, 8 bpp), then textured lines (colour modes 5 and 1, end codes, transparent
// texels, high-speed shrink, flips, the texel row -1); and the FBRAM it starts from
gpu::Vdp1OpList HandSpanLists();
std::unique_ptr<ref::Fbram> HandSpanListsInitialFbram();

// One batch of `spans` lines from random points to one apex (two half-transparent Gouraud polygon commands, one with
// mesh): one fragment per line on the apex word
gpu::Vdp1OpList ApexList(uint32 rasterFlags, uint32 spans);
std::unique_ptr<ref::Fbram> ApexInitialFbram();

// The CPU write case's lists: `count` records on few words (colliding inside and across 64-record chunks; both
// framebuffers, mirrored to the alternate field or not, byte and word masks) in two runs (a prefix of count / 3, then
// the rest at a non-zero offset), and an FBRAM with random main and alternate framebuffers. Drawn from `rng` in this
// order: the records, then the FBRAM.
struct FbWriteRunCase {
    gpu::Vdp1OpList ops;
    std::unique_ptr<ref::Fbram> initial;
};
inline constexpr uint32 kOverlappingFbWriteCounts[] = {1u, 63u, 64u, 65u, 1000u, 20000u, 131072u};
inline constexpr uint64 kOverlappingFbWriteSeed = 31337;
FbWriteRunCase OverlappingFbWriteRuns(TestRng &rng, uint32 count);

// -----------------------------------------------------------------------------
// Synthetic fragment sets (the bucket, scatter and resolve passes without the raster pass)

// A fragment buffer's slots (live and dead) for one batch drawing into `drawFB`, and the FBRAM it resolves onto
struct FragmentSet {
    uint32 drawFB = 0;
    std::vector<gpu::Vdp1Fragment> slots;
    std::unique_ptr<ref::Fbram> initial;
};

// The resolve case's sets, for draw framebuffers 0 and 1: per-word counts on both sides of each path boundary (32 / 33,
// 2048 / 2049) and well beyond (one window and many, up to 50,000 on one word; keys spread out or packed in runs that
// make the histogram narrow), every target kind, dead slots between; FBRAM random on every slice
std::vector<FragmentSet> SyntheticFragmentSets();

// The live slots as the reference's fragments (key = slot)
std::vector<ref::Fragment> LiveFragments(std::span<const gpu::Vdp1Fragment> slots);

// -----------------------------------------------------------------------------
// Hand-made scenes through the front half

struct HandScene {
    std::string name;
    Scenario scenario;
    bool inspect = false; // the pass suites check each batch's raster and scatter output and FBRAM after every op
};

enum class HandSceneGroup {
    // The reference test's apex variants: every colour calculation with Gouraud, mesh and MSB-on, transparent meshes
    // on and off, 8 bpp, deinterlaced double density (alt field), double interlace; untextured and textured
    ApexStacks,
    // Erases: one row, nothing, y1 > y3, the clamps, partial erases mid-row, 8 bpp and every offset shift, the alt
    // mirror and the mesh clear; the display framebuffer first gets main, alt and mesh content
    Erases,
    // Swaps, CPU writes (mirrored to the alternate field) and erases between draws, a frame boundary in the middle
    CpuWrites,
};

std::vector<HandScene> HandScenes(HandSceneGroup group);

// The op lists the front half returns for `s`, in order (what the reference replays), and the FBRAM they start from
std::vector<gpu::Vdp1OpList> CaptureOpLists(const Scenario &s);
std::unique_ptr<ref::Fbram> InitialFbram(const Scenario &s);

} // namespace brimir::test::vdp1scene
