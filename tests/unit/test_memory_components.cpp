// Brimir Memory Components Tests
// Copyright (C) 2025 coredds
// Licensed under GPL-3.0
//
// Tests for Saturn memory components: IPL ROM and Work RAM
// Using direct hardware access via GetSaturn()->mem

#include "catch_amalgamated.hpp"
#include <brimir/core_wrapper.hpp>
#include <ymir/sys/memory_defs.hpp>

using namespace brimir;
namespace sys = ymir::sys;

TEST_CASE("Memory Components - IPL ROM Size", "[memory][ipl]") {
    CoreWrapper core;
    core.Initialize();
    
    auto* saturn = core.GetSaturn();
    REQUIRE(saturn != nullptr);
    
    SECTION("IPL ROM has correct size") {
        // Source: Saturn documentation - IPL is 512KB
        constexpr size_t expectedSize = 512 * 1024;
        REQUIRE(saturn->mem.IPL.size() == expectedSize);
        REQUIRE(saturn->mem.IPL.size() == sys::kIPLSize);
    }
}

TEST_CASE("Memory Components - Work RAM Low Size", "[memory][wram]") {
    CoreWrapper core;
    core.Initialize();
    
    auto* saturn = core.GetSaturn();
    REQUIRE(saturn != nullptr);
    
    SECTION("Work RAM Low has correct size") {
        // Source: Saturn documentation - Low WRAM is 1MB
        constexpr size_t expectedSize = 1 * 1024 * 1024;
        REQUIRE(saturn->mem.WRAMLow.size() == expectedSize);
        REQUIRE(saturn->mem.WRAMLow.size() == sys::kWRAMLowSize);
    }
}

TEST_CASE("Memory Components - Work RAM High Size", "[memory][wram]") {
    CoreWrapper core;
    core.Initialize();
    
    auto* saturn = core.GetSaturn();
    REQUIRE(saturn != nullptr);
    
    SECTION("Work RAM High has correct size") {
        // Source: Saturn documentation - High WRAM is 1MB  
        constexpr size_t expectedSize = 1 * 1024 * 1024;
        REQUIRE(saturn->mem.WRAMHigh.size() == expectedSize);
        REQUIRE(saturn->mem.WRAMHigh.size() == sys::kWRAMHighSize);
    }
}

TEST_CASE("Memory Components - IPL Loading", "[memory][ipl]") {
    CoreWrapper core;
    core.Initialize();
    
    auto* saturn = core.GetSaturn();
    REQUIRE(saturn != nullptr);
    
    SECTION("IPL data is written correctly") {
        // Create a test BIOS with pattern
        std::vector<uint8_t> biosData(512 * 1024);
        for (size_t i = 0; i < biosData.size(); ++i) {
            biosData[i] = static_cast<uint8_t>(i & 0xFF);
        }
        
        // Load it
        core.LoadIPL(std::span<const uint8_t>(biosData));
        
        // Verify first few bytes match
        REQUIRE(saturn->mem.IPL[0] == 0x00);
        REQUIRE(saturn->mem.IPL[1] == 0x01);
        REQUIRE(saturn->mem.IPL[2] == 0x02);
        REQUIRE(saturn->mem.IPL[255] == 0xFF);
        REQUIRE(saturn->mem.IPL[256] == 0x00);  // Wraps due to & 0xFF
    }
    
    SECTION("IPL can be overwritten") {
        // Load first BIOS
        std::vector<uint8_t> biosData1(512 * 1024, 0xAA);
        core.LoadIPL(std::span<const uint8_t>(biosData1));
        REQUIRE(saturn->mem.IPL[0] == 0xAA);
        
        // Load second BIOS
        std::vector<uint8_t> biosData2(512 * 1024, 0x55);
        core.LoadIPL(std::span<const uint8_t>(biosData2));
        REQUIRE(saturn->mem.IPL[0] == 0x55);
    }
}

TEST_CASE("Memory Components - Work RAM Soft Reset", "[memory][wram][reset]") {
    CoreWrapper core;
    core.Initialize();
    
    auto* saturn = core.GetSaturn();
    REQUIRE(saturn != nullptr);
    
    SECTION("Work RAM Low is NOT cleared on soft reset") {
        // Write some data
        saturn->mem.WRAMLow[0] = 0xCC;
        saturn->mem.WRAMLow[500] = 0x33;
        
        // Soft reset
        saturn->Reset(false);
        
        // Work RAM should be preserved
        REQUIRE(saturn->mem.WRAMLow[0] == 0xCC);
        REQUIRE(saturn->mem.WRAMLow[500] == 0x33);
    }
    
    SECTION("Work RAM High is NOT cleared on soft reset") {
        // Write some data
        saturn->mem.WRAMHigh[0] = 0xDD;
        saturn->mem.WRAMHigh[1500] = 0x22;
        
        // Soft reset
        saturn->Reset(false);
        
        // Work RAM should be preserved
        REQUIRE(saturn->mem.WRAMHigh[0] == 0xDD);
        REQUIRE(saturn->mem.WRAMHigh[1500] == 0x22);
    }
}

