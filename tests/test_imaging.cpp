#include "doctest.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "imaging/detect.h"
#include "imaging/load.h"
#include "imaging/process.h"
#include "pdf/build_pdf.h"
#include "render/pdf_engine.h"
#include "test_util.h"

#if JOCASTA_HAVE_JPEG
#include <cstdlib>
extern "C" {
#include <jpeglib.h>
}
#endif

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

void write_bytes(const std::filesystem::path& path, const std::vector<unsigned char>& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
}

// One uncompressed 8-bit grayscale strip, enough for the MuPDF TIFF decoder.
std::vector<unsigned char> grayscale_tiff(unsigned char value) {
    std::vector<unsigned char> bytes;
    auto u16 = [&](unsigned v) {
        bytes.push_back(static_cast<unsigned char>(v & 0xff));
        bytes.push_back(static_cast<unsigned char>((v >> 8) & 0xff));
    };
    auto u32 = [&](unsigned v) {
        for (int i = 0; i < 4; i++)
            bytes.push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xff));
    };
    bytes.push_back('I');
    bytes.push_back('I');
    u16(42);
    u32(8);
    const unsigned entries = 9;
    const unsigned data_offset = 8 + 2 + entries * 12 + 4;
    u16(entries);
    auto entry = [&](unsigned tag, unsigned type, unsigned count, unsigned v) {
        u16(tag);
        u16(type);
        u32(count);
        u32(v);
    };
    entry(256, 4, 1, 1);              // ImageWidth
    entry(257, 4, 1, 1);              // ImageLength
    entry(258, 3, 1, 8);              // BitsPerSample
    entry(259, 3, 1, 1);              // Compression: none
    entry(262, 3, 1, 1);              // PhotometricInterpretation: BlackIsZero
    entry(273, 4, 1, data_offset);    // StripOffsets
    entry(277, 3, 1, 1);              // SamplesPerPixel
    entry(278, 4, 1, 1);              // RowsPerStrip
    entry(279, 4, 1, 1);              // StripByteCounts
    u32(0);                           // no next IFD
    bytes.push_back(value);
    return bytes;
}

std::vector<unsigned char> radiance_hdr(unsigned char r, unsigned char g, unsigned char b,
                                        unsigned char exponent) {
    const std::string header = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 1\n";
    std::vector<unsigned char> bytes(header.begin(), header.end());
    bytes.insert(bytes.end(), {r, g, b, exponent});
    return bytes;
}

#if JOCASTA_HAVE_JPEG
// JPEG bytes for a wide image: left half red, right half blue.
std::vector<unsigned char> jpeg_bytes(int w, int h) {
    std::vector<unsigned char> rgb(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t* p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
            p[0] = x < w / 2 ? 255 : 0;
            p[1] = 0;
            p[2] = x < w / 2 ? 0 : 255;
        }
    jpeg_compress_struct info{};
    jpeg_error_mgr error{};
    info.err = jpeg_std_error(&error);
    jpeg_create_compress(&info);
    unsigned char* data = nullptr;
    unsigned long size = 0;
    jpeg_mem_dest(&info, &data, &size);
    info.image_width = static_cast<JDIMENSION>(w);
    info.image_height = static_cast<JDIMENSION>(h);
    info.input_components = 3;
    info.in_color_space = JCS_RGB;
    jpeg_set_defaults(&info);
    jpeg_set_quality(&info, 92, TRUE);
    jpeg_start_compress(&info, TRUE);
    while (info.next_scanline < info.image_height) {
        JSAMPROW rows[1] = {&rgb[static_cast<size_t>(info.next_scanline) * w * 3]};
        jpeg_write_scanlines(&info, rows, 1);
    }
    jpeg_finish_compress(&info);
    std::vector<unsigned char> bytes(data, data + size);
    jpeg_destroy_compress(&info);
    std::free(data);
    return bytes;
}

// Inserts an EXIF APP1 segment carrying just the orientation tag, the same
// shape a phone writes.
void set_exif_orientation(std::vector<unsigned char>& jpeg, int orientation) {
    REQUIRE(jpeg.size() > 2);
    std::vector<unsigned char> segment = {0xFF, 0xE1, 0x00, 0x00, 'E', 'x', 'i', 'f', 0, 0,
                                          'I', 'I', 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00,
                                          0x01, 0x00,              // one entry
                                          0x12, 0x01,              // tag 0x0112
                                          0x03, 0x00,              // SHORT
                                          0x01, 0x00, 0x00, 0x00,  // count 1
                                          0x00, 0x00, 0x00, 0x00,  // value, filled below
                                          0x00, 0x00, 0x00, 0x00}; // next IFD
    segment[28] = static_cast<unsigned char>(orientation);
    const int length = static_cast<int>(segment.size()) - 2;
    segment[2] = static_cast<unsigned char>(length >> 8);
    segment[3] = static_cast<unsigned char>(length & 0xFF);
    jpeg.insert(jpeg.begin() + 2, segment.begin(), segment.end());
}
#endif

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

