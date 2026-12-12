// The ST-V game database: the table generated from MAME's stv.cpp (src/bridge/stv/stv_game_db_generated.cpp) against
// the pinned driver and the hand-written entries of the tested games. Compiled-in tables only, no file access.

#include "catch_amalgamated.hpp"

#include <stv/stv_detect.hpp>
#include <stv/stv_game_db.hpp>
#include <stv/stv_game_db_generated.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace brimir::stv;

namespace {

const GameInfo *Generated(std::string_view name) {
    for (const GameInfo &game : detail::GeneratedGames()) {
        if (name == game.shortName) return &game;
    }
    return nullptr;
}

// The short names of the generated games for which pred holds.
template <typename Pred>
std::set<std::string> GeneratedWhere(Pred pred) {
    std::set<std::string> names;
    for (const GameInfo &game : detail::GeneratedGames()) {
        if (pred(game)) names.insert(game.shortName);
    }
    return names;
}

bool SameString(const char *a, const char *b) {
    if (a == nullptr || b == nullptr) return a == b;
    return std::strcmp(a, b) == 0;
}

// The games tested on Brimir, hand-written in stv_game_db.cpp.
constexpr const char *kTestedGames[] = {"bakubaku", "colmns97", "puyosun", "diehard",  "gaxeduel",
                                        "cotton2",  "grdforce", "rsgun",   "shienryu", "ffreveng",
                                        "sss",      "sanjeon",  "decathlt"};

// Their hand-written titles, in the same order (not MAME's descriptions).
constexpr const char *kTestedTitles[] = {"Baku Baku Animal",
                                         "Columns '97",
                                         "Puyo Puyo Sun",
                                         "Die Hard Arcade",
                                         "Golden Axe: The Duel",
                                         "Cotton 2",
                                         "Guardian Force",
                                         "Radiant Silvergun",
                                         "Shienryu",
                                         "Final Fight Revenge",
                                         "Steep Slope Sliders",
                                         "DaeJeon! SanJeon SuJeon",
                                         "Decathlete"};

// The generated sets promoted to tested (the generator's kTestedSets; MAME's descriptions as titles).
const std::set<std::string> kPromotedGames = {"dnmtdeka", "ffrevng10", "cottonbm", "groovef", "sokyugrt",
                                              "winterht", "vfkids",    "suikoenb", "elandore", "znpwfv"};

} // namespace

