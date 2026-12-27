#include "catch_amalgamated.hpp"

#include <ymir/hw/cdblock/cdblock.hpp>

#include <ymir/media/binary_reader/binary_reader_mem.hpp>
#include <ymir/media/filesystem.hpp>
#include <ymir/util/data_ops.hpp>

#include <algorithm>
#include <memory>
#include <string_view>
#include <vector>

namespace {

using namespace ymir;
using namespace ymir::cdblock;

struct CDBlockFixture {
    core::Scheduler scheduler;
    media::Disc disc;
    media::fs::Filesystem fs;
    core::Configuration::CDBlock config;
    sys::SH2Bus bus;
    CDBlock block{scheduler, disc, fs, config};
    savestate::CDBlockSaveState state{};

    // runDriveEvents keeps the drive state event scheduled so sectors are actually read during Advance.
    explicit CDBlockFixture(uint32 firstTrackIndex = 0, bool runDriveEvents = false) {
        // A preceding session ensures commands keep using the last session's track table.
        disc.sessions.resize(2);
        auto &session = disc.sessions.back();
        session.numTracks = 3;
        session.firstTrackIndex = firstTrackIndex;
        session.lastTrackIndex = firstTrackIndex + 2;
        session.startFrameAddress = 150;
        session.endFrameAddress = 9999;
        const uint32 starts[] = {150, 600, 1200};
        const uint32 index01[] = {225, 750, 1200};
        const uint32 ends[] = {599, 1199, 9999};
        for (uint32 i = 0; i < 3; ++i) {
            auto &track = session.tracks[firstTrackIndex + i];
            track.startFrameAddress = starts[i];
            track.index01FrameAddress = index01[i];
            track.endFrameAddress = ends[i];
            track.controlADR = i == 1 ? 0x01 : 0x41;
            track.SetSectorSize(2352);
            track.indices = {{starts[i], index01[i] - 1}, {index01[i], ends[i]}};
        }
        block.MapMemory(bus);
        // By default only command events run: these tests do not read sectors or emulate seek delays.
        if (!runDriveEvents) {
            scheduler.Reset();
        }
        block.SaveState(state);
        state.readSpeed = 2;
        block.LoadState(state);
    }

    std::array<uint16, 4> Command(uint16 cr1, uint16 cr2 = 0, uint16 cr3 = 0, uint16 cr4 = 0) {
        bus.Write<uint16>(0x5800008, 0);
        bus.Write<uint16>(0x5800018, cr1);
        bus.Write<uint16>(0x580001C, cr2);
        bus.Write<uint16>(0x5800020, cr3);
        bus.Write<uint16>(0x5800024, cr4);
        scheduler.Advance(50);
        REQUIRE((bus.Read<uint16>(0x5800008) & kHIRQ_CMOK) != 0);
        std::array<uint16, 4> response{};
        for (uint32 i = 0; i < response.size(); ++i) {
            response[i] = bus.Read<uint16>(0x5800018 + i * 4);
        }
        block.SaveState(state);
        return response;
    }

    std::array<uint16, 4> Seek(uint32 fad) {
        return Command(static_cast<uint16>(0x1180 | (fad >> 16)), static_cast<uint16>(fad));
    }

    void Position(uint32 fad) {
        const auto &session = disc.sessions.back();
        const auto *track = session.FindTrack(fad);
        REQUIRE(track != nullptr);
        state.status = {kStatusCodePause, fad, 0, 0, track->controlADR,
                        static_cast<uint8>(track->index), track->FindIndex(fad)};
        block.LoadState(state);
    }

    void Play(uint32 start, uint32 length, uint8 mode) {
        Command(static_cast<uint16>(0x1080 | (start >> 16)), static_cast<uint16>(start),
                static_cast<uint16>((mode << 8) | 0x80 | (length >> 16)), static_cast<uint16>(length));
    }
};

// Appends a buffer to the given partition through the save state: partition buffers are stored first, in order.
void AddBuffer(CDBlockFixture &cd, uint8 partition, uint16 size, uint8 mode, bool form2) {
    auto it = std::find_if(cd.state.buffers.begin(), cd.state.buffers.end(),
                           [](const auto &buffer) { return buffer.partitionIndex == 0xFF; });
    REQUIRE(it != cd.state.buffers.end());
    it->data.fill(0);
    it->partitionIndex = partition;
    it->size = size;
    it->data[0xF] = mode;
    it->data[0x12] = form2 ? 0x20 : 0;
    cd.block.LoadState(cd.state);
}

} // namespace