TEST_CASE("the streaming PDF writer keeps page order and abandons cleanly") {
    TempDir tmp;
    PdfBuildOptions native;
    native.sizing = PageSizing::image_size;
    const auto path = tmp.path / "stream.pdf";

    PdfImageWriter writer;
    REQUIRE(writer.open(native, path));
    // Red, green, blue: each page is a distinct flat colour so order is visible.
    REQUIRE(writer.add_page(solid(120, 80, 220, 20, 20)));
    REQUIRE(writer.add_page(solid(120, 80, 20, 200, 20)));
    REQUIRE(writer.add_page(solid(120, 80, 20, 20, 220)));
    CHECK(writer.page_count() == 3);
    REQUIRE(writer.finish());
    CHECK_FALSE(writer.finish());   // already closed

    {
        // Windows locks an open file, so the reader must close before the
        // writer reopens the same path below.
        PdfEngine engine;
        REQUIRE(engine.open(path));
        CHECK(engine.pageCount() == 3);
        Bitmap page;
        REQUIRE(engine.render(1, 0.5f, page));
        CHECK(pixel_at(page, page.width / 2, page.height / 2, 1) > 150);
        CHECK(pixel_at(page, page.width / 2, page.height / 2, 0) < 100);
    }

    // Abandon removes the partial file, so a cancelled batch leaves nothing.
    const auto partial = tmp.path / "partial.pdf";
    {
        PdfImageWriter dropped;
        REQUIRE(dropped.open(native, partial));
        REQUIRE(dropped.add_page(solid(60, 40, 0, 0, 0)));
        CHECK(std::filesystem::exists(partial));
    }
    CHECK_FALSE(std::filesystem::exists(partial));

    // A finished writer is reusable: finish() closes it, so a second open works.
    CHECK(writer.open(native, path));
    CHECK(writer.finish());
    CHECK(PdfImageWriter().add_page(solid(10, 10, 0, 0, 0)).code == Error::conflict);
}

TEST_CASE("detect_regions splits a scan holding several documents") {
    // White desk, two black sheets; the left one is wide, the right one tall.
    Bitmap scene = solid(400, 300, 245, 245, 245);
    auto paint = [&](int x0, int y0, int x1, int y1) {
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                uint8_t* p = &scene.pixels[(static_cast<size_t>(y) * 400 + x) * 4];
                p[0] = p[1] = p[2] = 20;
            }
    };
    paint(30, 40, 170, 260);
    paint(230, 60, 330, 200);

    auto regions = detect_regions(scene, {.sensitivity = 0.5f, .min_area = 0.01f});
    REQUIRE(regions.size() == 2);
    // Left sheet first, then the right one.
    CHECK(regions[0].x0 == doctest::Approx(30.0f / 400).epsilon(0.02));
    CHECK(regions[0].y0 == doctest::Approx(40.0f / 300).epsilon(0.02));
    CHECK(regions[0].x1 == doctest::Approx(170.0f / 400).epsilon(0.02));
    CHECK(regions[1].x0 == doctest::Approx(230.0f / 400).epsilon(0.02));

    // A single sheet filling the frame is the whole image, not a split.
    Bitmap full = solid(200, 200, 30, 30, 30);
    auto whole = detect_regions(full);
    REQUIRE(whole.size() == 1);
    CHECK(whole[0].x0 == doctest::Approx(0.0f));
    CHECK(whole[0].x1 == doctest::Approx(1.0f));

    // Dark desk, two light sheets: the background is measured, not assumed.
    Bitmap dark = solid(400, 300, 25, 25, 25);
    for (int y = 40; y < 260; y++)
        for (int x = 40; x < 160; x++) {
            uint8_t* p = &dark.pixels[(static_cast<size_t>(y) * 400 + x) * 4];
            p[0] = p[1] = p[2] = 235;
        }
    for (int y = 40; y < 260; y++)
        for (int x = 250; x < 360; x++) {
            uint8_t* p = &dark.pixels[(static_cast<size_t>(y) * 400 + x) * 4];
            p[0] = p[1] = p[2] = 235;
        }
    auto light = detect_regions(dark, {.sensitivity = 0.5f, .min_area = 0.01f});
    REQUIRE(light.size() == 2);
}

TEST_CASE("detect_regions ignores specks and keeps touching sheets apart") {
    Bitmap scene = solid(300, 300, 250, 250, 250);
    auto box = [&](int x0, int y0, int x1, int y1, uint8_t v) {
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                uint8_t* p = &scene.pixels[(static_cast<size_t>(y) * 300 + x) * 4];
                p[0] = p[1] = p[2] = v;
            }
    };
    box(20, 20, 120, 200, 20);    // sheet one
    box(140, 20, 240, 200, 20);   // sheet two, a clear gap
    box(5, 280, 12, 288, 20);     // dust speck

    auto regions = detect_regions(scene, {.sensitivity = 0.5f, .min_area = 0.02f});
    REQUIRE(regions.size() == 2);
    CHECK(regions[0].x1 < regions[1].x0);

    // Two blocks with only a hairline between them merge into one document;
    // a real gap such as desk between two sheets does not.
    Bitmap touching = solid(300, 300, 250, 250, 250);
    for (int y = 30; y < 220; y++)
        for (int x = 30; x < 200; x++) {
            uint8_t* p = &touching.pixels[(static_cast<size_t>(y) * 300 + x) * 4];
            p[0] = p[1] = p[2] = (x == 115 || x == 116) ? 250 : 20;   // 2 px hairline: dilation closes it
        }
    auto merged = detect_regions(touching, {.sensitivity = 0.5f, .min_area = 0.01f});
    CHECK(merged.size() == 1);
}

