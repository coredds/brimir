#pragma once

// Save-state payload codec: serializes ymir::savestate::SaveState member by member so that its
// variable-size fields (the SCU cartridge image and the SMPC INTBACK report, both std::vector) are
// stored by value. The payload is what CoreWrapper LZ4-compresses behind the BRI2 header.
//
// Layout (host byte order, no padding between fields):
//   every trivially copyable member of SaveState, in declaration order, as its raw bytes, except
//   - scu:  each field in declaration order; cartData as uint32 length + bytes
//   - smpc: each field in declaration order; intback.report as uint32 length + bytes and
//           intback.reportOffset as uint64
//   - brimir (the last member): raw bytes from version 14 on; version 13 payloads hold its first
//     kBrimirSaveStateV13Size bytes (no timing), version 12 payloads its first
//     kBrimirSaveStateV12Size bytes (no bridge), version 11 payloads its first
//     kBrimirSaveStateV11Size bytes (padding where smpcSettings is; no mouse), version 10 payloads only its first
//     kBrimirSaveStateV10Size bytes (no settings), version 9 payloads its first
//     kBrimirSaveStateV9Size bytes (no virtuaGun either), version 7 and 8 payloads its first kBrimirSaveStateV8Size bytes
//     (no peripherals either), version 6 payloads its first kBrimirSaveStateV6Size bytes (no scspSlots either);
//     absent from version 4 and 5 payloads
//
// The layout of version 8 is version 7's; only the cartridge image's meaning differs. From version 8 on, a backup
// memory cartridge's image is its data bytes (512 KiB to 4 MiB; Saturn::SaveState leaves it empty, CoreWrapper fills
// it) and a ROM cartridge's is empty (the ROM is the dump inserted at content load); before, they were empty and the
// 2 MiB ROM.

#include <ymir/savestate/savestate.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace brimir {

/// @brief Largest INTBACK report SMPC builds: per port, 2 header bytes plus a peripheral report whose
/// length is a uint8 (PeripheralPort::UpdateInputs)
inline constexpr size_t kMaxSaveStateINTBACKReportSize = 2 * (2 + 255);

/// @brief Largest cartridge image in a state (48 Mbit DRAM cartridge)
inline constexpr size_t kMaxSaveStateCartDataSize = 6 * 1024 * 1024;

/// @brief Payload layout version EncodeSaveState writes (CoreWrapper::kSaveStateVersion, the BRI2 header version)
inline constexpr uint32_t kSaveStatePayloadVersion = 14;

/// @brief Size of the payload EncodeSaveState writes for this state
size_t EncodedSaveStateSize(const ymir::savestate::SaveState& state);

/// @brief Largest payload of a state whose cartridge image is cartDataSize bytes (any INTBACK report)
size_t MaxEncodedSaveStateSize(size_t cartDataSize);

/// @brief Serializes the state into out (resized to EncodedSaveStateSize(state))
/// @return false if a variable-size field exceeds its limit (the decoder would reject it)
bool EncodeSaveState(const ymir::savestate::SaveState& state, std::vector<uint8_t>& out);

/// @brief Zeroes every member as value-initialization would (padding included); the vectors are
/// emptied but keep their capacity. Lets a SaveState object be reused: Saturn::SaveState does not
/// write every member (only one of the HLE and LLE CD block states, for instance).
void ResetSaveState(ymir::savestate::SaveState& state);

/// @brief Fills every member of state from a payload written by EncodeSaveState
/// @param version the payload version: 4 and 5 end before `brimir` (the extension is then cleared: `brimir.valid`
/// false, so the state loads as it did in those versions); 6 ends before `brimir.scspSlots` (it and every later member
/// of the extension cleared: their `valid` false); 7 and 8 end before `brimir.peripherals`, 9 before
/// `brimir.virtuaGun`, 10 before `brimir.settings` (cleared likewise); 11 holds padding where
/// `brimir.smpcSettings` is (cleared: the session keeps its BIOS settings) and ends before `brimir.mouse` (cleared:
/// no mouse movement built up). Every
/// member is written (or cleared), so state may hold a previous
/// state's values.
/// @return false if the payload is truncated, has trailing bytes, or holds an invalid length,
/// cartridge type, bool or INTBACK report offset; state is then partially overwritten
bool DecodeSaveState(std::span<const uint8_t> payload, ymir::savestate::SaveState& state,
                     uint32_t version = kSaveStatePayloadVersion);

/// @brief The checks DecodeSaveState applies to the members it read (the CD block mode bool, the cartridge image size
/// for its type, the INTBACK report offset, the Brimir extension from version 6 on)
bool ValidDecodedSaveState(const ymir::savestate::SaveState& state, uint32_t version = kSaveStatePayloadVersion);

/// @brief Converts a state decoded from a version 4 payload to the current meaning of its fields.
/// Version 4 stored the VDP2 VRAM fetchers' character palette numbers shifted right by 4, which lost
/// the low bits of 16-colour characters; version 5 stores them whole. The conversion restores the
/// value a version 4 state loaded as.
void UpgradeVersion4SaveState(ymir::savestate::SaveState& state);

} // namespace brimir
