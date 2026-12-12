#include "doctest.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "jocasta_api.h"
#include "render/thumbs.h"
#include "test_util.h"

using namespace jocasta::test;

namespace {

jocasta::Bitmap solid_bitmap(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    jocasta::Bitmap bitmap;
    bitmap.width = w;
    bitmap.height = h;
    bitmap.stride = w * 4;
    bitmap.pixels.assign(static_cast<size_t>(w) * h * 4, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = r;
            p[1] = g;
            p[2] = b;
            p[3] = 255;
        }
    return bitmap;
}

// White desk with two dark sheets side by side, used by the detector calls.
jocasta::Bitmap two_sheet_scene() {
    jocasta::Bitmap scene = solid_bitmap(400, 300, 245, 245, 245);
    auto paint = [&](int x0, int y0, int x1, int y1) {
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                uint8_t* p = &scene.pixels[(static_cast<size_t>(y) * 400 + x) * 4];
                p[0] = p[1] = p[2] = 20;
            }
    };
    paint(40, 40, 190, 260);
    paint(210, 40, 360, 260);
    return scene;
}

// Collects the scan_done events of one generation until the terminal one.
std::vector<jn_event> poll_scan_done(jn_lib* lib, uint64_t generation, int timeout_ms = 15000) {
    std::vector<jn_event> done;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        jn_event events[16];
        int count = 0;
        if (jn_poll_events(lib, events, 16, &count).code != JN_OK) break;
        for (int i = 0; i < count; i++) {
            if (events[i].type != JN_EVENT_SCAN_DONE || events[i].generation != generation) continue;
            done.push_back(events[i]);
            if (events[i].code != 0 || events[i].current >= events[i].total) return done;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return done;
}

}  // namespace

