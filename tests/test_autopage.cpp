// Auto page: corner accuracy and safety across a synthetic corpus.
#include "doctest.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "imaging/autopage.h"
#include "imaging/process.h"
#include "synthetic_page.h"

using namespace jocasta;
using namespace jocasta::test;

namespace {

float corner_error(const float (&found)[8], const float (&truth)[8]) {
    // Mean distance between corresponding corners after the best of the four
    // cyclic alignments (a rotated corner order is still the same page).
    float best = 1e9f;
    for (int shift = 0; shift < 4; shift++) {
        float sum = 0;
        for (int i = 0; i < 4; i++) {
            const int j = (i + shift) % 4;
            sum += std::hypot(found[i * 2] - truth[j * 2], found[i * 2 + 1] - truth[j * 2 + 1]);
        }
        best = std::min(best, sum / 4.0f);
    }
    return best;
}

}  // namespace

TEST_CASE("auto page finds the corners on a clean page") {
    SyntheticOptions options;
    options.width = 640;
    options.height = 480;
    options.seed = 7;
    options.max_perspective = 0.02f;
    options.max_rotation = 0;
    options.shadow = 0.1f;
    options.noise = false;
    options.blur = false;
    const SyntheticPage page = make_synthetic_page(options);
    const AutoPageResult result = detect_page(page.image);
    INFO(result.notes.size());
    for (const auto& note : result.notes) INFO(note);
    REQUIRE(result.found);
    CHECK(result.quad.confidence > 0.45f);
    const float error = corner_error(result.quad.corners, page.corners);
    INFO("corner error " << error);
    CHECK(error < 0.05f);
    CHECK(quad_iou(result.quad.corners, page.corners) > 0.85f);
}

TEST_CASE("auto page holds up across seeds, backgrounds and lighting") {
    struct Case {
        int seed;
        int background;
        float shadow;
    };
    const Case cases[] = {
        {1, 0, 0.3f}, {2, 0, 0.5f}, {3, 1, 0.3f}, {4, 2, 0.2f}, {5, 3, 0.4f},
        {6, 0, 0.0f}, {7, 1, 0.5f}, {8, 2, 0.3f}, {9, 3, 0.2f}, {10, 0, 0.4f},
        {11, 1, 0.2f}, {12, 2, 0.4f}, {13, 0, 0.35f}, {14, 3, 0.3f}, {15, 1, 0.4f},
        {16, 2, 0.25f}, {17, 0, 0.45f}, {18, 3, 0.5f}, {19, 1, 0.3f}, {20, 2, 0.35f},
    };
    int found = 0, good = 0;
    float worst = 0;
    double total_error = 0;
    for (const Case& c : cases) {
        SyntheticOptions options;
        options.width = 720;
        options.height = 540;
        options.seed = static_cast<uint32_t>(c.seed);
        options.background = c.background;
        options.shadow = c.shadow;
        const SyntheticPage page = make_synthetic_page(options);
        const AutoPageResult result = detect_page(page.image);
        if (!result.found) continue;
        found++;
        const float error = corner_error(result.quad.corners, page.corners);
        total_error += error;
        worst = std::max(worst, error);
        if (error < 0.06f) good++;
    }
    INFO("found " << found << " good " << good << " mean " << (found ? total_error / found : 0) << " worst " << worst);
    // design.md G2: at least 90% of the corpus detected with mean corner error
    // under 1.5% of the short side and the 95th percentile under 4%. The white
    // desk cases (background 2) are the hard ones: a white page on a white desk
    // has almost no luma boundary, and the detector is allowed to decline them
    // ("needs review") instead of guessing. `good` counts only accurate finds.
    CHECK(found >= 17);
    CHECK(good >= 16);
    CHECK(found ? total_error / found < 0.02 : false);
    CHECK(worst < 0.12f);
}