TEST_CASE("HLE FAD seek reports one-based tracks and preserves clamps", "[cdblock-hle][backport]") {
    const auto first = GENERATE(0u, 8u);
    auto cd = std::make_unique<CDBlockFixture>(first);
    for (const auto fad : {149u, 225u, 750u, 1250u, 10000u, 11000u}) {
        CAPTURE(first, fad);
        const auto response = cd->Seek(fad);
        const uint32 expectedFAD = std::clamp(fad, 150u, 10000u);
        const uint32 expectedTrack = fad >= 10000 ? 0xAA : first + (fad < 600 ? 1 : fad < 1200 ? 2 : 3);
        CHECK((response[1] & 0xFFu) == expectedTrack);
        CHECK(cd->state.status.track == expectedTrack);
        CHECK(cd->state.status.frameAddress == expectedFAD);
        CHECK(cd->state.status.statusCode == kStatusCodePause);
        CHECK(cd->state.status.index == 1);
    }
}

TEST_CASE("HLE FAD playback resets before resolving track metadata", "[cdblock-hle][backport]") {
    struct Case { uint32 current, start; uint8 track, index, controlADR; uint32 cycles; };
    const Case cases[] = {
        {800, 225, 1, 1, 0x41, kDriveCyclesPlaying1x / 2},
        {800, 600, 2, 0, 0x01, kDriveCyclesPlaying1x},
        {1250, 600, 2, 0, 0x01, kDriveCyclesPlaying1x},
        {10000, 225, 1, 1, 0x41, kDriveCyclesPlaying1x / 2},
    };
    for (const auto &c : cases) {
        CAPTURE(c.current, c.start);
        auto cd = std::make_unique<CDBlockFixture>();
        cd->Seek(c.current);
        cd->Play(c.start, 10000 - c.start, 0);
        CHECK(cd->state.status.statusCode == kStatusCodeSeek);
        CHECK(cd->state.status.frameAddress == c.start);
        CHECK(cd->state.status.track == c.track);
        CHECK(cd->state.status.index == c.index);
        CHECK(cd->state.status.controlADR == c.controlADR);
        CHECK(cd->state.targetDriveCycles == c.cycles);
        CHECK(cd->state.playEndPos == 9999);
    }
}

TEST_CASE("HLE FAD playback preserves continue and range handling", "[cdblock-hle][backport]") {
    const auto mode = GENERATE(0x80, 0xFF);
    // end + 1 remains in range, including when it is the disc leadout boundary.
    struct Case { uint32 current, length, expected; uint8 status; };
    const Case cases[] = {
        {800, 775, 800, kStatusCodeSeek},
        {150, 775, 225, kStatusCodeSeek},
        {1001, 775, 225, kStatusCodeSeek},
        {1000, 775, 1000, kStatusCodeSeek},
        {10000, 9775, 10000, kStatusCodePause},
    };
    for (const auto &c : cases) {
        CAPTURE(mode, c.current, c.length);
        auto cd = std::make_unique<CDBlockFixture>();
        cd->Seek(c.current);
        cd->Play(225, c.length, static_cast<uint8>(mode));
        CHECK(cd->state.status.frameAddress == c.expected);
        CHECK(cd->state.status.statusCode == c.status);
        CHECK(cd->state.playEndPos == 225 + c.length - 1);
        if (c.status == kStatusCodeSeek) {
            const auto *track = cd->disc.sessions.back().FindTrack(c.expected);
            REQUIRE(track != nullptr);
            CHECK(cd->state.status.track == track->index);
            CHECK(cd->state.status.index == track->FindIndex(c.expected));
            CHECK(cd->state.status.controlADR == track->controlADR);
            CHECK(cd->state.targetDriveCycles == kDriveCyclesPlaying1x / (track->controlADR == 0x41 ? 2 : 1));
        }
    }
}

