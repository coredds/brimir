// Brimir - brimir_vkhost: headless libretro host
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// --compare's children (compare.cpp): the API the GPU child runs and the reference child (--compare
// [vulkan|opengl|opengl-vulkan]), the command lines of the reference and the GPU child, and what a GPU child's log says
// about how it ran. Header-only (unit-tested in tests/unit/test_vkhost_compare_child.cpp).

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace vkhost {

// The renderer the GPU child runs, against the reference child.
enum class CompareApi { Vulkan, OpenGl };

// The reference child, whose frames the GPU child's must equal: the software renderer, or the Vulkan renderer
// (--compare opengl-vulkan: OpenGL against Vulkan, the Vulkan child in the software child's place).
enum class CompareReference { Software, Vulkan };

// The optional value after --compare: "vulkan", "opengl" or "opengl-vulkan" (api and reference set); anything else is
// not one (the next flag).
inline bool ParseCompareApi(const std::string& text, CompareApi& api, CompareReference& reference) {
    if (text == "vulkan" || text == "opengl" || text == "opengl-vulkan") {
        api = text == "vulkan" ? CompareApi::Vulkan : CompareApi::OpenGl;
        reference = text == "opengl-vulkan" ? CompareReference::Vulkan : CompareReference::Software;
        return true;
    }
    return false;
}

// "software" / "vulkan": the reference child's label, its --save-state-at suffix and its dump directory.
inline const char* CompareReferenceName(CompareReference reference) {
    return reference == CompareReference::Software ? "software" : "vulkan";
}

// "vulkan" / "opengl": the child's label, the --save-state-at suffix and the log's run name.
inline const char* CompareApiName(CompareApi api) {
    return api == CompareApi::Vulkan ? "vulkan" : "opengl";
}

// "Vulkan" / "OpenGL": as the core names the API in its log lines.
inline const char* CompareApiTitle(CompareApi api) {
    return api == CompareApi::Vulkan ? "Vulkan" : "OpenGL";
}

// Whether the argument after --fixed-date is its (optional) value: "1" or a date starting YYYY-; the core validates
// the date itself.
inline bool IsFixedDateValue(const std::string& text) {
    if (text == "1") {
        return true;
    }
    return text.size() >= 5 && text[4] == '-' && text.find_first_not_of("0123456789") == 4;
}

// A child's command line from the parent's (`in`, after argv[0]): the reference child (gpu false) or the GPU child of
// `api`, which gets --vulkan or --opengl at the end. A Vulkan reference gets the software child's command line (the
// GPU-only flags go to the GPU child only) with --vulkan at the end.
inline std::vector<std::string> BuildChildArgs(const std::vector<std::string>& in, bool gpu, CompareApi api,
                                               CompareReference reference = CompareReference::Software) {
    // Command line flags that take no value; every other flag consumes the next argument.
    static const std::set<std::string> kValueless = {"--hash",        "--verbose", "--vulkan",  "--refuse-hw",
                                                     "--runahead",    "--compare", "--fail-compute-on-grow", "--fail-compute-on-reset", "--no-validation",
                                                     "--fail-output-images-on-grow", "--gpu-vdp1", "--software-vdp1",
                                                     "--probe", "--rollback", "--opengl", "--fail-serialize-waits"};
    // Dropped from both children (the compare adds its own).
    static const std::set<std::string> kDropped = {"--compare", "--hash",   "--vulkan",       "--dump-dir", "--dump-frame",
                                                   "--system-dir", "--frames", "--compare-vulkan-option", "--compare-state",
                                                   "--dump-every", "--opengl"};
    // Only valid together with --vulkan or --opengl: dropped from the software child.
    static const std::set<std::string> kGpuOnly = {"--reset-at",   "--reset-in-run", "--reset-in-present", "--preferred-hw",
                                                   "--fake-api",   "--grow-mask",    "--fail-compute-on-grow", "--fail-compute-on-reset", "--no-validation",
                                                   "--sharpness",  "--region",       "--fail-alloc-above", "--fail-alloc-total-above",
                                                   "--fail-output-images-above", "--defer-image-read", "--fail-submit-at",
                                                   "--fail-submits", "--fail-output-images-on-grow", "--reset-context-at",
                                                   "--fake-gl-version", "--gpu-vdp1", "--software-vdp1",
                                                   "--serialize-context", "--fail-serialize-waits"};
    // Takes a frame number and a file; each child writes its own file (<file>.software, <file>.vulkan, <file>.opengl).
    static const std::string kSaveStateAt = "--save-state-at";
    // Takes a frame number and key=value; both children get it.
    static const std::string kSetOptionAt = "--set-option-at";
    // Take three values; both children get them.
    static const std::set<std::string> kThreeValues = {"--dump-view-at", "--write-view-at", "--dump-ram-at"};
    // The software child samples its 1x frames (the same excluded lattice); the GPU child the given N.
    static const std::string kHashSample = "--hash-sample";
    // Takes an optional date (IsFixedDateValue); both children get it.
    static const std::string kFixedDate = "--fixed-date";

    std::vector<std::string> out;
    for (size_t i = 0; i < in.size(); ++i) {
        const std::string& arg = in[i];
        if (arg == kSaveStateAt && i + 2 < in.size()) {
            out.push_back(arg);
            out.push_back(in[i + 1]);
            out.push_back(in[i + 2] + "." + (gpu ? CompareApiName(api) : CompareReferenceName(reference)));
            i += 2;
            continue;
        }
        if ((arg == kSetOptionAt || arg == "--device") && i + 2 < in.size()) {
            out.insert(out.end(), {arg, in[i + 1], in[i + 2]});
            i += 2;
            continue;
        }
        if (kThreeValues.count(arg) != 0 && i + 3 < in.size()) {
            out.insert(out.end(), {arg, in[i + 1], in[i + 2], in[i + 3]});
            i += 3;
            continue;
        }
        if (arg == kFixedDate) { // an optional value; both children get it
            out.push_back(arg);
            if (i + 1 < in.size() && IsFixedDateValue(in[i + 1])) {
                out.push_back(in[++i]);
            }
            continue;
        }
        if (arg == "--compare") { // an optional value; neither child gets either
            CompareApi named = api;
            CompareReference namedReference = reference;
            if (i + 1 < in.size() && ParseCompareApi(in[i + 1], named, namedReference)) {
                ++i;
            }
            continue;
        }
        if (arg == kHashSample && i + 1 < in.size()) {
            out.insert(out.end(), {arg, gpu ? in[i + 1] : std::string("1")});
            i += 1;
            continue;
        }
        const bool valueless = kValueless.count(arg) != 0;
        const bool drop = kDropped.count(arg) != 0 || (!gpu && kGpuOnly.count(arg) != 0);
        if (!drop) {
            out.push_back(arg);
        }
        if (!valueless && i + 1 < in.size()) {
            ++i;
            if (!drop) {
                out.push_back(in[i]);
            }
        }
    }
    if (gpu) {
        out.push_back(api == CompareApi::Vulkan ? "--vulkan" : "--opengl");
    } else if (reference == CompareReference::Vulkan) {
        out.push_back("--vulkan");
    }
    return out;
}

// What the GPU child's stderr says about how it ran.
struct GpuFacts {
    bool outputReady = false;          // "<API> frame output ready"
    bool rendererActive = false;       // "<API> VDP2 renderer active"
    std::vector<std::string> degraded; // log lines that mean software, copy-only or draw-only output
    long long hardwareFrames = -1;     // "recorded N frames (H hardware)"
    long long work = -1;               // Vulkan: "core submits S"; OpenGL: "core GL calls C"
    bool checksOn = false;             // Vulkan: validation on; OpenGL: debug output on
    long long checkErrors = -1;        // validation errors / debug-output errors
    std::vector<uint32_t> presentedScales; // each "Internal resolution: frames at Nx", in order
};

inline GpuFacts ParseGpuFacts(const std::string& log, CompareApi api) {
    static const char* const kVulkanDegraded[] = {"falling back to software",
                                                  "frontend video driver is not Vulkan",
                                                  "Vulkan context unusable",
                                                  "using copy-only frame output",
                                                  "Vulkan frame output changed to",
                                                  "Vulkan frame output failed",
                                                  "Vulkan context still live",
                                                  "Vulkan VDP2 renderer unavailable",
                                                  "Vulkan VDP2 renderer off"};
    static const char* const kOpenGlDegraded[] = {"falling back to software",
                                                  "frontend video driver is not OpenGL",
                                                  "OpenGL context unusable",
                                                  "using draw-only frame output",
                                                  "OpenGL frame output failed",
                                                  "OpenGL context still live",
                                                  "OpenGL VDP2 renderer unavailable",
                                                  "OpenGL VDP2 renderer off"};
    const bool vulkan = api == CompareApi::Vulkan;
    const std::string title = CompareApiTitle(api);
    const std::string outputReady = title + " frame output ready";
    const std::string rendererActive = title + " VDP2 renderer active";
    GpuFacts facts;
    std::istringstream lines(log);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.find(outputReady) != std::string::npos) {
            facts.outputReady = true;
        }
        if (line.find(rendererActive) != std::string::npos) {
            facts.rendererActive = true;
        }
        const auto degraded = [&](const auto& needles) {
            for (const char* needle : needles) {
                if (line.find(needle) != std::string::npos) {
                    facts.degraded.push_back(line);
                    break;
                }
            }
        };
        if (vulkan) {
            degraded(kVulkanDegraded);
        } else {
            degraded(kOpenGlDegraded);
        }
        if (const size_t pos = line.find("Internal resolution: frames at "); pos != std::string::npos) {
            unsigned scale = 0;
            if (std::sscanf(line.c_str() + pos, "Internal resolution: frames at %ux", &scale) == 1) {
                facts.presentedScales.push_back(scale);
            }
        }
        long long frames = 0;
        long long hardware = 0;
        if (std::sscanf(line.c_str(), "vkhost: recorded %lld frames (%lld hardware)", &frames, &hardware) == 2) {
            facts.hardwareFrames = hardware;
        }
        long long resets = 0;
        long long work = 0;
        if (vulkan) {
            if (std::sscanf(line.c_str(), "vkhost: vulkan: context resets %lld, core submits %lld,", &resets, &work) == 2) {
                facts.work = work;
                facts.checksOn = line.find("validation on,") != std::string::npos;
                const size_t pos = line.find("validation errors ");
                if (pos != std::string::npos) {
                    facts.checkErrors = std::atoll(line.c_str() + pos + 18);
                }
            }
            continue;
        }
        long long lost = 0;
        if (std::sscanf(line.c_str(),
                        "vkhost: opengl: context resets %lld (%lld without context_destroy), core GL calls %lld", &resets,
                        &lost, &work) == 3) {
            facts.work = work;
            facts.checksOn = line.find("debug output on") != std::string::npos;
        }
        long long errors = 0;
        if (std::sscanf(line.c_str(), "vkhost: opengl: debug-output errors %lld,", &errors) == 1) {
            facts.checkErrors = errors;
        }
    }
    return facts;
}

