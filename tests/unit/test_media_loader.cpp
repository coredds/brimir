#include <catch_amalgamated.hpp>
#include "test_fixtures.hpp"

#include <ymir/media/binary_reader/binary_reader_composite.hpp>
#include <ymir/media/binary_reader/binary_reader_mem.hpp>
#include <ymir/media/binary_reader/binary_reader_subview.hpp>
#include <ymir/media/disc.hpp>
#include <ymir/media/filesystem.hpp>
#include <ymir/media/loader/chd_hunk_cache.hpp>
#include <ymir/media/loader/loader.hpp>
#include <ymir/media/loader/loader_bin_cue.hpp>
#include <ymir/media/loader/loader_chd.hpp>
#include <ymir/media/loader/loader_img_ccd_sub.hpp>
#include <ymir/media/loader/loader_mdf_mds.hpp>
#include <ymir/util/data_ops.hpp>
#include <ymir/util/scope_guard.hpp>

#include <dr_libs/dr_mp3.h>
#define STB_VORBIS_HEADER_ONLY
#include <stb/stb_vorbis.c>
#undef STB_VORBIS_HEADER_ONLY

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace {

// Returns the fixtures/audio directory.
std::filesystem::path AudioFixturesDir() {
    return brimir::test::FixturesDir() / "audio";
}

// Creates a uniquely named temporary directory under the system temp path.
std::filesystem::path MakeTempDir() {
    auto dir = std::filesystem::temp_directory_path() / ("brimir_media_test_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(dir);
    return dir;
}

// Writes a text file.
void WriteText(const std::filesystem::path &path, std::string_view content) {
    std::ofstream out{path, std::ios::binary};
    out << content;
}

// Writes a minimal PCM WAV file.
// sampleFrames stereo 16-bit samples at 44100 Hz.
void WriteWav(const std::filesystem::path &path, uint32_t sampleFrames) {
    const uint16_t numChannels = 2;
    const uint32_t sampleRate = 44100;
    const uint16_t bitsPerSample = 16;
    const uint32_t byteRate = sampleRate * numChannels * bitsPerSample / 8;
    const uint16_t blockAlign = numChannels * bitsPerSample / 8;
    const uint32_t dataSize = sampleFrames * numChannels * bitsPerSample / 8;
    const uint32_t riffSize = 36 + dataSize;

    std::ofstream out{path, std::ios::binary};
    auto writeU32 = [&](uint32_t v) {
        out.put(static_cast<char>(v & 0xFF));
        out.put(static_cast<char>((v >> 8) & 0xFF));
        out.put(static_cast<char>((v >> 16) & 0xFF));
        out.put(static_cast<char>((v >> 24) & 0xFF));
    };
    auto writeU16 = [&](uint16_t v) {
        out.put(static_cast<char>(v & 0xFF));
        out.put(static_cast<char>((v >> 8) & 0xFF));
    };

    out.write("RIFF", 4);
    writeU32(riffSize);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    writeU32(16);            // Subchunk1Size
    writeU16(1);             // AudioFormat = PCM
    writeU16(numChannels);
    writeU32(sampleRate);
    writeU32(byteRate);
    writeU16(blockAlign);
    writeU16(bitsPerSample);
    out.write("data", 4);
    writeU32(dataSize);
    for (uint32_t i = 0; i < dataSize; ++i) {
        out.put('\0');
    }
}

// A loader message sink that ignores everything.
ymir::media::CbLoaderMessage SilentCb() {
    return [](ymir::media::MessageType, std::string) {};
}

} // namespace

TEST_CASE("CUE loader handles sparse track numbers", "[media][loader][cue]") {
    auto tmp = MakeTempDir();
    const auto track1 = tmp / "track1.wav";
    const auto track3 = tmp / "track3.wav";
    WriteWav(track1, 1000);
    WriteWav(track3, 1000);

    const auto cue = tmp / "sparse.cue";
    WriteText(cue, R"(FILE "track1.wav" WAVE
  TRACK 01 AUDIO
    INDEX 01 00:00:00
FILE "track3.wav" WAVE
  TRACK 03 AUDIO
    INDEX 01 00:00:00
)");

    ymir::media::Disc disc;
    REQUIRE(ymir::media::LoadDisc(cue, disc, false, SilentCb()));
    REQUIRE(!disc.sessions.empty());

    const auto &session = disc.sessions.back();
    REQUIRE(session.firstTrackIndex == 0);
    REQUIRE(session.lastTrackIndex == 2);
    REQUIRE(session.numTracks == 3);

    // The track at slot 2 (track number 3) must be reachable.
    const auto &t3 = session.tracks[2];
    REQUIRE(t3.controlADR != 0);
    REQUIRE(session.FindTrack(t3.startFrameAddress) != nullptr);
}

TEST_CASE("CUE loader pads WAV audio tracks to a multiple of 2352 bytes", "[media][loader][cue]") {
    auto tmp = MakeTempDir();
    const auto wav = tmp / "odd.wav";
    // 589 stereo frames => 2356 bytes of payload, not a multiple of 2352.
    WriteWav(wav, 589);

    const auto cue = tmp / "odd.cue";
    WriteText(cue, R"(FILE "odd.wav" WAVE
  TRACK 01 AUDIO
    INDEX 01 00:00:00
)");

    ymir::media::Disc disc;
    REQUIRE(ymir::media::LoadDisc(cue, disc, false, SilentCb()));
    REQUIRE(!disc.sessions.empty());

    const auto &track = disc.sessions.back().tracks[0];
    REQUIRE(track.binaryReader != nullptr);
    // 589 stereo frames = 2356 bytes of payload, which must be padded up to the next 2352-byte boundary.
    REQUIRE(track.binaryReader->Size() == 4704);
}

namespace {

// Writes a RIFF/WAVE file from the given chunks (ID, declared size, payload); an odd-sized payload gets its pad byte.
struct WavChunk {
    std::string id;
    uint32_t size;
    std::vector<uint8_t> payload;
};

void WriteWavChunks(const std::filesystem::path &path, const std::vector<WavChunk> &chunks) {
    std::vector<uint8_t> body{'W', 'A', 'V', 'E'};
    for (const auto &chunk : chunks) {
        body.insert(body.end(), chunk.id.begin(), chunk.id.end());
        for (int i = 0; i < 4; ++i) {
            body.push_back(static_cast<uint8_t>(chunk.size >> (i * 8)));
        }
        body.insert(body.end(), chunk.payload.begin(), chunk.payload.end());
        if (chunk.payload.size() % 2 != 0) {
            body.push_back(0); // RIFF pad byte
        }
    }
    std::vector<uint8_t> file{'R', 'I', 'F', 'F'};
    for (int i = 0; i < 4; ++i) {
        file.push_back(static_cast<uint8_t>(body.size() >> (i * 8)));
    }
    file.insert(file.end(), body.begin(), body.end());
    std::ofstream out{path, std::ios::binary};
    out.write(reinterpret_cast<const char *>(file.data()), static_cast<std::streamsize>(file.size()));
}

// "fmt " payload: PCM, stereo, 44100 Hz, 16 bits
std::vector<uint8_t> CDAudioFormat() {
    return {1, 0, 2, 0, 0x44, 0xAC, 0, 0, 0x10, 0xB1, 2, 0, 4, 0, 16, 0};
}

bool LoadWaveCue(const std::filesystem::path &dir) {
    const auto cue = dir / "wave.cue";
    WriteText(cue, "FILE \"track.wav\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
    ymir::media::Disc disc;
    return ymir::media::loader::bincue::Load(cue, disc, false, SilentCb());
}

} // namespace

TEST_CASE("CUE loader skips the pad byte after an odd-sized WAVE chunk", "[media][loader][cue][wave]") {
    // Brimir fix (upstream Ymir has the same code): RIFF pads a chunk with an odd size to an even length; the parser
    // ignored the pad byte and read the next chunk one byte early.
    const auto tmp = MakeTempDir();
    WriteWavChunks(tmp / "track.wav", {{"LIST", 3, {1, 2, 3}},
                                       {"fmt ", 16, CDAudioFormat()},
                                       {"data", 2352, std::vector<uint8_t>(2352, 0x11)}});
    REQUIRE(LoadWaveCue(tmp));
}

TEST_CASE("CUE loader rejects a WAVE chunk size that wraps the chunk offset", "[media][loader][cue][wave]") {
    // Brimir fix (upstream Ymir has the same code): the chunk offset was 32-bit, so a chunk declaring 0xFFFFFFF8 bytes
    // moved it by 2^32 back to the same chunk, and loading never ended.
    const auto tmp = MakeTempDir();
    WriteWavChunks(tmp / "track.wav", {{"JUNK", 0xFFFF'FFF8, {}},
                                       {"fmt ", 16, CDAudioFormat()},
                                       {"data", 2352, std::vector<uint8_t>(2352, 0x11)}});
    REQUIRE_FALSE(LoadWaveCue(tmp));
}

TEST_CASE("CCD loader rejects a file starting with a null byte", "[media][loader][ccd]") {
    auto tmp = MakeTempDir();
    const auto ccd = tmp / "empty.ccd";
    {
        std::ofstream out{ccd, std::ios::binary};
        out.put('\0');
    }

    ymir::media::Disc disc;
    REQUIRE_FALSE(ymir::media::LoadDisc(ccd, disc, false, SilentCb()));
}

TEST_CASE("CUE loader can load an MP3 audio track", "[media][loader][cue]") {
    const auto mp3 = AudioFixturesDir() / "silence.mp3";
    REQUIRE(std::filesystem::exists(mp3));
    const auto mp3Size = std::filesystem::file_size(mp3);

    auto tmp = MakeTempDir();
    const auto cue = tmp / "mp3.cue";
    WriteText(cue, R"(FILE ")" + mp3.filename().string() + R"(" MP3
  TRACK 01 AUDIO
    INDEX 01 00:00:00
)");
    std::filesystem::copy(mp3, tmp / mp3.filename());

    ymir::media::Disc disc;
    REQUIRE(ymir::media::LoadDisc(cue, disc, false, SilentCb()));
    REQUIRE(!disc.sessions.empty());

    const auto &track = disc.sessions.back().tracks[0];
    REQUIRE(track.controlADR != 0);
    REQUIRE(track.unitSize == 2352);
    // The file must have been decoded and expanded, not passed through raw.
    REQUIRE(track.binaryReader->Size() > mp3Size);
    REQUIRE(track.binaryReader->Size() % 2352 == 0);
}

TEST_CASE("CUE loader can load an OGG audio track", "[media][loader][cue]") {
    const auto ogg = AudioFixturesDir() / "silence.ogg";
    REQUIRE(std::filesystem::exists(ogg));
    const auto oggSize = std::filesystem::file_size(ogg);

    auto tmp = MakeTempDir();
    const auto cue = tmp / "ogg.cue";
    WriteText(cue, R"(FILE ")" + ogg.filename().string() + R"(" OGG
  TRACK 01 AUDIO
    INDEX 01 00:00:00
)");
    std::filesystem::copy(ogg, tmp / ogg.filename());

    ymir::media::Disc disc;
    REQUIRE(ymir::media::LoadDisc(cue, disc, false, SilentCb()));
    REQUIRE(!disc.sessions.empty());

    const auto &track = disc.sessions.back().tracks[0];
    REQUIRE(track.controlADR != 0);
    REQUIRE(track.unitSize == 2352);
    REQUIRE(track.binaryReader->Size() > oggSize);
    REQUIRE(track.binaryReader->Size() % 2352 == 0);
}

TEST_CASE("CUE loader can load multiple MP3 files", "[media][loader][cue]") {
    const auto mp3 = AudioFixturesDir() / "silence.mp3";
    REQUIRE(std::filesystem::exists(mp3));

    auto tmp = MakeTempDir();
    const auto track1 = tmp / "track1.mp3";
    const auto track2 = tmp / "track2.mp3";
    std::filesystem::copy(mp3, track1);
    std::filesystem::copy(mp3, track2);

    const auto cue = tmp / "multi_mp3.cue";
    WriteText(cue, R"(FILE "track1.mp3" MP3
  TRACK 01 AUDIO
    INDEX 01 00:00:00
FILE "track2.mp3" MP3
  TRACK 02 AUDIO
    INDEX 01 00:00:00
)");

    ymir::media::Disc disc;
    REQUIRE(ymir::media::LoadDisc(cue, disc, false, SilentCb()));
    REQUIRE(!disc.sessions.empty());

    const auto &session = disc.sessions.back();
    REQUIRE(session.numTracks == 2);

    for (size_t i = 0; i < 2; ++i) {
        const auto &track = session.tracks[i];
        REQUIRE(track.controlADR != 0);
        REQUIRE(track.unitSize == 2352);
        REQUIRE(track.binaryReader->Size() > std::filesystem::file_size(mp3));
        REQUIRE(track.binaryReader->Size() % 2352 == 0);
    }
}

TEST_CASE("CUE loader can load multiple OGG files", "[media][loader][cue]") {
    const auto ogg = AudioFixturesDir() / "silence.ogg";
    REQUIRE(std::filesystem::exists(ogg));

    auto tmp = MakeTempDir();
    const auto track1 = tmp / "track1.ogg";
    const auto track2 = tmp / "track2.ogg";
    std::filesystem::copy(ogg, track1);
    std::filesystem::copy(ogg, track2);

    const auto cue = tmp / "multi_ogg.cue";
    WriteText(cue, R"(FILE "track1.ogg" OGG
  TRACK 01 AUDIO
    INDEX 01 00:00:00
FILE "track2.ogg" OGG
  TRACK 02 AUDIO
    INDEX 01 00:00:00
)");

    ymir::media::Disc disc;
    REQUIRE(ymir::media::LoadDisc(cue, disc, false, SilentCb()));
    REQUIRE(!disc.sessions.empty());

    const auto &session = disc.sessions.back();
    REQUIRE(session.numTracks == 2);

    for (size_t i = 0; i < 2; ++i) {
        const auto &track = session.tracks[i];
        REQUIRE(track.controlADR != 0);
        REQUIRE(track.unitSize == 2352);
        REQUIRE(track.binaryReader->Size() > std::filesystem::file_size(ogg));
        REQUIRE(track.binaryReader->Size() % 2352 == 0);
    }
}

TEST_CASE("CUE loader rejects an invalid WAVE file", "[media][loader][cue]") {
    auto tmp = MakeTempDir();
    const auto wav = tmp / "invalid.wav";
    WriteText(wav, "not a wave file");

    const auto cue = tmp / "invalid.cue";
    WriteText(cue, R"(FILE "invalid.wav" WAVE
  TRACK 01 AUDIO
    INDEX 01 00:00:00
)");

    ymir::media::Disc disc;
    REQUIRE_FALSE(ymir::media::LoadDisc(cue, disc, false, SilentCb()));
}

TEST_CASE("CUE loader preserves mono PCM when resampling compressed audio", "[media][loader][cue][resample]") {
    const std::string format = GENERATE("MP3", "OGG");
    const size_t fileCount = GENERATE(1u, 2u);
    const bool preload = GENERATE(false, true);
    CAPTURE(format, fileCount, preload);

    // Synthetic fixtures generated with ffmpeg (no runtime ffmpeg dependency):
    // ffmpeg -f lavfi -i "sine=frequency=997:sample_rate=22050:duration=0.037" -ac 1
    //        -c:a libmp3lame -b:a 64k tests/fixtures/audio/mono_22050.mp3
    // Same source for mono_22050.ogg, with -c:a libvorbis -q:a 3 instead.
    const std::string extension = format == "MP3" ? ".mp3" : ".ogg";
    const auto fixture = AudioFixturesDir() / ("mono_22050" + extension);
    REQUIRE(std::filesystem::exists(fixture));

    // Decode at the source rate so the reference uses actual lossy PCM, not the original sine wave.
    std::vector<int16_t> source;
    if (format == "MP3") {
        drmp3_config config{};
        drmp3_uint64 frames = 0;
        auto *pcm = drmp3_open_file_and_read_pcm_frames_s16(fixture.string().c_str(), &config, &frames, nullptr);
        util::ScopeGuard freePCM{[&] { drmp3_free(pcm, nullptr); }};
        REQUIRE(pcm != nullptr);
        REQUIRE(config.channels == 1);
        REQUIRE(config.sampleRate == 22050);
        REQUIRE(frames > 1);
        source.assign(pcm, pcm + frames);
    } else {
        int channels = 0;
        int sampleRate = 0;
        short *pcm = nullptr;
        const int frames = stb_vorbis_decode_filename(fixture.string().c_str(), &channels, &sampleRate, &pcm);
        util::ScopeGuard freePCM{[&] { std::free(pcm); }};
        REQUIRE(pcm != nullptr);
        REQUIRE(channels == 1);
        REQUIRE(sampleRate == 22050);
        REQUIRE(frames > 1);
        source.assign(pcm, pcm + frames);
    }
    REQUIRE(std::any_of(source.begin(), source.end(), [](int16_t sample) { return sample != 0; }));
    REQUIRE(source.back() != 0); // Makes a zero-filled or lost endpoint observable.

    const size_t outputFrames = source.size() * 2;
    const size_t pcmBytes = outputFrames * 4;
    const size_t paddedBytes = ((pcmBytes + 2351) / 2352) * 2352;
    REQUIRE(paddedBytes > pcmBytes);

    const auto tmp = MakeTempDir();
    util::ScopeGuard cleanup{[&] {
        std::error_code error;
        std::filesystem::remove_all(tmp, error);
    }};
    std::string cueText;
    for (size_t i = 0; i < fileCount; ++i) {
        const auto name = "track" + std::to_string(i + 1) + extension;
        std::filesystem::copy_file(fixture, tmp / name);
        cueText += "FILE \"" + name + "\" " + format + "\n  TRACK 0" + std::to_string(i + 1) +
                   " AUDIO\n    INDEX 01 00:00:00\n";
    }
    const auto cue = tmp / "mono.cue";
    WriteText(cue, cueText);

    ymir::media::Disc disc;
    REQUIRE(ymir::media::LoadDisc(cue, disc, preload, SilentCb()));
    REQUIRE(disc.sessions.size() == 1);
    const auto &session = disc.sessions.back();
    REQUIRE(session.numTracks == fileCount);
    for (size_t trackIndex = 0; trackIndex < fileCount; ++trackIndex) {
        CAPTURE(trackIndex);
        const auto &track = session.tracks[trackIndex];
        REQUIRE(track.controlADR == 0x01);
        REQUIRE(track.unitSize == 2352);
        REQUIRE(track.binaryReader != nullptr);
        REQUIRE(track.binaryReader->Size() == paddedBytes);
        std::vector<uint8_t> actual(paddedBytes, 0xCD);
        REQUIRE(track.binaryReader->Read(0, actual.size(), actual) == actual.size());
        REQUIRE(std::any_of(actual.begin(), actual.begin() + pcmBytes, [](uint8_t byte) { return byte != 0; }));

        // At exactly 2x, even frames reproduce the source and odd frames are truncated midpoints.
        // The last odd frame has no successor and must repeat the final source sample.
        for (size_t frame = 0; frame < outputFrames; ++frame) {
            CAPTURE(frame);
            int16_t expected = source[frame / 2];
            if (frame % 2 != 0 && frame + 1 < outputFrames) {
                expected = static_cast<int16_t>((static_cast<int32_t>(expected) + source[frame / 2 + 1]) / 2);
            }
            const auto left = util::ReadLE<int16_t>(&actual[frame * 4]);
            const auto right = util::ReadLE<int16_t>(&actual[frame * 4 + 2]);
            REQUIRE(left == expected);
            REQUIRE(right == left);
        }
        REQUIRE(std::all_of(actual.begin() + pcmBytes, actual.end(), [](uint8_t byte) { return byte == 0; }));
        std::array<uint8_t, 2352> lastSector{};
        REQUIRE(track.ReadSector(track.endFrameAddress, lastSector));
        REQUIRE(std::equal(lastSector.begin(), lastSector.end(), actual.end() - lastSector.size()));
    }
}


namespace {

// Fills a hunk with a pattern derived from its index and counts the fills (decompressions).
struct CountingFill {
    size_t hunkBytes;
    std::vector<uintmax_t> &filled;

    void operator()(uintmax_t index, std::span<uint8_t> out) const {
        REQUIRE(out.size() == hunkBytes);
        for (size_t i = 0; i < out.size(); ++i) {
            out[i] = static_cast<uint8_t>(index * 31 + i);
        }
        filled.push_back(index);
    }
};

bool HoldsPattern(std::span<const uint8_t> data, uintmax_t index) {
    for (size_t i = 0; i < data.size(); ++i) {
        if (data[i] != static_cast<uint8_t>(index * 31 + i)) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("CHD hunk cache decompresses a hunk once while it stays cached", "[media][loader][chd]") {
    constexpr size_t kHunkBytes = 64;
    std::vector<uintmax_t> filled;
    const CountingFill fill{kHunkBytes, filled};
    ymir::media::loader::chd::HunkCache cache{4, kHunkBytes};

    for (int i = 0; i < 3; ++i) {
        const auto data = cache.Get(7, [&](std::span<uint8_t> out) { fill(7, out); });
        REQUIRE(data.size() == kHunkBytes);
        REQUIRE(HoldsPattern(data, 7));
    }
    REQUIRE(filled == std::vector<uintmax_t>{7});
}

TEST_CASE("CHD hunk cache holds at most its capacity", "[media][loader][chd]") {
    constexpr size_t kHunkBytes = 64;
    constexpr size_t kCapacity = 4;
    std::vector<uintmax_t> filled;
    const CountingFill fill{kHunkBytes, filled};
    ymir::media::loader::chd::HunkCache cache{kCapacity, kHunkBytes};

    // Reading a whole disc must not keep every hunk.
    for (uintmax_t index = 0; index < 100; ++index) {
        REQUIRE(HoldsPattern(cache.Get(index, [&](std::span<uint8_t> out) { fill(index, out); }), index));
        REQUIRE(cache.Size() <= kCapacity);
    }
    REQUIRE(cache.Size() == kCapacity);

    // Hunk 0 was evicted long ago: reading it again decompresses it again, with the right data.
    filled.clear();
    REQUIRE(HoldsPattern(cache.Get(0, [&](std::span<uint8_t> out) { fill(0, out); }), 0));
    REQUIRE(filled == std::vector<uintmax_t>{0});
}

TEST_CASE("CHD hunk cache evicts the least recently used hunk", "[media][loader][chd]") {
    constexpr size_t kHunkBytes = 64;
    std::vector<uintmax_t> filled;
    const CountingFill fill{kHunkBytes, filled};
    ymir::media::loader::chd::HunkCache cache{3, kHunkBytes};
    auto get = [&](uintmax_t index) { return cache.Get(index, [&](std::span<uint8_t> out) { fill(index, out); }); };

    get(1);
    get(2);
    get(3);
    get(1); // 1 is now more recent than 2 and 3
    get(4); // evicts 2, the least recently used

    filled.clear();
    REQUIRE(HoldsPattern(get(1), 1));
    REQUIRE(HoldsPattern(get(3), 3));
    REQUIRE(HoldsPattern(get(4), 4));
    REQUIRE(filled.empty());
    REQUIRE(HoldsPattern(get(2), 2));
    REQUIRE(filled == std::vector<uintmax_t>{2});
}

namespace {

std::shared_ptr<ymir::media::IBinaryReader> MakeMemoryReader(std::vector<uint8_t> data) {
    return std::make_shared<ymir::media::MemoryBinaryReader>(std::move(data));
}

} // namespace

// Ymir 64192c4f: a read that starts in the pregap must continue into the file contents.
TEST_CASE("Subview reads across the pregap into the file", "[media][reader]") {
    const auto base = MakeMemoryReader({1, 2, 3, 4, 5, 6, 7, 8});
    const ymir::media::SharedSubviewBinaryReader view{base, 0, 8, 4, 4};

    std::array<uint8_t, 8> out{};
    REQUIRE(view.Read(2, 8, out) == 8);
    REQUIRE(out == std::array<uint8_t, 8>{0, 0, 1, 2, 3, 4, 5, 6});
}

// Ymir 64192c4f: a read that starts in the file must continue into the postgap.
TEST_CASE("Subview reads across the file into the postgap", "[media][reader]") {
    const auto base = MakeMemoryReader({1, 2, 3, 4, 5, 6, 7, 8});
    const ymir::media::SharedSubviewBinaryReader view{base, 0, 8, 4, 4};

    std::array<uint8_t, 6> out{};
    REQUIRE(view.Read(10, 6, out) == 6);
    REQUIRE(out == std::array<uint8_t, 6>{7, 8, 0, 0, 0, 0});
}

// Ymir e5e5ae3f: a read that spans two readers must be joined, not cut at the first reader.
TEST_CASE("Composite reader joins a read that spans two readers", "[media][reader]") {
    ymir::media::CompositeBinaryReader composite{};
    composite.Append(MakeMemoryReader({1, 2, 3, 4}));
    composite.Append(MakeMemoryReader({5, 6, 7, 8}));

    std::array<uint8_t, 4> out{};
    REQUIRE(composite.Read(2, 4, out) == 4);
    REQUIRE(out == std::array<uint8_t, 4>{3, 4, 5, 6});
}

namespace {

// Writes an ISO 9660 directory record at the given offset; returns its size.
size_t WriteDirRecord(std::vector<uint8_t>& image, size_t offset, uint32_t extent, uint32_t size, bool dir,
                      std::string_view id) {
    const size_t recordSize = (33 + id.size() + 1) & ~size_t{1};
    uint8_t* rec = &image[offset];
    rec[0] = static_cast<uint8_t>(recordSize);
    util::WriteLE<uint32_t>(&rec[2], extent);
    util::WriteLE<uint32_t>(&rec[10], size);
    rec[25] = dir ? 0x02 : 0x00;
    rec[32] = static_cast<uint8_t>(id.size());
    std::copy(id.begin(), id.end(), &rec[33]);
    return recordSize;
}

// A one-track data disc (2048-byte sectors from FAD 150) whose root directory holds A.BIN (LBA 24, 3 sectors) and
// B.BIN (LBA 27, 2 sectors).
ymir::media::Disc MakeTwoFileDisc() {
    constexpr uint32_t kSectors = 40;
    std::vector<uint8_t> image(kSectors * 2048, 0);
    const auto sector = [&](uint32_t lba) { return &image[lba * 2048]; };
    for (uint32_t lba : {16u, 17u}) {
        uint8_t* vd = sector(lba);
        vd[0] = lba == 16 ? 1 : 255; // primary volume descriptor, then the terminator
        std::copy_n("CD001", 5, &vd[1]);
        vd[6] = 1;
    }
    util::WriteLE<uint32_t>(&sector(16)[132], 10); // path table size
    util::WriteLE<uint32_t>(&sector(16)[140], 18); // LSB path table at LBA 18
    uint8_t* path = sector(18);
    path[0] = 1;                                 // root: directory ID length 1
    util::WriteLE<uint32_t>(&path[2], 19); // extent
    util::WriteLE<uint16_t>(&path[6], 1);  // parent
    size_t offset = 19 * 2048;
    offset += WriteDirRecord(image, offset, 19, 2048, true, std::string_view("\0", 1));
    offset += WriteDirRecord(image, offset, 19, 2048, true, std::string_view("\1", 1));
    offset += WriteDirRecord(image, offset, 24, 3 * 2048, false, "A.BIN;1");
    WriteDirRecord(image, offset, 27, 2 * 2048, false, "B.BIN;1");

    ymir::media::Disc disc{};
    disc.header.hwID = std::string(ymir::media::SaturnHeader::kExpectedHwId);
    auto& session = disc.sessions.emplace_back();
    session.numTracks = 1;
    session.startFrameAddress = 0;
    session.endFrameAddress = 150 + kSectors - 1;
    auto& track = session.tracks[0];
    track.controlADR = 0x41;
    track.SetSectorSize(2048);
    track.startFrameAddress = track.index01FrameAddress = 150;
    track.endFrameAddress = session.endFrameAddress;
    track.indices = {{150, track.endFrameAddress}};
    track.binaryReader = std::make_unique<ymir::media::MemoryBinaryReader>(std::move(image));
    return disc;
}

} // namespace

// Ymir e2c87ed: the file lookup takes a FAD (LBA + 150), the file extents are LBAs.
TEST_CASE("Filesystem finds the file at a frame address", "[media][filesystem]") {
    const auto disc = MakeTwoFileDisc();
    ymir::media::fs::Filesystem fs{};
    REQUIRE(fs.Read(disc));

    CHECK(fs.GetPathAtFrameAddress(150 + 24) == "A.BIN");
    CHECK(fs.GetPathAtFrameAddress(150 + 25) == "A.BIN");
    CHECK(fs.GetPathAtFrameAddress(150 + 27) == "B.BIN");
    const auto* file = fs.GetFileAtFrameAddress(150 + 27);
    REQUIRE(file != nullptr);
    CHECK(file->Name() == "B.BIN");
    CHECK(file->FrameAddress() == 27);

    // Not in a file: the directory sectors, before the first FAD, past the last file
    CHECK(fs.GetPathAtFrameAddress(150 + 19).empty());
    CHECK(fs.GetPathAtFrameAddress(100).empty());
    CHECK(fs.GetPathAtFrameAddress(150 + 30).empty());
    // Before the fix the LBA of a file found it, 150 sectors early
    CHECK(fs.GetPathAtFrameAddress(24).empty());
    // Not changed by the fix (upstream has the same code): files are keyed by their last sector and looked up with
    // upper_bound, so a file's last sector is not found. Only the debug log and the probes use the lookup.
    // Flip these two CHECKs when the last-sector lookup miss is fixed.
    CHECK(fs.GetPathAtFrameAddress(150 + 26).empty());
    CHECK(fs.GetPathAtFrameAddress(150 + 28).empty());
}

namespace {

// A one-track data disc whose root directory (LBA 19) holds A.BIN (LBA 24) and the directory SUB (LBA 20), which holds
// C.BIN (LBA 30). subParent is SUB's parent directory number in the path table (1-based; the root is 1).
ymir::media::Disc MakeSubdirDisc(uint16_t subParent) {
    constexpr uint32_t kSectors = 40;
    std::vector<uint8_t> image(kSectors * 2048, 0);
    const auto sector = [&](uint32_t lba) { return &image[lba * 2048]; };
    for (uint32_t lba : {16u, 17u}) {
        uint8_t *vd = sector(lba);
        vd[0] = lba == 16 ? 1 : 255;
        std::copy_n("CD001", 5, &vd[1]);
        vd[6] = 1;
    }
    util::WriteLE<uint32_t>(&sector(16)[132], 22); // path table size: root (10 bytes) and SUB (12 bytes)
    util::WriteLE<uint32_t>(&sector(16)[140], 18); // LSB path table at LBA 18
    uint8_t *path = sector(18);
    path[0] = 1; // root
    util::WriteLE<uint32_t>(&path[2], 19);
    util::WriteLE<uint16_t>(&path[6], 1);
    path += 10;
    path[0] = 3; // SUB
    util::WriteLE<uint32_t>(&path[2], 20);
    util::WriteLE<uint16_t>(&path[6], subParent);
    std::copy_n("SUB", 3, &path[8]);

    size_t offset = 19 * 2048;
    offset += WriteDirRecord(image, offset, 19, 2048, true, std::string_view("\0", 1));
    offset += WriteDirRecord(image, offset, 19, 2048, true, std::string_view("\1", 1));
    offset += WriteDirRecord(image, offset, 24, 2 * 2048, false, "A.BIN;1");
    WriteDirRecord(image, offset, 20, 2048, true, "SUB");
    offset = 20 * 2048;
    offset += WriteDirRecord(image, offset, 20, 2048, true, std::string_view("\0", 1));
    offset += WriteDirRecord(image, offset, 19, 2048, true, std::string_view("\1", 1));
    WriteDirRecord(image, offset, 30, 2 * 2048, false, "C.BIN;1"); // two sectors: the lookup misses a file's last sector

    ymir::media::Disc disc{};
    disc.header.hwID = std::string(ymir::media::SaturnHeader::kExpectedHwId);
    auto &session = disc.sessions.emplace_back();
    session.numTracks = 1;
    session.endFrameAddress = 150 + kSectors - 1;
    auto &track = session.tracks[0];
    track.controlADR = 0x41;
    track.SetSectorSize(2048);
    track.startFrameAddress = track.index01FrameAddress = 150;
    track.endFrameAddress = session.endFrameAddress;
    track.indices = {{150, track.endFrameAddress}};
    track.binaryReader = std::make_unique<ymir::media::MemoryBinaryReader>(std::move(image));
    return disc;
}

} // namespace

TEST_CASE("Filesystem builds the path of a subdirectory", "[media][filesystem]") {
    const auto disc = MakeSubdirDisc(1);
    ymir::media::fs::Filesystem fs{};
    REQUIRE(fs.Read(disc));
    CHECK(fs.GetPathAtFrameAddress(150 + 30) == "SUB/C.BIN");

    ymir::media::fs::FilesystemState state{fs};
    REQUIRE(state.ChangeDirectory(0xFFFFFF));
    REQUIRE(state.ChangeDirectory(3)); // SUB
    CHECK(state.GetCurrentPath() == "SUB");
    REQUIRE(state.ChangeDirectory(1)); // parent
    CHECK(state.GetCurrentPath() == "/");
}

TEST_CASE("Filesystem ignores a parent directory number outside the path table", "[media][filesystem][brimir]") {
    // Brimir fix (upstream Ymir has the same code): parent numbers come from the disc's path table and were used
    // unchecked; 0 made the parent index 0xFFFFFFFF, and a number past the last directory indexed past the list.
    const uint16_t parent = GENERATE(uint16_t{0}, uint16_t{3}, uint16_t{0xFFFF});
    CAPTURE(parent);
    const auto disc = MakeSubdirDisc(parent);
    ymir::media::fs::Filesystem fs{};
    REQUIRE(fs.Read(disc));
    CHECK(fs.GetPathAtFrameAddress(150 + 30) == "SUB/C.BIN");

    ymir::media::fs::FilesystemState state{fs};
    REQUIRE(state.ChangeDirectory(0xFFFFFF));
    REQUIRE(state.ChangeDirectory(3)); // SUB
    CHECK_FALSE(state.ChangeDirectory(1)); // no valid parent: rejected, and the state is unchanged
    CHECK(state.GetCurrentPath() == "SUB");
}

TEST_CASE("Filesystem state rejects entering a directory before one is selected", "[media][filesystem][brimir]") {
    // Brimir fix (upstream Ymir has the same code): after a reset there is no current directory (~0) until the root is
    // selected, and ChangeDirectory with a file ID of 2 or more indexed the directory list with it.
    const auto disc = MakeSubdirDisc(1);
    ymir::media::fs::Filesystem fs{};
    REQUIRE(fs.Read(disc));
    ymir::media::fs::FilesystemState state{fs};
    REQUIRE_FALSE(state.HasCurrentDirectory());
    CHECK_FALSE(state.ChangeDirectory(3));
    CHECK_FALSE(state.HasCurrentDirectory());
}

// Track numbers read from an image index Session::tracks (99 entries). Every loader must reject a number outside 1-99
// instead of writing out of bounds. The loaders are called directly: LoadDisc falls through to the next loader when
// one rejects the file.

namespace {

void WriteZeros(const std::filesystem::path &path, size_t size) {
    std::ofstream out{path, std::ios::binary};
    const std::vector<char> zeros(size, 0);
    out.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
}

void WriteBytes(const std::filesystem::path &path, const std::vector<uint8_t> &data) {
    std::ofstream out{path, std::ios::binary};
    out.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
}

struct TempDir {
    std::filesystem::path path = MakeTempDir();
    ~TempDir() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

bool LoadCue(const TempDir &tmp, std::string_view tracks) {
    WriteZeros(tmp.path / "data.bin", 4 * 2352);
    const auto cue = tmp.path / "disc.cue";
    WriteText(cue, "FILE \"data.bin\" BINARY\n" + std::string(tracks));
    ymir::media::Disc disc;
    return ymir::media::loader::bincue::Load(cue, disc, false, SilentCb());
}

void WriteBE32(std::vector<uint8_t> &data, size_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        data[offset + i] = static_cast<uint8_t>(value >> (24 - i * 8));
    }
}

void WriteBE64(std::vector<uint8_t> &data, size_t offset, uint64_t value) {
    WriteBE32(data, offset, static_cast<uint32_t>(value >> 32));
    WriteBE32(data, offset + 4, static_cast<uint32_t>(value));
}

// Loads an uncompressed one-hunk CHD v5 whose only metadata entry is the given CHT2 track string.
bool LoadChd(const TempDir &tmp, std::string_view trackMetadata, bool preload = false) {
    constexpr uint32_t kHunkBytes = 2448;
    std::vector<uint8_t> file(kHunkBytes * 2, 0);
    std::copy_n("MComprHD", 8, file.begin());
    WriteBE32(file, 8, 124); // header length
    WriteBE32(file, 12, 5);  // version; compressors (16-31) are all CHD_CODEC_NONE
    WriteBE64(file, 32, kHunkBytes); // logical bytes
    WriteBE64(file, 40, 124);        // map offset; its single entry is 0: hunk 0 reads as zeros
    WriteBE64(file, 48, 128);        // metadata offset
    WriteBE32(file, 56, kHunkBytes); // hunk bytes
    WriteBE32(file, 60, kHunkBytes); // unit bytes
    std::copy_n("CHT2", 4, file.begin() + 128);
    WriteBE32(file, 132, (1u << 24) | static_cast<uint32_t>(trackMetadata.size() + 1)); // flags | length (with NUL)
    WriteBE64(file, 136, 0);                                                             // no next entry
    std::copy(trackMetadata.begin(), trackMetadata.end(), file.begin() + 144);

    const auto chd = tmp.path / "disc.chd";
    WriteBytes(chd, file);
    ymir::media::Disc disc;
    return ymir::media::loader::chd::Load(chd, disc, preload, SilentCb());
}

std::string ChdTrack(std::string_view number) {
    return "TRACK:" + std::string(number) +
           " TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:1 PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0";
}

// Loads an MDS/MDF pair with one session holding a lead-out block (A2) and one track block.
bool LoadMds(const TempDir &tmp, uint16_t firstTrack, uint16_t lastTrack, uint8_t trackNum, uint8_t controlADR = 0x14) {
    constexpr size_t kSessionOffset = 0x58;
    constexpr size_t kBlocksOffset = kSessionOffset + 0x18;
    constexpr size_t kFooterOffset = kBlocksOffset + 2 * 0x50;
    constexpr size_t kNameOffset = kFooterOffset + 0x10;
    std::vector<uint8_t> mds(kNameOffset + 8, 0);
    std::copy_n("MEDIA DESCRIPTOR", 16, mds.begin());
    util::WriteLE<uint16_t>(&mds[0x10], 0x0301); // version
    util::WriteLE<uint16_t>(&mds[0x14], 1);      // sessions
    util::WriteLE<uint32_t>(&mds[0x50], kSessionOffset);

    uint8_t *session = &mds[kSessionOffset];
    util::WriteLE<uint16_t>(&session[0x08], 1); // session number
    session[0x0A] = 2;                          // blocks
    util::WriteLE<uint16_t>(&session[0x0C], firstTrack);
    util::WriteLE<uint16_t>(&session[0x0E], lastTrack);
    util::WriteLE<uint32_t>(&session[0x14], kBlocksOffset);

    uint8_t *leadOut = &mds[kBlocksOffset];
    leadOut[0x04] = 0xA2;
    leadOut[0x0A] = 4; // 00:04:00

    uint8_t *track = &mds[kBlocksOffset + 0x50];
    track[0x02] = controlADR; // control/ADR, nibbles swapped: 0x14 is a data track
    track[0x04] = trackNum;
    util::WriteLE<uint16_t>(&track[0x10], 2352);
    util::WriteLE<uint32_t>(&track[0x34], kFooterOffset);

    util::WriteLE<uint32_t>(&mds[kFooterOffset], kNameOffset);
    std::copy_n("*.mdf", 5, mds.begin() + kNameOffset); // "*.mdf" names the MDF next to the MDS

    const auto mdsPath = tmp.path / "disc.mds";
    WriteBytes(mdsPath, mds);
    WriteZeros(tmp.path / "disc.mdf", 4 * 2352);
    ymir::media::Disc disc;
    return ymir::media::loader::mdfmds::Load(mdsPath, disc, false, SilentCb());
}

std::string CcdEntry(int index, int session, int point, int pmin, int psec, int control = 4, int adr = 1) {
    return "[Entry " + std::to_string(index) + "]\nSession=" + std::to_string(session) +
           "\nPoint=" + std::to_string(point) + "\nADR=" + std::to_string(adr) + "\nControl=" + std::to_string(control) + "\nPMin=" + std::to_string(pmin) +
           "\nPSec=" + std::to_string(psec) + "\nPFrame=0\nPLBA=0\n";
}

// Loads a one-session CCD/IMG pair: points A0/A1 name the first and last track, A2 the lead-out at 00:04:00, and
// trackPoint is the one track entry (starting at 00:02:00). A non-zero extraSession adds a copy of the track entry
// for that session.
bool LoadCcd(const TempDir &tmp, int firstTrack, int lastTrack, int trackPoint, int extraSession = 0, int trackControl = 4, int trackADR = 1) {
    const auto ccd = tmp.path / "disc.ccd";
    WriteText(ccd, "[CloneCD]\nVersion=3\n[Disc]\nSessions=1\nDataTracksScrambled=0\n" +
                       CcdEntry(0, 1, 0xA0, firstTrack, 0) + CcdEntry(1, 1, 0xA1, lastTrack, 0) +
                       CcdEntry(2, 1, 0xA2, 0, 4) + CcdEntry(3, 1, trackPoint, 0, 2, trackControl, trackADR) +
                       (extraSession != 0 ? CcdEntry(4, extraSession, trackPoint, 0, 2) : std::string{}));
    WriteZeros(tmp.path / "disc.img", 4 * 2352);
    ymir::media::Disc disc;
    return ymir::media::loader::ccd::Load(ccd, disc, false, SilentCb());
}

} // namespace

TEST_CASE("CUE loader accepts track numbers 1 and 99", "[media][loader][cue][tracknum]") {
    TempDir tmp;
    REQUIRE(LoadCue(tmp, "  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
                         "  TRACK 99 AUDIO\n    INDEX 01 00:00:02\n"));
}

TEST_CASE("CUE loader rejects a track number above 99", "[media][loader][cue][tracknum]") {
    TempDir tmp;
    REQUIRE_FALSE(LoadCue(tmp, "  TRACK 100 AUDIO\n    INDEX 01 00:00:00\n"));
}

TEST_CASE("CUE loader rejects track number 0", "[media][loader][cue][tracknum]") {
    TempDir tmp;
    REQUIRE_FALSE(LoadCue(tmp, "  TRACK 00 AUDIO\n    INDEX 01 00:00:00\n"));
}

TEST_CASE("CUE loader rejects a track number lower than the one before it", "[media][loader][cue][tracknum]") {
    TempDir tmp;
    REQUIRE_FALSE(LoadCue(tmp, "  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n"
                               "  TRACK 03 AUDIO\n    INDEX 01 00:00:01\n"
                               "  TRACK 02 AUDIO\n    INDEX 01 00:00:02\n"));
}

TEST_CASE("CHD loader accepts track 1", "[media][loader][chd][tracknum]") {
    const bool preload = GENERATE(false, true);
    CAPTURE(preload);
    TempDir tmp;
    REQUIRE(LoadChd(tmp, ChdTrack("1"), preload));
}

TEST_CASE("CHD loader rejects a track number outside 1-99", "[media][loader][chd][tracknum]") {
    const std::string number = GENERATE("0", "100", "-1");
    CAPTURE(number);
    TempDir tmp;
    REQUIRE_FALSE(LoadChd(tmp, ChdTrack(number)));
}

TEST_CASE("CHD loader rejects truncated track metadata", "[media][loader][chd][tracknum]") {
    const std::string metadata = GENERATE("TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAM", "TRAC");
    CAPTURE(metadata);
    TempDir tmp;
    REQUIRE_FALSE(LoadChd(tmp, metadata));
}

TEST_CASE("MDS loader accepts track 1", "[media][loader][mds][tracknum]") {
    TempDir tmp;
    REQUIRE(LoadMds(tmp, 1, 1, 1));
}

TEST_CASE("MDS loader rejects track number 0", "[media][loader][mds][tracknum]") {
    TempDir tmp;
    REQUIRE_FALSE(LoadMds(tmp, 0, 1, 0));
}

TEST_CASE("MDS loader rejects a last track number above 99", "[media][loader][mds][tracknum]") {
    TempDir tmp;
    REQUIRE_FALSE(LoadMds(tmp, 1, 200, 1));
}

TEST_CASE("MDS loader rejects a last track that has no track block", "[media][loader][mds][tracknum]") {
    TempDir tmp;
    REQUIRE_FALSE(LoadMds(tmp, 1, 2, 1));
}

TEST_CASE("CCD loader accepts track 1", "[media][loader][ccd][tracknum]") {
    TempDir tmp;
    REQUIRE(LoadCcd(tmp, 1, 1, 1));
}

TEST_CASE("CCD loader rejects first and last track numbers outside 1-99", "[media][loader][ccd][tracknum]") {
    TempDir tmp;
    SECTION("track 0") {
        REQUIRE_FALSE(LoadCcd(tmp, 0, 1, 1));
    }
    SECTION("track 100") {
        REQUIRE_FALSE(LoadCcd(tmp, 100, 100, 100));
    }
    SECTION("first after last") {
        REQUIRE_FALSE(LoadCcd(tmp, 2, 1, 1));
    }
}

TEST_CASE("Reading a sector of an unsupported size stays within the sector buffer", "[media][disc]") {
    // Brimir fix (upstream Ymir has the same code): the data is placed after the parts the track lacks (sync bytes,
    // header), so sizes between the supported ones (2337-2339, 2341-2351, from a CUE's MODE1/<n> or an MDS) wrote up
    // to 15 bytes past the 2352-byte buffer.
    const uint32_t size = GENERATE(2337u, 2339u, 2341u, 2351u);
    CAPTURE(size);
    ymir::media::Track track;
    track.controlADR = 0x41;
    track.SetSectorSize(size);
    track.startFrameAddress = 150;
    track.endFrameAddress = 151;
    track.binaryReader = std::make_unique<ymir::media::MemoryBinaryReader>(std::vector<uint8_t>(2 * size, 0x11));
    std::array<uint8_t, 2352 + 16> buf{};
    std::fill(buf.begin() + 2352, buf.end(), uint8_t{0xAA});
    CHECK_FALSE(track.ReadSector(150, std::span<uint8_t, 2352>(buf.data(), 2352)));
    CHECK(std::all_of(buf.begin() + 2352, buf.end(), [](uint8_t b) { return b == 0xAA; }));
}

TEST_CASE("Reading a sector of each supported size", "[media][disc]") {
    const uint32_t size = GENERATE(2048u, 2324u, 2336u, 2340u, 2352u);
    CAPTURE(size);
    ymir::media::Track track;
    track.controlADR = 0x41;
    track.SetSectorSize(size);
    track.startFrameAddress = 150;
    track.endFrameAddress = 151;
    track.binaryReader = std::make_unique<ymir::media::MemoryBinaryReader>(std::vector<uint8_t>(2 * size, 0x11));
    std::array<uint8_t, 2352> buf{};
    CHECK(track.ReadSector(150, buf));
}

TEST_CASE("A session with no tracks builds an empty table of contents", "[media][disc]") {
    // Brimir fix (upstream Ymir has the same code): with no track, BuildTOC read tracks[0xFFFFFFFF] for the lead-in
    // entries A0, A1 and A2
    ymir::media::Session session;
    session.BuildTOC();
    CHECK(session.toc[99] == 0xFFFFFFFF);
    CHECK(session.toc[100] == 0xFFFFFFFF);
    CHECK(session.toc[101] == 0xFFFFFFFF);
    CHECK(session.leadInTOCCount == 0);
}

TEST_CASE("CCD and MDS loaders reject a disc with no data or audio track", "[media][loader][tracknum]") {
    // Control/ADR 0 marks no track: a session of them has nothing to play
    TempDir tmp;
    SECTION("CCD") {
        REQUIRE(LoadCcd(tmp, 1, 1, 1));
        CHECK_FALSE(LoadCcd(tmp, 1, 1, 1, 0, 0, 0));
    }
    SECTION("MDS") {
        REQUIRE(LoadMds(tmp, 1, 1, 1));
        CHECK_FALSE(LoadMds(tmp, 1, 1, 1, 0x00));
    }
}

TEST_CASE("CCD loader rejects an entry for a session the disc does not have", "[media][loader][ccd][tracknum]") {
    TempDir tmp;
    REQUIRE_FALSE(LoadCcd(tmp, 1, 1, 1, 30));
}
