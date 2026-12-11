// The ST-V game database: the table generated from MAME's stv.cpp (src/bridge/stv/stv_game_db_generated.cpp) against
// the pinned driver and the hand-written entries of the tested games. Compiled-in tables only, no file access.

#include "catch_amalgamated.hpp"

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

} // namespace

TEST_CASE("ST-V generated database: the pinned stv.cpp gives 119 games", "[stv]") {
    const auto games = detail::GeneratedGames();
    CHECK(games.size() == 119);
    CHECK(GeneratedWhere([](const GameInfo &g) { return g.tested; }).empty());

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
