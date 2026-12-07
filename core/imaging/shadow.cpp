#include "imaging/shadow.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "render/engine.h"

#include "jobs/parallel.h"

namespace jocasta {
namespace {

int clamp_byte(int v) { return std::clamp(v, 0, 255); }

int luma_of(const uint8_t* p) { return (p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8; }

int max_channel(const uint8_t* p) { return std::max({p[0], p[1], p[2]}); }
int min_channel(const uint8_t* p) { return std::min({p[0], p[1], p[2]}); }

// Saturation 0..255, used to protect photos and stamps from being flattened.
int saturation_of(const uint8_t* p) {
    const int mx = max_channel(p);
    return mx == 0 ? 0 : (mx - min_channel(p)) * 255 / mx;
}

// Running-sum box mean of a single-channel byte image, O(1) per pixel.
std::vector<uint8_t> box_mean(const std::vector<uint8_t>& src, int w, int h, int radius) {
    if (radius < 1) return src;
    std::vector<uint32_t> horizontal(static_cast<size_t>(w) * h);
    const uint32_t span = static_cast<uint32_t>(2 * radius + 1);
    parallel_rows(h, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            const uint8_t* row = &src[static_cast<size_t>(y) * w];
            uint64_t sum = static_cast<uint64_t>(row[0]) * static_cast<uint64_t>(radius + 1);
            for (int x = 1; x <= radius && x < w; x++) sum += row[x];
            if (w <= radius) sum += static_cast<uint64_t>(row[w - 1]) * (radius + 1 - w);
            for (int x = 0; x < w; x++) {
                horizontal[static_cast<size_t>(y) * w + x] = static_cast<uint32_t>(sum / span);
                const int drop = x - radius, add = x + radius + 1;
                sum -= row[drop < 0 ? 0 : drop];
                sum += row[add >= w ? w - 1 : add];
            }
        }
    });
    // Vertical pass runs row-major with one running column sum per x: a
    // column-major walk would stride a whole row per sample.
    std::vector<uint8_t> out(static_cast<size_t>(w) * h);
    parallel_rows(h, [&](int begin, int end) {
        if (begin >= end) return;
        std::vector<uint64_t> colsum(static_cast<size_t>(w));
        auto add_row = [&](int y, int sign) {
            const uint32_t* row = &horizontal[static_cast<size_t>(y) * w];
            for (int x = 0; x < w; x++) colsum[static_cast<size_t>(x)] += sign * static_cast<uint64_t>(row[x]);
        };
        // Window sum for the strip's first row [begin-radius, begin+radius],
        // with the top border replicated for the part that falls outside.
        colsum.assign(static_cast<size_t>(w), 0);
        for (int y = std::max(0, begin - radius); y <= begin + radius && y < h; y++) add_row(y, 1);
        if (begin - radius < 0) {
            const size_t missing = static_cast<size_t>(-(begin - radius));
            for (int x = 0; x < w; x++)
                colsum[static_cast<size_t>(x)] += missing * horizontal[static_cast<size_t>(x)];
        }
        for (int y = begin; y < end; y++) {
            uint8_t* dst = &out[static_cast<size_t>(y) * w];
            for (int x = 0; x < w; x++)
                dst[x] = static_cast<uint8_t>(colsum[static_cast<size_t>(x)] / span);
            const int add = y + radius + 1, drop = y - radius;
            if (add < h) add_row(add, 1);
            else add_row(h - 1, 1);
            if (drop >= 0) add_row(drop, -1);
            else add_row(0, -1);
        }
    });
    return out;
}

// Morphological closing on the luma channel: a grey dilation then a grey
// erosion, both by a square of `radius`. Ink strokes are dark, so a closing
// removes them from the illumination estimate instead of dragging it down.
std::vector<uint8_t> close_luma(const std::vector<uint8_t>& luma, int w, int h, int radius) {
    if (radius < 1) return luma;
    // Separable grey closing with sliding windows: O(1) per pixel in the radius.
    std::vector<uint8_t> tmp(static_cast<size_t>(w) * h);
    std::vector<uint8_t> out(static_cast<size_t>(w) * h);

    auto pass = [&](const std::vector<uint8_t>& src, std::vector<uint8_t>& dst, bool horizontal, bool maximum) {
        const int lines = horizontal ? h : w;
        const int extent = horizontal ? w : h;
        parallel_rows(lines, [&](int begin, int end) {
        std::vector<int> deque;
        deque.reserve(static_cast<size_t>(extent));
        for (int line = begin; line < end; line++) {
            deque.clear();
            int head = 0;
            auto at = [&](int t) {
                return horizontal ? src[static_cast<size_t>(line) * w + t] : src[static_cast<size_t>(t) * w + line];
            };
            auto put = [&](int t, uint8_t v) {
                if (horizontal) dst[static_cast<size_t>(line) * w + t] = v;
                else dst[static_cast<size_t>(t) * w + line] = v;
            };
            // Prime the window [-radius, radius] with clamped indices.
            for (int t = 0; t <= radius && t < extent; t++) {
                while (deque.size() > static_cast<size_t>(head)) {
                    const int back = deque.back();
                    const bool worse = maximum ? at(back) <= at(t) : at(back) >= at(t);
                    if (!worse) break;
                    deque.pop_back();
                }
                deque.push_back(t);
            }
            for (int t = 0; t < extent; t++) {
                // Add t+radius, drop anything before t-radius.
                const int add = t + radius;
                if (add < extent) {
                    while (deque.size() > static_cast<size_t>(head)) {
                        const int back = deque.back();
                        const bool worse = maximum ? at(back) <= at(add) : at(back) >= at(add);
                        if (!worse) break;
                        deque.pop_back();
                    }
                    deque.push_back(add);
                }
                while (deque[static_cast<size_t>(head)] < t - radius) head++;
                // A window clipped at a border still reads the nearest sample,
                // so clamp to the border value when the window is short.
                int best = at(deque[static_cast<size_t>(head)]);
                if (t - radius < 0) {
                    const int edge = at(0);
                    best = maximum ? std::max(best, edge) : std::min(best, edge);
                }
                if (t + radius >= extent) {
                    const int edge = at(extent - 1);
                    best = maximum ? std::max(best, edge) : std::min(best, edge);
                }
                put(t, static_cast<uint8_t>(best));
            }
        }
        });
    };
    pass(luma, tmp, true, true);
    pass(tmp, out, false, true);
    pass(out, tmp, true, false);
    pass(tmp, out, false, false);
    return out;
}

// Edge-aware smoothing of the illumination estimate (guided filter with the
// luminance as guide). A plain blur would turn a hard shadow edge into a
// gradient, which leaves a visible halo after division; the guided filter keeps
// the edge sharp on the correct side.
std::vector<uint8_t> guided_smooth(const std::vector<uint8_t>& guide, const std::vector<uint8_t>& source, int w, int h,
                                   int radius) {
    if (radius < 1) return source;
    const size_t count = static_cast<size_t>(w) * h;
    const std::vector<uint8_t>& g = guide;
    const std::vector<uint8_t>& s = source;
    const std::vector<uint8_t> mg = box_mean(g, w, h, radius);
    const std::vector<uint8_t> ms = box_mean(s, w, h, radius);
    std::vector<float> mean_g(count), mean_s(count);
    for (size_t i = 0; i < count; i++) {
        mean_g[i] = mg[i];
        mean_s[i] = ms[i];
    }
    std::vector<uint8_t> gg(count), gs(count);
    for (size_t i = 0; i < count; i++) {
        gg[i] = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(g[i]) * g[i] / 255.0f));
        gs[i] = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(g[i]) * s[i] / 255.0f));
    }
    auto mean_gg = box_mean(gg, w, h, radius);
    auto mean_gs = box_mean(gs, w, h, radius);
    std::vector<uint8_t> a_b(count), b_b(count);
    for (size_t i = 0; i < count; i++) {
        const float var_g = static_cast<float>(mean_gg[i]) - mean_g[i] * mean_g[i] / 255.0f;
        const float cov_gs = static_cast<float>(mean_gs[i]) - mean_g[i] * mean_s[i] / 255.0f;
        const float a = cov_gs / (var_g + 1e-3f);
        const float b = mean_s[i] - a * mean_g[i];
        a_b[i] = static_cast<uint8_t>(std::clamp(a * 255.0f, 0.0f, 255.0f));
        b_b[i] = static_cast<uint8_t>(std::clamp(b, 0.0f, 255.0f));
    }
    auto mean_a = box_mean(a_b, w, h, radius);
    auto mean_b = box_mean(b_b, w, h, radius);
    std::vector<uint8_t> out(count);
    for (size_t i = 0; i < count; i++) {
        const float a = mean_a[i] / 255.0f;
        const float b = mean_b[i];
        out[i] = static_cast<uint8_t>(std::clamp(a * g[i] + b, 0.0f, 255.0f));
    }
    return out;
}

