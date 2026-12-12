#include "doctest.h"

#include <sqlite3.h>

#include <atomic>
#include <thread>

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

TEST_CASE("deleting a tag keeps its documents and their other tags") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    Document d = make_doc(sha('a'), "Tagged document");
    DocText t;
    t.body = "body";
    auto id = repo->insert_document(d, t, {"Keep", "Drop"});
    REQUIRE(id);

    auto tags = repo->tags();
    REQUIRE(tags);
    int64_t drop_id = 0;
    for (const auto& tag : *tags)
        if (tag.name == "Drop") drop_id = tag.id;
    REQUIRE(drop_id != 0);
    REQUIRE(repo->delete_tag(drop_id));

    auto doc = repo->get_document(*id);
    REQUIRE(doc);
    CHECK(doc->title == "Tagged document");
    REQUIRE(doc->tags.size() == 1);
    CHECK(doc->tags.front() == "Keep");

    auto left = repo->tags();
    REQUIRE(left);
    REQUIRE(left->size() == 1);
    CHECK(left->front().name == "Keep");

    auto kept = repo->search(parse_query("tag:Keep"), 0, 10);
    REQUIRE(kept);
    CHECK(kept->total == 1);
    auto dropped = repo->search(parse_query("tag:Drop"), 0, 10);
    REQUIRE(dropped);
    CHECK(dropped->total == 0);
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

TEST_CASE("document dates are normalized and invalid dates rejected") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));

    Document d = make_doc(sha('a'), "Dated");
    d.doc_date = "2026-3-7";
    DocText t;
    auto id = repo->insert_document(d, t, {});
    REQUIRE(id);
    CHECK(repo->get_document(*id)->doc_date == "2026-03-07");

    DocPatch invalid;
    invalid.doc_date = "March 7";
    auto bad = repo->update_document(*id, invalid);
    CHECK_FALSE(bad);
    CHECK(bad.code == Error::invalid_argument);
    CHECK(repo->get_document(*id)->doc_date == "2026-03-07");

    DocPatch timestamp;
    timestamp.doc_date = "2025-12-31T10:00:00Z";
    REQUIRE(repo->update_document(*id, timestamp));
    CHECK(repo->get_document(*id)->doc_date == "2025-12-31");

    DocPatch clear;
    clear.clear_doc_date = true;
    REQUIRE(repo->update_document(*id, clear));
    CHECK(repo->get_document(*id)->doc_date.empty());

    Document invalid_doc = make_doc(sha('b'), "Bad date");
    invalid_doc.doc_date = "2026-13-01";
    auto rejected = repo->insert_document(invalid_doc, t, {});
    CHECK_FALSE(rejected);
    CHECK(rejected.status().code == Error::invalid_argument);
}

TEST_CASE("corrupt relative paths are not handed out by document reads") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));

    Document d = make_doc(sha('a'), "Escape");
    d.rel_path = "files/../../../../etc/passwd";
    auto id = repo->insert_document(d, DocText{}, {});
    REQUIRE(id);

    auto got = repo->get_document(*id);
    REQUIRE(got);
    CHECK(got->rel_path.empty());

    auto files = repo->document_files();
    REQUIRE(files);
    REQUIRE(files->size() == 1);
    CHECK(files->front().rel_path.empty());
}

TEST_CASE("category names are unique case-insensitively on create and rename") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    auto finance = repo->create_category("Finance", std::nullopt);
    REQUIRE(finance);
    CHECK_FALSE(repo->create_category("finance", std::nullopt));

    auto archive = repo->create_category("Archive", std::nullopt);
    REQUIRE(archive);
    auto duplicate_root = repo->rename_category(*archive, "FINANCE");
    CHECK_FALSE(duplicate_root);
    CHECK(duplicate_root.code == Error::already_exists);

    auto invoices = repo->create_category("Invoices", *finance);
    REQUIRE(invoices);
    CHECK_FALSE(repo->create_category("invoices", *finance));

    // The same name is allowed under a different parent.
    auto other_invoices = repo->create_category("Invoices", *archive);
    REQUIRE(other_invoices);

    auto receipts = repo->create_category("Receipts", *finance);
    REQUIRE(receipts);
    auto duplicate_child = repo->rename_category(*receipts, "invoices");
    CHECK_FALSE(duplicate_child);
    CHECK(duplicate_child.code == Error::already_exists);

    // Changing only the case of its own name is not a conflict.
    REQUIRE(repo->rename_category(*invoices, "INVOICES"));
    auto categories = repo->categories();
    REQUIRE(categories);
    bool renamed = false;
    for (const auto& category : *categories)
        if (category.id == *invoices) renamed = category.name == "INVOICES";
    CHECK(renamed);
}

