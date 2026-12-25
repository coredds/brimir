/******************************************************************************/
/* Mednafen Sega Saturn Emulation Module                                      */
/******************************************************************************/
/* subpix.inc - Recovery of the vertex coordinate fractions that games round away
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program; if not, write to the Free Software Foundation, Inc.,
** 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/

// Brimir: a port of src/ss/subpix.inc in https://github.com/rmccune83/Mednafen-Fork (commit 64458a2) to Ymir's SH-2
// interpreter, changed on 2026-12-25. The logic of each instruction is the original's; the state is in a class (one per
// Saturn), and the connection to the CPUs, DMA and VDP1 is Brimir's (BRIMIR_FORK.md, "Brimir changes").

// The VDP1 takes vertices in whole pixels, so a game has to round what it calculated. At the original resolution that's
// lost among the stair steps of every edge, but in an enlarged picture the edges are smooth and their ends still jump
// from one original pixel to the next, each at a different time: edges of anything that moves slowly wobble.
//
// Saturn games do their projection in SH-2 code, each engine in its own way, so there's no one place to take the more
// precise position from. Instead, both SH-2s are followed instruction by instruction, and for each value that comes out
// of a calculation, what it lacks compared to the exact result is kept beside it: the bits an instruction shifts out or
// the remainder a division leaves are where a fraction comes into being, and moves, additions, multiplications, memory,
// and DMA carry it along to the VDP1's command table.
//
// What's kept for a value never replaces it. It's a correction to one particular integer, which is kept with it; if the
// integer that turns up in the register, memory, or command isn't that one (something wrote to it that isn't followed,
// a save state was loaded, ...), the correction is void. So whatever goes wrong here, a vertex is off by the largest
// correction that's accepted(kFractionMaxPixels) at worst, and the emulated system can't notice anything.
//
// Each 16-bit half of a value has a correction of its own, in units of that half's lowest bit ("lo" and "hi" for
// registers). Half of a 32-bit value may be all of a number (two coordinates packed into one register), or the whole
// part of a 16.16 fixed-point number, whose correction is then the other half; which one it is has been settled by the
// time the halves are taken apart.
//
// A correction is only for what was rounded since the game began calculating the current frame. What a game keeps from
// frame to frame (where something is, which way it faces) is where it is, however it got rounded on the way there; if
// what was lost in one frame were added to what was lost in the next, the correction of such a value would grow and
// grow, or settle down on some meaningless amount. So every correction has a stamp that says in which frame it came to
// be, and ones of different frames are never put together: when they'd meet in a calculation, the current frame's is
// used, and the older one is dropped; see Pick().

#include <ymir/hw/sh2/vertex_tracker.hpp>

#include <ymir/hw/sh2/sh2.hpp>

#include <ymir/util/data_ops.hpp>
#include <ymir/util/inline.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>

// With MSVC behind all the code that runs without a tracker, like BRIMIR_NOT_HOT (ymir/util/inline.hpp)
#if defined(_MSC_VER) && !defined(__clang__) && defined(NDEBUG)
    #pragma code_seg(".text$c0")
#endif

namespace ymir::sh2 {

using namespace vertex_tracker;

static_assert(VertexTracker::kFractionMaxPixels * VertexTracker::kFractionOne < 0x7FFF,
              "kFractionMaxPixels is too large for what Fractions() gives.");

// A correction this large means nothing while calculating, in any fixed-point format. Something went wrong (such as the
// correction feeding back into itself), and it's dropped, so that it can't spread or grow on.
static constexpr float kMaxLo = 68719476736.0f; // 2^36; the lower half of a 64-bit product can be off by a lot.
static constexpr float kMaxHi = 1048576.0f;     // 2^20

enum : uint8 {
    SPO_NONE = 0,

    SPO_CLR_N, // Rn gets something that isn't followed.
    SPO_CLR_0,
    SPO_MOV,

    SPO_ST8_AT_N,
    SPO_ST16_AT_N,
    SPO_ST32_AT_N,
    SPO_ST8_PD_N,
    SPO_ST16_PD_N,
    SPO_ST32_PD_N,
    SPO_ST8_R0_N,
    SPO_ST16_R0_N,
    SPO_ST32_R0_N,
    SPO_ST8_DISP,
    SPO_ST16_DISP,
    SPO_ST32_DISP,
    SPO_ST8_GBR,
    SPO_ST16_GBR,
    SPO_ST32_GBR,

    SPO_LD16_AT_M,
    SPO_LD32_AT_M, // Also with post-increment.
    SPO_LD16_R0_M,
    SPO_LD32_R0_M,
    SPO_LD16_DISP,
    SPO_LD32_DISP,
    SPO_LD16_GBR,
    SPO_LD32_GBR,

    SPO_SWAPW,
    SPO_XTRCT,
    SPO_ADD,
    SPO_ADDI,
    SPO_ADDC,
    SPO_SUB,
    SPO_SUBC,
    SPO_NEG,
    SPO_NEGC,
    SPO_NOT,
    SPO_DT,
    SPO_AND,
    SPO_ANDI,
    SPO_OR,
    SPO_ORI,
    SPO_XOR,
    SPO_XORI,
    SPO_EXTSB,
    SPO_EXTSW,
    SPO_EXTUB,
    SPO_EXTUW,

    SPO_SHLL,
    SPO_SHLL2,
    SPO_SHLL8,
    SPO_SHLL16,
    SPO_SHAR,
    SPO_SHLR,
    SPO_SHLR2,
    SPO_SHLR8,
    SPO_SHLR16,
    SPO_ROTCL,
    SPO_ROTCR,
    SPO_DIV0S,
    SPO_DIV0U,
    SPO_DIV1,

    SPO_DMULS,
    SPO_DMULU,
    SPO_MULL,
    SPO_MULSW,
    SPO_MULUW,
    SPO_MACL,
    SPO_MACW,
    SPO_CLRMAC,
    SPO_STS_MACH,
    SPO_STS_MACL,
    SPO_STSL_MACH,
    SPO_STSL_MACL,
    SPO_LDS_MACH,
    SPO_LDS_MACL,
    SPO_LDSL_MACH,
    SPO_LDSL_MACL,

    SPO_COUNT
};

static uint8 Decode(const uint16 instr) {
    const unsigned l = instr & 0xF;
    const unsigned lb = instr & 0xFF;

    switch (instr >> 12) {
    case 0x0:
        switch (l) {
        case 0x2: return SPO_CLR_N; // STC
        case 0x4: return SPO_ST8_R0_N;
        case 0x5: return SPO_ST16_R0_N;
        case 0x6: return SPO_ST32_R0_N;
        case 0x7: return SPO_MULL;
        case 0xC: return SPO_CLR_N; // MOV.B @(R0,Rm),Rn
        case 0xD: return SPO_LD16_R0_M;
        case 0xE: return SPO_LD32_R0_M;
        case 0xF: return SPO_MACL;
        }
        switch (lb) {
        case 0x0A: return SPO_STS_MACH;
        case 0x1A: return SPO_STS_MACL;
        case 0x2A: return SPO_CLR_N; // STS PR,Rn
        case 0x29: return SPO_CLR_N; // MOVT
        }
        if (instr == 0x0028) {
            return SPO_CLRMAC;
        }
        if (instr == 0x0019) {
            return SPO_DIV0U;
        }
        break;

    case 0x1: return SPO_ST32_DISP;

    case 0x2:
        switch (l) {
        case 0x0: return SPO_ST8_AT_N;
        case 0x1: return SPO_ST16_AT_N;
        case 0x2: return SPO_ST32_AT_N;
        case 0x4: return SPO_ST8_PD_N;
        case 0x5: return SPO_ST16_PD_N;
        case 0x6: return SPO_ST32_PD_N;
        case 0x7: return SPO_DIV0S;
        case 0x9: return SPO_AND;
        case 0xA: return SPO_XOR;
        case 0xB: return SPO_OR;
        case 0xD: return SPO_XTRCT;
        case 0xE: return SPO_MULUW;
        case 0xF: return SPO_MULSW;
        }
        break;

    case 0x3:
        switch (l) {
        case 0x4: return SPO_DIV1;
        case 0x5: return SPO_DMULU;
        case 0x8: return SPO_SUB;
        case 0xA: return SPO_SUBC;
        case 0xB: return SPO_SUB; // SUBV
        case 0xC: return SPO_ADD;
        case 0xD: return SPO_DMULS;
        case 0xE: return SPO_ADDC;
        case 0xF: return SPO_ADD; // ADDV
        }
        break;

    case 0x4:
        if (l == 0xF) {
            return SPO_MACW;
        }

        switch (lb) {
        case 0x00:
        case 0x20: return SPO_SHLL;
        case 0x01: return SPO_SHLR;
        case 0x21: return SPO_SHAR;
        case 0x04:
        case 0x05: return SPO_CLR_N; // ROTL, ROTR
        case 0x24: return SPO_ROTCL;
        case 0x25: return SPO_ROTCR;
        case 0x08: return SPO_SHLL2;
        case 0x18: return SPO_SHLL8;
        case 0x28: return SPO_SHLL16;
        case 0x09: return SPO_SHLR2;
        case 0x19: return SPO_SHLR8;
        case 0x29: return SPO_SHLR16;
        case 0x10: return SPO_DT;
        case 0x02: return SPO_STSL_MACH;
        case 0x12: return SPO_STSL_MACL;
        case 0x0A: return SPO_LDS_MACH;
        case 0x1A: return SPO_LDS_MACL;
        case 0x06: return SPO_LDSL_MACH;
        case 0x16: return SPO_LDSL_MACL;
        }
        break;

    case 0x5: return SPO_LD32_DISP;

    case 0x6:
        switch (l) {
        case 0x0:
        case 0x4: return SPO_CLR_N; // MOV.B
        case 0x1:
        case 0x5: return SPO_LD16_AT_M;
        case 0x2:
        case 0x6: return SPO_LD32_AT_M;
        case 0x3: return SPO_MOV;
        case 0x7: return SPO_NOT;
        case 0x8: return SPO_CLR_N; // SWAP.B
        case 0x9: return SPO_SWAPW;
        case 0xA: return SPO_NEGC;
        case 0xB: return SPO_NEG;
        case 0xC: return SPO_EXTUB;
        case 0xD: return SPO_EXTUW;
        case 0xE: return SPO_EXTSB;
        case 0xF: return SPO_EXTSW;
        }
        break;

    case 0x7: return SPO_ADDI;

    case 0x8:
        switch ((instr >> 8) & 0xF) {
        case 0x0: return SPO_ST8_DISP;
        case 0x1: return SPO_ST16_DISP;
        case 0x4: return SPO_CLR_0; // MOV.B @(disp,Rm),R0
        case 0x5: return SPO_LD16_DISP;
        }
        break;

    case 0x9: // MOV.W @(disp,PC),Rn
    case 0xD: // MOV.L @(disp,PC),Rn
    case 0xE: // MOV #imm,Rn
        return SPO_CLR_N;

    case 0xC:
        switch ((instr >> 8) & 0xF) {
        case 0x0: return SPO_ST8_GBR;
        case 0x1: return SPO_ST16_GBR;
        case 0x2: return SPO_ST32_GBR;
        case 0x4: return SPO_CLR_0; // MOV.B @(disp,GBR),R0
        case 0x5: return SPO_LD16_GBR;
        case 0x6: return SPO_LD32_GBR;
        case 0x7: return SPO_CLR_0; // MOVA
        case 0x9: return SPO_ANDI;
        case 0xA: return SPO_XORI;
        case 0xB: return SPO_ORI;
        }
        break;
    }

    return SPO_NONE;
}

// The registers whose corrections an operation passes on. If none of them has one, there's none in the result either,
// and nothing to do; 0 if there's something to do anyway.
static uint32 Operands(const uint8 op, const uint16 instr) {
    const uint32 n = 1u << ((instr >> 8) & 0xF);
    const uint32 m = 1u << ((instr >> 4) & 0xF);

    switch (op) {
    case SPO_CLR_0:
    case SPO_ANDI:
    case SPO_ORI:
    case SPO_XORI: return 1;

    case SPO_CLR_N:
    case SPO_ADDI:
    case SPO_DT:
    case SPO_SHLL:
    case SPO_SHLL2:
    case SPO_SHLL8:
    case SPO_SHLL16:
    case SPO_SHLR:
    case SPO_SHLR2:
    case SPO_SHLR8:
    case SPO_SHLR16:
    case SPO_ROTCR: return n;

    case SPO_MOV:
    case SPO_SWAPW:
    case SPO_XTRCT:
    case SPO_ADD:
    case SPO_ADDC:
    case SPO_SUB:
    case SPO_SUBC:
    case SPO_NEG:
    case SPO_NEGC:
    case SPO_NOT:
    case SPO_AND:
    case SPO_OR:
    case SPO_XOR:
    case SPO_EXTSB:
    case SPO_EXTSW:
    case SPO_EXTUB:
    case SPO_EXTUW: return n | m;
    }

    return 0;
}

// The upper half's correction, for a value that's one 32-bit number: the lower half.
FORCE_INLINE static float HiFromLo(const uint32 v, const float lo) {
    return ((float)(uint16)v + lo) * (1.0f / 65536);
}

// The correction for a register as one 32-bit number.
FORCE_INLINE static float Num(const Reg &a) {
    // A 16-bit number moved to the upper half; what came after its lowest bit is only known to the upper half.
    if (!(a.v & 0xFFFF) && a.lo == 0) {
        return a.hi * 65536;
    }

    return a.lo;
}

// Whether the upper half's correction is what the lower half amounts to, i.e. it's one 32-bit number.
FORCE_INLINE static bool IsNum(const Reg &a) {
    return fabsf(a.hi - HiFromLo(a.v, a.lo)) < (1.0f / 64);
}

uint32 VertexTracker::PickOld(Reg &a, Reg &b) {
    const bool ha = a.lo != 0 || !IsNum(a);
    const bool hb = b.lo != 0 || !IsNum(b);

    // If one is 0, there's nothing to choose.
    if (!hb) {
        return a.k;
    }

    if (!ha) {
        return b.k;
    }

    // Not even if they're both from the same earlier frame: one of them may be what this very addition gave in that
    // frame.
    Reg &d = ((sint16)(uint16)(b.k - a.k) > 0) ? a : b;
    const uint32 ret = (&d == &a) ? b.k : a.k;

    d.hi = IsNum(d) ? HiFromLo(d.v, 0) : 0;
    d.lo = 0;

    return ret;
}

// To be used on the operands of whatever combines two values. Drops the correction of one of them unless both are from
// the current frame (or there aren't two), and returns the stamp for the result.
FORCE_INLINE uint32 VertexTracker::Pick(Reg &a, Reg &b) {
    if (!a.k || !b.k) {
        return a.k | b.k;
    }

    if (a.k == m_now && b.k == m_now) {
        return m_now;
    }

    return PickOld(a, b);
}

// A register's correction as one 32-bit number, for when bits below it are about to be added.
FORCE_INLINE float VertexTracker::FreshNum(const Reg &a) {
    return (a.k == m_now) ? Num(a) : 0;
}

// Correction and stamp of the upper half, for when it's taken by itself: if it's the whole part of a number, its
// fraction comes to be a correction only now.
FORCE_INLINE float VertexTracker::Top(const Reg &a, uint32 &k) {
    k = a.k;

    if (!a.k) {
        return 0;
    }

    if (a.k != m_now && IsNum(a)) {
        k = m_now;
        return HiFromLo(a.v, 0);
    }

    return a.hi;
}

// Newer of two stamps (either can be 0).
FORCE_INLINE static uint32 Newer(const uint32 a, const uint32 b) {
    if (!a || !b) {
        return a | b;
    }

    return ((sint16)(uint16)(b - a) > 0) ? b : a;
}

FORCE_INLINE Entry *VertexTracker::EntryAt(Cpu &c, const uint32 A) {
    const unsigned region = A >> 29;

    if (region <= 1) {
        Entry *const b = m_map[(A >> 20) & 0x7F];

        return b ? &b[(A & 0xFFFFF) >> 1] : nullptr;
    }

    if ((region & 0x5) == 0x4) {
        return &c.cda[(A & 0xFFF) >> 1];
    }

    return nullptr;
}

// What's in memory, without side effects.
template <typename T>
FORCE_INLINE T VertexTracker::Peek(SH2 &cpu, const uint32 A) {
    switch (A >> 29) {
    case 0x0:
    case 0x1:
    case 0x5: return cpu.m_bus.Peek<T>(A & 0x7FFFFFF);
    case 0x4:
    case 0x6: return cpu.m_cache.ReadDataArray<T>(A & ~(uint32)(sizeof(T) - 1));
    default: return 0; // Registers and the like; reading some of them has effects.
    }
}

// Division unit. The dividend and divisor are what the CPU is about to hand to it.
void VertexTracker::Divide(Cpu &c, const sint64 dividend, const double dividend_f) {
    const sint32 divisor = c.DVSR.v;

    c.DVDNTL.k = 0;
    c.DVDNTH.k = 0;

    if (!divisor || (dividend == ((sint64)1 << 63) && divisor == -1)) {
        return;
    }

    const sint64 quotient = dividend / divisor;
    const sint64 remainder = dividend % divisor;

    if (quotient < -0x7FFFFFFFLL || quotient > 0x7FFFFFFFLL) {
        return;
    }

    const double divisor_f = FreshNum(c.DVSR);
    const double exact_divisor = divisor + divisor_f;

    // Too much of the divisor is the correction.
    if (fabs(divisor_f) * 2 > fabs((double)divisor)) {
        return;
    }

    c.DVDNTL.v = quotient;
    c.DVDNTL.lo = (remainder + dividend_f - quotient * divisor_f) / exact_divisor;
    c.DVDNTL.hi = HiFromLo(c.DVDNTL.v, c.DVDNTL.lo);
    c.DVDNTL.k = m_now;
}

// A division in software shifts the dividend left through T(ROTCL, if its lower half is in a register of its own) and
// executes DIV1 as many times as there are to be bits in the quotient, which come out of T, and are shifted into the
// lower half of the dividend, or into the dividend itself when it's in only one register. One more ROTCL gets the last
// bit, and then there may be an adjustment to round the quotient towards zero(ADDC).
//
// r: the register after a ROTCL. Returns true, and sets the correction, if it has a quotient in its lower bits.
bool VertexTracker::SoftDivide(Cpu &c, Reg &r) {
    const auto &d = c.div;
    const double divisor = (d.is_signed ? (double)(sint32)d.divisor.v : (double)d.divisor.v) + FreshNum(d.divisor);
    double dividend = d.is_signed ? (double)(sint32)d.hi.v : (double)d.hi.v;

    if (d.steps < 8 || d.steps > 32 || !divisor) {
        return false;
    }

    if (d.pair) {
        dividend = (dividend * 4294967296.0 + d.lo.v + FreshNum(d.lo)) * (1.0 / 4294967296.0);
    } else {
        dividend += FreshNum(d.hi);
    }

    // The bits above the quotient are what's left of the dividend.
    const double range = (double)((uint64)1 << d.steps);
    double f = dividend * range / divisor - (double)(r.v & (uint32)(((uint64)1 << d.steps) - 1));

    f -= floor(f * (1.0 / range) + 0.5) * range;

    if (!(fabs(f) <= 2.0)) {
        return false;
    }

    r.lo = f;
    r.hi = (d.steps == 32) ? HiFromLo(r.v, r.lo) : 0;
    r.k = m_now;

    return true;
}

void VertexTracker::OnChipWrite(SH2 &cpu, Cpu &c, const uint32 A, const Reg &r) {
    if ((A & 0x1E0) != 0x100) {
        return;
    }

    switch (A & 0x1C) {
    case 0x00: // DVSR
        c.DVSR = r;
        break;

    case 0x04: // DVDNT; starts 32-bit / 32-bit
        if (c.DVSR.v != cpu.DIVU.DVSR) {
            c.DVSR.v = cpu.DIVU.DVSR;
            c.DVSR.k = 0;
        }
        Divide(c, (sint32)r.v, FreshNum(r));
        break;

    case 0x10: // DVDNTH
        c.DVDNTH = r;
        break;

    case 0x14: // DVDNTL; starts 64-bit / 32-bit
    {
        double f = 0;

        if (c.DVSR.v != cpu.DIVU.DVSR) {
            c.DVSR.v = cpu.DIVU.DVSR;
            c.DVSR.k = 0;
        }

        if (r.k) {
            f = FreshNum(r);
        } else if (!r.v && c.DVDNTH.v == cpu.DIVU.DVDNTH) { // All of the number is in DVDNTH.
            f = FreshNum(c.DVDNTH) * 4294967296.0;
        }

        Divide(c, (sint64)(((uint64)cpu.DIVU.DVDNTH << 32) | r.v), f);
    } break;
    }
}

void VertexTracker::NewFrame() {
    m_now = (m_now == 0xFFFF) ? 1 : (m_now + 1);
}

// A coordinate (as far as can be told: something with a correction) is written to VDP1 VRAM.
FORCE_INLINE void VertexTracker::VertexWrite() {
    if (!m_frame.any) {
        m_frame.any = true;
        m_frame.first = m_ops;

        if (m_frame.burst) {
            NewFrame();
        }
    }
    m_frame.last = m_ops;
}

FORCE_INLINE void VertexTracker::Store32(SH2 &cpu, Cpu &c, const uint32 A, const Reg &r) {
    Entry *const e = EntryAt(c, A & ~0x3);

    if (e != nullptr) {
        e[0].f = r.hi;
        e[0].v = r.v >> 16;
        e[0].k = r.k;
        e[1].f = r.lo;
        e[1].v = r.v;
        e[1].k = r.k;

        if (r.k && e >= m_vram && (A >> 29) <= 1) {
            VertexWrite();
        }
    } else if ((A >> 29) == 0x7) {
        OnChipWrite(cpu, c, A, r);
    }
}

FORCE_INLINE void VertexTracker::Store16(Cpu &c, const uint32 A, const Reg &r) {
    Entry *const e = EntryAt(c, A);

    if (e != nullptr) {
        e->f = r.lo;
        e->v = r.v;
        e->k = r.k;

        if (r.k && e >= m_vram && (A >> 29) <= 1) {
            VertexWrite();
        }
    }
}

FORCE_INLINE void VertexTracker::Store8(Cpu &c, const uint32 A) {
    Entry *const e = EntryAt(c, A);

    if (e != nullptr) {
        e->k = 0;
    }
}

FORCE_INLINE void VertexTracker::Load32(SH2 &cpu, Cpu &c, const uint32 A, Reg &r) {
    const Entry *const e = EntryAt(c, A & ~0x3);

    if (e != nullptr) {
        if (!(e[0].k | e[1].k)) {
            r.k = 0;
            return;
        }

        r.k = Newer(e[0].k, e[1].k);

        if (e[0].k && e[1].k) {
            r.v = ((uint32)e[0].v << 16) | e[1].v;
            r.hi = e[0].f;
            r.lo = e[1].f;
        } else {
            r.v = Peek<uint32>(cpu, A);
            r.hi = (e[0].k && (r.v >> 16) == e[0].v) ? e[0].f : 0;
            r.lo = (e[1].k && (uint16)r.v == e[1].v) ? e[1].f : 0;
        }
        return;
    }

    r.k = 0;

    if ((A >> 29) == 0x7 && (A & 0x1E0) == 0x100) {
        const unsigned w = A & 0x1C;

        if (w == 0x04 || w == 0x14 || w == 0x1C) { // Quotient
            r = c.DVDNTL;
        }
    }
}

FORCE_INLINE void VertexTracker::Load16(Cpu &c, const uint32 A, Reg &r) {
    const Entry *const e = EntryAt(c, A);

    if (e != nullptr && e->k) {
        r.v = (sint16)e->v;
        r.lo = e->f;
        r.k = e->k;

        // The whole part of a number; see Top().
        if (r.k != m_now && !(A & 2) && e[1].k == e->k && fabsf(e->f - HiFromLo(e[1].v, e[1].f)) < (1.0f / 64)) {
            r.lo = HiFromLo(e[1].v, 0);
            r.k = m_now;
        }

        r.hi = HiFromLo(r.v, r.lo);
    } else {
        r.k = 0;
    }
}

// Before MAC: adds the correction of a product to that of the sum, or picks one of them, as Pick() does.
FORCE_INLINE void VertexTracker::Accumulate(Cpu &c, const uint64 mac, const uint32 k, const double f) {
    if (!c.mac_k || c.mac_v != mac) {
        c.mac_f = 0;
        c.mac_k = m_now;
    }

    if (f == 0) {
        return;
    }

    if (k == m_now && c.mac_k == m_now) {
        c.mac_f += f;
    } else if (c.mac_f == 0 || k == m_now) {
        c.mac_f = f;
        c.mac_k = k;
    }
}

// `op` is a constant in every call.
FORCE_INLINE void VertexTracker::Follow(SH2 &cpu, Cpu &c, const uint16 instr, const uint8 op) {
    const unsigned n = (instr >> 8) & 0xF;
    const unsigned m = (instr >> 4) & 0xF;
    Reg *const S = c.R;
    const uint32 *const R = cpu.R.data();

// Voids what's known about a register if there's something else in it now (or it makes no sense; also if it's not a
// number).
#define SPSYNC(r_)                                                                                                     \
    {                                                                                                                  \
        if (S[(r_)].v != R[(r_)] || !S[(r_)].k || !(fabsf(S[(r_)].lo) <= kMaxLo) || !(fabsf(S[(r_)].hi) <= kMaxHi)) {  \
            S[(r_)].v = R[(r_)];                                                                                       \
            S[(r_)].lo = S[(r_)].hi = 0;                                                                               \
            S[(r_)].k = 0;                                                                                             \
        }                                                                                                              \
    }

// Corrections of the upper half in arithmetic: what isn't known is taken to be one 32-bit number.
#define SPHI(r_) ((r_).k ? (r_).hi : HiFromLo((r_).v, 0))

    switch (op) {
    case SPO_CLR_N: S[n].k = 0; break;

    case SPO_CLR_0: S[0].k = 0; break;

    case SPO_MOV:
        SPSYNC(m)
        S[n] = S[m];
        break;
    // Stores
    case SPO_ST8_AT_N: Store8(c, R[n]); break;
    case SPO_ST8_PD_N: Store8(c, R[n] - 1); break;
    case SPO_ST8_R0_N: Store8(c, R[n] + R[0]); break;
    case SPO_ST8_DISP: Store8(c, R[m] + (instr & 0xF)); break;
    case SPO_ST8_GBR: Store8(c, cpu.GBR + (instr & 0xFF)); break;

    case SPO_ST16_AT_N: SPSYNC(m) Store16(c, R[n], S[m]); break;
    case SPO_ST16_PD_N: SPSYNC(m) Store16(c, R[n] - 2, S[m]); break;
    case SPO_ST16_R0_N: SPSYNC(m) Store16(c, R[n] + R[0], S[m]); break;
    case SPO_ST16_DISP: SPSYNC(0) Store16(c, R[m] + ((instr & 0xF) << 1), S[0]); break;
    case SPO_ST16_GBR: SPSYNC(0) Store16(c, cpu.GBR + ((instr & 0xFF) << 1), S[0]); break;

    case SPO_ST32_AT_N: SPSYNC(m) Store32(cpu, c, R[n], S[m]); break;
    case SPO_ST32_PD_N: SPSYNC(m) Store32(cpu, c, R[n] - 4, S[m]); break;
    case SPO_ST32_R0_N: SPSYNC(m) Store32(cpu, c, R[n] + R[0], S[m]); break;
    case SPO_ST32_DISP: SPSYNC(m) Store32(cpu, c, R[n] + ((instr & 0xF) << 2), S[m]); break;
    case SPO_ST32_GBR: SPSYNC(0) Store32(cpu, c, cpu.GBR + ((instr & 0xFF) << 2), S[0]); break;
    // Loads
    case SPO_LD16_AT_M: Load16(c, R[m], S[n]); break;
    case SPO_LD16_R0_M: Load16(c, R[m] + R[0], S[n]); break;
    case SPO_LD16_DISP: Load16(c, R[m] + ((instr & 0xF) << 1), S[0]); break;
    case SPO_LD16_GBR: Load16(c, cpu.GBR + ((instr & 0xFF) << 1), S[0]); break;

    case SPO_LD32_AT_M: Load32(cpu, c, R[m], S[n]); break;
    case SPO_LD32_R0_M: Load32(cpu, c, R[m] + R[0], S[n]); break;
    case SPO_LD32_DISP: Load32(cpu, c, R[m] + ((instr & 0xF) << 2), S[n]); break;
    case SPO_LD32_GBR: Load32(cpu, c, cpu.GBR + ((instr & 0xFF) << 2), S[0]); break;
    // Moving halves around
    case SPO_SWAPW:
        SPSYNC(m) {
            const Reg b = S[m];

            S[n].v = (b.v << 16) | (b.v >> 16);
            S[n].lo = Top(b, S[n].k);
            S[n].hi = b.lo;
        }
        break;

    case SPO_XTRCT:
        SPSYNC(n)
        SPSYNC(m) {
            const Reg a = S[n];
            const Reg b = S[m];

            S[n].v = (a.v >> 16) | (b.v << 16);
            S[n].lo = Top(a, S[n].k);
            S[n].hi = b.lo;
            S[n].k = Newer(S[n].k, b.k);
        }
        break;

    case SPO_SHLL16:
        SPSYNC(n)
        S[n].v <<= 16;
        S[n].hi = S[n].lo;
        S[n].lo = 0;
        break;

    case SPO_SHLR16:
        SPSYNC(n) {
            const Reg a = S[n];

            S[n].v = a.v >> 16;
            S[n].lo = Top(a, S[n].k);
            S[n].hi = 0;
        }
        break;

    case SPO_EXTSW:
        SPSYNC(m)
        S[n].v = (sint16)S[m].v;
        S[n].lo = S[m].lo;
        S[n].hi = HiFromLo(S[n].v, S[n].lo);
        S[n].k = S[m].k;
        break;

    case SPO_EXTUW:
        SPSYNC(m)
        S[n].v = (uint16)S[m].v;
        S[n].lo = S[m].lo;
        S[n].hi = 0; // Probably about to be packed together with something.
        S[n].k = S[m].k;
        break;

    case SPO_EXTSB:
        SPSYNC(m)
        S[n].v = (sint8)S[m].v;
        S[n].lo = S[m].lo;
        S[n].hi = HiFromLo(S[n].v, S[n].lo);
        S[n].k = S[m].k;
        break;

    case SPO_EXTUB:
        SPSYNC(m)
        S[n].v = (uint8)S[m].v;
        S[n].lo = S[m].lo;
        S[n].hi = 0;
        S[n].k = S[m].k;
        break;
    // Addition and subtraction
    case SPO_ADD:
    case SPO_ADDC:
        SPSYNC(n)
        SPSYNC(m) {
            Reg a = S[n];
            Reg b = S[m];
            const uint32 t = (op == SPO_ADDC) & cpu.SR.u32;
            const uint32 k = Pick(a, b);

            if (!k) {
                break; // SPSYNC() will notice.
            }

            S[n].v = a.v + b.v + t;
            S[n].lo = a.lo + b.lo - t; // The carry comes from what's below bit 0, which is in the corrections already.
            S[n].hi = SPHI(a) + SPHI(b) - (((a.v & 0xFFFF) + (b.v & 0xFFFF) + t) >> 16);
            S[n].k = k;
        }
        break;

    case SPO_ADDI: {
        const uint32 imm = (sint8)instr;

        if (!S[n].k) {
            break;
        }

        SPSYNC(n)
        if (!S[n].k) {
            break;
        }

        S[n].hi += HiFromLo(imm, 0) - (((S[n].v & 0xFFFF) + (imm & 0xFFFF)) >> 16);
        S[n].v += imm;
    } break;

    case SPO_DT: S[n].k = 0; break;

    case SPO_SUB:
    case SPO_SUBC:
        if (n == m) {
            S[n].k = 0;
            break;
        }
        SPSYNC(n)
        SPSYNC(m) {
            Reg a = S[n];
            Reg b = S[m];
            const uint32 t = (op == SPO_SUBC) & cpu.SR.u32;
            const uint32 k = Pick(a, b);

            if (!k) {
                break;
            }

            S[n].v = a.v - b.v - t;
            S[n].lo = a.lo - b.lo + t;
            S[n].hi = SPHI(a) - SPHI(b) + ((a.v & 0xFFFF) < ((b.v & 0xFFFF) + t));
            S[n].k = k;
        }
        break;

    case SPO_NEG:
    case SPO_NEGC:
        SPSYNC(m) {
            const Reg b = S[m];
            const uint32 t = (op == SPO_NEGC) & cpu.SR.u32;

            S[n].v = 0 - b.v - t;
            S[n].lo = 0 - b.lo + t;
            S[n].hi = 0 - b.hi + (0 < ((b.v & 0xFFFF) + t));
            S[n].k = b.k;
        }
        break;

    case SPO_NOT:
        SPSYNC(m)
        S[n].v = ~S[m].v;
        S[n].lo = -S[m].lo;
        S[n].hi = -S[m].hi;
        S[n].k = S[m].k;
        break;
    // Logic: masks, and putting halves together.
    case SPO_AND:
    case SPO_ANDI: {
        Reg a, b;

        if (op == SPO_ANDI) {
            SPSYNC(0)
            a = S[0];
            b.v = (uint8)instr;
            b.lo = b.hi = 0;
            b.k = 0;
        } else {
            SPSYNC(n)
            SPSYNC(m)
            a = S[n];
            b = S[m];
        }

        Reg &d = S[(op == SPO_ANDI) ? 0 : n];

        if (!a.k == !b.k) {
            d.k = 0;
            break;
        }

        const Reg &val = a.k ? a : b;
        const uint32 mask = a.k ? b.v : a.v;

        // A mask that takes the lowest bits away means to round.
        d.lo = (mask & 0x00001) ? val.lo : 0;
        d.hi = (mask & 0x10000) ? val.hi : 0;
        d.v = val.v & mask;
        d.k = a.k | b.k;
    } break;

    case SPO_OR:
        SPSYNC(n)
        SPSYNC(m) {
            const Reg a = S[n];
            const Reg b = S[m];

            const bool al = a.v & 0xFFFF, bl = b.v & 0xFFFF;
            const bool ah = a.v >> 16, bh = b.v >> 16;

            // Each half comes from whichever has something there; a half that's 0 may still have a correction.
            S[n].v = a.v | b.v;
            S[n].lo = ((al >= bl) ? a.lo : 0) + ((bl >= al) ? b.lo : 0);
            S[n].hi = ((ah >= bh) ? a.hi : 0) + ((bh >= ah) ? b.hi : 0);
            S[n].k = Newer(a.k, b.k);
        }
        break;

    case SPO_ORI:
        SPSYNC(0)
        S[0].v |= (uint8)instr;
        break;

    case SPO_XOR:
        SPSYNC(n)
        SPSYNC(m) {
            const Reg a = S[n];
            const Reg b = S[m];

            S[n].k = 0;

            // Conditional negation (absolute value)
            if (a.k && n != m && (b.v == 0 || b.v == 0xFFFFFFFF)) {
                S[n].v = a.v ^ b.v;
                S[n].lo = b.v ? -a.lo : a.lo;
                S[n].hi = b.v ? -a.hi : a.hi;
                S[n].k = a.k;
            } else if (b.k && n != m && (a.v == 0 || a.v == 0xFFFFFFFF)) {
                S[n].v = a.v ^ b.v;
                S[n].lo = a.v ? -b.lo : b.lo;
                S[n].hi = a.v ? -b.hi : b.hi;
                S[n].k = b.k;
            }
        }
        break;

    case SPO_XORI:
        S[0].k = 0;
        break;
// Shifts
#define SPSHL(bits_)                                                                                                   \
    SPSYNC(n)                                                                                                          \
    S[n].lo *= (1 << (bits_));                                                                                         \
    S[n].hi = S[n].hi * (1 << (bits_)) - ((S[n].v & 0xFFFF) >> (16 - (bits_)));                                        \
    S[n].v <<= (bits_);

    case SPO_SHLL: SPSHL(1) break;
    case SPO_SHLL2: SPSHL(2) break;
    case SPO_SHLL8: SPSHL(8) break;
#undef SPSHL

    case SPO_DIV0S:
    case SPO_DIV0U:
        c.div.active = true;
        c.div.is_signed = (op == SPO_DIV0S);
        c.div.pair = false;
        c.div.steps = 0;
        break;

    case SPO_DIV1:
        if (c.div.active) {
            if (!c.div.steps) {
                SPSYNC(n)
                SPSYNC(m)
                c.div.hi = S[n];
                c.div.divisor = S[m];

                if (!c.div.pair) {
                    c.div.q = n;
                }
            }
            c.div.steps++;
            c.div.pc = cpu.PC;
        }
        S[n].k = 0;
        break;

    case SPO_ROTCL: // The lower part of a shift of more than 32 bits comes in from the right.
        SPSYNC(n)

        if (c.div.active) {
            if (!c.div.steps) {
                c.div.pair = true;
                c.div.q = n;
                c.div.lo = S[n];
            } else if (n == c.div.q && (cpu.PC - c.div.pc) <= 8) {
                S[n].v = (S[n].v << 1) | (cpu.SR.u32 & 1);
                S[n].k = 0;
                SoftDivide(c, S[n]);
                break;
            } else {
                c.div.active = false;
            }
        }

        {
            const uint32 t = cpu.SR.u32 & 1;

            S[n].lo = S[n].lo * 2 - t;
            S[n].v = (S[n].v << 1) | t;
            S[n].hi = HiFromLo(S[n].v, S[n].lo);
        }
        break;

// Bits that are shifted out are a correction that comes to be now.
#define SPSHR(bits_)                                                                                                   \
    SPSYNC(n) {                                                                                                        \
        const uint32 out = S[n].v & ((1 << (bits_)) - 1);                                                              \
                                                                                                                       \
        if (out && S[n].k) {                                                                                           \
            S[n].lo = FreshNum(S[n]);                                                                                  \
            S[n].k = m_now;                                                                                            \
        } else                                                                                                         \
            S[n].lo = Num(S[n]);                                                                                       \
                                                                                                                       \
        S[n].lo = (out + S[n].lo) * (1.0f / (1 << (bits_)));                                                           \
        S[n].v >>= (bits_);                                                                                            \
        S[n].hi = HiFromLo(S[n].v, S[n].lo);                                                                           \
    }

    case SPO_SHLR: SPSHR(1) break;
    case SPO_SHLR2: SPSHR(2) break;
    case SPO_SHLR8: SPSHR(8) break;

    case SPO_ROTCR: {
        const uint32 t = cpu.SR.u32 << 31;

        SPSHR(1)
        S[n].v |= t;
        S[n].hi = HiFromLo(S[n].v, S[n].lo);
    } break;

    case SPO_SHAR: // Only makes sense for numbers.
    {
        const uint32 t = R[n] & 0x80000000;

        SPSYNC(n)
        if (!S[n].k) {
            S[n].k = m_now;
        }

        SPSHR(1)
        S[n].v |= t;
        S[n].hi = HiFromLo(S[n].v, S[n].lo);
    } break;
#undef SPSHR
    // Multiplication
    case SPO_DMULS:
    case SPO_DMULU:
        SPSYNC(n)
        SPSYNC(m) {
            Reg ra = S[n], rb = S[m];

            c.mac_k = Pick(ra, rb);

            const double fa = Num(ra);
            const double fb = Num(rb);

            if (op == SPO_DMULS) {
                const sint32 a = R[n];
                const sint32 b = R[m];

                c.mac_v = (sint64)a * b;
                c.mac_f = a * fb + b * fa + fa * fb;
            } else {
                const uint32 a = R[n];
                const uint32 b = R[m];

                c.mac_v = (uint64)a * b;
                c.mac_f = a * fb + b * fa + fa * fb;
            }

            if (!c.mac_k) {
                c.mac_k = m_now;
            }
        }
        break;

    case SPO_MULL:
        SPSYNC(n)
        SPSYNC(m) {
            Reg ra = S[n], rb = S[m];

            c.mac_k = Pick(ra, rb);
            if (!c.mac_k) {
                c.mac_k = m_now;
            }

            const double fa = Num(ra);
            const double fb = Num(rb);

            c.mac_v = ((uint64)cpu.MAC.H << 32) | (uint32)(R[n] * R[m]);
            c.mac_f = (sint32)R[n] * fb + (sint32)R[m] * fa + fa * fb;
        }
        break;

    case SPO_MULSW:
    case SPO_MULUW:
        SPSYNC(n)
        SPSYNC(m) {
            const sint32 a = (op == SPO_MULSW) ? (sint16)R[n] : (uint16)R[n];
            const sint32 b = (op == SPO_MULSW) ? (sint16)R[m] : (uint16)R[m];
            Reg ra = S[n], rb = S[m];

            // Only the lower halves matter.
            ra.hi = HiFromLo(ra.v, ra.lo);
            rb.hi = HiFromLo(rb.v, rb.lo);

            c.mac_k = Pick(ra, rb);
            if (!c.mac_k) {
                c.mac_k = m_now;
            }

            const double fa = ra.lo;
            const double fb = rb.lo;

            c.mac_v = ((uint64)cpu.MAC.H << 32) | ((uint32)a * (uint32)b);
            c.mac_f = a * fb + b * fa + fa * fb;
        }
        break;

    case SPO_MACL: {
        const uint32 Am = R[m];
        const uint32 An = R[n] + ((n == m) ? 4 : 0);
        Reg a, b;
        const uint64 mac = ((uint64)cpu.MAC.H << 32) | cpu.MAC.L;

        Load32(cpu, c, Am, a);
        Load32(cpu, c, An, b);

        if (!a.k) {
            a.v = Peek<uint32>(cpu, Am);
            a.lo = a.hi = 0;
        }

        if (!b.k) {
            b.v = Peek<uint32>(cpu, An);
            b.lo = b.hi = 0;
        }

        const uint32 k = Pick(a, b);
        const double fa = Num(a);
        const double fb = Num(b);

        Accumulate(c, mac, k, (sint32)a.v * fb + (sint32)b.v * fa + fa * fb);
        c.mac_v = mac + (sint64)(sint32)a.v * (sint32)b.v;
    } break;

    case SPO_MACW: {
        const uint32 Am = R[m];
        const uint32 An = R[n] + ((n == m) ? 2 : 0);
        Reg a, b;
        const uint64 mac = ((uint64)cpu.MAC.H << 32) | cpu.MAC.L;

        Load16(c, Am, a);
        Load16(c, An, b);

        if (!a.k) {
            a.v = (sint16)Peek<uint16>(cpu, Am);
            a.lo = a.hi = 0;
        }

        if (!b.k) {
            b.v = (sint16)Peek<uint16>(cpu, An);
            b.lo = b.hi = 0;
        }

        const uint32 k = Pick(a, b);
        const double fa = a.lo;
        const double fb = b.lo;
        const sint32 prod = (sint32)a.v * (sint32)b.v;

        Accumulate(c, mac, k, (sint32)a.v * fb + (sint32)b.v * fa + fa * fb);

        if (cpu.SR.u32 & 0x2) { // 32-bit accumulation (saturation will make the values differ)
            c.mac_v = (mac & ~(uint64)0xFFFFFFFF) | (uint32)((uint32)mac + prod);
        } else {
            c.mac_v = mac + (sint64)prod;
        }
    } break;

    case SPO_CLRMAC:
        c.mac_v = 0;
        c.mac_f = 0;
        c.mac_k = m_now;
        break;

    case SPO_STS_MACH:
    case SPO_STSL_MACH: {
        Reg d;

        d.v = cpu.MAC.H;
        d.lo = d.hi = 0;
        d.k = (c.mac_v == (((uint64)cpu.MAC.H << 32) | cpu.MAC.L)) ? c.mac_k : 0;

        if (d.k) {
            double f = c.mac_f;

            if (cpu.MAC.L) // See SPSHR().
            {
                if (d.k != m_now) {
                    f = 0;
                }
                d.k = m_now;
            }

            d.lo = (cpu.MAC.L + f) * (1.0 / 4294967296.0);
            d.hi = HiFromLo(d.v, d.lo);
        }

        if (op == SPO_STS_MACH) {
            S[n] = d;
        } else {
            Store32(cpu, c, R[n] - 4, d);
        }
    } break;

    case SPO_STS_MACL:
    case SPO_STSL_MACL: {
        Reg d;

        d.v = cpu.MAC.L;
        d.lo = d.hi = 0;
        d.k = ((uint32)c.mac_v == cpu.MAC.L) ? c.mac_k : 0;

        if (d.k) {
            d.lo = c.mac_f;
            d.hi = HiFromLo(d.v, d.lo);
        }

        if (op == SPO_STS_MACL) {
            S[n] = d;
        } else {
            Store32(cpu, c, R[n] - 4, d);
        }
    } break;

    case SPO_LDS_MACH:
    case SPO_LDSL_MACH: {
        Reg s;

        if (op == SPO_LDS_MACH) {
            SPSYNC(n)
            s = S[n];
        } else {
            Load32(cpu, c, R[n], s);

            if (!s.k) {
                s.v = Peek<uint32>(cpu, R[n]);
            }
        }

        // Restoring MACH and MACL in either order gives back what they had.
        if (!c.mac_k || (uint32)c.mac_v != cpu.MAC.L) {
            c.mac_f = 0;
        }

        c.mac_v = ((uint64)s.v << 32) | cpu.MAC.L;
        if (!c.mac_k) {
            c.mac_k = m_now;
        }
    } break;

    case SPO_LDS_MACL:
    case SPO_LDSL_MACL: {
        Reg s;

        if (op == SPO_LDS_MACL) {
            SPSYNC(n)
            s = S[n];
        } else {
            Load32(cpu, c, R[n], s);

            if (!s.k) {
                s.v = Peek<uint32>(cpu, R[n]);
            }
        }

        c.mac_v = ((uint64)cpu.MAC.H << 32) | s.v;
        c.mac_f = s.k ? Num(s) : 0;
        c.mac_k = s.k ? s.k : m_now;
    } break;
    }
#undef SPSYNC
#undef SPHI
}

template <uint8 op>
void VertexTracker::FollowOp(SH2 &cpu, Cpu &c, const uint16 instr) {
    Follow(cpu, c, instr, op);

    if constexpr (op >= SPO_ST8_AT_N && op <= SPO_ST32_GBR) {
        return; // No register changes (a correction voided by SPSYNC may keep its bit).
    }

    // No operation changes other registers
    const unsigned n = (instr >> 8) & 0xF;
    const unsigned m = (instr >> 4) & 0xF;
    c.known = (c.known & ~((1u << n) | (1u << m) | 1u)) | (uint32{c.R[n].k != 0} << n) | (uint32{c.R[m].k != 0} << m) |
              uint32{c.R[0].k != 0};
}

const std::array<VertexTracker::FollowOpFn, VertexTracker::kOpCount> VertexTracker::s_followOps =
    []<size_t... ops>(std::index_sequence<ops...>) {
        return std::array<FollowOpFn, kOpCount>{&VertexTracker::FollowOp<static_cast<uint8>(ops)>...};
    }(std::make_index_sequence<kOpCount>{});

std::unique_ptr<VertexTracker> VertexTracker::Create() {
    std::unique_ptr<VertexTracker> tracker{new (std::nothrow) VertexTracker()};

    if (!tracker || !tracker->m_mem) {
        return nullptr;
    }

    return tracker;
}

VertexTracker::VertexTracker() {
    static_assert(kOpCount == SPO_COUNT);

    for (uint32 i = 0; i < m_opTable.size(); i++) {
        const uint16 instr = static_cast<uint16>(i);
        if (const uint8 op = Decode(instr); op != SPO_NONE) {
            const uint32 operands = Operands(op, instr);
            m_opTable[i] = (uint32{op} << kOpShift) | (operands != 0 ? operands : kOpAlways);
        }
    }

    // Zeroed, and the operating system gives the memory only for the parts that are used.
    m_mem.reset(static_cast<Entry *>(std::calloc(3 * kBankEntries, sizeof(Entry))));

    if (!m_mem) {
        return;
    }

    m_map[0x02] = m_mem.get();
    for (uint32 i = 0x60; i < 0x80; i++) {
        m_map[i] = m_mem.get() + kBankEntries;
    }
    m_vram = m_mem.get() + 2 * kBankEntries;
    m_map[0x5C] = m_vram;
}

void VertexTracker::DMACopy(uint32 src, uint32 dst, uint32 size) {
    for (; size > 4; size -= 4, src += 4, dst += 4) {
        DMACopy(src, dst, 4);
    }

    if (size == 4) { // The CPU leaves the low bits out.
        src &= ~3u;
        dst &= ~3u;
    }

    Entry *const db = m_map[(dst >> 20) & 0x7F];

    if (!db) {
        return;
    }

    const Entry *const sb = m_map[(src >> 20) & 0x7F];
    Entry *const d = &db[(dst & 0xFFFFF) >> 1];
    const Entry *const s = sb ? &sb[(src & 0xFFFFF) >> 1] : nullptr;

    if (size == 1 || !s || ((src | dst) & 1)) {
        DMAClear(dst, size);
    } else {
        d[0] = s[0];
        if (size == 4) {
            d[1] = s[1];
        }

        if (db == m_vram && (d[0].k || (size == 4 && d[1].k))) {
            VertexWrite();
        }
    }
}

void VertexTracker::DMAClear(uint32 dst, uint32 size) {
    Entry *const db = m_map[(dst >> 20) & 0x7F];

    if (!db) {
        return;
    }

    Entry *const d = &db[(dst & (size == 4 ? 0xFFFFC : 0xFFFFF)) >> 1];

    d[0].k = 0;
    if (size == 4) {
        d[1].k = 0;
    }
}

void VertexTracker::SCUDMAUnit(uint32 src, uint32 srcInc, uint32 bufPos, uint32 dst, uint32 size) {
    const uint32 read = src & ~3u;

    if (bufPos >= size) {
        DMACopy(read + bufPos - size, dst, size);
    } else if (size == 4 && bufPos == 2) {
        const uint32 readBefore = (src - srcInc) & 0x7FF'FFFC;

        DMACopy(readBefore + 2, dst, 2);
        DMACopy(read, dst + 2, 2);
    } else {
        DMAClear(dst, size);
    }
}

void VertexTracker::Fractions(uint32 vramWordAddress, std::span<const uint16> words, std::span<sint16> out) const {
    for (size_t i = 0; i < words.size(); i++) {
        const Entry &a = m_vram[(vramWordAddress + i) & 0x3FFFF];

        if (a.k && a.v == words[i] && std::fabs(a.f) < kFractionMaxPixels) {
            out[i] = static_cast<sint16>(std::floor(a.f * kFractionOne));
        } else {
            out[i] = kFractionUnknown;
        }
    }
}

void VertexTracker::DrawStart() {
    // Many games let the VDP1 draw the same thing again until they're done with the next frame.
    if (!m_frame.any) {
        return;
    }

    if (!m_frame.burst) {
        NewFrame();
    }

    m_frame.burst = (m_frame.last - m_frame.first) < (m_ops - m_frame.start) / 4;
    m_frame.any = false;
    m_frame.start = m_ops;
}

void VertexTracker::LogCommand(uint32 cmdAddress, std::span<const uint8> vram) {
    if (m_log == nullptr) {
        return;
    }

    std::array<uint16, 16> words;
    for (uint32 i = 0; i < words.size(); i++) {
        words[i] = util::ReadBE<uint16>(&vram[(cmdAddress + i * sizeof(uint16)) & 0x7FFFE]);
    }

    if (const uint32 type = words[0] & 0xF; type < 2 || type > 7) {
        return;
    }
    struct Record {
        uint32 frame, address;
        uint16 words[16];
        sint16 fractions[8];
    } r{};

    static_assert(sizeof(r) == 56);

    const uint32 count = ((words[0] & 0xF) == 6) ? 4 : 8;

    r.frame = m_logFrame;
    r.address = cmdAddress;
    std::memcpy(r.words, words.data(), sizeof(r.words));
    std::fill_n(r.fractions, 8, kFractionUnknown);
    Fractions((cmdAddress >> 1) + 6, std::span(words).subspan(6, count), r.fractions);

    m_cornersTotal += count;
    m_cornersKnown += count - std::count(r.fractions, r.fractions + count, kFractionUnknown);
    std::fwrite(&r, sizeof(r), 1, m_log);
}

} // namespace ymir::sh2
