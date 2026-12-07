// Shadow removal and output modes. Illumination is estimated once on a fixed
// working copy (independent of the render resolution, F7), then applied as a
// gain map to the full-resolution image. Pure image math.
#pragma once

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
