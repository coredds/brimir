// Brimir - ST-V content detection
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// Recognizes ST-V ROM sets by the contents of an archive, never by name or extension alone.

#pragma once

#include "stv_game_db.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace brimir::stv {

enum class DetectKind {
    NotArchive,        // not a .zip or .7z file
    Unreadable,        // a .zip or .7z file the reader cannot parse (damaged, truncated, zip64, encrypted names, not an
                       // archive at all) or cannot open
    NotSTV,            // an archive that is neither (a part of) an ST-V set nor a Saturn disc
    SaturnDiscArchive, // an archive that is no ST-V set and holds a disc sheet or image (IsDiscImageName)
    Incomplete,        // an ST-V set with files missing or failing their CRC-32; game and missing are set
    Refused,           // a set on the exceptions list (GameInfo::refusal), complete or not; game is set
    Known,             // every ROM of one ST-V set is present, in the archive or its parent's archive; game is set
};

struct DetectResult {
    DetectKind kind = DetectKind::NotArchive;
    const GameInfo *game = nullptr;      // Known, Incomplete, Refused
    std::vector<std::string> missing;    // Incomplete: absent or wrong CRC-32 in both the archive and the parent's
    std::filesystem::path parentArchive; // Known: the parent's archive that supplied files; empty otherwise
};
// A disc sheet or image entry: .cue .ccd .mds .iso .img .chd, any case. Never .bin: 105 MAME ST-V ROM files end in
// .bin.
bool IsDiscImageName(std::string_view entryName);

// In order: the set the archive holds completely (the one the archive is named after, else the one with the most files,
// ties in database order), with a split clone's shared files taken from <folder>/<parent>.zip, or <parent>.7z when
// there is no such zip that can be read, when they match by name and CRC-32; else the set the archive is named after or
// the one it holds at least half of (Incomplete); else a Saturn disc archive; else NotSTV. A set with a refusal is
// Refused instead of Known or Incomplete. An archive holding a disc sheet or image is a candidate for a set only when
// it holds at least one of the set's files (name and CRC-32) itself: files found only in a parent's archive never make
// it an ST-V set.
DetectResult DetectSTVContent(const std::filesystem::path &path);

} // namespace brimir::stv
