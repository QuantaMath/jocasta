#include "doctest.h"

#include <algorithm>
#include <cmath>
#include <opencv2/core.hpp>

#include "edit/recipe_store.h"
#include "imaging/autoedit.h"
#include "imaging/filters.h"
#include "imaging/lept.h"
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
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = r;
            p[1] = g;
            p[2] = b;
            p[3] = 255;
        }
    return bitmap;
}

// A page photographed at an angle: bright paper on a dark desk, with a few
// dark text rows so the deskew has something to align.
Bitmap angled_page(int w, int h, const float (&quad)[8]) {
    Bitmap page;
    page.width = w;
    page.height = h;
    page.stride = w * 4;
    page.pixels.assign(static_cast<size_t>(w) * h * 4, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t* p = &page.pixels[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = p[1] = p[2] = 25;   // desk
            p[3] = 255;
            int inside = 1;
            for (int i = 0; i < 4 && inside; i++) {
                const int j = (i + 1) % 4;
                const float ex = (quad[j * 2] - quad[i * 2]) * w;
                const float ey = (quad[j * 2 + 1] - quad[i * 2 + 1]) * h;
                const float px = x - quad[i * 2] * w, py = y - quad[i * 2 + 1] * h;
                if (ex * py - ey * px < 0) inside = 0;
            }
            if (!inside) continue;
            p[0] = p[1] = p[2] = 235;   // paper
            // Text rows in the paper's own frame: every tenth row is ink.
            if (((y * 10) / h) % 3 == 0) p[0] = p[1] = p[2] = 40;
        }
    return page;
}

}  // namespace

TEST_CASE("warp_page lands the quad on the same rectangle warp_quad uses") {
    const float quad[8] = {0.15f, 0.10f, 0.85f, 0.18f, 0.80f, 0.90f, 0.20f, 0.82f};
    Bitmap source = angled_page(200, 160, quad);

    Bitmap composed = source;
    REQUIRE(warp_quad(composed, quad));
    auto warped = warp_page(source, quad, 0.0f);
    REQUIRE(warped.ok());
    // The framing must not change for a stored quad: same size, and the two
    // samplers agree to within a level on a smooth page.
    CHECK(warped->width == composed.width);
    CHECK(warped->height == composed.height);
    double total = 0;
    for (size_t i = 0; i < composed.pixels.size(); i += 4) total += std::abs(composed.pixels[i] - warped->pixels[i]);
    const double mean = total / static_cast<double>(composed.pixels.size() / 4);
    CHECK(mean < 3.0);
}

TEST_CASE("warp_page applies the residual rotation in the same resample") {
    const float quad[8] = {0.10f, 0.12f, 0.90f, 0.10f, 0.88f, 0.90f, 0.12f, 0.88f};
    Bitmap source = angled_page(220, 180, quad);
    auto straight = warp_page(source, quad, 0.0f);
    REQUIRE(straight.ok());
    auto tilted = warp_page(source, quad, 4.0f);
    REQUIRE(tilted.ok());
    // The fine rotation composes into the same resample. The canvas shrinks to
    // the largest upright rectangle inside the rotated page, so the dark desk
    // corners a rotated bounding box would expose never enter the result.
    const double rad = 4.0 * 3.14159265358979323846 / 180.0;
    const double cos_a = std::cos(rad), sin_a = std::sin(rad), cos_2a = cos_a * cos_a - sin_a * sin_a;
    const int want_w = static_cast<int>(
        std::lround((straight->width * cos_a - straight->height * sin_a) / cos_2a));
    const int want_h = static_cast<int>(
        std::lround((straight->height * cos_a - straight->width * sin_a) / cos_2a));
    CHECK(tilted->width == want_w);
    CHECK(tilted->height == want_h);
    CHECK(tilted->width < straight->width);
    CHECK(tilted->pixels != straight->pixels);
}

