#pragma once

// Brimir: follows both SH-2s and the DMA controllers, and keeps what the games' calculations round away from the VDP1
// vertices (see vertex_tracker.cpp, which has the origin and licence of this code). Emulated state is only read.

#include <ymir/core/types.hpp>

#include <ymir/util/inline.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <span>


namespace ymir::sh2 {

class SH2;

namespace vertex_tracker {

    // 16 bits of memory
    struct Entry {
        float f;
        uint16 v;
        uint16 k; // Stamp of the correction (which can be 0), or 0 if there isn't one
    };

    struct Reg {
        uint32 v;
        float lo;
        float hi;
        uint32 k; // As above

        // Field by field: they were usually written that way just before, and a 16-byte read of four 4-byte writes has
        // to wait for them to reach the cache.
        Reg() = default;
        Reg(const Reg &o)
            : v(o.v)
            , lo(o.lo)
            , hi(o.hi)
            , k(o.k) {}
        Reg &operator=(const Reg &o) {
            v = o.v;
            lo = o.lo;
            hi = o.hi;
            k = o.k;
            return *this;
        }
    };

    struct Cpu {
        Reg R[16];
        uint32 known; // Registers (by bit) that may have a correction: a clear bit means that R[].k is 0

        uint64 mac_v;
        double mac_f; // In units of bit 0
        uint32 mac_k; // As above

        Reg DVSR;
        Reg DVDNTH;
        Reg DVDNTL; // ...and the quotient

        // Division with DIV1, one bit of the quotient at a time; see SoftDivide()
        struct {
            bool active; // DIV0S or DIV0U was executed
            bool is_signed;
            bool pair;    // Dividend is in two registers, the lower half (and the quotient) in Rq
            uint8 q;      // Rq
            uint32 steps; // Number of DIV1 so far
            uint32 pc;    // ...and where the last was
            Reg hi;       // Upper half of the dividend, or all of it
            Reg lo;
            Reg divisor;
        } div;

        Entry cda[4096 / 2]; // Cache data array, when used as RAM
    };

} // namespace vertex_tracker

/// @brief Recovers the fractions of the VDP1 vertex coordinates that games round away.
///
/// One per emulator instance, on the emulation thread, and only while the feature is on (12 MiB). It is not part of
/// the save states: what it knows about a value holds only as long as that value is still there.
class VertexTracker {
public:
    /// @brief The unit of the fractions: 1/4096 of a VDP1 pixel.
    static constexpr sint32 kFractionOne = 4096;
    /// @brief The fraction of a coordinate that isn't known.
    static constexpr sint16 kFractionUnknown = -0x8000;
    /// @brief Fractions reach up to (not including) this many pixels in either direction. They can be larger than what
    /// rounding alone takes away, since they include what the errors made earlier in the calculation add up to: when
    /// the coordinates before projection are whole numbers of coarse units, one unit can be several pixels close to the
    /// camera.
    static constexpr sint32 kFractionMaxPixels = 7;

    /// @brief Creates a tracker that knows nothing yet.
    /// @return the tracker, or `nullptr` when there's not enough memory
    static std::unique_ptr<VertexTracker> Create();

    VertexTracker(const VertexTracker &) = delete;
    VertexTracker &operator=(const VertexTracker &) = delete;

    /// @brief Follows an instruction. Call right before the CPU executes it.
    /// @param[in] master whether `cpu` is the master SH-2
    FORCE_INLINE void FollowInstruction(SH2 &cpu, bool master, uint16 instr) {
        ++m_ops;
        Cpu &c = m_cpus[master ? 0 : 1];
        // Most instructions have no operand with a correction; those that only pass corrections on leave none then
        if (const uint32 op = m_opTable[instr]; op & (c.known | kOpAlways)) {
            (this->*s_followOps[op >> kOpShift])(cpu, c, instr);
        }
    }


    /// @brief Follows one unit (1, 2, 4 or 16 bytes) copied by a DMA controller.
    NO_INLINE void DMACopy(uint32 src, uint32 dst, uint32 size);
    /// @brief Follows one unit (1, 2 or 4 bytes) written by a DMA controller from somewhere that isn't followed.
    NO_INLINE void DMAClear(uint32 dst, uint32 size);
    /// @brief Follows one unit (1, 2 or 4 bytes) the SCU has just written.
    /// @param[in] src the address of the longword read last
    /// @param[in] srcInc what the source address was increased by before that read
    /// @param[in] bufPos the byte in that longword behind the last one written
    NO_INLINE void SCUDMAUnit(uint32 src, uint32 srcInc, uint32 bufPos, uint32 dst, uint32 size);

    /// @brief The VDP1 starts drawing.
    NO_INLINE void DrawStart();

    /// @brief Looks up what coordinates in VDP1 VRAM lack.
    /// @param[in] vramWordAddress the first one's address in VDP1 VRAM, in 16-bit words
    /// @param[in] words what's in VRAM there now
    /// @param[out] out the fractions, one per word, each to be added to the integer; `kFractionUnknown` if not known
    void Fractions(uint32 vramWordAddress, std::span<const uint16> words, std::span<sint16> out) const;

