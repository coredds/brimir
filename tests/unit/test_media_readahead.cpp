// The disc is read ahead of the game on a thread of its own: the same bytes, without waiting for the storage.

#include <catch_amalgamated.hpp>

#include <ymir/media/binary_reader/binary_reader_composite.hpp>
#include <ymir/media/binary_reader/binary_reader_readahead.hpp>
#include <ymir/media/binary_reader/binary_reader_subview.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <thread>
#include <vector>

using ymir::media::IBinaryReader;
using ymir::media::ReadAheadBinaryReader;

namespace {

constexpr uintmax_t kBlock = 1000;
constexpr uintmax_t kAhead = ReadAheadBinaryReader::kAheadBlocks;

uint8_t PatternByte(uintmax_t offset) {
    return static_cast<uint8_t>(offset * 13 + (offset >> 8) * 5);
}

// A disc that records which reads came from the thread that made it (the game's) and which from another.
class RecordingReader final : public IBinaryReader {
public:
    explicit RecordingReader(uintmax_t size)
        : m_size(size) {}

    uintmax_t Size() const final {
        return m_size;
    }

    uintmax_t Read(uintmax_t offset, uintmax_t size, std::span<uint8> output) const final {
        if (delay.count() != 0) {
            std::this_thread::sleep_for(delay);
        }
        {
            std::lock_guard lock{m_mutex};
            m_offsets.push_back(offset);
        }
        ++(std::this_thread::get_id() == m_owner ? ownReads : otherReads);
        if (offset >= m_size || offset >= failFrom) {
            return 0;
        }
        size = std::min<uintmax_t>({size, m_size - offset, failFrom - offset, output.size()});
        for (uintmax_t i = 0; i < size; ++i) {
            output[i] = PatternByte(offset + i);
        }
        return size;
    }

    std::vector<uintmax_t> Offsets() const {
        std::lock_guard lock{m_mutex};
        return m_offsets;
    }

