#pragma once

// Brimir: emulator state the upstream save state omits or cannot restore exactly, so that a save state followed by a
// load continues exactly like the uninterrupted run (rewind, run-ahead and netplay need that). Kept apart from the
// upstream structs so their layout (and Brimir's codec of them) is unchanged. See src/core/BRIMIR_FORK.md.

#include <ymir/core/types.hpp>

#include <array>
#include <cstddef>

namespace ymir::savestate {

struct BrimirSaveState {
    // False in states from Brimir versions before this extension: the loader then keeps the upstream behaviour.
    bool valid;

    struct VDP {
        // TVMD the current display timings were derived from. A TVMD write takes effect at the next top border
        // (VDP::UpdateResolution), so it can differ from the register while a change is pending.
        uint16 appliedTVMD;
        bool TVMDDirty;
        // Derived by UpdateResolution from the field at the time, then kept until the next top border while the
        // field toggles at VBlank IN.
        uint32 VTimingField;
        uint16 VCounterSkip;
        // VDP1 infinite loop detection (VDP::VDP1ProcessCommand)
        uint32 vdp1LastJumpAddress;
        uint32 vdp1LoopCount;
        bool vdp1InInfiniteLoop;
        // VDP1 command table return address of a Call command
        uint32 vdp1ReturnAddress;
    } vdp;

    struct VDPRenderer {
        // VDP1 framebuffers of the other field in double-density interlace (the software renderer's altFBRAM; the
        // Vulkan renderer's alt slices). The frame shown after a load combines them with the loaded fields.
        alignas(16) std::array<std::array<uint8, 256 * 1024>, 2> altFBRAM;
        // The VDP1 draw framebuffer as drawn so far. A threaded software VDP1 draws into its own copy and copies it
        // into VDPState (the state's FBRAM) only at the end of the draw, swap or erase, so in the middle of a draw the
        // state's FBRAM lacks what was drawn; unthreaded (and the Vulkan renderer) it equals the state's FBRAM.
        alignas(16) std::array<uint8, 256 * 1024> vdp1DrawFB;
    } vdpRenderer;

    struct SCSP {
        // Number of DSP steps run per sample; maintained incrementally by MPRO writes, so it cannot be derived from
        // the program alone.
        uint8 dspProgramLength;
    } scsp;

    // From Brimir save-state version 7 on (version 6 states end before this member; `valid` is then false).
    struct SCSPSlots {
        bool valid;
        // Modulation inputs each slot reads from the sound stack in pipeline steps 2-2 and 2-3 and uses in step 3-2
        // (SCSP::SlotProcessStep*), possibly in a later sample; kept from the last read while MDL < 5.
        std::array<sint16, 32> modXSample;
        std::array<sint16, 32> modYSample;
    } scspSlots;

    // From version 7 on: the internal backup RAM (32 KiB of data bytes). Games write it while running (records,
    // saves); without it, a run-ahead frame's write survived the load and the game read it a frame early.
    struct BackupRAM {
        bool valid; // false when the system has no internal backup RAM image (or in older states)
        std::array<uint8, 32 * 1024> internal;
    } backupRAM;

    // From version 9 on (versions 7 and 8 end before this member): what the peripherals on the two controller ports
    // keep between reads, so a read in progress continues the same after a load. A peripheral of another type than
    // the saved one (the device was changed since) keeps its own state.
    struct Peripherals {
        bool valid;
        struct Port {
            uint8 type;      // peripheral::PeripheralType of the connected peripheral
            bool mode;       // 3D Control Pad analog mode, Mission Stick six-axis mode
            uint8 reportPos; // position in the TH/TR handshake (Saturn ID protocol)
            bool tl;         // TL line of the TH/TR handshake
            bool mouseReset; // Shuttle Mouse reset line
            bool gunReload;  // Virtua Gun reload latched at the external latch
            // Written and read by the bridge (CoreWrapper), not by the core: its input state for the port (RetroPad
            // buttons of the previous frame for the mode switch and throttle latch edges, the 3D Control Pad mode it
            // reports, the Mission Stick throttle latch).
            uint16 prevButtons;
            bool analogMode;
            bool throttleLatched;
            uint8 throttle;
        };
        std::array<Port, 2> ports;
    } peripherals;

    // From version 10 on (version 9 ends before this member): the Virtua Gun jitter of VDP::ExternalLatch (enabled
    // for Death Crimson), whose random numbers come from this xorshift32 state (never zero) and avoid repeating the
    // last value on each axis. A state without it (`valid` false) restarts the jitter from its seed (VDP::LoadState).
    struct VirtuaGun {
        bool valid;
        uint32 jitterState;
        uint32 lastJitterX;
        uint32 lastJitterY;
    } virtuaGun;

