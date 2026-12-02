#pragma once
#include <atomic>
#include <filesystem>
#include <string>

#include "common.h"
#include "platform.h"
#include "db/repo.h"

namespace jocasta {
namespace test {

struct TempDir {
    std::filesystem::path path;
    inline static std::atomic<int> counter{0};
    TempDir() {
        path = std::filesystem::temp_directory_path() /
               ("jocasta-test-" + std::to_string(process_id()) + "-" + std::to_string(counter++));
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

inline std::filesystem::path data_path(const char* name) {
    return std::filesystem::path(JOCASTA_SOURCE_DIR) / "tests" / "data" / name;
}

inline Document make_doc(std::string sha, std::string title, std::string mime = "text/plain") {
    Document d;
    d.sha256 = std::move(sha);
    d.title = std::move(title);
    d.orig_name = d.title + ".txt";
    d.rel_path = "files/aa/bb/" + d.sha256 + ".txt";
    d.mime = std::move(mime);
    d.size_bytes = 100;
    d.added_at = "2026-01-02T03:04:05Z";
    d.modified_at = d.added_at;
    return d;
}

}  // namespace test
}  // namespace jocasta
