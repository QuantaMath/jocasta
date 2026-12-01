#include "ingest/mime_sniff.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace jocasta {
namespace {

constexpr std::string_view kPdf = "application/pdf";
constexpr std::string_view kPng = "image/png";
constexpr std::string_view kJpeg = "image/jpeg";
constexpr std::string_view kGif = "image/gif";
constexpr std::string_view kBmp = "image/bmp";
constexpr std::string_view kWebp = "image/webp";
constexpr std::string_view kText = "text/plain";
constexpr std::string_view kMarkdown = "text/markdown";
constexpr std::string_view kBinary = "application/octet-stream";

bool is_utf8_text(const unsigned char* p, size_t n) {
    size_t i = 0;
    bool printable = true;
    while (i < n) {
        unsigned char c = p[i];
        if (c == 0) return false;
        if (c < 0x20 && c != '\n' && c != '\r' && c != '\t' && c != '\f') { printable = false; break; }
        if (c < 0x80) { i++; continue; }
        int extra = 0;
        if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        else return false;
        if (i + extra >= n) break;   // truncated sample, not invalid
        for (int k = 1; k <= extra; k++)
            if ((p[i + k] & 0xC0) != 0x80) return false;
        i += extra + 1;
    }
    return printable;
}

std::string lower_ext(std::string_view filename) {
    size_t dot = filename.find_last_of('.');
    std::string ext = dot == std::string_view::npos ? "" : std::string(filename.substr(dot + 1));
    for (char& c : ext) c = (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    return ext;
}

}  // namespace

SniffResult sniff_bytes(const void* data, size_t len, std::string_view filename) {
    const auto* p = static_cast<const unsigned char*>(data);
    SniffResult r;
    r.mime = std::string(kBinary);

    if (len >= 5 && std::memcmp(p, "%PDF-", 5) == 0) {
        r.mime = std::string(kPdf);
        r.extension = "pdf";
        r.previewable = true;
        return r;
    }
    if (len >= 8 && std::memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0) {
        r.mime = std::string(kPng); r.extension = "png"; r.previewable = true; return r;
    }
    if (len >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) {
        r.mime = std::string(kJpeg); r.extension = "jpg"; r.previewable = true; return r;
    }
    if (len >= 6 && (std::memcmp(p, "GIF87a", 6) == 0 || std::memcmp(p, "GIF89a", 6) == 0)) {
        r.mime = std::string(kGif); r.extension = "gif"; r.previewable = true; return r;
    }
    if (len >= 2 && p[0] == 'B' && p[1] == 'M') {
        r.mime = std::string(kBmp); r.extension = "bmp"; r.previewable = true; return r;
    }
    if (len >= 12 && std::memcmp(p, "RIFF", 4) == 0 && std::memcmp(p + 8, "WEBP", 4) == 0) {
        r.mime = std::string(kWebp); r.extension = "webp"; r.previewable = true; return r;
    }
    if (len >= 4 && p[0] == 0xFF && p[1] == 0x4F && p[2] == 0xFF && p[3] == 0x51) {
        r.mime = "image/jxl"; r.extension = "jxl"; r.previewable = true; return r;
    }

    std::string ext = lower_ext(filename);
    if (ext == "txt" || ext == "log" || ext == "csv" || ext == "json" || ext == "xml") {
        if (is_utf8_text(p, len)) { r.mime = std::string(kText); r.extension = ext; r.text = true; return r; }
    }
    if (ext == "md" || ext == "markdown") {
        r.mime = std::string(kMarkdown); r.extension = "md"; r.text = true; return r;
    }
    if (is_utf8_text(p, len)) {
        r.mime = std::string(kText);
        r.extension = ext.empty() ? "txt" : ext;
        r.text = true;
        return r;
    }
    if (!ext.empty()) r.extension = ext;
    return r;
}

SniffResult sniff_file(const std::filesystem::path& path) {
    std::array<unsigned char, 4096> buf{};
    std::ifstream in(path, std::ios::binary);
    if (!in) return SniffResult{std::string(kBinary), "", false, false};
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    size_t n = static_cast<size_t>(in.gcount());
    return sniff_bytes(buf.data(), n, path.filename().string());
}

bool mime_is_image(std::string_view mime) {
    return mime == kPng || mime == kJpeg || mime == kGif || mime == kBmp || mime == kWebp || mime == "image/jxl";
}
bool mime_is_pdf(std::string_view mime) { return mime == kPdf; }
bool mime_is_text(std::string_view mime) { return mime == kText || mime == kMarkdown; }

std::string extension_for_mime(std::string_view mime) {
    if (mime == kPdf) return "pdf";
    if (mime == kPng) return "png";
    if (mime == kJpeg) return "jpg";
    if (mime == kGif) return "gif";
    if (mime == kBmp) return "bmp";
    if (mime == kWebp) return "webp";
    if (mime == kMarkdown) return "md";
    if (mime == kText) return "txt";
    return {};
}

}  // namespace jocasta