TEST_CASE("a region keeps only its own sub-document") {
    Bitmap scene = solid(200, 100, 240, 240, 240);
    for (int y = 10; y < 90; y++)
        for (int x = 20; x < 80; x++) {
            uint8_t* p = &scene.pixels[(static_cast<size_t>(y) * 200 + x) * 4];
            p[0] = 200;
            p[1] = 0;
            p[2] = 0;
        }
    for (int y = 10; y < 90; y++)
        for (int x = 120; x < 180; x++) {
            uint8_t* p = &scene.pixels[(static_cast<size_t>(y) * 200 + x) * 4];
            p[0] = 0;
            p[2] = 200;
        }
    ImageOps ops;
    ops.region_x0 = 0.10f;
    ops.region_y0 = 0.10f;
    ops.region_x1 = 0.40f;
    ops.region_y1 = 0.90f;
    REQUIRE(process_image(scene, ops));
    CHECK(scene.width == 60);
    CHECK(scene.height == 80);
    CHECK(pixel_at(scene, 5, 5, 0) == 200);
    CHECK(pixel_at(scene, 5, 5, 2) == 0);

    ImageOps right;
    right.region_x0 = 0.60f;
    right.region_y0 = 0.10f;
    right.region_x1 = 0.90f;
    right.region_y1 = 0.90f;
    Bitmap other = solid(200, 100, 240, 240, 240);
    for (int y = 10; y < 90; y++)
        for (int x = 120; x < 180; x++) {
            uint8_t* p = &other.pixels[(static_cast<size_t>(y) * 200 + x) * 4];
            p[0] = 0;
            p[2] = 200;
        }
    REQUIRE(process_image(other, right));
    CHECK(pixel_at(other, 5, 5, 2) == 200);
}

TEST_CASE("crop runs after autocrop so the rect applies to the trimmed page") {
    // 200x200 page with an 80x80 content square at 60..140. Autocrop trims to
    // 80x80, then the 25..75% crop keeps 40x40. Cropping before autocrop would
    // return 80x80 because the crop rect would still be measured on 200x200.
    Bitmap bitmap = solid(200, 200, 250, 250, 250);
    for (int y = 60; y < 140; y++)
        for (int x = 60; x < 140; x++) {
            uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * 200 + x) * 4];
            p[0] = p[1] = p[2] = 0;
        }
    ImageOps ops;
    ops.autocrop = true;
    ops.crop_x0 = 0.25f;
    ops.crop_y0 = 0.25f;
    ops.crop_x1 = 0.75f;
    ops.crop_y1 = 0.75f;
    REQUIRE(process_image(bitmap, ops));
    CHECK(bitmap.width == 40);
    CHECK(bitmap.height == 40);
    CHECK(pixel_at(bitmap, 0, 0, 0) == 0);
}

TEST_CASE("crop after enhance matches enhancing the preview then cropping") {
    Bitmap source = solid(120, 80, 60, 60, 60);
    for (int y = 0; y < 80; y++)
        for (int x = 0; x < 120; x++) {
            uint8_t* p = &source.pixels[(static_cast<size_t>(y) * 120 + x) * 4];
            p[0] = p[1] = p[2] = static_cast<uint8_t>(40 + (x * 3 + y * 2) % 160);
        }

    ImageOps enhance;
    enhance.enhance = true;
    enhance.strength = 1.0f;
    Bitmap preview = source;
    REQUIRE(process_image(preview, enhance));
    REQUIRE(crop_region(preview, 0.2f, 0.25f, 0.8f, 0.75f));

    ImageOps both = enhance;
    both.crop_x0 = 0.2f;
    both.crop_y0 = 0.25f;
    both.crop_x1 = 0.8f;
    both.crop_y1 = 0.75f;
    Bitmap actual = source;
    REQUIRE(process_image(actual, both));
    CHECK(actual.width == preview.width);
    CHECK(actual.height == preview.height);
    CHECK(actual.pixels == preview.pixels);
}