    mutable std::atomic<uint64_t> ownReads{0};
    mutable std::atomic<uint64_t> otherReads{0};
    std::chrono::milliseconds delay{0};
    uintmax_t failFrom = UINTMAX_MAX;

private:
    uintmax_t m_size;
    std::thread::id m_owner = std::this_thread::get_id();
    mutable std::mutex m_mutex;
    mutable std::vector<uintmax_t> m_offsets;
};

bool WaitFor(auto &&condition) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

bool ReadsPattern(const IBinaryReader &reader, uintmax_t offset, uintmax_t size) {
    std::vector<uint8_t> out(size);
    if (reader.Read(offset, size, out) != size) {
        return false;
    }
    for (uintmax_t i = 0; i < size; ++i) {
        if (out[i] != PatternByte(offset + i)) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE("Read-ahead returns the bytes of the disc", "[media][reader][readahead]") {
    const uintmax_t size = 200 * kBlock + 321;
    ReadAheadBinaryReader reader{std::make_shared<RecordingReader>(size), kBlock};
    REQUIRE(reader.Size() == size);
    std::mt19937 rng{1234};
    for (int i = 0; i < 3000; ++i) {
        const uintmax_t offset = rng() % size;
        const uintmax_t count = std::min<uintmax_t>(rng() % (3 * kBlock), size - offset);
        if (i % 7 == 0) {
            reader.Prefetch(rng() % size);
        }
        REQUIRE(ReadsPattern(reader, offset, count));
    }
    std::vector<uint8_t> out(100, 0xEE);
    CHECK(reader.Read(size - 10, 100, out) == 10);
    CHECK(out[10] == 0xEE);
    CHECK(reader.Read(size, 1, out) == 0);
}

TEST_CASE("Reading on is served by the read-ahead thread", "[media][reader][readahead]") {
    auto disc = std::make_shared<RecordingReader>(1000 * kBlock);
    ReadAheadBinaryReader reader{disc, kBlock};
    CHECK(ReadsPattern(reader, 100 * kBlock, 500));
    CHECK(ReadsPattern(reader, 101 * kBlock, 500)); // the next block: the game reads on
    CHECK(WaitFor([&] { return disc->otherReads == kAhead; }));
    const uint64_t own = disc->ownReads;
    for (uintmax_t block = 102; block < 102 + kAhead; ++block) {
        CHECK(ReadsPattern(reader, block * kBlock, kBlock));
    }
    CHECK(disc->ownReads == own);
}

TEST_CASE("Reads here and there do not start the read-ahead", "[media][reader][readahead]") {
    auto disc = std::make_shared<RecordingReader>(1000 * kBlock);
    ReadAheadBinaryReader reader{disc, kBlock};
    for (uintmax_t block = 5; block < 1000; block += 100) {
        CHECK(ReadsPattern(reader, block * kBlock, 100));
        CHECK(ReadsPattern(reader, block * kBlock + 100, 100)); // the same block again
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(disc->otherReads == 0);
    CHECK(disc->ownReads == 10);
}

TEST_CASE("A seek has the start of the track ready before it is read", "[media][reader][readahead]") {
    auto disc = std::make_shared<RecordingReader>(1000 * kBlock);
    ReadAheadBinaryReader reader{disc, kBlock};
    reader.Prefetch(500 * kBlock + 10);
    CHECK(WaitFor([&] { return disc->otherReads == kAhead; }));
    CHECK(ReadsPattern(reader, 500 * kBlock + 10, 5 * kBlock));
    CHECK(disc->ownReads == 0);
    CHECK(WaitFor([&] { return disc->otherReads == kAhead + 6; })); // and it goes on from there
}

TEST_CASE("A read waits for one block of the read-ahead at most", "[media][reader][readahead]") {
    auto disc = std::make_shared<RecordingReader>(1000 * kBlock);
    disc->delay = std::chrono::milliseconds(2);
    ReadAheadBinaryReader reader{disc, kBlock};
    for (uintmax_t block : {900, 700, 800}) {
        reader.Prefetch(100 * kBlock);
        const size_t before = disc->Offsets().size();
        REQUIRE(WaitFor([&] { return disc->Offsets().size() > before; }));
        const size_t asked = disc->Offsets().size();
        CHECK(ReadsPattern(reader, block * kBlock, 100));
        const auto offsets = disc->Offsets();
        const auto at = std::find(offsets.begin(), offsets.end(), block * kBlock) - offsets.begin();
        CHECK(static_cast<size_t>(at) <= asked + 1);
    }
}

TEST_CASE("Read-ahead passes a read error on and does not repeat it", "[media][reader][readahead]") {
    auto disc = std::make_shared<RecordingReader>(100 * kBlock);
    disc->failFrom = 10 * kBlock + 400;
    ReadAheadBinaryReader reader{disc, kBlock};
    std::vector<uint8_t> out(2 * kBlock);
    CHECK(reader.Read(9 * kBlock, 2 * kBlock, out) == kBlock + 400);
    reader.Prefetch(8 * kBlock);
    CHECK(WaitFor([&] { return disc->otherReads >= 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(disc->otherReads <= 3); // blocks 8 and 10; it stops at the one that fails
    CHECK(ReadsPattern(reader, 8 * kBlock, 2 * kBlock));
}

TEST_CASE("Closing a disc stops the read-ahead", "[media][reader][readahead]") {
    auto disc = std::make_shared<RecordingReader>(1000 * kBlock);
    disc->delay = std::chrono::milliseconds(5);
    {
        ReadAheadBinaryReader reader{disc, kBlock};
        reader.Prefetch(0);
        REQUIRE(WaitFor([&] { return disc->otherReads > 0; }));
    }
    const uint64_t reads = disc->otherReads;
    CHECK(reads < kAhead);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(disc->otherReads == reads);
}

TEST_CASE("Prefetch reaches the disc through track views and joined files", "[media][reader][readahead]") {
    auto disc = std::make_shared<RecordingReader>(1000 * kBlock);
    auto ahead = std::make_shared<ReadAheadBinaryReader>(disc, kBlock);

    SECTION("a track that starts within the file, after a pregap that is not in it") {
        const ymir::media::SharedSubviewBinaryReader track{ahead, 300 * kBlock, 100 * kBlock, 50, 0};
        track.Prefetch(50 + 7 * kBlock);
        REQUIRE(WaitFor([&] { return disc->otherReads >= 1; }));
        CHECK(disc->Offsets().front() == 307 * kBlock);
    }
    SECTION("the pregap itself: the track's start") {
        const ymir::media::SharedSubviewBinaryReader track{ahead, 300 * kBlock, 100 * kBlock, 50, 0};
        track.Prefetch(0);
        REQUIRE(WaitFor([&] { return disc->otherReads >= 1; }));
        CHECK(disc->Offsets().front() == 300 * kBlock);
    }
    SECTION("the second of two files") {
        ymir::media::CompositeBinaryReader joined;
        joined.Append(std::make_shared<RecordingReader>(500));
        joined.Append(ahead);
        joined.Prefetch(500 + 20 * kBlock);
        REQUIRE(WaitFor([&] { return disc->otherReads >= 1; }));
        CHECK(disc->Offsets().front() == 20 * kBlock);
    }
}