// Why the GPU run does not show it was on the compute output for every one of `expectedFrames` frames, or the
// comparison proves nothing (one message per failed check; empty when it was). An OpenGL run also needs its debug
// output on: without it a debug-output error count of 0 says nothing. Validation stays optional for Vulkan. With
// expectedScale (ExpectedCompareScale; 0: no check) every frame must have been presented at that internal resolution.
inline std::vector<std::string> GpuFactsFailures(const GpuFacts& facts, CompareApi api, long long expectedFrames,
                                                 uint32_t expectedScale = 0) {
    const std::string name = CompareApiName(api);
    const std::string title = CompareApiTitle(api);
    std::vector<std::string> failures;
    if (!facts.outputReady) {
        failures.push_back("no \"" + title + " frame output ready\" in the " + name +
                           " run's log: the core did not take the " + title + " path");
    }
    if (!facts.rendererActive) {
        failures.push_back("no \"" + title + " VDP2 renderer active\" in the " + name +
                           " run's log: VDP2 did not run on the GPU");
    }
    for (const std::string& line : facts.degraded) {
        failures.push_back("the " + name + " run was not on the compute output: " + line);
    }
    if (facts.hardwareFrames != expectedFrames) {
        failures.push_back("the " + name + " run read back " + std::to_string(facts.hardwareFrames) +
                           " hardware frames, expected " + std::to_string(expectedFrames));
    }
    if (facts.work <= 0) {
        failures.push_back("the " + name + " run made " + std::to_string(facts.work) +
                           (api == CompareApi::Vulkan ? " core submits" : " core GL calls"));
    }
    if (api == CompareApi::OpenGl && !facts.checksOn) {
        failures.push_back("the opengl run's debug output was off (no debug context or no glDebugMessageCallback): its "
                           "debug-output errors were not counted");
    }
    if (expectedScale != 0) {
        const std::string expected = std::to_string(expectedScale) + "x";
        if (facts.presentedScales.empty()) {
            failures.push_back("no \"Internal resolution: frames at " + expected + "\" in the " + name + " run's log");
        }
        std::set<uint32_t> reported; // each other scale once
        for (const uint32_t scale : facts.presentedScales) {
            if (scale != expectedScale && reported.insert(scale).second) {
                failures.push_back("the " + name + " run presented frames at " + std::to_string(scale) +
                                   "x, expected only " + expected);
            }
        }
    }
    return failures;
}

