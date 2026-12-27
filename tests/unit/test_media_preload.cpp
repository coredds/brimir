// Disc images copied into memory in the background (Preload Disc to RAM): reads are right before, during and after the
// copy, and nothing waits for it.

#include <catch_amalgamated.hpp>

#include <ymir/media/binary_reader/binary_reader_preload.hpp>
#include <ymir/media/disc.hpp>
#include <ymir/media/loader/loader.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using ymir::media::IBinaryReader;
using ymir::media::PreloadingBinaryReader;
using ymir::media::PreloadQueue;

namespace {

constexpr uintmax_t kChunk = PreloadQueue::kChunkBytes;

uint8_t PatternByte(uintmax_t offset) {
    return static_cast<uint8_t>(offset * 31 + (offset >> 8) * 7 + (offset >> 16));
}

// A disc file made of PatternByte. The test decides how many of its reads may go through.
class PatternReader final : public IBinaryReader {
public:
    explicit PatternReader(uintmax_t size, bool gated = false)
        : m_size(size)
        , m_gated(gated) {}

    uintmax_t Size() const final {
        return m_size;
    }

    uintmax_t Read(uintmax_t offset, uintmax_t size, std::span<uint8> output) const final {
        if (m_gated) {
            std::unique_lock lock{m_mutex};
            ++waiting;
            m_cv.wait(lock, [&] { return m_allowed > 0; });
            --waiting;
            --m_allowed;
        }
        ++reads;
        if (onRead) {
            onRead();
        }
        if (offset >= failFrom || offset >= m_size) {
            return 0;
        }
        size = std::min<uintmax_t>({size, m_size - offset, output.size()});
        for (uintmax_t i = 0; i < size; ++i) {
            output[i] = PatternByte(offset + i);
        }
        return size;
    }

    void Allow(uint64_t count) const {
        {
            std::lock_guard lock{m_mutex};
            m_allowed += count;
        }
        m_cv.notify_all();
    }

    mutable std::atomic<uint64_t> reads{0};
    mutable std::atomic<int> waiting{0};
    std::function<void()> onRead;
    uintmax_t failFrom = UINTMAX_MAX;

private:
    uintmax_t m_size;
    bool m_gated;
    mutable std::mutex m_mutex;
    mutable std::condition_variable m_cv;
    mutable uint64_t m_allowed = 0;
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

struct TempFile {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
                                 ("brimir_preload_" + std::to_string(std::random_device{}()) + ".iso");
    explicit TempFile(uintmax_t size) {
        std::vector<uint8_t> data(size);
        for (uintmax_t i = 0; i < size; ++i) {
            data[i] = PatternByte(i);
        }
        std::ofstream{path, std::ios::binary}.write(reinterpret_cast<const char *>(data.data()),
                                                    static_cast<std::streamsize>(size));
    }
    ~TempFile() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }
};

} // namespace

TEST_CASE("Preloading reader reads the file while nothing is in memory yet", "[media][reader][preload]") {
    auto direct = std::make_shared<PatternReader>(3 * kChunk);
    auto source = std::make_shared<PatternReader>(3 * kChunk, true);
    PreloadingBinaryReader reader{direct, source, std::make_shared<PreloadQueue>()};

    CHECK(reader.Size() == 3 * kChunk);
    CHECK(ReadsPattern(reader, 2 * kChunk + 5, 2048));
    CHECK(reader.LoadedBytes() == 0);
    CHECK(direct->reads == 1);
    source->Allow(100); // lets the copy end, so the reader can be destroyed
}

TEST_CASE("Preloading reader reads only memory once the copy is complete", "[media][reader][preload]") {
    const uintmax_t size = 2 * kChunk + 1234;
    auto direct = std::make_shared<PatternReader>(size);
    PreloadingBinaryReader reader{direct, std::make_shared<PatternReader>(size), std::make_shared<PreloadQueue>()};

    REQUIRE(WaitFor([&] { return reader.LoadedBytes() == size; }));
    CHECK(ReadsPattern(reader, 0, size));
    CHECK(direct->reads == 0);

    std::vector<uint8_t> out(100, 0xEE);
    CHECK(reader.Read(size - 10, 100, out) == 10); // limited to the end of the file
    CHECK(out[10] == 0xEE);
    CHECK(reader.Read(size, 1, out) == 0);
}

