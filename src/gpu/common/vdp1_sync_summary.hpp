#pragma once

// The VDP1 statistics lines a GPU output logs when it detaches a renderer that had VDP1 on the GPU, shared by every
// graphics API. The lines are parsed, so their text stays byte for byte what the Vulkan output printed:
// brimir_vkhost's checks (tests/vkhost_checks.cmake, tests/gl_checks.cmake) match all three (the state loads line in
// the N x round trip checks, the N x line in the VDP1 upscaling checks), and tools/perf the first. Nothing here
// includes a graphics API header.

#include "vdp1_shadow.hpp"

#include <cstdint>
#include <string>

namespace brimir::gpu {

// "VDP1 on the GPU: ...": the output's ops-only submits and refused sync submits, the renderer's sync submits
// (GpuVdpRendererCore::Vdp1SyncSubmits) and its sync counts and times (ms with three decimals).
std::string FormatVdp1SyncSummary(uint64_t opsOnlySubmits, uint64_t outputRefused, uint64_t syncSubmits,
                                  const Vdp1SyncStats &stats);
// "VDP1 state loads ...": the state loads in Gpu VDP1 mode and the slices they uploaded and kept.
std::string FormatVdp1StateLoads(const Vdp1SyncStats &stats);

// The N x work of an output's submits (OpenGL: record calls) since the attach, in shown or hidden frames: the submits
// whose VDP2 work decoded the N x sprite surface, and the VDP1 N x passes they carried
// (GpuVdpRendererCore::LastNxRecordStats after each).
struct NxFrameCounts {
    uint64_t frames = 0;
    uint64_t vdp1Passes = 0;
};
// "VDP1 upscaling: N x sprite frames shown S, hidden H; N x VDP1 passes shown s, hidden h".
std::string FormatNxRecordCounts(const NxFrameCounts &shown, const NxFrameCounts &hidden);

} // namespace brimir::gpu