TEST_CASE("rename keeps documents and validates the name") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    auto finance = repo->create_category("Finance", std::nullopt);
    REQUIRE(finance);
    auto child = repo->create_category("Invoices", *finance);
    REQUIRE(child);
    Document d = make_doc(sha('a'), "Invoice March");
    auto doc = repo->insert_document(d, DocText{}, {});
    REQUIRE(doc);
    REQUIRE(repo->set_category(*doc, *finance));

    REQUIRE(repo->rename_category(*finance, "  Money  "));
    auto renamed = repo->get_document(*doc);
    REQUIRE(renamed);
    CHECK(*renamed->category_id == *finance);
    auto cats = repo->categories();
    REQUIRE(cats);
    for (const auto& c : *cats) {
        if (c.id == *finance) CHECK(c.name == "Money");
        if (c.id == *child) CHECK(c.parent_id == *finance);
    }

    CHECK_FALSE(repo->rename_category(*finance, "   "));
    CHECK_FALSE(repo->rename_category(9999, "Whatever"));
    CHECK(repo->rename_category(*finance, "Finance"));
}

TEST_CASE("deleting a category moves documents to its parent") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    auto finance = repo->create_category("Finance", std::nullopt);
    REQUIRE(finance);
    auto invoices = repo->create_category("Invoices", *finance);
    REQUIRE(invoices);
    auto receipts = repo->create_category("Receipts", *invoices);
    REQUIRE(receipts);

    Document a = make_doc(sha('a'), "March");
    Document b = make_doc(sha('b'), "April");
    auto doc_a = repo->insert_document(a, DocText{}, {});
    auto doc_b = repo->insert_document(b, DocText{}, {});
    REQUIRE(doc_a);
    REQUIRE(doc_b);
    REQUIRE(repo->set_category(*doc_a, *invoices));
    REQUIRE(repo->set_category(*doc_b, *invoices));
    REQUIRE(repo->set_status(*doc_b, "trashed"));

    auto impact = repo->category_impact(*invoices);
    REQUIRE(impact);
    CHECK(impact->parent_id == *finance);
    CHECK(impact->destination_name == "Finance");
    CHECK(impact->document_count == 2);   // trashed documents move too
    CHECK(impact->child_count == 1);

    REQUIRE(repo->delete_category(*invoices));
    auto after_a = repo->get_document(*doc_a);
    auto after_b = repo->get_document(*doc_b);
    REQUIRE(after_a);
    REQUIRE(after_b);
    CHECK(after_a->category_id == *finance);
    CHECK(after_b->category_id == *finance);

    auto cats = repo->categories();
    REQUIRE(cats);
    CHECK(cats->size() == 2);
    for (const auto& c : *cats)
        if (c.id == *receipts) CHECK(c.parent_id == *finance);
}

TEST_CASE("deleting a root category moves documents to Uncategorized") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    auto finance = repo->create_category("Finance", std::nullopt);
    REQUIRE(finance);
    auto child = repo->create_category("Invoices", *finance);
    REQUIRE(child);
    Document d = make_doc(sha('a'), "March");
    auto doc = repo->insert_document(d, DocText{}, {});
    REQUIRE(doc);
    REQUIRE(repo->set_category(*doc, *finance));

    auto impact = repo->category_impact(*finance);
    REQUIRE(impact);
    CHECK_FALSE(impact->parent_id.has_value());
    CHECK(impact->destination_name.empty());

    REQUIRE(repo->delete_category(*finance));
    auto after = repo->get_document(*doc);
    REQUIRE(after);
    CHECK_FALSE(after->category_id.has_value());
    auto cats = repo->categories();
    REQUIRE(cats);
    REQUIRE(cats->size() == 1);
    CHECK(cats->front().id == *child);
    CHECK_FALSE(cats->front().parent_id.has_value());
}

