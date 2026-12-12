// Brimir - ST-V ROM files from a zip and, for a split clone, its parent's zip
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0
//
// A MAME split set keeps a clone's own files in the clone's zip and the files it shares with its parent in the
// parent's zip. A file is taken from the parent only when the parent's entry has the CRC-32 the database expects, so
// a same-named file of another version never completes a clone.

#pragma once

#include "stv_zip.hpp"

#include <cstdint>
#include <string>

namespace brimir::stv {

class RomSource {
public:
    explicit RomSource(ZipReader &zip, ZipReader *parent = nullptr) : m_zip(zip), m_parent(parent) {}

    // The zip to read `file` from: the zip if its entry has crc32; else the parent if its entry has crc32; else the zip
    // if it has the name at all (only detection checks the expected CRC-32; the loader's read checks just the entry's
    // own stored CRC-32); nullptr when the zip does not have the name and the parent does not have it with crc32.
    ZipReader *Find(const std::string &file, uint32_t crc32) const;

private:
    ZipReader &m_zip;
    ZipReader *m_parent;
};

} // namespace brimir::stv
