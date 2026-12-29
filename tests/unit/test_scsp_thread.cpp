// The SCSP on its own thread (SCSP::EnableThreading) against the SCSP on the emulation thread: the same operations at
// the same times must give the same samples, reads, interrupts and states.

#include "catch_amalgamated.hpp"

#include <ymir/core/configuration.hpp>
#include <ymir/core/scheduler.hpp>
#include <ymir/hw/scsp/scsp.hpp>
#include <ymir/savestate/savestate_scsp.hpp>
#include <ymir/sys/bus.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

namespace {

constexpr uint32 kRAM = 0x25A00000;
constexpr uint32 kRegs = 0x25B00000;
constexpr uint32 kMCIEB = kRegs + 0x42A;
constexpr uint32 kMCIPD = kRegs + 0x42C;
constexpr uint32 kMCIRE = kRegs + 0x42E;

struct ScspRig {
    ymir::core::Scheduler scheduler;
    ymir::core::Configuration config;
    ymir::sys::SH2Bus bus;
    std::unique_ptr<ymir::scsp::SCSP> scsp;
    std::vector<std::array<sint16, 2>> samples;
    std::vector<std::pair<uint64, bool>> interrupts; // changes of the sound request line
    bool level = false;

    explicit ScspRig(bool threaded) {
        scsp = std::make_unique<ymir::scsp::SCSP>(scheduler, config.audio);
        scsp->MapMemory(bus);
        scsp->SetSampleCallback({this, [](sint16 l, sint16 r, void *ctx) {
                                     static_cast<ScspRig *>(ctx)->samples.push_back({l, r});
                                 }});
        scsp->MapCallbacks({this, [](bool level, void *ctx) {
                                auto &rig = *static_cast<ScspRig *>(ctx);
                                if (rig.level != level) {
                                    rig.level = level;
                                    rig.interrupts.emplace_back(rig.scheduler.CurrentCount(), level);
                                }
                            }});
        config.audio.threadedSCSP = threaded;
    }

    void W16(uint32 address, uint16 value) {
        bus.Write<uint16>(address & 0x7FFFFFF, value);
    }

    uint16 R16(uint32 address) {
        return bus.Read<uint16>(address & 0x7FFFFFF);
    }

    void Code(uint32 address, std::initializer_list<uint16> words) {
        for (const uint16 word : words) {
            W16(kRAM + address, word);
            address += 2;
        }
    }

    // Every autovector is an RTE; the program starts at 0x400 with its stack below 0x800.
    void Boot(std::initializer_list<uint16> program) {
        Code(0, {0, 0x800, 0, 0x400});
        for (uint32 vector = 0x60; vector < 0x80; vector += 4) {
            Code(vector, {0, 0x3F0});
        }
        Code(0x3F0, {0x4E73});
        Code(0x400, program);
        scsp->SetCPUEnabled(true);
    }

    void Load(const ymir::savestate::SCSPSaveState &state) {
        scsp->LoadState(state, nullptr);
        level = (state.MCIPD & state.MCIEB) != 0; // the SCU loads its own
    }

    std::unique_ptr<ymir::savestate::SCSPSaveState> Save() const {
        static_assert(std::is_trivially_copyable_v<ymir::savestate::SCSPSaveState>);
        auto state = std::make_unique<ymir::savestate::SCSPSaveState>();
        std::memset(static_cast<void *>(state.get()), 0, sizeof(*state));
        scsp->SaveState(*state);
        return state;
    }
};

// addq.w #1,$2000 ; move.w $2000,$10000C (slot 0's total level) ; bra to the start
constexpr std::initializer_list<uint16> kCounter = {0x5278, 0x2000, 0x33F8, 0x2000, 0x0010, 0x000C, 0x60F2};

std::string Compare(ScspRig &a, ScspRig &b) {
    a.scsp->SyncSCSPThreadPublic();
    b.scsp->SyncSCSPThreadPublic();
    if (a.samples != b.samples) {
        const size_t n = std::min(a.samples.size(), b.samples.size());
        size_t i = 0;
        while (i < n && a.samples[i] == b.samples[i]) {
            ++i;
        }
        return "samples: " + std::to_string(a.samples.size()) + " and " + std::to_string(b.samples.size()) +
               ", equal up to " + std::to_string(i);
    }
    if (a.interrupts != b.interrupts) {
        return "interrupts: " + std::to_string(a.interrupts.size()) + " and " + std::to_string(b.interrupts.size());
    }
    const auto sa = a.Save();
    const auto sb = b.Save();
    if (sa->WRAM != sb->WRAM) {
        return "sound RAM";
    }
    const auto *pa = reinterpret_cast<const uint8 *>(sa.get());
    const auto *pb = reinterpret_cast<const uint8 *>(sb.get());
    for (size_t i = 0; i < sizeof(*sa); ++i) {
        if (pa[i] != pb[i]) {
            const auto *slots = reinterpret_cast<const uint8 *>(&sa->slots);
            return "state, byte " + std::to_string(i) + " (slots from " + std::to_string(slots - pa) + ", each " +
                   std::to_string(sizeof(sa->slots[0])) + "; the 68000 from " +
                   std::to_string(reinterpret_cast<const uint8 *>(&sa->m68k) - pa) + ", MIDI output from " +
                   std::to_string(sa->midiOutputBuffer.data() - pa) + "): " + std::to_string(pa[i]) +
                   " and " + std::to_string(pb[i]);
        }
    }
    return "";
}

} // namespace

