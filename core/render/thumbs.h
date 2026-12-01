#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "common.h"
#include "render/engine.h"

namespace jocasta {

// Renders page 1 (or the image) into a PNG no larger than `box` pixels.
Result<std::vector<uint8_t>> render_thumbnail_png(std::string_view mime, const std::filesystem::path& path,
                                                  int box = 256, const RenderLimits& limits = {});

bool write_png_file(const std::filesystem::path& path, const Bitmap& bitmap);

}  // namespace jocasta
