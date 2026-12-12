#include "jocasta_api.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "app/library.h"
#include "edit/recipe_store.h"
#include "i18n/locale.h"
#include "text/tag_norm.h"
#include "imaging/autopage.h"
#include "imaging/detect.h"
#include "imaging/load.h"
#include "imaging/process.h"
#include "ingest/mime_sniff.h"
#include "db/repo.h"
#include "platform.h"

using jocasta::Document;
using jocasta::Error;
using jocasta::Library;
using jocasta::Status;

struct jn_lib {
    Library lib;
    char error[256] = {0};
    char path[1024] = {0};
    char files_path[1024] = {0};
    // Keeps the last preview bitmap alive while the caller reads it.
    std::shared_ptr<const jocasta::Bitmap> preview;
};

struct jn_view {
    jn_lib* owner = nullptr;
    std::shared_ptr<jocasta::ViewHandle> handle;
    std::shared_ptr<const jocasta::Bitmap> last;
};

struct jn_result_page {
    std::vector<jn_hit> hits;
    int total = 0;
    bool total_capped = false;
};

namespace {

int code_for(Error e) {
    switch (e) {
        case Error::ok: return JN_OK;
        case Error::invalid_argument: return JN_ERR_INVALID;
        case Error::not_found: return JN_ERR_NOT_FOUND;
        case Error::already_exists: return JN_ERR_EXISTS;
        case Error::io: return JN_ERR_IO;
        case Error::database: return JN_ERR_DATABASE;
        case Error::unsupported: return JN_ERR_UNSUPPORTED;
        case Error::limit_exceeded: return JN_ERR_LIMIT;
        case Error::cancelled: return JN_ERR_CANCELLED;
        case Error::conflict: return JN_ERR_CONFLICT;
        case Error::internal: return JN_ERR_INTERNAL;
    }
    return JN_ERR_INTERNAL;
}

jn_status make_status(const Status& st) {
    jn_status out{};
    out.code = code_for(st.code);
    std::strncpy(out.msg, st.message.c_str(), sizeof(out.msg) - 1);
    return out;
}

jn_status ok_status() {
    jn_status out{};
    out.code = JN_OK;
    return out;
}

jn_status pending_status() {
    jn_status out{};
    out.code = JN_PENDING;
    return out;
}

void copy_str(char* dst, size_t cap, std::string_view src) {
    if (!dst || cap == 0) return;
    size_t n = std::min(cap - 1, src.size());
    while (n > 0 && n < src.size() && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) --n;
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string join_tags(const std::vector<std::string>& tags) {
    std::string out;
    for (size_t i = 0; i < tags.size(); i++) {
        if (i) out += ", ";
        out += tags[i];
    }
    return out;
}

}  // namespace

extern "C" {

const char* jn_version(void) {
#ifdef JOCASTA_VERSION
    return JOCASTA_VERSION;
#else
    return "0.1.0";
#endif
}

jn_status jn_open(const char* root, jn_lib** out) {
    if (!root || !out) return make_status(Status::error(Error::invalid_argument, "root and out are required"));
    auto lib = std::make_unique<jn_lib>();
    auto st = lib->lib.open(root);
    if (!st) return make_status(st);
    *out = lib.release();
    return ok_status();
}

void jn_close(jn_lib* lib) { delete lib; }

namespace {

jocasta::PrintOptions to_options(const jn_print_options& in) {
    jocasta::PrintOptions out;
    out.printer = in.printer;
    out.copies = in.copies > 0 ? in.copies : 1;
    out.sheet_range = in.sheet_range;
    switch (in.paper) {
        case JN_PAPER_A3: out.paper = jocasta::paper_from_kind(jocasta::PaperKind::a3); break;
        case JN_PAPER_A5: out.paper = jocasta::paper_from_kind(jocasta::PaperKind::a5); break;
        case JN_PAPER_LETTER: out.paper = jocasta::paper_from_kind(jocasta::PaperKind::letter); break;
        case JN_PAPER_LEGAL: out.paper = jocasta::paper_from_kind(jocasta::PaperKind::legal); break;
        case JN_PAPER_CUSTOM:
            out.paper.kind = jocasta::PaperKind::custom;
            out.paper.width_mm = in.paper_width_mm > 0 ? in.paper_width_mm : 210.0f;
            out.paper.height_mm = in.paper_height_mm > 0 ? in.paper_height_mm : 297.0f;
            break;
        default: out.paper = jocasta::paper_from_kind(jocasta::PaperKind::a4); break;
    }
    out.landscape = in.landscape != 0;
    switch (in.fit) {
        case JN_FIT_FILL: out.fit = jocasta::FitMode::fill; break;
        case JN_FIT_ACTUAL: out.fit = jocasta::FitMode::actual; break;
        case JN_FIT_SCALE: out.fit = jocasta::FitMode::custom; break;
        default: out.fit = jocasta::FitMode::fit; break;
    }
    out.scale_percent = in.scale_percent > 0 ? in.scale_percent : 100;
    out.margins.left_mm = in.margin_left_mm;
    out.margins.top_mm = in.margin_top_mm;
    out.margins.right_mm = in.margin_right_mm;
    out.margins.bottom_mm = in.margin_bottom_mm;
    out.grayscale = in.grayscale != 0;
    switch (in.duplex) {
        case JN_DUPLEX_LONG_EDGE: out.duplex = jocasta::DuplexMode::long_edge; break;
        case JN_DUPLEX_SHORT_EDGE: out.duplex = jocasta::DuplexMode::short_edge; break;
        default: out.duplex = jocasta::DuplexMode::simplex; break;
    }
    out.pages_per_sheet = in.pages_per_sheet > 0 ? in.pages_per_sheet : 1;
    out.page_numbers = in.page_numbers != 0;
    out.header = in.header;
    out.footer = in.footer;
    out.header_rule = in.header_rule != 0;
    out.title = in.title;
    return out;
}

}  // namespace

void jn_print_defaults(jn_print_options* out) {
    if (!out) return;
    std::memset(out, 0, sizeof *out);
    out->paper = JN_PAPER_A4;
    out->paper_width_mm = 210.0f;
    out->paper_height_mm = 297.0f;
    out->copies = 1;
    out->fit = JN_FIT_PAGE;
    out->scale_percent = 100;
    out->margin_left_mm = out->margin_top_mm = out->margin_right_mm = out->margin_bottom_mm = 10.0f;
    out->pages_per_sheet = 1;
    out->duplex = JN_DUPLEX_SIMPLEX;
    out->header_rule = 1;
}

jn_status jn_printers(jn_lib* lib, jn_printer* out, int cap, int* count) {
    if (!lib || !count || (cap > 0 && !out))
        return make_status(Status::error(Error::invalid_argument, "bad printer request"));
    *count = 0;
    auto printers = lib->lib.printers();
    if (!printers) return make_status(printers.status());
    int n = 0;
    for (const auto& p : *printers) {
        if (n >= cap) break;
        jn_printer& dst = out[n++];
        std::memset(&dst, 0, sizeof dst);
        std::strncpy(dst.name, p.name.c_str(), sizeof dst.name - 1);
        std::strncpy(dst.state, p.state_text.c_str(), sizeof dst.state - 1);
        std::strncpy(dst.location, p.location.c_str(), sizeof dst.location - 1);
        dst.accepting = p.accepting ? 1 : 0;
        dst.is_default = p.default_printer ? 1 : 0;
    }
    *count = n;
    return ok_status();
}

jn_status jn_print_preview(jn_lib* lib, const jn_id* documents, int count, const jn_print_options* options,
                           int sheet, int dpi, uint64_t* generation) {
    if (!lib || !documents || count <= 0 || !options || !generation)
        return make_status(Status::error(Error::invalid_argument, "bad print preview request"));
    std::vector<int64_t> ids(documents, documents + count);
    uint64_t gen = lib->lib.print_preview(ids, to_options(*options), sheet, dpi > 0 ? dpi : 96);
    if (!gen) return make_status(Status::error(Error::conflict, "the library is not open"));
    *generation = gen;
    return pending_status();
}

jn_status jn_print_preview_page(jn_lib* lib, uint64_t generation, jn_bitmap* out) {
    if (!lib || !out) return make_status(Status::error(Error::invalid_argument, "no preview request"));
    std::shared_ptr<const jocasta::Bitmap> bitmap;
    if (!lib->lib.print_preview_result(generation, bitmap)) return pending_status();
    lib->preview = bitmap;
    out->pixels = bitmap->pixels.data();
    out->width = bitmap->width;
    out->height = bitmap->height;
    out->stride = bitmap->stride;
    return ok_status();
}

jn_status jn_print_start(jn_lib* lib, const jn_id* documents, int count, const jn_print_options* options,
                         uint64_t* generation) {
    if (!lib || !documents || count <= 0 || !options || !generation)
        return make_status(Status::error(Error::invalid_argument, "bad print request"));
    std::vector<int64_t> ids(documents, documents + count);
    uint64_t gen = lib->lib.print_start(ids, to_options(*options));
    if (!gen) return make_status(Status::error(Error::conflict, "the library is not open"));
    *generation = gen;
    return ok_status();
}

jn_status jn_print_export(jn_lib* lib, const jn_id* documents, int count, const jn_print_options* options,
                          const char* path) {
    if (!lib || !documents || count <= 0 || !options || !path || !path[0])
        return make_status(Status::error(Error::invalid_argument, "bad export request"));
    std::vector<int64_t> ids(documents, documents + count);
    return make_status(lib->lib.print_export(ids, to_options(*options), path));
}

namespace {

constexpr int kMaxScanPages = 4096;
constexpr int kMaxScanTags = 256;
constexpr size_t kMaxScanTitle = 4096;
constexpr size_t kMaxScanTag = 1024;

Status validate_rotation(int rotation) {
    switch (rotation) {
        case 0:
        case 90:
        case 180:
        case 270: return Status::success();
    }
    return Status::error(Error::invalid_argument, "rotation must be 0, 90, 180 or 270");
}

// A rectangle is either completely unset or a finite, normalized box.
Status validate_rect(const float (&r)[4], const char* name) {
    if (r[0] == 0.0f && r[1] == 0.0f && r[2] == 0.0f && r[3] == 0.0f) return Status::success();
    for (float value : r)
        if (!std::isfinite(value))
            return Status::error(Error::invalid_argument, std::string(name) + " must be finite");
    if (r[0] < 0.0f || r[1] < 0.0f || r[2] > 1.0f || r[3] > 1.0f)
        return Status::error(Error::invalid_argument, std::string(name) + " must stay within 0..1");
    if (!(r[2] > r[0]) || !(r[3] > r[1]))
        return Status::error(Error::invalid_argument, std::string(name) + " needs x1 > x0 and y1 > y0");
    return Status::success();
}

Status validate_ops(const jn_image_ops& in) {
    if (auto st = validate_rotation(in.rotation); !st) return st;
    if (!std::isfinite(in.strength))
        return Status::error(Error::invalid_argument, "strength must be finite");
    if (!std::isfinite(in.enhance_strength) || in.enhance_strength < 0.0f || in.enhance_strength > 1.0f)
        return Status::error(Error::invalid_argument, "enhance_strength must be within 0..1");
    if (!std::isfinite(in.brightness) || in.brightness < -1.0f || in.brightness > 1.0f)
        return Status::error(Error::invalid_argument, "brightness must be within -1..1");
    const float quad[8] = {in.quad_x0, in.quad_y0, in.quad_x1, in.quad_y1,
                           in.quad_x2, in.quad_y2, in.quad_x3, in.quad_y3};
    bool quad_set = false;
    for (float value : quad) {
        if (!std::isfinite(value))
            return Status::error(Error::invalid_argument, "the page corners must be finite");
        if (value < 0.0f || value > 1.0f)
            return Status::error(Error::invalid_argument, "the page corners must stay within 0..1");
        if (value != 0.0f) quad_set = true;
    }
    // A quad with no area would warp from a line; the shoelace test rejects it.
    if (quad_set) {
        double area = 0;
        for (int i = 0; i < 4; i++) {
            const int j = (i + 1) % 4;
            area += static_cast<double>(quad[i * 2]) * quad[j * 2 + 1] -
                    static_cast<double>(quad[j * 2]) * quad[i * 2 + 1];
        }
        if (std::abs(area) < 1e-4)
            return Status::error(Error::invalid_argument, "the page corners enclose no area");
        // Folded corners pass the area test but warp the page inside out (F5).
        double sign = 0;
        for (int i = 0; i < 4; i++) {
            const int j = (i + 1) % 4, k = (i + 2) % 4;
            const double cross = (quad[j * 2] - quad[i * 2]) * (quad[k * 2 + 1] - quad[j * 2 + 1]) -
                                 (quad[j * 2 + 1] - quad[i * 2 + 1]) * (quad[k * 2] - quad[j * 2]);
            if (std::abs(cross) < 1e-6) continue;
            const double turn = cross > 0 ? 1.0 : -1.0;
            if (sign == 0) sign = turn;
            else if (turn != sign)
                return Status::error(Error::invalid_argument, "the page corners cross each other");
        }
    }
    const float region[4] = {in.region_x0, in.region_y0, in.region_x1, in.region_y1};
    if (auto st = validate_rect(region, "region"); !st) return st;
    const float crop[4] = {in.crop_x0, in.crop_y0, in.crop_x1, in.crop_y1};
    if (auto st = validate_rect(crop, "crop"); !st) return st;
    if (in.redact_count < 0 || in.redact_count > 16)
        return Status::error(Error::invalid_argument, "redact_count must be within 0..16");
    for (int i = 0; i < in.redact_count; i++) {
        const float box[4] = {in.redact_x0[i], in.redact_y0[i], in.redact_x1[i], in.redact_y1[i]};
        if (auto st = validate_rect(box, "redaction"); !st) return st;
    }
    return {};
}

jocasta::OutputMode to_output_mode(int mode) {
    switch (mode) {
        case JN_MODE_ENHANCED: return jocasta::OutputMode::enhanced;
        case JN_MODE_GRAY: return jocasta::OutputMode::gray;
        case JN_MODE_BW: return jocasta::OutputMode::black_white;
        case JN_MODE_INK_SAVER: return jocasta::OutputMode::ink_saver;
        case JN_MODE_MAGIC_COLOR: return jocasta::OutputMode::magic_color;
        case JN_MODE_LIGHTEN: return jocasta::OutputMode::lighten;
        default: return jocasta::OutputMode::color;
    }
}

jocasta::ImageOps to_image_ops(const jn_image_ops& in) {
    jocasta::ImageOps ops;
    ops.rotation = in.rotation;
    ops.autocrop = in.autocrop != 0;
    ops.enhance = in.enhance != 0;
    ops.clear_shadow = in.clear_shadow != 0;
    // 0 keeps the documented default; the rest is clamped to the valid range.
    const float strength = std::clamp(in.strength, 0.0f, 1.0f);
    ops.strength = strength > 0.0f ? strength : 0.6f;
    ops.region_x0 = in.region_x0;
    ops.region_y0 = in.region_y0;
    ops.region_x1 = in.region_x1;
    ops.region_y1 = in.region_y1;
    ops.crop_x0 = in.crop_x0;
    ops.crop_y0 = in.crop_y0;
    ops.crop_x1 = in.crop_x1;
    ops.crop_y1 = in.crop_y1;
    ops.quad[0] = in.quad_x0;
    ops.quad[1] = in.quad_y0;
    ops.quad[2] = in.quad_x1;
    ops.quad[3] = in.quad_y1;
    ops.quad[4] = in.quad_x2;
    ops.quad[5] = in.quad_y2;
    ops.quad[6] = in.quad_x3;
    ops.quad[7] = in.quad_y3;
    ops.enhance_strength = in.enhance_strength;
    ops.brightness = in.brightness;
    ops.output_mode = to_output_mode(in.output_mode);
    // Auto page measures the sign of the text angle; the ops field is the
    // clockwise correction a caller applies.
    if (std::isfinite(in.deskew_degrees)) ops.deskew_degrees = std::clamp(in.deskew_degrees, -15.0f, 15.0f);
    ops.contrast = std::clamp(in.contrast, -1.0f, 1.0f);
    ops.gamma = in.gamma > 0.0f ? std::clamp(in.gamma, 0.2f, 5.0f) : 1.0f;
    ops.sharpen = std::clamp(in.sharpen, 0.0f, 1.0f);
    ops.denoise = std::clamp(in.denoise, 0.0f, 1.0f);
    ops.show_through = std::clamp(in.show_through, 0.0f, 1.0f);
    ops.auto_white_balance = in.auto_white_balance != 0;
    ops.white_balance_r = std::clamp(in.white_balance_r, -1.0f, 1.0f);
    ops.white_balance_g = std::clamp(in.white_balance_g, -1.0f, 1.0f);
    ops.white_balance_b = std::clamp(in.white_balance_b, -1.0f, 1.0f);
    ops.flip_horizontal = in.flip_horizontal != 0;
    ops.flip_vertical = in.flip_vertical != 0;
    ops.redact_count = std::clamp(in.redact_count, 0, 16);
    for (int i = 0; i < ops.redact_count; i++) {
        ops.redact[i][0] = in.redact_x0[i];
        ops.redact[i][1] = in.redact_y0[i];
        ops.redact[i][2] = in.redact_x1[i];
        ops.redact[i][3] = in.redact_y1[i];
    }
    return ops;
}

}  // namespace

jn_status jn_scan_to_pdf_ex(jn_lib* lib, const jn_scan_page* pages, int count, const jn_pdf_options* options,
                            const char* title, jn_id category_id, const char* const* tags, int tag_count,
                            uint64_t* generation, int pdfs_per_page) {
    if (generation) *generation = 0;
    try {
        if (!lib || !pages || count <= 0 || !generation)
            return make_status(Status::error(Error::invalid_argument, "bad scan request"));
        if (count > kMaxScanPages)
            return make_status(Status::error(Error::invalid_argument, "a scan holds at most 4096 pages"));
        if (tag_count < 0 || tag_count > kMaxScanTags)
            return make_status(Status::error(Error::invalid_argument, "tag_count must be 0..256"));
        if (tag_count > 0 && !tags)
            return make_status(Status::error(Error::invalid_argument, "tags is null"));
        if (title && ::strnlen(title, kMaxScanTitle) == kMaxScanTitle)
            return make_status(Status::error(Error::invalid_argument, "title must be at most 4095 bytes"));
        for (int i = 0; i < tag_count; i++)
            if (tags[i] && ::strnlen(tags[i], kMaxScanTag) == kMaxScanTag)
                return make_status(
                    Status::error(Error::invalid_argument, "a tag must be at most 1023 bytes"));

        Library::ScanRequest request;
        request.pages.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; i++) {
            const size_t path_len = ::strnlen(pages[i].path, sizeof pages[i].path);
            if (path_len == sizeof pages[i].path)
                return make_status(Status::error(Error::invalid_argument, "a page path is not NUL-terminated"));
            if (path_len == 0)
                return make_status(Status::error(Error::invalid_argument, "a page has no image path"));
            if (auto st = validate_ops(pages[i].ops); !st) return make_status(st);
            Library::ScanPage page;
            page.path = std::string(pages[i].path, path_len);
            page.ops = to_image_ops(pages[i].ops);
            request.pages.push_back(std::move(page));
        }
        if (options) {
            request.build.sizing = options->sizing == JN_PAGE_IMAGE ? jocasta::PageSizing::image_size
                                                                   : jocasta::PageSizing::fit_page;
            request.build.page_width_mm = options->page_width_mm > 0 ? options->page_width_mm : 210.0f;
            request.build.page_height_mm = options->page_height_mm > 0 ? options->page_height_mm : 297.0f;
            request.build.margin_mm = options->margin_mm > 0 ? options->margin_mm : 10.0f;
        }
        request.pdfs_per_page = pdfs_per_page != 0;
        if (title) request.title = title;
        request.category_id = category_id;
        for (int i = 0; i < tag_count; i++)
            if (tags[i] && tags[i][0]) request.tags.emplace_back(tags[i]);
        uint64_t gen = lib->lib.scan_to_pdf(std::move(request));
        if (!gen) return make_status(Status::error(Error::conflict, "the library is not open"));
        *generation = gen;
        return ok_status();
    } catch (const std::exception& e) {
        return make_status(Status::error(Error::internal, std::string("scan request failed: ") + e.what()));
    } catch (...) {
        return make_status(Status::error(Error::internal, "scan request failed"));
    }
}

jn_status jn_scan_to_pdf(jn_lib* lib, const jn_scan_page* pages, int count, const jn_pdf_options* options,
                         const char* title, jn_id category_id, const char* const* tags, int tag_count,
                         uint64_t* generation) {
    return jn_scan_to_pdf_ex(lib, pages, count, options, title, category_id, tags, tag_count, generation, 0);
}

jn_status jn_edit_preview(jn_lib* lib, const jn_scan_page* page, int max_side, uint64_t* generation) {
    if (generation) *generation = 0;
    if (!lib || !page || !page->path[0] || !generation)
        return make_status(Status::error(Error::invalid_argument, "bad preview request"));
    if (auto st = validate_ops(page->ops); !st) return make_status(st);
    const uint64_t gen = lib->lib.request_preview(page->path, page->path, to_image_ops(page->ops), max_side);
    if (!gen) return make_status(Status::error(Error::conflict, "the preview could not be queued"));
    *generation = gen;
    return ok_status();
}

jn_status jn_edit_preview_poll(jn_lib* lib, uint64_t generation, jn_bitmap* out) {
    if (!lib || !out || !generation)
        return make_status(Status::error(Error::invalid_argument, "bad preview request"));
    std::shared_ptr<const jocasta::Bitmap> bitmap;
    const int state = lib->lib.poll_preview(generation, &bitmap);
    if (state == 1) return pending_status();
    if (state == 2) return make_status(Status::error(Error::io, "the preview could not be built"));
    lib->preview = std::move(bitmap);
    out->pixels = lib->preview->pixels.data();
    out->width = lib->preview->width;
    out->height = lib->preview->height;
    out->stride = lib->preview->stride;
    return ok_status();
}

jn_status jn_scan_preview(jn_lib* lib, const jn_scan_page* page, int max_side, jn_bitmap* out) {
    try {
        if (!lib || !page || !page->path[0] || !out)
            return make_status(Status::error(Error::invalid_argument, "bad preview request"));
        if (auto st = validate_ops(page->ops); !st) return make_status(st);
        auto bitmap = jocasta::load_image_rgba(page->path, lib->lib.config().limits.max_image_megapixels);
        if (!bitmap) return make_status(bitmap.status());
        // Shrink before processing: the filter passes are the expensive part,
        // and a preview only needs `max_side` pixels. Normalized rects and
        // corners are scale-invariant, so the result matches the saved file.
        if (max_side > 0 && (bitmap->width > max_side || bitmap->height > max_side)) {
            const float scale = static_cast<float>(max_side) /
                                static_cast<float>(std::max(bitmap->width, bitmap->height));
            *bitmap = jocasta::resize_rgba(*bitmap, static_cast<int>(bitmap->width * scale),
                                           static_cast<int>(bitmap->height * scale));
        }
        if (auto st = jocasta::process_image(*bitmap, to_image_ops(page->ops)); !st) return make_status(st);
        lib->preview = std::make_shared<const jocasta::Bitmap>(std::move(*bitmap));
        out->pixels = lib->preview->pixels.data();
        out->width = lib->preview->width;
        out->height = lib->preview->height;
        out->stride = lib->preview->stride;
        return ok_status();
    } catch (const std::exception& e) {
        return make_status(Status::error(Error::internal, std::string("preview failed: ") + e.what()));
    } catch (...) {
        return make_status(Status::error(Error::internal, "preview failed"));
    }
}

jn_status jn_auto_page(jn_lib* lib, const char* path, jn_page_quad* out) {
    if (!lib || !path || !*path || !out)
        return make_status(Status::error(Error::invalid_argument, "bad auto page request"));
    try {
        auto bitmap = jocasta::load_image_rgba(path, lib->lib.config().limits.max_image_megapixels);
        if (!bitmap) return make_status(bitmap.status());
        const jocasta::AutoPageResult result = jocasta::detect_page(*bitmap);
        std::memset(out, 0, sizeof *out);
        std::copy(result.quad.corners, result.quad.corners + 8, out->corners);
        out->confidence = result.quad.confidence;
        out->deskew_degrees = result.deskew_degrees;
        out->found = result.found ? 1 : 0;
        out->needs_review = result.needs_review ? 1 : 0;
        out->filled_frame = result.filled_frame ? 1 : 0;
        copy_str(out->source, sizeof out->source, result.quad.source);
        return ok_status();
    } catch (const std::exception& e) {
        return make_status(Status::error(Error::internal, std::string("auto page failed: ") + e.what()));
    } catch (...) {
        return make_status(Status::error(Error::internal, "auto page failed"));
    }
}

jn_status jn_detect_regions(jn_lib* lib, const jn_scan_page* page, float sensitivity,
                            jn_rect* out, int cap, int* count) {
    if (count) *count = 0;
    try {
        if (!lib || !page || !page->path[0] || !out || cap <= 0 || !count)
            return make_status(Status::error(Error::invalid_argument, "bad detect request"));
        if (!std::isfinite(sensitivity))
            return make_status(Status::error(Error::invalid_argument, "sensitivity must be finite"));
        if (auto st = validate_rotation(page->ops.rotation); !st) return make_status(st);
        // Blocking: full decode, rotate and scan on the calling thread. Boxes
        // must match what the wizard shows, so rotate first and measure there.
        auto bitmap = jocasta::load_image_rgba(page->path, lib->lib.config().limits.max_image_megapixels);
        if (!bitmap) return make_status(bitmap.status());
        // Detection only needs a small image. Downscale before rotating so a
        // large phone photo does not allocate a second full-resolution copy.
        const int longest = std::max(bitmap->width, bitmap->height);
        if (longest > 320) {
            const float scale = 320.0f / static_cast<float>(longest);
            *bitmap = jocasta::resize_rgba(*bitmap, std::max(1, static_cast<int>(std::lround(bitmap->width * scale))),
                                           std::max(1, static_cast<int>(std::lround(bitmap->height * scale))));
        }
        if (auto st = jocasta::rotate_image(*bitmap, page->ops.rotation); !st) return make_status(st);
        auto regions = jocasta::detect_regions(
            *bitmap, {.sensitivity = std::clamp(sensitivity, 0.0f, 1.0f), .min_area = 0.02f});
        *count = static_cast<int>(std::min<size_t>(regions.size(), static_cast<size_t>(cap)));
        for (int i = 0; i < *count; i++) {
            out[i].x = regions[static_cast<size_t>(i)].x0;
            out[i].y = regions[static_cast<size_t>(i)].y0;
            out[i].width = regions[static_cast<size_t>(i)].width();
            out[i].height = regions[static_cast<size_t>(i)].height();
        }
        return ok_status();
    } catch (const std::exception& e) {
        return make_status(Status::error(Error::internal, std::string("detect failed: ") + e.what()));
    } catch (...) {
        return make_status(Status::error(Error::internal, "detect failed"));
    }
}

jn_status jn_save_image_edit(jn_lib* lib, jn_id id, const jn_image_ops* ops, uint64_t* generation) {
    if (generation) *generation = 0;
    if (!lib || !ops || !generation)
        return make_status(Status::error(Error::invalid_argument, "bad image edit request"));
    if (auto st = validate_ops(*ops); !st) return make_status(st);
    auto doc = lib->lib.document(id);
    if (!doc) return make_status(doc.status());
    if (!jocasta::mime_is_image(doc->mime))
        return make_status(Status::error(Error::unsupported, "only images can be edited"));
    uint64_t gen = lib->lib.save_image_edit(id, to_image_ops(*ops));
    if (!gen) return make_status(Status::error(Error::conflict, "the image could not be edited"));
    *generation = gen;
    return ok_status();
}

jn_status jn_get_edit(jn_lib* lib, jn_id id, char* json, int cap, int* revision) {
    if (revision) *revision = 0;
    if (json && cap > 0) json[0] = '\0';
    if (!lib || id <= 0 || (json && cap <= 0))
        return make_status(Status::error(Error::invalid_argument, "bad edit request"));
    int64_t rev = 0;
    auto recipe = lib->lib.edit_recipe(id, &rev);
    if (!recipe) return make_status(recipe.status());
    if (revision) *revision = static_cast<int>(rev);
    if (json && cap > 0) copy_str(json, static_cast<size_t>(cap), *recipe);
    return ok_status();
}

jn_status jn_apply_edit(jn_lib* lib, jn_id id, const char* recipe_json, uint64_t* generation) {
    if (generation) *generation = 0;
    if (!lib || id <= 0 || !recipe_json || !generation)
        return make_status(Status::error(Error::invalid_argument, "bad edit request"));
    auto recipe = jocasta::recipe_from_json(recipe_json);
    if (!recipe) return make_status(recipe.status());
    auto doc = lib->lib.document(id);
    if (!doc) return make_status(doc.status());
    if (!jocasta::mime_is_image(doc->mime))
        return make_status(Status::error(Error::unsupported, "only images can be edited in place"));
    uint64_t gen = lib->lib.apply_edit(id, std::move(*recipe));
    if (!gen) return make_status(Status::error(Error::conflict, "the edit could not be queued"));
    *generation = gen;
    return ok_status();
}

jn_status jn_apply_image_ops(jn_lib* lib, jn_id id, const jn_image_ops* ops, uint64_t* generation) {
    if (generation) *generation = 0;
    if (!lib || !ops || !generation)
        return make_status(Status::error(Error::invalid_argument, "bad image edit request"));
    if (auto st = validate_ops(*ops); !st) return make_status(st);
    auto doc = lib->lib.document(id);
    if (!doc) return make_status(doc.status());
    if (!jocasta::mime_is_image(doc->mime))
        return make_status(Status::error(Error::unsupported, "only images can be edited in place"));
    const std::string json = jocasta::recipe_to_json(jocasta::recipe_from_image_ops(to_image_ops(*ops)));
    auto recipe = jocasta::recipe_from_json(json);
    if (!recipe) return make_status(recipe.status());
    uint64_t gen = lib->lib.apply_edit(id, std::move(*recipe));
    if (!gen) return make_status(Status::error(Error::conflict, "the edit could not be queued"));
    *generation = gen;
    return ok_status();
}

jn_status jn_revert_edit(jn_lib* lib, jn_id id, uint64_t* generation) {
    if (generation) *generation = 0;
    if (!lib || id <= 0 || !generation)
        return make_status(Status::error(Error::invalid_argument, "bad edit request"));
    auto doc = lib->lib.document(id);
    if (!doc) return make_status(doc.status());
    uint64_t gen = lib->lib.revert_edit(id);
    if (!gen) return make_status(Status::error(Error::conflict, "the revert could not be queued"));
    *generation = gen;
    return ok_status();
}

jn_status jn_current_path(jn_lib* lib, jn_id id, char* out, int cap) {
    if (!lib || id <= 0 || !out || cap <= 0)
        return make_status(Status::error(Error::invalid_argument, "bad path request"));
    const auto path = lib->lib.current_path(id);
    if (path.empty()) return make_status(Status::error(Error::not_found, "document not found"));
    copy_str(out, static_cast<size_t>(cap), jocasta::path_to_utf8(path));
    return ok_status();
}

jn_status jn_export_original(jn_lib* lib, jn_id id, const char* path) {
    if (!lib || id <= 0 || !path || !*path)
        return make_status(Status::error(Error::invalid_argument, "bad export request"));
    return make_status(lib->lib.export_original(id, std::filesystem::path(path)));
}

const char* jn_last_error(jn_lib* lib) {
    if (!lib) return "no library";
    copy_str(lib->error, sizeof(lib->error), lib->lib.last_error());
    return lib->error;
}

int jn_pending_jobs(jn_lib* lib) { return lib ? lib->lib.pending_jobs() : 0; }

uint64_t jn_free_disk_bytes(jn_lib* lib) { return lib ? lib->lib.free_disk_bytes() : 0; }

jn_status jn_get_config(jn_lib* lib, jn_config* out) {
    if (!lib || !out) return make_status(Status::error(Error::invalid_argument, "bad config request"));
    auto c = lib->lib.config();
    std::memset(out, 0, sizeof *out);
    out->move_on_import = c.import_mode == "move";
    out->thumbnail_size = c.thumbnail_size;
    out->cache_mb = c.cache_mb;
    out->trash_days = c.trash_retention_days;
    out->max_file_mb = c.max_file_mb;
    out->workers = c.workers;
    copy_str(out->files_dir, sizeof out->files_dir, c.files_dir);
    return ok_status();
}

jn_status jn_save_config(jn_lib* lib, const jn_config* config) {
    if (!lib || !config) return make_status(Status::error(Error::invalid_argument, "bad config"));
    auto c = lib->lib.config();
    c.import_mode = config->move_on_import ? "move" : "copy";
    c.thumbnail_size = config->thumbnail_size;
    c.cache_mb = config->cache_mb;
    c.trash_retention_days = config->trash_days;
    c.max_file_mb = config->max_file_mb;
    c.workers = config->workers;
    c.files_dir = config->files_dir;
    return make_status(lib->lib.save_config(c));
}

const char* jn_library_root(jn_lib* lib) {
    if (!lib) return "";
    std::strncpy(lib->path, lib->lib.root().string().c_str(), sizeof(lib->path) - 1);
    lib->path[sizeof(lib->path) - 1] = '\0';
    return lib->path;
}

const char* jn_files_root(jn_lib* lib) {
    if (!lib) return "";
    std::strncpy(lib->files_path, lib->lib.files_root().string().c_str(), sizeof(lib->files_path) - 1);
    lib->files_path[sizeof(lib->files_path) - 1] = '\0';
    return lib->files_path;
}

jn_status jn_switch_library(jn_lib* lib, const char* root) {
    if (!lib || !root || !root[0])
        return make_status(Status::error(Error::invalid_argument, "a library folder is required"));
    const std::filesystem::path previous = lib->lib.root();
    const bool was_open = lib->lib.is_open();
    lib->lib.close();
    Status opened = lib->lib.open(root);
    if (opened) return make_status(opened);

    // A failed switch must not leave the handle unusable: reopen the previous
    // library and report the error for the requested root.
    if (was_open && !previous.empty()) {
        if (!lib->lib.open(previous)) lib->lib.close();
    } else {
        lib->lib.close();
    }
    return make_status(opened);
}

jn_status jn_poll_events(jn_lib* lib, jn_event* events, int cap, int* count) {
    if (!lib || !events || cap < 0 || !count)
        return make_status(Status::error(Error::invalid_argument, "bad event buffer"));
    *count = 0;
    jocasta::Event event;
    while (*count < cap && lib->lib.events().pop(event)) {
        jn_event& e = events[*count];
        std::memset(&e, 0, sizeof e);
        e.type = static_cast<int>(event.type);
        e.document_id = event.document_id;
        e.generation = event.generation;
        e.current = event.current;
        e.total = event.total;
        e.code = event.code;
        copy_str(e.message, sizeof e.message, event.message);
        (*count)++;
    }
    return ok_status();
}

jn_status jn_import_paths(jn_lib* lib, const char* const* paths, int count, int move_mode,
                          uint64_t* batch_out) {
    if (!lib || !paths || count <= 0)
        return make_status(Status::error(Error::invalid_argument, "no paths to import"));
    std::vector<std::string> list;
    list.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; i++)
        if (paths[i]) list.emplace_back(paths[i]);
    uint64_t gen = lib->lib.import_paths(list, move_mode != 0);
    if (batch_out) *batch_out = gen;
    return gen ? ok_status() : make_status(Status::error(Error::conflict, "library is not open"));
}

