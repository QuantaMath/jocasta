// SHA-256 (FIPS 180-4), incremental so ingest can hash while copying.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace jocasta {

class Sha256 {
public:
    Sha256();
    void update(const void* data, size_t len);
    std::array<uint8_t, 32> finish();

    static std::array<uint8_t, 32> digest(std::string_view data);
    static std::string hex(const std::array<uint8_t, 32>& bytes);
    static std::string hex_of(std::string_view data) { return hex(digest(data)); }

private:
    void block(const uint8_t* p);
    std::array<uint32_t, 8> h_{};
    std::array<uint8_t, 64> buf_{};
    size_t buf_len_ = 0;
    uint64_t total_ = 0;
    bool finished_ = false;
};

// Streams `path` and returns its lowercase hex digest. Errors are reported
// through `status`; the digest is empty on failure.
std::string sha256_file(const std::filesystem::path& path, std::string* error = nullptr);

}  // namespace jocasta
