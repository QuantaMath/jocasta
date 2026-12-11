#include "render/pdf_engine.h"

#include <mupdf/fitz.h>

#include "platform.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>

namespace jocasta {
namespace {

// Enforces a deadline on a MuPDF operation. MuPDF's fz_cookie holds a plain
// int, so only the thread that runs the operation writes it; the deadline is
// raised from the operation's poll points instead of a watchdog thread.
class AbortDeadline {
public:
    AbortDeadline(fz_cookie& cookie, int timeout_ms)
        : cookie_(cookie),
          deadline_(std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(std::max(1000, timeout_ms))) {}

    // Raises the cookie's abort flag once the deadline has passed and returns
    // whether the operation has expired.
    bool poll() {
        if (!expired_ && std::chrono::steady_clock::now() >= deadline_)
            expired_.store(true, std::memory_order_relaxed);
        const bool expired = expired_.load(std::memory_order_relaxed);
        cookie_.abort = expired ? 1 : 0;
        return expired;
    }

    AbortDeadline(const AbortDeadline&) = delete;
    AbortDeadline& operator=(const AbortDeadline&) = delete;

private:
    fz_cookie& cookie_;
    std::chrono::steady_clock::time_point deadline_;
    std::atomic<bool> expired_{false};
};

}  // namespace

PdfEngine::~PdfEngine() { close(); }

void PdfEngine::close() {
    if (doc_) {
        fz_drop_document(ctx_, doc_);
        doc_ = nullptr;
    }
    if (ctx_) {
        fz_drop_context(ctx_);
        ctx_ = nullptr;
    }
    page_count_ = 0;
}

Status PdfEngine::open(const std::filesystem::path& path) {
    std::lock_guard lock(mu_);
    return open_nolock(path);
}

Status PdfEngine::open_nolock(const std::filesystem::path& path) {
    close();
    std::error_code ec;
    uint64_t size = std::filesystem::file_size(path, ec);
    if (ec) return Status::error(Error::io, "cannot stat PDF: " + ec.message());
    if (size > static_cast<uint64_t>(limits_.max_pdf_bytes))
        return Status::error(Error::limit_exceeded, "PDF is larger than the configured limit");
    path_ = path_to_utf8(path);

    ctx_ = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx_) return Status::error(Error::internal, "cannot create the PDF rendering context");
    fz_register_document_handlers(ctx_);

    fz_try(ctx_) {
        doc_ = fz_open_document(ctx_, path_.c_str());
        page_count_ = fz_count_pages(ctx_, doc_);
    }
    fz_catch(ctx_) {
        close();
        return Status::error(Error::unsupported, "MuPDF cannot open this document");
    }
    if (page_count_ <= 0) {
        close();
        return Status::error(Error::unsupported, "document has no pages");
    }
    return {};
}

SizeF PdfEngine::pageSize(int page) const {
    std::lock_guard lock(mu_);
    if (!doc_ || page < 0 || page >= page_count_) return {0, 0};
    SizeF out{0, 0};
    fz_page* p = nullptr;
    fz_try(ctx_) {
        p = fz_load_page(ctx_, doc_, page);
        fz_rect b = fz_bound_page(ctx_, p);
        out = {b.x1 - b.x0, b.y1 - b.y0};
    }
    fz_catch(ctx_) {
        out = {0, 0};
    }
    if (p) fz_drop_page(ctx_, p);
    return out;
}

