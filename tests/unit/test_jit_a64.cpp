// Differential tests of the lean ARM64 SH-2 JIT (src/jit/src/a64): every run goes through SH2::Advance in slices, as
// Saturn::Run does, against a second SH-2 on the interpreter. Skipped where the JIT is not built.

#include "catch_amalgamated.hpp"

#include <brimir/core_wrapper.hpp>
#include <brimir/jit/a64_executor.hpp>
#include <brimir/jit/backend.hpp>
#include <ymir/hw/sh2/sh2_decode.hpp>

#include "jit_fuzz_programs.hpp"
#include "sh2_test_rig.hpp"

#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

using sh2test::Rig;
using ymir::sh2::DecodeTable;
using ymir::sh2::OpcodeType;

constexpr uint32_t kCode = 0x06001000;
constexpr uint16_t kNop = 0x0009;

// The interpreter and the JIT on two rigs, advanced in the same slices.
struct A64Pair {
    std::unique_ptr<Rig> refRig = std::make_unique<Rig>(); // too big for the stack
    std::unique_ptr<Rig> jitRig = std::make_unique<Rig>();
    Rig &ref = *refRig;
    Rig &jit = *jitRig;
    std::unique_ptr<brimir::jit::A64Executor> exec = brimir::jit::MakeA64Executor(1, 0);
    uint64_t refSpill = 0;
    uint64_t jitSpill = 0;

    A64Pair() {
        if (exec) {
            jit.sh2->SetJitExecutor(exec.get());
        }
    }

    void Start(uint32_t pc, const std::vector<uint16_t> &code, const ymir::savestate::SH2SaveState &state,
               uint32_t busWaitEvery = 0) {
        for (Rig *rig : {&ref, &jit}) {
            rig->mmio.busWaitEvery = busWaitEvery;
            rig->WriteCode(pc, code);
            rig->Load(state);
        }
        refSpill = jitSpill = 0;
    }

    // One slice of `cycles`; returns the first difference, or "".
    std::string Slice(uint64_t cycles) {
        const uint64_t refDone = ref.sh2->Advance<false, false>(cycles, refSpill);
        const uint64_t jitDone = jit.sh2->Advance<false, false>(cycles, jitSpill);
        if (refDone != jitDone) {
            return "cycles: interpreter " + std::to_string(refDone) + ", JIT " + std::to_string(jitDone);
        }
        refSpill = jitSpill = refDone - cycles;
        return sh2test::DiffRigs(ref, jit, true);
    }
};

std::string Hex(const std::vector<uint16_t> &words) {
    std::string out;
    char buf[8];
    for (const uint16_t w : words) {
        std::snprintf(buf, sizeof(buf), "%04X ", w);
        out += buf;
    }
    return out;
}

// Registers in cached RAM, cache-through RAM and (rarely) MMIO, clear of the code; R0 is a small index.
void RandomRegs(ymir::savestate::SH2SaveState &state, std::mt19937 &rng) {
    for (auto &r : state.R) {
        const uint32_t offset = 0x40000 + rng() % 0x80000;
        switch (rng() % 8) {
        case 0: r = 0x26000000 + offset; break;
        case 1: r = 0x02000000 + (rng() & 0xFFFF); break;
        case 2: r = rng() % 0x100; break;
        default: r = 0x06000000 + offset; break;
        }
        if (rng() % 4 != 0) {
            r &= ~3u;
        }
    }
    state.R[0] = rng() % 0x400;
    state.GBR = 0x06000000 + 0x40000 + (rng() % 0x10000 & ~3u);
    state.PR = kCode + 0x40;
    state.SR = 0xF0 | (rng() & 0x303);
}

} // namespace

