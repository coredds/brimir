#include <ymir/media/loader/loader_chd.hpp>

#include <ymir/media/binary_reader/binary_reader_preload.hpp> // Brimir: background preload (BRIMIR_FORK.md)
#include <ymir/media/binary_reader/binary_reader_readahead.hpp> // Brimir: read-ahead (BRIMIR_FORK.md)
#include <ymir/media/binary_reader/binary_reader_subview.hpp>
#include <ymir/media/loader/chd_hunk_cache.hpp> // Brimir: bounded hunk cache (BRIMIR_FORK.md)
#include <ymir/media/frame_address.hpp>

#include <ymir/core/types.hpp>

#include <ymir/util/scope_guard.hpp>

#include <fmt/format.h>
#include <fmt/std.h>

#include <libchdr/chd.h>

#include <charconv>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ymir::media::loader::chd {

// Brimir: lets libchdr read a CHD file through an IBinaryReader. libchdr deletes it with the file, or when it cannot
// open the file.
class CHDCoreFile {
public:
    static chd_error Open(std::shared_ptr<IBinaryReader> reader, chd_file **file) {
        return chd_open_core_file(&(new CHDCoreFile(std::move(reader)))->m_file, CHD_OPEN_READ, nullptr, file);
    }

private:
    explicit CHDCoreFile(std::shared_ptr<IBinaryReader> reader)
        : m_reader(std::move(reader)) {
        m_file.argp = this;
        m_file.fsize = [](core_file *file) -> uint64_t { return Self(file)->m_reader->Size(); };
        m_file.fread = [](void *out, size_t size, size_t count, core_file *file) -> size_t {
            CHDCoreFile *self = Self(file);
            const uintmax_t bytes = size * count;
            const uintmax_t read =
                self->m_reader->Read(self->m_position, bytes, std::span{static_cast<uint8 *>(out), bytes});
            self->m_position += read;
            return size == 0 ? 0 : read / size;
        };
        m_file.fclose = [](core_file *file) -> int {
            delete Self(file);
            return 0;
        };
        m_file.fseek = [](core_file *file, int64_t offset, int whence) -> int {
            CHDCoreFile *self = Self(file);
            const uintmax_t base = whence == SEEK_SET   ? 0
                                   : whence == SEEK_CUR ? self->m_position
                                                        : self->m_reader->Size();
            self->m_position = base + offset;
            return 0;
        };
    }

    static CHDCoreFile *Self(core_file *file) {
        return static_cast<CHDCoreFile *>(file->argp);
    }

    core_file m_file{};
    std::shared_ptr<IBinaryReader> m_reader;
    uintmax_t m_position = 0;
};

// Implementation of IBinaryReader that reads from a CHD file.
class CHDBinaryReader final : public IBinaryReader {
public:
    // Initializes a CHD reader from the specified `chd_file` instance.
    // The instance is assumed to be already initialized.
    CHDBinaryReader(chd_file *file)
        : m_file(file)
        , m_header(chd_get_header(file))
        , m_hunkCache(kCachedHunks, m_header->hunkbytes) {}
    ~CHDBinaryReader() {
        chd_close(m_file);
    }

    CHDBinaryReader(const CHDBinaryReader &) = default;
    CHDBinaryReader(CHDBinaryReader &&) = default;

    CHDBinaryReader &operator=(const CHDBinaryReader &) = default;
    CHDBinaryReader &operator=(CHDBinaryReader &&) = default;

    uint32 HunkSize() const {
        return m_header->hunkbytes;
    }

    uintmax_t Size() const final {
        return m_header->logicalbytes;
    }

