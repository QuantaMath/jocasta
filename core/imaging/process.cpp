#include "imaging/process.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>

#include "imaging/autoedit.h"
#include "imaging/filters.h"
#include "imaging/shadow.h"
#include "jobs/parallel.h"

namespace jocasta {
namespace {

int clamp_byte(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return v;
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

Status validate_quad(const Bitmap& bitmap, const float (&quad)[8]) {
    for (float v : quad)
        if (!std::isfinite(v)) return Status::error(Error::invalid_argument, "the page corners are not finite");
    const int w = bitmap.width, h = bitmap.height;
    const double q[4][2] = {{quad[0] * w, quad[1] * h}, {quad[2] * w, quad[3] * h},
                            {quad[4] * w, quad[5] * h}, {quad[6] * w, quad[7] * h}};
    // A quad with no area would warp from a line or a point.
    double area = 0;
    for (int i = 0; i < 4; i++) {
        const int j = (i + 1) % 4;
        area += q[i][0] * q[j][1] - q[j][0] * q[i][1];
    }
    if (std::abs(area) < 1e-4 * static_cast<double>(w) * h)
        return Status::error(Error::invalid_argument, "the page corners are degenerate");
    // A crossed (bowtie) quad has a non-zero shoelace area but folds the page
    // inside out; every consecutive turn must have the same sign (F5).
    double sign = 0;
    for (int i = 0; i < 4; i++) {
        const int j = (i + 1) % 4, k = (i + 2) % 4;
        const double cross =
            (q[j][0] - q[i][0]) * (q[k][1] - q[j][1]) - (q[j][1] - q[i][1]) * (q[k][0] - q[j][0]);
        if (std::abs(cross) < 1e-9 * static_cast<double>(w) * h) continue;
        const double turn = cross > 0 ? 1.0 : -1.0;
        if (sign == 0) sign = turn;
        else if (turn != sign) return Status::error(Error::invalid_argument, "the page corners cross each other");
    }
    return {};
}

// Maps the unit square onto the quad, so each output pixel reads its source
// pixel straight from the formula; no matrix inversion.
Status warp_quad(Bitmap& bitmap, const float (&quad)[8]) {
    if (bitmap.empty()) return Status::error(Error::invalid_argument, "nothing to warp");
    if (auto st = validate_quad(bitmap, quad); !st) return st;
    const int w = bitmap.width, h = bitmap.height;
    const double q[4][2] = {{quad[0] * w, quad[1] * h}, {quad[2] * w, quad[3] * h},
                            {quad[4] * w, quad[5] * h}, {quad[6] * w, quad[7] * h}};
    const double dx1 = q[1][0] - q[2][0], dx2 = q[3][0] - q[2][0], dx3 = q[0][0] - q[1][0] + q[2][0] - q[3][0];
    const double dy1 = q[1][1] - q[2][1], dy2 = q[3][1] - q[2][1], dy3 = q[0][1] - q[1][1] + q[2][1] - q[3][1];
    double a, b, c, d, e, f, g, hh;
    if (std::abs(dx3) < 1e-9 && std::abs(dy3) < 1e-9) {
        a = q[1][0] - q[0][0]; b = q[2][0] - q[1][0]; c = q[0][0];
        d = q[1][1] - q[0][1]; e = q[2][1] - q[1][1]; f = q[0][1];
        g = hh = 0;
    } else {
        const double det = dx1 * dy2 - dx2 * dy1;
        if (std::abs(det) < 1e-9) return Status::error(Error::invalid_argument, "the page corners are degenerate");
        g = (dx3 * dy2 - dx2 * dy3) / det;
        hh = (dx1 * dy3 - dx3 * dy1) / det;
        a = q[1][0] - q[0][0] + g * q[1][0];
        b = q[3][0] - q[0][0] + hh * q[3][0];
        c = q[0][0];
        d = q[1][1] - q[0][1] + g * q[1][1];
        e = q[3][1] - q[0][1] + hh * q[3][1];
        f = q[0][1];
    }
    auto side = [](const double p[2], const double r[2]) { return std::hypot(p[0] - r[0], p[1] - r[1]); };
    const int nw = std::max(8, static_cast<int>(std::lround((side(q[0], q[1]) + side(q[3], q[2])) * 0.5)));
    const int nh = std::max(8, static_cast<int>(std::lround((side(q[0], q[3]) + side(q[1], q[2])) * 0.5)));
    Bitmap out;
    out.width = nw;
    out.height = nh;
    out.stride = nw * 4;
    out.pixels.resize(static_cast<size_t>(out.stride) * nh);
    auto sample = [&](double x, double y, int channel) {
        x = std::clamp(x, 0.0, w - 1.0);
        y = std::clamp(y, 0.0, h - 1.0);
        const int x0 = static_cast<int>(x), y0 = static_cast<int>(y);
        const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        const double fx = x - x0, fy = y - y0;
        auto at = [&](int px, int py) {
            return static_cast<double>(bitmap.pixels[(static_cast<size_t>(py) * w + px) * 4 + channel]);
        };
        const double top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * fx;
        const double bottom = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * fx;
        return top + (bottom - top) * fy;
    };
    parallel_rows(nh, [&](int begin, int end) {
        for (int py = begin; py < end; py++) {
            for (int px = 0; px < nw; px++) {
                const double u = (px + 0.5) / nw, v = (py + 0.5) / nh;
                const double den = g * u + hh * v + 1.0;
                const double sx = (a * u + b * v + c) / den, sy = (d * u + e * v + f) / den;
                uint8_t* p = &out.pixels[(static_cast<size_t>(py) * nw + px) * 4];
                for (int ch = 0; ch < 4; ch++)
                    p[ch] = static_cast<uint8_t>(clamp_byte(static_cast<int>(sample(sx, sy, ch) + 0.5)));
            }
        }
    });
    bitmap = std::move(out);
    return {};
}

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

Status rotate_fine(Bitmap& bitmap, float degrees) {
    if (bitmap.empty()) return Status::error(Error::invalid_argument, "nothing to rotate");
    if (!std::isfinite(degrees) || std::abs(degrees) > 45.0f)
        return Status::error(Error::invalid_argument, "the deskew angle is out of range");
    if (std::abs(degrees) < 0.01f) return {};
    const int w = bitmap.width, h = bitmap.height;
    const double rad = static_cast<double>(degrees) * 3.14159265358979323846 / 180.0;
    const double cs = std::cos(rad), sn = std::sin(rad);
    // Bounding box of the rotated source.
    const int nw = std::max(1, static_cast<int>(std::lround(std::abs(w * cs) + std::abs(h * sn))));
    const int nh = std::max(1, static_cast<int>(std::lround(std::abs(w * sn) + std::abs(h * cs))));
    Bitmap out;
    out.width = nw;
    out.height = nh;
    out.stride = nw * 4;
    out.pixels.resize(static_cast<size_t>(out.stride) * nh);
    parallel_rows(nh, [&](int begin, int end) {
        for (int py = begin; py < end; py++) {
            for (int px = 0; px < nw; px++) {
                // Inverse rotation about the two centres.
                const double dx = px + 0.5 - nw / 2.0, dy = py + 0.5 - nh / 2.0;
                const double sx = cs * dx + sn * dy + w / 2.0;
                const double sy = -sn * dx + cs * dy + h / 2.0;
                const double cx = std::clamp(sx - 0.5, 0.0, w - 1.0);
                const double cy = std::clamp(sy - 0.5, 0.0, h - 1.0);
                const int ix = static_cast<int>(cx), iy = static_cast<int>(cy);
                const int ix1 = std::min(ix + 1, w - 1), iy1 = std::min(iy + 1, h - 1);
                const double fx = cx - ix, fy = cy - iy;
                uint8_t* p = &out.pixels[(static_cast<size_t>(py) * nw + px) * 4];
                for (int c = 0; c < 4; c++) {
                    auto at = [&](int ax, int ay) {
                        return static_cast<double>(bitmap.pixels[(static_cast<size_t>(ay) * w + ax) * 4 + c]);
                    };
                    const double top = at(ix, iy) + (at(ix1, iy) - at(ix, iy)) * fx;
                    const double bottom = at(ix, iy1) + (at(ix1, iy1) - at(ix, iy1)) * fx;
                    p[c] = static_cast<uint8_t>(clamp_byte(static_cast<int>(top + (bottom - top) * fy + 0.5)));
                }
            }
        }
    });
    bitmap = std::move(out);
    return {};
}

void flip_image(Bitmap& bitmap, bool horizontal, bool vertical) {
    if (bitmap.empty() || (!horizontal && !vertical)) return;
    const int w = bitmap.width, h = bitmap.height;
    auto swap_px = [&](int x0, int y0, int x1, int y1) {
        uint8_t* a = &bitmap.pixels[(static_cast<size_t>(y0) * w + x0) * 4];
        uint8_t* b = &bitmap.pixels[(static_cast<size_t>(y1) * w + x1) * 4];
        for (int c = 0; c < 4; c++) std::swap(a[c], b[c]);
    };
    if (horizontal) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w / 2; x++) swap_px(x, y, w - 1 - x, y);
    }
    if (vertical) {
        for (int y = 0; y < h / 2; y++)
            for (int x = 0; x < w; x++) swap_px(x, y, x, h - 1 - y);
    }
}

namespace {

// 3x3 box blur used as the low-pass half of the unsharp mask and the
// smoothing half of the denoiser. Separable, O(1) per pixel.
void box3(Bitmap& bitmap, int passes) {
    const int w = bitmap.width, h = bitmap.height;
    if (w < 3 || h < 3) return;
    std::vector<uint8_t> tmp(bitmap.pixels.size());
    for (int pass = 0; pass < passes; pass++) {
        // Horizontal, into tmp.
        for (int y = 0; y < h; y++) {
            const uint8_t* row = &bitmap.pixels[static_cast<size_t>(y) * w * 4];
            uint8_t* out = &tmp[static_cast<size_t>(y) * w * 4];
            for (int c = 0; c < 4; c++) {
                int left = row[c], mid = row[c], right = row[4 + c];
                for (int x = 0; x < w; x++) {
                    const int sum = left + mid + right;
                    out[x * 4 + c] = static_cast<uint8_t>((sum + 1) / 3);
                    left = mid;
                    mid = right;
                    const int nx = std::min(w - 1, x + 2);
                    right = row[nx * 4 + c];
                }
            }
        }
        // Vertical, back into the bitmap.
        for (int x = 0; x < w; x++) {
            auto at = [&](int y, int c) { return tmp[(static_cast<size_t>(y) * w + x) * 4 + c]; };
            for (int c = 0; c < 4; c++) {
                int top = at(0, c), mid = at(0, c), bottom = at(1, c);
                for (int y = 0; y < h; y++) {
                    const int sum = top + mid + bottom;
                    bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4 + c] = static_cast<uint8_t>((sum + 1) / 3);
                    top = mid;
                    mid = bottom;
                    bottom = at(std::min(h - 1, y + 2), c);
                }
            }
        }
    }
}

}  // namespace