TEST_CASE("analyze finds a photographed page and a confident quad") {
    const float quad[8] = {0.08f, 0.10f, 0.92f, 0.08f, 0.90f, 0.92f, 0.10f, 0.90f};
    Bitmap page = angled_page(600, 480, quad);
    const PageAnalysis analysis = analyze(page);
    CHECK(analysis.found);
    CHECK_FALSE(analysis.needs_review);
    CHECK(analysis.confidence > 0.45f);
    CHECK(analysis.bg.width > 0);
    // The detected corners sit within a few percent of the truth.
    for (int i = 0; i < 8; i++) CHECK(std::abs(analysis.quad[i] - quad[i]) < 0.05f);
}

TEST_CASE("analyze leaves a blank frame uncropped and flagged") {
    Bitmap blank = solid(400, 300, 128, 128, 128);
    const PageAnalysis analysis = analyze(blank);
    CHECK_FALSE(analysis.found);
    CHECK(analysis.needs_review);
    // Full frame: rendering must not crop away the page.
    CHECK(analysis.quad[0] == 0.0f);
    CHECK(analysis.quad[2] == 1.0f);
    CHECK(analysis.quad[5] == 1.0f);
}

TEST_CASE("render uses the cached analysis instead of measuring again") {
    const float quad[8] = {0.08f, 0.10f, 0.92f, 0.08f, 0.90f, 0.92f, 0.10f, 0.90f};
    Bitmap full = angled_page(600, 480, quad);
    const PageAnalysis analysis = analyze(full);

    ImageOps ops;
    ops.clear_shadow = true;
    ops.strength = 0.6f;
    auto rendered = render(full, ops, analysis);
    REQUIRE(rendered.ok());
    CHECK(rendered->width < full.width);    // the desk is gone
    CHECK(rendered->height < full.height);

    // A second render of the same input is byte identical: nothing in the
    // pipeline depends on hidden state.
    auto again = render(full, ops, analysis);
    REQUIRE(again.ok());
    CHECK(again->pixels == rendered->pixels);
}

TEST_CASE("a cached gain map gives the same page as an estimate at full size") {
    // Flat paper with a left-to-right lighting ramp and an ink block.
    Bitmap page = solid(240, 200, 0, 0, 0);
    for (int y = 0; y < 200; y++)
        for (int x = 0; x < 240; x++) {
            uint8_t* p = &page.pixels[(static_cast<size_t>(y) * 240 + x) * 4];
            p[0] = p[1] = p[2] = static_cast<uint8_t>(70 + (150 * x) / 239);
            if (x > 90 && x < 150 && y > 60 && y < 140) p[0] = p[1] = p[2] = 30;
        }
    ShadowOptions shadow;
    shadow.strength = 1.0f;
    const ShadowGainMap cached = shadow_gain_map(page, shadow);

    ImageOps ops;
    ops.clear_shadow = true;
    ops.strength = 1.0f;
    Bitmap from_cache = page;
    REQUIRE(process_image(from_cache, ops, {}, &cached));
    Bitmap from_estimate = page;
    REQUIRE(process_image(from_estimate, ops));

    double total = 0;
    for (size_t i = 0; i < from_cache.pixels.size(); i += 4)
        total += std::abs(from_cache.pixels[i] - from_estimate.pixels[i]);
    const double mean = total / static_cast<double>(from_cache.pixels.size() / 4);
    CHECK(mean < 6.0);
}

TEST_CASE("magic color raises saturation and lighten never darkens") {
    Bitmap page = solid(64, 48, 120, 150, 190);
    for (int y = 10; y < 30; y++)
        for (int x = 10; x < 40; x++) {
            uint8_t* p = &page.pixels[(static_cast<size_t>(y) * 64 + x) * 4];
            p[0] = 190;
            p[1] = 60;
            p[2] = 50;
        }
    auto saturation = [](const Bitmap& bitmap, int x, int y) {
        const uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * bitmap.width + x) * 4];
        const int mx = std::max({p[0], p[1], p[2]}), mn = std::min({p[0], p[1], p[2]});
        return mx - mn;
    };
    Bitmap magic = page;
    apply_output_mode(magic, OutputMode::magic_color);
    CHECK(saturation(magic, 20, 20) > saturation(page, 20, 20));
    // Paper stays paper, not a grey cast.
    CHECK(magic.pixels[3] == 255);

    Bitmap lighten = page;
    apply_output_mode(lighten, OutputMode::lighten);
    for (size_t i = 0; i < page.pixels.size(); i += 4)
        for (int c = 0; c < 3; c++) CHECK(lighten.pixels[i + c] >= page.pixels[i + c]);
    // Pure black and white are fixed points.
    Bitmap ends = solid(8, 8, 0, 0, 0);
    apply_output_mode(ends, OutputMode::lighten);
    CHECK(ends.pixels[0] == 0);
    Bitmap white = solid(8, 8, 255, 255, 255);
    apply_output_mode(white, OutputMode::lighten);
    CHECK(white.pixels[0] == 255);
}

