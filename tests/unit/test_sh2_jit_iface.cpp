// Brimir - SH-2 fork JIT hook tests
// Licensed under GPL-3.0

#include "catch_amalgamated.hpp"
#include "sh2_test_rig.hpp"

#include <brimir/jit/bus_fast_path.hpp>
#include <ymir/hw/sh2/sh2_jit_iface.hpp>

#include <memory>

using sh2test::Rig;

namespace {

constexpr uint32_t kCode = 0x06001000;

// Minimal executor: runs every instruction through the interpreter callback.
class DelegatingExecutor final : public ymir::sh2::ISH2Executor {
public:
    uint64 Run(ymir::sh2::SH2JitContext &ctx, uint64 executed, uint64 target) override {
        ++runCalls;
        while (executed < target) {
            *ctx.cyclesExecuted = executed;
            executed += ctx.interpretOne(ctx.sh2);
        }
        return executed;
    }
    void Flush() override {
        ++flushes;
    }

    int runCalls = 0;
    int flushes = 0;
};

// add #1,R0 ; bra kCode ; nop  (infinite loop)
const std::vector<uint16_t> kLoop = {0x7001, 0xAFFD, 0x0009};

} // namespace

TEST_CASE("Advance routes through an attached executor with identical results", "[jit][sh2]") {
    auto ref = std::make_unique<Rig>();
    auto jit = std::make_unique<Rig>();
    ref->WriteCode(kCode, kLoop);
    jit->WriteCode(kCode, kLoop);
    const auto state = ref->BaseState(kCode);
    ref->Load(state);
    jit->Load(state);

    DelegatingExecutor exec;
    jit->sh2->SetJitExecutor(&exec);
    REQUIRE(jit->sh2->GetJitExecutor() == &exec);

    const uint64 refCycles = ref->sh2->Advance<false, false>(1000);
    const uint64 jitCycles = jit->sh2->Advance<false, false>(1000);

    REQUIRE(exec.runCalls == 1);
    REQUIRE(refCycles == jitCycles);
    const std::string diff = sh2test::DiffRigs(*ref, *jit, true);
    INFO(diff);
    REQUIRE(diff.empty());
}

TEST_CASE("Advance with cache emulation ignores the executor", "[jit][sh2]") {
    auto rig = std::make_unique<Rig>();
    rig->WriteCode(kCode, kLoop);
    rig->Load(rig->BaseState(kCode));

    DelegatingExecutor exec;
    rig->sh2->SetJitExecutor(&exec);
    rig->sh2->Advance<false, true>(200);
    rig->sh2->Advance<true, false>(200);
    REQUIRE(exec.runCalls == 0);
}

TEST_CASE("Attaching and Reset flush the executor; LoadState does not", "[jit][sh2]") {
    auto rig = std::make_unique<Rig>();
    DelegatingExecutor exec;
    rig->sh2->SetJitExecutor(&exec);
    REQUIRE(exec.flushes == 1);
    rig->sh2->Reset(true);
    REQUIRE(exec.flushes == 2);
    rig->Load(rig->BaseState(kCode));
    REQUIRE(exec.flushes == 2);
    rig->sh2->SetJitExecutor(nullptr);
    rig->sh2->Reset(true);
    REQUIRE(exec.flushes == 2);
}