Status process_image(Bitmap& bitmap, const ImageOps& ops, std::stop_token stop,
                     const ShadowGainMap* cached_bg) {
    if (bitmap.empty()) return Status::error(Error::invalid_argument, "nothing to process");
    // Validate every argument up front so an invalid request leaves the bitmap
    // untouched (F11). Rotation and the quad were validated later before, which
    // meant a bad quad failed after the bitmap had already been rotated.
    if (!std::isfinite(ops.region_x0) || !std::isfinite(ops.region_y0) || !std::isfinite(ops.region_x1) ||
        !std::isfinite(ops.region_y1))
        return Status::error(Error::invalid_argument, "the region rectangle is not finite");
    if (!std::isfinite(ops.crop_x0) || !std::isfinite(ops.crop_y0) || !std::isfinite(ops.crop_x1) ||
        !std::isfinite(ops.crop_y1))
        return Status::error(Error::invalid_argument, "the crop rectangle is not finite");
    const int rotation = ((ops.rotation % 360) + 360) % 360;
    if (rotation != 0 && rotation != 90 && rotation != 180 && rotation != 270)
        return Status::error(Error::invalid_argument, "rotation must be 0, 90, 180 or 270");
    if (!std::isfinite(ops.deskew_degrees) || std::abs(ops.deskew_degrees) > 45.0f)
        return Status::error(Error::invalid_argument, "the deskew angle is out of range");
    // A rect that is set but inverted was meant to crop and would otherwise be
    // skipped silently, saving a full-frame image the caller did not expect.
    if (ops.region_touched() && !ops.has_region())
        return Status::error(Error::invalid_argument, "the region rectangle is empty");
    if (ops.crop_touched() && !ops.has_crop())
        return Status::error(Error::invalid_argument, "the crop rectangle is empty");
    if (ops.has_quad()) {
        if (auto st = validate_quad(bitmap, ops.quad); !st) return st;
    }
    // Redaction boxes are validated here too, so a bad box fails before the
    // rotation and filters run (F11).
    if (ops.redact_count < 0 || ops.redact_count > 16)
        return Status::error(Error::invalid_argument, "the redaction list is too long");
    for (int i = 0; i < ops.redact_count; i++) {
        const float* box = ops.redact[i];
        if (!std::isfinite(box[0]) || !std::isfinite(box[1]) || !std::isfinite(box[2]) || !std::isfinite(box[3]))
            return Status::error(Error::invalid_argument, "a redaction box is not finite");
        if (!(box[2] > box[0]) || !(box[3] > box[1]))
            return Status::error(Error::invalid_argument, "a redaction box is empty");
    }
    if (stop.stop_requested()) return Status::error(Error::cancelled, "the edit was cancelled");
    if (auto st = rotate_image(bitmap, ops.rotation); !st) return st;
    // Fixed order: rotate, quad, region, autocrop, clear_shadow, enhance,
    // brightness, crop. The quad straightens a photographed page first, so
    // every later step and every normalized rect sees the page upright.
    if (ops.flip_horizontal || ops.flip_vertical) flip_image(bitmap, ops.flip_horizontal, ops.flip_vertical);
    // The quad and the residual text angle land in one resample. Two passes
    // would soften the page twice, and the second one interpolates pixels that
    // were just interpolated.
    if (ops.has_quad() && ops.deskew_degrees != 0.0f) {
        auto straight = warp_page(bitmap, ops.quad, ops.deskew_degrees, stop);
        if (!straight) return straight.status();
        bitmap = std::move(*straight);
    } else if (ops.has_quad()) {
        if (auto st = warp_quad(bitmap, ops.quad); !st) return st;
    } else if (ops.deskew_degrees != 0.0f) {
        if (auto st = rotate_fine(bitmap, ops.deskew_degrees); !st) return st;
    }
    if (ops.has_region()) {
        if (auto st = crop_region(bitmap, ops.region_x0, ops.region_y0, ops.region_x1, ops.region_y1); !st) return st;
    }
    if (ops.autocrop) autocrop_border(bitmap);
    // Shadow flattening and the auto-levels stretch share one write pass: the
    // levels range is measured on the gain-corrected luma, so the page is read
    // once for the histogram and written once, instead of twice each.
    {
        const float shadow_strength = ops.clear_shadow ? std::clamp(ops.strength, 0.0f, 1.0f) : 0.0f;
        const float levels = ops.enhance
                                 ? std::clamp(ops.enhance_strength > 0.0f ? ops.enhance_strength : ops.strength,
                                              0.0f, 1.0f)
                                 : 0.0f;
        if (shadow_strength > 0.0f || levels > 0.0f) {
            ShadowGainMap estimated;
            const ShadowGainMap* map = cached_bg;
            if (shadow_strength > 0.0f && (!map || map->empty())) {
                ShadowOptions shadow;
                shadow.strength = shadow_strength;
                estimated = shadow_gain_map(bitmap, shadow, stop);
                map = &estimated;
            }
            apply_shadow_levels(bitmap, ShadowGainSampler(map ? *map : ShadowGainMap{}, bitmap.width, bitmap.height),
                                shadow_strength, 0.0f, levels, stop);
            if (stop.stop_requested()) return Status::error(Error::cancelled, "the edit was cancelled");
        }
    }
    if (ops.auto_white_balance || ops.white_balance_r != 0.0f || ops.white_balance_g != 0.0f ||
        ops.white_balance_b != 0.0f) {
        const int bw = bitmap.width, bh = bitmap.height;
        const size_t count = static_cast<size_t>(bw) * static_cast<size_t>(bh);
        // Grey-world estimate: the mean of each channel over the page, pulled
        // toward the overall mean. Saturated colour regions are capped so a
        // red stamp cannot decide the whole correction.
        std::atomic<double> total[3] = {{0.0}, {0.0}, {0.0}};
        parallel_rows(bh, [&](int begin, int end) {
            double local[3] = {0, 0, 0};
            for (int y = begin; y < end; y++)
                for (int x = 0; x < bw; x++) {
                    const uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * bw + x) * 4];
                    for (int c = 0; c < 3; c++) local[c] += p[c];
                }
            for (int c = 0; c < 3; c++) total[c].fetch_add(local[c], std::memory_order_relaxed);
        });
        const double sum[3] = {total[0].load(), total[1].load(), total[2].load()};
        const double mean = (sum[0] + sum[1] + sum[2]) / (3.0 * static_cast<double>(count));
        float gain[3];
        for (int c = 0; c < 3; c++) {
            const double channel = sum[c] / static_cast<double>(count);
            gain[c] = channel > 1.0 ? static_cast<float>(std::clamp(mean / channel, 0.7, 1.4)) : 1.0f;
        }
        const float manual[3] = {ops.white_balance_r, ops.white_balance_g, ops.white_balance_b};
        for (int c = 0; c < 3; c++) gain[c] *= 1.0f + std::clamp(manual[c], -1.0f, 1.0f) * 0.5f;
        parallel_rows(bh, [&](int begin, int end) {
            for (int y = begin; y < end; y++)
                for (int x = 0; x < bw; x++) {
                    uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * bw + x) * 4];
                    for (int c = 0; c < 3; c++) p[c] = static_cast<uint8_t>(clamp_byte(static_cast<int>(p[c] * gain[c] + 0.5f)));
                }
        });
    }
    if (ops.denoise > 0.0f) {
        // A 3x3 box at a strength that scales the blend, so the slider stays
        // continuous and 0 is the identity.
        const Bitmap before = bitmap;
        box3(bitmap, 1);
        const float amount = std::clamp(ops.denoise, 0.0f, 1.0f);
        parallel_rows(bitmap.height, [&](int begin, int end) {
            for (size_t i = static_cast<size_t>(begin) * bitmap.width * 4;
                 i < static_cast<size_t>(end) * bitmap.width * 4; i++) {
                bitmap.pixels[i] = static_cast<uint8_t>(before.pixels[i] + (bitmap.pixels[i] - before.pixels[i]) * amount);
            }
        });
    }
    if (ops.show_through > 0.0f) {
        // The reverse-side ink is a low-contrast ghost. Pull the lower half of
        // the range toward white, keeping real ink (dark) untouched.
        const float amount = std::clamp(ops.show_through, 0.0f, 1.0f);
        parallel_rows(bitmap.height, [&](int begin, int end) {
            for (size_t i = static_cast<size_t>(begin) * bitmap.width * 4;
                 i < static_cast<size_t>(end) * bitmap.width * 4; i += 4) {
                const int l = (bitmap.pixels[i] * 77 + bitmap.pixels[i + 1] * 150 + bitmap.pixels[i + 2] * 29) >> 8;
                if (l < 110) continue;   // real ink stays
                const float lift = (l - 110) / 145.0f;
                for (int c = 0; c < 3; c++) {
                    const float v = bitmap.pixels[i + c];
                    bitmap.pixels[i + c] = static_cast<uint8_t>(clamp_byte(static_cast<int>(v + (255.0f - v) * lift * amount * 0.6f)));
                }
            }
        });
    }
    if (ops.brightness != 0.0f || ops.contrast != 0.0f || ops.gamma != 1.0f) {
        // One table, one pass: brightness, then contrast, then gamma, which is
        // the order the separate stages used.
        apply_tone(bitmap, tone_table(ops.brightness, ops.contrast, ops.gamma), stop);
    }
    if (ops.sharpen > 0.0f) {
        // Unsharp mask: add back the difference between the page and a blurred
        // copy, which restores stroke edges without the ringing a strong kernel
        // would leave on paper grain.
        // `blurred` is a snapshot; `low` is its blurred twin.
        const Bitmap blurred = bitmap;
        Bitmap low = blurred;
        box3(low, 1);
        const float amount = std::clamp(ops.sharpen, 0.0f, 1.0f) * 1.6f;
        const int bw = bitmap.width;
        parallel_rows(bitmap.height, [&](int begin, int end) {
            for (size_t i = static_cast<size_t>(begin) * bw * 4; i < static_cast<size_t>(end) * bw * 4; i += 4)
                for (int c = 0; c < 3; c++) {
                    const int v = blurred.pixels[i + c] + static_cast<int>((blurred.pixels[i + c] - low.pixels[i + c]) * amount);
                    bitmap.pixels[i + c] = static_cast<uint8_t>(clamp_byte(v));
                }
        });
    }
    if (ops.has_crop()) {
        if (auto st = crop_region(bitmap, ops.crop_x0, ops.crop_y0, ops.crop_x1, ops.crop_y1); !st) return st;
    }
    if (stop.stop_requested()) return Status::error(Error::cancelled, "the edit was cancelled");
    if (ops.output_mode != OutputMode::color) apply_output_mode(bitmap, ops.output_mode);
    // Redaction goes last: a box the user drew covers the page, not the tone
    // curve the page happened to have when it was drawn.
    if (ops.redact_count > 0) {
        if (auto st = apply_redactions(bitmap, ops.redact, ops.redact_count); !st) return st;
    }
    if (bitmap.empty()) return Status::error(Error::invalid_argument, "the crop removed every pixel");
    return {};
}

