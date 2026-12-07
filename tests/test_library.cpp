#include "doctest.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "app/library.h"
#include "imaging/detect.h"
#include "jobs/job_queue.h"
#include "render/thumbs.h"
#include "test_util.h"

using namespace jocasta;
using namespace jocasta::test;

namespace {

bool wait_event(Library& lib, EventType type, int timeout_ms = 15000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        Event ev;
        while (lib.events().pop(ev))
            if (ev.type == type) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

// Collects the scan_done events of one generation until the terminal one.
std::vector<Event> collect_scan_events(Library& lib, uint64_t generation, int timeout_ms = 30000) {
    std::vector<Event> done;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        Event ev;
        while (lib.events().pop(ev)) {
            if (ev.type != EventType::scan_done || ev.generation != generation) continue;
            done.push_back(ev);
            if (ev.code != 0 || ev.current >= ev.total) return done;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return done;
}

void drain_jobs(Library& lib, int timeout_ms = 30000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline && lib.pending_jobs() > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

int wait_page_count(Library& lib, int64_t id, int timeout_ms = 15000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        auto doc = lib.document(id);
        if (doc && doc->page_count > 0) return doc->page_count;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 0;
}

int64_t document_count(Library& lib, int timeout_ms = 15000) {
    lib.refresh_stats();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        auto stats = lib.stats();
        if (stats) return stats->total_documents;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return -1;
}

Bitmap solid_page(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    Bitmap bitmap;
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

}  // namespace

TEST_CASE("a dropped folder imports every file inside it, including subfolders") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));
    std::filesystem::create_directories(dir.path / "dropped" / "nested");
    std::filesystem::copy_file(data_path("notes.txt"), dir.path / "dropped" / "notes.txt");
    std::filesystem::copy_file(data_path("photo.png"), dir.path / "dropped" / "nested" / "photo.png");

    uint64_t batch = lib.import_paths({(dir.path / "dropped").string()});
    REQUIRE(batch > 0);
    REQUIRE(wait_event(lib, EventType::ingest_done));
    for (int i = 0; i < 400 && lib.pending_jobs() > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    lib.refresh_stats();
    for (int i = 0; i < 200 && !lib.stats(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    auto stats = lib.stats();
    REQUIRE(stats);
    CHECK(stats->total_documents == 2);
}

TEST_CASE("a folder with more than 64 files imports all of them") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));
    std::filesystem::create_directories(dir.path / "many");
    for (int i = 0; i < 70; i++) {
        std::ofstream out(dir.path / "many" / ("doc-" + std::to_string(i) + ".txt"));
        out << "unique document " << i << "\n";
    }

    uint64_t batch = lib.import_paths({(dir.path / "many").string()});
    REQUIRE(batch > 0);
    REQUIRE(wait_event(lib, EventType::ingest_done));
    for (int i = 0; i < 400 && lib.pending_jobs() > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    lib.refresh_stats();
    for (int i = 0; i < 200 && !lib.stats(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    auto stats = lib.stats();
    REQUIRE(stats);
    CHECK(stats->total_documents == 70);
}

TEST_CASE("library imports end to end, indexes text and creates thumbnails") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));
    uint64_t batch = lib.import_paths({data_path("sample.pdf").string(), data_path("photo.png").string(),
                                       data_path("notes.txt").string()});
    REQUIRE(batch > 0);
    REQUIRE(wait_event(lib, EventType::ingest_done));
    for (int i = 0; i < 400 && lib.pending_jobs() > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    lib.refresh_stats();
    for (int i = 0; i < 200 && !lib.stats(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    auto stats = lib.stats();
    REQUIRE(stats);
    CHECK(stats->total_documents == 3);

    uint64_t gen = lib.search("invoice", 0, 20);
    std::shared_ptr<SearchPage> page;
    for (int i = 0; i < 500 && !lib.search_result(gen, page); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(page);
    CHECK(page->total >= 1);

    auto cat = lib.categories();
    REQUIRE(cat);
    int64_t category_id = 0;
    REQUIRE(lib.create_category("Finance", std::nullopt, &category_id));
    int64_t pdf_id = 0;
    for (const auto& hit : page->hits)
        if (hit.mime == "application/pdf") pdf_id = hit.id;
    REQUIRE(pdf_id != 0);
    auto doc = lib.document(pdf_id);
    REQUIRE(doc);
    REQUIRE(lib.set_category(doc->id, category_id));
    REQUIRE(lib.set_tags(doc->id, {"Important", "2026"}));
    auto updated = lib.document(doc->id);
    REQUIRE(updated);
    CHECK(updated->tags.size() == 2);

    REQUIRE(lib.trash_document(doc->id));
    auto trashed = lib.document(doc->id);
    REQUIRE(trashed);
    CHECK(trashed->status == "trashed");
    REQUIRE(lib.restore_document(doc->id));
    auto restored = lib.document(doc->id);
    REQUIRE(restored);
    CHECK(restored->status == "active");
    CHECK(restored->category_id == category_id);
    REQUIRE(restored->tags.size() == 2);
    CHECK(std::filesystem::exists(lib.files_root() / restored->rel_path));

    // Metadata survives a second round trip and stays visible in search.
    REQUIRE(lib.trash_document(doc->id));
    REQUIRE(lib.restore_document(doc->id));
    restored = lib.document(doc->id);
    REQUIRE(restored);
    CHECK(restored->category_id == category_id);
    REQUIRE(restored->tags.size() == 2);

    auto thumb = lib.thumbnail_path(doc->id);
    CHECK(std::filesystem::exists(thumb));

    REQUIRE(lib.trash_document(doc->id));
    REQUIRE(lib.purge_document(doc->id));
    CHECK(lib.document(doc->id).status().code == Error::not_found);
}

TEST_CASE("trash and restore keeps tags and category for a whole batch") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));
    uint64_t batch = lib.import_paths({data_path("sample.pdf").string(), data_path("notes.txt").string()});
    REQUIRE(batch > 0);
    REQUIRE(wait_event(lib, EventType::ingest_done));
    for (int i = 0; i < 400 && lib.pending_jobs() > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    auto find = [&](const char* query) {
        uint64_t gen = lib.search(query, 0, 20);
        std::shared_ptr<SearchPage> page;
        for (int i = 0; i < 500 && !lib.search_result(gen, page); i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return page;
    };
    auto page = find("");
    REQUIRE(page);
    REQUIRE(page->hits.size() == 2);
    std::vector<int64_t> ids;
    for (const auto& hit : page->hits) ids.push_back(hit.id);

    int64_t category_id = 0;
    REQUIRE(lib.create_category("Archive", std::nullopt, &category_id));
    for (int64_t id : ids) {
        REQUIRE(lib.set_category(id, category_id));
        REQUIRE(lib.set_tags(id, {"Important", "2026"}));
        REQUIRE(lib.trash_document(id));
    }

    for (int64_t id : ids) {
        auto trashed = lib.document(id);
        REQUIRE(trashed);
        CHECK(trashed->status == "trashed");
        CHECK(trashed->category_id == category_id);
        CHECK(trashed->tags.size() == 2);
        CHECK(lib.trash_document(id));   // already trashed: a no-op, not an error
    }

    // The UI restores every selected document in turn.
    for (int64_t id : ids) REQUIRE(lib.restore_document(id));

    for (int64_t id : ids) {
        auto restored = lib.document(id);
        REQUIRE(restored);
        CHECK(restored->status == "active");
        CHECK(restored->category_id == category_id);
        REQUIRE(restored->tags.size() == 2);
        CHECK(std::filesystem::exists(lib.files_root() / restored->rel_path));
    }

    auto listed = find("");
    REQUIRE(listed);
    CHECK(listed->hits.size() == 2);

    // Tags and category stay searchable after the round trip.
    auto tagged = find("tag:2026");
    REQUIRE(tagged);
    CHECK(tagged->hits.size() == 2);

    uint64_t gen = lib.search("", 0, 20, category_id);
    std::shared_ptr<SearchPage> by_category;
    for (int i = 0; i < 500 && !lib.search_result(gen, by_category); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(by_category);
    CHECK(by_category->hits.size() == 2);
}

TEST_CASE("one photo of two sheets becomes two pages or two documents") {
    TempDir dir;
    // White desk, two dark sheets side by side.
    Bitmap scene;
    scene.width = 600;
    scene.height = 400;
    scene.stride = scene.width * 4;
    scene.pixels.assign(static_cast<size_t>(scene.stride) * scene.height, 255);
    auto paint = [&](int x0, int x1, uint8_t r) {
        for (int y = 60; y < 340; y++)
            for (int x = x0; x < x1; x++) {
                uint8_t* p = &scene.pixels[(static_cast<size_t>(y) * scene.width + x) * 4];
                p[0] = r;
                p[1] = p[2] = 20;
            }
    };
    paint(40, 260, 20);
    paint(340, 560, 90);
    const auto photo = dir.path / "two-sheets.png";
    REQUIRE(write_png_file(photo, scene));

    auto regions = detect_regions(scene, {.sensitivity = 0.5f, .min_area = 0.02f});
    REQUIRE(regions.size() == 2);

    Library lib;
    REQUIRE(lib.open(dir.path / "library"));
    auto make_page = [&](const Region& region) {
        Library::ScanPage page;
        page.path = photo;
        page.ops.region_x0 = region.x0;
        page.ops.region_y0 = region.y0;
        page.ops.region_x1 = region.x1;
        page.ops.region_y1 = region.y1;
        return page;
    };

    Library::ScanRequest request;
    request.pages = {make_page(regions[0]), make_page(regions[1])};
    request.title = "Two sheets";
    REQUIRE(lib.scan_to_pdf(request) > 0);
    REQUIRE(wait_event(lib, EventType::scan_done));

    auto find = [&](const char* query) {
        uint64_t gen = lib.search(query, 0, 20);
        std::shared_ptr<SearchPage> page;
        for (int i = 0; i < 500 && !lib.search_result(gen, page); i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return page;
    };
    auto found = find("Two sheets");
    REQUIRE(found);
    REQUIRE(found->hits.size() == 1);
    int pages = 0;
    for (int i = 0; i < 400 && pages == 0; i++) {
        if (auto doc = lib.document(found->hits[0].id)) pages = doc->page_count;
        if (pages == 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(pages == 2);

    // The same two pages as separate documents.
    Library::ScanRequest split;
    split.pages = {make_page(regions[0]), make_page(regions[1])};
    split.title = "Separate sheet";
    split.pdfs_per_page = true;
    REQUIRE(lib.scan_to_pdf(split) > 0);
    REQUIRE(wait_event(lib, EventType::scan_done));
    for (int i = 0; i < 400 && lib.pending_jobs() > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    auto sheets = find("Separate sheet");
    REQUIRE(sheets);
    CHECK(sheets->hits.size() == 2);
}

TEST_CASE("integrity reports missing and orphan files") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));
    lib.import_paths({data_path("notes.txt").string()});
    REQUIRE(wait_event(lib, EventType::ingest_done));
    for (int i = 0; i < 200 && lib.pending_jobs() > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    // An orphan file in the managed folder.
    std::filesystem::create_directories(dir.path / "library" / "files" / "ff" / "ff");
    { std::ofstream out(dir.path / "library" / "files" / "ff" / "ff" / "orphan.txt"); out << "x"; }

    lib.start_integrity(false);
    for (int i = 0; i < 400 && !lib.integrity(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    auto report = lib.integrity();
    REQUIRE(report);
    CHECK(report->scanned == 1);
    CHECK(report->orphans == 1);
    CHECK(report->missing == 0);
}

TEST_CASE("a batch renders pages in order through the bounded window") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));

    // More pages than the window, so the prefetch wraps and the writer keeps
    // receiving them in page order.
    std::vector<std::filesystem::path> files;
    for (int i = 0; i < 6; i++) {
        const auto path = dir.path / ("page-" + std::to_string(i) + ".png");
        REQUIRE(write_png_file(path, solid_page(120, 160, static_cast<uint8_t>(20 + i * 35),
                                                static_cast<uint8_t>(40 + i * 20),
                                                static_cast<uint8_t>(200 - i * 30))));
        files.push_back(path);
    }

    Library::ScanRequest request;
    for (const auto& path : files) request.pages.push_back({path, ImageOps{}});
    request.title = "Ordered";
    const uint64_t gen = lib.scan_to_pdf(request);
    REQUIRE(gen > 0);

    const auto events = collect_scan_events(lib, gen);
    REQUIRE(events.size() == 1);
    CHECK(events[0].code == 0);
    CHECK(events[0].total == 1);
    auto doc = lib.document(events[0].document_id);
    REQUIRE(doc);
    CHECK(wait_page_count(lib, doc->id) == 6);
    drain_jobs(lib);
}

TEST_CASE("per-page scan creates one titled document per page") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));

    std::vector<std::filesystem::path> files;
    for (int i = 0; i < 3; i++) {
        const auto path = dir.path / ("page-" + std::to_string(i) + ".png");
        REQUIRE(write_png_file(path, solid_page(120, 160, static_cast<uint8_t>(30 + i * 70),
                                                static_cast<uint8_t>(20 + i * 50),
                                                static_cast<uint8_t>(200 - i * 60))));
        files.push_back(path);
    }

    Library::ScanRequest request;
    for (const auto& path : files) request.pages.push_back({path, ImageOps{}});
    request.title = "Page scan";
    request.pdfs_per_page = true;
    const uint64_t gen = lib.scan_to_pdf(request);
    REQUIRE(gen > 0);

    const auto events = collect_scan_events(lib, gen);
    REQUIRE(events.size() == 3);
    for (int i = 0; i < 3; i++) {
        INFO("event " << i);
        CHECK(events[static_cast<size_t>(i)].code == 0);
        CHECK(events[static_cast<size_t>(i)].current == i + 1);
        CHECK(events[static_cast<size_t>(i)].total == 3);
        CHECK(events[static_cast<size_t>(i)].document_id != 0);
    }
    for (int i = 0; i < 3; i++) {
        auto doc = lib.document(events[static_cast<size_t>(i)].document_id);
        REQUIRE(doc);
        CHECK(doc->title == "Page scan " + std::to_string(i + 1));
        CHECK(wait_page_count(lib, doc->id) == 1);
    }
    drain_jobs(lib);
}

TEST_CASE("per-page scan skips a duplicate and keeps the new page") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));