void jn_cancel_batch(jn_lib* lib, uint64_t batch) {
    if (lib) lib->lib.cancel_batch(batch);
}

jn_status jn_search(jn_lib* lib, const char* query, int offset, int limit, uint64_t* generation) {
    if (!lib) return make_status(Status::error(Error::conflict, "library is not open"));
    uint64_t gen = lib->lib.search(query ? query : "", offset, limit);
    if (generation) *generation = gen;
    return gen ? ok_status() : make_status(Status::error(Error::conflict, "library is not open"));
}

jn_status jn_search_ex(jn_lib* lib, const char* query, int offset, int limit, jn_id category_id,
                       jn_id tag_id, const char* sort, uint64_t* generation) {
    if (!lib) return make_status(Status::error(Error::conflict, "library is not open"));
    uint64_t gen = lib->lib.search(query ? query : "", offset, limit, category_id, tag_id,
                                   sort ? std::string(sort) : std::string());
    if (generation) *generation = gen;
    return gen ? ok_status() : make_status(Status::error(Error::conflict, "library is not open"));
}

jn_status jn_search_filtered(jn_lib* lib, const char* query, int offset, int limit,
                             const jn_search_filter* filter, const char* sort, uint64_t* generation) {
    if (!lib) return make_status(Status::error(Error::conflict, "library is not open"));
    std::vector<int64_t> category_ids;
    std::vector<int64_t> tag_ids;
    if (filter) {
        if (filter->category_count < 0 || filter->tag_count < 0 ||
            (filter->category_count > 0 && !filter->category_ids) ||
            (filter->tag_count > 0 && !filter->tag_ids))
            return make_status(Status::error(Error::invalid_argument, "bad search filter"));
        if (filter->category_count > JN_MAX_SEARCH_FILTER_IDS ||
            filter->tag_count > JN_MAX_SEARCH_FILTER_IDS)
            return make_status(Status::error(Error::limit_exceeded, "too many search filter ids"));
        if (filter->category_count > 0)
            category_ids.assign(filter->category_ids, filter->category_ids + filter->category_count);
        if (filter->tag_count > 0)
            tag_ids.assign(filter->tag_ids, filter->tag_ids + filter->tag_count);
    }
    uint64_t gen = lib->lib.search_filtered(query ? query : "", offset, limit, std::move(category_ids),
                                            std::move(tag_ids), sort ? std::string(sort) : std::string());
    if (generation) *generation = gen;
    return gen ? ok_status() : make_status(Status::error(Error::conflict, "library is not open"));
}

