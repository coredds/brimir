// stv_db_gen (tools/stv_db_gen): the parser of MAME's stv.cpp ROM definitions and GAME lines, the hand table and the
// emitter, on an excerpt and on the pinned vendor/mame/stv.cpp.

#include "catch_amalgamated.hpp"

#include <stv_db_emit.hpp>
#include <stv_db_parse.hpp>
#include <stv_db_table.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

using namespace brimir::stvgen;
using Catch::Matchers::ContainsSubstring;

namespace {

// Line numbers in the tests count from the raw string's first line = 1.
constexpr std::string_view kExcerpt = R"stv(ROM_START( testset )
	STV_BIOS
	ROM_REGION32_BE( 0x3000000, "cart", ROMREGION_ERASEFF ) /* SH2 code */
	ROM_LOAD16_BYTE( "ic13.bin", 0x0000001, 0x0080000, CRC(11111111) SHA1(0123456789abcdef0123456789abcdef01234567) )
	ROM_RELOAD( 0x0100001, 0x0080000 )
	ROM_RELOAD_PLAIN( 0x0200000, 0x0080000 )
//  ROM_LOAD16_WORD_SWAP( "gone.2", 0x0400000, 0x0400000, CRC(22222222) SHA1(0123456789abcdef0123456789abcdef01234567) )
	ROM_LOAD16_WORD_SWAP( "ic2", 0x0400000, 0x0400000, BAD_DUMP CRC(33333333) SHA1(0123456789abcdef0123456789abcdef01234567) ) // tests bad
	ROM_LOAD( "ic3", 0x0800000, 0x0200000, CRC(44444444) SHA1(0123456789abcdef0123456789abcdef01234567) )
	ROM_LOAD16_WORD_SWAP( "12", 0x2c00000, 0x400000, NO_DUMP )
	ROM_REGION( 0x400, "plds", ROMREGION_ERASE00 )
	ROM_LOAD( "315-6055.ic12", 0x000, 0x117, NO_DUMP )
	ROM_REGION16_BE( 0x80, "eeprom", 0 ) // preconfigured to 1 player
	ROM_LOAD16_WORD_SWAP( "testset.nv", 0x0000, 0x0080, CRC(55555555) SHA1(0123456789abcdef0123456789abcdef01234567) )
	ROM_PARAMETER( ":315_5881:key", "052e2901" )
ROM_END
GAME( 1998, testset, stvbios, stv_5881, stv6b, stv_state, init_stv, ROT270, "Sega", "Test Set (JUET 980514 V1.002)", MACHINE_IMPERFECT_SOUND | MACHINE_NOT_WORKING )
GAMEL(1995, testclon, testset, critcrsh, critcrsh, stv_state, init_stv, ROT0, "Sega", "Test Clone (EA 951204 V1.000)", 0, layout_critcrsh )
)stv";

// The excerpt with its first occurrence of from replaced by to.
std::string Replaced(std::string_view from, std::string_view to) {
    std::string text(kExcerpt);
    const size_t pos = text.find(from);
    REQUIRE(pos != std::string::npos);
    text.replace(pos, from.size(), to);
    return text;
}

// Offset of the start of 1-based line n in the excerpt.
size_t LineStart(int n) {
    size_t pos = 0;
    for (int i = 1; i < n; ++i) {
        pos = kExcerpt.find('\n', pos);
        REQUIRE(pos != std::string_view::npos);
        ++pos;
    }
    return pos;
}

// The excerpt with line n replaced by text (an empty text with replace removes the line).
std::string WithLine(int n, std::string_view text) {
    const size_t start = LineStart(n);
    const size_t end = kExcerpt.find('\n', start) + 1;
    std::string out(kExcerpt);
    out.replace(start, end - start, text.empty() ? std::string() : std::string(text) + "\n");
    return out;
}

// The excerpt with text inserted as a new line after line n.
std::string WithLineAfter(int n, std::string_view text) {
    const size_t start = LineStart(n + 1);
    std::string out(kExcerpt);
    out.insert(start, std::string(text) + "\n");
    return out;
}

