#include "a64_compiler.hpp"

#include <ymir/hw/sh2/sh2_decode.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <utility>

namespace brimir::jit::lean {

namespace {

namespace a64 = asmjit::a64;
using a64::Gp;
using a64::ptr;
using a64::w;
using a64::x;
using asmjit::Label;
using Cond = a64::CondCode;
using ymir::sh2::DecodeTable;
using ymir::sh2::OpcodeType;

constexpr uint32_t kMaxInstructions = 12;
constexpr uint32_t kMaxConditionals = 2; // BT and BF that a block goes on after when they are not taken
constexpr uint32_t kPrBit = 1u << 16;    // PR in a write-back register mask (kWBRegPR)

// The stack in native code: callee-saved registers, then these.
constexpr int32_t kFrameSlot = 96;
constexpr int32_t kLinkSlot = 104;
constexpr int32_t kSpare = 112;
constexpr int32_t kStackBytes = 128;

const Gp kBase = x(19);
const Gp kSr = w(20);
const Gp kT = w(21);
const Gp kBudget = x(22);
const Gp kPages = x(23);
const Gp kTable = x(24);
const Gp kHost = x(26);
const Gp kTarget = w(27);
const Gp kWb = w(28);

void Imm(a64::Assembler &a, const Gp &reg, uint32_t value) {
    if (value <= 0xFFFF) {
        a.movz(reg, value);
    } else if (~value <= 0xFFFF) {
        a.movn(reg, ~value);
    } else {
        a.movz(reg, value & 0xFFFF);
        a.movk(reg, value >> 16, a64::lsl(16));
    }
}

// What an instruction costs and touches, as the interpreter's handler does it (sh2.cpp).
struct Info {
    bool ok = false;
    uint32_t stallRegs = 0; // stalls when the write-back register is one of these
    uint32_t stall = 1;     // cycles of that stall
    uint32_t cycles = 1;    // without stall, every access taking one cycle (the cached area)
    uint32_t wb = kNoWb;    // write-back register it leaves
    bool clearsAllow = false;
    bool memory = false;
};

struct Op {
    uint16_t raw = 0;
    uint32_t pc = 0;
    OpcodeType type = OpcodeType::Illegal;
    Info info;

    uint32_t N() const { return (raw >> 8) & 15; }
    uint32_t M() const { return (raw >> 4) & 15; }
    uint32_t D4() const { return raw & 15; }
    uint32_t D8() const { return raw & 0xFF; }
    int32_t S8() const { return static_cast<int8_t>(raw); }
    int32_t S12() const { return static_cast<int32_t>(static_cast<uint32_t>(raw) << 20) >> 20; }
};

Info Alu(uint32_t regs, uint32_t cycles = 1) {
    Info info;
    info.ok = true;
    info.stallRegs = regs;
    info.cycles = cycles;
    return info;
}

Info Memory(uint32_t regs, uint32_t wb = kNoWb, uint32_t cycles = 1) {
    Info info = Alu(regs, cycles);
    info.wb = wb;
    info.memory = true;
    return info;
}

// Moves to and from system registers: no interrupt is accepted before the next instruction.
Info System(Info info, uint32_t wb = kNoWb) {
    info.wb = wb;
    info.clearsAllow = true;
    return info;
}

Info GetInfo(uint16_t raw, OpcodeType type) {
    const uint32_t rn = (raw >> 8) & 15;
    const uint32_t n = 1u << rn;
    const uint32_t m = 1u << ((raw >> 4) & 15);
    switch (type) {
    case OpcodeType::NOP:
    case OpcodeType::CLRT:
    case OpcodeType::SETT:
    case OpcodeType::CLRMAC:
    case OpcodeType::DIV0U: return Alu(0);
    case OpcodeType::MOV_R:
    case OpcodeType::EXTUB:
    case OpcodeType::EXTUW:
    case OpcodeType::EXTSB:
    case OpcodeType::EXTSW:
    case OpcodeType::SWAPB:
    case OpcodeType::SWAPW:
    case OpcodeType::XTRCT:
    case OpcodeType::ADD:
    case OpcodeType::ADDC:
    case OpcodeType::ADDV:
    case OpcodeType::AND_R:
    case OpcodeType::NEG:
    case OpcodeType::NEGC:
    case OpcodeType::NOT:
    case OpcodeType::OR_R:
    case OpcodeType::SUB:
    case OpcodeType::SUBC:
    case OpcodeType::SUBV:
    case OpcodeType::XOR_R:
    case OpcodeType::CMP_EQ_R:
    case OpcodeType::CMP_GE:
    case OpcodeType::CMP_GT:
    case OpcodeType::CMP_HI:
    case OpcodeType::CMP_HS:
    case OpcodeType::TST_R:
    case OpcodeType::DIV0S:
    case OpcodeType::DIV1:
    case OpcodeType::MULS:
    case OpcodeType::MULU: return Alu(n | m);
    case OpcodeType::MUL:
    case OpcodeType::DMULS:
    case OpcodeType::DMULU: return Alu(n | m, 3);
    case OpcodeType::ADD_I:
    case OpcodeType::MOV_I:
    case OpcodeType::MOVT:
    case OpcodeType::DT:
    case OpcodeType::CMP_PL:
    case OpcodeType::CMP_PZ:
    case OpcodeType::ROTCL:
    case OpcodeType::ROTCR:
    case OpcodeType::ROTL:
    case OpcodeType::ROTR:
    case OpcodeType::SHAL:
    case OpcodeType::SHAR:
    case OpcodeType::SHLL:
    case OpcodeType::SHLL2:
    case OpcodeType::SHLL8:
    case OpcodeType::SHLL16:
    case OpcodeType::SHLR:
    case OpcodeType::SHLR2:
    case OpcodeType::SHLR8:
    case OpcodeType::SHLR16: return Alu(n);
    case OpcodeType::AND_I:
    case OpcodeType::OR_I:
    case OpcodeType::XOR_I:
    case OpcodeType::TST_I:
    case OpcodeType::CMP_EQ_I:
    case OpcodeType::MOVA: return Alu(1);
    case OpcodeType::MOVB_L:
    case OpcodeType::MOVW_L:
    case OpcodeType::MOVL_L:
    case OpcodeType::MOVB_P:
    case OpcodeType::MOVW_P:
    case OpcodeType::MOVL_P:
    case OpcodeType::MOVL_L4: return Memory(m, rn);
    case OpcodeType::MOVB_L0:
    case OpcodeType::MOVW_L0:
    case OpcodeType::MOVL_L0: return Memory(m | 1, rn);
    case OpcodeType::MOVB_L4: return Memory(0, 0);
    case OpcodeType::MOVW_L4: {
        Info info = Memory(m, 0);
        info.stall = 2; // the handler adds it twice
        return info;
    }
    case OpcodeType::MOVB_LG:
    case OpcodeType::MOVW_LG:
    case OpcodeType::MOVL_LG: return Memory(0, 0);
    case OpcodeType::MOVW_I:
    case OpcodeType::MOVL_I: return Memory(0, rn);
    case OpcodeType::MOVB_M:
    case OpcodeType::MOVW_M:
    case OpcodeType::MOVL_M:
    case OpcodeType::MOVB_S:
    case OpcodeType::MOVW_S:
    case OpcodeType::MOVL_S:
    case OpcodeType::MOVL_S4: return Memory(n | m);
    case OpcodeType::MOVB_S0:
    case OpcodeType::MOVW_S0:
    case OpcodeType::MOVL_S0: return Memory(n | 1);
    case OpcodeType::MOVB_S4:
    case OpcodeType::MOVW_S4: return Memory(m | 1);
    case OpcodeType::MOVB_SG:
    case OpcodeType::MOVW_SG:
    case OpcodeType::MOVL_SG: return Memory(1);
    case OpcodeType::LDC_GBR_R:
    case OpcodeType::LDC_VBR_R:
    case OpcodeType::LDC_SR_R:
    case OpcodeType::LDS_MACH_R:
    case OpcodeType::LDS_MACL_R:
    case OpcodeType::STC_GBR_R:
    case OpcodeType::STC_VBR_R:
    case OpcodeType::STC_SR_R: return System(Alu(n));
    case OpcodeType::LDS_PR_R:
    case OpcodeType::STS_PR_R: return System(Alu(n | kPrBit));
    case OpcodeType::STS_MACH_R:
    case OpcodeType::STS_MACL_R: return System(Alu(0), rn);
    case OpcodeType::LDC_GBR_M:
    case OpcodeType::LDC_VBR_M:
    case OpcodeType::LDC_SR_M:
    case OpcodeType::STC_GBR_M:
    case OpcodeType::STC_VBR_M:
    case OpcodeType::STC_SR_M: return System(Memory(n, kNoWb, 3));
    case OpcodeType::LDS_MACH_M:
    case OpcodeType::LDS_MACL_M:
    case OpcodeType::STS_MACH_M:
    case OpcodeType::STS_MACL_M: return System(Memory(n));
    case OpcodeType::LDS_PR_M: return System(Memory(n), 16);
    case OpcodeType::STS_PR_M: return System(Memory(n | kPrBit));
    case OpcodeType::MACW:
    case OpcodeType::MACL: {
        Info info = Memory(n | m, kNoWb, 3);
        info.ok = n != m; // both pointers in one register: left to the interpreter
        return info;
    }
    case OpcodeType::BF:
    case OpcodeType::BT:
    case OpcodeType::BFS:
    case OpcodeType::BTS: return Alu(0); // not taken
    case OpcodeType::BRA: return Alu(0, 2);
    case OpcodeType::BSR:
    case OpcodeType::RTS: return Alu(kPrBit, 2);
    case OpcodeType::BRAF:
    case OpcodeType::JMP: return Alu(n, 2);
    case OpcodeType::BSRF:
    case OpcodeType::JSR: return Alu(n | kPrBit, 2);
    case OpcodeType::RTE: return Memory(1u << 15, kNoWb, 4);
    default: return {};
    }
}

bool IsConditional(OpcodeType type) {
    return type == OpcodeType::BF || type == OpcodeType::BT || type == OpcodeType::BFS || type == OpcodeType::BTS;
}

bool IsRegisterBranch(OpcodeType type) {
    return type == OpcodeType::RTS || type == OpcodeType::RTE || type == OpcodeType::BRAF || type == OpcodeType::JMP ||
           type == OpcodeType::BSRF || type == OpcodeType::JSR;
}

bool IsBranch(OpcodeType type) {
    return IsConditional(type) || IsRegisterBranch(type) || type == OpcodeType::BRA || type == OpcodeType::BSR;
}

bool HasSlot(OpcodeType type) {
    return IsBranch(type) && type != OpcodeType::BF && type != OpcodeType::BT;
}

uint32_t BranchTarget(const Op &op) {
    const int32_t disp = op.type == OpcodeType::BRA || op.type == OpcodeType::BSR ? op.S12() : op.S8();
    return op.pc + 4 + static_cast<uint32_t>(disp) * 2;
}

class Compiler {
public:
    Compiler(asmjit::CodeHolder &code, const CompileInput &in)
        : m_code(code)
        , a(&code)
        , m_in(in)
        , m_l(in.layout)
        , m_bus(in.ctx.bus)
        , m_start(in.cell.pc)
        , m_hostStart(in.cell.host - (in.cell.pc & 2)) {}

