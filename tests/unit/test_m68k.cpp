// MC68EC000 (sound CPU) instruction tests. The CPU runs on its own against an SCSP that only provides sound RAM.

#include "catch_amalgamated.hpp"

#include <ymir/core/configuration.hpp>
#include <ymir/core/scheduler.hpp>
#include <ymir/hw/m68k/m68k.hpp>
#include <ymir/hw/scsp/scsp.hpp>
#include <ymir/savestate/savestate_m68k.hpp>
#include <ymir/sys/bus.hpp>

#include <initializer_list>
#include <memory>

namespace {

using namespace ymir;

constexpr uint32 kSoundRAM = 0x5A0'0000; // sound RAM on the SH-2 bus
constexpr uint32 kProgram = 0x1000;      // program address in sound RAM

struct M68KFixture {
    core::Scheduler scheduler;
    core::Configuration::Audio config;
    sys::SH2Bus bus;
    scsp::SCSP scsp{scheduler, config};
    std::unique_ptr<m68k::MC68EC000> cpu;

    // Writes the reset vectors and the program, then resets the CPU so it starts at the program.
    explicit M68KFixture(std::initializer_list<uint16> program) {
        scsp.MapMemory(bus);
        bus.Write<uint16>(kSoundRAM + 0, 0x0000); // initial SSP: 0x8000
        bus.Write<uint16>(kSoundRAM + 2, 0x8000);
        bus.Write<uint16>(kSoundRAM + 4, 0x0000); // initial PC
        bus.Write<uint16>(kSoundRAM + 6, static_cast<uint16>(kProgram));
        uint32 address = kProgram;
        for (const uint16 word : program) {
            bus.Write<uint16>(kSoundRAM + address, word);
            address += 2;
        }
        cpu = std::make_unique<m68k::MC68EC000>(scsp);
    }

    savestate::M68KSaveState State() const {
        savestate::M68KSaveState state{};
        cpu->SaveState(state);
        return state;
    }
};

constexpr uint16 kFlagV = 1u << 1u;

} // namespace

TEST_CASE("68000 DIVS of the most negative dividend by -1 sets overflow", "[m68k][brimir]") {
    // Brimir fix (upstream Ymir has the same code): DIVS divided before checking for overflow, and 0x80000000 / -1
    // overflows a 32-bit signed division, which traps on x86 and took the whole emulator down from sound CPU code.
    auto fx = std::make_unique<M68KFixture>(std::initializer_list<uint16>{
        0x203C, 0x8000, 0x0000, // MOVE.L #$80000000, D0
        0x72FF,                 // MOVEQ  #-1, D1
        0x81C1,                 // DIVS.W D1, D0
    });
    fx->cpu->Step();
    fx->cpu->Step();
    REQUIRE(fx->State().DA[0] == 0x80000000);
    REQUIRE(fx->State().DA[1] == 0xFFFFFFFF);

    fx->cpu->Step();
    const auto state = fx->State();
    CHECK((state.SR & kFlagV) != 0);
    CHECK(state.DA[0] == 0x80000000); // the destination is unchanged on overflow
}

TEST_CASE("68000 DIVS divides signed values", "[m68k][brimir]") {
    // Guards the fix above: an ordinary signed division keeps its quotient and remainder.
    auto fx = std::make_unique<M68KFixture>(std::initializer_list<uint16>{
        0x203C, 0xFFFF, 0xFFF9, // MOVE.L #-7, D0
        0x7202,                 // MOVEQ  #2, D1
        0x81C1,                 // DIVS.W D1, D0
    });
    fx->cpu->Step();
    fx->cpu->Step();
    fx->cpu->Step();
    const auto state = fx->State();
    CHECK((state.SR & kFlagV) == 0);
    CHECK(state.DA[0] == 0xFFFFFFFD); // remainder -1 in the upper word, quotient -3 in the lower word
}