TEST_CASE("C facade: open, import, search, view") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "lib").c_str(), &lib).code == JN_OK);
    REQUIRE(lib);
    CHECK(std::string(jn_version()).size() >= 3);

    std::string path = data_path("sample.pdf").string();
    const char* paths[] = {path.c_str()};
    uint64_t batch = 0;
    REQUIRE(jn_import_paths(lib, paths, 1, 0, &batch).code == JN_OK);
    REQUIRE(batch > 0);

    bool done = false;
    for (int i = 0; i < 600 && !done; i++) {
        jn_event events[32];
        int count = 0;
        int code = jn_poll_events(lib, events, 32, &count).code;
        if (code != JN_OK) break;
        for (int k = 0; k < count; k++)
            if (events[k].type == JN_EVENT_INGEST_DONE) done = true;
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(done);
    for (int i = 0; i < 600 && jn_pending_jobs(lib) > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    uint64_t gen = 0;
    REQUIRE(jn_search(lib, "invoice", 0, 10, &gen).code == JN_OK);
    jn_result_page* page = nullptr;
    for (int i = 0; i < 600 && !page; i++) {
        int code = jn_search_page(lib, gen, &page).code;
        if (code == JN_OK) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(page);
    REQUIRE(jn_result_count(page) >= 1);
    const jn_hit* hit = jn_result_hit(page, 0);
    REQUIRE(hit);
    jn_id id = hit->id;
    CHECK(std::string(hit->snippet).find("invoice") != std::string::npos);
    jn_result_free(page);

    jn_doc detail{};
    REQUIRE(jn_get_doc(lib, id, &detail).code == JN_OK);
    CHECK(std::string(detail.title) == "sample");
    CHECK(std::string(detail.mime) == "application/pdf");
    CHECK(detail.page_count == 2);

    jn_category cats[16];
    int cat_count = 0;
    REQUIRE(jn_list_categories(lib, cats, 16, &cat_count).code == JN_OK);
    CHECK(cat_count == 0);

    jn_view* view = nullptr;
    REQUIRE(jn_view_open(lib, id, &view).code == JN_OK);
    int pages = 0, ready = 0, failed = 0;
    for (int i = 0; i < 600 && !ready && !failed; i++) {
        jn_view_info(view, &pages, &ready, &failed, nullptr, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(ready == 1);
    CHECK(pages == 2);

    jn_bitmap bmp{};
    int code = JN_PENDING;
    for (int i = 0; i < 600 && code == JN_PENDING; i++) {
        code = jn_view_get_page(view, 0, 1.0f, &bmp).code;
        if (code == JN_PENDING) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(code == JN_OK);
    CHECK(bmp.width == 300);
    CHECK(bmp.height == 400);
    CHECK(bmp.pixels != nullptr);
    CHECK(bmp.pixels[3] == 255);

    CHECK(jn_view_request_page_text(nullptr, 0) == 0);
    char scratch[8] = {0};
    CHECK(jn_view_take_page_text(view, 0, scratch, sizeof scratch).code == JN_ERR_INVALID);

    uint64_t copy_gen = jn_view_request_page_text(view, 0);
    REQUIRE(copy_gen > 0);
    char text[1 << 20] = {0};
    int copy_code = JN_PENDING;
    bool copy_done = false;
    for (int i = 0; i < 600 && (copy_code == JN_PENDING || !copy_done); i++) {
        if (copy_code == JN_PENDING)
            copy_code = jn_view_take_page_text(view, copy_gen, text, sizeof text).code;
        jn_event events[16];
        int count = 0;
        if (jn_poll_events(lib, events, 16, &count).code == JN_OK) {
            for (int k = 0; k < count; k++)
                if (events[k].type == JN_EVENT_COPY_TEXT_DONE && events[k].generation == copy_gen)
                    copy_done = true;
        }
        if (copy_code == JN_PENDING || !copy_done)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(copy_code == JN_OK);
    CHECK(copy_done);
    CHECK(std::string(text).find("Jocasta") != std::string::npos);

    jn_view_close(view);
    CHECK(jn_view_request_page_text(nullptr, 0) == 0);
    CHECK(jn_view_take_page_text(nullptr, 1, text, sizeof text).code == JN_ERR_INVALID);
    jn_close(lib);
}

TEST_CASE("C facade: save_image_edit writes a cleaned copy as a new document") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "lib").c_str(), &lib).code == JN_OK);

    std::string path = data_path("photo.png").string();
    const char* paths[] = {path.c_str()};
    REQUIRE(jn_import_paths(lib, paths, 1, 0, nullptr).code == JN_OK);
    for (int i = 0; i < 600 && jn_pending_jobs(lib) > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    jn_image_ops ops{};
    ops.enhance = 1;
    ops.clear_shadow = 1;
    ops.crop_x0 = 0.1f;
    ops.crop_y0 = 0.1f;
    ops.crop_x1 = 0.9f;
    ops.crop_y1 = 0.9f;
    uint64_t gen = 0;
    REQUIRE(jn_save_image_edit(lib, 1, &ops, &gen).code == JN_OK);
    REQUIRE(gen > 0);

    jn_id created = 0;
    for (int i = 0; i < 1200 && !created; i++) {
        jn_event events[16];
        int count = 0;
        if (jn_poll_events(lib, events, 16, &count).code != JN_OK) break;
        for (int k = 0; k < count; k++)
            if (events[k].type == JN_EVENT_INGEST_DONE && events[k].generation == gen) created = events[k].document_id;
        if (!created) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(created != 0);
    CHECK(created != 1);

    jn_doc doc{};
    REQUIRE(jn_get_doc(lib, created, &doc).code == JN_OK);
    CHECK(std::string(doc.mime) == "image/png");
    CHECK(std::string(doc.title) == "photo (edited)");
    CHECK(doc.size_bytes > 0);

    // The original is untouched.
    jn_doc original{};
    REQUIRE(jn_get_doc(lib, 1, &original).code == JN_OK);
    CHECK(std::string(original.title) == "photo");
    CHECK(std::string(original.mime) == "image/png");

    // Validation: bad ops, a missing document and a non-image are rejected.
    jn_image_ops bad = ops;
    bad.rotation = 45;
    uint64_t rejected = 99;
    CHECK(jn_save_image_edit(lib, 1, &bad, &rejected).code == JN_ERR_INVALID);
    CHECK(rejected == 0);
    CHECK(jn_save_image_edit(lib, 1, nullptr, &rejected).code == JN_ERR_INVALID);
    CHECK(jn_save_image_edit(lib, 999, &ops, &rejected).code == JN_ERR_NOT_FOUND);

    // Page corners, brightness and the separate enhance amount are validated
    // before any work starts.
    jn_image_ops flat = ops;
    flat.quad_x0 = flat.quad_y0 = flat.quad_x1 = flat.quad_y1 = 0.5f;
    flat.quad_x2 = flat.quad_y2 = flat.quad_x3 = flat.quad_y3 = 0.5f;
    CHECK(jn_save_image_edit(lib, 1, &flat, &rejected).code == JN_ERR_INVALID);
    jn_image_ops outside = ops;
    outside.quad_x2 = 1.5f;
    CHECK(jn_save_image_edit(lib, 1, &outside, &rejected).code == JN_ERR_INVALID);
    jn_image_ops dim = ops;
    dim.brightness = 2.0f;
    CHECK(jn_save_image_edit(lib, 1, &dim, &rejected).code == JN_ERR_INVALID);
    jn_image_ops over = ops;
    over.enhance_strength = -0.5f;
    CHECK(jn_save_image_edit(lib, 1, &over, &rejected).code == JN_ERR_INVALID);
    jn_image_ops too_many = ops;
    too_many.redact_count = 17;
    CHECK(jn_save_image_edit(lib, 1, &too_many, &rejected).code == JN_ERR_INVALID);
    jn_image_ops inverted = ops;
    inverted.redact_count = 1;
    inverted.redact_x0[0] = 0.6f;
    inverted.redact_x1[0] = 0.4f;
    inverted.redact_y1[0] = 0.5f;
    CHECK(jn_save_image_edit(lib, 1, &inverted, &rejected).code == JN_ERR_INVALID);

    // A preset replaces the cleaning and tone tools and keeps the geometry the
    // caller set, across the C boundary.
    jn_image_ops preset = ops;
    preset.rotation = 90;
    preset.quad_x0 = preset.quad_y0 = 0.1f;
    preset.quad_x1 = preset.quad_y1 = 0.9f;
    preset.quad_x2 = preset.quad_y2 = 0.1f;
    preset.quad_x3 = preset.quad_y3 = 0.9f;
    preset.crop_x0 = preset.crop_y0 = 0.05f;
    preset.crop_x1 = preset.crop_y1 = 0.95f;
    jn_apply_preset(&preset, JN_PRESET_RECEIPT);
    CHECK(preset.rotation == 90);
    CHECK(preset.quad_x1 == doctest::Approx(0.9f));
    CHECK(preset.crop_x1 == doctest::Approx(0.95f));
    CHECK(preset.clear_shadow == 1);
    CHECK(preset.strength == doctest::Approx(0.8f));
    CHECK(preset.enhance == 1);
    CHECK(preset.contrast == doctest::Approx(0.35f));
    CHECK(preset.sharpen == doctest::Approx(0.5f));
    CHECK(preset.output_mode == JN_MODE_ENHANCED);
    jn_apply_preset(&preset, 999);   // unknown falls back to Document
    CHECK(preset.clear_shadow == 1);
    CHECK(preset.strength == doctest::Approx(0.6f));
    CHECK(preset.rotation == 90);

    std::string pdf = data_path("sample.pdf").string();
    const char* pdf_paths[] = {pdf.c_str()};
    REQUIRE(jn_import_paths(lib, pdf_paths, 1, 0, nullptr).code == JN_OK);
    for (int i = 0; i < 600 && jn_pending_jobs(lib) > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    uint64_t search_gen = 0;
    REQUIRE(jn_search(lib, "invoice", 0, 10, &search_gen).code == JN_OK);
    jn_result_page* page = nullptr;
    for (int i = 0; i < 600 && !page; i++) {
        if (jn_search_page(lib, search_gen, &page).code == JN_OK) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(page);
    REQUIRE(jn_result_count(page) >= 1);
    jn_id pdf_id = jn_result_hit(page, 0)->id;
    jn_result_free(page);
    CHECK(jn_save_image_edit(lib, pdf_id, &ops, &rejected).code == JN_ERR_UNSUPPORTED);
    jn_close(lib);
}

TEST_CASE("C facade: selected images become one PDF") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "lib").c_str(), &lib).code == JN_OK);

    std::string path = data_path("photo.png").string();
    const char* paths[] = {path.c_str()};
    REQUIRE(jn_import_paths(lib, paths, 1, 0, nullptr).code == JN_OK);
    for (int i = 0; i < 600 && jn_pending_jobs(lib) > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    // Resolve the stored original the way the wizard does for a selection.
    char original[1024];
    REQUIRE(jn_doc_path(lib, 1, original, sizeof original).code == JN_OK);
    CHECK(std::filesystem::exists(original));
    char missing[64];
    CHECK(jn_doc_path(lib, 99, missing, sizeof missing).code == JN_ERR_NOT_FOUND);

    // The same image twice is a legitimate two-page PDF.
    jn_scan_page pages[2] = {};
    for (jn_scan_page& page : pages) {
        snprintf(page.path, sizeof page.path, "%s", original);
        page.ops.strength = 0.6f;
    }
    jn_pdf_options options = {};
    options.sizing = JN_PAGE_FIT;
    options.page_width_mm = 210.0f;
    options.page_height_mm = 297.0f;
    options.margin_mm = 10.0f;
    const char* tags[] = {"album"};
    uint64_t gen = 0;
    REQUIRE(jn_scan_to_pdf(lib, pages, 2, &options, "Album", 0, tags, 1, &gen).code == JN_OK);
    REQUIRE(gen > 0);

    int64_t created = 0;
    for (int i = 0; i < 1200 && !created; i++) {
        jn_event events[16];
        int count = 0;
        if (jn_poll_events(lib, events, 16, &count).code != JN_OK) break;
        for (int k = 0; k < count; k++)
            if (events[k].type == JN_EVENT_SCAN_DONE) created = events[k].document_id;
        if (!created) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(created != 0);

    jn_doc doc{};
    // The page count is written by a follow-up job, so poll for it.
    int page_count = 0;
    for (int i = 0; i < 600 && page_count == 0; i++) {
        if (jn_get_doc(lib, created, &doc).code == JN_OK) page_count = doc.page_count;
        if (page_count == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(page_count == 2);
    CHECK(std::string(doc.title) == "Album");
    CHECK(std::string(doc.mime) == "application/pdf");
    CHECK(doc.page_count == 2);
    CHECK(std::string(doc.tags).find("album") != std::string::npos);
    jn_close(lib);
}

TEST_CASE("C facade: scan_to_pdf_ex files one document per page") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "lib").c_str(), &lib).code == JN_OK);

    const auto first = dir.path / "first.png";
    const auto second = dir.path / "second.png";
    REQUIRE(jocasta::write_png_file(first, solid_bitmap(60, 80, 220, 40, 40)));
    REQUIRE(jocasta::write_png_file(second, solid_bitmap(80, 60, 40, 40, 220)));

    jn_scan_page pages[2] = {};
    snprintf(pages[0].path, sizeof pages[0].path, "%s", jocasta::path_to_utf8(first).c_str());
    snprintf(pages[1].path, sizeof pages[1].path, "%s", jocasta::path_to_utf8(second).c_str());

    jn_pdf_options options = {};
    options.sizing = JN_PAGE_FIT;
    options.page_width_mm = 210.0f;
    options.page_height_mm = 297.0f;
    options.margin_mm = 10.0f;
    const char* tags[] = {"split"};

    uint64_t gen = 0;
    REQUIRE(jn_scan_to_pdf_ex(lib, pages, 2, &options, "Album", 0, tags, 1, &gen, 1).code == JN_OK);
    REQUIRE(gen > 0);

    const auto events = poll_scan_done(lib, gen);
    REQUIRE(events.size() == 2);
    CHECK(events[0].code == 0);
    CHECK(events[0].current == 1);
    CHECK(events[0].total == 2);
    CHECK(events[1].code == 0);
    CHECK(events[1].current == 2);
    CHECK(events[1].total == 2);
    CHECK(events[0].document_id != events[1].document_id);

    jn_doc first_doc{};
    jn_doc second_doc{};
    REQUIRE(jn_get_doc(lib, events[0].document_id, &first_doc).code == JN_OK);
    REQUIRE(jn_get_doc(lib, events[1].document_id, &second_doc).code == JN_OK);
    CHECK(std::string(first_doc.title) == "Album 1");
    CHECK(std::string(second_doc.title) == "Album 2");
    jn_close(lib);
}

TEST_CASE("C facade: scan validation rejects bad operations and arguments") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "lib").c_str(), &lib).code == JN_OK);

    std::string path = data_path("photo.png").string();
    jn_scan_page page = {};
    snprintf(page.path, sizeof page.path, "%s", path.c_str());
    jn_pdf_options options = {};
    uint64_t gen = 123;

    page.ops.rotation = 45;
    CHECK(jn_scan_to_pdf_ex(lib, &page, 1, &options, "x", 0, nullptr, 0, &gen, 0).code == JN_ERR_INVALID);
    CHECK(gen == 0);

    page.ops = {};
    page.ops.region_x0 = 0.1f;   // partially set
    CHECK(jn_scan_to_pdf_ex(lib, &page, 1, &options, "x", 0, nullptr, 0, &gen, 0).code == JN_ERR_INVALID);

    page.ops = {};
    page.ops.region_x0 = 0.5f;
    page.ops.region_y0 = 0.0f;
    page.ops.region_x1 = 1.5f;   // outside 0..1
    page.ops.region_y1 = 1.0f;
    CHECK(jn_scan_to_pdf_ex(lib, &page, 1, &options, "x", 0, nullptr, 0, &gen, 0).code == JN_ERR_INVALID);

    page.ops = {};
    page.ops.crop_x0 = 0.5f;
    page.ops.crop_y0 = 0.5f;
    page.ops.crop_x1 = 0.4f;     // x1 <= x0
    page.ops.crop_y1 = 1.0f;
    CHECK(jn_scan_to_pdf_ex(lib, &page, 1, &options, "x", 0, nullptr, 0, &gen, 0).code == JN_ERR_INVALID);

    page.ops = {};
    page.ops.strength = std::nanf("");
    CHECK(jn_scan_to_pdf_ex(lib, &page, 1, &options, "x", 0, nullptr, 0, &gen, 0).code == JN_ERR_INVALID);

    page.ops = {};
    CHECK(jn_scan_to_pdf_ex(nullptr, &page, 1, &options, "x", 0, nullptr, 0, &gen, 0).code == JN_ERR_INVALID);
    CHECK(jn_scan_to_pdf_ex(lib, nullptr, 1, &options, "x", 0, nullptr, 0, &gen, 0).code == JN_ERR_INVALID);
    CHECK(jn_scan_to_pdf_ex(lib, &page, 1, &options, "x", 0, nullptr, 0, nullptr, 0).code == JN_ERR_INVALID);

    jn_bitmap bmp = {};
    CHECK(jn_scan_preview(lib, nullptr, 100, &bmp).code == JN_ERR_INVALID);
    CHECK(jn_scan_preview(lib, &page, 100, nullptr).code == JN_ERR_INVALID);
    jn_close(lib);
}