TEST_CASE("HLE subcode Q counts down to INDEX 01 then counts up in BCD", "[cdblock-hle][backport]") {
    const auto first = GENERATE(0u, 8u);
    struct Case { uint32 fad; uint16 minute, second, frame; };
    const Case cases[] = {
        {150, 0, 0x01, 0}, {224, 0, 0, 0x01}, {225, 0, 0, 0}, {226, 0, 0, 0x01},
        {600, 0, 0x02, 0}, {675, 0, 0x01, 0}, {749, 0, 0, 0x01}, {750, 0, 0, 0},
        {751, 0, 0, 0x01}, {824, 0, 0, 0x74}, {825, 0, 0x01, 0},
        {1200, 0, 0, 0}, {1949, 0, 0x09, 0x74}, {1950, 0, 0x10, 0},
        {5699, 0, 0x59, 0x74}, {5700, 0x01, 0, 0},
    };
    auto cd = std::make_unique<CDBlockFixture>(first);
    for (const auto &c : cases) {
        CAPTURE(first, c.fad);
        cd->Position(c.fad);
        const auto response = cd->Command(0x2000);
        REQUIRE(response[1] == 5);
        CHECK((cd->state.HIRQ & kHIRQ_DRDY) != 0);
        // Inspect the synthesized bytes without changing the existing transfer/save layout.
        const auto &q = cd->state.xferBuffer;
        const uint16 track = first == 0 ? (c.fad < 600 ? 0x01 : c.fad < 1200 ? 0x02 : 0x03)
                                       : (c.fad < 600 ? 0x09 : c.fad < 1200 ? 0x10 : 0x11);
        CHECK(q[0] == cd->state.status.controlADR);
        CHECK(q[1] == track);
        CHECK(q[2] == cd->state.status.index);
        CHECK(q[3] == c.minute);
        CHECK(q[4] == c.second);
        CHECK(q[5] == c.frame);
        CHECK(q[6] == 0);
        const auto bcd = [](uint32 value) { return (value / 10) * 16 + value % 10; };
        CHECK(q[7] == bcd(c.fad / 4500));
        CHECK(q[8] == bcd(c.fad / 75 % 60));
        CHECK(q[9] == bcd(c.fad % 75));
    }
}

TEST_CASE("HLE subcode in the lead-out reports track AA from the lead-out start", "[cdblock-hle][brimir]") {
    // Brimir fix (upstream Ymir has the same code): a seek past the end of the disc sets track 0xAA (the lead-out), and
    // the subcode transfers then read tracks[0xAA - 1] of the 99 tracks (past the array) for the relative time and
    // reported 0xAA as BCD.
    auto cd = std::make_unique<CDBlockFixture>();
    cd->Seek(20000); // past the end (9999): the lead-out starts at 10000
    REQUIRE(cd->state.status.track == 0xAA);
    const auto response = cd->Command(0x2000);
    REQUIRE(response[1] == 5);
    const auto &q = cd->state.xferBuffer;
    CHECK(q[1] == 0xAA);
    CHECK(q[3] == 0); // relative time 00:00:00 at the start of the lead-out
    CHECK(q[4] == 0);
    CHECK(q[5] == 0);
    CHECK(q[7] == 0x02); // 10000 = 02:13:25
    CHECK(q[8] == 0x13);
    CHECK(q[9] == 0x25);

    const auto rw = cd->Command(0x2001);
    CHECK(rw[1] == 12);
}

TEST_CASE("HLE Play with FAD start and zero end plays to the end of the disc", "[cdblock-hle][backport]") {
    // Ymir f3eb28ff: an end parameter of zero is not a track/FAD type mismatch, it means "to the end of the disc".
    auto cd = std::make_unique<CDBlockFixture>();
    cd->Seek(800);
    cd->Command(0x1080, 225, 0x0000, 0x0000);
    CHECK(cd->state.status.statusCode == kStatusCodeSeek);
    CHECK(cd->state.playEndPos == 9999);
    CHECK(cd->state.playStartPos == 225);
}

// Records the order of prefetches (negative) and reads (positive), as offset / 2352 + 1.
class SeekRecorder final : public media::IBinaryReader {
public:
    explicit SeekRecorder(std::vector<int> &log)
        : m_log(log) {}
    uintmax_t Size() const final {
        return (1200 - 600) * 2352;
    }
    uintmax_t Read(uintmax_t offset, uintmax_t size, std::span<uint8> output) const final {
        m_log.push_back(static_cast<int>(offset / 2352) + 1);
        size = std::min<uintmax_t>(size, output.size());
        std::fill_n(output.begin(), size, uint8{0});
        return size;
    }
    void Prefetch(uintmax_t offset) const final {
        m_log.push_back(-(static_cast<int>(offset / 2352) + 1));
    }

private:
    std::vector<int> &m_log;
};

TEST_CASE("HLE seek asks for the target sector before the first read", "[cdblock-hle][brimir]") {
    auto cd = std::make_unique<CDBlockFixture>(0, true);
    std::vector<int> log;
    cd->disc.sessions.back().tracks[1].binaryReader = std::make_unique<SeekRecorder>(log);
    cd->Play(700, 100, 0);
    cd->scheduler.Advance(kDriveCyclesNotPlaying + kDriveCyclesPlaying1x * 6);
    REQUIRE(!log.empty());
    CHECK(log.front() == -101);
    const auto read = std::find(log.begin(), log.end(), 101);
    REQUIRE(read != log.end());
    CHECK(read - log.begin() >= 1);
    CHECK(std::count_if(log.begin(), read, [](int entry) { return entry > 0; }) == 0);
}