TEST_CASE("deleting a category renames a child that clashes with a sibling") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    auto finance = repo->create_category("Finance", std::nullopt);
    REQUIRE(finance);
    auto archive = repo->create_category("Archive", *finance);
    REQUIRE(archive);
    auto moved = repo->create_category("Archive", *finance);
    REQUIRE_FALSE(moved);   // same parent already has it
    auto inbox = repo->create_category("Inbox", *finance);
    REQUIRE(inbox);
    auto duplicate = repo->create_category("Archive", *inbox);
    REQUIRE(duplicate);

    REQUIRE(repo->delete_category(*inbox));
    auto cats = repo->categories();
    REQUIRE(cats);
    std::string nested;
    std::optional<int64_t> nested_parent;
    for (const auto& c : *cats)
        if (c.id == *duplicate) { nested = c.name; nested_parent = c.parent_id; }
    CHECK(nested == "Archive (2)");
    CHECK(nested_parent == *finance);
    CHECK(cats->size() == 3);
}

TEST_CASE("the Uncategorized label is a protected category name") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    CHECK_FALSE(repo->create_category("Uncategorized", std::nullopt));
    CHECK_FALSE(repo->create_category("  UNCATEGORIZED ", std::nullopt));
    auto finance = repo->create_category("Finance", std::nullopt);
    REQUIRE(finance);
    CHECK_FALSE(repo->rename_category(*finance, "uncategorized"));
    CHECK(repo->create_category("Uncategorized notes", std::nullopt));   // only the exact label is reserved
}

TEST_CASE("a failed category delete leaves everything in place") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    auto finance = repo->create_category("Finance", std::nullopt);
    REQUIRE(finance);
    auto invoices = repo->create_category("Invoices", *finance);
    REQUIRE(invoices);
    auto receipts = repo->create_category("Receipts", *invoices);
    REQUIRE(receipts);
    Document d = make_doc(sha('a'), "March");
    auto doc = repo->insert_document(d, DocText{}, {});
    REQUIRE(doc);
    REQUIRE(repo->set_category(*doc, *invoices));

    // A trigger on the row delete makes the last step fail after the
    // document and child moves have already run inside the transaction.
    sqlite3* other = nullptr;
    const std::string db_utf8 = path_to_utf8(dir.path / "library.db");
    REQUIRE(sqlite3_open(db_utf8.c_str(), &other) == SQLITE_OK);
    REQUIRE(sqlite3_exec(other,
                         "CREATE TRIGGER block_category_delete BEFORE DELETE ON categories "
                         "BEGIN SELECT RAISE(ABORT, 'blocked'); END",
                         nullptr, nullptr, nullptr) == SQLITE_OK);

    CHECK_FALSE(repo->delete_category(*invoices));
    auto still = repo->get_document(*doc);
    REQUIRE(still);
    CHECK(still->category_id == *invoices);
    auto cats = repo->categories();
    REQUIRE(cats);
    CHECK(cats->size() == 3);
    for (const auto& c : *cats)
        if (c.id == *receipts) CHECK(c.parent_id == *invoices);

    REQUIRE(sqlite3_exec(other, "DROP TRIGGER block_category_delete", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(other);
    REQUIRE(repo->delete_category(*invoices));
    auto moved = repo->get_document(*doc);
    REQUIRE(moved);
    CHECK(moved->category_id == *finance);
}

TEST_CASE("tag matches rank above body matches") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));

    Document body = make_doc(sha('a'), "Body only");
    DocText body_text;
    body_text.body = "needle";
    auto body_id = repo->insert_document(body, body_text, {});
    REQUIRE(body_id);

    Document tagged = make_doc(sha('b'), "Tagged only");
    DocText tagged_text;
    tagged_text.body = "unrelated";
    auto tagged_id = repo->insert_document(tagged, tagged_text, {"needle"});
    REQUIRE(tagged_id);

    auto page = repo->search(parse_query("needle"), 0, 10);
    REQUIRE(page);
    REQUIRE(page->hits.size() == 2);
    CHECK(page->hits[0].id == *tagged_id);
}