TEST_CASE("ST-V generated database: the pinned stv.cpp gives 119 games", "[stv]") {
    const auto games = detail::GeneratedGames();
    CHECK(games.size() == 119);
    CHECK(GeneratedWhere([](const GameInfo &g) { return g.tested; }) == kPromotedGames);

    CHECK(GeneratedWhere([](const GameInfo &g) { return g.gapFill == 0xFF; }).size() == 115);
    CHECK(GeneratedWhere([](const GameInfo &g) { return g.gapFill == 0x00; }) ==
          std::set<std::string>{"nclubdis", "wwshin", "dfeverg", "slotbatt"});

    CHECK(GeneratedWhere([](const GameInfo &g) { return g.refusal != nullptr; }) ==
          std::set<std::string>{"sfish2", "sfish2j"});

    const std::vector<std::pair<std::string, uint32_t>> keys = {
        {"astrass", 0x052e2901},  {"elandore", 0x05226d41}, {"ffrevng10", 0x0524ac01}, {"ffreveng", 0x0524ac01},
        {"rsgun", 0x05272d01},    {"sss", 0x052b6901},      {"twcup98", 0x05200913},   {"twsoc98", 0x05200913}};
    std::set<std::string> cryptNames;
    for (const auto &[name, key] : keys) {
        cryptNames.insert(name);
        const GameInfo *game = Generated(name);
        REQUIRE(game != nullptr);
        CHECK(game->cryptKey == key);
    }
    CHECK(GeneratedWhere([](const GameInfo &g) { return g.chip == Chip::Crypt315_5881; }) == cryptNames);
    CHECK(GeneratedWhere([](const GameInfo &g) { return g.chip == Chip::Comp315_5838; }) ==
          std::set<std::string>{"decathlt", "decathlto"});

    CHECK(GeneratedWhere([](const GameInfo &g) { return g.controls == Controls::SixButtons; }) ==
          std::set<std::string>{"astrass", "elandore", "ffrevng10", "ffreveng", "gaxeduel", "groovef", "suikoenb"});
    CHECK(GeneratedWhere([](const GameInfo &g) { return g.controls == Controls::RadiantSilvergun; }) ==
          std::set<std::string>{"rsgun", "batmanfr"});
    CHECK(GeneratedWhere([](const GameInfo &g) {
              return g.eeprom.file != nullptr && g.eeprom.load == Load::WordSwap;
          }) == std::set<std::string>{"pclubsc5", "tsuribor"});

    const std::vector<std::pair<std::string, std::string>> parents = {
        {"dnmtdeka", "diehard"},    {"sanjeon", "sasissu"},  {"ffrevng10", "ffreveng"},
        {"decathlto", "decathlt"},  {"tatacot", "critcrsh"}, {"sfish2j", "sfish2"}};
    for (const auto &[name, parent] : parents) {
        const GameInfo *game = Generated(name);
        REQUIRE(game != nullptr);
        REQUIRE(game->parent != nullptr);
        CHECK(game->parent == parent);
    }
    const GameInfo *sfish2 = Generated("sfish2");
    REQUIRE(sfish2 != nullptr);
    CHECK(sfish2->parent == nullptr);

    const std::vector<std::pair<std::string, std::string>> notices = {
        {"nameclub", "the Print Club camera and printer and the 317-0229 protection chip"},
        {"batmanfr", "Batman Forever's extra sound board (no music or effects)"},
        {"kiwames", "a mahjong control panel"}};
    for (const auto &[name, notice] : notices) {
        const GameInfo *game = Generated(name);
        REQUIRE(game != nullptr);
        REQUIRE(game->missingHardware != nullptr);
        CHECK(game->missingHardware == notice);
    }

    const GameInfo *myfairld = Generated("myfairld");
    const GameInfo *astrass = Generated("astrass");
    REQUIRE(myfairld != nullptr);
    REQUIRE(astrass != nullptr);
    CHECK(myfairld->mameNotWorking);
    CHECK_FALSE(astrass->mameNotWorking);
}

TEST_CASE("ST-V generated database: the 13 tested games are generated as written", "[stv]") {
    for (const char *name : kTestedGames) {
        INFO(name);
        const GameInfo *written = FindGame(name);
        const GameInfo *generated = Generated(name);
        REQUIRE(written != nullptr);
        REQUIRE(generated != nullptr);

        REQUIRE(generated->roms.size() == written->roms.size());
        for (size_t i = 0; i < written->roms.size(); ++i) {
            INFO("roms[" << i << "]");
            const RomEntry &a = generated->roms[i];
            const RomEntry &b = written->roms[i];
            CHECK(std::strcmp(a.file, b.file) == 0);
            CHECK(a.offset == b.offset);
            CHECK(a.size == b.size);
            CHECK(a.crc32 == b.crc32);
            CHECK(a.load == b.load);
        }
        CHECK(std::equal(generated->regions.begin(), generated->regions.end(), written->regions.begin(),
                         written->regions.end()));
        CHECK(generated->controls == written->controls);
        CHECK(generated->chip == written->chip);
        CHECK(generated->cryptKey == written->cryptKey);
        CHECK(generated->rotation == written->rotation);
        CHECK(SameString(generated->eeprom.file, written->eeprom.file));
        CHECK(generated->eeprom.crc32 == written->eeprom.crc32);
        CHECK(generated->eeprom.load == written->eeprom.load);
        CHECK(generated->scramble == written->scramble);
        CHECK(generated->missingHardware == nullptr);
        CHECK(generated->refusal == nullptr);
    }
}

