// stv_db_gen (tools/stv_db_gen): the parser of MAME's stv.cpp ROM definitions and GAME lines, on an excerpt.

#include "catch_amalgamated.hpp"

#include <stv_db_parse.hpp>

#include <cstddef>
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
}