TEST_CASE("A64 JIT: random programs match the interpreter in slices of every length", "[jit][a64][fuzz]") {
    if (!brimir::jit::IsA64JitAvailable()) {
        SKIP("no A64 JIT in this build");
    }
    uint64_t native = 0;
    uint64_t entered = 0;
    for (uint32_t prog = 0; prog < 400; ++prog) {
        const uint32_t seed = 0xA6400000u + prog;
        std::mt19937 rng{seed};
        const auto fuzz = sh2test::MakeFuzzProgram(seed);
        A64Pair p;
        REQUIRE(p.exec != nullptr);
        p.Start(sh2test::kFuzzCode, fuzz.words, fuzz.state, fuzz.busWaitEvery);
        INFO("seed 0x" << std::hex << seed << " program " << Hex(fuzz.words));
        const uint32_t longest = prog % 3 == 0 ? 6 : (prog % 3 == 1 ? 32 : 200);
        for (int slice = 0; slice < 40; ++slice) {
            const uint32_t cycles = 1 + rng() % longest;
            const std::string diff = p.Slice(cycles);
            INFO("slice " << std::dec << slice << " of " << cycles << " cycles: " << diff);
            REQUIRE(diff.empty());
            if (p.ref.State().sleep) {
                break;
            }
        }
        native += p.exec->GetStats().compiled;
        entered += p.exec->GetStats().entries;
    }
    CHECK(native > 1000);
    CHECK(entered > 2000);
}

TEST_CASE("A64 JIT: every opcode matches the interpreter, alone and in a delay slot", "[jit][a64][opcodes]") {
    if (!brimir::jit::IsA64JitAvailable()) {
        SKIP("no A64 JIT in this build");
    }
    std::map<OpcodeType, std::vector<uint16_t>> byType;
    for (uint32_t op = 0; op < 0x10000; ++op) {
        const OpcodeType type = DecodeTable::s_instance.opcodes[0][op];
        if (type != OpcodeType::Illegal && type != OpcodeType::SLEEP && type != OpcodeType::TRAPA &&
            type != OpcodeType::RTE) {
            byType[type].push_back(static_cast<uint16_t>(op));
        }
    }
    A64Pair p;
    REQUIRE(p.exec != nullptr);
    std::mt19937 rng{0xA64};
    for (const auto &[type, ops] : byType) {
        for (int i = 0; i < 48; ++i) {
            const uint16_t op = ops[rng() % ops.size()];
            const bool slot = (i & 1) != 0 && DecodeTable::s_instance.opcodes[1][op] != OpcodeType::IllegalSlot;
            // A load before it, so that its first instruction can meet a write-back stall.
            const uint16_t load = static_cast<uint16_t>(0x6002 | (rng() % 16) << 8 | (rng() % 15 + 1) << 4);
            std::vector<uint16_t> code{load};
            if (slot) {
                code.push_back(0xA004); // bra +8
            }
            code.push_back(op);
            code.insert(code.end(), 40, kNop);
            auto state = p.ref.BaseState(kCode);
            RandomRegs(state, rng);
            const uint32_t pc = kCode + (rng() & 2);
            if (pc != kCode) {
                code.insert(code.begin(), kNop);
            }
            state.PC = pc;
            state.fetchedOpcodes = static_cast<uint32_t>(code[0]) << 16 | code[1];
            p.Start(kCode, code, state, i % 5 == 0 ? 2 : 0);
            INFO("type " << static_cast<int>(type) << " code " << Hex({code.begin(), code.begin() + 4}) << " pc "
                         << std::hex << pc << " run " << std::dec << i);
            const uint32_t length = i % 3 == 0 ? 1 : (i % 3 == 1 ? 3 : 14);
            for (int slice = 0; slice < 6; ++slice) {
                const std::string diff = p.Slice(length);
                INFO("slice " << slice << " of " << length << ": " << diff);
                REQUIRE(diff.empty());
            }
        }
    }
    CHECK(p.exec->GetStats().stale > 0); // the code at kCode changed all the time
}

