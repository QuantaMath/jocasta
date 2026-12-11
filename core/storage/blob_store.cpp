#include "storage/blob_store.h"

#include "platform.h"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>

#include "storage/sha256.h"

namespace fs = std::filesystem;

namespace jocasta {
namespace {

fs::path rel_split(std::string_view rel) {
    fs::path p;
    for (char c : rel) {
        if (c == '/') continue;   // build platform paths from components
        p /= std::string(1, c);
    }
    return p;
}

std::string random_token() {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    uint64_t v = rng();
    char buf[24];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

bool is_digest(std::string_view sha256) {
    if (sha256.size() != 64) return false;
    for (char c : sha256)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

}  // namespace

BlobStore::BlobStore(fs::path root, fs::path files_root)
    : root_(std::move(root)), files_root_(files_root.empty() ? root_ : std::move(files_root)) {}

Status BlobStore::ensure_layout() {
    std::error_code ec;
    // Originals, staging and trash sit together so commit and trash are renames
    // on one volume; thumbnails stay with the database.
    for (const char* dir : {"files", "trash", "tmp"}) {
        fs::create_directories(files_root_ / dir, ec);
        if (ec) return Status::error(Error::io, "cannot create " + (files_root_ / dir).string() + ": " + ec.message());
    }
    fs::create_directories(root_ / "thumbs", ec);
    if (ec) return Status::error(Error::io, "cannot create " + (root_ / "thumbs").string() + ": " + ec.message());
    return {};
}

Result<StagedFile> BlobStore::stage(const fs::path& source, uint64_t max_bytes, std::stop_token stop,
                                    const std::function<void(uint64_t, uint64_t)>& progress) {
    std::error_code ec;
    if (!fs::is_regular_file(source, ec) || ec)
        return Status::error(Error::invalid_argument, "not a regular file: " + source.string());
    uint64_t total = fs::file_size(source, ec);
    if (ec) return Status::error(Error::io, "cannot stat " + source.string() + ": " + ec.message());
    if (max_bytes && total > max_bytes)
        return Status::error(Error::limit_exceeded, "file larger than the configured limit: " + source.string());

    std::ifstream in(source, std::ios::binary);
    if (!in) return Status::error(Error::io, "cannot open " + source.string());
    fs::create_directories(files_root_ / "tmp", ec);

    StagedFile out;
    out.tmp_path = files_root_ / "tmp" / (random_token() + ".part");
    std::ofstream dst(out.tmp_path, std::ios::binary | std::ios::trunc);
    if (!dst) return Status::error(Error::io, "cannot create staging file in " + (files_root_ / "tmp").string());

    Sha256 hash;
    std::array<char, 1 << 16> buf{};
    uint64_t copied = 0;
    while (in) {
        if (stop.stop_requested()) {
            dst.close();
            fs::remove(out.tmp_path, ec);
            return Status::error(Error::cancelled, "import cancelled");
        }
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        std::streamsize n = in.gcount();
        if (n <= 0) break;
        // The pre-read size is only a hint: the source can grow while copying.
        if (max_bytes && copied + static_cast<uint64_t>(n) > max_bytes) {
            dst.close();
            fs::remove(out.tmp_path, ec);
            return Status::error(Error::limit_exceeded,
                                 "file grew beyond the configured limit: " + source.string());
        }
        dst.write(buf.data(), n);
        if (!dst) {
            dst.close();
            fs::remove(out.tmp_path, ec);
            return Status::error(Error::io, "write failed in staging: " + out.tmp_path.string());
        }
        hash.update(buf.data(), static_cast<size_t>(n));
        copied += static_cast<uint64_t>(n);
        if (progress) progress(copied, total);
    }
    if (in.bad()) {
        dst.close();
        fs::remove(out.tmp_path, ec);
        return Status::error(Error::io, "read failed: " + source.string());
    }
    dst.flush();
    if (!dst) {
        dst.close();
        fs::remove(out.tmp_path, ec);
        return Status::error(Error::io, "flush failed: " + out.tmp_path.string());
    }
    dst.close();
    if (!dst) {
        fs::remove(out.tmp_path, ec);
        return Status::error(Error::io, "close failed in staging: " + out.tmp_path.string());
    }

    // Make the stage durable before the database can learn about it.
    int fd = open_read_only(out.tmp_path);
    if (fd >= 0) {
        flush_fd(fd);
        close_fd(fd);
    }
    out.sha256 = Sha256::hex(hash.finish());
    out.size = copied;
    out.extension = extension_of_path(source.string());
    return out;
}

Result<CommitInfo> BlobStore::commit(const StagedFile& staged, std::string_view extension) {
    if (staged.sha256.size() != 64) return Status::error(Error::internal, "staged file has no digest");
    std::string ext = sanitize_extension(extension.empty() ? staged.extension : extension);
    std::string name = staged.sha256 + (ext.empty() ? "" : "." + ext);
    std::string rel = "files/" + staged.sha256.substr(0, 2) + "/" + staged.sha256.substr(2, 2) + "/" + name;
    fs::path dest = absolute(rel);
    std::error_code ec;
    fs::create_directories(dest.parent_path(), ec);
    if (ec) return Status::error(Error::io, "cannot create folder: " + ec.message());

    bool existed = false;
    if (fs::is_regular_file(dest, ec) && !ec) {
        // The name is content-addressed, but an existing file only proves the
        // content is stored when its size and digest match; a truncated or
        // corrupted copy is replaced below.
        std::error_code size_ec;
        uint64_t stored_size = fs::file_size(dest, size_ec);
        std::string error;
        std::string stored_sha = size_ec ? std::string() : sha256_file(dest, &error);
        existed = !size_ec && stored_size == staged.size && stored_sha == staged.sha256;
    }
    ec.clear();
    if (!existed) {
        fs::rename(staged.tmp_path, dest, ec);
        if (ec) {
            // Fall back to a copy for exotic mounts where rename crosses devices.
            std::error_code ec2;
            fs::copy_file(staged.tmp_path, dest, fs::copy_options::overwrite_existing, ec2);
            if (ec2) {
                // copy_file may leave a partial destination behind; remove it so
                // the next import does not adopt truncated bytes. Keep a file a
                // concurrent import already stored correctly.
                std::error_code check_ec;
                bool valid = false;
                if (fs::is_regular_file(dest, check_ec)) {
                    std::error_code size_ec;
                    uint64_t stored_size = fs::file_size(dest, size_ec);
                    if (!size_ec && stored_size == staged.size) {
                        std::string hash_error;
                        valid = sha256_file(dest, &hash_error) == staged.sha256;
                    }
                }
                if (!valid) {
                    std::error_code rm_ec;
                    if (fs::is_regular_file(dest, rm_ec)) fs::remove(dest, rm_ec);
                }
                return Status::error(Error::io, "cannot store file: " + ec2.message());
            }
            fs::remove(staged.tmp_path, ec2);
        }
        int fd = open_read_only(dest);
        if (fd >= 0) {
            flush_fd(fd);
            close_fd(fd);
        }
    } else {
        fs::remove(staged.tmp_path, ec);
    }
    return CommitInfo{rel, existed};
}

void BlobStore::discard(StagedFile& staged) {
    std::error_code ec;
    if (!staged.tmp_path.empty()) fs::remove(staged.tmp_path, ec);
    staged.tmp_path.clear();
}

fs::path BlobStore::absolute(std::string_view rel_path) const {
    // Originals may live on another volume; their relative path is unchanged.
    // Untrusted rows can carry traversal or absolute components: refuse those
    // outright so callers can treat an empty result as not found.
    if (!is_valid_rel_path(rel_path)) return {};
    fs::path p = rel_path.rfind("files/", 0) == 0 ? files_root_ : root_;
    size_t start = 0;
    while (start < rel_path.size()) {
        size_t slash = rel_path.find('/', start);
        if (slash == std::string_view::npos) slash = rel_path.size();
        if (slash > start) p /= std::string(rel_path.substr(start, slash - start));
        start = slash + 1;
    }
    return p;
}

bool BlobStore::is_valid_rel_path(std::string_view rel) {
    if (rel.empty() || rel.front() == '/' || rel.find('\\') != std::string_view::npos) return false;
    // Reject drive-letter and UNC style paths as well as NUL/control bytes.
    if (fs::path(std::string(rel)).is_absolute()) return false;
    for (char c : rel) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f) return false;
    }
    size_t start = 0;
    while (start <= rel.size()) {
        size_t slash = rel.find('/', start);
        if (slash == std::string_view::npos) slash = rel.size();
        std::string_view part = rel.substr(start, slash - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = slash + 1;
    }
    return true;
}

Result<std::string> BlobStore::to_trash(std::string_view rel_path) {
    fs::path src = absolute(rel_path);
    if (src.empty()) return Status::error(Error::not_found, "invalid file path: " + std::string(rel_path));
    std::string name = src.filename().string();
    fs::path dest = files_root_ / "trash" / name;
    std::error_code ec;
    fs::create_directories(files_root_ / "trash", ec);
    if (!fs::exists(src, ec)) return Status::error(Error::not_found, "file is missing: " + src.string());
    if (fs::exists(dest, ec)) {
        // A trash entry only proves the content is stored when its size and
        // digest match; otherwise the good source copy replaces it.
        std::error_code src_size_ec, dest_size_ec;
        std::string src_hash_error, dest_hash_error;
        uint64_t src_size = fs::file_size(src, src_size_ec);
        uint64_t dest_size = fs::file_size(dest, dest_size_ec);
        std::string src_sha = sha256_file(src, &src_hash_error);
        std::string dest_sha = dest_size_ec ? std::string() : sha256_file(dest, &dest_hash_error);
        const bool same = !src_size_ec && !dest_size_ec && src_hash_error.empty() &&
                          dest_hash_error.empty() && src_size == dest_size && src_sha.size() == 64 &&
                          dest_sha == src_sha;
        if (same) {
            fs::remove(src, ec);
        } else {
            std::error_code rm_ec;
            fs::remove(dest, rm_ec);
            if (rm_ec) return Status::error(Error::io, "cannot replace bad trash file: " + rm_ec.message());
            fs::rename(src, dest, ec);
            if (ec) return Status::error(Error::io, "cannot move to trash: " + ec.message());
        }
    } else {
        fs::rename(src, dest, ec);
        if (ec) return Status::error(Error::io, "cannot move to trash: " + ec.message());
    }
    return "trash/" + name;
}

Result<std::string> BlobStore::from_trash(std::string_view rel_path) {
    std::string name = absolute(rel_path).filename().string();
    if (name.empty()) return Status::error(Error::not_found, "invalid file path: " + std::string(rel_path));
    fs::path src = files_root_ / "trash" / name;
    std::string sha = name.substr(0, name.find('.'));
    if (sha.size() != 64) return Status::error(Error::invalid_argument, "bad trash name");
    std::string rel = "files/" + sha.substr(0, 2) + "/" + sha.substr(2, 2) + "/" + name;
    fs::path dest = absolute(rel);
    std::error_code ec;
    if (!fs::exists(src, ec)) return Status::error(Error::not_found, "trashed file is missing");
    fs::create_directories(dest.parent_path(), ec);
    if (ec) return Status::error(Error::io, "cannot create folder: " + ec.message());
    fs::rename(src, dest, ec);
    if (ec) return Status::error(Error::io, "cannot restore file: " + ec.message());
    return rel;
}

Status BlobStore::purge_file(std::string_view rel_path) {
    fs::path target = absolute(rel_path);
    if (target.empty()) return Status::error(Error::not_found, "invalid file path: " + std::string(rel_path));
    std::error_code ec;
    fs::remove(target, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
        return Status::error(Error::io, "cannot remove file: " + ec.message());
    return {};
}

std::string BlobStore::thumbnail_rel(std::string_view sha256) const {
    if (!is_digest(sha256)) return {};
    return "thumbs/" + std::string(sha256.substr(0, 2)) + "/" + std::string(sha256.substr(2, 2)) + "/" +
           std::string(sha256) + "_256.png";
}

fs::path BlobStore::thumbnail_path(std::string_view sha256) const {
    return absolute(thumbnail_rel(sha256));
}

Result<std::string> BlobStore::write_thumbnail(std::string_view sha256, const std::string& png_bytes) {
    std::string rel = thumbnail_rel(sha256);
    if (rel.empty()) return Status::error(Error::invalid_argument, "bad digest for thumbnail");
    fs::path path = absolute(rel);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return Status::error(Error::io, "cannot create thumbnail folder: " + ec.message());
    fs::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return Status::error(Error::io, "cannot write thumbnail");
        out.write(png_bytes.data(), static_cast<std::streamsize>(png_bytes.size()));
        if (!out) return Status::error(Error::io, "cannot write thumbnail");
    }
    fs::rename(tmp, path, ec);
    if (ec) return Status::error(Error::io, "cannot commit thumbnail: " + ec.message());
    return rel;
}

std::vector<std::string> BlobStore::list_original_rel_paths() const {
    std::vector<std::string> out;
    std::error_code ec;
    fs::path base = files_root_ / "files";
    if (!fs::exists(base, ec)) return out;
    for (auto it = fs::recursive_directory_iterator(base, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file(ec)) continue;
        // The database stores "files/…" whatever volume the bytes live on, so
        // anchor the relative path at files_root_, not at the library root.
        std::string rel = "files/" + fs::relative(it->path(), base, ec).generic_string();
        if (!ec) out.push_back(rel);
    }
    return out;
}

std::vector<std::string> BlobStore::list_thumbnail_sha256() const {
    std::vector<std::string> out;
    std::error_code ec;
    fs::path base = root_ / "thumbs";
    if (!fs::exists(base, ec)) return out;
    for (auto it = fs::recursive_directory_iterator(base, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file(ec)) continue;
        std::string name = it->path().filename().string();
        if (name.size() >= 64) out.push_back(name.substr(0, 64));
    }
    return out;
}

void BlobStore::clear_tmp() {
    std::error_code ec;
    fs::path base = files_root_ / "tmp";
    if (!fs::exists(base, ec)) return;
    for (auto it = fs::directory_iterator(base, ec); it != fs::directory_iterator(); it.increment(ec)) {
        if (ec) break;
        fs::remove_all(it->path(), ec);
    }
}

uint64_t BlobStore::free_disk_bytes() const {
    std::error_code ec;
    // Report the volume that holds the originals: imports land there, not
    // necessarily on the library/database volume.
    auto info = fs::space(files_root_, ec);
    if (ec) {
        ec.clear();
        info = fs::space(root_, ec);
    }
    return ec ? 0 : static_cast<uint64_t>(info.available);
}

std::string sanitize_extension(std::string_view ext) {
    if (!ext.empty() && ext.front() == '.') ext.remove_prefix(1);
    std::string out;
    for (char c : ext) {
        if (out.size() >= 8) break;
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(c);
    }
    return out;
}

std::string extension_of_path(std::string_view path) {
    size_t slash = path.find_last_of("/\\");
    size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) return {};
    return sanitize_extension(path.substr(dot + 1));
}

}  // namespace jocasta