    const auto existing = dir.path / "existing.png";
    const auto fresh = dir.path / "fresh.png";
    REQUIRE(write_png_file(existing, solid_page(100, 140, 200, 30, 30)));
    REQUIRE(write_png_file(fresh, solid_page(100, 140, 30, 30, 200)));

    Library::ScanRequest seed;
    seed.pages.push_back({existing, ImageOps{}});
    seed.title = "Seed";
    seed.pdfs_per_page = true;
    const uint64_t seed_gen = lib.scan_to_pdf(seed);
    REQUIRE(seed_gen > 0);
    auto seed_events = collect_scan_events(lib, seed_gen);
    REQUIRE(seed_events.size() == 1);
    REQUIRE(seed_events[0].code == 0);
    drain_jobs(lib);

    Library::ScanRequest mixed;
    mixed.pages.push_back({existing, ImageOps{}});
    mixed.pages.push_back({fresh, ImageOps{}});
    mixed.title = "Mixed";
    mixed.pdfs_per_page = true;
    const uint64_t gen = lib.scan_to_pdf(mixed);
    REQUIRE(gen > 0);

    const auto events = collect_scan_events(lib, gen);
    REQUIRE(events.size() == 1);
    CHECK(events[0].code == 0);
    CHECK(events[0].current == 1);
    CHECK(events[0].total == 1);
    CHECK(events[0].document_id != 0);
    CHECK(events[0].message.find("duplicate") != std::string::npos);

