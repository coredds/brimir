// The device report line logged once per content load (src/libretro/device_report.hpp).

#include "catch_amalgamated.hpp"

#include "device_report.hpp"

#include <cstdint>

using namespace brimir::libretro;

// VK_MAKE_API_VERSION without the Vulkan headers (brimir_tests is also built without BRIMIR_VULKAN)
static constexpr uint32_t MakeApiVersion(uint32_t major, uint32_t minor, uint32_t patch) {
    return (major << 22) | (minor << 12) | patch;
}

TEST_CASE("device report: the Vulkan renderer on a 1.3 GPU", "[device-report]") {
    const DeviceReport report{true, "Test GPU", MakeApiVersion(1, 3, 128), 8, ""};
    CHECK(FormatDeviceReport(report) ==
          "Device report: renderer vulkan; GPU \"Test GPU\"; Vulkan API 1.3.128 (renderer needs 1.2); host threads 8; "
          "fallback \"none\"");
}

TEST_CASE("device report: a 1.1 GPU falls back to software with the reason", "[device-report]") {
    const DeviceReport report{false, "Old GPU", MakeApiVersion(1, 1, 177), 4, "Vulkan 1.1 < 1.2"};
    CHECK(FormatDeviceReport(report) ==
          "Device report: renderer software; GPU \"Old GPU\"; Vulkan API 1.1.177 (renderer needs 1.2); host threads 4; "
          "fallback \"Vulkan 1.1 < 1.2\"");
}

TEST_CASE("device report: no Vulkan device seen", "[device-report]") {
    DeviceReport report;
    report.hostThreads = 2;
    CHECK(FormatDeviceReport(report) ==
          "Device report: renderer software; GPU \"none\"; Vulkan API none (renderer needs 1.2); host threads 2; "
          "fallback \"none\"");
}

// GL_VERSION is free text (spaces, parentheses: "3.3 (Core Profile) Mesa 25.2.8"), so the line quotes it as it quotes
// GL_RENDERER: a pattern finds where it ends.
TEST_CASE("device report: the OpenGL renderer names the context's renderer and version", "[device-report]") {
    DeviceReport report;
    report.openGl = true;
    report.openGlRenderer = true;
    report.gpuName = "AMD Radeon RX 6600";
    report.glVersion = "4.6.0 Core Profile Context 24.10.1";
    report.hostThreads = 8;
    CHECK(FormatDeviceReport(report) ==
          "Device report: renderer opengl; GPU \"AMD Radeon RX 6600\"; OpenGL \"4.6.0 Core Profile Context 24.10.1\" "
          "(renderer needs 4.3); host threads 8; fallback \"none\"");
}

TEST_CASE("device report: OpenGL selected, software frames with the reason", "[device-report]") {
    DeviceReport report;
    report.openGl = true;
    report.gpuName = "llvmpipe (LLVM 19.1.1, 256 bits)";
    report.glVersion = "3.3 (Core Profile) Mesa 25.2.8";
    report.hostThreads = 4;
    report.fallbackReason = "OpenGL 3.3 < 4.3";
    CHECK(FormatDeviceReport(report) ==
          "Device report: renderer software; GPU \"llvmpipe (LLVM 19.1.1, 256 bits)\"; OpenGL \"3.3 (Core Profile) Mesa "
          "25.2.8\" (renderer needs 4.3); host threads 4; fallback \"OpenGL 3.3 < 4.3\"");
}

TEST_CASE("device report: OpenGL selected, no context seen", "[device-report]") {
    DeviceReport report;
    report.openGl = true;
    report.hostThreads = 2;
    report.fallbackReason = "the frontend's video driver is not OpenGL (preferred context 6)";
    CHECK(FormatDeviceReport(report) ==
          "Device report: renderer software; GPU \"none\"; OpenGL \"none\" (renderer needs 4.3); host threads 2; "
          "fallback \"the frontend's video driver is not OpenGL (preferred context 6)\"");
}

// The Vulkan line keeps its format: no quotes around the API version (tests/vkhost_checks.cmake matches it).
TEST_CASE("device report: OpenGL quoting leaves the Vulkan line as it was", "[device-report]") {
    DeviceReport report{true, "llvmpipe (LLVM 19.1.1, 256 bits)", MakeApiVersion(1, 4, 318), 4, ""};
    report.glVersion = "4.5 (Core Profile) Mesa 25.2.8"; // ignored without openGl
    CHECK(FormatDeviceReport(report) ==
          "Device report: renderer vulkan; GPU \"llvmpipe (LLVM 19.1.1, 256 bits)\"; Vulkan API 1.4.318 (renderer "
          "needs 1.2); host threads 4; fallback \"none\"");
}