TEST_CASE("JIT context callbacks mirror interpreter memory semantics", "[jit][sh2]") {
    auto rig = std::make_unique<Rig>();
    rig->Load(rig->BaseState(kCode));
    auto &ctx = rig->sh2->GetJitContext();
    REQUIRE(ctx.sh2 == rig->sh2.get());
    REQUIRE(*ctx.PC == kCode);
    REQUIRE(*ctx.fetchedOpcodes == rig->State().fetchedOpcodes);
    REQUIRE(ctx.cyclesExecuted != nullptr);
    {
        // intcPendingLevel reads INTC.pending.level (save-state field intc.pendingLevel).
        const auto original = rig->BaseState(kCode);
        auto state = original;
        state.intc.pendingLevel = 9;
        rig->Load(state);
        REQUIRE(ctx.intcPendingLevel != nullptr);
        REQUIRE(*ctx.intcPendingLevel == 9);
        rig->Load(original);
    }

    rig->Write32(0x06040000, 0x11223344);
    REQUIRE(ctx.read(ctx.sh2, 0x26040000, 4, false) == 0x11223344u);
    REQUIRE(ctx.read(ctx.sh2, 0x26040001, 1, false) == 0x22u);
    REQUIRE(ctx.read(ctx.sh2, 0x26040002, 2, false) == 0x3344u);

    ctx.write(ctx.sh2, 0x26040004, 2, 0xBEEF);
    REQUIRE(rig->Read16(0x06040004) == 0xBEEF);
    ctx.write(ctx.sh2, 0x22000010, 4, 0xCAFEF00D);
    REQUIRE(ctx.read(ctx.sh2, 0x22000010, 4, false) == 0xCAFEF00Du);

    // Wait states: cache-through uses the bus table, cached area costs 1, I/O area costs 4.
    REQUIRE(ctx.accessCycles(ctx.sh2, 0x26040000, 1, false) == 2);
    REQUIRE(ctx.accessCycles(ctx.sh2, 0x26040000, 1, true) == 3);
    REQUIRE(ctx.accessCycles(ctx.sh2, 0x26040000, 2, false) == 4);
    REQUIRE(ctx.accessCycles(ctx.sh2, 0x26040000, 2, true) == 5);
    REQUIRE(ctx.accessCycles(ctx.sh2, 0x26040000, 4, false) == 6);
    REQUIRE(ctx.accessCycles(ctx.sh2, 0x26040000, 4, true) == 7);
    REQUIRE(ctx.accessCycles(ctx.sh2, 0x22000000, 4, true) == 13);
    REQUIRE(ctx.accessCycles(ctx.sh2, 0x06040000, 4, false) == 1);
    REQUIRE(ctx.accessCycles(ctx.sh2, 0xFFFFFE10, 4, false) == 4);

    REQUIRE_FALSE(ctx.busWait(ctx.sh2, 0x26040000, 4, false));
    rig->mmio.busWaitEvery = 1;
    REQUIRE(ctx.busWait(ctx.sh2, 0x22000000, 4, false));
    REQUIRE(rig->mmio.busWaitQueries == 1);

    rig->WriteCode(kCode, {0x1234, 0x5678});
    REQUIRE(ctx.peekInstruction(ctx.sh2, kCode + 2) == 0x5678);
    ctx.refillPipeline(ctx.sh2, kCode);
    REQUIRE(rig->State().fetchedOpcodes == 0x12345678u);

    ctx.setupDelaySlot(ctx.sh2, kCode + 0x102);
    REQUIRE(*ctx.delaySlot);
    REQUIRE(*ctx.delaySlotTarget == kCode + 0x102);
    REQUIRE_FALSE(*ctx.intrPending);
    rig->WriteCode(kCode + 0x100, {0xAAAA, 0xBBBB});
    ctx.endDelaySlot(ctx.sh2);
    REQUIRE_FALSE(*ctx.delaySlot);
    REQUIRE(*ctx.PC == kCode + 0x102);
    REQUIRE(rig->State().fetchedOpcodes == 0xAAAABBBBu); // target & 2 -> refill

    // MACH/MACL alias the MAC register halves.
    *ctx.MACH = 0x01234567;
    *ctx.MACL = 0x89ABCDEF;
    REQUIRE(rig->State().MACH == 0x01234567u);
    REQUIRE(rig->State().MACL == 0x89ABCDEFu);

    // setSR performs LDC Rm,SR: reserved bits masked, interrupt-allow cleared.
    ctx.setSR(ctx.sh2, 0xFFFFFFFF, false);
    REQUIRE(rig->State().SR == 0x3F3u);
    REQUIRE_FALSE(rig->State().intrAllow);

    // accessCyclesRMWByte is TAS's AccessCyclesRMWByte: partitions 000/001/101 use the bus byte-read
    // cycles - 1 (even in the cached area, where a plain access costs 1); others read + write.
    REQUIRE(ctx.accessCyclesRMWByte != nullptr);
    CHECK(ctx.accessCyclesRMWByte(ctx.sh2, 0x02000000) == 7);  // 000, MMIO: r8 = 8
    CHECK(ctx.accessCyclesRMWByte(ctx.sh2, 0x06040000) == 1);  // 000, RAM: r8 = 2
    CHECK(ctx.accessCyclesRMWByte(ctx.sh2, 0x22000000) == 7);  // 001, MMIO
    CHECK(ctx.accessCyclesRMWByte(ctx.sh2, 0x26040000) == 1);  // 001, RAM
    CHECK(ctx.accessCyclesRMWByte(ctx.sh2, 0xA2000000) == 7);  // 101, MMIO
    CHECK(ctx.accessCyclesRMWByte(ctx.sh2, 0xFFFFFE10) == 8);  // 111, I/O: 4 + 4
    CHECK(ctx.accessCyclesRMWByte(ctx.sh2, 0x40000000) == 2);  // 010: 1 + 1

    // interpretOne executes exactly one instruction with the interpreter.
    rig->WriteCode(kCode + 0x200, {0x7005}); // add #5,R0
    auto s = rig->BaseState(kCode + 0x200);
    s.R[0] = 1;
    rig->Load(s);
    REQUIRE(ctx.interpretOne(ctx.sh2) == 1);
    REQUIRE(rig->State().R[0] == 6u);
    REQUIRE(*ctx.PC == kCode + 0x202);
}