    // Reads and classifies the guest code. False if the first instruction is not compiled.
    bool Decode() {
        const uint32_t pageSize = 1u << m_bus.pageShift;
        const uint32_t room = (pageSize - (m_start & (pageSize - 1))) / 2;
        const auto read = [&](uint32_t i) {
            Op op;
            op.raw = static_cast<uint16_t>(m_in.cell.host[i * 2] << 8 | m_in.cell.host[i * 2 + 1]);
            op.pc = m_start + i * 2;
            op.type = DecodeTable::s_instance.opcodes[0][op.raw];
            op.info = GetInfo(op.raw, op.type);
            return op;
        };
        uint32_t conditionals = 0;
        for (uint32_t i = 0; i < std::min(room, kMaxInstructions); ++i) {
            const Op op = read(i);
            if (!op.info.ok) {
                break;
            }
            if (HasSlot(op.type)) {
                if (i + 1 >= room) {
                    break;
                }
                const Op slot = read(i + 1);
                const bool pcRelative =
                    slot.type == OpcodeType::MOVW_I || slot.type == OpcodeType::MOVL_I || slot.type == OpcodeType::MOVA;
                if (!slot.info.ok || IsBranch(slot.type) ||
                    DecodeTable::s_instance.opcodes[1][slot.raw] == OpcodeType::IllegalSlot ||
                    (pcRelative && IsRegisterBranch(op.type))) {
                    break; // the branch and its slot run on the interpreter
                }
                m_ops.push_back(op);
                m_ops.push_back(slot);
                break;
            }
            m_ops.push_back(op);
            if (IsBranch(op.type) && ++conditionals > kMaxConditionals) {
                break;
            }
        }
        for (const Op &op : m_ops) {
            m_stores = m_stores || op.info.memory; // a load can have side effects too (DMA registers)
        }
        return !m_ops.empty();
    }

    void Emit() {
        const uint32_t count = Count();
        for (uint32_t i = 0; i < count; ++i) {
            m_starts.push_back(a.new_label());
        }
        m_clean = a.new_label();
        m_stale = a.new_label();
        m_resume = a.new_label();
        m_leave = a.new_label();
        a.bind(m_clean);
        CheckCode(m_stale);
        Body();
        Dirty();

        a.bind(m_stale);
        a.ldr(x(17), ptr(Literal(reinterpret_cast<uint64_t>(&m_in.cell))));
        JumpTo(kStubStale);

        const Label resumeStale = a.new_label();
        a.bind(m_resume);
        CheckCode(resumeStale);
        a.br(x(25));
        a.bind(resumeStale);
        a.movz(w(17), kExitResumeStale);
        a.bind(m_leave);
        a.adr(kHost, m_resume);
        a.ldr(kPages, ptr(kTable, -8 * static_cast<int32_t>(kStubLeave))); // the pages are not needed any more
        a.br(kPages);

        for (size_t i = 0; i < m_later.size(); ++i) { // may grow while it runs
            const auto emit = std::move(m_later[i]);
            emit();
        }
        a.align(asmjit::AlignMode::kData, 8);
        for (const auto &[value, label] : m_literals) {
            a.bind(label);
            a.embed_uint64(value);
        }
    }
    void Finish(const uint8_t *base, Block &out) const {
        out.clean = base + m_code.label_offset(m_clean);
        out.dirty = base + m_code.label_offset(m_dirty);
        for (const Op &op : m_ops) {
            out.code.push_back(op.raw);
        }
    }

private:
    // Where native code is, as far as the state it leaves behind is concerned.
    struct At {
        uint32_t index = 0;       // instruction
        uint32_t wb = kNoWb;      // write-back register before the instruction
        bool slot = false;        // the instruction is in the delay slot of ...
        bool targetInReg = false; // ... a branch to kTarget
        uint32_t target = 0;      // ... or to this address
    };
    uint32_t Count() const { return static_cast<uint32_t>(m_ops.size()); }

    static uint32_t Stall(const Info &info, uint32_t wb) {
        return wb != kNoWb && (info.stallRegs >> wb & 1) != 0 ? info.stall : 0;
    }

    Label Literal(uint64_t value) {
        for (const auto &[v, label] : m_literals) {
            if (v == value) {
                return label;
            }
        }
        return m_literals.emplace_back(value, a.new_label()).second;
    }

    void JumpTo(TableStub stub) {
        a.ldr(x(30), ptr(kTable, -8 * static_cast<int32_t>(stub)));
        a.br(x(30));
    }

    void Later(std::function<void()> emit) { m_later.push_back(std::move(emit)); }

    // Goes to `stale` if the guest code is not what was decoded.
    void CheckCode(const Label &stale) {
        a.ldr(kHost, ptr(Literal(reinterpret_cast<uint64_t>(m_hostStart))));
        uint32_t at = m_start & 2;
        const uint32_t end = at + Count() * 2;
        bool first = true;
        while (at < end) {
            const uint32_t size = (at & 2) != 0 || end - at < 4 ? 2 : (end - at < 8 ? 4 : 8);
            uint64_t want = 0;
            std::memcpy(&want, m_hostStart + at, size);
            const auto mem = ptr(kHost, static_cast<int32_t>(at));
            if (size == 8) {
                a.ldr(x(16), mem);
                a.ldr(x(17), ptr(Literal(want)));
            } else {
                size == 4 ? a.ldr(w(16), mem) : a.ldrh(w(16), mem);
                Imm(a, w(17), static_cast<uint32_t>(want));
            }
            if (first) {
                a.cmp(x(16), x(17));
            } else {
                a.ccmp(x(16), x(17), 0, Cond::kEQ);
            }
            first = false;
            at += size;
        }
        a.b_ne(stale);
    }

