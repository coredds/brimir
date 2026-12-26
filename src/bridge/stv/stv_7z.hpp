// Brimir - 7z reader for ST-V ROM sets
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// Over the C reader of the LZMA SDK (vendor/lzma-sdk-7z): store, LZMA, LZMA2 and the branch filters. Not PPMd, BZip2,
// Deflate or encryption. A 7z archive packs files into blocks, which can only be unpacked whole: the last one is kept,
// so the files of a solid archive cost one unpacking.

#pragma once

#include "stv_archive.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace brimir::stv {

class SevenZipReader final : public RomArchive {
public:
    explicit SevenZipReader(const std::filesystem::path &path);
    ~SevenZipReader() override;
    SevenZipReader(const SevenZipReader &) = delete;
    SevenZipReader &operator=(const SevenZipReader &) = delete;

    bool IsOpen() const override;
    bool HasEntry(const std::string &name) const override;
    std::optional<uint32_t> EntryCRC(const std::string &name) const override;
    std::vector<std::string> EntryNames() const override;
    bool ReadEntry(const std::string &name, std::vector<uint8> &out, std::string &error) override;

    // What the SDK holds for all readers, in bytes (for the tests)
    static size_t MemoryInUse();

private:
    struct State;
    std::unique_ptr<State> m_state; // the SDK's types stay out of this header
};

} // namespace brimir::stv
