#pragma once

// The VDP1 statistics lines a GPU output logs when it detaches a renderer that had VDP1 on the GPU, shared by every
// graphics API. Both lines are parsed, so their text stays byte for byte what the Vulkan output printed:
// brimir_vkhost's checks (tests/vkhost_checks.cmake) match both (the state loads line in the N x round trip check),
// and tools/perf the first. Nothing here includes a graphics API header.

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

} // namespace brimir::gpu
