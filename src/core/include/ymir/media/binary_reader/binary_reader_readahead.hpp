#pragma once

// Brimir: new file (BRIMIR_FORK.md); not in upstream Ymir.

#include "binary_reader.hpp"

#include <ymir/util/thread_name.hpp>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace ymir::media {

// Implementation of IBinaryReader that keeps the blocks after the last one read ready in memory, so that reading a disc
// from beginning to end, as playing a track or loading a file does, waits neither for the storage nor for
// decompression. A thread reads them while blocks are read in order; Prefetch starts it at once. It holds kBlocks
// blocks. The source is read by one thread at a time, and a read waits for the thread to finish one block at most.
class ReadAheadBinaryReader final : public IBinaryReader {
public:
    static constexpr size_t kAheadBlocks = 32;
    static constexpr size_t kBlocks = 2 * kAheadBlocks;
    // 8 sectors, as the hunk of a CHD: kAheadBlocks of them are 3.4 s of audio or 1.7 s of data at double speed
    static constexpr size_t kRawBlockBytes = 8 * 2352;

    ReadAheadBinaryReader(std::shared_ptr<IBinaryReader> source, size_t blockBytes)
        : m_source(std::move(source))
        , m_size(m_source->Size())
        , m_blockBytes(blockBytes)
        , m_blockCount((m_size + blockBytes - 1) / blockBytes)
        , m_blocks(kBlocks) {
        for (Block &block : m_blocks) {
            block.data.resize(blockBytes);
        }
    }

    ~ReadAheadBinaryReader() {
        {
            std::lock_guard lock{m_mutex};
            m_stop = true;
        }
        m_changed.notify_all();
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

    ReadAheadBinaryReader(const ReadAheadBinaryReader &) = delete;
    ReadAheadBinaryReader &operator=(const ReadAheadBinaryReader &) = delete;

    uintmax_t Size() const final {
        return m_size;
    }

    uintmax_t Read(uintmax_t offset, uintmax_t size, std::span<uint8> output) const final {
        if (offset >= m_size) {
            return 0;
        }
        size = std::min<uintmax_t>({size, m_size - offset, output.size()});
        if (size == 0) {
            return 0;
        }
        std::unique_lock lock{m_mutex};
        uintmax_t count = 0;
        while (count < size) {
            const size_t start = static_cast<size_t>((offset + count) % m_blockBytes);
            const size_t wanted = static_cast<size_t>(std::min<uintmax_t>(size - count, m_blockBytes - start));
            const auto [data, available] = GetBlock((offset + count) / m_blockBytes, lock);
            const size_t copied = std::min(wanted, available > start ? available - start : 0);
            std::copy_n(data + start, copied, output.begin() + count);
            count += copied;
            if (copied < wanted) {
                break;
            }
        }
        Follow(offset / m_blockBytes, (offset + size - 1) / m_blockBytes);
        return count;
    }

    void Prefetch(uintmax_t offset) const final {
        if (offset >= m_size) {
            return;
        }
        std::lock_guard lock{m_mutex};
        m_lastRead = offset / m_blockBytes;
        ReadAheadFrom(m_lastRead);
    }

private:
    static constexpr uintmax_t kNone = UINTMAX_MAX;

    struct Block {
        uintmax_t index = kNone;
        uint64_t lastUse = 0;
        std::vector<uint8> data;
    };

    size_t BlockSize(uintmax_t index) const {
        return static_cast<size_t>(std::min<uintmax_t>(m_blockBytes, m_size - index * m_blockBytes));
    }

    Block *Find(uintmax_t index) const {
        for (Block &block : m_blocks) {
            if (block.index == index) {
                return &block;
            }
        }
        return nullptr;
    }

    // Returns the data of a block and how much of it could be read, valid until the lock is released.
    std::pair<const uint8 *, size_t> GetBlock(uintmax_t index, std::unique_lock<std::mutex> &lock) const {
        Block *block = Find(index);
        if (block == nullptr) {
            ++m_waiting; // the thread starts no other block
            m_changed.wait(lock, [&] { return !m_loading; });
            --m_waiting;
            block = Find(index); // the thread may just have read it
        }
        size_t available = BlockSize(index);
        if (block == nullptr) {
            std::tie(block, available) = Load(index, lock);
        }
        block->lastUse = ++m_clock;
        return {block->data.data(), available};
    }

    // Reads a block into the least recently used place, without the lock while it reads. An incomplete one is not kept.
    std::pair<Block *, size_t> Load(uintmax_t index, std::unique_lock<std::mutex> &lock) const {
        Block &block = *std::min_element(m_blocks.begin(), m_blocks.end(),
                                         [](const Block &a, const Block &b) { return a.lastUse < b.lastUse; });
        block.index = kNone;
        m_loading = true;
        lock.unlock();
        const size_t read =
            static_cast<size_t>(m_source->Read(index * m_blockBytes, BlockSize(index), std::span{block.data}));
        lock.lock();
        m_loading = false;
        if (read == BlockSize(index)) {
            block.index = index;
            block.lastUse = ++m_clock;
        } else {
            block.lastUse = 0;
        }
        m_changed.notify_all();
        return {&block, read};
    }

    // Goes on reading ahead while blocks are read in order, and stops when a read goes elsewhere.
    void Follow(uintmax_t first, uintmax_t last) const {
        if (first == m_lastRead + 1 || (first == m_lastRead && (last > first || m_ahead != kNone))) {
            ReadAheadFrom(last + 1);
        } else if (first != m_lastRead) {
            m_ahead = kNone;
        }
        m_lastRead = last;
    }

    void ReadAheadFrom(uintmax_t block) const {
        if (block == m_ahead) {
            return;
        }
        m_ahead = block;
        if (!m_thread.joinable()) {
            try {
                m_thread = std::thread{[this] { Run(); }};
            } catch (const std::system_error &) {
                return; // no thread: blocks are read when they are needed
            }
        }
        m_changed.notify_all();
    }

    uintmax_t NextAhead() const {
        if (m_ahead != kNone) {
            const uintmax_t end = std::min<uintmax_t>(m_ahead + kAheadBlocks, m_blockCount);
            for (uintmax_t index = m_ahead; index < end; ++index) {
                if (Find(index) == nullptr) {
                    return index;
                }
            }
        }
        return kNone;
    }

    void Run() const {
        util::SetCurrentThreadName("Disc read-ahead");
        std::unique_lock lock{m_mutex};
        while (true) {
            uintmax_t next = kNone;
            m_changed.wait(lock, [&] {
                return m_stop || (!m_loading && m_waiting == 0 && (next = NextAhead()) != kNone);
            });
            if (m_stop) {
                return;
            }
            const uintmax_t ahead = m_ahead;
            if (Load(next, lock).second != BlockSize(next) && m_ahead == ahead) {
                m_ahead = kNone; // the source cannot be read there
            }
        }
    }

    std::shared_ptr<IBinaryReader> m_source; // read by whoever has set m_loading
    uintmax_t m_size;
    size_t m_blockBytes;
    uintmax_t m_blockCount;

    mutable std::mutex m_mutex; // all below
    mutable std::condition_variable m_changed;
    mutable std::vector<Block> m_blocks;
    mutable uint64_t m_clock = 0;
    mutable uintmax_t m_lastRead = kNone - 1;
    mutable uintmax_t m_ahead = kNone; // the first block to keep ready
    mutable int m_waiting = 0;
    mutable bool m_loading = false;
    bool m_stop = false;
    mutable std::thread m_thread;
};

} // namespace ymir::media