std::string ErrorOf(const std::string &source) {
    try {
        ParseDriver(source);
    } catch (const SourceError &e) {
        return e.what();
    }
    FAIL("ParseDriver did not throw SourceError");
    return {};
}

void CheckRom(const RomLine &rom, std::string_view file, uint32_t offset, uint32_t size, uint32_t crc32,
              RomMacro macro) {
    CHECK(rom.file == file);
    CHECK(rom.offset == offset);
    CHECK(rom.size == size);
    CHECK(rom.crc32 == crc32);
    CHECK(rom.macro == macro);
}

} // namespace

TEST_CASE("stv_db_gen parse: the cart region's load macros", "[stv-db-gen]") {
    const Driver driver = ParseDriver(kExcerpt);
    REQUIRE(driver.romSets.size() == 1);
    const RomSet &set = driver.romSets[0];
    CHECK(set.name == "testset");
    CHECK(set.line == 1);
    CHECK(set.hasCart);
    CHECK(set.cartFill == 0xFF);
    REQUIRE(set.cart.size() == 5);
    CheckRom(set.cart[0], "ic13.bin", 0x1, 0x80000, 0x11111111, RomMacro::Load16Byte);
    CHECK(set.cart[0].line == 4);
    // BAD_DUMP keeps its CRC
    CheckRom(set.cart[3], "ic2", 0x400000, 0x400000, 0x33333333, RomMacro::Load16WordSwap);
    CheckRom(set.cart[4], "ic3", 0x800000, 0x200000, 0x44444444, RomMacro::Load);
}

TEST_CASE("stv_db_gen parse: ROM_RELOAD and ROM_RELOAD_PLAIN repeat the previous file", "[stv-db-gen]") {
    const Driver driver = ParseDriver(kExcerpt);
    REQUIRE(driver.romSets.size() == 1);
    const RomSet &set = driver.romSets[0];
    REQUIRE(set.cart.size() == 5);
    CheckRom(set.cart[1], "ic13.bin", 0x100001, 0x80000, 0x11111111, RomMacro::Reload);
    CHECK(set.cart[1].line == 5);
    CheckRom(set.cart[2], "ic13.bin", 0x200000, 0x80000, 0x11111111, RomMacro::ReloadPlain);
    CHECK(set.cart[2].line == 6);
}

TEST_CASE("stv_db_gen parse: comments, NO_DUMP and other regions are skipped", "[stv-db-gen]") {
    const Driver driver = ParseDriver(kExcerpt);
    REQUIRE(driver.romSets.size() == 1);
    const RomSet &set = driver.romSets[0];
    for (const RomLine &rom : set.cart) {
        CHECK(rom.file != "gone.2");
        CHECK(rom.file != "12");
        CHECK(rom.file != "315-6055.ic12");
    }
    REQUIRE(set.eeprom.has_value());
    CHECK(set.eeprom->file != "315-6055.ic12");
}

TEST_CASE("stv_db_gen parse: ROMREGION flags give the cart fill", "[stv-db-gen]") {
    SECTION("ROMREGION_ERASE00") {
        const Driver driver = ParseDriver(Replaced("ROMREGION_ERASEFF", "ROMREGION_ERASE00"));
        REQUIRE(driver.romSets.size() == 1);
        CHECK(driver.romSets[0].hasCart);
        CHECK(driver.romSets[0].cartFill == 0x00);
    }
    SECTION("no flag") {
        const Driver driver = ParseDriver(Replaced("ROMREGION_ERASEFF", "0"));
        REQUIRE(driver.romSets.size() == 1);
        CHECK(driver.romSets[0].hasCart);
        CHECK(driver.romSets[0].cartFill == 0x00);
    }
}

