// Brimir - ST-V ROM files from an archive and, for a split clone, its parent's archive
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// A MAME split set keeps a clone's own files in the clone's archive and the files it shares with its parent in the
// parent's archive. A file is taken from the parent only when the parent's entry has the CRC-32 the database expects,
// so a same-named file of another version never completes a clone.

#pragma once

#include "stv_archive.hpp"

#include <cstdint>
#include <string>

namespace brimir::stv {

class RomSource {
public:
    explicit RomSource(RomArchive &archive, RomArchive *parent = nullptr) : m_archive(archive), m_parent(parent) {}

    // The archive to read `file` from: the archive if its entry has crc32; else the parent if its entry has crc32; else
    // the archive if it has the name at all (only detection checks the expected CRC-32; the loader's read checks just
    // the entry's own stored CRC-32); nullptr when the archive does not have the name and the parent does not have it
    // with crc32.
    RomArchive *Find(const std::string &file, uint32_t crc32) const;

private:
    RomArchive &m_archive;
    RomArchive *m_parent;
};

} // namespace brimir::stv
