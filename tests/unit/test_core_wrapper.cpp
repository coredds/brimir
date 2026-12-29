// Brimir CoreWrapper Unit Tests
// Copyright (C) 2025 coredds
// Licensed under GPL-3.0

#include "catch_amalgamated.hpp"
#include "unit/frame_path_cases.hpp"
#include "unit/test_fixtures.hpp"
#include <brimir/core_wrapper.hpp>
#include <brimir/jit/backend.hpp>
#include <brimir/savestate_codec.hpp>
#include <brimir/jit/executor.hpp>
#include <brimir/lockstep.hpp>
#include <lz4.h>
#include <ymir/savestate/savestate.hpp>
#include <ymir/hw/smpc/smpc_defs.hpp>
#include <ymir/util/date_time.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

using namespace brimir;

// ============================================================
// Construction and Initialization
// ============================================================

TEST_CASE("CoreWrapper starts uninitialized", "[core][unit]") {
    CoreWrapper core;
    REQUIRE_FALSE(core.IsInitialized());
    REQUIRE_FALSE(core.IsGameLoaded());
}

TEST_CASE("CoreWrapper initialization lifecycle", "[core][unit]") {
    CoreWrapper core;

    REQUIRE(core.Initialize());
    REQUIRE(core.IsInitialized());

    core.Shutdown();
    REQUIRE_FALSE(core.IsInitialized());
}

TEST_CASE("CoreWrapper shutdown without init is safe", "[core][unit]") {
    CoreWrapper core;
    core.Shutdown();
    REQUIRE_FALSE(core.IsInitialized());
}

TEST_CASE("CoreWrapper game loading without init fails", "[core][unit]") {
    CoreWrapper core;

    SECTION("nullptr path") {
        REQUIRE_FALSE(core.LoadGame(nullptr));
    }
    SECTION("empty path") {
        REQUIRE_FALSE(core.LoadGame(""));
    }
    SECTION("invalid path") {
        REQUIRE(core.Initialize());
        REQUIRE_FALSE(core.LoadGame("nonexistent_file.iso"));
        REQUIRE(core.IsInitialized());  // core still viable after failed load
    }
}

TEST_CASE("CoreWrapper LoadGame reports why it failed", "[core][unit][regression]") {
    using Catch::Matchers::ContainsSubstring;

    CoreWrapper core;

    SECTION("not initialized") {
        REQUIRE_FALSE(core.LoadGame("game.cue"));
        REQUIRE_FALSE(core.GetLastError().empty());
    }
    SECTION("empty path") {
        REQUIRE(core.Initialize());
        REQUIRE_FALSE(core.LoadGame(""));
        REQUIRE_FALSE(core.GetLastError().empty());
    }
    SECTION("missing file names the path") {
        REQUIRE(core.Initialize());
        REQUIRE_FALSE(core.LoadGame("nonexistent_file.iso"));
        REQUIRE_THAT(core.GetLastError(), ContainsSubstring("nonexistent_file.iso"));
    }
}

TEST_CASE("CoreWrapper LoadGame without save/system directories reaches disc parsing",
          "[core][unit][regression]") {
    using Catch::Matchers::ContainsSubstring;

    // An invalid disc must fail in the disc loader, not earlier while setting
    // up persistence directories (create_directories("") used to throw).
    const auto tempDir = std::filesystem::temp_directory_path() / "brimir_no_dirs_test";
    std::filesystem::remove_all(tempDir);
    std::filesystem::create_directories(tempDir);
    const auto gamePath = tempDir / "dummy.iso";
    {
        std::ofstream dummy(gamePath, std::ios::binary);
        dummy.write("not a real disc image", 21);
    }

    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE_FALSE(core.LoadGame(gamePath.string().c_str(), nullptr, nullptr));
    REQUIRE_FALSE(core.GetLastError().empty());
    REQUIRE_THAT(core.GetLastError(), !ContainsSubstring("Exception during game load"));

    core.Shutdown();
    std::filesystem::remove_all(tempDir);
}

// ============================================================
// Save State
// ============================================================

TEST_CASE("CoreWrapper save state size", "[core][unit]") {
    CoreWrapper core;
    core.Initialize();

    size_t size = core.GetStateSize();
    REQUIRE(size > 0);
    REQUIRE(size < 100 * 1024 * 1024);  // < 100 MB
}

TEST_CASE("CoreWrapper save/load state null safety", "[core][unit]") {
    CoreWrapper core;
    core.Initialize();

    REQUIRE_FALSE(core.SaveState(nullptr, 0));
    REQUIRE_FALSE(core.LoadState(nullptr, 0));
}

TEST_CASE("CoreWrapper save/load state round-trip", "[core][unit]") {
    CoreWrapper core;
    core.Initialize();

    size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> buf(stateSize);

    REQUIRE(core.SaveState(buf.data(), stateSize));
    REQUIRE(core.LoadState(buf.data(), stateSize));
}

TEST_CASE("CoreWrapper save state too-small buffer", "[core][unit]") {
    CoreWrapper core;
    core.Initialize();

    size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> buf(stateSize / 2);
    REQUIRE_FALSE(core.SaveState(buf.data(), buf.size()));
}

// ============================================================
// IPL / BIOS Loading
// ============================================================

TEST_CASE("CoreWrapper IPL loading", "[core][unit]") {
    CoreWrapper core;
    core.Initialize();

    SECTION("empty buffer fails") {
        std::vector<uint8_t> empty;
        REQUIRE_FALSE(core.LoadIPL(std::span<const uint8_t>(empty)));
        REQUIRE_FALSE(core.IsIPLLoaded());
    }
    SECTION("wrong size fails") {
        std::vector<uint8_t> small(1024, 0xFF);
        REQUIRE_FALSE(core.LoadIPL(std::span<const uint8_t>(small)));
    }
    SECTION("correct size succeeds") {
        std::vector<uint8_t> correct(512 * 1024, 0xFF);
        REQUIRE(core.LoadIPL(std::span<const uint8_t>(correct)));
        REQUIRE(core.IsIPLLoaded());
    }
}

// ============================================================
// Audio Volume
// ============================================================

TEST_CASE("SetAudioVolume clamps out-of-range values", "[audio][unit]") {
    CoreWrapper core;

    core.SetAudioVolume(-50);   // clamped to 0
    core.SetAudioVolume(300);   // clamped to 200
    core.SetAudioVolume(0);
    core.SetAudioVolume(100);
    core.SetAudioVolume(200);
}

TEST_CASE("SetAudioVolume does not break audio output", "[audio][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    std::vector<int16_t> buf(2048 * 2);

    // 0% volume: silence
    core.SetAudioVolume(0);
    core.RunFrame();
    const size_t samples0 = core.GetAudioSamples(buf.data(), 2048);
    CHECK(samples0 <= 2048);
    CHECK(std::all_of(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(samples0 * 2),
                      [](int16_t s) { return s == 0; }));

    // 100% and 200% volume (the latter must not overflow: samples are int16_t, so only the count is checked)
    core.SetAudioVolume(100);
    core.RunFrame();
    CHECK(core.GetAudioSamples(buf.data(), 2048) <= 2048);
    core.SetAudioVolume(200);
    core.RunFrame();
    CHECK(core.GetAudioSamples(buf.data(), 2048) <= 2048);
}

// ============================================================
// Screen Rotation
// ============================================================

TEST_CASE("SetRotation clamps invalid values to 0", "[video][unit]") {
    CoreWrapper core;

    core.SetRotation(45);   // invalid
    core.SetRotation(-90);  // invalid
    core.SetRotation(360);  // invalid
    core.SetRotation(0);
    core.SetRotation(90);
    core.SetRotation(180);
    core.SetRotation(270);
}