TEST_CASE("C facade: detect_regions validates, zeroes the count and truncates") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "lib").c_str(), &lib).code == JN_OK);

    const auto scene_path = dir.path / "two-sheets.png";
    REQUIRE(jocasta::write_png_file(scene_path, two_sheet_scene()));
    jn_scan_page page = {};
    snprintf(page.path, sizeof page.path, "%s", jocasta::path_to_utf8(scene_path).c_str());
    jn_rect rects[8] = {};

    int count = -1;
    REQUIRE(jn_detect_regions(lib, &page, 0.5f, rects, 8, &count).code == JN_OK);
    CHECK(count == 2);
    CHECK(rects[0].width > 0.0f);
    CHECK(rects[0].x < rects[1].x);

    int capped = -1;
    REQUIRE(jn_detect_regions(lib, &page, 0.5f, rects, 1, &capped).code == JN_OK);
    CHECK(capped == 1);

    count = 77;
    CHECK(jn_detect_regions(lib, &page, std::nanf(""), rects, 8, &count).code == JN_ERR_INVALID);
    CHECK(count == 0);

    count = 77;
    CHECK(jn_detect_regions(lib, &page, 0.5f, nullptr, 8, &count).code == JN_ERR_INVALID);
    CHECK(count == 0);

    page.ops.rotation = 45;
    count = 77;
    CHECK(jn_detect_regions(lib, &page, 0.5f, rects, 8, &count).code == JN_ERR_INVALID);
    CHECK(count == 0);

    page.ops = {};
    CHECK(jn_detect_regions(lib, &page, 0.5f, rects, 8, nullptr).code == JN_ERR_INVALID);
    CHECK(jn_detect_regions(lib, nullptr, 0.5f, rects, 8, &count).code == JN_ERR_INVALID);
    jn_close(lib);
}

