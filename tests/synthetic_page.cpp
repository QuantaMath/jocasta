#include "synthetic_page.h"

#include <algorithm>
#include <cmath>

#include "imaging/process.h"

namespace jocasta {
namespace test {
namespace {

constexpr float kPi = 3.14159265358979323846f;

void put(Bitmap& b, int x, int y, int r, int g, int bl) {
    if (x < 0 || y < 0 || x >= b.width || y >= b.height) return;
    uint8_t* p = &b.pixels[(static_cast<size_t>(y) * b.width + x) * 4];
    p[0] = static_cast<uint8_t>(std::clamp(r, 0, 255));
    p[1] = static_cast<uint8_t>(std::clamp(g, 0, 255));
    p[2] = static_cast<uint8_t>(std::clamp(bl, 0, 255));
    p[3] = 255;
}

void fill(Bitmap& b, int r, int g, int bl) {
    for (int y = 0; y < b.height; y++)
        for (int x = 0; x < b.width; x++) put(b, x, y, r, g, bl);
}

// Point-in-quad via edge signs; the quad is convex by construction.
bool inside_quad(const float (&q)[8], float x, float y) {
    float sign = 0;
    for (int i = 0; i < 4; i++) {
        const int j = (i + 1) % 4;
        const float c = (q[j * 2] - q[i * 2]) * (y - q[i * 2 + 1]) - (q[j * 2 + 1] - q[i * 2 + 1]) * (x - q[i * 2]);
        if (std::abs(c) < 1e-6f) continue;
        const float s = c > 0 ? 1.0f : -1.0f;
        if (sign == 0) sign = s;
        else if (s != sign) return false;
    }
    return true;
}

// Bilinear sample of a page image, clamped at the edge.
void sample_page(const Bitmap& page, float u, float v, int out[3]) {
    const float fx = std::clamp(u * (page.width - 1), 0.0f, static_cast<float>(page.width - 1));
    const float fy = std::clamp(v * (page.height - 1), 0.0f, static_cast<float>(page.height - 1));
    const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
    const int x1 = std::min(page.width - 1, x0 + 1), y1 = std::min(page.height - 1, y0 + 1);
    const float tx = fx - x0, ty = fy - y0;
    auto at = [&](int x, int y, int c) {
        return static_cast<int>(page.pixels[(static_cast<size_t>(y) * page.width + x) * 4 + c]);
    };
    for (int c = 0; c < 3; c++) {
        const float a = at(x0, y0, c) + (at(x1, y0, c) - at(x0, y0, c)) * tx;
        const float bb = at(x0, y1, c) + (at(x1, y1, c) - at(x0, y1, c)) * tx;
        out[c] = static_cast<int>(a + (bb - a) * ty + 0.5f);
    }
}

// A page image: white paper, dark text bands, a header rule and an inset photo
// block, so the interior has structure to align and the mask has holes.
Bitmap make_page_image(int w, int h, bool blank, std::mt19937& rng) {
    Bitmap page;
    page.width = w;
    page.height = h;
    page.stride = w * 4;
    page.pixels.assign(static_cast<size_t>(w) * h * 4, 255);
    if (blank) return page;
    const int margin = w / 12;
    // Header rule.
    for (int x = margin; x < w - margin; x++)
        for (int y = margin; y < margin + 4; y++) put(page, x, y, 40, 40, 40);
    int y = margin + 24;
    std::uniform_int_distribution<int> gap(8, 26);
    std::uniform_int_distribution<int> fill_ratio(55, 95);
    while (y < h - margin) {
        const int line_h = 6;
        const int end = margin + (w - 2 * margin) * fill_ratio(rng) / 100;
        for (int x = margin; x < end; x++)
            for (int dy = 0; dy < line_h; dy++) put(page, x, y + dy, 45, 45, 45);
        y += line_h + gap(rng);
    }
    // Inset photo block: a coloured rectangle, so "preserve colour" matters.
    const int pw = w / 5, ph = h / 5;
    for (int x = w - margin - pw; x < w - margin; x++)
        for (int yy = margin + 40; yy < margin + 40 + ph; yy++) put(page, x, yy, 60, 120, 190);
    return page;
}

}  // namespace

SyntheticPage make_synthetic_page(const SyntheticOptions& options) {
    SyntheticPage out;
    std::mt19937 rng(options.seed);
    std::uniform_real_distribution<float> jitter(-1.0f, 1.0f);
    std::uniform_real_distribution<float> uni(0.0f, 1.0f);

    out.image.width = options.width;
    out.image.height = options.height;
    out.image.stride = options.width * 4;
    out.image.pixels.assign(static_cast<size_t>(options.width) * options.height * 4, 0);

    // Background.
    const int bg[4][3] = {{120, 118, 112}, {28, 30, 34}, {246, 246, 244}, {96, 84, 72}};
    fill(out.image, bg[options.background][0], bg[options.background][1], bg[options.background][2]);
    if (options.background == 3) {
        for (int y = 0; y < options.height; y++)
            for (int x = 0; x < options.width; x++) {
                const int grain = static_cast<int>(uni(rng) * 40) - 20;
                uint8_t* p = &out.image.pixels[(static_cast<size_t>(y) * options.width + x) * 4];
                p[0] = static_cast<uint8_t>(std::clamp(p[0] + grain, 0, 255));
                p[1] = static_cast<uint8_t>(std::clamp(p[1] + grain, 0, 255));
                p[2] = static_cast<uint8_t>(std::clamp(p[2] + grain, 0, 255));
            }
    }

    // The page rectangle in normalized coordinates, then jittered per corner.
    // A page that leaves the frame is a real case, but its true corners move
    // outside the photo; keep the standard corpus inside so corner error is
    // measurable, and let `clipped` exercise the border case.
    float inset = options.full_frame ? 0.0f : 0.10f + uni(rng) * 0.04f;
    if (options.clipped) inset = 0.01f;
    if (options.pages_in_photo > 1) inset = 0.04f;
    float quad[8];
    if (options.pages_in_photo > 1) {
        // Two sheets side by side, each half the frame.
        const float w = 0.5f - inset * 1.5f;
        const float h = 1.0f - inset * 2;
        quad[0] = inset; quad[1] = inset;
        quad[2] = inset + w; quad[3] = inset;
        quad[4] = inset + w; quad[5] = inset + h;
        quad[6] = inset; quad[7] = inset + h;
        out.pages = 2;
    } else {
        quad[0] = inset; quad[1] = inset;
        quad[2] = 1 - inset; quad[3] = inset;
        quad[4] = 1 - inset; quad[5] = 1 - inset;
        quad[6] = inset; quad[7] = 1 - inset;
    }
    // Rotation about the centre, then per-corner jitter. With a non-zero inset
    // the jitter is bounded so the page stays inside the frame.
    // Keep the rotation within what the inset can absorb, so a standard case
    // stays inside the frame; `clipped` covers the past-the-edge case.
    const float rotation_cap = options.full_frame || options.clipped
                                   ? options.max_rotation
                                   : std::min(options.max_rotation, inset * 260.0f);
    const float degrees = rotation_cap > 0 ? jitter(rng) * rotation_cap : 0.0f;
    out.skew_degrees = degrees;
    const float rad = degrees * kPi / 180.0f;
    const float c = std::cos(rad), s = std::sin(rad);
    for (int i = 0; i < 4; i++) {
        float x = quad[i * 2] - 0.5f, y = quad[i * 2 + 1] - 0.5f;
        const float rx = x * c - y * s, ry = x * s + y * c;
        quad[i * 2] = rx + 0.5f;
        quad[i * 2 + 1] = ry + 0.5f;
    }
    const float amount = options.full_frame || options.clipped ? 0.0f : options.max_perspective;
    for (int i = 0; i < 4; i++) {
        quad[i * 2] += jitter(rng) * amount;
        quad[i * 2 + 1] += jitter(rng) * amount;
    }
    // Clamp every corner inside the frame; the rotation above can push a
    // corner out even with a sane inset.
    if (!options.clipped && !options.full_frame) {
        for (int i = 0; i < 8; i++) quad[i] = std::clamp(quad[i], 0.0f, 1.0f);
    }
    std::copy(quad, quad + 8, out.corners);
    out.page_fills_frame = options.full_frame;
    out.blank = options.blank_page;

    const Bitmap page = make_page_image(options.width, options.height, options.blank_page, rng);
    // Map the unit square onto the quad and sample the page image. The inverse
    // map for a perspective quad: solve per pixel by the same bilinear form
    // the warp uses, in normalized photo coordinates.
    const float qx[4] = {quad[0], quad[2], quad[4], quad[6]};
    const float qy[4] = {quad[1], quad[3], quad[5], quad[7]};
    const float dx1 = qx[1] - qx[2], dx2 = qx[3] - qx[2], dx3 = qx[0] - qx[1] + qx[2] - qx[3];
    const float dy1 = qy[1] - qy[2], dy2 = qy[3] - qy[2], dy3 = qy[0] - qy[1] + qy[2] - qy[3];
    float a, b, cc, d, e, f, g, hh;
    if (std::abs(dx3) < 1e-9f && std::abs(dy3) < 1e-9f) {
        a = qx[1] - qx[0]; b = qx[2] - qx[1]; cc = qx[0];
        d = qy[1] - qy[0]; e = qy[2] - qy[1]; f = qy[0];
        g = hh = 0;
    } else {
        const float det = dx1 * dy2 - dx2 * dy1;
        g = (dx3 * dy2 - dx2 * dy3) / det;
        hh = (dx1 * dy3 - dx3 * dy1) / det;
        a = qx[1] - qx[0] + g * qx[1];
        b = qx[3] - qx[0] + hh * qx[3];
        cc = qx[0];
        d = qy[1] - qy[0] + g * qy[1];
        e = qy[3] - qy[0] + hh * qy[3];
        f = qy[0];
    }
    for (int y = 0; y < options.height; y++) {
        for (int x = 0; x < options.width; x++) {
            const float px = (x + 0.5f) / options.width;
            const float py = (y + 0.5f) / options.height;
            if (!inside_quad(quad, px, py)) continue;
            // Invert the homography numerically: Newton on (u,v) from the
            // bilinear initial guess is stable for a page quad.
            float u = (px - cc) / std::max(1e-4f, b + a), v = (py - f) / std::max(1e-4f, e + d);
            for (int it = 0; it < 8; it++) {
                const float den = g * u + hh * v + 1.0f;
                const float fx = (a * u + b * v + cc) / den;
                const float fy = (d * u + e * v + f) / den;
                const float j00 = (a * den - g * (a * u + b * v + cc)) / (den * den);
                const float j01 = (b * den - hh * (a * u + b * v + cc)) / (den * den);
                const float j10 = (d * den - g * (d * u + e * v + f)) / (den * den);
                const float j11 = (e * den - hh * (d * u + e * v + f)) / (den * den);
                const float det = j00 * j11 - j01 * j10;
                if (std::abs(det) < 1e-9f) break;
                u -= ((fx - px) * j11 - (fy - py) * j01) / det;
                v -= ((fy - py) * j00 - (fx - px) * j10) / det;
            }
            if (u < 0 || u > 1 || v < 0 || v > 1) continue;
            int rgb[3];
            sample_page(page, u, v, rgb);
            const int r = rgb[0], gch = rgb[1], bch = rgb[2];
            // Lighting gradient and a soft shadow band, like a phone photo.
            const float shade = 1.0f - options.shadow * (0.55f * (1.0f - px) + 0.15f * (1.0f - py));
            const float shadow_band = 1.0f - options.shadow * 0.25f *
                                                   std::exp(-std::pow((py - 0.62f) * 6.0f, 2.0f));
            const float k = shade * shadow_band;
            put(out.image, x, y, static_cast<int>(r * k), static_cast<int>(gch * k), static_cast<int>(bch * k));
        }
    }

    if (options.blur) {
        // A light 3x3 box, so edges are realistic rather than one-pixel sharp.
        Bitmap blurred = out.image;
        for (int y = 1; y < options.height - 1; y++)
            for (int x = 1; x < options.width - 1; x++) {
                int sum[3] = {0, 0, 0};
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        const uint8_t* p = &out.image.pixels[(static_cast<size_t>(y + dy) * options.width + x + dx) * 4];
                        for (int ch = 0; ch < 3; ch++) sum[ch] += p[ch];
                    }
                uint8_t* p = &blurred.pixels[(static_cast<size_t>(y) * options.width + x) * 4];
                for (int ch = 0; ch < 3; ch++) p[ch] = static_cast<uint8_t>(sum[ch] / 9);
            }
        out.image = std::move(blurred);
    }
    if (options.noise) {
        for (size_t i = 0; i < out.image.pixels.size(); i += 4) {
            const int n = static_cast<int>(uni(rng) * 10) - 5;
            for (int ch = 0; ch < 3; ch++)
                out.image.pixels[i + ch] = static_cast<uint8_t>(
                    std::clamp(static_cast<int>(out.image.pixels[i + ch]) + n, 0, 255));
        }
    }
    return out;
}

}  // namespace test
}  // namespace jocasta
