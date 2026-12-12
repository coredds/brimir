// Brimir - ST-V ROM files from a zip and its parent's zip
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "stv_rom_source.hpp"

namespace brimir::stv {

namespace {

bool HasWithCrc(const ZipReader &zip, const std::string &file, uint32_t crc32) {
    const auto crc = zip.EntryCRC(file);
    return crc && *crc == crc32;
}

} // namespace

ZipReader *RomSource::Find(const std::string &file, uint32_t crc32) const {
    if (HasWithCrc(m_zip, file, crc32)) return &m_zip;
    if (m_parent != nullptr && HasWithCrc(*m_parent, file, crc32)) return m_parent;
    if (m_zip.HasEntry(file)) return &m_zip;
    return nullptr;
}

} // namespace brimir::stv
