// Brimir CoreWrapper with the OpenGL VDP renderer (BRIMIR_OPENGL builds): install, revert, threading, device frames,
// the active renderer's name. No GL context needed: installing the renderer does not attach it (its front half still
// runs). The cases mirror test_core_wrapper_vulkan.cpp.
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "catch_amalgamated.hpp"

#include <brimir/core_wrapper.hpp>
#include <gpu/gl/gl_vdp_renderer.hpp>
#ifdef BRIMIR_VULKAN
#include <gpu/vdp/vulkan_vdp_renderer.hpp>
#endif

#include <ymir/sys/saturn.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace brimir;

TEST_CASE("CoreWrapper installs the OpenGL VDP renderer and reverts to software", "[core][opengl]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE(core.GetGlRenderer() == nullptr);
    REQUIRE(core.GetGpuRenderer() == nullptr);
    REQUIRE(std::strcmp(core.GetActiveRenderer(), "Software") == 0);

    gpu::gl::GlVDPRenderer *renderer = core.InstallGlRenderer();
    REQUIRE(renderer != nullptr);
    CHECK(core.GetGlRenderer() == renderer);
    CHECK(core.GetGpuRenderer() == renderer);
    CHECK(core.GetVulkanRenderer() == nullptr);
    CHECK(core.InstallGlRenderer() == renderer); // already installed
    CHECK(&core.GetSaturn()->VDP.GetRenderer() == renderer);
    CHECK(std::strcmp(core.GetActiveRenderer(), "OpenGL") == 0);
    CHECK_FALSE(renderer->Attached());

    core.UseSoftwareRenderer();
    CHECK(core.GetGlRenderer() == nullptr);
    CHECK(core.GetGpuRenderer() == nullptr);
    CHECK(core.GetSaturn()->VDP.GetRendererAs<ymir::vdp::VDPRendererType::Software>() != nullptr);
    CHECK(std::strcmp(core.GetActiveRenderer(), "Software") == 0);
    core.UseSoftwareRenderer(); // no-op
    CHECK(core.GetSaturn()->VDP.GetRendererAs<ymir::vdp::VDPRendererType::Software>() != nullptr);
}

TEST_CASE("CoreWrapper SetThreadedVDP1 reaches the installed OpenGL VDP renderer", "[core][opengl]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    // Initialize enables threaded VDP1; the install applies it.
    gpu::gl::GlVDPRenderer *renderer = core.InstallGlRenderer();
    REQUIRE(renderer != nullptr);
    CHECK(renderer->ThreadedVDP1());

    core.SetThreadedVDP1(false);
    CHECK_FALSE(renderer->ThreadedVDP1());
    core.SetThreadedVDP1(true);
    CHECK(renderer->ThreadedVDP1());

    // A renderer installed while VDP1 threading is off starts unthreaded.
    core.UseSoftwareRenderer();
    core.SetThreadedVDP1(false);
    renderer = core.InstallGlRenderer();
    REQUIRE(renderer != nullptr);
    CHECK_FALSE(renderer->ThreadedVDP1());

    // Unloading stops it (the VDP's own threading observers skip external renderers).
    core.SetThreadedVDP1(true);
    REQUIRE(renderer->ThreadedVDP1());
    core.UnloadGame();
    CHECK_FALSE(renderer->ThreadedVDP1());
}

TEST_CASE("CoreWrapper SaveState fails when the OpenGL VDP renderer's framebuffers are behind", "[core][opengl]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    gpu::gl::GlVDPRenderer *renderer = core.InstallGlRenderer();
    REQUIRE(renderer != nullptr);
    std::vector<std::string> logs;
    renderer->SetLog([&logs](const std::string &text) { logs.push_back(text); });
    core.RunFrame();
    std::vector<uint8_t> state(core.GetStateSize());
    REQUIRE(!state.empty());
    CHECK(core.SaveState(state.data(), state.size()));

    renderer->FailSaveSyncForTest(true);
    CHECK_FALSE(core.SaveState(state.data(), state.size()));
    CHECK_FALSE(core.SaveState(state.data(), state.size()));
    CHECK(logs.size() == 1); // once

    renderer->FailSaveSyncForTest(false);
    CHECK(core.SaveState(state.data(), state.size()));
    CHECK(core.LoadState(state.data(), state.size()));
}

TEST_CASE("CoreWrapper reports the OpenGL VDP renderer's frames as device frames", "[core][opengl]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    core.SetOverscanCrop(16, 8);
    core.SetRotation(90);
    gpu::gl::GlVDPRenderer *renderer = core.InstallGlRenderer();
    REQUIRE(renderer != nullptr);
    CHECK(core.LastDeviceFrame().width == 0);

    // No context: the front half still runs and the frame signal still fires.
    core.RunFrame();
    const CoreWrapper::DeviceFrame &frame = core.LastDeviceFrame();
    CHECK(frame.width >= 320);
    CHECK(frame.height >= 224);
    CHECK(frame.settings.cropH == 16);
    CHECK(frame.settings.cropV == 8);
    CHECK(frame.settings.rotation == 90);
    CHECK_FALSE(renderer->HasPendingFrame());

    // Back on software, frames reach the bridge's CPU path again.
    core.UseSoftwareRenderer();
    CHECK(core.LastDeviceFrame().width == 0);
    core.SetOverscanCrop(0, 0);
    core.SetRotation(0);
    core.RunFrame();
    CHECK(core.GetFramebufferWidth() >= 320);
}

#ifdef BRIMIR_VULKAN
TEST_CASE("CoreWrapper installs one GPU renderer at a time", "[core][opengl][vulkan]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    // With OpenGL installed, the Vulkan install refuses and OpenGL stays.
    gpu::gl::GlVDPRenderer *gl = core.InstallGlRenderer();
    REQUIRE(gl != nullptr);
    CHECK(core.InstallVulkanRenderer() == nullptr);
    CHECK(core.GetVulkanRenderer() == nullptr);
    CHECK(core.GetGlRenderer() == gl);
    CHECK(&core.GetSaturn()->VDP.GetRenderer() == gl);
    CHECK(std::strcmp(core.GetActiveRenderer(), "OpenGL") == 0);

    // And the other way round, after the revert.
    core.UseSoftwareRenderer();
    gpu::VulkanVDPRenderer *vulkan = core.InstallVulkanRenderer();
    REQUIRE(vulkan != nullptr);
    CHECK(core.InstallGlRenderer() == nullptr);
    CHECK(core.GetGlRenderer() == nullptr);
    CHECK(core.GetVulkanRenderer() == vulkan);
    CHECK(core.GetGpuRenderer() == vulkan);
    CHECK(std::strcmp(core.GetActiveRenderer(), "Vulkan") == 0);
    core.UseSoftwareRenderer();
    CHECK(core.GetGpuRenderer() == nullptr);
}
#endif