// 3x3 box mean followed by a 2x decimation: cheap antialiased downsample for
// the illumination field.
std::vector<uint8_t> downsample2(const std::vector<uint8_t>& src, int w, int h, int dw, int dh) {
    const std::vector<uint8_t> soft = box_mean(src, w, h, 1);
    std::vector<uint8_t> out(static_cast<size_t>(dw) * dh);
    const float sx = static_cast<float>(w) / static_cast<float>(dw);
    const float sy = static_cast<float>(h) / static_cast<float>(dh);
    for (int y = 0; y < dh; y++) {
        const int sy_i = std::min(h - 1, static_cast<int>((y + 0.5f) * sy));
        for (int x = 0; x < dw; x++) {
            const int sx_i = std::min(w - 1, static_cast<int>((x + 0.5f) * sx));
            out[static_cast<size_t>(y) * dw + x] = soft[static_cast<size_t>(sy_i) * w + sx_i];
        }
    }
    return out;
}

// Bilinear upsample of a small single-channel map to full resolution.
std::vector<uint8_t> upsample(const std::vector<uint8_t>& small, int sw, int sh, int dw, int dh) {
    std::vector<uint8_t> out(static_cast<size_t>(dw) * dh);
    const float sx = static_cast<float>(sw) / static_cast<float>(dw);
    const float sy = static_cast<float>(sh) / static_cast<float>(dh);
    parallel_rows(dh, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            const float fy = std::clamp((y + 0.5f) * sy - 0.5f, 0.0f, static_cast<float>(sh - 1));
            const int y0 = static_cast<int>(fy), y1 = std::min(sh - 1, y0 + 1);
            const float ty = fy - y0;
            for (int x = 0; x < dw; x++) {
                const float fx = std::clamp((x + 0.5f) * sx - 0.5f, 0.0f, static_cast<float>(sw - 1));
                const int x0 = static_cast<int>(fx), x1 = std::min(sw - 1, x0 + 1);
                const float tx = fx - x0;
                const float a = small[static_cast<size_t>(y0) * sw + x0];
                const float b = small[static_cast<size_t>(y0) * sw + x1];
                const float c = small[static_cast<size_t>(y1) * sw + x0];
                const float d = small[static_cast<size_t>(y1) * sw + x1];
                const float top = a + (b - a) * tx;
                const float bottom = c + (d - c) * tx;
                out[static_cast<size_t>(y) * dw + x] =
                    static_cast<uint8_t>(std::clamp(top + (bottom - top) * ty + 0.5f, 0.0f, 255.0f));
            }
        }
    });
    return out;
}

}  // namespace

