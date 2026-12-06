// Cached image pyramid with an explicit byte budget. Levels are 1/1, 1/2, 1/4,
// 1/8 of the decoded original; previews and thumbnails read from them so a
// large photo is decoded once.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "render/engine.h"

namespace jocasta {

class ImagePyramid {
public:
    explicit ImagePyramid(size_t budget_bytes = 192ull * 1024 * 1024) : budget_(budget_bytes) {}

    // Stores every level down to 1/8, skipping levels that do not halve
    // cleanly. Older levels of the same cache key are replaced.
    void set(uint64_t key, Bitmap full);
    std::shared_ptr<const Bitmap> level(uint64_t key, int level) const;
    bool has(uint64_t key, int level) const;
    void erase(uint64_t key);
    void clear();
    void set_budget(size_t bytes);
    size_t usage() const;
    size_t budget() const;

private:
    void trim_locked();

    struct Entry {
        std::shared_ptr<const Bitmap> image;
        size_t level = 0;
    };

    size_t budget_;
    size_t used_ = 0;
    mutable std::mutex mu_;
    std::map<uint64_t, std::vector<Entry>> levels_;
};

// Best level for a target long side: the smallest level whose long side is at
// least `target`.
int pyramid_level_for(int width, int height, int target);

}  // namespace jocasta
