// Brimir - stv_db_gen: writes (or checks) src/bridge/stv/stv_game_db_generated.cpp from MAME's stv.cpp
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
//   brimir_stv_db_gen --input <stv.cpp> --commit-file <COMMIT> --output <file> [--check]
//
// Exit 0: written (only when its text changed), or with --check up to date (after CRLF -> LF normalisation of the
// file); 1: --check and out of date; 2: usage, an unreadable file or a SourceError.

#include "stv_db_emit.hpp"
#include "stv_db_parse.hpp"
#include "stv_db_table.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace brimir::stvgen;

namespace {

constexpr const char *kUsage =
    "usage: brimir_stv_db_gen --input <stv.cpp> --commit-file <COMMIT> --output <file> [--check]\n";

std::optional<std::string> ReadFile(const std::string &path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    return std::string{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::string WithoutCR(std::string text) {
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
}

std::string Trimmed(std::string_view text) {
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const size_t last = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(first, last - first + 1));
}

} // namespace

int main(int argc, char **argv) {
    std::string input, commitFile, output;
    bool check = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--check") {
            check = true;
        } else if ((arg == "--input" || arg == "--commit-file" || arg == "--output") && i + 1 < argc) {
            (arg == "--input" ? input : arg == "--commit-file" ? commitFile : output) = argv[++i];
        } else {
            std::fprintf(stderr, "stv_db_gen: unknown argument %s\n%s", argv[i], kUsage);
            return 2;
        }
    }
    if (input.empty() || commitFile.empty() || output.empty()) {
        std::fputs(kUsage, stderr);
        return 2;
    }

    const std::optional<std::string> source = ReadFile(input);
    if (!source) {
        std::fprintf(stderr, "stv_db_gen: cannot read %s\n", input.c_str());
        return 2;
    }
    const std::optional<std::string> commitText = ReadFile(commitFile);
    if (!commitText) {
        std::fprintf(stderr, "stv_db_gen: cannot read %s\n", commitFile.c_str());
        return 2;
    }
    const std::string commit = Trimmed(*commitText);
    if (commit.size() < 7 || commit.find_first_not_of("0123456789abcdef") != std::string::npos) {
        std::fprintf(stderr, "stv_db_gen: %s does not hold a commit SHA\n", commitFile.c_str());
        return 2;
    }

    std::string text;
    size_t refused = 0, count = 0;
    try {
        const std::vector<GenGame> games = MapDriver(ParseDriver(*source));
        count = games.size();
        refused = static_cast<size_t>(
            std::count_if(games.begin(), games.end(), [](const GenGame &g) { return !g.refusal.empty(); }));
        text = EmitGeneratedSource(games, commit);
    } catch (const SourceError &e) {
        std::fprintf(stderr, "stv_db_gen: %s\n", e.what());
        return 2;
    }
    std::printf("stv_db_gen: %zu games (%zu refused) from %s at %s\n", count, refused, input.c_str(),
                commit.substr(0, 7).c_str());

    const std::optional<std::string> current = ReadFile(output);
    const bool upToDate = current && WithoutCR(*current) == text;
    if (check) {
        if (upToDate) return 0;
        std::fprintf(stderr, "%s is out of date; run: cmake --build build --target stv_db_generate\n", output.c_str());
        return 1;
    }
    if (current && *current == text) return 0;
    std::ofstream file(output, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.close();
    if (!file) {
        std::fprintf(stderr, "stv_db_gen: cannot write %s\n", output.c_str());
        return 2;
    }
    std::printf("stv_db_gen: wrote %s\n", output.c_str());
    return 0;
}
