#include "doctest.h"

#include <algorithm>

#include "search/search_service.h"
#include "test_util.h"

using namespace jocasta;
using namespace jocasta::test;

namespace {
struct Corpus {
    TempDir dir;
    std::unique_ptr<IDocumentRepo> repo;
    Corpus() {
        repo = make_sqlite_repo();
        repo->open(dir.path / "library.db");
        add('a', "Budget report", "annual budget for the archive", {"Finance"}, "2025-03-01", "application/pdf", 1000);
        add('b', "Invoice March", "budget line item", {"Finance", "Invoices"}, "2026-03-01",
            "application/pdf", 5000000);
        add('c', "Meeting notes", "the budget was discussed", {"Meetings"}, "2026-04-10", "text/plain", 200);
        add('d', "Photo of office", "", {"Office"}, "2024-01-01", "image/png", 9000000);
    }
    void add(char c, const char* title, const char* body, std::vector<std::string> tags, const char* date,
             const char* mime, int64_t size) {
        Document d = make_doc(std::string(64, c), title, mime);
        d.size_bytes = size;
        d.added_at = std::string(date) + "T10:00:00Z";
        d.modified_at = d.added_at;
        DocText t;
        t.body = body;
        repo->insert_document(d, t, tags);
        (void)date;
    }
};

std::vector<std::string> hit_titles(const SearchPage& page) {
    std::vector<std::string> out;
    out.reserve(page.hits.size());
    for (const auto& hit : page.hits) out.push_back(hit.title);
    return out;
}
}

TEST_CASE("trigram index does not expose the internal storage folder") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    Document d = make_doc(std::string(64, 'e'), "Scan", "application/octet-stream");
    d.orig_name = "notes.pdf";
    DocText t;
    t.body = "no keywords here";
    REQUIRE(repo->insert_document(d, t, {}));
    SearchService service(*repo);
    // The stored path is files/aa/bb/<sha>.txt; that layout must not be searchable.
    CHECK(service.search("file", 0, 10)->total == 0);
    auto page = service.search("note", 0, 10);
    REQUIRE(page);
    CHECK(page->total == 1);
}

TEST_CASE("negated field filters exclude instead of being ignored") {
    Corpus c;
    SearchService service(*c.repo);
    CHECK(service.search("-tag:Finance", 0, 10)->total == 2);
    CHECK(service.search("-type:pdf", 0, 10)->total == 2);
    // -in:trash keeps the active status instead of selecting trash.
    CHECK(service.search("-in:trash", 0, 10)->total == 4);
}

TEST_CASE("search ranking prefers a title match over body matches") {
    Corpus c;
    SearchService service(*c.repo);
    auto page = service.search("budget", 0, 10);
    REQUIRE(page);
    REQUIRE(page->hits.size() == 3);
    CHECK(page->hits[0].title == "Budget report");
}

TEST_CASE("sort names honour a leading '-' for descending order") {
    Corpus c;
    SearchService service(*c.repo);
    auto titles_for = [&](const char* sort) {
        auto page = service.search("", 0, 10, 0, 0, sort);
        REQUIRE(page);
        return hit_titles(*page);
    };
    CHECK(titles_for("title") == std::vector<std::string>{"Budget report", "Invoice March", "Meeting notes",
                                                         "Photo of office"});
    CHECK(titles_for("-title") == std::vector<std::string>{"Photo of office", "Meeting notes", "Invoice March",
                                                          "Budget report"});
    CHECK(titles_for("size") == std::vector<std::string>{"Photo of office", "Invoice March", "Budget report",
                                                        "Meeting notes"});
    CHECK(titles_for("-size") == std::vector<std::string>{"Meeting notes", "Budget report", "Invoice March",
                                                         "Photo of office"});
    CHECK(titles_for("added") == std::vector<std::string>{"Meeting notes", "Invoice March", "Budget report",
                                                         "Photo of office"});
    CHECK(titles_for("-added") == std::vector<std::string>{"Photo of office", "Budget report", "Invoice March",
                                                          "Meeting notes"});
}

TEST_CASE("paginated sort does not repeat or skip rows") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    struct Row {
        const char* title;
        int64_t size;
        const char* added;
    };
    const Row rows[] = {
        {"Alpha", 300, "2025-01-01T00:00:00Z"},   {"Bravo", 100, "2025-02-01T00:00:00Z"},
        {"Charlie", 300, "2025-03-01T00:00:00Z"}, {"Delta", 200, "2025-04-01T00:00:00Z"},
        {"Echo", 100, "2025-05-01T00:00:00Z"},    {"Foxtrot", 300, "2025-06-01T00:00:00Z"},
    };
    for (int i = 0; i < 6; i++) {
        Document d = make_doc(std::string(64, static_cast<char>('a' + i)), rows[i].title);
        d.size_bytes = rows[i].size;
        d.added_at = rows[i].added;
        d.modified_at = d.added_at;
        REQUIRE(repo->insert_document(d, DocText{}, {}));
    }

    SearchService service(*repo);
    auto full = service.search("", 0, 10, 0, 0, "size");
    REQUIRE(full);
    REQUIRE(full->hits.size() == 6);

    std::vector<std::string> paged;
    for (int offset = 0; offset < 6; offset += 2) {
        auto page = service.search("", offset, 2, 0, 0, "size");
        REQUIRE(page);
        CHECK(page->total == 6);
        for (const auto& hit : page->hits) paged.push_back(hit.title);
    }
    CHECK(paged == hit_titles(*full));
}

