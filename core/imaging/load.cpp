#include "imaging/load.h"

#include <mupdf/fitz.h>

#include "platform.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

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

Result<Bitmap> load_image_rgba(const std::filesystem::path& path, int max_megapixels) {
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
            return out;
        }
    }

    // TIFF, SVG, JPX/JXR and anything else stb cannot read.
    return decode_with_mupdf(path, max_megapixels);
}

}  // namespace jocasta