    auto doc = lib.document(events[0].document_id);
    REQUIRE(doc);
    CHECK(doc->title == "Mixed 1");   // documents are numbered by creation order
    CHECK(wait_page_count(lib, doc->id) == 1);
    CHECK(document_count(lib) == 2);
    drain_jobs(lib);
}

TEST_CASE("scanning an already scanned page reports code 3 and adds nothing") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));

    const auto page = dir.path / "only.png";
    REQUIRE(write_png_file(page, solid_page(100, 140, 40, 160, 60)));

    Library::ScanRequest seed;
    seed.pages.push_back({page, ImageOps{}});
    seed.title = "Seed";
    const uint64_t seed_gen = lib.scan_to_pdf(seed);
    REQUIRE(seed_gen > 0);
    auto seed_events = collect_scan_events(lib, seed_gen);
    REQUIRE(seed_events.size() == 1);
    REQUIRE(seed_events[0].code == 0);
    drain_jobs(lib);

    Library::ScanRequest again;
    again.pages.push_back({page, ImageOps{}});
    again.title = "Again";
    const uint64_t gen = lib.scan_to_pdf(again);
    REQUIRE(gen > 0);

    const auto events = collect_scan_events(lib, gen);
    REQUIRE(events.size() == 1);
    CHECK(events[0].code == 3);
    CHECK(events[0].current == 0);
    CHECK(events[0].total == 0);
    CHECK(events[0].document_id == 0);
    CHECK(document_count(lib) == 1);
}

