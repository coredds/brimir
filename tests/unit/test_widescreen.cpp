// Widescreen hacks (brimir/widescreen.hpp): the table from the SegaXtreme thread and the guarded applier.

#include "catch_amalgamated.hpp"

#include <brimir/widescreen.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace brimir;

namespace {

constexpr size_t kHalf = 0x100000;

struct WorkRam {
    std::vector<uint8_t> low = std::vector<uint8_t>(kHalf, 0);
    std::vector<uint8_t> high = std::vector<uint8_t>(kHalf, 0);
    std::span<uint8_t, kHalf> Low() {
        return std::span<uint8_t, kHalf>(low.data(), kHalf);
    }
    std::span<uint8_t, kHalf> High() {
        return std::span<uint8_t, kHalf>(high.data(), kHalf);
    }
    uint8_t &At(uint32_t address) {
        return address >= 0x06000000 ? high[address & (kHalf - 1)] : low[address - 0x00200000];
    }
    uint16_t Word(uint32_t address) {
        return static_cast<uint16_t>((At(address) << 8) | At(address + 1));
    }
};

bool InWorkRam(uint32_t address) {
    return (address >= 0x00200000 && address < 0x00300000) || (address >= 0x06000000 && address < 0x06100000);
}

} // namespace

TEST_CASE("Widescreen hack table is well formed", "[widescreen]") {
    const auto hacks = AllWidescreenHacks();
    REQUIRE(hacks.size() >= 30);
    std::set<std::pair<std::string, std::string>> keys;
    for (const auto &hack : hacks) {
        CAPTURE(hack.title, hack.region, hack.product);
        CHECK(!hack.title.empty());
        CHECK((hack.region == "Japan" || hack.region == "USA" || hack.region == "Europe"));
        CHECK(keys.insert({NormalizeProductNumber(hack.product), std::string(hack.disc)}).second);
        REQUIRE(!hack.writes.empty());
        if (hack.condition) {
            CHECK(InWorkRam(hack.condition->address));
            CHECK(hack.condition->address % 2 == 0);
        }
        for (const auto &write : hack.writes) {
            CAPTURE(write.address);
            CHECK(InWorkRam(write.address));
            CHECK((write.size == 1 || write.size == 2));
            if (write.size == 2) {
                CHECK(write.address % 2 == 0);
            } else {
                CHECK(write.value <= 0xFF);
                CHECK(write.original.value_or(0) <= 0xFF);
            }
            // Verified hacks are guarded by the value read in the game; the others have none to guard with
            CHECK(write.original.has_value() == hack.verified);
        }
    }
}

TEST_CASE("Widescreen product numbers are normalized", "[widescreen]") {
    CHECK(NormalizeProductNumber("MK-81207  ") == "81207");
    CHECK(NormalizeProductNumber("mk81207-50") == "8120750");
    CHECK(NormalizeProductNumber("T-16103H-50") == "T16103H50");
    CHECK(NormalizeProductNumber("GS-9047") == "GS9047");
    CHECK(NormalizeProductNumber("") == "");
}

TEST_CASE("Widescreen hacks are found by the disc's product number", "[widescreen]") {
    const auto *rally = FindWidescreenHack("MK-81207  ", "CD-1/1  ");
    REQUIRE(rally != nullptr);
    CHECK(rally->title == "Sega Rally Championship");
    CHECK(rally->region == "USA");
    CHECK(rally->verified);

    const auto *rallyEU = FindWidescreenHack("MK-81207-50", "CD-1/1");
    REQUIRE(rallyEU != nullptr);
    CHECK(rallyEU->region == "Europe");
    CHECK_FALSE(rallyEU->verified);
    // The header's product number field is 10 characters: European Sega discs drop the first dash
    CHECK(FindWidescreenHack("MK81207-50", "CD-1/1") == rallyEU);

    // Last Bronx (Japan): the codes are for the arcade disc only
    const auto *bronx = FindWidescreenHack("GS-9152", "CD-1/2");
    REQUIRE(bronx != nullptr);
    CHECK(bronx->region == "Japan");
    CHECK(FindWidescreenHack("GS-9152", "CD-2/2") == nullptr);

    CHECK(FindWidescreenHack("T-12345G", "CD-1/1") == nullptr);
    CHECK(FindWidescreenHack("", "") == nullptr);
}

