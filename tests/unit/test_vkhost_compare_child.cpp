// brimir_vkhost --compare's children (tools/vkhost/compare_child.hpp): the value of --compare, the command lines the
// software and the GPU child get (the Vulkan ones unchanged, the OpenGL child with --opengl and the GPU-only flags;
// with --compare opengl-vulkan the Vulkan child in the software child's place), and what the GPU child's log says about
// how it ran, and what fails the comparison.
#include "catch_amalgamated.hpp"

#include "../../tools/vkhost/compare_child.hpp"

#include <string>
#include <vector>

using vkhost::BuildChildArgs;
using vkhost::CompareApi;
using vkhost::CompareLeavesComputeMessage;
using vkhost::CompareReference;
using vkhost::CompareReferenceName;
using vkhost::ExpectedCompareScale;
using vkhost::GpuFacts;
using vkhost::GpuFactsFailures;
using vkhost::ParseCompareApi;
using vkhost::ParseGpuFacts;

namespace {

using Args = std::vector<std::string>;

} // namespace

TEST_CASE("--compare takes vulkan, opengl or opengl-vulkan as its optional value", "[vkhost]") {
    CompareApi api = CompareApi::OpenGl;
    CompareReference reference = CompareReference::Vulkan;
    CHECK(ParseCompareApi("vulkan", api, reference));
    CHECK(api == CompareApi::Vulkan);
    CHECK(reference == CompareReference::Software);
    reference = CompareReference::Vulkan;
    CHECK(ParseCompareApi("opengl", api, reference));
    CHECK(api == CompareApi::OpenGl);
    CHECK(reference == CompareReference::Software);
    // OpenGL against Vulkan: the Vulkan run is the reference
    api = CompareApi::Vulkan;
    CHECK(ParseCompareApi("opengl-vulkan", api, reference));
    CHECK(api == CompareApi::OpenGl);
    CHECK(reference == CompareReference::Vulkan);
    api = CompareApi::Vulkan;
    reference = CompareReference::Software;
    CHECK_FALSE(ParseCompareApi("gl", api, reference));
    CHECK_FALSE(ParseCompareApi("vulkan-opengl", api, reference));
    CHECK_FALSE(ParseCompareApi("--bios", api, reference));
    CHECK_FALSE(ParseCompareApi("", api, reference));
    CHECK(api == CompareApi::Vulkan);
    CHECK(reference == CompareReference::Software);
    CHECK(std::string(CompareReferenceName(CompareReference::Software)) == "software");
    CHECK(std::string(CompareReferenceName(CompareReference::Vulkan)) == "vulkan");
}

TEST_CASE("Vulkan compare children get the command lines they always got", "[vkhost]") {
    const Args in = {"--compare",  "--bios",      "b.bin",           "--frames", "60",     "--hash",
                     "--reset-at", "10",          "--save-state-at", "5",        "s.bin",  "--fixed-date",
                     "--warmup",   "30",          "--hash-sample",   "2",        "--vulkan"};
    CHECK(BuildChildArgs(in, false, CompareApi::Vulkan) ==
          Args{"--bios", "b.bin", "--save-state-at", "5", "s.bin.software", "--fixed-date", "--warmup", "30",
               "--hash-sample", "1"});
    CHECK(BuildChildArgs(in, true, CompareApi::Vulkan) ==
          Args{"--bios", "b.bin", "--reset-at", "10", "--save-state-at", "5", "s.bin.vulkan", "--fixed-date",
               "--warmup", "30", "--hash-sample", "2", "--vulkan"});
    // "--compare vulkan" is the same as "--compare"
    const Args named = {"--compare", "vulkan", "--bios", "b.bin"};
    CHECK(BuildChildArgs(named, true, CompareApi::Vulkan) == Args{"--bios", "b.bin", "--vulkan"});
    CHECK(BuildChildArgs(named, false, CompareApi::Vulkan) == Args{"--bios", "b.bin"});
}

TEST_CASE("OpenGL compare children: --opengl and the GPU-only flags for the GPU child only", "[vkhost]") {
    const Args in = {"--bios",          "b.bin", "--compare", "opengl",          "--reset-context-at", "20",
                     "--reset-at",      "10",    "--opengl",  "--fake-gl-version", "3.3",              "--save-state-at",
                     "5",               "s.bin", "--option",  "brimir_overscan=1"};
    CHECK(BuildChildArgs(in, false, CompareApi::OpenGl) ==
          Args{"--bios", "b.bin", "--save-state-at", "5", "s.bin.software", "--option", "brimir_overscan=1"});
    CHECK(BuildChildArgs(in, true, CompareApi::OpenGl) ==
          Args{"--bios", "b.bin", "--reset-context-at", "20", "--reset-at", "10", "--fake-gl-version", "3.3",
               "--save-state-at", "5", "s.bin.opengl", "--option", "brimir_overscan=1", "--opengl"});
}

