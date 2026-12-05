#include "ingest/mime_sniff.h"

#include <algorithm>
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
constexpr std::string_view kJxl = "image/jxl";
constexpr std::string_view kTiff = "image/tiff";
constexpr std::string_view kIcon = "image/x-icon";
constexpr std::string_view kTga = "image/x-tga";
constexpr std::string_view kPsd = "image/vnd.adobe.photoshop";
constexpr std::string_view kPnm = "image/x-portable-anymap";
constexpr std::string_view kRadiance = "image/vnd.radiance";
constexpr std::string_view kExr = "image/x-exr";
constexpr std::string_view kDds = "image/vnd-ms.dds";
constexpr std::string_view kQoi = "image/qoi";
constexpr std::string_view kSvg = "image/svg+xml";
constexpr std::string_view kAvif = "image/avif";
constexpr std::string_view kHeic = "image/heic";
constexpr std::string_view kText = "text/plain";
constexpr std::string_view kMarkdown = "text/markdown";
constexpr std::string_view kBinary = "application/octet-stream";

constexpr std::string_view kTgaFooter = "TRUEVISION-XFILE.";

bool is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

bool starts_with(const unsigned char* p, size_t n, std::string_view s) {
    return n >= s.size() && std::memcmp(p, s.data(), s.size()) == 0;
}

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

// SVG starts with either the root element or an XML/DOCTYPE/comment prologue.
bool looks_like_svg(const unsigned char* p, size_t n) {
    size_t i = 0;
    while (i < n && is_space(p[i])) i++;
    if (i >= n || p[i] != '<') return false;
    if (!starts_with(p + i, n - i, "<svg") && !starts_with(p + i, n - i, "<?xml") &&
        !starts_with(p + i, n - i, "<!DOCTYPE svg") && !starts_with(p + i, n - i, "<!--")) {
        return false;
    }
    size_t limit = std::min<size_t>(n, 1024);
    for (size_t j = i; j + 4 <= limit; j++) {
        if (std::memcmp(p + j, "<svg", 4) != 0) continue;
        if (j + 4 >= n) return true;   // truncated tag at the end of the sample
        unsigned char c = p[j + 4];
        if (c == '>' || c == '/' || is_space(c)) return true;
    }
    return false;
}

// The TGA footer is the last 18 bytes: "TRUEVISION-XFILE." plus a NUL.
bool has_tga_footer(const unsigned char* p, size_t n) {
    return n >= 18 && p[n - 1] == 0 &&
           std::memcmp(p + n - 18, kTgaFooter.data(), kTgaFooter.size()) == 0;
}

