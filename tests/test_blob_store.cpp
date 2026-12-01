#include "doctest.h"

#include <fstream>

#include "storage/blob_store.h"
#include "storage/sha256.h"
#include "test_util.h"

using namespace jocasta;
using namespace jocasta::test;

TEST_CASE("SHA-256 matches the FIPS vectors") {
    CHECK(Sha256::hex_of("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(Sha256::hex_of("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Sha256::hex_of("The quick brown fox jumps over the lazy dog") ==
          "d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592");
}

TEST_CASE("blob store stages, commits and deduplicates") {
    TempDir dir;
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    auto source = dir.path / "incoming.txt";
    {
        std::ofstream out(source);
        out << "library content";
    }
    auto staged = store.stage(source, 1024);
    REQUIRE(staged);
    CHECK(staged->sha256 == sha256_file(source));
    CHECK(staged->size == 15);

    auto committed = store.commit(*staged, "txt");
    REQUIRE(committed);
    CHECK_FALSE(committed->existed);
    CHECK(committed->rel_path.rfind("files/", 0) == 0);
    CHECK(std::filesystem::exists(store.absolute(committed->rel_path)));
    CHECK_FALSE(std::filesystem::exists(staged->tmp_path));

    auto again = store.commit(*staged, "txt");
    REQUIRE(again);
    CHECK(again->existed);
    CHECK(again->rel_path == committed->rel_path);
}

TEST_CASE("blob store moves files to trash and restores them") {
    TempDir dir;
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    auto source = dir.path / "doc.bin";
    { std::ofstream out(source); out << "xx"; }
    auto staged = store.stage(source, 100);
    REQUIRE(staged);
    auto committed = store.commit(*staged, "bin");
    REQUIRE(committed);
    auto trashed = store.to_trash(committed->rel_path);
    REQUIRE(trashed);
    CHECK_FALSE(std::filesystem::exists(store.absolute(committed->rel_path)));
    auto restored = store.from_trash(committed->rel_path);
    REQUIRE(restored);
    CHECK(*restored == committed->rel_path);
    CHECK(std::filesystem::exists(store.absolute(committed->rel_path)));
}

TEST_CASE("discarded staging leaves no temporary file") {
    TempDir dir;
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    auto source = dir.path / "a.txt";
    { std::ofstream out(source); out << "content"; }
    auto staged = store.stage(source, 100);
    REQUIRE(staged);
    auto tmp = staged->tmp_path;
    store.discard(*staged);
    CHECK_FALSE(std::filesystem::exists(tmp));
}

TEST_CASE("blob store refuses oversized and missing files") {
    TempDir dir;
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    auto source = dir.path / "big.txt";
    { std::ofstream out(source); out << "0123456789"; }
    CHECK_FALSE(store.stage(source, 5));
    CHECK_FALSE(store.stage(dir.path / "missing.txt", 100));
}

TEST_CASE("path safety for relative paths") {
    CHECK(BlobStore::is_valid_rel_path("files/aa/bb/x.pdf"));
    CHECK_FALSE(BlobStore::is_valid_rel_path("../etc/passwd"));
    CHECK_FALSE(BlobStore::is_valid_rel_path("/etc/passwd"));
    CHECK_FALSE(BlobStore::is_valid_rel_path("files//x"));
}

TEST_CASE("a separate files folder holds originals, trash and staging") {
    TempDir dir;
    std::filesystem::path docs = dir.path / "elsewhere";
    BlobStore store(dir.path / "library", docs);
    REQUIRE(store.ensure_layout());
    CHECK(std::filesystem::is_directory(docs / "files"));
    CHECK(std::filesystem::is_directory(docs / "trash"));
    CHECK(std::filesystem::is_directory(dir.path / "library" / "thumbs"));

    auto source = dir.path / "a.txt";
    { std::ofstream out(source); out << "content"; }
    auto staged = store.stage(source, 100);
    REQUIRE(staged);
    CHECK(staged->tmp_path.parent_path() == docs / "tmp");
    auto committed = store.commit(*staged, "txt");
    REQUIRE(committed);
    CHECK(store.absolute(committed->rel_path).string().rfind(docs.string(), 0) == 0);

    auto trashed = store.to_trash(committed->rel_path);
    REQUIRE(trashed);
    CHECK(std::filesystem::exists(docs / "trash" / std::filesystem::path(*trashed).filename()));
    CHECK(store.from_trash(committed->rel_path));
    CHECK(std::filesystem::exists(store.absolute(committed->rel_path)));
}
