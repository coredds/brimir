// Brimir - brimir_vkhost: headless libretro host
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// --compare [vulkan|opengl|opengl-vulkan]: runs the same content once on the software renderer and once on the Vulkan
// (default) or OpenGL renderer, each in its own child process (a copy of this executable), and compares the per-frame
// hashes; opengl-vulkan runs the Vulkan renderer in the software run's place, as the reference for the OpenGL run. See
// tools/README.md.

#pragma once

#include "compare_child.hpp"

#include <string>
#include <utility>
#include <vector>

namespace vkhost {

struct CompareConfig {
    std::vector<std::string> args; // the command line after argv[0], including --compare
    CompareApi api = CompareApi::Vulkan; // the GPU child's renderer
    CompareReference reference = CompareReference::Software; // the reference child's renderer
    std::string systemDir;         // --system-dir (copied per child run; may be empty)
    std::string dumpDir;           // --dump-dir: where the differing frames go (default: a kept temp directory)
    int frames = 300;
    std::vector<std::pair<std::string, std::string>> vulkanOptions; // --compare-vulkan-option, GPU child only
    int stateEvery = 0; // --compare-state N: both children save a state after every Nth recorded frame (0: off)
    bool strictStates = false; // --fixed-date: brimir_state_diff --strict (every section of each pair identical)
    // The internal resolution the GPU child and a Vulkan reference must present every frame at (ExpectedCompareScale;
    // 0: no check)
    uint32_t expectedScale = 1;
};

// Returns 0 when every frame (and with stateEvery every state pair) is identical, 3 on any difference or failed check
// (the first differing frame is reported with its first differing pixel and both images are dumped as PPM; the first
// differing state pair's brimir_state_diff output is printed and both states are copied into the dump directory), 4
// when the GPU child's API (Vulkan or OpenGL) or a Vulkan reference's is unavailable, 2 on setup failure.
int RunCompare(const CompareConfig& config);

} // namespace vkhost
