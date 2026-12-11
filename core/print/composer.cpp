#include "print/composer.h"

#include <mupdf/fitz.h>

#include "platform.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace fs = std::filesystem;

namespace jocasta {
namespace {

constexpr float kMmPerPoint = 25.4f / 72.0f;
constexpr float kPointsPerMm = 72.0f / 25.4f;

// Owns one MuPDF context and the opened sources for a single call.
struct Session {
    fz_context* ctx = nullptr;
    std::vector<fz_document*> docs;
    std::vector<int> page_counts;
    std::vector<std::vector<fz_rect>> bounds;   // per document, per page

    ~Session() { close(); }

    void close() {
        for (fz_document* d : docs) {
            if (d) fz_drop_document(ctx, d);
        }
        docs.clear();
        if (ctx) fz_drop_context(ctx);
        ctx = nullptr;
    }

    Status open(const std::vector<PrintSource>& sources) {
        ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
        if (!ctx) return Status::error(Error::internal, "cannot create the print context");
        fz_register_document_handlers(ctx);
        Status result;
        // Check every path before MuPDF sees it: an unopenable file otherwise
        // prints a warning to stderr even though the throw is caught.
        for (const auto& source : sources) {
            std::error_code ec;
            if (!fs::is_regular_file(source.path, ec))
                return Status::error(Error::not_found, "file is missing: " + source.path.string());
        }
        fz_try(ctx) {
            for (const auto& source : sources) {
                fz_document* doc = fz_open_document(ctx, source.path.string().c_str());
                docs.push_back(doc);
                int count = fz_count_pages(ctx, doc);
                if (count < 1) fz_throw(ctx, FZ_ERROR_FORMAT, "document has no pages");
                page_counts.push_back(count);
                std::vector<fz_rect> page_bounds;
                page_bounds.reserve(static_cast<size_t>(count));
                for (int i = 0; i < count; i++) {
                    fz_page* page = fz_load_page(ctx, doc, i);
                    page_bounds.push_back(fz_bound_page(ctx, page));
                    fz_drop_page(ctx, page);
                }
                bounds.push_back(std::move(page_bounds));
            }
        }
        fz_catch(ctx) {
            result = Status::error(Error::unsupported, std::string("cannot open for printing: ") +
                                                          fz_caught_message(ctx));
        }
        if (!result.ok()) close();
        return result;
    }
};

// Placement for one page in PDF points.
//
// fz_concat(a, b) applies a first, then b, so scale-then-translate lands the
// page origin at the planned corner. Translate-then-scale would multiply the
// origin by the scale and push scaled-up pages off the sheet.
fz_matrix page_transform_points(const PlacedPage& placed, const fz_rect& bounds) {
    float page_w = std::max(1.0f, bounds.x1 - bounds.x0);
    float page_h = std::max(1.0f, bounds.y1 - bounds.y0);
    float scale_x = (placed.width_mm * kPointsPerMm) / page_w;
    float scale_y = (placed.height_mm * kPointsPerMm) / page_h;
    float x = placed.x_mm * kPointsPerMm - bounds.x0 * scale_x;
    float y = placed.y_mm * kPointsPerMm - bounds.y0 * scale_y;
    return fz_concat(fz_scale(scale_x, scale_y), fz_translate(x, y));
}

// The cell a placed page belongs to, in PDF points. Fill, Actual and custom
// scales can grow a page past its cell; clipping keeps the overflow off the
// neighbouring pages. `plan_sheet` centres every page in its cell, so the cell
// is recovered from the page centre.
fz_rect page_cell_points(const PrintOptions& options, const SheetPlan& plan, const PlacedPage& placed) {
    const bool has_header = options.header_rule || !options.header.empty();
    const bool has_footer = options.page_numbers || !options.footer.empty();
    const float chrome_mm = 7.0f;
    const float top = options.margins.top_mm + (has_header ? chrome_mm : 0.0f);
    const float bottom = options.margins.bottom_mm + (has_footer ? chrome_mm : 0.0f);
    const float left = options.margins.left_mm;
    const float right = options.margins.right_mm;
    const float avail_w = std::max(1.0f, plan.width_mm - left - right);
    const float avail_h = std::max(1.0f, plan.height_mm - top - bottom);
    const float gap = (plan.columns > 1 || plan.rows > 1) ? 3.0f : 0.0f;
    float cell_w = (avail_w - gap * (plan.columns - 1)) / plan.columns;
    float cell_h = (avail_h - gap * (plan.rows - 1)) / plan.rows;
    if (cell_w <= 0) cell_w = 1.0f;
    if (cell_h <= 0) cell_h = 1.0f;
    const float stride_x = cell_w + gap;
    const float stride_y = cell_h + gap;
    const float center_x = placed.x_mm + placed.width_mm / 2.0f;
    const float center_y = placed.y_mm + placed.height_mm / 2.0f;
    int column = static_cast<int>(std::floor((center_x - left) / stride_x));
    int row = static_cast<int>(std::floor((center_y - top) / stride_y));
    column = std::clamp(column, 0, std::max(0, plan.columns - 1));
    row = std::clamp(row, 0, std::max(0, plan.rows - 1));
    const float x0 = (left + column * stride_x) * kPointsPerMm;
    const float y0 = (top + row * stride_y) * kPointsPerMm;
    return fz_make_rect(x0, y0, x0 + cell_w * kPointsPerMm, y0 + cell_h * kPointsPerMm);
}

void draw_text_line(fz_context* ctx, fz_device* dev, fz_font* font, const std::string& text, float x,
                    float y, float size, bool right_align) {
    if (text.empty()) return;
    fz_text* volatile t = nullptr;
    fz_try(ctx) {
        t = fz_new_text(ctx);
        // The PDF writer flips page space (1 0 0 -1 0 H cm), so a negative
        // glyph y scale cancels it and the line reads upright.
        fz_matrix trm = fz_make_matrix(size, 0, 0, -size, 0, 0);
        fz_show_string(ctx, t, font, trm, text.c_str(), 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
        fz_matrix place = fz_translate(x, y);
        if (right_align) {
            fz_rect b = fz_bound_text(ctx, t, nullptr, fz_identity);
            place = fz_translate(x - (b.x1 - b.x0), y);
        }
        const float color[3] = {0.15f, 0.15f, 0.15f};
        fz_fill_text(ctx, dev, t, place, fz_device_gray(ctx), color, 1.0f, fz_default_color_params);
    }
    fz_catch(ctx) { /* chrome is cosmetic: a bad glyph must not fail the print */ }
    if (t) fz_drop_text(ctx, t);
}

// Header/footer/page-number chrome shared by preview and PDF.
void draw_chrome(fz_context* ctx, fz_device* dev, fz_font* font, const PrintOptions& options,
                 const SheetPlan& plan, int sheet_index, int sheet_total, float scale) {
    const float mm = scale;   // points per mm
    const float size = 7.0f * mm;
    const float left = options.margins.left_mm * mm;
    const float right = plan.width_mm * mm - options.margins.right_mm * mm;
    // Both lines are measured from the sheet's top edge.
    const float header_y = (options.margins.top_mm + 4.0f) * mm;
    const float footer_y = (plan.height_mm - options.margins.bottom_mm - 1.0f) * mm;
    const std::string date = now_iso8601().substr(0, 10);

    if (options.header_rule || !options.header.empty()) {
        std::string text = options.header.empty() ? options.title : options.header;
        text = expand_chrome_text(text, options.title, sheet_index + 1, sheet_total, options.printer, date);
        draw_text_line(ctx, dev, font, text, left, header_y, size, false);
    }
    if (!options.footer.empty()) {
        std::string text = expand_chrome_text(options.footer, options.title, sheet_index + 1, sheet_total,
                                              options.printer, date);
        draw_text_line(ctx, dev, font, text, left, footer_y, size, false);
    }
    if (options.page_numbers) {
        std::string text = std::to_string(sheet_index + 1) + " / " + std::to_string(sheet_total);
        draw_text_line(ctx, dev, font, text, right, footer_y, size, true);
    }
}

}  // namespace

void to_grayscale(Bitmap& bitmap) {
    for (size_t i = 0; i + 3 < bitmap.pixels.size(); i += 4) {
        // Rec. 601 luma, matching most printer drivers closely enough.
        int luma = (bitmap.pixels[i] * 77 + bitmap.pixels[i + 1] * 150 + bitmap.pixels[i + 2] * 29) >> 8;
        bitmap.pixels[i] = bitmap.pixels[i + 1] = bitmap.pixels[i + 2] = static_cast<uint8_t>(luma);
    }
}

Result<std::vector<SourcePage>> collect_pages(const ComposeInput& input) {
    if (input.sources.empty()) return Status::error(Error::invalid_argument, "nothing to print");
    Session session;
    if (auto st = session.open(input.sources); !st) return st;
    std::vector<SourcePage> pages;
    for (size_t d = 0; d < input.sources.size(); d++) {
        int index = input.sources[d].document_index;
        for (int p = 0; p < session.page_counts[d]; p++) {
            const fz_rect& b = session.bounds[d][static_cast<size_t>(p)];
            SourcePage page;
            page.document_index = index;
            page.page = p;
            page.width_mm = (b.x1 - b.x0) * kMmPerPoint;
            page.height_mm = (b.y1 - b.y0) * kMmPerPoint;
            pages.push_back(page);
        }
    }
    if (pages.empty()) return Status::error(Error::invalid_argument, "the documents have no pages");
    return pages;
}

Result<Bitmap> render_sheet(const ComposeInput& input, const std::vector<SourcePage>& pages, int sheet_index,
                            int dpi) {
    // Preview comes from the same PDF the printer receives, so the two cannot
    // drift. The temporary file lives in the caller's chosen directory.
    if (dpi < 36) dpi = 36;
    if (dpi > 600) dpi = 600;
    const int total = sheet_count_for(input.options, static_cast<int>(pages.size()));
    if (sheet_index < 0 || sheet_index >= total)
        return Status::error(Error::invalid_argument, "sheet is outside the job");

    std::error_code ec;
    fs::path temp = fs::temp_directory_path(ec);
    if (ec) return Status::error(Error::io, "no temporary folder: " + ec.message());
    static std::atomic<unsigned> preview_counter{0};
    char name[96];
    std::snprintf(name, sizeof name, "jocasta-preview-%d-%d-%u.pdf", process_id(), sheet_index,
                  preview_counter.fetch_add(1, std::memory_order_relaxed));
    fs::path pdf_path = temp / name;
    if (auto st = write_pdf(input, pages, pdf_path); !st) return st;

    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) {
        fs::remove(pdf_path, ec);
        return Status::error(Error::internal, "cannot create the preview context");
    }
    fz_register_document_handlers(ctx);
    fz_pixmap* volatile pix = nullptr;
    fz_document* volatile doc = nullptr;
    Bitmap out;
    Status result;
    fz_try(ctx) {
        doc = fz_open_document(ctx, pdf_path.string().c_str());
        fz_page* page = fz_load_page(ctx, doc, sheet_index);
        fz_matrix ctm = fz_scale(dpi / 72.0f, dpi / 72.0f);
        pix = fz_new_pixmap_from_page(ctx, page, ctm, fz_device_rgb(ctx), 0);
        fz_drop_page(ctx, page);
        out.width = pix->w;
        out.height = pix->h;
        out.stride = out.width * 4;
        out.pixels.resize(static_cast<size_t>(out.stride) * out.height);
        for (int y = 0; y < out.height; y++) {
            const unsigned char* src = pix->samples + static_cast<size_t>(y) * pix->stride;
            uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * out.stride;
            int n = pix->n;
            for (int x = 0; x < out.width; x++) {
                dst[x * 4 + 0] = src[x * n + 0];
                dst[x * 4 + 1] = n >= 3 ? src[x * n + 1] : src[x * n + 0];
                dst[x * 4 + 2] = n >= 3 ? src[x * n + 2] : src[x * n + 0];
                dst[x * 4 + 3] = 255;
            }
        }
    }
    fz_catch(ctx) {
        result = Status::error(Error::unsupported,
                               std::string("cannot render the preview: ") + fz_caught_message(ctx));
    }
    if (pix) fz_drop_pixmap(ctx, pix);
    if (doc) fz_drop_document(ctx, doc);
    fz_drop_context(ctx);
    fs::remove(pdf_path, ec);
    if (!result.ok()) return result;
    if (input.options.grayscale) to_grayscale(out);
    return out;
}

Status write_pdf(const ComposeInput& input, const std::vector<SourcePage>& pages, const fs::path& out_path) {
    const int total = sheet_count_for(input.options, static_cast<int>(pages.size()));
    if (total <= 0) return Status::error(Error::invalid_argument, "nothing to print");
    Session session;
    if (auto st = session.open(input.sources); !st) return st;

    fz_document_writer* volatile writer = nullptr;
    fz_device* volatile dev = nullptr;
    fz_font* volatile font = nullptr;
    Status result;
    const std::string path = path_to_utf8(out_path);

    fz_try(session.ctx) {
        writer = fz_new_document_writer(session.ctx, path.c_str(), "pdf", "compress");
        font = fz_new_base14_font(session.ctx, "Helvetica");
        for (int sheet = 0; sheet < total; sheet++) {
            SheetPlan plan = plan_sheet(input.options, pages, sheet);
            fz_rect mediabox = fz_make_rect(0, 0, plan.width_mm * kPointsPerMm, plan.height_mm * kPointsPerMm);
            dev = fz_begin_page(session.ctx, writer, mediabox);
            for (const PlacedPage& placed : plan.pages) {
                int d = -1;
                for (size_t i = 0; i < input.sources.size(); i++) {
                    if (input.sources[i].document_index == placed.document_index) {
                        d = static_cast<int>(i);
                        break;
                    }
                }
                if (d < 0) continue;
                fz_page* page = fz_load_page(session.ctx, session.docs[static_cast<size_t>(d)], placed.page);
                const bool clipped = input.options.fit != FitMode::fit;
                if (clipped) {
                    const fz_rect cell = page_cell_points(input.options, plan, placed);
                    fz_path* clip = fz_new_path(session.ctx);
                    fz_moveto(session.ctx, clip, cell.x0, cell.y0);
                    fz_lineto(session.ctx, clip, cell.x1, cell.y0);
                    fz_lineto(session.ctx, clip, cell.x1, cell.y1);
                    fz_lineto(session.ctx, clip, cell.x0, cell.y1);
                    fz_closepath(session.ctx, clip);
                    fz_clip_path(session.ctx, dev, clip, 0, fz_identity, fz_infinite_rect);
                    fz_drop_path(session.ctx, clip);
                }
                fz_run_page(session.ctx, page, dev,
                            page_transform_points(
                                placed,
                                session.bounds[static_cast<size_t>(d)][static_cast<size_t>(placed.page)]),
                            nullptr);
                if (clipped) fz_pop_clip(session.ctx, dev);
                fz_drop_page(session.ctx, page);
            }
            draw_chrome(session.ctx, dev, font, input.options, plan, sheet, total, kPointsPerMm);
            fz_end_page(session.ctx, writer);
            dev = nullptr;
        }
        fz_close_document_writer(session.ctx, writer);
        fz_drop_document_writer(session.ctx, writer);
        writer = nullptr;
    }
    fz_catch(session.ctx) {
        result = Status::error(Error::io, std::string("cannot write the print PDF: ") + fz_caught_message(session.ctx));
    }
    if (dev) fz_drop_device(session.ctx, dev);
    if (font) fz_drop_font(session.ctx, font);
    if (writer) fz_drop_document_writer(session.ctx, writer);
    if (!result.ok()) {
        std::error_code ec;
        fs::remove(out_path, ec);
    }
    return result;
}

}  // namespace jocasta
