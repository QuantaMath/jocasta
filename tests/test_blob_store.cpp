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

TEST_CASE("cancelled staging leaves no temporary file") {
    TempDir dir;
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    auto source = dir.path / "a.txt";
    { std::ofstream out(source); out << "content"; }
    std::stop_source stop;
    stop.request_stop();
    auto staged = store.stage(source, 100, stop.get_token());
    REQUIRE_FALSE(staged);
    CHECK(staged.status().code == Error::cancelled);

    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir.path / "tmp", ec))
        CHECK(entry.path().extension() != ".part");
    CHECK_FALSE(static_cast<bool>(ec));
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
    CHECK_FALSE(BlobStore::is_valid_rel_path("files/aa\nbb/x"));
    CHECK_FALSE(BlobStore::is_valid_rel_path(std::string("files/aa\0bb/x", 13)));
}

TEST_CASE("unsafe relative paths never reach the filesystem") {
    TempDir dir;
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    { std::ofstream out(dir.path / "secret.txt"); out << "keep"; }

    CHECK(store.absolute("files/../secret.txt").empty());
    CHECK(store.absolute("../secret.txt").empty());
    CHECK(store.absolute("/etc/passwd").empty());
    CHECK(store.absolute("files\\..\\secret.txt").empty());
    CHECK(store.absolute("").empty());
    CHECK(store.absolute("files/aa\nbb/x").empty());
    CHECK(store.absolute(std::string("files/aa\0bb/x", 13)).empty());

    CHECK(store.purge_file("files/../secret.txt").code == Error::not_found);
    CHECK(store.to_trash("files/../secret.txt").status().code == Error::not_found);
    CHECK(store.from_trash("files/../secret.txt").status().code == Error::not_found);
    CHECK(std::filesystem::exists(dir.path / "secret.txt"));
}

TEST_CASE("thumbnail paths reject malformed digests") {
    TempDir dir;
    BlobStore store(dir.path);
    CHECK(store.thumbnail_rel("").empty());
    CHECK(store.thumbnail_rel("ab").empty());
    CHECK(store.thumbnail_rel("abc").empty());
    CHECK(store.thumbnail_rel(std::string(64, 'z')).empty());
    CHECK(store.thumbnail_path("ab").empty());
    CHECK_FALSE(store.write_thumbnail("ab", "not a png"));

    const std::string sha(64, 'a');
    CHECK(store.thumbnail_rel(sha) == "thumbs/aa/aa/" + sha + "_256.png");
}

TEST_CASE("commit replaces a corrupted file already at the digest path") {
    TempDir dir;
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    auto source = dir.path / "doc.txt";
    { std::ofstream out(source); out << "library content"; }
    auto staged = store.stage(source, 1024);
    REQUIRE(staged);
    auto committed = store.commit(*staged, "txt");
    REQUIRE(committed);
    CHECK_FALSE(committed->existed);
    auto dest = store.absolute(committed->rel_path);

    // Same size, different content: only a digest check can tell it apart.
    { std::ofstream out(dest, std::ios::binary | std::ios::trunc); out << "library contenT"; }
    auto restaged = store.stage(source, 1024);
    REQUIRE(restaged);
    auto repaired = store.commit(*restaged, "txt");
    REQUIRE(repaired);
    CHECK_FALSE(repaired->existed);
    CHECK(sha256_file(dest) == restaged->sha256);

    // Truncated copy: the size check alone must reject it.
    { std::ofstream out(dest, std::ios::binary | std::ios::trunc); out << "short"; }
    auto restaged2 = store.stage(source, 1024);
    REQUIRE(restaged2);
    auto repaired2 = store.commit(*restaged2, "txt");
    REQUIRE(repaired2);
    CHECK_FALSE(repaired2->existed);
    CHECK(std::filesystem::file_size(dest) == staged->size);
    CHECK(sha256_file(dest) == staged->sha256);
}

TEST_CASE("a failed commit removes the partial destination") {
    TempDir dir;
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());

    // A staged handle whose temporary file is gone: both rename and the
    // cross-device copy fail, but a partial destination from an earlier
    // attempt must not be left for the next import to adopt.
    const std::string sha(64, 'a');
    StagedFile staged;
    staged.sha256 = sha;
    staged.size = 9;
    staged.tmp_path = dir.path / "tmp" / "missing.part";
    auto dest = store.absolute("files/aa/aa/" + sha + ".txt");
    REQUIRE_FALSE(dest.empty());
    REQUIRE(std::filesystem::create_directories(dest.parent_path()));
    { std::ofstream out(dest, std::ios::binary | std::ios::trunc); out << "partial"; }
    REQUIRE(std::filesystem::is_regular_file(dest));

    CHECK_FALSE(store.commit(staged, "txt"));
    CHECK_FALSE(std::filesystem::exists(dest));
}

TEST_CASE("discarding after a commit does not remove the stored file") {
    TempDir dir;
    BlobStore store(dir.path);
    REQUIRE(store.ensure_layout());
    auto source = dir.path / "a.txt";
    { std::ofstream out(source); out << "content"; }
    auto staged = store.stage(source, 100);
    REQUIRE(staged);
    auto committed = store.commit(*staged, "txt");
    REQUIRE(committed);
    auto dest = store.absolute(committed->rel_path);
    REQUIRE(std::filesystem::exists(dest));

    store.discard(*staged);
    CHECK(staged->tmp_path.empty());
    CHECK(std::filesystem::exists(dest));
}

TEST_CASE("free disk space is measured on the originals volume") {
    TempDir dir;
    // The library root does not exist yet; reading it would report nothing.
    BlobStore store(dir.path / "not-created", dir.path);
    CHECK(store.free_disk_bytes() > 0);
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
