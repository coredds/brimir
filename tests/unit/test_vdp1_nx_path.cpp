// The path of a VDP1 draw batch's N x sub-batches (gpu/vdp1/vdp1_nx_path.hpp, header-only, shared by the Vulkan and
// OpenGL back halves): a command's overwrite key and a batch's classification. No graphics API: these run in every
// build.
#include <gpu/vdp1/vdp1_nx_path.hpp>
#if defined(VK_VERSION_1_0) || defined(VOLK_H_)
#error "vdp1_nx_path.hpp must not pull in Vulkan"
#endif

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <vector>

using namespace brimir::gpu::vdp1;

namespace {

Vdp1CommandParams Command(uint32_t drawFlags, uint32_t rasterFlags) {
    Vdp1CommandParams c{};
    c.drawFlags = drawFlags;
    c.rasterFlags = rasterFlags;
    return c;
}

Vdp1NxPath Classify(std::vector<Vdp1CommandParams> commands) {
    return ClassifyNx(commands);
}

} // namespace

TEST_CASE("VDP1 N x path: a command's overwrite key", "[vdp1][nx]") {
    struct Row {
        uint32_t drawFlags, rasterFlags;
        uint8_t key;
    };
    const Row rows[] = {
        {0, 0, 1}, {2, 0, 1}, {1, 0, 0},        {3, 0, 0},    {0x8000, 0, 0},
        {3, 1, 3}, {0x100, 0x80, 0}, {0, 0x80, 5}, {0x100, 0, 1},
    };
    for (const Row &r : rows) {
        INFO("drawFlags " << r.drawFlags << ", rasterFlags " << r.rasterFlags);
        CHECK(Vdp1NxOverwriteKey(Command(r.drawFlags, r.rasterFlags)) == r.key);
    }
}

TEST_CASE("VDP1 N x path: ClassifyNx", "[vdp1][nx]") {
    CHECK(Classify({}) == Vdp1NxPath::Ordered);
    CHECK(Classify({Command(0, 0), Command(0, 0)}) == Vdp1NxPath::Overwrite);
    CHECK(Classify({Command(0, 1), Command(0, 1)}) == Vdp1NxPath::OverwriteOddBytes);
    CHECK(Classify({Command(0, 0), Command(3, 0)}) == Vdp1NxPath::Hybrid);
    CHECK(Classify({Command(0, 1), Command(0x8000, 1)}) == Vdp1NxPath::HybridPixel8);
    CHECK(Classify({Command(0, 0), Command(0, 1)}) == Vdp1NxPath::Ordered);
    CHECK(Classify({Command(3, 0), Command(1, 0)}) == Vdp1NxPath::Ordered);
    CHECK(Classify({Command(0, 0), Command(0, 0x80)}) == Vdp1NxPath::Ordered);
}