    // The entry with a write-back register in w28: takes the first instruction's stall into account.
    void Dirty() {
        const Info &info = m_ops[0].info;
        if (info.stallRegs == 0) {
            m_dirty = m_clean;
            return;
        }
        m_dirty = a.new_label();
        a.bind(m_dirty);
        Imm(a, w(16), info.stallRegs);
        a.lsr(w(16), w(16), kWb); // kNoWb shifts by 31
        a.tbz(w(16), 0, m_clean);
        if (info.memory) { // it may have to wait for the bus, and only then is the stall added
            Imm(a, w(16), m_start);
            a.movz(w(17), kExitInterpret | kExitEntryWb);
            a.movk(w(17), kExitRefillOdd >> 16, a64::lsl(16));
            a.b(m_leave);
        } else {
            CheckCode(m_stale); // the stall is this code's
            a.sub(kBudget, kBudget, info.stall);
            a.b(m_starts[0]);
        }
    }

    // --- leaving native code

    // PC is in w16. `fetched`: the instruction whose code word is in the fetch buffer.
    void Leave(uint32_t exit, uint32_t wb, const uint32_t *fetched) {
        if (fetched != nullptr) {
            a.ldr(w(25), ptr(kHost, static_cast<int32_t>((*fetched & ~3u) - (m_start & ~3u))));
            exit |= kExitFetched;
        }
        exit |= wb << kExitWbShift;
        a.movz(w(17), exit & 0xFFFF);
        if (exit >> 16 != 0) {
            a.movk(w(17), exit >> 16, a64::lsl(16));
        }
        a.b(m_leave);
    }

    // The instruction at `at` has done nothing yet: it has to run on the interpreter, or it waits for the bus.
    Label Undone(const At &at, Exit reason) {
        const Label label = a.new_label();
        Later([this, at, reason, label] {
            a.bind(label);
            const uint32_t pc = m_ops[at.index].pc;
            Imm(a, w(16), pc);
            // A bus wait keeps the write-back register.
            Leave(reason | (at.slot ? kExitSlot : 0) | (at.index == 0 ? kExitEntryWb : 0), at.wb, &pc);
        });
        return label;
    }

    // The slice ends before the instruction at `at`, after the one before it.
    Label SliceEnd(const At &at, bool clearsAllow) {
        const Label label = a.new_label();
        Later([this, at, clearsAllow, label] {
            a.bind(label);
            Imm(a, w(16), m_ops[at.index].pc);
            a.adr(x(30), m_starts[at.index]);
            Leave(kExitSlice | kExitResume | (at.slot ? kExitSlot : 0) | (clearsAllow ? kExitClearsAllow : 0), at.wb,
                  &m_ops[at.index - 1].pc);
        });
        return label;
    }

    // Leaves the block after its last instruction, `last`: to the next block, or out when the slice is over. `refill`:
    // what the interpreter does to the fetch buffer on the way (kExitRefill, kExitRefillOdd or 0).
    void ExitTo(uint32_t target, bool targetInReg, const Op &last, uint32_t cycles, uint32_t wb, bool clearsAllow,
                uint32_t refill) {
        const Label over = a.new_label();
        a.subs(kBudget, kBudget, cycles);
        a.b_le(over);
        Later([this, over, target, targetInReg, pc = last.pc, wb, clearsAllow, refill] {
            a.bind(over);
            if (targetInReg) {
                a.mov(w(16), kTarget);
            } else {
                Imm(a, w(16), target);
            }
            Leave(kExitSlice | (clearsAllow ? kExitClearsAllow : 0) | refill, wb,
                  refill == kExitRefill ? nullptr : &pc);
        });
        a.movz(kWb, wb);
        const auto entry = static_cast<int32_t>(wb == kNoWb ? offsetof(Cell, clean) : offsetof(Cell, dirty));
        if (targetInReg) {
            const Label miss = a.new_label();
            a.ubfx(w(16), kTarget, 1, kHashBits);
            a.ldr(x(17), ptr(kTable, x(16), a64::lsl(3)));
            a.ldr(w(16), ptr(x(17), static_cast<int32_t>(offsetof(Cell, pc))));
            a.cmp(w(16), kTarget);
            a.b_ne(miss);
            a.ldr(x(16), ptr(x(17), entry));
            a.br(x(16));
            Later([this, miss] {
                a.bind(miss);
                a.mov(w(16), kTarget);
                JumpTo(kStubMissPc);
            });
        } else if (target == m_start && wb == kNoWb) {
            a.b(m_stores ? m_clean : m_starts[0]); // without a store, the code is still the same
        } else {
            a.ldr(x(17), ptr(Literal(reinterpret_cast<uint64_t>(m_in.cellFor(target)))));
            a.ldr(x(16), ptr(x(17), entry));
            a.br(x(16));
        }
    }

    // --- the instructions

    void Body() {
        const uint32_t count = Count();
        At at;
        for (uint32_t i = 0; i < count; ++i) {
            at.index = i;
            a.bind(m_starts[i]);
            const Op &op = m_ops[i];
            if (IsBranch(op.type)) {
                if (HasSlot(op.type) || i + 1 == count) {
                    Branch(op, at);
                    return;
                }
                NotTaken(op, at);
                continue;
            }
            Instruction(op, at);
            const uint32_t cycles = op.info.cycles + Stall(op.info, at.wb);
            at.wb = op.info.wb;
            if (i + 1 < count) {
                Checkpoint(at, cycles, op.info.clearsAllow);
            } else {
                ExitTo(op.pc + 2, false, op, cycles, at.wb, op.info.clearsAllow, 0);
            }
        }
    }

    // Counts the cycles of the instruction at `at`; the slice may end before the next one.
    void Checkpoint(At at, uint32_t cycles, bool clearsAllow) {
        ++at.index;
        a.subs(kBudget, kBudget, cycles);
        a.b_le(SliceEnd(at, clearsAllow));
    }

    // A BT or BF inside the block, which goes on when it is not taken.
    void NotTaken(const Op &op, At &at) {
        const Label taken = a.new_label();
        if (op.type == OpcodeType::BT) {
            a.cbnz(kT, taken);
        } else {
            a.cbz(kT, taken);
        }
        Later([this, taken, op] {
            a.bind(taken);
            ExitTo(BranchTarget(op), false, op, 3, kNoWb, false, kExitRefill);
        });
        at.wb = kNoWb;
        Checkpoint(at, 1, false);
    }

    void Branch(const Op &op, At at) {
        uint32_t cycles = op.info.cycles + Stall(op.info, at.wb);
        at.wb = kNoWb;
        if (IsConditional(op.type)) {
            const Label notTaken = a.new_label();
            if (op.type == OpcodeType::BT || op.type == OpcodeType::BTS) {
                a.cbz(kT, notTaken);
            } else {
                a.cbnz(kT, notTaken);
            }
            Later([this, notTaken, op] {
                a.bind(notTaken);
                ExitTo(op.pc + 2, false, op, 1, kNoWb, false, 0);
            });
            if (!HasSlot(op.type)) {
                ExitTo(BranchTarget(op), false, op, 3, kNoWb, false, kExitRefill);
                return;
            }
            cycles = 2;
        }

        if (op.type == OpcodeType::RTE) {
            ReturnFromException(at);
        }
        at.slot = true;
        at.targetInReg = IsRegisterBranch(op.type);
        switch (op.type) {
        case OpcodeType::RTS: a.ldr(kTarget, ptr(kBase, m_l.pr)); break;
        case OpcodeType::RTE: break;
        case OpcodeType::JMP:
        case OpcodeType::JSR: a.mov(kTarget, w(op.N())); break;
        case OpcodeType::BRAF:
        case OpcodeType::BSRF:
            Imm(a, w(16), op.pc + 4);
            a.add(kTarget, w(op.N()), w(16));
            break;
        default:
            at.target = BranchTarget(op);
            Imm(a, kTarget, at.target);
            break;
        }
        if (op.type == OpcodeType::BSR || op.type == OpcodeType::BSRF || op.type == OpcodeType::JSR) {
            Imm(a, w(16), op.pc + 4);
            a.str(w(16), ptr(kBase, m_l.pr));
        }
        Checkpoint(at, cycles, false);
        ++at.index;
        a.bind(m_starts[at.index]);
        const Op &slot = m_ops[at.index];
        Instruction(slot, at);
        ExitTo(at.target, at.targetInReg, slot, slot.info.cycles + Stall(slot.info, at.wb), slot.info.wb,
               slot.info.clearsAllow, kExitRefillOdd);
    }

    // --- memory
    // x17 + w16 = host address of the size-aligned guest address in `address` (a guest register or w16), if it is plain
    // memory in the cached area. Goes to `other` if not, with `address` as it was. A store uses w25.
    void CachedPointer(const Gp &address, uint32_t size, bool write, const Label &other, const Label &found) {
        const uint32_t indexBits = static_cast<uint32_t>(std::bit_width(m_bus.addressMask)) - m_bus.pageShift;
        a.lsr(w(17), address, 29);
        a.cbnz(w(17), other);
        a.ubfx(w(17), address, m_bus.pageShift, indexBits);
        a.add(x(17), kPages, x(17), a64::lsl(static_cast<uint32_t>(std::countr_zero(m_bus.pageStride))));
        if (write) {
            a.ldrb(w(25), ptr(x(17), static_cast<int32_t>(m_bus.arrayWritableOffset)));
            a.cbz(w(25), other);
        }
        a.ldr(x(17), ptr(x(17), static_cast<int32_t>(m_bus.arrayOffset)));
        a.cbz(x(17), other);
        a.bind(found);
        a.and_(w(16), address, ((1u << m_bus.pageShift) - 1) & ~(size - 1));
    }

