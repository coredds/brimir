// The GPU renderers' output policies (gpu/common/output_policy.hpp, brimir-gpu-common): the output size equals the
// software bridge's (CoreWrapper::OnFrameComplete through frame_path_cases.hpp's CpuFramePath), the crop guard and
// rotation rules, the output image retry backoff and the scale restore schedule. No Vulkan: these run in every build.
#include <gpu/common/output_policy.hpp>
#if defined(VK_VERSION_1_0) || defined(VOLK_H_)
#error "output_policy.hpp must not pull in Vulkan"
#endif

#include "frame_path_cases.hpp"

#include "catch_amalgamated.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

using namespace brimir::gpu;
using brimir::test::CpuFramePath;
using brimir::test::FramePathCase;

namespace {

OutputSettings SettingsOf(const FramePathCase &c) {
    return OutputSettings{.cropH = c.cropH, .cropV = c.cropV, .rotation = c.rotation};
}

std::vector<FramePathCase> AllCases() {
    std::vector<FramePathCase> cases = brimir::test::FramePathCases();
    const auto &extras = brimir::test::FramePathExtraCases();
    cases.insert(cases.end(), extras.begin(), extras.end());
    return cases;
}

std::string Describe(const FramePathCase &c) {
    return std::to_string(c.w) + "x" + std::to_string(c.h) + " crop " + std::to_string(c.cropH) + "/" +
           std::to_string(c.cropV) + " rot " + std::to_string(c.rotation) + (c.deinterlace ? " deint" : "");
}

} // namespace

TEST_CASE("ComputeOutputSize equals the bridge's output size for every frame path case", "[gpu-common][frame-output]") {
    for (const auto &c : AllCases()) {
        uint32_t w = 0;
        uint32_t h = 0;
        CpuFramePath(c, &w, &h);
        INFO(Describe(c));
        CHECK(ComputeOutputSize(c.w, c.h, SettingsOf(c)) == OutputSize{w, h});
    }
    // Rotations the bridge does not know are treated as 0.
    CHECK(ComputeOutputSize(320, 224, {.rotation = 45}) == OutputSize{320, 224});
    // Crops above INT_MAX (the bridge's crops are int) never apply, including values where crop + 32 would wrap
    // around in 32 bits.
    CHECK(ComputeOutputSize(320, 224, {.cropH = 0xFFFFFFF0u, .cropV = 0}) == OutputSize{320, 224});
    CHECK(ComputeOutputSize(320, 224, {.cropH = 0, .cropV = 0x80000000u}) == OutputSize{320, 224});
    // A crop at the guard's limit is rejected, one below it applies (and both agree with the bridge).
    CHECK(ComputeOutputSize(320, 224, {.cropH = 288, .cropV = 0}) == OutputSize{320, 224});
    CHECK(ComputeOutputSize(320, 224, {.cropH = 287, .cropV = 0}) == OutputSize{33, 224});
    for (const FramePathCase c : {FramePathCase{320, 224, 288, 0, 0, false}, FramePathCase{320, 224, 287, 0, 0, false},
                                  FramePathCase{320, 224, 0, 191, 90, false}, FramePathCase{320, 224, 0, 192, 90, false}}) {
        uint32_t w = 0;
        uint32_t h = 0;
        CpuFramePath(c, &w, &h);
        INFO(Describe(c));
        CHECK(ComputeOutputSize(c.w, c.h, SettingsOf(c)) == OutputSize{w, h});
    }
}

TEST_CASE("ComputeOutputSize at internal resolution N is N x the native output size", "[gpu-common][frame-output]") {
    for (uint32_t n = 1; n <= 4u; ++n) {
        for (const auto &c : AllCases()) {
            INFO(Describe(c) << " at " << n << "x");
            OutputSettings settings = SettingsOf(c);
            const OutputSize native = ComputeOutputSize(c.w, c.h, settings);
            settings.scale = n;
            CHECK(ComputeOutputSize(c.w, c.h, settings) == OutputSize{n * native.width, n * native.height});
        }
    }
    // The guard is native: 640 > 576 + 32 at 2x, but the native 320 is not > 288 + 32.
    CHECK(ComputeOutputSize(320, 224, {.cropH = 288, .cropV = 0, .scale = 2}) == OutputSize{640, 448});
    CHECK(ComputeOutputSize(320, 224, {.cropH = 287, .cropV = 0, .scale = 2}) == OutputSize{66, 448});
    // Scale 0 is treated as 1.
    CHECK(ComputeOutputSize(320, 224, {.scale = 0}) == OutputSize{320, 224});
}

TEST_CASE("Effective rotation and the crop guard", "[gpu-common][frame-output]") {
    CHECK(EffectiveRotation(90) == 90); CHECK(EffectiveRotation(270) == 270); CHECK(EffectiveRotation(45) == 0);
    CHECK_FALSE(CropApplies(320, 224, {.cropH = 288}));  // guard: needs > crop + 32 on both axes
    CHECK(CropApplies(320, 224, {.cropH = 287}));
    CHECK_FALSE(CropApplies(320, 224, {.cropH = 0x80000000u}));
}