TEST_CASE("Verified widescreen hacks write only over the game's original values", "[widescreen]") {
    const auto *rally = FindWidescreenHack("MK-81207", "");
    REQUIRE(rally != nullptr);

    SECTION("memory that is not the game's code is left alone (the BIOS boot, another revision)") {
        WorkRam ram;
        ApplyWidescreenHack(*rally, ram.Low(), ram.High());
        CHECK(std::all_of(ram.high.begin(), ram.high.end(), [](uint8_t b) { return b == 0; }));
    }
    SECTION("over the original: patched, stays patched, and reverts") {
        WorkRam ram;
        const std::array<uint8_t, 4> original{0x00, 0x01, 0x10, 0x00};
        std::copy(original.begin(), original.end(), &ram.At(0x0601013C));
        ApplyWidescreenHack(*rally, ram.Low(), ram.High());
        CHECK(ram.Word(0x0601013C) == 0x0000);
        CHECK(ram.Word(0x0601013E) == 0xCC00);
        ApplyWidescreenHack(*rally, ram.Low(), ram.High());
        CHECK(ram.Word(0x0601013E) == 0xCC00);
        RevertWidescreenHack(*rally, ram.Low(), ram.High());
        CHECK(ram.Word(0x0601013C) == 0x0001);
        CHECK(ram.Word(0x0601013E) == 0x1000);
    }
}

TEST_CASE("A verified widescreen hack applies only where all of its originals are", "[widescreen]") {
    // Each byte alone is a weak guard: Last Bronx (USA) replaces a 0x00 at 0x0601C512, which zeroed memory has. The
    // hack's guarded writes are checked together: each must hold its original or its value.
    const auto *bronx = FindWidescreenHack("MK-81078", "");
    REQUIRE(bronx != nullptr);
    WorkRam ram;
    ApplyWidescreenHack(*bronx, ram.Low(), ram.High());
    CHECK(std::all_of(ram.high.begin(), ram.high.end(), [](uint8_t b) { return b == 0; }));

    // With the game's code: applied
    ram.At(0x060158EE) = 0xA3;
    ram.At(0x0601C511) = 0x48;
    ApplyWidescreenHack(*bronx, ram.Low(), ram.High());
    CHECK(ram.At(0x060158EE) == 0x7A);
    CHECK(ram.At(0x0601C511) == 0x00);
    CHECK(ram.At(0x0601C512) == 0x02);
}

TEST_CASE("A verified widescreen hack is reverted only where all of its writes are in place", "[widescreen]") {
    // Sega Rally Championship (USA) writes 0x00 at 0x0601013D: a 0x00 there alone is not the hack
    const auto *rally = FindWidescreenHack("MK-81207", "");
    REQUIRE(rally != nullptr);
    WorkRam ram;
    const std::array<uint8_t, 4> other{0x00, 0x00, 0x55, 0x00};
    std::copy(other.begin(), other.end(), &ram.At(0x0601013C));
    RevertWidescreenHack(*rally, ram.Low(), ram.High());
    CHECK(ram.Word(0x0601013C) == 0x0000);
    CHECK(ram.Word(0x0601013E) == 0x5500);
}

TEST_CASE("D-Xhird is found by both of its serials", "[widescreen]") {
    // Redump lists the same disc image under 610-6605 and T-10307G
    const auto *a = FindWidescreenHack("610-6605", "");
    const auto *b = FindWidescreenHack("T-10307G", "");
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(a->title == "D-Xhird");
    CHECK(b->title == "D-Xhird");
}

TEST_CASE("Unverified widescreen hacks write unconditionally and are not reverted", "[widescreen]") {
    const std::array<WidescreenWrite, 3> writes{{
        {0x06001000, 2, 0x1234, std::nullopt},
        {0x06001003, 1, 0x00AB, std::nullopt},
        {0x00200010, 2, 0xBEEF, std::nullopt},
    }};
    const WidescreenHack hack{"T-0000G", "", "Test", "Japan", false, std::nullopt, writes};
    WorkRam ram;
    ApplyWidescreenHack(hack, ram.Low(), ram.High());
    CHECK(ram.Word(0x06001000) == 0x1234); // Saturn (big-endian) byte order
    CHECK(ram.At(0x06001003) == 0xAB);
    CHECK(ram.Word(0x00200010) == 0xBEEF);
    RevertWidescreenHack(hack, ram.Low(), ram.High());
    CHECK(ram.Word(0x06001000) == 0x1234);
}

TEST_CASE("A widescreen hack's condition gates all of its writes", "[widescreen]") {
    // As the Action Replay applies one condition: every write of the code list depends on it
    const std::array<WidescreenWrite, 2> writes{{
        {0x06086909, 1, 0x0000, std::nullopt},
        {0x0608690A, 1, 0x00C0, std::nullopt},
    }};
    const WidescreenHack hack{"T-0000G", "", "Test", "Japan", false, WidescreenCondition{0x06086908, 0x0001}, writes};
    WorkRam ram;
    SECTION("false: nothing written") {
        ApplyWidescreenHack(hack, ram.Low(), ram.High());
        CHECK(ram.Word(0x06086908) == 0x0000);
        CHECK(ram.At(0x0608690A) == 0x00);
    }
    SECTION("true: all written") {
        ram.At(0x06086909) = 0x01;
        ApplyWidescreenHack(hack, ram.Low(), ram.High());
        CHECK(ram.Word(0x06086908) == 0x0000);
        CHECK(ram.At(0x0608690A) == 0xC0);
    }
}
