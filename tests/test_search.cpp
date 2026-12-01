#include "doctest.h"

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
}

TEST_CASE("search ranking prefers a title match over body matches") {
    Corpus c;
    SearchService service(*c.repo);
    auto page = service.search("budget", 0, 10);
    REQUIRE(page);
    REQUIRE(page->hits.size() == 3);
    CHECK(page->hits[0].title == "Budget report");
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
