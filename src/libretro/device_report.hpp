#pragma once

// One log line per content load that says what the core runs on: the renderer drawing, the frontend's GPU and its
// Vulkan version (OpenGL's when OpenGL was selected, or in builds with OpenGL the software renderer on an OpenGL video
// driver), the host's threads and why the selected GPU renderer is not drawing. For bug reports from devices nobody
// here has (phones).

#include <cstdint>
#include <string>

namespace brimir::libretro {

struct DeviceReport {
    bool vulkanRenderer = false;   // the Vulkan renderer is the one drawing
    std::string gpuName;           // empty: no Vulkan device seen
    uint32_t vulkanApiVersion = 0; // VK_MAKE_API_VERSION value; 0: none
    unsigned hostThreads = 0;      // std::thread::hardware_concurrency()
    std::string fallbackReason;    // empty: none
    // OpenGL selected, or the software renderer on an OpenGL video driver (builds with OpenGL): the line names the
    // OpenGL context in place of the Vulkan device, and gpuName is the context's GL_RENDERER
    bool openGl = false;
    bool openGlRenderer = false; // the OpenGL renderer is the one drawing
    std::string glVersion;       // the context's GL_VERSION; empty: no context seen
};

// Device report: renderer <software|vulkan>; GPU "<name>"; Vulkan API <major>.<minor>.<patch> (renderer needs 1.2);
// host threads <N>; fallback "<reason>"   (GPU "none", Vulkan API none and fallback "none" when empty or 0)
// OpenGL selected, or the software renderer on an OpenGL video driver (builds with OpenGL; GET_PREFERRED_HW_RENDER
// answered OPENGL_CORE or OPENGL): renderer <software|opengl>; GPU "<GL_RENDERER>"; OpenGL "<GL_VERSION>" (renderer
// needs 4.3); host threads <N>; fallback "<reason>"   (OpenGL "none" when no context was seen; GL_VERSION is quoted,
// as free text)
std::string FormatDeviceReport(const DeviceReport &report);

} // namespace brimir::libretro
