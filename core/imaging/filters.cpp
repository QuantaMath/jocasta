#include "imaging/filters.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "jobs/parallel.h"

namespace jocasta {
namespace {

int clamp_byte(int v) { return std::clamp(v, 0, 255); }

inline int luma_of(const uint8_t* p) { return (p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8; }

// Percentile range of the gain-corrected luma: what the page's levels become
// after the shadow pass, so the stretch that follows is measured on the page
// the user will see.
void corrected_luma_range(const Bitmap& bitmap, const ShadowGainSampler& gain, float strength,
                          float low_pct, float high_pct, int* low, int* high) {
    const int w = bitmap.width, h = bitmap.height;
    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::array<uint32_t, 256> hist{};
    auto accumulate = [&](size_t y, int x, std::array<uint32_t, 256>& local) {
        const uint8_t* p = &bitmap.pixels[(y * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4];
        const int l = luma_of(p);
        const float ratio = gain.empty() ? 1.0f : gain.ratio(x, static_cast<int>(y));
        local[static_cast<size_t>(clamp_byte(static_cast<int>(l * (1.0f + (ratio - 1.0f) * strength) + 0.5f)))]++;
    };
    if (count > 200000) {
        const int strips = std::clamp(thread_budget(), 1, 16);
        const size_t rows = static_cast<size_t>(h);
        const size_t strip_rows = (rows + static_cast<size_t>(strips) - 1) / static_cast<size_t>(strips);
        std::vector<std::array<uint32_t, 256>> partials(static_cast<size_t>(strips));
        parallel_for(rows, strip_rows, [&](size_t begin, size_t end) {
            auto& local = partials[begin / strip_rows];
            for (size_t y = begin; y < end; y++)
                for (int x = 0; x < w; x++) accumulate(y, x, local);
        });
        for (const auto& local : partials)
            for (size_t i = 0; i < hist.size(); i++) hist[i] += local[i];
    } else {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) accumulate(static_cast<size_t>(y), x, hist);
    }
    const int lo_target = static_cast<int>(static_cast<double>(count) * low_pct);
    const int hi_target = static_cast<int>(static_cast<double>(count) * high_pct);
    int acc = 0, lo = 0, hi = 255;
    for (int v = 0; v < 256; v++) {
        acc += static_cast<int>(hist[static_cast<size_t>(v)]);
        if (acc >= lo_target) { lo = v; break; }
    }
    acc = 0;
    for (int v = 255; v >= 0; v--) {
        acc += static_cast<int>(hist[static_cast<size_t>(v)]);
        if (acc >= static_cast<int>(count) - hi_target) { hi = v; break; }
    }
    if (hi <= lo) { lo = 0; hi = 255; }
    *low = lo;
    *high = hi;
}

}  // namespace

std::array<uint8_t, 256> tone_table(float brightness, float contrast, float gamma) {
    const int shift = static_cast<int>(std::lround(std::clamp(brightness, -1.0f, 1.0f) * 255.0f));
    const float factor = 1.0f + std::clamp(contrast, -1.0f, 1.0f) * 0.75f;
    const float inv = 1.0f / std::clamp(gamma, 0.2f, 5.0f);
    std::array<uint8_t, 256> table{};
    for (int i = 0; i < 256; i++) {
        float v = static_cast<float>(i + shift);
        if (contrast != 0.0f) v = (v - 128.0f) * factor + 128.0f;
        v = std::clamp(v, 0.0f, 255.0f);
        if (gamma != 1.0f) v = std::pow(v / 255.0f, inv) * 255.0f;
        table[static_cast<size_t>(i)] = static_cast<uint8_t>(clamp_byte(static_cast<int>(v + 0.5f)));
    }
    return table;
}

void apply_shadow_levels(Bitmap& bitmap, const ShadowGainSampler& gain, float strength_in, float whiten_in,
                         float levels_strength, std::stop_token stop) {
    const float strength = std::clamp(strength_in, 0.0f, 1.0f);
    const float whiten = std::clamp(whiten_in, 0.0f, 1.0f);
    const float levels = std::clamp(levels_strength, 0.0f, 1.0f);
    if (bitmap.empty() || (strength <= 0.0f && levels <= 0.0f && whiten <= 0.0f)) return;
    int lo = 0, hi = 255;
    if (levels > 0.0f) {
        corrected_luma_range(bitmap, gain, strength, 0.005f, 0.995f, &lo, &hi);
        if (hi - lo < 8) { lo = 0; hi = 255; }
    }
    const float scale = (hi > lo) ? 255.0f / static_cast<float>(hi - lo) : 1.0f;
    const bool flatten = strength > 0.0f && !gain.empty();
    const bool stretch = levels > 0.0f;
    const int w = bitmap.width;
    parallel_rows(bitmap.height, [&](int begin, int end) {
        if (stop.stop_requested()) return;
        for (int y = begin; y < end; y++) {
            for (int x = 0; x < w; x++) {
                uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
                const float gain_v = flatten ? 1.0f + (gain.ratio(x, y) - 1.0f) * strength : 1.0f;
                for (int c = 0; c < 3; c++) {
                    float v = p[c] * gain_v;
                    if (whiten > 0.0f) {
                        // Paper toward white, ink untouched.
                        const float paper = std::clamp((v - 150.0f) / 105.0f, 0.0f, 1.0f);
                        v += (255.0f - v) * paper * whiten;
                    }
                    if (stretch) {
                        const float stretched = (v - static_cast<float>(lo)) * scale;
                        v += (stretched - v) * levels;
                    }
                    p[c] = static_cast<uint8_t>(clamp_byte(static_cast<int>(v + 0.5f)));
                }
            }
        }
    }, stop);
}

void apply_tone(Bitmap& bitmap, const std::array<uint8_t, 256>& table, std::stop_token stop) {
    if (bitmap.empty()) return;
    const int w = bitmap.width;
    parallel_rows(bitmap.height, [&](int begin, int end) {
        if (stop.stop_requested()) return;
        for (size_t i = static_cast<size_t>(begin) * w * 4; i < static_cast<size_t>(end) * w * 4; i += 4)
            for (int c = 0; c < 3; c++) bitmap.pixels[i + c] = table[bitmap.pixels[i + c]];
    }, stop);
}

}  // namespace jocasta