ShadowGainMap shadow_gain_map(const Bitmap& bitmap, const ShadowOptions& options, std::stop_token stop) {
    ShadowGainMap result;
    if (bitmap.empty()) return result;
    const int w = bitmap.width, h = bitmap.height;
    // Estimate on a fixed working copy so preview and final agree (F7).
    int ww = w, wh = h;
    Bitmap resized;
    const Bitmap* work_ptr = &bitmap;
    if (options.work_side > 0 && std::max(w, h) > options.work_side) {
        const float scale = static_cast<float>(options.work_side) / static_cast<float>(std::max(w, h));
        ww = std::max(16, static_cast<int>(std::lround(w * scale)));
        wh = std::max(16, static_cast<int>(std::lround(h * scale)));
        resized = resize_rgba(bitmap, ww, wh);
        work_ptr = &resized;
    }
    const Bitmap& work = *work_ptr;
    std::vector<uint8_t> luma(static_cast<size_t>(ww) * wh);
    std::vector<uint8_t> sat(static_cast<size_t>(ww) * wh);
    parallel_rows(wh, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            for (int x = 0; x < ww; x++) {
                const size_t i = static_cast<size_t>(y) * ww + x;
                const uint8_t* p = &work.pixels[i * 4];
                luma[i] = static_cast<uint8_t>(luma_of(p));
                sat[i] = static_cast<uint8_t>(saturation_of(p));
            }
        }
    });
    // The illumination background: ink must not pull it down, so a closing
    // first, then a wide blur, then the edge-aware pass.
    // Ink is a few pixels wide on the working copy; a small closing removes it
    // from the background estimate without eroding the page edge.
    const int close_radius = std::clamp(std::min(ww, wh) / 160, 2, 12);
    if (stop.stop_requested()) return result;
    const std::vector<uint8_t> closed = close_luma(luma, ww, wh, close_radius);
    const int smooth_radius = std::clamp(std::min(ww, wh) / 40, 4, 40);
    if (stop.stop_requested()) return result;
    const std::vector<uint8_t> blurred = box_mean(closed, ww, wh, smooth_radius);
    // The guided filter only carries a smooth illumination field, so running it
    // on a half-size pair costs a quarter and upsamples back without visible
    // loss. A 3x3 box mean before subsampling keeps thin ink from aliasing.
    std::vector<uint8_t> background;
    if (ww >= 256 && wh >= 256) {
        const int lw = std::max(16, ww / 2), lh = std::max(16, wh / 2);
        const std::vector<uint8_t> guide_low = downsample2(luma, ww, wh, lw, lh);
        const std::vector<uint8_t> source_low = downsample2(blurred, ww, wh, lw, lh);
        const int low_radius = std::max(2, smooth_radius / 2);
        background = upsample(guided_smooth(guide_low, source_low, lw, lh, low_radius), lw, lh, ww, wh);
    } else {
        background = guided_smooth(luma, blurred, ww, wh, smooth_radius);
    }
    std::vector<uint8_t> gain(static_cast<size_t>(ww) * wh);
    parallel_rows(wh, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            for (int x = 0; x < ww; x++) {
                const size_t i = static_cast<size_t>(y) * ww + x;
                const int bg = std::max(1, static_cast<int>(background[i]));
                const float ratio = std::min(255.0f / static_cast<float>(bg), options.max_gain);
                // Protect colour: saturated pixels keep most of their shading,
                // so a photo or a stamp on the page is not bleached.
                float limit = options.max_gain;
                if (options.preserve_color) {
                    const float s = static_cast<float>(sat[i]) / 255.0f;
                    limit = 1.0f + (ratio - 1.0f) * (1.0f - std::min(1.0f, s * 2.2f));
                }
                gain[i] = static_cast<uint8_t>(std::clamp(std::min(ratio, limit) * 32.0f, 0.0f, 255.0f));
            }
        }
    });
    result.pixels = std::move(gain);
    result.width = ww;
    result.height = wh;
    return result;
}