    /// @brief Makes a coordinate in VDP1 VRAM known, as long as VRAM holds `value` there.
    void SetFractionForTesting(uint32 vramWordAddress, uint16 value, sint16 fraction) {
        m_vram[vramWordAddress & 0x3FFFF] = {static_cast<float>(fraction) / kFractionOne, value,
                                             static_cast<uint16>(fraction != kFractionUnknown ? m_now : 0)};
    }

    // -------------------------------------------------------------------------
    // Corner log (brimir_bench --corner-log)

    /// @brief Logs the corners of every polygon, distorted sprite, polyline and line drawn from now on, or stops.
    /// @param[in] file gets a 56-byte record per command: frame, address, 16 command words, 8 fractions
    void SetCornerLog(std::FILE *file) {
        m_log = file;
    }


    /// @brief Sets the frame number of the records.
    void SetLogFrame(uint32 frame) {
        m_logFrame = frame;
    }

    /// @brief The VDP1 runs the command at `cmdAddress`.
    NO_INLINE void LogCommand(uint32 cmdAddress, std::span<const uint8> vram);

    /// @brief The number of coordinates logged so far.
    uint64 GetLoggedCorners() const {
        return m_cornersTotal;
    }

    /// @brief How many of the logged coordinates had a known fraction.
    uint64 GetLoggedKnownCorners() const {
        return m_cornersKnown;
    }

private:
    using Entry = vertex_tracker::Entry;
    using Reg = vertex_tracker::Reg;
    using Cpu = vertex_tracker::Cpu;

    static constexpr size_t kBankEntries = 1024 * 1024 / 2;
    static constexpr uint32 kOpAlways = 1u << 16;
    static constexpr uint32 kOpShift = 24;

    struct Free {
        void operator()(void *p) const {
            std::free(p);
        }
    };

    std::unique_ptr<Entry[], Free> m_mem; // Low work RAM, high work RAM, VDP1 VRAM (and framebuffer)
    std::array<Entry *, 128> m_map{};     // By bits 20 through 26 of the address
    Entry *m_vram = nullptr;              // The part of m_mem that's VDP1 VRAM; it's the last
    uint32 m_now = 1;                     // Stamp of the current frame, 1 through 65535
    uint64 m_ops = 0;                     // Counts instructions, as a measure of time

    // Where one frame's calculations end and the next one's begin. It has to be where the game has that, or else some
    // polygons would be calculated with the correction of, say, a matrix, and others without, and come apart.
    //
    // Some games write each command to VDP1 VRAM when they've calculated it, and are done when the VDP1 is to start
    // drawing. Others put everything together elsewhere, copy it to VRAM all at once, and may be well into the next
    // frame by the time the VDP1 starts. How long the writing of vertices took the last time tells which it is.
    struct {
        bool burst;         // All at once: a frame ends when the first vertex is written; else when the VDP1 starts
        bool any;           // A vertex has been written since the VDP1 last started
        uint64 start;       // When the VDP1 last started (to draw something new)
        uint64 first, last; // When the first and last vertices since then were written
    } m_frame{};

    std::array<Cpu, 2> m_cpus{};              // Master, slave
    // By instruction: what Follow() has to do (from bit kOpShift), and when: if one of the registers in bits 0 to 15 is
    // in Cpu::known, or always (kOpAlways). 0 for nothing
    std::array<uint32, 0x10000> m_opTable{};

    std::FILE *m_log = nullptr;
    uint32 m_logFrame = 0;
    uint64 m_cornersTotal = 0;
    uint64 m_cornersKnown = 0;

    VertexTracker();

    // A function per operation, so that each one saves only the registers it uses
    static constexpr size_t kOpCount = 78;
    using FollowOpFn = void (VertexTracker::*)(SH2 &cpu, Cpu &c, uint16 instr);
    static const std::array<FollowOpFn, kOpCount> s_followOps;

    template <uint8 op>
    void FollowOp(SH2 &cpu, Cpu &c, uint16 instr);
    void Follow(SH2 &cpu, Cpu &c, uint16 instr, uint8 op);

    uint32 PickOld(Reg &a, Reg &b);
    uint32 Pick(Reg &a, Reg &b);
    float FreshNum(const Reg &a);
    float Top(const Reg &a, uint32 &k);
    Entry *EntryAt(Cpu &c, uint32 A);
    template <typename T>
    static T Peek(SH2 &cpu, uint32 A);
    void Divide(Cpu &c, sint64 dividend, double dividend_f);
    bool SoftDivide(Cpu &c, Reg &r);
    void OnChipWrite(SH2 &cpu, Cpu &c, uint32 A, const Reg &r);
    void NewFrame();
    void VertexWrite();
    void Store32(SH2 &cpu, Cpu &c, uint32 A, const Reg &r);
    void Store16(Cpu &c, uint32 A, const Reg &r);
    void Store8(Cpu &c, uint32 A);
    void Load32(SH2 &cpu, Cpu &c, uint32 A, Reg &r);
    void Load16(Cpu &c, uint32 A, Reg &r);
    void Accumulate(Cpu &c, uint64 mac, uint32 k, double f);
};

} // namespace ymir::sh2