jn_status jn_search_page(jn_lib* lib, uint64_t generation, jn_result_page** out) {
    if (!lib || !out) return make_status(Status::error(Error::invalid_argument, "bad search page request"));
    std::shared_ptr<jocasta::SearchPage> page;
    if (!lib->lib.search_result(generation, page)) return pending_status();
    auto result = std::make_unique<jn_result_page>();
    result->total = page->total;
    result->total_capped = page->total_capped;
    result->hits.reserve(page->hits.size());
    for (const auto& hit : page->hits) {
        jn_hit out_hit{};
        out_hit.id = hit.id;
        copy_str(out_hit.title, sizeof out_hit.title, hit.title);
        copy_str(out_hit.mime, sizeof out_hit.mime, hit.mime);
        copy_str(out_hit.snippet, sizeof out_hit.snippet, hit.snippet);
        copy_str(out_hit.category_name, sizeof out_hit.category_name, hit.category_name);
        copy_str(out_hit.tags, sizeof out_hit.tags, hit.tags_text);
        copy_str(out_hit.added_at, sizeof out_hit.added_at, hit.added_at);
        copy_str(out_hit.doc_date, sizeof out_hit.doc_date, hit.doc_date);
        out_hit.size_bytes = hit.size_bytes;
        result->hits.push_back(out_hit);
    }
    *out = result.release();
    return ok_status();
}