// The internal resolution both children of a compare must present every frame at: the last --internal-resolution N or
// --option brimir_internal_resolution=N (1 without one); 0 (no check) when --set-option-at changes it live,
// --compare-vulkan-option sets it for the GPU child alone, or an allocation fault (--fail-alloc-above,
// --fail-alloc-total-above, --fail-output-images-above) may make the GPU child fall back to a lower scale.
inline uint32_t ExpectedCompareScale(const std::vector<std::string>& args) {
    static const std::string kKey = "brimir_internal_resolution=";
    const auto scale = [](const std::string& value) {
        const int n = std::atoi(value.c_str()); // as the core reads the option (brimir_internal_resolution_scale)
        return static_cast<uint32_t>(n < 1 ? 1 : (n > 4 ? 4 : n));
    };
    uint32_t expected = 1;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--fail-alloc-above" || arg == "--fail-alloc-total-above" || arg == "--fail-output-images-above") {
            return 0;
        }
        if (arg == "--set-option-at" && i + 2 < args.size()) {
            if (args[i + 2].rfind(kKey, 0) == 0) {
                return 0;
            }
            i += 2;
        } else if (arg == "--compare-vulkan-option" && i + 1 < args.size()) {
            if (args[++i].rfind(kKey, 0) == 0) {
                return 0;
            }
        } else if (arg == "--internal-resolution" && i + 1 < args.size()) {
            expected = scale(args[++i]);
        } else if (arg == "--option" && i + 1 < args.size()) {
            if (args[++i].rfind(kKey, 0) == 0) {
                expected = scale(args[i].substr(kKey.size()));
            }
        }
    }
    return expected;
}

// The usage error for --compare with the flags that make the GPU run leave the compute output.
inline const char* CompareLeavesComputeMessage(CompareApi api) {
    return api == CompareApi::Vulkan
               ? "--compare cannot be combined with --refuse-hw, --preferred-hw, --fake-api or --fail-compute-on-grow "
                 "(they make the Vulkan run leave the compute output)\n"
               : "--compare opengl cannot be combined with --refuse-hw or --preferred-hw vulkan (they make the OpenGL "
                 "run leave the compute output)\n";
}

} // namespace vkhost