TEST_CASE("warp_quad squares up a page photographed at an angle") {
    // A dark frame around a bright page whose corners are known: the warp
    // should land the page on a straight rectangle with no frame left.
    Bitmap source = solid(200, 160, 20, 20, 20);
    const float page[8] = {0.15f, 0.10f, 0.85f, 0.18f, 0.80f, 0.90f, 0.20f, 0.82f};
    for (int y = 0; y < 160; y++)
        for (int x = 0; x < 200; x++) {
            // Inside the quad only: point-in-quad via the same winding.
            int inside = 1;
            for (int i = 0; i < 4 && inside; i++) {
                const int j = (i + 1) % 4;
                const float ex = (page[j * 2] - page[i * 2]) * 200;
                const float ey = (page[j * 2 + 1] - page[i * 2 + 1]) * 160;
                const float px = x - page[i * 2] * 200, py = y - page[i * 2 + 1] * 160;
                if (ex * py - ey * px < 0) inside = 0;
            }
            if (!inside) continue;
            uint8_t* p = &source.pixels[(static_cast<size_t>(y) * 200 + x) * 4];
            p[0] = p[1] = p[2] = 230;
        }

    ImageOps ops;
    for (int i = 0; i < 8; i++) ops.quad[i] = page[i];
    REQUIRE(process_image(source, ops));
    // Roughly the page's average side lengths, and every pixel is page-bright.
    CHECK(source.width > 120);
    CHECK(source.width < 160);
    CHECK(source.height > 100);
    CHECK(source.height < 140);
    CHECK(pixel_at(source, source.width / 2, source.height / 2, 0) > 200);
    CHECK(mean_luma(source, 0, 0, source.width, source.height) > 200);
}

TEST_CASE("warp_quad rejects a degenerate quad") {
    Bitmap source = solid(60, 40, 200, 200, 200);
    ImageOps ops;
    for (int i = 0; i < 8; i++) ops.quad[i] = 0.5f;
    CHECK_FALSE(process_image(source, ops));
    CHECK(source.width == 60);
    CHECK(source.height == 40);
}

TEST_CASE("brightness shifts every channel and clamps at the ends") {
    Bitmap source = solid(8, 8, 100, 100, 100);
    ImageOps up;
    up.brightness = 0.2f;
    REQUIRE(process_image(source, up));
    CHECK(pixel_at(source, 0, 0, 0) > 140);
    CHECK(pixel_at(source, 0, 0, 0) < 160);

    Bitmap bright = solid(8, 8, 250, 250, 250);
    ImageOps more;
    more.brightness = 1.0f;
    REQUIRE(process_image(bright, more));
    CHECK(pixel_at(bright, 0, 0, 0) == 255);

    Bitmap dark = solid(8, 8, 10, 10, 10);
    ImageOps less;
    less.brightness = -1.0f;
    REQUIRE(process_image(dark, less));
    CHECK(pixel_at(dark, 0, 0, 0) == 0);
}

TEST_CASE("enhance_strength overrides the shared strength") {
    Bitmap source = solid(40, 40, 100, 100, 100);
    for (int y = 0; y < 40; y++)
        for (int x = 0; x < 40; x++) {
            uint8_t* p = &source.pixels[(static_cast<size_t>(y) * 40 + x) * 4];
            p[0] = p[1] = p[2] = static_cast<uint8_t>(90 + (x + y) % 60);
        }
    ImageOps ops;
    ops.enhance = true;
    ops.strength = 0.1f;
    ops.enhance_strength = 1.0f;
    Bitmap full = source;
    REQUIRE(process_image(full, ops));
    ImageOps weak = ops;
    weak.enhance_strength = 0.1f;
    Bitmap partial = source;
    REQUIRE(process_image(partial, weak));
    CHECK(full.pixels != partial.pixels);
}

TEST_CASE("non-finite region or crop is rejected without touching the bitmap") {
    const Bitmap original = solid(40, 30, 10, 20, 30);

    Bitmap bitmap = original;
    ImageOps region;
    region.rotation = 90;   // would have been applied if validation came first
    region.region_x0 = std::nanf("");
    region.region_y0 = 0.1f;
    region.region_x1 = 0.9f;
    region.region_y1 = 0.9f;
    CHECK(process_image(bitmap, region).code == Error::invalid_argument);
    CHECK(bitmap.width == 40);
    CHECK(bitmap.height == 30);
    CHECK(bitmap.pixels == original.pixels);

    ImageOps crop;
    crop.crop_x0 = 0.1f;
    crop.crop_y0 = 0.1f;
    crop.crop_x1 = INFINITY;
    crop.crop_y1 = 0.9f;
    CHECK(process_image(bitmap, crop).code == Error::invalid_argument);
    CHECK(bitmap.width == 40);
    CHECK(bitmap.height == 30);
    CHECK(bitmap.pixels == original.pixels);
}

TEST_CASE("flip mirrors the page and both axes cancel") {
    Bitmap page = solid(40, 30, 0, 0, 0);
    auto dot = [&](Bitmap& b, int x, int y) {
        uint8_t* p = &b.pixels[(static_cast<size_t>(y) * b.width + x) * 4];
        p[0] = p[1] = p[2] = 255;
    };
    auto is_white = [&](const Bitmap& b, int x, int y) {
        return pixel_at(b, x, y, 0) > 200;
    };
    dot(page, 3, 5);
    Bitmap horizontal = page;
    flip_image(horizontal, true, false);
    CHECK(is_white(horizontal, 36, 5));
    CHECK_FALSE(is_white(horizontal, 3, 5));

    Bitmap vertical = page;
    flip_image(vertical, false, true);
    CHECK(is_white(vertical, 3, 24));

    Bitmap both = page;
    flip_image(both, true, true);
    CHECK(is_white(both, 36, 24));
    flip_image(both, true, true);
    CHECK(is_white(both, 3, 5));
    CHECK(both.pixels == page.pixels);
}

