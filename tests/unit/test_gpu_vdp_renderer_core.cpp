// The API-neutral VDP renderer (gpu/common/gpu_vdp_renderer_core.hpp, brimir-gpu-common) driven through a fake back
// half (fake_gpu_vdp_renderer.hpp): no graphics API, so these run in every build.
#include <gpu/common/gpu_vdp_renderer_core.hpp>
#if defined(VK_VERSION_1_0) || defined(VOLK_H_)
#error "gpu_vdp_renderer_core.hpp must not pull in Vulkan"
#endif

#include "fake_gpu_vdp_renderer.hpp"

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using brimir::gpu::test::FakeGpuVdpRenderer;
namespace vdp = ymir::vdp;

TEST_CASE("GPU VDP core: entering Gpu VDP1 mode uploads every slice with the next command buffer",
          "[gpu-common][core-renderer]") {
    auto state = std::make_unique<vdp::VDPState>();
    vdp::config::VDP2DebugRender debug{};
    vdp::config::VDP2AccessPatternsConfig access{};
    auto fake = std::make_unique<FakeGpuVdpRenderer>(*state, debug, access);

    fake->Attach(1, true);
    REQUIRE(fake->GpuVdp1());
    CHECK_FALSE(fake->Record(0)); // no VDP2 frame pending
    CHECK(fake->RecordedVdp1Work());
    CHECK(fake->uploads == std::vector<uint32_t>{0xFF});
    fake->Submit(0, 0);
    CHECK_FALSE(fake->HasPendingVdp1Work());
}

TEST_CASE("GPU VDP core: detached, the front half runs and frames are dropped", "[gpu-common][core-renderer]") {
    auto state = std::make_unique<vdp::VDPState>();
    vdp::config::VDP2DebugRender debug{};
    vdp::config::VDP2AccessPatternsConfig access{};
    auto fake = std::make_unique<FakeGpuVdpRenderer>(*state, debug, access);

    uint32_t frames = 0, width = 0, height = 0;
    fake->FrameReady = [&](uint32_t w, uint32_t h) {
        ++frames;
        width = w;
        height = h;
    };
    fake->VDP2BeginFrame();
    fake->VDP2RenderLine(0);
    fake->VDP2EndFrame();
    CHECK(frames == 1);
    CHECK(width == vdp::kDefaultResH);
    CHECK(height == vdp::kDefaultResV);
    CHECK_FALSE(fake->HasPendingFrame());
    for (const std::string &call : fake->calls) {
        CHECK(call == "Vdp2Attached");
    }
}