    // From version 11 on (version 10 ends before this member): the accuracy settings of the session that saved the
    // state, which are not emulation state (each session keeps its own). Written and read by the bridge
    // (CoreWrapper), not by the core; the bridge warns when a loaded state's settings differ from the session's (a
    // netplay peer or a state from another configuration may then run differently). `valid` is false in states
    // saved by the core alone.
    struct Settings {
        bool valid;
        bool sh2CacheEmulation; // active, whether from the option or the game database
        uint8 scspStepGranularity; // 0 .. 5
    } settings;

    // From version 12 on (in a version 11 payload these bytes are the struct's tail padding, cleared on load): the BIOS
    // settings the SMPC keeps (SMEM, written by SETSMEM: language, sound mode and the like; STE, false until they are
    // set), which the guest reads with INTBACK and the state lacked, so a state loaded into a session with other
    // settings (netplay, another machine) ran differently. Saved by SMPC::SaveBrimirState and applied by
    // SMPC::LoadBrimirState; the bridge (CoreWrapper) never writes a loaded state's settings to the frontend's settings
    // file.
    struct SMPCSettings {
        bool valid;
        std::array<uint8, 4> SMEM;
        bool STE;
    } smpcSettings;

    // From version 12 on too (it made the struct larger than version 11's, so a version 12 payload under a version 11
    // header is refused): the Shuttle Mouse movement per port. Each read of the mouse (INTBACK, or the first step of a
    // TH/TR handshake) takes the movement built up since the last one, so what is built up is input state that a
    // run-ahead frame or a netplay peer must see the same, and a handshake in progress reads the report it took.
    // `valid` is set by SMPC::SaveBrimirState; states before version 12 have none (no movement built up).
    struct Mouse {
        bool valid;
        struct Port {
            // Written and read by the bridge (CoreWrapper): the movement built up since the last read, in hundredths
            // of a count (libretro axes: right and down positive), bounded by brimir::kMouseMovementLimit.
            sint32 accumX;
            sint32 accumY;
            // Saved by the core (ShuttleMouse::SaveBrimirReport): the report the last read took (Saturn axes), which
            // the rest of a TH/TR handshake reads; buttons: bit 0 left, 1 right, 2 middle, 3 start.
            sint16 reportX;
            sint16 reportY;
            uint8 reportButtons;
        };
        std::array<Port, 2> ports;
    } mouse;

    // From version 13 on (version 12 ends before this member): written and read by the bridge (CoreWrapper), not by
    // the core. `valid` is false in states saved by the core alone and in older states.
    struct Bridge {
        bool valid;
        // Whether the BIOS had started the game (brimir/game_start_gate.hpp): cheats and widescreen hacks apply from
        // then on, so a state loaded during the BIOS boot must not let them write.
        bool gameStarted;
        // The session's Widescreen Hack option: a hack writes work RAM, so a state loaded into a session with the
        // other setting may run differently (warned about, like the settings above).
        bool widescreenHack;
    } bridge;

    // From version 14 on (version 13 ends before this member): state upstream Ymir keeps in SMPCSaveState, SH2SaveState
    // and SaveState (the 2026-12 sync: Ymir 87997587, fc419829), here because Brimir's codec stores those structs raw.
    // Written and read by the core. `valid` is false in older states, which load with the defaults Saturn::LoadState
    // gives.
    struct Timing {
        bool valid;
        bool intbackInOptimizedWindow; // SMPC: in the optimized INTBACK response window
        bool msh2StallPending;         // StallMSH2OnSSH2Start: stall the master SH-2 when the slave SH-2 is next signaled
        uint64 msh2StallCycles;        // ... and the cycles left of the stall
        std::array<uint64, 2> frtInputCaptureCount; // FRT input captures of the master and slave SH-2
    } timing;
};

// Bytes of the extension in a version 6 payload (before scspSlots), on every supported ABI.
inline constexpr size_t kBrimirSaveStateV6Size = 786480;

// Bytes of the extension in a version 7 or 8 payload (before peripherals), on every supported ABI.
inline constexpr size_t kBrimirSaveStateV8Size = 819376;

// Bytes of the extension in a version 9 payload (before virtuaGun), on every supported ABI.
inline constexpr size_t kBrimirSaveStateV9Size = 819392;

// Bytes of the extension in a version 10 payload (before settings), on every supported ABI.
inline constexpr size_t kBrimirSaveStateV10Size = 819408;

// Bytes of the extension in a version 11 payload (the whole version 11 struct; smpcSettings took its tail padding), on
// every supported ABI.
inline constexpr size_t kBrimirSaveStateV11Size = 819424;

// Bytes of the extension in a version 12 payload (before bridge), on every supported ABI.
inline constexpr size_t kBrimirSaveStateV12Size = 819456;

// Bytes of the extension in a version 13 payload (the whole version 13 struct; timing starts in its tail padding), on
// every supported ABI.
inline constexpr size_t kBrimirSaveStateV13Size = 819472;

} // namespace ymir::savestate
