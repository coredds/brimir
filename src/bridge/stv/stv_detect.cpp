// Brimir - ST-V content detection implementation
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "stv_detect.hpp"

#include "stv_archive.hpp"
#include "stv_path.hpp"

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

// The distinct files of the set: a repeated file (ROM_RELOAD) is the same archive entry; MAME needs the default EEPROM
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

bool HasWithCrc(const RomArchive &archive, const SetFile &file) {
    const auto crc = archive.EntryCRC(file.file);
    return crc && *crc == file.crc32;
}

struct Match {
    size_t total = 0;     // distinct files of the set
    size_t present = 0;   // of those, in the archive by name, or in the parent's archive by name and CRC-32
    size_t inArchive = 0; // of those, in the archive by name and CRC-32
    std::vector<std::string> missing; // absent, or with a different CRC-32, in both the archive and the parent's
    std::filesystem::path parentArchive; // the parent's archive, when it supplied files
};

// The parents' archives beside the archive, each looked for at most once per detection
class ParentArchives {
public:
    struct Parent {
        std::filesystem::path path;
        std::unique_ptr<RomArchive> archive; // nullptr when there is none that can be read
    };

    explicit ParentArchives(std::filesystem::path folder) : m_folder(std::move(folder)) {}

    // <parent>.zip, else <parent>.7z
    const Parent &Find(const char *parent) {
        const auto [it, added] = m_parents.try_emplace(parent);
        if (added) {
            for (const char *extension : {".zip", ".7z"}) {
                const std::filesystem::path path = m_folder / (std::string(parent) + extension); // set names are ASCII
                std::error_code ec;
                if (!std::filesystem::is_regular_file(path, ec)) continue;
                std::unique_ptr<RomArchive> archive = OpenRomArchive(path);
                if (archive != nullptr && archive->IsOpen()) {
                    it->second = {path, std::move(archive)};
                    break;
                }
            }
        }
        return it->second;
    }

private:
    std::filesystem::path m_folder;
    std::map<std::string, Parent> m_parents;
};

Match MatchGame(const GameInfo &game, const RomArchive &archive, bool named, ParentArchives &parents) {
    Match match;
    const std::vector<SetFile> files = SetFiles(game);
    match.total = files.size();

    std::vector<SetFile> notInArchive; // absent from the archive or there with another CRC-32
    for (const SetFile &file : files) {
        if (archive.HasEntry(file.file)) match.present++;
        if (HasWithCrc(archive, file)) {
            match.inArchive++;
        } else {
            notInArchive.push_back(file);
        }
    }

    // A split clone: its shared files may be in the parent's archive. Only for an archive named after the clone or
    // holding a file of the clone's own, so that an archive of another set never takes files from a parent's archive.
    const ParentArchives::Parent *parent = nullptr;
    if (!notInArchive.empty() && game.parent != nullptr) {
        bool consult = named;
        if (!consult) {
            const GameInfo *parentGame = FindGame(game.parent);
            const std::vector<SetFile> parentFiles = parentGame ? SetFiles(*parentGame) : std::vector<SetFile>{};
            consult = std::any_of(files.begin(), files.end(), [&](const SetFile &file) {
                return HasWithCrc(archive, file) && !Lists(parentFiles, file);
            });
        }
        if (consult) {
            parent = &parents.Find(game.parent);
        }
    }

    for (const SetFile &file : notInArchive) {
        if (parent != nullptr && parent->archive != nullptr && HasWithCrc(*parent->archive, file)) {
            if (!archive.HasEntry(file.file)) match.present++;
            match.parentArchive = parent->path;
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

    const std::unique_ptr<RomArchive> opened = OpenRomArchive(path);
    if (opened == nullptr) return result;
    const RomArchive &archive = *opened;
    if (!archive.IsOpen()) {
        result.kind = DetectKind::Unreadable;
        return result;
    }

    const std::string stem = Lower(PathToUtf8(path.stem()));
    ParentArchives parents(path.parent_path());

    const std::vector<std::string> entries = archive.EntryNames();
    const bool holdsDisc = std::any_of(entries.begin(), entries.end(), IsDiscImageName);

    const GameInfo *full = nullptr;    // the complete set chosen so far
    const GameInfo *named = nullptr;   // the set the archive is named after
    const GameInfo *closest = nullptr; // the set with the most files present
    Match fullMatch, namedMatch, closestMatch;

    for (const GameInfo &game : AllGames()) {
        const bool isNamed = stem == game.shortName;
        Match match = MatchGame(game, archive, isNamed, parents);
        // An archive holding a disc sheet or image is a part of a set only through files of the set in the archive
        // itself: a Saturn disc archived under a set's name (e.g. diehard.zip, or dnmtdeka.zip beside diehard.zip,
        // whose files would come from the parent's archive alone) is a disc archive
        if (holdsDisc && match.inArchive == 0) continue;
        if (match.missing.empty()) {
            // The set the archive is named after, else the one with the most files; ties in database order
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
            result.parentArchive = std::move(match.parentArchive);
        } else {
            result.missing = std::move(match.missing);
        }
        return result;
    };

    if (full != nullptr) return settle(DetectKind::Known, full, fullMatch);

    // Not complete: the set the archive is named after, else the one it holds at least half of
    if (named != nullptr) return settle(DetectKind::Incomplete, named, namedMatch);
    if (closest != nullptr && closestMatch.present * 2 >= closestMatch.total) {
        return settle(DetectKind::Incomplete, closest, closestMatch);
    }

    result.kind = holdsDisc ? DetectKind::SaturnDiscArchive : DetectKind::NotSTV;
    return result;
}

} // namespace brimir::stv
