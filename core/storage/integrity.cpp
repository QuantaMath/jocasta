#include "storage/integrity.h"

#include <filesystem>
#include <set>

#include "storage/sha256.h"

namespace jocasta {

IntegrityChecker::IntegrityChecker(IDocumentRepo& repo, BlobStore& store) : repo_(repo), store_(store) {}

IntegrityReport IntegrityChecker::check(bool full_hash, std::stop_token stop,
                                        const std::function<void(int64_t)>& progress) {
    IntegrityReport report;
    report.full_hash = full_hash;
    auto files = repo_.document_files();
    if (!files) return report;
    std::set<std::string> known;
    int64_t n = 0;
    for (const FileRecord& f : *files) {
        if (stop.stop_requested()) {
            report.cancelled = true;
            break;
        }
        known.insert(f.rel_path);
        report.scanned++;
        if (progress && (++n % 64 == 0)) progress(report.scanned);
        std::error_code ec;
        std::filesystem::path abs = store_.absolute(f.rel_path);
        if (f.status == "trashed") {
            // Soft delete moves the original to trash/ while the row keeps its
            // original relative path for restore.
            std::filesystem::path trashed = store_.files_root() / "trash" / abs.filename();
            if (std::filesystem::exists(trashed, ec)) abs = trashed;
        }
        if (!std::filesystem::exists(abs, ec)) {
            report.missing++;
            report.issues.push_back({IntegrityIssue::Kind::missing, f.id, f.rel_path, "file is missing"});
            continue;
        }
        uint64_t size = std::filesystem::file_size(abs, ec);
        if (!ec && static_cast<int64_t>(size) != f.size_bytes) {
            report.size_mismatches++;
            report.issues.push_back({IntegrityIssue::Kind::size_mismatch, f.id, f.rel_path,
                                     "size " + std::to_string(size) + " != " + std::to_string(f.size_bytes)});
        }
        if (full_hash) {
            std::string error;
            std::string actual = sha256_file(abs, &error);
            report.bytes_hashed += size;
            if (actual.empty()) {
                report.issues.push_back({IntegrityIssue::Kind::hash_mismatch, f.id, f.rel_path, error});
                report.hash_mismatches++;
            } else if (actual != f.sha256) {
                report.hash_mismatches++;
                report.issues.push_back({IntegrityIssue::Kind::hash_mismatch, f.id, f.rel_path,
                                         "content no longer matches its digest"});
            }
        }
    }
    if (report.cancelled) return report;

    for (const auto& rel : store_.list_original_rel_paths()) {
        if (stop.stop_requested()) {
            report.cancelled = true;
            break;
        }
        if (known.count(rel)) continue;
        // An orphan from trash/ is expected while a row is soft-deleted; rows
        // still reference trash/... in the database, so files/ only holds
        // originals. Anything unreferenced here is a real orphan.
        report.orphans++;
        report.issues.push_back({IntegrityIssue::Kind::orphan, 0, rel, "file is not in the database"});
    }
    if (progress) progress(report.scanned);
    return report;
}

}  // namespace jocasta
