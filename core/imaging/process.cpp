#include "imaging/process.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace jocasta {
namespace {

int clamp_byte(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return v;
}

// Histogram percentiles over the luma channel. Ignoring the extreme ends keeps
// a single black speck or white margin from deciding the whole range.
void luma_range(const Bitmap& bitmap, float low_pct, float high_pct, int* low, int* high) {
    int hist[256] = {0};
    const size_t count = static_cast<size_t>(bitmap.width) * static_cast<size_t>(bitmap.height);
    for (size_t i = 0; i < count; i++) {
        const uint8_t* p = &bitmap.pixels[i * 4];
        int luma = (p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8;
        hist[luma]++;
    }
    int lo_target = static_cast<int>(count * low_pct);
    int hi_target = static_cast<int>(count * high_pct);
    int acc = 0, lo = 0, hi = 255;
    for (int v = 0; v < 256; v++) {
        acc += hist[v];
        if (acc >= lo_target) { lo = v; break; }
    }
    acc = 0;
    for (int v = 255; v >= 0; v--) {
        acc += hist[v];
        if (acc >= count - hi_target) { hi = v; break; }
    }
    if (hi <= lo) { lo = 0; hi = 255; }
    *low = lo;
    *high = hi;
}

// Divides by a blurred copy of the luma channel. A dark gradient across a
// photographed page becomes uniform white; glyph edges keep their contrast.
void flatten_lighting(Bitmap& bitmap, float strength) {
    const int w = bitmap.width, h = bitmap.height;
    const int radius = std::clamp(std::min(w, h) / 40, 8, 80);
    std::vector<uint8_t> luma(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
            luma[static_cast<size_t>(y) * w + x] = static_cast<uint8_t>((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8);
        }
    }
    // Separable box blur: horizontal pass into `tmp`, vertical back into `luma`.
    std::vector<uint32_t> tmp(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; y++) {
        uint64_t sum = 0;
        const uint8_t* row = &luma[static_cast<size_t>(y) * w];
        for (int x = -radius; x <= radius; x++) sum += row[std::clamp(x, 0, w - 1)];
        const uint32_t span = static_cast<uint32_t>(2 * radius + 1);
        for (int x = 0; x < w; x++) {
            tmp[static_cast<size_t>(y) * w + x] = static_cast<uint32_t>(sum / span);
            sum -= row[std::clamp(x - radius, 0, w - 1)];
            sum += row[std::clamp(x + radius + 1, 0, w - 1)];
        }
    }
    std::vector<uint8_t> blur(static_cast<size_t>(w) * h);
    const uint32_t span = static_cast<uint32_t>(2 * radius + 1);
    for (int x = 0; x < w; x++) {
        uint64_t sum = 0;
        for (int y = -radius; y <= radius; y++)
            sum += tmp[static_cast<size_t>(std::clamp(y, 0, h - 1)) * w + x];
        for (int y = 0; y < h; y++) {
            blur[static_cast<size_t>(y) * w + x] = static_cast<uint8_t>(sum / span);
            sum -= tmp[static_cast<size_t>(std::clamp(y - radius, 0, h - 1)) * w + x];
            sum += tmp[static_cast<size_t>(std::clamp(y + radius + 1, 0, h - 1)) * w + x];
        }
    }
    // Blend toward a flat white using the blurred illumination as the divisor.
    for (size_t i = 0; i < static_cast<size_t>(w) * h; i++) {
        uint8_t* p = &bitmap.pixels[i * 4];
        float b = std::max(1, static_cast<int>(blur[i]));
        float ratio = 255.0f / b;
        for (int c = 0; c < 3; c++) {
            float flat = p[c] * ratio;
            p[c] = static_cast<uint8_t>(clamp_byte(static_cast<int>(p[c] + (flat - p[c]) * strength)));
        }
    }
}

void auto_levels(Bitmap& bitmap, float strength) {
    int lo = 0, hi = 255;
    luma_range(bitmap, 0.005f, 0.995f, &lo, &hi);
    if (hi - lo < 8) return;
    const float scale = 255.0f / static_cast<float>(hi - lo);
    for (size_t i = 0; i < bitmap.pixels.size(); i += 4) {
        for (int c = 0; c < 3; c++) {
            float stretched = (bitmap.pixels[i + c] - lo) * scale;
            float blended = bitmap.pixels[i + c] + (stretched - bitmap.pixels[i + c]) * strength;
            bitmap.pixels[i + c] = static_cast<uint8_t>(clamp_byte(static_cast<int>(blended + 0.5f)));
        }
    }
}

// Trims rows and columns that stay close to the corner colour, which is the
// usual paper margin around a scan.
void autocrop_border(Bitmap& bitmap) {
    const int w = bitmap.width, h = bitmap.height;
    if (w < 8 || h < 8) return;
    const uint8_t* corner = &bitmap.pixels[0];
    auto differs = [&](int x, int y) {
        const uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
        int d = std::abs(static_cast<int>(p[0]) - corner[0]) + std::abs(static_cast<int>(p[1]) - corner[1]) +
                std::abs(static_cast<int>(p[2]) - corner[2]);
        return d > 40;
    };
    int top = 0, bottom = h - 1, left = 0, right = w - 1;
    while (top < bottom) {
        int hits = 0;
        for (int x = 0; x < w && hits < 3; x++) hits += differs(x, top);
        if (hits >= 3) break;
        top++;
    }
    while (bottom > top) {
        int hits = 0;
        for (int x = 0; x < w && hits < 3; x++) hits += differs(x, bottom);
        if (hits >= 3) break;
        bottom--;
    }
    while (left < right) {
        int hits = 0;
        for (int y = top; y <= bottom && hits < 3; y++) hits += differs(left, y);
        if (hits >= 3) break;
        left++;
    }
    while (right > left) {
        int hits = 0;
        for (int y = top; y <= bottom && hits < 3; y++) hits += differs(right, y);
        if (hits >= 3) break;
        right--;
    }
    const int nw = right - left + 1, nh = bottom - top + 1;
    if (nw < 8 || nh < 8 || (nw == w && nh == h)) return;
    Bitmap out;
    out.width = nw;
    out.height = nh;
    out.stride = nw * 4;
    out.pixels.resize(static_cast<size_t>(out.stride) * nh);
    for (int y = 0; y < nh; y++)
        std::copy_n(&bitmap.pixels[(static_cast<size_t>(y + top) * w + left) * 4], static_cast<size_t>(nw) * 4,
                    &out.pixels[static_cast<size_t>(y) * out.stride]);
    bitmap = std::move(out);
}

}  // namespace

Status crop_region(Bitmap& bitmap, float x0, float y0, float x1, float y1) {
    if (bitmap.empty()) return Status::error(Error::invalid_argument, "nothing to crop");
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1))
        return Status::error(Error::invalid_argument, "the crop rectangle is not finite");
    if (!(x1 > x0) || !(y1 > y0)) return Status::error(Error::invalid_argument, "the crop rectangle is empty");
    const int w = bitmap.width, h = bitmap.height;
    // Clamp in double before narrowing, so an out-of-range rect cannot turn into int conversion UB.
    const int px0 = static_cast<int>(std::clamp(std::floor(static_cast<double>(x0) * w), 0.0, w - 1.0));
    const int py0 = static_cast<int>(std::clamp(std::floor(static_cast<double>(y0) * h), 0.0, h - 1.0));
    const int px1 = static_cast<int>(std::clamp(std::round(static_cast<double>(x1) * w), px0 + 1.0,
                                                 static_cast<double>(w)));
    const int py1 = static_cast<int>(std::clamp(std::round(static_cast<double>(y1) * h), py0 + 1.0,
                                                 static_cast<double>(h)));
    const int nw = px1 - px0, nh = py1 - py0;
    if (nw == w && nh == h) return {};
    Bitmap out;
    out.width = nw;
    out.height = nh;
    out.stride = nw * 4;
    out.pixels.resize(static_cast<size_t>(out.stride) * nh);
    for (int y = 0; y < nh; y++)
        std::copy_n(&bitmap.pixels[(static_cast<size_t>(y + py0) * w + px0) * 4], static_cast<size_t>(nw) * 4,
                    &out.pixels[static_cast<size_t>(y) * out.stride]);
    bitmap = std::move(out);
    return {};
}

