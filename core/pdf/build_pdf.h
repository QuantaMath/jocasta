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
// white; alpha is dropped. Convenience for small jobs that already hold every
// page; the batch path streams through PdfImageWriter instead (F4).
Status write_image_pdf(const std::vector<Bitmap>& pages, const PdfBuildOptions& options,
                       const std::filesystem::path& out_path);

// Streaming writer: opens the file once and appends pages as they are
// processed, so a 100-page batch holds one page at a time. Pages must arrive in
// order. `finish` closes the document; dropping the writer unlinks the partial
// file, so a cancelled batch leaves nothing behind.
class PdfImageWriter {
public:
    PdfImageWriter() = default;
    ~PdfImageWriter();
    PdfImageWriter(const PdfImageWriter&) = delete;
    PdfImageWriter& operator=(const PdfImageWriter&) = delete;

    Status open(const PdfBuildOptions& options, const std::filesystem::path& out_path);
    Status add_page(const Bitmap& page);
    Status finish();
    // Abandons the file and releases the context. Safe to call twice.
    void abandon();
    int page_count() const { return pages_; }

private:
    void close();

    PdfBuildOptions options_;
    std::filesystem::path path_;
    void* writer_ = nullptr;   // fz_document_writer*, kept opaque here
    void* ctx_ = nullptr;      // fz_context*
    int pages_ = 0;
    bool open_ = false;
};

}  // namespace jocasta