TEST_CASE("A64 JIT: code that gets hot all at once is compiled bit by bit", "[jit][a64]") {
    if (!brimir::jit::IsA64JitAvailable()) {
        SKIP("no A64 JIT in this build");
    }
    // 300 times: add #1,R0 ; bra over the word after the slot ; nop. Then a jump back to the first.
    constexpr uint32_t kBlocks = 300;
    std::vector<uint16_t> code;
    for (uint32_t i = 0; i < kBlocks; ++i) {
        code.insert(code.end(), {0x7001, 0xA001, kNop, kNop});
    }
    code.insert(code.end(), {0x482B, kNop}); // jmp @R8
    for (const uint32_t rest : {0u, 1000000u, 4u}) {
        A64Pair p;
        p.exec = brimir::jit::MakeA64Executor(3, rest);
        REQUIRE(p.exec != nullptr);
        p.jit.sh2->SetJitExecutor(p.exec.get());
        auto state = p.ref.BaseState(kCode);
        state.R[8] = kCode;
        p.Start(kCode, code, state);
        INFO("rest " << rest);
        // The third time round makes every block hot.
        const std::string diff = p.Slice(kBlocks * 4 * 4);
        INFO(diff);
        REQUIRE(diff.empty());
        const auto &stats = p.exec->GetStats();
        if (rest == 0) {
            CHECK(stats.compiled >= kBlocks);
        } else if (rest != 4) {
            CHECK(stats.compiled < 20); // 2 ms of rest after each
        } else {
            for (int slice = 0; slice < 20000 && stats.compiled < kBlocks; ++slice) {
                const std::string later = p.Slice(1000);
                INFO("slice " << slice << ": " << later);
                REQUIRE(later.empty());
            }
            CHECK(stats.compiled >= kBlocks); // nothing is left out
        }
    }
}

TEST_CASE("A64 JIT: loops stay native from slice to slice", "[jit][a64]") {
    if (!brimir::jit::IsA64JitAvailable()) {
        SKIP("no A64 JIT in this build");
    }
    // loop: mov.l @R8,R1 ; add R1,R2 ; mov.l R2,@R9 ; dt R3 ; bf/s loop ; add #1,R4 ; bra loop ; nop
    const std::vector<uint16_t> loop = {0x6182, 0x321C, 0x2922, 0x4310, 0x8FFA, 0x7401, 0xAFF8, kNop};
    A64Pair p;
    REQUIRE(p.exec != nullptr);
    auto state = p.ref.BaseState(kCode);
    state.R[3] = 5;
    state.R[8] = 0x06040000;
    state.R[9] = 0x26040010;
    p.Start(kCode, loop, state);
    for (int slice = 0; slice < 500; ++slice) {
        const std::string diff = p.Slice(32);
        INFO("slice " << slice << ": " << diff);
        REQUIRE(diff.empty());
    }
    const auto &stats = p.exec->GetStats();
    CHECK(stats.interpreted < 150); // mostly slices that end between bf/s or bra and its slot
    CHECK(stats.entries < 1000);
}

TEST_CASE("A64 JIT: an interrupt raised by an on-chip timer is taken at the same instruction", "[jit][a64]") {
    if (!brimir::jit::IsA64JitAvailable()) {
        SKIP("no A64 JIT in this build");
    }
    // loop: mov.b @R8,R1 (FRT FTCSR) ; tst R1,R1 ; bt loop ; bra loop ; nop
    const std::vector<uint16_t> loop = {0x6180, 0x2118, 0x89FC, 0xAFFB, kNop};
    A64Pair p;
    REQUIRE(p.exec != nullptr);
    auto state = p.ref.BaseState(kCode);
    state.R[8] = 0xFFFFFE11;
    p.Start(kCode, loop, state);
    for (int slice = 0; slice < 300; ++slice) {
        const std::string diff = p.Slice(1 + slice % 37);
        INFO("slice " << slice << ": " << diff);
        REQUIRE(diff.empty());
    }
}