TEST_CASE("Memory Components - IPL Persists Through Reset", "[memory][ipl][reset]") {
    CoreWrapper core;
    core.Initialize();
    
    auto* saturn = core.GetSaturn();
    REQUIRE(saturn != nullptr);
    
    SECTION("IPL persists through soft reset") {
        // Load BIOS
        std::vector<uint8_t> biosData(512 * 1024, 0xEE);
        core.LoadIPL(std::span<const uint8_t>(biosData));
        
        // Soft reset
        saturn->Reset(false);
        
        // IPL should be preserved
        REQUIRE(saturn->mem.IPL[0] == 0xEE);
        REQUIRE(saturn->mem.IPL[1000] == 0xEE);
    }
    
    SECTION("IPL persists through hard reset") {
        // Load BIOS
        std::vector<uint8_t> biosData(512 * 1024, 0xFF);
        core.LoadIPL(std::span<const uint8_t>(biosData));
        
        // Hard reset
        saturn->Reset(true);
        
        // IPL should be preserved (ROM doesn't get cleared)
        REQUIRE(saturn->mem.IPL[0] == 0xFF);
        REQUIRE(saturn->mem.IPL[2000] == 0xFF);
    }
}

TEST_CASE("Memory Components - IPL Hash", "[memory][ipl][hash]") {
    CoreWrapper core;
    core.Initialize();
    
    auto* saturn = core.GetSaturn();
    REQUIRE(saturn != nullptr);
    
    SECTION("IPL hash changes when BIOS is loaded") {
        auto hash1 = saturn->mem.GetIPLHash();
        
        // Load a BIOS
        std::vector<uint8_t> biosData(512 * 1024, 0xAB);
        core.LoadIPL(std::span<const uint8_t>(biosData));
        
        auto hash2 = saturn->mem.GetIPLHash();
        
        // Hashes should be different
        REQUIRE(hash1 != hash2);
    }
    
    SECTION("Same BIOS produces same hash") {
        // Load BIOS
        std::vector<uint8_t> biosData(512 * 1024, 0xCD);
        core.LoadIPL(std::span<const uint8_t>(biosData));
        auto hash1 = saturn->mem.GetIPLHash();
        
        // Load same BIOS again
        core.LoadIPL(std::span<const uint8_t>(biosData));
        auto hash2 = saturn->mem.GetIPLHash();
        
        // Hashes should be identical
        REQUIRE(hash1 == hash2);
    }
    
    SECTION("Different BIOS produces different hash") {
        // Load first BIOS
        std::vector<uint8_t> biosData1(512 * 1024, 0x11);
        core.LoadIPL(std::span<const uint8_t>(biosData1));
        auto hash1 = saturn->mem.GetIPLHash();
        
        // Load different BIOS
        std::vector<uint8_t> biosData2(512 * 1024, 0x22);
        core.LoadIPL(std::span<const uint8_t>(biosData2));
        auto hash2 = saturn->mem.GetIPLHash();
        
        // Hashes should be different
        REQUIRE(hash1 != hash2);
    }
}

TEST_CASE("Memory Components - State Consistency", "[memory][savestate]") {
    CoreWrapper core;
    core.Initialize();
    
    auto* saturn = core.GetSaturn();
    REQUIRE(saturn != nullptr);
    
    SECTION("Memory content survives save/load state cycle") {
        // Write patterns to memory
        saturn->mem.WRAMLow[100] = 0x12;
        saturn->mem.WRAMHigh[200] = 0x34;
        
        // Save state
        auto stateSize = core.GetStateSize();
        std::vector<uint8_t> state(stateSize);
        REQUIRE(core.SaveState(state.data(), stateSize));
        
        // Modify memory
        saturn->mem.WRAMLow[100] = 0x00;
        saturn->mem.WRAMHigh[200] = 0x00;
        
        // Load state
        REQUIRE(core.LoadState(state.data(), stateSize));
        
        // Memory should be restored
        REQUIRE(saturn->mem.WRAMLow[100] == 0x12);
        REQUIRE(saturn->mem.WRAMHigh[200] == 0x34);
    }
}

TEST_CASE("Backup RAM 32-bit accesses match two 16-bit accesses", "[memory][backup][brimir]") {
    // Brimir fix (upstream Ymir has the same code): backup RAM data sits on the odd bytes of the bus, so the 16-bit
    // accesses at A and A+2 reach data bytes A/2 and A/2+1. A 32-bit access read A/2+3 into its low half and wrote
    // its low half to A/2+2.
    const auto size = GENERATE(ymir::bup::BackupMemorySize::_256Kbit, ymir::bup::BackupMemorySize::_4Mbit);
    CAPTURE(static_cast<int>(size));
    ymir::bup::BackupMemory bup;
    bup.CreateInMemory(size);
    constexpr uint32_t kAddress = 0x100;

    for (uint32_t i = 0; i < 8; ++i) {
        bup.WriteWord(kAddress + i * 2, static_cast<uint16_t>(0x11 * (i + 1)));
    }
    CHECK(bup.ReadLong(kAddress) == 0xFF11FF22u);
    CHECK(bup.ReadLong(kAddress + 4) == 0xFF33FF44u);

    bup.WriteLong(kAddress, 0x12AB34CDu);
    CHECK(bup.ReadWord(kAddress) == 0xFFABu);
    CHECK(bup.ReadWord(kAddress + 2) == 0xFFCDu);
    CHECK(bup.ReadWord(kAddress + 4) == 0xFF33u); // the next long is untouched
    CHECK(bup.ReadWord(kAddress + 6) == 0xFF44u);
}