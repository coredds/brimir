// Widescreen hacks and the game-start gate in CoreWrapper. A synthetic disc carries the product number of a game in
// the widescreen table; with Ymir's null IPL program the BIOS never starts it, so the gate stays closed unless a test
// opens it (SetGameStartedForTesting).

#include "catch_amalgamated.hpp"

#include <brimir/core_wrapper.hpp>
#include <brimir/savestate_codec.hpp>
#include <brimir/widescreen.hpp>

#include <lz4.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using brimir::CoreWrapper;

namespace {

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const char *name) : path(std::filesystem::temp_directory_path() / name) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

// A 16-sector ISO whose first sector holds a Saturn header with this product number (10 characters).
std::filesystem::path WriteDisc(const std::filesystem::path &dir, std::string product) {
    std::vector<char> image(16 * 2048, 0);
    product.resize(10, ' ');
    const std::string fields = "SEGA SEGASATURN SEGA TP T-000   " + product + "V1.000  19950101CD-1/1  ";
    std::copy(fields.begin(), fields.end(), image.begin());
    const std::string area = "JTUE            ";
    std::copy(area.begin(), area.end(), image.begin() + 0x40);
    const auto path = dir / "disc.iso";
    std::ofstream out(path, std::ios::binary);
    out.write(image.data(), static_cast<std::streamsize>(image.size()));
    return path;
}

struct Session {
    TempDir dir;
    CoreWrapper core;
    explicit Session(const char *product, const char *name = "brimir_widescreen_core") : dir(name) {
        REQUIRE(core.Initialize());
        const auto disc = WriteDisc(dir.path, product);
        REQUIRE(core.LoadGame(disc.string().c_str(), dir.path.string().c_str(), dir.path.string().c_str()));
    }
    std::array<uint8_t, 1 << 20> &High() {
        return core.GetSaturn()->mem.WRAMHigh;
    }
    // Sega Rally Championship (USA)'s values at 0x0601013C, which its hack replaces
    void PutRallyOriginals() {
        const std::array<uint8_t, 4> original{0x00, 0x01, 0x10, 0x00};
        std::copy(original.begin(), original.end(), High().begin() + 0x1013C);
    }
    uint32_t RallyLong() {
        const auto *p = High().data() + 0x1013C;
        return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3];
    }
    std::vector<uint8_t> Save() {
        std::vector<uint8_t> state(core.GetStateSize());
        REQUIRE(core.SaveState(state.data(), state.size()));
        return state;
    }
};

// Decodes a BRI2 state, patches it and repacks it as a version 12 state (without the bridge state).
template <typename Patch>
std::vector<uint8_t> RepackAsVersion12(const std::vector<uint8_t> &saved, Patch &&patch) {
    uint32_t payloadSize = 0;
    uint32_t compressedSize = 0;
    std::memcpy(&payloadSize, saved.data() + 8, 4);
    std::memcpy(&compressedSize, saved.data() + 12, 4);
    std::vector<uint8_t> payload(payloadSize);
    REQUIRE(LZ4_decompress_safe(reinterpret_cast<const char *>(saved.data() + 16),
                                reinterpret_cast<char *>(payload.data()), static_cast<int>(compressedSize),
                                static_cast<int>(payload.size())) == static_cast<int>(payload.size()));
    auto state = std::make_unique<ymir::savestate::SaveState>();
    REQUIRE(brimir::DecodeSaveState(payload, *state));
    patch(*state);
    REQUIRE(brimir::EncodeSaveState(*state, payload));
    payload.resize(payload.size() - sizeof(ymir::savestate::BrimirSaveState) +
                   ymir::savestate::kBrimirSaveStateV12Size);
    std::vector<uint8_t> buf(16 + LZ4_compressBound(static_cast<int>(payload.size())));
    const int compressed =
        LZ4_compress_default(reinterpret_cast<const char *>(payload.data()), reinterpret_cast<char *>(buf.data() + 16),
                             static_cast<int>(payload.size()), static_cast<int>(buf.size() - 16));
    REQUIRE(compressed > 0);
    const uint32_t header[4] = {0x32524942, 12, static_cast<uint32_t>(payload.size()),
                                static_cast<uint32_t>(compressed)};
    std::memcpy(buf.data(), header, sizeof(header));
    buf.resize(16 + static_cast<size_t>(compressed));
    return buf;
}

} // namespace

TEST_CASE("Without a disc to boot, cheats apply from the first frame", "[widescreen][gate][core]") {
    CoreWrapper core;
    REQUIRE(core.Initialize());
    CHECK(core.CheatsMayApply());
    CHECK(core.GetWidescreenHack() == nullptr);
}