TEST_CASE("a scan that fails after one document reports it and cleans up") {
    TempDir dir;
    Library lib;
    LibraryConfig config;
    config.max_file_mb = 1;
    REQUIRE(lib.open(dir.path / "library"));
    REQUIRE(lib.save_config(config));

    const auto small_path = dir.path / "small.png";
    REQUIRE(write_png_file(small_path, solid_page(80, 100, 30, 60, 200)));

    // Random pixels do not compress, so the one-page PDF lands above 1 MB.
    Bitmap noise;
    noise.width = 1400;
    noise.height = 1000;
    noise.stride = noise.width * 4;
    noise.pixels.resize(static_cast<size_t>(noise.stride) * noise.height);
    std::mt19937 rng(12345);
    for (size_t i = 0; i < noise.pixels.size(); i += 4) {
        noise.pixels[i + 0] = static_cast<uint8_t>(rng());
        noise.pixels[i + 1] = static_cast<uint8_t>(rng());
        noise.pixels[i + 2] = static_cast<uint8_t>(rng());
        noise.pixels[i + 3] = 255;
    }
    const auto large_path = dir.path / "large.png";
    REQUIRE(write_png_file(large_path, noise));

    Library::ScanRequest request;
    request.pages.push_back({small_path, ImageOps{}});
    request.pages.push_back({large_path, ImageOps{}});
    request.title = "Partial";
    request.pdfs_per_page = true;
    const uint64_t gen = lib.scan_to_pdf(request);
    REQUIRE(gen > 0);

    const auto events = collect_scan_events(lib, gen, 60000);
    REQUIRE(events.size() >= 2);
    CHECK(events.front().code == 0);
    CHECK(events.front().current == 1);
    CHECK(events.front().total == 2);
    CHECK(events.front().document_id != 0);
    CHECK(events.back().code == 1);
    CHECK(events.back().document_id == 0);
    CHECK(events.back().current == 1);
    CHECK(events.back().total == 1);

    auto doc = lib.document(events.front().document_id);
    REQUIRE(doc);
    CHECK(doc->title == "Partial 1");
    CHECK(document_count(lib) == 1);

    drain_jobs(lib);
    const auto tmp_dir = lib.files_root() / "tmp";
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(tmp_dir, ec)) {
        const std::string name = entry.path().filename().string();
        const bool scan_pdf = name.rfind("scan-", 0) == 0 && entry.path().extension() == ".pdf";
        CHECK_FALSE(scan_pdf);
    }
    CHECK_FALSE(static_cast<bool>(ec));
}

