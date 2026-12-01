#include "doctest.h"

#include "db/repo.h"
#include "search/query_parser.h"
#include "test_util.h"

using namespace jocasta;
using namespace jocasta::test;

namespace {
std::string sha(char c) { return std::string(64, c); }
}

TEST_CASE("repository migrates, inserts and reads a document") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    CHECK(repo->schema_version() >= 1);

    Document d = make_doc(sha('a'), "Jocasta invoice");
    DocText text;
    text.body = "Budget report for the archive";
    text.has_text_layer = true;
    auto id = repo->insert_document(d, text, {"Finance", "2026"});
    REQUIRE(id);

    auto got = repo->get_document(*id);
    REQUIRE(got);
    CHECK(got->title == "Jocasta invoice");
    CHECK(got->tags.size() == 2);
    CHECK(got->mime == "text/plain");
    CHECK(repo->find_by_sha(sha('a')).value() == *id);
    CHECK(repo->find_by_sha(sha('b')).value() == 0);

    auto stored_text = repo->get_text(*id);
    REQUIRE(stored_text);
    CHECK(stored_text->body == text.body);
}

TEST_CASE("search finds title, body, tags and folds Turkish") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));

    Document a = make_doc(sha('a'), "Invoice");
    DocText ta; ta.body = "The budget report";
    auto ida = repo->insert_document(a, ta, {"Finance"});
    Document b = make_doc(sha('b'), "Notlar");
    DocText tb; tb.body = "Çağrı İstanbul ofisinde";
    auto idb = repo->insert_document(b, tb, {"Kişisel"});
    REQUIRE(ida);
    REQUIRE(idb);

    auto invoice = repo->search(parse_query("invoice"), 0, 10);
    REQUIRE(invoice);
    CHECK(invoice->total == 1);
    CHECK(invoice->hits[0].id == *ida);

    auto tag = repo->search(parse_query("finance"), 0, 10);
    REQUIRE(tag);
    CHECK(tag->total >= 1);

    auto turkish = repo->search(parse_query("cagri"), 0, 10);
    REQUIRE(turkish);
    CHECK(turkish->total == 1);
    CHECK(turkish->hits[0].id == *idb);

    auto dotted = repo->search(parse_query("İstanbul"), 0, 10);
    REQUIRE(dotted);
    CHECK(dotted->total == 1);
}

TEST_CASE("reindexing removes stale text from FTS") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    Document d = make_doc(sha('a'), "Receipt");
    DocText t; t.body = "obsolete invoice words";
    auto id = repo->insert_document(d, t, {});
    REQUIRE(id);
    CHECK(repo->search(parse_query("obsolete"), 0, 10)->total == 1);

    REQUIRE(repo->set_text(*id, "replacement content", true));
    CHECK(repo->search(parse_query("obsolete"), 0, 10)->total == 0);
    CHECK(repo->search(parse_query("replacement"), 0, 10)->total == 1);
}

TEST_CASE("tags, categories and tag filters") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    auto cats = repo->create_category("Finance", std::nullopt);
    REQUIRE(cats);
    auto child = repo->create_category("Invoices", *cats);
    REQUIRE(child);
    auto documents = repo->categories();
    REQUIRE(documents);
    CHECK(documents->size() == 2);

    Document d = make_doc(sha('a'), "Invoice March");
    DocText t; t.body = "due";
    auto id = repo->insert_document(d, t, {"Finance"});
    REQUIRE(id);
    REQUIRE(repo->set_category(*id, *cats));

    auto by_cat = repo->search(parse_query("cat:Finance"), 0, 10);
    REQUIRE(by_cat);
    CHECK(by_cat->total == 1);

    auto by_tag = repo->search(parse_query("tag:finance"), 0, 10);
    REQUIRE(by_tag);
    CHECK(by_tag->total == 1);

    REQUIRE(repo->set_tags(*id, {"Paid", "Archive"}));
    auto tags = repo->tags();
    REQUIRE(tags);
    CHECK(tags->size() == 3);

    auto paid = repo->search(parse_query("tag:Paid"), 0, 10);
    REQUIRE(paid);
    CHECK(paid->total == 1);
}

TEST_CASE("status changes, stats and hard delete") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    Document d = make_doc(sha('a'), "Trash me");
    DocText t;
    auto id = repo->insert_document(d, t, {});
    REQUIRE(id);
    REQUIRE(repo->set_status(*id, "trashed"));
    auto stats = repo->stats();
    REQUIRE(stats);
    CHECK(stats->total_documents == 0);
    CHECK(stats->trashed_documents == 1);

    auto trash = repo->search(parse_query(""), 0, 10);
    (void)trash;
    REQUIRE(repo->delete_document(*id));
    CHECK(repo->get_document(*id).status().code == Error::not_found);
}

TEST_CASE("rules persist and audit entries are recorded") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    Rule r;
    r.name = "Invoices";
    r.priority = 10;
    r.match_field = "filename";
    r.match_type = "contains";
    r.pattern = "invoice";
    auto rid = repo->save_rule(r);
    REQUIRE(rid);
    auto rules = repo->rules();
    REQUIRE(rules);
    CHECK(rules->size() == 1);
    CHECK(rules->front().name == "Invoices");

    REQUIRE(repo->audit("import", 1, "test"));
    auto log = repo->audit_entries(10);
    REQUIRE(log);
    CHECK(log->size() == 1);
    CHECK(log->front().action == "import");
}

TEST_CASE("backup writes a consistent database snapshot") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    Document d = make_doc(sha('a'), "Backup me");
    DocText t;
    REQUIRE(repo->insert_document(d, t, {}));
    auto backup = dir.path / "backup.db";
    REQUIRE(repo->backup_to(backup));
    CHECK(std::filesystem::exists(backup));
    CHECK_FALSE(repo->backup_to(backup));
}
