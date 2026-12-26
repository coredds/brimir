// Brimir - the vertex tracker (ymir/hw/sh2/vertex_tracker.hpp): what it recovers, and that it changes nothing
// Licensed under GPL-3.0
//
// Each case runs a short SH-2 program that calculates a coordinate and stores it to VDP1 VRAM, and reads the fraction
// the tracker found for it, in 1/4096 (2048 = half a unit).

#include "catch_amalgamated.hpp"
#include "jit_fuzz_programs.hpp"
#include "sh2_test_rig.hpp"

#include <brimir/core_wrapper.hpp>
#include <brimir/lockstep.hpp>

#include <ymir/hw/sh2/vertex_tracker.hpp>
#include <ymir/savestate/savestate.hpp>
#include <ymir/sys/saturn.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

using sh2test::Rig;
using ymir::sh2::VertexTracker;

namespace {

constexpr uint32_t kCode = 0x06001000;
constexpr uint32_t kData = 0x06040000;   // work RAM, followed
constexpr uint32_t kUnfollowed = 0x00050000; // the rig's RAM through an address that's the BIOS ROM on a Saturn
constexpr uint32_t kVram = 0x05C00000;
constexpr int kUnknown = VertexTracker::kFractionUnknown;

uint16_t Nm(uint16_t base, uint32_t n, uint32_t m) {
    return static_cast<uint16_t>(base | (n << 8) | (m << 4));
}
uint16_t N(uint16_t base, uint32_t n) {
    return static_cast<uint16_t>(base | (n << 8));
}
uint16_t MovI(uint32_t n, uint32_t imm) { return static_cast<uint16_t>(0xE000 | (n << 8) | (imm & 0xFF)); }
uint16_t AddI(uint32_t n, uint32_t imm) { return static_cast<uint16_t>(0x7000 | (n << 8) | (imm & 0xFF)); }
uint16_t MovR(uint32_t n, uint32_t m) { return Nm(0x6003, n, m); }
uint16_t MovBS(uint32_t n, uint32_t m) { return Nm(0x2000, n, m); } // mov.b Rm,@Rn
uint16_t MovWS(uint32_t n, uint32_t m) { return Nm(0x2001, n, m); }
uint16_t MovLS(uint32_t n, uint32_t m) { return Nm(0x2002, n, m); }
uint16_t MovWL(uint32_t n, uint32_t m) { return Nm(0x6001, n, m); } // mov.w @Rm,Rn
uint16_t MovLL(uint32_t n, uint32_t m) { return Nm(0x6002, n, m); }
uint16_t Shar(uint32_t n) { return N(0x4021, n); }
uint16_t Shlr2(uint32_t n) { return N(0x4009, n); }
uint16_t Shlr8(uint32_t n) { return N(0x4019, n); }
uint16_t Shlr16(uint32_t n) { return N(0x4029, n); }
uint16_t Shll16(uint32_t n) { return N(0x4028, n); }
uint16_t Rotcl(uint32_t n) { return N(0x4024, n); }
uint16_t Rotcr(uint32_t n) { return N(0x4025, n); }
uint16_t Add(uint32_t n, uint32_t m) { return Nm(0x300C, n, m); }
uint16_t Addc(uint32_t n, uint32_t m) { return Nm(0x300E, n, m); }
uint16_t Sub(uint32_t n, uint32_t m) { return Nm(0x3008, n, m); }
uint16_t Neg(uint32_t n, uint32_t m) { return Nm(0x600B, n, m); }
uint16_t Or(uint32_t n, uint32_t m) { return Nm(0x200B, n, m); }
uint16_t SwapW(uint32_t n, uint32_t m) { return Nm(0x6009, n, m); }
uint16_t Xtrct(uint32_t n, uint32_t m) { return Nm(0x200D, n, m); }
uint16_t ExtuW(uint32_t n, uint32_t m) { return Nm(0x600D, n, m); }
uint16_t MacL(uint32_t n, uint32_t m) { return Nm(0x000F, n, m); }
uint16_t StsMach(uint32_t n) { return N(0x000A, n); }
uint16_t StsMacl(uint32_t n) { return N(0x001A, n); }
constexpr uint16_t kNop = 0x0009;
constexpr uint16_t kClrt = 0x0008;
constexpr uint16_t kSett = 0x0018;
constexpr uint16_t kDiv0u = 0x0019;
constexpr uint16_t kClrmac = 0x0028;

// R14 points to VDP1 VRAM in every program; registers not given are 0
using Regs = std::vector<std::pair<int, uint32_t>>;

struct Tracked {
    std::unique_ptr<Rig> rigPtr = std::make_unique<Rig>(); // too large for the stack
    Rig &rig = *rigPtr;
    std::unique_ptr<VertexTracker> tracker = VertexTracker::Create();
    bool cache = false;

