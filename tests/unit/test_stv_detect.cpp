// ST-V game database and zip detection: known sets, split sets, case and folders, Saturn disc zips, refused sets,
// non-ST-V content.

#include "catch_amalgamated.hpp"

#include "stv_test_7z.hpp"
#include "stv_test_zip.hpp"

#include <brimir/core_wrapper.hpp>

#include <stv/stv_detect.hpp>
#include <stv/stv_game_db.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace {

using brimir::stv::Chip;
using brimir::stv::DetectKind;
using brimir::stv::GameInfo;

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const char *name) : path(std::filesystem::temp_directory_path() / name) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

const GameInfo &Game(const char *shortName) {
    const GameInfo *game = brimir::stv::FindGame(shortName);
    REQUIRE(game != nullptr);
    return *game;
}

// One zero-filled zip entry per distinct file of the game, sized as the database says, with the database CRC-32 in the
// archive. `skip` leaves a file out; `mangle` is applied to each stored name.
std::vector<brimir::test::TestZipEntry> GameEntries(const GameInfo &game, const std::string &skip = {},
                                                    std::string (*mangle)(const std::string &) = nullptr) {
    std::vector<brimir::test::TestZipEntry> entries;
    std::set<std::string> seen;
    for (const auto &rom : game.roms) {
        if (!seen.insert(rom.file).second || rom.file == skip) continue;
        brimir::test::TestZipEntry entry;
        entry.name = mangle ? mangle(rom.file) : std::string(rom.file);
        entry.data.assign(rom.size, 0);
        entry.deflate = true;
        entry.crcOverride = rom.crc32;
        entries.push_back(std::move(entry));
    }
    if (game.eeprom.file != nullptr && game.eeprom.file != skip) {
        brimir::test::TestZipEntry entry;
        entry.name = mangle ? mangle(game.eeprom.file) : std::string(game.eeprom.file);
        entry.data.assign(128, 0xFF);
        entry.crcOverride = game.eeprom.crc32;
        entries.push_back(std::move(entry));
    }
    return entries;
}

brimir::test::TestZipEntry Text(const std::string &name) {
    brimir::test::TestZipEntry entry;
    entry.name = name;
    entry.data = {'h', 'i'};
    return entry;
}

void WriteBytes(const std::filesystem::path &path, const std::vector<uint8_t> &bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::string Upper(const std::string &name) {
    std::string out = name;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return out;
}

std::string InFolder(const std::string &name) {
    return "bakubaku/" + name;
}

size_t DistinctFiles(const GameInfo &game) {
    std::set<std::string> files;
    for (const auto &rom : game.roms) files.insert(rom.file);
    return files.size();
}

// Detection reads only the central directory: one byte per entry, with the database CRC-32 in the archive. `skip`
// leaves a file out; `keep`, when it returns false, too.
std::vector<brimir::test::TestZipEntry> TinyEntries(const GameInfo &game, const std::string &skip = {},
                                                    bool (*keep)(const std::string &) = nullptr) {
    std::vector<brimir::test::TestZipEntry> entries;
    std::set<std::string> seen;
    const auto add = [&](const char *file, uint32_t crc32) {
        if (!seen.insert(file).second || file == skip || (keep && !keep(file))) return;
        brimir::test::TestZipEntry entry;
        entry.name = file;
        entry.data = {0};
        entry.crcOverride = crc32;
        entries.push_back(std::move(entry));
    };
    for (const auto &rom : game.roms) add(rom.file, rom.crc32);
    if (game.eeprom.file != nullptr) add(game.eeprom.file, game.eeprom.crc32);
    return entries;
}

std::vector<brimir::test::TestZipEntry> Names(const std::vector<std::string> &names) {
    std::vector<brimir::test::TestZipEntry> entries;
    for (const std::string &name : names) entries.push_back(Text(name));
    return entries;
}

// dnmtdeka (a clone of diehard) lists one file of its own and diehard's four mask ROMs
bool DnmtdekaOwn(const std::string &file) {
    return file == "fpr19114.13";
}

} // namespace

TEST_CASE("ST-V detect: a complete set is known", "[stv]") {
    TempDir dir("brimir_stv_detect_known");
    const auto zipPath = dir.path / "bakubaku.zip";
    brimir::test::WriteTestZip(zipPath, GameEntries(Game("bakubaku")));

    const auto result = brimir::stv::DetectSTVContent(zipPath);
    CHECK(result.kind == DetectKind::Known);
    REQUIRE(result.game != nullptr);
    CHECK(std::string(result.game->shortName) == "bakubaku");
    CHECK(result.missing.empty());
}

TEST_CASE("ST-V detect: the contents decide, not the zip's name", "[stv]") {
    TempDir dir("brimir_stv_detect_contents");
    const auto zipPath = dir.path / "something else (v2).ZIP";
    brimir::test::WriteTestZip(zipPath, GameEntries(Game("colmns97")));

    const auto result = brimir::stv::DetectSTVContent(zipPath);
    CHECK(result.kind == DetectKind::Known);
    REQUIRE(result.game != nullptr);
    CHECK(std::string(result.game->shortName) == "colmns97");
}