TEST_CASE("SCSP on its own thread matches the emulation thread's, operation by operation", "[scsp][thread]") {
    size_t interrupts = 0;
    size_t loud = 0;
    for (uint32 seed = 0; seed < 24; ++seed) {
        auto ref = std::make_unique<ScspRig>(false);
        auto thr = std::make_unique<ScspRig>(true);
        std::mt19937 rng{0x5C500000u + seed};
        const auto both = [&](auto &&op) {
            op(*ref);
            op(*thr);
        };
        both([](ScspRig &rig) { rig.Boot(kCounter); });
        std::unique_ptr<ymir::savestate::SCSPSaveState> saved;
        uint32 mcieb = 0;
        for (int step = 0; step < 1500; ++step) {
            const uint32 kind = rng() % 100;
            const uint16 value = static_cast<uint16>(rng());
            INFO("seed " << seed << " step " << step << " kind " << kind << " value " << value);
            if (kind < 40) {
                const uint64 cycles = 1 + rng() % (kind < 4 ? 40000 : 1500);
                both([&](ScspRig &rig) { rig.scheduler.Advance(cycles); });
            } else if (kind < 55) {
                const uint32 address = kRAM + 0x10000 + rng() % 0x60000;
                both([&](ScspRig &rig) { rig.W16(address & ~1u, value); });
            } else if (kind < 72) { // slots (key on included)
                const uint32 address = kRegs + rng() % 0x400;
                const uint16 v = rng() % 4 == 0 ? static_cast<uint16>(value | 0x1800) : value;
                both([&](ScspRig &rig) { rig.W16(address & ~1u, v); });
            } else if (kind < 76) { // timers and the 68000's interrupts
                const uint32 address = kRegs + 0x418 + rng() % 0x12;
                both([&](ScspRig &rig) { rig.W16(address & ~1u, value); });
            } else if (kind < 80) { // master volume, then the DSP
                const uint32 address = rng() % 2 ? kRegs + 0x400 : kRegs + 0x700 + rng() % 0x4F0;
                both([&](ScspRig &rig) { rig.W16(address & ~1u, value); });
            } else if (kind < 84) { // the main CPUs' interrupts, off half of the time
                mcieb = rng() % 2 ? value & 0x7FF : 0;
                both([&](ScspRig &rig) { rig.W16(kMCIEB, static_cast<uint16>(mcieb)); });
            } else if (kind < 88) {
                both([&](ScspRig &rig) { rig.W16(kMCIPD, 0x20); });
            } else if (kind < 91) {
                both([&](ScspRig &rig) { rig.W16(kMCIRE, value & 0x7FF); });
            } else if (kind < 92) { // MCIEB through the SCSP's DMA
                const uint16 enable = rng() % 2 ? 0x7FF : 0;
                both([&](ScspRig &rig) {
                    rig.W16(kRAM + 0x20000, enable);
                    rig.W16(kRegs + 0x412, 0x0000);
                    rig.W16(kRegs + 0x414, 0x242A);
                    rig.W16(kRegs + 0x416, 0x1002);
                });
            } else if (kind < 95) {
                const uint32 address = rng() % 2 ? kRAM + rng() % 0x80000 : kRegs + rng() % 0x430;
                const uint16 a = ref->R16(address & ~1u);
                const uint16 b = thr->R16(address & ~1u);
                REQUIRE(a == b);
            } else if (kind < 97) { // a CD sector: the drive sees how full the buffer is
                std::array<uint8, 2352> sector;
                std::generate(sector.begin(), sector.end(), [&] { return static_cast<uint8>(rng()); });
                const uint32 a = ref->scsp->CbCDDASector(sector);
                const uint32 b = thr->scsp->CbCDDASector(sector);
                REQUIRE(a == b);
            } else if (kind < 98) {
                const bool on = value & 1;
                both([&](ScspRig &rig) { rig.scsp->SetCPUEnabled(on); });
            } else if (kind < 99) {
                if (saved == nullptr || value & 1) {
                    saved = ref->Save();
                } else {
                    both([&](ScspRig &rig) { rig.Load(*saved); });
                }
            } else {
                if (value % 8 == 0) {
                    both([&](ScspRig &rig) {
                        rig.scsp->Reset(false);
                        rig.Boot(kCounter);
                    });
                }
                const std::string diff = Compare(*ref, *thr);
                INFO(diff);
                REQUIRE(diff.empty());
            }
        }
        const std::string diff = Compare(*ref, *thr);
        INFO("seed " << seed << ": " << diff);
        REQUIRE(diff.empty());
        interrupts += ref->interrupts.size();
        loud += std::count_if(ref->samples.begin(), ref->samples.end(), [](const auto &s) { return s[0] != 0; });
    }
    CHECK(interrupts > 100);
    CHECK(loud > 1000);
}

