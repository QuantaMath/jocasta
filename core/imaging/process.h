// Page preparation for the scan-to-PDF wizard: rotate, crop, autocrop,
// enhance and shadow removal on an RGBA bitmap. Pure image math, no MuPDF.
#pragma once

#include "render/engine.h"

namespace jocasta {

struct ImageOps {
    int rotation = 0;            // clockwise: 0, 90, 180, 270
    bool autocrop = false;       // trim the uniform border
    bool enhance = false;        // auto-levels and a little contrast
    bool clear_shadow = false;   // flatten uneven lighting (phone photos)
    float strength = 0.6f;       // 0..1 for enhance and clear_shadow
    // Normalized crop inside the rotated image; an empty rect means none.
    float crop_x0 = 0.0f, crop_y0 = 0.0f, crop_x1 = 0.0f, crop_y1 = 0.0f;

    bool has_crop() const { return crop_x1 > crop_x0 && crop_y1 > crop_y0; }
};

// Applies the enabled steps in a fixed order: rotate, crop, autocrop, shadow,
// enhance. Returns an error only when the result would be empty.
Status process_image(Bitmap& bitmap, const ImageOps& ops);

// Rotates in place by a multiple of 90 degrees clockwise.
Status rotate_image(Bitmap& bitmap, int degrees);

}  // namespace jocasta
