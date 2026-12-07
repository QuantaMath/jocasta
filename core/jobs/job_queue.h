// Keyed jobs on top of ThreadPool: stale renders can be cancelled by key.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <unordered_map>

#include "jobs/thread_pool.h"

namespace jocasta {

class JobQueue {
public:
    explicit JobQueue(int workers);
    ~JobQueue();

    // Returns a job id, or 0 when the pool is stopping and the job was dropped.
    // The key is used for cancellation of superseded work. `cleanup` runs
    // whenever the job leaves the queue, including when it is skipped because
    // its token was cancelled, so callers can release per-job bookkeeping.
    uint64_t post(std::string key, std::function<void(std::stop_token)> fn,
                  std::function<void()> cleanup = {});
    void cancel(std::string_view key);
    void cancel_prefix(std::string_view prefix);
    void cancel_all();
    int pending() const { return pending_.load(); }
    int workers() const { return pool_.worker_count(); }

private:
    struct Entry {
        std::stop_source stop;
        uint64_t id = 0;
    };
    void finish(const std::string& key, uint64_t id);

    ThreadPool pool_;
    mutable std::mutex mu_;
    std::unordered_map<std::string, std::shared_ptr<Entry>> entries_;
    std::atomic<int> pending_{0};
    std::atomic<uint64_t> next_id_{1};
};

}  // namespace jocasta