TEST_CASE("HLE disc playback does not use the shared scratch buffer", "[cdblock-hle][backport]") {
    // Ymir 9da025da: disc playback reads into a dedicated buffer instead of scratch buffer 0.
    auto cd = std::make_unique<CDBlockFixture>(0, true);
    cd->disc.sessions.back().tracks[1].binaryReader =
        std::make_unique<media::MemoryBinaryReader>(std::vector<uint8>((1200 - 600) * 2352, 0x5A));

    for (auto &buffer : cd->state.buffers) {
        buffer.data.fill(0xC3);
    }
    cd->block.LoadState(cd->state);

    cd->Play(600, 100, 0);
    // The drive event is already scheduled one idle period ahead; the seek then takes kSeekTicks - 1 playing ticks
    // before the first sector is read.
    cd->scheduler.Advance(kDriveCyclesNotPlaying + kDriveCyclesPlaying1x * 6);
    cd->block.SaveState(cd->state);

    CHECK(cd->state.status.frameAddress > 600);
    uint32 scratchBuffers = 0;
    for (const auto &buffer : cd->state.buffers) {
        if (buffer.partitionIndex != 255) {
            continue;
        }
        ++scratchBuffers;
        CHECK(std::all_of(buffer.data.begin(), buffer.data.end(), [](uint8 b) { return b == 0xC3; }));
    }
    CHECK(scratchBuffers > 0);
}

TEST_CASE("HLE 32-bit read from 0x5890000 pulls one transfer word", "[cdblock-hle][backport]") {
    // Ymir 838b7d3e: a 32-bit read from 0x5890000 triggers the FIFO once; 0x5818000 keeps reading two words.
    const auto makeFixture = [] {
        auto cd = std::make_unique<CDBlockFixture>();
        auto &toc = cd->disc.sessions.back().toc;
        for (uint32 i = 0; i < toc.size(); ++i) {
            toc[i] = 0x41000096u + i * 0x00010203u;
        }
        cd->Command(0x0200);
        return cd;
    };
    auto reference = makeFixture();
    const std::array<uint16, 3> words{reference->bus.Read<uint16>(0x5818000), reference->bus.Read<uint16>(0x5818000),
                                      reference->bus.Read<uint16>(0x5818000)};
    REQUIRE(words[0] != words[1]);

    auto single = makeFixture();
    CHECK(single->bus.Read<uint32>(0x5890000) == words[0]);
    CHECK(single->bus.Read<uint16>(0x5818000) == words[1]);

    auto dual = makeFixture();
    CHECK(dual->bus.Read<uint32>(0x5818000) == ((uint32{words[0]} << 16u) | words[1]));
}

TEST_CASE("HLE Calculate Actual Size waits when the range exceeds the partition", "[cdblock-hle][backport]") {
    // Ymir 1eacc2b8: ranges outside the partition report the wait flag instead of Reject and do not raise ESEL.
    for (const uint16 offset : {0x0000, 0xFFFF}) {
        CAPTURE(offset);
        auto cd = std::make_unique<CDBlockFixture>();
        const auto response = cd->Command(0x5200, offset, 0x0000, 0x0001);
        CHECK((response[0] >> 8) == (cd->state.status.statusCode | kStatusFlagWait));
        CHECK((response[0] >> 8) != kStatusReject);
        CHECK((cd->state.HIRQ & kHIRQ_ESEL) == 0);
    }
}

TEST_CASE("HLE partition commands reject partition numbers past the last partition", "[cdblock-hle][brimir]") {
    // Brimir fix (upstream Ymir checks `> kNumPartitions`): partition kNumPartitions does not exist, so Calculate
    // Actual Size and Get Sector Info must reject it instead of indexing past the partition table.
    for (const uint8 partition : {static_cast<uint8>(kNumPartitions), static_cast<uint8>(0xFF)}) {
        CAPTURE(partition);
        auto cd = std::make_unique<CDBlockFixture>();
        const uint16 partitionParam = static_cast<uint16>(partition << 8u);

        const auto calcSize = cd->Command(0x5200, 0x0000, partitionParam, 0x0001);
        CHECK((calcSize[0] >> 8) == kStatusReject);

        const auto sectorInfo = cd->Command(0x5400, 0x0000, partitionParam);
        CHECK((sectorInfo[0] >> 8) == kStatusReject);
    }
}

TEST_CASE("HLE Get Sector Number rejects partition numbers past the last partition", "[cdblock-hle][brimir]") {
    // Brimir fix (upstream Ymir has the same code): Get Sector Number had no partition check at all, so any partition
    // number from kNumPartitions to 0xFF indexed past the partition table.
    for (const uint8 partition : {static_cast<uint8>(kNumPartitions), static_cast<uint8>(0xFF)}) {
        CAPTURE(partition);
        auto cd = std::make_unique<CDBlockFixture>();
        const auto response = cd->Command(0x5100, 0x0000, static_cast<uint16>(partition << 8u));
        CHECK((response[0] >> 8) == kStatusReject);
    }
}

