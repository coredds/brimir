#pragma once

// Brimir: new file (BRIMIR_FORK.md); not in upstream Ymir.

#include "binary_reader.hpp"
#include "binary_reader_file.hpp"
#include "binary_reader_mem.hpp"

#include <ymir/util/thread_name.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <system_error>
#include <thread>
#include <utility>

namespace ymir::media {

// Copies files into memory on one background thread, one file after another in the order they were added. The readers
// of a disc's files share one queue; the last of them to go stops the copy and waits for the thread, for one chunk at
// most. A file that would take the copies over the budget is not copied.
class PreloadQueue {
public:
    static constexpr size_t kChunkBytes = 64 * 1024; // a read of the game waits for one of these at most

    struct Job {
        std::shared_ptr<IBinaryReader> source; // used by the queue's thread only
        std::unique_ptr<uint8[]> data;         // [0, loaded) is written and does not change again
        uintmax_t size = 0;
        std::atomic<uintmax_t> loaded{0};
        std::atomic<bool> cancelled{false};
    };

    explicit PreloadQueue(uintmax_t budget = DefaultBudget())
        : m_budget(budget) {}
    PreloadQueue(const PreloadQueue &) = delete;
    PreloadQueue &operator=(const PreloadQueue &) = delete;

    ~PreloadQueue() {
        {
            std::lock_guard lock{m_mutex};
            m_stop = true;
        }
        m_wake.notify_one();
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }

    // An eighth of the memory of this device. The copy cannot be given back to the system when memory runs short, as
    // its own cache of the file can.
    static uintmax_t DefaultBudget();

    static constexpr uintmax_t BudgetFor(uintmax_t deviceMemory) {
        return deviceMemory == 0 ? UINTMAX_MAX : deviceMemory / 8;
    }

    // Reserves memory for a copy. False if it is over the budget.
    bool Reserve(uintmax_t size) {
        std::lock_guard lock{m_mutex};
        if (size > m_budget) {
            return false;
        }
        m_budget -= size;
        return true;
    }

    // While one exists, the copy waits: the game is reading a file.
    class GameRead {
    public:
        explicit GameRead(PreloadQueue &queue)
            : m_queue(queue) {
            ++m_queue.m_gameReads;
        }
        ~GameRead() {
            --m_queue.m_gameReads;
        }
        GameRead(const GameRead &) = delete;
        GameRead &operator=(const GameRead &) = delete;

    private:
        PreloadQueue &m_queue;
    };

    // Without a thread (the system refused one) nothing is copied.
    void Add(std::shared_ptr<Job> job) {
        std::lock_guard lock{m_mutex};
        if (!m_thread.joinable()) {
            try {
                m_thread = std::thread{[this] { Run(); }};
            } catch (const std::system_error &) {
                return;
            }
        }
        m_jobs.push_back(std::move(job));
        m_wake.notify_one();
    }

private:
    void Run() {
        util::SetCurrentThreadName("Disc preload");
        std::unique_lock lock{m_mutex};
        while (true) {
            m_wake.wait(lock, [&] { return m_stop || !m_jobs.empty(); });
            if (m_stop) {
                return;
            }
            std::shared_ptr<Job> job = std::move(m_jobs.front());
            m_jobs.pop_front();
            lock.unlock();
            Copy(*job);
            job.reset();
            lock.lock();
        }
    }

    void Copy(Job &job) const {
        uintmax_t loaded = 0;
        while (loaded < job.size && !m_stop && !job.cancelled) {
            if (m_gameReads > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            const size_t count = static_cast<size_t>(std::min<uintmax_t>(kChunkBytes, job.size - loaded));
            if (job.source->Read(loaded, count, std::span{&job.data[loaded], count}) != count) {
                break; // the readers go on reading the file
            }
            loaded += count;
            job.loaded.store(loaded, std::memory_order_release);
        }
        job.source.reset();
    }

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<std::shared_ptr<Job>> m_jobs;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_gameReads{0};
    uintmax_t m_budget;
    std::thread m_thread;
};

// Implementation of IBinaryReader that reads a file while a PreloadQueue copies it into memory: from memory what is
// there already, the rest from the file.
class PreloadingBinaryReader final : public IBinaryReader {
public:
    // Reads from `direct` until the queue has copied `source`, a second reader of the same file, into memory.
    // Without enough memory for the copy, or over the queue's budget, it only reads from `direct`.
    PreloadingBinaryReader(std::shared_ptr<IBinaryReader> direct, std::shared_ptr<IBinaryReader> source,
                           std::shared_ptr<PreloadQueue> queue)
        : m_direct(std::move(direct))
        , m_queue(std::move(queue))
        , m_job(std::make_shared<PreloadQueue::Job>()) {
        m_job->source = std::move(source);
        m_job->size = m_direct->Size();
        if (m_queue->Reserve(m_job->size)) {
            m_job->data.reset(new (std::nothrow) uint8[static_cast<size_t>(m_job->size)]);
            if (m_job->data) {
                m_queue->Add(m_job);
            }
        }
    }

    ~PreloadingBinaryReader() {
        m_job->cancelled = true;
    }

    PreloadingBinaryReader(const PreloadingBinaryReader &) = delete;
    PreloadingBinaryReader &operator=(const PreloadingBinaryReader &) = delete;

    // Opens a file and queues its copy. If the file cannot be opened, returns an empty reader and the error.
    static std::unique_ptr<PreloadingBinaryReader> Open(const std::filesystem::path &path,
                                                        std::shared_ptr<PreloadQueue> queue, std::error_code &error) {
        std::shared_ptr<IBinaryReader> direct = std::make_shared<FileBinaryReader>(path, error);
        std::shared_ptr<IBinaryReader> source;
        if (!error) {
            source = std::make_shared<FileBinaryReader>(path, error);
        }
        if (error) {
            direct = source = std::make_shared<MemoryBinaryReader>();
        }
        return std::make_unique<PreloadingBinaryReader>(std::move(direct), std::move(source), std::move(queue));
    }

    uintmax_t Size() const final {
        return m_job->size;
    }

    uintmax_t Read(uintmax_t offset, uintmax_t size, std::span<uint8> output) const final {
        if (offset >= m_job->size) {
            return 0;
        }
        size = std::min<uintmax_t>({size, m_job->size - offset, output.size()});
        if (offset + size <= LoadedBytes()) {
            std::copy_n(&m_job->data[offset], size, output.begin());
            return size;
        }
        const PreloadQueue::GameRead gameRead{*m_queue};
        return m_direct->Read(offset, size, output);
    }

    // The number of bytes in memory so far, from the start of the file.
    uintmax_t LoadedBytes() const {
        return m_job->loaded.load(std::memory_order_acquire);
    }

private:
    std::shared_ptr<IBinaryReader> m_direct;
    std::shared_ptr<PreloadQueue> m_queue;
    std::shared_ptr<PreloadQueue::Job> m_job;
};

} // namespace ymir::media