TEST_CASE("A64 JIT: device, cache area and on-chip accesses match the interpreter", "[jit][a64][slow]") {
    if (!brimir::jit::IsA64JitAvailable()) {
        SKIP("no A64 JIT in this build");
    }
    constexpr uint32_t kVbr = 0x06008000;
    constexpr uint32_t kVector = 0x50;
    constexpr uint32_t kHandler = 0x06009000;
    // Every load, store and multiply-accumulate, by its low or high bits: @Rm, @Rn, @Rm+, @-Rn, (disp), (R0,), GBR.
    std::vector<uint16_t> ops;
    for (uint32_t op = 0; op < 0x10000; ++op) {
        switch (DecodeTable::s_instance.opcodes[0][op]) {
        case OpcodeType::MOVB_L:
        case OpcodeType::MOVW_L:
        case OpcodeType::MOVL_L:
        case OpcodeType::MOVB_S:
        case OpcodeType::MOVW_S:
        case OpcodeType::MOVL_S:
        case OpcodeType::MOVB_P:
        case OpcodeType::MOVW_P:
        case OpcodeType::MOVL_P:
        case OpcodeType::MOVB_M:
        case OpcodeType::MOVW_M:
        case OpcodeType::MOVL_M:
        case OpcodeType::MOVB_L0:
        case OpcodeType::MOVW_L0:
        case OpcodeType::MOVL_L0:
        case OpcodeType::MOVB_S0:
        case OpcodeType::MOVW_S0:
        case OpcodeType::MOVL_S0:
        case OpcodeType::MOVL_L4:
        case OpcodeType::MOVL_S4:
        case OpcodeType::MACW:
        case OpcodeType::MACL:
        case OpcodeType::LDS_PR_M:
        case OpcodeType::STS_PR_M:
        case OpcodeType::LDS_MACL_M:
        case OpcodeType::STS_MACH_M:
        case OpcodeType::LDC_GBR_M:
        case OpcodeType::STC_VBR_M:
        case OpcodeType::STC_SR_M: ops.push_back(static_cast<uint16_t>(op)); break;
        default: break;
        }
    }
    std::mt19937 rng{0x510A};
    const auto address = [&rng]() -> uint32_t {
        const uint32_t offset = 0x40000 + rng() % 0x40000;
        uint32_t a = 0;
        switch (rng() % 10) {
        case 0: a = 0x22000000 + (offset & 0xFFFF); break;
        case 1: a = 0x02000000 + (offset & 0xFFFF); break;
        case 2: a = 0x46000000 + offset; break;               // associative purge
        case 3: a = 0x60000000 + (rng() & 0x1FFFFFFF); break; // cache address array
        case 4: a = 0xC0000000 + (rng() & 0xFFF); break;      // cache data array
        case 5: a = 0xFFFFFF00 + (rng() & 0x1F); break;       // DIVU
        case 6: a = 0xFFFFFE10 + (rng() & 0x0F); break;       // FRT
        case 7: a = 0x26000000 + offset; break;
        case 8: a = 0x00002000 + rng() % 0x1000; break;
        default: a = 0x06000000 + offset; break;
        }
        return rng() % 8 == 0 ? a : a & ~3u;
    };
    A64Pair p;
    REQUIRE(p.exec != nullptr);
    uint32_t interrupts = 0;
    for (int i = 0; i < 6000; ++i) {
        std::vector<uint16_t> code;
        for (int k = 0; k < 5; ++k) {
            code.push_back(ops[rng() % ops.size()]);
            if (rng() % 6 == 0) {
                code.push_back(0xA000); // bra to the instruction after the slot
            }
        }
        code.insert(code.end(), 30, kNop);
        auto state = p.ref.BaseState(kCode);
        for (auto &r : state.R) {
            r = address();
        }
        state.R[0] = rng() % 4 == 0 ? rng() % 64 : 0;
        state.R[15] = 0x0600F000;
        state.GBR = address() & ~3u;
        state.VBR = kVbr;
        state.SR = (rng() % 3 == 0 ? 0xF0 : 0xE0) | (rng() % 16 == 0 ? 2 : 0) | (rng() & 0x301);
        state.fetchedOpcodes = static_cast<uint32_t>(code[0]) << 16 | code[1];
        state.divu.DVSR = rng() % 2; // a write to DVDNT or DVDNTL divides; by zero, that raises an interrupt
        state.divu.DVCR = 2;
        state.divu.VCRDIV = kVector;
        state.intc.levels.fill(0);
        state.intc.levels[static_cast<size_t>(ymir::sh2::InterruptSource::DIVU_OVFI)] = 15;
        state.intc.vectors[static_cast<size_t>(ymir::sh2::InterruptSource::DIVU_OVFI)] = kVector;
        for (Rig *rig : {&p.ref, &p.jit}) {
            rig->Write32(kVbr + kVector * 4, kHandler);
            rig->WriteCode(kHandler, std::vector<uint16_t>(30, kNop));
        }
        p.Start(kCode, code, state, i % 3 == 0 ? 2 + i % 4 : 0);
        INFO("run " << i << " code " << Hex({code.begin(), code.begin() + 10}));
        const uint32_t length = i % 4 == 0 ? 1 : (i % 4 == 1 ? 5 : (i % 4 == 2 ? 13 : 40));
        for (int slice = 0; slice < 8; ++slice) {
            const std::string diff = p.Slice(length);
            bool rewritten = false; // a block that changes itself while it runs is a known deviation
            for (uint32_t w = 0; w + 1 < code.size(); w += 2) {
                rewritten = rewritten || p.ref.Read32(kCode + w * 2) != (uint32_t{code[w]} << 16 | code[w + 1]);
            }
            // The same goes for whatever memory holds where an interrupt without a handler leads.
            const uint32_t pc = p.ref.State().PC;
            const bool stray = !(pc >= kCode && pc < kCode + 80) && !(pc >= kHandler && pc < kHandler + 80);
            if (rewritten || (stray && pc == p.jit.State().PC)) {
                break;
            }
            INFO("slice " << slice << " of " << length << ": " << diff);
            REQUIRE(diff.empty());
        }
        const uint32_t pc = p.ref.State().PC;
        interrupts += pc >= kHandler && pc < kHandler + 80 ? 1 : 0;
    }
    const auto &stats = p.exec->GetStats();
    CHECK(interrupts > 100);
    CHECK(stats.sideExits < stats.entries / 4);
}