TEST_CASE("ST-V detect: upper-case names and names inside a folder are known", "[stv]") {
    TempDir dir("brimir_stv_detect_case");
    const auto zipPath = dir.path / "set.zip";

    SECTION("upper case") {
        brimir::test::WriteTestZip(zipPath, GameEntries(Game("bakubaku"), {}, Upper));
    }
    SECTION("inside a folder") {
        brimir::test::WriteTestZip(zipPath, GameEntries(Game("bakubaku"), {}, InFolder));
    }

    const auto result = brimir::stv::DetectSTVContent(zipPath);
    CHECK(result.kind == DetectKind::Known);
    REQUIRE(result.game != nullptr);
    CHECK(std::string(result.game->shortName) == "bakubaku");
    CHECK(result.missing.empty());
}

TEST_CASE("ST-V detect: a set with a file missing is incomplete and names it", "[stv]") {
    TempDir dir("brimir_stv_detect_missing");
    const auto zipPath = dir.path / "bakubaku.zip";
    brimir::test::WriteTestZip(zipPath, GameEntries(Game("bakubaku"), "mpr17973.5"));

    const auto result = brimir::stv::DetectSTVContent(zipPath);
    CHECK(result.kind == DetectKind::Incomplete);
    REQUIRE(result.game != nullptr);
    CHECK(std::string(result.game->shortName) == "bakubaku");
    CHECK(result.missing == std::vector<std::string>{"mpr17973.5"});
}

// MAME will not run shienryu without its default EEPROM image: a set without it is incomplete
TEST_CASE("ST-V detect: the default EEPROM image is part of the set", "[stv]") {
    TempDir dir("brimir_stv_detect_eeprom");
    const auto complete = dir.path / "complete.zip";
    brimir::test::WriteTestZip(complete, GameEntries(Game("shienryu")));
    const auto known = brimir::stv::DetectSTVContent(complete);
    CHECK(known.kind == DetectKind::Known);
    REQUIRE(known.game != nullptr);
    CHECK(std::string(known.game->shortName) == "shienryu");

    const auto zipPath = dir.path / "shienryu.zip";
    brimir::test::WriteTestZip(zipPath, GameEntries(Game("shienryu"), "eeprom-shienryu.bin"));
    const auto result = brimir::stv::DetectSTVContent(zipPath);
    CHECK(result.kind == DetectKind::Incomplete);
    REQUIRE(result.game != nullptr);
    CHECK(std::string(result.game->shortName) == "shienryu");
    CHECK(result.missing == std::vector<std::string>{"eeprom-shienryu.bin"});
}

TEST_CASE("ST-V detect: a split set holding half the files or more is incomplete", "[stv]") {
    TempDir dir("brimir_stv_detect_split");
    const auto zipPath = dir.path / "clone-without-parent.zip";
    const GameInfo &game = Game("bakubaku");

    auto entries = GameEntries(game);
    REQUIRE(entries.size() == 5);

    SECTION("three of five") {
        entries.resize(3);
    }
    SECTION("two of five is not enough") {
        entries.resize(2);
    }
    brimir::test::WriteTestZip(zipPath, entries);

    const auto result = brimir::stv::DetectSTVContent(zipPath);
    if (entries.size() == 3) {
        CHECK(result.kind == DetectKind::Incomplete);
        REQUIRE(result.game != nullptr);
        CHECK(std::string(result.game->shortName) == "bakubaku");
        CHECK(result.missing == std::vector<std::string>{"mpr17972.4", "mpr17973.5"});
    } else {
        CHECK(result.kind == DetectKind::NotSTV);
        CHECK(result.game == nullptr);
    }
}

TEST_CASE("ST-V detect: a zip named after a set but without its files is incomplete", "[stv]") {
    TempDir dir("brimir_stv_detect_stem");
    const auto zipPath = dir.path / "bakubaku.zip";
    brimir::test::WriteTestZip(zipPath, {Text("readme.txt")});

    const auto result = brimir::stv::DetectSTVContent(zipPath);
    CHECK(result.kind == DetectKind::Incomplete);
    REQUIRE(result.game != nullptr);
    CHECK(std::string(result.game->shortName) == "bakubaku");
    CHECK(result.missing.size() == DistinctFiles(*result.game));
    CHECK(result.missing.front() == "fpr17969.13");
}

TEST_CASE("ST-V detect: a file with the wrong CRC-32 is incomplete and listed", "[stv]") {
    TempDir dir("brimir_stv_detect_crc");
    const auto zipPath = dir.path / "bakubaku.zip";
    auto entries = GameEntries(Game("bakubaku"));
    for (auto &entry : entries) {
        if (entry.name == "mpr17971.3") entry.crcOverride = 0x12345678;
    }
    brimir::test::WriteTestZip(zipPath, entries);

    const auto result = brimir::stv::DetectSTVContent(zipPath);
    CHECK(result.kind == DetectKind::Incomplete);
    REQUIRE(result.game != nullptr);
    CHECK(std::string(result.game->shortName) == "bakubaku");
    CHECK(result.missing == std::vector<std::string>{"mpr17971.3"});
}