Status apply_redactions(Bitmap& bitmap, const float (*rects)[4], int count) {
    if (count < 0 || (count > 0 && !rects))
        return Status::error(Error::invalid_argument, "bad redaction list");
    if (count == 0) return {};
    // Validate every box first so a bad tail cannot leave a half-covered page.
    for (int i = 0; i < count; i++) {
        for (int k = 0; k < 4; k++)
            if (!std::isfinite(rects[i][k]))
                return Status::error(Error::invalid_argument, "a redaction box is not finite");
        if (!(rects[i][2] > rects[i][0]) || !(rects[i][3] > rects[i][1]))
            return Status::error(Error::invalid_argument, "a redaction box is empty");
    }
    const int w = bitmap.width, h = bitmap.height;
    for (int i = 0; i < count; i++) {
        const int x0 = std::clamp(static_cast<int>(rects[i][0] * w), 0, w);
        const int y0 = std::clamp(static_cast<int>(rects[i][1] * h), 0, h);
        const int x1 = std::clamp(static_cast<int>(std::ceil(rects[i][2] * w)), 0, w);
        const int y1 = std::clamp(static_cast<int>(std::ceil(rects[i][3] * h)), 0, h);
        if (x1 <= x0 || y1 <= y0) continue;   // entirely outside the frame
        for (int y = y0; y < y1; y++)
            std::fill_n(&bitmap.pixels[(static_cast<size_t>(y) * w + x0) * 4], static_cast<size_t>(x1 - x0) * 4, 255);
    }
    return {};
}

