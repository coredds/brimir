// Brimir - 7z reader for ST-V ROM sets
// Copyright (C) 2026 coredds
// Licensed under GPL-3.0

#include "stv_7z.hpp"

#include <7z.h>
#include <7zCrc.h>

#include <atomic>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace brimir::stv {

namespace {

// The largest ST-V set is 48 MiB
constexpr uint64_t kMaxBlockSize = 256u * 1024u * 1024u;

// For one reader, whatever sizes a header states: a block, and the streams a BCJ2 block is put together from
constexpr size_t kMaxMemory = 2 * kMaxBlockSize;

// As many as a zip without zip64 can hold
constexpr UInt32 kMaxFiles = 65535;

std::atomic<size_t> g_memoryInUse{0};

// The SDK's memory of one reader. The destructor frees what is left: the SDK's header reader forgets allocations when a
// header gives a property twice.
struct Memory {
    ISzAlloc vt{Allocate, Release}; // first: the SDK passes a pointer to it
    std::unordered_map<void *, size_t> blocks;
    size_t used = 0;

    Memory() = default;
    Memory(const Memory &) = delete;
    Memory &operator=(const Memory &) = delete;
    ~Memory() {
        for (const auto &[address, size] : blocks) std::free(address);
        g_memoryInUse -= used;
    }

    static Memory &Of(ISzAllocPtr p) {
        return *reinterpret_cast<Memory *>(const_cast<ISzAlloc *>(p));
    }

    static void *Allocate(ISzAllocPtr p, size_t size) {
        Memory &memory = Of(p);
        if (size == 0 || size > kMaxMemory - memory.used) return nullptr;
        void *address = std::malloc(size);
        if (address == nullptr) return nullptr;
        try {
            memory.blocks.emplace(address, size);
        } catch (...) { // no exception may pass through the SDK's C code
            std::free(address);
            return nullptr;
        }
        memory.used += size;
        g_memoryInUse += size;
        return address;
    }

    static void Release(ISzAllocPtr p, void *address) {
        Memory &memory = Of(p);
        const auto it = memory.blocks.find(address);
        if (it == memory.blocks.end()) return; // nullptr
        memory.used -= it->second;
        g_memoryInUse -= it->second;
        memory.blocks.erase(it);
        std::free(address);
    }
};

struct FileStream {
    ISeekInStream vt; // first: the SDK passes a pointer to it
    std::ifstream file;
};

FileStream &Stream(ISeekInStreamPtr p) {
    return *reinterpret_cast<FileStream *>(const_cast<ISeekInStream *>(p));
}

SRes ReadStream(ISeekInStreamPtr p, void *buffer, size_t *size) {
    std::ifstream &file = Stream(p).file;
    file.read(static_cast<char *>(buffer), static_cast<std::streamsize>(*size));
    *size = static_cast<size_t>(file.gcount());
    const bool failed = file.bad();
    file.clear(); // the end of the file is no error: *size says it
    return failed ? SZ_ERROR_READ : SZ_OK;
}

SRes SeekStream(ISeekInStreamPtr p, Int64 *position, ESzSeek origin) {
    std::ifstream &file = Stream(p).file;
    file.clear();
    file.seekg(static_cast<std::streamoff>(*position), origin == SZ_SEEK_SET   ? std::ios::beg
                                                       : origin == SZ_SEEK_CUR ? std::ios::cur
                                                                               : std::ios::end);
    const std::streamoff at = file.tellg();
    if (file.fail() || at < 0) {
        file.clear();
        return SZ_ERROR_READ;
    }
    *position = at;
    return SZ_OK;
}

void AppendUtf8(std::string &text, uint32_t c) {
    if (c < 0x80) {
        text += static_cast<char>(c);
    } else if (c < 0x800) {
        text += static_cast<char>(0xC0 | (c >> 6));
        text += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        // A surrogate half becomes three bytes of its own: such a name is no file of a set and only has to differ
        text += static_cast<char>(0xE0 | (c >> 12));
        text += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        text += static_cast<char>(0x80 | (c & 0x3F));
    }
}

} // namespace

struct SevenZipReader::State {
    struct Entry {
        UInt32 index = 0;
        UInt64 size = 0;
        std::optional<uint32_t> crc32;
    };

    Memory memory;
    FileStream stream{};
    CLookToRead2 look{};
    std::vector<Byte> lookBuffer = std::vector<Byte>(size_t{1} << 18);
    CSzArEx archive{};
    bool open = false;
    std::unordered_map<std::string, Entry> entries; // by EntryKey
    std::vector<std::string> names;

    // The block unpacked last
    UInt32 block = 0xFFFFFFFF;
    Byte *blockData = nullptr;
    size_t blockSize = 0;

    State() {
        SzArEx_Init(&archive);
    }
    ~State() {
        DropBlock();
        SzArEx_Free(&archive, &memory.vt);
    }

