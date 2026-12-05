// Type detection by magic bytes, with the extension as a fallback.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace jocasta {

struct SniffResult {
    std::string mime;
    std::string extension;
    bool previewable = false;   // the viewer can decode it
    bool text = false;          // text extracted directly from bytes
};

SniffResult sniff_file(const std::filesystem::path& path);
SniffResult sniff_bytes(const void* data, size_t len, std::string_view filename = {});

bool mime_is_image(std::string_view mime);
bool mime_is_pdf(std::string_view mime);
bool mime_is_text(std::string_view mime);
std::string extension_for_mime(std::string_view mime);

}  // namespace jocasta
