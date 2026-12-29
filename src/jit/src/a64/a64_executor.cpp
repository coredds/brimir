#include "a64_compiler.hpp"

#include <brimir/jit/a64_executor.hpp>
#include <brimir/jit/bus_fast_path.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <unordered_map>

namespace brimir::jit {

namespace {

using namespace lean;

constexpr uint64_t kMaxCodeBytes = 48u << 20;
constexpr size_t kMaxVersions = 8; // compiled versions kept per PC (overlaid code comes back)
constexpr uint32_t kHeatMask = 0xFFFF;
constexpr uint8_t kNotCold = 0xFF; // the heat of code that Run has to look at: compiled, or not to be compiled
constexpr std::chrono::steady_clock::duration kLongestRest = std::chrono::milliseconds{2};
constexpr uint32_t kRestChecks = 16; // the clock is read once in so many slices: they are only 32 cycles long

uint16_t ReadHost16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] << 8 | p[1]);
}

class Executor64 final : public A64Executor {
public:
    Executor64(uint32_t heatThreshold, uint32_t compileRest)
        : m_hot(static_cast<uint8_t>(std::clamp<uint32_t>(heatThreshold, 1, kNotCold - 1) - 1))
        , m_compileRest(compileRest)
        , m_heat(kHeatMask + 1)
        , m_memory(kTableStubs + (size_t{1} << kHashBits))
        , m_table(reinterpret_cast<Cell **>(m_memory.data() + kTableStubs)) {
        m_none.pc = 1; // never a valid PC
        std::fill_n(m_table, size_t{1} << kHashBits, &m_none);
    }

    const Stats &GetStats() const override {
        m_stats.entries = m_frame.entries;
        return m_stats;
    }

    bool HasFailed() const override { return m_failed; }

    uint64 Run(ymir::sh2::SH2JitContext &ctx, uint64 executed, uint64 target) override {
        uint64_t result = kRunNothing;
        if (m_ready && executed < target) [[likely]] {
            result = m_stubs.run(&m_frame, executed, target);
            if ((result & kRunExit) == 0) [[likely]] {
                return result;
            }
        }
        return RunOn(ctx, executed, target, result);
    }

    void Flush() override {
        if (m_frame.inAccess) { // native code returns at once, and the flush follows
            m_frame.flushRequested = true;
            return;
        }
        std::fill_n(m_table, size_t{1} << kHashBits, &m_none);
        std::fill(m_heat.begin(), m_heat.end(), uint8_t{0});
        m_frame.resumeValid = false;
        m_cells.clear();
        m_store.clear();
        m_runtime.reset();
        m_ready = false;
        m_stats.codeBytes = 0;
        ++m_stats.flushes;
    }

private:
    // Everything but a slice that native code starts and ends by itself. `result`: of Stubs::run, for this slice.
    uint64 RunOn(ymir::sh2::SH2JitContext &ctx, uint64 executed, uint64 target, uint64_t result) {
        // Where a slice starts is no place that the code jumps to, so it does not count as a run.
        for (uint8_t run = 0; executed < target; run = 1) {
            if (result == kRunNothing) {
                executed = Step(ctx, executed, target, run);
            } else {
                executed = Leave(ctx, static_cast<uint32_t>(result), target);
            }
            result = kRunNothing;
            if (executed < target && m_ready && !*ctx.delaySlot && !*ctx.intrPending) {
                result = m_stubs.run(&m_frame, executed, target);
                if ((result & kRunExit) == 0) {
                    return result;
                }
            }
        }
        *ctx.cyclesExecuted = executed;
        return executed;
    }

