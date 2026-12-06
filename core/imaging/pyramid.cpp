#include "imaging/pyramid.h"

#include <algorithm>
#include <cmath>

namespace jocasta {

int pyramid_level_for(int width, int height, int target) {
    if (width <= 0 || height <= 0 || target <= 0) return 0;
    int level = 0;
    int long_side = std::max(width, height);
    while (level < 3 && long_side / 2 >= target) {
        long_side /= 2;
        level++;
    }
    return level;
}

void ImagePyramid::set(uint64_t key, Bitmap full) {
    if (full.empty()) return;
    std::vector<Entry> chain;
    auto add = [&chain](std::shared_ptr<const Bitmap> image, int level) {
        chain.push_back({std::move(image), static_cast<size_t>(level)});
    };
    add(std::make_shared<const Bitmap>(std::move(full)), 0);
    for (int level = 1; level <= 3; level++) {
        const Bitmap& previous = *chain.back().image;
        const int w = previous.width / 2;
        const int h = previous.height / 2;
        if (w < 16 || h < 16) break;
        add(std::make_shared<const Bitmap>(resize_rgba(previous, w, h)), level);
    }
    std::lock_guard lock(mu_);
    auto it = levels_.find(key);
    if (it != levels_.end()) {
        for (const auto& entry : it->second) used_ -= entry.image->bytes();
        it->second = std::move(chain);
        for (const auto& entry : it->second) used_ += entry.image->bytes();
    } else {
        size_t bytes = 0;
        for (const auto& entry : chain) bytes += entry.image->bytes();
        levels_.emplace(key, std::move(chain));
        used_ += bytes;
    }
    trim_locked();
}

std::shared_ptr<const Bitmap> ImagePyramid::level(uint64_t key, int level) const {
    std::lock_guard lock(mu_);
    auto it = levels_.find(key);
    if (it == levels_.end()) return {};
    for (const auto& entry : it->second)
        if (static_cast<int>(entry.level) == level) return entry.image;
    return {};
}

bool ImagePyramid::has(uint64_t key, int level) const { return static_cast<bool>(this->level(key, level)); }

void ImagePyramid::erase(uint64_t key) {
    std::lock_guard lock(mu_);
    auto it = levels_.find(key);
    if (it == levels_.end()) return;
    for (const auto& entry : it->second) used_ -= entry.image->bytes();
    levels_.erase(it);
}

void ImagePyramid::clear() {
    std::lock_guard lock(mu_);
    levels_.clear();
    used_ = 0;
}

void ImagePyramid::set_budget(size_t bytes) {
    std::lock_guard lock(mu_);
    budget_ = bytes;
    trim_locked();
}

size_t ImagePyramid::usage() const {
    std::lock_guard lock(mu_);
    return used_;
}

size_t ImagePyramid::budget() const {
    std::lock_guard lock(mu_);
    return budget_;
}

void ImagePyramid::trim_locked() {
    // Oldest keys go first; map order is arbitrary but stable, and a preview
    // reload is cheap compared with growing past the budget.
    while (used_ > budget_ && !levels_.empty()) {
        auto it = levels_.begin();
        for (const auto& entry : it->second) used_ -= entry.image->bytes();
        levels_.erase(it);
    }
}

}  // namespace jocasta