TEST_CASE("Preloading reader reads across the end of what is in memory", "[media][reader][preload]") {
    auto direct = std::make_shared<PatternReader>(3 * kChunk);
    auto source = std::make_shared<PatternReader>(3 * kChunk, true);
    PreloadingBinaryReader reader{direct, source, std::make_shared<PreloadQueue>()};

    source->Allow(1);
    REQUIRE(WaitFor([&] { return reader.LoadedBytes() == kChunk; }));
    CHECK(ReadsPattern(reader, kChunk - 1000, 1000));
    CHECK(direct->reads == 0);
    CHECK(ReadsPattern(reader, kChunk - 1000, 2048));
    CHECK(direct->reads == 1);
    source->Allow(100);
}

TEST_CASE("Preloading reader keeps reading the file when the copy fails", "[media][reader][preload]") {
    auto direct = std::make_shared<PatternReader>(3 * kChunk);
    auto source = std::make_shared<PatternReader>(3 * kChunk);
    source->failFrom = kChunk;
    PreloadingBinaryReader reader{direct, source, std::make_shared<PreloadQueue>()};

    REQUIRE(WaitFor([&] { return source->reads == 2; }));
    CHECK(ReadsPattern(reader, 0, 3 * kChunk));
    CHECK(reader.LoadedBytes() == kChunk);
}

TEST_CASE("Closing a disc stops its copy", "[media][reader][preload]") {
    constexpr uint64_t kChunks = 2000;
    auto source = std::make_shared<PatternReader>(kChunks * kChunk);
    source->onRead = [] { std::this_thread::sleep_for(std::chrono::milliseconds(1)); };
    {
        PreloadingBinaryReader reader{std::make_shared<PatternReader>(kChunks * kChunk), source,
                                      std::make_shared<PreloadQueue>()};
        REQUIRE(WaitFor([&] { return source->reads > 0; }));
    }
    const uint64_t reads = source->reads;
    CHECK(reads < kChunks);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(source->reads == reads);
}

TEST_CASE("Files of one disc are copied one at a time", "[media][reader][preload]") {
    std::atomic<int> inFlight{0};
    std::atomic<int> most{0};
    auto queue = std::make_shared<PreloadQueue>();
    std::vector<std::unique_ptr<PreloadingBinaryReader>> readers;
    for (int i = 0; i < 4; ++i) {
        auto source = std::make_shared<PatternReader>(3 * kChunk);
        source->onRead = [&] {
            const int now = ++inFlight;
            most = std::max(most.load(), now);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            --inFlight;
        };
        readers.push_back(
            std::make_unique<PreloadingBinaryReader>(std::make_shared<PatternReader>(3 * kChunk), source, queue));
    }
    for (auto &reader : readers) {
        CHECK(WaitFor([&] { return reader->LoadedBytes() == 3 * kChunk; }));
        CHECK(ReadsPattern(*reader, 0, 3 * kChunk));
    }
    CHECK(most == 1);
}

TEST_CASE("Closing one file of a disc leaves the others being copied", "[media][reader][preload]") {
    auto queue = std::make_shared<PreloadQueue>();
    auto blocked = std::make_shared<PatternReader>(3 * kChunk, true);
    auto first = std::make_unique<PreloadingBinaryReader>(std::make_shared<PatternReader>(3 * kChunk), blocked, queue);
    PreloadingBinaryReader second{std::make_shared<PatternReader>(kChunk), std::make_shared<PatternReader>(kChunk),
                                  queue};
    first.reset();
    blocked->Allow(1);
    CHECK(WaitFor([&] { return second.LoadedBytes() == kChunk; }));
    CHECK(blocked->reads <= 1); // 0 when the copy had not started yet
}

TEST_CASE("A disc over the memory budget is read from the file", "[media][reader][preload]") {
    auto queue = std::make_shared<PreloadQueue>(5 * kChunk);
    auto big = std::make_shared<PatternReader>(3 * kChunk);
    auto tooMuch = std::make_shared<PatternReader>(3 * kChunk);
    PreloadingBinaryReader first{std::make_shared<PatternReader>(3 * kChunk), big, queue};
    PreloadingBinaryReader second{std::make_shared<PatternReader>(3 * kChunk), tooMuch, queue};
    PreloadingBinaryReader third{std::make_shared<PatternReader>(2 * kChunk),
                                 std::make_shared<PatternReader>(2 * kChunk), queue};
    CHECK(WaitFor([&] { return third.LoadedBytes() == 2 * kChunk; }));
    CHECK(first.LoadedBytes() == 3 * kChunk);
    CHECK(second.LoadedBytes() == 0);
    CHECK(tooMuch->reads == 0);
    CHECK(ReadsPattern(second, 0, 3 * kChunk));
}

