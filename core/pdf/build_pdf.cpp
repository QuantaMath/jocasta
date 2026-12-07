#include "pdf/build_pdf.h"

#include <mupdf/fitz.h>

#include "platform.h"

#include <algorithm>
#include <cmath>

namespace fs = std::filesystem;

namespace jocasta {
namespace {

constexpr float kPointsPerMm = 72.0f / 25.4f;
constexpr float kSourceDpi = 96.0f;   // pixel -> page size assumption

// Copies the RGBA bitmap into a MuPDF pixmap, compositing alpha on white so
// transparent PNGs do not print as black.
fz_pixmap* to_pixmap(fz_context* ctx, const Bitmap& bitmap) {
    fz_pixmap* pix = fz_new_pixmap(ctx, fz_device_rgb(ctx), bitmap.width, bitmap.height, nullptr, 0);
    unsigned char* samples = fz_pixmap_samples(ctx, pix);
    const int stride = fz_pixmap_stride(ctx, pix);
    for (int y = 0; y < bitmap.height; y++) {
        const uint8_t* src = &bitmap.pixels[static_cast<size_t>(y) * bitmap.stride];
        unsigned char* dst = samples + static_cast<size_t>(y) * stride;
        for (int x = 0; x < bitmap.width; x++) {
            const int a = src[x * 4 + 3];
            for (int c = 0; c < 3; c++) {
                int v = src[x * 4 + c];
                dst[x * 3 + c] = static_cast<unsigned char>((v * a + 255 * (255 - a) + 127) / 255);
            }
        }
    }
    return pix;
}

}  // namespace

Status write_image_pdf(const std::vector<Bitmap>& pages, const PdfBuildOptions& options,
                       const fs::path& out_path) {
    if (pages.empty()) return Status::error(Error::invalid_argument, "no pages to write");
    for (const Bitmap& b : pages)
        if (b.empty()) return Status::error(Error::invalid_argument, "a page has no pixels");

    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) return Status::error(Error::internal, "cannot create the PDF context");
    fz_document_writer* volatile writer = nullptr;
    fz_device* volatile dev = nullptr;
    Status result;
    const std::string path = path_to_utf8(out_path);

    fz_try(ctx) {
        writer = fz_new_document_writer(ctx, path.c_str(), "pdf", "compress");
        for (const Bitmap& bitmap : pages) {
            fz_pixmap* pix = to_pixmap(ctx, bitmap);
            fz_image* image = nullptr;
            fz_try(ctx) { image = fz_new_image_from_pixmap(ctx, pix, nullptr); }
            fz_always(ctx) { fz_drop_pixmap(ctx, pix); }
            fz_catch(ctx) { fz_rethrow(ctx); }

            float page_w = static_cast<float>(bitmap.width) * 72.0f / kSourceDpi;
            float page_h = static_cast<float>(bitmap.height) * 72.0f / kSourceDpi;
            float draw_x = 0, draw_y = 0;
            if (options.sizing == PageSizing::fit_page) {
                const float margin = std::max(0.0f, options.margin_mm) * kPointsPerMm;
                const float box_w = std::max(1.0f, options.page_width_mm * kPointsPerMm - margin * 2);
                const float box_h = std::max(1.0f, options.page_height_mm * kPointsPerMm - margin * 2);
                const float scale = std::min(box_w / page_w, box_h / page_h);
                page_w = options.page_width_mm * kPointsPerMm;
                page_h = options.page_height_mm * kPointsPerMm;
                const float dw = static_cast<float>(bitmap.width) * 72.0f / kSourceDpi * scale;
                const float dh = static_cast<float>(bitmap.height) * 72.0f / kSourceDpi * scale;
                draw_x = (page_w - dw) / 2.0f;
                draw_y = (page_h - dh) / 2.0f;
                dev = fz_begin_page(ctx, writer, fz_make_rect(0, 0, page_w, page_h));
                // MuPDF page space is top-down, same as the bitmap; the writer
                // flips it to PDF space itself.
                // MuPDF image space is the unit square, so the CTM is the
                // destination size in points.
                fz_matrix ctm = fz_concat(fz_scale(dw, dh), fz_translate(draw_x, draw_y));
                fz_fill_image(ctx, dev, image, ctm, 1.0f, fz_default_color_params);
            } else {
                dev = fz_begin_page(ctx, writer, fz_make_rect(0, 0, page_w, page_h));
                fz_matrix ctm = fz_concat(fz_scale(page_w, page_h), fz_translate(0, 0));
                fz_fill_image(ctx, dev, image, ctm, 1.0f, fz_default_color_params);
            }
            fz_end_page(ctx, writer);
            dev = nullptr;
            fz_drop_image(ctx, image);
        }
        fz_close_document_writer(ctx, writer);
        fz_drop_document_writer(ctx, writer);
        writer = nullptr;
    }
    fz_catch(ctx) {
        result = Status::error(Error::io, std::string("cannot write the PDF: ") + fz_caught_message(ctx));
    }
    if (dev) fz_drop_device(ctx, dev);
    if (writer) fz_drop_document_writer(ctx, writer);
    fz_drop_context(ctx);
    if (!result.ok()) {
        std::error_code ec;
        fs::remove(out_path, ec);
    }
    return result;
}

PdfImageWriter::~PdfImageWriter() { abandon(); }