int jn_result_count(const jn_result_page* page) {
    return page ? static_cast<int>(page->hits.size()) : 0;
}

int jn_result_total(const jn_result_page* page) {
    // The facade keeps the server-side total next to the hits.
    return page ? page->total : 0;
}

int jn_result_total_capped(const jn_result_page* page) {
    return page && page->total_capped ? 1 : 0;
}

const jn_hit* jn_result_hit(const jn_result_page* page, int index) {
    if (!page || index < 0 || index >= static_cast<int>(page->hits.size())) return nullptr;
    return &page->hits[static_cast<size_t>(index)];
}

void jn_result_free(jn_result_page* page) { delete page; }

jn_status jn_get_doc(jn_lib* lib, jn_id id, jn_doc* out) {
    if (!lib || !out) return make_status(Status::error(Error::invalid_argument, "bad document request"));
    auto doc = lib->lib.document(id);
    if (!doc) return make_status(doc.status());
    std::memset(out, 0, sizeof *out);
    out->id = doc->id;
    copy_str(out->title, sizeof out->title, doc->title);
    copy_str(out->orig_name, sizeof out->orig_name, doc->orig_name);
    copy_str(out->rel_path, sizeof out->rel_path, doc->rel_path);
    copy_str(out->mime, sizeof out->mime, doc->mime);
    out->size_bytes = doc->size_bytes;
    out->page_count = doc->page_count;
    out->width = doc->width;
    out->height = doc->height;
    out->category_id = doc->category_id.value_or(0);
    copy_str(out->doc_date, sizeof out->doc_date, doc->doc_date);
    copy_str(out->added_at, sizeof out->added_at, doc->added_at);
    copy_str(out->modified_at, sizeof out->modified_at, doc->modified_at);
    out->trashed = doc->status == "trashed";
    copy_str(out->notes, sizeof out->notes, doc->notes);
    copy_str(out->tags, sizeof out->tags, join_tags(doc->tags));
    if (doc->category_id) {
        auto cats = lib->lib.categories();
        if (cats)
            for (const auto& c : *cats)
                if (c.id == *doc->category_id) copy_str(out->category_name, sizeof out->category_name, c.name);
    }
    return ok_status();
}