TEST_CASE("A64 JIT: SR loads and RTE let a raised interrupt through at the same instruction", "[jit][a64][sr]") {
    if (!brimir::jit::IsA64JitAvailable()) {
        SKIP("no A64 JIT in this build");
    }
    constexpr uint32_t kVbr = 0x06008000;
    constexpr uint32_t kVector = 0x50;
    constexpr uint32_t kHandler = 0x06009000;
    constexpr uint32_t kStack = 0x0600F000;
    std::mt19937 rng{0x5EED};
    A64Pair p;
    REQUIRE(p.exec != nullptr);
    uint32_t taken = 0;
    for (int i = 0; i < 3000; ++i) {
        std::vector<uint16_t> code(3, 0x7101); // add #1,R1
        switch (i % 4) {
        case 0: code.push_back(0x420E); break;                    // ldc R2,SR
        case 1: code.push_back(0x4307); break;                    // ldc.l @R3+,SR
        case 2: code.insert(code.end(), {0xA000, 0x420E}); break; // bra ; ldc R2,SR
        default: code.insert(code.end(), {0x002B, 0x0402}); break; // rte ; stc SR,R4
        }
        code.insert(code.end(), {0x7101, 0x6432, 0x7101, 0x0402});
        code.insert(code.end(), 30, kNop);
        auto state = p.ref.BaseState(kCode);
        state.SR = 0xF0 | (rng() & 0x303);
        state.R[2] = rng();
        state.R[3] = 0x06040000;
        state.R[15] = rng() % 8 == 0 ? kStack | 0x20000000 : kStack;
        state.VBR = kVbr;
        state.fetchedOpcodes = static_cast<uint32_t>(code[0]) << 16 | code[1];
        state.divu.DVCR = 2;
        state.divu.VCRDIV = kVector;
        state.intc.levels.fill(0);
        state.intc.levels[static_cast<size_t>(ymir::sh2::InterruptSource::DIVU_OVFI)] = 10;
        state.intc.vectors[static_cast<size_t>(ymir::sh2::InterruptSource::DIVU_OVFI)] = kVector;
        const uint32_t sr = rng();
        const uint32_t target = kCode + 0x20 + (rng() & 2);
        p.Start(kCode, code, state);
        for (Rig *rig : {&p.ref, &p.jit}) {
            rig->Write32(kVbr + kVector * 4, kHandler);
            rig->WriteCode(kHandler, std::vector<uint16_t>(40, kNop));
            rig->Write32(0x06040000, sr);
            rig->Write32(kStack, target);
            rig->Write32(kStack + 4, sr);
            auto &ctx = rig->sh2->GetJitContext();
            if (i % 8 < 6) {
                ctx.write(ctx.sh2, 0xFFFFFF00, 4, 0);    // DVSR
                ctx.write(ctx.sh2, 0xFFFFFF04, 4, 1234); // DVDNT: overflows, which raises the interrupt
            }
        }
        INFO("run " << i << " sr " << std::hex << sr << " r2 " << state.R[2]);
        const uint32_t length = 1 + i / 4 % 17;
        for (uint32_t done = 0; done < 40; done += length) {
            const std::string diff = p.Slice(length);
            INFO("after " << std::dec << done << " by " << length << ": " << diff);
            REQUIRE(diff.empty());
        }
        const uint32_t pc = p.ref.State().PC;
        taken += pc >= kHandler && pc < kHandler + 80 ? 1 : 0;
    }
    CHECK(taken > 500);
    CHECK(taken < 2500);
}

