// Brimir - The archive files ST-V ROM sets are read from
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// Entries are matched by base name, ignoring the directory part and the case, as ROM managers differ in both.

#pragma once

#include <ymir/core/types.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace brimir::stv {

class RomArchive {
public:
    virtual ~RomArchive() = default;

    // True when the file opened and its list of entries could be read whole. An archive with no entries is open.
    virtual bool IsOpen() const = 0;

    virtual bool HasEntry(const std::string &name) const = 0;

    // The CRC-32 of the uncompressed data as the archive states it (ReadEntry checks the data against it); nullopt if
    // there is no such entry or the archive has no CRC-32 for it.
    virtual std::optional<uint32_t> EntryCRC(const std::string &name) const = 0;

    // Base names of the file entries as stored (original case, no directory), in archive order.
    virtual std::vector<std::string> EntryNames() const = 0;

    // The entry's uncompressed data. Fails (out empty) when it cannot be read or does not match the archive's CRC-32;
    // error says why (without the entry's name).
    virtual bool ReadEntry(const std::string &name, std::vector<uint8> &out, std::string &error) = 0;
};

// Whether the file name has the extension of an archive the core reads: .zip or .7z, in any case.
bool IsRomArchiveName(const std::filesystem::path &path);

// The reader for the file's extension; nullptr for another extension. Check IsOpen.
std::unique_ptr<RomArchive> OpenRomArchive(const std::filesystem::path &path);

// An entry's name without its directory, and the key it is found by (that in lower case)
std::string EntryBaseName(const std::string &name);
std::string EntryKey(const std::string &name);

} // namespace brimir::stv
