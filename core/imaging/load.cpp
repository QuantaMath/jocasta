#include "imaging/load.h"

#include <mupdf/fitz.h>

#include "platform.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include "imaging/process.h"

#if JOCASTA_HAVE_JPEG
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#endif

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

namespace jocasta {
namespace {

bool over_pixel_limit(int width, int height, int max_megapixels) {
    return max_megapixels > 0 &&
           static_cast<double>(width) * static_cast<double>(height) / 1e6 > max_megapixels;
}

std::string limit_message(int width, int height) {
    return "image is " + std::to_string(width) + "x" + std::to_string(height) +
           " pixels, above the limit";
}

// stb decodes HDR to float, not to 8 bits. Tone-map with Reinhard so bright
// values roll off instead of clipping and the result matches a normal preview.
Result<Bitmap> decode_hdr(const std::string& narrow, int width, int height, int max_megapixels) {
    if (over_pixel_limit(width, height, max_megapixels))
        return Status::error(Error::limit_exceeded, limit_message(width, height));
    int w = width, h = height, channels = 0;
    float* data = stbi_loadf(narrow.c_str(), &w, &h, &channels, 4);
    if (!data) return Status::error(Error::unsupported, "the HDR decoder rejected the file");

    Bitmap out;
    out.width = w;
    out.height = h;
    out.stride = w * 4;
    out.pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    constexpr double kExposure = 1.0;
    for (size_t i = 0; i < static_cast<size_t>(w) * static_cast<size_t>(h); i++) {
        for (int c = 0; c < 3; c++) {
            double value = static_cast<double>(data[i * 4 + c]) * kExposure;
            if (!(value > 0)) value = 0;   // NaN and negative samples become black
            if (!std::isfinite(value)) value = 1;   // infinite highlight maps to white
            const double mapped = std::clamp(value / (1 + value), 0.0, 1.0);
            out.pixels[i * 4 + c] = static_cast<uint8_t>(std::lround(mapped * 255));
        }
        out.pixels[i * 4 + 3] = 255;
    }
    stbi_image_free(data);
    return out;
}

void ignore_mupdf_message(void*, const char*) {}

struct MupdfHolder {
    fz_context* context = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    MupdfHolder() {
        if (!context) return;
        // Decode failures are reported through the returned Status; keep the
        // default callbacks from writing "unhandled exception" to stderr.
        fz_set_error_callback(context, ignore_mupdf_message, nullptr);
        fz_set_warning_callback(context, ignore_mupdf_message, nullptr);
    }
    ~MupdfHolder() {
        if (context) fz_drop_context(context);
    }
};

// MuPDF contexts are not thread safe. Image decoding shares one context and
// holds this lock, the same way PdfEngine guards its own context.
std::mutex& mupdf_mutex() {
    static std::mutex mutex;
    return mutex;
}

fz_context* mupdf_context() {
    static MupdfHolder holder;
    return holder.context;
}

Bitmap bitmap_from_pixmap(const fz_pixmap* pixmap) {
    Bitmap out;
    out.width = pixmap->w;
    out.height = pixmap->h;
    out.stride = pixmap->w * 4;
    out.pixels.resize(static_cast<size_t>(pixmap->w) * static_cast<size_t>(pixmap->h) * 4);

    const int n = pixmap->n;
    const int colors = n - (pixmap->alpha ? 1 : 0);
    for (int y = 0; y < pixmap->h; y++) {
        const unsigned char* row =
            pixmap->samples + static_cast<size_t>(y) * static_cast<size_t>(pixmap->stride);
        uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * out.stride;
        for (int x = 0; x < pixmap->w; x++) {
            const unsigned char* src = row + static_cast<size_t>(x) * n;
            uint8_t r, g, b;
            if (colors <= 2) {
                r = g = b = src[0];
            } else if (colors >= 4) {
                // CMYK samples; a plain additive conversion is enough for a preview.
                const int k = src[3];
                r = static_cast<uint8_t>(255 - std::min(255, src[0] + k));
                g = static_cast<uint8_t>(255 - std::min(255, src[1] + k));
                b = static_cast<uint8_t>(255 - std::min(255, src[2] + k));
            } else {
                r = src[0];
                g = src[1];
                b = src[2];
            }
            uint8_t* pixel = dst + static_cast<size_t>(x) * 4;
            pixel[0] = r;
            pixel[1] = g;
            pixel[2] = b;
            pixel[3] = pixmap->alpha ? src[n - 1] : 255;
        }
    }
    return out;
}

Result<Bitmap> decode_with_mupdf(const std::filesystem::path& path, int max_megapixels) {
    const std::string name = path_to_utf8(path);
    const std::string extension = ascii_lower(path.extension().string());
    const bool svg = extension == ".svg";

    std::lock_guard lock(mupdf_mutex());
    fz_context* ctx = mupdf_context();
    if (!ctx) return Status::error(Error::internal, "cannot create the image decoding context");

    fz_buffer* buffer = nullptr;
    fz_image* image = nullptr;
    fz_pixmap* pixmap = nullptr;
    bool too_large = false;
    int detected_width = 0;
    int detected_height = 0;
    Status failure;

    fz_try(ctx) {
        buffer = fz_read_file(ctx, name.c_str());
        if (!buffer) fz_throw(ctx, FZ_ERROR_FORMAT, "the image file is empty");
        if (svg)
            image = fz_new_image_from_svg(ctx, buffer, nullptr, nullptr);
        else
            image = fz_new_image_from_buffer(ctx, buffer);
        if (!image) fz_throw(ctx, FZ_ERROR_FORMAT, "MuPDF did not recognize the image");
        detected_width = image->w;
        detected_height = image->h;
        if (detected_width <= 0 || detected_height <= 0)
            fz_throw(ctx, FZ_ERROR_FORMAT, "the image has no pixels");
        if (over_pixel_limit(detected_width, detected_height, max_megapixels)) {
            too_large = true;
            fz_throw(ctx, FZ_ERROR_LIMIT, "image exceeds the pixel limit");
        }
        pixmap = fz_get_pixmap_from_image(ctx, image, nullptr, nullptr, nullptr, nullptr);
        if (!pixmap || pixmap->w <= 0 || pixmap->h <= 0)
            fz_throw(ctx, FZ_ERROR_FORMAT, "the image has no pixels");
        detected_width = pixmap->w;
        detected_height = pixmap->h;
        if (over_pixel_limit(detected_width, detected_height, max_megapixels)) {
            too_large = true;
            fz_throw(ctx, FZ_ERROR_LIMIT, "image exceeds the pixel limit");
        }
    }
    fz_catch(ctx) {
        if (too_large) {
            failure = Status::error(Error::limit_exceeded,
                                    limit_message(detected_width, detected_height));
        } else {
            failure = Status::error(
                Error::unsupported,
                "no decoder for this image format: " +
                    (extension.empty() ? std::string("(none)") : extension));
        }
    }

    if (!failure.ok()) {
        if (pixmap) fz_drop_pixmap(ctx, pixmap);
        if (image) fz_drop_image(ctx, image);
        if (buffer) fz_drop_buffer(ctx, buffer);
        return failure;
    }

    Bitmap out = bitmap_from_pixmap(pixmap);
    fz_drop_pixmap(ctx, pixmap);
    fz_drop_image(ctx, image);
    fz_drop_buffer(ctx, buffer);
    return out;
}

}  // namespace

#if JOCASTA_HAVE_JPEG
namespace {

bool jpeg_magic(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    unsigned char soi[2] = {0, 0};
    if (!in.read(reinterpret_cast<char*>(soi), 2)) return false;
    return soi[0] == 0xFF && soi[1] == 0xD8;
}

// Reads the frame size from a start-of-frame marker, so the pixel limit is
// checked before the decoder allocates anything.
bool jpeg_dimensions(const std::filesystem::path& path, int& width, int& height) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    unsigned char soi[2] = {0, 0};
    if (!in.read(reinterpret_cast<char*>(soi), 2) || soi[0] != 0xFF || soi[1] != 0xD8) return false;
    for (int guard = 0; guard < 256; guard++) {
        unsigned char marker[2] = {0, 0};
        if (!in.read(reinterpret_cast<char*>(marker), 2)) return false;
        if (marker[0] != 0xFF) return false;
        if (marker[1] == 0xD8 || marker[1] == 0x01 || (marker[1] >= 0xD0 && marker[1] <= 0xD7)) continue;
        if (marker[1] == 0xD9 || marker[1] == 0xDA) return false;   // end of image / start of scan
        unsigned char length_bytes[2] = {0, 0};
        if (!in.read(reinterpret_cast<char*>(length_bytes), 2)) return false;
        const int length = (length_bytes[0] << 8) | length_bytes[1];
        if (length < 2) return false;
        const bool sof = marker[1] >= 0xC0 && marker[1] <= 0xCF &&
                         marker[1] != 0xC4 && marker[1] != 0xC8 && marker[1] != 0xCC;
        if (sof) {
            unsigned char frame[5] = {0, 0, 0, 0, 0};   // precision, height, width
            if (length < 7 || !in.read(reinterpret_cast<char*>(frame), 5)) return false;
            height = (frame[1] << 8) | frame[2];
            width = (frame[3] << 8) | frame[4];
            return width > 0 && height > 0;
        }
        in.seekg(length - 2, std::ios::cur);
    }
    return false;
}

// Decodes a JPEG with OpenCV, at the smallest DCT scale that still covers
// `target_side` (0 keeps full resolution). imgcodecs downscales inside the
// decoder, so a 12 MP proxy costs a fraction of a full decode. EXIF rotation
// stays off: load_image_rgba applies the tag itself, after scaling.
Result<Bitmap> decode_jpeg(const std::filesystem::path& path, int max_megapixels, int target_side) {
    int full_w = 0, full_h = 0;
    if (!jpeg_dimensions(path, full_w, full_h))
        return Status::error(Error::unsupported, "image has no pixels");
    if (over_pixel_limit(full_w, full_h, max_megapixels))
        return Status::error(Error::limit_exceeded, limit_message(full_w, full_h));
    // 2, 4 and 8 are the only scales imgcodecs defines. Pick the largest scale
    // (smallest image) whose long side still reaches the target.
    int scale = 1;
    if (target_side > 0)
        for (int candidate : {2, 4, 8})
            if (std::max(full_w, full_h) / candidate >= target_side) scale = candidate;
    int flag = cv::IMREAD_COLOR | cv::IMREAD_IGNORE_ORIENTATION;
    if (scale == 2) flag |= cv::IMREAD_REDUCED_COLOR_2;
    else if (scale == 4) flag |= cv::IMREAD_REDUCED_COLOR_4;
    else if (scale == 8) flag |= cv::IMREAD_REDUCED_COLOR_8;
    cv::Mat bgr;
    try {
        bgr = cv::imread(path_to_utf8(path), flag);
    } catch (const cv::Exception&) {
        return Status::error(Error::unsupported, "the JPEG decoder rejected the file");
    }
    if (bgr.empty()) return Status::error(Error::unsupported, "the JPEG decoder rejected the file");
    cv::Mat rgba;
    cv::cvtColor(bgr, rgba, bgr.channels() == 4 ? cv::COLOR_BGRA2RGBA : cv::COLOR_BGR2RGBA);
    Bitmap out;
    out.width = rgba.cols;
    out.height = rgba.rows;
    out.stride = rgba.cols * 4;
    out.pixels.assign(rgba.data, rgba.data + static_cast<size_t>(out.stride) * static_cast<size_t>(out.height));
    return out;
}

}  // namespace
#endif