TEST_CASE("Rotation 90 swaps framebuffer dimensions", "[video][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    core.RunFrame();
    uint32_t defW = core.GetFramebufferWidth();
    uint32_t defH = core.GetFramebufferHeight();
    REQUIRE(defW > 0);
    REQUIRE(defH > 0);

    core.SetRotation(90);
    core.RunFrame();

    REQUIRE(core.GetFramebufferWidth() == defH);
    REQUIRE(core.GetFramebufferHeight() == defW);
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("Rotation 270 swaps framebuffer dimensions", "[video][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    core.RunFrame();
    uint32_t defW = core.GetFramebufferWidth();
    uint32_t defH = core.GetFramebufferHeight();

    core.SetRotation(270);
    core.RunFrame();

    REQUIRE(core.GetFramebufferWidth() == defH);
    REQUIRE(core.GetFramebufferHeight() == defW);
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("Rotation 180 preserves framebuffer dimensions", "[video][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    core.RunFrame();
    uint32_t defW = core.GetFramebufferWidth();
    uint32_t defH = core.GetFramebufferHeight();

    core.SetRotation(180);
    core.RunFrame();

    REQUIRE(core.GetFramebufferWidth() == defW);
    REQUIRE(core.GetFramebufferHeight() == defH);
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("Rotation 0 is no-op", "[video][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    core.RunFrame();
    uint32_t defW = core.GetFramebufferWidth();
    uint32_t defH = core.GetFramebufferHeight();

    core.SetRotation(0);
    core.RunFrame();

    REQUIRE(core.GetFramebufferWidth() == defW);
    REQUIRE(core.GetFramebufferHeight() == defH);
}

// ============================================================
// Overscan Crop
// ============================================================

TEST_CASE("SetOverscanCrop clamps negative values", "[video][unit]") {
    CoreWrapper core;

    core.SetOverscanCrop(-10, -20);
    core.SetOverscanCrop(0, 0);
    core.SetOverscanCrop(48, 48);
}

TEST_CASE("Overscan crop reduces framebuffer dimensions", "[video][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    core.RunFrame();
    uint32_t defW = core.GetFramebufferWidth();
    uint32_t defH = core.GetFramebufferHeight();
    REQUIRE(defW > 32);
    REQUIRE(defH > 32);

    core.SetOverscanCrop(48, 48);
    core.RunFrame();

    REQUIRE(core.GetFramebufferWidth() == defW - 48);
    REQUIRE(core.GetFramebufferHeight() == defH - 48);
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("Overscan crop zero is no-op", "[video][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    core.RunFrame();
    uint32_t defW = core.GetFramebufferWidth();
    uint32_t defH = core.GetFramebufferHeight();

    core.SetOverscanCrop(0, 0);
    core.RunFrame();

    REQUIRE(core.GetFramebufferWidth() == defW);
    REQUIRE(core.GetFramebufferHeight() == defH);
}

// ============================================================
// Combined Crop + Rotation
// ============================================================

TEST_CASE("Crop then rotate 90 produces correct dimensions", "[video][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    core.RunFrame();
    uint32_t defW = core.GetFramebufferWidth();
    uint32_t defH = core.GetFramebufferHeight();

    core.SetOverscanCrop(48, 48);
    core.SetRotation(90);
    core.RunFrame();

    // crop first: (defW-48) x (defH-48)
    // rotate 90: swap dimensions
    REQUIRE(core.GetFramebufferWidth() == defH - 48);
    REQUIRE(core.GetFramebufferHeight() == defW - 48);
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("Reset crop and rotation restores defaults", "[video][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    core.RunFrame();
    uint32_t defW = core.GetFramebufferWidth();
    uint32_t defH = core.GetFramebufferHeight();

    core.SetOverscanCrop(32, 32);
    core.SetRotation(90);
    core.RunFrame();

    core.SetOverscanCrop(0, 0);
    core.SetRotation(0);
    core.RunFrame();

    REQUIRE(core.GetFramebufferWidth() == defW);
    REQUIRE(core.GetFramebufferHeight() == defH);
}

// ============================================================
// Framebuffer / Audio Access (sanity)
// ============================================================

TEST_CASE("CoreWrapper framebuffer access after init", "[core][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    core.RunFrame();

    const void* fb = core.GetFramebuffer();
    REQUIRE(fb != nullptr);

    uint32_t w = core.GetFramebufferWidth();
    uint32_t h = core.GetFramebufferHeight();
    REQUIRE(w > 0);
    REQUIRE(h > 0);
    REQUIRE(w <= 2816);
    REQUIRE(h <= 2048);
}

TEST_CASE("CoreWrapper audio access after init", "[core][integration]") {
    CoreWrapper core;
    if (!core.Initialize()) {
        WARN("Skipping — init failed (BIOS missing?)");
        return;
    }

    core.RunFrame();

    std::vector<int16_t> buf(2048 * 2);
    [[maybe_unused]] size_t samples = core.GetAudioSamples(buf.data(), 2048);
}

TEST_CASE("CoreWrapper setters handle repeated calls without crashing", "[core][unit]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    core.SetAudioInterpolation("linear");
    core.SetAudioInterpolation("nearest");
    core.SetCDReadSpeed(2);
    core.SetCDReadSpeed(200);
    core.SetSH2OverclockFactor(100);
    core.SetSH2OverclockFactor(300);
    core.SetAutodetectRegion(true);
    core.SetAutodetectRegion(false);
    core.SetAudioVolume(50);
    core.SetAudioVolume(150);
    core.SetRotation(90);
    core.SetRotation(0);
    core.SetOverscanCrop(16, 16);
    core.SetOverscanCrop(0, 0);
}

TEST_CASE("CoreWrapper SH-2 clock factor clamps to 50-300", "[core][unit]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    auto factor = [&](uint32_t value) {
        core.SetSH2OverclockFactor(value);
        return core.GetSaturn()->configuration.system.sh2OverclockFactor.Get();
    };
    CHECK(factor(50) == 50);
    CHECK(factor(90) == 90);
    CHECK(factor(100) == 100);
    CHECK(factor(300) == 300);
    CHECK(factor(10) == 50);
    CHECK(factor(0) == 50);
    CHECK(factor(500) == 300);
}

TEST_CASE("CoreWrapper maps SMPC area codes to NTSC/PAL", "[core][region][unit]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    // Before any game/region is set we are unknown or NTSC fallback
    auto initial = core.GetConsoleRegion();
    REQUIRE((initial == ConsoleRegion::NTSC ||
             initial == ConsoleRegion::Unknown));

    // Tests use BRIMIR_BUILD_TESTS, so we can access the Saturn instance
    ymir::Saturn* saturn = core.GetSaturn();
    REQUIRE(saturn != nullptr);

    saturn->SMPC.SetAreaCode(1);  // Japan
    REQUIRE(core.GetConsoleRegion() == ConsoleRegion::NTSC);

    saturn->SMPC.SetAreaCode(4);  // North America
    REQUIRE(core.GetConsoleRegion() == ConsoleRegion::NTSC);

    saturn->SMPC.SetAreaCode(12); // Europe PAL
    REQUIRE(core.GetConsoleRegion() == ConsoleRegion::PAL);
}

TEST_CASE("Save state version reject", "[core][savestate][unit]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> buf(stateSize);
    REQUIRE(core.SaveState(buf.data(), stateSize));

    // Corrupt the version word (offset 4) and ensure load fails
    uint32_t badVersion = 0xDEADBEEF;
    std::memcpy(buf.data() + 4, &badVersion, sizeof(badVersion));
    REQUIRE_FALSE(core.LoadState(buf.data(), stateSize));
}

TEST_CASE("BRI2 state with a version before 4 is rejected", "[core][savestate][unit][regression]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    // A real current state, with only the version word patched: pins the oldest loadable version
    // independently of the payload size, so that states before version 4 (raw SaveState structs
    // holding stale heap pointers) are rejected cleanly even if their size happens to match.
    const size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> buf(stateSize);
    REQUIRE(core.SaveState(buf.data(), stateSize));

    uint32_t compressedSize = 0;
    std::memcpy(&compressedSize, buf.data() + 12, sizeof(compressedSize));
    const size_t savedSize = 16 + static_cast<size_t>(compressedSize);

    STATIC_REQUIRE(CoreWrapper::kOldestLoadableSaveStateVersion == 4);
    STATIC_REQUIRE(CoreWrapper::kSaveStateVersion == 14);

    for (const uint32_t version : {0u, 1u, 2u, 3u, CoreWrapper::kSaveStateVersion + 1}) {
        CAPTURE(version);
        std::memcpy(buf.data() + 4, &version, sizeof(version));
        REQUIRE_FALSE(core.LoadState(buf.data(), savedSize));
    }

    // The core is unharmed and still runs.
    core.RunFrame();
    REQUIRE(core.GetFramebuffer() != nullptr);

    // Control: the same buffer loads as the current version.
    const uint32_t current = CoreWrapper::kSaveStateVersion;
    std::memcpy(buf.data() + 4, &current, sizeof(current));
    REQUIRE(core.LoadState(buf.data(), savedSize));
}

namespace {

std::vector<uint8_t> RepackStateAs(const std::vector<uint8_t>& saved, uint32_t version);

} // namespace

TEST_CASE("Version 4, 5 and 6 states (without all of the Brimir extension) still load", "[core][savestate][unit][brimir]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    const size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> saved(stateSize);
    REQUIRE(core.SaveState(saved.data(), stateSize));
    for (const uint32_t version : {4u, 5u, 6u}) {
        CAPTURE(version);
        const auto buf = RepackStateAs(saved, version);
        REQUIRE(core.LoadState(buf.data(), buf.size()));
        // The payload of the current version is the older one plus the extension: an older header on it is refused.
        std::vector<uint8_t> patched = saved;
        std::memcpy(patched.data() + 4, &version, sizeof(version));
        REQUIRE_FALSE(core.LoadState(patched.data(), patched.size()));
    }
    // Version 7 has the version 8 layout (only backup memory and ROM cartridge images differ); both end before the
    // peripherals' state of version 9, which ends before the Virtua Gun jitter of version 10, which ends before the
    // settings of version 11. Version 12's BIOS settings took version 11's tail padding: same size, so a version 12
    // payload under a version 11 header loads as version 11 (its BIOS settings cleared) until the extension grows.
    // Version 12 ends before version 13's bridge state, version 13 before version 14's timing.
    for (const uint32_t version : {7u, 8u, 9u, 10u, 11u, 12u, 13u}) {
        CAPTURE(version);
        const auto buf = RepackStateAs(saved, version);
        REQUIRE(core.LoadState(buf.data(), buf.size()));
        std::vector<uint8_t> patched = saved;
        std::memcpy(patched.data() + 4, &version, sizeof(version));
        if (version < 11 || sizeof(ymir::savestate::BrimirSaveState) != ymir::savestate::kBrimirSaveStateV11Size) {
            REQUIRE_FALSE(core.LoadState(patched.data(), patched.size()));
        }
    }
    core.RunFrame();
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("A version 6 state leaves the internal backup RAM alone", "[core][savestate][unit][brimir][regression]") {
    // Version 6 states hold no backup RAM; the decoder reuses the core's scratch state, which held the last saved
    // state's backup RAM.
    CoreWrapper core;
    REQUIRE(core.Initialize());
    auto& bup = core.GetSaturn()->mem.GetInternalBackupRAM();
    constexpr uint32_t kAddress = 0x1234 << 1;
    bup.WriteByte(kAddress, 0x11);
    const size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> saved(stateSize);
    REQUIRE(core.SaveState(saved.data(), stateSize));
    bup.WriteByte(kAddress, 0x22);

    const auto v6 = RepackStateAs(saved, 6);
    REQUIRE(core.LoadState(v6.data(), v6.size()));
    CHECK(core.GetSaturn()->mem.GetInternalBackupRAM().ReadByte(kAddress) == 0x22);

    // Control: the current version restores it.
    REQUIRE(core.LoadState(saved.data(), saved.size()));
    CHECK(core.GetSaturn()->mem.GetInternalBackupRAM().ReadByte(kAddress) == 0x11);
}

namespace {

// Decodes a BRI2 state saved by the core, patches the decoded SaveState and repacks it with the given version.
template <typename Patch>
std::vector<uint8_t> RepackState(const std::vector<uint8_t>& saved, uint32_t version, Patch&& patch) {
    uint32_t savedPayloadSize = 0;
    uint32_t savedCompressedSize = 0;
    std::memcpy(&savedPayloadSize, saved.data() + 8, 4);
    std::memcpy(&savedCompressedSize, saved.data() + 12, 4);

    std::vector<uint8_t> payload(savedPayloadSize);
    const int n = LZ4_decompress_safe(reinterpret_cast<const char*>(saved.data() + 16),
                                      reinterpret_cast<char*>(payload.data()),
                                      static_cast<int>(savedCompressedSize), static_cast<int>(payload.size()));
    REQUIRE(n == static_cast<int>(payload.size()));
    auto state = std::make_unique<ymir::savestate::SaveState>();
    REQUIRE(DecodeSaveState(payload, *state));
    patch(*state);
    REQUIRE(EncodeSaveState(*state, payload));
    if (version < 6) {
        // Versions 4 and 5 end before the Brimir extension, the payload's last member.
        payload.resize(payload.size() - sizeof(ymir::savestate::BrimirSaveState));
    } else if (version == 6) {
        // Version 6 ends before its scspSlots.
        payload.resize(payload.size() - sizeof(ymir::savestate::BrimirSaveState) +
                       ymir::savestate::kBrimirSaveStateV6Size);
    } else if (version < 9) {
        // Versions 7 and 8 end before the peripherals.
        payload.resize(payload.size() - sizeof(ymir::savestate::BrimirSaveState) +
                       ymir::savestate::kBrimirSaveStateV8Size);
    } else if (version == 9) {
        // Version 9 ends before the Virtua Gun jitter.
        payload.resize(payload.size() - sizeof(ymir::savestate::BrimirSaveState) +
                       ymir::savestate::kBrimirSaveStateV9Size);
    } else if (version == 10) {
        // Version 10 ends before the settings.
        payload.resize(payload.size() - sizeof(ymir::savestate::BrimirSaveState) +
                       ymir::savestate::kBrimirSaveStateV10Size);
    } else if (version == 11) {
        // Version 11 holds the version 11 struct (the BIOS settings took its tail padding).
        payload.resize(payload.size() - sizeof(ymir::savestate::BrimirSaveState) +
                       ymir::savestate::kBrimirSaveStateV11Size);
    } else if (version == 12) {
        // Version 12 ends before the bridge state.
        payload.resize(payload.size() - sizeof(ymir::savestate::BrimirSaveState) +
                       ymir::savestate::kBrimirSaveStateV12Size);
    } else if (version == 13) {
        // Version 13 holds the version 13 struct (timing starts in its tail padding).
        payload.resize(payload.size() - sizeof(ymir::savestate::BrimirSaveState) +
                       ymir::savestate::kBrimirSaveStateV13Size);
    }

    std::vector<uint8_t> buf(16 + LZ4_compressBound(static_cast<int>(payload.size())));
    const int compressed = LZ4_compress_default(reinterpret_cast<const char*>(payload.data()),
                                                reinterpret_cast<char*>(buf.data() + 16),
                                                static_cast<int>(payload.size()), static_cast<int>(buf.size() - 16));
    REQUIRE(compressed > 0);
    const uint32_t magic = 0x32524942; // "BRI2" in LE
    const uint32_t uncompressedSize = static_cast<uint32_t>(payload.size());
    const uint32_t compressedSize = static_cast<uint32_t>(compressed);
    std::memcpy(buf.data(), &magic, 4);
    std::memcpy(buf.data() + 4, &version, 4);
    std::memcpy(buf.data() + 8, &uncompressedSize, 4);
    std::memcpy(buf.data() + 12, &compressedSize, 4);
    buf.resize(16 + static_cast<size_t>(compressed));
    return buf;
}

std::vector<uint8_t> RepackStateAs(const std::vector<uint8_t>& saved, uint32_t version) {
    return RepackState(saved, version, [](ymir::savestate::SaveState&) {});
}

} // namespace

TEST_CASE("Save state codec keeps the bridge's game-start and widescreen state", "[core][savestate][unit][brimir]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    std::vector<uint8_t> saved(core.GetStateSize());
    REQUIRE(core.SaveState(saved.data(), saved.size()));
    const auto buf = RepackState(saved, CoreWrapper::kSaveStateVersion, [](ymir::savestate::SaveState& s) {
        s.brimir.bridge.valid = true;
        s.brimir.bridge.gameStarted = true;
        s.brimir.bridge.widescreenHack = true;
    });
    uint32_t payloadSize = 0;
    uint32_t compressedSize = 0;
    std::memcpy(&payloadSize, buf.data() + 8, 4);
    std::memcpy(&compressedSize, buf.data() + 12, 4);
    std::vector<uint8_t> payload(payloadSize);
    REQUIRE(LZ4_decompress_safe(reinterpret_cast<const char*>(buf.data() + 16), reinterpret_cast<char*>(payload.data()),
                                static_cast<int>(compressedSize), static_cast<int>(payload.size())) ==
            static_cast<int>(payload.size()));
    auto decoded = std::make_unique<ymir::savestate::SaveState>();
    REQUIRE(DecodeSaveState(payload, *decoded));
    CHECK(decoded->brimir.bridge.valid);
    CHECK(decoded->brimir.bridge.gameStarted);
    CHECK(decoded->brimir.bridge.widescreenHack);
}

TEST_CASE("mouse: states before version 12 load with no movement built up", "[core][savestate][unit][mouse]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    core.SetPeripheral(0, brimir::PeripheralKind::ShuttleMouse);
    core.SetInputSettings(brimir::InputSettings{0, 0, 35});
    brimir::InputSnapshot in;
    in.mouseX = 10;
    core.SetPeripheralInput(0, in);
    auto& mouse = core.GetSaturn()->SMPC.GetPeripheralPort1().GetPeripheral();
    std::array<uint8_t, 3> report{};
    mouse.Read(report); // takes 3 of 3.5 counts
    core.SetPeripheralInput(0, in); // a frame without a read: 0.5 + 3.5
    REQUIRE(core.GetPortInputState(0).mouseX == 400);
    std::vector<uint8_t> saved(core.GetStateSize());
    REQUIRE(core.SaveState(saved.data(), saved.size()));
    for (const uint32_t version : {4u, 6u, 8u, 9u, 10u, 11u}) {
        CAPTURE(version);
        core.SetPeripheralInput(0, in);
        const auto buf = RepackStateAs(saved, version);
        REQUIRE(core.LoadState(buf.data(), buf.size()));
        CHECK(core.GetPortInputState(0).mouseX == 0);
        CHECK(core.GetPortInputState(0).mouseY == 0);
    }
    // Control: version 12 restores it
    REQUIRE(core.LoadState(saved.data(), saved.size()));
    CHECK(core.GetPortInputState(0).mouseX == 400);
}

TEST_CASE("mouse: an older state in the middle of a direct read continues the same in every session",
          "[core][savestate][unit][mouse]") {
    // Versions 9-11 restore the TH/TR position but hold no mouse report: the rest of the read must not depend on the
    // report the loading session happened to hold.
    constexpr uint32_t kPDR1 = 0x010'0075;
    constexpr uint32_t kDDR1 = 0x010'0079;
    const auto startRead = [&](CoreWrapper& c, int16_t x) {
        c.SetPeripheral(0, brimir::PeripheralKind::ShuttleMouse);
        brimir::InputSnapshot in;
        in.mouseX = x;
        c.SetPeripheralInput(0, in);
        c.GetSaturn()->mainBus.Write<uint8_t>(kDDR1, 0x60);
        c.GetSaturn()->mainBus.Write<uint8_t>(kPDR1, 0x60);
    };
    const auto steps = [&](CoreWrapper& c, bool& tr, int n) {
        std::vector<uint8_t> nibbles;
        for (int i = 0; i < n; ++i) {
            tr = !tr;
            c.GetSaturn()->mainBus.Write<uint8_t>(kPDR1, tr ? 0x20 : 0x00);
            nibbles.push_back(static_cast<uint8_t>(c.GetSaturn()->mainBus.Peek<uint8_t>(kPDR1) & 0x0F));
        }
        return nibbles;
    };
    CoreWrapper core;
    REQUIRE(core.Initialize());
    startRead(core, 0x5A);
    bool tr = true;
    steps(core, tr, 3); // the read took 0x5A
    const bool trAtSave = tr;
    std::vector<uint8_t> saved(core.GetStateSize());
    REQUIRE(core.SaveState(saved.data(), saved.size()));
    const auto v11 = RepackStateAs(saved, 11);

    REQUIRE(core.LoadState(v11.data(), v11.size()));
    tr = trAtSave;
    const auto here = steps(core, tr, 6);
    CHECK(here[2] == 0); // X: no report in the state, so none
    CHECK(here[3] == 0);

    CoreWrapper other;
    REQUIRE(other.Initialize());
    startRead(other, 0x33);
    bool otherTr = true;
    steps(other, otherTr, 2); // this session's own report: 0x33
    REQUIRE(other.LoadState(v11.data(), v11.size()));
    otherTr = trAtSave;
    CHECK(steps(other, otherTr, 6) == here);

    // Control: the version 12 state keeps the report it took
    REQUIRE(core.LoadState(saved.data(), saved.size()));
    tr = trAtSave;
    const auto current = steps(core, tr, 6);
    CHECK(current[2] == 0x5);
    CHECK(current[3] == 0xA);
}

TEST_CASE("Version 4 states have their VDP2 fetcher palette numbers converted on load",
          "[core][savestate][unit][regression][brimir]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    const size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> saved(stateSize);
    REQUIRE(core.SaveState(saved.data(), stateSize));

    // Version 4 stored Character::palNum >> 4; version 5 stores all 7 bits.
    const auto patch = [](ymir::savestate::SaveState& s) {
        for (size_t field = 0; field < 2; ++field) {
            for (size_t i = 0; i < 6; ++i) {
                auto& fetcher = s.vdp.renderer.vramFetchers[field][i];
                fetcher.currChar.palNum = static_cast<uint8_t>((field * 6 + i) & 7);
                fetcher.nextChar.palNum = static_cast<uint8_t>((field * 6 + i + 3) & 7);
            }
        }
    };

    auto reloadedPalNums = [&](uint32_t version) {
        const auto buf = RepackState(saved, version, patch);
        REQUIRE(core.LoadState(buf.data(), buf.size()));
        std::vector<uint8_t> out(stateSize);
        REQUIRE(core.SaveState(out.data(), stateSize));
        std::vector<std::pair<uint8_t, uint8_t>> palNums;
        RepackState(out, CoreWrapper::kSaveStateVersion, [&](ymir::savestate::SaveState& s) {
            for (const auto& field : s.vdp.renderer.vramFetchers) {
                for (const auto& fetcher : field) {
                    palNums.emplace_back(fetcher.currChar.palNum, fetcher.nextChar.palNum);
                }
            }
        });
        return palNums;
    };

    SECTION("version 4: shifted into the upper palette bits, as version 4 loaded them") {
        const auto palNums = reloadedPalNums(4);
        for (size_t k = 0; k < palNums.size(); ++k) {
            CAPTURE(k);
            CHECK(int{palNums[k].first} == static_cast<int>((k & 7) << 4));
            CHECK(int{palNums[k].second} == static_cast<int>(((k + 3) & 7) << 4));
        }
    }

    SECTION("version 5: kept as stored") {
        const auto palNums = reloadedPalNums(CoreWrapper::kSaveStateVersion);
        for (size_t k = 0; k < palNums.size(); ++k) {
            CAPTURE(k);
            CHECK(int{palNums[k].first} == static_cast<int>(k & 7));
            CHECK(int{palNums[k].second} == static_cast<int>((k + 3) & 7));
        }
    }
}

TEST_CASE("Save state writes 16-byte header", "[core][savestate][unit]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> buf(stateSize);
    REQUIRE(core.SaveState(buf.data(), stateSize));

    uint32_t magic = 0;
    uint32_t version = 0;
    uint32_t uncompSize = 0;
    uint32_t compressedSize = 0;
    std::memcpy(&magic, buf.data(), sizeof(magic));
    std::memcpy(&version, buf.data() + 4, sizeof(version));
    std::memcpy(&uncompSize, buf.data() + 8, sizeof(uncompSize));
    std::memcpy(&compressedSize, buf.data() + 12, sizeof(compressedSize));

    auto state = std::make_unique<ymir::savestate::SaveState>();
    core.GetSaturn()->SaveState(*state);

    REQUIRE(magic == 0x32524942); // "BRI2" in LE
    REQUIRE(version == CoreWrapper::kSaveStateVersion);
    REQUIRE(uncompSize == EncodedSaveStateSize(*state));
    REQUIRE(compressedSize > 0);
    REQUIRE(compressedSize < stateSize - 16);
}

TEST_CASE("Save state from before the CD block busy delay and read FIFO is rejected",
          "[core][savestate][unit][regression]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    // Such states held the raw SaveState struct: sizeof(SaveState) was 6315744 (MSVC x64) until the CD
    // block read FIFO (Ymir a8856768) added 16 bytes. Hard-coded because the old layout no longer exists
    // to measure. On other ABIs the sizes differ anyway, so this test still proves that a raw-struct
    // payload of a foreign size is rejected, not that the exact old layout is.
    constexpr uint32_t kOldUncompressedSize = 6315744;
    {
        auto empty = std::make_unique<ymir::savestate::SaveState>();
        REQUIRE(kOldUncompressedSize != EncodedSaveStateSize(*empty));
    }

    // A state saved by an old build: valid BRI2 header (current version, so that the payload decoder
    // is what rejects it) and a valid LZ4 payload of the old size.
    std::vector<char> raw(kOldUncompressedSize, 0);
    std::vector<uint8_t> buf(16 + LZ4_compressBound(static_cast<int>(raw.size())));
    const int compressed = LZ4_compress_default(raw.data(), reinterpret_cast<char*>(buf.data() + 16),
                                                static_cast<int>(raw.size()),
                                                static_cast<int>(buf.size() - 16));
    REQUIRE(compressed > 0);
    const uint32_t magic = 0x32524942; // "BRI2" in LE
    const uint32_t version = CoreWrapper::kSaveStateVersion;
    const uint32_t uncompressedSize = kOldUncompressedSize;
    const uint32_t compressedSize = static_cast<uint32_t>(compressed);
    std::memcpy(buf.data(), &magic, 4);
    std::memcpy(buf.data() + 4, &version, 4);
    std::memcpy(buf.data() + 8, &uncompressedSize, 4);
    std::memcpy(buf.data() + 12, &compressedSize, 4);

    REQUIRE_FALSE(core.LoadState(buf.data(), 16 + static_cast<size_t>(compressed)));

    // The core is unharmed and still runs.
    core.RunFrame();
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("Save state in the pre-versioned BRIM format is rejected", "[core][savestate][unit][regression]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    // BRIM ([magic][uncompSize][LZ4]) predates the version word, and the layout has changed since, so a
    // matching size proves nothing about the content. Use a real current-layout payload: without the
    // rejection it would load.
    const size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> saved(stateSize);
    REQUIRE(core.SaveState(saved.data(), stateSize));
    uint32_t savedPayloadSize = 0;
    uint32_t savedCompressedSize = 0;
    std::memcpy(&savedPayloadSize, saved.data() + 8, 4);
    std::memcpy(&savedCompressedSize, saved.data() + 12, 4);

    std::vector<uint8_t> buf(8 + static_cast<size_t>(savedCompressedSize));
    const uint32_t magic = 0x4D495242; // "BRIM" in LE
    const uint32_t uncompressedSize = savedPayloadSize;
    std::memcpy(buf.data(), &magic, 4);
    std::memcpy(buf.data() + 4, &uncompressedSize, 4);
    std::memcpy(buf.data() + 8, saved.data() + 16, savedCompressedSize);

    REQUIRE_FALSE(core.LoadState(buf.data(), buf.size()));

    // The core is unharmed and still runs.
    core.RunFrame();
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("Save state with out-of-range read FIFO cursors is rejected",
          "[core][savestate][unit][regression]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    const size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> saved(stateSize);
    REQUIRE(core.SaveState(saved.data(), stateSize));

    // Decompress and decode a state saved by the core, patch it, and repack it into a valid BRI2 buffer
    // so that only the cursor validation can reject it. xferQueue*Pos index a fixed-size array (Ymir
    // a8856768).
    uint32_t savedPayloadSize = 0;
    uint32_t savedCompressedSize = 0;
    std::memcpy(&savedPayloadSize, saved.data() + 8, 4);
    std::memcpy(&savedCompressedSize, saved.data() + 12, 4);

    auto repack = [&](auto&& patch) {
        std::vector<uint8_t> payload(savedPayloadSize);
        const int n = LZ4_decompress_safe(reinterpret_cast<const char*>(saved.data() + 16),
                                          reinterpret_cast<char*>(payload.data()),
                                          static_cast<int>(savedCompressedSize),
                                          static_cast<int>(payload.size()));
        REQUIRE(n == static_cast<int>(payload.size()));
        auto state = std::make_unique<ymir::savestate::SaveState>();
        REQUIRE(DecodeSaveState(payload, *state));
        patch(*state);
        REQUIRE(EncodeSaveState(*state, payload));

        std::vector<uint8_t> buf(16 + LZ4_compressBound(static_cast<int>(payload.size())));
        const int compressed = LZ4_compress_default(reinterpret_cast<const char*>(payload.data()),
                                                    reinterpret_cast<char*>(buf.data() + 16),
                                                    static_cast<int>(payload.size()),
                                                    static_cast<int>(buf.size() - 16));
        REQUIRE(compressed > 0);
        const uint32_t magic = 0x32524942; // "BRI2" in LE
        const uint32_t version = CoreWrapper::kSaveStateVersion;
        const uint32_t uncompressedSize = static_cast<uint32_t>(payload.size());
        const uint32_t compressedSize = static_cast<uint32_t>(compressed);
        std::memcpy(buf.data(), &magic, 4);
        std::memcpy(buf.data() + 4, &version, 4);
        std::memcpy(buf.data() + 8, &uncompressedSize, 4);
        std::memcpy(buf.data() + 12, &compressedSize, 4);
        buf.resize(16 + static_cast<size_t>(compressed));
        return buf;
    };

    constexpr auto kQueueSize = std::tuple_size_v<decltype(ymir::savestate::CDBlockSaveState::xferQueue)>;

    SECTION("unmodified state loads") {
        const auto buf = repack([](ymir::savestate::SaveState&) {});
        REQUIRE(core.LoadState(buf.data(), buf.size()));
    }

    SECTION("write cursor out of range") {
        const auto buf = repack([](ymir::savestate::SaveState& s) { s.cdblock.xferQueueWritePos = kQueueSize; });
        REQUIRE_FALSE(core.LoadState(buf.data(), buf.size()));
    }

    SECTION("read cursor out of range") {
        const auto buf = repack([](ymir::savestate::SaveState& s) { s.cdblock.xferQueueReadPos = 0xFF; });
        REQUIRE_FALSE(core.LoadState(buf.data(), buf.size()));
    }

    // The core is unharmed and still runs.
    core.RunFrame();
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("Save state preserves DRAM cartridge contents", "[core][savestate][unit][regression]") {
    // The cartridge RAM lives in a std::vector inside the SCU save state; a raw copy of the SaveState
    // struct stored only the vector's heap pointer, so the contents were lost (and the load read freed
    // memory).
    CoreWrapper core;
    REQUIRE(core.Initialize());
    ymir::Saturn* saturn = core.GetSaturn();
    REQUIRE(saturn != nullptr);
    auto* cart = saturn->InsertCartridge<ymir::cart::DRAM32MbitCartridge>();
    REQUIRE(cart != nullptr);

    constexpr size_t kCartSize = 4 * 1024 * 1024;
    std::vector<uint8_t> original(kCartSize);
    for (size_t i = 0; i < original.size(); ++i) {
        original[i] = static_cast<uint8_t>((i * 31u + (i >> 12)) ^ 0x5A);
    }
    cart->LoadRAM(std::span<const uint8_t, kCartSize>(original.data(), kCartSize));

    const size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> buf(stateSize);
    REQUIRE(core.SaveState(buf.data(), stateSize));

    const std::vector<uint8_t> other(kCartSize, 0xEE);
    cart->LoadRAM(std::span<const uint8_t, kCartSize>(other.data(), kCartSize));

    REQUIRE(core.LoadState(buf.data(), stateSize));

    auto* loaded = saturn->GetCartridge().As<ymir::cart::CartType::DRAM32Mbit>();
    REQUIRE(loaded != nullptr);
    std::vector<uint8_t> restored(kCartSize);
    loaded->DumpRAM(std::span<uint8_t, kCartSize>(restored.data(), kCartSize));
    REQUIRE(restored == original);
}

TEST_CASE("Save state preserves the SMPC INTBACK report across core instances",
          "[core][savestate][unit][regression]") {
    // The INTBACK report is a std::vector inside the SMPC save state. A raw copy of the SaveState struct
    // carried core A's heap pointer into core B: a use-after-free once A is gone.
    const std::vector<uint8_t> report{0xF1, 0x02, 0xAB, 0xCD, 0xF1, 0x02, 0x12, 0x34};

    std::vector<uint8_t> buf;
    size_t stateSize = 0;
    {
        auto coreA = std::make_unique<CoreWrapper>();
        REQUIRE(coreA->Initialize());
        ymir::Saturn* saturn = coreA->GetSaturn();
        REQUIRE(saturn != nullptr);

        ymir::savestate::SMPCSaveState smpc{};
        saturn->SMPC.SaveState(smpc);
        smpc.intback.report = report;
        smpc.intback.reportOffset = 2;
        saturn->SMPC.LoadState(smpc);

        stateSize = coreA->GetStateSize();
        buf.resize(stateSize);
        REQUIRE(coreA->SaveState(buf.data(), stateSize));
    }

    // Reuse the heap that core A released.
    std::vector<std::vector<uint8_t>> scribble;
    for (int i = 0; i < 64; ++i) {
        scribble.emplace_back(static_cast<size_t>(16) << (i % 8), static_cast<uint8_t>(0xCC));
    }

    auto coreB = std::make_unique<CoreWrapper>();
    REQUIRE(coreB->Initialize());
    REQUIRE(coreB->LoadState(buf.data(), stateSize));

    ymir::savestate::SMPCSaveState loaded{};
    coreB->GetSaturn()->SMPC.SaveState(loaded);
    REQUIRE(loaded.intback.report == report);
    REQUIRE(loaded.intback.reportOffset == 2);
}

TEST_CASE("Save-state payload decoder rejects truncated and malformed payloads", "[core][savestate][unit]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    ymir::Saturn* saturn = core.GetSaturn();
    saturn->InsertCartridge<ymir::cart::DRAM8MbitCartridge>();

    auto state = std::make_unique<ymir::savestate::SaveState>();
    saturn->SaveState(*state);
    state->smpc.intback.report = {0xF1, 0x02, 0xAB, 0xCD, 0xF0};
    state->smpc.intback.reportOffset = 0;

    std::vector<uint8_t> payload;
    REQUIRE(EncodeSaveState(*state, payload));
    REQUIRE(payload.size() == EncodedSaveStateSize(*state));
    REQUIRE(payload.size() <= MaxEncodedSaveStateSize(state->scu.cartData.size()));

    auto decoded = std::make_unique<ymir::savestate::SaveState>();
    REQUIRE(DecodeSaveState(payload, *decoded));
    REQUIRE(decoded->scu.cartData == state->scu.cartData);
    REQUIRE(decoded->smpc.intback.report == state->smpc.intback.report);

    SECTION("truncated") {
        for (const size_t size : {size_t{0}, size_t{1}, payload.size() / 2, payload.size() - 1}) {
            REQUIRE_FALSE(DecodeSaveState(std::span<const uint8_t>(payload.data(), size), *decoded));
        }
    }

    SECTION("trailing bytes") {
        payload.push_back(0);
        REQUIRE_FALSE(DecodeSaveState(payload, *decoded));
    }

    SECTION("invalid Brimir extension") {
        // The extension is the payload's last member, written raw.
        const size_t ext = payload.size() - sizeof(ymir::savestate::BrimirSaveState);
        using B = ymir::savestate::BrimirSaveState;
        const auto patched = [&](size_t offset, const void* bytes, size_t size) {
            std::vector<uint8_t> p = payload;
            std::memcpy(p.data() + ext + offset, bytes, size);
            return p;
        };
        const uint8_t two = 2;
        const uint8_t zero = 0;
        const uint32_t pastVram = 0x80000 + 0x20;
        const uint32_t field = 2;
        const uint8_t longProgram = 129;
        REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, valid), &zero, 1), *decoded));
        REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, valid), &two, 1), *decoded));
        REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, vdp) + offsetof(B::VDP, TVMDDirty), &two, 1), *decoded));
        REQUIRE_FALSE(
            DecodeSaveState(patched(offsetof(B, vdp) + offsetof(B::VDP, vdp1InInfiniteLoop), &two, 1), *decoded));
        REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, vdp) + offsetof(B::VDP, VTimingField), &field, 4), *decoded));
        REQUIRE_FALSE(
            DecodeSaveState(patched(offsetof(B, vdp) + offsetof(B::VDP, vdp1ReturnAddress), &pastVram, 4), *decoded));
        REQUIRE_FALSE(
            DecodeSaveState(patched(offsetof(B, scsp) + offsetof(B::SCSP, dspProgramLength), &longProgram, 1), *decoded));
        REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, scspSlots) + offsetof(B::SCSPSlots, valid), &zero, 1), *decoded));
        REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, scspSlots) + offsetof(B::SCSPSlots, valid), &two, 1), *decoded));
        {
            using P = B::Peripherals;
            const size_t port1 = offsetof(B, peripherals) + offsetof(P, ports) + sizeof(P::Port);
            const uint8_t badType = 7;
            const uint8_t badPos = 22;
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, peripherals) + offsetof(P, valid), &zero, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, peripherals) + offsetof(P, valid), &two, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(port1 + offsetof(P::Port, type), &badType, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(port1 + offsetof(P::Port, reportPos), &badPos, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(port1 + offsetof(P::Port, tl), &two, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(port1 + offsetof(P::Port, analogMode), &two, 1), *decoded));
            const uint8_t lastPos = 21;
            REQUIRE(DecodeSaveState(patched(port1 + offsetof(P::Port, reportPos), &lastPos, 1), *decoded));
        }
        {
            using G = B::VirtuaGun;
            const uint32_t zeroState = 0;
            const uint32_t badJitter = 4;
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, virtuaGun) + offsetof(G, valid), &zero, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, virtuaGun) + offsetof(G, jitterState), &zeroState, 4),
                                          *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, virtuaGun) + offsetof(G, lastJitterY), &badJitter, 4),
                                          *decoded));
        }
        {
            using S = B::Settings;
            const uint8_t six = 6;
            const uint8_t five = 5;
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, settings) + offsetof(S, valid), &two, 1), *decoded));
            REQUIRE_FALSE(
                DecodeSaveState(patched(offsetof(B, settings) + offsetof(S, sh2CacheEmulation), &two, 1), *decoded));
            REQUIRE_FALSE(
                DecodeSaveState(patched(offsetof(B, settings) + offsetof(S, scspStepGranularity), &six, 1), *decoded));
            REQUIRE(DecodeSaveState(patched(offsetof(B, settings) + offsetof(S, scspStepGranularity), &five, 1),
                                    *decoded));
            // Bridge-written: a state the core saved alone has none
            REQUIRE(DecodeSaveState(patched(offsetof(B, settings) + offsetof(S, valid), &zero, 1), *decoded));
        }
        {
            using M = B::SMPCSettings;
            const uint8_t any = 0xFF;
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, smpcSettings) + offsetof(M, valid), &zero, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, smpcSettings) + offsetof(M, valid), &two, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, smpcSettings) + offsetof(M, STE), &two, 1), *decoded));
            REQUIRE(DecodeSaveState(patched(offsetof(B, smpcSettings) + offsetof(M, SMEM) + 3, &any, 1), *decoded));
            CHECK(decoded->brimir.smpcSettings.SMEM[3] == 0xFF);
            // Version 11 holds padding there: not checked, and cleared (the session keeps its settings)
            const size_t v11 = ext + ymir::savestate::kBrimirSaveStateV11Size;
            const auto padded = patched(offsetof(B, smpcSettings) + offsetof(M, STE), &two, 1);
            REQUIRE(DecodeSaveState(std::span<const uint8_t>(padded.data(), v11), *decoded, 11));
            CHECK_FALSE(decoded->brimir.smpcSettings.valid);
            CHECK_FALSE(decoded->brimir.smpcSettings.STE);
            CHECK(decoded->brimir.smpcSettings.SMEM == std::array<uint8_t, 4>{});
            CHECK(decoded->brimir.peripherals.valid); // what version 11 has is still read
        }
        {
            using Mo = B::Mouse;
            const size_t port1 = offsetof(B, mouse) + offsetof(Mo, ports) + sizeof(Mo::Port);
            const uint8_t badButtons = 0x10;
            const int32_t past = brimir::kMouseMovementLimit + 1;
            const int32_t limit = -brimir::kMouseMovementLimit;
            const int16_t anyMovement = -300;
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, mouse) + offsetof(Mo, valid), &zero, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, mouse) + offsetof(Mo, valid), &two, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(port1 + offsetof(Mo::Port, reportButtons), &badButtons, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(port1 + offsetof(Mo::Port, accumX), &past, 4), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, mouse) + offsetof(Mo, ports) + offsetof(Mo::Port, accumY),
                                                  &past, 4),
                                          *decoded));
            REQUIRE(DecodeSaveState(patched(port1 + offsetof(Mo::Port, accumY), &limit, 4), *decoded));
            CHECK(decoded->brimir.mouse.ports[1].accumY == limit);
            // The report of a read in progress is clamped by the mouse's Read; any value loads
            REQUIRE(DecodeSaveState(patched(port1 + offsetof(Mo::Port, reportX), &anyMovement, 2), *decoded));
            // Version 11 ends before it: cleared, not checked
            const size_t v11 = ext + ymir::savestate::kBrimirSaveStateV11Size;
            const auto bad = patched(port1 + offsetof(Mo::Port, accumX), &past, 4);
            REQUIRE(DecodeSaveState(std::span<const uint8_t>(bad.data(), v11), *decoded, 11));
            CHECK_FALSE(decoded->brimir.mouse.valid);
            CHECK(decoded->brimir.mouse.ports[1].accumX == 0);
            // ... and a version 12 payload under a version 11 header is longer than version 11: refused
            REQUIRE_FALSE(DecodeSaveState(payload, *decoded, 11));
        }
        {
            using Br = B::Bridge;
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, bridge) + offsetof(Br, valid), &two, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, bridge) + offsetof(Br, gameStarted), &two, 1), *decoded));
            REQUIRE_FALSE(
                DecodeSaveState(patched(offsetof(B, bridge) + offsetof(Br, widescreenHack), &two, 1), *decoded));
            // Bridge-written: a state the core saved alone has none
            REQUIRE(DecodeSaveState(patched(offsetof(B, bridge) + offsetof(Br, valid), &zero, 1), *decoded));
            // Version 12 ends before it: cleared, not checked
            const size_t v12 = ext + ymir::savestate::kBrimirSaveStateV12Size;
            const auto bad = patched(offsetof(B, bridge) + offsetof(Br, gameStarted), &two, 1);
            REQUIRE(DecodeSaveState(std::span<const uint8_t>(bad.data(), v12), *decoded, 12));
            CHECK_FALSE(decoded->brimir.bridge.valid);
            CHECK_FALSE(decoded->brimir.bridge.gameStarted);
            CHECK(decoded->brimir.mouse.valid); // what version 12 has is still read
            // ... and a version 13 payload under a version 12 header is longer than version 12: refused
            REQUIRE_FALSE(DecodeSaveState(payload, *decoded, 12));
        }
        {
            using Tm = B::Timing;
            REQUIRE_FALSE(DecodeSaveState(patched(offsetof(B, timing) + offsetof(Tm, valid), &two, 1), *decoded));
            REQUIRE_FALSE(DecodeSaveState(
                patched(offsetof(B, timing) + offsetof(Tm, intbackInOptimizedWindow), &two, 1), *decoded));
            REQUIRE_FALSE(
                DecodeSaveState(patched(offsetof(B, timing) + offsetof(Tm, msh2StallPending), &two, 1), *decoded));
            // Version 13 ends in it (timing starts in version 13's tail padding): cleared, not checked
            const size_t v13 = ext + ymir::savestate::kBrimirSaveStateV13Size;
            const auto bad = patched(offsetof(B, timing) + offsetof(Tm, msh2StallPending), &two, 1);
            REQUIRE(DecodeSaveState(std::span<const uint8_t>(bad.data(), v13), *decoded, 13));
            CHECK_FALSE(decoded->brimir.timing.valid);
            CHECK_FALSE(decoded->brimir.timing.msh2StallPending);
            CHECK(decoded->brimir.bridge.valid == (payload[ext + offsetof(B, bridge)] != 0)); // version 13's bridge read
            // ... and a version 14 payload under a version 13 header is longer than version 13: refused
            REQUIRE_FALSE(DecodeSaveState(payload, *decoded, 13));
        }
        // Without the extension (versions 4 and 5) the same bytes are not read.
        REQUIRE(DecodeSaveState(std::span<const uint8_t>(payload.data(), ext), *decoded, 5));
        REQUIRE_FALSE(decoded->brimir.valid);
    }

    SECTION("cartridge length word out of range") {
        // The cartridge length word follows the scheduler, system, both SH-2s, and the SCU's DMA, DSP
        // and cartridge type fields.
        const size_t offset = sizeof(state->scheduler) + sizeof(state->system) + sizeof(state->msh2) +
                              sizeof(state->ssh2) + sizeof(state->scu.dma) + sizeof(state->scu.dsp) +
                              sizeof(state->scu.cartType);
        uint32_t length = 0;
        std::memcpy(&length, payload.data() + offset, 4);
        REQUIRE(length == state->scu.cartData.size());
        const uint32_t huge = 0xFFFFFFFF;
        std::memcpy(payload.data() + offset, &huge, 4);
        REQUIRE_FALSE(DecodeSaveState(payload, *decoded));
    }

    SECTION("cartridge image size does not match the cartridge type") {
        state->scu.cartType = ymir::savestate::SCUSaveState::CartType::DRAM48Mbit;
        REQUIRE(EncodeSaveState(*state, payload));
        REQUIRE_FALSE(DecodeSaveState(payload, *decoded));
    }

    SECTION("backup memory and ROM cartridge image sizes per version") {
        using CartType = ymir::savestate::SCUSaveState::CartType;
        const auto decodes = [&](CartType type, size_t size, uint32_t version) {
            state->scu.cartType = type;
            state->scu.cartData.assign(size, 0);
            REQUIRE(EncodeSaveState(*state, payload));
            // Versions 7 and 8 end before the extension's peripherals (version 9), 9 before the Virtua Gun (10), 10
            // before the settings (11).
            const size_t ext = payload.size() - sizeof(ymir::savestate::BrimirSaveState);
            const size_t length = version < 9     ? ext + ymir::savestate::kBrimirSaveStateV8Size
                                  : version == 9  ? ext + ymir::savestate::kBrimirSaveStateV9Size
                                  : version == 10 ? ext + ymir::savestate::kBrimirSaveStateV10Size
                                                  : payload.size();
            return DecodeSaveState(std::span<const uint8_t>(payload.data(), length), *decoded, version);
        };
        for (const size_t size : {512u * 1024u, 1024u * 1024u, 2u * 1024u * 1024u, 4u * 1024u * 1024u}) {
            CHECK(decodes(CartType::BackupMemory, size, 8));
            CHECK_FALSE(decodes(CartType::BackupMemory, size, 7));
        }
        CHECK_FALSE(decodes(CartType::BackupMemory, 0, 8));
        CHECK_FALSE(decodes(CartType::BackupMemory, 1000, 8));
        CHECK(decodes(CartType::BackupMemory, 0, 7));
        CHECK(decodes(CartType::ROM, 0, 8));
        CHECK_FALSE(decodes(CartType::ROM, 2 * 1024 * 1024, 8));
        CHECK(decodes(CartType::ROM, 2 * 1024 * 1024, 7));
        CHECK_FALSE(decodes(CartType::ROM, 0, 7));
    }

    SECTION("CD Block mode byte other than 0 or 1") {
        // Saturn::LoadState branches on this raw bool
        const uint8_t two = 2;
        std::memcpy(&state->cdblockLLE, &two, 1);
        REQUIRE(EncodeSaveState(*state, payload));
        REQUIRE_FALSE(DecodeSaveState(payload, *decoded));
        const uint8_t one = 1;
        std::memcpy(&state->cdblockLLE, &one, 1);
        REQUIRE(EncodeSaveState(*state, payload));
        REQUIRE(DecodeSaveState(payload, *decoded));
        CHECK(decoded->cdblockLLE);
    }

    SECTION("unknown cartridge type") {
        state->scu.cartType = static_cast<ymir::savestate::SCUSaveState::CartType>(7);
        REQUIRE(EncodeSaveState(*state, payload));
        REQUIRE_FALSE(DecodeSaveState(payload, *decoded));
    }

    SECTION("INTBACK report offset past the report") {
        state->smpc.intback.reportOffset = state->smpc.intback.report.size() + 1;
        REQUIRE(EncodeSaveState(*state, payload));
        REQUIRE_FALSE(DecodeSaveState(payload, *decoded));
    }

    SECTION("INTBACK report longer than SMPC can build is not encoded") {
        state->smpc.intback.report.assign(kMaxSaveStateINTBACKReportSize + 1, 0);
        REQUIRE_FALSE(EncodeSaveState(*state, payload));
    }

    SECTION("bool that is neither 0 nor 1") {
        const uint8_t two = 2;
        std::memcpy(&state->cdblockLLE, &two, 1);
        REQUIRE(EncodeSaveState(*state, payload));
        REQUIRE_FALSE(DecodeSaveState(payload, *decoded));
    }
}