TEST_CASE("HLE Get Sector Number hides sectors of a get-then-delete transfer only in its partition",
          "[cdblock-hle][brimir]") {
    // Brimir fix (upstream Ymir has the same code): the sectors a get-then-delete transfer is taking were subtracted
    // from the count of whatever partition was asked about, and the 8-bit count wrapped around.
    auto cd = std::make_unique<CDBlockFixture>();
    AddBuffer(*cd, 0, 2352, 1, false);
    AddBuffer(*cd, 0, 2352, 1, false);
    AddBuffer(*cd, 1, 2352, 1, false);
    cd->Command(0x6300, 0, 0x0000, 2); // get then delete both sectors of partition 0

    CHECK(cd->Command(0x5100, 0, 0x0000)[3] == 0); // partition 0: both sectors are being taken
    CHECK(cd->Command(0x5100, 0, 0x0100)[3] == 1); // partition 1: untouched
    CHECK(cd->Command(0x5100, 0, 0x0200)[3] == 0); // partition 2: empty, not 0 - 2
}

TEST_CASE("HLE End Data Transfer after a Reset Selector emptied the transfer's partition", "[cdblock-hle][brimir]") {
    // Brimir fix (upstream Ymir has the same code): Reset Selector clears a partition without ending a get-then-delete
    // transfer from it; End Data Transfer then deleted the transfer's sectors from the empty partition (an erase past
    // the end of the deque, and the free buffer count went past the total).
    auto cd = std::make_unique<CDBlockFixture>();
    AddBuffer(*cd, 0, 2352, 1, false);
    AddBuffer(*cd, 0, 2352, 1, false);
    cd->Command(0x6300, 0, 0x0000, 2); // get then delete both sectors of partition 0
    cd->Command(0x4800, 0, 0x0000);    // Reset Selector: clear partition 0
    cd->Command(0x0600);               // End Data Transfer
    CHECK(cd->Command(0x5000)[1] == 200); // free buffers
    CHECK(cd->Command(0x5100, 0, 0x0000)[3] == 0);
}

TEST_CASE("HLE Calculate Actual Size honours the get sector length", "[cdblock-hle][backport]") {
    // Ymir 87897f8f: sizes are clamped to the get length, with Mode 2 Form 2 sectors extended to 2324 bytes.
    auto cd = std::make_unique<CDBlockFixture>();
    cd->state.getSectorLength = 2048;
    cd->block.LoadState(cd->state);
    AddBuffer(*cd, 0, 2324, 2, true);
    AddBuffer(*cd, 0, 2352, 1, false);

    cd->Command(0x5200, 0, 0, 2);
    const auto size = cd->Command(0x5300);
    CHECK((((size[0] & 0xFFu) << 16u) | size[1]) == (2324u + 2048u) / 2u);
    CHECK((cd->state.HIRQ & kHIRQ_ESEL) == 0);
}

TEST_CASE("HLE Calculate Actual Size with 0xFFFF offset and count uses the last sector",
          "[cdblock-hle][backport]") {
    // Ymir 2798c50c: offset 0xFFFF selects the last sector and count 0xFFFF extends to the end of the partition.
    auto cd = std::make_unique<CDBlockFixture>();
    cd->state.getSectorLength = 2048;
    cd->block.LoadState(cd->state);
    AddBuffer(*cd, 0, 2324, 2, true);
    AddBuffer(*cd, 0, 2352, 1, false);

    cd->Command(0x5200, 0xFFFF, 0, 0xFFFF);
    const auto size = cd->Command(0x5300);
    CHECK((((size[0] & 0xFFu) << 16u) | size[1]) == 1024u);
}

TEST_CASE("HLE pause reports Busy first", "[cdblock-hle][backport]") {
    // Ymir 08f44301, 3474b099: pausing reports Busy for a few ticks without changing the underlying drive status.
    auto cd = std::make_unique<CDBlockFixture>();
    cd->Seek(800);
    cd->Command(0x11FF, 0xFFFF);
    const auto response = cd->Command(0x0000);
    CHECK(((response[0] >> 8) & 0x0F) == kStatusCodeBusy);
    CHECK(cd->state.status.statusCode == kStatusCodePause);
    CHECK(cd->state.busyDelay == 3);
}

