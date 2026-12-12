// Brimir - stv_db_gen: the hand table and the mapping of MAME's stv.cpp to Brimir's ST-V game table
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// The game-specific decisions live in stv_db_table.cpp's hand table only: machine types, input sets, state classes,
// driver inits, rotations and the exceptions list. A GAME line naming something the table does not list is a
// SourceError naming the set and the stv.cpp line, never a guessed mapping. Strings are the C++ enumerator names of
// src/bridge/stv/stv_game_db.hpp.

#pragma once

#include "stv_db_parse.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace brimir::stvgen {

struct GenRom {
    std::string file;
    uint32_t offset = 0, size = 0, crc32 = 0;
    std::string load; // "WordSwap" | "Byte16" | "Plain" | "Reload"
};

struct GenGame {
    std::string shortName, title, parent; // parent empty: none
    std::vector<std::string> regions;     // Region enumerator names
    bool regionsGuessed = false;          // none in the description (nor the parent's): Japan
    std::string controls = "ThreeButtons", chip = "None", scramble = "None";
    uint32_t cryptKey = 0;
    uint16_t rotation = 0;
    std::vector<GenRom> roms;
    std::string eepromFile;
    uint32_t eepromCrc = 0;
    std::string eepromLoad = "Plain";
    bool mameNotWorking = false;
    std::string missingHardware; // empty: no notice
    uint8_t gapFill = 0;
    std::string refusal; // empty: loads
    bool tested = false; // on the hand table's tested list: no untested notice
};

// The regions of the last parenthesised group of the description whose first word is made of the letters JUETAKBL only,
// in the letters' order; empty when no group names any.
std::vector<std::string> RegionsFromDescription(std::string_view description);

// Every game but the BIOS root, in GAME-line order, the hand table's tested list marked. Throws SourceError.
std::vector<GenGame> MapDriver(const Driver &driver);

// The same with `tested` as the tested list. A listed set that is not a game of the driver, or that is refused, is a
// SourceError.
std::vector<GenGame> MapDriver(const Driver &driver, std::span<const std::string_view> tested);

} // namespace brimir::stvgen
