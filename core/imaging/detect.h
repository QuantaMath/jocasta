// Finds the separate sheets inside one scan or photo: a flatbed page with two
// receipts, or two documents photographed side by side. Pure image math.
#pragma once

#include <vector>

#include "render/engine.h"

namespace jocasta {

// Normalized box in the rotated frame: the coordinates are fractions of the
// image after orientation correction, so callers crop in that same frame.
struct Region {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    float width() const { return x1 - x0; }
    float height() const { return y1 - y0; }
};

struct DetectOptions {
    float sensitivity = 0.5f;   // 0 = only strong edges, 1 = faint paper edges
    float min_area = 0.02f;     // fraction of the image a region must cover
};

// Returns the sub-documents in reading order: bands from the top, and left to
// right inside a band, with vertically stacked regions ordered top to bottom.
// A single region covering the whole frame means the image is one page and
// there is nothing to split. The result is never empty, so callers can treat
// it as a page list.
std::vector<Region> detect_regions(const Bitmap& bitmap, const DetectOptions& options = {});

}  // namespace jocasta
