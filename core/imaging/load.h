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
Result<Bitmap> load_image_rgba(const std::filesystem::path& path, int max_megapixels);

// 1..8 as defined by EXIF; 1 when the file has no orientation tag or is not a
// JPEG this reader understands.
int read_exif_orientation(const std::filesystem::path& path);

// Applies an EXIF orientation value in place. 1 is a no-op.
Status apply_orientation(Bitmap& bitmap, int orientation);

}  // namespace jocasta
