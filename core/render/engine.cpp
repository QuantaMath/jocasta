#include "render/engine.h"

#include <algorithm>
#include <cmath>

#include "ingest/mime_sniff.h"
#include "jobs/parallel.h"
#include "render/image_engine.h"
#include "render/pdf_engine.h"

namespace jocasta {

std::unique_ptr<IViewEngine> make_view_engine(std::string_view mime, const RenderLimits& limits) {
    std::unique_ptr<IViewEngine> engine;
    if (mime_is_pdf(mime)) engine = std::make_unique<PdfEngine>();
    else if (mime_is_image(mime)) engine = std::make_unique<ImageEngine>();
    if (engine) engine->set_limits(limits);
    return engine;
}

Bitmap resize_rgba(const Bitmap& src, int width, int height) {
    Bitmap out;
    width = std::max(1, width);
    height = std::max(1, height);
    out.width = width;
    out.height = height;
    out.stride = width * 4;
    out.pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    if (src.width <= 0 || src.height <= 0) return out;

    const double sx = static_cast<double>(src.width) / width;
    const double sy = static_cast<double>(src.height) / height;
    parallel_rows(height, [&](int row_begin, int row_end) {
    for (int y = row_begin; y < row_end; y++) {
        double fy = (y + 0.5) * sy - 0.5;
        int y0 = static_cast<int>(std::floor(fy));
        double ty = fy - y0;
        if (y0 < 0) { y0 = 0; ty = 0; }
        int y1 = std::min(src.height - 1, y0 + 1);
        if (y0 >= src.height) y0 = src.height - 1;
        for (int x = 0; x < width; x++) {
            double fx = (x + 0.5) * sx - 0.5;
            int x0 = static_cast<int>(std::floor(fx));
            double tx = fx - x0;
            if (x0 < 0) { x0 = 0; tx = 0; }
            int x1 = std::min(src.width - 1, x0 + 1);
            if (x0 >= src.width) x0 = src.width - 1;
            const uint8_t* p00 = &src.pixels[(static_cast<size_t>(y0) * src.width + x0) * 4];
            const uint8_t* p10 = &src.pixels[(static_cast<size_t>(y0) * src.width + x1) * 4];
            const uint8_t* p01 = &src.pixels[(static_cast<size_t>(y1) * src.width + x0) * 4];
            const uint8_t* p11 = &src.pixels[(static_cast<size_t>(y1) * src.width + x1) * 4];
            uint8_t* dst = &out.pixels[(static_cast<size_t>(y) * width + x) * 4];
            for (int c = 0; c < 4; c++) {
                double a = p00[c] + (p10[c] - p00[c]) * tx;
                double b = p01[c] + (p11[c] - p01[c]) * tx;
                double v = a + (b - a) * ty;
                dst[c] = static_cast<uint8_t>(std::clamp(v, 0.0, 255.0) + 0.5);
            }
        }
    }
    });
    return out;
}

SizeF fit_box(int width, int height, int box) {
    if (width <= 0 || height <= 0 || box <= 0) return {0, 0};
    double scale = std::min(static_cast<double>(box) / width, static_cast<double>(box) / height);
    return {static_cast<float>(width * scale), static_cast<float>(height * scale)};
}

}  // namespace jocasta