TEST_CASE("stv_db_gen parse: the eeprom region and the 315-5881 key", "[stv-db-gen]") {
    const Driver driver = ParseDriver(kExcerpt);
    REQUIRE(driver.romSets.size() == 1);
    const RomSet &set = driver.romSets[0];
    REQUIRE(set.eeprom.has_value());
    CheckRom(*set.eeprom, "testset.nv", 0, 0x80, 0x55555555, RomMacro::Load16WordSwap);
    CHECK(set.eeprom->line == 14);
    REQUIRE(set.key5881.has_value());
    CHECK(*set.key5881 == 0x052e2901);
}

TEST_CASE("stv_db_gen parse: GAME and GAMEL lines", "[stv-db-gen]") {
    const Driver driver = ParseDriver(kExcerpt);
    REQUIRE(driver.games.size() == 2);
    const GameLine &game = driver.games[0];
    CHECK(game.year == 1998);
    CHECK(game.name == "testset");
    CHECK(game.parent == "stvbios");
    CHECK(game.machine == "stv_5881");
    CHECK(game.input == "stv6b");
    CHECK(game.stateClass == "stv_state");
    CHECK(game.init == "init_stv");
    CHECK(game.rotation == "ROT270");
    CHECK(game.company == "Sega");
    CHECK(game.description == "Test Set (JUET 980514 V1.002)");
    CHECK(game.flags == std::vector<std::string>{"MACHINE_IMPERFECT_SOUND", "MACHINE_NOT_WORKING"});
    CHECK_FALSE(game.gamel);
    CHECK(game.line == 17);

    const GameLine &clone = driver.games[1];
    CHECK(clone.gamel);
    CHECK(clone.year == 1995);
    CHECK(clone.name == "testclon");
    CHECK(clone.parent == "testset");
    CHECK(clone.machine == "critcrsh");
    CHECK(clone.rotation == "ROT0");
    CHECK(clone.description == "Test Clone (EA 951204 V1.000)");
    CHECK(clone.flags.empty());
    CHECK(clone.line == 18);
}

TEST_CASE("stv_db_gen parse: unknown or malformed constructs are errors naming the set and line", "[stv-db-gen]") {
    SECTION("an unknown macro in the cart region") {
        const std::string source = WithLine(9, "\tROM_COPY( \"cart\", 0, 0, 0x100 )");
        REQUIRE_THROWS_AS(ParseDriver(source), SourceError);
        const std::string what = ErrorOf(source);
        CHECK_THAT(what, ContainsSubstring("stv.cpp:9: testset:"));
        CHECK_THAT(what, ContainsSubstring("ROM_COPY"));
    }
    SECTION("ROM_RELOAD as the first cart line") {
        const std::string source = WithLine(4, "\tROM_RELOAD( 0x0100001, 0x0080000 )");
        REQUIRE_THROWS_AS(ParseDriver(source), SourceError);
        const std::string what = ErrorOf(source);
        CHECK_THAT(what, ContainsSubstring("stv.cpp:4: testset:"));
        CHECK_THAT(what, ContainsSubstring("ROM_RELOAD"));
    }
    SECTION("a cart region of another size") {
        const std::string source = Replaced("0x3000000", "0x2000000");
        REQUIRE_THROWS_AS(ParseDriver(source), SourceError);
        const std::string what = ErrorOf(source);
        CHECK_THAT(what, ContainsSubstring("stv.cpp:3: testset:"));
        CHECK_THAT(what, ContainsSubstring("cart"));
    }
    SECTION("a second load in the eeprom region") {
        const std::string source = WithLineAfter(
            14, "\tROM_LOAD( \"second.nv\", 0x0000, 0x0080, CRC(66666666) SHA1(0123456789abcdef0123456789abcdef01234567) )");
        REQUIRE_THROWS_AS(ParseDriver(source), SourceError);
        const std::string what = ErrorOf(source);
        CHECK_THAT(what, ContainsSubstring("stv.cpp:15: testset:"));
        CHECK_THAT(what, ContainsSubstring("eeprom"));
    }
    SECTION("ROM_END missing") {
        const std::string source = WithLine(16, "");
        REQUIRE_THROWS_AS(ParseDriver(source), SourceError);
        const std::string what = ErrorOf(source);
        CHECK_THAT(what, ContainsSubstring("testset:"));
        CHECK_THAT(what, ContainsSubstring("ROM_END"));
    }
    SECTION("a preprocessor conditional around cart lines") {
        const std::string source = WithLine(
            9, "#if 0\n"
               "\tROM_LOAD( \"x\", 0x0800000, 0x0200000, CRC(66666666) SHA1(0123456789abcdef0123456789abcdef01234567) )\n"
               "#else\n"
               "\tROM_LOAD( \"ic3\", 0x0800000, 0x0200000, CRC(44444444) SHA1(0123456789abcdef0123456789abcdef01234567) )\n"
               "#endif");
        REQUIRE_THROWS_AS(ParseDriver(source), SourceError);
        const std::string what = ErrorOf(source);
        CHECK_THAT(what, ContainsSubstring("stv.cpp:9: testset:"));
        CHECK_THAT(what, ContainsSubstring("#if"));
    }
    SECTION("an unknown macro at the ROM_START level") {
        const std::string source = WithLineAfter(2, "\tROM_FOO( 1 )");
        REQUIRE_THROWS_AS(ParseDriver(source), SourceError);
        const std::string what = ErrorOf(source);
        CHECK_THAT(what, ContainsSubstring("stv.cpp:3: testset:"));
        CHECK_THAT(what, ContainsSubstring("ROM_FOO"));
    }
    SECTION("a decimal number with a leading zero (octal in C)") {
        const std::string source = Replaced("\"ic3\", 0x0800000", "\"ic3\", 0100");
        REQUIRE_THROWS_AS(ParseDriver(source), SourceError);
        const std::string what = ErrorOf(source);
        CHECK_THAT(what, ContainsSubstring("stv.cpp:9: testset:"));
        CHECK_THAT(what, ContainsSubstring("0100"));
    }
}

