// Decode an image file to RGBA8 for the scan wizard.
#pragma once

#include <cstdint>
#include <filesystem>

#include "common.h"
#include "render/engine.h"

namespace jocasta {

// Reads JPEG, PNG, BMP, GIF, TGA, PSD, HDR and PIC through stb_image.
// Rejects files above `max_megapixels`.
Result<Bitmap> load_image_rgba(const std::filesystem::path& path, int max_megapixels);

}  // namespace jocasta