    uintmax_t Read(uintmax_t offset, uintmax_t size, std::span<uint8> output) const final {
        if (offset >= m_header->logicalbytes) {
            return 0;
        }
        if (size == 0) {
            return 0;
        }

        // Limit size to the smallest of the requested size, the output buffer size and the amount of bytes available in
        // the file starting from offset
        size = std::min<uintmax_t>(size, m_header->logicalbytes - offset);
        size = std::min<uintmax_t>(size, output.size());
        const uint32 firstHunk = std::min<uint32>(offset / m_header->hunkbytes, m_header->hunkcount - 1);
        uint32 hunkOffset = offset % m_header->hunkbytes;
        const uint32 lastHunk = std::min<uint32>((offset + size - 1) / m_header->hunkbytes, m_header->hunkcount - 1);
        uintmax_t writeOffset = 0;
        uintmax_t remaining = size;
        for (uintmax_t hunkIndex = firstHunk; hunkIndex <= lastHunk; hunkIndex++) {
            // Brimir: bounded LRU instead of keeping every hunk read (upstream: unbounded std::map).
            const auto buffer = m_hunkCache.Get(
                hunkIndex, [&](std::span<uint8> out) { chd_read(m_file, static_cast<uint32>(hunkIndex), out.data()); });
            const uint32 requested = std::min<size_t>(remaining, m_header->hunkbytes - hunkOffset);
            std::copy_n(buffer.begin() + hunkOffset, requested, output.begin() + writeOffset);

            remaining -= requested;
            if (remaining == 0) {
                break;
            }
            writeOffset += requested;
            hunkOffset = 0;
        }
        return size - remaining;
    }

private:
    // Brimir: ReadAheadBinaryReader reads whole hunks and keeps the last 64 of them.
    static constexpr size_t kCachedHunks = 1;

    chd_file *m_file;
    const chd_header *m_header;
    mutable HunkCache m_hunkCache;
};

static bool SetTrackInfo(const chd_header *header, std::string_view typestring, Track &track) {
    // NOTE: This loader uses raw sector sizes which is determined by the unit size from the CHD header
    if (typestring == "MODE1") {
        track.mode2 = false;
        track.SetSectorSize(2048);
        track.controlADR = 0x41;

    } else if (typestring == "MODE1/2048") {
        track.mode2 = false;
        track.SetSectorSize(2048);
        track.controlADR = 0x41;

    } else if (typestring == "MODE1_RAW") {
        track.mode2 = false;
        track.SetSectorSize(2352);
        track.controlADR = 0x41;

    } else if (typestring == "MODE1/2352") {
        track.mode2 = false;
        track.SetSectorSize(2352);
        track.controlADR = 0x41;

    } else if (typestring == "MODE2") {
        track.mode2 = true;
        track.SetSectorSize(2336);
        track.controlADR = 0x41;

    } else if (typestring == "MODE2/2336") {
        track.mode2 = true;
        track.SetSectorSize(2336);
        track.controlADR = 0x41;

    } else if (typestring == "MODE2_FORM1") {
        track.mode2 = true;
        track.SetSectorSize(2048);
        track.controlADR = 0x41;

    } else if (typestring == "MODE2/2048") {
        track.mode2 = true;
        track.SetSectorSize(2048);
        track.controlADR = 0x41;

    } else if (typestring == "MODE2_FORM2") {
        track.mode2 = true;
        track.SetSectorSize(2324);
        track.controlADR = 0x41;

    } else if (typestring == "MODE2/2324") {
        track.mode2 = true;
        track.SetSectorSize(2324);
        track.controlADR = 0x41;

    } else if (typestring == "MODE2_FORM_MIX") {
        track.mode2 = true;
        track.SetSectorSize(2336);
        track.controlADR = 0x41;

    } else if (typestring == "MODE2_RAW") {
        track.mode2 = true;
        track.SetSectorSize(2352);
        track.controlADR = 0x41;

    } else if (typestring == "MODE2/2352") {
        track.mode2 = true;
        track.SetSectorSize(2352);
        track.controlADR = 0x41;

    } else if (typestring == "CDI/2352") {
        track.mode2 = false;
        track.SetSectorSize(2352);
        track.controlADR = 0x41;

    } else if (typestring == "AUDIO") {
        track.mode2 = false;
        track.SetSectorSize(2352);
        track.controlADR = 0x01;
        track.bigEndian = true;
    } else {
        return false;
    }
    track.unitSize = header->unitbytes;
    return true;
}