int read_exif_orientation(const std::filesystem::path& path) {
    // Only JPEG carries the orientation tag in practice; a tiny in-tree reader
    // avoids a metadata dependency. Returns 1 (upright) when absent or broken.
    std::ifstream in(path, std::ios::binary);
    if (!in) return 1;
    unsigned char soi[2] = {0, 0};
    if (!in.read(reinterpret_cast<char*>(soi), 2) || soi[0] != 0xFF || soi[1] != 0xD8) return 1;
    for (int guard = 0; guard < 64; guard++) {
        unsigned char marker[2] = {0, 0};
        if (!in.read(reinterpret_cast<char*>(marker), 2)) return 1;
        if (marker[0] != 0xFF) return 1;
        if (marker[1] == 0xD9 || marker[1] == 0xDA) return 1;   // end of image / start of scan
        unsigned char length_bytes[2] = {0, 0};
        if (!in.read(reinterpret_cast<char*>(length_bytes), 2)) return 1;
        const int length = (length_bytes[0] << 8) | length_bytes[1];
        if (length < 2) return 1;
        if (marker[1] != 0xE1) {
            in.seekg(length - 2, std::ios::cur);
            continue;
        }
        std::vector<unsigned char> payload(static_cast<size_t>(length - 2));
        if (!in.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(payload.size())))
            return 1;
        // "Exif\0\0" then a TIFF header whose IFD0 holds tag 0x0112.
        if (payload.size() < 14 || std::memcmp(payload.data(), "Exif\0\0", 6) != 0) continue;
        const unsigned char* tiff = payload.data() + 6;
        const bool little = tiff[0] == 'I' && tiff[1] == 'I';
        auto u16 = [little](const unsigned char* p) {
            return little ? (p[0] | (p[1] << 8)) : ((p[0] << 8) | p[1]);
        };
        auto u32 = [little](const unsigned char* p) {
            return little ? (p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24))
                          : ((p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]);
        };
        const size_t tiff_size = payload.size() - 6;
        if (tiff_size < 8) continue;
        const size_t ifd = u32(tiff + 4);
        if (ifd + 2 > tiff_size) continue;
        const int entries = u16(tiff + ifd);
        for (int i = 0; i < entries; i++) {
            const size_t entry = ifd + 2 + static_cast<size_t>(i) * 12;
            if (entry + 12 > tiff_size) break;
            if (u16(tiff + entry) != 0x0112) continue;
            const int value = u16(tiff + entry + 8);
            return (value >= 1 && value <= 8) ? value : 1;
        }
    }
    return 1;
}

