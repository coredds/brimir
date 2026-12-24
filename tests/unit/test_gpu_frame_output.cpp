// GPU frame output pass (gpu::FramePresenter, cs_frame_output): sizes and pixels equal the software bridge
// (CoreWrapper::OnFrameComplete through frame_path_cases.hpp's CpuFramePath) for every frame path case, with the
// deinterlace setting off and on, alpha ignored. GPU cases SKIP without a Vulkan device and fail on any validation
// error. The references are shared with the OpenGL pass's tests (frame_output_reference.hpp).
#include "catch_amalgamated.hpp"
#include "frame_output_reference.hpp"
#include "frame_path_cases.hpp"
#include "gpu_test_device.hpp"

#include <gpu/frame_presenter.hpp>
#include <gpu/vk_util.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace brimir::gpu;
using brimir::test::CloseAndCheckValidation;
using brimir::test::CountMismatches;
using brimir::test::CpuFramePath;
using brimir::test::Describe;
using brimir::test::FramePathCase;
using brimir::test::MakePatternFrame;
using brimir::test::MakeScaledPattern;
using brimir::test::OpenDevice;
using brimir::test::ScaledCases;
using brimir::test::ScaledFramePath;
using brimir::test::SettingsOf;

namespace {

constexpr uint32_t kSlots = 3;

std::vector<FramePathCase> AllCases() {
    return brimir::test::AllFramePathCases();
}

bool PresentBatch(VulkanDevice &device, FramePresenter &presenter, const std::vector<const FramePathCase *> &batch,
                  const std::vector<std::vector<uint32_t>> &frames) {
    bool presented = true;
    const VkResult result = vk_util::SubmitOneShot(device, [&](VkCommandBuffer cmd) {
        for (uint32_t slot = 0; slot < batch.size(); ++slot) {
            const FramePathCase &c = *batch[slot];
            presented = presenter.Present(slot, frames[slot].data(), c.w, c.h, SettingsOf(c), cmd) && presented;
        }
    });
    return presented && result == VK_SUCCESS;
}

} // namespace

TEST_CASE("The N x reference of the frame output is the bridge at 1x", "[gpu][frame-output]") {
    for (const auto &c : AllCases()) {
        INFO(Describe(c));
        uint32_t w = 0;
        uint32_t h = 0;
        const std::vector<uint32_t> bridge = CpuFramePath(c, &w, &h);
        OutputSize size;
        const std::vector<uint32_t> reference = ScaledFramePath(MakePatternFrame(c.w, c.h), c, 1, size);
        REQUIRE(size == OutputSize{w, h});
        CHECK(CountMismatches(reference, bridge, w) == 0);
    }
}