TEST_CASE("Output image retry backoff: 1, 2, 4 ... 120 frames between tries of the same failed request",
          "[gpu-common][frame-output]") {
    OutputRetryBackoff backoff;
    const OutputSize big{1280, 896};
    // Failing on every allowed try from frame 100: tries at 100, 101, 103, 107, 115, 131, 163, 227, then every 120.
    std::vector<uint64_t> tries;
    for (uint64_t frame = 100; frame < 600; ++frame) {
        if (backoff.MayTry(big, 4, frame)) {
            tries.push_back(frame);
            const bool fresh = backoff.Failed(big, 4, frame);
            CHECK(fresh == (tries.size() == 1)); // logged once
        }
    }
    CHECK(tries == std::vector<uint64_t>{100, 101, 103, 107, 115, 131, 163, 227, 347, 467, 587});
    CHECK(backoff.Failures() == tries.size());
    CHECK(backoff.BackedOff() == 500 - tries.size());
    // Another scale is tried at once (and is a new failure); the first scale stays backed off (its own entry: a failed
    // 4x and the fallback's failed 3x cannot make each other fresh every frame).
    CHECK(backoff.MayTry({960, 672}, 3, 600));
    CHECK(backoff.Failed({960, 672}, 3, 600));
    CHECK_FALSE(backoff.MayTry(big, 4, 600));
    CHECK_FALSE(backoff.MayTry({960, 672}, 3, 600));
    CHECK(backoff.MayTry({960, 672}, 3, 601));
    CHECK(backoff.MayTry(big, 4, 707)); // 587 + 120
    // Another extent at a scale is a new request there (tried at once, a new failure).
    CHECK(backoff.MayTry({1408, 960}, 4, 650));
    CHECK(backoff.Failed({1408, 960}, 4, 650));
    CHECK(backoff.MayTry(big, 4, 650));
    // A success forgets the backoff, at every scale.
    CHECK(backoff.Failed({960, 672}, 3, 601) == false);
    backoff.Succeeded();
    CHECK(backoff.MayTry({960, 672}, 3, 602));
    CHECK(backoff.MayTry({1408, 960}, 4, 651));
    CHECK(backoff.Failed({960, 672}, 3, 602));
}

TEST_CASE("Output image retry backoff: alternating failures of a size change and its fallback are both backed off",
          "[gpu-common][frame-output]") {
    // Every frame the output tries the new size at 4x, then (FallBackOutput) 3x, 2x and 1x, and every one fails: each
    // scale is tried at its own 1, 2, 4 ... frames, never every frame.
    OutputRetryBackoff backoff;
    std::array<std::vector<uint64_t>, 5> tries;
    for (uint64_t frame = 0; frame < 40; ++frame) {
        for (uint32_t scale = 4; scale >= 1; --scale) {
            const OutputSize extent{352 * scale, 240 * scale};
            if (backoff.MayTry(extent, scale, frame)) {
                tries[scale].push_back(frame);
                (void)backoff.Failed(extent, scale, frame);
            }
        }
    }
    for (uint32_t scale = 1; scale <= 4; ++scale) {
        CHECK(tries[scale] == std::vector<uint64_t>{0, 1, 3, 7, 15, 31});
    }
}

TEST_CASE("Scale restore after a downgrade: after 600, 1200, 2400 frames or at a size change, at most 3 attempts",
          "[gpu-common][frame-output]") {
    ScaleRestoreSchedule restore;
    // Not degraded: nothing.
    CHECK_FALSE(restore.Update(false, true, 5));
    // The downgrade at frame 10 (a size change there is the downgrade's own): the first attempt at 610.
    CHECK_FALSE(restore.Update(true, true, 10));
    CHECK(restore.Degraded());
    std::vector<uint64_t> attempts;
    for (uint64_t frame = 11; frame < 10000; ++frame) {
        // A native size change at 700 is an attempt too.
        if (restore.Update(true, frame == 700, frame)) {
            attempts.push_back(frame);
        }
    }
    // 610 (+1200 -> 1810), 700 at the size change (+2400 -> 3100), 3100; no more for this request.
    CHECK(attempts == std::vector<uint64_t>{610, 700, 3100});
    CHECK(restore.Attempts() == 3);
    CHECK_FALSE(restore.Update(true, true, 20000));
    // The request changes (an option change): attempts start over, from a new downgrade.
    restore.Reset();
    CHECK_FALSE(restore.Degraded());
    CHECK_FALSE(restore.Update(true, false, 20000));
    CHECK(restore.Update(true, false, 20600));
    CHECK(restore.AttemptsThisRequest() == 1);
    // Restored: the schedule ends; a later downgrade starts it again with the next delay (1200 after attempt 1).
    CHECK_FALSE(restore.Update(false, false, 20601));
    CHECK_FALSE(restore.Degraded());
    CHECK_FALSE(restore.Update(true, false, 21000));
    CHECK_FALSE(restore.Update(true, false, 22199));
    CHECK(restore.Update(true, false, 22200));
    CHECK(restore.Attempts() == 5);
}
