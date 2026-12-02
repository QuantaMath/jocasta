#include "imaging/detect.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace jocasta {
namespace {

constexpr int kWorkSide = 320;   // detection runs on a small copy

struct Box {
    int x0, y0, x1, y1;   // inclusive
    int area() const { return (x1 - x0 + 1) * (y1 - y0 + 1); }
};

// Median of the border ring: the desk or the scanner lid behind the sheets.
void background_colour(const Bitmap& bitmap, int* r, int* g, int* b) {
    std::vector<uint8_t> samples[3];
    const int w = bitmap.width, h = bitmap.height;
    auto sample = [&](int x, int y) {
        const uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
        for (int c = 0; c < 3; c++) samples[c].push_back(p[c]);
    };
    const int band = std::max(1, std::min(w, h) / 50);
    for (int y = 0; y < h; y++) {
        for (int d = 0; d < band; d++) {
            sample(d, y);
            sample(w - 1 - d, y);
        }
    }
    for (int x = 0; x < w; x++) {
        for (int d = 0; d < band; d++) {
            sample(x, d);
            sample(x, h - 1 - d);
        }
    }
    for (int c = 0; c < 3; c++) {
        auto& v = samples[c];
        const auto mid = v.begin() + static_cast<long>(v.size() / 2);
        std::nth_element(v.begin(), mid, v.end());
        (c == 0 ? *r : c == 1 ? *g : *b) = *mid;
    }
}

// Merges boxes whose expanded rectangles overlap: the sheets of one document
// stay together even when a hole splits them.
void merge_boxes(std::vector<Box>& boxes, float gap) {
    bool merged = true;
    while (merged && boxes.size() > 1) {
        merged = false;
        for (size_t i = 0; i < boxes.size() && !merged; i++) {
            for (size_t j = i + 1; j < boxes.size(); j++) {
                Box a = boxes[i], b = boxes[j];
                const int gx = static_cast<int>(gap * std::max(a.x1 - a.x0, b.x1 - b.x0));
                const int gy = static_cast<int>(gap * std::max(a.y1 - a.y0, b.y1 - b.y0));
                const bool apart = a.x1 + gx < b.x0 || b.x1 + gx < a.x0 || a.y1 + gy < b.y0 || b.y1 + gy < a.y0;
                if (apart) continue;
                boxes[i] = {std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
                boxes.erase(boxes.begin() + static_cast<long>(j));
                merged = true;
                break;
            }
        }
    }
}

}  // namespace

std::vector<Region> detect_regions(const Bitmap& bitmap, const DetectOptions& options) {
    std::vector<Region> none = {{0.0f, 0.0f, 1.0f, 1.0f}};
    if (bitmap.empty()) return none;

    // Work on a small copy: the region boundaries do not need full resolution.
    // One scale for both axes keeps the aspect ratio and the dilation isotropic.
    const double scale = std::min(1.0, static_cast<double>(kWorkSide) /
                                           static_cast<double>(std::max(bitmap.width, bitmap.height)));
    const int w = std::max(1, static_cast<int>(std::lround(bitmap.width * scale)));
    const int h = std::max(1, static_cast<int>(std::lround(bitmap.height * scale)));
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; y++) {
        const int sy = static_cast<int>((static_cast<long long>(y) * bitmap.height) / h);
        for (int x = 0; x < w; x++) {
            const int sx = static_cast<int>((static_cast<long long>(x) * bitmap.width) / w);
            const uint8_t* p = &bitmap.pixels[(static_cast<size_t>(sy) * bitmap.width + sx) * 4];
            uint8_t* d = &rgb[(static_cast<size_t>(y) * w + x) * 3];
            d[0] = p[0];
            d[1] = p[1];
            d[2] = p[2];
        }
    }

    Bitmap small;
    small.width = w;
    small.height = h;
    small.stride = w * 4;
    small.pixels.resize(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < static_cast<size_t>(w) * h; i++) {
        small.pixels[i * 4 + 0] = rgb[i * 3 + 0];
        small.pixels[i * 4 + 1] = rgb[i * 3 + 1];
        small.pixels[i * 4 + 2] = rgb[i * 3 + 2];
        small.pixels[i * 4 + 3] = 255;
    }

    int bg[3] = {255, 255, 255};
    background_colour(small, &bg[0], &bg[1], &bg[2]);

    // Faint edges need a tighter threshold, so a higher sensitivity means a
    // smaller distance from the background still counts as content.
    const float s = std::isfinite(options.sensitivity)
                        ? std::clamp(options.sensitivity, 0.0f, 1.0f)
                        : 0.5f;
    const int threshold = static_cast<int>(std::lround(70.0f - 50.0f * s));