TEST_CASE("Widescreen hack waits until the BIOS has started the game", "[widescreen][gate][core]") {
    Session s("MK-81207");
    REQUIRE(s.core.GetWidescreenHack() != nullptr);
    CHECK(s.core.GetWidescreenHack()->title == "Sega Rally Championship");
    CHECK_FALSE(s.core.IsWidescreenHackActive()); // off by default
    CHECK_FALSE(s.core.CheatsMayApply());

    s.core.SetWidescreenHack(true);
    CHECK(s.core.IsWidescreenHackActive());
    s.PutRallyOriginals();
    s.core.RunFrame();
    s.core.RunFrame();
    CHECK_FALSE(s.core.CheatsMayApply()); // the null IPL never reaches IP.BIN
    CHECK(s.RallyLong() == 0x00011000);

    s.core.SetGameStartedForTesting(true);
    CHECK(s.core.CheatsMayApply());
    s.core.RunFrame();
    CHECK(s.RallyLong() == 0x0000CC00);
}

TEST_CASE("Turning the widescreen hack off puts the game's values back", "[widescreen][core]") {
    Session s("MK-81207");
    s.core.SetWidescreenHack(true);
    s.core.SetGameStartedForTesting(true);
    s.PutRallyOriginals();
    s.core.RunFrame();
    REQUIRE(s.RallyLong() == 0x0000CC00);
    s.core.SetWidescreenHack(false);
    CHECK(s.RallyLong() == 0x00011000);
    s.core.RunFrame();
    CHECK(s.RallyLong() == 0x00011000);
}

TEST_CASE("Turning the widescreen hack off before the game has started writes nothing", "[widescreen][gate][core]") {
    // After a reset the BIOS boot animation uses that memory again: the hack's values there are not the hack's
    Session s("MK-81207");
    s.core.SetWidescreenHack(true);
    s.core.SetGameStartedForTesting(true);
    s.PutRallyOriginals();
    s.core.RunFrame();
    REQUIRE(s.RallyLong() == 0x0000CC00);
    s.core.Reset();
    s.PutRallyOriginals(); // what the animation holds there, written as the hack's own values
    std::copy_n(std::array<uint8_t, 4>{0x00, 0x00, 0xCC, 0x00}.begin(), 4, s.High().begin() + 0x1013C);
    s.core.SetWidescreenHack(false);
    CHECK(s.RallyLong() == 0x0000CC00);
}

TEST_CASE("Inserting a disc after a reset with no disc waits for the game again", "[widescreen][gate][core]") {
    Session s("MK-81207");
    REQUIRE(s.core.GetNumDiscs() >= 1);
    REQUIRE(s.core.SetDiscIndex(static_cast<unsigned>(s.core.GetNumDiscs()))); // "No disc"
    CHECK(s.core.GetWidescreenHack() == nullptr); // follows the disc in the drive
    s.core.Reset();
    CHECK(s.core.CheatsMayApply()); // nothing to boot: the BIOS menu
    REQUIRE(s.core.SetDiscIndex(0));
    CHECK_FALSE(s.core.CheatsMayApply()); // the BIOS boots the disc
    CHECK(s.core.GetWidescreenHack() != nullptr);
}

TEST_CASE("A disc with no widescreen hack is left alone", "[widescreen][core]") {
    Session s("T-99999");
    CHECK(s.core.GetWidescreenHack() == nullptr);
    s.core.SetWidescreenHack(true);
    CHECK_FALSE(s.core.IsWidescreenHackActive());
}

TEST_CASE("Display aspect ratio follows the widescreen hack and the Aspect Ratio option", "[widescreen][core]") {
    constexpr float kStandard = 4.0f / 3.0f;
    constexpr float kWide = 16.0f / 9.0f;
    SECTION("a game with a hack") {
        Session s("MK-81207");
        CHECK(s.core.GetDisplayAspectRatio() == kStandard);
        s.core.SetWidescreenHack(true);
        s.core.SetGameStartedForTesting(true);
        s.PutRallyOriginals();
        CHECK(s.core.GetDisplayAspectRatio() == kWide); // Auto
        s.core.SetAspectRatioMode(CoreWrapper::AspectRatioMode::Standard);
        CHECK(s.core.GetDisplayAspectRatio() == kStandard);
        s.core.SetAspectRatioMode(CoreWrapper::AspectRatioMode::Auto);
        s.core.SetRotation(90);
        CHECK(s.core.GetDisplayAspectRatio() == 1.0f / kWide);
    }
    SECTION("a game without one (a patched disc image)") {
        Session s("T-99999");
        s.core.SetWidescreenHack(true);
        CHECK(s.core.GetDisplayAspectRatio() == kStandard);
        s.core.SetAspectRatioMode(CoreWrapper::AspectRatioMode::Wide);
        CHECK(s.core.GetDisplayAspectRatio() == kWide);
    }
}