jn_status jn_update_doc(jn_lib* lib, jn_id id, const jn_doc_patch* patch) {
    if (!lib || !patch) return make_status(Status::error(Error::invalid_argument, "bad patch"));
    jocasta::DocPatch p;
    if (patch->set_title && patch->title) p.title = patch->title;
    if (patch->set_notes && patch->notes) p.notes = patch->notes;
    if (patch->set_doc_date) {
        if (patch->doc_date && patch->doc_date[0]) p.doc_date = patch->doc_date;
        else p.clear_doc_date = true;
    }
    if (patch->set_category) {
        if (patch->category_id) p.category_id = patch->category_id;
        else p.clear_category = true;
    }
    return make_status(lib->lib.update_document(id, p));
}

jn_status jn_set_tags(jn_lib* lib, jn_id id, const char* const* names, int count) {
    if (!lib) return make_status(Status::error(Error::conflict, "library is not open"));
    std::vector<std::string> tags;
    for (int i = 0; i < count; i++)
        if (names && names[i]) tags.emplace_back(names[i]);
    return make_status(lib->lib.set_tags(id, tags));
}

jn_status jn_set_category(jn_lib* lib, jn_id id, jn_id category_id) {
    if (!lib) return make_status(Status::error(Error::conflict, "library is not open"));
    return make_status(lib->lib.set_category(id, category_id ? std::optional<int64_t>(category_id) : std::nullopt));
}

