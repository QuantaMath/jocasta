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
// Rejects files above `max_megapixels`.
Result<Bitmap> load_image_rgba(const std::filesystem::path& path, int max_megapixels);

}  // namespace jocasta
