// Assemble processed images into one PDF, one image per page.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "common.h"
#include "render/engine.h"

namespace jocasta {

enum class PageSizing : int {
    fit_page = 0,   // fixed page, the image is scaled to fit inside the margins
    image_size,     // page takes the image's aspect ratio (one image per page)
};

struct PdfBuildOptions {
    PageSizing sizing = PageSizing::fit_page;
    float page_width_mm = 210.0f;    // fit_page only
    float page_height_mm = 297.0f;
    float margin_mm = 10.0f;
    int jpeg_quality = 85;           // reserved; pages embed lossless images today
};

// Writes `pages` (in order) to `out_path`. Each bitmap is RGB composited on
// white; alpha is dropped.
Status write_image_pdf(const std::vector<Bitmap>& pages, const PdfBuildOptions& options,
                       const std::filesystem::path& out_path);

}  // namespace jocasta