TEST_CASE("A64 JIT: an interrupt that stays raised is taken again after every RTE", "[jit][a64][sr]") {
    // Sega Rally's slave SH-2 polls memory like this, with a blanking interrupt that its handler does not end.
    if (!brimir::jit::IsA64JitAvailable()) {
        SKIP("no A64 JIT in this build");
    }
    constexpr uint32_t kVbr = 0x06008000;
    constexpr uint32_t kVector = 0x50;
    constexpr uint32_t kHandler = 0x06009000;
    A64Pair p;
    REQUIRE(p.exec != nullptr);
    std::mt19937 rng{0x4A11};
    for (int run = 0; run < 40; ++run) {
        // mov.b @(1,R1),R0 ; tst #$80,R0 ; bt to the first ; the slot of the handler's RTE counts in R4
        const std::vector<uint16_t> code{0x8411, 0xC880, 0x89FC, kNop, kNop};
        auto state = p.ref.BaseState(kCode);
        state.SR = 0;
        state.R[1] = 0x06040000;
        state.R[15] = 0x0600F000;
        state.VBR = kVbr;
        state.fetchedOpcodes = static_cast<uint32_t>(code[0]) << 16 | code[1];
        state.divu.DVCR = 2;
        state.divu.VCRDIV = kVector;
        state.intc.levels.fill(0);
        state.intc.levels[static_cast<size_t>(ymir::sh2::InterruptSource::DIVU_OVFI)] = 6;
        state.intc.vectors[static_cast<size_t>(ymir::sh2::InterruptSource::DIVU_OVFI)] = kVector;
        p.Start(kCode, code, state);
        for (Rig *rig : {&p.ref, &p.jit}) {
            rig->Write32(0x06040000, 0);
            rig->Write32(kVbr + kVector * 4, kHandler + (run & 1) * 2);
            rig->WriteCode(kHandler, {0x7301, 0x2F06, 0x7301, 0x60F6, 0x002B, 0x7401, kNop, kNop});
            auto &ctx = rig->sh2->GetJitContext();
            ctx.write(ctx.sh2, 0xFFFFFF00, 4, 0);    // DVSR
            ctx.write(ctx.sh2, 0xFFFFFF04, 4, 1234); // DVDNT: overflows, which raises the interrupt
        }
        INFO("run " << run);
        for (int slice = 0; slice < 400; ++slice) {
            const std::string diff = p.Slice(run % 4 == 0 ? 32 : 1 + rng() % 40);
            INFO("slice " << slice << ": " << diff);
            REQUIRE(diff.empty());
        }
        CHECK(p.ref.State().R[4] > 100);
    }
}