jn_status jn_assign_category(jn_lib* lib, jn_id id, jn_id category_id) {
    if (!lib) return make_status(Status::error(Error::conflict, "library is not open"));
    return make_status(lib->lib.assign_category(id, category_id ? std::optional<int64_t>(category_id) : std::nullopt));
}

jn_status jn_trash_doc(jn_lib* lib, jn_id id) {
    return lib ? make_status(lib->lib.trash_document(id))
               : make_status(Status::error(Error::conflict, "library is not open"));
}
jn_status jn_restore_doc(jn_lib* lib, jn_id id) {
    return lib ? make_status(lib->lib.restore_document(id))
               : make_status(Status::error(Error::conflict, "library is not open"));
}
jn_status jn_purge_doc(jn_lib* lib, jn_id id) {
    return lib ? make_status(lib->lib.purge_document(id))
               : make_status(Status::error(Error::conflict, "library is not open"));
}
jn_status jn_purge_trash(jn_lib* lib) {
    return lib ? make_status(lib->lib.purge_all_trash())
               : make_status(Status::error(Error::conflict, "library is not open"));
}

jn_status jn_list_categories(jn_lib* lib, jn_category* out, int cap, int* count) {
    if (!lib || !out || !count) return make_status(Status::error(Error::invalid_argument, "bad list request"));
    auto cats = lib->lib.categories();
    if (!cats) return make_status(cats.status());
    int n = 0;
    for (const auto& c : *cats) {
        if (n >= cap) break;
        jn_category& o = out[n++];
        std::memset(&o, 0, sizeof o);
        o.id = c.id;
        o.parent_id = c.parent_id.value_or(0);
        copy_str(o.name, sizeof o.name, c.name);
        o.document_count = c.document_count;
        o.sort_order = c.sort_order;
    }
    *count = n;
    return ok_status();
}

jn_status jn_create_category(jn_lib* lib, const char* name, jn_id parent_id, jn_id* out_id) {
    if (!lib || !name) return make_status(Status::error(Error::invalid_argument, "category name is required"));
    int64_t id = 0;
    auto st = lib->lib.create_category(name, parent_id ? std::optional<int64_t>(parent_id) : std::nullopt, &id);
    if (out_id) *out_id = id;
    return make_status(st);
}

jn_status jn_rename_category(jn_lib* lib, jn_id id, const char* name) {
    if (!lib || !name) return make_status(Status::error(Error::invalid_argument, "category name is required"));
    return make_status(lib->lib.rename_category(id, name));
}

jn_status jn_delete_category(jn_lib* lib, jn_id id) {
    return lib ? make_status(lib->lib.delete_category(id))
               : make_status(Status::error(Error::conflict, "library is not open"));
}

jn_status jn_category_delete_impact(jn_lib* lib, jn_id id, jn_category_impact* out) {
    if (!lib || !out) return make_status(Status::error(Error::invalid_argument, "bad impact request"));
    auto impact = lib->lib.category_impact(id);
    if (!impact) return make_status(impact.status());
    std::memset(out, 0, sizeof *out);
    out->id = impact->id;
    out->parent_id = impact->parent_id.value_or(0);
    copy_str(out->name, sizeof out->name, impact->name);
    copy_str(out->destination_name, sizeof out->destination_name, impact->destination_name);
    out->document_count = impact->document_count;
    out->child_count = impact->child_count;
    out->system = impact->system ? 1 : 0;
    return ok_status();
}

jn_status jn_list_tags(jn_lib* lib, jn_tag* out, int cap, int* count) {
    if (!lib || !out || !count) return make_status(Status::error(Error::invalid_argument, "bad list request"));
    auto tags = lib->lib.tags();
    if (!tags) return make_status(tags.status());
    int n = 0;
    for (const auto& t : *tags) {
        if (n >= cap) break;
        jn_tag& o = out[n++];
        std::memset(&o, 0, sizeof o);
        o.id = t.id;
        copy_str(o.name, sizeof o.name, t.name);
        copy_str(o.normalized_name, sizeof o.normalized_name, t.normalized_name);
        o.color = t.color;
        o.document_count = t.document_count;
    }
    *count = n;
    return ok_status();
}

jn_status jn_ensure_tag(jn_lib* lib, const char* name, jn_id* out_id) {
    if (!lib || !name) return make_status(Status::error(Error::invalid_argument, "tag name is required"));
    int64_t id = 0;
    auto st = lib->lib.ensure_tag(name, &id);
    if (out_id) *out_id = id;
    return make_status(st);
}

jn_status jn_rename_tag(jn_lib* lib, jn_id id, const char* name) {
    if (!lib || !name) return make_status(Status::error(Error::invalid_argument, "tag name is required"));
    return make_status(lib->lib.rename_tag(id, name));
}

jn_status jn_delete_tag(jn_lib* lib, jn_id id) {
    return lib ? make_status(lib->lib.delete_tag(id))
               : make_status(Status::error(Error::conflict, "library is not open"));
}

jn_status jn_normalize_tag(const char* name, char* out, int cap) {
    if (!name || !out || cap <= 0) return make_status(Status::error(Error::invalid_argument, "bad tag buffer"));
    copy_str(out, static_cast<size_t>(cap), jocasta::normalize_tag(name));
    return ok_status();
}

const char* jn_locale(jn_lib* lib) {
    if (!lib) return "en";
    return jocasta::locale_tag(lib->lib.locale_config().locale);
}

int jn_locale_rtl(jn_lib* lib) {
    return lib && lib->lib.locale_config().locale == jocasta::Locale::persian ? 1 : 0;
}

jn_status jn_set_locale(jn_lib* lib, const char* tag) {
    if (!lib || !tag) return make_status(Status::error(Error::invalid_argument, "locale tag is required"));
    std::string_view value(tag);
    if (value != "en" && value != "fa" && value != "fa-IR" && value != "fa_IR" &&
        value != "persian" && value != "english")
        return make_status(Status::error(Error::invalid_argument, "unsupported locale"));
    return make_status(lib->lib.set_locale(jocasta::parse_locale(value)));
}

const char* jn_calendar(jn_lib* lib) {
    if (!lib) return "gregorian";
    return jocasta::calendar_tag(lib->lib.locale_config().calendar);
}

jn_status jn_set_calendar(jn_lib* lib, const char* tag) {
    if (!lib || !tag) return make_status(Status::error(Error::invalid_argument, "calendar tag is required"));
    std::string_view value(tag);
    if (value != "gregorian" && value != "jalali" && value != "shamsi" && value != "solar")
        return make_status(Status::error(Error::invalid_argument, "unsupported calendar"));
    return make_status(lib->lib.set_calendar(jocasta::parse_calendar(value)));
}

jn_status jn_format_date(jn_lib* lib, const char* iso, int long_form, char* out, int cap) {
    if (!lib || !iso || !out || cap <= 0)
        return make_status(Status::error(Error::invalid_argument, "bad date request"));
    auto style = long_form ? jocasta::DateStyle::long_date : jocasta::DateStyle::short_date;
    copy_str(out, static_cast<size_t>(cap), lib->lib.locale_service().date(iso, style));
    return ok_status();
}