void apply_shadow_gain(Bitmap& bitmap, const ShadowGainMap& map, float strength_in, float whiten_in,
                       std::stop_token stop) {
    const float strength = std::clamp(strength_in, 0.0f, 1.0f);
    if (strength <= 0.0f || bitmap.empty() || map.empty()) return;   // exact identity
    const int w = bitmap.width, h = bitmap.height;
    const float scale_x = static_cast<float>(map.width) / static_cast<float>(w);
    const float scale_y = static_cast<float>(map.height) / static_cast<float>(h);
    const bool upscale = map.width != w || map.height != h;
    const float whiten = std::clamp(whiten_in, 0.0f, 1.0f);
    parallel_rows(h, [&](int begin, int end) {
        if (stop.stop_requested()) return;
        for (int y = begin; y < end; y++) {
            for (int x = 0; x < w; x++) {
                const size_t i = static_cast<size_t>(y) * w + x;
                float ratio;
                if (!upscale) {
                    ratio = map.pixels[i] / 32.0f;
                } else {
                    // Bilinear read from the small map: no intermediate plane.
                    const float fx = std::clamp((x + 0.5f) * scale_x - 0.5f, 0.0f, static_cast<float>(map.width - 1));
                    const float fy = std::clamp((y + 0.5f) * scale_y - 0.5f, 0.0f, static_cast<float>(map.height - 1));
                    const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
                    const int x1 = std::min(map.width - 1, x0 + 1), y1 = std::min(map.height - 1, y0 + 1);
                    const float tx = fx - x0, ty = fy - y0;
                    const float a = map.pixels[static_cast<size_t>(y0) * map.width + x0];
                    const float b = map.pixels[static_cast<size_t>(y0) * map.width + x1];
                    const float c = map.pixels[static_cast<size_t>(y1) * map.width + x0];
                    const float d = map.pixels[static_cast<size_t>(y1) * map.width + x1];
                    const float top = a + (b - a) * tx;
                    const float bottom = c + (d - c) * tx;
                    ratio = (top + (bottom - top) * ty) / 32.0f;
                }
                uint8_t* p = &bitmap.pixels[i * 4];
                for (int c = 0; c < 3; c++) {
                    const float flat = std::min(255.0f, p[c] * ratio);
                    float v = p[c] + (flat - p[c]) * strength;
                    if (whiten > 0) {
                        // Pull the paper toward white without clipping ink.
                        const float paper = std::clamp((v - 150.0f) / 105.0f, 0.0f, 1.0f);
                        v += (255.0f - v) * paper * whiten;
                    }
                    p[c] = static_cast<uint8_t>(clamp_byte(static_cast<int>(v + 0.5f)));
                }
            }
        }
    });
}

