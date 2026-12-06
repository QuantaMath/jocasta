// Thread-safe event queue from workers to the UI. The UI drains it once per
// frame through jn_poll_events.
#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

namespace jocasta {

enum class EventType : int {
    ingest_progress = 0,
    ingest_done = 1,
    thumb_ready = 2,
    page_ready = 3,
    search_done = 4,
    job_error = 5,
    index_done = 6,
    integrity_done = 7,
    backup_done = 8,
    rules_done = 9,
    stats_ready = 10,
    text_search_done = 11,
    render_done = 12,
    print_progress = 13,
    print_done = 14,
    scan_progress = 15,
    scan_done = 16,
    copy_text_done = 17,
    edit_done = 18,
    edit_preview_ready = 19,
};

struct Event {
    EventType type = EventType::ingest_progress;
    int64_t document_id = 0;
    uint64_t generation = 0;
    int current = 0;
    int total = 0;
    int code = 0;             // 0 ok, 1 error, 2 cancelled, 3 duplicate
    std::string message;
};

inline Event make_event(EventType type, int64_t document_id = 0, uint64_t generation = 0, int current = 0,
                        int total = 0, int code = 0, std::string message = {}) {
    Event e;
    e.type = type;
    e.document_id = document_id;
    e.generation = generation;
    e.current = current;
    e.total = total;
    e.code = code;
    e.message = std::move(message);
    return e;
}

class EventSink {
public:
    void push(Event event) {
        std::lock_guard lock(mu_);
        queue_.push_back(std::move(event));
    }
    bool pop(Event& out) {
        std::lock_guard lock(mu_);
        if (queue_.empty()) return false;
        out = std::move(queue_.front());
        queue_.pop_front();
        return true;
    }
    size_t size() const {
        std::lock_guard lock(mu_);
        return queue_.size();
    }

private:
    mutable std::mutex mu_;
    std::deque<Event> queue_;
};

}  // namespace jocasta
