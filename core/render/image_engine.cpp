#include "render/image_engine.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

namespace jocasta {

Status ImageEngine::open(const std::filesystem::path& path) {
    std::error_code ec;
    uint64_t size = std::filesystem::file_size(path, ec);
    if (ec) return Status::error(Error::io, "cannot stat image: " + ec.message());
    if (size > 512ull * 1024 * 1024)
        return Status::error(Error::limit_exceeded, "image file is too large to preview");
    std::ifstream in(path, std::ios::binary);
    if (!in) return Status::error(Error::io, "cannot open image");
    std::vector<unsigned char> bytes(static_cast<size_t>(size));
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (static_cast<size_t>(in.gcount()) != bytes.size())
        return Status::error(Error::io, "could not read the whole image");

    int w = 0, h = 0, comp = 0;
    if (!stbi_info_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &comp))
        return Status::error(Error::unsupported, "unrecognized image format");
    const double megapixels = (double)w * (double)h / 1e6;
    if (w <= 0 || h <= 0 || megapixels > limits_.max_image_megapixels)
        return Status::error(Error::limit_exceeded,
                             "image is " + std::to_string(w) + "x" + std::to_string(h) +
                                 " pixels, above the preview limit");

    int channels = 0;
    stbi_uc* data = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 4);
    if (!data) return Status::error(Error::unsupported, "image decoder rejected the file");
    source_.width = w;
    source_.height = h;
    source_.stride = w * 4;
    source_.pixels.assign(data, data + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    stbi_image_free(data);
    opened_ = true;
    return {};
}

SizeF ImageEngine::pageSize(int) const {
    return {static_cast<float>(source_.width), static_cast<float>(source_.height)};
}

Status ImageEngine::render(int page, float scale, Bitmap& out) {
    if (!opened_) return Status::error(Error::conflict, "image is not open");
    if (page != 0) return Status::error(Error::invalid_argument, "images have one page");
    if (scale <= 0) scale = 1;
    int w = std::max(1, static_cast<int>(std::lround(source_.width * scale)));
    int h = std::max(1, static_cast<int>(std::lround(source_.height * scale)));
    const double mp = (double)w * h / 1e6;
    if (mp > limits_.max_render_megapixels)
        return Status::error(Error::limit_exceeded, "scaled image would exceed the render pixel limit");
    if (w == source_.width && h == source_.height) {
        out = source_;
        return {};
    }
    out = resize_rgba(source_, w, h);
    return {};
}

}  // namespace jocasta