TEST_CASE("ST-V game database: the 13 tested games keep their hand-written entries", "[stv]") {
    const auto games = AllGames();
    CHECK(games.size() == 119);
    CHECK(std::count_if(games.begin(), games.end(), [](const GameInfo &g) { return g.tested; }) == 23);

    REQUIRE(games.size() >= std::size(kTestedGames));
    for (size_t i = 0; i < std::size(kTestedGames); ++i) {
        INFO(kTestedGames[i]);
        const GameInfo &game = games[i];
        CHECK(std::string_view(game.shortName) == kTestedGames[i]);
        CHECK(game.tested);
        CHECK(FindGame(kTestedGames[i]) == &game);
        CHECK(std::string_view(game.title) == kTestedTitles[i]);
        CHECK(game.gapFill == 0x00);
        CHECK(game.missingHardware == nullptr);
        CHECK(game.refusal == nullptr);
    }

    const GameInfo *sanjeon = FindGame("sanjeon");
    REQUIRE(sanjeon != nullptr);
    REQUIRE(sanjeon->parent != nullptr);
    CHECK(std::string_view(sanjeon->parent) == "sasissu");

    std::set<std::string> names;
    for (const GameInfo &game : games) {
        INFO(game.shortName);
        CHECK(names.insert(game.shortName).second);
    }
}

// The merge drops a generated entry whose name a hand-written one has: a promoted set must not be one of the thirteen,
// or its promotion would be lost silently (the hand-written entry would take its place).
TEST_CASE("ST-V game database: no generated tested entry shares its name with a hand-written one", "[stv]") {
    size_t promoted = 0;
    for (const GameInfo &generated : detail::GeneratedGames()) {
        if (!generated.tested) continue;
        ++promoted;
        INFO(generated.shortName);
        for (const char *name : kTestedGames) CHECK(std::string_view(name) != generated.shortName);
        const GameInfo *game = FindGame(generated.shortName);
        REQUIRE(game != nullptr);
        CHECK(game->tested);
        CHECK(std::string_view(game->title) == generated.title);
        CHECK(game->refusal == nullptr);
    }
    CHECK(promoted == kPromotedGames.size());
}

TEST_CASE("ST-V notice: the text for each kind of game", "[stv]") {
    const auto notice = [](const char *name) {
        const GameInfo *game = FindGame(name);
        REQUIRE(game != nullptr);
        return UntestedNotice(*game);
    };
    CHECK(notice("bakubaku") == "");
    // decathlt is tested and MACHINE_NOT_WORKING in MAME: still no notice
    REQUIRE(FindGame("decathlt") != nullptr);
    CHECK(FindGame("decathlt")->mameNotWorking);
    CHECK(notice("decathlt") == "");
    for (const char *name : kTestedGames) {
        INFO(name);
        CHECK(notice(name) == "");
    }
    for (const std::string &name : kPromotedGames) {
        INFO(name);
        CHECK(notice(name.c_str()) == "");
    }
    CHECK(notice("astrass") == "Untested ST-V game: Astra SuperStars (J 980514 V1.002). It may not run correctly.");
    CHECK(notice("myfairld") ==
          "Untested ST-V game: Virtual Mahjong 2 - My Fair Lady (J 980608 V1.000). It may not run correctly. MAME also "
          "lists it as not working. Needs a mahjong control panel, which Brimir does not emulate.");
    CHECK(notice("pclove") ==
          "Untested ST-V game: Print Club LoveLove (J 970421 V1.000). It may not run correctly. MAME also lists it as "
          "not working. Needs the Print Club camera and printer and the 317-0231 protection chip, which Brimir does not "
          "emulate.");
    CHECK(notice("batmanfr") ==
          "Untested ST-V game: Batman Forever (JUE 960507 V1.000). It may not run correctly. Needs Batman Forever's "
          "extra sound board (no music or effects), which Brimir does not emulate.");
}

// The untested notice is set after the rotation hint at load and would replace it: no game may need both
TEST_CASE("ST-V game database: no untested game is rotated", "[stv]") {
    for (const GameInfo &game : AllGames()) {
        if (game.tested) continue;
        INFO(game.shortName);
        CHECK(game.rotation == 0);
    }
    REQUIRE(FindGame("shienryu") != nullptr);
    CHECK(FindGame("shienryu")->tested);
    CHECK(FindGame("shienryu")->rotation != 0);
}

