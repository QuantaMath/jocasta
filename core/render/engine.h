// One interface for PDF and image viewing (Section 12).
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "common.h"

namespace jocasta {

struct Bitmap {
    int width = 0;
    int height = 0;
    int stride = 0;
    std::vector<uint8_t> pixels;   // RGBA8, top-down

    bool empty() const { return width <= 0 || height <= 0 || pixels.empty(); }
    size_t bytes() const { return pixels.size(); }
};

struct SizeF { float width = 0; float height = 0; };
struct RectF { float x = 0; float y = 0; float width = 0; float height = 0; };

struct RenderLimits {
    int max_image_megapixels = 100;
    int max_render_megapixels = 40;
    int max_pdf_bytes = 512 * 1024 * 1024;
    int render_timeout_ms = 10000;
    int text_timeout_ms = 15000;
};

class IViewEngine {
public:
    virtual ~IViewEngine() = default;
    virtual Status open(const std::filesystem::path& path) = 0;
    virtual int pageCount() const = 0;
    virtual SizeF pageSize(int page) const = 0;
    virtual Status render(int page, float scale, Bitmap& out) = 0;
    virtual std::vector<RectF> findText(int page, const std::string& needle) = 0;
    virtual std::string pageText(int page) = 0;
    virtual std::string documentText() { return {}; }
    virtual int imageWidth() const { return 0; }
    virtual int imageHeight() const { return 0; }
    virtual void set_limits(const RenderLimits& limits) { limits_ = limits; }

protected:
    RenderLimits limits_;
};

std::unique_ptr<IViewEngine> make_view_engine(std::string_view mime,
                                              const RenderLimits& limits = {});

// Bilinear RGBA resize used by thumbnails and scaled image rendering.
Bitmap resize_rgba(const Bitmap& src, int width, int height);

// Fits width/height into a box, preserving aspect ratio.
SizeF fit_box(int width, int height, int box);

}  // namespace jocasta
