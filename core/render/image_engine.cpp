#include "render/image_engine.h"

#include <algorithm>
#include <cmath>

#include "imaging/load.h"

namespace jocasta {

Status ImageEngine::open(const std::filesystem::path& path) {
    std::error_code ec;
    uint64_t size = std::filesystem::file_size(path, ec);
    if (ec) return Status::error(Error::io, "cannot stat image: " + ec.message());
    if (size > 512ull * 1024 * 1024)
        return Status::error(Error::limit_exceeded, "image file is too large to preview");

    // One decoder path for previews, thumbnails and image-derived PDFs.
    auto bitmap = load_image_rgba(path, limits_.max_image_megapixels);
    if (!bitmap) return bitmap.status();
    source_ = std::move(*bitmap);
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
