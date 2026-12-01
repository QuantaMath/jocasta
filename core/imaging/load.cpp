#include "imaging/load.h"

#include <cstdio>
#include <vector>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

namespace jocasta {

Result<Bitmap> load_image_rgba(const std::filesystem::path& path, int max_megapixels) {
    int w = 0, h = 0, channels = 0;
    // stb takes a narrow path; the wizard deals in the same encoding.
    const std::string narrow = path.string();
    if (!stbi_info(narrow.c_str(), &w, &h, &channels))
        return Status::error(Error::unsupported, "unrecognized image format: " + narrow);
    if (w <= 0 || h <= 0) return Status::error(Error::unsupported, "image has no pixels");
    if (max_megapixels > 0 && static_cast<double>(w) * h / 1e6 > max_megapixels)
        return Status::error(Error::limit_exceeded,
                             "image is " + std::to_string(w) + "x" + std::to_string(h) + " pixels, above the limit");
    stbi_uc* data = stbi_load(narrow.c_str(), &w, &h, &channels, 4);
    if (!data) return Status::error(Error::unsupported, "image decoder rejected the file");
    Bitmap out;
    out.width = w;
    out.height = h;
    out.stride = w * 4;
    out.pixels.assign(data, data + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    stbi_image_free(data);
    return out;
}

}  // namespace jocasta