TEST_CASE("tone_table matches the staged brightness, contrast and gamma") {
    // Reference: the three operations applied one after another.
    auto reference = [](int v, float brightness, float contrast, float gamma) {
        int shift = static_cast<int>(std::lround(brightness * 255.0f));
        const float factor = 1.0f + contrast * 0.75f;
        float out = static_cast<float>(v + shift);
        if (contrast != 0.0f) out = (out - 128.0f) * factor + 128.0f;
        out = std::clamp(out, 0.0f, 255.0f);
        if (gamma != 1.0f) out = std::pow(out / 255.0f, 1.0f / gamma) * 255.0f;
        return static_cast<int>(std::clamp(out + 0.5f, 0.0f, 255.0f));
    };
    const auto table = tone_table(0.1f, 0.4f, 1.3f);
    for (int v = 0; v < 256; v++)
        CHECK_MESSAGE(table[static_cast<size_t>(v)] == reference(v, 0.1f, 0.4f, 1.3f), "value " << v);
}

TEST_CASE("leptonica deskew measures the angle the page is off by") {
    // Horizontal text rows, then a known clockwise tilt.
    Bitmap page = solid(400, 300, 245, 245, 245);
    for (int y = 0; y < 300; y++)
        for (int x = 0; x < 400; x++)
            if (((y / 12) % 2 == 0) && y % 12 < 4) {
                uint8_t* p = &page.pixels[(static_cast<size_t>(y) * 400 + x) * 4];
                p[0] = p[1] = p[2] = 0;
            }
    Bitmap tilted = page;
    REQUIRE(rotate_fine(tilted, 3.0f));
    cv::Mat gray(tilted.height, tilted.width, CV_8UC1);
    for (int y = 0; y < tilted.height; y++)
        for (int x = 0; x < tilted.width; x++)
            gray.at<uint8_t>(y, x) = tilted.pixels[(static_cast<size_t>(y) * tilted.width + x) * 4];
    float confidence = 0;
    const float measured = lept::find_skew(gray, 15.0f, &confidence);
    // rotate_fine(3) needs -3 to level it, so the report is about -3.
    CHECK(measured == doctest::Approx(-3.0f).epsilon(0.2));
    CHECK(confidence > 0.0f);

    // A blank page has no text to align, so it reports nothing.
    cv::Mat blank(100, 100, CV_8UC1, cv::Scalar(250));
    CHECK(lept::find_skew(blank, 15.0f) == 0.0f);
}

TEST_CASE("leptonica binarize keeps ink and clears a shadowed paper edge") {
    Bitmap page = solid(240, 200, 0, 0, 0);
    for (int y = 0; y < 200; y++)
        for (int x = 0; x < 240; x++) {
            uint8_t* p = &page.pixels[(static_cast<size_t>(y) * 240 + x) * 4];
            // Paper darkens toward the left, like a hand shadow.
            p[0] = p[1] = p[2] = static_cast<uint8_t>(90 + (150 * x) / 239);
            // Text-like strokes. A solid block is not ink: a local threshold
            // sees its interior as background, as it should.
            if (x > 60 && x < 180 && y > 60 && y < 140 && (y % 8) < 3) p[0] = p[1] = p[2] = 45;
        }
    cv::Mat gray(page.height, page.width, CV_8UC1);
    for (int y = 0; y < page.height; y++)
        for (int x = 0; x < page.width; x++)
            gray.at<uint8_t>(y, x) = page.pixels[(static_cast<size_t>(y) * page.width + x) * 4];
    REQUIRE(lept::binarize(gray));
    // A stroke is black; the darkest paper corner is not.
    CHECK(gray.at<uint8_t>(64, 100) == 0);
    CHECK(gray.at<uint8_t>(100, 5) == 255);
    // Two tones only.
    for (int y = 0; y < gray.rows; y++)
        for (int x = 0; x < gray.cols; x++) {
            const uint8_t v = gray.at<uint8_t>(y, x);
            CHECK((v == 0 || v == 255));
        }
}