TEST_CASE("contrast, gamma and white balance move the page in the stated direction") {
    auto grey = [](int w, int h, uint8_t value) { return solid(w, h, value, value, value); };

    Bitmap low = grey(32, 32, 100);
    ImageOps more;
    more.contrast = 0.6f;
    REQUIRE(process_image(low, more));
    CHECK(pixel_at(low, 16, 16, 0) < 100);   // below mid-grey moves down

    Bitmap high = grey(32, 32, 180);
    REQUIRE(process_image(high, more));
    CHECK(pixel_at(high, 16, 16, 0) > 180);

    // Gamma brightens midtones when above 1 and darkens them below.
    Bitmap mid = grey(32, 32, 128);
    ImageOps bright;
    bright.gamma = 2.0f;
    REQUIRE(process_image(mid, bright));
    CHECK(pixel_at(mid, 16, 16, 0) > 150);
    ImageOps dark;
    dark.gamma = 0.5f;
    Bitmap mid2 = grey(32, 32, 128);
    REQUIRE(process_image(mid2, dark));
    CHECK(pixel_at(mid2, 16, 16, 0) < 110);

    // A blue cast is pulled toward grey; the red channel comes up the most.
    Bitmap cast = solid(60, 40, 120, 160, 220);
    ImageOps balance;
    balance.auto_white_balance = true;
    REQUIRE(process_image(cast, balance));
    const int r = pixel_at(cast, 30, 20, 0), g = pixel_at(cast, 30, 20, 1), b = pixel_at(cast, 30, 20, 2);
    CHECK(r > 120);
    CHECK(b < 220);
    CHECK(std::abs(r - b) < std::abs(120 - 220));
    CHECK(std::abs((r + g + b) / 3 - 166) < 24);   // the mean is preserved

    // A neutral page is left alone.
    Bitmap neutral = grey(40, 40, 150);
    REQUIRE(process_image(neutral, balance));
    CHECK(std::abs(pixel_at(neutral, 20, 20, 0) - 150) <= 4);

    // Manual tint still applies when auto is off.
    Bitmap tinted = grey(20, 20, 100);
    ImageOps manual;
    manual.white_balance_r = 0.5f;
    REQUIRE(process_image(tinted, manual));
    CHECK(pixel_at(tinted, 10, 10, 0) > pixel_at(tinted, 10, 10, 2));
}

TEST_CASE("sharpen raises edge contrast and denoise lowers grain") {
    // A sharp black/white edge: the unsharp mask overshoots on both sides.
    Bitmap edge = solid(40, 20, 200, 200, 200);
    for (int y = 0; y < 20; y++)
        for (int x = 20; x < 40; x++) {
            uint8_t* p = &edge.pixels[(static_cast<size_t>(y) * 40 + x) * 4];
            p[0] = p[1] = p[2] = 40;
        }
    Bitmap sharp_edge = edge;
    ImageOps sharp;
    sharp.sharpen = 1.0f;
    REQUIRE(process_image(sharp_edge, sharp));
    // The lit side of the edge overshoots above its flat value.
    CHECK(pixel_at(sharp_edge, 19, 10, 0) > 200);
    CHECK(pixel_at(sharp_edge, 20, 10, 0) < 40);

    // Alternate black/white columns: smoothing pulls the extremes inward.
    Bitmap grain = solid(32, 32, 30, 30, 30);
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x += 2)
            for (int c = 0; c < 3; c++)
                grain.pixels[(static_cast<size_t>(y) * 32 + x) * 4 + c] = static_cast<uint8_t>(225);
    Bitmap smooth = grain;
    ImageOps denoise;
    denoise.denoise = 1.0f;
    REQUIRE(process_image(smooth, denoise));
    const int before = pixel_at(grain, 0, 0, 0), after = pixel_at(smooth, 0, 0, 0);
    CHECK(std::abs(after - 128) < std::abs(before - 128));
    CHECK(smooth.pixels != grain.pixels);
}

TEST_CASE("show-through lifts grey ghosts and keeps real ink") {
    Bitmap page = solid(40, 40, 250, 250, 250);
    // A faint ghost block and a solid ink block.
    for (int y = 5; y < 20; y++)
        for (int x = 5; x < 20; x++) {
            uint8_t* p = &page.pixels[(static_cast<size_t>(y) * 40 + x) * 4];
            p[0] = p[1] = p[2] = 190;
        }
    for (int y = 22; y < 36; y++)
        for (int x = 22; x < 36; x++) {
            uint8_t* p = &page.pixels[(static_cast<size_t>(y) * 40 + x) * 4];
            p[0] = p[1] = p[2] = 30;
        }
    ImageOps ops;
    ops.show_through = 1.0f;
    REQUIRE(process_image(page, ops));
    CHECK(pixel_at(page, 10, 10, 0) > 200);      // the ghost fades
    CHECK(pixel_at(page, 28, 28, 0) < 40);       // ink survives
}

