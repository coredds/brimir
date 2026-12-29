#pragma once

// Internal to src/jit/src/a64: the compiled-code ABI of the lean ARM64 JIT and its block compiler.
//
// Host registers in native code:
//   w0-w15 R0-R15          x19 &R[0] (every other SH-2 field is addressed from it)
//   w20 SR (T not kept)    w21 T (0 or 1)
//   x22 cycles left in the slice (> 0 at every instruction start)
//   x23 bus page table     x24 PC hash table (Cell pointers)
//   x26 host address of the block's first code word
//   w27 target of the last delayed branch (m_delaySlotTarget)
//   w28 write-back register at a block entry (kNoWb: none)
//   x16, x17, x25, x30 scratch
// Native code is entered only with no interrupt pending, allowed or not. One can become pending only in an access that
// takes a callback (SlowAccess) and when SR is loaded (SetSr); the budget is then lowered by kInterruptDebt, which ends
// the slice after that instruction, and the executor adds it back. PC, the write-back register, the fetch buffer and
// the delay slot flag are not kept up to date in native code: every way out says what they are (Exit). A slice is only
// 32 cycles long, so the plain end of one is dealt with here (Stubs::run); the executor sees to the rest.

#include <ymir/hw/sh2/sh2_jit_iface.hpp>

#include <asmjit/a64.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace brimir::jit::lean {

constexpr uint32_t kNoWb = 0xFF;
constexpr uint32_t kHashBits = 12;
constexpr uint32_t HashIndex(uint32_t pc) {
    return (pc >> 1) & ((1u << kHashBits) - 1);
}

// Compiled code of one guest block.
struct Block {
    const void *clean = nullptr; // entry with no write-back register
    const void *dirty = nullptr; // entry with w28 set
    std::vector<uint16_t> code;  // the guest instructions it was compiled from
};

// One guest PC that native code can jump to. Its address is embedded in native code, so cells live until the next
// flush. Without a compiled block both entries are the stub that returns to the executor.
struct Cell {
    const void *clean = nullptr;
    const void *dirty = nullptr;
    uint32_t pc = 0;
    bool interpretOnly = false;                 // the first instruction is not compiled ...
    uint16_t unsupported = 0;                   // ... while it is this one (whatever it is, with host null)
    const uint8_t *host = nullptr;              // the first instruction in host memory
    std::vector<std::unique_ptr<Block>> blocks; // every version compiled so far
};

struct Frame {
    // Where to go on in the next slice: the entry, x25 there and the state it belongs to (a save state may be loaded
    // in between).
    const void *resumeEntry;
    const void *resumeAt;
    uint32_t resumeFetched;
    uint32_t resumeTarget; // m_delaySlotTarget
    uint32_t resumePc;
    uint32_t resumeKey; // the write-back register, and the delay slot flag in bit 8
    bool resumeValid;
    // Set by an access that reset the CPU (Flush), and whether one is going on.
    bool flushRequested;
    bool inAccess;

    // Out, for an exit that the executor sees to (kRunExit).
    int64_t budget;   // cycles left in the slice
    uint32_t wb;      // the write-back register at the block's entry
    uint32_t pc;
    uint32_t fetched; // the fetch buffer as it is in guest memory (kExitFetched)
    uint32_t value;   // of a slow load

    uint64_t target;  // the slice's cycle target
    uint64_t entries; // times native code was entered

    // FTCSR, the timer register that an idle slave SH-2 polls: while its value cannot change in the slice, native code
    // reads it here and only the last read is done for real, before anything else can see the difference.
    int64_t lastPoll;     // out: the budget at the last such read, or 0
    int32_t ftcsr;        // sign-extended like any byte
    bool steadyFtcsr;     // whether it can be read here
    bool pollsFtcsr;      // it was read by SlowAccess: preparePoll is called at the next entry

