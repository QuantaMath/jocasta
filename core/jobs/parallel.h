// Cooperative tile parallelism on the shared job pool. One global budget keeps
// a batch of pages from oversubscribing the machine, and every loop checks the
// caller's stop token per tile so cancellation is prompt.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <stop_token>

namespace jocasta {

// Runs `body(begin, end)` over [0, count) in strips of about `strip` items.
// Returns false when the work was cancelled. Concurrency is capped by the
// process-wide budget and never exceeds `count / strip`.
bool parallel_for(size_t count, size_t strip, const std::function<void(size_t, size_t)>& body,
                  std::stop_token stop = {});

// Convenience overload using a strip size derived from the row count.
bool parallel_rows(int rows, const std::function<void(int, int)>& body, std::stop_token stop = {});

// Runs parallel_for/parallel_rows inline on this thread for its lifetime. Batch
// work that already fans out across images must not fan out inside each image
// too, or a four-image batch would ask for four times the budget in threads.
class SerialScope {
public:
    SerialScope();
    ~SerialScope();
    SerialScope(const SerialScope&) = delete;
    SerialScope& operator=(const SerialScope&) = delete;
};

// True when the calling thread is inside a SerialScope.
bool on_serial_thread();

// Process-wide limits. `set_thread_budget(n)` is called once at startup with
// the machine's usable core count; the memory governor blocks a reservation
// until enough of the budget is free.
void set_thread_budget(int workers);
int thread_budget();

class MemoryGovernor {
public:
    explicit MemoryGovernor(size_t budget_bytes = 1536ull * 1024 * 1024) : budget_(budget_bytes) {}

    void set_budget(size_t bytes);
    size_t budget() const;
    size_t usage() const;

    // Blocks while the reservation would exceed the budget, honouring `stop`.
    // Returns false when cancelled before the budget became available.
    bool reserve(size_t bytes, std::stop_token stop = {});
    void release(size_t bytes);

private:
    mutable std::mutex mu_;
    std::condition_variable_any cv_;
    size_t budget_;
    size_t used_ = 0;
};

MemoryGovernor& memory_governor();

// RAII reservation helper.
class MemoryReservation {
public:
    MemoryReservation(size_t bytes, std::stop_token stop = {}) : bytes_(bytes) {
        granted_ = memory_governor().reserve(bytes, stop);
    }
    ~MemoryReservation() {
        if (granted_) memory_governor().release(bytes_);
    }
    MemoryReservation(const MemoryReservation&) = delete;
    MemoryReservation& operator=(const MemoryReservation&) = delete;
    bool granted() const { return granted_; }

private:
    size_t bytes_ = 0;
    bool granted_ = false;
};

}  // namespace jocasta