namespace {

// kExcerpt plus a copy of its ROM_START block named testclon (without the 315-5881 key: testclon's machine has none).
std::string ExcerptWithClone() {
    std::string block(kExcerpt.substr(0, LineStart(17)));
    const std::string_view start = "ROM_START( testset )";
    block.replace(block.find(start), start.size(), "ROM_START( testclon )");
    const size_t key = block.find("\tROM_PARAMETER");
    REQUIRE(key != std::string::npos);
    block.erase(key, block.find('\n', key) + 1 - key);
    return std::string(kExcerpt) + block;
}

// One valid game and its ROM set, built in code; the mapping tests change one field per case.
Driver OneGame() {
    RomSet set;
    set.name = "onegame";
    set.line = 10;
    set.hasCart = true;
    set.cartFill = 0xFF;
    set.cart.push_back(RomLine{"ic13", 0x0000001, 0x0080000, 0x11111111, RomMacro::Load16Byte, 12});
    set.cart.push_back(RomLine{"ic2", 0x0400000, 0x0400000, 0x22222222, RomMacro::Load16WordSwap, 13});
    GameLine game;
    game.year = 1996;
    game.name = "onegame";
    game.parent = "stvbios";
    game.machine = "stv";
    game.input = "stv";
    game.stateClass = "stv_state";
    game.init = "init_stv";
    game.rotation = "ROT0";
    game.company = "Sega";
    game.description = "One Game (J 960101 V1.000)";
    game.flags = {"MACHINE_IMPERFECT_SOUND"};
    game.line = 20;
    Driver driver;
    driver.romSets.push_back(set);
    driver.games.push_back(game);
    return driver;
}

// Synthetic drivers hold none of the hand table's tested sets: they map with an empty tested list.
const std::vector<std::string_view> kNoTested;

std::string MapErrorOf(const Driver &driver) {
    try {
        MapDriver(driver, kNoTested);
    } catch (const SourceError &e) {
        return e.what();
    }
    FAIL("MapDriver did not throw SourceError");
    return {};
}

const GenGame &Named(const std::vector<GenGame> &games, std::string_view name) {
    const auto it = std::find_if(games.begin(), games.end(), [&](const GenGame &g) { return g.shortName == name; });
    REQUIRE(it != games.end());
    return *it;
}

size_t Count(std::string_view text, std::string_view what) {
    size_t count = 0;
    for (size_t pos = text.find(what); pos != std::string_view::npos; pos = text.find(what, pos + what.size())) {
        ++count;
    }
    return count;
}

} // namespace