void remove_shadow(Bitmap& bitmap, const ShadowOptions& options, std::stop_token stop) {
    if (std::clamp(options.strength, 0.0f, 1.0f) <= 0.0f || bitmap.empty()) return;
    const ShadowGainMap map = shadow_gain_map(bitmap, options, stop);
    if (stop.stop_requested()) return;
    apply_shadow_gain(bitmap, map, options.strength, options.whiten, stop);
}

void apply_output_mode(Bitmap& bitmap, OutputMode mode) {
    if (bitmap.empty()) return;
    const int w = bitmap.width, h = bitmap.height;
    switch (mode) {
        case OutputMode::color:
            return;
        case OutputMode::enhanced:
            // A small contrast and saturation lift for phone photos of pages.
            parallel_rows(h, [&](int begin, int end) {
                for (int y = begin; y < end; y++) {
                    for (int x = 0; x < w; x++) {
                        uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
                        const int grey = luma_of(p);
                        for (int c = 0; c < 3; c++) {
                            const float v = grey + (p[c] - grey) * 1.15f;
                            const float contrast = (v - 128.0f) * 1.06f + 128.0f;
                            p[c] = static_cast<uint8_t>(clamp_byte(static_cast<int>(contrast + 0.5f)));
                        }
                    }
                }
            });
            return;
        case OutputMode::gray:
            parallel_rows(h, [&](int begin, int end) {
                for (int y = begin; y < end; y++) {
                    for (int x = 0; x < w; x++) {
                        uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
                        const uint8_t g = static_cast<uint8_t>(luma_of(p));
                        p[0] = p[1] = p[2] = g;
                    }
                }
            });
            return;
        case OutputMode::black_white:
            sauvola_threshold(bitmap);
            return;
        case OutputMode::ink_saver:
            ink_saver(bitmap);
            return;
        case OutputMode::magic_color: {
            // Scanned-page look: lift saturation around the page grey, pull the
            // ends of the tone curve apart, then push paper toward white. Ink
            // stays dark because the S-curve is anchored at both ends.
            uint8_t curve[256];
            for (int i = 0; i < 256; i++) {
                const float x = i / 255.0f;
                float v = (x + (x * x * (3.0f - 2.0f * x) - x) * 0.35f) * 255.0f;
                if (v > 205.0f) v = 255.0f - (255.0f - v) * 0.62f;
                curve[i] = static_cast<uint8_t>(clamp_byte(static_cast<int>(v + 0.5f)));
            }
            parallel_rows(h, [&](int begin, int end) {
                for (int y = begin; y < end; y++) {
                    for (int x = 0; x < w; x++) {
                        uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
                        const int grey = luma_of(p);
                        for (int c = 0; c < 3; c++) {
                            const float saturated = grey + (p[c] - grey) * 1.35f;
                            p[c] = curve[clamp_byte(static_cast<int>(saturated + 0.5f))];
                        }
                    }
                }
            });
            return;
        }
        case OutputMode::lighten: {
            // f(0)=0 and f(255)=255 keep ink and paper in place, and f(v) >= v
            // in between, so the filter can only ever brighten a page.
            uint8_t curve[256];
            constexpr float p = 1.35f;
            const float norm = std::pow(255.0f, p - 1.0f);
            for (int i = 0; i < 256; i++) {
                const float lifted = 255.0f - std::pow(255.0f - static_cast<float>(i), p) / norm;
                curve[i] = static_cast<uint8_t>(
                    clamp_byte(static_cast<int>(std::max(lifted, static_cast<float>(i)) + 0.5f)));
            }
            parallel_rows(h, [&](int begin, int end) {
                for (size_t i = static_cast<size_t>(begin) * w * 4; i < static_cast<size_t>(end) * w * 4; i += 4)
                    for (int c = 0; c < 3; c++) bitmap.pixels[i + c] = curve[bitmap.pixels[i + c]];
            });
            return;
        }
    }
}