    // An access with callbacks (SlowAccess): w16 the address, w25 the value to store or, afterwards, the one loaded.
    // Takes the cycles beyond the one the instruction counts off the budget. NE: a bus wait, with nothing done.
    void CallSlow(uint32_t flags) {
        a.movz(w(17), flags);
        a.ldr(x(30), ptr(kTable, -8 * static_cast<int32_t>(kStubSlow)));
        a.blr(x(30));
    }

    struct Access {
        uint32_t size;
        bool write = false;
        bool mayWait = false;
    };

    // CachedPointer that also takes the cache-through area. Any other access is done by callbacks: `slow` puts the
    // value to store in w25, or takes the loaded one from there, and native code goes on at `done`.
    void Pointer(const Gp &address, const Access &access, const At &at, const Label &done, std::function<void()> slow) {
        const Label other = a.new_label();
        const Label found = a.new_label();
        CachedPointer(address, access.size, access.write, other, found);
        Later([this, address, access, at, done, slow = std::move(slow), other, found] {
            const auto sizeLog = static_cast<uint32_t>(std::countr_zero(access.size));
            const Label call = a.new_label();
            a.bind(other);
            if (address.id() != 16) {
                a.mov(w(16), address);
            }
            a.ldr(x(30), ptr(kTable, -8 * static_cast<int32_t>(kStubUncached + sizeLog + (access.write ? 3 : 0))));
            a.blr(x(30)); // x17: the page's memory, x25: wait states beyond the one the instruction counts
            a.b_ne(call);
            a.sub(kBudget, kBudget, x(25));
            a.b(found);
            a.bind(call);
            if (access.write) {
                slow();
            }
            CallSlow(sizeLog | (access.write ? kSlowWrite : 0) | (access.mayWait ? kSlowMayWait : 0));
            if (access.mayWait) {
                a.b_ne(Undone(at, kExitSlice));
            }
            if (!access.write) {
                slow();
            }
            a.b(done);
        });
    }

    // Big-endian guest memory at x17 + w16, sign-extended.
    void ReadHost(const Gp &dst, uint32_t size) { ReadHost(dst, size, ptr(x(17), x(16))); }
    void ReadHost(const Gp &dst, uint32_t size, const a64::Mem &mem) {
        switch (size) {
        case 1: a.ldrsb(dst, mem); break;
        case 2:
            a.ldrh(dst, mem);
            a.rev(dst, dst);
            a.asr(dst, dst, 16);
            break;
        default:
            a.ldr(dst, mem);
            a.rev(dst, dst);
            break;
        }
    }

    void Load(const Gp &dst, const Gp &address, uint32_t size, const At &at, bool mayWait = true) {
        const Label done = a.new_label();
        Pointer(address, {size, false, mayWait && size > 1}, at, done, [this, dst] { a.mov(dst, w(25)); });
        ReadHost(dst, size);
        a.bind(done);
    }

    void Store(const Gp &value, const Gp &address, uint32_t size, const At &at, bool mayWait = true) {
        const Label done = a.new_label();
        Pointer(address, {size, true, mayWait && size > 1}, at, done, [this, value] { a.mov(w(25), value); });
        const auto mem = ptr(x(17), x(16));
        switch (size) {
        case 1: a.strb(value, mem); break;
        case 2:
            a.rev16(w(25), value);
            a.strh(w(25), mem);
            break;
        default:
            a.rev(w(25), value);
            a.str(w(25), mem);
            break;
        }
        a.bind(done);
    }

    // A constant in the block's own page of the cached area is read from its host address, like the code.
    void LoadPcRelative(const Gp &dst, uint32_t address, uint32_t size, const At &at) {
        address &= ~(size - 1);
        const uint32_t offset = address - (m_start & ~3u);
        if (address >> 29 == 0 && address >> m_bus.pageShift == m_start >> m_bus.pageShift && address >= m_start &&
            offset < 4096 * size) {
            ReadHost(dst, size, ptr(kHost, static_cast<int32_t>(offset)));
            return;
        }
        Imm(a, w(16), address);
        Load(dst, w(16), size, at, false);
    }

    // Base register + displacement: the register itself, or w16.
    Gp Address(const Gp &base, uint32_t disp) {
        if (disp == 0) {
            return base;
        }
        a.add(w(16), base, disp);
        return w(16);
    }

    Gp Indexed(const Gp &reg) {
        a.add(w(16), reg, w(0));
        return w(16);
    }

    Gp GbrAddress(uint32_t disp) {
        a.ldr(w(16), ptr(kBase, m_l.gbr));
        if (disp != 0) {
            a.add(w(16), w(16), disp);
        }
        return w(16);
    }

    void PostIncrementLoad(const Op &op, uint32_t size, const At &at) {
        Load(w(op.N()), w(op.M()), size, at);
        if (op.N() != op.M()) {
            a.add(w(op.M()), w(op.M()), size);
        }
    }

    void PreDecrementStore(const Gp &value, const Gp &reg, uint32_t size, const At &at, bool mayWait = true) {
        a.sub(w(16), reg, size);
        Store(value, w(16), size, at, mayWait);
        a.sub(reg, reg, size);
    }

    // LDS.L/LDC.L @Rn+ and STS.L/STC.L @-Rn of an SH-2 field.
    void LoadField(int32_t field, const Gp &reg, const At &at) {
        Load(w(25), reg, 4, at, false);
        a.str(w(25), ptr(kBase, field));
        a.add(reg, reg, 4);
    }
    void StoreField(int32_t field, const Gp &reg, const At &at) {
        const Label done = a.new_label();
        const auto load = [this, field] { a.ldr(w(25), ptr(kBase, field)); };
        a.sub(w(16), reg, 4);
        Pointer(w(16), {4, true}, at, done, load);
        load();
        a.rev(w(25), w(25));
        a.str(w(25), ptr(x(17), x(16)));
        a.bind(done);
        a.sub(reg, reg, 4);
    }

    // Without saturation (SR.S) and on-chip registers, which are left to the interpreter.
    void MultiplyAccumulate(const Op &op, uint32_t size, const At &at) {
        const Label side = Undone(at, kExitInterpret);
        const uint32_t flags = static_cast<uint32_t>(std::countr_zero(size));
        const Gp n = w(op.N());
        const Gp m = w(op.M());
        const auto notOnChip = [this, side](const Gp &address) {
            a.lsr(w(17), address, 29);
            a.cmp(w(17), 7);
            a.b_eq(side);
        };
        const Label slowN = a.new_label();
        const Label slowM = a.new_label();
        const Label doneN = a.new_label();
        const Label doneM = a.new_label();
        a.tbnz(kSr, 1, side); // S
        CachedPointer(n, size, false, slowN, a.new_label());
        ReadHost(w(25), size);
        a.bind(doneN);
        CachedPointer(m, size, false, slowM, a.new_label());
        ReadHost(w(16), size);
        a.bind(doneM);
        a.ldr(x(17), ptr(kBase, m_l.mac));
        a.smaddl(x(17), w(25), w(16), x(17));
        a.str(x(17), ptr(kBase, m_l.mac));
        a.add(n, n, size);
        a.add(m, m, size);
        Later([this, notOnChip, slowN, slowM, doneN, doneM, n, m, flags] {
            a.bind(slowN);
            notOnChip(n);
            notOnChip(m);
            a.mov(w(16), n);
            CallSlow(flags);
            a.b(doneN);
            a.bind(slowM);
            notOnChip(m); // the first read was plain memory: nothing was done
            a.mov(w(16), m);
            a.str(w(25), ptr(a64::sp, kSpare));
            CallSlow(flags);
            a.mov(w(16), w(25));
            a.ldr(w(25), ptr(a64::sp, kSpare));
            a.b(doneM);
        });
    }
    // Loads SR, which can let an interrupt through that is raised already.
    void SetSr(const Gp &value) {
        const Label pending = a.new_label();
        const Label done = a.new_label();
        a.movz(w(17), 0x3F3);
        a.and_(kSr, value, w(17));
        a.and_(kT, kSr, 1);
        a.str(kSr, ptr(kBase, m_l.sr)); // SlowAccess looks at the interrupt mask
        a.ldrb(w(16), ptr(kBase, m_l.pendingLevel));
        a.ubfx(w(17), kSr, 4, 4);
        a.cmp(w(16), w(17));
        a.b_hi(pending);
        a.bind(done);
        Later([this, pending, done] {
            a.bind(pending);
            a.movz(x(16), static_cast<uint32_t>(kInterruptDebt >> 32), a64::lsl(32));
            a.sub(kBudget, kBudget, x(16));
            a.b(done);
        });
    }