Status apply_orientation(Bitmap& bitmap, int orientation) {
    switch (orientation) {
        case 1: return {};
        case 2:  // mirror horizontal
            for (int y = 0; y < bitmap.height; y++)
                for (int x = 0; x < bitmap.width / 2; x++) {
                    uint8_t* a = &bitmap.pixels[static_cast<size_t>(y * bitmap.width + x) * 4];
                    uint8_t* b = &bitmap.pixels[static_cast<size_t>(y * bitmap.width + bitmap.width - 1 - x) * 4];
                    for (int c = 0; c < 4; c++) std::swap(a[c], b[c]);
                }
            return {};
        case 3: return rotate_image(bitmap, 180);
        case 4:  // mirror vertical
            for (int y = 0; y < bitmap.height / 2; y++)
                for (int x = 0; x < bitmap.width; x++) {
                    uint8_t* a = &bitmap.pixels[static_cast<size_t>(y * bitmap.width + x) * 4];
                    uint8_t* b =
                        &bitmap.pixels[static_cast<size_t>((bitmap.height - 1 - y) * bitmap.width + x) * 4];
                    for (int c = 0; c < 4; c++) std::swap(a[c], b[c]);
                }
            return {};
        case 5:  // transpose
        case 6:  // rotate 90 clockwise: EXIF 6
        case 7:  // transverse
        case 8:  // rotate 270 clockwise
            if (auto st = rotate_image(bitmap, orientation == 6 ? 90 : orientation == 8 ? 270 : 90); !st) return st;
            if (orientation == 5 || orientation == 7) {
                for (int y = 0; y < bitmap.height; y++)
                    for (int x = 0; x < bitmap.width / 2; x++) {
                        uint8_t* a = &bitmap.pixels[static_cast<size_t>(y * bitmap.width + x) * 4];
                        uint8_t* b =
                            &bitmap.pixels[static_cast<size_t>(y * bitmap.width + bitmap.width - 1 - x) * 4];
                        for (int c = 0; c < 4; c++) std::swap(a[c], b[c]);
                    }
            }
            return {};
        default: return {};
    }
}