    // Where native code cannot start: interprets, or finds or compiles the code at PC.
    uint64 Step(ymir::sh2::SH2JitContext &ctx, uint64 executed, uint64 target, uint8_t run) {
        const uint32_t pc = *ctx.PC;
        m_frame.resumeValid = false;
        if (*ctx.delaySlot || *ctx.intrPending || *ctx.intcPendingLevel > ((*ctx.SR >> 4) & 0xF)) {
            *ctx.cyclesExecuted = executed;
            m_stats.interpreted += ctx.interpretPending(ctx.sh2, target);
            return *ctx.cyclesExecuted;
        }
        uint8_t &heat = m_heat[(pc >> 1) & kHeatMask];
        if (heat < (m_resting ? kNotCold : m_hot)) {
            heat += heat < kNotCold - 1 ? run : 0;
            return InterpretCold(ctx, executed, target);
        }
        if (!m_ready && !Setup(ctx)) {
            return Interpret(ctx, executed);
        }
        Cell *&cell = m_table[HashIndex(pc)];
        if (cell->pc != pc) {
            cell = CellFor(pc);
        }
        if (cell->clean == m_stubs.miss) {
            bool one = false;
            if (!Warm(ctx, *cell, one)) {
                return one ? Interpret(ctx, executed) : InterpretCold(ctx, executed, target);
            }
        }
        // The buffered instruction runs, whatever memory holds now.
        if ((pc & 2) != 0 && ReadHost16(cell->host) != static_cast<uint16_t>(*ctx.fetchedOpcodes)) {
            return Interpret(ctx, executed);
        }
        return executed;
    }

    // Brings the SH-2's state up to date after native code left with `exit`. Returns the executed count.
    uint64 Leave(ymir::sh2::SH2JitContext &ctx, uint32_t exit, uint64 target) {
        SettleFtcsr(&m_frame);
        if (m_frame.budget < -kInterruptDebt / 2) {
            m_frame.budget += kInterruptDebt;
        }
        uint64 executed = target - static_cast<uint64_t>(m_frame.budget);
        const uint32_t reason = exit & kExitReason;
        if (reason == kExitReset) {
            // As the other JIT: the access's own cycles are not counted (design/sh2-jit.md, 6.5).
            m_frame.flushRequested = false;
            Flush();
            return executed;
        }
        if (reason == kExitResumeStale) {
            return executed; // nothing was done, and there is nothing to resume any more
        }

        const uint32_t pc = m_frame.pc;
        const bool slot = (exit & kExitSlot) != 0;
        *ctx.PC = pc;
        *ctx.wbReg = static_cast<uint8_t>((exit & kExitEntryWb) != 0 ? m_frame.wb : exit >> kExitWbShift);
        *ctx.delaySlot = slot;
        *ctx.intrAllow = (exit & kExitClearsAllow) == 0;
        if ((exit & kExitFetched) != 0) {
            *ctx.fetchedOpcodes = __builtin_bswap32(m_frame.fetched);
        }
        if ((exit & kExitRefill) != 0 || ((exit & kExitRefillOdd) != 0 && (pc & 2) != 0)) {
            ctx.refillPipeline(ctx.sh2, pc);
        }
        if (*ctx.intcPendingLevel > ((*ctx.SR >> 4) & 0xF)) { // raised by an access
            *ctx.intrPending = !slot;
        }
        m_frame.resumeValid = (exit & kExitResume) != 0;
        m_frame.resumePc = pc;
        m_frame.resumeKey = *ctx.wbReg | static_cast<uint32_t>(slot) << 8;
        m_frame.resumeFetched = *ctx.fetchedOpcodes;
        m_frame.resumeTarget = *ctx.delaySlotTarget;
        switch (reason) {
        case kExitInterpret:
            ++m_stats.sideExits;
            executed = Interpret(ctx, executed);
            break;
        case kExitStale:
            ++m_stats.stale;
            Restore(*CellFor(pc));
            break;
        case kExitMiss: ++m_stats.misses; break;
        default: break;
        }
        return executed;
    }

    // Before native code starts, when the last slice read FTCSR: whether it can be read from the frame in this one.
    static void PreparePoll(Frame *frame) {
        frame->steadyFtcsr = false;
        if (frame->pollsFtcsr) {
            const int32_t value = frame->ctx->steadyFTCSR(frame->sh2, frame->target);
            frame->steadyFtcsr = value >= 0;
            frame->ftcsr = static_cast<int8_t>(value);
            frame->pollsFtcsr = false;
        }
    }
    // Does the last read of FTCSR that native code did from the frame.
    static void SettleFtcsr(Frame *frame) {
        if (frame->lastPoll != 0) {
            const ymir::sh2::SH2JitContext &ctx = *frame->ctx;
            *ctx.cyclesExecuted = frame->target - static_cast<uint64_t>(frame->lastPoll);
            ctx.onChipRead(ctx.sh2, kFtcsr, 1);
            frame->lastPoll = 0;
            frame->pollsFtcsr = true; // go on like this in the next slice
        }
    }