jn_status jn_format_timestamp(jn_lib* lib, const char* iso_utc, char* out, int cap) {
    if (!lib || !iso_utc || !out || cap <= 0)
        return make_status(Status::error(Error::invalid_argument, "bad timestamp request"));
    copy_str(out, static_cast<size_t>(cap),
             lib->lib.locale_service().timestamp(iso_utc, jocasta::local_utc_offset_minutes()));
    return ok_status();
}

jn_status jn_format_number(jn_lib* lib, int64_t value, char* out, int cap) {
    if (!lib || !out || cap <= 0)
        return make_status(Status::error(Error::invalid_argument, "bad number request"));
    copy_str(out, static_cast<size_t>(cap), lib->lib.locale_service().number(value));
    return ok_status();
}

jn_status jn_format_decimal(jn_lib* lib, const char* preset, char* out, int cap) {
    if (!lib || !preset || !out || cap <= 0)
        return make_status(Status::error(Error::invalid_argument, "bad decimal request"));
    copy_str(out, static_cast<size_t>(cap),
             jocasta::localize_decimal(preset, lib->lib.locale_config().locale));
    return ok_status();
}

jn_status jn_format_currency(jn_lib* lib, double amount, const char* unit, char* out, int cap) {    if (!lib || !out || cap <= 0)
        return make_status(Status::error(Error::invalid_argument, "bad currency request"));
    copy_str(out, static_cast<size_t>(cap),
             lib->lib.locale_service().currency(amount, unit ? unit : ""));
    return ok_status();
}

jn_status jn_list_audit(jn_lib* lib, jn_audit_entry* out, int cap, int* count) {
    if (!lib || !out || !count) return make_status(Status::error(Error::invalid_argument, "bad list request"));
    auto entries = lib->lib.audit(200);
    if (!entries) return make_status(entries.status());
    int n = 0;
    for (const auto& e : *entries) {
        if (n >= cap) break;
        jn_audit_entry& o = out[n++];
        std::memset(&o, 0, sizeof o);
        o.id = e.id;
        copy_str(o.at, sizeof o.at, e.at);
        copy_str(o.action, sizeof o.action, e.action);
        o.document_id = e.document_id.value_or(0);
        copy_str(o.detail, sizeof o.detail, e.detail);
    }
    *count = n;
    return ok_status();
}

jn_status jn_list_rules(jn_lib* lib, jn_rule* out, int cap, int* count) {
    if (!lib || !out || !count) return make_status(Status::error(Error::invalid_argument, "bad list request"));
    auto rules = lib->lib.rules();
    if (!rules) return make_status(rules.status());
    int n = 0;
    for (const auto& r : *rules) {
        if (n >= cap) break;
        jn_rule& o = out[n++];
        std::memset(&o, 0, sizeof o);
        o.id = r.id;
        copy_str(o.name, sizeof o.name, r.name);
        o.priority = r.priority;
        copy_str(o.match_field, sizeof o.match_field, r.match_field);
        copy_str(o.match_type, sizeof o.match_type, r.match_type);
        copy_str(o.pattern, sizeof o.pattern, r.pattern);
        o.set_category_id = r.set_category_id.value_or(0);
        o.add_tag_id = r.add_tag_id.value_or(0);
        o.enabled = r.enabled ? 1 : 0;
    }
    *count = n;
    return ok_status();
}

jn_status jn_save_rule(jn_lib* lib, const jn_rule* rule, jn_id* out_id) {
    if (!lib || !rule) return make_status(Status::error(Error::invalid_argument, "rule is required"));
    jocasta::Rule r;
    r.id = rule->id;
    r.name = rule->name;
    r.priority = rule->priority;
    r.match_field = rule->match_field;
    r.match_type = rule->match_type;
    r.pattern = rule->pattern;
    if (rule->set_category_id) r.set_category_id = rule->set_category_id;
    if (rule->add_tag_id) r.add_tag_id = rule->add_tag_id;
    r.enabled = rule->enabled != 0;
    int64_t id = 0;
    auto st = lib->lib.save_rule(r, &id);
    if (out_id) *out_id = id;
    return make_status(st);
}

jn_status jn_delete_rule(jn_lib* lib, jn_id id) {
    return lib ? make_status(lib->lib.delete_rule(id))
               : make_status(Status::error(Error::conflict, "library is not open"));
}

jn_status jn_run_rules(jn_lib* lib, int dry_run) {
    if (!lib) return make_status(Status::error(Error::conflict, "library is not open"));
    lib->lib.start_rules(dry_run != 0, {});
    return ok_status();
}

jn_status jn_get_rule_preview(jn_lib* lib, jn_rule_preview* out) {
    if (!lib || !out) return make_status(Status::error(Error::invalid_argument, "bad preview request"));
    auto preview = lib->lib.rules_preview();
    if (!preview) return pending_status();
    std::memset(out, 0, sizeof *out);
    out->scanned = preview->scanned;
    out->matched = preview->matched;
    out->dry_run = preview->dry_run ? 1 : 0;
    out->done = preview->done ? 1 : 0;
    copy_str(out->error, sizeof out->error, preview->error);
    for (const auto& row : preview->rows) {
        if (out->row_count >= 200) break;
        jn_rule_preview_row& o = out->rows[out->row_count++];
        std::memset(&o, 0, sizeof o);
        o.document_id = row.document_id;
        copy_str(o.title, sizeof o.title, row.title);
        copy_str(o.category, sizeof o.category, row.category);
        std::string tags;
        for (const auto& t : row.tags) { if (!tags.empty()) tags += ", "; tags += t; }
        copy_str(o.tags, sizeof o.tags, tags);
        std::string rules;
        for (const auto& r : row.rules) { if (!rules.empty()) rules += ", "; rules += r; }
        copy_str(o.rules, sizeof o.rules, rules);
    }
    if (!preview->done) return pending_status();
    return ok_status();
}

jn_status jn_refresh_stats(jn_lib* lib) {
    if (!lib) return make_status(Status::error(Error::conflict, "library is not open"));
    lib->lib.refresh_stats();
    return ok_status();
}

jn_status jn_get_stats(jn_lib* lib, jn_stats* out) {
    if (!lib || !out) return make_status(Status::error(Error::invalid_argument, "bad stats request"));
    if (!lib->lib.is_open()) return make_status(Status::error(Error::conflict, "library is not open"));
    auto stats = lib->lib.stats();
    if (!stats) return pending_status();
    std::memset(out, 0, sizeof *out);
    out->total_documents = stats->total_documents;
    out->total_bytes = stats->total_bytes;
    out->trashed_documents = stats->trashed_documents;
    out->trashed_bytes = stats->trashed_bytes;
    out->duplicates_avoided = stats->duplicates_avoided;
    out->pending_jobs = stats->pending_jobs;
    auto fill = [](jn_facet* dst, int& count, const std::vector<jocasta::TypeCount>& src) {
        count = 0;
        for (const auto& f : src) {
            if (count >= JN_MAX_FACETS) break;
            jn_facet& o = dst[count++];
            std::memset(&o, 0, sizeof o);
            copy_str(o.name, sizeof o.name, f.name);
            o.count = f.count;
            o.bytes = f.bytes;
        }
    };
    fill(out->facets[0], out->facet_count[0], stats->by_type);
    fill(out->facets[1], out->facet_count[1], stats->by_category);
    fill(out->facets[2], out->facet_count[2], stats->by_tag);
    auto fill_years = [](jn_facet* dst, int& count, const std::vector<jocasta::YearCount>& src) {
        count = 0;
        for (const auto& f : src) {
            if (count >= JN_MAX_FACETS) break;
            jn_facet& o = dst[count++];
            std::memset(&o, 0, sizeof o);
            copy_str(o.name, sizeof o.name, f.year);
            o.count = f.count;
            o.bytes = f.bytes;
        }
    };
    fill_years(out->facets[3], out->facet_count[3], stats->by_year);
    return ok_status();
}

jn_status jn_start_integrity(jn_lib* lib, int full_hash) {
    if (!lib) return make_status(Status::error(Error::conflict, "library is not open"));
    if (!lib->lib.start_integrity(full_hash != 0))
        return make_status(Status::error(Error::conflict, "an integrity check is already running"));
    return ok_status();
}