Result<Bitmap> load_image_rgba(const std::filesystem::path& path, int max_megapixels, int target_side) {
#if JOCASTA_HAVE_JPEG
    if (jpeg_magic(path)) {
        auto decoded = decode_jpeg(path, max_megapixels, target_side);
        if (!decoded) return decoded.status();
        // Turbo ignores EXIF, same as stb; a portrait phone photo would open
        // sideways. The tag is read from the file before scaling, so the
        // reduced image turns upright the same way.
        if (auto st = apply_orientation(*decoded, read_exif_orientation(path)); !st) return st;
        return decoded;
    }
#endif
    int w = 0, h = 0, channels = 0;
    // stb takes a narrow path; the wizard deals in the same encoding.
    const std::string narrow = path.string();
    if (stbi_info(narrow.c_str(), &w, &h, &channels)) {
        if (w <= 0 || h <= 0) return Status::error(Error::unsupported, "image has no pixels");
        if (over_pixel_limit(w, h, max_megapixels))
            return Status::error(Error::limit_exceeded, limit_message(w, h));
        if (stbi_is_hdr(narrow.c_str())) return decode_hdr(narrow, w, h, max_megapixels);

        stbi_uc* data = stbi_load(narrow.c_str(), &w, &h, &channels, 4);
        if (data) {
            Bitmap out;
            out.width = w;
            out.height = h;
            out.stride = w * 4;
            out.pixels.assign(data,
                              data + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
            stbi_image_free(data);
            // stb ignores EXIF; a portrait phone photo would open sideways.
            if (auto st = apply_orientation(out, read_exif_orientation(path)); !st) return st;
            return out;
        }
    }

    // TIFF, SVG, JPX/JXR and anything else stb cannot read.
    auto bitmap = decode_with_mupdf(path, max_megapixels);
    // Those decoders have no DCT scaling, so a proxy is a second, cheaper pass.
    if (bitmap && target_side > 0 && std::max(bitmap->width, bitmap->height) > target_side * 2) {
        const float scale = static_cast<float>(target_side) /
                            static_cast<float>(std::max(bitmap->width, bitmap->height));
        *bitmap = resize_rgba(*bitmap, std::max(1, static_cast<int>(std::lround(bitmap->width * scale))),
                              std::max(1, static_cast<int>(std::lround(bitmap->height * scale))));
    }
    return bitmap;
}

}  // namespace jocasta