TEST_CASE("HLE Busy status returns to Pause once the delay elapses", "[cdblock-hle][backport]") {
    // Ymir 3474b099: ProcessDriveState counts the busy delay down; the status underneath is never replaced.
    auto cd = std::make_unique<CDBlockFixture>(0, true);
    cd->Seek(800);
    cd->Command(0x11FF, 0xFFFF);
    REQUIRE(cd->state.busyDelay == 3);

    cd->scheduler.Advance(kDriveCyclesNotPlaying * 4);
    const auto response = cd->Command(0x0000);
    CHECK(cd->state.busyDelay == 0);
    CHECK(((response[0] >> 8) & 0x0F) == kStatusCodePause);
}

TEST_CASE("HLE End Data Transfer does not report Busy", "[cdblock-hle][backport]") {
    // Ymir c5008bcb (replacing 07de41e8's one tick Busy period): End Data Transfer leaves the status alone.
    auto cd = std::make_unique<CDBlockFixture>();
    cd->Seek(800);
    const auto response = cd->Command(0x0600);
    CHECK(((response[0] >> 8) & 0x0F) == kStatusCodePause);
    CHECK(cd->state.busyDelay == 0);
}

TEST_CASE("HLE Play Disc reports Busy first", "[cdblock-hle][backport]") {
    // Ymir c5008bcb: an accepted Play Disc starts a three tick Busy period over the Seek status.
    auto cd = std::make_unique<CDBlockFixture>();
    cd->Seek(800);
    cd->Command(0x1080, 225, 0x0000, 0x0000);
    CHECK(cd->state.status.statusCode == kStatusCodeSeek);
    CHECK(cd->state.busyDelay == 3);
    const auto response = cd->Command(0x0000);
    CHECK(((response[0] >> 8) & 0x0F) == kStatusCodeBusy);
}

TEST_CASE("HLE Initialize CD System reports Busy first", "[cdblock-hle][backport]") {
    // Ymir 9f5dc718: with a disc in the drive, Initialize CD System reports Busy for three ticks before Pause.
    auto cd = std::make_unique<CDBlockFixture>();
    cd->Seek(800);
    cd->Command(0x0400);
    CHECK(cd->state.status.statusCode == kStatusCodePause);
    CHECK(cd->state.busyDelay == 3);
    const auto response = cd->Command(0x0000);
    CHECK(((response[0] >> 8) & 0x0F) == kStatusCodeBusy);
}

TEST_CASE("HLE busy delay survives a save state", "[cdblock-hle][backport]") {
    // Ymir 0a9f103e
    auto cd = std::make_unique<CDBlockFixture>();
    cd->state.busyDelay = 2;
    cd->block.LoadState(cd->state);
    savestate::CDBlockSaveState saved{};
    cd->block.SaveState(saved);
    CHECK(saved.busyDelay == 2);
}


namespace {

// Distinct TOC words so every word of the transfer can be told apart.
std::unique_ptr<CDBlockFixture> MakeTOCFixture(std::vector<uint16> &expected) {
    auto cd = std::make_unique<CDBlockFixture>();
    auto &toc = cd->disc.sessions.back().toc;
    expected.clear();
    for (uint32 i = 0; i < toc.size(); ++i) {
        toc[i] = 0x41000096u + i * 0x00010203u;
        expected.push_back(static_cast<uint16>(toc[i] >> 16u));
        expected.push_back(static_cast<uint16>(toc[i]));
    }
    cd->Command(0x0200);
    return cd;
}

} // namespace

TEST_CASE("HLE TOC transfer words are unchanged by the read FIFO", "[cdblock-hle][backport]") {
    // Ymir a8856768: the FIFO prefill must not alter the sequence of words the guest reads.
    std::vector<uint16> expected;
    auto cd = MakeTOCFixture(expected);
    REQUIRE(expected.size() == 204);
    for (uint32 i = 0; i < expected.size(); ++i) {
        CAPTURE(i);
        REQUIRE(cd->bus.Read<uint16>(0x5818000) == expected[i]);
    }
}

TEST_CASE("HLE read FIFO survives a save state mid-transfer", "[cdblock-hle][backport]") {
    // Ymir a8856768: the transfer queue and its cursors are part of the save state.
    std::vector<uint16> expected;
    auto cd = MakeTOCFixture(expected);
    for (uint32 i = 0; i < 3; ++i) {
        REQUIRE(cd->bus.Read<uint16>(0x5818000) == expected[i]);
    }
    savestate::CDBlockSaveState saved{};
    cd->block.SaveState(saved);
    CHECK(saved.xferQueueReadPos == 3);
    CHECK(saved.xferQueueWritePos == 2);
    CHECK(saved.xferQueue[0] == expected[6]);
    CHECK(saved.xferQueue[5] == expected[5]);

    auto fresh = std::make_unique<CDBlockFixture>();
    fresh->block.LoadState(saved);
    savestate::CDBlockSaveState reloaded{};
    fresh->block.SaveState(reloaded);
    CHECK(reloaded.xferQueueReadPos == saved.xferQueueReadPos);
    CHECK(reloaded.xferQueueWritePos == saved.xferQueueWritePos);
    CHECK(reloaded.xferQueue == saved.xferQueue);

    for (uint32 i = 3; i < expected.size(); ++i) {
        CAPTURE(i);
        REQUIRE(fresh->bus.Read<uint16>(0x5818000) == expected[i]);
    }
}