TEST_CASE("Compare children: the VDP1 mode and --serialize-context for the GPU child only", "[vkhost]") {
    const Args in = {"--bios", "b.bin", "--compare", "opengl", "--software-vdp1", "--serialize-context", "other",
                     "--fail-serialize-waits", "--warmup", "30"};
    CHECK(BuildChildArgs(in, false, CompareApi::OpenGl) == Args{"--bios", "b.bin", "--warmup", "30"});
    CHECK(BuildChildArgs(in, true, CompareApi::OpenGl) ==
          Args{"--bios", "b.bin", "--software-vdp1", "--serialize-context", "other", "--fail-serialize-waits",
               "--warmup", "30", "--opengl"});
    const Args vulkan = {"--compare", "--gpu-vdp1", "--bios", "b.bin"};
    CHECK(BuildChildArgs(vulkan, false, CompareApi::Vulkan) == Args{"--bios", "b.bin"});
    CHECK(BuildChildArgs(vulkan, true, CompareApi::Vulkan) == Args{"--gpu-vdp1", "--bios", "b.bin", "--vulkan"});
}

TEST_CASE("OpenGL against Vulkan: the Vulkan reference gets --vulkan in the software child's place", "[vkhost]") {
    const Args in = {"--bios",          "b.bin", "--compare",     "opengl-vulkan", "--reset-context-at", "20",
                     "--software-vdp1", "--save-state-at", "5",   "s.bin",         "--hash-sample",      "1",
                     "--fixed-date",    "--opengl"};
    CHECK(BuildChildArgs(in, false, CompareApi::OpenGl, CompareReference::Vulkan) ==
          Args{"--bios", "b.bin", "--save-state-at", "5", "s.bin.vulkan", "--hash-sample", "1", "--fixed-date",
               "--vulkan"});
    CHECK(BuildChildArgs(in, true, CompareApi::OpenGl, CompareReference::Vulkan) ==
          Args{"--bios", "b.bin", "--reset-context-at", "20", "--software-vdp1", "--save-state-at", "5", "s.bin.opengl",
               "--hash-sample", "1", "--fixed-date", "--opengl"});
    // The software reference is the default, unchanged
    CHECK(BuildChildArgs(in, false, CompareApi::OpenGl) ==
          Args{"--bios", "b.bin", "--save-state-at", "5", "s.bin.software", "--hash-sample", "1", "--fixed-date"});
}

TEST_CASE("The OpenGL child's log: frame output, renderer, fallbacks, hardware frames and the counters", "[vkhost]") {
    const std::string good = "[core info] [Brimir] OpenGL frame output ready\n"
                             "[core info] [Brimir] OpenGL VDP2 renderer active\r\n"
                             "vkhost: recorded 60 frames (60 hardware), warmup 120\n"
                             "vkhost: opengl: context resets 1 (0 without context_destroy), core GL calls 4321 (retro_run "
                             "4000, context callbacks 321), debug output on, hidden frames without GL work 0\n"
                             "vkhost: opengl: debug-output errors 0, hidden-frame draws 0, hidden-frame frontend "
                             "framebuffer binds 0, hidden-frame presents 0, GL calls outside retro_run and the context "
                             "callbacks 0, unwrapped functions 0, GL 4.x calls under an older fake version 0\n";
    const GpuFacts facts = ParseGpuFacts(good, CompareApi::OpenGl);
    CHECK(facts.outputReady);
    CHECK(facts.rendererActive);
    CHECK(facts.degraded.empty());
    CHECK(facts.hardwareFrames == 60);
    CHECK(facts.work == 4321);
    CHECK(facts.checksOn);
    CHECK(facts.checkErrors == 0);

    const std::string degraded =
        "[core warn] [Brimir] OpenGL compute frame output unavailable (x); using draw-only frame output\n"
        "[core error] [Brimir] OpenGL frame output failed: y\n"
        "vkhost: opengl: context resets 1 (0 without context_destroy), core GL calls 10 (retro_run 5, context "
        "callbacks 5), debug output off, hidden frames without GL work 7\n"
        "vkhost: opengl: debug-output errors 3, hidden-frame draws 0, hidden-frame frontend framebuffer binds 0, "
        "hidden-frame presents 0, GL calls outside retro_run and the context callbacks 0, unwrapped functions 0, GL 4.x "
        "calls under an older fake version 0\n";
    const GpuFacts bad = ParseGpuFacts(degraded, CompareApi::OpenGl);
    CHECK_FALSE(bad.outputReady);
    CHECK_FALSE(bad.rendererActive);
    CHECK(bad.degraded.size() == 2);
    CHECK(bad.hardwareFrames == -1);
    CHECK(bad.work == 10);
    CHECK_FALSE(bad.checksOn);
    CHECK(bad.checkErrors == 3);

    // A Vulkan log says nothing about the OpenGL path, and the reverse
    const GpuFacts vulkanLog = ParseGpuFacts("[core info] [Brimir] Vulkan frame output ready\n", CompareApi::OpenGl);
    CHECK_FALSE(vulkanLog.outputReady);
    CHECK_FALSE(ParseGpuFacts(good, CompareApi::Vulkan).outputReady);
}

