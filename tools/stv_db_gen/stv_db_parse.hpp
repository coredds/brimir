// Brimir - stv_db_gen: parser of MAME's stv.cpp
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// Reads the ROM_START blocks and the GAME/GAMEL lines of MAME's ST-V driver (vendor/mame/stv.cpp). Only the "cart" and
// "eeprom" regions are kept; other regions and DISK_REGIONs are skipped. Comments and preprocessor lines (so the
// STV_BIOS definition) are skipped outside string literals. A construct the parser does not know is a SourceError
// naming the set and the stv.cpp line, never a silently wrong map.

#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace brimir::stvgen {

class SourceError : public std::runtime_error {
public:
    // what(): "stv.cpp:<line>: <set>: <what>" (no "<set>: " when set is empty)
    SourceError(std::string_view set, int line, std::string_view what);
};

enum class RomMacro : uint8_t { Load, Load16Byte, Load16WordSwap, Reload, ReloadPlain };

struct RomLine {
    std::string file;
    uint32_t offset = 0, size = 0, crc32 = 0;
    RomMacro macro = RomMacro::Load;
    int line = 0;
};

struct RomSet {
    std::string name;
    int line = 0;
    bool hasCart = false;
    uint8_t cartFill = 0x00;         // ERASEFF -> 0xFF, ERASE00 or no flag -> 0x00
    std::vector<RomLine> cart;       // NO_DUMP skipped; reloads carry the previous file and CRC
    std::optional<RomLine> eeprom;
    std::optional<uint32_t> key5881; // ROM_PARAMETER( ":315_5881:key", "hex" )
};

struct GameLine {
    int year = 0;
    std::string name, parent, machine, input, stateClass, init, rotation, company, description; // parent "0": none
    std::vector<std::string> flags;                                                           // MACHINE_* tokens; "0" gives none
    bool gamel = false;
    int line = 0;
};

struct Driver {
    std::vector<RomSet> romSets;
    std::vector<GameLine> games;
};

// Throws SourceError.
Driver ParseDriver(std::string_view source);

} // namespace brimir::stvgen