Status PdfEngine::render(int page, float scale, Bitmap& out) {
    std::lock_guard lock(mu_);
    if (!doc_) return Status::error(Error::conflict, "PDF is not open");
    if (page < 0 || page >= page_count_) return Status::error(Error::invalid_argument, "page out of range");
    if (scale <= 0) scale = 1;

    fz_page* p = nullptr;
    fz_pixmap* pix = nullptr;
    fz_device* dev = nullptr;
    fz_cookie cookie{};
    AbortDeadline watchdog(cookie, limits_.render_timeout_ms);
    fz_matrix ctm{};
    fz_irect ibox{};

    Status result;
    bool too_large = false;
    fz_try(ctx_) {
        p = fz_load_page(ctx_, doc_, page);
        if (watchdog.poll()) fz_throw(ctx_, FZ_ERROR_ABORT, "PDF rendering timed out");
        fz_rect bounds = fz_bound_page(ctx_, p);
        ctm = fz_scale(scale, scale);
        fz_rect tb = fz_transform_rect(bounds, ctm);
        ibox = fz_round_rect(tb);
        int w = ibox.x1 - ibox.x0;
        int h = ibox.y1 - ibox.y0;
        if (w <= 0 || h <= 0) fz_throw(ctx_, FZ_ERROR_FORMAT, "empty page bounds");
        if (static_cast<double>(w) * h / 1e6 > limits_.max_render_megapixels) {
            too_large = true;
            fz_throw(ctx_, FZ_ERROR_LIMIT, "page render exceeds the pixel limit");
        }
        pix = fz_new_pixmap_with_bbox(ctx_, fz_device_rgb(ctx_), ibox, nullptr, 0);
        fz_clear_pixmap_with_value(ctx_, pix, 255);
        dev = fz_new_draw_device(ctx_, fz_identity, pix);
        fz_run_page(ctx_, p, dev, ctm, &cookie);
        if (watchdog.poll()) fz_throw(ctx_, FZ_ERROR_ABORT, "PDF rendering timed out");
        fz_close_device(ctx_, dev);
    }
    fz_catch(ctx_) {
        result = too_large
                     ? Status::error(Error::limit_exceeded, "page render exceeds the pixel limit")
                     : (cookie.abort ? Status::error(Error::limit_exceeded, "PDF rendering timed out")
                                     : Status::error(Error::unsupported, "MuPDF could not render this page"));
    }
    if (dev) { fz_drop_device(ctx_, dev); dev = nullptr; }
    if (!result.ok()) {
        if (pix) fz_drop_pixmap(ctx_, pix);
        if (p) fz_drop_page(ctx_, p);
        return result;
    }

    const int w = pix->w;
    const int h = pix->h;
    const int n = pix->n;
    const unsigned char* samples = pix->samples;
    out.width = w;
    out.height = h;
    out.stride = w * 4;
    out.pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    for (int y = 0; y < h; y++) {
        const unsigned char* row = samples + static_cast<size_t>(y) * pix->stride;
        uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * out.stride;
        if (n >= 3) {
            for (int x = 0; x < w; x++) {
                dst[x * 4 + 0] = row[x * n + 0];
                dst[x * 4 + 1] = row[x * n + 1];
                dst[x * 4 + 2] = row[x * n + 2];
                dst[x * 4 + 3] = n >= 4 ? row[x * n + 3] : 255;
            }
        } else {
            for (int x = 0; x < w; x++) {
                dst[x * 4 + 0] = dst[x * 4 + 1] = dst[x * 4 + 2] = row[x * n];
                dst[x * 4 + 3] = 255;
            }
        }
    }
    fz_drop_pixmap(ctx_, pix);
    if (p) fz_drop_page(ctx_, p);
    return {};
}