    std::vector<uint8_t> mask(static_cast<size_t>(w) * h, 0);
    size_t background_pixels = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const uint8_t* p = &small.pixels[(static_cast<size_t>(y) * w + x) * 4];
            const int d = std::abs(p[0] - bg[0]) + std::abs(p[1] - bg[1]) + std::abs(p[2] - bg[2]);
            const bool close = d <= threshold;
            mask[static_cast<size_t>(y) * w + x] = close ? 0 : 255;
            background_pixels += close ? 1 : 0;
        }
    }

    // A paper-filled flatbed scan puts the page colour on the border, so the
    // mask above selects only the ink. When most of the frame matches the
    // border colour the border is the sheet, not the desk, and the sheet is
    // the content: invert the mask before looking for connected components.
    const double background_fraction =
        static_cast<double>(background_pixels) / (static_cast<double>(w) * h);
    if (background_fraction > 0.80) {
        for (uint8_t& v : mask) v = v ? 0 : 255;
    }

    // A single dilate pass closes the pin holes a JPEG leaves in a text block.
    std::vector<uint8_t> grown = mask;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!mask[static_cast<size_t>(y) * w + x]) continue;
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    const int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    grown[static_cast<size_t>(ny) * w + nx] = 255;
                }
            }
        }
    }

    // Connected components, four-way, over an explicit stack.
    std::vector<Box> boxes;
    std::vector<int> stack;
    const int min_pixels = std::max(16, static_cast<int>(options.min_area * w * h));
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const size_t start = static_cast<size_t>(y) * w + x;
            if (!grown[start]) continue;
            grown[start] = 0;
            stack.clear();
            stack.push_back(static_cast<int>(start));
            Box box{x, y, x, y};
            int pixels = 0;
            while (!stack.empty()) {
                const int at = stack.back();
                stack.pop_back();
                const int cx = at % w, cy = at / w;
                box.x0 = std::min(box.x0, cx);
                box.x1 = std::max(box.x1, cx);
                box.y0 = std::min(box.y0, cy);
                box.y1 = std::max(box.y1, cy);
                pixels++;
                const int nx[4] = {cx - 1, cx + 1, cx, cx};
                const int ny[4] = {cy, cy, cy - 1, cy + 1};
                for (int k = 0; k < 4; k++) {
                    if (nx[k] < 0 || ny[k] < 0 || nx[k] >= w || ny[k] >= h) continue;
                    const size_t next = static_cast<size_t>(ny[k]) * w + nx[k];
                    if (!grown[next]) continue;
                    grown[next] = 0;
                    stack.push_back(static_cast<int>(next));
                }
            }
            if (pixels >= min_pixels) boxes.push_back(box);
        }
    }

    merge_boxes(boxes, 0.015f);

    // Sheets are document-shaped rectangles. A page full of wide ink blocks,
    // table rows or graphics can produce several components, but their extreme
    // aspect ratios give them away. Drop those; if fewer than two sheet-like
    // candidates remain there is nothing to split.
    if (boxes.size() > 1) {
        std::vector<Box> sheets;
        sheets.reserve(boxes.size());
        for (const Box& b : boxes) {
            const double area = static_cast<double>(b.area()) / (static_cast<double>(w) * h);
            const double aspect = static_cast<double>(b.x1 - b.x0 + 1) / static_cast<double>(b.y1 - b.y0 + 1);
            if (area >= 0.02 && aspect >= 0.12 && aspect <= 2.0) sheets.push_back(b);
        }
        if (sheets.size() < 2) return none;
        boxes = std::move(sheets);
    }

    // One component covering nearly the whole frame is the page itself, not a
    // split. Several edge-touching sheets legitimately cover the frame, so the
    // test applies only when a single box remains.
    if (boxes.empty()) return none;
    if (boxes.size() == 1) {
        const Box& b = boxes[0];
        const double cover = static_cast<double>(b.area()) / (static_cast<double>(w) * h);
        if (cover > 0.85) return none;
    }

    std::vector<Region> out;
    out.reserve(boxes.size());
    for (const Box& b : boxes) {
        Region r;
        r.x0 = static_cast<float>(b.x0) / static_cast<float>(w);
        r.y0 = static_cast<float>(b.y0) / static_cast<float>(h);
        r.x1 = static_cast<float>(b.x1 + 1) / static_cast<float>(w);
        r.y1 = static_cast<float>(b.y1 + 1) / static_cast<float>(h);
        out.push_back(r);
    }

    // Reading order: top-to-bottom bands, left to right within each band.
    std::stable_sort(out.begin(), out.end(), [](const Region& a, const Region& b) {
        if (a.y0 != b.y0) return a.y0 < b.y0;
        return a.x0 < b.x0;
    });
    for (size_t i = 0; i < out.size();) {
        const float band_top = out[i].y0;
        float band_bottom = out[i].y1;
        size_t end = i + 1;
        // A region belongs to the band while its top is not clearly below the
        // band's bottom half; this keeps side-by-side sheets of unequal height
        // together instead of using the first region's height as the cutoff.
        while (end < out.size()) {
            const float band_height = band_bottom - band_top;
            const float next_height = out[end].height();
            const float cut = band_bottom - 0.5f * std::min(next_height, band_height);
            if (out[end].y0 >= cut) break;
            band_bottom = std::max(band_bottom, out[end].y1);
            end++;
        }
        std::stable_sort(out.begin() + static_cast<long>(i), out.begin() + static_cast<long>(end),
                         [](const Region& a, const Region& b) {
                             if (a.x0 != b.x0) return a.x0 < b.x0;
                             return a.y0 < b.y0;
                         });
        i = end;
    }
    return out;
}

}  // namespace jocasta
