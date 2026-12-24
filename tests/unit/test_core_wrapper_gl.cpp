// Brimir CoreWrapper with the OpenGL VDP renderer (BRIMIR_OPENGL builds): install, InstallGpuRenderer's refusals,
// revert, threading, device frames, the active renderer's name. No GL context needed: installing the renderer does not
// attach it (its front half still runs). The cases mirror test_core_wrapper_vulkan.cpp.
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
#include <memory>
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

// InstallGpuRenderer's refusals: not ready (not initialized, no factory, no API name), another API's renderer
// installed, or the factory gave no renderer. Each keeps the current renderer.
TEST_CASE("CoreWrapper InstallGpuRenderer refuses and keeps the current renderer", "[core][opengl]") {
    int created = 0;
    const CoreWrapper::GpuRendererFactory glFactory =
        [&created](ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &debugRender,
                   const ymir::vdp::config::VDP2AccessPatternsConfig &access) {
            ++created;
            return std::make_unique<gpu::gl::GlVDPRenderer>(state, debugRender, access);
        };
    const CoreWrapper::GpuRendererFactory noRenderer =
        [&created](ymir::vdp::VDPState &, ymir::vdp::config::VDP2DebugRender &,
                   const ymir::vdp::config::VDP2AccessPatternsConfig &) -> std::unique_ptr<gpu::GpuVdpRendererCore> {
        ++created;
        return nullptr;
    };

    CoreWrapper uninitialized;
    CHECK(uninitialized.InstallGpuRenderer(glFactory, "OpenGL") == nullptr);
    CHECK(created == 0);

    CoreWrapper core;
    REQUIRE(core.Initialize());
    const auto softwareKept = [&core] {
        CHECK(core.GetGpuRenderer() == nullptr);
        CHECK(core.GetSaturn()->VDP.GetRendererAs<ymir::vdp::VDPRendererType::Software>() != nullptr);
        CHECK(std::strcmp(core.GetActiveRenderer(), "Software") == 0);
    };
    CHECK(core.InstallGpuRenderer(nullptr, "OpenGL") == nullptr);
    CHECK(core.InstallGpuRenderer(glFactory, nullptr) == nullptr);
    CHECK(created == 0);
    softwareKept();

    // The factory gives no renderer
    CHECK(core.InstallGpuRenderer(noRenderer, "OpenGL") == nullptr);
    CHECK(created == 1);
    softwareKept();
    // The software renderer still runs
    core.RunFrame();
    CHECK(core.GetFramebufferWidth() >= 320);

    // Another API's renderer installed: refused without calling the factory, the installed one kept
    gpu::gl::GlVDPRenderer *gl = core.InstallGlRenderer();
    REQUIRE(gl != nullptr);
    created = 0;
    CHECK(core.InstallGpuRenderer(glFactory, "Other") == nullptr);
    CHECK(core.InstallGpuRenderer(noRenderer, "Other") == nullptr);
    CHECK(created == 0);
    CHECK(core.GetGpuRenderer() == gl);
    CHECK(&core.GetSaturn()->VDP.GetRenderer() == gl);
    CHECK(std::strcmp(core.GetActiveRenderer(), "OpenGL") == 0);
    // The same API's: the installed one, again without the factory
    CHECK(core.InstallGpuRenderer(glFactory, "OpenGL") == gl);
    CHECK(created == 0);
    core.UseSoftwareRenderer();
    softwareKept();
}

// GetActiveRenderer's text stays valid after the renderer it named is gone (a static string, not the core's copy).
TEST_CASE("CoreWrapper GetActiveRenderer's text outlives the renderer", "[core][opengl]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE(core.InstallGlRenderer() != nullptr);
    const char *name = core.GetActiveRenderer();
    REQUIRE(std::strcmp(name, "OpenGL") == 0);

    core.UseSoftwareRenderer();
    REQUIRE(core.InstallGpuRenderer(
                [](ymir::vdp::VDPState &state, ymir::vdp::config::VDP2DebugRender &debugRender,
                   const ymir::vdp::config::VDP2AccessPatternsConfig &access) {
                    return std::make_unique<gpu::gl::GlVDPRenderer>(state, debugRender, access);
                },
                "Custom") != nullptr);
    CHECK(std::strcmp(core.GetActiveRenderer(), "Custom") == 0);
    CHECK(std::strcmp(name, "OpenGL") == 0);
    core.Shutdown();
    CHECK(std::strcmp(name, "OpenGL") == 0);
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
