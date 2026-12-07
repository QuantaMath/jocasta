// Shadow removal and output modes. Illumination is estimated once on a fixed
// working copy (independent of the render resolution, F7), then applied as a
// gain map to the full-resolution image. Pure image math.
#pragma once

#include <algorithm>
#include <cstdint>
#include <stop_token>
#include <vector>

#include "render/engine.h"

namespace jocasta {

enum class OutputMode : int {
    color = 0,       // untouched colour
    enhanced = 1,    // saturation and contrast, page stays colour
    gray = 2,        // luminance
    black_white = 3, // adaptive threshold (Sauvola/Wolf)
    ink_saver = 4,   // grey text on white, thin strokes thickened
    magic_color = 5, // saturation lift, S-curve, paper pull: the scanner look
    lighten = 6,     // lift shadows only; never darkens a pixel
};

struct ShadowOptions {
    float strength = 0.6f;        // 0 = exact identity, 1 = full flattening
    bool preserve_color = true;   // limit gain on saturated regions
    float whiten = 0.0f;          // extra paper whitening, 0..1
    int work_side = 1024;         // illumination estimate resolution
    float max_gain = 8.0f;        // clamp so a black desk cannot blow out
};

// Applies shadow removal in place. `strength == 0` returns without touching a
// pixel. Monotonic in strength: a larger strength never darkens a lit page.
void remove_shadow(Bitmap& bitmap, const ShadowOptions& options, std::stop_token stop = {});

// Gain map for the current bitmap, estimated at working resolution (a fixed
// 1024 px long side by default) so preview and final agree (F7). Values are
// 1/32 of a multiplier: 32 means "unchanged", 64 doubles a pixel. Apply with
// `apply_shadow_gain`, which upsamples bilinearly as it reads, so a 100 MP page
// never materializes a full-resolution byte plane.
struct ShadowGainMap {
    std::vector<uint8_t> pixels;
    int width = 0;
    int height = 0;
    bool empty() const { return pixels.empty(); }
};

ShadowGainMap shadow_gain_map(const Bitmap& bitmap, const ShadowOptions& options,
                              std::stop_token stop = {});

// Bilinear read of one gain value out of a small map, so the full-resolution
// pixel loop never materializes an upscaled plane. `ratio()` returns a
// multiplier: 1 leaves the pixel alone.
struct ShadowGainSampler {
    const ShadowGainMap* map = nullptr;
    float scale_x = 0.0f;
    float scale_y = 0.0f;
    bool exact = false;

    ShadowGainSampler() = default;
    ShadowGainSampler(const ShadowGainMap& source, int width, int height)
        : map(&source),
          scale_x(static_cast<float>(source.width) / static_cast<float>(std::max(1, width))),
          scale_y(static_cast<float>(source.height) / static_cast<float>(std::max(1, height))),
          exact(source.width == width && source.height == height) {}

    bool empty() const { return !map || map->empty(); }

    float ratio(int x, int y) const {
        if (!map) return 1.0f;
        if (exact) return map->pixels[static_cast<size_t>(y) * map->width + x] / 32.0f;
        const float fx = std::clamp((x + 0.5f) * scale_x - 0.5f, 0.0f, static_cast<float>(map->width - 1));
        const float fy = std::clamp((y + 0.5f) * scale_y - 0.5f, 0.0f, static_cast<float>(map->height - 1));
        const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
        const int x1 = std::min(map->width - 1, x0 + 1), y1 = std::min(map->height - 1, y0 + 1);
        const float tx = fx - x0, ty = fy - y0;
        const float a = map->pixels[static_cast<size_t>(y0) * map->width + x0];
        const float b = map->pixels[static_cast<size_t>(y0) * map->width + x1];
        const float c = map->pixels[static_cast<size_t>(y1) * map->width + x0];
        const float d = map->pixels[static_cast<size_t>(y1) * map->width + x1];
        const float top = a + (b - a) * tx;
        const float bottom = c + (d - c) * tx;
        return (top + (bottom - top) * ty) / 32.0f;
    }
};

// Applies a map to `bitmap` in place. `strength` 0 is an exact identity;
// `whiten` pulls the paper toward white without clipping ink.
void apply_shadow_gain(Bitmap& bitmap, const ShadowGainMap& map, float strength, float whiten,
                       std::stop_token stop = {});

// Converts to the requested output mode in place. `color` and `enhanced` keep
// three channels; the rest collapse to grayscale values in RGB so the caller's
// bitmap layout never changes.
void apply_output_mode(Bitmap& bitmap, OutputMode mode);

// Adaptive threshold on a grayscale copy (Sauvola). Exposed for tests.
void sauvola_threshold(Bitmap& bitmap, int window = 0, float k = 0.2f);

// Grey levels for ink saving: text stays dark, paper is forced to white and
// thin strokes gain a little weight.
void ink_saver(Bitmap& bitmap);

}  // namespace jocasta
