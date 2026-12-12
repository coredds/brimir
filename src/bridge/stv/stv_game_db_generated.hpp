// Brimir - ST-V game database: the table generated from MAME's stv.cpp
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// stv_game_db_generated.cpp is written by tools/stv_db_gen from vendor/mame/stv.cpp (cmake --build build --target
// stv_db_generate); the ctest entry stv_db_generated_current fails when it is out of date.

#pragma once

#include "stv_game_db.hpp"

#include <span>

namespace brimir::stv::detail {

// Every set of the driver but the BIOS root, in GAME-line order; tested is true for the generator's kTestedSets only.
std::span<const GameInfo> GeneratedGames();

} // namespace brimir::stv::detail
