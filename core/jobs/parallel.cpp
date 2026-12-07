#include "jobs/parallel.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace jocasta {
namespace {

std::mutex g_budget_mu;
int g_thread_budget = 0;

int detect_threads() {
    unsigned hw = std::thread::hardware_concurrency();
    if (hw == 0) hw = 2;
    return std::clamp(static_cast<int>(hw) - 1, 2, 16);
}

}  // namespace

namespace {
thread_local int g_serial_depth = 0;
}

SerialScope::SerialScope() { g_serial_depth++; }
SerialScope::~SerialScope() { g_serial_depth--; }
bool on_serial_thread() { return g_serial_depth > 0; }

void set_thread_budget(int workers) { g_thread_budget = std::clamp(workers, 1, 64); }

int thread_budget() {
    std::lock_guard lock(g_budget_mu);
    if (g_thread_budget <= 0) g_thread_budget = detect_threads();
    return g_thread_budget;
}

bool parallel_for(size_t count, size_t strip, const std::function<void(size_t, size_t)>& body,
                  std::stop_token stop) {
    if (count == 0) return true;
    if (strip == 0) strip = count;
    const size_t tiles = (count + strip - 1) / strip;
    if (tiles == 1 || g_serial_depth > 0) {
        if (stop.stop_requested()) return false;
        body(0, count);
        return true;
    }
    std::atomic<size_t> next{0};
    std::atomic<bool> cancelled{false};
    auto run = [&]() {
        for (;;) {
            if (stop.stop_requested()) {
                cancelled = true;
                return;
            }
            const size_t index = next.fetch_add(1);
            if (index >= tiles) return;
            const size_t begin = index * strip;
            const size_t end = std::min(count, begin + strip);
            if (begin < end) body(begin, end);
        }
    };
    const int helpers = std::min<int>(static_cast<int>(tiles) - 1, thread_budget() - 1);
    std::vector<std::thread> threads;
    threads.reserve(static_cast<size_t>(std::max(0, helpers)));
    for (int i = 0; i < helpers; i++) {
        try {
            threads.emplace_back(run);
        } catch (...) {
            break;
        }
    }
    run();
    for (auto& thread : threads)
        if (thread.joinable()) thread.join();
    return !cancelled && !stop.stop_requested();
}

bool parallel_rows(int rows, const std::function<void(int, int)>& body, std::stop_token stop) {
    if (rows <= 0) return true;
    // Small images stay on the calling thread: the fan-out costs more than it
    // saves below a few hundred rows.
    if (rows < 128 || thread_budget() <= 1) {
        if (stop.stop_requested()) return false;
        body(0, rows);
        return true;
    }
    const size_t tiles = std::min<size_t>(static_cast<size_t>(thread_budget()), static_cast<size_t>(rows / 48));
    const size_t strip = (static_cast<size_t>(rows) + tiles - 1) / std::max<size_t>(1, tiles);
    return parallel_for(static_cast<size_t>(rows), strip,
                        [&](size_t begin, size_t end) {
                            body(static_cast<int>(begin), static_cast<int>(end));
                        },
                        stop);
}

void MemoryGovernor::set_budget(size_t bytes) {
    {
        std::lock_guard lock(mu_);
        budget_ = bytes;
    }
    cv_.notify_all();
}

size_t MemoryGovernor::budget() const {
    std::lock_guard lock(mu_);
    return budget_;
}

size_t MemoryGovernor::usage() const {
    std::lock_guard lock(mu_);
    return used_;
}

bool MemoryGovernor::reserve(size_t bytes, std::stop_token stop) {
    if (bytes == 0) return true;
    std::unique_lock lock(mu_);
    while (budget_ > 0 && used_ + bytes > budget_) {
        if (stop.stop_requested()) return false;
        // A short wait keeps cancellation responsive without a second wake-up.
        cv_.wait_for(lock, std::chrono::milliseconds(20));
    }
    used_ += bytes;
    return true;
}

void MemoryGovernor::release(size_t bytes) {
    {
        std::lock_guard lock(mu_);
        used_ = used_ >= bytes ? used_ - bytes : 0;
    }
    cv_.notify_all();
}

MemoryGovernor& memory_governor() {
    static MemoryGovernor governor;
    return governor;
}

}  // namespace jocasta