TEST_CASE("A64 JIT: a state loaded between slices goes on from there, also at the same PC", "[jit][a64][state]") {
    if (!brimir::jit::IsA64JitAvailable()) {
        SKIP("no A64 JIT in this build");
    }
    // bra to its own slot ; add #1,R1 (in the slot, then again) ; bra to the start ; mov.l @R3,R2
    const std::vector<uint16_t> code{0xAFFF, 0x7101, 0xAFFC, 0x6232, kNop, kNop};
    A64Pair p;
    REQUIRE(p.exec != nullptr);
    auto start = p.ref.BaseState(kCode);
    start.R[3] = 0x06040000;
    start.fetchedOpcodes = static_cast<uint32_t>(code[0]) << 16 | code[1];
    p.Start(kCode, code, start);
    std::mt19937 rng{0x10AD};
    std::vector<ymir::savestate::SH2SaveState> states;
    int loads = 0;
    for (int slice = 0; slice < 20000; ++slice) {
        const std::string diff = p.Slice(1 + rng() % 9);
        INFO("slice " << slice << ", loads " << loads << ": " << diff);
        REQUIRE(diff.empty());
        const auto now = p.ref.State();
        if (states.size() < 200) {
            states.push_back(now);
            continue;
        }
        const auto &other = states[rng() % states.size()];
        if (other.PC == now.PC && (other.delaySlot != now.delaySlot || other.wbReg != now.wbReg || rng() % 8 == 0)) {
            for (Rig *rig : {&p.ref, &p.jit}) {
                rig->Load(other);
            }
            p.refSpill = p.jitSpill = 0;
            ++loads;
        }
    }
    CHECK(loads > 500);
}
TEST_CASE("A64 JIT: polling the timer status sees every change at the same instruction", "[jit][a64][frt]") {
    if (!brimir::jit::IsA64JitAvailable()) {
        SKIP("no A64 JIT in this build");
    }
    constexpr uint32_t kVbr = 0x06008000;
    constexpr uint32_t kVector = 0x50;
    constexpr uint32_t kHandler = 0x06009000;
    // loop: mov.b @R8,R0 ; add #1,R1 ; tst #mask,R0 ; bt loop ; mov.b @R8,R2 ; mov.b R3,@R8 ; mov.b @R9,R4 ;
    //       mov.b @R10,R5 ; bra loop ; mov.b @R8,R6
    const std::vector<uint16_t> loop = {0x6080, 0x7101, 0xC88E, 0x89FB, 0x6280, 0x2830, 0x6490, 0x65A0, 0xAFF6, 0x6680};
    std::mt19937 rng{0xF27};
    A64Pair p;
    REQUIRE(p.exec != nullptr);
    uint32_t changes = 0;
    uint32_t interrupts = 0;
    for (int i = 0; i < 1500; ++i) {
        auto state = p.ref.BaseState(kCode);
        state.SR = i % 3 == 0 ? 0xF0 : 0x00;
        state.VBR = kVbr;
        state.R[3] = rng() & 1;       // CCLRA
        state.R[8] = 0xFFFFFE11;      // FTCSR
        state.R[9] = 0xFFFFFE12;      // FRC, high byte
        state.R[10] = 0xFFFFFE13;     // FRC, low byte
        state.R[15] = 0x0600F000;
        state.fetchedOpcodes = static_cast<uint32_t>(loop[0]) << 16 | loop[1];
        state.frt.TCR = rng() % 3;
        state.frt.FRC = i % 4 == 0 ? 0xFFFF - rng() % 24 : rng();
        state.frt.OCRA = state.frt.FRC + rng() % 24;
        state.frt.OCRB = state.frt.FRC + rng() % 48;
        state.frt.FTCSR = rng() & 1;
        state.frt.TIER = i % 2 == 0 ? 0x01 : 0x01 | (rng() & 0x0E);
        state.intc.levels.fill(0);
        for (const auto source : {ymir::sh2::InterruptSource::FRT_OCI, ymir::sh2::InterruptSource::FRT_OVI}) {
            state.intc.levels[static_cast<size_t>(source)] = 9;
            state.intc.vectors[static_cast<size_t>(source)] = kVector;
        }
        p.Start(kCode, loop, state);
        for (Rig *rig : {&p.ref, &p.jit}) {
            rig->Write32(kVbr + kVector * 4, kHandler);
            rig->WriteCode(kHandler, std::vector<uint16_t>(300, kNop));
        }
        INFO("run " << i << " FRC " << state.frt.FRC << " OCRA " << state.frt.OCRA << " OCRB " << state.frt.OCRB
                    << " TCR " << int{state.frt.TCR} << " TIER " << int{state.frt.TIER});
        const uint32_t length = i % 5 == 0 ? 1 + rng() % 200 : 32;
        for (int slice = 0; slice < 12; ++slice) {
            const std::string diff = p.Slice(length);
            INFO("slice " << slice << " of " << length << ": " << diff);
            REQUIRE(diff.empty());
        }
        const auto end = p.ref.State();
        changes += (end.R[2] & 0x0E) != 0 ? 1 : 0;
        interrupts += end.R[15] != state.R[15] ? 1 : 0; // the exception entry pushes PC and SR
    }
    CHECK(changes > 300);
    CHECK(interrupts > 100);
}

