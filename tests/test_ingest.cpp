#include "doctest.h"

#include "ingest/ingest.h"
#include "ingest/mime_sniff.h"
#include "ingest/text_extract.h"
#include "render/thumbs.h"
#include "test_util.h"

using namespace jocasta;
using namespace jocasta::test;

TEST_CASE("MIME detection uses magic bytes") {
    CHECK(sniff_file(data_path("sample.pdf")).mime == "application/pdf");
    CHECK(sniff_file(data_path("photo.png")).mime == "image/png");
    CHECK(sniff_file(data_path("notes.txt")).mime == "text/plain");
    SniffResult fake = sniff_bytes("%PDF-1.7\n", 8, "not-a-pdf.txt");
    CHECK(fake.mime == "application/pdf");
}

TEST_CASE("PDF text extraction keeps Turkish characters") {
    auto text = extract_text("application/pdf", data_path("sample.pdf"));
    REQUIRE(text);
    CHECK(text->page_count == 2);
    CHECK(text->has_text_layer);
    CHECK(text->body.find("Jocasta invoice") != std::string::npos);
    CHECK(text->body.find("Second page") != std::string::npos);
}

TEST_CASE("ingest imports, deduplicates and records metadata") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    IngestService ingest(*repo, store);
    IngestOptions options;

    auto pdf = ingest.import_one(data_path("sample.pdf"), options);
    REQUIRE(pdf.kind == ImportOutcome::Kind::imported);
    CHECK(pdf.document_id > 0);
    CHECK(pdf.mime == "application/pdf");

    auto png = ingest.import_one(data_path("photo.png"), options);
    REQUIRE(png.kind == ImportOutcome::Kind::imported);
    CHECK(png.mime == "image/png");

    auto txt = ingest.import_one(data_path("notes.txt"), options);
    REQUIRE(txt.kind == ImportOutcome::Kind::imported);

    auto duplicate = ingest.import_one(data_path("sample.pdf"), options);
    CHECK(duplicate.kind == ImportOutcome::Kind::duplicate);
    CHECK(duplicate.duplicate_of == pdf.document_id);
    CHECK(store.absolute(repo->get_document(pdf.document_id)->rel_path).generic_string().find("files/") !=
          std::string::npos);

    auto stats = repo->stats();
    REQUIRE(stats);
    CHECK(stats->total_documents == 3);
    CHECK(stats->duplicates_avoided == 1);
}

TEST_CASE("import applies classification rules") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    auto cat = repo->create_category("Uploads", std::nullopt);
    REQUIRE(cat);
    auto tag = repo->ensure_tag("Scanned");
    REQUIRE(tag);
    Rule r;
    r.name = "sample";
    r.priority = 1;
    r.match_field = "filename";
    r.match_type = "contains";
    r.pattern = "sample";
    r.set_category_id = *cat;
    r.add_tag_id = *tag;
    REQUIRE(repo->save_rule(r));

    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    IngestService ingest(*repo, store);
    auto out = ingest.import_one(data_path("sample.pdf"), IngestOptions{});
    REQUIRE(out.kind == ImportOutcome::Kind::imported);
    auto doc = repo->get_document(out.document_id);
    REQUIRE(doc);
    CHECK(doc->category_id == *cat);
    REQUIRE(doc->tags.size() == 1);
    CHECK(doc->tags[0] == "Scanned");
}

TEST_CASE("thumbnails render for PDF and images") {
    auto pdf = render_thumbnail_png("application/pdf", data_path("sample.pdf"), 128);
    REQUIRE(pdf);
    CHECK(pdf->size() > 100);
    auto png = render_thumbnail_png("image/png", data_path("photo.png"), 64);
    REQUIRE(png);
    CHECK(png->size() > 50);
}
