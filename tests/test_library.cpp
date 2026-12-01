#include "doctest.h"

#include <chrono>
#include <fstream>
#include <thread>

#include "app/library.h"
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

}  // namespace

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

    auto thumb = lib.thumbnail_path(doc->id);
    CHECK(std::filesystem::exists(thumb));

    REQUIRE(lib.trash_document(doc->id));
    REQUIRE(lib.purge_document(doc->id));
    CHECK(lib.document(doc->id).status().code == Error::not_found);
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
