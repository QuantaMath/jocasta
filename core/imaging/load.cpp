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
#include <csetjmp>
#include <cstdio>
extern "C" {
#include <jpeglib.h>
}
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

// libjpeg reports errors by longjmp, so every decoder call sits inside this
// frame. Nothing with a destructor may be live across the setjmp point.
struct JpegError {
    jpeg_error_mgr base;
    jmp_buf jump;
};

void jpeg_fail(j_common_ptr info) {
    auto* error = reinterpret_cast<JpegError*>(info->err);
    longjmp(error->jump, 1);
}

void jpeg_quiet(j_common_ptr) {}

bool jpeg_magic(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    unsigned char soi[2] = {0, 0};
    if (!in.read(reinterpret_cast<char*>(soi), 2)) return false;
    return soi[0] == 0xFF && soi[1] == 0xD8;
}

// Decodes a JPEG at the smallest DCT scale that still covers `target_side`
// (0 keeps full resolution). libjpeg-turbo does the downscale inside the
// decoder, so a 12 MP proxy costs a fraction of a full decode.
Result<Bitmap> decode_jpeg(const std::filesystem::path& path, int max_megapixels, int target_side) {
    std::FILE* file = std::fopen(path.string().c_str(), "rb");
    if (!file) return Status::error(Error::io, "cannot open the JPEG");
    jpeg_decompress_struct info{};
    JpegError error{};
    info.err = jpeg_std_error(&error.base);
    error.base.error_exit = jpeg_fail;
    error.base.output_message = jpeg_quiet;
    // The decoder can longjmp out of any call below, so it owns no objects
    // with destructors: the pixel buffer is malloc'd and released by hand.
    unsigned char* pixels = nullptr;
    unsigned char* row = nullptr;
    bool created = false;
    if (setjmp(error.jump)) {
        if (created) jpeg_destroy_decompress(&info);
        std::free(pixels);
        std::free(row);
        std::fclose(file);
        return Status::error(Error::unsupported, "the JPEG decoder rejected the file");
    }
    jpeg_create_decompress(&info);
    created = true;
    jpeg_stdio_src(&info, file);
    jpeg_read_header(&info, TRUE);
    const int full_w = static_cast<int>(info.image_width);
    const int full_h = static_cast<int>(info.image_height);
    if (full_w <= 0 || full_h <= 0) {
        jpeg_destroy_decompress(&info);
        std::fclose(file);
        return Status::error(Error::unsupported, "image has no pixels");
    }
    if (over_pixel_limit(full_w, full_h, max_megapixels)) {
        jpeg_destroy_decompress(&info);
        std::fclose(file);
        return Status::error(Error::limit_exceeded, limit_message(full_w, full_h));
    }
    if (target_side > 0) {
        // 2, 4 and 8 are the only scales libjpeg defines. Pick the largest
        // scale (smallest image) whose long side still reaches the target.
        int scale = 1;
        for (int candidate : {2, 4, 8}) {
            if (std::max(full_w, full_h) / candidate >= target_side) scale = candidate;
        }
        info.scale_num = 1;
        info.scale_denom = scale;
    }
    jpeg_start_decompress(&info);
    const int w = static_cast<int>(info.output_width);
    const int h = static_cast<int>(info.output_height);
    if (w <= 0 || h <= 0) {
        jpeg_destroy_decompress(&info);
        std::fclose(file);
        return Status::error(Error::unsupported, "image has no pixels");
    }
    pixels = static_cast<unsigned char*>(std::malloc(static_cast<size_t>(w) * static_cast<size_t>(h) * 4));
    row = static_cast<unsigned char*>(std::malloc(static_cast<size_t>(w) * 4));
    if (!pixels || !row) {
        jpeg_destroy_decompress(&info);
        std::fclose(file);
        std::free(pixels);
        std::free(row);
        return Status::error(Error::io, "not enough memory to decode the image");
    }
    // The decoder writes 3 or 1 bytes per pixel; expand to RGBA in place, one
    // row at a time, so no second full-size buffer is needed.
    const size_t stride = static_cast<size_t>(w) * 4;
    const int components = info.out_color_components;
    while (info.output_scanline < info.output_height) {
        JSAMPROW rows[1] = {row};
        jpeg_read_scanlines(&info, rows, 1);
        const int y = static_cast<int>(info.output_scanline) - 1;
        unsigned char* dst = pixels + static_cast<size_t>(y) * stride;
        for (int x = w - 1; x >= 0; x--) {
            const unsigned char* src = row + static_cast<size_t>(x) * static_cast<size_t>(components);
            unsigned char* pixel = dst + static_cast<size_t>(x) * 4;
            if (components == 1) {
                pixel[0] = pixel[1] = pixel[2] = src[0];
            } else {
                pixel[0] = src[0];
                pixel[1] = src[1];
                pixel[2] = src[2];
            }
            pixel[3] = 255;
        }
    }
    jpeg_finish_decompress(&info);
    jpeg_destroy_decompress(&info);
    std::fclose(file);
    std::free(row);
    Bitmap out;
    out.width = w;
    out.height = h;
    out.stride = static_cast<int>(stride);
    out.pixels.assign(pixels, pixels + stride * static_cast<size_t>(h));
    std::free(pixels);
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