    // The same in every slice.
    uint8_t *base; // &R[0]
    const uint8_t *pages;
    Cell **table; // the hash table, after the kTableStubs entries below it
    const void *miss; // Stubs::miss
    const ymir::sh2::SH2JitContext *ctx;
    void *sh2;
    int64_t (*slowAccess)(Frame *frame, uint32_t address, uint32_t flags, uint32_t value, int64_t budget);
    void (*preparePoll)(Frame *frame);
    void (*settlePoll)(Frame *frame); // does the last read (lastPoll) for real
    void (*refill)(void *sh2, uint32_t address);
};
constexpr int64_t kInterruptDebt = int64_t{1} << 40;

// Flags of a slow access, on top of log2 of its size.
constexpr uint32_t kSlowWrite = 4;
constexpr uint32_t kSlowMayWait = 8; // the interpreter's handler checks for a bus wait first
constexpr int64_t kSlowReset = INT64_MIN;
constexpr uint32_t kFtcsr = 0xFFFFFE11;

// What native code returns: how it was left, flags on top and the write-back register in bits 8-15.
enum Exit : uint32_t {
    kExitSlice = 0,       // at an instruction boundary
    kExitInterpret = 1,   // the instruction at PC must run on the interpreter
    kExitMiss = 2,        // no native code at PC
    kExitStale = 3,       // the guest code at PC is not what was compiled
    kExitResumeStale = 4, // the same, for a block entered at its resume entry: nothing was done
    kExitReset = 5,       // an access reset the CPU: its state is not native code's to store
    kExitReason = 7,
    kExitSlot = 0x10,        // PC is in the delay slot of the last delayed branch
    kExitClearsAllow = 0x20, // the last instruction keeps interrupts out for one more
    kExitEntryWb = 0x40,     // the write-back register is frame->wb
    kExitFetched = 0x80,     // frame->fetched is in the fetch buffer
    kExitWbShift = 8,
    kExitRefill = 0x10000,    // load the fetch buffer from PC
    kExitRefillOdd = 0x20000, // the same, only when PC & 2
    kExitResume = 0x40000,    // frame->resumeEntry and resumeAt are set
};

// Routines native code reaches through the words before the hash table (x24 - 8 * index).
enum TableStub : uint32_t {
    kStubLeave = 1,    // w17: exit; w16: PC; w25: fetched; x30, x26: resumeAt, resumeEntry
    kStubStale = 2,    // x17: Cell
    kStubMissPc = 3,   // w16: PC
    kStubSlow = 4,     // see EmitStubs
    kStubUncached = 5, // + log2(size), + 3 for a store: see EmitStubs
    kTableStubs = 11,
};

// Runs native code from the SH-2's state until the slice is over (executed < target). Returns the new executed count
// with the state up to date, or one of these.
using RunFn = uint64_t (*)(Frame *frame, uint64_t executed, uint64_t target);
constexpr uint64_t kRunExit = uint64_t{1} << 63;    // left for the reason in the low half (Exit); the state is not set
constexpr uint64_t kRunNothing = uint64_t{3} << 62; // nothing was done: there is no native code to run from here

struct Stubs {
    RunFn run = nullptr;
    const void *miss = nullptr;          // x17: Cell; the entries of a cell without a block
    const void *table[kTableStubs] = {}; // by TableStub
};

// Offsets of the SH-2's fields from &R[0].
struct StateLayout {
    int32_t pc, pr, gbr, vbr, sr, mac, delayTarget, pendingLevel, delaySlot, wbReg, intrPending, intrAllow, fetched;
};

// Fills `out`; false if a field is out of reach of a plain load or store.
bool GetStateLayout(const ymir::sh2::SH2JitContext &ctx, StateLayout &out);

bool EmitStubs(asmjit::JitRuntime &runtime, const StateLayout &layout, const ymir::sh2::SH2JitBusLayout &bus,
               Stubs &out);

struct CompileInput {
    const ymir::sh2::SH2JitContext &ctx;
    const StateLayout &layout;
    Cell &cell;                              // cell.pc and cell.host are set
    std::function<Cell *(uint32_t)> cellFor; // finds or adds the cell of a PC
};

// False if the first instruction is not compiled or the assembler failed.
bool CompileBlock(asmjit::JitRuntime &runtime, const CompileInput &in, Block &out, size_t &bytes);

} // namespace brimir::jit::lean
