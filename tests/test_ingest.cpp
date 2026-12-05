#include "doctest.h"

#include <fstream>
#include <stop_token>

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

TEST_CASE("text extraction reports an unreadable source") {
    auto pdf = extract_text("application/pdf", data_path("missing.pdf"));
    REQUIRE_FALSE(pdf);
    CHECK(pdf.status().code == Error::io);
    auto text = extract_text("text/plain", data_path("missing.txt"));
    REQUIRE_FALSE(text);
    CHECK(text.status().code == Error::io);
}

TEST_CASE("text extraction stops promptly when the job is cancelled") {
    std::stop_source source;
    source.request_stop();
    auto text = extract_text("text/plain", data_path("notes.txt"), {}, source.get_token());
    REQUIRE(text);
    CHECK(text->body.empty());
    CHECK(text->has_text_layer);
}

TEST_CASE("PDF extraction stops promptly when the job is cancelled") {
    std::stop_source source;
    source.request_stop();
    auto text = extract_text("application/pdf", data_path("sample.pdf"), {}, source.get_token());
    REQUIRE(text);
    CHECK(text->page_count == 2);
    CHECK(text->body.empty());
    CHECK_FALSE(text->has_text_layer);
}

TEST_CASE("Markdown detection requires readable text") {
    SniffResult text = sniff_bytes("# Title\nbody", 12, "notes.md");
    CHECK(text.mime == "text/markdown");
    CHECK(text.text);
    CHECK(text.extension == "md");

    const unsigned char binary[] = {0x00, 0xFF, 0x00, 0x01};
    SniffResult blob = sniff_bytes(binary, sizeof binary, "notes.md");
    CHECK(blob.mime != "text/markdown");
    CHECK_FALSE(blob.text);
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

TEST_CASE("move import keeps the source when it is the stored original") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    IngestService ingest(*repo, store);
    IngestOptions options;
    options.move = true;

    auto source = dir.path / "notes.txt";
    std::filesystem::copy_file(data_path("notes.txt"), source);
    auto first = ingest.import_one(source, options);
    REQUIRE(first.kind == ImportOutcome::Kind::imported);
    CHECK_FALSE(std::filesystem::exists(source));

    auto doc = repo->get_document(first.document_id);
    REQUIRE(doc);
    auto stored = store.absolute(doc->rel_path);
    REQUIRE(std::filesystem::exists(stored));

    // Drop the row but keep the file, then re-import that stored copy.
    REQUIRE(repo->delete_document(first.document_id));
    auto again = ingest.import_one(stored, options);
    REQUIRE(again.kind == ImportOutcome::Kind::imported);
    CHECK(std::filesystem::exists(stored));
    CHECK(repo->find_by_sha(again.sha256).value_or(0) == again.document_id);
}

