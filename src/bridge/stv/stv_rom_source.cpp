// Brimir - ST-V ROM files from an archive and its parent's archive
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "stv_rom_source.hpp"

namespace brimir::stv {

namespace {

bool HasWithCrc(const RomArchive &archive, const std::string &file, uint32_t crc32) {
    const auto crc = archive.EntryCRC(file);
    return crc && *crc == crc32;
}

} // namespace

RomArchive *RomSource::Find(const std::string &file, uint32_t crc32) const {
    if (HasWithCrc(m_archive, file, crc32)) return &m_archive;
    if (m_parent != nullptr && HasWithCrc(*m_parent, file, crc32)) return m_parent;
    if (m_archive.HasEntry(file)) return &m_archive;
    return nullptr;
}

} // namespace brimir::stv
