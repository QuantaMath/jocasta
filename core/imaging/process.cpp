#include "imaging/process.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "imaging/shadow.h"
#include "jobs/parallel.h"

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
    const size_t count = static_cast<size_t>(bitmap.width) * static_cast<size_t>(bitmap.height);
    std::array<uint32_t, 256> hist{};
    if (count > 200000) {
        // Per-strip histograms merged at the end: a single 12 MP sweep costs
        // tens of milliseconds on one core.
        const int strips = std::clamp(thread_budget(), 1, 16);
        const size_t rows = static_cast<size_t>(bitmap.height);
        const size_t strip_rows = (rows + static_cast<size_t>(strips) - 1) / static_cast<size_t>(strips);
        std::vector<std::array<uint32_t, 256>> partials(static_cast<size_t>(strips));
        parallel_for(rows, strip_rows, [&](size_t begin, size_t end) {
            auto& local = partials[begin / strip_rows];
            for (size_t y = begin; y < end; y++)
                for (int x = 0; x < bitmap.width; x++) {
                    const uint8_t* p = &bitmap.pixels[(y * bitmap.width + x) * 4];
                    local[static_cast<size_t>((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8)]++;
                }
        });
        for (const auto& local : partials)
            for (size_t i = 0; i < hist.size(); i++) hist[i] += local[i];
    } else {
        for (size_t i = 0; i < count; i++) {
            const uint8_t* p = &bitmap.pixels[i * 4];
            hist[static_cast<size_t>((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8)]++;
        }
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
        if (acc >= static_cast<int>(count) - hi_target) { hi = v; break; }
    }
    if (hi <= lo) { lo = 0; hi = 255; }
    *low = lo;
    *high = hi;
}

void auto_levels(Bitmap& bitmap, float strength) {
    int lo = 0, hi = 255;
    luma_range(bitmap, 0.005f, 0.995f, &lo, &hi);
    if (hi - lo < 8) return;
    const float scale = 255.0f / static_cast<float>(hi - lo);
    const int w = bitmap.width, h = bitmap.height;
    parallel_rows(h, [&](int begin, int end) {
        for (size_t i = static_cast<size_t>(begin) * w * 4; i < static_cast<size_t>(end) * w * 4; i += 4) {
            for (int c = 0; c < 3; c++) {
                const float stretched = (bitmap.pixels[i + c] - lo) * scale;
                const float blended = bitmap.pixels[i + c] + (stretched - bitmap.pixels[i + c]) * strength;
                bitmap.pixels[i + c] = static_cast<uint8_t>(clamp_byte(static_cast<int>(blended + 0.5f)));
            }
        }
    });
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
    for (int py = 0; py < nh; py++) {
        for (int px = 0; px < nw; px++) {
            const double u = (px + 0.5) / nw, v = (py + 0.5) / nh;
            const double den = g * u + hh * v + 1.0;
            const double sx = (a * u + b * v + c) / den, sy = (d * u + e * v + f) / den;
            uint8_t* p = &out.pixels[(static_cast<size_t>(py) * nw + px) * 4];
            for (int ch = 0; ch < 4; ch++)
                p[ch] = static_cast<uint8_t>(clamp_byte(static_cast<int>(sample(sx, sy, ch) + 0.5)));
        }
    }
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

Status process_image(Bitmap& bitmap, const ImageOps& ops, std::stop_token stop) {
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
    if (stop.stop_requested()) return Status::error(Error::cancelled, "the edit was cancelled");
    if (auto st = rotate_image(bitmap, ops.rotation); !st) return st;
    // Fixed order: rotate, quad, region, autocrop, clear_shadow, enhance,
    // brightness, crop. The quad straightens a photographed page first, so
    // every later step and every normalized rect sees the page upright.
    if (ops.has_quad()) {
        if (auto st = warp_quad(bitmap, ops.quad); !st) return st;
    }
    // Residual text angle from auto page: a fine rotation after the corners so
    // the deskew sees the upright page.
    if (ops.deskew_degrees != 0.0f) {
        if (auto st = rotate_fine(bitmap, ops.deskew_degrees); !st) return st;
    }
    if (ops.has_region()) {
        if (auto st = crop_region(bitmap, ops.region_x0, ops.region_y0, ops.region_x1, ops.region_y1); !st) return st;
    }
    if (ops.autocrop) autocrop_border(bitmap);
    if (ops.clear_shadow) {
        // The new estimate runs at a fixed working size, so preview and final
        // give the same correction (F7). The old in-place filter stays below
        // for callers that never set a strength.
        ShadowOptions shadow;
        shadow.strength = std::clamp(ops.strength, 0.0f, 1.0f);
        remove_shadow(bitmap, shadow, stop);
        if (stop.stop_requested()) return Status::error(Error::cancelled, "the edit was cancelled");
    }
    if (ops.enhance) {
        const float amount = ops.enhance_strength > 0.0f ? ops.enhance_strength : ops.strength;
        auto_levels(bitmap, std::clamp(amount, 0.0f, 1.0f));
    }
    if (ops.brightness != 0.0f) {
        const int shift = static_cast<int>(std::lround(std::clamp(ops.brightness, -1.0f, 1.0f) * 255.0f));
        const int bw = bitmap.width, bh = bitmap.height;
        parallel_rows(bh, [&](int begin, int end) {
            for (size_t i = static_cast<size_t>(begin) * bw * 4; i < static_cast<size_t>(end) * bw * 4; i += 4)
                for (int c = 0; c < 3; c++)
                    bitmap.pixels[i + c] = static_cast<uint8_t>(clamp_byte(bitmap.pixels[i + c] + shift));
        });
    }
    if (ops.has_crop()) {
        if (auto st = crop_region(bitmap, ops.crop_x0, ops.crop_y0, ops.crop_x1, ops.crop_y1); !st) return st;
    }
    if (stop.stop_requested()) return Status::error(Error::cancelled, "the edit was cancelled");
    if (ops.output_mode != OutputMode::color) apply_output_mode(bitmap, ops.output_mode);
    if (bitmap.empty()) return Status::error(Error::invalid_argument, "the crop removed every pixel");
    return {};
}

}  // namespace jocasta