TEST_CASE("title sort is case-insensitive across the chosen page") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    const char* titles[] = {"apple", "Banana", "cherry"};
    for (int i = 0; i < 3; i++) {
        Document d = make_doc(sha(static_cast<char>('a' + i)), titles[i]);
        REQUIRE(repo->insert_document(d, DocText{}, {}));
    }

    ParsedQuery q;
    q.sort = "title";
    auto page = repo->search(q, 0, 10);
    REQUIRE(page);
    REQUIRE(page->hits.size() == 3);
    CHECK(page->hits[0].title == "apple");
    CHECK(page->hits[1].title == "Banana");
    CHECK(page->hits[2].title == "cherry");
}

TEST_CASE("tag identity folds Persian variants and preserves the display name") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));

    auto arabic_result = repo->ensure_tag("كتاب");
    auto persian_result = repo->ensure_tag("کتاب");
    REQUIRE(arabic_result);
    REQUIRE(persian_result);
    CHECK(*arabic_result == *persian_result);

    auto tags = repo->tags();
    REQUIRE(tags);
    REQUIRE(tags->size() == 1);
    CHECK(tags->front().name == "كتاب");   // the first spelling is the display name
    CHECK_FALSE(tags->front().normalized_name.empty());

    Document d = make_doc(sha('a'), "Persian tag");
    auto id = repo->insert_document(d, DocText{}, {"کتاب"});
    REQUIRE(id);
    auto by_tag = repo->search(parse_query("tag:كتاب"), 0, 10);
    REQUIRE(by_tag);
    CHECK(by_tag->total == 1);
    auto by_persian = repo->search(parse_query("tag:کتاب"), 0, 10);
    REQUIRE(by_persian);
    CHECK(by_persian->total == 1);
}

TEST_CASE("legacy tags are backfilled and duplicate identities merge") {
    TempDir dir;
    const std::filesystem::path db_path = dir.path / "library.db";
    {
        auto repo = make_sqlite_repo();
        REQUIRE(repo->open(db_path));
        Document d = make_doc(sha('a'), "Legacy tag");
        REQUIRE(repo->insert_document(d, DocText{}, {"کتاب"}));
    }
    {
        sqlite3* db = nullptr;
        REQUIRE(sqlite3_open(path_to_utf8(db_path).c_str(), &db) == SQLITE_OK);
        // A pre-migration row has no normalized key. The unique index permits
        // several NULLs, exactly the state a crash between migration and
        // backfill leaves behind.
        REQUIRE(sqlite3_exec(db,
                             "INSERT INTO tags(name,normalized_name,color) VALUES('كتاب',NULL,0)",
                             nullptr, nullptr, nullptr) == SQLITE_OK);
        sqlite3_close(db);
    }
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(db_path));
    auto tags = repo->tags();
    REQUIRE(tags);
    CHECK(tags->size() == 1);
    CHECK(tags->front().name == "کتاب");
    CHECK_FALSE(tags->front().normalized_name.empty());

    auto page = repo->search(parse_query("tag:کتاب"), 0, 10);
    REQUIRE(page);
    CHECK(page->total == 1);
}

TEST_CASE("concurrent tag creation cannot create duplicates") {
    TempDir dir;
    const std::filesystem::path db_path = dir.path / "library.db";
    auto first = make_sqlite_repo();
    REQUIRE(first->open(db_path));
    auto second = make_sqlite_repo();
    REQUIRE(second->open(db_path));

    std::atomic<bool> start{false};
    std::atomic<bool> ok{true};
    std::atomic<int64_t> first_id{0}, second_id{0};
    std::thread a([&] {
        while (!start.load()) std::this_thread::yield();
        for (int i = 0; i < 40; i++) {
            auto result = first->ensure_tag("کتاب");
            if (!result) ok.store(false);
            else first_id.store(*result);
        }
    });
    std::thread b([&] {
        while (!start.load()) std::this_thread::yield();
        for (int i = 0; i < 40; i++) {
            auto result = second->ensure_tag("كتاب");
            if (!result) ok.store(false);
            else second_id.store(*result);
        }
    });
    start.store(true);
    a.join();
    b.join();

    CHECK(ok.load());
    CHECK(first_id.load() == second_id.load());
    auto tags = first->tags();
    REQUIRE(tags);
    CHECK(tags->size() == 1);
    CHECK(tags->front().document_count == 0);
}