    // An access native code does not do itself, with the interpreter's own functions. Returns its cycles less one, or
    // minus its cycles if it has to wait for the bus, or kSlowReset.
    static int64_t SlowAccess(Frame *frame, uint32_t address, uint32_t flags, uint32_t value, int64_t budget) {
        const ymir::sh2::SH2JitContext &ctx = *frame->ctx;
        const uint32_t size = 1u << (flags & 3);
        const bool write = (flags & kSlowWrite) != 0;
        SettleFtcsr(frame);
        frame->steadyFtcsr = false; // this access may change it
        frame->pollsFtcsr = frame->pollsFtcsr || address == kFtcsr;
        *ctx.cyclesExecuted = frame->target - static_cast<uint64_t>(budget);
        frame->inAccess = true; // see Flush
        const bool onChip = address >> 29 == 7;
        int64_t cycles = onChip ? 4 : static_cast<int64_t>(ctx.accessCycles(ctx.sh2, address, size, write));
        const bool wait = (flags & kSlowMayWait) != 0 && ctx.busWait(ctx.sh2, address, size, write);
        if (wait) {
        } else if (write) {
            ctx.write(ctx.sh2, address, size, value);
        } else {
            value = onChip ? ctx.onChipRead(ctx.sh2, address, size) : ctx.read(ctx.sh2, address, size, false);
            frame->value = size == 1   ? static_cast<uint32_t>(static_cast<int8_t>(value))
                           : size == 2 ? static_cast<uint32_t>(static_cast<int16_t>(value))
                                       : value;
        }
        frame->inAccess = false;
        if (frame->flushRequested) [[unlikely]] {
            return kSlowReset;
        }
        if (*ctx.intcPendingLevel > ((*ctx.SR >> 4) & 0xF)) [[unlikely]] {
            cycles += kInterruptDebt;
        }
        return wait ? -cycles : cycles - 1;
    }
    uint64 Interpret(ymir::sh2::SH2JitContext &ctx, uint64 executed) {
        ++m_stats.interpreted;
        *ctx.cyclesExecuted = executed;
        return executed + ctx.interpretOne(ctx.sh2);
    }

    // Interprets up to code that is compiled or can be now.
    uint64 InterpretCold(ymir::sh2::SH2JitContext &ctx, uint64 executed, uint64 target) {
        if (m_resting && ++m_restChecks % kRestChecks == 0) {
            m_resting = std::chrono::steady_clock::now() < m_restEnd;
        }
        *ctx.cyclesExecuted = executed;
        m_stats.interpreted +=
            ctx.interpretRun(ctx.sh2, target, m_heat.data(), kHeatMask, m_resting ? kNotCold : m_hot);
        return *ctx.cyclesExecuted;
    }

    bool Setup(const ymir::sh2::SH2JitContext &ctx) {
        if (m_failed) {
            return false;
        }
        m_runtime = std::make_unique<asmjit::JitRuntime>();
        if (ctx.bus.pages == nullptr || ctx.intcPendingLevel == nullptr || ctx.onChipRead == nullptr ||
            ctx.steadyFTCSR == nullptr || !GetStateLayout(ctx, m_layout) ||
            !EmitStubs(*m_runtime, m_layout, ctx.bus, m_stubs)) {
            m_failed = true;
            m_runtime.reset();
            return false;
        }
        m_frame.base = reinterpret_cast<uint8_t *>(ctx.R);
        m_frame.pages = ctx.bus.pages;
        m_frame.table = m_table;
        m_frame.miss = m_stubs.miss;
        m_frame.ctx = &ctx;
        m_frame.sh2 = ctx.sh2;
        m_frame.slowAccess = &SlowAccess;
        m_frame.preparePoll = &PreparePoll;
        m_frame.settlePoll = &SettleFtcsr;
        m_frame.refill = ctx.refillPipeline;
        for (uint32_t i = 1; i < kTableStubs; ++i) {
            m_memory[kTableStubs - i] = reinterpret_cast<uintptr_t>(m_stubs.table[i - 1]);
        }
        m_ready = true;
        return true;
    }

