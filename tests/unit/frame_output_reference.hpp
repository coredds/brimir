// The frame output pass's references, shared by the Vulkan (test_gpu_frame_output.cpp) and OpenGL
// (test_gl_frame_output.cpp) tests: every frame path case, the N x reference of the output (the bridge at 1x), the
// cases it is checked on, and the pixel comparison. No graphics API.
#pragma once

#include "catch_amalgamated.hpp"
#include "frame_path_cases.hpp"

#include <gpu/common/output_policy.hpp>

#include <cstddef>
#include <cstdint>
#include <ios>
#include <string>
#include <utility>
#include <vector>

namespace brimir::test {

inline gpu::OutputSettings SettingsOf(const FramePathCase &c) {
    return gpu::OutputSettings{.cropH = c.cropH, .cropV = c.cropV, .rotation = c.rotation};
}

// FramePathCases() then FramePathExtraCases().
inline std::vector<FramePathCase> AllFramePathCases() {
    std::vector<FramePathCase> cases = FramePathCases();
    const auto &extras = FramePathExtraCases();
    cases.insert(cases.end(), extras.begin(), extras.end());
    return cases;
}

inline std::string Describe(const FramePathCase &c) {
    return std::to_string(c.w) + "x" + std::to_string(c.h) + " crop " + std::to_string(c.cropH) + "/" +
           std::to_string(c.cropV) + " rot " + std::to_string(c.rotation) + (c.deinterlace ? " deint" : "");
}

// Number of pixels whose RGB differs; reports the first one.
inline size_t CountMismatches(const std::vector<uint32_t> &gpu, const std::vector<uint32_t> &cpu, uint32_t width) {
    if (gpu.size() != cpu.size()) {
        UNSCOPED_INFO("size " << gpu.size() << " vs " << cpu.size());
        return cpu.size() + 1;
    }
    size_t mismatches = 0;
    for (size_t i = 0; i < cpu.size(); ++i) {
        if ((gpu[i] & 0x00FFFFFFu) != (cpu[i] & 0x00FFFFFFu)) {
            if (mismatches == 0) {
                UNSCOPED_INFO("first mismatch at (" << i % width << ", " << i / width << "): gpu 0x" << std::hex
                                                    << gpu[i] << " cpu 0x" << cpu[i] << std::dec);
            }
            ++mismatches;
        }
    }
    return mismatches;
}

// A distinct pixel per N x source pixel (XBGR), so a wrong sub-pixel shows up.
inline std::vector<uint32_t> MakeScaledPattern(uint32_t w, uint32_t h, uint32_t n) {
    return MakePatternFrame(w * n, h * n);
}

// CPU reference of the frame output at internal resolution n: the N x source (pitch n * w) of a w x h native frame,
// with the crop decided on the native size (ComputeOutputSize at scale 1), the crop offsets n * (crop / 2), then the
// bridge's rotations on the N x frame; XBGR -> XRGB. At n = 1 it is the bridge (test_gpu_frame_output.cpp checks it).
inline std::vector<uint32_t> ScaledFramePath(const std::vector<uint32_t> &source, const FramePathCase &c, uint32_t n,
                                             gpu::OutputSize &out) {
    const gpu::OutputSize cropped = gpu::ComputeOutputSize(c.w, c.h, {.cropH = c.cropH, .cropV = c.cropV});
    const bool crop = cropped != gpu::OutputSize{c.w, c.h};
    const uint32_t left = crop ? n * (c.cropH / 2) : 0;
    const uint32_t top = crop ? n * (c.cropV / 2) : 0;
    const uint32_t cw = n * cropped.width;
    const uint32_t ch = n * cropped.height;
    const uint32_t pitch = n * c.w;
    const bool swap = c.rotation == 90 || c.rotation == 270;
    out = swap ? gpu::OutputSize{ch, cw} : gpu::OutputSize{cw, ch};
    std::vector<uint32_t> frame(static_cast<size_t>(cw) * ch);
    // The bridge's loops (CoreWrapper::OnFrameComplete): destination from source.
    for (uint32_t sy = 0; sy < ch; ++sy) {
        for (uint32_t sx = 0; sx < cw; ++sx) {
            const uint32_t xbgr = source[static_cast<size_t>(sy + top) * pitch + sx + left];
            const uint32_t xrgb = ((xbgr & 0xFFu) << 16) | (xbgr & 0xFF00u) | ((xbgr >> 16) & 0xFFu);
            uint32_t dx = sx;
            uint32_t dy = sy;
            if (c.rotation == 90) {
                dx = ch - 1 - sy;
                dy = sx;
            } else if (c.rotation == 180) {
                dx = cw - 1 - sx;
                dy = ch - 1 - sy;
            } else if (c.rotation == 270) {
                dx = sy;
                dy = cw - 1 - sx;
            }
            frame[static_cast<size_t>(dy) * out.width + dx] = xrgb;
        }
    }
    return frame;
}

// The cases of the N x reference: low- and hi-res sizes, no crop, an even and an odd crop, the four rotations, and two
// crops the native guard rejects.
inline std::vector<FramePathCase> ScaledCases() {
    std::vector<FramePathCase> cases;
    for (uint32_t w : {320u, 704u}) {
        for (uint32_t h : {224u, 512u}) {
            for (const auto &crop : {std::pair{0u, 0u}, std::pair{16u, 16u}, std::pair{21u, 9u}}) {
                for (uint32_t rotation : {0u, 90u, 180u, 270u}) {
                    cases.push_back({w, h, crop.first, crop.second, rotation, false});
                }
            }
        }
    }
    // The crop guard decides on the native size: at N x the frame would exceed these crops by more than 32 px.
    for (uint32_t rotation : {0u, 90u}) {
        cases.push_back({320, 224, 300, 0, rotation, false});
        cases.push_back({320, 224, 0, 200, rotation, false});
    }
    return cases;
}

} // namespace brimir::test
