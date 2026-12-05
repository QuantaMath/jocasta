#include "jobs/job_queue.h"

#include <string>
#include <vector>

namespace jocasta {
namespace {

// Releases the pending count and runs any cleanup even when the body returns
// early, is skipped because its token was cancelled, or throws.
struct DoneGuard {
    std::atomic<int>& pending;
    const std::function<void()>& cleanup;
    ~DoneGuard() {
        if (cleanup) cleanup();
        pending.fetch_sub(1);
    }
};

}  // namespace

JobQueue::JobQueue(int workers) : pool_(workers) {}

JobQueue::~JobQueue() { cancel_all(); }

uint64_t JobQueue::post(std::string key, std::function<void(std::stop_token)> fn,
                        std::function<void()> cleanup) {
    auto entry = std::make_shared<Entry>();
    // A new job with the same key supersedes the old one (scrolling, zoom).
    cancel(key);
    {
        std::lock_guard lock(mu_);
        entries_[key] = entry;
    }
    uint64_t id = next_id_.fetch_add(1);
    pending_.fetch_add(1);
    std::function<void()> dropped_cleanup = cleanup;
    bool queued = pool_.submit(
        [this, key, id, fn = std::move(fn), cleanup = std::move(cleanup)](std::stop_token token) {
            DoneGuard guard{pending_, cleanup};
            if (!token.stop_requested()) fn(token);
            finish(key, id);
        },
        entry->stop.get_token());
    if (!queued) {
        if (dropped_cleanup) dropped_cleanup();
        pending_.fetch_sub(1);
        return 0;
    }
    return id;
}

void JobQueue::cancel(std::string_view key) {
    std::shared_ptr<Entry> entry;
    {
        std::lock_guard lock(mu_);
        auto it = entries_.find(std::string(key));
        if (it == entries_.end()) return;
        entry = it->second;
        entries_.erase(it);
    }
    entry->stop.request_stop();
}

void JobQueue::cancel_prefix(std::string_view prefix) {
    std::vector<std::shared_ptr<Entry>> doomed;
    {
        std::lock_guard lock(mu_);
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->first.rfind(prefix, 0) == 0) {
                doomed.push_back(it->second);
                it = entries_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& entry : doomed) entry->stop.request_stop();
}

void JobQueue::cancel_all() {
    std::unordered_map<std::string, std::shared_ptr<Entry>> copy;
    {
        std::lock_guard lock(mu_);
        copy.swap(entries_);
    }
    for (auto& [key, entry] : copy) entry->stop.request_stop();
    pool_.stop();
}

void JobQueue::finish(const std::string& key, uint64_t id) {
    (void)id;
    {
        std::lock_guard lock(mu_);
        // Drop a cancelled entry; a newer job under the same key keeps its own.
        auto it = entries_.find(key);
        if (it != entries_.end() && it->second->stop.stop_requested()) entries_.erase(it);
    }
}

}  // namespace jocasta