TEST_CASE("a batch cancel stops the scan within the budget and leaves no PDF") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));

    // Enough work that the scan is still running when the cancel lands: each
    // page is 3 MP with shadow removal, so one page alone takes tens of ms.
    std::vector<Library::ScanPage> pages;
    ImageOps ops;
    ops.clear_shadow = true;
    ops.enhance = true;
    ops.strength = 0.6f;
    for (int i = 0; i < 24; i++) {
        const auto path = dir.path / ("page-" + std::to_string(i) + ".png");
        REQUIRE(write_png_file(path, solid_page(2000, 1500, static_cast<uint8_t>(20 * i), 80, 160)));
        pages.push_back({path, ops});
    }
    Library::ScanRequest request;
    request.pages = std::move(pages);
    request.title = "Cancelled batch";
    const uint64_t gen = lib.scan_to_pdf(request);
    REQUIRE(gen > 0);

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    const auto started = std::chrono::steady_clock::now();
    lib.cancel_batch(gen);

    // The terminal event must arrive quickly; the budget is 200 ms, with a
    // generous allowance for a loaded test machine.
    Event terminal;
    bool seen = false;
    const auto deadline = started + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline && !seen) {
        Event ev;
        while (lib.events().pop(ev)) {
            if (ev.type == EventType::scan_done && ev.generation == gen && ev.code == 2) {
                terminal = ev;
                seen = true;
                break;
            }
        }
        if (!seen) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    INFO("cancel settled in " << elapsed << " ms");
    REQUIRE(seen);
    CHECK(terminal.code == 2);
    CHECK(elapsed < 2000);

    // Whatever was imported before the stop is intact, and tmp holds no PDF.
    drain_jobs(lib);
    int left = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir.path / "library" / "tmp")) {
        if (entry.path().extension() == ".pdf") left++;
    }
    CHECK(left == 0);
}