std::string lower_ext(std::string_view filename) {
    size_t dot = filename.find_last_of('.');
    std::string ext = dot == std::string_view::npos ? "" : std::string(filename.substr(dot + 1));
    for (char& c : ext) c = (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    return ext;
}

struct ImageKind {
    std::string_view mime;
    std::string_view extension;
    bool previewable;
};

// Last resort when the magic bytes are unrecognized: the extension still marks
// the file as an image. SVG needs readable content to qualify.
bool image_from_extension(std::string_view ext, ImageKind& out) {
    if (ext == "tif" || ext == "tiff") out = {kTiff, "tif", true};
    else if (ext == "ico") out = {kIcon, "ico", false};
    else if (ext == "cur") out = {kIcon, "cur", false};
    else if (ext == "tga") out = {kTga, "tga", true};
    else if (ext == "psd") out = {kPsd, "psd", true};
    else if (ext == "pnm" || ext == "ppm" || ext == "pgm" || ext == "pbm") out = {kPnm, "pnm", true};
    else if (ext == "hdr") out = {kRadiance, "hdr", true};
    else if (ext == "pic") out = {kRadiance, "pic", true};
    else if (ext == "exr") out = {kExr, "exr", false};
    else if (ext == "dds") out = {kDds, "dds", false};
    else if (ext == "qoi") out = {kQoi, "qoi", false};
    else if (ext == "svg") out = {kSvg, "svg", true};
    else if (ext == "avif") out = {kAvif, "avif", false};
    else if (ext == "heic" || ext == "heif") out = {kHeic, "heic", false};
    else if (ext == "jpeg" || ext == "jpg") out = {kJpeg, "jpg", true};
    else if (ext == "png") out = {kPng, "png", true};
    else if (ext == "gif") out = {kGif, "gif", true};
    else if (ext == "bmp") out = {kBmp, "bmp", true};
    else if (ext == "webp") out = {kWebp, "webp", true};
    else if (ext == "jxl") out = {kJxl, "jxl", false};
    else return false;
    return true;
}

void set_image(SniffResult& r, std::string_view mime, std::string_view extension, bool previewable) {
    r.mime = std::string(mime);
    r.extension = std::string(extension);
    r.previewable = previewable;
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
        r.mime = std::string(kJxl); r.extension = "jxl"; r.previewable = false; return r;
    }
    // TIFF: little-endian "II*\0" and big-endian "MM\0*".
    if (len >= 4 && ((p[0] == 'I' && p[1] == 'I' && p[2] == 0x2A && p[3] == 0x00) ||
                     (p[0] == 'M' && p[1] == 'M' && p[2] == 0x00 && p[3] == 0x2A))) {
        set_image(r, kTiff, "tif", true); return r;
    }
    // ICO and CUR share the directory header.
    if (len >= 4 && p[0] == 0 && p[1] == 0 && (p[2] == 1 || p[2] == 2) && p[3] == 0) {
        set_image(r, kIcon, "ico", false); return r;
    }
    if (len >= 4 && std::memcmp(p, "8BPS", 4) == 0) {
        set_image(r, kPsd, "psd", true); return r;
    }
    if (len >= 3 && p[0] == 'P' && p[1] >= '1' && p[1] <= '6' && is_space(p[2])) {
        set_image(r, kPnm, "pnm", true); return r;
    }
    if ((len >= 10 && std::memcmp(p, "#?RADIANCE", 10) == 0) ||
        (len >= 6 && std::memcmp(p, "#?RGBE", 6) == 0)) {
        set_image(r, kRadiance, "hdr", true); return r;
    }
    if (len >= 5 && std::memcmp(p, "#?PIC", 5) == 0) {
        set_image(r, kRadiance, "pic", true); return r;
    }
    if (len >= 4 && p[0] == 0x76 && p[1] == 0x2F && p[2] == 0x31 && p[3] == 0x01) {
        set_image(r, kExr, "exr", false); return r;
    }
    if (len >= 4 && std::memcmp(p, "DDS ", 4) == 0) {
        set_image(r, kDds, "dds", false); return r;
    }
    if (len >= 4 && std::memcmp(p, "qoif", 4) == 0) {
        set_image(r, kQoi, "qoi", false); return r;
    }
    // ISO-BMFF: "ftyp" at offset 4, brand at offset 8.
    if (len >= 12 && std::memcmp(p + 4, "ftyp", 4) == 0) {
        std::string_view brand(reinterpret_cast<const char*>(p + 8), 4);
        if (brand == "avif" || brand == "avis") { set_image(r, kAvif, "avif", false); return r; }
        if (brand == "heic" || brand == "heix" || brand == "hevc" || brand == "mif1") {
            set_image(r, kHeic, "heic", false); return r;
        }
    }
    // Small files carry the TGA footer inside the sampled bytes; sniff_file
    // reads the tail separately for larger ones.
    if (has_tga_footer(p, len)) {
        set_image(r, kTga, "tga", true); return r;
    }
    if (looks_like_svg(p, len)) {
        set_image(r, kSvg, "svg", true); return r;
    }

    std::string ext = lower_ext(filename);
    ImageKind by_ext{};
    if (image_from_extension(ext, by_ext) && (ext != "svg" || is_utf8_text(p, len))) {
        set_image(r, by_ext.mime, by_ext.extension, by_ext.previewable);
        return r;
    }
    if (ext == "txt" || ext == "log" || ext == "csv" || ext == "json" || ext == "xml") {
        if (is_utf8_text(p, len)) { r.mime = std::string(kText); r.extension = ext; r.text = true; return r; }
    }
    if (ext == "md" || ext == "markdown") {
        // The extension alone is not evidence: require readable UTF-8 text.
        if (is_utf8_text(p, len)) {
            r.mime = std::string(kMarkdown); r.extension = "md"; r.text = true; return r;
        }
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
    std::ifstream in(path, std::ios::binary);
    if (!in) return SniffResult{std::string(kBinary), "", false, false};

    // TGA has no header magic; the footer is the last 18 bytes. Read it before
    // the 4 KiB head sample so files larger than the sample are recognized.
    std::error_code ec;
    auto size = std::filesystem::file_size(path, ec);
    if (!ec && size >= 18) {
        in.seekg(-18, std::ios::end);
        std::array<unsigned char, 18> tail{};
        in.read(reinterpret_cast<char*>(tail.data()), static_cast<std::streamsize>(tail.size()));
        if (static_cast<size_t>(in.gcount()) == tail.size() && has_tga_footer(tail.data(), tail.size())) {
            SniffResult r;
            set_image(r, kTga, "tga", true);
            return r;
        }
    }

    std::array<unsigned char, 4096> buf{};
    in.clear();
    in.seekg(0, std::ios::beg);
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    size_t n = static_cast<size_t>(in.gcount());
    return sniff_bytes(buf.data(), n, path.filename().string());
}

bool mime_is_image(std::string_view mime) {
    return mime == kPng || mime == kJpeg || mime == kGif || mime == kBmp || mime == kWebp ||
           mime == kJxl || mime == kTiff || mime == kIcon || mime == kTga || mime == kPsd ||
           mime == kPnm || mime == kRadiance || mime == kExr || mime == kDds || mime == kQoi ||
           mime == kSvg || mime == kAvif || mime == kHeic;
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
    if (mime == kJxl) return "jxl";
    if (mime == kTiff) return "tif";
    if (mime == kIcon) return "ico";
    if (mime == kTga) return "tga";
    if (mime == kPsd) return "psd";
    if (mime == kPnm) return "pnm";
    if (mime == kRadiance) return "hdr";
    if (mime == kExr) return "exr";
    if (mime == kDds) return "dds";
    if (mime == kQoi) return "qoi";
    if (mime == kSvg) return "svg";
    if (mime == kAvif) return "avif";
    if (mime == kHeic) return "heic";
    if (mime == kMarkdown) return "md";
    if (mime == kText) return "txt";
    return {};
}

}  // namespace jocasta