Status rotate_image(Bitmap& bitmap, int degrees) {
    int r = ((degrees % 360) + 360) % 360;
    if (r == 0) return {};
    if (r != 90 && r != 180 && r != 270)
        return Status::error(Error::invalid_argument, "rotation must be a multiple of 90 degrees");
    const int w = bitmap.width, h = bitmap.height;
    const int nw = (r == 180) ? w : h;
    const int nh = (r == 180) ? h : w;
    Bitmap out;
    out.width = nw;
    out.height = nh;
    out.stride = nw * 4;
    out.pixels.resize(static_cast<size_t>(out.stride) * nh);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int dx, dy;
            if (r == 90) { dx = h - 1 - y; dy = x; }
            else if (r == 180) { dx = w - 1 - x; dy = h - 1 - y; }
            else { dx = y; dy = w - 1 - x; }
            std::copy_n(&bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4], 4,
                        &out.pixels[(static_cast<size_t>(dy) * nw + dx) * 4]);
        }
    }
    bitmap = std::move(out);
    return {};
}

Status process_image(Bitmap& bitmap, const ImageOps& ops) {
    if (bitmap.empty()) return Status::error(Error::invalid_argument, "nothing to process");
    // Validate both rects up front so an invalid request leaves the bitmap untouched.
    if (!std::isfinite(ops.region_x0) || !std::isfinite(ops.region_y0) || !std::isfinite(ops.region_x1) ||
        !std::isfinite(ops.region_y1))
        return Status::error(Error::invalid_argument, "the region rectangle is not finite");
    if (!std::isfinite(ops.crop_x0) || !std::isfinite(ops.crop_y0) || !std::isfinite(ops.crop_x1) ||
        !std::isfinite(ops.crop_y1))
        return Status::error(Error::invalid_argument, "the crop rectangle is not finite");
    if (auto st = rotate_image(bitmap, ops.rotation); !st) return st;
    // Fixed order: rotate, region, autocrop, clear_shadow, enhance, crop. The
    // region selects one sub-document first; the cleaning steps then work on
    // it; crop runs last so the wizard cropper's normalized rect maps onto the
    // cleaned preview it was drawn on.
    if (ops.has_region()) {
        if (auto st = crop_region(bitmap, ops.region_x0, ops.region_y0, ops.region_x1, ops.region_y1); !st) return st;
    }
    if (ops.autocrop) autocrop_border(bitmap);
    if (ops.clear_shadow) flatten_lighting(bitmap, std::clamp(ops.strength, 0.0f, 1.0f));
    if (ops.enhance) auto_levels(bitmap, std::clamp(ops.strength, 0.0f, 1.0f));
    if (ops.has_crop()) {
        if (auto st = crop_region(bitmap, ops.crop_x0, ops.crop_y0, ops.crop_x1, ops.crop_y1); !st) return st;
    }
    if (bitmap.empty()) return Status::error(Error::invalid_argument, "the crop removed every pixel");
    return {};
}

}  // namespace jocasta