TEST_CASE("A64 JIT: the core runs it when SH-2 JIT is on", "[jit][a64][core]") {
    using brimir::jit::BackendKind;
    if (!brimir::jit::IsA64JitAvailable()) {
        CHECK(brimir::jit::CoreBackend() == brimir::jit::DefaultBackend());
        SKIP("no A64 JIT in this build");
    }
    CHECK(brimir::jit::CoreBackend() == BackendKind::A64);
    brimir::CoreWrapper core;
    CHECK(core.GetSH2JitBackend() == BackendKind::A64);
    REQUIRE(core.Initialize());
    auto *saturn = core.GetSaturn();
    CHECK(saturn->masterSH2.GetJitExecutor() == nullptr); // off until asked for
    for (int round = 0; round < 2; ++round) {
        core.SetSH2JitEnabled(true);
        REQUIRE(core.GetA64JitExecutor(true) != nullptr);
        REQUIRE(core.GetA64JitExecutor(false) != nullptr);
        CHECK(core.GetSH2JitExecutor(true) == nullptr);
        CHECK(saturn->masterSH2.GetJitExecutor() == core.GetA64JitExecutor(true));
        CHECK(saturn->slaveSH2.GetJitExecutor() == core.GetA64JitExecutor(false));
        CHECK_FALSE(core.GetA64JitExecutor(true)->HasFailed());
        core.SetSH2JitEnabled(false);
        CHECK(saturn->masterSH2.GetJitExecutor() == nullptr);
        CHECK(saturn->slaveSH2.GetJitExecutor() == nullptr);
    }
}