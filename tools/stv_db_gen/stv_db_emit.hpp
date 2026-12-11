// Brimir - stv_db_gen: the C++ text of the generated ST-V game table
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// The text of src/bridge/stv/stv_game_db_generated.cpp: per set its regions and ROM list, then one GameInfo table
// with a designated initialiser for every field. Deterministic, LF line endings only.

#pragma once

#include "stv_db_table.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace brimir::stvgen {

std::string EmitGeneratedSource(const std::vector<GenGame> &games, std::string_view mameCommit);

} // namespace brimir::stvgen