TEST_CASE("ST-V game database: every game is well formed and writes no image byte twice", "[stv]") {
    constexpr size_t kRegionSize = 0x3000000; // ROM_REGION32_BE( 0x3000000, "cart", ... )
    // Sets allowed to write a cartridge byte twice (name, with the stv.cpp line of the ROM_START): none in the pinned
    // driver.
    const std::set<std::string> overlapAllowed = {};

    std::vector<uint8_t> written(kRegionSize);
    for (const GameInfo &game : AllGames()) {
        INFO(game.shortName);
        CHECK(FindGame(game.shortName) == &game);
        CHECK(std::string(game.title) != "");

        CHECK_FALSE(game.regions.empty());
        CHECK(std::any_of(game.regions.begin(), game.regions.end(), [](Region r) {
            return r == Region::Japan || r == Region::USA || r == Region::Europe || r == Region::Taiwan;
        }));

        REQUIRE_FALSE(game.roms.empty());
        CHECK(game.roms.front().load != Load::Reload);

        std::fill(written.begin(), written.end(), uint8_t{0});
        size_t outside = 0, twice = 0;
        size_t firstBad = 0;
        Load previous = Load::Plain;
        for (size_t i = 0; i < game.roms.size(); ++i) {
            const RomEntry &rom = game.roms[i];
            INFO(rom.file << " at 0x" << std::hex << rom.offset);
            CHECK(rom.size > 0);
            Load load = rom.load;
            if (load == Load::Reload) {
                REQUIRE(i > 0);
                CHECK(std::string(rom.file) == game.roms[i - 1].file);
                CHECK(rom.crc32 == game.roms[i - 1].crc32);
                load = previous;
            }
            previous = load;
            const size_t step = load == Load::Byte16 ? 2 : 1;
            for (size_t n = 0; n < rom.size; ++n) {
                const size_t at = size_t(rom.offset) + step * n;
                if (at >= kRegionSize) {
                    if (outside++ == 0 && twice == 0) firstBad = at;
                } else if (written[at]++ != 0) {
                    if (twice++ == 0 && outside == 0) firstBad = at;
                }
            }
        }
        INFO("first bad byte at 0x" << std::hex << firstBad);
        CHECK(outside == 0);
        if (!overlapAllowed.contains(game.shortName)) CHECK(twice == 0);

        if (game.parent != nullptr) {
            const GameInfo *parent = FindGame(game.parent);
            REQUIRE(parent != nullptr);
            CHECK(parent->parent == nullptr);
        }
        CHECK((game.gapFill == 0x00 || game.gapFill == 0xFF));
        CHECK((game.eeprom.load == Load::Plain || game.eeprom.load == Load::WordSwap));
        CHECK((game.cryptKey != 0) == (game.chip == Chip::Crypt315_5881));
    }
    CHECK(FindGame("nosuchgame") == nullptr);
}

// A zip holding a disc sheet or image is a Saturn disc zip unless it is an ST-V set: no ST-V file may look like one
TEST_CASE("ST-V database: no ROM file looks like a disc image", "[stv]") {
    for (const GameInfo &game : AllGames()) {
        INFO(game.shortName);
        for (const RomEntry &rom : game.roms) {
            INFO(rom.file);
            CHECK_FALSE(IsDiscImageName(rom.file));
        }
        if (game.eeprom.file != nullptr) {
            INFO(game.eeprom.file);
            CHECK_FALSE(IsDiscImageName(game.eeprom.file));
        }
    }
    // The check itself: any case, never .bin
    CHECK(IsDiscImageName("a.CuE"));
    CHECK(IsDiscImageName("game.chd"));
    CHECK_FALSE(IsDiscImageName("track01.bin"));
    CHECK_FALSE(IsDiscImageName("chd"));
    CHECK_FALSE(IsDiscImageName("a.cue.txt"));
}