TEST_CASE("redaction covers its box exactly and survives a later tone pass") {
    Bitmap page = solid(40, 40, 20, 20, 20);
    ImageOps ops;
    ops.redact_count = 1;
    ops.redact[0][0] = 0.25f;
    ops.redact[0][1] = 0.25f;
    ops.redact[0][2] = 0.5f;
    ops.redact[0][3] = 0.5f;
    REQUIRE(process_image(page, ops));
    CHECK(pixel_at(page, 10, 10, 0) == 255);        // inside the box
    CHECK(pixel_at(page, 9, 10, 0) == 20);          // one pixel left of it
    CHECK(pixel_at(page, 20, 20, 0) == 20);         // one past its right edge
    CHECK(pixel_at(page, 10, 10, 3) == 255);        // opaque, so it cannot be read through

    // The same box with a contrast pass on top: the cover still wins.
    Bitmap toned = solid(40, 40, 20, 20, 20);
    ImageOps both = ops;
    both.contrast = 1.0f;
    REQUIRE(process_image(toned, both));
    CHECK(pixel_at(toned, 10, 10, 0) == 255);

    // A bad box is rejected without touching the page (F11).
    Bitmap untouched = solid(8, 8, 90, 90, 90);
    const Bitmap before = untouched;
    ImageOps bad;
    bad.redact_count = 1;
    bad.redact[0][0] = 0.6f;
    bad.redact[0][2] = 0.4f;
    bad.redact[0][3] = 0.5f;
    CHECK(process_image(untouched, bad).code == Error::invalid_argument);
    CHECK(untouched.pixels == before.pixels);

    // A box that reaches past the frame is clipped, not rejected.
    Bitmap clipped = solid(10, 10, 40, 40, 40);
    ImageOps edge;
    edge.redact_count = 1;
    edge.redact[0][0] = 0.5f;
    edge.redact[0][1] = 0.0f;
    edge.redact[0][2] = 2.0f;
    edge.redact[0][3] = 1.0f;
    REQUIRE(process_image(clipped, edge));
    CHECK(pixel_at(clipped, 0, 5, 0) == 40);
    CHECK(pixel_at(clipped, 9, 5, 0) == 255);
}

TEST_CASE("presets set the tools they name and keep the geometry") {
    ImageOps base;
    base.rotation = 90;
    base.crop_x0 = 0.1f;
    base.crop_y1 = 0.9f;
    base.quad[0] = 0.05f;

    const ImageOps receipt = edit_preset_ops(base, EditPreset::receipt);
    CHECK(receipt.rotation == 90);
    CHECK(receipt.crop_x0 == 0.1f);
    CHECK(receipt.quad[0] == 0.05f);
    CHECK(receipt.clear_shadow);
    CHECK(receipt.sharpen > 0.0f);
    CHECK(receipt.contrast > 0.0f);

    // A photo preset leaves the colour and lighting alone.
    const ImageOps photo = edit_preset_ops(base, EditPreset::photo);
    CHECK_FALSE(photo.clear_shadow);
    CHECK_FALSE(photo.enhance);
    CHECK_FALSE(photo.autocrop);
    CHECK(photo.output_mode == OutputMode::color);

    // Book pages suppress show-through; ID cards correct a colour cast.
    CHECK(edit_preset_ops(base, EditPreset::book).show_through > 0.0f);
    CHECK(edit_preset_ops(base, EditPreset::id_card).auto_white_balance);

    // Re-applying a preset over its own output is stable.
    const ImageOps once = edit_preset_ops(base, EditPreset::whiteboard);
    const ImageOps twice = edit_preset_ops(once, EditPreset::whiteboard);
    CHECK(twice.contrast == once.contrast);
    CHECK(twice.strength == once.strength);
    CHECK(twice.gamma == once.gamma);

    // The document preset is the neutral recipe Auto uses.
    const ImageOps document = edit_preset_ops(base, EditPreset::document);
    CHECK(document.contrast == 0.0f);
    CHECK(document.gamma == 1.0f);
    CHECK(document.output_mode == OutputMode::color);
}

TEST_CASE("paper-filled page with large graphics stays one full-frame region") {
    // The border colour is the paper itself, so the mask is inverted: the page
    // is the content and the ink blocks must not become separate documents.
    Bitmap page = solid(400, 300, 245, 245, 245);
    auto ink = [&](int x0, int y0, int x1, int y1) {
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                uint8_t* p = &page.pixels[(static_cast<size_t>(y) * 400 + x) * 4];
                p[0] = p[1] = p[2] = 20;
            }
    };
    ink(40, 40, 130, 100);
    ink(160, 70, 250, 130);
    ink(60, 180, 150, 240);

    auto regions = detect_regions(page, {.sensitivity = 0.5f, .min_area = 0.01f});
    REQUIRE(regions.size() == 1);
    CHECK(regions[0].x0 <= 0.01f);
    CHECK(regions[0].y0 <= 0.01f);
    CHECK(regions[0].x1 >= 0.99f);
    CHECK(regions[0].y1 >= 0.99f);
}