TEST_CASE("sniff detection covers image formats") {
    auto expect = [](std::string_view name, const std::string& bytes, std::string_view mime,
                     std::string_view ext, bool previewable) {
        SniffResult r = sniff_bytes(bytes.data(), bytes.size(), name);
        INFO("file: " << name);
        CHECK(r.mime == mime);
        CHECK(r.extension == ext);
        CHECK(r.previewable == previewable);
        CHECK(mime_is_image(r.mime));
        CHECK_FALSE(r.text);
    };

    // Names use .bin so only the bytes, not the extension, can classify them.
    expect("tiff-le.bin", std::string("\x49\x49\x2A\x00", 4), "image/tiff", "tif", true);
    expect("tiff-be.bin", std::string("\x4D\x4D\x00\x2A", 4), "image/tiff", "tif", true);
    expect("ico.bin", std::string("\x00\x00\x01\x00", 4), "image/x-icon", "ico", false);
    expect("cur.bin", std::string("\x00\x00\x02\x00", 4), "image/x-icon", "ico", false);

    std::string tga(32, '\0');
    tga += "TRUEVISION-XFILE.";
    tga.push_back('\0');
    expect("tga.bin", tga, "image/x-tga", "tga", true);

    expect("psd.bin", std::string("8BPS\x00\x00\x00\x00", 8), "image/vnd.adobe.photoshop", "psd", true);
    expect("pnm.bin", std::string("P6\n1 1\n255\n", 11), "image/x-portable-anymap", "pnm", true);
    expect("pbm.bin", std::string("P4\n8 8\n", 7), "image/x-portable-anymap", "pnm", true);

    const char radiance[] = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 1\n";
    expect("hdr.bin", std::string(radiance, sizeof radiance - 1), "image/vnd.radiance", "hdr", true);
    expect("rgbe.bin", std::string("#?RGBE\n", 7), "image/vnd.radiance", "hdr", true);
    expect("pic.bin", std::string("#?PIC\n", 6), "image/vnd.radiance", "pic", true);

    expect("exr.bin", std::string("\x76\x2F\x31\x01", 4), "image/x-exr", "exr", false);
    expect("dds.bin", std::string("DDS \x00\x00\x00\x00", 8), "image/vnd-ms.dds", "dds", false);
    expect("qoi.bin", std::string("qoif\x00\x00\x00\x00", 8), "image/qoi", "qoi", false);

    expect("svg-xml.bin",
           "<?xml version=\"1.0\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\"/>",
           "image/svg+xml", "svg", true);
    expect("svg-inline.bin", "  <svg xmlns='http://www.w3.org/2000/svg'></svg>", "image/svg+xml", "svg", true);

    expect("avif.bin", std::string("\x00\x00\x00\x18", 4) + "ftypavif", "image/avif", "avif", false);
    expect("heic.bin", std::string("\x00\x00\x00\x18", 4) + "ftypheic", "image/heic", "heic", false);

    // TGA has no header magic: sniff_file reads a footer beyond the 4 KiB sample.
    TempDir dir;
    auto large_tga = dir.path / "large.bin";
    {
        std::ofstream out(large_tga, std::ios::binary);
        out << std::string(8192, '\x7F');
        out.write("TRUEVISION-XFILE.", 17);
        out.put('\0');
    }
    SniffResult tail = sniff_file(large_tga);
    CHECK(tail.mime == "image/x-tga");
    CHECK(tail.extension == "tga");
    CHECK(tail.previewable);
}

TEST_CASE("unrecognized magic falls back to the image extension") {
    std::string_view payload = "unrecognized payload";
    struct ExtCase {
        const char* name;
        const char* mime;
        const char* ext;
        bool previewable;
    };
    const ExtCase cases[] = {
        {"scan.tif", "image/tiff", "tif", true},
        {"scan.tiff", "image/tiff", "tif", true},
        {"app.ico", "image/x-icon", "ico", false},
        {"pointer.cur", "image/x-icon", "cur", false},
        {"frame.tga", "image/x-tga", "tga", true},
        {"poster.psd", "image/vnd.adobe.photoshop", "psd", true},
        {"scan.pnm", "image/x-portable-anymap", "pnm", true},
        {"scan.ppm", "image/x-portable-anymap", "pnm", true},
        {"scan.pgm", "image/x-portable-anymap", "pnm", true},
        {"scan.pbm", "image/x-portable-anymap", "pnm", true},
        {"sky.hdr", "image/vnd.radiance", "hdr", true},
        {"old.pic", "image/vnd.radiance", "pic", true},
        {"plate.exr", "image/x-exr", "exr", false},
        {"terrain.dds", "image/vnd-ms.dds", "dds", false},
        {"sprite.qoi", "image/qoi", "qoi", false},
        {"drawing.svg", "image/svg+xml", "svg", true},
        {"photo.avif", "image/avif", "avif", false},
        {"photo.heic", "image/heic", "heic", false},
        {"photo.heif", "image/heic", "heic", false},
        {"photo.jpeg", "image/jpeg", "jpg", true},
        {"photo.jpg", "image/jpeg", "jpg", true},
        {"photo.png", "image/png", "png", true},
        {"anim.gif", "image/gif", "gif", true},
        {"photo.bmp", "image/bmp", "bmp", true},
        {"photo.webp", "image/webp", "webp", true},
        {"photo.jxl", "image/jxl", "jxl", false},
    };
    for (const auto& c : cases) {
        SniffResult r = sniff_bytes(payload.data(), payload.size(), c.name);
        INFO("file: " << c.name);
        CHECK(r.mime == c.mime);
        CHECK(r.extension == c.ext);
        CHECK(r.previewable == c.previewable);
        CHECK(mime_is_image(r.mime));
        CHECK_FALSE(r.text);
    }
}

