// Synthetic page corpus for auto-page tests. Renders a page with text bands
// onto a background under a random perspective, rotation, lighting gradient,
// shadow, noise and blur, and returns both the image and its true corners.
#pragma once

#include <cstdint>
#include <random>
#include <vector>

#include "render/engine.h"

namespace jocasta {
namespace test {

struct SyntheticPage {
    Bitmap image;
    float corners[8] = {0, 0, 1, 0, 1, 1, 0, 1};   // normalized truth
    float skew_degrees = 0.0f;
    bool blank = false;
    bool page_fills_frame = false;
    int pages = 1;
};

struct SyntheticOptions {
    int width = 800;
    int height = 600;
    uint32_t seed = 1;
    float max_perspective = 0.10f;   // corner jitter, fraction of the short side
    float max_rotation = 8.0f;       // page rotation in the photo, degrees
    int background = 0;              // 0 grey desk, 1 dark, 2 white, 3 textured
    float shadow = 0.35f;            // lighting gradient strength, 0..1
    bool noise = true;
    bool blur = true;
    bool blank_page = false;
    bool full_frame = false;
    bool clipped = false;            // the page runs past the frame edge
    int pages_in_photo = 1;
};

SyntheticPage make_synthetic_page(const SyntheticOptions& options);

}  // namespace test
}  // namespace jocasta