TEST_CASE("Save state with an inconsistent BRI2 header is rejected", "[core][savestate][unit]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    const size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> buf(stateSize);
    REQUIRE(core.SaveState(buf.data(), stateSize));
    uint32_t payloadSize = 0;
    uint32_t compressedSize = 0;
    std::memcpy(&payloadSize, buf.data() + 8, 4);
    std::memcpy(&compressedSize, buf.data() + 12, 4);
    const size_t savedSize = 16 + static_cast<size_t>(compressedSize);

    SECTION("payload size larger than the payload") {
        const uint32_t patched = payloadSize + 1;
        std::memcpy(buf.data() + 8, &patched, 4);
        REQUIRE_FALSE(core.LoadState(buf.data(), savedSize));
    }

    SECTION("payload size beyond any valid state") {
        const uint32_t patched = 0xFFFFFFFF;
        std::memcpy(buf.data() + 8, &patched, 4);
        REQUIRE_FALSE(core.LoadState(buf.data(), savedSize));
    }

    SECTION("compressed size beyond the buffer") {
        const uint32_t patched = compressedSize + 1;
        std::memcpy(buf.data() + 12, &patched, 4);
        REQUIRE_FALSE(core.LoadState(buf.data(), savedSize));
    }

    SECTION("header only") {
        REQUIRE_FALSE(core.LoadState(buf.data(), 16));
    }

    // The core is unharmed and still runs, and the state loads once its header is restored.
    core.RunFrame();
    REQUIRE(core.GetFramebuffer() != nullptr);
    std::memcpy(buf.data() + 8, &payloadSize, 4);
    std::memcpy(buf.data() + 12, &compressedSize, 4);
    REQUIRE(core.LoadState(buf.data(), savedSize));
}