    // RTE up to its delay slot, with the stack in the cached area; the interpreter does it otherwise.
    void ReturnFromException(const At &at) {
        const Label side = Undone(at, kExitInterpret);
        const Gp sp = w(15);
        CachedPointer(sp, 4, false, side, a.new_label());
        ReadHost(w(25), 4);
        a.add(w(16), sp, 4);
        CachedPointer(w(16), 4, false, side, a.new_label());
        ReadHost(w(16), 4);
        a.mov(kTarget, w(25));
        SetSr(w(16));
        a.add(sp, sp, 8);
    }

    // One step of a division: Rn is shifted left with T, then Rm is subtracted if Q == M and added if not.
    void DivideStep(const Gp &n, const Gp &m) {
        a.eor(w(16), kSr, kSr, a64::lsr(1));
        a.sbfx(w(16), w(16), 8, 1); // Q != M: all ones
        a.lsr(w(17), n, 31);
        a.orr(n, kT, n, a64::lsl(1));
        a.cmp(a64::wzr, w(16)); // carry = Q == M
        a.eon(w(25), m, w(16)); // ~Rm to subtract, Rm to add
        a.adcs(n, n, w(25));
        a.cset(w(25), Cond::kCS);
        a.eor(w(25), w(25), w(17));
        a.eor(w(25), w(25), w(16));
        a.and_(kT, w(25), 1);
        a.lsr(w(16), kSr, 9); // M
        a.eor(w(16), w(16), kT);
        a.eor(w(16), w(16), 1); // the new Q: T = Q == M
        a.bfi(kSr, w(16), 8, 1);
    }