    Cell *CellFor(uint32_t pc) {
        Cell *&cell = m_cells[pc];
        if (cell == nullptr) {
            cell = &m_store.emplace_back();
            cell->pc = pc;
            cell->clean = cell->dirty = m_stubs.miss;
        }
        return cell;
    }

    // Compiles a cell without a block, unless the last compile was just now; true if it has one then. Otherwise `one` is
    // set when only the instruction at PC has to be interpreted, and `cell` may be gone (a flush).
    bool Warm(ymir::sh2::SH2JitContext &ctx, Cell &cell, bool &one) {
        if (cell.interpretOnly && (cell.host == nullptr || ReadHost16(cell.host) == cell.unsupported)) {
            one = true;
            return false;
        }
        if (m_resting) {
            return false;
        }
        m_heat[(cell.pc >> 1) & kHeatMask] = kNotCold;
        const uint32_t partition = cell.pc >> 29;
        const uint8_t *page =
            partition == 0 || partition == 1 || partition == 5 ? PageArrayAt(ctx.bus, cell.pc) : nullptr;
        if (page == nullptr || (cell.pc & 1) != 0) {
            cell.interpretOnly = one = true;
            return false;
        }
        cell.host = page + (cell.pc & ((1u << ctx.bus.pageShift) - 1));
        const auto start = std::chrono::steady_clock::now();
        auto block = std::make_unique<Block>();
        size_t bytes = 0;
        const bool ok =
            CompileBlock(*m_runtime, {ctx, m_layout, cell, [this](uint32_t pc) { return CellFor(pc); }}, *block, bytes);
        const auto end = std::chrono::steady_clock::now();
        m_stats.compileNs +=
            static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
        m_resting = m_compileRest != 0;
        m_restEnd = end + std::min<std::chrono::steady_clock::duration>((end - start) * m_compileRest, kLongestRest);
        if (!ok) {
            cell.interpretOnly = one = true;
            cell.unsupported = ReadHost16(cell.host); // judged again once it changes
            return false;
        }
        cell.interpretOnly = false;
        ++m_stats.compiled;
        m_stats.codeBytes += bytes;
        if (m_stats.codeBytes > kMaxCodeBytes) {
            Flush();
            return false;
        }
        cell.clean = block->clean;
        cell.dirty = block->dirty;
        if (cell.blocks.size() >= kMaxVersions) {
            m_frame.resumeValid = false;
            cell.blocks.erase(cell.blocks.begin());
        }
        cell.blocks.push_back(std::move(block));
        return true;
    }

    // The code at cell.pc changed: back to an earlier version that matches, or to the interpreter.
    void Restore(Cell &cell) {
        for (const auto &block : cell.blocks) {
            bool same = true;
            for (size_t i = 0; same && i < block->code.size(); ++i) {
                same = ReadHost16(cell.host + i * 2) == block->code[i];
            }
            if (same) {
                cell.clean = block->clean;
                cell.dirty = block->dirty;
                ++m_stats.reused;
                return;
            }
        }
        cell.clean = cell.dirty = m_stubs.miss;
        m_heat[(cell.pc >> 1) & kHeatMask] = 0;
    }

    const uint8_t m_hot; // interpreted runs after which a block is compiled at its next one
    const uint32_t m_compileRest;
    bool m_resting = false;
    uint32_t m_restChecks = 0;
    std::chrono::steady_clock::time_point m_restEnd;
    std::vector<uint8_t> m_heat; // interpreted runs by PC (kHeatMask); PCs may share one
    mutable Stats m_stats; // entries is brought up to date by GetStats
    bool m_ready = false;
    bool m_failed = false;
    Frame m_frame{};
    StateLayout m_layout{};
    Stubs m_stubs{};
    std::unique_ptr<asmjit::JitRuntime> m_runtime;
    Cell m_none;
    std::vector<uintptr_t> m_memory; // stub addresses, then the hash table
    Cell **const m_table;
    std::unordered_map<uint32_t, Cell *> m_cells;
    std::deque<Cell> m_store;
};

} // namespace

bool IsA64JitAvailable() {
    return true;
}

std::unique_ptr<A64Executor> MakeA64Executor(uint32_t heatThreshold, uint32_t compileRest) {
    return std::make_unique<Executor64>(heatThreshold, compileRest);
}

} // namespace brimir::jit
