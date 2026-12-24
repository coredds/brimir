#include "vdp1_sync_summary.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

namespace brimir::gpu {

namespace {

std::string Count(uint64_t n) {
    return std::to_string(n);
}

uint64_t At(const std::array<uint64_t, kVdp1SyncKinds> &counts, Vdp1SyncKind kind) {
    return counts[static_cast<uint32_t>(kind)];
}

std::string Ms(double seconds) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.3f", seconds * 1e3);
    return std::string(text);
}

} // namespace

std::string FormatVdp1SyncSummary(uint64_t opsOnlySubmits, uint64_t outputRefused, uint64_t syncSubmits,
                                  const Vdp1SyncStats &s) {
    using Kind = Vdp1SyncKind;
    return "VDP1 on the GPU: " + Count(opsOnlySubmits) + " ops-only submits, " + Count(syncSubmits) +
           " sync submits (reads " + Count(At(s.syncSubmits, Kind::Read)) + ", saves " +
           Count(At(s.syncSubmits, Kind::Save)) + ", detaches " + Count(At(s.syncSubmits, Kind::Detach)) +
           ", dumps " + Count(At(s.syncSubmits, Kind::Dump)) + "; " + Ms(s.syncSeconds) + " ms, max " +
           Ms(s.maxSyncSeconds) + " ms), fence waits (reads " + Count(At(s.fenceWaits, Kind::Read)) + ", saves " +
           Count(At(s.fenceWaits, Kind::Save)) + "; " + Ms(s.waitSeconds) + " ms, max " + Ms(s.maxWaitSeconds) +
           " ms), refused " + Count(s.refusedSyncs) + " (output " + Count(outputRefused) + "), readback slices " +
           Count(s.readbackSlices) + ", merged " + Count(s.mergedSlices) + " (" + Ms(s.mergeSeconds) + " ms)";
}

std::string FormatVdp1StateLoads(const Vdp1SyncStats &s) {
    return "VDP1 state loads " + Count(s.stateLoads) + ": main and mesh slices uploaded " +
           Count(s.loadUploadedSlices) + ", kept " + Count(s.loadKeptSlices);
}

std::string FormatNxRecordCounts(const NxFrameCounts &shown, const NxFrameCounts &hidden) {
    return "VDP1 upscaling: N x sprite frames shown " + Count(shown.frames) + ", hidden " + Count(hidden.frames) +
           "; N x VDP1 passes shown " + Count(shown.vdp1Passes) + ", hidden " + Count(hidden.vdp1Passes);
}

} // namespace brimir::gpu