TEST_CASE("C facade: a failed library switch keeps the current library usable") {
    TempDir dir;
    const auto current = dir.path / "current";
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(current).c_str(), &lib).code == JN_OK);

    const auto invalid = dir.path / "not-a-library";
    { std::ofstream out(invalid); out << "not a folder"; }

    const std::string invalid_utf8 = jocasta::path_to_utf8(invalid);
    CHECK(jn_switch_library(lib, invalid_utf8.c_str()).code != JN_OK);

    // The previous library was reopened, so root, reads and job counts answer.
    CHECK(std::string(jn_library_root(lib)) == jocasta::path_to_utf8(current));
    CHECK(jn_pending_jobs(lib) == 0);
    jn_doc doc{};
    CHECK(jn_get_doc(lib, 1, &doc).code == JN_ERR_NOT_FOUND);
    jn_category cats[4];
    int count = -1;
    CHECK(jn_list_categories(lib, cats, 4, &count).code == JN_OK);
    CHECK(count == 0);

    // The handle stays usable for a later switch.
    const auto other = dir.path / "other";
    REQUIRE(jn_switch_library(lib, jocasta::path_to_utf8(other).c_str()).code == JN_OK);
    CHECK(jn_pending_jobs(lib) == 0);
    CHECK(jn_get_doc(lib, 1, &doc).code == JN_ERR_NOT_FOUND);
    jn_close(lib);
}