    void Instruction(const Op &op, const At &at) {
        const Gp r0 = w(0);
        const Gp n = w(op.N());
        const Gp m = w(op.M());
        const uint32_t pc = at.slot ? at.target - 2 : op.pc; // of PC-relative instructions
        const auto setT = [&](Cond cond) { a.cset(kT, cond); };
        const auto compare = [&](Cond cond) {
            a.cmp(n, m);
            setT(cond);
        };
        const auto storeMac = [&](const Gp &value) { a.str(value, ptr(kBase, m_l.mac)); };
        switch (op.type) {
        case OpcodeType::NOP: break;
        case OpcodeType::CLRT: a.movz(kT, 0); break;
        case OpcodeType::SETT: a.movz(kT, 1); break;
        case OpcodeType::CLRMAC: storeMac(a64::xzr); break;

        case OpcodeType::MOV_R: a.mov(n, m); break;
        case OpcodeType::MOV_I: Imm(a, n, static_cast<uint32_t>(op.S8())); break;
        case OpcodeType::MOVT: a.mov(n, kT); break;
        case OpcodeType::MOVA: Imm(a, r0, (pc & ~3u) + op.D8() * 4 + 4); break;
        case OpcodeType::EXTUB: a.uxtb(n, m); break;
        case OpcodeType::EXTUW: a.uxth(n, m); break;
        case OpcodeType::EXTSB: a.sxtb(n, m); break;
        case OpcodeType::EXTSW: a.sxth(n, m); break;
        case OpcodeType::SWAPB:
            a.rev16(w(16), m);
            a.mov(w(17), m);
            a.bfxil(w(17), w(16), 0, 16);
            a.mov(n, w(17));
            break;
        case OpcodeType::SWAPW: a.ror(n, m, 16); break;
        case OpcodeType::XTRCT: a.extr(n, m, n, 16); break;

        case OpcodeType::ADD: a.add(n, n, m); break;
        case OpcodeType::ADD_I:
            if (op.S8() >= 0) {
                a.add(n, n, op.S8());
            } else {
                a.sub(n, n, -op.S8());
            }
            break;
        case OpcodeType::ADDC:
            a.cmp(kT, 1); // carry = T
            a.adcs(n, n, m);
            setT(Cond::kCS);
            break;
        case OpcodeType::ADDV:
            a.adds(n, n, m);
            setT(Cond::kVS);
            break;
        case OpcodeType::SUB: a.sub(n, n, m); break;
        case OpcodeType::SUBC:
            a.cmp(a64::wzr, kT); // borrow = T
            a.sbcs(n, n, m);
            setT(Cond::kCC);
            break;
        case OpcodeType::SUBV:
            a.subs(n, n, m);
            setT(Cond::kVS);
            break;
        case OpcodeType::NEG: a.neg(n, m); break;
        case OpcodeType::NEGC:
            a.cmp(a64::wzr, kT); // borrow = T
            a.sbcs(n, a64::wzr, m);
            setT(Cond::kCC);
            break;
        case OpcodeType::NOT: a.mvn(n, m); break;
        case OpcodeType::AND_R: a.and_(n, n, m); break;
        case OpcodeType::OR_R: a.orr(n, n, m); break;
        case OpcodeType::XOR_R: a.eor(n, n, m); break;
        case OpcodeType::AND_I:
            a.movz(w(16), op.D8());
            a.and_(r0, r0, w(16));
            break;
        case OpcodeType::OR_I:
            a.movz(w(16), op.D8());
            a.orr(r0, r0, w(16));
            break;
        case OpcodeType::XOR_I:
            a.movz(w(16), op.D8());
            a.eor(r0, r0, w(16));
            break;
        case OpcodeType::TST_I:
            a.movz(w(16), op.D8());
            a.tst(r0, w(16));
            setT(Cond::kEQ);
            break;
        case OpcodeType::TST_R:
            a.tst(n, m);
            setT(Cond::kEQ);
            break;
        case OpcodeType::DT:
            a.subs(n, n, 1);
            setT(Cond::kEQ);
            break;

        case OpcodeType::CMP_EQ_I:
            if (op.S8() >= 0) {
                a.cmp(r0, op.S8());
            } else {
                a.cmn(r0, -op.S8());
            }
            setT(Cond::kEQ);
            break;
        case OpcodeType::CMP_EQ_R: compare(Cond::kEQ); break;
        case OpcodeType::CMP_GE: compare(Cond::kGE); break;
        case OpcodeType::CMP_GT: compare(Cond::kGT); break;
        case OpcodeType::CMP_HI: compare(Cond::kHI); break;
        case OpcodeType::CMP_HS: compare(Cond::kHS); break;
        case OpcodeType::CMP_PL:
            a.cmp(n, 0);
            setT(Cond::kGT);
            break;
        case OpcodeType::CMP_PZ:
            a.mvn(w(16), n);
            a.lsr(kT, w(16), 31);
            break;

        case OpcodeType::ROTCL:
            a.lsr(w(16), n, 31);
            a.orr(n, kT, n, a64::lsl(1));
            a.mov(kT, w(16));
            break;
        case OpcodeType::ROTCR:
            a.and_(w(16), n, 1);
            a.extr(n, kT, n, 1);
            a.mov(kT, w(16));
            break;
        case OpcodeType::ROTL:
            a.lsr(kT, n, 31);
            a.ror(n, n, 31);
            break;
        case OpcodeType::ROTR:
            a.and_(kT, n, 1);
            a.ror(n, n, 1);
            break;
        case OpcodeType::SHAL:
        case OpcodeType::SHLL:
            a.lsr(kT, n, 31);
            a.lsl(n, n, 1);
            break;
        case OpcodeType::SHAR:
            a.and_(kT, n, 1);
            a.asr(n, n, 1);
            break;
        case OpcodeType::SHLR:
            a.and_(kT, n, 1);
            a.lsr(n, n, 1);
            break;
        case OpcodeType::SHLL2: a.lsl(n, n, 2); break;
        case OpcodeType::SHLL8: a.lsl(n, n, 8); break;
        case OpcodeType::SHLL16: a.lsl(n, n, 16); break;
        case OpcodeType::SHLR2: a.lsr(n, n, 2); break;
        case OpcodeType::SHLR8: a.lsr(n, n, 8); break;
        case OpcodeType::SHLR16: a.lsr(n, n, 16); break;

        case OpcodeType::MUL:
            a.mul(w(16), n, m);
            storeMac(w(16));
            break;
        case OpcodeType::MULS:
            a.sxth(w(16), n);
            a.sxth(w(17), m);
            a.mul(w(16), w(16), w(17));
            storeMac(w(16));
            break;
        case OpcodeType::MULU:
            a.uxth(w(16), n);
            a.uxth(w(17), m);
            a.mul(w(16), w(16), w(17));
            storeMac(w(16));
            break;
        case OpcodeType::DMULS:
            a.smull(x(16), n, m);
            storeMac(x(16));
            break;
        case OpcodeType::DMULU:
            a.umull(x(16), n, m);
            storeMac(x(16));
            break;
        case OpcodeType::DIV0U:
            a.and_(kSr, kSr, 0xFF); // Q, M
            a.movz(kT, 0);
            break;
        case OpcodeType::DIV0S:
            a.lsr(w(16), m, 31);
            a.lsr(w(17), n, 31);
            a.bfi(kSr, w(17), 8, 1);
            a.bfi(kSr, w(16), 9, 1);
            a.eor(kT, w(16), w(17));
            break;
        case OpcodeType::DIV1: DivideStep(n, m); break;
        case OpcodeType::MACW: MultiplyAccumulate(op, 2, at); break;
        case OpcodeType::MACL: MultiplyAccumulate(op, 4, at); break;

        case OpcodeType::MOVB_L: Load(n, m, 1, at); break;
        case OpcodeType::MOVW_L: Load(n, m, 2, at); break;
        case OpcodeType::MOVL_L: Load(n, m, 4, at); break;
        case OpcodeType::MOVB_P: PostIncrementLoad(op, 1, at); break;
        case OpcodeType::MOVW_P: PostIncrementLoad(op, 2, at); break;
        case OpcodeType::MOVL_P: PostIncrementLoad(op, 4, at); break;
        case OpcodeType::MOVB_L0: Load(n, Indexed(m), 1, at); break;
        case OpcodeType::MOVW_L0: Load(n, Indexed(m), 2, at); break;
        case OpcodeType::MOVL_L0: Load(n, Indexed(m), 4, at); break;
        case OpcodeType::MOVB_L4: Load(r0, Address(m, op.D4()), 1, at); break;
        case OpcodeType::MOVW_L4: Load(r0, Address(m, op.D4() * 2), 2, at); break;
        case OpcodeType::MOVL_L4: Load(n, Address(m, op.D4() * 4), 4, at); break;
        case OpcodeType::MOVB_LG: Load(r0, GbrAddress(op.D8()), 1, at); break;
        case OpcodeType::MOVW_LG: Load(r0, GbrAddress(op.D8() * 2), 2, at); break;
        case OpcodeType::MOVL_LG: Load(r0, GbrAddress(op.D8() * 4), 4, at); break;
        case OpcodeType::MOVW_I: LoadPcRelative(n, pc + op.D8() * 2 + 4, 2, at); break;
        case OpcodeType::MOVL_I: LoadPcRelative(n, (pc & ~3u) + op.D8() * 4 + 4, 4, at); break;

        case OpcodeType::MOVB_S: Store(m, n, 1, at); break;
        case OpcodeType::MOVW_S: Store(m, n, 2, at); break;
        case OpcodeType::MOVL_S: Store(m, n, 4, at); break;
        case OpcodeType::MOVB_M: PreDecrementStore(m, n, 1, at); break;
        case OpcodeType::MOVW_M: PreDecrementStore(m, n, 2, at); break;
        case OpcodeType::MOVL_M: PreDecrementStore(m, n, 4, at); break;
        case OpcodeType::MOVB_S0: Store(m, Indexed(n), 1, at); break;
        case OpcodeType::MOVW_S0: Store(m, Indexed(n), 2, at); break;
        case OpcodeType::MOVL_S0: Store(m, Indexed(n), 4, at); break;
        case OpcodeType::MOVB_S4: Store(r0, Address(m, op.D4()), 1, at); break; // the base is in bits 4-7
        case OpcodeType::MOVW_S4: Store(r0, Address(m, op.D4() * 2), 2, at); break;
        case OpcodeType::MOVL_S4: Store(m, Address(n, op.D4() * 4), 4, at); break;
        case OpcodeType::MOVB_SG: Store(r0, GbrAddress(op.D8()), 1, at); break;
        case OpcodeType::MOVW_SG: Store(r0, GbrAddress(op.D8() * 2), 2, at); break;
        case OpcodeType::MOVL_SG: Store(r0, GbrAddress(op.D8() * 4), 4, at); break;

        case OpcodeType::LDC_GBR_R: a.str(n, ptr(kBase, m_l.gbr)); break;
        case OpcodeType::LDC_VBR_R: a.str(n, ptr(kBase, m_l.vbr)); break;
        case OpcodeType::LDC_SR_R: SetSr(n); break;
        case OpcodeType::LDS_PR_R: a.str(n, ptr(kBase, m_l.pr)); break;
        case OpcodeType::LDS_MACL_R: a.str(n, ptr(kBase, m_l.mac)); break;
        case OpcodeType::LDS_MACH_R: a.str(n, ptr(kBase, m_l.mac + 4)); break;
        case OpcodeType::STC_GBR_R: a.ldr(n, ptr(kBase, m_l.gbr)); break;
        case OpcodeType::STC_VBR_R: a.ldr(n, ptr(kBase, m_l.vbr)); break;
        case OpcodeType::STC_SR_R:
            a.bfi(kSr, kT, 0, 1);
            a.mov(n, kSr);
            break;
        case OpcodeType::STS_PR_R: a.ldr(n, ptr(kBase, m_l.pr)); break;
        case OpcodeType::STS_MACL_R: a.ldr(n, ptr(kBase, m_l.mac)); break;
        case OpcodeType::STS_MACH_R: a.ldr(n, ptr(kBase, m_l.mac + 4)); break;
        case OpcodeType::LDC_GBR_M: LoadField(m_l.gbr, n, at); break;
        case OpcodeType::LDC_VBR_M: LoadField(m_l.vbr, n, at); break;
        case OpcodeType::LDC_SR_M:
            Load(w(25), n, 4, at, false);
            SetSr(w(25));
            a.add(n, n, 4);
            break;
        case OpcodeType::LDS_PR_M: LoadField(m_l.pr, n, at); break;
        case OpcodeType::LDS_MACL_M: LoadField(m_l.mac, n, at); break;
        case OpcodeType::LDS_MACH_M: LoadField(m_l.mac + 4, n, at); break;
        case OpcodeType::STC_GBR_M: StoreField(m_l.gbr, n, at); break;
        case OpcodeType::STC_VBR_M: StoreField(m_l.vbr, n, at); break;
        case OpcodeType::STC_SR_M:
            a.bfi(kSr, kT, 0, 1);
            PreDecrementStore(kSr, n, 4, at, false);
            break;
        case OpcodeType::STS_PR_M: StoreField(m_l.pr, n, at); break;
        case OpcodeType::STS_MACL_M: StoreField(m_l.mac, n, at); break;
        case OpcodeType::STS_MACH_M: StoreField(m_l.mac + 4, n, at); break;
        default: break; // not reached: GetInfo().ok
        }
    }