TEST_CASE("ST-V detect: other zips are not ST-V", "[stv]") {
    TempDir dir("brimir_stv_detect_other");

    SECTION("a disc image") {
        const auto zipPath = dir.path / "game.zip";
        brimir::test::WriteTestZip(zipPath, {Text("game.iso")});
        const auto result = brimir::stv::DetectSTVContent(zipPath);
        CHECK(result.kind == DetectKind::SaturnDiscArchive);
        CHECK(result.game == nullptr);
        CHECK(result.missing.empty());
    }
    SECTION("an empty zip") {
        const auto zipPath = dir.path / "empty.zip";
        brimir::test::WriteTestZip(zipPath, {});
        CHECK(brimir::stv::DetectSTVContent(zipPath).kind == DetectKind::NotSTV);
    }
    SECTION("one file of a set is not half of it") {
        const auto zipPath = dir.path / "lonely.zip";
        auto entries = GameEntries(Game("rsgun"));
        entries.resize(1);
        brimir::test::WriteTestZip(zipPath, entries);
        CHECK(brimir::stv::DetectSTVContent(zipPath).kind == DetectKind::NotSTV);
    }
}

TEST_CASE("ST-V detect: a zip holding a disc sheet or image is a Saturn disc zip", "[stv]") {
    TempDir dir("brimir_stv_detect_disc");
    const auto detect = [&](const char *zipName, const std::vector<std::string> &names) {
        const auto zipPath = dir.path / zipName;
        brimir::test::WriteTestZip(zipPath, Names(names));
        INFO(zipName);
        return brimir::stv::DetectSTVContent(zipPath);
    };

    CHECK(detect("disc.zip", {"game.cue", "track01.bin"}).kind == DetectKind::SaturnDiscArchive);
    CHECK(detect("chd.zip", {"Game.CHD"}).kind == DetectKind::SaturnDiscArchive);
    CHECK(detect("img.zip", {"disc.img"}).kind == DetectKind::SaturnDiscArchive);
    CHECK(detect("mds.zip", {"a.mds", "a.mdf"}).kind == DetectKind::SaturnDiscArchive);
    CHECK(detect("ccd.zip", {"a.ccd"}).kind == DetectKind::SaturnDiscArchive);
    CHECK(detect("iso.zip", {"a.iso"}).kind == DetectKind::SaturnDiscArchive);
    // 105 MAME ST-V ROM files end in .bin: a .bin alone is no disc
    CHECK(detect("bins.zip", {"track01.bin", "track02.bin"}).kind == DetectKind::NotSTV);

    // A disc zip named after a set (the brief had "Incomplete (the name comes first)" here; changed on the controller's
    // instruction, see the Task 5 report): the name alone does not make it a part of the set when the zip holds a disc
    // and none of the set's files
    const auto bakubakuDisc = detect("bakubaku.zip", {"game.cue"});
    CHECK(bakubakuDisc.kind == DetectKind::SaturnDiscArchive);
    CHECK(bakubakuDisc.game == nullptr);
    CHECK(detect("astrass.zip", {"game.cue", "game.bin"}).kind == DetectKind::SaturnDiscArchive);
    CHECK(detect("diehard.zip", {"Die Hard Arcade (Track 1).bin", "Die Hard Arcade.cue"}).kind ==
          DetectKind::SaturnDiscArchive);

    // The name still comes first when the zip holds one of the set's files (name and CRC-32)
    {
        const auto zipPath = dir.path / "bakubaku.zip";
        auto entries = TinyEntries(Game("bakubaku"));
        entries.resize(1);
        entries.push_back(Text("game.cue"));
        brimir::test::WriteTestZip(zipPath, entries);
        const auto result = brimir::stv::DetectSTVContent(zipPath);
        CHECK(result.kind == DetectKind::Incomplete);
        REQUIRE(result.game != nullptr);
        CHECK(std::string(result.game->shortName) == "bakubaku");
        CHECK(result.missing.size() == DistinctFiles(Game("bakubaku")) - 1);
    }

    // Files found only in a parent's zip never make a disc zip an ST-V set: a Saturn disc zipped as dnmtdeka.zip
    // beside a real diehard.zip (which holds 4 of dnmtdeka's 5 files)
    {
        const auto split = dir.path / "split";
        std::filesystem::create_directories(split);
        brimir::test::WriteTestZip(split / "diehard.zip", TinyEntries(Game("diehard")));
        const auto zipPath = split / "dnmtdeka.zip";
        brimir::test::WriteTestZip(zipPath, Names({"game.cue", "game.bin"}));
        const auto result = brimir::stv::DetectSTVContent(zipPath);
        CHECK(result.kind == DetectKind::SaturnDiscArchive);
        CHECK(result.game == nullptr);
        CHECK(result.missing.empty());
    }

    // A complete set with a stray cue sheet in it is the set
    {
        const auto zipPath = dir.path / "withcue.zip";
        auto entries = TinyEntries(Game("bakubaku"));
        entries.push_back(Text("game.cue"));
        brimir::test::WriteTestZip(zipPath, entries);
        const auto result = brimir::stv::DetectSTVContent(zipPath);
        CHECK(result.kind == DetectKind::Known);
        REQUIRE(result.game != nullptr);
        CHECK(std::string(result.game->shortName) == "bakubaku");
    }

    // A clone complete on its own needs no parent's zip, even an unreadable one beside it
    {
        const auto merged = dir.path / "merged";
        std::filesystem::create_directories(merged);
        WriteBytes(merged / "diehard.zip", std::vector<uint8_t>(500, 'x'));
        const auto zipPath = merged / "dnmtdeka.zip";
        brimir::test::WriteTestZip(zipPath, TinyEntries(Game("dnmtdeka")));
        const auto result = brimir::stv::DetectSTVContent(zipPath);
        CHECK(result.kind == DetectKind::Known);
        REQUIRE(result.game != nullptr);
        CHECK(std::string(result.game->shortName) == "dnmtdeka");
        CHECK(result.parentArchive.empty());
    }
}