TEST_CASE("The memory budget is an eighth of the memory of the device", "[media][reader][preload]") {
    CHECK(PreloadQueue::BudgetFor(2000000000) == 250000000);
    CHECK(PreloadQueue::BudgetFor(0) == UINTMAX_MAX); // unknown: as before, no limit
    const uintmax_t budget = PreloadQueue::DefaultBudget();
    CHECK(budget >= (64u << 20));
    CHECK(budget != UINTMAX_MAX); // known on every system the tests run on
}

TEST_CASE("The copy waits while the game reads the file", "[media][reader][preload]") {
    auto direct = std::make_shared<PatternReader>(200 * kChunk, true);
    auto source = std::make_shared<PatternReader>(200 * kChunk);
    source->onRead = [] { std::this_thread::sleep_for(std::chrono::milliseconds(1)); };
    PreloadingBinaryReader reader{direct, source, std::make_shared<PreloadQueue>()};
    REQUIRE(WaitFor([&] { return source->reads > 0; }));
    std::thread game{[&] { CHECK(ReadsPattern(reader, 199 * kChunk, 2048)); }};
    REQUIRE(WaitFor([&] { return direct->waiting > 0; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20)); // the chunk under way ends
    const uint64_t reads = source->reads;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(source->reads == reads);
    direct->Allow(1);
    game.join();
    CHECK(WaitFor([&] { return reader.LoadedBytes() == reader.Size(); }));
}

TEST_CASE("Preloading reader opens a file", "[media][reader][preload]") {
    const TempFile file{2 * kChunk + 77};
    std::error_code error;
    auto reader = PreloadingBinaryReader::Open(file.path, std::make_shared<PreloadQueue>(), error);
    REQUIRE_FALSE(error);
    CHECK(ReadsPattern(*reader, kChunk, 4096));
    CHECK(WaitFor([&] { return reader->LoadedBytes() == reader->Size(); }));
    CHECK(ReadsPattern(*reader, 0, 2 * kChunk + 77));
}

TEST_CASE("Preloading reader reports a missing file", "[media][reader][preload]") {
    std::error_code error;
    auto reader = PreloadingBinaryReader::Open(std::filesystem::temp_directory_path() / "brimir_no_such_file.bin",
                                               std::make_shared<PreloadQueue>(), error);
    CHECK(error);
    CHECK(reader->Size() == 0);
}

// Compares a whole disc: BRIMIR_TEST_CHD names it (no disc image is in the repository)
TEST_CASE("CHD loader reads the same sectors with and without preloading", "[media][loader][preload][chd]") {
    const char *path = std::getenv("BRIMIR_TEST_CHD");
    if (path == nullptr) {
        SKIP("BRIMIR_TEST_CHD is not set");
    }
    const auto silent = [](ymir::media::MessageType, std::string) {};
    ymir::media::Disc plain;
    ymir::media::Disc preloaded;
    REQUIRE(ymir::media::LoadDisc(path, plain, false, silent));
    REQUIRE(ymir::media::LoadDisc(path, preloaded, true, silent));
    REQUIRE(preloaded.sessions.size() == plain.sessions.size());
    REQUIRE(preloaded.sessions[0].numTracks == plain.sessions[0].numTracks);
    const auto &session = plain.sessions[0];
    std::vector<uint8_t> a(256 * 2352);
    std::vector<uint8_t> b(a.size());
    for (uint32_t t = session.firstTrackIndex; t <= session.lastTrackIndex; ++t) {
        const auto &ra = *session.tracks[t].binaryReader;
        const auto &rb = *preloaded.sessions[0].tracks[t].binaryReader;
        REQUIRE(ra.Size() == rb.Size());
        bool same = true;
        for (uintmax_t at = 0; at < ra.Size() && same; at += a.size()) {
            same = ra.Read(at, a.size(), a) == rb.Read(at, b.size(), b) && a == b;
        }
        CAPTURE(t);
        CHECK(same);
    }
}

TEST_CASE("ISO loader reads the disc while it is copied in the background", "[media][loader][preload]") {
    const TempFile file{2048 * 1000};
    ymir::media::Disc disc;
    REQUIRE(ymir::media::LoadDisc(file.path, disc, true, [](ymir::media::MessageType, std::string) {}));
    const auto &reader = *disc.sessions[0].tracks[0].binaryReader;
    CHECK(ReadsPattern(reader, 999 * 2048, 2048));
    CHECK(ReadsPattern(reader, 0, 1000 * 2048));
}
