#include "jobs/job_queue.h"

#include <string>
#include <vector>

namespace jocasta {

JobQueue::JobQueue(int workers) : pool_(workers) {}

JobQueue::~JobQueue() { cancel_all(); }

uint64_t JobQueue::post(std::string key, std::function<void(std::stop_token)> fn) {
    auto entry = std::make_shared<Entry>();
    // A new job with the same key supersedes the old one (scrolling, zoom).
    cancel(key);
    {
        std::lock_guard lock(mu_);
        entries_[key] = entry;
    }
    uint64_t id = next_id_.fetch_add(1);
    pending_.fetch_add(1);
    pool_.submit(
        [this, key, id, fn = std::move(fn)](std::stop_token token) {
            if (!token.stop_requested()) fn(token);
            finish(key, id);
        },
        entry->stop.get_token());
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
        // Only erase when this job is still the current one for the key.
        auto it = entries_.find(key);
        if (it != entries_.end() && it->second->stop.stop_requested()) entries_.erase(it);
    }
    pending_.fetch_sub(1);
}

}  // namespace jocasta