TEST_CASE("stv_db_gen map: the excerpt's games", "[stv-db-gen]") {
    const std::vector<GenGame> games = MapDriver(ParseDriver(ExcerptWithClone()), kNoTested);
    REQUIRE(games.size() == 2);

    const GenGame &set = Named(games, "testset");
    CHECK(set.title == "Test Set (JUET 980514 V1.002)");
    CHECK(set.parent.empty());
    CHECK(set.chip == "Crypt315_5881");
    CHECK(set.cryptKey == 0x052e2901);
    CHECK(set.controls == "SixButtons");
    CHECK(set.rotation == 270);
    CHECK(set.regions == std::vector<std::string>{"Japan", "USA", "Europe", "Taiwan"});
    CHECK_FALSE(set.regionsGuessed);
    CHECK(set.mameNotWorking);
    CHECK(set.gapFill == 0xFF);
    std::vector<std::string> loads;
    for (const GenRom &rom : set.roms) loads.push_back(rom.load);
    CHECK(loads == std::vector<std::string>{"Byte16", "Reload", "Plain", "WordSwap", "Plain"});
    CHECK(set.eepromFile == "testset.nv");
    CHECK(set.eepromCrc == 0x55555555);
    CHECK(set.eepromLoad == "WordSwap");
    CHECK(set.missingHardware.empty());
    CHECK(set.refusal.empty());

    const GenGame &clone = Named(games, "testclon");
    CHECK(clone.parent == "testset");
    CHECK(clone.regions == std::vector<std::string>{"Europe", "Asia"});
    CHECK(clone.missingHardware == "its special controls");
    CHECK(Count(clone.missingHardware, "its special controls") == 1);
    CHECK(clone.controls == "ThreeButtons");
    CHECK(clone.chip == "None");
    CHECK(clone.cryptKey == 0);
    CHECK_FALSE(clone.mameNotWorking);
}

TEST_CASE("stv_db_gen map: regions from the description", "[stv-db-gen]") {
    CHECK(RegionsFromDescription("Funky Head Boxers (JUETBKAL 951218 V1.000)") ==
          std::vector<std::string>{"Japan", "USA", "Europe", "Taiwan", "Brazil", "Korea", "Asia", "LatinAmerica"});
    CHECK(RegionsFromDescription("Print Club 2 Felix The Cat (Rev. A) (J 970415 V1.100)") ==
          std::vector<std::string>{"Japan"});
    CHECK(RegionsFromDescription("Print Club 2 '97 Winter Ver (J 971017 V1.100, set 1)") ==
          std::vector<std::string>{"Japan"});
    CHECK(RegionsFromDescription("Fantasy Zone (medal game, REV.A) (J 990202 V1.000)") ==
          std::vector<std::string>{"Japan"});
    CHECK(RegionsFromDescription("ST-V BIOS").empty());

    SECTION("a clone without codes gets its parent's") {
        Driver driver = OneGame();
        driver.games[0].description = "One Game (UE 960101 V1.000)";
        RomSet set = driver.romSets[0];
        set.name = "oneclone";
        driver.romSets.push_back(set);
        GameLine clone = driver.games[0];
        clone.name = "oneclone";
        clone.parent = "onegame";
        clone.description = "One Game (prototype)";
        driver.games.push_back(clone);
        const std::vector<GenGame> games = MapDriver(driver, kNoTested);
        const GenGame &mapped = Named(games, "oneclone");
        CHECK(mapped.regions == std::vector<std::string>{"USA", "Europe"});
        CHECK_FALSE(mapped.regionsGuessed);
    }
    SECTION("a root without codes gets Japan, guessed") {
        Driver driver = OneGame();
        driver.games[0].description = "One Game";
        const std::vector<GenGame> games = MapDriver(driver, kNoTested);
        REQUIRE(games.size() == 1);
        CHECK(games[0].regions == std::vector<std::string>{"Japan"});
        CHECK(games[0].regionsGuessed);
    }
}