ImageOps edit_preset_ops(const ImageOps& base, EditPreset preset) {
    ImageOps ops = base;
    // Every preset starts from neutral tone tools, so picking one twice gives
    // the same page instead of compounding the previous sliders.
    ops.brightness = 0.0f;
    ops.contrast = 0.0f;
    ops.gamma = 1.0f;
    ops.sharpen = 0.0f;
    ops.denoise = 0.0f;
    ops.show_through = 0.0f;
    ops.auto_white_balance = false;
    ops.white_balance_r = ops.white_balance_g = ops.white_balance_b = 0.0f;
    ops.clear_shadow = true;
    ops.enhance = true;
    ops.strength = 0.6f;
    ops.enhance_strength = 0.6f;
    ops.output_mode = OutputMode::color;
    ops.autocrop = true;
    switch (preset) {
        case EditPreset::receipt:
            ops.strength = 0.8f;
            ops.enhance_strength = 0.8f;
            ops.contrast = 0.35f;
            ops.sharpen = 0.5f;
            ops.output_mode = OutputMode::enhanced;
            break;
        case EditPreset::whiteboard:
            ops.strength = 0.7f;
            ops.enhance_strength = 0.7f;
            ops.contrast = 0.5f;
            ops.output_mode = OutputMode::enhanced;
            break;
        case EditPreset::book:
            ops.strength = 0.75f;
            ops.enhance_strength = 0.6f;
            ops.show_through = 0.5f;
            ops.gamma = 1.1f;
            break;
        case EditPreset::id_card:
            ops.strength = 0.4f;
            ops.enhance_strength = 0.4f;
            ops.auto_white_balance = true;
            ops.output_mode = OutputMode::color;
            break;
        case EditPreset::photo:
            ops.clear_shadow = false;
            ops.enhance = false;
            ops.autocrop = false;
            ops.denoise = 0.2f;
            ops.sharpen = 0.2f;
            break;
        case EditPreset::document:
        case EditPreset::none:
            break;
    }
    return ops;
}

}  // namespace jocasta
