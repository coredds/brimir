#include "catch_amalgamated.hpp"

#include <ymir/db/game_db.hpp>

TEST_CASE("Dragon Force II requires SH-2 cache emulation", "[game-db][backport]") {
    const auto *info = ymir::db::GetGameInfo("GS-9184", {});
    REQUIRE(info != nullptr);
    CHECK(info->flags == ymir::db::GameInfo::Flags::ForceSH2Cache);
    CHECK(info->GetCartridge() == ymir::db::Cartridge::None);
}

TEST_CASE("Hissatsu! requires SH-2 cache emulation", "[game-db][backport]") {
    // Ymir 62e920af: crash at startup
    const auto *info = ymir::db::GetGameInfo("T-23402G", {});
    REQUIRE(info != nullptr);
    CHECK(info->flags == ymir::db::GameInfo::Flags::ForceSH2Cache);
}

TEST_CASE("No-appointment Gals Olympos requires SH-2 cache emulation", "[game-db][backport]") {
    // Ymir 627e016b: crash during spinning animation
    const auto *info = ymir::db::GetGameInfo("T-4304G", {});
    REQUIRE(info != nullptr);
    CHECK(info->flags == ymir::db::GameInfo::Flags::ForceSH2Cache);
}

TEST_CASE("Game database preserves existing lookups", "[game-db][backport]") {
    using enum ymir::db::GameInfo::Flags;
    const auto *info = ymir::db::GetGameInfo("T-1515G", {});
    REQUIRE(info != nullptr);
    CHECK(info->flags == (Cart_DRAM8Mbit | ForceSH2Cache));

    info = ymir::db::GetGameInfo("MK-81304", {});
    REQUIRE(info != nullptr);
    CHECK(info->flags == (ForceSH2Cache | RelaxedVDP2BitmapCPAccessChecks));

    const auto hash = ymir::MakeXXH128Hash(0xCFA7E24F43C986F7, 0x051DAF831876C5FD);
    info = ymir::db::GetGameInfo("unknown", hash);
    REQUIRE(info != nullptr);
    CHECK(info->flags == Cart_DRAM48Mbit);
    info = ymir::db::GetGameInfo("T-4503G", hash);
    REQUIRE(info != nullptr);
    CHECK(info->flags == ForceSH2Cache);
    CHECK(ymir::db::GetGameInfo("unknown", {}) == nullptr);
}

TEST_CASE("Die Hard Trilogy requires SH-2 cache emulation", "[game-db][backport]") {
    // Ymir 724e803e (Japan), 24192d9c (Europe, USA): black screen at startup
    for (const char *code : {"GS-9123", "T-16103H"}) {
        INFO(code);
        const auto *info = ymir::db::GetGameInfo(code, {});
        REQUIRE(info != nullptr);
        CHECK(info->flags == ymir::db::GameInfo::Flags::ForceSH2Cache);
    }
}

TEST_CASE("Dungeons and Dragons Collection slows down the VDP1", "[game-db][backport]") {
    // Ymir 229a3eab: occasionally glitched sprites
    using enum ymir::db::GameInfo::Flags;
    const auto *info = ymir::db::GetGameInfo("T-1245G", {});
    REQUIRE(info != nullptr);
    CHECK(info->flags == (Cart_DRAM32Mbit | SlowVDP1));
}