jn_status jn_get_integrity(jn_lib* lib, jn_integrity* out) {
    if (!lib || !out) return make_status(Status::error(Error::invalid_argument, "bad integrity request"));
    if (!lib->lib.is_open()) return make_status(Status::error(Error::conflict, "library is not open"));
    auto report = lib->lib.integrity();
    if (!report) return pending_status();
    std::memset(out, 0, sizeof *out);
    out->scanned = report->scanned;
    out->orphans = report->orphans;
    out->missing = report->missing;
    out->size_mismatches = report->size_mismatches;
    out->hash_mismatches = report->hash_mismatches;
    out->bytes_hashed = report->bytes_hashed;
    out->full_hash = report->full_hash ? 1 : 0;
    out->cancelled = report->cancelled ? 1 : 0;
    for (const auto& issue : report->issues) {
        if (out->issue_count >= JN_MAX_ISSUES) break;
        jn_integrity_issue& o = out->issues[out->issue_count++];
        std::memset(&o, 0, sizeof o);
        o.kind = static_cast<int>(issue.kind);
        o.document_id = issue.document_id;
        copy_str(o.rel_path, sizeof o.rel_path, issue.rel_path);
        copy_str(o.detail, sizeof o.detail, issue.detail);
    }
    return ok_status();
}

jn_status jn_start_backup(jn_lib* lib, const char* destination) {
    if (!lib || !destination)
        return make_status(Status::error(Error::invalid_argument, "destination is required"));
    lib->lib.start_backup(destination);
    return ok_status();
}

jn_status jn_reindex(jn_lib* lib) {
    if (!lib) return make_status(Status::error(Error::conflict, "library is not open"));
    lib->lib.reindex_search();
    return ok_status();
}

jn_status jn_thumb_path(jn_lib* lib, jn_id id, char* out, int cap) {
    if (!lib || !out || cap <= 0) return make_status(Status::error(Error::invalid_argument, "bad path request"));
    auto path = lib->lib.thumbnail_path(id);
    std::string text = path.string();
    if (text.size() >= static_cast<size_t>(cap))
        return make_status(Status::error(Error::limit_exceeded, "path does not fit the buffer"));
    copy_str(out, static_cast<size_t>(cap), text);
    return path.empty() ? make_status(Status::error(Error::not_found, "document not found")) : ok_status();
}

jn_status jn_doc_path(jn_lib* lib, jn_id id, char* out, int cap) {
    if (!lib || !out || cap <= 0) return make_status(Status::error(Error::invalid_argument, "bad path request"));
    auto path = lib->lib.original_path(id);
    std::string text = path.string();
    if (text.size() >= static_cast<size_t>(cap))
        return make_status(Status::error(Error::limit_exceeded, "path does not fit the buffer"));
    copy_str(out, static_cast<size_t>(cap), text);
    return path.empty() ? make_status(Status::error(Error::not_found, "document not found")) : ok_status();
}

jn_status jn_view_open(jn_lib* lib, jn_id id, jn_view** out) {
    if (!lib || !out) return make_status(Status::error(Error::invalid_argument, "bad view request"));
    auto handle = lib->lib.open_view(id);
    if (!handle) return make_status(Status::error(Error::unsupported, "this file type has no viewer"));
    auto view = std::make_unique<jn_view>();
    view->owner = lib;
    view->handle = std::move(handle);
    *out = view.release();
    return ok_status();
}

jn_status jn_view_open_original(jn_lib* lib, jn_id id, jn_view** out) {
    if (!lib || !out) return make_status(Status::error(Error::invalid_argument, "bad view request"));
    auto handle = lib->lib.open_view(id, true);
    if (!handle) return make_status(Status::error(Error::unsupported, "this file type has no viewer"));
    auto view = std::make_unique<jn_view>();
    view->owner = lib;
    view->handle = std::move(handle);
    *out = view.release();
    return ok_status();
}

void jn_view_close(jn_view* view) {
    if (!view) return;
    if (view->owner) view->owner->lib.close_view(view->handle);
    delete view;
}

jn_status jn_view_info(jn_view* view, int* pages, int* ready, int* failed, char* error, int cap) {
    if (!view) return make_status(Status::error(Error::invalid_argument, "no view"));
    if (pages) *pages = view->handle->pages;
    if (ready) *ready = view->handle->ready ? 1 : 0;
    if (failed) *failed = view->handle->failed ? 1 : 0;
    // The open worker publishes error under state_mu.
    std::string err = view->handle->error_text();
    if (error && cap > 0) copy_str(error, static_cast<size_t>(cap), err);
    return view->handle->failed ? make_status(Status::error(Error::unsupported, err)) : ok_status();
}

jn_status jn_view_get_page(jn_view* view, int page, float scale, jn_bitmap* out) {
    if (!view || !out) return make_status(Status::error(Error::invalid_argument, "no view"));
    bool pending = false, failed = false;
    std::string error;
    auto bitmap = view->owner->lib.get_page(view->handle, page, scale, &pending, &failed, &error);
    if (pending) return pending_status();
    if (failed || !bitmap) return make_status(Status::error(Error::unsupported, error.empty() ? "render failed" : error));
    view->last = bitmap;
    out->pixels = bitmap->pixels.data();
    out->width = bitmap->width;
    out->height = bitmap->height;
    out->stride = bitmap->stride;
    return ok_status();
}

jn_status jn_view_page_size(jn_view* view, int page, float* width, float* height) {
    if (!view || !width || !height)
        return make_status(Status::error(Error::invalid_argument, "bad page size request"));
    auto size = view->owner->lib.page_size(view->handle, page);
    *width = size.width;
    *height = size.height;
    return ok_status();
}

uint64_t jn_view_find_text(jn_view* view, int page, const char* needle) {
    if (!view || !needle) return 0;
    return view->owner->lib.find_text(view->handle, page, needle);
}

int jn_view_find_hits(jn_view* view, jn_rect* out, int cap) {
    if (!view) return -1;
    std::vector<jocasta::RectF> hits;
    if (!view->owner->lib.find_results(view->handle, hits)) return -1;
    int n = 0;
    for (const auto& h : hits) {
        if (n >= cap) break;
        out[n++] = jn_rect{h.x, h.y, h.width, h.height};
    }
    return n;
}

void jn_view_page_text(jn_view* view, int page, char* out, int cap) {
    if (!view || !out || cap <= 0) return;
    std::string text = view->owner->lib.page_text(view->handle, page);
    copy_str(out, static_cast<size_t>(cap), text);
}

uint64_t jn_view_request_page_text(jn_view* view, int page) {
    if (!view) return 0;
    return view->owner->lib.request_page_text(view->handle, page);
}

jn_status jn_view_take_page_text(jn_view* view, uint64_t generation, char* out, int cap) {
    if (!view || !out || cap <= 0 || generation == 0)
        return make_status(Status::error(Error::invalid_argument, "bad page text request"));
    bool pending = false;
    std::string text;
    Status st = view->owner->lib.take_page_text(view->handle, generation, text, &pending);
    if (pending) return pending_status();
    if (!st) return make_status(st);
    copy_str(out, static_cast<size_t>(cap), text);
    return ok_status();
}

void jn_apply_preset(jn_image_ops* ops, int preset) {
    if (!ops) return;
    jocasta::EditPreset kind = jocasta::EditPreset::document;
    switch (preset) {
        case JN_PRESET_NONE: kind = jocasta::EditPreset::none; break;
        case JN_PRESET_RECEIPT: kind = jocasta::EditPreset::receipt; break;
        case JN_PRESET_WHITEBOARD: kind = jocasta::EditPreset::whiteboard; break;
        case JN_PRESET_BOOK: kind = jocasta::EditPreset::book; break;
        case JN_PRESET_ID_CARD: kind = jocasta::EditPreset::id_card; break;
        case JN_PRESET_PHOTO: kind = jocasta::EditPreset::photo; break;
        case JN_PRESET_DOCUMENT:
        default: break;
    }
    const jocasta::ImageOps before = to_image_ops(*ops);
    const jocasta::ImageOps after = jocasta::edit_preset_ops(before, kind);
    ops->autocrop = after.autocrop ? 1 : 0;
    ops->enhance = after.enhance ? 1 : 0;
    ops->clear_shadow = after.clear_shadow ? 1 : 0;
    ops->strength = after.strength;
    ops->enhance_strength = after.enhance_strength;
    ops->brightness = after.brightness;
    ops->contrast = after.contrast;
    ops->gamma = after.gamma;
    ops->sharpen = after.sharpen;
    ops->denoise = after.denoise;
    ops->show_through = after.show_through;
    ops->auto_white_balance = after.auto_white_balance ? 1 : 0;
    ops->white_balance_r = after.white_balance_r;
    ops->white_balance_g = after.white_balance_g;
    ops->white_balance_b = after.white_balance_b;
    ops->output_mode = static_cast<int>(after.output_mode);
}

}  // extern "C"
