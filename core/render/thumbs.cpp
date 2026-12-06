#include "render/thumbs.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "ingest/mime_sniff.h"
#include "render/engine.h"

namespace jocasta {
namespace {

void png_writer(void* context, void* data, int size) {
    auto* out = static_cast<std::vector<uint8_t>*>(context);
    const auto* p = static_cast<const uint8_t*>(data);
    out->insert(out->end(), p, p + size);
}

}  // namespace

Result<std::vector<uint8_t>> render_thumbnail_png(std::string_view mime, const std::filesystem::path& path, int box,
                                                  const RenderLimits& limits) {
    auto engine = make_view_engine(mime, limits);
    if (!engine) return Status::error(Error::unsupported, "no preview engine for this type");
    if (auto st = engine->open(path); !st) return st;
    SizeF size = engine->pageSize(0);
    if (size.width <= 0 || size.height <= 0)
        return Status::error(Error::unsupported, "document has no drawable size");
    float scale = std::min(box / size.width, box / size.height);
    if (scale <= 0) scale = 1;
    Bitmap bitmap;
    if (auto st = engine->render(0, scale, bitmap); !st) return st;
    return encode_png(bitmap);
}

Result<std::vector<uint8_t>> encode_png(const Bitmap& bitmap) {
    if (bitmap.empty()) return Status::error(Error::invalid_argument, "nothing to encode");
    std::vector<uint8_t> png;
    png.reserve(bitmap.pixels.size() / 4);
    if (!stbi_write_png_to_func(png_writer, &png, bitmap.width, bitmap.height, 4, bitmap.pixels.data(),
                                bitmap.stride)) {
        return Status::error(Error::internal, "PNG encoding failed");
    }
    return png;
}

bool write_png_file(const std::filesystem::path& path, const Bitmap& bitmap) {
    if (bitmap.empty()) return false;
    // Encode to memory and write through std::ofstream: stb takes a narrow
    // path, which mangles non-ASCII locations on Windows (F8).
    auto png = encode_png(bitmap);
    if (!png) return false;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(png->data()), static_cast<std::streamsize>(png->size()));
    out.flush();
    return static_cast<bool>(out);
}

}  // namespace jocasta
