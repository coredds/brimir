// GameStartGate: cheats and widescreen hacks wait until the BIOS has started the game (brimir/game_start_gate.hpp).
// The PCs below were sampled at frame starts while booting Sega Rally Championship (USA) on the US BIOS and Daytona
// USA - Circuit Edition (Japan) on the Japanese BIOS v1.01.

#include "catch_amalgamated.hpp"

#include <brimir/game_start_gate.hpp>

#include <cstdint>
#include <initializer_list>

using brimir::GameStartGate;
using brimir::GameStartFallbackRule;

namespace {

// BIOS ROM, the boot animation (US and JP), the BIOS system area below IP.BIN, Low Work RAM
constexpr std::initializer_list<uint32_t> kBiosBootPCs = {0x00000200, 0x00004300, 0x060136B8, 0x06039AD6, 0x0603A532,
                                                         0x06010090, 0x0601124C, 0x0602E538, 0x060111A8, 0x06000144,
                                                         0x00286530};

} // namespace

TEST_CASE("Game start gate stays closed through the BIOS boot", "[cheats][gate]") {
    const uint32_t ipSize = GENERATE(0x8000u, 0x2000u);
    CAPTURE(ipSize);
    GameStartGate gate;
    gate.Arm(ipSize);
    for (const uint32_t pc : kBiosBootPCs) {
        CAPTURE(pc);
        gate.Sample(pc);
        CHECK_FALSE(gate.IsOpen());
    }
}

TEST_CASE("Game start gate opens at the license screen and stays open", "[cheats][gate]") {
    const uint32_t ipSize = GENERATE(0x8000u, 0x2000u);
    CAPTURE(ipSize);
    GameStartGate gate;
    gate.Arm(ipSize);
    gate.Sample(0x0601124C); // the animation
    gate.Sample(0x060023F0); // IP.BIN's code (US); JP: 0x060023F2
    CHECK(gate.IsOpen());
    gate.Sample(0x00004300); // a BIOS call from the game does not close it
    gate.Sample(0x0603912C);
    CHECK(gate.IsOpen());
}

TEST_CASE("Game start gate closes again when armed (a reset)", "[cheats][gate]") {
    GameStartGate gate;
    gate.Arm(0x8000);
    gate.Sample(0x060023F2);
    REQUIRE(gate.IsOpen());
    gate.Arm(0x8000);
    CHECK_FALSE(gate.IsOpen());
    gate.Sample(0x0601124C); // the animation again, with the old game still in RAM
    CHECK_FALSE(gate.IsOpen());
}

TEST_CASE("Game start gate checks the IP.BIN range after the bus mask", "[cheats][gate]") {
    GameStartGate gate;
    gate.Arm(0x8000);
    gate.Sample(0x260023F0); // uncached mirror
    CHECK(gate.IsOpen());
}

TEST_CASE("Game start gate bounds IP.BIN's size", "[cheats][gate]") {
    SECTION("a size of 0 still covers the first 4 KiB") {
        GameStartGate gate;
        gate.Arm(0);
        gate.Sample(0x06002F00);
        CHECK(gate.IsOpen());
    }
    SECTION("a size past 32 KiB does not reach the boot animation") {
        GameStartGate gate;
        gate.Arm(0x100000);
        gate.Sample(0x06010090);
        CHECK_FALSE(gate.IsOpen());
        gate.Sample(0x06009FFE); // the last instruction of a 32 KiB IP.BIN
        CHECK(gate.IsOpen());
    }
    SECTION("one byte past IP.BIN") {
        GameStartGate gate;
        gate.Arm(0x2000);
        gate.Sample(0x06004000);
        CHECK_FALSE(gate.IsOpen());
    }
}

TEST_CASE("Game start gate without a disc to boot is always open", "[cheats][gate]") {
    GameStartGate gate;
    gate.OpenAlways();
    CHECK(gate.IsOpen());
    gate.Sample(0x00000200);
    CHECK(gate.IsOpen());
}

TEST_CASE("Game start gate restores a saved state", "[cheats][gate]") {
    GameStartGate gate;
    gate.Arm(0x8000);
    gate.Restore(true);
    CHECK(gate.IsOpen());
    gate.Restore(false);
    CHECK_FALSE(gate.IsOpen());
    gate.Sample(0x060023F0); // still armed for the license screen
    CHECK(gate.IsOpen());
}

TEST_CASE("Game start fallback rule for states that do not carry the gate", "[cheats][gate]") {
    // IP.BIN's code: open
    CHECK(GameStartFallbackRule(0x060023F0, 0x8000, false));
    // The game's program (above IP.BIN) or Low Work RAM, with IP.BIN in RAM: open
    CHECK(GameStartFallbackRule(0x0603912C, 0x8000, true));
    CHECK(GameStartFallbackRule(0x0600A000, 0x8000, true));
    CHECK(GameStartFallbackRule(0x00286530, 0x2000, true));
    // The same PCs before IP.BIN is loaded (the boot animation runs there): closed
    CHECK_FALSE(GameStartFallbackRule(0x0603912C, 0x8000, false));
    CHECK_FALSE(GameStartFallbackRule(0x00286530, 0x2000, false));
    // BIOS ROM and the system area: closed
    CHECK_FALSE(GameStartFallbackRule(0x00004300, 0x8000, true));
    CHECK_FALSE(GameStartFallbackRule(0x06000144, 0x8000, true));
}