TEST_CASE("phrase, exclusion and prefix queries") {
    Corpus c;
    SearchService service(*c.repo);
    CHECK(service.search("\"budget was\"", 0, 10)->total == 1);
    auto excluded = service.search("budget -invoice", 0, 10);
    REQUIRE(excluded);
    CHECK(excluded->total == 2);
    auto prefix = service.search("invo*", 0, 10);
    REQUIRE(prefix);
    CHECK(prefix->total == 1);
}

TEST_CASE("field filters: tag, category, type, date and size") {
    Corpus c;
    SearchService service(*c.repo);
    CHECK(service.search("tag:Finance", 0, 10)->total == 2);
    CHECK(service.search("tag:invoices", 0, 10)->total == 1);
    CHECK(service.search("type:pdf", 0, 10)->total == 2);
    CHECK(service.search("type:image", 0, 10)->total == 1);
    CHECK(service.search("after:2026-01-01", 0, 10)->total == 2);
    CHECK(service.search("before:2025-06-01", 0, 10)->total == 2);
    CHECK(service.search("size:>1mb", 0, 10)->total == 2);
}

TEST_CASE("multi-select facets match any id and combine the facets with AND") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    auto work = repo->create_category("Work", std::nullopt);
    auto archive = repo->create_category("Archive", std::nullopt);
    auto child = repo->create_category("Child", *work);
    REQUIRE(work);
    REQUIRE(archive);
    REQUIRE(child);

    auto add = [&](char c, const char* title, const std::vector<std::string>& tags,
                   std::optional<int64_t> category) {
        Document d = make_doc(std::string(64, c), title);
        DocText t;
        t.body = "shared body";
        auto id = repo->insert_document(d, t, tags);
        REQUIRE(id);
        if (category) REQUIRE(repo->set_category(*id, *category));
        return *id;
    };
    const int64_t alpha = add('a', "Alpha", {"Red"}, *work);
    const int64_t bravo = add('b', "Bravo", {"Blue"}, *archive);
    const int64_t charlie = add('c', "Charlie", {"Red", "Blue"}, *child);

    auto tags = repo->tags();
    REQUIRE(tags);
    int64_t red = 0;
    int64_t blue = 0;
    for (const auto& tag : *tags) {
        if (tag.name == "Red") red = tag.id;
        if (tag.name == "Blue") blue = tag.id;
    }
    REQUIRE(red);
    REQUIRE(blue);

    SearchService service(*repo);
    auto either_tag = service.search_filtered("shared", 0, 10, {}, {red, blue});
    REQUIRE(either_tag);
    CHECK(either_tag->total == 3);

    auto red_only = service.search_filtered("shared", 0, 10, {}, {red});
    REQUIRE(red_only);
    CHECK(red_only->total == 2);

    // Any selected category matches, and a parent matches its descendants.
    auto categories = service.search_filtered("shared", 0, 10, {*work, *archive}, {});
    REQUIRE(categories);
    CHECK(categories->total == 3);

    // The category and tag facets are ANDed.
    auto narrowed = service.search_filtered("shared", 0, 10, {*work}, {blue});
    REQUIRE(narrowed);
    CHECK(narrowed->total == 1);
    REQUIRE(narrowed->hits.size() == 1);
    CHECK(narrowed->hits[0].id == charlie);

    auto text_miss = service.search_filtered("missing", 0, 10, {*work}, {blue});
    REQUIRE(text_miss);
    CHECK(text_miss->total == 0);

    (void)alpha;
    (void)bravo;
}

TEST_CASE("simple token also searches the filename trigram index") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    Document d = make_doc(std::string(64, 'e'), "Scan", "application/octet-stream");
    d.orig_name = "Zebrafish.jpg";
    DocText t;
    t.body = "no keywords here";
    REQUIRE(repo->insert_document(d, t, {}));
    SearchService service(*repo);
    auto page = service.search("zebr", 0, 10);
    REQUIRE(page);
    CHECK(page->total == 1);
}

TEST_CASE("Turkish folding works through the whole search stack") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    Document d = make_doc(std::string(64, 'f'), "Şehir Planı");
    DocText t;
    t.body = "Çağrı İstanbul için hazırladı";
    REQUIRE(repo->insert_document(d, t, {"Şehir"}));
    SearchService service(*repo);
    CHECK(service.search("cagri", 0, 10)->total == 1);
    CHECK(service.search("istanbul", 0, 10)->total == 1);
    CHECK(service.search("sehir", 0, 10)->total == 1);
}