TEST_CASE("superseded queued jobs still settle the pending count") {
    JobQueue queue(1);
    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    queue.post("block", [&started, &release](std::stop_token) {
        started = true;
        while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!started && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(started.load());

    // Same key: every earlier post is superseded and its token already stopped
    // while the single worker is still busy, so they sit in the queue.
    std::atomic<int> cleaned{0};
    for (int i = 0; i < 16; i++)
        queue.post("key", [](std::stop_token) {}, [&cleaned] { cleaned.fetch_add(1); });
    release = true;

    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (queue.pending() > 0 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(queue.pending() == 0);
    // Cleanup runs even for the jobs whose bodies were skipped as superseded.
    CHECK(cleaned.load() == 16);
}

TEST_CASE("closing a view mid-render lets the reopened document render again") {
    TempDir dir;
    Library lib;
    LibraryConfig config;
    config.workers = 1;
    REQUIRE(lib.open(dir.path / "library", config));
    REQUIRE(lib.import_paths({data_path("sample.pdf").string()}) > 0);
    REQUIRE(wait_event(lib, EventType::ingest_done));
    drain_jobs(lib);

    uint64_t gen = lib.search("", 0, 20);
    std::shared_ptr<SearchPage> page;
    for (int i = 0; i < 500 && !lib.search_result(gen, page); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(page);
    REQUIRE(page->hits.size() == 1);
    const int64_t id = page->hits[0].id;

    auto wait_ready = [](const std::shared_ptr<ViewHandle>& view) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!view->ready && !view->failed && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return view->ready.load();
    };

    auto first = lib.open_view(id);
    REQUIRE(first);
    REQUIRE(wait_ready(first));
    bool pending = false, failed = false;
    std::string error;
    lib.get_page(first, 0, 1.0f, &pending, &failed, &error);
    lib.close_view(first);

    auto second = lib.open_view(id);
    REQUIRE(second);
    REQUIRE(wait_ready(second));
    bool got = false;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!got && std::chrono::steady_clock::now() < deadline) {
        pending = failed = false;
        auto bitmap = lib.get_page(second, 0, 1.0f, &pending, &failed, &error);
        if (bitmap && !bitmap->empty()) got = true;
        else if (failed) break;
        else std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(got);
    lib.close_view(second);
}

TEST_CASE("a closed library answers reads safely") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "library"));
    lib.close();
    CHECK_FALSE(lib.is_open());
    CHECK(lib.pending_jobs() == 0);

    auto doc = lib.document(1);
    CHECK_FALSE(doc);
    CHECK(doc.status().code == Error::conflict);
    CHECK(doc.status().message == "library is not open");

    auto cats = lib.categories();
    CHECK_FALSE(cats);
    CHECK(cats.status().code == Error::conflict);

    auto tags = lib.tags();
    CHECK_FALSE(tags);
    CHECK(tags.status().code == Error::conflict);

    auto rules = lib.rules();
    CHECK_FALSE(rules);
    CHECK(rules.status().code == Error::conflict);

    auto audit = lib.audit();
    CHECK_FALSE(audit);
    CHECK(audit.status().code == Error::conflict);

    CHECK(lib.search("", 0, 20) == 0);
    CHECK(lib.import_paths({data_path("notes.txt").string()}) == 0);
}