TEST_CASE("The Vulkan child's log is read as before", "[vkhost]") {
    const std::string log = "[core info] [Brimir] Vulkan frame output ready\n"
                            "[core info] [Brimir] Vulkan VDP2 renderer active\n"
                            "[core warn] [Brimir] Vulkan renderer unavailable, falling back to software: z\n"
                            "vkhost: recorded 300 frames (300 hardware), warmup 60\n"
                            "vkhost: vulkan: context resets 1, core submits 360, queue-lock violations 0, hidden-frame "
                            "GPU calls 0, validation on, validation errors 2, hidden-frame submits 0, max submits per "
                            "retro_run 1\n";
    const GpuFacts facts = ParseGpuFacts(log, CompareApi::Vulkan);
    CHECK(facts.outputReady);
    CHECK(facts.rendererActive);
    REQUIRE(facts.degraded.size() == 1);
    CHECK(facts.degraded[0] == "[core warn] [Brimir] Vulkan renderer unavailable, falling back to software: z");
    CHECK(facts.hardwareFrames == 300);
    CHECK(facts.work == 360);
    CHECK(facts.checksOn);
    CHECK(facts.checkErrors == 2);
}

TEST_CASE("A GPU run on the compute output passes the fact checks", "[vkhost]") {
    GpuFacts facts;
    facts.outputReady = true;
    facts.rendererActive = true;
    facts.hardwareFrames = 300;
    facts.work = 4321;
    facts.checksOn = true;
    facts.checkErrors = 0;
    CHECK(GpuFactsFailures(facts, CompareApi::OpenGl, 300).empty());
    CHECK(GpuFactsFailures(facts, CompareApi::Vulkan, 300).empty());
    // Validation off does not fail a Vulkan compare (as before)
    facts.checksOn = false;
    CHECK(GpuFactsFailures(facts, CompareApi::Vulkan, 300).empty());
}

TEST_CASE("The Vulkan fact checks fail with the messages they always had", "[vkhost]") {
    GpuFacts facts; // nothing seen
    facts.degraded = {"[core warn] x falling back to software"};
    CHECK(GpuFactsFailures(facts, CompareApi::Vulkan, 300) ==
          Args{"no \"Vulkan frame output ready\" in the vulkan run's log: the core did not take the Vulkan path",
               "no \"Vulkan VDP2 renderer active\" in the vulkan run's log: VDP2 did not run on the GPU",
               "the vulkan run was not on the compute output: [core warn] x falling back to software",
               "the vulkan run read back -1 hardware frames, expected 300",
               "the vulkan run made -1 core submits"});
}

TEST_CASE("An OpenGL compare needs the debug output on, or its error count proves nothing", "[vkhost]") {
    GpuFacts facts;
    facts.outputReady = true;
    facts.rendererActive = true;
    facts.hardwareFrames = 60;
    facts.work = 10;
    facts.checksOn = false;
    facts.checkErrors = 0;
    CHECK(GpuFactsFailures(facts, CompareApi::OpenGl, 60) ==
          Args{"the opengl run's debug output was off (no debug context or no glDebugMessageCallback): its "
               "debug-output errors were not counted"});
    facts.checksOn = true;
    facts.work = 0;
    facts.hardwareFrames = 59;
    CHECK(GpuFactsFailures(facts, CompareApi::OpenGl, 60) ==
          Args{"the opengl run read back 59 hardware frames, expected 60", "the opengl run made 0 core GL calls"});
}

TEST_CASE("compare child: the presented scales are read from the log", "[vkhost]") {
    const std::string log = "[core info] [Brimir] Internal resolution: frames at 2x (requested 2x)\n"
                            "vkhost: recorded 60 frames (60 hardware), warmup 120\n"
                            "[core info] [Brimir] Internal resolution: frames at 2x (requested 2x)\r\n"
                            "[core info] [Brimir] Internal resolution: frames at 4x (requested 4x)\n";
    CHECK(ParseGpuFacts(log, CompareApi::OpenGl).presentedScales == std::vector<uint32_t>{2, 2, 4});
    CHECK(ParseGpuFacts(log, CompareApi::Vulkan).presentedScales == std::vector<uint32_t>{2, 2, 4});
    CHECK(ParseGpuFacts("vkhost: recorded 60 frames (60 hardware), warmup 120\n", CompareApi::OpenGl)
              .presentedScales.empty());
}

