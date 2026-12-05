#include "jobs/thread_pool.h"

#include <algorithm>
#include <thread>

namespace jocasta {

ThreadPool::ThreadPool(int workers) {
    if (workers < 1) workers = 1;
    if (workers > 32) workers = 32;
    workers_.reserve(static_cast<size_t>(workers));
    for (int i = 0; i < workers; i++) {
        workers_.emplace_back([this](std::stop_token token) { worker_loop(token); });
    }
}

ThreadPool::~ThreadPool() { stop(); }

bool ThreadPool::submit(std::function<void(std::stop_token)> job, std::stop_token token) {
    std::lock_guard lock(mu_);
    if (stopping_) return false;
    queue_.push_back(Task{std::move(job), token});
    cv_.notify_one();
    return true;
}

void ThreadPool::stop() {
    {
        std::lock_guard lock(mu_);
        if (stopping_) return;
        stopping_ = true;
    }
    for (auto& w : workers_) w.request_stop();
    cv_.notify_all();
    workers_.clear();
}

void ThreadPool::worker_loop(std::stop_token pool_stop) {
    for (;;) {
        Task task;
        {
            std::unique_lock lock(mu_);
            cv_.wait(lock, [&] { return stopping_ || !queue_.empty() || pool_stop.stop_requested(); });
            if (pool_stop.stop_requested() || (stopping_ && queue_.empty())) return;
            if (queue_.empty()) continue;
            task = std::move(queue_.front());
            queue_.pop_front();
        }
        try {
            // Run cancelled jobs too: their wrappers rely on this call to
            // release bookkeeping such as the pending count.
            task.fn(task.token);
        } catch (...) {
            // A job must never take down a worker (Section 12 safety).
        }
    }
}

}  // namespace jocasta