TEST_CASE("stv_db_gen map: notices combine without repeats", "[stv-db-gen]") {
    SECTION("class and machine") {
        Driver driver = OneGame();
        driver.games[0].stateClass = "stvpc_state";
        driver.games[0].machine = "stv_0231";
        const std::vector<GenGame> games = MapDriver(driver, kNoTested);
        REQUIRE(games.size() == 1);
        CHECK(games[0].missingHardware == "the Print Club camera and printer and the 317-0231 protection chip");
        CHECK(games[0].chip == "None");
    }
    SECTION("machine and input") {
        Driver driver = OneGame();
        driver.games[0].machine = "hopper";
        driver.games[0].input = "micrombc";
        const std::vector<GenGame> games = MapDriver(driver, kNoTested);
        REQUIRE(games.size() == 1);
        CHECK(games[0].missingHardware == "a medal hopper and its controls");
    }
}

TEST_CASE("stv_db_gen map: unknown hand-table inputs are errors", "[stv-db-gen]") {
    Driver driver = OneGame();
    std::string name;
    SECTION("machine") {
        driver.games[0].machine = name = "stv_9999";
    }
    SECTION("input") {
        driver.games[0].input = name = "lightgun";
    }
    SECTION("init") {
        driver.games[0].init = name = "init_newgame";
    }
    SECTION("state class") {
        driver.games[0].stateClass = name = "stvnew_state";
    }
    SECTION("rotation") {
        driver.games[0].rotation = name = "ROT45";
    }
    SECTION("a 315-5881 key on another machine") {
        driver.romSets[0].key5881 = 0x052e2901;
        name = "key";
    }
    SECTION("stv_5881 without a key") {
        driver.games[0].machine = name = "stv_5881";
    }
    SECTION("stvcd not on the exceptions list") {
        driver.games[0].machine = name = "stvcd";
    }
    SECTION("a GAME without ROM_START") {
        GameLine game = driver.games[0];
        game.name = name = "noroms";
        driver.games.push_back(game);
    }
    SECTION("a ROM_START without GAME") {
        RomSet set = driver.romSets[0];
        set.name = name = "nogame";
        driver.romSets.push_back(set);
    }
    SECTION("an unknown parent") {
        driver.games[0].parent = name = "nosuchset";
    }
    REQUIRE_THROWS_AS(MapDriver(driver, kNoTested), SourceError);
    CHECK_THAT(MapErrorOf(driver), ContainsSubstring(name));
}

