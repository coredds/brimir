#pragma once

// Anamorphic widescreen hacks: per-game patches that make a game draw a wider view into its normal frame, for a 16:9
// display. The codes are the Action Replay codes collected in "Saturn Widescreen Codes & Patches" on SegaXtreme
// (https://segaxtreme.net/threads/saturn-widescreen-codes-patches.34544/), made by Esppiral, paul_met and privateye.
// Games that only have patched game files there are not here: those files are copies of the games' own.
//
// A hack is matched by the disc header's product number (and, for one disc of a set, its device information). Its
// writes are re-applied every frame once the game has started (brimir/game_start_gate.hpp), as the Action Replay does:
// games load the patched code again (Sega Rally Championship's race code, for one). Hacks marked verified were run in
// Brimir and carry the value each write replaces: a write applies only over that value (or its own), so memory that is
// not the game's code (another revision, another program loaded there) is left alone, and turning the hack off puts the
// original back. The others are applied as published.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace brimir {

struct WidescreenWrite {
    uint32_t address;                // Saturn address in work RAM
    uint8_t size;                    // 1 or 2 bytes, Saturn (big-endian) byte order
    uint16_t value;                  // size 1: the low byte
    std::optional<uint16_t> original; // verified hacks: the value the game has there
};

// An Action Replay "D" code: the hack applies while the 16-bit word at `address` equals `value`. It gates every write
// of the hack, by choice: the safer reading of codes written for one list (Brimir's cheat engine, for codes users
// type, gates only the next sub-code). Every conditional hack in the table has one condition.
struct WidescreenCondition {
    uint32_t address;
    uint16_t value;
};

struct WidescreenHack {
    std::string_view product; // the disc header's product number, as published
    std::string_view disc;    // empty, or the header's device information of the disc it is for ("CD-1/2")
    std::string_view title;
    std::string_view region; // "Japan", "USA" or "Europe"
    bool verified;
    std::optional<WidescreenCondition> condition;
    std::span<const WidescreenWrite> writes;
};

// Uppercase, without anything but letters and digits, without a leading "MK" (headers say "MK-81207", lists "81207").
std::string NormalizeProductNumber(std::string_view productNumber);

// The hack for this disc, or nullptr.
const WidescreenHack *FindWidescreenHack(std::string_view productNumber, std::string_view deviceInfo);

std::span<const WidescreenHack> AllWidescreenHacks();

// Whether work RAM holds the game's code at a verified hack's writes (each the original or the hack's value); always
// true for an unverified hack, which has nothing to compare.
bool WidescreenHackMatches(const WidescreenHack &hack, std::span<const uint8_t, 0x100000> low,
                           std::span<const uint8_t, 0x100000> high);

// Writes the hack into work RAM (Low: 0x00200000, High: 0x06000000, 1 MiB each). A verified hack applies only where
// WidescreenHackMatches.
void ApplyWidescreenHack(const WidescreenHack &hack, std::span<uint8_t, 0x100000> low,
                         std::span<uint8_t, 0x100000> high);

// Puts the originals back when all of a verified hack's writes are in place; unverified writes stay until the game
// reloads that memory.
void RevertWidescreenHack(const WidescreenHack &hack, std::span<uint8_t, 0x100000> low,
                          std::span<uint8_t, 0x100000> high);

} // namespace brimir
