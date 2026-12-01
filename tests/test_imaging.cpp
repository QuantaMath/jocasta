#include "doctest.h"

#include <cmath>
#include <filesystem>

#include "imaging/process.h"
#include "pdf/build_pdf.h"
#include "render/pdf_engine.h"
#include "test_util.h"

using namespace jocasta;
using namespace jocasta::test;

namespace {

Bitmap solid(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    Bitmap bitmap;
    bitmap.width = w;
    bitmap.height = h;
    bitmap.stride = w * 4;
    bitmap.pixels.assign(static_cast<size_t>(w) * h * 4, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = r;
            p[1] = g;
            p[2] = b;
            p[3] = 255;
        }
    }
    return bitmap;
}

uint8_t pixel_at(const Bitmap& bitmap, int x, int y, int channel) {
    return bitmap.pixels[(static_cast<size_t>(y) * bitmap.width + x) * 4 + channel];
}

int mean_luma(const Bitmap& bitmap, int x0, int y0, int x1, int y1) {
    long sum = 0;
    int count = 0;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            sum += pixel_at(bitmap, x, y, 0) * 77 + pixel_at(bitmap, x, y, 1) * 150 +
                   pixel_at(bitmap, x, y, 2) * 29;
            count++;
        }
    }
    return static_cast<int>(sum / count) >> 8;
}

}  // namespace

TEST_CASE("rotate_image turns the pixels the right way and swaps dimensions") {
    // 4x2: left half red, right half blue.
    Bitmap bitmap = solid(4, 2, 255, 0, 0);
    for (int y = 0; y < 2; y++)
        for (int x = 2; x < 4; x++) {
            uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * 4 + x) * 4];
            p[0] = 0;
            p[2] = 255;
        }

    Bitmap clockwise = bitmap;
    REQUIRE(rotate_image(clockwise, 90));
    CHECK(clockwise.width == 2);
    CHECK(clockwise.height == 4);
    // The left half of the source becomes the top half.
    CHECK(pixel_at(clockwise, 0, 0, 0) == 255);
    CHECK(pixel_at(clockwise, 1, 3, 2) == 255);

    Bitmap twice = bitmap;
    REQUIRE(rotate_image(twice, 180));
    CHECK(twice.width == 4);
    CHECK(pixel_at(twice, 0, 0, 2) == 255);
    CHECK(pixel_at(twice, 3, 1, 0) == 255);

    Bitmap counter = bitmap;
    REQUIRE(rotate_image(counter, -90));
    CHECK(counter.width == 2);
    CHECK(pixel_at(counter, 0, 3, 0) == 255);

    Bitmap unchanged = bitmap;
    REQUIRE(rotate_image(unchanged, 0));
    CHECK(unchanged.width == 4);
    CHECK(rotate_image(unchanged, 45).code == Error::invalid_argument);
}

TEST_CASE("process_image crops a normalized rect") {
    Bitmap bitmap = solid(100, 50, 10, 20, 30);
    ImageOps ops;
    ops.crop_x0 = 0.25f;
    ops.crop_y0 = 0.2f;
    ops.crop_x1 = 0.75f;
    ops.crop_y1 = 0.8f;
    REQUIRE(process_image(bitmap, ops));
    CHECK(bitmap.width == 50);
    CHECK(bitmap.height == 30);
}

TEST_CASE("autocrop trims a uniform paper margin") {
    Bitmap bitmap = solid(80, 60, 250, 250, 250);
    for (int y = 10; y < 50; y++)
        for (int x = 15; x < 65; x++) {
            uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * 80 + x) * 4];
            p[0] = 0;
            p[1] = 0;
            p[2] = 0;
        }
    ImageOps ops;
    ops.autocrop = true;
    REQUIRE(process_image(bitmap, ops));
    CHECK(bitmap.width == 50);
    CHECK(bitmap.height == 40);
    CHECK(pixel_at(bitmap, 0, 0, 0) == 0);
}

TEST_CASE("enhance stretches a washed out range") {
    // Low contrast grey page: 120..136 becomes the full 0..255 range.
    Bitmap bitmap = solid(32, 32, 120, 120, 120);
    for (int y = 0; y < 32; y++)
        for (int x = 16; x < 32; x++) {
            uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * 32 + x) * 4];
            p[0] = p[1] = p[2] = 136;
        }
    const int before = mean_luma(bitmap, 16, 0, 32, 32) - mean_luma(bitmap, 0, 0, 16, 32);
    ImageOps ops;
    ops.enhance = true;
    ops.strength = 1.0f;
    REQUIRE(process_image(bitmap, ops));
    const int after = mean_luma(bitmap, 16, 0, 32, 32) - mean_luma(bitmap, 0, 0, 16, 32);
    CHECK(after > before * 4);
    CHECK(mean_luma(bitmap, 16, 0, 32, 32) >= 230);
    CHECK(mean_luma(bitmap, 0, 0, 16, 32) <= 20);
}

TEST_CASE("clear_shadow flattens a lighting gradient") {
    Bitmap bitmap = solid(160, 160, 0, 0, 0);
    for (int y = 0; y < 160; y++)
        for (int x = 0; x < 160; x++) {
            uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * 160 + x) * 4];
            // Same paper, lit from the left: 60 at x=0 up to 240 at x=159.
            p[0] = p[1] = p[2] = static_cast<uint8_t>(60 + (180 * x) / 159);
        }
    const int before = mean_luma(bitmap, 150, 60, 160, 100) - mean_luma(bitmap, 0, 60, 10, 100);
    ImageOps ops;
    ops.clear_shadow = true;
    ops.strength = 1.0f;
    REQUIRE(process_image(bitmap, ops));
    const int after = mean_luma(bitmap, 150, 60, 160, 100) - mean_luma(bitmap, 0, 60, 10, 100);
    CHECK(std::abs(after) < std::abs(before) / 4);
}

TEST_CASE("process_image rejects an empty bitmap") {
    Bitmap empty;
    CHECK(process_image(empty, ImageOps{}).code == Error::invalid_argument);
}

TEST_CASE("write_image_pdf emits one page per image") {
    TempDir tmp;
    std::vector<Bitmap> pages = {solid(300, 400, 255, 0, 0), solid(400, 200, 0, 0, 255)};

    PdfBuildOptions fit;
    fit.sizing = PageSizing::fit_page;
    const auto fit_path = tmp.path / "fit.pdf";
    REQUIRE(write_image_pdf(pages, fit, fit_path));
    PdfEngine fit_engine;
    REQUIRE(fit_engine.open(fit_path));
    CHECK(fit_engine.pageCount() == 2);
    auto a4 = fit_engine.pageSize(0);
    CHECK(a4.width == doctest::Approx(210.0 * 72.0 / 25.4));
    CHECK(a4.height == doctest::Approx(297.0 * 72.0 / 25.4));

    PdfBuildOptions native;
    native.sizing = PageSizing::image_size;
    const auto native_path = tmp.path / "native.pdf";
    REQUIRE(write_image_pdf(pages, native, native_path));
    PdfEngine native_engine;
    REQUIRE(native_engine.open(native_path));
    CHECK(native_engine.pageCount() == 2);
    auto wide = native_engine.pageSize(1);
    CHECK(wide.width == doctest::Approx(300.0));
    CHECK(wide.height == doctest::Approx(150.0));

    CHECK(write_image_pdf({}, fit, tmp.path / "empty.pdf").code == Error::invalid_argument);
}