TEST_CASE("Save state with a different cartridge than the inserted one is rejected",
          "[core][savestate][unit][regression]") {
    // SCU::LoadState inserts the state's cartridge, and the core does not compare disc hashes, so a
    // mismatched state would swap the cartridge mid-session and change GetStateSize() under the
    // frontend's rewind and run-ahead buffers.
    auto saveFrom = [](auto&& insertCart) {
        CoreWrapper source;
        REQUIRE(source.Initialize());
        insertCart(*source.GetSaturn());
        std::vector<uint8_t> buf(source.GetStateSize());
        REQUIRE(source.SaveState(buf.data(), buf.size()));
        return buf;
    };
    const auto noCart = [](ymir::Saturn&) {};
    const auto dram8 = [](ymir::Saturn& s) { s.InsertCartridge<ymir::cart::DRAM8MbitCartridge>(); };
    const auto dram32 = [](ymir::Saturn& s) { s.InsertCartridge<ymir::cart::DRAM32MbitCartridge>(); };

    CoreWrapper core;
    REQUIRE(core.Initialize());
    std::vector<uint8_t> buf;
    ymir::cart::CartType expectedType = ymir::cart::CartType::None;

    SECTION("cartridge state into a session without a cartridge") {
        buf = saveFrom(dram32);
    }

    SECTION("state without a cartridge into a cartridge session") {
        dram8(*core.GetSaturn());
        expectedType = ymir::cart::CartType::DRAM8Mbit;
        buf = saveFrom(noCart);
    }

    SECTION("different DRAM cartridge") {
        dram8(*core.GetSaturn());
        expectedType = ymir::cart::CartType::DRAM8Mbit;
        buf = saveFrom(dram32);
    }

    const size_t sizeBefore = core.GetStateSize();
    REQUIRE_FALSE(core.LoadState(buf.data(), buf.size()));
    REQUIRE(core.GetSaturn()->GetCartridge().GetType() == expectedType);
    REQUIRE(core.GetStateSize() == sizeBefore);

    // The core is unharmed and still runs.
    core.RunFrame();
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("cartridge: ROM cartridge session states hold no ROM and keep the inserted one",
          "[core][savestate][unit][cartridge]") {
    // The ROM is the content's dump: a state does not carry it (and SCU::LoadState would read a 2 MiB image through
    // a 4 MiB span).
    CoreWrapper core;
    REQUIRE(core.Initialize());
    const size_t withoutCart = core.GetStateSize();
    auto* rom = core.GetSaturn()->InsertCartridge<ymir::cart::ROMCartridge>();
    std::vector<uint8_t> image(2 * 1024 * 1024);
    for (size_t i = 0; i < image.size(); ++i) {
        image[i] = static_cast<uint8_t>(i * 7 + 3);
    }
    rom->LoadROM(image);
    REQUIRE(core.GetStateSize() == withoutCart);

    std::vector<uint8_t> buf(core.GetStateSize());
    REQUIRE(core.SaveState(buf.data(), buf.size()));
    REQUIRE(core.LoadState(buf.data(), buf.size()));
    auto& cart = core.GetSaturn()->GetCartridge();
    REQUIRE(cart.GetType() == ymir::cart::CartType::ROM);
    CHECK(cart.ReadByte(0x0200'0000 + 0x12345) == image[0x12345]);
    CHECK(cart.ReadByte(0x0200'0000 + 0x1FFFFF) == image[0x1FFFFF]);

    // A version 7 state of a ROM session holds the 2 MiB image; it loads and the inserted ROM stays.
    const auto v7 = RepackState(buf, 7, [](ymir::savestate::SaveState& s) {
        s.scu.cartData.assign(2 * 1024 * 1024, 0xEE);
    });
    REQUIRE(core.LoadState(v7.data(), v7.size()));
    CHECK(core.GetSaturn()->GetCartridge().ReadByte(0x0200'0000 + 0x12345) == image[0x12345]);

    core.RunFrame();
    REQUIRE(core.GetFramebuffer() != nullptr);
}

TEST_CASE("Save state size covers the cartridge image", "[core][savestate][unit]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());

    const size_t withoutCart = core.GetStateSize();
    core.GetSaturn()->InsertCartridge<ymir::cart::DRAM48MbitCartridge>();
    const size_t withCart = core.GetStateSize();
    REQUIRE(withCart > withoutCart + 6 * 1024 * 1024);

    // Stable across a save and a load within the session.
    std::vector<uint8_t> buf(withCart);
    REQUIRE(core.SaveState(buf.data(), buf.size()));
    REQUIRE(core.LoadState(buf.data(), buf.size()));
    REQUIRE(core.GetStateSize() == withCart);
}

// ============================================================
// Software frame path characterization: XBGR->XRGB, overscan crop, rotation
// ============================================================
//
// The expected pixels below are defined from the output side, independently of the bridge's loops:
//   1. Colour: native XBGR 0xAABBGGRR becomes XRGB 0x00RRGGBB (alpha byte dropped).
//   2. Crop: if the frame is wider than cropH+32 and taller than cropV+32 it is cut to (w-cropH) x (h-cropV),
//      starting cropH/2 px from the left and cropV/2 px from the top (integer division); otherwise it is untouched.
//   3. Rotation of the cropped image C (cw x ch): 90 is clockwise, the output is ch wide and cw tall.
//        90:  out(x, y) = C(y, ch-1-x)       180: out(x, y) = C(cw-1-x, ch-1-y)       270: out(x, y) = C(cw-1-y, x)

namespace {

using brimir::test::FramePathCase;

uint32_t ExpectedXRGB(uint32_t xbgr) {
    const uint32_t r = (xbgr >> 0) & 0xFF;
    const uint32_t g = (xbgr >> 8) & 0xFF;
    const uint32_t b = (xbgr >> 16) & 0xFF;
    return (r << 16) | (g << 8) | b;
}

// Checks one case against the plain description above; returns an empty string on success.
std::string CheckFramePathCase(const FramePathCase& c) {
    uint32_t outW = 0, outH = 0;
    const std::vector<uint32_t> out = brimir::test::CpuFramePath(c, &outW, &outH);

    const bool crops = c.w > c.cropH + 32 && c.h > c.cropV + 32;
    const uint32_t cw = crops ? c.w - c.cropH : c.w;
    const uint32_t ch = crops ? c.h - c.cropV : c.h;
    const uint32_t left = crops ? c.cropH / 2 : 0;
    const uint32_t top = crops ? c.cropV / 2 : 0;

    const bool swap = c.rotation == 90 || c.rotation == 270;
    const uint32_t expectW = swap ? ch : cw;
    const uint32_t expectH = swap ? cw : ch;
    if (outW != expectW || outH != expectH) {
        return "size " + std::to_string(outW) + "x" + std::to_string(outH) + ", expected " +
               std::to_string(expectW) + "x" + std::to_string(expectH);
    }
    if (out.size() != static_cast<size_t>(expectW) * expectH) {
        return "pixel count " + std::to_string(out.size());
    }

    for (uint32_t y = 0; y < expectH; ++y) {
        for (uint32_t x = 0; x < expectW; ++x) {
            uint32_t cx = 0, cy = 0;
            switch (c.rotation) {
            case 0:   cx = x;           cy = y;           break;
            case 90:  cx = y;           cy = ch - 1 - x;  break;
            case 180: cx = cw - 1 - x;  cy = ch - 1 - y;  break;
            case 270: cx = cw - 1 - y;  cy = x;           break;
            }
            const uint32_t expected =
                ExpectedXRGB(brimir::test::PatternXBGR(cx + left, cy + top, c.w, c.h));
            if (out[static_cast<size_t>(y) * expectW + x] != expected) {
                char msg[160];
                std::snprintf(msg, sizeof msg, "pixel (%u,%u) = 0x%08X, expected 0x%08X", x, y,
                              out[static_cast<size_t>(y) * expectW + x], expected);
                return msg;
            }
        }
    }
    return {};
}

std::string DescribeFramePathCase(const FramePathCase& c) {
    return std::to_string(c.w) + "x" + std::to_string(c.h) + " crop " + std::to_string(c.cropH) + "," +
           std::to_string(c.cropV) + " rot " + std::to_string(c.rotation);
}

} // namespace

TEST_CASE("Frame path: XBGR to XRGB drops alpha and swaps R and B", "[core][frame-path]") {
    CoreWrapper core;
    const uint32_t frame[4] = {0xFF332211, 0x00FF0000, 0x800000FF, 0xAB00FF00};
    core.TestInjectFrame(frame, 4, 1);

    REQUIRE(core.GetFramebufferWidth() == 4);
    REQUIRE(core.GetFramebufferHeight() == 1);
    REQUIRE(core.GetFramebufferPitch() == 16);
    const uint32_t* out = static_cast<const uint32_t*>(core.GetFramebuffer());
    CHECK(out[0] == 0x00112233);
    CHECK(out[1] == 0x000000FF);
    CHECK(out[2] == 0x00FF0000);
    CHECK(out[3] == 0x0000FF00);
}

TEST_CASE("Frame path: pattern pixels are distinct", "[core][frame-path]") {
    const std::vector<uint32_t> frame = brimir::test::MakePatternFrame(704, 512);
    std::vector<uint32_t> sorted = frame;
    std::sort(sorted.begin(), sorted.end());
    REQUIRE(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end());
    CHECK(std::all_of(frame.begin(), frame.end(), [](uint32_t px) { return (px >> 24) == 0xFF; }));
}

TEST_CASE("Frame path: size and pixels for every size, overscan and rotation", "[core][frame-path]") {
    const auto& cases = brimir::test::FramePathCases();
    REQUIRE(cases.size() == 4 * 5 * 4 * 4);
    for (const FramePathCase& c : cases) {
        const std::string error = CheckFramePathCase(c);
        INFO(DescribeFramePathCase(c));
        INFO(error);
        REQUIRE(error.empty());
    }
}

TEST_CASE("Frame path: non-square crops and the crop guard", "[core][frame-path]") {
    for (const FramePathCase& c : brimir::test::FramePathExtraCases()) {
        const std::string error = CheckFramePathCase(c);
        INFO(DescribeFramePathCase(c));
        INFO(error);
        REQUIRE(error.empty());
    }
}

TEST_CASE("Frame path: pitch is tight and settings apply to the next frame", "[core][frame-path]") {
    CoreWrapper core;
    const std::vector<uint32_t> frame = brimir::test::MakePatternFrame(320, 224);

    core.TestInjectFrame(frame.data(), 320, 224);
    CHECK(core.GetFramebufferWidth() == 320);
    CHECK(core.GetFramebufferPitch() == 320 * 4);

    core.SetRotation(90);
    core.SetOverscanCrop(32, 32);
    CHECK(core.GetFramebufferWidth() == 320); // unchanged until the next frame

    core.TestInjectFrame(frame.data(), 320, 224);
    CHECK(core.GetFramebufferWidth() == 224 - 32);
    CHECK(core.GetFramebufferHeight() == 320 - 32);
    CHECK(core.GetFramebufferPitch() == (224 - 32) * 4);

    core.SetRotation(0);
    core.SetOverscanCrop(0, 0);
    core.TestInjectFrame(frame.data(), 320, 224);
    CHECK(core.GetFramebufferWidth() == 320);
    CHECK(core.GetFramebufferHeight() == 224);
    CHECK(core.GetFramebufferPitch() == 320 * 4);
}
TEST_CASE("Frame path: GPU output keeps the raw frame and skips the CPU transforms", "[core][frame-path]") {
    CoreWrapper core;
    const std::vector<uint32_t> first = brimir::test::MakePatternFrame(320, 224);
    core.TestInjectFrame(first.data(), 320, 224);
    const auto* sw = static_cast<const uint32_t*>(core.GetFramebuffer());
    const std::vector<uint32_t> softwareFrame(sw, sw + 320 * 224);
    CHECK_FALSE(core.IsGpuOutputActive());
    CHECK(core.RawFrame() == nullptr);

    core.SetGpuOutputActive(true);
    CHECK(core.IsGpuOutputActive());
    CHECK(core.RawFrame() == nullptr); // nothing captured yet
    core.SetRotation(90);
    core.SetOverscanCrop(32, 16);
    const std::vector<uint32_t> second = brimir::test::MakePatternFrame(352, 240);
    core.TestInjectFrame(second.data(), 352, 240);

    REQUIRE(core.RawFrame() != nullptr);
    CHECK(core.RawFrameWidth() == 352);
    CHECK(core.RawFrameHeight() == 240);
    CHECK(std::equal(second.begin(), second.end(), core.RawFrame())); // native XBGR, untouched
    CHECK(core.RawFrameSettings().cropH == 32);
    CHECK(core.RawFrameSettings().cropV == 16);
    CHECK(core.RawFrameSettings().rotation == 90);

    // The software output is neither converted nor cropped nor rotated while the GPU output is active.
    CHECK(core.GetFramebufferWidth() == 320);
    CHECK(core.GetFramebufferHeight() == 224);
    CHECK(core.GetFramebufferPitch() == 320 * 4);
    sw = static_cast<const uint32_t*>(core.GetFramebuffer());
    CHECK(std::equal(softwareFrame.begin(), softwareFrame.end(), sw));

    // Like the software path, settings changed after a frame apply to the next one.
    core.SetRotation(180);
    CHECK(core.RawFrameSettings().rotation == 90);

    core.SetGpuOutputActive(false);
    CHECK(core.RawFrame() == nullptr);
    core.TestInjectFrame(second.data(), 352, 240);
    CHECK(core.GetFramebufferWidth() == 352 - 32);
    CHECK(core.GetFramebufferHeight() == 240 - 16);
}

// ============================================================
// RTC mode
// ============================================================

namespace {

int64_t HostEpochSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// A temporary content folder: saves/, system/ and an audio CD image (one silent WAV track behind a CUE sheet), which
// LoadGame accepts as a disc. Removed on destruction.
struct RtcContent {
    std::filesystem::path root;
    std::filesystem::path saves;
    std::filesystem::path system;
    std::filesystem::path cue;

    explicit RtcContent(const char* name) {
        // A unique folder per instance, so test runs in parallel (or a folder left by a crashed run) do not collide
        root = std::filesystem::temp_directory_path() / (std::string(name) + "_" + std::to_string(std::random_device{}()));
        std::filesystem::remove_all(root);
        saves = root / "saves";
        system = root / "system";
        std::filesystem::create_directories(saves);
        std::filesystem::create_directories(system);
        cue = root / "audio.cue";
        WriteAudioDisc(cue, "track.wav");
    }

    // An audio CD image: a CUE sheet naming one silent WAV track (trackName, next to the sheet; UTF-8 in the sheet)
    static void WriteAudioDisc(const std::filesystem::path& cuePath, const std::filesystem::path& trackName) {
        const uint32_t dataSize = 2352 * 75; // one second of CD audio
        {
            std::ofstream wav(cuePath.parent_path() / trackName, std::ios::binary);
            const auto u32 = [&](uint32_t v) { wav.write(reinterpret_cast<const char*>(&v), 4); };
            const auto u16 = [&](uint16_t v) { wav.write(reinterpret_cast<const char*>(&v), 2); };
            wav.write("RIFF", 4);
            u32(36 + dataSize);
            wav.write("WAVEfmt ", 8);
            u32(16);
            u16(1);
            u16(2);
            u32(44100);
            u32(44100 * 4);
            u16(4);
            u16(16);
            wav.write("data", 4);
            u32(dataSize);
            const std::vector<char> silence(dataSize, 0);
            wav.write(silence.data(), silence.size());
        }
        const std::u8string track = trackName.u8string();
        std::ofstream(cuePath, std::ios::binary) << "FILE \"" << std::string(track.begin(), track.end())
                                                 << "\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n";
    }
    ~RtcContent() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    bool Load(CoreWrapper& core) const {
        return core.LoadGame(cue.string().c_str(), saves.string().c_str(), system.string().c_str());
    }

    std::filesystem::path RtcFile() const { return system / "brimir_saturn_rtc_us_eu.smpc"; }
};

std::filesystem::path UsBiosFixture() {
    return brimir::test::FixturesDir() / "mpr-17933.bin";
}

ymir::smpc::PersistentSMPCData PersistentData(CoreWrapper& core) {
    ymir::smpc::PersistentSMPCData data{};
    core.GetSaturn()->SMPC.SavePersistentData(data);
    return data;
}

// The RTC file layout: version, 3 reserved bytes, SMEM[4], STE, offset (int64 LE), timestamp (int64 LE).
void WriteRtcFile(const std::filesystem::path& path, uint8_t ste, int64_t offset, int64_t timestamp) {
    std::ofstream out(path, std::ios::binary);
    const char header[9] = {1, 0, 0, 0, 0, 0, 0, 0, static_cast<char>(ste)};
    out.write(header, sizeof(header));
    out.write(reinterpret_cast<const char*>(&offset), 8);
    out.write(reinterpret_cast<const char*>(&timestamp), 8);
}

int64_t RtcFileTimestamp(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<char> bytes(25);
    in.read(bytes.data(), bytes.size());
    REQUIRE(in);
    int64_t timestamp = 0;
    std::memcpy(&timestamp, bytes.data() + 17, 8);
    return timestamp;
}

} // namespace

TEST_CASE("rtc: virtual mode seeds from host time once and persists", "[core][rtc]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    RtcContent content("brimir_rtc_virtual_test");
    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
    core.SetRTCMode(RTCMode::Virtual);
    REQUIRE(content.Load(core));

    ymir::Saturn& saturn = *core.GetSaturn();
    CHECK(*saturn.configuration.rtc.mode == ymir::core::config::rtc::Mode::Virtual);
    CHECK(saturn.configuration.rtc.virtHardResetStrategy == ymir::core::config::rtc::HardResetStrategy::Preserve);

    // No RTC file: the virtual clock starts at the host's local time.
    const auto seeded = PersistentData(core);
    CHECK(std::llabs(seeded.rtc.timestamp - HostEpochSeconds()) <= 120);

    // A date far from the host's (2001-09-09), then 600 frames (10 s of emulated time) and unload: the file keeps the
    // virtual clock where emulation left it.
    constexpr int64_t kStart = 1000000000;
    auto data = seeded;
    data.rtc.timestamp = kStart;
    saturn.SMPC.LoadPersistentData(data);
    for (int i = 0; i < 600; ++i) {
        core.RunFrame();
    }
    core.UnloadGame();
    REQUIRE(std::filesystem::exists(content.RtcFile()));
    const int64_t saved = RtcFileTimestamp(content.RtcFile());
    CHECK(saved >= kStart + 9);
    CHECK(saved <= kStart + 11);

    // Reloading continues from the file, not from the host's time.
    REQUIRE(content.Load(core));
    CHECK(PersistentData(core).rtc.timestamp == saved);
    const util::datetime::DateTime guest = saturn.SMPC.GetRTC().GetDateTime();
    CHECK(guest.year == 2001);
}

TEST_CASE("rtc: the clock is persisted only under the loaded BIOS region", "[core][rtc]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // The frontend's Restart Content then exit: load, reset, unload, deinit (Shutdown, then the destructor).
    RtcContent content("brimir_rtc_region_test");
    {
        CoreWrapper core;
        REQUIRE(core.Initialize());
        REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
        core.SetRTCMode(RTCMode::Virtual);
        REQUIRE(content.Load(core));
        for (int i = 0; i < 60; ++i) {
            core.RunFrame();
        }
        core.Reset();
        for (int i = 0; i < 60; ++i) {
            core.RunFrame();
        }
        core.UnloadGame();
        core.Shutdown();
    }
    std::vector<std::string> files;
    for (const auto& entry : std::filesystem::directory_iterator(content.system)) {
        files.push_back(entry.path().filename().string());
    }
    CHECK(files == std::vector<std::string>{"brimir_saturn_rtc_us_eu.smpc"});
}

TEST_CASE("rtc: virtual mode starts an existing host-mode RTC file at the date it showed", "[core][rtc]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // A file written in Host mode holds the user's offset to the host clock and no virtual timestamp: 0 (older
    // versions) or Ymir's default date.
    const int64_t stored = GENERATE(int64_t{0}, util::datetime::to_timestamp(util::datetime::kDefaultDateTime));
    INFO("stored timestamp " << stored);
    RtcContent content("brimir_rtc_hostfile_test");
    constexpr int64_t kOffset = -3600 * 24 * 365;
    WriteRtcFile(content.RtcFile(), 1, kOffset, stored);
    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
    core.SetRTCMode(RTCMode::Virtual);
    REQUIRE(content.Load(core));
    const auto data = PersistentData(core);
    CHECK(data.STE);
    CHECK(data.rtc.offset == kOffset);
    CHECK(std::llabs(data.rtc.timestamp - (HostEpochSeconds() + kOffset)) <= 120);
}

TEST_CASE("rtc: host mode follows host clock", "[core][rtc]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    RtcContent content("brimir_rtc_host_test");
    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
    core.SetRTCMode(RTCMode::Host);
    REQUIRE(content.Load(core));

    ymir::Saturn& saturn = *core.GetSaturn();
    CHECK(*saturn.configuration.rtc.mode == ymir::core::config::rtc::Mode::Host);
    // Today's behaviour: the virtual timestamp keeps Ymir's default (not seeded), the guest reads the host clock
    // (offset 0 without a file).
    CHECK(PersistentData(core).rtc.timestamp == util::datetime::to_timestamp(util::datetime::kDefaultDateTime));
    const util::datetime::DateTime guest = saturn.SMPC.GetRTC().GetDateTime();
    CHECK(std::llabs(util::datetime::to_timestamp(guest) - HostEpochSeconds()) <= 2 + 3600);
    for (int i = 0; i < 60; ++i) {
        core.RunFrame();
    }
    const util::datetime::DateTime later = saturn.SMPC.GetRTC().GetDateTime();
    CHECK(std::llabs(util::datetime::to_timestamp(later) - HostEpochSeconds()) <= 2 + 3600);
}

TEST_CASE("rtc: a first boot in virtual mode is configured (no BIOS setup screen)", "[core][rtc]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    SECTION("virtual, no RTC file: clock set (STE), default settings (SMEM zero: English)") {
        RtcContent content("brimir_rtc_firstboot_virtual");
        CoreWrapper core;
        REQUIRE(core.Initialize());
        REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
        core.SetRTCMode(RTCMode::Virtual);
        REQUIRE(content.Load(core));
        const auto data = PersistentData(core);
        CHECK(data.STE);
        CHECK(data.SMEM == std::array<uint8_t, 4>{0, 0, 0, 0});
        core.UnloadGame(); // persisted for the next session
        REQUIRE(std::filesystem::exists(content.RtcFile()));
    }
    SECTION("virtual, existing RTC file: read unchanged") {
        RtcContent content("brimir_rtc_firstboot_existing");
        WriteRtcFile(content.RtcFile(), 0, 0, 1000000000);
        CoreWrapper core;
        REQUIRE(core.Initialize());
        REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
        core.SetRTCMode(RTCMode::Virtual);
        REQUIRE(content.Load(core));
        CHECK_FALSE(PersistentData(core).STE);
    }
    SECTION("host, no RTC file: as before (the BIOS asks)") {
        RtcContent content("brimir_rtc_firstboot_host");
        CoreWrapper core;
        REQUIRE(core.Initialize());
        REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
        core.SetRTCMode(RTCMode::Host);
        REQUIRE(content.Load(core));
        CHECK_FALSE(PersistentData(core).STE);
    }
}

TEST_CASE("rtc: the RTC mode defaults to virtual", "[core][rtc]") {
    CoreWrapper core;
    CHECK(core.GetRTCMode() == RTCMode::Virtual);
    REQUIRE(core.Initialize());
    CHECK(*core.GetSaturn()->configuration.rtc.mode == ymir::core::config::rtc::Mode::Virtual);
    CHECK(std::llabs(PersistentData(core).rtc.timestamp - HostEpochSeconds()) <= 120);
}

TEST_CASE("rtc: a v0.6.x (host-mode) state keeps the virtual clock", "[core][rtc][savestate]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // Brimir 0.6.x ran the RTC in Host mode, whose virtual timestamp never advances: its states (version 5) hold 0
    // (from an older RTC file) or Ymir's default date.
    const int64_t stored = GENERATE(int64_t{0}, util::datetime::to_timestamp(util::datetime::kDefaultDateTime));
    INFO("stored timestamp " << stored);
    RtcContent content("brimir_rtc_oldstate_test");
    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
    core.SetRTCMode(RTCMode::Virtual);
    REQUIRE(content.Load(core));
    for (int i = 0; i < 30; ++i) {
        core.RunFrame();
    }
    const size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> saved(stateSize);
    REQUIRE(core.SaveState(saved.data(), stateSize));
    const auto patch = [&](ymir::savestate::SaveState& s) { s.smpc.rtcTimestamp = stored; };

    SECTION("version 5 state") {
        const auto v5 = RepackState(saved, 5, patch);
        REQUIRE(core.LoadState(v5.data(), v5.size()));
    }
    SECTION("current version with a host-mode timestamp") {
        const auto current = RepackState(saved, CoreWrapper::kSaveStateVersion, patch);
        REQUIRE(core.LoadState(current.data(), current.size()));
    }
    CHECK(std::llabs(PersistentData(core).rtc.timestamp - HostEpochSeconds()) <= 120);
    core.UnloadGame();
    REQUIRE(std::filesystem::exists(content.RtcFile()));
    CHECK(std::llabs(RtcFileTimestamp(content.RtcFile()) - HostEpochSeconds()) <= 120);
}

TEST_CASE("rtc: a v0.6.x state keeps the clock running from its own uptime", "[core][rtc][savestate]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // The RTC advances by the emulated time between its last sync and the scheduler's count, which the load restores:
    // the kept clock must count from the state's uptime, whether it is below the session's last sync (an unsigned
    // wrap: thousands of years) or above it (a jump by the difference).
    const int64_t hostMode = util::datetime::to_timestamp(util::datetime::kDefaultDateTime);
    RtcContent content("brimir_rtc_olduptime_test");
    const auto start = [&](CoreWrapper& core) {
        REQUIRE(core.Initialize());
        REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
        core.SetRTCMode(RTCMode::Virtual);
        REQUIRE(content.Load(core));
    };
    const auto runFrames = [](CoreWrapper& core, int n) {
        for (int i = 0; i < n; ++i) {
            core.RunFrame();
        }
    };
    uint64_t uptime = 0; // scheduler count of the last state saved
    const auto saveV5 = [&](CoreWrapper& core) {
        std::vector<uint8_t> saved(core.GetStateSize());
        REQUIRE(core.SaveState(saved.data(), saved.size()));
        return RepackState(saved, 5, [&](ymir::savestate::SaveState& s) {
            s.smpc.rtcTimestamp = hostMode;
            uptime = s.scheduler.currCount;
        });
    };
    CoreWrapper core;
    start(core);
    runFrames(core, 30);
    const auto early = saveV5(core); // 0.5 s of uptime
    const uint64_t earlyUptime = uptime;
    runFrames(core, 900);
    const auto late = saveV5(core); // 15.5 s of uptime
    const uint64_t lateUptime = uptime;

    // The session's clock now, and after the load plus kFrames frames (10 s)
    constexpr int kFrames = 600;
    const auto check = [&](CoreWrapper& session, int64_t begin) {
        runFrames(session, kFrames);
        session.GetSaturn()->SMPC.SyncVirtualRTC();
        CHECK(std::llabs(PersistentData(session).rtc.timestamp - (begin + 10)) <= 2);
        const auto guest = util::datetime::to_timestamp(session.GetSaturn()->SMPC.GetRTC().GetDateTime());
        CHECK(std::llabs(guest - (begin + 10)) <= 2);
        session.UnloadGame();
        CHECK(std::llabs(RtcFileTimestamp(content.RtcFile()) - (begin + 10)) <= 2);
    };
    const auto sessionNow = [](CoreWrapper& session) {
        session.GetSaturn()->SMPC.SyncVirtualRTC();
        return PersistentData(session).rtc.timestamp;
    };

    SECTION("uptime below the session's last RTC sync") {
        const int64_t begin = sessionNow(core);
        saveV5(core);
        REQUIRE(earlyUptime < uptime);
        REQUIRE(core.LoadState(early.data(), early.size()));
        check(core, begin);
    }
    SECTION("uptime above the session's") {
        // A fresh core: a reloaded one keeps its scheduler count, so its uptime would not start again
        core.UnloadGame();
        CoreWrapper fresh;
        start(fresh);
        runFrames(fresh, 30);
        const int64_t begin = sessionNow(fresh);
        saveV5(fresh);
        REQUIRE(lateUptime > uptime);
        REQUIRE(fresh.LoadState(late.data(), late.size()));
        check(fresh, begin);
    }
}

TEST_CASE("rtc: a virtual-mode state restores its own clock", "[core][rtc][savestate]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    RtcContent content("brimir_rtc_virtualstate_test");
    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
    core.SetRTCMode(RTCMode::Virtual);
    REQUIRE(content.Load(core));
    constexpr int64_t kStart = 1000000000;
    auto data = PersistentData(core);
    data.rtc.timestamp = kStart;
    core.GetSaturn()->SMPC.LoadPersistentData(data);
    const size_t stateSize = core.GetStateSize();
    std::vector<uint8_t> saved(stateSize);
    REQUIRE(core.SaveState(saved.data(), stateSize));
    data.rtc.timestamp = kStart + 86400;
    core.GetSaturn()->SMPC.LoadPersistentData(data);
    REQUIRE(core.LoadState(saved.data(), saved.size()));
    CHECK(PersistentData(core).rtc.timestamp == kStart);
}

// ============================================================
// BIOS settings (SMPC SMEM and STE) in save states
// ============================================================

namespace {

using Smem = std::array<uint8_t, 4>;

// Two sets of BIOS settings (SMEM holds the language, sound mode and the like; STE says they were set)
constexpr Smem kSettingsA{0x03, 0x11, 0x22, 0x33};
constexpr Smem kSettingsB{0x01, 0x44, 0x55, 0x66};
constexpr Smem kSettingsC{0x05, 0x77, 0x88, 0x99};

std::filesystem::path JpBiosFixture() {
    return brimir::test::FixturesDir() / "Sega Saturn BIOS v1.01 (JAP).bin";
}

// An RTC file (layout above) with these settings and a virtual clock (default 2001-09-09)
void WriteRtcSettingsFile(const std::filesystem::path& path, const Smem& smem, uint8_t ste,
                          int64_t timestamp = 1000000000) {
    std::ofstream out(path, std::ios::binary);
    const char header[4] = {1, 0, 0, 0};
    out.write(header, sizeof(header));
    out.write(reinterpret_cast<const char*>(smem.data()), smem.size());
    out.put(static_cast<char>(ste));
    const int64_t offset = 0;
    out.write(reinterpret_cast<const char*>(&offset), 8);
    out.write(reinterpret_cast<const char*>(&timestamp), 8);
}

std::vector<uint8_t> FileBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct RtcFileSettings {
    Smem smem;
    bool ste;
};

RtcFileSettings ReadRtcFileSettings(const std::filesystem::path& path) {
    const auto bytes = FileBytes(path);
    REQUIRE(bytes.size() == 25);
    RtcFileSettings settings{};
    std::memcpy(settings.smem.data(), bytes.data() + 4, 4);
    REQUIRE(bytes[8] <= 1);
    settings.ste = bytes[8] != 0;
    return settings;
}

constexpr uint32_t kSMPCIREG0 = 0x010'0001;
constexpr uint32_t kSMPCCOMREG = 0x010'001F;
constexpr uint32_t kSMPCOREG0 = 0x010'0021;
constexpr uint32_t kSMPCSF = 0x010'0063;

// A command issued by the guest as the BIOS does: IREGs, SF set, COMREG; then the system runs until SMPC clears SF.
void GuestSMPCCommand(ymir::Saturn& saturn, std::initializer_list<uint8_t> iregs, uint8_t command) {
    uint32_t address = kSMPCIREG0;
    for (const uint8_t value : iregs) {
        saturn.mainBus.Write<uint8_t>(address, value);
        address += 2;
    }
    saturn.mainBus.Write<uint8_t>(kSMPCSF, 1);
    saturn.mainBus.Write<uint8_t>(kSMPCCOMREG, command);
    uint64_t cycles = 0;
    while ((saturn.mainBus.Peek<uint8_t>(kSMPCSF) & 1) != 0 && cycles < 200000) {
        cycles += saturn.StepMasterSH2();
    }
    REQUIRE((saturn.mainBus.Peek<uint8_t>(kSMPCSF) & 1) == 0);
}

// What the guest reads of the settings: INTBACK's SMPC status (OREG0 bit 7 = STE, OREG12-15 = SMEM)
RtcFileSettings GuestReadSettings(ymir::Saturn& saturn) {
    GuestSMPCCommand(saturn, {0x01, 0x00, 0xF0}, 0x10);
    RtcFileSettings read{};
    read.ste = (saturn.mainBus.Peek<uint8_t>(kSMPCOREG0) & 0x80) != 0;
    for (uint32_t i = 0; i < 4; ++i) {
        read.smem[i] = saturn.mainBus.Peek<uint8_t>(kSMPCOREG0 + 2 * (12 + i));
    }
    return read;
}

void GuestSETSMEM(ymir::Saturn& saturn, const Smem& smem) {
    GuestSMPCCommand(saturn, {smem[0], smem[1], smem[2], smem[3]}, 0x17);
}

// SETTIME 2002-03-04 05:06:07 (BCD year, weekday/month, day, hour, minute, second)
void GuestSETTIME(ymir::Saturn& saturn) {
    GuestSMPCCommand(saturn, {0x20, 0x02, 0x13, 0x04, 0x05, 0x06, 0x07}, 0x16);
}

// A session with the US BIOS whose RTC file holds the given settings
struct SettingsSession {
    RtcContent content;
    CoreWrapper core;

    SettingsSession(const char* name, const Smem& smem, uint8_t ste, int64_t timestamp = 1000000000) : content(name) {
        WriteRtcSettingsFile(content.RtcFile(), smem, ste, timestamp);
        REQUIRE(core.Initialize());
        REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
        core.SetRTCMode(RTCMode::Virtual);
        REQUIRE(content.Load(core));
    }

    std::vector<uint8_t> Save() {
        std::vector<uint8_t> saved(core.GetStateSize());
        REQUIRE(core.SaveState(saved.data(), saved.size()));
        return saved;
    }
};

} // namespace

TEST_CASE("smpc settings: state carries SMEM and STE", "[core][rtc][savestate][smpc]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // Saved in a session with settings A, loaded into a fresh session with settings B: the guest reads A.
    std::vector<uint8_t> saved;
    {
        SettingsSession a("brimir_smpc_settings_carry_a", kSettingsA, 1);
        for (int i = 0; i < 10; ++i) {
            a.core.RunFrame();
        }
        saved = a.Save();
    }
    SettingsSession b("brimir_smpc_settings_carry_b", kSettingsB, 0);
    REQUIRE(PersistentData(b.core).SMEM == kSettingsB);
    REQUIRE(b.core.LoadState(saved.data(), saved.size()));
    const auto data = PersistentData(b.core);
    CHECK(data.SMEM == kSettingsA);
    CHECK(data.STE);
    const auto read = GuestReadSettings(*b.core.GetSaturn());
    CHECK(read.smem == kSettingsA);
    CHECK(read.ste);
    // A state saved after the load carries them again (rewind, run-ahead)
    const auto again = b.Save();
    CHECK(b.core.LoadState(again.data(), again.size()));
    CHECK(PersistentData(b.core).SMEM == kSettingsA);
}

TEST_CASE("smpc settings: state load does not overwrite the saved settings", "[core][rtc][savestate][smpc]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    SECTION("state of the same BIOS") {
        std::vector<uint8_t> saved;
        {
            SettingsSession a("brimir_smpc_settings_keep_a", kSettingsA, 1);
            saved = a.Save();
        }
        // b's file holds a clock 30 days after a's, so the persisted clock tells which one the session ran on
        constexpr int64_t kStateClock = 1000000000;
        constexpr int64_t kSessionClock = kStateClock + 30 * 86400;
        SettingsSession b("brimir_smpc_settings_keep_b", kSettingsB, 1, kSessionClock);
        REQUIRE(b.core.LoadState(saved.data(), saved.size()));
        for (int i = 0; i < 30; ++i) {
            b.core.RunFrame();
        }
        REQUIRE(PersistentData(b.core).SMEM == kSettingsA);
        b.core.UnloadGame();
        const auto file = ReadRtcFileSettings(b.content.RtcFile());
        CHECK(file.smem == kSettingsB);
        CHECK(file.ste);
        // The clock is still persisted from the session (0.7.0 behaviour): the state's, run on by 30 frames (0.5 s)
        CHECK(std::llabs(RtcFileTimestamp(b.content.RtcFile()) - kStateClock) <= 2);
        // The next session starts with the user's settings
        REQUIRE(b.content.Load(b.core));
        CHECK(PersistentData(b.core).SMEM == kSettingsB);
    }
    SECTION("state from a Japanese BIOS session in a US/EU BIOS session") {
        if (!std::filesystem::exists(JpBiosFixture())) {
            SKIP("JP BIOS fixture missing");
        }
        RtcContent content("brimir_smpc_settings_region");
        const auto jpFile = content.system / "brimir_saturn_rtc_jp.smpc";
        WriteRtcSettingsFile(jpFile, kSettingsA, 1);
        WriteRtcSettingsFile(content.RtcFile(), kSettingsB, 1);
        std::vector<uint8_t> saved;
        {
            CoreWrapper jp;
            REQUIRE(jp.Initialize());
            REQUIRE(jp.LoadIPLFromFile(JpBiosFixture().string().c_str()));
            jp.SetRTCMode(RTCMode::Virtual);
            REQUIRE(content.Load(jp));
            REQUIRE(PersistentData(jp).SMEM == kSettingsA);
            saved.resize(jp.GetStateSize());
            REQUIRE(jp.SaveState(saved.data(), saved.size()));
            jp.UnloadGame();
        }
        const auto jpBytes = FileBytes(jpFile);
        CoreWrapper us;
        REQUIRE(us.Initialize());
        REQUIRE(us.LoadIPLFromFile(UsBiosFixture().string().c_str()));
        us.SetRTCMode(RTCMode::Virtual);
        REQUIRE(content.Load(us));
        REQUIRE(us.LoadState(saved.data(), saved.size()));
        CHECK(PersistentData(us).SMEM == kSettingsA);
        us.UnloadGame();
        CHECK(ReadRtcFileSettings(content.RtcFile()).smem == kSettingsB);
        CHECK(FileBytes(jpFile) == jpBytes);
    }
}

TEST_CASE("smpc settings: a first boot writes the settings file at unload", "[core][rtc][smpc]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // No RTC file: the session's settings (and, in virtual mode, its clock) reach a new file when it unloads
    const RTCMode mode = GENERATE(RTCMode::Virtual, RTCMode::Host);
    const bool virtualMode = mode == RTCMode::Virtual;
    INFO((virtualMode ? "virtual" : "host"));
    RtcContent content(virtualMode ? "brimir_smpc_settings_firstboot_virtual" : "brimir_smpc_settings_firstboot_host");
    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
    core.SetRTCMode(mode);
    REQUIRE(content.Load(core));
    for (int i = 0; i < 30; ++i) {
        core.RunFrame();
    }
    CHECK_FALSE(std::filesystem::exists(content.RtcFile()));
    core.UnloadGame();
    REQUIRE(std::filesystem::exists(content.RtcFile()));
    const auto file = ReadRtcFileSettings(content.RtcFile());
    CHECK(file.smem == Smem{0, 0, 0, 0});
    CHECK(file.ste == virtualMode); // virtual: configured (no BIOS setup screen); host: the BIOS asks, as before
    if (virtualMode) {
        CHECK(std::llabs(RtcFileTimestamp(content.RtcFile()) - HostEpochSeconds()) <= 120);
    }
    // The next session reads the file back
    REQUIRE(content.Load(core));
    CHECK(PersistentData(core).SMEM == Smem{0, 0, 0, 0});
    CHECK(PersistentData(core).STE == virtualMode);
}

TEST_CASE("smpc settings: guest SETSMEM updates the file", "[core][rtc][savestate][smpc]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    SettingsSession s("brimir_smpc_settings_setsmem", kSettingsB, 0);
    ymir::Saturn& saturn = *s.core.GetSaturn();
    SECTION("without a state load") {
        GuestSETSMEM(saturn, kSettingsC);
        // SETSMEM persists at once
        auto file = ReadRtcFileSettings(s.content.RtcFile());
        CHECK(file.smem == kSettingsC);
        CHECK(file.ste);
        s.core.UnloadGame();
        file = ReadRtcFileSettings(s.content.RtcFile());
        CHECK(file.smem == kSettingsC);
        CHECK(file.ste);
    }
    SECTION("after a state with other settings was loaded") {
        // A state with settings A applies them for the session
        auto data = PersistentData(s.core);
        data.SMEM = kSettingsA;
        data.STE = true;
        saturn.SMPC.LoadPersistentData(data);
        const auto saved = s.Save();
        data.SMEM = kSettingsB;
        data.STE = false;
        saturn.SMPC.LoadPersistentData(data);
        REQUIRE(s.core.LoadState(saved.data(), saved.size()));
        REQUIRE(PersistentData(s.core).SMEM == kSettingsA);

        // A guest SETTIME persists the clock, not the state's settings
        GuestSETTIME(saturn);
        auto file = ReadRtcFileSettings(s.content.RtcFile());
        CHECK(file.smem == kSettingsB);
        CHECK_FALSE(file.ste);
        const auto clock = util::datetime::to_timestamp(saturn.SMPC.GetRTC().GetDateTime());
        CHECK(std::llabs(RtcFileTimestamp(s.content.RtcFile()) - clock) <= 2);

        SECTION("SETSMEM with new settings") {
            GuestSETSMEM(saturn, kSettingsC);
            CHECK(PersistentData(s.core).SMEM == kSettingsC);
            s.core.UnloadGame();
            file = ReadRtcFileSettings(s.content.RtcFile());
            CHECK(file.smem == kSettingsC);
            CHECK(file.ste);
        }
        SECTION("SETSMEM with the state's settings (the guest chose them)") {
            GuestSETSMEM(saturn, kSettingsA);
            s.core.UnloadGame();
            file = ReadRtcFileSettings(s.content.RtcFile());
            CHECK(file.smem == kSettingsA);
            CHECK(file.ste);
        }
        SECTION("then another state load: the guest's settings stay in the file") {
            GuestSETSMEM(saturn, kSettingsC);
            REQUIRE(s.core.LoadState(saved.data(), saved.size()));
            CHECK(PersistentData(s.core).SMEM == kSettingsA);
            s.core.UnloadGame();
            CHECK(ReadRtcFileSettings(s.content.RtcFile()).smem == kSettingsC);
        }
    }
}

TEST_CASE("smpc settings: v4-v11 states keep the session's settings", "[core][rtc][savestate][smpc]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    SettingsSession s("brimir_smpc_settings_old", kSettingsB, 0);
    ymir::Saturn& saturn = *s.core.GetSaturn();
    auto data = PersistentData(s.core);
    data.SMEM = kSettingsA;
    data.STE = true;
    saturn.SMPC.LoadPersistentData(data);
    const auto saved = s.Save();
    data.SMEM = kSettingsC;
    data.STE = false;
    saturn.SMPC.LoadPersistentData(data);
    for (const uint32_t version : {4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u}) {
        CAPTURE(version);
        const auto old = RepackStateAs(saved, version);
        REQUIRE(s.core.LoadState(old.data(), old.size()));
        const auto loaded = PersistentData(s.core);
        CHECK(loaded.SMEM == kSettingsC);
        CHECK_FALSE(loaded.STE);
    }
    // Control: the current version applies the state's
    REQUIRE(s.core.LoadState(saved.data(), saved.size()));
    CHECK(PersistentData(s.core).SMEM == kSettingsA);
    CHECK(PersistentData(s.core).STE);
    s.core.UnloadGame();
    CHECK(ReadRtcFileSettings(s.content.RtcFile()).smem == kSettingsB);
}

// ============================================================
// Cartridges
// ============================================================

namespace {

std::filesystem::path Fixture(const char* name) {
    return brimir::test::FixturesDir() / name;
}

std::vector<uint8_t> ReadAllBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A core with the US BIOS and the given cartridge choice; the content is the audio CD of RtcContent.
struct CartSession {
    RtcContent content;
    CoreWrapper core;

    CartSession(const char* name, CartridgeChoice choice, const char* productNumber = "")
        : content(name) {
        REQUIRE(core.Initialize());
        REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
        core.SetCartridgeOverride(choice);
        core.TestSetProductNumber(productNumber);
    }

    bool Load() { return content.Load(core); }
    ymir::cart::CartType Type() { return core.GetSaturn()->GetCartridge().GetType(); }
};

} // namespace

TEST_CASE("cartridge: auto inserts KoF95 rom when dump present", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture()) || !std::filesystem::exists(Fixture("mpr-18811-mx.ic1"))) {
        SKIP("BIOS or KoF95 ROM fixture missing");
    }
    // T-3101G: The King of Fighters '95 (Japan) in the game database
    CartSession s("brimir_cart_kof95", CartridgeChoice::Auto, "T-3101G");
    std::filesystem::copy_file(Fixture("mpr-18811-mx.ic1"), s.content.system / "mpr-18811-mx.ic1");
    REQUIRE(s.Load());
    REQUIRE(s.Type() == ymir::cart::CartType::ROM);
    CHECK(s.core.GetLastCartridgeMessage().empty());
    CHECK(s.core.GetCartridgeDescription().find("unrecognised") == std::string::npos);

    const auto rom = ReadAllBytes(Fixture("mpr-18811-mx.ic1"));
    REQUIRE(rom.size() == 2 * 1024 * 1024);
    auto& cart = s.core.GetSaturn()->GetCartridge();
    for (const uint32_t offset : {0u, 1u, 0x1000u, 0x1FFFFEu, 0x1FFFFFu}) {
        CAPTURE(offset);
        CHECK(cart.ReadByte(0x0200'0000 + offset) == rom[offset]);
    }
    CHECK(cart.ReadWord(0x0200'0000) == ((rom[0] << 8) | rom[1])); // the dump is in bus (big-endian) order

    s.core.RunFrame();
    REQUIRE(s.core.GetFramebuffer() != nullptr);
}

TEST_CASE("cartridge: the Ultraman rom loads from its dump", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture()) || !std::filesystem::exists(Fixture("mpr-19367-mx.ic1"))) {
        SKIP("BIOS or Ultraman ROM fixture missing");
    }
    SECTION("auto, from the game database") {
        CartSession s("brimir_cart_ultraman_auto", CartridgeChoice::Auto, "T-13308G");
        std::filesystem::copy_file(Fixture("mpr-19367-mx.ic1"), s.content.system / "mpr-19367-mx.ic1");
        REQUIRE(s.Load());
        REQUIRE(s.Type() == ymir::cart::CartType::ROM);
        CHECK(s.core.GetLastCartridgeMessage().empty());
        CHECK(s.core.GetCartridgeDescription().find("unrecognised") == std::string::npos);
    }
    SECTION("override, for a game without a cartridge") {
        CartSession s("brimir_cart_ultraman_override", CartridgeChoice::ROM_Ultraman);
        std::filesystem::copy_file(Fixture("mpr-19367-mx.ic1"), s.content.system / "mpr-19367-mx.ic1");
        REQUIRE(s.Load());
        REQUIRE(s.Type() == ymir::cart::CartType::ROM);
        const auto rom = ReadAllBytes(Fixture("mpr-19367-mx.ic1"));
        CHECK(s.core.GetSaturn()->GetCartridge().ReadByte(0x0200'0000 + 0x4321) == rom[0x4321]);
    }
}

TEST_CASE("cartridge: missing rom dump starts without cart", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    CartSession s("brimir_cart_missing", CartridgeChoice::Auto, "T-3101G");
    REQUIRE(s.Load());
    CHECK(s.Type() == ymir::cart::CartType::None);
    const std::string& message = s.core.GetLastCartridgeMessage();
    CHECK(message.find("mpr-18811-mx.ic1") != std::string::npos);
    CHECK(message.find("without the cartridge") != std::string::npos);
    CHECK(s.core.GetCartridgeDescription() == "none");

    s.core.RunFrame();
    REQUIRE(s.core.GetFramebuffer() != nullptr);

    // The next load with the dump in place clears the message.
    s.core.UnloadGame();
    if (std::filesystem::exists(Fixture("mpr-18811-mx.ic1"))) {
        std::filesystem::copy_file(Fixture("mpr-18811-mx.ic1"), s.content.system / "mpr-18811-mx.ic1");
        REQUIRE(s.Load());
        CHECK(s.Type() == ymir::cart::CartType::ROM);
        CHECK(s.core.GetLastCartridgeMessage().empty());
    }
}

TEST_CASE("cartridge: wrong-size rom dump rejected", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    SECTION("wrong size") {
        CartSession s("brimir_cart_wrong_size", CartridgeChoice::ROM_KOF95);
        {
            std::ofstream out(s.content.system / "mpr-18811-mx.ic1", std::ios::binary);
            const std::vector<char> half(1024 * 1024, 0x55);
            out.write(half.data(), half.size());
        }
        REQUIRE(s.Load());
        CHECK(s.Type() == ymir::cart::CartType::None);
        CHECK(s.core.GetLastCartridgeMessage().find("1048576 bytes") != std::string::npos);
    }
    SECTION("the other game's dump") {
        if (!std::filesystem::exists(Fixture("mpr-19367-mx.ic1"))) {
            SKIP("Ultraman ROM fixture missing");
        }
        CartSession s("brimir_cart_other_dump", CartridgeChoice::ROM_KOF95);
        std::filesystem::copy_file(Fixture("mpr-19367-mx.ic1"), s.content.system / "mpr-18811-mx.ic1");
        REQUIRE(s.Load());
        CHECK(s.Type() == ymir::cart::CartType::None);
        CHECK(s.core.GetLastCartridgeMessage().find("Ultraman") != std::string::npos);
    }
    SECTION("an unknown dump of the right size is used") {
        CartSession s("brimir_cart_unknown_dump", CartridgeChoice::ROM_KOF95);
        {
            std::ofstream out(s.content.system / "mpr-18811-mx.ic1", std::ios::binary);
            const std::vector<char> rom(2 * 1024 * 1024, 0x55);
            out.write(rom.data(), rom.size());
        }
        REQUIRE(s.Load());
        CHECK(s.Type() == ymir::cart::CartType::ROM);
        CHECK(s.core.GetLastCartridgeMessage().empty());
        CHECK(s.core.GetCartridgeDescription().find("unrecognised") != std::string::npos);
    }
}

TEST_CASE("cartridge: backup cart persists to <game>.bcr", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    CartSession s("brimir_cart_backup", CartridgeChoice::Backup);
    const auto bcr = s.content.saves / "audio.bcr";
    REQUIRE(s.Load());
    REQUIRE(s.Type() == ymir::cart::CartType::BackupMemory);
    CHECK(s.core.GetSaturn()->GetCartridge().GetID() == 0x21); // 4 Mbit backup memory
    s.core.RunFrame();

    // Data byte k at bus address 2k + 1 (A-bus CS0, 0x04000000)
    auto& cart = s.core.GetSaturn()->GetCartridge();
    cart.WriteByte(0x0400'0000 + (0x1000 << 1) + 1, 0x5A);
    cart.WriteByte(0x0400'0000 + (0x7FFFF << 1) + 1, 0xA5);
    s.core.UnloadGame();

    REQUIRE(std::filesystem::exists(bcr));
    CHECK(std::filesystem::file_size(bcr) == CoreWrapper::kBackupCartSize);
    const auto file = ReadAllBytes(bcr);
    REQUIRE(file.size() == 512 * 1024);
    CHECK(std::string(file.begin(), file.begin() + 16) == "BackUpRam Format"); // formatted, raw data bytes
    CHECK(file[0x1000] == 0x5A);
    CHECK(file[0x7FFFF] == 0xA5);

    REQUIRE(s.Load());
    REQUIRE(s.Type() == ymir::cart::CartType::BackupMemory);
    auto& reloaded = s.core.GetSaturn()->GetCartridge();
    CHECK(reloaded.ReadByte(0x0400'0000 + (0x1000 << 1) + 1) == 0x5A);
    CHECK(reloaded.ReadByte(0x0400'0000 + (0x7FFFF << 1) + 1) == 0xA5);
    s.core.UnloadGame();
}

TEST_CASE("cartridge: a .bcr file in Beetle's layout loads unchanged", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // Beetle Saturn's backup.c: 512 KiB of data bytes (byte i at bus address 2i + 1), "BackUpRam Format" repeated over
    // the first 512 bytes, written as is (no byte swap).
    CartSession s("brimir_cart_beetle_bcr", CartridgeChoice::Backup);
    std::vector<uint8_t> image(512 * 1024, 0);
    const char header[] = "BackUpRam Format";
    for (size_t i = 0; i < 0x200; i += 0x10) {
        std::memcpy(image.data() + i, header, 16);
    }
    image[0x400] = 0x80; // a save's first block
    image[0x404] = 'B';
    image[0x405] = 'R';
    {
        std::ofstream out(s.content.saves / "audio.bcr", std::ios::binary);
        out.write(reinterpret_cast<const char*>(image.data()), image.size());
    }
    REQUIRE(s.Load());
    REQUIRE(s.Type() == ymir::cart::CartType::BackupMemory);
    auto& cart = s.core.GetSaturn()->GetCartridge();
    for (const uint32_t i : {0u, 15u, 0x1FFu, 0x400u, 0x404u, 0x405u, 0x7FFFFu}) {
        CAPTURE(i);
        CHECK(cart.ReadByte(0x0400'0000 + (i << 1) + 1) == image[i]);
    }
    s.core.UnloadGame();
    const bool unchanged = ReadAllBytes(s.content.saves / "audio.bcr") == image;
    CHECK(unchanged); // saved back unchanged
}

TEST_CASE("cartridge: a .bcr file of the wrong size is left alone", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    CartSession s("brimir_cart_bad_bcr", CartridgeChoice::Backup);
    const std::vector<uint8_t> odd(1000, 0x42);
    {
        std::ofstream out(s.content.saves / "audio.bcr", std::ios::binary);
        out.write(reinterpret_cast<const char*>(odd.data()), odd.size());
    }
    REQUIRE(s.Load());
    REQUIRE(s.Type() == ymir::cart::CartType::BackupMemory);
    CHECK(s.core.GetLastCartridgeMessage().find("1000 bytes") != std::string::npos);
    s.core.UnloadGame();
    const bool leftAlone = ReadAllBytes(s.content.saves / "audio.bcr") == odd;
    CHECK(leftAlone);
}

TEST_CASE("cartridge: override none disables auto dram", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // T-1245G: Dungeons and Dragons Collection (Japan), a 4 MB RAM cartridge game
    SECTION("auto") {
        CartSession s("brimir_cart_auto_dram", CartridgeChoice::Auto, "T-1245G");
        REQUIRE(s.Load());
        CHECK(s.Type() == ymir::cart::CartType::DRAM32Mbit);
        CHECK(s.core.GetCartridgeDescription() == "4 MB RAM");
    }
    SECTION("none") {
        CartSession s("brimir_cart_none_dram", CartridgeChoice::None, "T-1245G");
        REQUIRE(s.Load());
        CHECK(s.Type() == ymir::cart::CartType::None);
        CHECK(s.core.GetLastCartridgeMessage().empty());
    }
    SECTION("1 MB RAM for a game without a cartridge") {
        CartSession s("brimir_cart_dram1", CartridgeChoice::DRAM8Mbit);
        REQUIRE(s.Load());
        CHECK(s.Type() == ymir::cart::CartType::DRAM8Mbit);
    }
    SECTION("the option applies at the next content load; unloading removes the cartridge") {
        CartSession s("brimir_cart_next_load", CartridgeChoice::DRAM32Mbit);
        REQUIRE(s.Load());
        CHECK(s.Type() == ymir::cart::CartType::DRAM32Mbit);
        s.core.SetCartridgeOverride(CartridgeChoice::None);
        CHECK(s.Type() == ymir::cart::CartType::DRAM32Mbit);
        s.core.UnloadGame();
        CHECK(s.Type() == ymir::cart::CartType::None);
        REQUIRE(s.Load());
        CHECK(s.Type() == ymir::cart::CartType::None);
    }
}

TEST_CASE("cartridge: save states hold the backup cartridge's contents", "[core][cartridge][savestate]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // A game's write to the cartridge between a save and a load (a run-ahead frame) must not survive the load.
    CartSession s("brimir_cart_backup_state", CartridgeChoice::Backup);
    REQUIRE(s.Load());
    for (int i = 0; i < 3; ++i) {
        s.core.RunFrame();
    }
    auto& cart = s.core.GetSaturn()->GetCartridge();
    constexpr uint32_t kAddress = 0x0400'0000 + (0x2345 << 1) + 1;
    cart.WriteByte(kAddress, 0x11);
    const size_t stateSize = s.core.GetStateSize();
    std::vector<uint8_t> saved(stateSize);
    REQUIRE(s.core.SaveState(saved.data(), stateSize));

    s.core.RunFrame();
    cart.WriteByte(kAddress, 0x22);
    REQUIRE(s.core.LoadState(saved.data(), saved.size()));
    CHECK(s.core.GetSaturn()->GetCartridge().ReadByte(kAddress) == 0x11);
    CHECK(s.core.GetStateSize() == stateSize);

    // Saving right after the load gives the same state.
    std::vector<uint8_t> again(stateSize);
    REQUIRE(s.core.SaveState(again.data(), stateSize));
    const bool same = again == saved;
    CHECK(same);

    // A version 7 state of the session (no cartridge image) loads and leaves the cartridge as it is.
    cart.WriteByte(kAddress, 0x33);
    const auto v7 = RepackState(saved, 7, [](ymir::savestate::SaveState& st) { st.scu.cartData.clear(); });
    REQUIRE(s.core.LoadState(v7.data(), v7.size()));
    CHECK(s.core.GetSaturn()->GetCartridge().ReadByte(kAddress) == 0x33);

    // A state without the cartridge does not load into the session.
    CoreWrapper bare;
    REQUIRE(bare.Initialize());
    std::vector<uint8_t> noCart(bare.GetStateSize());
    REQUIRE(bare.SaveState(noCart.data(), noCart.size()));
    CHECK_FALSE(s.core.LoadState(noCart.data(), noCart.size()));
    CHECK(s.core.GetSaturn()->GetCartridge().GetType() == ymir::cart::CartType::BackupMemory);
    // The error names the way out (a 0.6.x state of a game that now gets a cartridge under Auto)
    CHECK(s.core.GetLastStateError().find("without a cartridge") != std::string::npos);
    CHECK(s.core.GetLastStateError().find("Cartridge core option") != std::string::npos);
    s.core.UnloadGame();
}

// Cost of the backup cartridge in a state (run-ahead saves and loads one every frame). Hidden: timing only.
TEST_CASE("cartridge: backup cart save/load cost", "[.][cartridge-bench]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    const auto measure = [](CartridgeChoice choice, const char* name) {
        CartSession s(name, choice);
        REQUIRE(s.Load());
        for (int i = 0; i < 10; ++i) {
            s.core.RunFrame();
        }
        std::vector<uint8_t> buf(s.core.GetStateSize());
        constexpr int kRounds = 200;
        double save = 0, load = 0;
        for (int i = 0; i < kRounds; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            REQUIRE(s.core.SaveState(buf.data(), buf.size()));
            const auto t1 = std::chrono::steady_clock::now();
            REQUIRE(s.core.LoadState(buf.data(), buf.size()));
            const auto t2 = std::chrono::steady_clock::now();
            save += std::chrono::duration<double, std::milli>(t1 - t0).count();
            load += std::chrono::duration<double, std::milli>(t2 - t1).count();
        }
        std::printf("cartridge bench %-8s save %.3f ms load %.3f ms\n", name, save / kRounds, load / kRounds);
        return std::make_pair(save / kRounds, load / kRounds);
    };
    const auto none = measure(CartridgeChoice::None, "none");
    const auto backup = measure(CartridgeChoice::Backup, "backup");
    std::printf("cartridge bench backup extra: save %.3f ms load %.3f ms\n", backup.first - none.first,
                backup.second - none.second);

    // The backup cartridge's own work in SaveState (the image) and LoadState (compare and restore)
    CartSession s("bupwork", CartridgeChoice::Backup);
    REQUIRE(s.Load());
    auto* bupCart = s.core.GetSaturn()->GetCartridge().As<ymir::cart::CartType::BackupMemory>();
    REQUIRE(bupCart != nullptr);
    auto& memory = static_cast<ymir::bup::BackupMemory&>(bupCart->GetBackupMemory());
    std::vector<uint8_t> image(memory.Size());
    constexpr int kRounds = 200;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kRounds; ++i) {
        memory.BrimirReadData(image); // as SaveState
    }
    const bool read = image == memory.ReadAll();
    REQUIRE(read);

    const auto t1 = std::chrono::steady_clock::now();
    for (int i = 0; i < kRounds; ++i) {
        image[0x1234] ^= 0xFF; // one byte differs each time, as after a frame that wrote the cartridge
        CoreWrapper::RestoreBackupCartData(*bupCart, image);
    }
    const bool restored = memory.ReadAll() == image;
    CHECK(restored);
    const auto t2 = std::chrono::steady_clock::now();
    std::printf("cartridge bench backup image %.3f ms, restore %.3f ms\n",
                std::chrono::duration<double, std::milli>(t1 - t0).count() / kRounds,
                std::chrono::duration<double, std::milli>(t2 - t1).count() / kRounds);
}

TEST_CASE("cartridge: a second session's backup cart save replaces the first one's file", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    CartSession s("brimir_cart_backup_twice", CartridgeChoice::Backup);
    const auto bcr = s.content.saves / "audio.bcr";
    constexpr uint32_t kAddress = 0x0400'0000 + (0x3000 << 1) + 1;
    REQUIRE(s.Load());
    s.core.GetSaturn()->GetCartridge().WriteByte(kAddress, 0x11);
    s.core.UnloadGame();
    CHECK(s.core.TakeCartridgeSaveError().empty());
    REQUIRE(ReadAllBytes(bcr).at(0x3000) == 0x11);

    REQUIRE(s.Load());
    CHECK(s.core.GetSaturn()->GetCartridge().ReadByte(kAddress) == 0x11);
    s.core.GetSaturn()->GetCartridge().WriteByte(kAddress, 0x22);
    s.core.UnloadGame(); // renames over the existing file
    CHECK(s.core.TakeCartridgeSaveError().empty());
    const auto file = ReadAllBytes(bcr);
    REQUIRE(file.size() == 512 * 1024);
    CHECK(file[0x3000] == 0x22);
    CHECK_FALSE(std::filesystem::exists(s.content.saves / "audio.bcr.tmp"));
}

TEST_CASE("cartridge: flushing writes the cartridge save only when it changed", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    SECTION("backup memory") {
        CartSession s("brimir_cart_flush_backup", CartridgeChoice::Backup);
        const auto bcr = s.content.saves / "audio.bcr";
        REQUIRE(s.Load());
        REQUIRE(s.core.FlushCartridgeSave());
        CHECK_FALSE(std::filesystem::exists(bcr)); // a fresh cartridge the game has not written
        constexpr uint32_t kAddress = 0x0400'0000 + (0x100 << 1) + 1;
        s.core.GetSaturn()->GetCartridge().WriteByte(kAddress, 0x5A);
        REQUIRE(s.core.FlushCartridgeSave());
        REQUIRE(std::filesystem::exists(bcr));
        CHECK(ReadAllBytes(bcr).at(0x100) == 0x5A);
        // Unchanged since: not rewritten
        std::filesystem::remove(bcr);
        REQUIRE(s.core.FlushCartridgeSave());
        CHECK_FALSE(std::filesystem::exists(bcr));
        s.core.GetSaturn()->GetCartridge().WriteByte(kAddress, 0x5B);
        REQUIRE(s.core.FlushCartridgeSave());
        CHECK(ReadAllBytes(bcr).at(0x100) == 0x5B);
    }
    SECTION("1 MB RAM: written at unload only") {
        CartSession s("brimir_cart_flush_dram", CartridgeChoice::DRAM8Mbit);
        const auto cart = s.content.saves / "audio.cart";
        REQUIRE(s.Load());
        s.core.GetSaturn()->GetCartridge().WriteByte(0x0240'0010, 0x77);
        REQUIRE(s.core.FlushCartridgeSave());
        CHECK_FALSE(std::filesystem::exists(cart));
        s.core.UnloadGame();
        REQUIRE(std::filesystem::exists(cart));
        CHECK(std::filesystem::file_size(cart) == 1024 * 1024);
    }
    SECTION("no cartridge: nothing to do") {
        CartSession s("brimir_cart_flush_none", CartridgeChoice::None);
        REQUIRE(s.Load());
        CHECK(s.core.FlushCartridgeSave());
        CHECK(s.core.TakeCartridgeSaveError().empty());
    }
}

TEST_CASE("cartridge: a failed cartridge save is reported and the data kept", "[core][cartridge]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    CartSession s("brimir_cart_save_fails", CartridgeChoice::Backup);
    const auto bcr = s.content.saves / "audio.bcr";
    const auto tmp = s.content.saves / "audio.bcr.tmp";
    REQUIRE(s.Load());
    // A directory where the file goes: the rename into place fails (also on the retry)
    std::filesystem::create_directories(bcr);
    s.core.GetSaturn()->GetCartridge().WriteByte(0x0400'0000 + (0x200 << 1) + 1, 0x42);
    CHECK_FALSE(s.core.FlushCartridgeSave());
    const std::string error = s.core.TakeCartridgeSaveError();
    CHECK(error.find("audio.bcr.tmp") != std::string::npos);
    CHECK(s.core.TakeCartridgeSaveError().empty()); // taken
    REQUIRE(std::filesystem::exists(tmp));
    CHECK(ReadAllBytes(tmp).at(0x200) == 0x42);

    // Unchanged since the failure: the periodic flush does not try again
    std::filesystem::remove(tmp);
    CHECK(s.core.FlushCartridgeSave());
    CHECK(s.core.TakeCartridgeSaveError().empty());
    CHECK_FALSE(std::filesystem::exists(tmp));
    // Changed again: it tries (and fails) once more
    s.core.GetSaturn()->GetCartridge().WriteByte(0x0400'0000 + (0x200 << 1) + 1, 0x43);
    CHECK_FALSE(s.core.FlushCartridgeSave());
    CHECK(s.core.TakeCartridgeSaveError().find("audio.bcr.tmp") != std::string::npos);
    REQUIRE(std::filesystem::exists(tmp));
    CHECK(ReadAllBytes(tmp).at(0x200) == 0x43);
    CHECK(s.core.FlushCartridgeSave());
    std::filesystem::remove(tmp);

    s.core.UnloadGame(); // still tries, and fails the same way
    CHECK(s.core.TakeCartridgeSaveError().find("audio.bcr.tmp") != std::string::npos);
    std::filesystem::remove(bcr);
}

// ============================================================
// Internal backup RAM as the frontend sees it (RETRO_MEMORY_SAVE_RAM, the .srm)
// ============================================================

namespace {

constexpr size_t kBackupRAMSize = 32 * 1024;

bool IsFormattedBackupRAM(const uint8_t* data, size_t size) {
    return size >= 16 && std::memcmp(data, "BackUpRam Format", 16) == 0;
}

// The emulated internal backup RAM's contents (BackupMemory::IsHeaderValid is only updated when an image is loaded or
// formatted, not by writes).
bool EmulatedBackupRAMFormatted(CoreWrapper& core) {
    const auto data = core.GetSaturn()->mem.GetInternalBackupRAM().ReadAll();
    return IsFormattedBackupRAM(data.data(), data.size());
}

std::vector<uint8_t> FrontendSRAM(CoreWrapper& core) {
    const auto* data = static_cast<const uint8_t*>(core.GetSRAMData());
    REQUIRE(data != nullptr);
    return std::vector<uint8_t>(data, data + core.GetSRAMSize());
}

} // namespace

TEST_CASE("backup RAM: the frontend never gets an unformatted buffer before a game is loaded", "[core][sram][regression]") {
    // Galaxy A56: a session without content (RetroArch: Load Core, Start Core) left Brimir.srm with 32 KiB of zeros,
    // the buffer GetSRAMData returned before any game was loaded.
    CoreWrapper core;
    REQUIRE(core.Initialize());
    const auto sram = FrontendSRAM(core);
    REQUIRE(sram.size() == kBackupRAMSize);
    CHECK(IsFormattedBackupRAM(sram.data(), sram.size()));
    const bool sameAsEmulated = sram == core.GetSaturn()->mem.GetInternalBackupRAM().ReadAll();
    CHECK(sameAsEmulated);
}

TEST_CASE("backup RAM: the frontend's buffer in a session without content never reaches the emulated backup RAM",
          "[core][sram]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
    auto* buffer = static_cast<uint8_t*>(core.GetSRAMData());
    REQUIRE(buffer != nullptr);
    std::memset(buffer, 0, core.GetSRAMSize()); // a frontend loading an all-zero <core>.srm into it
    for (int i = 0; i < 3; ++i) {
        core.RunFrame();
    }
    CHECK(EmulatedBackupRAMFormatted(core));
}

TEST_CASE("backup RAM: an all-zero .srm is replaced by a formatted image at the first frame", "[core][sram][regression]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // An all-zero image is unformatted (the game asks for its records to be deleted) and holds no save; earlier
    // versions wrote such files. Whether the core reads it (LoadGame) or the frontend copies it into the buffer after
    // retro_load_game (RetroArch), the game gets a formatted backup RAM and the file is saved formatted.
    CartSession s("brimir_sram_zero", CartridgeChoice::None);
    const auto srm = s.content.saves / "audio.srm";
    const std::vector<uint8_t> zero(kBackupRAMSize, 0);
    SECTION("read by the core") {
        std::ofstream(srm, std::ios::binary).write(reinterpret_cast<const char*>(zero.data()), zero.size());
    }
    SECTION("copied into the buffer by the frontend") {}
    REQUIRE(s.Load());
    auto* buffer = static_cast<uint8_t*>(s.core.GetSRAMData());
    REQUIRE(buffer != nullptr);
    std::memcpy(buffer, zero.data(), zero.size()); // RetroArch's content_load_ram_file
    s.core.RunFrame();
    CHECK(s.core.TakeBackupRAMNotice().find("all-zero backup RAM image") != std::string::npos);
    CHECK(EmulatedBackupRAMFormatted(s.core));
    CHECK(s.core.GetSRAMData() == buffer); // the pointer RetroArch's autosave thread keeps stays valid
    CHECK(IsFormattedBackupRAM(buffer, zero.size()));
    s.core.UnloadGame();
    const auto file = ReadAllBytes(srm);
    REQUIRE(file.size() == kBackupRAMSize);
    CHECK(IsFormattedBackupRAM(file.data(), file.size()));
}

TEST_CASE("backup RAM: a .srm with saves, or unformatted but not all zero, is used and saved unchanged", "[core][sram]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    CartSession s("brimir_sram_kept", CartridgeChoice::None);
    const auto srm = s.content.saves / "audio.srm";
    std::vector<uint8_t> image;
    SECTION("formatted, with data") {
        image = s.core.GetSaturn()->mem.GetInternalBackupRAM().ReadAll();
        REQUIRE(IsFormattedBackupRAM(image.data(), image.size()));
        image[0x1000] = 0x5A;
        image[kBackupRAMSize - 1] = 0xA5;
    }
    SECTION("not formatted, not all zero") {
        image.assign(kBackupRAMSize, 0);
        image[0x1000] = 0x5A;
    }
    REQUIRE(image.size() == kBackupRAMSize);
    std::ofstream(srm, std::ios::binary).write(reinterpret_cast<const char*>(image.data()), image.size());
    REQUIRE(s.Load());
    s.core.RunFrame();
    CHECK(s.core.TakeBackupRAMNotice().empty());
    const bool emulatedUnchanged = s.core.GetSaturn()->mem.GetInternalBackupRAM().ReadAll() == image;
    CHECK(emulatedUnchanged);
    s.core.UnloadGame();
    const bool fileUnchanged = ReadAllBytes(srm) == image;
    CHECK(fileUnchanged);
}

TEST_CASE("backup RAM: in-game saves reach the pointer the frontend kept, during play", "[core][sram][regression]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // RetroArch's autosave thread writes the .srm from the pointer retro_get_memory_data returned at content load and
    // asks again only at Close Content: an app killed on Android lost every save made since the load.
    CartSession s("brimir_sram_autosave", CartridgeChoice::None);
    REQUIRE(s.Load());
    const auto* kept = static_cast<const uint8_t*>(s.core.GetSRAMData());
    REQUIRE(kept != nullptr);
    s.core.RunFrame();
    REQUIRE(kept[0x1000] == 0x00);
    s.core.GetSaturn()->mem.GetInternalBackupRAM().WriteByte(0x1000 * 2, 0x5A); // the game saves (data byte 0x1000)
    for (uint32_t i = 0; i < CoreWrapper::kSRAMSyncInterval; ++i) {
        s.core.RunFrame(); // no GetSRAMData call
    }
    CHECK(kept[0x1000] == 0x5A);
    CHECK(s.core.GetSRAMData() == kept);
    s.core.UnloadGame();
}

TEST_CASE("backup RAM: the frontend's read at close gets the current image, not one up to a refresh interval old",
          "[core][sram][regression]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // RetroArch asks for the pointer again at Close Content (CMD_EVENT_SAVE_FILES) and writes what it points to; the
    // periodic refresh in RunFrame resets its counter, so the last refresh can be almost a full interval old.
    CartSession s("brimir_sram_close_read", CartridgeChoice::None);
    REQUIRE(s.Load());
    const auto* kept = static_cast<const uint8_t*>(s.core.GetSRAMData());
    REQUIRE(kept != nullptr);
    s.core.RunFrame();
    s.core.GetSaturn()->mem.GetInternalBackupRAM().WriteByte(0x1000 * 2, 0x5A); // the game saves
    for (uint32_t i = 0; i < 5; ++i) {
        s.core.RunFrame();
    }
    REQUIRE(5 < CoreWrapper::kSRAMSyncInterval);
    const auto* atClose = static_cast<const uint8_t*>(s.core.GetSRAMData());
    CHECK(atClose == kept);
    CHECK(atClose[0x1000] == 0x5A);
    s.core.UnloadGame();
}

TEST_CASE("backup RAM: a session without content after a game never writes the game's .srm", "[core][sram][regression]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    CartSession s("brimir_sram_contentless_after_game", CartridgeChoice::None);
    const auto srm = s.content.saves / "audio.srm";
    REQUIRE(s.Load());
    s.core.RunFrame();
    s.core.UnloadGame();
    const auto saved = ReadAllBytes(srm);
    REQUIRE(saved.size() == kBackupRAMSize);
    REQUIRE(IsFormattedBackupRAM(saved.data(), saved.size()));

    // The same core instance runs without content (a frontend that does not deinitialise the core between sessions);
    // its frontend copies an all-zero <core>.srm into the buffer.
    auto* buffer = static_cast<uint8_t*>(s.core.GetSRAMData());
    REQUIRE(buffer != nullptr);
    std::memset(buffer, 0, s.core.GetSRAMSize());
    s.core.RunFrame();
    s.core.UnloadGame();
    const bool fileUnchanged = ReadAllBytes(srm) == saved;
    CHECK(fileUnchanged);
}
// ============================================================
// Accuracy options
// ============================================================

namespace {

// A 64 KiB stand-in for the CD Block ROM (the real dumps are not redistributable): the SH-1 starts at 0x400 and loops
// there (BRA to itself, NOP in the delay slot) with interrupts masked. Low-level emulation runs it like any ROM.
std::vector<uint8_t> StubCDBlockROM(uint8_t tag = 0) {
    std::vector<uint8_t> rom(64 * 1024, 0);
    const uint8_t vectors[] = {0x00, 0x00, 0x04, 0x00, 0x0F, 0x00, 0x10, 0x00}; // PC 0x400, SP 0x0F001000
    std::copy(std::begin(vectors), std::end(vectors), rom.begin());
    rom[0x400] = 0xAF;
    rom[0x401] = 0xFE;
    rom[0x402] = 0x00;
    rom[0x403] = 0x09;
    rom[0xFFFF] = tag; // another ROM (hash) for the same code
    return rom;
}

void WriteBytes(const std::filesystem::path& path, const std::vector<uint8_t>& data) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

// The CD Block mode the Saturn itself is in (Saturn::SaveState records it)
bool SaturnUsesCDBlockLLE(CoreWrapper& core) {
    auto state = std::make_unique<ymir::savestate::SaveState>();
    core.GetSaturn()->SaveState(*state);
    return state->cdblockLLE;
}

std::vector<uint8_t> SaveStateBytes(CoreWrapper& core) {
    std::vector<uint8_t> buffer(core.GetStateSize());
    REQUIRE(core.SaveState(buffer.data(), buffer.size()));
    return buffer;
}

// A core with the US BIOS and the content of RtcContent; lle: CD Block LLE chosen, with rom in the system directory
// as cdb105.bin when given.
struct AccuracySession {
    RtcContent content;
    CoreWrapper core;

    AccuracySession(const char* name, bool lle, const std::vector<uint8_t>* rom = nullptr)
        : content(name) {
        REQUIRE(core.Initialize());
        REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
        core.SetCDBlockLLE(lle);
        if (rom != nullptr) {
            WriteBytes(content.system / "cdb105.bin", *rom);
        }
        REQUIRE(content.Load(core));
    }
};

} // namespace

TEST_CASE("accuracy: sh2 cache option reaches configuration", "[core][accuracy]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    RtcContent content("brimir_accuracy_sh2_cache");
    CoreWrapper core;
    REQUIRE(core.Initialize());
    REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
    CHECK_FALSE(core.IsSH2CacheEmulationActive());

    core.SetSH2CacheEmulation(true);
    CHECK_FALSE(core.IsSH2CacheEmulationActive()); // applies at the next load
    REQUIRE(content.Load(core));
    CHECK(*core.GetSaturn()->configuration.system.emulateSH2Cache);
    CHECK(core.IsSH2CacheEmulationActive());
    CHECK(core.GetSaturn()->IsSH2CacheEmulationEnabled());
    for (int i = 0; i < 10; ++i) {
        core.RunFrame();
    }
    REQUIRE(core.GetFramebuffer() != nullptr);

    SECTION("the SH-2 JIT stays off while the cache is emulated") {
        core.SetSH2JitBackend(brimir::jit::DefaultBackend());
        core.SetSH2JitEnabled(true);
        for (int i = 0; i < 10; ++i) {
            core.RunFrame();
        }
        REQUIRE(core.GetSH2JitExecutor(true) != nullptr);
        CHECK(core.GetSH2JitExecutor(true)->GetStats().blocksRun == 0);
    }
    SECTION("off again at the next load") {
        core.UnloadGame();
        core.SetSH2CacheEmulation(false);
        REQUIRE(content.Load(core));
        CHECK_FALSE(*core.GetSaturn()->configuration.system.emulateSH2Cache);
        CHECK_FALSE(core.IsSH2CacheEmulationActive());
        // Control: without the cache the JIT runs
        core.SetSH2JitBackend(brimir::jit::DefaultBackend());
        core.SetSH2JitEnabled(true);
        for (int i = 0; i < 10; ++i) {
            core.RunFrame();
        }
        REQUIRE(core.GetSH2JitExecutor(true) != nullptr);
        CHECK(core.GetSH2JitExecutor(true)->GetStats().blocksRun > 0);
    }
}

TEST_CASE("accuracy: scsp step granularity applies live", "[core][accuracy]") {
    CoreWrapper core;
    core.SetSCSPStepGranularity(3); // before Initialize: applied by it
    REQUIRE(core.Initialize());
    CHECK(core.GetSaturn()->SCSP.GetStepGranularity() == 3);
    core.SetSCSPStepGranularity(9);
    CHECK(core.GetSCSPStepGranularity() == 5);
    CHECK(core.GetSaturn()->SCSP.GetStepGranularity() == 5);
    core.SetSCSPStepGranularity(0);
    CHECK(core.GetSaturn()->SCSP.GetStepGranularity() == 0);
}

TEST_CASE("accuracy: cdblock lle without rom falls back to hle", "[core][accuracy]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    SECTION("no ROM") {
        AccuracySession s("brimir_accuracy_lle_norom", true);
        CHECK_FALSE(s.core.IsCDBlockLLEActive());
        CHECK_FALSE(SaturnUsesCDBlockLLE(s.core));
        CHECK_FALSE(*s.core.GetSaturn()->configuration.cdblock.useLLE);
        const std::string& message = s.core.GetLastCDBlockMessage();
        CHECK(message.find("cdb105.bin") != std::string::npos);
        CHECK(message.find("high-level") != std::string::npos);
        CHECK(s.core.GetCDBlockDescription() == "high-level");
        CHECK_FALSE(s.core.IsCDBlockROMRecognised());
        for (int i = 0; i < 10; ++i) {
            s.core.RunFrame();
        }
        REQUIRE(s.core.GetFramebuffer() != nullptr);
    }
    SECTION("a ROM of the wrong size") {
        const std::vector<uint8_t> shortROM(32 * 1024, 0);
        AccuracySession s("brimir_accuracy_lle_short", true, &shortROM);
        CHECK_FALSE(s.core.IsCDBlockLLEActive());
        CHECK_FALSE(SaturnUsesCDBlockLLE(s.core));
        CHECK(s.core.GetLastCDBlockMessage().find("cdb105.bin is 32768 bytes") != std::string::npos);
    }
    SECTION("with a ROM: low-level") {
        const auto rom = StubCDBlockROM();
        AccuracySession s("brimir_accuracy_lle_rom", true, &rom);
        CHECK(s.core.IsCDBlockLLEActive());
        CHECK(SaturnUsesCDBlockLLE(s.core));
        CHECK(s.core.GetLastCDBlockMessage().empty());
        CHECK(s.core.GetCDBlockDescription().find("low-level (cdb105.bin") != std::string::npos);
        CHECK(s.core.GetCDBlockDescription().find("unrecognised") != std::string::npos);
        CHECK_FALSE(s.core.IsCDBlockROMRecognised()); // the stand-in is in no database
        for (int i = 0; i < 10; ++i) {
            s.core.RunFrame();
        }
        REQUIRE(s.core.GetFramebuffer() != nullptr);

        // The option off at the next load: high-level again, and the ROM no longer counts as loaded
        s.core.UnloadGame();
        s.core.SetCDBlockLLE(false);
        REQUIRE(s.content.Load(s.core));
        CHECK_FALSE(s.core.IsCDBlockLLEActive());
        CHECK_FALSE(SaturnUsesCDBlockLLE(s.core));
        CHECK(s.core.GetLastCDBlockMessage().empty());
    }
    SECTION("the option off ignores a ROM") {
        const auto rom = StubCDBlockROM();
        AccuracySession s("brimir_accuracy_lle_off", false, &rom);
        CHECK_FALSE(s.core.IsCDBlockLLEActive());
        CHECK_FALSE(SaturnUsesCDBlockLLE(s.core));
        CHECK(s.core.GetLastCDBlockMessage().empty());
    }
}

TEST_CASE("accuracy: cross-mode state load", "[core][accuracy][savestate]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    const auto rom = StubCDBlockROM();
    AccuracySession hle("brimir_accuracy_cross_hle", false);
    AccuracySession lle("brimir_accuracy_cross_lle", true, &rom);
    REQUIRE(lle.core.IsCDBlockLLEActive());
    for (int i = 0; i < 30; ++i) {
        hle.core.RunFrame();
        lle.core.RunFrame();
    }
    const auto hleState = SaveStateBytes(hle.core);
    const auto lleState = SaveStateBytes(lle.core);

    SECTION("a low-level state in a high-level session is refused") {
        CHECK_FALSE(hle.core.LoadState(lleState.data(), lleState.size()));
        const std::string& error = hle.core.GetLastStateError();
        CHECK(error.find("low-level CD Block emulation") != std::string::npos);
        CHECK(error.find("CD Block LLE") != std::string::npos);
        CHECK_FALSE(hle.core.IsCDBlockLLEActive());
        CHECK_FALSE(SaturnUsesCDBlockLLE(hle.core));
        for (int i = 0; i < 10; ++i) {
            hle.core.RunFrame();
        }
        REQUIRE(hle.core.GetFramebuffer() != nullptr);
        // Its own states still load
        CHECK(hle.core.LoadState(hleState.data(), hleState.size()));
    }
    SECTION("a high-level state in a low-level session switches it to high-level, and back") {
        REQUIRE(lle.core.LoadState(hleState.data(), hleState.size()));
        CHECK(lle.core.GetLastStateError().empty());
        CHECK_FALSE(lle.core.IsCDBlockLLEActive());
        CHECK_FALSE(SaturnUsesCDBlockLLE(lle.core));
        // The loaded state is the high-level session's: loaded there too, both run on identically
        brimir::PrepareLockstepCore(hle.core);
        brimir::PrepareLockstepCore(lle.core);
        REQUIRE(lle.core.LoadState(hleState.data(), hleState.size()));
        REQUIRE(hle.core.LoadState(hleState.data(), hleState.size()));
        for (int i = 0; i < 20; ++i) {
            hle.core.RunFrame();
            lle.core.RunFrame();
        }
        CHECK(brimir::CompareCores(hle.core, lle.core).empty());

        REQUIRE(lle.core.LoadState(lleState.data(), lleState.size()));
        CHECK(lle.core.IsCDBlockLLEActive());
        CHECK(SaturnUsesCDBlockLLE(lle.core));
        for (int i = 0; i < 10; ++i) {
            lle.core.RunFrame();
        }
        REQUIRE(lle.core.GetFramebuffer() != nullptr);
    }
    SECTION("a low-level state from another CD Block ROM is refused") {
        const auto otherROM = StubCDBlockROM(1);
        AccuracySession other("brimir_accuracy_cross_other", true, &otherROM);
        REQUIRE(other.core.IsCDBlockLLEActive());
        CHECK_FALSE(other.core.LoadState(lleState.data(), lleState.size()));
        CHECK(other.core.GetLastStateError().find("another CD Block ROM") != std::string::npos);
        CHECK(other.core.IsCDBlockLLEActive());
        other.core.RunFrame();
    }
}

TEST_CASE("sound thread: off by default, kept across Initialize, only with the default SCSP step",
          "[core][scsp][thread]") {
    CoreWrapper core;
    CHECK_FALSE(core.GetThreadedSCSP());
    core.SetThreadedSCSP(true); // before Initialize
    REQUIRE(core.Initialize());
    const auto active = [&] { return core.GetSaturn()->configuration.audio.threadedSCSP.Get(); };
    CHECK(core.GetThreadedSCSP());
    CHECK(active());
    core.SetSCSPStepGranularity(3); // finer than the thread's step
    CHECK_FALSE(active());
    CHECK(core.GetThreadedSCSP());
    core.SetSCSPStepGranularity(0);
    CHECK(active());
    core.SetThreadedSCSP(false);
    CHECK_FALSE(active());
}

TEST_CASE("sound thread: frames, audio and states are the same as without it", "[core][scsp][thread][savestate]") {
    const auto makeCore = [] {
        auto core = std::make_unique<CoreWrapper>();
        REQUIRE(core->Initialize());
        return core;
    };
    auto plain = makeCore();
    auto threaded = makeCore();
    const auto start = SaveStateBytes(*plain); // the same clock for both
    REQUIRE(threaded->LoadState(start.data(), start.size()));
    REQUIRE(plain->LoadState(start.data(), start.size()));
    threaded->SetThreadedSCSP(true);
    std::vector<uint8_t> earlier = start;
    for (int frame = 0; frame < 90; ++frame) {
        CAPTURE(frame);
        std::array<std::vector<int16_t>, 2> audio;
        for (int i = 0; i < 2; ++i) {
            CoreWrapper& core = i == 0 ? *plain : *threaded;
            core.RunFrame();
            audio[i].resize(4096);
            audio[i].resize(core.GetAudioSamples(audio[i].data(), 2048) * 2);
        }
        REQUIRE_FALSE(audio[0].empty());
        REQUIRE(audio[0] == audio[1]);
        if (frame % 10 == 4) {
            const auto state = SaveStateBytes(*plain);
            REQUIRE(state == SaveStateBytes(*threaded));
            for (CoreWrapper* core : {plain.get(), threaded.get()}) { // as run-ahead and rewind do
                REQUIRE(core->LoadState(earlier.data(), earlier.size()));
            }
            earlier = state;
        }
        if (frame % 25 == 24) {
            threaded->SetThreadedSCSP(frame % 50 == 49); // changed while running
        }
        if (frame == 60) {
            plain->Reset();
            threaded->Reset();
        }
    }
}
TEST_CASE("accuracy: states record the session's settings and warn when they differ", "[core][accuracy][savestate]") {
    const auto dir = std::filesystem::temp_directory_path() / "brimir_accuracy_settings";
    std::filesystem::create_directories(dir);
    const auto makeCore = [&](bool sh2Cache, uint32_t granularity) {
        auto core = std::make_unique<CoreWrapper>();
        REQUIRE(core->Initialize());
        core->SetSH2CacheEmulation(sh2Cache);
        core->ApplyLoadTimeOptions(dir.string().c_str());
        core->SetSCSPStepGranularity(granularity);
        REQUIRE(core->IsSH2CacheEmulationActive() == sh2Cache);
        return core;
    };
    auto plain = makeCore(false, 0);
    auto other = makeCore(true, 3);
    const auto plainState = SaveStateBytes(*plain);
    const auto otherState = SaveStateBytes(*other);

    // The same settings: no warning
    REQUIRE(plain->LoadState(plainState.data(), plainState.size()));
    CHECK(plain->GetLastStateWarning().empty());

    // Other settings: loads (the session keeps its own), with a warning naming both
    REQUIRE(plain->LoadState(otherState.data(), otherState.size()));
    const std::string warning = plain->GetLastStateWarning();
    CHECK(warning.find("SH-2 cache emulation was on in the saving session, off here") != std::string::npos);
    CHECK(warning.find("SCSP step granularity was 3 in the saving session, 0 here") != std::string::npos);
    CHECK_FALSE(plain->IsSH2CacheEmulationActive());
    CHECK(plain->GetSaturn()->SCSP.GetStepGranularity() == 0);

    // Reported (logged) once per content: run-ahead loads the same state every frame
    CHECK(plain->TakeStateWarningToReport() == warning);
    CHECK(plain->TakeStateWarningToReport().empty());
    REQUIRE(plain->LoadState(otherState.data(), otherState.size()));
    CHECK(plain->GetLastStateWarning() == warning);
    CHECK(plain->TakeStateWarningToReport().empty());
    plain->ApplyLoadTimeOptions(dir.string().c_str()); // the next content (LoadGame applies them too)
    REQUIRE(plain->LoadState(otherState.data(), otherState.size()));
    CHECK(plain->TakeStateWarningToReport() == warning);

    // A version 10 state records nothing: no warning
    const auto v10 = RepackStateAs(otherState, 10);
    REQUIRE(plain->LoadState(v10.data(), v10.size()));
    CHECK(plain->GetLastStateWarning().empty());
    CHECK(plain->TakeStateWarningToReport().empty());

    // Only the granularity differs
    other->SetSH2CacheEmulation(false);
    other->ApplyLoadTimeOptions(dir.string().c_str());
    REQUIRE(other->LoadState(plainState.data(), plainState.size()));
    CHECK(other->GetLastStateWarning() == "SCSP step granularity was 0 in the saving session, 3 here");
    // Each distinct warning is reported
    CHECK(other->TakeStateWarningToReport() == "SCSP step granularity was 0 in the saving session, 3 here");
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("rollback: double-density interlace and hi-res stay deterministic", "[core][savestate][rollback][vdp]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // The vkhost check rollback_deterministic runs the BIOS menu, which never leaves progressive normal resolution, so
    // it cannot see the interlace and hi-res state of the save-state fixes (TVSTAT.ODD, the latched HCNT, a pending
    // TVMD change, the other field's framebuffers). Here the BIOS runs with TVMD switched every 40 frames between
    // double-density interlace hi-res, single-density interlace and progressive (each switch is pending until the next
    // top border, across the state loads), with and without the deinterlace enhancement. Core b runs every frame twice,
    // loading the state saved before the first run (RetroArch's single-instance run-ahead); a runs each frame once.
    const bool deinterlace = GENERATE(false, true);
    INFO("deinterlace " << deinterlace);
    constexpr uint32_t kTVMD = 0x5F8'0000;
    const auto workload = [](CoreWrapper& core, int frame) {
        if (frame < 60 || frame % 40 != 0) {
            return;
        }
        static constexpr uint16_t kModes[] = {
            0x8000 | 0x00C0 | 0x0002, // display on, double-density interlace, hi-res (640)
            0x8000 | 0x0080 | 0x0001, // single-density interlace, 352
            0x8000,                   // progressive, 320
        };
        core.GetSaturn()->mainBus.Write<uint16_t>(kTVMD, kModes[(frame / 40) % 3]);
    };
    CoreWrapper a;
    CoreWrapper b;
    for (CoreWrapper* core : {&a, &b}) {
        REQUIRE(core->Initialize());
        brimir::PrepareLockstepCore(*core);
        REQUIRE(core->LoadIPLFromFile(UsBiosFixture().string().c_str()));
        core->SetDeinterlacing(deinterlace);
    }
    REQUIRE(brimir::SyncLockstepCores(a, b));
    std::vector<uint8_t> buffer(b.GetStateSize());
    bool sawDoubleDensity = false;
    for (int frame = 0; frame < 360; ++frame) {
        workload(a, frame);
        a.RunFrame();
        REQUIRE(b.SaveState(buffer.data(), buffer.size()));
        workload(b, frame);
        b.RunFrame();
        REQUIRE(b.LoadState(buffer.data(), buffer.size()));
        workload(b, frame);
        b.RunFrame();
        sawDoubleDensity = sawDoubleDensity || a.GetFramebufferHeight() >= 448;
        if (frame % 20 == 19) {
            INFO("after frame " << frame);
            REQUIRE(brimir::CompareCores(a, b).empty());
        }
    }
    CHECK(sawDoubleDensity); // the workload reached the output
}

TEST_CASE("accuracy: options deterministic under rollback", "[core][accuracy][savestate]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // Two BIOS-only cores with the same options; b runs every frame twice, loading the state saved before the first
    // run (RetroArch's single-instance run-ahead). Both must stay identical in every section.
    struct Options {
        const char* name;
        bool sh2Cache;
        bool lle;
        uint32_t granularity;
    };
    const Options cases[] = {
        {"sh2 cache, granularity 5", true, false, 5},
        {"cd block lle (stub ROM), granularity 3", false, true, 3},
    };
    const auto rom = StubCDBlockROM();
    const auto dir = std::filesystem::temp_directory_path() / "brimir_accuracy_rollback";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    WriteBytes(dir / "cdb105.bin", rom);
    for (const auto& c : cases) {
        INFO(c.name);
        CoreWrapper a;
        CoreWrapper b;
        for (CoreWrapper* core : {&a, &b}) {
            REQUIRE(core->Initialize());
            brimir::PrepareLockstepCore(*core);
            REQUIRE(core->LoadIPLFromFile(UsBiosFixture().string().c_str()));
            core->SetSH2CacheEmulation(c.sh2Cache);
            core->SetCDBlockLLE(c.lle);
            core->ApplyLoadTimeOptions(dir.string().c_str());
            core->SetSCSPStepGranularity(c.granularity);
            CHECK(core->IsCDBlockLLEActive() == c.lle);
            CHECK(core->IsSH2CacheEmulationActive() == c.sh2Cache);
        }
        REQUIRE(brimir::SyncLockstepCores(a, b));
        std::vector<uint8_t> buffer(b.GetStateSize());
        for (int frame = 0; frame < 120; ++frame) {
            a.RunFrame();
            REQUIRE(b.SaveState(buffer.data(), buffer.size()));
            b.RunFrame();
            REQUIRE(b.LoadState(buffer.data(), buffer.size()));
            b.RunFrame();
        }
        const std::string divergence = brimir::CompareCores(a, b);
        CHECK(divergence.empty());
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// ============================================================
// Save-state round trip: the state just saved is not decoded again
// ============================================================

namespace {

// The running session's emulated state: Saturn::SaveState encoded, outside CoreWrapper::SaveState (which keeps the
// last saved state for LoadState)
std::vector<uint8_t> RunningState(CoreWrapper& core) {
    auto state = std::make_unique<ymir::savestate::SaveState>();
    ResetSaveState(*state);
    core.GetSaturn()->SaveState(*state);
    std::vector<uint8_t> bytes;
    REQUIRE(EncodeSaveState(*state, bytes));
    return bytes;
}

uint32_t SavedCompressedSize(const std::vector<uint8_t>& buffer) {
    uint32_t compressedSize = 0;
    std::memcpy(&compressedSize, buffer.data() + 12, 4);
    return compressedSize;
}

// An initialized core that ran a few frames: on the US BIOS when the fixture is there (a state with real contents),
// else without one
void StartRoundTripCore(CoreWrapper& core, int frames) {
    REQUIRE(core.Initialize());
    brimir::PrepareLockstepCore(core);
    if (std::filesystem::exists(UsBiosFixture())) {
        REQUIRE(core.LoadIPLFromFile(UsBiosFixture().string().c_str()));
    }
    for (int i = 0; i < frames; ++i) {
        core.RunFrame();
    }
}

} // namespace

TEST_CASE("savestate round trip: the payload is compressed as LZ4_compress_default does", "[core][savestate][unit]") {
    CoreWrapper core;
    StartRoundTripCore(core, 90);
    for (int save = 0; save < 2; ++save) { // the second one with the compression state already used
        const auto buffer = SaveStateBytes(core);
        uint32_t payloadSize = 0;
        std::memcpy(&payloadSize, buffer.data() + 8, 4);
        const uint32_t compressedSize = SavedCompressedSize(buffer);
        std::vector<uint8_t> payload(payloadSize);
        REQUIRE(LZ4_decompress_safe(reinterpret_cast<const char*>(buffer.data() + 16),
                                    reinterpret_cast<char*>(payload.data()), static_cast<int>(compressedSize),
                                    static_cast<int>(payloadSize)) == static_cast<int>(payloadSize));
        std::vector<uint8_t> reference(LZ4_compressBound(static_cast<int>(payloadSize)));
        const int n = LZ4_compress_default(reinterpret_cast<const char*>(payload.data()),
                                           reinterpret_cast<char*>(reference.data()), static_cast<int>(payloadSize),
                                           static_cast<int>(reference.size()));
        REQUIRE(n == static_cast<int>(compressedSize));
        CHECK(std::memcmp(reference.data(), buffer.data() + 16, compressedSize) == 0);
        core.RunFrame();
    }
}

TEST_CASE("savestate round trip: loading the state just saved continues as the decoded state does",
          "[core][savestate][unit]") {
    // a runs plainly; b rolls back every frame as run-ahead does (save, run, load the bytes just saved: the decoded
    // state is reused); c loads each state after saving a newer one (decoded from its bytes)
    CoreWrapper a;
    CoreWrapper b;
    CoreWrapper c;
    for (CoreWrapper* core : {&a, &b, &c}) {
        StartRoundTripCore(*core, 0);
    }
    REQUIRE(brimir::SyncLockstepCores(a, b));
    REQUIRE(brimir::SyncLockstepCores(a, c));
    const uint64_t reusedB = b.GetReusedStateLoads();
    const uint64_t reusedC = c.GetReusedStateLoads();
    std::vector<uint8_t> buffer(b.GetStateSize());
    std::vector<uint8_t> newer(c.GetStateSize());
    std::vector<uint8_t> frontendTail(b.GetStateSize()); // the frontend's buffer may hold anything after the state
    constexpr int kFrames = 90;
    for (int frame = 0; frame < kFrames; ++frame) {
        a.RunFrame();

        REQUIRE(b.SaveState(buffer.data(), buffer.size()));
        b.RunFrame();
        if (frame % 2 == 0) {
            REQUIRE(b.LoadState(buffer.data(), buffer.size()));
        } else {
            frontendTail = buffer;
            std::fill(frontendTail.begin() + 16 + SavedCompressedSize(buffer), frontendTail.end(), uint8_t{0xA5});
            REQUIRE(b.LoadState(frontendTail.data(), frontendTail.size()));
        }
        b.RunFrame();

        REQUIRE(c.SaveState(buffer.data(), buffer.size()));
        c.RunFrame();
        REQUIRE(c.SaveState(newer.data(), newer.size()));
        REQUIRE(c.LoadState(buffer.data(), buffer.size()));
        c.RunFrame();
    }
    CHECK(b.GetReusedStateLoads() == reusedB + kFrames);
    CHECK(c.GetReusedStateLoads() == reusedC);
    CHECK(brimir::CompareCores(a, b).empty());
    CHECK(brimir::CompareCores(a, c).empty());
    CHECK((RunningState(b) == RunningState(c)));
    CHECK((SaveStateBytes(b) == SaveStateBytes(c)));

    // Once another state was loaded, the last saved one is decoded again
    const auto first = SaveStateBytes(b);
    const auto atFirst = RunningState(b);
    b.RunFrame();
    const auto second = SaveStateBytes(b);
    const auto atSecond = RunningState(b);
    REQUIRE_FALSE((atFirst == atSecond));
    const uint64_t reused = b.GetReusedStateLoads();
    REQUIRE(b.LoadState(first.data(), first.size()));
    CHECK((RunningState(b) == atFirst));
    REQUIRE(b.LoadState(second.data(), second.size()));
    CHECK((RunningState(b) == atSecond));
    CHECK(b.GetReusedStateLoads() == reused);
}

TEST_CASE("savestate round trip: unloading the content forgets the state just saved", "[core][savestate][unit]") {
    CoreWrapper core;
    StartRoundTripCore(core, 30);
    const auto saved = SaveStateBytes(core);
    const auto atSave = RunningState(core);
    core.RunFrame();
    core.UnloadGame();
    const uint64_t reused = core.GetReusedStateLoads();
    REQUIRE(core.LoadState(saved.data(), saved.size()));
    CHECK(core.GetReusedStateLoads() == reused); // decoded from its bytes
    CHECK((RunningState(core) == atSave));
}

TEST_CASE("savestate round trip: a rejected state leaves the running session unchanged", "[core][savestate][unit]") {
    CoreWrapper core;
    StartRoundTripCore(core, 30);
    const auto saved = SaveStateBytes(core); // the core keeps this one's decoded state
    const auto atSave = RunningState(core);
    const uint32_t compressedSize = SavedCompressedSize(saved);
    core.RunFrame();

    std::vector<uint8_t> bad = saved;
    size_t badSize = bad.size();
    bool reused = false;        // rejected after reusing the decoded state (the bytes are the ones just saved)
    bool savedLoadsAfter = true; // the session still loads the saved state afterwards
    const auto patchVersion = [&](uint32_t version) { std::memcpy(bad.data() + 4, &version, 4); };

    SECTION("corrupt LZ4 data") {
        // First sequence: no literals, a match 65535 bytes before the start of the output
        bad[16] = 0x0F;
        bad[17] = 0xFF;
        bad[18] = 0xFF;
        REQUIRE(std::memcmp(bad.data(), saved.data(), 19) != 0);
    }
    SECTION("LZ4 data cut short") {
        const uint32_t shorter = compressedSize - 1;
        std::memcpy(bad.data() + 12, &shorter, 4);
    }
    SECTION("a version newer than this build") {
        patchVersion(CoreWrapper::kSaveStateVersion + 1);
    }
    SECTION("a version before 4") {
        patchVersion(3);
    }
    SECTION("the saved state after the cartridge changed") {
        core.GetSaturn()->InsertCartridge<ymir::cart::DRAM8MbitCartridge>();
        reused = true;
        savedLoadsAfter = false;
    }
    SECTION("a cartridge the session does not have") {
        bad = RepackState(saved, CoreWrapper::kSaveStateVersion, [](ymir::savestate::SaveState& s) {
            s.scu.cartType = ymir::savestate::SCUSaveState::CartType::DRAM32Mbit;
            s.scu.cartData.assign(4 * 1024 * 1024, 0x5A);
        });
        badSize = bad.size();
    }
    SECTION("a Brimir extension field out of range") {
        bad = RepackState(saved, CoreWrapper::kSaveStateVersion,
                          [](ymir::savestate::SaveState& s) { s.brimir.vdp.VTimingField = 2; });
        badSize = bad.size();
    }
    SECTION("an invalid CD block mode bool") {
        bad = RepackState(saved, CoreWrapper::kSaveStateVersion,
                          [](ymir::savestate::SaveState& s) { std::memset(&s.cdblockLLE, 2, 1); });
        badSize = bad.size();
    }
    SECTION("a buffer shorter than the saved state") {
        badSize = 16 + static_cast<size_t>(compressedSize) - 1;
    }
    SECTION("a header only") {
        badSize = 16;
    }

    const size_t stateSize = core.GetStateSize(); // a cartridge inserted above changes it
    const auto before = RunningState(core);
    const auto cartBefore = core.GetSaturn()->GetCartridge().GetType();
    const uint64_t reusedBefore = core.GetReusedStateLoads();
    CHECK_FALSE(core.LoadState(bad.data(), badSize));
    CHECK(core.GetReusedStateLoads() == reusedBefore + (reused ? 1 : 0));
    CHECK((RunningState(core) == before));
    CHECK(core.GetSaturn()->GetCartridge().GetType() == cartBefore);
    CHECK(core.GetStateSize() == stateSize);

    core.RunFrame();
    REQUIRE(core.GetFramebuffer() != nullptr);
    if (savedLoadsAfter) {
        REQUIRE(core.LoadState(saved.data(), saved.size()));
        CHECK((RunningState(core) == atSave));
    }
    CHECK(core.GetStateSize() == stateSize);
}

TEST_CASE("savestate round trip: a state from another CD Block ROM or mode leaves the session unchanged",
          "[core][savestate][accuracy]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    const auto rom = StubCDBlockROM();
    const auto otherROM = StubCDBlockROM(1);
    AccuracySession lle("brimir_roundtrip_lle", true, &rom);
    AccuracySession hle("brimir_roundtrip_hle", false);
    AccuracySession other("brimir_roundtrip_other_rom", true, &otherROM);
    for (int i = 0; i < 20; ++i) {
        for (CoreWrapper* core : {&lle.core, &hle.core, &other.core}) {
            core->RunFrame();
        }
    }
    const auto lleState = SaveStateBytes(lle.core);
    // Each session just saved its own state too (kept for LoadState)
    for (CoreWrapper* core : {&hle.core, &other.core}) {
        (void)SaveStateBytes(*core);
    }

    const auto rejected = [](CoreWrapper& core, const std::vector<uint8_t>& state) {
        const auto before = RunningState(core);
        const size_t stateSize = core.GetStateSize();
        const bool lleBefore = core.IsCDBlockLLEActive();
        CHECK_FALSE(core.LoadState(state.data(), state.size()));
        CHECK((RunningState(core) == before));
        CHECK(core.GetStateSize() == stateSize);
        CHECK(core.IsCDBlockLLEActive() == lleBefore);
        core.RunFrame();
    };
    SECTION("another CD Block ROM") {
        rejected(other.core, lleState);
        CHECK(other.core.GetLastStateError().find("another CD Block ROM") != std::string::npos);
    }
    SECTION("low-level CD Block state in a high-level session") {
        rejected(hle.core, lleState);
    }
}
// ============================================================
// Android paths: unwritable save/temp locations and odd content paths
// ============================================================

namespace {

// What libretro hands the core: UTF-8 bytes
std::string Utf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

// Points temp_directory_path() at `path` (Windows: GetTempPath reads TMP, then TEMP; POSIX: TMPDIR)
class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::filesystem::path& path) {
        for (const Char* name : kVars) {
            const Char* old = Get(name);
            m_saved.push_back(old ? std::optional<String>(old) : std::nullopt);
            Set(name, path.native().c_str());
        }
    }
    ~ScopedTempDir() {
        for (size_t i = 0; i < std::size(kVars); ++i) {
            Set(kVars[i], m_saved[i] ? m_saved[i]->c_str() : nullptr);
        }
    }
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

private:
#ifdef _WIN32
    // The wide variants: the saved value (a user profile path) is restored intact whatever its characters
    using Char = wchar_t;
    using String = std::wstring;
    static constexpr const Char* kVars[] = {L"TMP", L"TEMP"};
    static const Char* Get(const Char* name) { return _wgetenv(name); }
    static void Set(const Char* name, const Char* value) { _wputenv_s(name, value ? value : L""); }
#else
    using Char = char;
    using String = std::string;
    static constexpr const Char* kVars[] = {"TMPDIR"};
    static const Char* Get(const Char* name) { return std::getenv(name); }
    static void Set(const Char* name, const Char* value) {
        if (value) {
            setenv(name, value, 1);
        } else {
            unsetenv(name);
        }
    }
#endif
    std::vector<std::optional<String>> m_saved;
};

// An audio CD in a scratch folder named `folder` (UTF-8 allowed), with system/ and the given disc and track names
struct AndroidPathContent {
    std::filesystem::path root;
    std::filesystem::path system;
    std::filesystem::path cue;

    AndroidPathContent(const std::u8string& folder, const std::u8string& cueName, const std::u8string& trackName) {
        root = std::filesystem::temp_directory_path() /
               std::filesystem::path(folder + u8"_" + std::filesystem::path(std::to_string(std::random_device{}())).u8string());
        std::filesystem::remove_all(root);
        system = root / "system";
        std::filesystem::create_directories(system);
        cue = root / std::filesystem::path(cueName);
        RtcContent::WriteAudioDisc(cue, std::filesystem::path(trackName));
    }
    ~AndroidPathContent() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};

std::unique_ptr<CoreWrapper> StartAndroidPathCore() {
    auto core = std::make_unique<CoreWrapper>();
    REQUIRE(core->Initialize());
    REQUIRE(core->LoadIPLFromFile(UsBiosFixture().string().c_str()));
    return core;
}

void RunFrames(CoreWrapper& core, int frames) {
    for (int i = 0; i < frames; ++i) {
        core.RunFrame();
    }
    REQUIRE(core.GetFramebuffer() != nullptr);
}

} // namespace

TEST_CASE("android-paths: a save directory that cannot be created does not stop loading", "[core][android-paths]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    AndroidPathContent content(u8"brimir_android_unwritable_saves", u8"audio.cue", u8"track.wav");
    // A regular file where a folder would have to be: no save directory can be created below it
    const auto blocker = content.root / "blocker";
    std::ofstream(blocker).put('x');
    const auto saves = blocker / "saves";

    const auto core = StartAndroidPathCore();
    bool backupCart = false;
    SECTION("internal backup RAM only") {}
    SECTION("with a backup memory cartridge") {
        core->SetCartridgeOverride(CartridgeChoice::Backup);
        backupCart = true;
    }
    bool loaded = false;
    REQUIRE_NOTHROW(loaded = core->LoadGame(Utf8(content.cue).c_str(), Utf8(saves).c_str(), Utf8(content.system).c_str()));
    INFO(core->GetLastError());
    REQUIRE(loaded);
    if (backupCart) {
        CHECK(core->GetSaturn()->GetCartridge().GetType() == ymir::cart::CartType::BackupMemory);
    }
    RunFrames(*core, 60);
    REQUIRE_NOTHROW(core->UnloadGame());
    std::error_code ec;
    CHECK_FALSE(std::filesystem::exists(saves, ec));
    // The failed writes are reported (the frontend logs them)
    const std::string srmError = core->TakeBackupRAMSaveError();
    INFO(srmError);
    CHECK_FALSE(srmError.empty());
    if (backupCart) {
        CHECK_FALSE(core->TakeCartridgeSaveError().empty());
    }
}

TEST_CASE("android-paths: no save directory and an unusable temp directory do not stop loading",
          "[core][android-paths]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    AndroidPathContent content(u8"brimir_android_no_temp", u8"audio.cue", u8"track.wav");
    const auto missing = content.root / "missing_tmp";

    const auto core = StartAndroidPathCore();
    bool backupCart = false;
    SECTION("internal backup RAM only") {}
    SECTION("with a backup memory cartridge") {
        core->SetCartridgeOverride(CartridgeChoice::Backup);
        backupCart = true;
    }
    ScopedTempDir tempDir(missing);
    {
        std::error_code ec;
        (void)std::filesystem::temp_directory_path(ec);
        REQUIRE(ec); // the precondition: the temp directory is unusable, as on Android
    }
    bool loaded = false;
    REQUIRE_NOTHROW(loaded = core->LoadGame(Utf8(content.cue).c_str(), nullptr, Utf8(content.system).c_str()));
    INFO(core->GetLastError());
    REQUIRE(loaded);
    // Reported at load: the core has nowhere to write its saves
    const std::string srmError = core->TakeBackupRAMSaveError();
    INFO(srmError);
    CHECK_FALSE(srmError.empty());
    if (backupCart) {
        CHECK(core->GetSaturn()->GetCartridge().GetType() == ymir::cart::CartType::BackupMemory);
        INFO(core->GetCartridgeDescription());
        CHECK(core->GetCartridgeDescription().find("not saved") != std::string::npos);
        CHECK_FALSE(core->GetLastCartridgeMessage().empty());
    }
    RunFrames(*core, 60);
    REQUIRE_NOTHROW(core->UnloadGame());
    std::error_code ec;
    CHECK_FALSE(std::filesystem::exists(missing, ec));
}

// What an Android app meets with no save directory: temp_directory_path() gives an existing folder it cannot write
// (/data/local/tmp). Only meaningful for a user the permission bits bind (not root): run it as the shell user or an app
// uid on a device (tools/android/emulator_tests.sh RUN_AS).
TEST_CASE("android-paths: no save directory and a temp directory that exists but is not writable do not stop loading",
          "[core][android-paths]") {
#ifdef _WIN32
    SKIP("POSIX permission bits");
#else
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    if (geteuid() == 0) {
        SKIP("running as root: the permission bits do not bind");
    }
    AndroidPathContent content(u8"brimir_android_readonly_tmp", u8"audio.cue", u8"track.wav");
    const auto readOnly = content.root / "readonly_tmp";
    std::filesystem::create_directories(readOnly);
    std::filesystem::permissions(readOnly, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec |
                                               std::filesystem::perms::group_read | std::filesystem::perms::group_exec |
                                               std::filesystem::perms::others_read | std::filesystem::perms::others_exec);
    // Writable again for the content folder's cleanup, whatever the outcome
    struct RestoreWrite {
        std::filesystem::path dir;
        ~RestoreWrite() {
            std::error_code ec;
            std::filesystem::permissions(dir, std::filesystem::perms::owner_all, std::filesystem::perm_options::add, ec);
        }
    } restore{readOnly};
    {
        const auto probe = readOnly / "probe";
        std::ofstream(probe).put('x');
        std::error_code ec;
        if (std::filesystem::exists(probe, ec)) {
            SKIP("the read-only folder is writable for this user");
        }
    }

    const auto core = StartAndroidPathCore();
    bool backupCart = false;
    SECTION("internal backup RAM only") {}
    SECTION("with a backup memory cartridge") {
        core->SetCartridgeOverride(CartridgeChoice::Backup);
        backupCart = true;
    }
    ScopedTempDir tempDir(readOnly);
    {
        std::error_code ec;
        const auto temp = std::filesystem::temp_directory_path(ec);
        REQUIRE_FALSE(ec); // the precondition: the temp directory exists (and is not writable), as on Android
        REQUIRE(temp == readOnly);
    }
    bool loaded = false;
    REQUIRE_NOTHROW(loaded = core->LoadGame(Utf8(content.cue).c_str(), nullptr, Utf8(content.system).c_str()));
    INFO(core->GetLastError());
    REQUIRE(loaded);
    if (backupCart) {
        CHECK(core->GetSaturn()->GetCartridge().GetType() == ymir::cart::CartType::BackupMemory);
    }
    RunFrames(*core, 60);
    REQUIRE_NOTHROW(core->UnloadGame());
    // Nothing was written, and the failed writes are reported (the frontend logs them)
    CHECK(std::filesystem::is_empty(readOnly));
    const std::string srmError = core->TakeBackupRAMSaveError();
    INFO(srmError);
    CHECK(srmError.find("could not write") != std::string::npos);
    if (backupCart) {
        const std::string cartError = core->TakeCartridgeSaveError();
        INFO(cartError);
        CHECK_FALSE(cartError.empty());
    }
#endif
}

TEST_CASE("android-paths: a content path with spaces and non-ASCII characters loads", "[core][android-paths]") {
    if (!std::filesystem::exists(UsBiosFixture())) {
        SKIP("US BIOS fixture missing");
    }
    // "Sega Rally ' e-acute Nihon": the folder, the CUE sheet and its track all carry the name
    const std::u8string name = u8"Sega Rally ' \u00e9 \u65e5\u672c";
    AndroidPathContent content(u8"brimir android " + name, name + u8".cue", name + u8" (Track 1).wav");
    const auto saves = content.root / std::filesystem::path(u8"saves \u00e9");

    const auto core = StartAndroidPathCore();
    bool backupCart = false;
    SECTION("internal backup RAM only") {}
    SECTION("with a backup memory cartridge") {
        core->SetCartridgeOverride(CartridgeChoice::Backup);
        backupCart = true;
    }
    bool loaded = false;
    REQUIRE_NOTHROW(loaded = core->LoadGame(Utf8(content.cue).c_str(), Utf8(saves).c_str(), Utf8(content.system).c_str()));
    INFO(core->GetLastError());
    REQUIRE(loaded);
    RunFrames(*core, 60);
    REQUIRE_NOTHROW(core->UnloadGame());
    // The core's own saves carry the content's name
    CHECK(std::filesystem::exists(saves / std::filesystem::path(name + u8".srm")));
    if (backupCart) {
        CHECK(std::filesystem::exists(saves / std::filesystem::path(name + u8".bcr")));
    }
    CHECK(core->TakeBackupRAMSaveError().empty());
    CHECK(core->TakeCartridgeSaveError().empty());
}

TEST_CASE("android-paths: a content URI fails to load with a reason", "[core][android-paths]") {
    using Catch::Matchers::ContainsSubstring;

    CoreWrapper core;
    REQUIRE(core.Initialize());
    const char* uri = "content://com.android.providers/document/1";
    bool loaded = true;
    REQUIRE_NOTHROW(loaded = core.LoadGame(uri, nullptr, nullptr));
    CHECK_FALSE(loaded);
    CHECK_FALSE(core.IsGameLoaded());
    CHECK_THAT(core.GetLastError(), ContainsSubstring(uri));
    CHECK_THAT(core.GetLastError(), ContainsSubstring("file path"));
    REQUIRE(core.IsInitialized());
}


// ============================================================
// Disc swap and state callbacks: no exception crosses the libretro boundary
// (libretro.cpp is not part of brimir_tests: these cover the CoreWrapper calls its callbacks make)
// ============================================================

namespace {

// A path whose status check fails with an error other than "not found" (std::filesystem::exists without an error code
// throws for it): a link that points at itself through a second link (ELOOP on POSIX; a junction pair on Windows,
// where creating a symbolic link needs a privilege). Empty when the link loop cannot be made here.
std::filesystem::path LinkLoopPath(const std::filesystem::path& dir) {
    const std::filesystem::path a = dir / "loop_a";
    std::error_code ec;
#ifdef _WIN32
    const std::string command = "\"cd /d \"" + dir.string() +
                                "\" && mkdir loop_a && mklink /J loop_b loop_a >nul && rmdir loop_a && "
                                "mklink /J loop_a loop_b >nul\" 2>nul";
    if (std::system(command.c_str()) != 0) {
        return {};
    }
#else
    const std::filesystem::path b = dir / "loop_b";
    std::filesystem::create_directory_symlink(b, a, ec);
    if (ec) {
        return {};
    }
    std::filesystem::create_directory_symlink(a, b, ec);
    if (ec) {
        return {};
    }
#endif
    (void)std::filesystem::exists(a, ec);
    return ec ? a : std::filesystem::path{};
}

#ifndef _WIN32
// Longer than any POSIX file system takes (ENAMETOOLONG)
std::filesystem::path OverlongPath(const std::filesystem::path& dir) {
    std::filesystem::path path = dir;
    for (int i = 0; i < 200; ++i) {
        path /= std::string(200, 'a');
    }
    return path / "disc.cue";
}
#endif

struct ScratchDir {
    std::filesystem::path root;
    explicit ScratchDir(const char* name) {
        root = std::filesystem::temp_directory_path() / (std::string(name) + "_" + std::to_string(std::random_device{}()));
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
    }
    ~ScratchDir() {
        // Windows: a junction is removed as a link, not followed
        std::error_code ec;
        std::filesystem::remove(root / "loop_a", ec);
        std::filesystem::remove(root / "loop_b", ec);
        std::filesystem::remove_all(root, ec);
    }
};

// A core with one playlist entry `path`, as the frontend's replace_image_index builds it
void AddDisc(CoreWrapper& core, const std::filesystem::path& path) {
    REQUIRE(core.AddDiscIndex());
    REQUIRE(core.ReplaceDiscIndex(static_cast<unsigned>(core.GetNumDiscs() - 1), path.string().c_str()));
}

} // namespace

TEST_CASE("android-paths: SetDiscIndex with an unreadable disc path fails with a reason, without throwing",
          "[core][android-paths]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    ScratchDir scratch("brimir_unreadable_disc_4b");
    std::filesystem::path path;
    SECTION("a link loop") {
        path = LinkLoopPath(scratch.root);
        if (path.empty()) {
            SKIP("cannot create a link loop here");
        }
    }
#ifndef _WIN32
    SECTION("a path longer than the file system takes") {
        path = OverlongPath(scratch.root);
    }
#endif
    // Catch2 runs the case again after a section skips, to look for others: with no other section (Windows) that run
    // gets here with no path. MinGW's libstdc++ reports a junction loop as existing, without an error.
    if (path.empty()) {
        SKIP("cannot create a link loop here");
    }
    // The precondition: the check itself fails (a not-found answer would be the old, harmless path)
    std::error_code ec;
    (void)std::filesystem::exists(path, ec);
    REQUIRE(ec);
    CHECK_THROWS(std::filesystem::exists(path));

    AddDisc(core, path);
    bool swapped = true;
    REQUIRE_NOTHROW(swapped = core.SetDiscIndex(0));
    CHECK_FALSE(swapped);
    INFO(core.GetLastError());
    CHECK_FALSE(core.GetLastError().empty());
    CHECK(core.GetCurrentDiscIndex() == 0);
}

TEST_CASE("android-paths: SetDiscIndex with a missing disc file fails with a reason", "[core][android-paths]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    AddDisc(core, std::filesystem::temp_directory_path() / "brimir_no_such_disc_4b.cue");
    bool swapped = true;
    REQUIRE_NOTHROW(swapped = core.SetDiscIndex(0));
    CHECK_FALSE(swapped);
    CHECK_FALSE(core.GetLastError().empty());
}

TEST_CASE("android-paths: SetDiscIndex with a file that is not a disc image fails, without throwing",
          "[core][android-paths]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    ScratchDir scratch("brimir_bad_disc_4b");
    const auto& root = scratch.root;

    std::filesystem::path disc;
    SECTION("a CUE sheet of garbage") {
        disc = root / "garbage.cue";
        std::ofstream(disc, std::ios::binary) << "this is not a cue sheet\n\x01\x02\x03\xff\xfe";
    }
    SECTION("an empty file") {
        disc = root / "empty.cue";
        std::ofstream(disc, std::ios::binary);
    }
    SECTION("a CUE sheet whose track is missing") {
        disc = root / "missing_track.cue";
        std::ofstream(disc, std::ios::binary) << "FILE \"nope.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n";
    }
    SECTION("a CUE sheet whose track cannot be examined (the loader's file checks throw)") {
        if (LinkLoopPath(root).empty()) {
            SKIP("cannot create a link loop here");
        }
        disc = root / "loop_track.cue";
        std::ofstream(disc, std::ios::binary)
            << "FILE \"loop_a\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n";
    }
    SECTION("a folder named like a disc image") {
        disc = root / "folder.cue";
        std::filesystem::create_directories(disc);
    }
    SECTION("an image of a few bytes") {
        disc = root / "tiny.iso";
        std::ofstream(disc, std::ios::binary) << "CD001";
    }
    INFO(disc.string());
    AddDisc(core, disc);
    bool swapped = true;
    REQUIRE_NOTHROW(swapped = core.SetDiscIndex(0));
    CHECK_FALSE(swapped);
    INFO(core.GetLastError());
    CHECK_FALSE(core.GetLastError().empty());
    CHECK(core.GetCurrentDiscIndex() == 0);
}

TEST_CASE("android-paths: the state and disc-list calls behind the libretro callbacks do not throw",
          "[core][android-paths]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    std::vector<uint8_t> garbage(4096, 0xA5);
    char text[16];
    REQUIRE_NOTHROW(core.GetStateSize());
    REQUIRE_NOTHROW(core.SaveState(garbage.data(), 4));
    REQUIRE_NOTHROW(core.SaveState(nullptr, 0));
    REQUIRE_NOTHROW(core.LoadState(garbage.data(), garbage.size()));
    REQUIRE_NOTHROW(core.LoadState(nullptr, 0));
    CHECK_FALSE(core.LoadState(garbage.data(), garbage.size()));
    REQUIRE_NOTHROW(core.SetEjectState(true));
    REQUIRE_NOTHROW(core.GetEjectState());
    REQUIRE_NOTHROW(core.GetNumDiscs());
    REQUIRE_NOTHROW(core.GetCurrentDiscIndex());
    REQUIRE_NOTHROW(core.AddDiscIndex());
    REQUIRE_NOTHROW(core.ReplaceDiscIndex(0, "x.cue"));
    REQUIRE_NOTHROW(core.GetDiscPath(0, text, sizeof text));
    REQUIRE_NOTHROW(core.GetDiscLabel(0, text, sizeof text));
    REQUIRE_NOTHROW(core.SetInitialDisc(0, "x.cue"));
}