TEST_CASE("compare child: a GPU run not at the expected scale fails the comparison", "[vkhost]") {
    GpuFacts facts;
    facts.outputReady = true;
    facts.rendererActive = true;
    facts.hardwareFrames = 60;
    facts.work = 10;
    facts.checksOn = true;
    facts.checkErrors = 0;
    CHECK(GpuFactsFailures(facts, CompareApi::OpenGl, 60, 2) ==
          Args{"no \"Internal resolution: frames at 2x\" in the opengl run's log"});
    CHECK(GpuFactsFailures(facts, CompareApi::Vulkan, 60, 2) ==
          Args{"no \"Internal resolution: frames at 2x\" in the vulkan run's log"});
    facts.presentedScales = {2, 1};
    CHECK(GpuFactsFailures(facts, CompareApi::OpenGl, 60, 2) ==
          Args{"the opengl run presented frames at 1x, expected only 2x"});
    facts.presentedScales = {2};
    CHECK(GpuFactsFailures(facts, CompareApi::OpenGl, 60, 2).empty());
    // Expected scale 0: no check (a live change of the internal resolution), nor without one (the default)
    facts.presentedScales = {2, 1};
    CHECK(GpuFactsFailures(facts, CompareApi::OpenGl, 60, 0).empty());
    CHECK(GpuFactsFailures(facts, CompareApi::OpenGl, 60).empty());
    facts.presentedScales = {};
    CHECK(GpuFactsFailures(facts, CompareApi::Vulkan, 60, 0).empty());
}

TEST_CASE("compare child: the expected scale from the command line", "[vkhost]") {
    CHECK(ExpectedCompareScale(Args{"--compare", "--internal-resolution", "3"}) == 3);
    CHECK(ExpectedCompareScale(Args{"--compare", "opengl", "--option", "brimir_internal_resolution=4"}) == 4);
    CHECK(ExpectedCompareScale(Args{"--compare", "--bios", "b.bin"}) == 1);
    CHECK(ExpectedCompareScale(Args{"--compare", "--internal-resolution", "2", "--set-option-at", "100",
                                    "brimir_internal_resolution=2"}) == 0);
    CHECK(ExpectedCompareScale(Args{"--compare", "--option", "brimir_vdp1_upscaling=disabled"}) == 1);
    // The last one counts, either form
    CHECK(ExpectedCompareScale(Args{"--internal-resolution", "3", "--option", "brimir_internal_resolution=2"}) == 2);
    CHECK(ExpectedCompareScale(Args{"--option", "brimir_internal_resolution=2", "--internal-resolution", "4"}) == 4);
    // Another option changed live keeps the check
    CHECK(ExpectedCompareScale(Args{"--internal-resolution", "2", "--set-option-at", "100",
                                    "brimir_vdp1_upscaling=disabled"}) == 2);
    // The GPU child's own internal resolution (the reference keeps the command line's): no check
    CHECK(ExpectedCompareScale(Args{"--compare", "--compare-vulkan-option", "brimir_internal_resolution=2"}) == 0);
    CHECK(ExpectedCompareScale(Args{"--compare", "--compare-vulkan-option", "brimir_rotation=180"}) == 1);
    // An allocation fault may make the GPU child fall back to a lower scale: no check
    CHECK(ExpectedCompareScale(Args{"--compare", "--internal-resolution", "4", "--fail-alloc-above", "64"}) == 0);
    CHECK(ExpectedCompareScale(Args{"--compare", "opengl", "--internal-resolution", "4", "--fail-alloc-total-above",
                                    "200"}) == 0);
    CHECK(ExpectedCompareScale(Args{"--compare", "--fail-output-images-above", "2", "--internal-resolution",
                                    "4"}) == 0);
    CHECK(ExpectedCompareScale(Args{"--compare", "--internal-resolution", "4", "--fail-serialize-waits"}) == 4);
}

TEST_CASE("--compare refuses the flags that leave the compute output, worded per API", "[vkhost]") {
    CHECK(std::string(CompareLeavesComputeMessage(CompareApi::Vulkan)) ==
          "--compare cannot be combined with --refuse-hw, --preferred-hw, --fake-api or --fail-compute-on-grow (they "
          "make the Vulkan run leave the compute output)\n");
    CHECK(std::string(CompareLeavesComputeMessage(CompareApi::OpenGl)) ==
          "--compare opengl cannot be combined with --refuse-hw or --preferred-hw vulkan (they make the OpenGL run "
          "leave the compute output)\n");
}