// Decode an image file to RGBA8 for the scan wizard.
#pragma once

#include <cstdint>
#include <filesystem>

#include "common.h"
#include "render/engine.h"

namespace jocasta {

// stb_image handles the 8-bit formats (JPEG, PNG, BMP, GIF, TGA, PSD, PIC,
// PNM); Radiance HDR is decoded as float and tone-mapped; TIFF and SVG are
// decoded through MuPDF, which also covers other formats it recognizes.
// Rejects files above `max_megapixels`. JPEG EXIF orientation is applied, so
// the bitmap is upright; `read_exif_orientation` exposes the raw tag for
// callers that need to record it.
//
// A non-zero `target_side` is a hint: a JPEG above it is decoded at the
// smallest libjpeg-turbo scale (1/2, 1/4, 1/8) that still covers the target,
// which keeps a preview from paying for 12 MP. Other formats are decoded whole
// and scaled down afterwards, so callers still get an image of at least the
// requested size.
Result<Bitmap> load_image_rgba(const std::filesystem::path& path, int max_megapixels,
                               int target_side = 0);

// 1..8 as defined by EXIF; 1 when the file has no orientation tag or is not a
// JPEG this reader understands.
int read_exif_orientation(const std::filesystem::path& path);

// Applies an EXIF orientation value in place. 1 is a no-op.
Status apply_orientation(Bitmap& bitmap, int orientation);

}  // namespace jocasta
