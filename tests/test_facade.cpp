#include "doctest.h"

#include <chrono>
#include <thread>

#include "jocasta_api.h"
#include "test_util.h"

using namespace jocasta::test;

TEST_CASE("C facade: open, import, search, view") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open((dir.path / "lib").c_str(), &lib).code == JN_OK);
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

    jn_view_close(view);
    jn_close(lib);
}

TEST_CASE("C facade: selected images become one PDF") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open((dir.path / "lib").c_str(), &lib).code == JN_OK);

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