TEST_CASE("SCSP on its own thread: a timer interrupt comes at the same time as without it", "[scsp][thread]") {
    auto ref = std::make_unique<ScspRig>(false);
    auto thr = std::make_unique<ScspRig>(true);
    for (ScspRig *rig : {ref.get(), thr.get()}) {
        rig->Boot(kCounter);
        rig->W16(kRegs + 0x418, 0x00F0); // timer A: 16 samples
        rig->W16(kMCIEB, 0x40);
        for (int i = 0; i < 400; ++i) {
            rig->scheduler.Advance(700);
            if (rig->level && i % 5 == 0) {
                rig->W16(kMCIRE, 0x7FF);
                rig->W16(kRegs + 0x418, 0x00F0);
            }
        }
    }
    CHECK(ref->interrupts.size() > 10);
    CHECK(ref->interrupts == thr->interrupts);
    CHECK(Compare(*ref, *thr) == "");
}

TEST_CASE("SCSP on its own thread: runs repeat when the 68000 turns the main CPUs' interrupts on", "[scsp][thread]") {
    // 3,000 times addq.w #1,$2000, then move.w #$20,$10042A (MCIEB) ; move.w #$20,$10042C (MCIPD) ; bra to itself
    std::vector<std::pair<uint64, bool>> first;
    for (int run = 0; run < 12; ++run) {
        auto rig = std::make_unique<ScspRig>(true);
        // move.w #3000,d0 ; addq.w #1,$2000 ; dbra d0 ; move.w #$20,$10042A ; move.w #$20,$10042C ; bra to itself
        rig->Boot({0x303C, 3000, 0x5278, 0x2000, 0x51C8, 0xFFFA, 0x33FC, 0x0020, 0x0010, 0x042A, 0x33FC, 0x0020, 0x0010,
                   0x042C, 0x60FE});
        for (int frame = 0; frame < 10; ++frame) {
            for (int i = 0; i < 300; ++i) {
                rig->scheduler.Advance(1600);
            }
            rig->scsp->SyncSCSPThreadPublic(); // as at the end of every frame
        }
        REQUIRE(rig->interrupts.size() == 1);
        if (run == 0) {
            first = rig->interrupts;
        }
        CHECK(rig->interrupts == first);
    }
}

TEST_CASE("SCSP: the thread can be turned on and off while running, also after a finer step", "[scsp][thread]") {
    auto ref = std::make_unique<ScspRig>(false);
    auto thr = std::make_unique<ScspRig>(false);
    std::mt19937 rng{7};
    for (ScspRig *rig : {ref.get(), thr.get()}) {
        rig->Boot(kCounter);
    }
    for (int i = 0; i < 300; ++i) {
        const uint64 cycles = 1 + rng() % 5000;
        const uint32 address = kRegs + rng() % 0x400;
        const uint16 value = static_cast<uint16>(rng());
        for (ScspRig *rig : {ref.get(), thr.get()}) {
            rig->W16(address & ~1u, value);
            rig->scheduler.Advance(cycles);
        }
        if (i % 7 == 3) {
            thr->config.audio.threadedSCSP = i % 2 == 0;
        }
    }
    INFO(Compare(*ref, *thr));
    CHECK(Compare(*ref, *thr) == "");

    // A state saved in the middle of a sample (one slot per step) goes on, on the thread, from that slot.
    ref->scsp->SetStepGranularity(5);
    for (int i = 0; i < 40; ++i) {
        ref->scheduler.Advance(1111);
    }
    const auto state = ref->Save();
    REQUIRE(state->currSlot != 0);
    ref = std::make_unique<ScspRig>(false);
    thr = std::make_unique<ScspRig>(true);
    for (ScspRig *rig : {ref.get(), thr.get()}) {
        rig->Load(*state);
        for (int i = 0; i < 40; ++i) {
            rig->scheduler.Advance(1111);
        }
    }
    INFO(Compare(*ref, *thr));
    CHECK(Compare(*ref, *thr) == "");
}