TEST_CASE("magic color and lighten survive a recipe round trip") {
    for (OutputMode mode : {OutputMode::magic_color, OutputMode::lighten})
        CHECK(output_mode_from_name(output_mode_name(mode)) == mode);
}

TEST_CASE("white-on-white page falls back to the edge lines") {
    // Paper and desk share a colour, and the border is broken, so the mask,
    // hull and outline generators all have nothing connected to follow. Only
    // the straight side segments are left, which is what the line fit uses.
    const int w = 480, h = 360;
    Bitmap page = solid(w, h, 238, 238, 238);
    const int x0 = 70, y0 = 50, x1 = 400, y1 = 310;
    const int gap = 40;
    for (int t = 0; t < 3; t++) {
        for (int x = x0; x <= x1; x++) {
            if (std::abs(x - (x0 + x1) / 2) <= gap / 2) continue;
            for (int y : {y0 + t, y1 - t}) {
                uint8_t* p = &page.pixels[(static_cast<size_t>(y) * w + x) * 4];
                p[0] = p[1] = p[2] = 110;
            }
        }
        for (int y = y0; y <= y1; y++) {
            if (std::abs(y - (y0 + y1) / 2) <= gap / 2) continue;
            for (int x : {x0 + t, x1 - t}) {
                uint8_t* p = &page.pixels[(static_cast<size_t>(y) * w + x) * 4];
                p[0] = p[1] = p[2] = 110;
            }
        }
    }
    const PageAnalysis analysis = analyze(page);
    REQUIRE(analysis.found);
    CHECK(analysis.confidence >= 0.45f);
    // Corners land on the drawn border, within a couple of pixels.
    const float truth[8] = {static_cast<float>(x0) / w, static_cast<float>(y0) / h,
                            static_cast<float>(x1) / w, static_cast<float>(y0) / h,
                            static_cast<float>(x1) / w, static_cast<float>(y1) / h,
                            static_cast<float>(x0) / w, static_cast<float>(y1) / h};
    for (int i = 0; i < 4; i++) {
        INFO("corner " << i);
        CHECK(analysis.quad[i * 2] == doctest::Approx(truth[i * 2]).epsilon(0.02));
        CHECK(analysis.quad[i * 2 + 1] == doctest::Approx(truth[i * 2 + 1]).epsilon(0.02));
    }
}

TEST_CASE("a low confidence detection declines to crop") {
    // A photograph of clutter with no page: the gate must leave the geometry
    // at the full frame and flag the page instead of guessing.
    const int w = 400, h = 300;
    Bitmap clutter = solid(w, h, 120, 120, 120);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t* p = &clutter.pixels[(static_cast<size_t>(y) * w + x) * 4];
            const uint8_t v = static_cast<uint8_t>(40 + ((x * 37 + y * 91) % 160));
            p[0] = v;
            p[1] = static_cast<uint8_t>(255 - v);
            p[2] = static_cast<uint8_t>((v * 3) % 255);
        }
    const PageAnalysis analysis = analyze(clutter);
    if (!analysis.found) {
        CHECK(analysis.needs_review);
        const float frame[8] = {0, 0, 1, 0, 1, 1, 0, 1};
        for (int i = 0; i < 8; i++) CHECK(analysis.quad[i] == doctest::Approx(frame[i]));
    } else {
        // A crop is allowed only when the detection really is confident.
        CHECK(analysis.confidence >= 0.45f);
    }
}