TEST_CASE("ST-V detect: every database set is detected as itself", "[stv]") {
    TempDir dir("brimir_stv_detect_every_set");
    for (const GameInfo &game : brimir::stv::AllGames()) {
        const std::string name = game.shortName;
        const bool refused = name == "sfish2" || name == "sfish2j";
        CHECK((game.refusal != nullptr) == refused);
        for (const std::string &zipName : {name + ".zip", std::string("x.zip")}) {
            INFO(name << " in " << zipName);
            const auto zipPath = dir.path / zipName;
            brimir::test::WriteTestZip(zipPath, TinyEntries(game));
            const auto result = brimir::stv::DetectSTVContent(zipPath);
            CHECK(result.kind == (refused ? DetectKind::Refused : DetectKind::Known));
            REQUIRE(result.game != nullptr);
            CHECK(std::string(result.game->shortName) == name);
            CHECK(result.parentArchive.empty());
            std::filesystem::remove(zipPath);
        }
    }
}

TEST_CASE("ST-V detect: a set on the exceptions list is refused with its reason", "[stv]") {
    TempDir dir("brimir_stv_detect_refused");
    const auto zipPath = dir.path / "sfish2.zip";
    const GameInfo &sfish2 = Game("sfish2");

    SECTION("complete") {
        brimir::test::WriteTestZip(zipPath, TinyEntries(sfish2));
    }
    SECTION("a file left out") {
        brimir::test::WriteTestZip(zipPath, TinyEntries(sfish2, "mpr-18275.ic4"));
    }

    const auto result = brimir::stv::DetectSTVContent(zipPath);
    CHECK(result.kind == DetectKind::Refused);
    REQUIRE(result.game != nullptr);
    CHECK(std::string(result.game->shortName) == "sfish2");

    brimir::CoreWrapper core;
    REQUIRE(core.Initialize());
    const std::string folder = dir.path.string();
    CHECK_FALSE(core.LoadGame(zipPath.string().c_str(), folder.c_str(), folder.c_str()));
    CHECK(core.GetLastError() == "ST-V set sfish2 (Sport Fishing 2 (UET 951106 V1.10e)) cannot be loaded: it needs the "
                                 "ST-V CD drive and its own BIOS, which Brimir does not emulate");
    CHECK_FALSE(core.IsSTVLoaded());
}

TEST_CASE("ST-V detect: a split clone takes only CRC-matching files from its parent's zip", "[stv]") {
    TempDir dir("brimir_stv_detect_split_clone");
    const GameInfo &dnmtdeka = Game("dnmtdeka");
    REQUIRE(std::string(dnmtdeka.parent) == "diehard");
    const auto clone = dir.path / "dnmtdeka.zip";
    const auto parent = dir.path / "diehard.zip";
    const std::vector<std::string> shared{"mpr19115.2", "mpr19116.3", "mpr19117.4", "mpr19118.5"};
    brimir::test::WriteTestZip(clone, TinyEntries(dnmtdeka, {}, DnmtdekaOwn));

    SECTION("with the parent's zip") {
        brimir::test::WriteTestZip(parent, TinyEntries(Game("diehard")));
        const auto result = brimir::stv::DetectSTVContent(clone);
        CHECK(result.kind == DetectKind::Known);
        REQUIRE(result.game != nullptr);
        CHECK(std::string(result.game->shortName) == "dnmtdeka");
        CHECK(result.missing.empty());
        CHECK(result.parentArchive == parent);

        // The parent's own zip is the parent
        const auto own = brimir::stv::DetectSTVContent(parent);
        CHECK(own.kind == DetectKind::Known);
        REQUIRE(own.game != nullptr);
        CHECK(std::string(own.game->shortName) == "diehard");
        CHECK(own.parentArchive.empty());
    }
    SECTION("without the parent's zip") {
        const auto result = brimir::stv::DetectSTVContent(clone);
        CHECK(result.kind == DetectKind::Incomplete);
        REQUIRE(result.game != nullptr);
        CHECK(std::string(result.game->shortName) == "dnmtdeka");
        CHECK(result.missing == shared);
        CHECK(result.parentArchive.empty());
    }
    SECTION("a shared file of another CRC-32 in the parent's zip") {
        auto entries = TinyEntries(Game("diehard"));
        for (auto &entry : entries) {
            if (entry.name == "mpr19117.4") entry.crcOverride = 0x12345678;
        }
        brimir::test::WriteTestZip(parent, entries);
        const auto result = brimir::stv::DetectSTVContent(clone);
        CHECK(result.kind == DetectKind::Incomplete);
        REQUIRE(result.game != nullptr);
        CHECK(std::string(result.game->shortName) == "dnmtdeka");
        CHECK(result.missing == std::vector<std::string>{"mpr19117.4"});
    }
    SECTION("an unrelated set beside a garbage parent zip") {
        WriteBytes(parent, std::vector<uint8_t>(500, 'x'));
        const auto other = dir.path / "bakubaku.zip";
        brimir::test::WriteTestZip(other, TinyEntries(Game("bakubaku")));
        const auto result = brimir::stv::DetectSTVContent(other);
        CHECK(result.kind == DetectKind::Known);
        REQUIRE(result.game != nullptr);
        CHECK(std::string(result.game->shortName) == "bakubaku");
        CHECK(result.parentArchive.empty());
    }
}