bool Load(std::filesystem::path chdPath, Disc &disc, bool preloadToRAM, CbLoaderMessage cbMsg) {
    util::ScopeGuard sgInvalidateDisc{[&] { disc.Invalidate(); }};

    auto invFmtMsg = [&](std::string message) { cbMsg(MessageType::InvalidFormat, message); };
    auto errorMsg = [&](std::string message) { cbMsg(MessageType::Error, message); };
    auto debugMsg = [&](std::string message) { cbMsg(MessageType::Debug, message); };

    chd_file *file = nullptr;
    try {
        chd_error error = chd_open(chdPath.string().c_str(), CHD_OPEN_READ, nullptr, &file);
        if (error != CHDERR_NONE) {
            if (error == CHDERR_INVALID_DATA) {
                invFmtMsg(fmt::format("CHD: Failed to open file: {}", chd_error_string(error)));
            } else {
                debugMsg(fmt::format("CHD: Failed to open file: {}", chd_error_string(error)));
            }
            return false;
        }
    } catch (const std::exception &e) {
        errorMsg(fmt::format("CHD: Failed to open file: {}", e.what()));
        return false;
    }

    if (preloadToRAM) {
        // Brimir: upstream waits for chd_precache here (5 s for a 455 MB file on an SD card); the file is opened again
        // through a reader that copies it in the background. It is a CHD file, so other formats are not copied twice.
        std::error_code err{};
        auto reader = PreloadingBinaryReader::Open(chdPath, std::make_shared<PreloadQueue>(), err);
        chd_file *preloaded = nullptr;
        if (!err && CHDCoreFile::Open(std::move(reader), &preloaded) == CHDERR_NONE) {
            chd_close(file);
            file = preloaded;
        }
    }
    const chd_header *header = chd_get_header(file);

    // Brimir: hunks are read and decompressed ahead of the game (BRIMIR_FORK.md)
    auto binaryReader =
        std::make_shared<ReadAheadBinaryReader>(std::make_shared<CHDBinaryReader>(file), header->hunkbytes);

    auto &session = disc.sessions.emplace_back();

    std::vector<char> metabuf;
    uint32 resultlen;
    uint32 resulttag;
    uint8 resultflags;

    // Parse metadata and build track list
    uint32 metaIndex = 0;
    uint32 frameAddress = 150;
    uintmax_t byteOffset = 0;
    bool foundTrack = false;
    while (true) {
        chd_error error = chd_get_metadata(file, CDROM_TRACK_METADATA2_TAG, metaIndex, metabuf.data(), metabuf.size(),
                                           &resultlen, &resulttag, &resultflags);
        if (error == CHDERR_METADATA_NOT_FOUND) {
            // Reached end of metadata list
            break;
        }
        if (error != CHDERR_NONE) {
            errorMsg(fmt::format("CHD: Failed to read metadata: {}", chd_error_string(error)));
            return false;
        }

        if (metabuf.size() < resultlen) {
            // Too small; make room for it
            metabuf.resize(resultlen);
        } else {
            int tracknum = 0;
            std::string type{};
            std::string subtype{};
            int frames = 0;
            int pregap = 0;
            std::string pgtype{};
            std::string pgsub{};
            int postgap = 0;

            // MAME uses sscanf, but the format strings contain unbounded %s. Risky!
            // To be extra safe, we're manually parsing the strings here. More work, but no risk of buffer overflows.
            if (resulttag == CDROM_TRACK_METADATA2_TAG || resulttag == CDROM_TRACK_METADATA_TAG) {
                // CHTR: "TRACK:%d TYPE:%s SUBTYPE:%s FRAMES:%d"
                // CHT2: "TRACK:%d TYPE:%s SUBTYPE:%s FRAMES:%d PREGAP:%d PGTYPE:%s PGSUB:%s POSTGAP:%d"

                size_t pos = 0;
                auto readFixed = [&](std::string_view expected) -> bool {
                    // Brimir: truncated metadata must not build a view past the end of the buffer
                    if (expected.size() > metabuf.size() - pos) {
                        return false;
                    }
                    std::string_view buf{metabuf.begin() + pos, metabuf.begin() + pos + expected.size()};
                    pos += expected.size();
                    return buf == expected;
                };
                auto readInt = [&](int &out) -> bool {
                    std::string_view buf{metabuf.begin() + pos, metabuf.end()};
                    auto [ptr, ec] = std::from_chars(buf.data(), buf.data() + buf.size(), out);
                    if (ec != std::errc{}) {
                        return false;
                    }
                    pos += std::distance(static_cast<const char *>(&metabuf[pos]), ptr);
                    return true;
                };
                auto readString = [&](std::string &out) -> bool {
                    std::string_view buf{metabuf.begin() + pos, metabuf.end()};
                    buf = buf.substr(0, buf.find(' '));
                    if (buf.empty()) {
                        return false;
                    }
                    pos += buf.size();
                    out = buf;
                    return true;
                };

                // Parse common section first
                if (!readFixed("TRACK:")) {
                    return false;
                }
                if (!readInt(tracknum)) {
                    return false;
                }
                if (!readFixed(" TYPE:")) {
                    return false;
                }
                if (!readString(type)) {
                    return false;
                }
                if (!readFixed(" SUBTYPE:")) {
                    return false;
                }
                if (!readString(subtype)) {
                    return false;
                }
                if (!readFixed(" FRAMES:")) {
                    return false;
                }
                if (!readInt(frames)) {
                    return false;
                }

                if (resulttag == CDROM_TRACK_METADATA2_TAG) {
                    // Parse version 2 parameters
                    if (!readFixed(" PREGAP:")) {
                        return false;
                    }
                    if (!readInt(pregap)) {
                        return false;
                    }
                    if (!readFixed(" PGTYPE:")) {
                        return false;
                    }
                    if (!readString(pgtype)) {
                        return false;
                    }
                    if (!readFixed(" PGSUB:")) {
                        return false;
                    }
                    if (!readString(pgsub)) {
                        return false;
                    }
                    if (!readFixed(" POSTGAP:")) {
                        return false;
                    }
                    if (!readInt(postgap)) {
                        return false;
                    }
                }
            } else {
                errorMsg(fmt::format("CHD: Unknown metadata format {}, contents: {}", resulttag, metabuf.data()));
                return false;
            }

            // Brimir: the track number indexes Session::tracks
            if (tracknum < 1 || tracknum > 99) {
                errorMsg(fmt::format("CHD: Invalid track number {}", tracknum));
                return false;
            }

            auto &track = session.tracks[tracknum - 1];
            if (!SetTrackInfo(header, type, track)) {
                errorMsg(fmt::format("CHD: Unknown track type {}\n", type));
                return false;
            }
            // A PGTYPE starting with 'V' means the pregap is stored in the file at the start of the track and is
            // included in FRAMES. Otherwise the pregap is not in the file, so it's generated as zeros, like the
            // postgap, which is never stored in the file.
            const bool pregapInFile = pgtype.starts_with('V');
            const uint32 virtualPregap = pregapInFile ? 0 : pregap;
            const uint32 trackFrames = virtualPregap + frames + postgap;

            track.binaryReader =
                std::make_unique<SharedSubviewBinaryReader>(binaryReader, byteOffset, frames * track.unitSize,
                                                            virtualPregap * track.unitSize, postgap * track.unitSize);
            track.startFrameAddress = frameAddress;
            track.endFrameAddress = frameAddress + trackFrames - 1;
            track.index01FrameAddress = frameAddress + pregap;
            track.interleavedSubchannel = false;
            auto &index00 = track.indices.emplace_back();
            if (pregap > 0) {
                index00.startFrameAddress = track.startFrameAddress;
                index00.endFrameAddress = track.index01FrameAddress - 1;
            }
            auto &index01 = track.indices.emplace_back();
            index01.startFrameAddress = track.index01FrameAddress;
            index01.endFrameAddress = track.endFrameAddress;
            frameAddress += trackFrames;

            // Tracks are padded to a multiple of 4 frames in the file (CD_TRACK_PADDING in libchdr's cdrom.h)
            const uintmax_t paddedFrames = (frames + 3) / 4 * 4;
            byteOffset += paddedFrames * track.unitSize;
            if (!foundTrack) {
                foundTrack = true;
                session.firstTrackIndex = tracknum - 1;
                session.lastTrackIndex = tracknum - 1;
                session.numTracks = 1;
            } else {
                session.firstTrackIndex = std::min<uint32>(session.firstTrackIndex, tracknum - 1);
                session.lastTrackIndex = std::max<uint32>(session.lastTrackIndex, tracknum - 1);
                ++session.numTracks;
            }

            /*fmt::println("CHD: Track {}, {}, {}, {} frames, pregap: {} frames, {}, {}, postgap: {} frames\n",
               tracknum, type, subtype, frames, pregap, pgtype, pgsub, postgap);*/
            ++metaIndex;
        }
    }

    // Finish session
    session.startFrameAddress = 0;
    session.endFrameAddress = frameAddress - 1;
    session.BuildTOC();

    // Read Saturn disc header
    if (session.numTracks > 0) {
        std::array<uint8, 2048> headerData{};
        const auto &firstTrack = session.tracks[session.firstTrackIndex];
        if (!firstTrack.ReadSectorUserData(firstTrack.index01FrameAddress, headerData)) {
            errorMsg(fmt::format("CHD: Could not read Saturn disc header"));
            return false;
        }

        disc.header.ReadFrom(std::span<uint8, 256>{headerData.begin(), 256});
    }

    sgInvalidateDisc.Cancel();
    return true;
}

} // namespace ymir::media::loader::chd