    explicit Tracked(bool emulateCache = false)
        : cache(emulateCache) {
        REQUIRE(tracker != nullptr);
        rig.sh2->SetVertexTracker(tracker.get());
        if (cache) {
            Write(0xFFFFFE92, 1, 0x01); // CCR: cache enabled
        }
    }

    void Write(uint32_t address, uint32_t size, uint32_t value) {
        auto &ctx = rig.sh2->GetJitContext();
        ctx.write(ctx.sh2, address, size, value);
    }

    // Runs the program, then an endless loop (not SLEEP, which would keep the DMAC from running)
    void Run(std::vector<uint16_t> program, const Regs &regs) {
        program.insert(program.end(), {0xAFFE, kNop}); // bra self ; nop
        rig.WriteCode(kCode, program);
        auto state = rig.BaseState(kCode);
        state.R.fill(0);
        state.R[14] = kVram;
        for (const auto &[n, value] : regs) {
            state.R[static_cast<size_t>(n)] = value;
        }
        rig.Load(state);
        if (cache) {
            rig.sh2->PurgeCache();
            rig.sh2->Advance<false, true>(6000);
        } else {
            rig.sh2->Advance<false, false>(6000);
        }
        REQUIRE(rig.State().PC >= kCode + (program.size() - 2) * 2); // it got to the loop
    }

    int Value(uint32_t word) const { return static_cast<int16_t>(rig.Read16(kVram + word * 2)); }