std::vector<RectF> PdfEngine::findText(int page, const std::string& needle) {
    std::lock_guard lock(mu_);
    std::vector<RectF> out;
    if (!doc_ || page < 0 || page >= page_count_ || needle.empty()) return out;
    fz_page* p = nullptr;
    fz_stext_page* text = nullptr;
    fz_cookie cookie{};
    AbortDeadline watchdog(cookie, limits_.text_timeout_ms);
    fz_try(ctx_) {
        p = fz_load_page(ctx_, doc_, page);
        if (watchdog.poll()) fz_throw(ctx_, FZ_ERROR_ABORT, "text extraction timed out");
        // fz_search_page() has no cookie; extract first so the search also
        // honours the text deadline, then search the structured text.
        text = fz_new_stext_page_from_page_with_cookie(ctx_, p, nullptr, &cookie);
        if (!text) fz_throw(ctx_, FZ_ERROR_ABORT, "text extraction timed out");
        if (watchdog.poll()) fz_throw(ctx_, FZ_ERROR_ABORT, "text extraction timed out");
        const int cap = 256;
        fz_quad quads[cap];
        int hit_mark = 0;
        int n = fz_search_stext_page(ctx_, text, needle.c_str(), &hit_mark, quads, cap);
        for (int i = 0; i < n; i++) {
            fz_rect r = fz_rect_from_quad(quads[i]);
            out.push_back({r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0});
        }
    }
    fz_catch(ctx_) {
        out.clear();
    }
    if (text) fz_drop_stext_page(ctx_, text);
    if (p) fz_drop_page(ctx_, p);
    return out;
}

std::string PdfEngine::pageText(int page) { return page_text_impl(page, nullptr); }

std::string PdfEngine::page_text_impl(int page, bool* incomplete) {
    std::lock_guard lock(mu_);
    if (!doc_ || page < 0 || page >= page_count_) return {};
    std::string out;
    fz_page* p = nullptr;
    fz_stext_page* text = nullptr;
    fz_buffer* buf = nullptr;
    fz_cookie cookie{};
    AbortDeadline watchdog(cookie, limits_.text_timeout_ms);
    fz_try(ctx_) {
        p = fz_load_page(ctx_, doc_, page);
        if (watchdog.poll()) fz_throw(ctx_, FZ_ERROR_ABORT, "text extraction timed out");
        fz_stext_options opts{};
        text = fz_new_stext_page_from_page_with_cookie(ctx_, p, &opts, &cookie);
        if (!text) fz_throw(ctx_, FZ_ERROR_ABORT, "text extraction timed out");
        if (watchdog.poll()) fz_throw(ctx_, FZ_ERROR_ABORT, "text extraction timed out");
        buf = fz_new_buffer_from_stext_page(ctx_, text);
        unsigned char* data = nullptr;
        size_t len = fz_buffer_extract(ctx_, buf, &data);
        out.assign(reinterpret_cast<char*>(data), len);
        fz_free(ctx_, data);
        if (out.size() > 4 * 1024 * 1024) {
            out.resize(4 * 1024 * 1024);
            if (incomplete) *incomplete = true;
        }
    }
    fz_catch(ctx_) {
        out.clear();
        if (incomplete && cookie.abort) *incomplete = true;
    }
    if (buf) fz_drop_buffer(ctx_, buf);
    if (text) fz_drop_stext_page(ctx_, text);
    if (p) fz_drop_page(ctx_, p);
    return out;
}

std::string PdfEngine::documentText() { return documentText(std::stop_token{}, nullptr); }

std::string PdfEngine::documentText(std::stop_token stop, bool* incomplete) {
    std::string out;
    constexpr size_t kMaxTotal = 20 * 1024 * 1024;
    const int pages = pageCount();
    // Bound the whole extraction, not just each page, so a document full of
    // slow pages cannot occupy an ingest worker indefinitely.
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(1000, limits_.text_timeout_ms));
    for (int i = 0; i < pages; i++) {
        if (stop.stop_requested() || std::chrono::steady_clock::now() >= deadline ||
            out.size() >= kMaxTotal) {
            if (incomplete) *incomplete = true;
            break;
        }
        bool page_incomplete = false;
        std::string t = page_text_impl(i, &page_incomplete);
        if (page_incomplete && incomplete) *incomplete = true;
        if (!t.empty()) {
            if (t.size() > kMaxTotal - out.size()) {
                out.append(t, 0, kMaxTotal - out.size());
                if (incomplete) *incomplete = true;
                break;
            }
            out += t;
            if (out.size() < kMaxTotal && out.back() != '\n') out += '\n';
        }
    }
    return out;
}

}  // namespace jocasta