TEST_CASE("Aspect Ratio Auto shows 16:9 only while the game runs the code the hack patches", "[widescreen][core]") {
    constexpr float kStandard = 4.0f / 3.0f;
    constexpr float kWide = 16.0f / 9.0f;
    Session s("MK-81207");
    s.core.SetWidescreenHack(true);
    s.PutRallyOriginals();
    // The BIOS boot (and its license screen) is not the game's picture
    CHECK(s.core.GetDisplayAspectRatio() == kStandard);
    s.core.SetGameStartedForTesting(true);
    CHECK(s.core.GetDisplayAspectRatio() == kWide);
    s.core.RunFrame(); // patched
    CHECK(s.core.GetDisplayAspectRatio() == kWide);
    // A verified hack whose code is not there (another revision): the game draws 4:3
    std::fill_n(s.High().begin() + 0x1013C, 4, uint8_t{0x77});
    CHECK(s.core.GetDisplayAspectRatio() == kStandard);
    // An explicit 16:9 still applies
    s.core.SetAspectRatioMode(CoreWrapper::AspectRatioMode::Wide);
    CHECK(s.core.GetDisplayAspectRatio() == kWide);
}

TEST_CASE("Unverified widescreen hacks show 16:9 once the game runs", "[widescreen][core]") {
    Session s("MK81207-50"); // Sega Rally Championship (Europe), as the 10-character header field holds it
    s.core.SetWidescreenHack(true);
    CHECK(s.core.GetDisplayAspectRatio() == 4.0f / 3.0f);
    s.core.SetGameStartedForTesting(true);
    CHECK(s.core.GetDisplayAspectRatio() == 16.0f / 9.0f);
}

TEST_CASE("A reset makes cheats wait for the game again", "[widescreen][gate][core]") {
    Session s("MK-81207");
    s.core.SetGameStartedForTesting(true);
    REQUIRE(s.core.CheatsMayApply());
    s.core.Reset(); // the BIOS boots again, with the game still in RAM
    CHECK_FALSE(s.core.CheatsMayApply());
}

TEST_CASE("A save state keeps whether the game had started", "[widescreen][gate][core][savestate]") {
    Session s("MK-81207");
    const auto booting = s.Save();
    s.core.SetGameStartedForTesting(true);
    const auto started = s.Save();

    REQUIRE(s.core.LoadState(booting.data(), booting.size()));
    CHECK_FALSE(s.core.CheatsMayApply());
    REQUIRE(s.core.LoadState(started.data(), started.size()));
    CHECK(s.core.CheatsMayApply());
}

TEST_CASE("A version 12 state rebuilds the game-start gate from the state", "[widescreen][gate][core][savestate]") {
    Session s("MK-81207");
    s.core.SetGameStartedForTesting(true);
    const auto saved = s.Save();

    SECTION("the master SH-2 in BIOS ROM: not started") {
        const auto v12 = RepackAsVersion12(saved, [](ymir::savestate::SaveState &st) { st.msh2.PC = 0x00004300; });
        REQUIRE(s.core.LoadState(v12.data(), v12.size()));
        CHECK_FALSE(s.core.CheatsMayApply());
    }
    SECTION("the master SH-2 in IP.BIN's code: started") {
        const auto v12 = RepackAsVersion12(saved, [](ymir::savestate::SaveState &st) { st.msh2.PC = 0x060023F0; });
        REQUIRE(s.core.LoadState(v12.data(), v12.size()));
        CHECK(s.core.CheatsMayApply());
    }
    SECTION("the master SH-2 in the game's program: started only with IP.BIN in RAM") {
        static constexpr std::string_view kHwId = "SEGA SEGASATURN ";
        const auto withIP = RepackAsVersion12(saved, [](ymir::savestate::SaveState &st) {
            st.msh2.PC = 0x0603912C;
            std::copy(kHwId.begin(), kHwId.end(), st.system.WRAMHigh.begin() + 0x2000);
        });
        REQUIRE(s.core.LoadState(withIP.data(), withIP.size()));
        CHECK(s.core.CheatsMayApply());
        const auto withoutIP = RepackAsVersion12(saved, [](ymir::savestate::SaveState &st) {
            st.msh2.PC = 0x0603912C;
            std::fill_n(st.system.WRAMHigh.begin() + 0x2000, 16, uint8_t{0});
        });
        REQUIRE(s.core.LoadState(withoutIP.data(), withoutIP.size()));
        CHECK_FALSE(s.core.CheatsMayApply()); // the boot animation runs there before IP.BIN is loaded
    }
}

TEST_CASE("Loading a state saved with the other Widescreen Hack setting warns", "[widescreen][core][savestate]") {
    Session s("MK-81207");
    s.core.SetWidescreenHack(true);
    const auto saved = s.Save();
    s.core.SetWidescreenHack(false);
    REQUIRE(s.core.LoadState(saved.data(), saved.size()));
    CHECK(s.core.GetLastStateWarning().find("Widescreen Hack was on in the saving session, off here") !=
          std::string::npos);
}

TEST_CASE("The Widescreen Hack setting does not matter for a game without a hack", "[widescreen][core][savestate]") {
    Session s("T-99999");
    s.core.SetWidescreenHack(true);
    const auto saved = s.Save();
    s.core.SetWidescreenHack(false);
    REQUIRE(s.core.LoadState(saved.data(), saved.size()));
    CHECK(s.core.GetLastStateWarning().find("Widescreen") == std::string::npos);
}