TEST_CASE("stv_db_gen emit: the source text", "[stv-db-gen]") {
    GenGame game;
    game.shortName = "testset";
    game.title = "Test \"Set\" (JUET 980514 V1.002)";
    game.regions = {"Japan", "Taiwan"};
    game.controls = "SixButtons";
    game.chip = "Crypt315_5881";
    game.cryptKey = 0x052e2901;
    game.rotation = 270;
    game.roms = {GenRom{"ic13.bin", 0x1, 0x80000, 0x11111111, "Byte16"},
                 GenRom{"ic2", 0x400000, 0x400000, 0x33333333, "WordSwap"}};
    game.eepromFile = "testset.nv";
    game.eepromCrc = 0x55555555;
    game.eepromLoad = "WordSwap";
    game.mameNotWorking = true;
    game.gapFill = 0xFF;
    const std::string text = EmitGeneratedSource({game}, "6743eb674d0754dbbb0726c153d5ef49d84ef67c");
    CHECK_THAT(text, ContainsSubstring(".shortName = \"testset\""));
    CHECK_THAT(text, ContainsSubstring("\"Test \\\"Set\\\" (JUET 980514 V1.002)\""));
    CHECK_THAT(text, ContainsSubstring("Load::Byte16"));
    CHECK_THAT(text, ContainsSubstring("Region::Taiwan"));
    CHECK_THAT(text, ContainsSubstring("Chip::Crypt315_5881"));
    CHECK_THAT(text, ContainsSubstring(".gapFill = 0xff"));
    const size_t eeprom = text.find(".eeprom = ");
    REQUIRE(eeprom != std::string::npos);
    const std::string eepromInit = text.substr(eeprom, text.find('}', eeprom) - eeprom);
    CHECK_THAT(eepromInit, ContainsSubstring("\"testset.nv\""));
    CHECK_THAT(eepromInit, ContainsSubstring("Load::WordSwap"));
    CHECK_THAT(text, ContainsSubstring("6743eb6"));
    CHECK(text.find('\r') == std::string::npos);
    REQUIRE_FALSE(text.empty());
    CHECK(text.back() == '\n');
    CHECK(EmitGeneratedSource({game}, "6743eb674d0754dbbb0726c153d5ef49d84ef67c") == text);
    CHECK_THAT(text, ContainsSubstring(".tested = false,"));
    game.tested = true;
    CHECK_THAT(EmitGeneratedSource({game}, "6743eb674d0754dbbb0726c153d5ef49d84ef67c"),
               ContainsSubstring(".tested = true,"));
}

TEST_CASE("stv_db_gen map: the tested list", "[stv-db-gen]") {
    using Names = std::vector<std::string_view>;
    SECTION("a listed set is tested, the others are not") {
        Driver driver = OneGame();
        driver.romSets.push_back(driver.romSets[0]);
        driver.romSets[1].name = "other";
        driver.games.push_back(driver.games[0]);
        driver.games[1].name = "other";
        const Names tested = {"onegame"};
        const std::vector<GenGame> games = MapDriver(driver, tested);
        CHECK(Named(games, "onegame").tested);
        CHECK_FALSE(Named(games, "other").tested);
        CHECK_FALSE(Named(MapDriver(driver, kNoTested), "onegame").tested);
    }
    SECTION("a listed set that is not a game of the driver is an error") {
        const Names tested = {"nosuchset"};
        std::string error;
        try {
            MapDriver(OneGame(), tested);
        } catch (const SourceError &e) {
            error = e.what();
        }
        CHECK_THAT(error, ContainsSubstring("nosuchset"));
        CHECK_THAT(error, ContainsSubstring("tested"));
    }
    SECTION("a refused set cannot be tested") {
        Driver driver = OneGame();
        driver.romSets[0].name = driver.games[0].name = "sfish2";
        const Names tested = {"sfish2"};
        std::string error;
        try {
            MapDriver(driver, tested);
        } catch (const SourceError &e) {
            error = e.what();
        }
        CHECK_THAT(error, ContainsSubstring("stv.cpp:20: sfish2:"));
        CHECK_THAT(error, ContainsSubstring("refused"));
    }
}

TEST_CASE("stv_db_gen: the pinned stv.cpp parses and maps", "[stv-db-gen]") {
    const std::filesystem::path path = BRIMIR_SOURCE_DIR "/vendor/mame/stv.cpp";
    if (!std::filesystem::exists(path)) SKIP("vendor/mame/stv.cpp is not in this tree");
    std::ifstream file(path, std::ios::binary);
    REQUIRE(file);
    const std::string source{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const Driver driver = ParseDriver(source);
    CHECK(driver.romSets.size() == 120);
    CHECK(driver.games.size() == 120);
    CHECK(std::count_if(driver.games.begin(), driver.games.end(), [](const GameLine &g) { return g.gamel; }) == 2);
    std::vector<GenGame> games;
    REQUIRE_NOTHROW(games = MapDriver(driver));
    CHECK(games.size() == 119);
}