TEST_CASE("ST-V detect: a 7z is read as a zip is", "[stv][7z]") {
    TempDir dir("brimir_stv_detect_7z");
    using brimir::stv::DetectSTVContent;
    using brimir::test::WriteTest7z;
    using brimir::test::WriteTestBytes;

    SECTION("a complete set, whatever its name") {
        WriteTest7z(dir.path / "Baku Baku.7Z", TinyEntries(Game("bakubaku")));
        const auto result = DetectSTVContent(dir.path / "Baku Baku.7Z");
        CHECK(result.kind == DetectKind::Known);
        CHECK(result.game == &Game("bakubaku"));
        CHECK(result.missing.empty());
        CHECK(result.parentArchive.empty());
    }
    SECTION("a set with a file missing") {
        const std::string first = Game("bakubaku").roms[0].file;
        WriteTest7z(dir.path / "bakubaku.7z", TinyEntries(Game("bakubaku"), first));
        const auto result = DetectSTVContent(dir.path / "bakubaku.7z");
        CHECK(result.kind == DetectKind::Incomplete);
        CHECK(result.game == &Game("bakubaku"));
        CHECK(result.missing == std::vector<std::string>{first});
    }
    SECTION("a Saturn disc, another archive") {
        WriteTest7z(dir.path / "disc.7z", Names({"game.cue", "game.bin"}));
        CHECK(DetectSTVContent(dir.path / "disc.7z").kind == DetectKind::SaturnDiscArchive);
        WriteTest7z(dir.path / "notes.7z", Names({"readme.txt"}));
        CHECK(DetectSTVContent(dir.path / "notes.7z").kind == DetectKind::NotSTV);
    }
    SECTION("unreadable: not a 7z, a missing file, encrypted names") {
        WriteBytes(dir.path / "a.7z", std::vector<uint8_t>(500, 'x'));
        CHECK(DetectSTVContent(dir.path / "a.7z").kind == DetectKind::Unreadable);
        CHECK(DetectSTVContent(dir.path / "absent.7z").kind == DetectKind::Unreadable);
        WriteTestBytes(dir.path / "b.7z", brimir::test::sevenzip::kEncryptedNames);
        CHECK(DetectSTVContent(dir.path / "b.7z").kind == DetectKind::Unreadable);
    }
}

TEST_CASE("ST-V detect: a clone and its parent may be a zip and a 7z", "[stv][7z]") {
    TempDir dir("brimir_stv_detect_mixed");
    const auto own = TinyEntries(Game("dnmtdeka"), {}, DnmtdekaOwn);
    const auto parent = TinyEntries(Game("diehard"));
    const auto detect = [&](const char *clone, const char *expectedParent) {
        const auto result = brimir::stv::DetectSTVContent(dir.path / clone);
        CHECK(result.kind == DetectKind::Known);
        CHECK(result.game == &Game("dnmtdeka"));
        CHECK(result.parentArchive == dir.path / expectedParent);
    };

    SECTION("a 7z clone, a zip parent") {
        brimir::test::WriteTest7z(dir.path / "dnmtdeka.7z", own);
        brimir::test::WriteTestZip(dir.path / "diehard.zip", parent);
        detect("dnmtdeka.7z", "diehard.zip");
    }
    SECTION("a zip clone, a 7z parent") {
        brimir::test::WriteTestZip(dir.path / "dnmtdeka.zip", own);
        brimir::test::WriteTest7z(dir.path / "diehard.7z", parent);
        detect("dnmtdeka.zip", "diehard.7z");
    }
    SECTION("both parents: the zip") {
        brimir::test::WriteTest7z(dir.path / "dnmtdeka.7z", own);
        brimir::test::WriteTestZip(dir.path / "diehard.zip", parent);
        brimir::test::WriteTest7z(dir.path / "diehard.7z", parent);
        detect("dnmtdeka.7z", "diehard.zip");
    }
    SECTION("a parent zip that cannot be read: the 7z") {
        brimir::test::WriteTest7z(dir.path / "dnmtdeka.7z", own);
        WriteBytes(dir.path / "diehard.zip", std::vector<uint8_t>(500, 'x'));
        brimir::test::WriteTest7z(dir.path / "diehard.7z", parent);
        detect("dnmtdeka.7z", "diehard.7z");
    }
}

