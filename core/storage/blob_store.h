// Content-addressed managed library. Originals are copied to tmp/ while
// hashing, then renamed into files/aa/bb/<sha>.<ext> (same volume: atomic).
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "common.h"

namespace jocasta {

struct StagedFile {
    std::filesystem::path tmp_path;
    std::string sha256;
    uint64_t size = 0;
    std::string extension;
};

struct CommitInfo {
    std::string rel_path;   // relative to the library root, forward slashes
    bool existed = false;   // the content was already stored
};

class BlobStore {
public:
    // `root` holds the database and thumbnails; `files_root` holds the
    // content-addressed originals. They differ when the user keeps documents on
    // another disk. Empty files_root means the library root.
    explicit BlobStore(std::filesystem::path root, std::filesystem::path files_root = {});

    Status ensure_layout();
    const std::filesystem::path& root() const { return root_; }
    const std::filesystem::path& files_root() const { return files_root_; }
    void set_files_root(std::filesystem::path root) { files_root_ = std::move(root); }

    // Copies `source` into tmp/ while computing SHA-256. The caller owns the
    // staged file until commit() or discard() is called.
    Result<StagedFile> stage(const std::filesystem::path& source, uint64_t max_bytes,
                             std::stop_token stop = {},
                             const std::function<void(uint64_t, uint64_t)>& progress = {});
    Result<CommitInfo> commit(const StagedFile& staged, std::string_view extension);
    void discard(StagedFile& staged);

    // Returns an empty path when `rel_path` is not a safe relative path (empty,
    // absolute, traversal, backslash or control bytes), so callers treat a
    // database row with a bad rel_path as not found.
    std::filesystem::path absolute(std::string_view rel_path) const;
    static bool is_valid_rel_path(std::string_view rel_path);

    // Moves an original into trash/; the relative path in the database is kept.
    Result<std::string> to_trash(std::string_view rel_path);
    Result<std::string> from_trash(std::string_view rel_path);
    Status purge_file(std::string_view rel_path);

    // Thumbnail paths are derived from the digest; an empty rel/path and a
    // failed write signal a malformed digest rather than a missing file.
    std::string thumbnail_rel(std::string_view sha256) const;
    Result<std::string> write_thumbnail(std::string_view sha256, const std::string& png_bytes);
    std::filesystem::path thumbnail_path(std::string_view sha256) const;

    std::vector<std::string> list_original_rel_paths() const;
    std::vector<std::string> list_thumbnail_sha256() const;
    void clear_tmp();
    uint64_t free_disk_bytes() const;

private:
    std::filesystem::path root_;
    std::filesystem::path files_root_;
};

std::string sanitize_extension(std::string_view ext);
std::string extension_of_path(std::string_view path);

}  // namespace jocasta