    void DropBlock() {
        Memory::Release(&memory.vt, blockData);
        blockData = nullptr;
        blockSize = 0;
        block = 0xFFFFFFFF;
    }

    void Open(const std::filesystem::path &path);
    void ListEntries();
};

void SevenZipReader::State::Open(const std::filesystem::path &path) {
    static std::once_flag crcTable;
    std::call_once(crcTable, [] { CrcGenerateTable(); });

    stream.file.open(path, std::ios::binary);
    if (!stream.file.is_open()) return;
    stream.vt.Read = ReadStream;
    stream.vt.Seek = SeekStream;
    LookToRead2_CreateVTable(&look, False);
    look.buf = lookBuffer.data();
    look.bufSize = lookBuffer.size();
    look.realStream = &stream.vt;
    LookToRead2_INIT(&look)

    if (SzArEx_Open(&archive, &look.vt, &memory.vt, &memory.vt) != SZ_OK) return;
    if (archive.NumFiles > kMaxFiles) return;
    if (archive.NumFiles != 0 && archive.FileNameOffsets == nullptr) return; // no names: nothing to find
    ListEntries();
    open = true;
}

void SevenZipReader::State::ListEntries() {
    std::vector<UInt16> name;
    for (UInt32 i = 0; i < archive.NumFiles; ++i) {
        if (SzArEx_IsDir(&archive, i)) continue;
        name.resize(SzArEx_GetFileNameUtf16(&archive, i, nullptr));
        SzArEx_GetFileNameUtf16(&archive, i, name.data());
        std::string text;
        for (const UInt16 c : name) {
            if (c == 0) break;
            AppendUtf8(text, c);
        }
        const std::string baseName = EntryBaseName(text);
        if (baseName.empty()) continue;

        Entry entry;
        entry.index = i;
        entry.size = SzArEx_GetFileSize(&archive, i);
        if (entry.size == 0) {
            entry.crc32 = 0; // the archive keeps none for an empty file
        } else if (SzBitWithVals_Check(&archive.CRCs, i)) {
            entry.crc32 = archive.CRCs.Vals[i];
        }
        const std::string key = EntryKey(baseName);
        if (entries.find(key) == entries.end()) names.push_back(baseName);
        entries[key] = entry;
    }
}

SevenZipReader::SevenZipReader(const std::filesystem::path &path) : m_state(std::make_unique<State>()) {
    m_state->Open(path);
}

SevenZipReader::~SevenZipReader() = default;

size_t SevenZipReader::MemoryInUse() {
    return g_memoryInUse;
}

bool SevenZipReader::IsOpen() const {
    return m_state->open;
}

bool SevenZipReader::HasEntry(const std::string &name) const {
    return m_state->entries.find(EntryKey(name)) != m_state->entries.end();
}

std::optional<uint32_t> SevenZipReader::EntryCRC(const std::string &name) const {
    const auto it = m_state->entries.find(EntryKey(name));
    if (it == m_state->entries.end()) return std::nullopt;
    return it->second.crc32;
}

std::vector<std::string> SevenZipReader::EntryNames() const {
    return m_state->names;
}

bool SevenZipReader::ReadEntry(const std::string &name, std::vector<uint8> &out, std::string &error) {
    out.clear();
    error.clear();
    const auto fail = [&](const char *reason) {
        out.clear();
        error = reason;
        return false;
    };

    State &s = *m_state;
    const auto it = s.entries.find(EntryKey(name));
    if (it == s.entries.end()) return fail("not in the archive");
    const State::Entry &entry = it->second;
    if (entry.size == 0) return true;
    if (!entry.crc32) return fail("without a CRC-32 in the archive");

    const UInt32 block = s.archive.FileToFolder[entry.index];
    if (block >= s.archive.db.NumFolders) return fail("its data is not in the archive (damaged)");
    if (SzAr_GetFolderUnpackSize(&s.archive.db, block) > kMaxBlockSize) return fail("in a block larger than 256 MiB");

    size_t offset = 0;
    size_t size = 0;
    const SRes result = SzArEx_Extract(&s.archive, &s.look.vt, entry.index, &s.block, &s.blockData, &s.blockSize,
                                       &offset, &size, &s.memory.vt, &s.memory.vt);
    if (result != SZ_OK) {
        s.DropBlock(); // after a failure the SDK's buffer holds a part of the block, or nothing
        switch (result) {
        case SZ_ERROR_UNSUPPORTED:
            return fail("encrypted, or compressed with a method other than LZMA, LZMA2 or store");
        case SZ_ERROR_CRC: return fail("its data does not match its CRC-32 (the archive is damaged)");
        case SZ_ERROR_MEM: return fail("not enough memory to unpack it");
        case SZ_ERROR_READ:
        case SZ_ERROR_INPUT_EOF: return fail("its data cannot be read");
        default: return fail("its compressed data is damaged");
        }
    }
    out.assign(s.blockData + offset, s.blockData + offset + size);
    return true;
}

} // namespace brimir::stv
