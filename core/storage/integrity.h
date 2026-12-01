// Library integrity check: missing files, orphan files, size and hash
// mismatches. Read-only; repairs are explicit actions in the UI.
#pragma once

#include <cstdint>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

#include "common.h"
#include "db/repo.h"
#include "storage/blob_store.h"

namespace jocasta {

struct IntegrityIssue {
    enum class Kind { missing, orphan, size_mismatch, hash_mismatch } kind = Kind::missing;
    int64_t document_id = 0;
    std::string rel_path;
    std::string detail;
};

struct IntegrityReport {
    std::vector<IntegrityIssue> issues;
    int64_t scanned = 0;
    int64_t orphans = 0;
    int64_t missing = 0;
    int64_t size_mismatches = 0;
    int64_t hash_mismatches = 0;
    uint64_t bytes_hashed = 0;
    bool full_hash = false;
    bool cancelled = false;
};

class IntegrityChecker {
public:
    IntegrityChecker(IDocumentRepo& repo, BlobStore& store);

    IntegrityReport check(bool full_hash, std::stop_token stop = {},
                          const std::function<void(int64_t)>& progress = {});

private:
    IDocumentRepo& repo_;
    BlobStore& store_;
};

}  // namespace jocasta
