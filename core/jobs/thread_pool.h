// Fixed worker pool. Workers are std::jthread; the UI thread never blocks.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

namespace jocasta {

class ThreadPool {
public:
    explicit ThreadPool(int workers);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    // False when the pool is stopping and the job was not queued at all.
    bool submit(std::function<void(std::stop_token)> job, std::stop_token token = {});
    int worker_count() const { return static_cast<int>(workers_.size()); }
    void stop();

private:
    struct Task {
        std::function<void(std::stop_token)> fn;
        std::stop_token token;
    };
    void worker_loop(std::stop_token pool_stop);

    std::vector<std::jthread> workers_;
    std::deque<Task> queue_;
    std::mutex mu_;
    std::condition_variable_any cv_;
    bool stopping_ = false;
};

}  // namespace jocasta