    asmjit::CodeHolder &m_code;
    a64::Assembler a;
    const CompileInput &m_in;
    const StateLayout &m_l;
    const ymir::sh2::SH2JitBusLayout &m_bus;
    const uint32_t m_start;
    const uint8_t *const m_hostStart; // of the word holding the first instruction
    std::vector<Op> m_ops;
    std::vector<Label> m_starts; // of each instruction
    bool m_stores = false;       // something in the block can change guest memory
    Label m_clean, m_dirty, m_stale;
    Label m_resume, m_leave;
    std::vector<std::function<void()>> m_later; // code off the main path
    std::vector<std::pair<uint64_t, Label>> m_literals;
};

class Errors final : public asmjit::ErrorHandler {
public:
    void handle_error(asmjit::Error, const char *, asmjit::BaseEmitter *) override { failed = true; }
    bool failed = false;
};

} // namespace

bool GetStateLayout(const ymir::sh2::SH2JitContext &ctx, StateLayout &out) {
    const auto *base = reinterpret_cast<const uint8_t *>(ctx.R);
    bool ok = true;
    const auto offset = [&](const void *field, int64_t size) {
        const int64_t value = static_cast<const uint8_t *>(field) - base;
        ok = ok && value >= 0 && value < 4096 * size && value % size == 0;
        return static_cast<int32_t>(value);
    };
    out.pc = offset(ctx.PC, 4);
    out.pr = offset(ctx.PR, 4);
    out.gbr = offset(ctx.GBR, 4);
    out.vbr = offset(ctx.VBR, 4);
    out.sr = offset(ctx.SR, 4);
    out.mac = offset(ctx.MACL, 8);
    out.delayTarget = offset(ctx.delaySlotTarget, 4);
    out.pendingLevel = offset(ctx.intcPendingLevel, 1);
    out.delaySlot = offset(ctx.delaySlot, 1);
    out.wbReg = offset(ctx.wbReg, 1);
    out.intrPending = offset(ctx.intrPending, 1);
    out.intrAllow = offset(ctx.intrAllow, 1);
    out.fetched = offset(ctx.fetchedOpcodes, 4);
    // MACL and MACH are used as one 64-bit value, and page entries through a shift.
    return ok && ctx.MACH == ctx.MACL + 1 && std::has_single_bit(ctx.bus.pageStride);
}

bool EmitStubs(asmjit::JitRuntime &runtime, const StateLayout &layout, const ymir::sh2::SH2JitBusLayout &bus,
               Stubs &out) {
    asmjit::CodeHolder code;
    Errors errors;
    if (code.init(runtime.environment(), runtime.cpu_features()) != asmjit::Error::kOk) {
        return false;
    }
    code.set_error_handler(&errors);
    a64::Assembler a(&code);
    const Gp sp = a64::sp;
    const auto frame = [](size_t offset) { return static_cast<int32_t>(offset); };

    const auto registers = [&](bool store) {
        for (uint32_t i = 0; i < 16; i += 2) {
            const auto mem = ptr(kBase, static_cast<int32_t>(i * 4));
            store ? a.stp(w(i), w(i + 1), mem) : a.ldp(w(i), w(i + 1), mem);
        }
    };

    const auto field = [&](size_t offset) { return ptr(kPages, static_cast<int32_t>(offset)); }; // of the frame

    // Stubs::run. The frame is in x23 until native code starts.
    const Label run = a.new_label();
    const Label lookUp = a.new_label();
    const Label start = a.new_label();
    const Label started = a.new_label();
    const Label poll = a.new_label();
    const Label nothing = a.new_label();
    const Label restore = a.new_label();
    a.bind(run);
    a.sub(sp, sp, kStackBytes);
    a.stp(x(29), x(30), ptr(sp, 0));
    a.stp(x(19), x(20), ptr(sp, 16));
    a.stp(x(21), x(22), ptr(sp, 32));
    a.stp(x(23), x(24), ptr(sp, 48));
    a.stp(x(25), x(26), ptr(sp, 64));
    a.stp(x(27), x(28), ptr(sp, 80));
    a.mov(kPages, x(0));
    a.str(x(0), ptr(sp, kFrameSlot));
    a.ldr(kBase, field(offsetof(Frame, base)));
    a.sub(kBudget, x(2), x(1));
    a.str(x(2), field(offsetof(Frame, target)));
    a.ldr(kSr, ptr(kBase, layout.sr));
    a.ldrb(w(1), ptr(kBase, layout.pendingLevel));
    a.ldr(w(16), ptr(kBase, layout.pc));
    a.ubfx(w(2), kSr, 4, 4);
    a.ldrb(w(3), field(offsetof(Frame, resumeValid)));
    a.cmp(w(1), w(2));
    a.b_hi(nothing);
    a.ldr(kTable, field(offsetof(Frame, table)));
    a.cbz(w(3), lookUp);
    a.strb(a64::wzr, field(offsetof(Frame, resumeValid)));
    a.ldp(w(1), w(2), field(offsetof(Frame, resumePc)));
    a.ldrb(w(3), ptr(kBase, layout.delaySlot));
    a.ldrb(w(4), ptr(kBase, layout.wbReg));
    a.cmp(w(1), w(16));
    a.ldp(w(6), w(7), field(offsetof(Frame, resumeFetched)));
    a.orr(w(3), w(4), w(3), a64::lsl(8));
    a.ldr(w(1), ptr(kBase, layout.fetched));
    a.ccmp(w(2), w(3), 0, Cond::kEQ);
    a.ldr(w(4), ptr(kBase, layout.delayTarget));
    a.ccmp(w(6), w(1), 0, Cond::kEQ);
    a.ldp(x(5), x(25), field(offsetof(Frame, resumeEntry)));
    a.ccmp(w(7), w(4), 0, Cond::kEQ);
    a.b_eq(start);

    a.bind(lookUp);
    a.ldrb(w(1), ptr(kBase, layout.delaySlot));
    a.ldrb(w(2), ptr(kBase, layout.intrPending));
    a.ubfx(w(3), w(16), 1, kHashBits);
    a.ldr(x(17), ptr(kTable, x(3), a64::lsl(3)));
    a.orr(w(1), w(1), w(2));
    a.cbnz(w(1), nothing);
    a.ldr(w(1), ptr(x(17), frame(offsetof(Cell, pc))));
    a.ldp(x(5), x(4), ptr(x(17), frame(offsetof(Cell, clean))));
    a.cmp(w(1), w(16));
    a.b_ne(nothing);
    a.ldr(x(2), field(offsetof(Frame, miss)));
    a.ldrb(w(3), ptr(kBase, layout.wbReg));
    a.cmp(x(5), x(2));
    a.b_eq(nothing);
    a.cmp(w(3), kNoWb);
    a.csel(x(5), x(5), x(4), Cond::kEQ);
    a.tbz(w(16), 1, start);
    // The buffered instruction runs, whatever memory holds now.
    a.ldr(x(1), ptr(x(17), frame(offsetof(Cell, host))));
    a.ldrh(w(2), ptr(kBase, layout.fetched));
    a.ldrh(w(1), ptr(x(1)));
    a.rev16(w(1), w(1));
    a.cmp(w(1), w(2));
    a.b_ne(nothing);

    a.bind(start); // x5: the entry
    a.ldrb(w(1), field(offsetof(Frame, steadyFtcsr)));
    a.ldrb(w(2), field(offsetof(Frame, pollsFtcsr)));
    a.orr(w(1), w(1), w(2));
    a.cbnz(w(1), poll);
    a.bind(started);
    a.ldr(x(1), field(offsetof(Frame, entries)));
    a.mov(x(16), x(5));
    a.ldrb(kWb, ptr(kBase, layout.wbReg));
    a.add(x(1), x(1), 1);
    a.str(x(1), field(offsetof(Frame, entries)));
    a.ldr(kPages, field(offsetof(Frame, pages)));
    a.ldr(kTarget, ptr(kBase, layout.delayTarget));
    a.and_(kT, kSr, 1);
    registers(false);
    a.br(x(16));

    a.bind(poll);
    a.str(x(5), ptr(sp, kSpare));
    a.mov(x(0), kPages);
    a.ldr(x(1), field(offsetof(Frame, preparePoll)));
    a.blr(x(1));
    a.ldr(x(5), ptr(sp, kSpare));
    a.b(started);

    a.bind(nothing);
    a.movn(x(0), 0);
    a.lsl(x(0), x(0), 62); // kRunNothing
    a.b(restore);

    const Label miss = a.new_label();
    const Label missPc = a.new_label();
    const Label leave = a.new_label();
    const Label exit = a.new_label();
    const Label done = a.new_label();
    const Label fetched = a.new_label();
    const Label refill = a.new_label();
    const Label settle = a.new_label();
    const Label settled = a.new_label();
    a.bind(miss);
    a.ldr(w(16), ptr(x(17), frame(offsetof(Cell, pc))));
    a.bind(missPc);
    a.movz(w(17), kExitMiss | kExitEntryWb);
    a.movk(w(17), kExitRefillOdd >> 16, a64::lsl(16));
    a.bind(leave);
    a.ldr(kPages, ptr(sp, kFrameSlot));
    a.bfi(kSr, kT, 0, 1);
    registers(true);
    a.stp(kHost, x(30), field(offsetof(Frame, resumeEntry)));
    a.str(kTarget, ptr(kBase, layout.delayTarget));
    a.str(kSr, ptr(kBase, layout.sr));
    // The plain end of a slice: over (after a bus wait it may not be) and without an interrupt (kInterruptDebt).
    a.ldr(x(1), field(offsetof(Frame, lastPoll)));
    a.sub(x(2), kBudget, 1);
    a.tst(w(17), kExitReason);
    a.add(x(2), x(2), 1u << 20);
    a.b_ne(exit);
    a.lsr(x(2), x(2), 20); // 0: -2^20 < budget <= 0
    a.tbnz(w(17), 6, exit);
    a.cbnz(x(2), exit);
    a.cbnz(x(1), settle);
    a.bind(settled);
    static_assert(kExitSlot == 1 << 4 && kExitClearsAllow == 1 << 5 && kExitEntryWb == 1 << 6 &&
                  kExitFetched == 1 << 7 && kExitWbShift == 8 && kExitResume == 1 << 18);
    a.str(w(16), ptr(kBase, layout.pc));
    a.ubfx(w(1), w(17), 18, 1);
    a.ubfx(w(2), w(17), 4, 1);
    a.ubfx(w(3), w(17), 5, 1);
    a.strb(w(1), field(offsetof(Frame, resumeValid)));
    a.eor(w(3), w(3), 1);
    a.strb(w(2), ptr(kBase, layout.delaySlot));
    a.ubfx(w(4), w(17), kExitWbShift, 8);
    a.strb(w(3), ptr(kBase, layout.intrAllow));
    a.strb(w(4), ptr(kBase, layout.wbReg));
    a.orr(w(4), w(4), w(2), a64::lsl(8));
    a.stp(w(16), w(4), field(offsetof(Frame, resumePc)));
    a.tbz(w(17), 7, fetched); // not with kExitResume
    a.rev(w(25), w(25));
    a.str(w(25), ptr(kBase, layout.fetched));
    a.stp(w(25), kTarget, field(offsetof(Frame, resumeFetched)));
    a.bind(fetched);
    a.tst(w(17), kExitRefill | kExitRefillOdd);
    a.b_ne(refill);
    a.bind(done);
    a.ldr(x(0), field(offsetof(Frame, target)));
    a.sub(x(0), x(0), kBudget);
    a.bind(restore);
    a.ldp(x(29), x(30), ptr(sp, 0));
    a.ldp(x(19), x(20), ptr(sp, 16));
    a.ldp(x(21), x(22), ptr(sp, 32));
    a.ldp(x(23), x(24), ptr(sp, 48));
    a.ldp(x(25), x(26), ptr(sp, 64));
    a.ldp(x(27), x(28), ptr(sp, 80));
    a.add(sp, sp, kStackBytes);
    a.ret(x(30));

    a.bind(settle);
    a.stp(w(16), w(17), ptr(sp, kLinkSlot));
    a.str(w(25), ptr(sp, kSpare));
    a.mov(x(0), kPages);
    a.ldr(x(1), field(offsetof(Frame, settlePoll)));
    a.blr(x(1));
    a.ldp(w(16), w(17), ptr(sp, kLinkSlot));
    a.ldr(w(25), ptr(sp, kSpare));
    a.b(settled);

    a.bind(refill);
    static_assert(kExitRefill == 1 << 16);
    const Label refillNow = a.new_label();
    a.tbnz(w(17), 16, refillNow);
    a.tbz(w(16), 1, done);
    a.bind(refillNow);
    a.ldr(x(0), field(offsetof(Frame, sh2)));
    a.ldr(x(2), field(offsetof(Frame, refill)));
    a.mov(w(1), w(16));
    a.blr(x(2));
    a.b(done);

    a.bind(exit);
    a.str(kBudget, field(offsetof(Frame, budget)));
    a.str(kWb, field(offsetof(Frame, wb)));
    a.str(w(16), field(offsetof(Frame, pc)));
    a.str(w(25), field(offsetof(Frame, fetched)));
    const Label exitNow = a.new_label();
    a.bind(exitNow);
    a.orr(x(0), x(17), kRunExit);
    a.b(restore);

    const Label stale = a.new_label();
    a.bind(stale);
    a.ldr(w(16), ptr(x(17), frame(offsetof(Cell, pc))));
    a.movz(w(17), kExitStale | kExitEntryWb);
    a.movk(w(17), kExitRefillOdd >> 16, a64::lsl(16));
    a.b(leave);

    // Plain memory in the cache-through area (w16: the address, kept) returns with EQ, x17 = the page's memory and
    // x25 = the wait states less one; anything else with NE.
    Label uncached[6];
    const uint32_t indexBits = static_cast<uint32_t>(std::bit_width(bus.addressMask)) - bus.pageShift;
    for (uint32_t i = 0; i < 6; ++i) {
        const bool write = i >= 3;
        const uint32_t waits = write ? bus.writeCyclesOffset[i - 3] : bus.readCyclesOffset[i];
        const Label no = a.new_label();
        const Label done = a.new_label();
        uncached[i] = a.new_label();
        a.bind(uncached[i]);
        a.lsr(w(17), w(16), 29);
        a.cmp(w(17), 1);
        a.ccmp(w(17), 5, 4, Cond::kNE);
        a.b_ne(done);
        a.ubfx(w(17), w(16), bus.pageShift, indexBits);
        a.add(x(17), kPages, x(17), a64::lsl(static_cast<uint32_t>(std::countr_zero(bus.pageStride))));
        if (write) {
            a.ldrb(w(25), ptr(x(17), static_cast<int32_t>(bus.arrayWritableOffset)));
            a.cbz(w(25), no);
        }
        a.ldr(x(25), ptr(x(17), static_cast<int32_t>(waits)));
        a.sub(x(25), x(25), 1);
        a.ldr(x(17), ptr(x(17), static_cast<int32_t>(bus.arrayOffset)));
        a.cbz(x(17), no); // EQ still holds
        a.bind(done);
        a.ret(x(30));
        a.bind(no);
        a.cmp(kTable, 0); // NE
        a.ret(x(30));
    }

    // Compiler::CallSlow. The guest registers go to memory and back around the call.
    const Label slow = a.new_label();
    {
        const Label notDone = a.new_label();
        const Label reset = a.new_label();
        const Label general = a.new_label();
        const Label notSteady = a.new_label();
        a.bind(slow);
        a.cbnz(w(17), general); // not a byte load
        a.cmn(w(16), static_cast<uint32_t>(-kFtcsr));
        a.b_ne(general);
        a.ldr(x(17), ptr(sp, kFrameSlot));
        a.ldrb(w(25), ptr(x(17), frame(offsetof(Frame, steadyFtcsr))));
        a.cbz(w(25), notSteady);
        a.str(kBudget, ptr(x(17), frame(offsetof(Frame, lastPoll))));
        a.ldr(w(25), ptr(x(17), frame(offsetof(Frame, ftcsr))));
        a.sub(kBudget, kBudget, 3); // four cycles in the I/O area
        a.cmp(kTable, kTable);      // EQ
        a.ret(x(30));
        a.bind(notSteady);
        a.movz(w(17), 0);
        a.bind(general);
        a.str(x(30), ptr(sp, kLinkSlot));
        registers(true);
        a.ldr(x(0), ptr(sp, kFrameSlot));
        a.mov(w(1), w(16));
        a.mov(w(2), w(17));
        a.mov(w(3), w(25));
        a.mov(x(4), kBudget);
        a.ldr(x(16), ptr(x(0), frame(offsetof(Frame, slowAccess))));
        a.blr(x(16));
        a.tbnz(x(0), 63, notDone);
        a.sub(kBudget, kBudget, x(0));
        a.ldr(x(16), ptr(sp, kFrameSlot));
        a.ldr(w(25), ptr(x(16), frame(offsetof(Frame, value))));
        registers(false);
        a.ldr(x(30), ptr(sp, kLinkSlot));
        a.cmp(kTable, kTable); // EQ
        a.ret(x(30));
        a.bind(notDone);
        a.cmp(x(0), 1);
        a.b_vs(reset); // kSlowReset
        a.add(kBudget, kBudget, x(0));
        registers(false);
        a.ldr(x(30), ptr(sp, kLinkSlot));
        a.cmp(kTable, 0); // NE
        a.ret(x(30));
        a.bind(reset);
        a.ldr(x(16), ptr(sp, kFrameSlot));
        a.str(kBudget, ptr(x(16), frame(offsetof(Frame, budget))));
        a.movz(w(17), kExitReset);
        a.b(exitNow);
    }
    uint8_t *base = nullptr;
    if (errors.failed || runtime.add(&base, &code) != asmjit::Error::kOk) {
        return false;
    }
    out.run = reinterpret_cast<RunFn>(base + code.label_offset(run));
    out.miss = base + code.label_offset(miss);
    out.table[kStubLeave - 1] = base + code.label_offset(leave);
    out.table[kStubStale - 1] = base + code.label_offset(stale);
    out.table[kStubMissPc - 1] = base + code.label_offset(missPc);
    for (uint32_t i = 0; i < 6; ++i) {
        out.table[kStubUncached - 1 + i] = base + code.label_offset(uncached[i]);
    }
    out.table[kStubSlow - 1] = base + code.label_offset(slow);
    return true;
}

bool CompileBlock(asmjit::JitRuntime &runtime, const CompileInput &in, Block &out, size_t &bytes) {
    asmjit::CodeHolder code;
    Errors errors;
    if (code.init(runtime.environment(), runtime.cpu_features()) != asmjit::Error::kOk) {
        return false;
    }
    code.set_error_handler(&errors);
    Compiler compiler(code, in);
    if (!compiler.Decode()) {
        return false;
    }
    compiler.Emit();
    uint8_t *base = nullptr;
    if (errors.failed || runtime.add(&base, &code) != asmjit::Error::kOk) {
        return false;
    }
    bytes = code.code_size();
    compiler.Finish(base, out);
    return true;
}

} // namespace brimir::jit::lean