TEST_CASE("interpretRun is interpretOne up to code that has run often enough", "[jit][sh2]") {
    // add #1,R0 ; mov.l @R8,R1 ; add R1,R2 (write-back stall) ; mov.l R2,@R9 ; bt (not taken) ; add #1,R3 ;
    // bra kCode ; add #1,R4 (its slot)
    const std::vector<uint16_t> code = {0x7001, 0x6182, 0x321C, 0x2922, 0x89F8, 0x7301, 0xAFF8, 0x7401};
    constexpr uint32_t kMask = 0xFF;
    bool stoppedAtTarget = false;
    bool stoppedAtHotCode = false;
    for (const bool interrupt : {false, true}) {
        for (uint64 target = 0; target <= 60; ++target) {
            target = target == 60 ? 6000 : target; // long enough for the counts to reach their end
            auto one = std::make_unique<Rig>();
            auto run = std::make_unique<Rig>();
            for (Rig *rig : {one.get(), run.get()}) {
                rig->WriteCode(kCode, code);
                auto state = rig->BaseState(kCode);
                state.SR = 0; // T clear, every interrupt level let through
                state.R[8] = 0x06040000;
                state.R[9] = 0x26040010;
                if (interrupt) {
                    state.intc.pendingLevel = 5;
                    state.intrAllow = true;
                }
                rig->Load(state);
            }
            INFO("target " << target << " interrupt " << interrupt);
            auto &a = one->sh2->GetJitContext();
            auto &b = run->sh2->GetJitContext();
            REQUIRE(b.interpretRun != nullptr);
            std::vector<uint8_t> heatA(kMask + 1);
            std::vector<uint8_t> heatB(kMask + 1);
            for (const uint8_t limit : {2, 2, 0, 4, 255}) {
                *a.cyclesExecuted = *b.cyclesExecuted = 3;
                uint64 count = 0;
                bool hot = false;
                while (!hot && *a.cyclesExecuted < target) {
                    const uint32_t pc = *a.PC;
                    const uint64 cycles = a.interpretOne(a.sh2);
                    *a.cyclesExecuted += cycles;
                    ++count;
                    if (*a.PC != pc + 2) {
                        uint8_t &heat = heatA[(*a.PC >> 1) & kMask];
                        hot = heat >= limit;
                        heat += hot || heat == 254 ? 0 : 1;
                    }
                }
                (hot ? stoppedAtHotCode : stoppedAtTarget) = true;
                REQUIRE(b.interpretRun(b.sh2, target, heatB.data(), kMask, limit) == count);
                REQUIRE(*b.cyclesExecuted == *a.cyclesExecuted);
                REQUIRE(heatA == heatB);
                const std::string diff = sh2test::DiffRigs(*one, *run, true);
                INFO(diff);
                REQUIRE(diff.empty());
            }
        }
    }
    CHECK(stoppedAtTarget);
    CHECK(stoppedAtHotCode);
}
TEST_CASE("JIT context describes the bus page table", "[jit][sh2]") {
    auto rig = std::make_unique<Rig>();
    auto &ctx = rig->sh2->GetJitContext();
    REQUIRE(ctx.bus.pages != nullptr);
    CHECK(ctx.bus.pageShift == 16);
    CHECK(ctx.bus.addressMask == 0x7FFFFFFu);
    CHECK(ctx.bus.pageStride > 0);

    rig->Write32(0x06001234, 0x89ABCDEF);
    bool writable = false;
    const uint8_t *p = brimir::jit::FastArrayPointer(ctx.bus, 0x06001234, 4, writable);
    REQUIRE(p != nullptr);
    CHECK(writable);
    const uint32_t value = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                           (static_cast<uint32_t>(p[2]) << 8) | p[3];
    CHECK(value == rig->Read32(0x06001234));

    // A handler page (MMIO) has no array: the access must take the callback.
    CHECK(brimir::jit::FastArrayPointer(ctx.bus, 0x22000000, 4, writable) == nullptr);
}