    int Fraction(uint32_t word) const {
        const std::array<uint16_t, 1> words{rig.Read16(kVram + word * 2)};
        std::array<int16_t, 1> out{};
        tracker->Fractions(word, words, out);
        return out[0];
    }
};

struct Result {
    int value;
    int fraction;
    bool operator==(const Result &) const = default;
};
std::ostream &operator<<(std::ostream &os, const Result &r) {
    return os << r.value << " + " << r.fraction << "/4096";
}

// The word the program leaves in R1 (stored with mov.w), and its fraction
Result Coordinate(std::vector<uint16_t> program, const Regs &regs) {
    program.push_back(MovWS(14, 1));
    Tracked t;
    t.Run(program, regs);
    const Result result{t.Value(0), t.Fraction(0)};
    Tracked cached{true}; // the same with SH-2 cache emulation
    cached.Run(program, regs);
    CHECK(Result{cached.Value(0), cached.Fraction(0)} == result);
    return result;
}

template <class T>
std::vector<uint16_t> Repeat(int count, T instructions) {
    std::vector<uint16_t> out;
    for (int i = 0; i < count; ++i) {
        out.insert(out.end(), instructions.begin(), instructions.end());
    }
    return out;
}

std::vector<uint16_t> Join(std::initializer_list<std::vector<uint16_t>> parts) {
    std::vector<uint16_t> out;
    for (const auto &part : parts) {
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

} // namespace

TEST_CASE("Vertex tracker: what shifts take away", "[vertex-tracker]") {
    CHECK(Coordinate({Shar(1)}, {{1, 3}}) == Result{1, 2048});
    CHECK(Coordinate({Shar(1)}, {{1, static_cast<uint32_t>(-3)}}) == Result{-2, 2048});
    CHECK(Coordinate({Shar(1), Shar(1)}, {{1, 7}}) == Result{1, 3072});
    CHECK(Coordinate({Shar(1), Shlr16(1)}, {{1, 0x30000}}) == Result{1, 2048});
    CHECK(Coordinate(Join({{Shar(1)}, Repeat(8, std::vector{Shlr2(1)})}), {{1, 0x30000}}) == Result{1, 2048});
    CHECK(Coordinate({Shar(1), Shlr8(1), Shlr8(1)}, {{1, 0x30000}}) == Result{1, 2048});
    CHECK(Coordinate(Join({{Shar(1)}, Repeat(16, std::vector{kClrt, Rotcr(1)})}), {{1, 0x30000}}) == Result{1, 2048});
    // A logical shift may as well be taking a packed value apart
    CHECK(Coordinate({Shlr16(1)}, {{1, 0x18000}}) == Result{1, kUnknown});
}

TEST_CASE("Vertex tracker: what divisions take away", "[vertex-tracker]") {
    // 1000 / 3 = 333.33 on the division unit: DVSR, then DVDNT (32 bit) or DVDNTH and DVDNTL (64 bit)
    const auto close = [](Result r, int value, int fraction) {
        INFO(r);
        return r.value == value && r.fraction >= fraction - 1 && r.fraction <= fraction + 1;
    };
    CHECK(close(Coordinate({MovLS(4, 3), MovLS(5, 2), MovLL(1, 5)},
                           {{2, 1000}, {3, 3}, {4, 0xFFFFFF00}, {5, 0xFFFFFF04}}),
                333, 1365));
    CHECK(close(Coordinate({MovLS(4, 3), MovLS(6, 7), MovLS(5, 2), MovLL(1, 5)},
                           {{2, 1000}, {3, 3}, {4, 0xFFFFFF00}, {5, 0xFFFFFF14}, {6, 0xFFFFFF10}}),
                333, 1365));
    CHECK(close(Coordinate({MovLS(4, 3), MovLS(5, 2), MovLL(1, 5)},
                           {{2, static_cast<uint32_t>(-1000)}, {3, 3}, {4, 0xFFFFFF00}, {5, 0xFFFFFF04}}),
                -333, -1366));
    // The same in software: 32 steps of DIV1, dividend R2:R1
    CHECK(close(Coordinate(Join({{kDiv0u}, Repeat(32, std::vector{Rotcl(1), Nm(0x3004, 2, 3)}), {Rotcl(1)}}),
                           {{1, 1000}, {2, 0}, {3, 3}}),
                333, 1365));
}

TEST_CASE("Vertex tracker: multiplications", "[vertex-tracker]") {
    // 1.5 in 16.16 times 1.0: the upper half of the 64-bit product
    CHECK(Coordinate({Nm(0x300D, 2, 3), StsMach(1)}, {{2, 0x18000}, {3, 0x10000}}) == Result{1, 2048}); // dmuls.l
    CHECK(Coordinate({Nm(0x3005, 2, 3), StsMach(1)}, {{2, 0x18000}, {3, 0x10000}}) == Result{1, 2048}); // dmulu.l
    // The same with MAC.L, twice: 3.0
    CHECK(Coordinate({MovLS(4, 2), MovLS(5, 3), kClrmac, Nm(0x000F, 4, 5), kNop, StsMach(1)},
                     {{2, 0x18000}, {3, 0x10000}, {4, kData}, {5, kData + 0x100}}) == Result{1, 2048});
    // 1.5 * 13 = 13 + 6.5 in MACL
    CHECK(Coordinate({Shar(2), Nm(0x0007, 2, 3), StsMacl(1)}, {{2, 3}, {3, 13}}) == Result{13, 26624}); // mul.l
    CHECK(Coordinate({Shar(2), Nm(0x200F, 2, 3), StsMacl(1)}, {{2, 3}, {3, 13}}) == Result{13, 26624}); // muls.w
    CHECK(Coordinate({Shar(2), Nm(0x200E, 2, 3), StsMacl(1)}, {{2, 3}, {3, 13}}) == Result{13, 26624}); // mulu.w
    // MAC.W of 1.5 and 3 from memory: 3 + 1.5
    CHECK(Coordinate({Shar(2), MovWS(4, 2), MovWS(5, 3), kClrmac, Nm(0x400F, 4, 5), StsMacl(1)},
                     {{2, 3}, {3, 3}, {4, kData}, {5, kData + 0x100}}) == Result{3, 6144});
    // 7 pixels and more are not believed
    CHECK(Coordinate({Shar(2), Nm(0x0007, 2, 3), StsMacl(1)}, {{2, 3}, {3, 14}}) == Result{14, kUnknown});
    CHECK(Coordinate({Shar(2), Nm(0x0007, 2, 3), StsMacl(1)},
                     {{2, 3}, {3, static_cast<uint32_t>(-14)}}) == Result{-14, kUnknown});
}

TEST_CASE("Vertex tracker: additions and subtractions", "[vertex-tracker]") {
    CHECK(Coordinate({Shar(1), Shar(2), Add(1, 2)}, {{1, 3}, {2, 3}}) == Result{2, 4096});  // 1.5 + 1.5
    CHECK(Coordinate({Shar(1), Shar(2), Sub(1, 2)}, {{1, 7}, {2, 2}}) == Result{2, 2048});  // 3.5 - 1.0
    CHECK(Coordinate({Shar(2), Neg(1, 2)}, {{2, 3}}) == Result{-1, -2048});                 // -1.5
    CHECK(Coordinate({Shar(1), AddI(1, 10)}, {{1, 3}}) == Result{11, 2048});          // 1.5 + 10
    // The carry stands for the bits below, whose corrections are there already: 1.5 + 1.5
    CHECK(Coordinate({Shar(1), Shar(2), kSett, Addc(1, 2)}, {{1, 3}, {2, 3}}) == Result{3, 0});
}

TEST_CASE("Vertex tracker: two coordinates in one register", "[vertex-tracker]") {
    const auto pair = [](std::vector<uint16_t> program, const Regs &regs) {
        program.push_back(MovLS(14, 1));
        Tracked t;
        t.Run(program, regs);
        return std::vector<int>{t.Value(0), t.Fraction(0), t.Value(1), t.Fraction(1)};
    };
    const std::vector<int> expected{1, 2048, 5, 1024}; // 1.5 and 5.25
    CHECK(pair({Shar(1), Shar(2), Shar(2), Shll16(1), ExtuW(2, 2), Or(1, 2)}, {{1, 3}, {2, 21}}) == expected);
    CHECK(pair({Shar(1), Shar(2), Shar(2), SwapW(2, 2), ExtuW(1, 1), Or(1, 2), SwapW(1, 1)}, {{1, 3}, {2, 21}}) ==
          expected);
    // XTRCT: the middle of 1.5 (R3, whole number) and 5.25 (R1, 16.16)
    CHECK(pair({Shar(3), Shar(1), Shar(1), Xtrct(1, 3)}, {{3, 3}, {1, 21 << 16}}) == expected);
}

TEST_CASE("Vertex tracker: what voids a correction", "[vertex-tracker]") {
    CHECK(Coordinate({Shar(1), MovI(1, 1)}, {{1, 3}}) == Result{1, kUnknown});
    CHECK(Coordinate({Shar(1), MovWS(4, 1), MovWL(1, 4)}, {{1, 3}, {4, kData}}) == Result{1, 2048});
    CHECK(Coordinate({Shar(1), MovWS(4, 1), MovWL(1, 4)}, {{1, 3}, {4, kUnfollowed}}) == Result{1, kUnknown});

    SECTION("a byte store") {
        Tracked t;
        t.Run({Shar(1), MovWS(14, 1), MovR(2, 14), AddI(2, 1), MovBS(2, 1)}, {{1, 3}});
        CHECK(t.Value(0) == 1);
        CHECK(t.Fraction(0) == kUnknown);
    }
    SECTION("the command table was changed by something that isn't followed") {
        Tracked t;
        t.Run({Shar(1), MovWS(14, 1)}, {{1, 3}});
        REQUIRE(t.Fraction(0) == 2048);
        t.rig.WriteCode(kVram, {2});
        CHECK(t.Fraction(0) == kUnknown);
    }
    SECTION("work RAM was changed by something that isn't followed") {
        Tracked t;
        t.Run({Shar(1), MovLS(4, 1)}, {{1, 3}, {4, kData}});
        t.Run({MovLL(1, 4), MovWS(14, 1)}, {{4, kData}});
        REQUIRE(t.Fraction(0) == 2048);
        t.rig.Write32(kData, 2);
        t.Run({MovLL(1, 4), MovWS(14, 1)}, {{4, kData}});
        CHECK(t.Value(0) == 2);
        CHECK(t.Fraction(0) == kUnknown);
    }
}

TEST_CASE("Vertex tracker: corrections of two frames are not added up", "[vertex-tracker]") {
    for (const bool newFrame : {false, true}) {
        Tracked t;
        t.Run({Shar(1), MovLS(4, 1), MovWS(14, 1)}, {{1, 3}, {4, kData}}); // 1.5
        if (newFrame) {
            t.tracker->DrawStart();
        }
        // 2.5, written first (a game that writes a frame's vertices at once starts a new frame with that), then + 1.5
        t.Run({MovR(5, 14), AddI(5, 2), Shar(2), MovWS(5, 2), MovR(2, 3), Shar(2), MovLL(1, 4), Add(1, 2),
               MovWS(14, 1)},
              {{2, 5}, {3, 5}, {4, kData}});
        INFO("new frame " << newFrame);
        CHECK(t.Value(0) == 3);
        CHECK(t.Fraction(0) == (newFrame ? 2048 : 4096));
    }
}

TEST_CASE("Vertex tracker: the SH-2 DMAC", "[vertex-tracker]") {
    for (const uint32_t size : {1u, 2u, 4u, 16u}) {
        for (const bool followed : {true, false}) {
            Tracked t;
            const uint32_t src = followed ? kData : kUnfollowed;
            // Eight coordinates k + 0.5 in work RAM; the destination has a fraction for the same value already
            for (uint32_t k = 0; k < 8; ++k) {
                t.Run({Shar(1), MovWS(4, 1), MovWS(14, 1)},
                      {{1, k * 2 + 1}, {4, src + k * 2}, {14, kVram + k * 2}});
            }
            REQUIRE(t.Fraction(7) == 2048);
            t.Write(0xFFFFFF80, 4, src);
            t.Write(0xFFFFFF84, 4, kVram);
            t.Write(0xFFFFFF88, 4, size == 16 ? 4 : 16 / size);
            const uint32_t ts = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
            t.Write(0xFFFFFF8C, 4, 0x5201 | (ts << 10)); // increment both, auto request, enabled
            t.Write(0xFFFFFFB0, 4, 1);
            t.Run({kNop}, {});
            INFO("unit " << size << " followed " << followed);
            REQUIRE(t.rig.State().dmac.channels[0].TCR == 0);
            for (uint32_t k = 0; k < 8; ++k) {
                CHECK(t.Value(k) == static_cast<int>(k));
                CHECK(t.Fraction(k) == (followed && size > 1 ? 2048 : kUnknown));
            }
        }
    }
}

TEST_CASE("Vertex tracker: DMA at addresses that aren't aligned", "[vertex-tracker]") {
    // The SH-2 leaves the low address bits out
    Tracked t;
    for (uint32_t k = 0; k < 4; ++k) {
        t.Run({Shar(1), MovWS(4, 1)}, {{1, k * 2 + 1}, {4, kData + k * 2}});
    }
    t.Write(0xFFFFFF80, 4, kData + 2);
    t.Write(0xFFFFFF84, 4, kVram + 2);
    t.Write(0xFFFFFF88, 4, 2);
    t.Write(0xFFFFFF8C, 4, 0x5201 | (2 << 10)); // two longwords
    t.Write(0xFFFFFFB0, 4, 1);
    t.Run({kNop}, {});
    REQUIRE(t.rig.State().dmac.channels[0].TCR == 0);
    for (uint32_t k = 0; k < 4; ++k) {
        CAPTURE(k);
        CHECK(t.Value(k) == static_cast<int>(k));
        CHECK(t.Fraction(k) == 2048);
    }

    // The last longword of what's followed: only a memory checker would see an access past it
    t.tracker->DMACopy(0x05CFFFFE, 0x05CFFFFE, 4);
    t.tracker->DMACopy(0x05CFFFF2, 0x05CFFFF2, 16);
    t.tracker->DMAClear(0x05CFFFFE, 4);
}

TEST_CASE("Vertex tracker: an associative purge isn't done before the SH-2 does it",
          "[vertex-tracker]") {
    // MAC.L reads @R2 from the cache, which isn't what's in memory any more, and then purges that line with @R1
    Rig plain;
    Tracked tracked{true};
    for (Rig *rig : {&plain, &tracked.rig}) {
        auto &ctx = rig->sh2->GetJitContext();
        ctx.write(ctx.sh2, 0xFFFFFE92, 1, 0x01);
        rig->WriteCode(kCode, {MovLL(3, 2), MovLS(5, 4), MacL(2, 1), StsMacl(6), 0xAFFE, kNop});
        rig->WriteCode(kData, {0, 3});
        auto state = rig->BaseState(kCode);
        state.R.fill(0);
        state.R[1] = 0x40000000 | kData;
        state.R[2] = kData;
        state.R[4] = 7;
        state.R[5] = 0x20000000 | kData;
        rig->Load(state);
        rig->sh2->PurgeCache();
        rig->sh2->Advance<false, true>(400);
    }
    REQUIRE(plain.State().R[6] == static_cast<uint32_t>(0x23122312u * 3u));
    CHECK(tracked.rig.State().R[6] == plain.State().R[6]);
    const std::string diff = sh2test::DiffRigs(plain, tracked.rig, true);
    INFO(diff);
    CHECK(diff.empty());
}

namespace {

// Vertex tracking on a whole Saturn; programs run on its master SH-2
struct TrackedSaturn {
    std::unique_ptr<ymir::Saturn> saturn = std::make_unique<ymir::Saturn>();

    TrackedSaturn() { REQUIRE(saturn->SetVertexTracking(true)); }

    void Run(std::vector<uint16_t> program, const Regs &regs) {
        program.insert(program.end(), {0xAFFE, kNop, 0xAFFE, kNop});
        for (size_t i = 0; i < program.size(); ++i) {
            saturn->mainBus.Write<uint16_t>(kCode + static_cast<uint32_t>(i * 2), program[i]);
        }
        ymir::savestate::SH2SaveState state{};
        saturn->masterSH2.SaveState(state);
        state.R.fill(0);
        for (const auto &[n, value] : regs) {
            state.R[static_cast<size_t>(n)] = value;
        }
        state.PC = kCode;
        state.SR = 0xF0;
        state.delaySlot = false;
        state.sleep = false;
        state.fetchedOpcodes = saturn->mainBus.Read<uint32_t>(kCode);
        saturn->masterSH2.LoadState(state);
        saturn->masterSH2.Advance<false, false>(1000);
    }

    int Value(uint32_t word) const {
        return static_cast<int16_t>(saturn->mainBus.Peek<uint16_t>(kVram + word * 2));
    }

    int Fraction(uint32_t word) const {
        const std::array<uint16_t, 1> words{saturn->mainBus.Peek<uint16_t>(kVram + word * 2)};
        std::array<int16_t, 1> out{};
        saturn->GetVertexTracker()->Fractions(word, words, out);
        return out[0];
    }
};

} // namespace

TEST_CASE("Vertex tracker: SCU DMA", "[vertex-tracker][scu]") {
    TrackedSaturn t;
    constexpr uint32_t kSCU = 0x25FE0000;
    const auto dma = [&](uint32_t src, uint32_t dst, uint32_t bytes) {
        t.saturn->mainBus.Write<uint32_t>(kSCU + 0x00, src);
        t.saturn->mainBus.Write<uint32_t>(kSCU + 0x04, dst);
        t.saturn->mainBus.Write<uint32_t>(kSCU + 0x08, bytes);
        t.saturn->mainBus.Write<uint32_t>(kSCU + 0x0C, 0x101); // read and write address add
        t.saturn->mainBus.Write<uint32_t>(kSCU + 0x14, 7);     // start factor: DMA enable bit
        t.saturn->mainBus.Write<uint32_t>(kSCU + 0x10, 0x101); // enable, start
        for (uint64_t cycles = 0; cycles < 2000;) {
            cycles += t.saturn->StepMasterSH2();
        }
    };
    for (uint32_t k = 0; k < 12; ++k) { // k + 0.5
        t.Run({Shar(1), MovWS(4, 1)}, {{1, k * 2 + 1}, {4, kData + k * 2}});
    }
    for (const uint32_t offset : {0u, 1u}) {
        INFO("source offset " << offset * 2);
        dma(kData + offset * 2, kVram + offset * 0x100, 16);
        for (uint32_t k = 0; k < 8; ++k) {
            CHECK(t.Value(offset * 0x80 + k) == static_cast<int>(k + offset));
            CHECK(t.Fraction(offset * 0x80 + k) == 2048);
        }
    }

    // From an empty cartridge slot, over coordinates that have a fraction and the value it reads: -1 + 0.5
    const auto empty = static_cast<int16_t>(t.saturn->mainBus.Peek<uint16_t>(0x02000000));
    t.Run({Shar(1), MovR(2, 1), Shll16(1), ExtuW(2, 2), Or(1, 2), MovLS(4, 1)},
          {{1, static_cast<uint32_t>(empty * 2 + 1)}, {4, kVram + 0x200}});
    REQUIRE(t.Fraction(0x100) == 2048);
    REQUIRE(t.Fraction(0x101) == 2048);
    dma(0x02000000, kVram + 0x200, 4);
    CHECK(t.Value(0x100) == empty);
    CHECK(t.Fraction(0x100) == kUnknown);
    CHECK(t.Fraction(0x101) == kUnknown);
}

TEST_CASE("Vertex tracker: a loaded state voids the corrections of values that differ", "[vertex-tracker]") {
    TrackedSaturn t;
    t.Run({Shar(1), MovWS(4, 1), MovWS(5, 1)}, {{1, 3}, {4, kVram}, {5, kVram + 2}});
    auto state = std::make_unique<ymir::savestate::SaveState>();
    t.saturn->SaveState(*state);
    t.Run({Shar(1), MovWS(4, 1)}, {{1, 9}, {4, kVram}});
    REQUIRE(t.Value(0) == 4);
    REQUIRE(t.Fraction(0) == 2048);
    REQUIRE(t.saturn->LoadState(*state, true));
    CHECK(t.Value(0) == 1);
    CHECK(t.Fraction(0) == kUnknown);
    CHECK(t.Value(1) == 1);
    CHECK(t.Fraction(1) == 2048);

    // Off and on again: nothing is known
    REQUIRE(t.saturn->SetVertexTracking(false));
    CHECK(t.saturn->GetVertexTracker() == nullptr);
    REQUIRE(t.saturn->SetVertexTracking(true));
    CHECK(t.Fraction(1) == kUnknown);
}

TEST_CASE("Vertex tracker: nothing changes for the SH-2", "[vertex-tracker][fuzz]") {
    for (const bool cache : {false, true}) {
        for (uint32_t seed = 0; seed < 32; ++seed) {
            const sh2test::FuzzProgram fuzz = sh2test::MakeFuzzProgram(0xF0220000u + seed);
            const auto plainPtr = std::make_unique<Rig>();
            Rig &plain = *plainPtr;
            Tracked tracked;
            for (Rig *rig : {&plain, &tracked.rig}) {
                rig->mmio.busWaitEvery = fuzz.busWaitEvery;
                rig->WriteCode(sh2test::kFuzzCode, fuzz.words);
                rig->Load(fuzz.state);
                if (cache) {
                    auto &ctx = rig->sh2->GetJitContext();
                    ctx.write(ctx.sh2, 0xFFFFFE92, 1, 0x01);
                }
            }
            INFO("seed " << seed << " cache " << cache);
            for (int step = 0; step < 60 && !plain.State().sleep; ++step) {
                const uint64_t chunk = 1 + (step * 7 + seed) % 40;
                if (cache) {
                    REQUIRE(plain.sh2->Advance<false, true>(chunk) == tracked.rig.sh2->Advance<false, true>(chunk));
                } else {
                    REQUIRE(plain.sh2->Advance<false, false>(chunk) == tracked.rig.sh2->Advance<false, false>(chunk));
                }
                const std::string diff = sh2test::DiffRigs(plain, tracked.rig, true);
                INFO(diff);
                REQUIRE(diff.empty());
            }
        }
    }
}

TEST_CASE("Vertex tracker: the core option switch", "[vertex-tracker][lockstep]") {
    brimir::CoreWrapper on;
    brimir::CoreWrapper off;
    for (brimir::CoreWrapper *core : {&on, &off}) {
        CHECK_FALSE(core->SetVertexTracking(true)); // before Initialize
        CHECK(core->SetVertexTracking(false));
        REQUIRE(core->Initialize());
        brimir::PrepareLockstepCore(*core);

        // The master SH-2 keeps halving a growing number and storing it to VDP1 VRAM, through work RAM
        ymir::Saturn &saturn = *core->GetSaturn();
        const std::vector<uint16_t> program{MovR(1, 2), Shar(1),     MovWS(4, 1), MovWL(3, 4),
                                            MovWS(14, 3), AddI(2, 2), 0xAFF8,     kNop};
        for (size_t i = 0; i < program.size(); ++i) {
            saturn.mainBus.Write<uint16_t>(kCode + static_cast<uint32_t>(i * 2), program[i]);
        }
        ymir::savestate::SH2SaveState state{};
        saturn.masterSH2.SaveState(state);
        state.R.fill(0);
        state.R[2] = 1;
        state.R[4] = kData;
        state.R[14] = kVram;
        state.PC = kCode;
        state.SR = 0xF0;
        state.delaySlot = false;
        state.sleep = false;
        state.fetchedOpcodes = saturn.mainBus.Read<uint32_t>(kCode);
        saturn.masterSH2.LoadState(state);
    }
    REQUIRE(brimir::SyncLockstepCores(off, on));
    REQUIRE(on.SetVertexTracking(true));
    CHECK(on.IsVertexTrackingActive());
    CHECK_FALSE(off.IsVertexTrackingActive());
    const auto result = brimir::RunLockstep(on, off, 30);
    INFO(result.divergence);
    CHECK(result.divergence.empty());

    // It did follow the program, and nothing of it is in a save state
    const std::array<uint16_t, 1> words{on.GetSaturn()->mainBus.Peek<uint16_t>(kVram)};
    CHECK(words[0] != 0);
    std::array<int16_t, 1> fraction{};
    on.GetSaturn()->GetVertexTracker()->Fractions(0, words, fraction);
    CHECK(fraction[0] == 2048);
    std::vector<uint8_t> a(on.GetStateSize());
    std::vector<uint8_t> b(off.GetStateSize());
    REQUIRE(on.SaveState(a.data(), a.size()));
    REQUIRE(off.SaveState(b.data(), b.size()));
    CHECK(a == b);
    REQUIRE(on.SetVertexTracking(false));
    CHECK_FALSE(on.IsVertexTrackingActive());
}