TEST_CASE("HLE Get Sector transfer across sectors is unchanged by the read FIFO", "[cdblock-hle][backport]") {
    // Ymir a8856768: the FIFO reads ahead across sector boundaries without skipping or repeating words.
    auto cd = std::make_unique<CDBlockFixture>();
    cd->state.getSectorLength = 2048;
    cd->block.LoadState(cd->state);
    AddBuffer(*cd, 0, 2352, 1, false);
    AddBuffer(*cd, 0, 2352, 1, false);
    uint32 seed = 0;
    for (auto &buffer : cd->state.buffers) {
        if (buffer.partitionIndex == 0) {
            for (uint32 i = 0x10; i < 0x10 + 2048; ++i) {
                buffer.data[i] = static_cast<uint8>(seed++ * 7u + 3u);
            }
        }
    }
    cd->block.LoadState(cd->state);

    cd->Command(0x6100, 0, 0, 2);
    std::vector<uint16> expected;
    for (const auto &buffer : cd->state.buffers) {
        if (buffer.partitionIndex == 0) {
            for (uint32 i = 0; i < 2048; i += 2) {
                expected.push_back(static_cast<uint16>((buffer.data[0x10 + i] << 8u) | buffer.data[0x10 + i + 1]));
            }
        }
    }
    REQUIRE(expected.size() == 2048);
    for (uint32 i = 0; i < expected.size(); ++i) {
        CAPTURE(i);
        REQUIRE(cd->bus.Read<uint16>(0x5818000) == expected[i]);
    }
}

TEST_CASE("HLE End Data Transfer reports the words pulled into the read FIFO", "[cdblock-hle][backport]") {
    // Ymir a8856768: the FIFO holds up to five words ahead of the guest; upstream counts those as transferred.
    std::vector<uint16> expected;
    auto cd = MakeTOCFixture(expected);
    for (uint32 i = 0; i < 3; ++i) {
        cd->bus.Read<uint16>(0x5818000);
    }
    const auto response = cd->Command(0x0600);
    CHECK((((response[0] & 0xFFu) << 16u) | response[1]) == 3u + 5u);
}

TEST_CASE("HLE End Data Transfer count is capped by the transfer length", "[cdblock-hle][backport]") {
    std::vector<uint16> expected;
    auto cd = MakeTOCFixture(expected);
    for (uint32 i = 0; i < 202; ++i) {
        cd->bus.Read<uint16>(0x5818000);
    }
    const auto response = cd->Command(0x0600);
    CHECK((((response[0] & 0xFFu) << 16u) | response[1]) == 204u);
}

namespace {

// Writes an ISO 9660 directory record at the given offset; returns its size.
size_t WriteDirRecord(std::vector<uint8> &image, size_t offset, uint32 extent, uint32 size, bool dir,
                      std::string_view id) {
    const size_t recordSize = (33 + id.size() + 1) & ~size_t{1};
    uint8 *rec = &image[offset];
    rec[0] = static_cast<uint8>(recordSize);
    util::WriteLE<uint32>(&rec[2], extent);
    util::WriteLE<uint32>(&rec[10], size);
    rec[25] = dir ? 0x02 : 0x00;
    rec[32] = static_cast<uint8>(id.size());
    std::copy(id.begin(), id.end(), &rec[33]);
    return recordSize;
}

// A one-track data disc (2048-byte sectors from FAD 150) whose root directory holds a single file, A.BIN.
media::Disc MakeOneFileDisc() {
    constexpr uint32 kSectors = 40;
    std::vector<uint8> image(kSectors * 2048, 0);
    const auto sector = [&](uint32 lba) { return &image[lba * 2048]; };
    for (uint32 lba : {16u, 17u}) {
        uint8 *vd = sector(lba);
        vd[0] = lba == 16 ? 1 : 255; // primary volume descriptor, then the terminator
        std::copy_n("CD001", 5, &vd[1]);
        vd[6] = 1;
    }
    util::WriteLE<uint32>(&sector(16)[132], 10); // path table size
    util::WriteLE<uint32>(&sector(16)[140], 18); // LSB path table at LBA 18
    uint8 *path = sector(18);
    path[0] = 1;                           // root: directory ID length 1
    util::WriteLE<uint32>(&path[2], 19); // extent
    util::WriteLE<uint16>(&path[6], 1);  // parent
    size_t offset = 19 * 2048;
    offset += WriteDirRecord(image, offset, 19, 2048, true, std::string_view("\0", 1));
    offset += WriteDirRecord(image, offset, 19, 2048, true, std::string_view("\1", 1));
    WriteDirRecord(image, offset, 24, 3 * 2048, false, "A.BIN;1");

    media::Disc disc{};
    disc.header.hwID = std::string(media::SaturnHeader::kExpectedHwId);
    auto &session = disc.sessions.emplace_back();
    session.numTracks = 1;
    session.startFrameAddress = 0;
    session.endFrameAddress = 150 + kSectors - 1;
    auto &track = session.tracks[0];
    track.controlADR = 0x41;
    track.SetSectorSize(2048);
    track.startFrameAddress = track.index01FrameAddress = 150;
    track.endFrameAddress = session.endFrameAddress;
    track.indices = {{150, track.endFrameAddress}};
    track.binaryReader = std::make_unique<media::MemoryBinaryReader>(std::move(image));
    return disc;
}

} // namespace

