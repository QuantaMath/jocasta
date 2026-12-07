// Shadow removal and output modes: identity, monotonicity, scale
// consistency, halos, colour protection and the mode conversions.
#include "doctest.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "imaging/process.h"
#include "imaging/shadow.h"

using namespace jocasta;

namespace {

Bitmap gradient_page(int w, int h, float low = 60, float high = 240) {
    Bitmap b;
    b.width = w;
    b.height = h;
    b.stride = w * 4;
    b.pixels.assign(static_cast<size_t>(w) * h * 4, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t* p = &b.pixels[(static_cast<size_t>(y) * w + x) * 4];
            const float t = static_cast<float>(x) / static_cast<float>(std::max(1, w - 1));
            const int v = static_cast<int>(low + (high - low) * t);
            p[0] = p[1] = p[2] = static_cast<uint8_t>(std::clamp(v, 0, 255));
            p[3] = 255;
        }
    return b;
}

int mean_luma(const Bitmap& b, int x0, int y0, int x1, int y1) {
    long sum = 0;
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            const uint8_t* p = &b.pixels[(static_cast<size_t>(y) * b.width + x) * 4];
            sum += (p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8;
            n++;
        }
    return n ? static_cast<int>(sum / n) : 0;
}

// A page with a hard-edged shadow band: left half lit, right half dark.
Bitmap hard_shadow_page(int w, int h) {
    Bitmap b = gradient_page(w, h, 220, 220);
    for (int y = 0; y < h; y++)
        for (int x = w / 2; x < w; x++) {
            uint8_t* p = &b.pixels[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = p[1] = p[2] = 110;
        }
    return b;
}

}  // namespace

TEST_CASE("shadow strength 0 is an exact identity") {
    Bitmap page = gradient_page(120, 90);
    const Bitmap before = page;
    ShadowOptions options;
    options.strength = 0.0f;
    remove_shadow(page, options);
    CHECK(page.pixels == before.pixels);
}

TEST_CASE("shadow removal flattens a gradient and is monotonic in strength") {
    const Bitmap base = gradient_page(200, 150);
    int previous_spread = 1 << 20;
    for (const float strength : {0.2f, 0.4f, 0.6f, 0.8f, 1.0f}) {
        Bitmap page = base;
        ShadowOptions options;
        options.strength = strength;
        remove_shadow(page, options);
        const int left = mean_luma(page, 10, 50, 40, 100);
        const int right = mean_luma(page, 160, 50, 190, 100);
        const int spread = std::abs(right - left);
        INFO("strength " << strength << " left " << left << " right " << right << " spread " << spread);
        // A stronger setting never leaves more uneven lighting behind.
        CHECK(spread <= previous_spread + 2);
        previous_spread = spread;
    }
    // Full strength should leave the page close to uniform.
    CHECK(previous_spread < 25);
}

TEST_CASE("shadow removal agrees between preview and full resolution") {
    // F7: the estimate runs at a fixed working size, so downscaling before the
    // call must not change the correction relative to the image.
    const Bitmap full = gradient_page(1200, 900);
    Bitmap preview = resize_rgba(full, 300, 225);
    ShadowOptions options;
    options.strength = 0.8f;
    Bitmap full_processed = full;
    remove_shadow(full_processed, options);
    remove_shadow(preview, options);
    // Compare the same relative locations.
    const int fl = mean_luma(full_processed, 20, 400, 120, 500);
    const int fr = mean_luma(full_processed, 1080, 400, 1180, 500);
    const int pl = mean_luma(preview, 5, 100, 30, 125);
    const int pr = mean_luma(preview, 270, 100, 295, 125);
    INFO("full " << fl << "/" << fr << " preview " << pl << "/" << pr);
    CHECK(std::abs((fr - fl) - (pr - pl)) < 8);
}

TEST_CASE("a hard shadow edge does not leave a wide halo") {
    const Bitmap before = hard_shadow_page(400, 300);
    Bitmap after = before;
    ShadowOptions options;
    options.strength = 1.0f;
    remove_shadow(after, options);
    // Sample a thin band right at the edge and a band well inside the lit side.
    const int at_edge = mean_luma(after, 195, 120, 205, 180);
    const int lit = mean_luma(after, 120, 120, 150, 180);
    const int dark = mean_luma(after, 260, 120, 290, 180);
    INFO("edge " << at_edge << " lit " << lit << " dark " << dark);
    // The two sides should end up close; a halo would leave a bright or dark
    // streak at the boundary far from both.
    CHECK(std::abs(dark - lit) < 70);
    CHECK(std::abs(at_edge - lit) < 70);
}

TEST_CASE("preserve colour protects a saturated region") {
    Bitmap page = gradient_page(240, 180, 230, 230);
    // A blue photo block on the page.
    for (int y = 60; y < 120; y++)
        for (int x = 60; x < 180; x++) {
            uint8_t* p = &page.pixels[(static_cast<size_t>(y) * 240 + x) * 4];
            p[0] = 40;
            p[1] = 90;
            p[2] = 200;
        }
    Bitmap protected_page = page;
    ShadowOptions options;
    options.strength = 1.0f;
    options.preserve_color = true;
    remove_shadow(protected_page, options);
    Bitmap flat_page = page;
    options.preserve_color = false;
    remove_shadow(flat_page, options);
    const int kept = mean_luma(protected_page, 80, 80, 160, 100);
    const int flattened = mean_luma(flat_page, 80, 80, 160, 100);
    INFO("kept " << kept << " flattened " << flattened);
    // The protected block keeps closer to its original darkness.
    const bool protected_keeps_dark = kept < flattened || std::abs(kept - flattened) < 12;
    CHECK(protected_keeps_dark);
    // The two modes must not be identical, or the switch does nothing.
    CHECK(protected_page.pixels != flat_page.pixels);
}

TEST_CASE("shadow removal is close to idempotent") {
    Bitmap once = gradient_page(200, 150);
    ShadowOptions options;
    options.strength = 0.8f;
    remove_shadow(once, options);
    Bitmap twice = once;
    remove_shadow(twice, options);
    long diff = 0;
    size_t n = 0;
    for (size_t i = 0; i < once.pixels.size(); i += 4) {
        diff += std::abs(static_cast<int>(twice.pixels[i]) - static_cast<int>(once.pixels[i]));
        n++;
    }
    const double mean_delta = static_cast<double>(diff) / static_cast<double>(n);
    INFO("mean delta " << mean_delta);
    CHECK(mean_delta < 16.0);
}

TEST_CASE("output modes convert as expected") {
    Bitmap colour = gradient_page(80, 60, 40, 220);
    // Give it some colour so gray collapses something.
    for (size_t i = 0; i < colour.pixels.size(); i += 4) colour.pixels[i] = 200;

    Bitmap gray = colour;
    apply_output_mode(gray, OutputMode::gray);
    for (size_t i = 0; i < gray.pixels.size(); i += 4)
        CHECK(gray.pixels[i] == gray.pixels[i + 1]);

    // A threshold needs structure: add a dark block so there is ink to keep.
    Bitmap bw = colour;
    for (int y = 20; y < 40; y++)
        for (int x = 20; x < 60; x++) {
            uint8_t* p = &bw.pixels[(static_cast<size_t>(y) * bw.width + x) * 4];
            p[0] = p[1] = p[2] = 20;
        }
    apply_output_mode(bw, OutputMode::black_white);
    int black = 0, white = 0;
    for (size_t i = 0; i < bw.pixels.size(); i += 4) {
        const int v = bw.pixels[i];
        CHECK(v == bw.pixels[i + 1]);
        CHECK((v == 0 || v == 255));
        black += v == 0;
        white += v == 255;
    }
    CHECK(black > 0);
    CHECK(white > 0);

    Bitmap ink = colour;
    apply_output_mode(ink, OutputMode::ink_saver);
    // Paper becomes white; ink never gets lighter than its source luma.
    auto luma = [](const uint8_t* p) { return (p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8; };
    for (size_t i = 0; i < ink.pixels.size(); i += 4) {
        CHECK(ink.pixels[i] == ink.pixels[i + 1]);
        CHECK(luma(&ink.pixels[i]) <= luma(&colour.pixels[i]));
    }

    Bitmap untouched = colour;
    const Bitmap original = colour;
    apply_output_mode(untouched, OutputMode::color);
    CHECK(untouched.pixels == original.pixels);
}

TEST_CASE("shadow removal handles tiny and extreme images") {
    for (const auto& size : {std::pair<int, int>{1, 1}, {2, 400}, {400, 2}, {3, 3}}) {
        Bitmap page;
        page.width = size.first;
        page.height = size.second;
        page.stride = page.width * 4;
        page.pixels.assign(static_cast<size_t>(page.width) * page.height * 4, 180);
        ShadowOptions options;
        options.strength = 1.0f;
        ShadowOptions with_work;
        with_work.work_side = 8;
        remove_shadow(page, with_work);
        CHECK(page.width == size.first);
        CHECK(page.height == size.second);
    }
}
