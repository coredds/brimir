// Brimir - ST-V content detection
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// Recognizes ST-V ROM sets by the contents of a zip, never by name or extension alone.

#pragma once

#include "stv_game_db.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace brimir::stv {

enum class DetectKind {
    NotZip,        // not a .zip file
    Unreadable,    // a .zip file the reader cannot parse (damaged, truncated, zip64, not a zip at all) or cannot open
    NotSTV,        // a zip that is neither (a part of) an ST-V set nor a Saturn disc
    SaturnDiscZip, // a zip that is no ST-V set and holds a disc sheet or image (IsDiscImageName)
    Incomplete,    // an ST-V set with files missing or failing their CRC-32; game and missing are set
    Refused,       // a set on the exceptions list (GameInfo::refusal), complete or not; game is set
    Known,         // every ROM of one ST-V set is present, in the zip or its parent's zip; game is set
};

struct DetectResult {
    DetectKind kind = DetectKind::NotZip;
    const GameInfo *game = nullptr;  // Known, Incomplete, Refused
    std::vector<std::string> missing; // Incomplete: absent or wrong CRC-32 in both the zip and the parent zip
    std::filesystem::path parentZip; // Known: the parent's zip that supplied files; empty otherwise
};

// A disc sheet or image entry: .cue .ccd .mds .iso .img .chd, any case. Never .bin: 105 MAME ST-V ROM files end in
// .bin.
bool IsDiscImageName(std::string_view entryName);

// In order: the set the zip holds completely (the one the zip is named after, else the one with the most files, ties
// in database order), with a split clone's shared files taken from <folder>/<parent>.zip when they match by name and
// CRC-32; else the set the zip is named after or the one it holds at least half of (Incomplete); else a Saturn disc
// zip; else NotSTV. A set with a refusal is Refused instead of Known or Incomplete. A zip holding a disc sheet or image
// is a candidate for a set only when it holds at least one of the set's files (name and CRC-32) itself: files found
// only in a parent's zip never make it an ST-V set.
DetectResult DetectSTVContent(const std::filesystem::path &path);

} // namespace brimir::stv