TEST_CASE("HLE Read File with an offset reads to the end of the file", "[cdblock-hle][brimir]") {
    // Brimir fix (upstream Ymir has the same code): the offset moves the start of the read into the file, but upstream
    // also subtracted it from the end, which is an absolute frame address, so the read stopped `offset` sectors short
    // (and wrapped around for an offset past the file).
    const uint32 offset = GENERATE(0u, 1u, 2u);
    CAPTURE(offset);
    auto cd = std::make_unique<CDBlockFixture>();
    cd->disc = MakeOneFileDisc(); // A.BIN: 3 sectors
    REQUIRE(cd->fs.Read(cd->disc));
    REQUIRE((cd->Command(0x7000, 0, 0x00FF, 0xFFFF)[0] >> 8) != kStatusReject); // change to the root directory

    const auto response = cd->Command(0x7400, static_cast<uint16>(offset), 0x0000, 2); // read A.BIN through filter 0
    REQUIRE((response[0] >> 8) != kStatusReject);
    REQUIRE(cd->state.playFile);
    CHECK(cd->state.playEndPos - cd->state.playStartPos == 3 - offset - 1);
}

TEST_CASE("HLE Get File Info for all files stays within the transfer buffer", "[cdblock-hle][brimir]") {
    // Brimir fix (upstream Ymir has the same code): reading all file infos sets up to 254 entries of 6 words, more
    // than the 1176-word transfer buffer holds. With fewer than two files the entry count also wraps around to 254.
    // The words past the buffer were written over the transfer state that follows it.
    auto cd = std::make_unique<CDBlockFixture>();
    cd->disc = MakeOneFileDisc();
    REQUIRE(cd->fs.Read(cd->disc));
    REQUIRE((cd->Command(0x7000, 0, 0x00FF, 0xFFFF)[0] >> 8) != kStatusReject); // change to the root directory

    cd->state.xferSectorEnd = 0x11111111;
    cd->state.xferGetLength = 0x22222222;
    cd->state.xferDelStart = 0x33333333;
    cd->state.xferDelCount = 0x44444444;
    cd->state.xferSubcodeFrameAddress = 0x55555555;
    cd->state.xferSubcodeGroup = 0x66666666;
    cd->block.LoadState(cd->state);

    const auto response = cd->Command(0x7300, 0, 0x00FF, 0xFFFF); // all file infos
    REQUIRE((response[0] >> 8) != kStatusReject);
    CHECK(response[1] == 254 * 6); // unchanged: the reported size in words

    CHECK(cd->state.xferSectorEnd == 0x11111111);
    CHECK(cd->state.xferGetLength == 0x22222222);
    CHECK(cd->state.xferDelStart == 0x33333333);
    CHECK(cd->state.xferDelCount == 0x44444444);
    CHECK(cd->state.xferSubcodeFrameAddress == 0x55555555);
    CHECK(cd->state.xferSubcodeGroup == 0x66666666);

    // Unchanged: the words that fit come from the buffer, the rest read as 0xFFFF
    for (uint32 i = 0; i < 254 * 6; ++i) {
        const uint16 word = cd->bus.Read<uint16>(0x5818000);
        if (i >= cd->state.xferBuffer.size()) {
            CAPTURE(i);
            REQUIRE(word == 0xFFFF);
        }
    }
}
