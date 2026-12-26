// Brimir - The archive files ST-V ROM sets are read from
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "stv_archive.hpp"

#include "stv_7z.hpp"
#include "stv_path.hpp"
#include "stv_zip.hpp"

#include <algorithm>
#include <cctype>

namespace brimir::stv {

namespace {

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

} // namespace

std::string EntryBaseName(const std::string &name) {
    const auto slash = name.find_last_of("/\\");
    return (slash != std::string::npos) ? name.substr(slash + 1) : name;
}

std::string EntryKey(const std::string &name) {
    return Lower(EntryBaseName(name));
}

bool IsRomArchiveName(const std::filesystem::path &path) {
    const std::string extension = Lower(PathToUtf8(path.extension()));
    return extension == ".zip" || extension == ".7z";
}

std::unique_ptr<RomArchive> OpenRomArchive(const std::filesystem::path &path) {
    const std::string extension = Lower(PathToUtf8(path.extension()));
    if (extension == ".zip") return std::make_unique<ZipReader>(path);
    if (extension == ".7z") return std::make_unique<SevenZipReader>(path);
    return nullptr;
}

} // namespace brimir::stv