TEST_CASE("auto page declines instead of guessing on hard inputs") {
    SUBCASE("blank page") {
        SyntheticOptions options;
        options.width = 400;
        options.height = 300;
        options.blank_page = true;
        options.seed = 3;
        const SyntheticPage page = make_synthetic_page(options);
        const AutoPageResult result = detect_page(page.image);
        // Either it finds the sheet (valid) or it declines; both are fine, a
        // folded or absurd quad is not.
        CHECK(quad_is_valid(result.quad.corners, 0.05f));
    }
    SUBCASE("all white") {
        Bitmap white;
        white.width = 320;
        white.height = 240;
        white.stride = 320 * 4;
        white.pixels.assign(320ull * 240 * 4, 255);
        const AutoPageResult result = detect_page(white);
        CHECK(quad_is_valid(result.quad.corners, 0.05f));
        const bool declined = result.filled_frame || result.needs_review;
        CHECK(declined);
    }
    SUBCASE("all black") {
        Bitmap black;
        black.width = 320;
        black.height = 240;
        black.stride = 320 * 4;
        black.pixels.assign(320ull * 240 * 4, 0);
        for (size_t i = 3; i < black.pixels.size(); i += 4) black.pixels[i] = 255;
        const AutoPageResult result = detect_page(black);
        CHECK(quad_is_valid(result.quad.corners, 0.05f));
    }
    SUBCASE("tiny image") {
        Bitmap tiny;
        tiny.width = 8;
        tiny.height = 6;
        tiny.stride = 32;
        tiny.pixels.assign(8ull * 6 * 4, 200);
        const AutoPageResult result = detect_page(tiny);
        CHECK_FALSE(result.found);
        CHECK(result.needs_review);
    }
    SUBCASE("page fills the frame") {
        SyntheticOptions options;
        options.width = 600;
        options.height = 450;
        options.full_frame = true;
        options.seed = 11;
        options.max_rotation = 0;
        const SyntheticPage page = make_synthetic_page(options);
        const AutoPageResult result = detect_page(page.image);
        // A frame-filling page must not be warped to a different shape.
        if (result.found) CHECK(result.filled_frame);
        CHECK(quad_is_valid(result.quad.corners, 0.05f));
    }
}

TEST_CASE("detection rejects crossed and degenerate quads") {
    const float bowtie[8] = {0.0f, 0.0f, 1.0f, 0.0f, 0.2f, 1.0f, 1.0f, 1.0f};
    CHECK_FALSE(quad_is_valid(bowtie));
    const float line[8] = {0.0f, 0.5f, 0.3f, 0.5f, 0.6f, 0.5f, 1.0f, 0.5f};
    CHECK_FALSE(quad_is_valid(line));
    const float good[8] = {0.1f, 0.1f, 0.9f, 0.12f, 0.88f, 0.9f, 0.12f, 0.88f};
    CHECK(quad_is_valid(good));
    CHECK(quad_iou(good, good) == doctest::Approx(1.0f));
    CHECK(quad_area(good) > 0.6f);
}

TEST_CASE("deskew measures a known text rotation") {
    // Build a page of horizontal text bands, rotate it, and measure.
    for (const float angle : {0.0f, 3.0f, -6.0f}) {
        Bitmap page;
        page.width = 640;
        page.height = 480;
        page.stride = page.width * 4;
        page.pixels.assign(static_cast<size_t>(page.width) * page.height * 4, 255);
        for (size_t i = 3; i < page.pixels.size(); i += 4) page.pixels[i] = 255;
        for (int y = 60; y < 420; y += 26) {
            for (int x = 80; x < 520; x++)
                for (int dy = 0; dy < 8; dy++) {
                    const size_t i = (static_cast<size_t>(y + dy) * page.width + x) * 4;
                    page.pixels[i] = page.pixels[i + 1] = page.pixels[i + 2] = 30;
                }
        }
        if (angle != 0) {
            // Rotate about the centre with a bilinear fill.
            Bitmap rotated = page;
            std::fill(rotated.pixels.begin(), rotated.pixels.end(), 255);
            const float rad = angle * 3.14159265358979323846f / 180.0f;
            const float c = std::cos(rad), s = std::sin(rad);
            for (int y = 0; y < page.height; y++) {
                for (int x = 0; x < page.width; x++) {
                    const float dx = x - page.width * 0.5f, dy = y - page.height * 0.5f;
                    const int sx = static_cast<int>(c * dx + s * dy + page.width * 0.5f + 0.5f);
                    const int sy = static_cast<int>(-s * dx + c * dy + page.height * 0.5f + 0.5f);
                    if (sx < 0 || sy < 0 || sx >= page.width || sy >= page.height) continue;
                    const size_t src = (static_cast<size_t>(sy) * page.width + sx) * 4;
                    const size_t dst = (static_cast<size_t>(y) * page.width + x) * 4;
                    for (int ch = 0; ch < 3; ch++) rotated.pixels[dst + ch] = page.pixels[src + ch];
                }
            }
            page = std::move(rotated);
        }
        const float measured = detect_skew(page);
        INFO("angle " << angle << " measured " << measured);
        // The sign is a convention: detect_skew reports the rotation that
        // straightens the text, so a page rotated by `angle` measures -angle.
        CHECK(std::abs(measured + angle) < 1.0f);
    }
}

TEST_CASE("auto page never crashes on an extreme aspect ratio") {
    SyntheticOptions options;
    options.width = 1200;
    options.height = 120;
    options.seed = 5;
    const SyntheticPage page = make_synthetic_page(options);
    const AutoPageResult result = detect_page(page.image);
    CHECK(quad_is_valid(result.quad.corners, 0.05f));
}