TEST_CASE("onChipRead equals the interpreter's on-chip data read", "[jit][sh2]") {
    auto a = std::make_unique<Rig>(); // reads through ctx.read (SH2::MemRead)
    auto b = std::make_unique<Rig>(); // reads through ctx.onChipRead
    auto &ctxA = a->sh2->GetJitContext();
    auto &ctxB = b->sh2->GetJitContext();
    REQUIRE(ctxB.onChipRead != nullptr);

    // A base state with running timers and a few written registers, so reads return varied values.
    ctxA.write(ctxA.sh2, 0xFFFFFE17, 1, 0xE0);   // TOCR
    ctxA.write(ctxA.sh2, 0xFFFFFE14, 1, 0x02);   // OCRH -> TEMP
    ctxA.write(ctxA.sh2, 0xFFFFFE15, 1, 0x40);   // OCRL: OCRA = 0x0240
    ctxA.write(ctxA.sh2, 0xFFFFFE16, 1, 0x00);   // TCR
    ctxA.write(ctxA.sh2, 0xFFFFFE10, 1, 0x0E);   // TIER
    ctxA.write(ctxA.sh2, 0xFFFFFE80, 2, 0xA518); // WTCSR: WDT timer enable
    ctxA.write(ctxA.sh2, 0xFFFFFF00, 4, 0x1234); // DVSR
    ctxA.write(ctxA.sh2, 0xFFFFFF04, 4, 0x00ABCDEF); // DVDNTL
    auto base = a->BaseState(kCode);
    // The setup writes ran outside any instruction, at cycle 0, but FRT and WDT writes sync their
    // timer to 4 cycles later (AdvanceFRT/AdvanceWDT<true>), so a read at cycle 0 would move the
    // timers backwards (asserted in AdvanceTo). Sync them to cycle 0.
    base.frt.cycleCount = 0;
    base.wdt.cycleCount = 0;
    a->Load(base);

    std::vector<uint32_t> addresses;
    for (uint32_t address = 0xFFFFFE00; address != 0; ++address) { // through 0xFFFFFFFF
        addresses.push_back(address);
    }
    // Other mirrors and the open-bus and unhandled I/O-area ranges.
    for (uint32_t offset = 0; offset < 0x200; offset += 3) {
        addresses.push_back(0xE0004100 + offset);
        addresses.push_back(0xF0005000 + offset);
        addresses.push_back(0xE0004000 + offset);
        addresses.push_back(0xE0000000 + offset);
    }

    uint32_t reads = 0;
    for (const uint32_t address : addresses) {
        for (const uint32_t size : {1u, 2u, 4u}) {
            for (const uint64 cycles : {uint64{0}, uint64{1234}}) {
                a->Load(base);
                b->Load(base);
                *ctxA.cyclesExecuted = cycles;
                *ctxB.cyclesExecuted = cycles;
                const uint32_t expected = ctxA.read(ctxA.sh2, address, size, false);
                const uint32_t actual = ctxB.onChipRead(ctxB.sh2, address, size);
                INFO("address " << std::hex << address << " size " << std::dec << size << " cycles " << cycles);
                REQUIRE(actual == expected);
                const std::string diff = sh2test::DiffRigs(*a, *b, true);
                INFO(diff);
                REQUIRE(diff.empty());
                ++reads;
            }
        }
    }
    CHECK(reads > 3000);
}
