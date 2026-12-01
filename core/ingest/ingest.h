// Crash-safe import (Section 9). One file per call; the caller runs it on a
// worker and queues thumbnails/text extraction afterwards.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

#include "common.h"
#include "db/repo.h"
#include "render/engine.h"
#include "storage/blob_store.h"

namespace jocasta {

struct IngestOptions {
    bool move = false;                 // move instead of copy
    uint64_t max_bytes = 2ull * 1024 * 1024 * 1024;
    RenderLimits limits;
};

struct ImportOutcome {
    enum class Kind { imported, duplicate, skipped, failed, cancelled } kind = Kind::failed;
    int64_t document_id = 0;
    int64_t duplicate_of = 0;
    std::string sha256;
    std::string error;
    std::string mime;
    std::string title;
};

using IngestProgress = std::function<void(uint64_t copied, uint64_t total)>;

class IngestService {
public:
    IngestService(IDocumentRepo& repo, BlobStore& store);

    ImportOutcome import_one(const std::filesystem::path& path, const IngestOptions& options,
                             std::stop_token stop = {}, const IngestProgress& progress = {});

private:
    IDocumentRepo& repo_;
    BlobStore& store_;
};

std::string title_from_filename(std::string_view filename);
std::string source_folder_of(const std::filesystem::path& path);
std::string json_escape(std::string_view text);

}  // namespace jocasta