TEST_CASE("C facade: locale, tag identity and the shared category assignment") {
    TempDir dir;
    const std::string root = jocasta::path_to_utf8(dir.path / "library");
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(root.c_str(), &lib).code == JN_OK);

    std::string path = data_path("sample.pdf").string();
    const char* paths[] = {path.c_str()};
    uint64_t batch = 0;
    REQUIRE(jn_import_paths(lib, paths, 1, 0, &batch).code == JN_OK);
    bool done = false;
    for (int i = 0; i < 600 && !done; i++) {
        jn_event events[32];
        int count = 0;
        if (jn_poll_events(lib, events, 32, &count).code != JN_OK) break;
        for (int k = 0; k < count; k++)
            if (events[k].type == JN_EVENT_INGEST_DONE) done = true;
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(done);
    for (int i = 0; i < 600 && jn_pending_jobs(lib) > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    uint64_t gen = 0;
    REQUIRE(jn_search(lib, "", 0, 10, &gen).code == JN_OK);
    jn_result_page* page = nullptr;
    for (int i = 0; i < 600 && !page; i++) {
        if (jn_search_page(lib, gen, &page).code == JN_OK) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(page);
    REQUIRE(jn_result_count(page) >= 1);
    const jn_id document_id = jn_result_hit(page, 0)->id;
    jn_result_free(page);

    CHECK(std::string(jn_locale(lib)) == "en");
    CHECK(jn_locale_rtl(lib) == 0);
    REQUIRE(jn_set_locale(lib, "fa").code == JN_OK);
    CHECK(std::string(jn_locale(lib)) == "fa");
    CHECK(jn_locale_rtl(lib) == 1);
    REQUIRE(jn_set_calendar(lib, "jalali").code == JN_OK);
    CHECK(std::string(jn_calendar(lib)) == "jalali");

    char text[128] = {0};
    REQUIRE(jn_format_date(lib, "2024-03-20", 0, text, sizeof text).code == JN_OK);
    CHECK(std::string(text) == "۱۴۰۳-۰۱-۰۱");
    REQUIRE(jn_format_number(lib, 1234, text, sizeof text).code == JN_OK);
    CHECK(std::string(text) == "۱٬۲۳۴");

    char normalized[128] = {0};
    REQUIRE(jn_normalize_tag("كتاب", normalized, sizeof normalized).code == JN_OK);
    char persian[128] = {0};
    REQUIRE(jn_normalize_tag("کتاب", persian, sizeof persian).code == JN_OK);
    CHECK(std::string(normalized) == std::string(persian));

    jn_id category = 0;
    REQUIRE(jn_create_category(lib, "Archive", 0, &category).code == JN_OK);
    REQUIRE(jn_assign_category(lib, document_id, category).code == JN_OK);
    jn_doc doc{};
    REQUIRE(jn_get_doc(lib, document_id, &doc).code == JN_OK);
    CHECK(doc.category_id == category);
    CHECK(jn_assign_category(lib, 999999, category).code == JN_ERR_NOT_FOUND);
    CHECK(jn_assign_category(lib, document_id, 999999).code == JN_ERR_NOT_FOUND);

    // Delete impact, rename and delete share the core operations.
    jn_id parent = 0;
    REQUIRE(jn_create_category(lib, "Parent", 0, &parent).code == JN_OK);
    jn_id child = 0;
    REQUIRE(jn_create_category(lib, "Child", category, &child).code == JN_OK);
    REQUIRE(jn_rename_category(lib, category, "Filed").code == JN_OK);
    jn_category cats[16];
    int ncats = 0;
    REQUIRE(jn_list_categories(lib, cats, 16, &ncats).code == JN_OK);
    bool saw_rename = false;
    for (int i = 0; i < ncats; i++)
        if (cats[i].id == category) saw_rename = std::string(cats[i].name) == "Filed";
    CHECK(saw_rename);

    jn_category_impact impact{};
    REQUIRE(jn_category_delete_impact(lib, category, &impact).code == JN_OK);
    CHECK(impact.document_count == 1);
    CHECK(impact.child_count == 1);
    CHECK(impact.system == 0);
    CHECK(jn_category_delete_impact(lib, 999999, &impact).code == JN_ERR_NOT_FOUND);

    REQUIRE(jn_delete_category(lib, category).code == JN_OK);
    REQUIRE(jn_get_doc(lib, document_id, &doc).code == JN_OK);
    CHECK(doc.category_id == 0);   // root category: documents go to Uncategorized
    REQUIRE(jn_list_categories(lib, cats, 16, &ncats).code == JN_OK);
    bool child_at_root = false;
    for (int i = 0; i < ncats; i++)
        if (cats[i].id == child) child_at_root = cats[i].parent_id == 0;
    CHECK(child_at_root);
    CHECK(jn_create_category(lib, "Uncategorized", 0, &child).code == JN_ERR_INVALID);

    jn_id alpha = 0, beta = 0;
    REQUIRE(jn_ensure_tag(lib, "Alpha", &alpha).code == JN_OK);
    REQUIRE(jn_ensure_tag(lib, "Beta", &beta).code == JN_OK);
    const char* names[] = {"Alpha", "Beta"};
    REQUIRE(jn_set_tags(lib, document_id, names, 2).code == JN_OK);
    CHECK(jn_rename_tag(lib, alpha, "Beta").code == JN_ERR_EXISTS);
    REQUIRE(jn_rename_tag(lib, alpha, "Gamma").code == JN_OK);

    jn_tag tags[16];
    int ntags = 0;
    REQUIRE(jn_list_tags(lib, tags, 16, &ntags).code == JN_OK);
    jn_id gamma = 0;
    bool saw_gamma = false, saw_alpha = false, saw_beta = false;
    for (int i = 0; i < ntags; i++) {
        if (std::string(tags[i].name) == "Gamma") gamma = tags[i].id;
        saw_gamma = std::string(tags[i].name) == "Gamma" || saw_gamma;
        saw_alpha = std::string(tags[i].name) == "Alpha" || saw_alpha;
        saw_beta = std::string(tags[i].name) == "Beta" || saw_beta;
    }
    CHECK(saw_gamma);
    CHECK(!saw_alpha);
    CHECK(saw_beta);
    CHECK(jn_get_doc(lib, document_id, &doc).code == JN_OK);
    CHECK(std::string(doc.tags).find("Gamma") != std::string::npos);

    REQUIRE(jn_delete_tag(lib, gamma).code == JN_OK);
    CHECK(jn_get_doc(lib, document_id, &doc).code == JN_OK);
    CHECK(std::string(doc.tags).find("Gamma") == std::string::npos);
    CHECK(std::string(doc.tags).find("Beta") != std::string::npos);

    jn_close(lib);
    REQUIRE(jn_open(root.c_str(), &lib).code == JN_OK);
    CHECK(std::string(jn_locale(lib)) == "fa");
    CHECK(std::string(jn_calendar(lib)) == "jalali");
    jn_close(lib);
}

TEST_CASE("C facade: filtered search validates its facet counts") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "lib").c_str(), &lib).code == JN_OK);

    uint64_t generation = 0;
    jn_search_filter bad{};
    bad.category_count = -1;
    CHECK(jn_search_filtered(lib, "", 0, 10, &bad, nullptr, &generation).code == JN_ERR_INVALID);

    bad = {};
    bad.tag_count = 1;   // count without an array
    CHECK(jn_search_filtered(lib, "", 0, 10, &bad, nullptr, &generation).code == JN_ERR_INVALID);

    jn_search_filter empty{};
    CHECK(jn_search_filtered(lib, "", 0, 10, &empty, nullptr, &generation).code == JN_OK);
    CHECK(generation > 0);
    CHECK(jn_search_filtered(lib, "", 0, 10, nullptr, nullptr, &generation).code == JN_OK);
    CHECK(generation > 0);

    jn_close(lib);
}