TEST_CASE("Frame output pass at internal resolution N equals the N x reference", "[gpu][frame-output]") {
    const uint32_t n = GENERATE(2u, 3u, 4u);
    CAPTURE(n);
    auto device = OpenDevice();
    {
        vk_util::Buffer source;
        REQUIRE(vk_util::CreateBuffer(*device, VkDeviceSize{704 * n} * (512 * n) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                      source) == VK_SUCCESS);
        REQUIRE(source.mapped != nullptr);
        size_t failures = 0;
        uint32_t slot = 0;
        for (const FramePathCase &c : ScaledCases()) {
            INFO(Describe(c) << " in slot " << slot);
            const std::vector<uint32_t> frame = MakeScaledPattern(c.w, c.h, n);
            std::memcpy(source.mapped, frame.data(), frame.size() * sizeof(uint32_t));
            OutputSettings settings = SettingsOf(c);
            settings.scale = n;
            OutputSize size;
            const std::vector<uint32_t> expected = ScaledFramePath(frame, c, n, size);
            REQUIRE(ComputeOutputSize(c.w, c.h, settings) == size);
            // Images of exactly the N x output size.
            FramePresenter presenter(*device, kSlots, size, n);
            REQUIRE(presenter.Ok());
            REQUIRE(presenter.Scale() == n);
            REQUIRE(presenter.Extent() == size);
            bool presented = false;
            REQUIRE(vk_util::SubmitOneShot(*device, [&](VkCommandBuffer cmd) {
                        presented = presenter.PresentDevice(slot, source.buffer, c.w, c.h, settings, cmd);
                    }) == VK_SUCCESS);
            REQUIRE(presented);
            const size_t mismatches = CountMismatches(presenter.ReadbackXRGB(slot, size), expected, size.width);
            CHECK(mismatches == 0);
            failures += mismatches != 0;
            CHECK(presenter.ReadbackXRGB(slot, {size.width + 1, size.height}).empty());
            slot = (slot + 1) % kSlots;
        }
        CHECK(failures == 0);
        // Another scale (even with the same output size), and an upload (native only) at N x, are refused.
        FramePresenter presenter(*device, kSlots, {320 * n, 224 * n}, n);
        REQUIRE(presenter.Ok());
        const std::vector<uint32_t> native = MakePatternFrame(320 * n, 224 * n);
        CHECK(vk_util::SubmitOneShot(*device, [&](VkCommandBuffer cmd) {
                  CHECK_FALSE(presenter.PresentDevice(0, source.buffer, 320, 224, {.scale = n - 1}, cmd));
                  CHECK_FALSE(presenter.PresentDevice(0, source.buffer, 320 * n, 224 * n, {.scale = 1}, cmd));
                  CHECK_FALSE(presenter.Present(0, native.data(), 320, 224, {.scale = n}, cmd));
                  CHECK(presenter.PresentDevice(0, source.buffer, 320, 224, {.scale = n}, cmd));
              }) == VK_SUCCESS);
        vk_util::DestroyBuffer(*device, source);
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("Frame output pass equals the software bridge for every frame path case", "[gpu][frame-output]") {
    auto device = OpenDevice();
    INFO("device: " << device->Properties().deviceName);

    // Each case with deinterlace off and on (the pass ignores it; the output must not change).
    std::vector<FramePathCase> cases;
    for (FramePathCase c : AllCases()) {
        c.deinterlace = false;
        cases.push_back(c);
        c.deinterlace = true;
        cases.push_back(c);
    }

    // The images are exactly the output size: one presenter per output size, for the cases of that size.
    std::map<std::pair<uint32_t, uint32_t>, std::vector<FramePathCase>> bySize;
    for (const FramePathCase &c : cases) {
        const OutputSize size = ComputeOutputSize(c.w, c.h, SettingsOf(c));
        bySize[{size.width, size.height}].push_back(c);
    }

    size_t failures = 0;
    for (const auto &[key, group] : bySize) {
        const OutputSize extent{key.first, key.second};
        FramePresenter presenter(*device, kSlots, extent);
        REQUIRE(presenter.Ok());
        REQUIRE(presenter.SlotCount() == kSlots);
        REQUIRE(presenter.Extent() == extent);

        // Fill every slot in one command buffer, then read all of them back: a slot mix-up in the uploads, the
        // descriptors or the images shows up as another case's pixels. Successive batches start at different slots.
        for (size_t first = 0; first < group.size(); first += kSlots) {
            std::vector<const FramePathCase *> batch(kSlots);
            std::vector<std::vector<uint32_t>> frames(kSlots);
            const size_t rotate = (first / kSlots) % kSlots;
            for (uint32_t slot = 0; slot < kSlots; ++slot) {
                batch[slot] = &group[(first + (slot + rotate) % kSlots) % group.size()];
                frames[slot] = MakePatternFrame(batch[slot]->w, batch[slot]->h);
            }
            REQUIRE(PresentBatch(*device, presenter, batch, frames));

            for (uint32_t slot = 0; slot < kSlots; ++slot) {
                const FramePathCase &c = *batch[slot];
                uint32_t w = 0;
                uint32_t h = 0;
                const std::vector<uint32_t> expected = CpuFramePath(c, &w, &h);
                INFO(Describe(c) << " in slot " << slot);
                REQUIRE(extent == OutputSize{w, h});
                // The whole image is the frame.
                const size_t mismatches = CountMismatches(presenter.ReadbackXRGB(slot, extent), expected, w);
                CHECK(mismatches == 0);
                failures += mismatches != 0;
            }
        }
    }
    CHECK(failures == 0);
    CloseAndCheckValidation(device);
}

TEST_CASE("Frame output slots keep their own frames", "[gpu][frame-output]") {
    auto device = OpenDevice();
    {
        // Same case, a different pattern per slot: XOR with a salt whose R and B bytes are equal, so the salt
        // survives the XBGR -> XRGB swap unchanged and the expected output is the bridge's XOR the salt.
        const FramePathCase c{352, 240, 16, 16, 90, false};
        const OutputSettings settings = SettingsOf(c);
        const OutputSize size = ComputeOutputSize(c.w, c.h, settings);
        FramePresenter presenter(*device, kSlots, size);
        REQUIRE(presenter.Ok());
        for (uint32_t slot = 0; slot < kSlots; ++slot) {
            CHECK(presenter.OutputImage(slot) != VK_NULL_HANDLE);
            CHECK(presenter.OutputView(slot) != VK_NULL_HANDLE);
        }
        CHECK(presenter.OutputImage(kSlots) == VK_NULL_HANDLE);
        CHECK(presenter.OutputView(kSlots) == VK_NULL_HANDLE);

        const std::vector<uint32_t> base = CpuFramePath(c);
        auto salt = [](uint32_t slot, uint32_t round) { return ((slot + 1) * 0x00250025u) ^ (round * 0x00004000u); };
        auto expectedFor = [&](uint32_t s) {
            std::vector<uint32_t> out(base);
            for (auto &px : out) {
                px ^= s;
            }
            return out;
        };
        auto present = [&](uint32_t slot, uint32_t round) {
            std::vector<uint32_t> frame = MakePatternFrame(c.w, c.h);
            for (auto &px : frame) {
                px ^= salt(slot, round);
            }
            bool presented = false;
            const VkResult result = vk_util::SubmitOneShot(*device, [&](VkCommandBuffer cmd) {
                presented = presenter.Present(slot, frame.data(), c.w, c.h, settings, cmd);
            });
            return presented && result == VK_SUCCESS;
        };

        for (uint32_t slot = 0; slot < kSlots; ++slot) {
            REQUIRE(present(slot, 0));
        }
        // Overwrite only the middle slot; the others keep round 0.
        REQUIRE(present(1, 1));
        for (uint32_t slot = 0; slot < kSlots; ++slot) {
            INFO("slot " << slot);
            const uint32_t round = slot == 1 ? 1 : 0;
            CHECK(CountMismatches(presenter.ReadbackXRGB(slot, size), expectedFor(salt(slot, round)), size.width) == 0);
        }
    }
    CloseAndCheckValidation(device);
}

TEST_CASE("FramePresenter::Present rejects invalid input without recording", "[gpu][frame-output]") {
    auto device = OpenDevice();
    {
        FramePresenter presenter(*device, 2, {320, 224});
        REQUIRE(presenter.Ok());
        const std::vector<uint32_t> frame = MakePatternFrame(FramePresenter::kMaxSourceWidth + 1,
                                                             FramePresenter::kMaxSourceHeight + 1);
        const VkResult result = vk_util::SubmitOneShot(*device, [&](VkCommandBuffer cmd) {
            CHECK_FALSE(presenter.Present(2, frame.data(), 320, 224, {}, cmd));
            CHECK_FALSE(presenter.Present(0, nullptr, 320, 224, {}, cmd));
            CHECK_FALSE(presenter.Present(0, frame.data(), 0, 224, {}, cmd));
            CHECK_FALSE(presenter.Present(0, frame.data(), 320, 0, {}, cmd));
            CHECK_FALSE(presenter.Present(0, frame.data(), FramePresenter::kMaxSourceWidth + 1, 224, {}, cmd));
            CHECK_FALSE(presenter.Present(0, frame.data(), 320, FramePresenter::kMaxSourceHeight + 1, {}, cmd));
            // Output sizes other than the images' extent.
            CHECK_FALSE(presenter.Present(0, frame.data(), 352, 224, {}, cmd));
            CHECK_FALSE(presenter.Present(0, frame.data(), 320, 240, {}, cmd));
            CHECK_FALSE(presenter.Present(0, frame.data(), 320, 224, {.rotation = 90}, cmd));
            CHECK_FALSE(presenter.Present(0, frame.data(), 352, 240, {.cropH = 16, .cropV = 16, .rotation = 90}, cmd));
        });
        CHECK(result == VK_SUCCESS);
        // The same output size through a crop is accepted.
        CHECK(vk_util::SubmitOneShot(*device, [&](VkCommandBuffer cmd) {
                  CHECK(presenter.Present(1, frame.data(), 352, 240, {.cropH = 32, .cropV = 16}, cmd));
              }) == VK_SUCCESS);
        CHECK(presenter.ReadbackXRGB(1, {320, 224}).size() == 320u * 224u);
        CHECK(presenter.ReadbackXRGB(1, {321, 224}).empty());
        CHECK(presenter.ReadbackXRGB(1, {320, 225}).empty());
        CHECK(presenter.ReadbackXRGB(2, {1, 1}).empty());
    }
    {
        // The largest frame, rotated: images of 512 x 704, the whole image equal to the bridge's frame.
        const FramePathCase c{FramePresenter::kMaxSourceWidth, FramePresenter::kMaxSourceHeight, 0, 0, 270, false};
        FramePresenter presenter(*device, 1, {512, 704});
        REQUIRE(presenter.Ok());
        const std::vector<uint32_t> largest = MakePatternFrame(c.w, c.h);
        REQUIRE(vk_util::SubmitOneShot(*device, [&](VkCommandBuffer cmd) {
                    CHECK(presenter.Present(0, largest.data(), c.w, c.h, SettingsOf(c), cmd));
                }) == VK_SUCCESS);
        uint32_t w = 0;
        uint32_t h = 0;
        const std::vector<uint32_t> expected = CpuFramePath(c, &w, &h);
        REQUIRE(OutputSize{w, h} == OutputSize{512, 704});
        CHECK(CountMismatches(presenter.ReadbackXRGB(0, {512, 704}), expected, 512) == 0);
    }
    // Extents the presenter cannot have: empty, or above 704 N on an axis.
    CHECK_FALSE(FramePresenter(*device, 1, {0, 224}).Ok());
    CHECK_FALSE(FramePresenter(*device, 1, {320, 0}).Ok());
    CHECK_FALSE(FramePresenter(*device, 1, {705, 224}).Ok());
    CHECK_FALSE(FramePresenter(*device, 1, {320, 1409}, 2).Ok());
    CHECK(FramePresenter(*device, 1, {1408, 1408}, 2).Ok());
    CHECK_FALSE(FramePresenter(*device, 1, {320, 224}, FramePresenter::kMaxScale + 1).Ok());
    CloseAndCheckValidation(device);
}

TEST_CASE("One presenter core writes output images of any extent (a size ping-pong creates images only)",
          "[gpu][frame-output]") {
    auto device = OpenDevice();
    {
        PresenterCore core(*device, kSlots);
        REQUIRE(core.Ok());
        REQUIRE(core.SlotCount() == kSlots);
        // Two output sizes (low-res and a rotated, cropped hi-res frame), alternating, every slot: each image holds
        // the bridge's frame of its case.
        const FramePathCase cases[2] = {{320, 224, 0, 0, 0, false}, {704, 480, 16, 16, 90, false}};
        std::unique_ptr<OutputImages> images[2];
        for (int i = 0; i < 2; ++i) {
            images[i] = std::make_unique<OutputImages>(*device, kSlots, ComputeOutputSize(cases[i].w, cases[i].h,
                                                                                          SettingsOf(cases[i])));
            REQUIRE(images[i]->Ok());
        }
        auto presentAndCheck = [&](int which, uint32_t slot) {
            const FramePathCase &c = cases[which];
            INFO(Describe(c) << " in slot " << slot);
            const std::vector<uint32_t> frame = MakePatternFrame(c.w, c.h);
            bool presented = false;
            REQUIRE(vk_util::SubmitOneShot(*device, [&](VkCommandBuffer cmd) {
                        presented = core.Present(slot, *images[which], frame.data(), c.w, c.h, SettingsOf(c), cmd);
                    }) == VK_SUCCESS);
            REQUIRE(presented);
            uint32_t w = 0;
            uint32_t h = 0;
            const std::vector<uint32_t> expected = CpuFramePath(c, &w, &h);
            CHECK(CountMismatches(images[which]->ReadbackXRGB(slot, {w, h}), expected, w) == 0);
        };
        for (uint32_t round = 0; round < 4; ++round) {
            for (uint32_t slot = 0; slot < kSlots; ++slot) {
                presentAndCheck(static_cast<int>((round + slot) % 2), slot);
            }
        }
        // Images destroyed and created again (their handles may be the old ones' values): the slots' sets follow.
        for (int i = 0; i < 2; ++i) {
            const OutputSize extent = images[i]->Extent();
            images[i].reset();
            images[i] = std::make_unique<OutputImages>(*device, kSlots, extent);
            REQUIRE(images[i]->Ok());
        }
        for (uint32_t slot = 0; slot < kSlots; ++slot) {
            presentAndCheck(static_cast<int>(slot % 2), slot);
            presentAndCheck(static_cast<int>((slot + 1) % 2), slot);
        }
        // Images of another slot count, scale or extent are refused.
        OutputImages fewer(*device, kSlots - 1, images[0]->Extent());
        OutputImages scaled(*device, kSlots, {640, 448}, 2);
        REQUIRE(fewer.Ok());
        REQUIRE(scaled.Ok());
        const std::vector<uint32_t> frame = MakePatternFrame(320, 224);
        CHECK(vk_util::SubmitOneShot(*device, [&](VkCommandBuffer cmd) {
                  CHECK_FALSE(core.Present(0, fewer, frame.data(), 320, 224, {}, cmd));
                  CHECK_FALSE(core.Present(0, scaled, frame.data(), 320, 224, {.scale = 2}, cmd));
                  CHECK_FALSE(core.Present(0, *images[1], frame.data(), 320, 224, {}, cmd));
              }) == VK_SUCCESS);
        CHECK(scaled.Bytes() == uint64_t{640} * 448 * 4 * kSlots);
    }
    CloseAndCheckValidation(device);
}