TEST_CASE("ST-V detect: files that are not zips", "[stv]") {
    TempDir dir("brimir_stv_detect_notzip");

    SECTION("cue and bin") {
        WriteBytes(dir.path / "game.cue", std::vector<uint8_t>(64, 'x'));
        WriteBytes(dir.path / "game.bin", std::vector<uint8_t>(4096, 0));
        CHECK(brimir::stv::DetectSTVContent(dir.path / "game.cue").kind == DetectKind::NotArchive);
        CHECK(brimir::stv::DetectSTVContent(dir.path / "game.bin").kind == DetectKind::NotArchive);
    }
    SECTION("a zip with another extension") {
        brimir::test::WriteTestZip(dir.path / "bakubaku.rom", GameEntries(Game("bakubaku")));
        CHECK(brimir::stv::DetectSTVContent(dir.path / "bakubaku.rom").kind == DetectKind::NotArchive);
    }
}

// A .zip the reader cannot parse is still zip content: it is reported as such (LoadGame refuses it with a message),
// never handed to the Saturn disc loader or the Saturn BIOS selection
TEST_CASE("ST-V detect: a .zip that cannot be read is unreadable, not a disc", "[stv]") {
    TempDir dir("brimir_stv_detect_unreadable");

    SECTION("a .zip that is not a zip") {
        WriteBytes(dir.path / "bakubaku.zip", std::vector<uint8_t>(500, 'x'));
        CHECK(brimir::stv::DetectSTVContent(dir.path / "bakubaku.zip").kind == DetectKind::Unreadable);
    }
    SECTION("a missing file") {
        CHECK(brimir::stv::DetectSTVContent(dir.path / "bakubaku.zip").kind == DetectKind::Unreadable);
    }
    SECTION("a zip cut short") {
        auto bytes = brimir::test::BuildTestZip({Text("a.bin"), Text("b.bin")});
        bytes.resize(bytes.size() - 30);
        WriteBytes(dir.path / "cut.zip", bytes);
        CHECK(brimir::stv::DetectSTVContent(dir.path / "cut.zip").kind == DetectKind::Unreadable);
    }
    SECTION("a zip64 archive") {
        auto bytes = brimir::test::BuildTestZip(GameEntries(Game("bakubaku")));
        for (size_t i = 0; i < 4; ++i) bytes[bytes.size() - 6 + i] = 0xFF; // the end record's directory offset
        WriteBytes(dir.path / "bakubaku.zip", bytes);
        CHECK(brimir::stv::DetectSTVContent(dir.path / "bakubaku.zip").kind == DetectKind::Unreadable);
    }
}

// path::string() throws on Windows for characters outside the ANSI code page; the detection must not depend on it
TEST_CASE("ST-V detect: a zip with a non-ASCII name is detected", "[stv]") {
    TempDir dir("brimir_stv_detect_unicode");
    const auto known = dir.path / std::filesystem::path(u8"\u30d0\u30af\u30d0\u30af \u00e9.zip");
    brimir::test::WriteTestZip(known, GameEntries(Game("bakubaku")));
    const auto result = brimir::stv::DetectSTVContent(known);
    CHECK(result.kind == DetectKind::Known);
    REQUIRE(result.game != nullptr);
    CHECK(std::string(result.game->shortName) == "bakubaku");

    // Named after nothing and holding nothing: still a zip, not a disc
    const auto other = dir.path / std::filesystem::path(u8"\u3070\u304f.zip");
    brimir::test::WriteTestZip(other, {Text("readme.txt")});
    CHECK(brimir::stv::DetectSTVContent(other).kind == DetectKind::NotSTV);
}