TEST_CASE("trigram name hits respect category, trash and status filters") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    auto finance = repo->create_category("Finance", std::nullopt);
    REQUIRE(finance);
    auto other = repo->create_category("Other", std::nullopt);
    REQUIRE(other);

    auto add = [&](char c, const char* name, std::optional<int64_t> category, bool trashed = false) {
        Document d = make_doc(std::string(64, c), std::string("Doc ") + c);
        d.orig_name = name;
        DocText t;
        t.body = "unrelated";
        auto id = repo->insert_document(d, t, {});
        REQUIRE(id);
        if (category) REQUIRE(repo->set_category(*id, *category));
        if (trashed) REQUIRE(repo->set_status(*id, "trashed"));
        return *id;
    };

    const int64_t in_category = add('a', "zebrafish-one.jpg", *finance);
    add('b', "zebrafish-two.jpg", *other);
    const int64_t trashed = add('c', "zebrafish-three.jpg", *finance, true);

    SearchService service(*repo);
    auto category_page = service.search("zebr", 0, 10, *finance);
    REQUIRE(category_page);
    CHECK(category_page->total == 1);
    REQUIRE(category_page->hits.size() == 1);
    CHECK(category_page->hits[0].id == in_category);

    auto active_page = service.search("zebr", 0, 10);
    REQUIRE(active_page);
    CHECK(active_page->total == 2);
    for (const auto& hit : active_page->hits) CHECK(hit.id != trashed);

    auto trash_page = service.search("in:trash zebr", 0, 10);
    REQUIRE(trash_page);
    CHECK(trash_page->total == 1);
    REQUIRE(trash_page->hits.size() == 1);
    CHECK(trash_page->hits[0].id == trashed);
}

TEST_CASE("trigram results page without repeating or over-counting") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    const char* names[] = {"zebr-one.jpg", "zebr-two.jpg", "zebr-three.jpg", "zebr-four.jpg",
                           "zebr-five.jpg"};
    std::vector<int64_t> ids;
    for (int i = 0; i < 5; i++) {
        Document d = make_doc(std::string(64, static_cast<char>('a' + i)), "Doc " + std::to_string(i));
        d.orig_name = names[i];
        DocText t;
        t.body = "unrelated";
        auto id = repo->insert_document(d, t, {});
        REQUIRE(id);
        ids.push_back(*id);
    }

    SearchService service(*repo);
    std::vector<int64_t> seen;
    for (int offset = 0; offset < 6; offset += 2) {
        auto page = service.search("zebr", offset, 2);
        REQUIRE(page);
        CHECK(page->total == 5);
        for (const auto& hit : page->hits) {
            CHECK(std::find(seen.begin(), seen.end(), hit.id) == seen.end());
            seen.push_back(hit.id);
        }
    }
    std::sort(seen.begin(), seen.end());
    std::sort(ids.begin(), ids.end());
    CHECK(seen == ids);
}

TEST_CASE("merged trigram hits stay within the page limit") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));

    // FTS matches: the body word "budget" is indexed, the filename is not.
    std::vector<int64_t> fts_ids;
    for (int i = 0; i < 3; i++) {
        Document d = make_doc(std::string(64, static_cast<char>('a' + i)), "Budget " + std::to_string(i));
        d.orig_name = "report-" + std::to_string(i) + ".pdf";
        DocText t;
        t.body = "budget review";
        auto id = repo->insert_document(d, t, {});
        REQUIRE(id);
        fts_ids.push_back(*id);
    }

    // Trigram-only matches: the name contains "budget", neither title nor body does.
    std::vector<int64_t> name_ids;
    for (int i = 0; i < 5; i++) {
        Document d = make_doc(std::string(64, static_cast<char>('k' + i)), "Notes " + std::to_string(i));
        d.orig_name = "budget-" + std::to_string(i) + ".jpg";
        DocText t;
        t.body = "unrelated";
        auto id = repo->insert_document(d, t, {});
        REQUIRE(id);
        name_ids.push_back(*id);
    }

    SearchService service(*repo);
    std::vector<int64_t> seen;
    bool mixed_page = false;
    for (int offset = 0; offset < 8; offset += 2) {
        auto page = service.search("budget", offset, 2);
        REQUIRE(page);
        CHECK(page->total == 8);
        CHECK(page->hits.size() <= 2u);
        int fts_on_page = 0;
        for (const auto& hit : page->hits) {
            CHECK(std::find(seen.begin(), seen.end(), hit.id) == seen.end());
            seen.push_back(hit.id);
            if (std::find(fts_ids.begin(), fts_ids.end(), hit.id) != fts_ids.end()) fts_on_page++;
        }
        if (fts_on_page > 0 && fts_on_page < static_cast<int>(page->hits.size())) mixed_page = true;
    }
    std::vector<int64_t> expected = fts_ids;
    expected.insert(expected.end(), name_ids.begin(), name_ids.end());
    std::sort(expected.begin(), expected.end());
    std::sort(seen.begin(), seen.end());
    CHECK(seen == expected);
    CHECK(mixed_page);
}
