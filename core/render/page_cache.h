// Byte-bounded LRU of rendered pages, keyed by document/page/scale bucket.
#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "render/engine.h"

namespace jocasta {

struct PageKey {
    int64_t document = 0;
    int page = 0;
    int scale_bucket = 0;
    int rotation = 0;
    uint64_t view = 0;   // editor vs Original view of the same document

    bool operator==(const PageKey& other) const {
        return document == other.document && page == other.page && scale_bucket == other.scale_bucket &&
               rotation == other.rotation && view == other.view;
    }
};

struct PageKeyHash {
    size_t operator()(const PageKey& k) const {
        size_t h = static_cast<size_t>(k.document) * 0x9e3779b97f4a7c15ull;
        h ^= static_cast<size_t>(k.page + 0x9e3779b9) + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.scale_bucket + 0x85ebca6b) + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.rotation + 0xc2b2ae35) + (h << 6) + (h >> 2);
        h ^= static_cast<size_t>(k.view) + (h << 6) + (h >> 2);
        return h;
    }
};

class PageCache {
public:
    explicit PageCache(size_t budget_bytes = 256ull * 1024 * 1024) : budget_(budget_bytes) {}

    void set_budget(size_t bytes) {
        std::lock_guard lock(mu_);
        budget_ = bytes;
        trim_locked();
    }
    size_t usage() const {
        std::lock_guard lock(mu_);
        return used_;
    }
    size_t budget() const {
        std::lock_guard lock(mu_);
        return budget_;
    }

    std::shared_ptr<const Bitmap> get(const PageKey& key) {
        std::lock_guard lock(mu_);
        auto it = map_.find(key);
        if (it == map_.end()) return {};
        lru_.splice(lru_.begin(), lru_, it->second);
        return it->second->second;
    }

    void put(const PageKey& key, std::shared_ptr<const Bitmap> bitmap) {
        if (!bitmap) return;
        std::lock_guard lock(mu_);
        auto it = map_.find(key);
        if (it != map_.end()) {
            used_ -= it->second->second->bytes();
            it->second->second = bitmap;
            used_ += bitmap->bytes();
            lru_.splice(lru_.begin(), lru_, it->second);
        } else {
            lru_.push_front({key, std::move(bitmap)});
            map_[key] = lru_.begin();
            used_ += lru_.front().second->bytes();
        }
        trim_locked();
    }

    void clear() {
        std::lock_guard lock(mu_);
        map_.clear();
        lru_.clear();
        used_ = 0;
    }

    void erase_document(int64_t document) {
        std::lock_guard lock(mu_);
        for (auto it = lru_.begin(); it != lru_.end();) {
            if (it->first.document == document) {
                used_ -= it->second->bytes();
                map_.erase(it->first);
                it = lru_.erase(it);
            } else {
                ++it;
            }
        }
    }

private:
    void trim_locked() {
        while (used_ > budget_ && !lru_.empty()) {
            auto last = std::prev(lru_.end());
            used_ -= last->second->bytes();
            map_.erase(last->first);
            lru_.erase(last);
        }
    }

    using Entry = std::pair<PageKey, std::shared_ptr<const Bitmap>>;
    size_t budget_;
    size_t used_ = 0;
    mutable std::mutex mu_;
    std::list<Entry> lru_;
    std::unordered_map<PageKey, std::list<Entry>::iterator, PageKeyHash> map_;
};

}  // namespace jocasta