TEST_CASE("sheets touching the frame edges are returned instead of the desk gap") {
    // Both sheets run off the top, bottom and outside edges, like a tight
    // flatbed crop. The desk gap is the only light content, so the mask has to
    // invert to report the two sheets rather than the narrow strip between them.
    Bitmap scene = solid(400, 300, 245, 245, 245);
    auto sheet = [&](int x0, int x1) {
        for (int y = 0; y < 300; y++)
            for (int x = x0; x < x1; x++) {
                uint8_t* p = &scene.pixels[(static_cast<size_t>(y) * 400 + x) * 4];
                p[0] = p[1] = p[2] = 20;
            }
    };
    sheet(0, 190);
    sheet(210, 400);

    auto regions = detect_regions(scene, {.sensitivity = 0.5f, .min_area = 0.02f});
    REQUIRE(regions.size() == 2);
    CHECK(regions[0].x0 <= 0.02f);
    CHECK(regions[0].width() > 0.4f);
    CHECK(regions[1].width() > 0.4f);
    CHECK(regions[0].x1 < regions[1].x0);
    CHECK(regions[0].y0 <= 0.02f);
    CHECK(regions[1].y1 >= 0.98f);
}

TEST_CASE("detect_regions orders a tall left sheet before stacked right sheets") {
    Bitmap scene = solid(600, 600, 250, 250, 250);
    auto sheet = [&](int x0, int y0, int x1, int y1) {
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                uint8_t* p = &scene.pixels[(static_cast<size_t>(y) * 600 + x) * 4];
                p[0] = p[1] = p[2] = 20;
            }
    };
    sheet(40, 20, 200, 580);    // tall left sheet
    sheet(300, 20, 520, 150);   // three right sheets, top to bottom
    sheet(300, 200, 520, 330);
    sheet(300, 380, 520, 500);

    auto regions = detect_regions(scene, {.sensitivity = 0.5f, .min_area = 0.01f});
    REQUIRE(regions.size() == 4);
    CHECK(regions[0].x0 < regions[1].x0);
    CHECK(regions[1].x0 == doctest::Approx(regions[2].x0).epsilon(0.02));
    CHECK(regions[2].x0 == doctest::Approx(regions[3].x0).epsilon(0.02));
    CHECK(regions[1].y0 < regions[2].y0);
    CHECK(regions[2].y0 < regions[3].y0);
}

TEST_CASE("sensitivity 0 misses a faint sheet that sensitivity 1 finds") {
    Bitmap scene = solid(400, 300, 245, 245, 245);
    for (int y = 80; y < 230; y++)
        for (int x = 100; x < 330; x++) {
            uint8_t* p = &scene.pixels[(static_cast<size_t>(y) * 400 + x) * 4];
            p[0] = p[1] = p[2] = 230;   // only 45 luma steps from the desk
        }

    auto low = detect_regions(scene, {.sensitivity = 0.0f, .min_area = 0.02f});
    REQUIRE(low.size() == 1);
    CHECK(low[0].x0 <= 0.01f);
    CHECK(low[0].x1 >= 0.99f);

    auto high = detect_regions(scene, {.sensitivity = 1.0f, .min_area = 0.02f});
    REQUIRE(high.size() == 1);
    CHECK(high[0].x0 > 0.2f);
    CHECK(high[0].width() < 0.8f);
}

TEST_CASE("detect_regions handles an extreme aspect ratio and a 1x1 image") {
    Bitmap wide = solid(1000, 8, 250, 250, 250);
    for (int y = 0; y < 8; y++)
        for (int x = 200; x < 800; x++) {
            uint8_t* p = &wide.pixels[(static_cast<size_t>(y) * 1000 + x) * 4];
            p[0] = p[1] = p[2] = 20;
        }
    auto regions = detect_regions(wide, {.sensitivity = 0.5f, .min_area = 0.01f});
    REQUIRE(!regions.empty());
    for (const Region& region : regions) {
        CHECK(std::isfinite(region.x0));
        CHECK(std::isfinite(region.y0));
        CHECK(std::isfinite(region.x1));
        CHECK(std::isfinite(region.y1));
        CHECK(region.x0 >= 0.0f);
        CHECK(region.y0 >= 0.0f);
        CHECK(region.x1 <= 1.0f);
        CHECK(region.y1 <= 1.0f);
        CHECK(region.x0 < region.x1);
        CHECK(region.y0 < region.y1);
    }

    Bitmap one = solid(1, 1, 255, 255, 255);
    auto tiny = detect_regions(one);
    REQUIRE(tiny.size() == 1);
    CHECK(tiny[0].x0 == 0.0f);
    CHECK(tiny[0].y0 == 0.0f);
    CHECK(tiny[0].x1 == 1.0f);
    CHECK(tiny[0].y1 == 1.0f);
}

TEST_CASE("load_image_rgba tone-maps a Radiance HDR") {
    TempDir tmp;
    const auto path = tmp.path / "pixel.hdr";
    write_bytes(path, radiance_hdr(128, 32, 16, 128));   // red 0.5, green 0.125

    auto loaded = load_image_rgba(path, 100);
    REQUIRE(loaded.ok());
    const Bitmap& bitmap = *loaded;
    CHECK(bitmap.width == 1);
    CHECK(bitmap.height == 1);
    CHECK(bitmap.stride == 4);
    REQUIRE(bitmap.pixels.size() == 4);
    CHECK(bitmap.pixels[0] > 0);   // 0.5 maps through Reinhard to about 85
    CHECK(bitmap.pixels[3] == 255);
}