TEST_CASE("ST-V game database: the games' details", "[stv]") {
    using brimir::stv::Controls;
    using brimir::stv::Load;
    using brimir::stv::Region;

    CHECK(Game("rsgun").chip == Chip::Crypt315_5881);
    CHECK(Game("rsgun").cryptKey == 0x05272d01);
    CHECK(Game("rsgun").controls == Controls::RadiantSilvergun);
    CHECK(Game("gaxeduel").controls == Controls::SixButtons);
    // ffreveng: ROM_PARAMETER( ":315_5881:key", "0524ac01" ), inputs stv6b
    CHECK(Game("ffreveng").chip == Chip::Crypt315_5881);
    CHECK(Game("ffreveng").cryptKey == 0x0524ac01);
    CHECK(Game("ffreveng").controls == Controls::SixButtons);
    CHECK(Game("ffreveng").eeprom.file == nullptr);
    // sss: ROM_PARAMETER( ":315_5881:key", "052b6901" ), inputs stv, the "eeprom" region sss.nv
    CHECK(Game("sss").chip == Chip::Crypt315_5881);
    CHECK(Game("sss").cryptKey == 0x052b6901);
    CHECK(Game("sss").controls == Controls::ThreeButtons);
    CHECK(std::string(Game("sss").eeprom.file) == "sss.nv");
    CHECK(Game("sss").eeprom.crc32 == 0x3473b2f3);
    for (const char *name : {"bakubaku", "colmns97", "puyosun", "diehard", "cotton2", "grdforce", "shienryu"}) {
        CHECK(Game(name).chip == Chip::None);
        CHECK(Game(name).controls == Controls::ThreeButtons);
    }
    // Shienryu is the one vertical game (MAME's ROT270: a quarter turn anticlockwise); the others are ROT0
    for (const auto &game : brimir::stv::AllGames()) {
        INFO(game.shortName);
        CHECK(game.rotation == (std::string(game.shortName) == "shienryu" ? 270 : 0));
    }

    const auto regionsOf = [](const char *name) {
        return std::vector<Region>(Game(name).regions.begin(), Game(name).regions.end());
    };
    CHECK(regionsOf("bakubaku") == std::vector<Region>{Region::Japan});
    CHECK(regionsOf("colmns97") == std::vector<Region>{Region::Japan, Region::Europe, Region::Taiwan});
    CHECK(regionsOf("diehard") == std::vector<Region>{Region::USA, Region::Europe, Region::Taiwan});
    CHECK(regionsOf("gaxeduel") ==
          std::vector<Region>{Region::Japan, Region::USA, Region::Europe, Region::Taiwan, Region::LatinAmerica});
    CHECK(regionsOf("rsgun") == std::vector<Region>{Region::Japan, Region::USA, Region::Europe, Region::Taiwan});
    CHECK(regionsOf("shienryu") == std::vector<Region>{Region::Japan, Region::USA, Region::Europe, Region::Taiwan});
    CHECK(regionsOf("ffreveng") == std::vector<Region>{Region::Japan, Region::USA, Region::Europe, Region::Taiwan});
    CHECK(regionsOf("sss") == std::vector<Region>{Region::Japan, Region::USA, Region::Europe, Region::Taiwan});
    // sanjeon: "(AJTUE 990412 V1.000)", in the title's order
    CHECK(regionsOf("sanjeon") ==
          std::vector<Region>{Region::Asia, Region::Japan, Region::Taiwan, Region::USA, Region::Europe});

    // Only sanjeon is scrambled (init_sanjeon); no chip, inputs stv, no eeprom region
    for (const auto &game : brimir::stv::AllGames()) {
        INFO(game.shortName);
        CHECK(game.scramble == (std::string(game.shortName) == "sanjeon" ? brimir::stv::Scramble::SanJeon
                                                                         : brimir::stv::Scramble::None));
    }
    const GameInfo &sanjeon = Game("sanjeon");
    CHECK(sanjeon.chip == Chip::None);
    CHECK(sanjeon.controls == Controls::ThreeButtons);
    CHECK(sanjeon.eeprom.file == nullptr);
    CHECK(DistinctFiles(sanjeon) == 12);
    REQUIRE(sanjeon.roms.size() == 12);
    CHECK(sanjeon.roms[0].load == Load::Byte16);
    CHECK(sanjeon.roms[0].offset == 0x1);
    CHECK(sanjeon.roms[0].size == 0x200000);
    CHECK(sanjeon.roms[1].load == Load::Plain);
    CHECK(sanjeon.roms[1].offset == 0x400000);
    CHECK(sanjeon.roms[11].offset == 0x1800000);
    CHECK(sanjeon.roms[11].size == 0x400000);

    // Decathlete V1.001: init_decathlt (the 315-5838), inputs stv, no eeprom region, "(JUET 960709 V1.001)"
    const GameInfo &dec = Game("decathlt");
    CHECK(dec.chip == Chip::Comp315_5838);
    CHECK(dec.cryptKey == 0);
    CHECK(dec.controls == Controls::ThreeButtons);
    CHECK(dec.eeprom.file == nullptr);
    CHECK(regionsOf("decathlt") == std::vector<Region>{Region::Japan, Region::USA, Region::Europe, Region::Taiwan});
    CHECK(DistinctFiles(dec) == 6);
    REQUIRE(dec.roms.size() == 8);
    CHECK(dec.roms[0].load == Load::Byte16);
    CHECK(dec.roms[0].offset == 0x1);
    CHECK(dec.roms[0].crc32 == 0xac59c186);
    CHECK(dec.roms[2].load == Load::Plain);
    CHECK(dec.roms[2].offset == 0x300000);
    CHECK(dec.roms[7].offset == 0x1400000);
    // Decathlete V1.000: listed, untested, with the same chip
    const GameInfo *decathlto = brimir::stv::FindGame("decathlto");
    REQUIRE(decathlto != nullptr);
    CHECK_FALSE(decathlto->tested);
    CHECK(decathlto->chip == Chip::Comp315_5838);
    // Among the tested games only decathlt carries the 315-5838
    for (const auto &game : brimir::stv::AllGames()) {
        if (!game.tested) continue;
        INFO(game.shortName);
        CHECK((game.chip == Chip::Comp315_5838) == (std::string(game.shortName) == "decathlt"));
    }

    // Steep Slope Sliders: the program ROM loaded as ROM_LOAD16_BYTE, ROM_RELOAD, then plain twice; five data files
    const GameInfo &sss = Game("sss");
    CHECK(DistinctFiles(sss) == 6);
    REQUIRE(sss.roms.size() == 9);
    CHECK(sss.roms[1].load == Load::Reload);
    CHECK(sss.roms[1].offset == 0x100001);
    CHECK(sss.roms[3].load == Load::Plain);
    CHECK(sss.roms[3].offset == 0x300000);
    CHECK(sss.roms[8].offset == 0x1400000);

    // Final Fight Revenge: the program ROM loaded once as ROM_LOAD16_BYTE (no reloads), then seven word-swapped files
    const GameInfo &ffr = Game("ffreveng");
    CHECK(DistinctFiles(ffr) == 8);
    REQUIRE(ffr.roms.size() == 8);
    CHECK(ffr.roms[0].load == Load::Byte16);
    CHECK(ffr.roms[0].offset == 0x1);
    CHECK(ffr.roms[1].offset == 0x200000);
    CHECK(ffr.roms[7].offset == 0x1800000);

    // Puyo Puyo Sun: nine files, the header file reloaded with the previous flags once and plain twice
    const GameInfo &puyo = Game("puyosun");
    CHECK(DistinctFiles(puyo) == 9);
    REQUIRE(puyo.roms.size() == 12);
    CHECK(puyo.roms[0].load == Load::Byte16);
    CHECK(puyo.roms[0].offset == 0x1);
    CHECK(puyo.roms[1].load == Load::Reload);
    CHECK(puyo.roms[1].offset == 0x100001);
    CHECK(puyo.roms[2].load == Load::Plain);
    CHECK(puyo.roms[2].offset == 0x200000);
}