TEST_CASE("import stores HDR and OpenEXR sources") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    IngestService ingest(*repo, store);

    auto hdr_path = dir.path / "sky.hdr";
    {
        std::ofstream out(hdr_path, std::ios::binary);
        out << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 1\n";
    }
    auto exr_path = dir.path / "plate.exr";
    {
        std::ofstream out(exr_path, std::ios::binary);
        const unsigned char exr[] = {0x76, 0x2F, 0x31, 0x01, 0, 0, 0, 0};
        out.write(reinterpret_cast<const char*>(exr), sizeof exr);
    }

    IngestOptions options;
    options.move = true;

    auto hdr = ingest.import_one(hdr_path, options);
    REQUIRE(hdr.kind == ImportOutcome::Kind::imported);
    CHECK(hdr.mime == "image/vnd.radiance");
    auto hdr_doc = repo->get_document(hdr.document_id);
    REQUIRE(hdr_doc);
    CHECK(hdr_doc->mime == "image/vnd.radiance");
    CHECK(std::filesystem::exists(store.absolute(hdr_doc->rel_path)));
    CHECK_FALSE(std::filesystem::exists(hdr_path));

    auto exr = ingest.import_one(exr_path, options);
    REQUIRE(exr.kind == ImportOutcome::Kind::imported);
    CHECK(exr.mime == "image/x-exr");
    auto exr_doc = repo->get_document(exr.document_id);
    REQUIRE(exr_doc);
    CHECK(exr_doc->mime == "image/x-exr");
    CHECK(std::filesystem::exists(store.absolute(exr_doc->rel_path)));
    CHECK_FALSE(std::filesystem::exists(exr_path));
}

TEST_CASE("an unknown binary still imports") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    IngestService ingest(*repo, store);

    auto source = dir.path / "mystery.bin";
    {
        std::ofstream out(source, std::ios::binary);
        const unsigned char blob[] = {0x00, 0x01, 0x02, 0x03, 0xFE, 0xFF, 0x00, 0x7F};
        out.write(reinterpret_cast<const char*>(blob), sizeof blob);
    }

    auto out = ingest.import_one(source, IngestOptions{});
    REQUIRE(out.kind == ImportOutcome::Kind::imported);
    CHECK(out.mime == "application/octet-stream");
    auto doc = repo->get_document(out.document_id);
    REQUIRE(doc);
    CHECK(doc->mime == "application/octet-stream");
    CHECK(std::filesystem::exists(store.absolute(doc->rel_path)));
}

TEST_CASE("a stored row with a traversal rel_path resolves to nothing") {
    TempDir dir;
    auto repo = make_sqlite_repo();
    REQUIRE(repo->open(dir.path / "library.db"));
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());

    Document doc = make_doc(std::string(64, 'a'), "escape");
    doc.rel_path = "files/../../../../etc/passwd";
    auto inserted = repo->insert_document(doc, DocText{}, {});
    REQUIRE(inserted);

    auto stored = repo->get_document(*inserted);
    REQUIRE(stored);
    CHECK(store.absolute(stored->rel_path).empty());
    CHECK(store.purge_file(stored->rel_path).code == Error::not_found);
}
