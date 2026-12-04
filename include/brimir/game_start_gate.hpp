#pragma once

// When the BIOS has started the game on the disc, so that cheats and widescreen hacks may write work RAM.
//
// A real Action Replay runs its codes from a hook in the BIOS once the game is running, and it boots the disc without
// the BIOS's boot animation. Written from the first frame, codes land in the memory the animation is using (Sega Rally
// Championship's widescreen code overwrites the animation's data at 0x0601013C and the boot never finishes). The boot
// always runs in this order: BIOS ROM, the boot animation (High Work RAM at 0x06010000 and above, and below 0x06002000),
// IP.BIN's license screen (IP.BIN is loaded at 0x06002000), then the game's program. The gate opens at the first frame
// whose master SH-2 PC is in IP.BIN's code: by then the animation is over.
//
// The PC is sampled once per frame, at the end of the frame, so the gate depends only on emulated state; it is kept in
// save states. A soft reset replays the boot with the previous game still in RAM, so it re-arms the gate.

#include <cstdint>

namespace brimir {

class GameStartGate {
public:
    // Closed until a sample lands in IP.BIN's code: [0x06002000, 0x06002000 + ipSize), with ipSize (the disc header's
    // IP size) bounded to 4-32 KiB.
    void Arm(uint32_t ipSize);

    // Open from now on: content with no disc for the BIOS to boot (the BIOS menu alone, ST-V).
    void OpenAlways();

    // The master SH-2's PC at the end of a frame. Only opens the gate.
    void Sample(uint32_t masterPC);

    bool IsOpen() const {
        return m_open;
    }

    // The state a save state recorded; an armed gate stays armed.
    void Restore(bool open) {
        m_open = open;
    }

private:
    uint32_t m_ipEnd = 0;
    bool m_open = true;
};

// For save states that do not carry the gate (from versions before it): open when the PC is in IP.BIN's code, or when
// IP.BIN is in RAM and the PC is in the game's area (High Work RAM above IP.BIN, or Low Work RAM). The boot animation
// also runs in that area, so a state saved during the animation with an IP.BIN in RAM opens it too early: one saved
// after a soft reset (the previous IP.BIN still there), or late in the first boot (the BIOS loads IP.BIN while the
// animation still plays, about 70 frames before it ends on the US BIOS).
bool GameStartFallbackRule(uint32_t masterPC, uint32_t ipSize, bool ipBinInRam);

} // namespace brimir