void sauvola_threshold(Bitmap& bitmap, int window, float k) {
    if (bitmap.empty()) return;
    const int w = bitmap.width, h = bitmap.height;
    if (window <= 0) window = std::clamp(std::min(w, h) / 24, 15, 101) | 1;
    const int radius = std::max(1, window / 2);
    std::vector<uint8_t> luma(static_cast<size_t>(w) * h);
    std::vector<uint8_t> sq(static_cast<size_t>(w) * h);
    parallel_rows(h, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            for (int x = 0; x < w; x++) {
                const size_t i = static_cast<size_t>(y) * w + x;
                const int l = luma_of(&bitmap.pixels[i * 4]);
                luma[i] = static_cast<uint8_t>(l);
                sq[i] = static_cast<uint8_t>((l * l) / 255);
            }
        }
    });
    const auto mean = box_mean(luma, w, h, radius);
    const auto mean_sq = box_mean(sq, w, h, radius);
    constexpr float kR = 128.0f;
    parallel_rows(h, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            for (int x = 0; x < w; x++) {
                const size_t i = static_cast<size_t>(y) * w + x;
                const float m = mean[i];
                const float variance = static_cast<float>(mean_sq[i]) / 255.0f * 255.0f - m * m;
                const float stddev = std::sqrt(std::max(0.0f, variance));
                const float threshold = m * (1.0f + k * (stddev / kR - 1.0f));
                const uint8_t v = luma[i] < threshold ? 0 : 255;
                uint8_t* p = &bitmap.pixels[i * 4];
                p[0] = p[1] = p[2] = v;
            }
        }
    });
}

void ink_saver(Bitmap& bitmap) {
    if (bitmap.empty()) return;
    const int w = bitmap.width, h = bitmap.height;
    parallel_rows(h, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            for (int x = 0; x < w; x++) {
                uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
                const int l = luma_of(p);
                // Paper (light) is forced to white; ink keeps a grey level so
                // thin strokes survive a 600 dpi print.
                int out = 255;
                if (l < 150) out = std::clamp(l - 6, 0, 255);
                else if (l < 215) out = static_cast<int>(150 + (l - 150) * 105.0f / 65.0f);
                // Never brighter than the source: ink saver removes ink, it
                // does not wash the page.
                out = std::min(out, l);
                p[0] = p[1] = p[2] = static_cast<uint8_t>(out);
            }
        }
    });
}

}  // namespace jocasta