Status PdfImageWriter::open(const PdfBuildOptions& options, const fs::path& out_path) {
    if (open_) return Status::error(Error::conflict, "the PDF writer is already open");
    if (out_path.empty()) return Status::error(Error::invalid_argument, "no output path");
    options_ = options;
    path_ = out_path;
    auto* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) return Status::error(Error::internal, "cannot create the PDF context");
    fz_document_writer* writer = nullptr;
    const std::string path = path_to_utf8(out_path);
    fz_try(ctx) { writer = fz_new_document_writer(ctx, path.c_str(), "pdf", "compress"); }
    fz_catch(ctx) {
        const std::string message = fz_caught_message(ctx);
        fz_drop_context(ctx);
        return Status::error(Error::io, "cannot write the PDF: " + message);
    }
    ctx_ = ctx;
    writer_ = writer;
    pages_ = 0;
    open_ = true;
    return {};
}

Status PdfImageWriter::add_page(const Bitmap& bitmap) {
    if (!open_ || !ctx_ || !writer_) return Status::error(Error::conflict, "the PDF writer is not open");
    if (bitmap.empty()) return Status::error(Error::invalid_argument, "a page has no pixels");
    fz_context* ctx = static_cast<fz_context*>(ctx_);
    fz_document_writer* writer = static_cast<fz_document_writer*>(writer_);
    Status result;
    fz_try(ctx) {
        fz_pixmap* pix = to_pixmap(ctx, bitmap);
        fz_image* image = nullptr;
        fz_try(ctx) { image = fz_new_image_from_pixmap(ctx, pix, nullptr); }
        fz_always(ctx) { fz_drop_pixmap(ctx, pix); }
        fz_catch(ctx) { fz_rethrow(ctx); }

        float page_w = static_cast<float>(bitmap.width) * 72.0f / kSourceDpi;
        float page_h = static_cast<float>(bitmap.height) * 72.0f / kSourceDpi;
        float draw_x = 0, draw_y = 0;
        if (options_.sizing == PageSizing::fit_page) {
            const float margin = std::max(0.0f, options_.margin_mm) * kPointsPerMm;
            const float box_w = std::max(1.0f, options_.page_width_mm * kPointsPerMm - margin * 2);
            const float box_h = std::max(1.0f, options_.page_height_mm * kPointsPerMm - margin * 2);
            const float scale = std::min(box_w / page_w, box_h / page_h);
            page_w = options_.page_width_mm * kPointsPerMm;
            page_h = options_.page_height_mm * kPointsPerMm;
            const float dw = static_cast<float>(bitmap.width) * 72.0f / kSourceDpi * scale;
            const float dh = static_cast<float>(bitmap.height) * 72.0f / kSourceDpi * scale;
            draw_x = (page_w - dw) / 2.0f;
            draw_y = (page_h - dh) / 2.0f;
            fz_device* dev = fz_begin_page(ctx, writer, fz_make_rect(0, 0, page_w, page_h));
            fz_try(ctx) {
                const fz_matrix ctm = fz_concat(fz_scale(dw, dh), fz_translate(draw_x, draw_y));
                fz_fill_image(ctx, dev, image, ctm, 1.0f, fz_default_color_params);
            }
            fz_always(ctx) {
                fz_end_page(ctx, writer);
                fz_drop_image(ctx, image);
            }
            fz_catch(ctx) { fz_rethrow(ctx); }
        } else {
            fz_device* dev = fz_begin_page(ctx, writer, fz_make_rect(0, 0, page_w, page_h));
            fz_try(ctx) {
                const fz_matrix ctm = fz_concat(fz_scale(page_w, page_h), fz_translate(0, 0));
                fz_fill_image(ctx, dev, image, ctm, 1.0f, fz_default_color_params);
            }
            fz_always(ctx) {
                fz_end_page(ctx, writer);
                fz_drop_image(ctx, image);
            }
            fz_catch(ctx) { fz_rethrow(ctx); }
        }
    }
    fz_catch(ctx) { result = Status::error(Error::io, std::string("cannot write a PDF page: ") + fz_caught_message(ctx)); }
    if (result.ok()) pages_++;
    return result;
}

Status PdfImageWriter::finish() {
    if (!open_) return Status::error(Error::conflict, "the PDF writer is not open");
    fz_context* ctx = static_cast<fz_context*>(ctx_);
    fz_document_writer* writer = static_cast<fz_document_writer*>(writer_);
    Status result;
    fz_try(ctx) { fz_close_document_writer(ctx, writer); }
    fz_catch(ctx) { result = Status::error(Error::io, std::string("cannot close the PDF: ") + fz_caught_message(ctx)); }
    close();
    if (!result.ok()) {
        std::error_code ec;
        fs::remove(path_, ec);
    }
    return result;
}

void PdfImageWriter::abandon() {
    if (!open_) return;
    close();
    std::error_code ec;
    fs::remove(path_, ec);
}

void PdfImageWriter::close() {
    if (ctx_) {
        fz_context* ctx = static_cast<fz_context*>(ctx_);
        if (writer_) fz_drop_document_writer(ctx, static_cast<fz_document_writer*>(writer_));
        fz_drop_context(ctx);
    }
    writer_ = nullptr;
    ctx_ = nullptr;
    open_ = false;
}

}  // namespace jocasta