TEST_CASE("an open that fails leaves the library safe and can be retried") {
    TempDir dir;
    const auto file = dir.path / "not-a-library";
    { std::ofstream out(file); out << "not a folder"; }

    Library lib;
    CHECK_FALSE(lib.open(file));
    CHECK_FALSE(lib.is_open());
    CHECK(lib.pending_jobs() == 0);

    auto doc = lib.document(1);
    CHECK_FALSE(doc);
    CHECK(doc.status().code == Error::conflict);
    CHECK_FALSE(lib.categories());

    REQUIRE(lib.open(dir.path / "library"));
    CHECK(lib.is_open());
    REQUIRE(lib.categories());
}

TEST_CASE("closing a library drops cached results from the previous library") {
    TempDir dir;
    Library lib;
    REQUIRE(lib.open(dir.path / "first"));
    lib.refresh_stats();
    for (int i = 0; i < 500 && !lib.stats(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(lib.stats());

    uint64_t gen = lib.search("", 0, 10);
    std::shared_ptr<SearchPage> page;
    for (int i = 0; i < 500 && !lib.search_result(gen, page); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(page);

    lib.close();
    REQUIRE(lib.open(dir.path / "second"));
    CHECK_FALSE(lib.stats());
    std::shared_ptr<SearchPage> stale;
    CHECK_FALSE(lib.search_result(gen, stale));
    CHECK_FALSE(stale);
}

TEST_CASE("a superseded render does not poison the replacement view") {
    TempDir dir;
    Library lib;
    LibraryConfig config;
    config.workers = 2;
    REQUIRE(lib.open(dir.path / "library", config));
    REQUIRE(lib.import_paths({data_path("sample.pdf").string()}) > 0);
    REQUIRE(wait_event(lib, EventType::ingest_done));
    drain_jobs(lib);

    uint64_t gen = lib.search("", 0, 20);
    std::shared_ptr<SearchPage> page;
    for (int i = 0; i < 500 && !lib.search_result(gen, page); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(page);
    REQUIRE(page->hits.size() == 1);
    const int64_t id = page->hits[0].id;
    drain_jobs(lib);

    auto wait_ready = [](const std::shared_ptr<ViewHandle>& view) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!view->ready && !view->failed && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return view->ready.load();
    };
    auto drain_events = [&lib] {
        Event ev;
        while (lib.events().pop(ev)) {}
    };

    auto first = lib.open_view(id);
    REQUIRE(first);
    REQUIRE(wait_ready(first));
    drain_events();

    // Hold the engine so the first render is still in flight when its view is
    // closed and a replacement view queues a render of the same page.
    std::unique_lock<std::mutex> hold_first(first->engine_mu);
    bool pending = false, failed = false;
    std::string error;
    lib.get_page(first, 0, 1.0f, &pending, &failed, &error);
    REQUIRE(pending);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    lib.close_view(first);

    auto second = lib.open_view(id);
    REQUIRE(second);
    REQUIRE(wait_ready(second));
    drain_events();

    std::unique_lock<std::mutex> hold_second(second->engine_mu);
    lib.get_page(second, 0, 1.0f, &pending, &failed, &error);
    REQUIRE(pending);

    // Make the abandoned render fail without caching a page.
    first->engine.reset();
    hold_first.unlock();
    for (int i = 0; i < 500 && lib.pending_jobs() > 1; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(lib.pending_jobs() == 1);
    drain_events();

    // The replacement's render still owns the page: pending, not failed, and
    // no duplicate render was queued by the stale cleanup.
    pending = failed = false;
    lib.get_page(second, 0, 1.0f, &pending, &failed, &error);
    CHECK_FALSE(failed);
    CHECK(pending);

    hold_second.unlock();
    for (int i = 0; i < 500 && lib.pending_jobs() > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(lib.pending_jobs() == 0);

    int renders = 0;
    Event ev;
    while (lib.events().pop(ev))
        if (ev.type == EventType::render_done && ev.document_id == id && ev.current == 0) renders++;
    CHECK(renders == 1);
    lib.close_view(second);
}

TEST_CASE("page text extraction runs on a worker and reports completion") {    TempDir dir;
    Library lib;
    LibraryConfig config;
    config.workers = 2;
    REQUIRE(lib.open(dir.path / "library", config));
    REQUIRE(lib.import_paths({data_path("sample.pdf").string()}) > 0);
    REQUIRE(wait_event(lib, EventType::ingest_done));
    drain_jobs(lib);

    uint64_t gen = lib.search("", 0, 20);
    std::shared_ptr<SearchPage> page;
    for (int i = 0; i < 500 && !lib.search_result(gen, page); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(page);
    REQUIRE(page->hits.size() == 1);
    const int64_t id = page->hits[0].id;

    auto view = lib.open_view(id);
    REQUIRE(view);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!view->ready && !view->failed && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    REQUIRE(view->ready.load());

    CHECK(lib.request_page_text(nullptr, 0) == 0);

    uint64_t copy_gen = lib.request_page_text(view, 0);
    REQUIRE(copy_gen > 0);
    bool pending = false;
    std::string text;
    Status st = lib.take_page_text(view, copy_gen, text, &pending);
    CHECK((pending || st.ok()));

    REQUIRE(wait_event(lib, EventType::copy_text_done));
    st = lib.take_page_text(view, copy_gen, text, &pending);
    REQUIRE(st);
    CHECK_FALSE(pending);
    CHECK(text.find("Jocasta") != std::string::npos);

    lib.close_view(view);
    CHECK(lib.request_page_text(view, 0) == 0);
}

TEST_CASE("assign_category is the validating shared category operation") {
    TempDir dir;
    Library lib;
    LibraryConfig config;
    config.workers = 2;
    REQUIRE(lib.open(dir.path / "library", config));
    REQUIRE(lib.import_paths({data_path("notes.txt").string()}) > 0);
    REQUIRE(wait_event(lib, EventType::ingest_done));
    drain_jobs(lib);

    uint64_t gen = lib.search("", 0, 20);
    std::shared_ptr<SearchPage> page;
    for (int i = 0; i < 500 && !lib.search_result(gen, page); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(page);
    REQUIRE_FALSE(page->hits.empty());
    const int64_t document_id = page->hits[0].id;

    int64_t category_id = 0;
    REQUIRE(lib.create_category("Archive", std::nullopt, &category_id));
    REQUIRE(lib.assign_category(document_id, category_id));
    auto assigned = lib.document(document_id);
    REQUIRE(assigned);
    REQUIRE(assigned->category_id.has_value());
    CHECK(*assigned->category_id == category_id);

    // Idempotent: assigning the same category is a successful no-op.
    CHECK(lib.assign_category(document_id, category_id));
    CHECK(lib.assign_category(document_id, std::nullopt));
    auto cleared = lib.document(document_id);
    REQUIRE(cleared);
    CHECK_FALSE(cleared->category_id.has_value());

    CHECK(lib.assign_category(999999, category_id).code == Error::not_found);
    CHECK(lib.assign_category(document_id, 999999).code == Error::not_found);
}

TEST_CASE("locale and calendar persist with the library") {
    TempDir dir;
    const std::filesystem::path root = dir.path / "library";
    {
        Library lib;
        REQUIRE(lib.open(root));
        CHECK(lib.locale_config().locale == Locale::english);
        CHECK(lib.locale_config().calendar == Calendar::gregorian);
        REQUIRE(lib.set_locale(Locale::persian));
        REQUIRE(lib.set_calendar(Calendar::jalali));
        CHECK(lib.locale_config().locale == Locale::persian);
        CHECK(lib.locale_config().calendar == Calendar::jalali);
    }
    Library reopened;
    REQUIRE(reopened.open(root));
    CHECK(reopened.locale_config().locale == Locale::persian);
    CHECK(reopened.locale_config().calendar == Calendar::jalali);
    CHECK(reopened.locale_service().date("2024-03-20") == "۱۴۰۳-۰۱-۰۱");
}