TEST_CASE("ST-V detect: the developer's zips are recognized", "[.stv-rom][all-games]") {
    const char *romDir = std::getenv("BRIMIR_STV_ROM_DIR");
    if (romDir == nullptr || *romDir == '\0') SKIP("BRIMIR_STV_ROM_DIR is not set");

    for (const GameInfo &game : brimir::stv::AllGames()) {
        if (!game.tested) continue;
        const auto zipPath = std::filesystem::path(romDir) / (std::string(game.shortName) + ".zip");
        if (!std::filesystem::exists(zipPath)) SKIP("missing " << zipPath.string());
    }

    for (const GameInfo &game : brimir::stv::AllGames()) {
        if (!game.tested) continue;
        const auto zipPath = std::filesystem::path(romDir) / (std::string(game.shortName) + ".zip");
        INFO(zipPath.string());
        const auto result = brimir::stv::DetectSTVContent(zipPath);
        CHECK(result.kind == DetectKind::Known);
        REQUIRE(result.game != nullptr);
        CHECK(std::string(result.game->shortName) == game.shortName);
        CHECK(result.missing.empty());
    }
}

TEST_CASE("ST-V detect: every zip in the developer's folder is a known set", "[.stv-rom][all-games]") {
    const char *romDir = std::getenv("BRIMIR_STV_ROM_DIR");
    if (romDir == nullptr || *romDir == '\0') SKIP("BRIMIR_STV_ROM_DIR is not set");

    const auto kindName = [](DetectKind kind) {
        switch (kind) {
        case DetectKind::NotArchive: return "NotZip";
        case DetectKind::Unreadable: return "Unreadable";
        case DetectKind::NotSTV: return "NotSTV";
        case DetectKind::SaturnDiscArchive: return "SaturnDiscZip";
        case DetectKind::Incomplete: return "Incomplete";
        case DetectKind::Refused: return "Refused";
        case DetectKind::Known: return "Known";
        }
        return "?";
    };

    std::vector<std::filesystem::path> zips;
    for (const auto &item : std::filesystem::directory_iterator(romDir)) {
        if (item.is_regular_file() && Upper(item.path().extension().string()) == ".ZIP") zips.push_back(item.path());
    }
    std::sort(zips.begin(), zips.end());
    REQUIRE_FALSE(zips.empty());

    for (const auto &zipPath : zips) {
        const std::string stem = zipPath.stem().string();
        const auto result = brimir::stv::DetectSTVContent(zipPath);
        std::string missing;
        for (const std::string &file : result.missing) missing += (missing.empty() ? "" : ", ") + file;
        const std::string parent = result.parentArchive.empty() ? "" : " +" + result.parentArchive.filename().string();
        INFO(zipPath.filename().string() << ": " << kindName(result.kind) << " "
                                         << (result.game ? result.game->shortName : "-") << parent
                                         << (missing.empty() ? "" : " missing " + missing));

        // Their files (e.g. rom1.128, CRC-32 25cd27f8) are in no ROM_START of the pinned stv.cpp
        if (stem == "pclubys" || stem == "pclubysa") {
            CHECK(result.kind == DetectKind::NotSTV);
            continue;
        }
        // The local 2023 dump predates the pinned stv.cpp, which lists nclubdis.nv (stv.cpp:3285)
        if (stem == "nclubdis") {
            CHECK(result.kind == DetectKind::Incomplete);
            REQUIRE(result.game != nullptr);
            CHECK(std::string(result.game->shortName) == "nclubdis");
            CHECK(result.missing == std::vector<std::string>{"nclubdis.nv"});
            continue;
        }
        CHECK(result.game != nullptr);
        if (result.game == nullptr) continue;
        CHECK(result.kind == (result.game->refusal != nullptr ? DetectKind::Refused : DetectKind::Known));
        // MAME renamed sandor to sandr (same files)
        const std::string expected = stem == "sandor" ? "sandr" : stem;
        if (brimir::stv::FindGame(expected) != nullptr) {
            CHECK(std::string(result.game->shortName) == expected);
        }
    }
}
