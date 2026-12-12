// Brimir - ST-V content detection implementation
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "stv_detect.hpp"

#include "stv_path.hpp"
#include "stv_zip.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <memory>
#include <set>

namespace brimir::stv {

namespace {

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

struct SetFile {
    const char *file;
    uint32_t crc32;
};

// The distinct files of the set: a repeated file (ROM_RELOAD) is the same zip entry; MAME needs the default EEPROM
// image as much as the ROMs
std::vector<SetFile> SetFiles(const GameInfo &game) {
    std::vector<SetFile> files;
    std::set<std::string> seen;
    for (const RomEntry &rom : game.roms) {
        if (seen.insert(Lower(rom.file)).second) files.push_back({rom.file, rom.crc32});
    }
    if (game.eeprom.file != nullptr && seen.insert(Lower(game.eeprom.file)).second) {
        files.push_back({game.eeprom.file, game.eeprom.crc32});
    }
    return files;
}

bool Lists(const std::vector<SetFile> &files, const SetFile &file) {
    return std::any_of(files.begin(), files.end(), [&](const SetFile &f) {
        return f.crc32 == file.crc32 && Lower(f.file) == Lower(file.file);
    });
}

bool HasWithCrc(const ZipReader &zip, const SetFile &file) {
    const auto crc = zip.EntryCRC(file.file);
    return crc && *crc == file.crc32;
}

struct Match {
    size_t total = 0;   // distinct files of the set
    size_t present = 0; // of those, in the zip by name, or in the parent's zip by name and CRC-32
    size_t inZip = 0;   // of those, in the zip by name and CRC-32
    std::vector<std::string> missing; // absent, or with a different CRC-32, in both the zip and the parent's zip
    std::filesystem::path parentZip;  // the parent's zip, when it supplied files
};

// The parents' zips beside the zip, each opened at most once per detection; nullptr when absent or unreadable
class ParentZips {
public:
    explicit ParentZips(std::filesystem::path folder) : m_folder(std::move(folder)) {}

    const ZipReader *Open(const std::filesystem::path &path) {
        auto it = m_zips.find(path);
        if (it == m_zips.end()) {
            std::unique_ptr<ZipReader> zip;
            std::error_code ec;
            if (std::filesystem::is_regular_file(path, ec)) {
                zip = std::make_unique<ZipReader>(path);
                if (!zip->IsOpen()) zip.reset();
            }
            it = m_zips.emplace(path, std::move(zip)).first;
        }
        return it->second.get();
    }

    std::filesystem::path PathOf(const char *parent) const {
        return m_folder / (std::string(parent) + ".zip"); // set names are ASCII
    }

private:
    std::filesystem::path m_folder;
    std::map<std::filesystem::path, std::unique_ptr<ZipReader>> m_zips;
};

Match MatchGame(const GameInfo &game, const ZipReader &zip, bool named, ParentZips &parents) {
    Match match;
    const std::vector<SetFile> files = SetFiles(game);
    match.total = files.size();

    std::vector<SetFile> notInZip; // absent from the zip or there with another CRC-32
    for (const SetFile &file : files) {
        if (zip.HasEntry(file.file)) match.present++;
        if (HasWithCrc(zip, file)) {
            match.inZip++;
        } else {
            notInZip.push_back(file);
        }
    }

    // A split clone: its shared files may be in the parent's zip. Only for a zip named after the clone or holding a
    // file of the clone's own, so that a zip of another set never takes files from a parent's zip.
    const ZipReader *parentZip = nullptr;
    std::filesystem::path parentPath;
    if (!notInZip.empty() && game.parent != nullptr) {
        bool consult = named;
        if (!consult) {
            const GameInfo *parent = FindGame(game.parent);
            const std::vector<SetFile> parentFiles = parent ? SetFiles(*parent) : std::vector<SetFile>{};
            consult = std::any_of(files.begin(), files.end(), [&](const SetFile &file) {
                return HasWithCrc(zip, file) && !Lists(parentFiles, file);
            });
        }
        if (consult) {
            parentPath = parents.PathOf(game.parent);
            parentZip = parents.Open(parentPath);
        }
    }

    for (const SetFile &file : notInZip) {
        if (parentZip != nullptr && HasWithCrc(*parentZip, file)) {
            if (!zip.HasEntry(file.file)) match.present++;
            match.parentZip = parentPath;
        } else {
            match.missing.emplace_back(file.file);
        }
    }
    return match;
}

} // namespace

bool IsDiscImageName(std::string_view entryName) {
    const size_t dot = entryName.rfind('.');
    if (dot == std::string_view::npos) return false;
    const std::string ext = Lower(std::string(entryName.substr(dot)));
    return ext == ".cue" || ext == ".ccd" || ext == ".mds" || ext == ".iso" || ext == ".img" || ext == ".chd";
}

DetectResult DetectSTVContent(const std::filesystem::path &path) {
    DetectResult result;

    if (Lower(PathToUtf8(path.extension())) != ".zip") return result;
    const ZipReader zip(path);
    if (!zip.IsOpen()) {
        result.kind = DetectKind::Unreadable;
        return result;
    }

    const std::string stem = Lower(PathToUtf8(path.stem()));
    ParentZips parents(path.parent_path());

    const std::vector<std::string> entries = zip.EntryNames();
    const bool holdsDisc = std::any_of(entries.begin(), entries.end(), IsDiscImageName);

    const GameInfo *full = nullptr;    // the complete set chosen so far
    const GameInfo *named = nullptr;   // the set the zip is named after
    const GameInfo *closest = nullptr; // the set with the most files present
    Match fullMatch, namedMatch, closestMatch;

    for (const GameInfo &game : AllGames()) {
        const bool isNamed = stem == game.shortName;
        Match match = MatchGame(game, zip, isNamed, parents);
        // A zip holding a disc sheet or image is a part of a set only through files of the set in the zip itself: a
        // Saturn disc zipped under a set's name (e.g. diehard.zip, or dnmtdeka.zip beside diehard.zip, whose files
        // would come from the parent's zip alone) is a disc zip
        if (holdsDisc && match.inZip == 0) continue;
        if (match.missing.empty()) {
            // The set the zip is named after, else the one with the most files; ties in database order
            const bool fullIsNamed = full != nullptr && stem == full->shortName;
            if (full == nullptr || (!fullIsNamed && (isNamed || match.total > fullMatch.total))) {
                full = &game;
                fullMatch = match;
            }
            continue;
        }
        if (isNamed) {
            named = &game;
            namedMatch = match;
        }
        if (match.present > closestMatch.present) {
            closest = &game;
            closestMatch = std::move(match);
        }
    }

    const auto settle = [&](DetectKind kind, const GameInfo *game, Match &match) {
        result.kind = game->refusal != nullptr ? DetectKind::Refused : kind;
        result.game = game;
        if (kind == DetectKind::Known) {
            result.parentZip = std::move(match.parentZip);
        } else {
            result.missing = std::move(match.missing);
        }
        return result;
    };

    if (full != nullptr) return settle(DetectKind::Known, full, fullMatch);

    // Not complete: the set the zip is named after, else the one it holds at least half of
    if (named != nullptr) return settle(DetectKind::Incomplete, named, namedMatch);
    if (closest != nullptr && closestMatch.present * 2 >= closestMatch.total) {
        return settle(DetectKind::Incomplete, closest, closestMatch);
    }

    result.kind = holdsDisc ? DetectKind::SaturnDiscZip : DetectKind::NotSTV;
    return result;
}

} // namespace brimir::stv
