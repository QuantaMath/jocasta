// Page preparation for the scan-to-PDF wizard: rotate, region selection,
// autocrop, shadow removal, enhance and crop on an RGBA bitmap. Pure image
// math, no MuPDF.
#pragma once

#include "render/engine.h"

namespace jocasta {

struct ImageOps {
    int rotation = 0;            // clockwise: 0, 90, 180, 270
    bool autocrop = false;       // trim the uniform border
    bool enhance = false;        // auto-levels and a little contrast
    bool clear_shadow = false;   // flatten uneven lighting (phone photos)
    float strength = 0.6f;       // 0..1 for enhance and clear_shadow
    // One sub-document inside a scan that holds several. Normalized, in the
    // rotated frame; empty means the whole image.
    float region_x0 = 0.0f, region_y0 = 0.0f, region_x1 = 0.0f, region_y1 = 0.0f;
    // Normalized crop inside the region; an empty rect means none.
    float crop_x0 = 0.0f, crop_y0 = 0.0f, crop_x1 = 0.0f, crop_y1 = 0.0f;

    bool has_region() const { return region_x1 > region_x0 && region_y1 > region_y0; }
    bool has_crop() const { return crop_x1 > crop_x0 && crop_y1 > crop_y0; }
};

// Applies the enabled steps in a fixed order: rotate, region, autocrop,
// clear_shadow, enhance, crop. Returns an error only when the result would be
// empty.
Status process_image(Bitmap& bitmap, const ImageOps& ops);

// Keeps the normalized rectangle and drops the rest.
Status crop_region(Bitmap& bitmap, float x0, float y0, float x1, float y1);

// Rotates in place by a multiple of 90 degrees clockwise.
Status rotate_image(Bitmap& bitmap, int degrees);

}  // namespace jocasta
