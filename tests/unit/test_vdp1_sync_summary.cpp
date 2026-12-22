// The VDP1 statistics lines a GPU output logs when a renderer that had VDP1 on the GPU is detached
// (gpu/common/vdp1_sync_summary.hpp, brimir-gpu-common): byte for byte the lines the Vulkan output printed before they
// moved there, which brimir_vkhost's checks and tools/perf parse. No graphics API: these run in every build.
#include <gpu/common/vdp1_sync_summary.hpp>
#if defined(VK_VERSION_1_0) || defined(VOLK_H_)
#error "vdp1_sync_summary.hpp must not pull in Vulkan"
#endif

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <string>

using namespace brimir::gpu;

TEST_CASE("VDP1 sync summary: the lines are the Vulkan output's, byte for byte", "[gpu-common]") {
    // A distinct value in every field, so a swapped field fails; the unprinted ones too, so printing one fails
    Vdp1SyncStats s;
    s.syncSubmits = {11, 12, 13, 14};
    s.fenceWaits = {21, 22, 23, 24};
    s.reuseWaits = 31;
    s.reuseWaitSeconds = 0.032;
    s.refusedSyncs = 41;
    s.incompleteSyncs = 42;
    s.readbackSlices = 51;
    s.mergedSlices = 52;
    s.syncSeconds = 0.0005;
    s.maxSyncSeconds = 0.00125;
    s.waitSeconds = 0.00225;
    s.maxWaitSeconds = 0.00075;
    s.mergeSeconds = 1.2345678;
    s.stateLoads = 61;
    s.loadUploadedSlices = 62;
    s.loadKeptSlices = 63;

    // Written from VulkanOutput::Impl::DetachRendererIdle before the lines moved
    CHECK(FormatVdp1SyncSummary(1, 3, 2, s) ==
          "VDP1 on the GPU: 1 ops-only submits, 2 sync submits (reads 11, saves 12, detaches 13, dumps 14; 0.500 ms, "
          "max 1.250 ms), fence waits (reads 21, saves 22; 2.250 ms, max 0.750 ms), refused 41 (output 3), readback "
          "slices 51, merged 52 (1234.568 ms)");
    CHECK(FormatVdp1StateLoads(s) == "VDP1 state loads 61: main and mesh slices uploaded 62, kept 63");

    // A fresh renderer's
    CHECK(FormatVdp1SyncSummary(0, 0, 0, Vdp1SyncStats{}) ==
          "VDP1 on the GPU: 0 ops-only submits, 0 sync submits (reads 0, saves 0, detaches 0, dumps 0; 0.000 ms, "
          "max 0.000 ms), fence waits (reads 0, saves 0; 0.000 ms, max 0.000 ms), refused 0 (output 0), readback "
          "slices 0, merged 0 (0.000 ms)");
    CHECK(FormatVdp1StateLoads(Vdp1SyncStats{}) == "VDP1 state loads 0: main and mesh slices uploaded 0, kept 0");
}

// D13 of the stage 4 decisions: the N x line both outputs log at the detach, as VulkanOutput::Impl::DetachRendererIdle
// wrote it before it moved here (tests/vkhost_checks.cmake and tests/gl_checks.cmake parse it).
TEST_CASE("VDP1 statistics lines: the N x line is Vulkan's text", "[gpu-common]") {
    CHECK(FormatNxRecordCounts({3, 7}, {1, 2}) ==
          "VDP1 upscaling: N x sprite frames shown 3, hidden 1; N x VDP1 passes shown 7, hidden 2");
    CHECK(FormatNxRecordCounts({}, {}) ==
          "VDP1 upscaling: N x sprite frames shown 0, hidden 0; N x VDP1 passes shown 0, hidden 0");
}