TEST_CASE("load_image_rgba decodes JPEG and honours the reduced-decode hint") {
#if JOCASTA_HAVE_JPEG
    TempDir tmp;
    const auto path = tmp.path / "wide.jpg";
    write_bytes(path, jpeg_bytes(640, 480));

    auto full = load_image_rgba(path, 100);
    REQUIRE(full.ok());
    CHECK(full->width == 640);
    CHECK(full->height == 480);
    CHECK(pixel_at(*full, 10, 10, 0) > 200);   // left half red
    CHECK(pixel_at(*full, 630, 10, 2) > 200);  // right half blue

    // 320 fits 1/2 exactly; 400 does not, so the decoder keeps 1/2 as well.
    auto half = load_image_rgba(path, 100, 320);
    REQUIRE(half.ok());
    CHECK(half->width == 320);
    CHECK(half->height == 240);

    // 160 is the first target that 1/2 cannot cover, so the decoder drops to
    // 1/4 instead of decoding whole and shrinking after.
    auto quarter = load_image_rgba(path, 100, 160);
    REQUIRE(quarter.ok());
    CHECK(quarter->width == 160);
    CHECK(quarter->height == 120);
    CHECK(pixel_at(*quarter, 10, 10, 0) > 200);

    // A tiny target must not ask libjpeg for 1/16; 1/8 is the floor.
    auto floor = load_image_rgba(path, 100, 10);
    REQUIRE(floor.ok());
    CHECK(floor->width == 80);
#else
    MESSAGE("built without libjpeg-turbo; reduced decode is not compiled in");
#endif
}

TEST_CASE("load_image_rgba turns a JPEG upright from its EXIF orientation") {
#if JOCASTA_HAVE_JPEG
    TempDir tmp;
    const auto path = tmp.path / "portrait.jpg";
    auto bytes = jpeg_bytes(640, 480);
    set_exif_orientation(bytes, 6);
    write_bytes(path, bytes);
    CHECK(read_exif_orientation(path) == 6);

    auto loaded = load_image_rgba(path, 100);
    REQUIRE(loaded.ok());
    CHECK(loaded->width == 480);
    CHECK(loaded->height == 640);
    // Orientation 6 turns the left half (red) to the top.
    CHECK(pixel_at(*loaded, 10, 10, 0) > 200);
    CHECK(pixel_at(*loaded, 10, 630, 2) > 200);

    // The hint applies before the turn, so the long side of the result is the
    // source's short side.
    auto reduced = load_image_rgba(path, 100, 320);
    REQUIRE(reduced.ok());
    CHECK(reduced->width == 240);
    CHECK(reduced->height == 320);
#else
    MESSAGE("built without libjpeg-turbo; EXIF decode path is not compiled in");
#endif
}

TEST_CASE("load_image_rgba decodes TIFF through MuPDF") {
    TempDir tmp;
    const auto path = tmp.path / "pixel.tif";
    write_bytes(path, grayscale_tiff(128));

    auto loaded = load_image_rgba(path, 100);
    REQUIRE(loaded.ok());
    const Bitmap& bitmap = *loaded;
    CHECK(bitmap.width == 1);
    CHECK(bitmap.height == 1);
    REQUIRE(bitmap.pixels.size() == 4);
    CHECK(bitmap.pixels[0] == 128);
    CHECK(bitmap.pixels[1] == 128);
    CHECK(bitmap.pixels[2] == 128);
    CHECK(bitmap.pixels[3] == 255);
}

TEST_CASE("load_image_rgba decodes SVG through MuPDF") {
    TempDir tmp;
    const auto path = tmp.path / "square.svg";
    const std::string svg =
        "<?xml version=\"1.0\"?><svg xmlns=\"http://www.w3.org/2000/svg\" width=\"2\" "
        "height=\"2\"><rect width=\"2\" height=\"2\" fill=\"#ff0000\"/></svg>";
    write_bytes(path, std::vector<unsigned char>(svg.begin(), svg.end()));

    auto loaded = load_image_rgba(path, 100);
    REQUIRE(loaded.ok());
    const Bitmap& bitmap = *loaded;
    CHECK(bitmap.width == 2);
    CHECK(bitmap.height == 2);
    CHECK(!bitmap.pixels.empty());
    CHECK(bitmap.pixels[0] > 200);
    CHECK(bitmap.pixels[1] < 50);
    CHECK(bitmap.pixels[3] == 255);
}

TEST_CASE("load_image_rgba rejects bytes no decoder understands") {
    TempDir tmp;
    const auto path = tmp.path / "notes.bin";
    const std::string text = "this is not an image, only a line of text\n";
    write_bytes(path, std::vector<unsigned char>(text.begin(), text.end()));

    auto loaded = load_image_rgba(path, 100);
    REQUIRE_FALSE(loaded.ok());
    CHECK(loaded.status().code == Error::unsupported);
    CHECK(loaded.status().message.find("no decoder") != std::string::npos);
}
