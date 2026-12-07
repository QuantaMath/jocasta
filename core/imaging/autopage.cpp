#include "imaging/autopage.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

#include "imaging/detect.h"
#include "jobs/parallel.h"

namespace jocasta {
namespace {

constexpr float kPi = 3.14159265358979323846f;

struct Pt {
    float x = 0, y = 0;
};

float cross(const Pt& o, const Pt& a, const Pt& b) {
    return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

float area_of(const Pt q[4]) {
    float sum = 0;
    for (int i = 0; i < 4; i++) {
        const int j = (i + 1) % 4;
        sum += q[i].x * q[j].y - q[j].x * q[i].y;
    }
    return std::abs(sum) * 0.5f;
}

// Andrew's monotone chain. Returns the hull counter-clockwise, no collinear
// points. The input is at most a few hundred points, so the sort dominates.
std::vector<Pt> convex_hull(std::vector<Pt> points) {
    std::sort(points.begin(), points.end(), [](const Pt& a, const Pt& b) {
        return a.x < b.x || (a.x == b.x && a.y < b.y);
    });
    points.erase(std::unique(points.begin(), points.end(),
                             [](const Pt& a, const Pt& b) {
                                 return std::abs(a.x - b.x) < 1e-4f && std::abs(a.y - b.y) < 1e-4f;
                             }),
                 points.end());
    if (points.size() < 3) return points;
    std::vector<Pt> hull(points.size() * 2);
    size_t k = 0;
    for (size_t i = 0; i < points.size(); i++) {
        while (k >= 2 && cross(hull[k - 2], hull[k - 1], points[i]) <= 0) k--;
        hull[k++] = points[i];
    }
    for (size_t i = points.size() - 1, t = k + 1; i-- > 0;) {
        while (k >= t && cross(hull[k - 2], hull[k - 1], points[i]) <= 0) k--;
        hull[k++] = points[i];
    }
    hull.resize(k - 1);
    return hull;
}

// Largest-area quadrilateral inscribed in the hull. Brute force over hull
// points is fine: a paper outline yields a handful of corners after the
// approximation below, and the working copy keeps the hull small.
void largest_quad(const std::vector<Pt>& hull, Pt out[4], float* out_area) {
    *out_area = 0;
    const size_t n = hull.size();
    if (n < 4) return;
    if (n > 40) {
        // Keep the extremes and a uniform sample; the hull of a page is convex
        // and smooth, so thinning keeps the corners.
        std::vector<Pt> thinned;
        const size_t step = (n + 39) / 40;
        for (size_t i = 0; i < n; i += step) thinned.push_back(hull[i]);
        if (thinned.size() < 4) return;
        return largest_quad(thinned, out, out_area);
    }
    float best = 0;
    Pt best_quad[4];
    for (size_t a = 0; a < n; a++) {
        for (size_t b = a + 1; b < n; b++) {
            for (size_t c = b + 1; c < n; c++) {
                for (size_t d = c + 1; d < n; d++) {
                    const Pt q[4] = {hull[a], hull[b], hull[c], hull[d]};
                    const float area = area_of(q);
                    if (area > best) {
                        best = area;
                        std::copy(q, q + 4, best_quad);
                    }
                }
            }
        }
    }
    if (best <= 0) return;
    std::copy(best_quad, best_quad + 4, out);
    *out_area = best;
}

// Luma of the working copy, plus its Sobel gradient magnitude. Both are used
// by every generator and by the scorer.
struct Gradient {
    std::vector<uint8_t> luma;
    std::vector<uint16_t> magnitude;
    int w = 0, h = 0;
};

Gradient make_gradient(const Bitmap& bitmap) {
    Gradient g;
    g.w = bitmap.width;
    g.h = bitmap.height;
    const size_t count = static_cast<size_t>(g.w) * g.h;
    g.luma.resize(count);
    g.magnitude.assign(count, 0);
    parallel_rows(g.h, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            const uint8_t* row = &bitmap.pixels[static_cast<size_t>(y) * g.w * 4];
            uint8_t* out = &g.luma[static_cast<size_t>(y) * g.w];
            for (int x = 0; x < g.w; x++)
                out[x] = static_cast<uint8_t>((row[x * 4] * 77 + row[x * 4 + 1] * 150 + row[x * 4 + 2] * 29) >> 8);
        }
    });
    parallel_rows(g.h, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            const int ym = std::max(0, y - 1), yp = std::min(g.h - 1, y + 1);
            for (int x = 0; x < g.w; x++) {
                const int xm = std::max(0, x - 1), xp = std::min(g.w - 1, x + 1);
                auto at = [&](int xx, int yy) { return static_cast<int>(g.luma[static_cast<size_t>(yy) * g.w + xx]); };
                const int gx = (at(xp, ym) + 2 * at(xp, y) + at(xp, yp)) - (at(xm, ym) + 2 * at(xm, y) + at(xm, yp));
                const int gy = (at(xm, yp) + 2 * at(x, yp) + at(xp, yp)) - (at(xm, ym) + 2 * at(x, ym) + at(xp, ym));
                g.magnitude[static_cast<size_t>(y) * g.w + x] =
                    static_cast<uint16_t>(std::min(1023, std::abs(gx) + std::abs(gy)));
            }
        }
    });
    return g;
}

// Paper mask: bright, low-saturation pixels relative to the border statistics.
// A grey desk and a white page differ in luminance; a coloured page differs in
// saturation. The threshold adapts to the border so a dark scan bed works.
struct Mask {
    std::vector<uint8_t> bits;
    int w = 0, h = 0;
};

Mask paper_mask(const Bitmap& bitmap, const Gradient& g) {
    Mask mask;
    mask.w = g.w;
    mask.h = g.h;
    mask.bits.assign(static_cast<size_t>(g.w) * g.h, 0);
    const int band = std::max(2, std::min(g.w, g.h) / 40);
    // Border statistics: median luma and the share of saturated pixels.
    std::vector<uint8_t> border_luma;
    std::vector<uint8_t> border_sat;
    for (int y = 0; y < g.h; y++) {
        for (int x = 0; x < g.w; x++) {
            if (x >= band && x < g.w - band && y >= band && y < g.h - band) continue;
            const uint8_t* p = &bitmap.pixels[(static_cast<size_t>(y) * g.w + x) * 4];
            const int mx = std::max({p[0], p[1], p[2]});
            const int mn = std::min({p[0], p[1], p[2]});
            border_luma.push_back(g.luma[static_cast<size_t>(y) * g.w + x]);
            border_sat.push_back(static_cast<uint8_t>(mx == 0 ? 0 : (mx - mn) * 255 / mx));
        }
    }
    if (border_luma.empty()) return mask;
    auto median = [](std::vector<uint8_t>& v) {
        const auto mid = v.begin() + static_cast<long>(v.size() / 2);
        std::nth_element(v.begin(), mid, v.end());
        return static_cast<int>(*mid);
    };
    const int bg_luma = median(border_luma);
    const int bg_sat = median(border_sat);
    // A page is brighter than the desk unless the desk is white too; then the
    // edge and saturation cues carry the decision. A white desk sits within a
    // few levels of the paper, so the gate rides just above the border and the
    // edge map supplies the boundary (the mask alone would merge page and desk).
    const bool pale_desk = bg_luma >= 210;
    const int luma_gate = pale_desk ? std::min(252, bg_luma + 2) : std::min(235, bg_luma + 28);
    const int sat_gate = std::min(90, bg_sat + 25);
    parallel_rows(g.h, [&](int begin, int end) {
        for (int y = begin; y < end; y++) {
            for (int x = 0; x < g.w; x++) {
                const size_t i = static_cast<size_t>(y) * g.w + x;
                const uint8_t* p = &bitmap.pixels[i * 4];
                const int mx = std::max({p[0], p[1], p[2]});
                const int mn = std::min({p[0], p[1], p[2]});
                const int sat = mx == 0 ? 0 : (mx - mn) * 255 / mx;
                const int luma = g.luma[i];
                // Paper: bright enough, not colourful, and away from a hard
                // shadow that darkens the whole page edge.
                const bool bright = luma >= luma_gate;
                const bool pale = sat <= sat_gate;
                const bool above_bg = luma > bg_luma + (pale_desk ? 1 : 12);
                mask.bits[i] = (bright && pale) || (above_bg && sat < sat_gate + 20) ? 1 : 0;
            }
        }
    });
    return mask;
}

// Largest connected component of the mask, 8-connected, with a scratch stack.
// Returns its pixel count and bounds. Components below `min_pixels` are ignored.
struct Component {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    size_t pixels = 0;
    bool any = false;
};

Component largest_component(const Mask& mask, size_t min_pixels) {
    Component best;
    std::vector<uint8_t> seen(mask.bits.size(), 0);
    std::vector<int> stack;
    for (int y = 0; y < mask.h; y++) {
        for (int x = 0; x < mask.w; x++) {
            const size_t start = static_cast<size_t>(y) * mask.w + x;
            if (!mask.bits[start] || seen[start]) continue;
            Component c;
            c.x0 = c.x1 = x;
            c.y0 = c.y1 = y;
            stack.clear();
            stack.push_back(static_cast<int>(start));
            seen[start] = 1;
            while (!stack.empty()) {
                const int index = stack.back();
                stack.pop_back();
                const int cx = index % mask.w, cy = index / mask.w;
                c.pixels++;
                c.x0 = std::min(c.x0, cx);
                c.x1 = std::max(c.x1, cx);
                c.y0 = std::min(c.y0, cy);
                c.y1 = std::max(c.y1, cy);
                for (int dy = -1; dy <= 1; dy++) {
                    for (int dx = -1; dx <= 1; dx++) {
                        const int nx = cx + dx, ny = cy + dy;
                        if (nx < 0 || ny < 0 || nx >= mask.w || ny >= mask.h) continue;
                        const size_t ni = static_cast<size_t>(ny) * mask.w + nx;
                        if (!mask.bits[ni] || seen[ni]) continue;
                        seen[ni] = 1;
                        stack.push_back(static_cast<int>(ni));
                    }
                }
            }
            if (c.pixels > best.pixels) best = c;
        }
    }
    if (best.pixels < min_pixels) best.any = false;
    else best.any = true;
    return best;
}

// Quad from a component's bounds: the four extreme points of the component
// pixels, which recovers a rotated sheet from an axis-aligned box.
void quad_from_component(const Mask& mask, const Component& c, Pt out[4], bool* any) {
    *any = false;
    if (!c.any) return;
    Pt top_left{}, top_right{}, bottom_right{}, bottom_left{};
    float min_sum = 1e9f, max_sum = -1e9f, min_diff = 1e9f, max_diff = -1e9f;
    for (int y = c.y0; y <= c.y1; y++) {
        for (int x = c.x0; x <= c.x1; x++) {
            if (!mask.bits[static_cast<size_t>(y) * mask.w + x]) continue;
            const float px = static_cast<float>(x), py = static_cast<float>(y);
            const float sum = px + py, diff = px - py;
            if (sum < min_sum) { min_sum = sum; top_left = {px, py}; }
            if (sum > max_sum) { max_sum = sum; bottom_right = {px, py}; }
            if (diff > max_diff) { max_diff = diff; top_right = {px, py}; }
            if (diff < min_diff) { min_diff = diff; bottom_left = {px, py}; }
        }
    }
    out[0] = top_left;
    out[1] = top_right;
    out[2] = bottom_right;
    out[3] = bottom_left;
    *any = true;
}

// Edge support: fraction of quad-edge samples that land near a gradient pixel.
float edge_support(const Gradient& g, const Pt q[4]) {
    int hits = 0, total = 0;
    const int threshold = 90;
    for (int side = 0; side < 4; side++) {
        const Pt& a = q[side];
        const Pt& b = q[(side + 1) % 4];
        const int samples = 64;
        for (int s = 0; s < samples; s++) {
            const float t = (s + 0.5f) / samples;
            const float x = a.x + (b.x - a.x) * t;
            const float y = a.y + (b.y - a.y) * t;
            // A short perpendicular search tolerates a corner that is a pixel
            // off after the polygon approximation.
            bool found = false;
            for (int d = -2; d <= 2 && !found; d++) {
                const int px = static_cast<int>(std::lround(x)) + d;
                const int py = static_cast<int>(std::lround(y)) + d;
                if (px < 0 || py < 0 || px >= g.w || py >= g.h) continue;
                found = g.magnitude[static_cast<size_t>(py) * g.w + px] >= threshold;
            }
            hits += found ? 1 : 0;
            total++;
        }
    }
    return total ? static_cast<float>(hits) / static_cast<float>(total) : 0.0f;
}

// A paper side is a continuous edge: neighbours along it are edge pixels too.
// The vertical sides of a text block are not; they cut across glyph runs, so
// they meet an edge at every line and flat paper in between. That difference
// is what separates a sheet from the paragraph printed on it.
float side_continuity(const Gradient& g, const Pt q[4]) {
    const int threshold = 70;
    int runs = 0, total = 0;
    for (int side = 0; side < 4; side++) {
        const Pt& a = q[side];
        const Pt& b = q[(side + 1) % 4];
        const float len = std::hypot(b.x - a.x, b.y - a.y);
        const int samples = std::max(16, static_cast<int>(len / 3));
        int streak = 0, best = 0;
        for (int s = 0; s < samples; s++) {
            const float t = (s + 0.5f) / samples;
            const int px = static_cast<int>(std::lround(a.x + (b.x - a.x) * t));
            const int py = static_cast<int>(std::lround(a.y + (b.y - a.y) * t));
            bool found = false;
            for (int d = -2; d <= 2 && !found; d++) {
                const int x = px + d, y = py + d;
                if (x < 1 || y < 1 || x >= g.w - 1 || y >= g.h - 1) continue;
                found = g.magnitude[static_cast<size_t>(y) * g.w + x] >= threshold;
            }
            if (found) {
                streak++;
                best = std::max(best, streak);
            } else {
                streak = 0;
            }
        }
        runs += best;
        total += samples;
    }
    // The longest unbroken run on each side, as a share of that side.
    return total ? static_cast<float>(runs) / static_cast<float>(total) : 0.0f;
}

// Inside/outside contrast: mean luma of the quad interior versus a ring just
// outside it. A real page is brighter inside.
float inside_contrast(const Gradient& g, const Pt q[4]) {
    const float minx = std::min({q[0].x, q[1].x, q[2].x, q[3].x});
    const float maxx = std::max({q[0].x, q[1].x, q[2].x, q[3].x});
    const float miny = std::min({q[0].y, q[1].y, q[2].y, q[3].y});
    const float maxy = std::max({q[0].y, q[1].y, q[2].y, q[3].y});
    const int margin = 4;
    double inside = 0, outside = 0;
    int in_count = 0, out_count = 0;
    for (int y = static_cast<int>(miny); y <= static_cast<int>(maxy); y += 3) {
        for (int x = static_cast<int>(minx); x <= static_cast<int>(maxx); x += 3) {
            if (x < 0 || y < 0 || x >= g.w || y >= g.h) continue;
            const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
            // Point in convex quad: same sign for every edge.
            bool in = true;
            float sign = 0;
            for (int i = 0; i < 4 && in; i++) {
                const Pt& a = q[i];
                const Pt& b = q[(i + 1) % 4];
                const float c = (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x);
                if (std::abs(c) < 1e-4f) continue;
                if (sign == 0) sign = c > 0 ? 1 : -1;
                else if ((c > 0 ? 1 : -1) != sign) in = false;
            }
            if (in) {
                inside += g.luma[static_cast<size_t>(y) * g.w + x];
                in_count++;
            } else if (px < minx - margin || px > maxx + margin || py < miny - margin || py > maxy + margin) {
                if (px > minx - margin - 6 && px < maxx + margin + 6 && py > miny - margin - 6 &&
                    py < maxy + margin + 6)
                    continue;
                outside += g.luma[static_cast<size_t>(y) * g.w + x];
                out_count++;
            }
        }
    }
    if (!in_count || !out_count) return 0;
    return static_cast<float>(inside / in_count - outside / out_count);
}

// Largest connected component of strong-gradient pixels: the page outline.
// This is the cue that survives a white page on a white desk, where the paper
// mask merges page and background.
struct EdgeOutline {
    bool any = false;
    Pt corners[4];
    size_t pixels = 0;
};

EdgeOutline outline_from_edges(const Gradient& g, int min_pixels) {
    EdgeOutline out;
    const int threshold = 110;
    std::vector<uint8_t> seen(static_cast<size_t>(g.w) * g.h, 0);
    std::vector<int> stack;
    size_t best = 0;
    std::vector<int> best_members;
    for (int y = 0; y < g.h; y++) {
        for (int x = 0; x < g.w; x++) {
            const size_t start = static_cast<size_t>(y) * g.w + x;
            if (seen[start] || g.magnitude[start] < threshold) continue;
            stack.clear();
            stack.push_back(static_cast<int>(start));
            seen[start] = 1;
            std::vector<int> members;
            while (!stack.empty()) {
                const int index = stack.back();
                stack.pop_back();
                members.push_back(index);
                const int cx = index % g.w, cy = index / g.w;
                for (int dy = -1; dy <= 1; dy++) {
                    for (int dx = -1; dx <= 1; dx++) {
                        const int nx = cx + dx, ny = cy + dy;
                        if (nx < 0 || ny < 0 || nx >= g.w || ny >= g.h) continue;
                        const size_t ni = static_cast<size_t>(ny) * g.w + nx;
                        if (seen[ni] || g.magnitude[ni] < threshold) continue;
                        seen[ni] = 1;
                        stack.push_back(static_cast<int>(ni));
                    }
                }
            }
            if (members.size() > best) {
                best = members.size();
                best_members = std::move(members);
            }
        }
    }
    if (best < static_cast<size_t>(min_pixels)) return out;
    float min_sum = 1e9f, max_sum = -1e9f, min_diff = 1e9f, max_diff = -1e9f;
    Pt tl{}, tr{}, br{}, bl{};
    for (int index : best_members) {
        const float px = static_cast<float>(index % g.w), py = static_cast<float>(index / g.w);
        const float sum = px + py, diff = px - py;
        if (sum < min_sum) { min_sum = sum; tl = {px, py}; }
        if (sum > max_sum) { max_sum = sum; br = {px, py}; }
        if (diff > max_diff) { max_diff = diff; tr = {px, py}; }
        if (diff < min_diff) { min_diff = diff; bl = {px, py}; }
    }
    out.corners[0] = tl;
    out.corners[1] = tr;
    out.corners[2] = br;
    out.corners[3] = bl;
    out.pixels = best;
    out.any = true;
    return out;
}

// Turns a quad whose corners came out clockwise into the order the warp and
// the facade expect (top-left, top-right, bottom-right, bottom-left).
void order_clockwise(Pt q[4]) {
    // Sort by angle around the centroid, then rotate so the top-left is first.
    float cx = 0, cy = 0;
    for (int i = 0; i < 4; i++) {
        cx += q[i].x * 0.25f;
        cy += q[i].y * 0.25f;
    }
    std::sort(q, q + 4, [&](const Pt& a, const Pt& b) {
        return std::atan2(a.y - cy, a.x - cx) < std::atan2(b.y - cy, b.x - cx);
    });
    int start = 0;
    float best = 1e9f;
    for (int i = 0; i < 4; i++) {
        const float d = q[i].x + q[i].y;
        if (d < best) {
            best = d;
            start = i;
        }
    }
    Pt ordered[4];
    for (int i = 0; i < 4; i++) ordered[i] = q[(start + i) % 4];
    std::copy(ordered, ordered + 4, q);
    // Ensure the winding is clockwise in image coordinates (y grows down, so a
    // clockwise TL,TR,BR,BL quad has a positive shoelace sum).
    float area = 0;
    for (int i = 0; i < 4; i++) {
        const int j = (i + 1) % 4;
        area += q[i].x * q[j].y - q[j].x * q[i].y;
    }
    if (area < 0) std::swap(q[1], q[3]);
}

// The extremes of an outline component mark the page sides. A refined quad
// moves each corner to the strongest gradient within a small search window,
// which recovers a rotated page far more precisely than the bounding extremes.
void refine_corners(const Gradient& g, Pt q[4], int radius) {
    for (int i = 0; i < 4; i++) {
        const int cx = static_cast<int>(std::lround(q[i].x));
        const int cy = static_cast<int>(std::lround(q[i].y));
        int best = 0, bx = cx, by = cy;
        for (int dy = -radius; dy <= radius; dy++) {
            for (int dx = -radius; dx <= radius; dx++) {
                const int x = cx + dx, y = cy + dy;
                if (x < 1 || y < 1 || x >= g.w - 1 || y >= g.h - 1) continue;
                // Weight by distance so a nearby edge beats a stronger far one.
                const float w = 1.0f / (1.0f + 0.35f * std::hypot(static_cast<float>(dx), static_cast<float>(dy)));
                const int score = static_cast<int>(g.magnitude[static_cast<size_t>(y) * g.w + x] * w);
                if (score > best) {
                    best = score;
                    bx = x;
                    by = y;
                }
            }
        }
        q[i] = {static_cast<float>(bx), static_cast<float>(by)};
    }
    order_clockwise(q);
}

// A quad fitted to the page outline: for each side, the edge pixels near the
// current line vote on a small offset and slope correction. Two passes are
// enough; this is what turns a coarse box into a usable page boundary.
void fit_sides(const Gradient& g, Pt q[4], int search_px = 4, int passes = 2) {
    for (int pass = 0; pass < passes; pass++) {
        for (int side = 0; side < 4; side++) {
            const int a = side, b = (side + 1) % 4;
            const Pt pa = q[a], pb = q[b];
            const float dx = pb.x - pa.x, dy = pb.y - pa.y;
            const float len = std::hypot(dx, dy);
            if (len < 8) continue;
            const float nx = -dy / len, ny = dx / len;   // outward normal
            double sum_offset = 0;
            int votes = 0;
            const int samples = 40;
            for (int s = 0; s < samples; s++) {
                const float t = 0.05f + 0.9f * s / samples;
                const float px = pa.x + dx * t, py = pa.y + dy * t;
                int best = 0, best_offset = 0;
                for (int o = -search_px; o <= search_px; o++) {
                    const int x = static_cast<int>(std::lround(px + nx * o));
                    const int y = static_cast<int>(std::lround(py + ny * o));
                    if (x < 1 || y < 1 || x >= g.w - 1 || y >= g.h - 1) continue;
                    const int m = g.magnitude[static_cast<size_t>(y) * g.w + x];
                    if (m > best) {
                        best = m;
                        best_offset = o;
                    }
                }
                if (best >= 90) {
                    sum_offset += best_offset;
                    votes++;
                }
            }
            if (votes < samples / 3) continue;
            if (std::abs(sum_offset / votes) < 0.5) continue;
            const float shift = static_cast<float>(sum_offset / votes);
            q[a] = {pa.x + nx * shift, pa.y + ny * shift};
            q[b] = {pb.x + nx * shift, pb.y + ny * shift};
        }
        refine_corners(g, q, 3);
        (void)passes;
    }
}

struct Candidate {
    Pt q[4];
    float confidence = 0;
    std::string source;
};

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

// Overlap of two quads for the consensus vote. quad_iou rasterizes at 256^2,
// which is right for a test threshold and far too fine for asking "do these
// two boxes agree": 48^2 answers that at a sixteenth of the cost.
float quad_overlap(const float (&a)[8], const float (&b)[8]) {
    constexpr int N = 48;
    int inter = 0, uni = 0;
    auto inside = [](const float (&q)[8], float x, float y) {
        float sign = 0;
        for (int i = 0; i < 4; i++) {
            const int j = (i + 1) % 4;
            const float cross = (q[j * 2] - q[i * 2]) * (y - q[i * 2 + 1]) -
                                (q[j * 2 + 1] - q[i * 2 + 1]) * (x - q[i * 2]);
            if (cross == 0) continue;
            const float s = cross > 0 ? 1.0f : -1.0f;
            if (sign == 0) sign = s;
            else if (s != sign) return false;
        }
        return true;
    };
    for (int y = 0; y < N; y++) {
        for (int x = 0; x < N; x++) {
            const float px = (x + 0.5f) / N, py = (y + 0.5f) / N;
            const bool in_a = inside(a, px, py), in_b = inside(b, px, py);
            inter += in_a && in_b ? 1 : 0;
            uni += in_a || in_b ? 1 : 0;
        }
    }
    return uni ? static_cast<float>(inter) / static_cast<float>(uni) : 0.0f;
}

// Plausibility of a quad: area, convexity, corner angles and aspect ratio.
float shape_score(const Pt q[4], int w, int h) {
    const float area = area_of(q) / (static_cast<float>(w) * h);
    if (area < 0.02f) return 0;
    // Convexity and corner angles.
    float worst_turn = 0;
    for (int i = 0; i < 4; i++) {
        const Pt& a = q[i];
        const Pt& b = q[(i + 1) % 4];
        const Pt& c = q[(i + 2) % 4];
        const float v1x = a.x - b.x, v1y = a.y - b.y;
        const float v2x = c.x - b.x, v2y = c.y - b.y;
        const float denom = std::max(1e-6f, std::hypot(v1x, v1y) * std::hypot(v2x, v2y));
        const float cosine = (v1x * v2x + v1y * v2y) / denom;
        const float angle = std::acos(std::clamp(cosine, -1.0f, 1.0f)) * 180.0f / kPi;
        // A page corner is near 90 degrees; 40..140 is generous but excludes
        // slivers that pass the area test.
        worst_turn = std::max(worst_turn, std::abs(angle - 90.0f) / 90.0f);
    }
    if (worst_turn > 0.55f) return 0;
    // Aspect ratio: anything from a receipt (1:5) to a wide card is allowed.
    const float top = std::hypot(q[1].x - q[0].x, q[1].y - q[0].y);
    const float bottom = std::hypot(q[2].x - q[3].x, q[2].y - q[3].y);
    const float left = std::hypot(q[3].x - q[0].x, q[3].y - q[0].y);
    const float right = std::hypot(q[2].x - q[1].x, q[2].y - q[1].y);
    const float width = (top + bottom) * 0.5f, height = (left + right) * 0.5f;
    if (width < 4 || height < 4) return 0;
    const float aspect = std::max(width / height, height / width);
    if (aspect > 6.0f) return 0;
    // Opposite sides should be close in length for a real quadrilateral.
    const float balance = 1.0f - std::min(1.0f, (std::abs(top - bottom) / std::max(top, bottom) +
                                                 std::abs(left - right) / std::max(left, right)) * 0.5f);
    return clamp01(area * 3.0f) * (1.0f - worst_turn) * balance;
}

// Page must not hug the frame unless it really is clipped: a quad with all four
// corners on the border is either a full-frame page (fine) or a wrong guess.
float border_penalty(const Pt q[4], int w, int h) {    const float edge = 3.0f;
    int on_border = 0;
    for (int i = 0; i < 4; i++) {
        if (q[i].x <= edge || q[i].y <= edge || q[i].x >= w - 1 - edge || q[i].y >= h - 1 - edge) on_border++;
    }
    if (on_border == 4) return 0.0f;   // a clipped page: no penalty, it is real
    return on_border * 0.08f;
}

}  // namespace

void quad_full_frame(float (&out)[8]) {
    const float full[8] = {0, 0, 1, 0, 1, 1, 0, 1};
    std::copy(full, full + 8, out);
}

float quad_area(const float (&corners)[8]) {
    Pt q[4];
    for (int i = 0; i < 4; i++) q[i] = {corners[i * 2], corners[i * 2 + 1]};
    return area_of(q);
}

bool quad_is_valid(const float (&corners)[8], float min_area) {
    for (float v : corners)
        if (!std::isfinite(v)) return false;
    Pt q[4];
    for (int i = 0; i < 4; i++) q[i] = {corners[i * 2], corners[i * 2 + 1]};
    if (area_of(q) < min_area) return false;
    float sign = 0;
    for (int i = 0; i < 4; i++) {
        const int j = (i + 1) % 4, k = (i + 2) % 4;
        const float turn = cross(q[i], q[j], q[k]);
        if (std::abs(turn) < 1e-6f) continue;
        const float s = turn > 0 ? 1.0f : -1.0f;
        if (sign == 0) sign = s;
        else if (s != sign) return false;
    }
    return true;
}

float quad_iou(const float (&a)[8], const float (&b)[8]) {
    // Rasterize both quads on a 256x256 grid; exact enough for test thresholds
    // and independent of winding.
    constexpr int N = 256;
    int inter = 0, uni = 0;
    auto inside = [](const float (&q)[8], float x, float y) {
        float sign = 0;
        for (int i = 0; i < 4; i++) {
            const int j = (i + 1) % 4;
            const float c = (q[j * 2] - q[i * 2]) * (y - q[i * 2 + 1]) -
                            (q[j * 2 + 1] - q[i * 2 + 1]) * (x - q[i * 2]);
            if (std::abs(c) < 1e-6f) continue;
            const float s = c > 0 ? 1.0f : -1.0f;
            if (sign == 0) sign = s;
            else if (s != sign) return false;
        }
        return true;
    };
    for (int y = 0; y < N; y++) {
        for (int x = 0; x < N; x++) {
            const float px = (x + 0.5f) / N, py = (y + 0.5f) / N;
            const bool ia = inside(a, px, py), ib = inside(b, px, py);
            inter += ia && ib ? 1 : 0;
            uni += ia || ib ? 1 : 0;
        }
    }
    return uni ? static_cast<float>(inter) / static_cast<float>(uni) : 0.0f;
}

float detect_skew(const Bitmap& bitmap, float max_degrees) {
    if (bitmap.empty() || max_degrees <= 0) return 0;
    // Binarize on a small copy, then score projection profiles over a range of
    // angles. The angle with the sharpest horizontal profile wins; a flat
    // profile (no text) returns 0.
    const int target = 600;
    const double scale = std::min(1.0, static_cast<double>(target) /
                                           static_cast<double>(std::max(bitmap.width, bitmap.height)));
    const int w = std::max(8, static_cast<int>(std::lround(bitmap.width * scale)));
    const int h = std::max(8, static_cast<int>(std::lround(bitmap.height * scale)));
    std::vector<uint8_t> ink(static_cast<size_t>(w) * h, 0);
    size_t ink_count = 0;
    for (int y = 0; y < h; y++) {
        const int sy = std::min(bitmap.height - 1, static_cast<int>(y / scale));
        for (int x = 0; x < w; x++) {
            const int sx = std::min(bitmap.width - 1, static_cast<int>(x / scale));
            const uint8_t* p = &bitmap.pixels[(static_cast<size_t>(sy) * bitmap.width + sx) * 4];
            const int luma = (p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8;
            if (luma < 128) {
                ink[static_cast<size_t>(y) * w + x] = 1;
                ink_count++;
            }
        }
    }
    if (ink_count < static_cast<size_t>(w) * 4) return 0;   // no text: nothing to align
    // Only ink pixels move the profile, and they are a small share of the
    // page, so the angle sweep walks them instead of the whole mask.
    std::vector<int> ink_pixels;
    ink_pixels.reserve(ink_count);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (ink[static_cast<size_t>(y) * w + x]) ink_pixels.push_back(y * w + x);

    auto score = [&](float degrees) {
        const float rad = degrees * kPi / 180.0f;
        const float c = std::cos(rad), s = std::sin(rad);
        std::vector<int> profile(static_cast<size_t>(h) + 2 * w, 0);
        for (int index : ink_pixels) {
            const float cx = static_cast<float>(index % w) - w * 0.5f;
            const float cy = static_cast<float>(index / w) - h * 0.5f;
            const int row = static_cast<int>(std::lround(cy * c + cx * s)) + w;
            if (row >= 0 && row < static_cast<int>(profile.size())) profile[static_cast<size_t>(row)]++;
        }
        double sum = 0;
        for (size_t i = 1; i + 1 < profile.size(); i++) {
            const double d = profile[i] - 0.5 * (profile[i - 1] + profile[i + 1]);
            sum += d * d;
        }
        return sum;
    };

    // Every angle is independent, so one sweep is one parallel map. Each tile
    // keeps its own profile buffer.
    auto score_many = [&](const std::vector<float>& angles) {
        std::vector<float> scores(angles.size(), 0.0f);
        parallel_for(angles.size(), 1, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; i++) scores[i] = static_cast<float>(score(angles[i]));
        });
        return scores;
    };

    // Coarse sweep, then a fine pass around the winner: 2 degrees apart is
    // enough to land in the right valley, and the fine pass is a sixteenth of
    // the work of sweeping the whole range at that step. Beyond a few degrees
    // the projection peak wraps onto a neighbouring text row, so the coarse
    // grid has to be fine enough to tell the true peak from that echo.
    const float coarse_step = 1.0f;
    std::vector<float> coarse_angles;
    for (float angle = -max_degrees; angle <= max_degrees + 1e-3f; angle += coarse_step)
        coarse_angles.push_back(angle);
    const std::vector<float> coarse_scores = score_many(coarse_angles);
    float best = 0, best_score = -1;
    for (size_t i = 0; i < coarse_angles.size(); i++) {
        if (coarse_scores[i] > best_score) {
            best_score = coarse_scores[i];
            best = coarse_angles[i];
        }
    }
    const float fine_step = 0.25f;
    const float window = coarse_step * 1.5f;
    const float lo = std::max(-max_degrees, best - window);
    const float hi = std::min(max_degrees, best + window);
    std::vector<float> fine_angles;
    for (float angle = lo; angle <= hi + 1e-3f; angle += fine_step) fine_angles.push_back(angle);
    const std::vector<float> fine_scores = score_many(fine_angles);
    for (size_t i = 0; i < fine_angles.size(); i++) {
        if (fine_scores[i] > best_score) {
            best_score = fine_scores[i];
            best = fine_angles[i];
        }
    }
    // The profile at 0 is the baseline; a weak peak is not evidence.
    const float zero = score(0);
    if (best_score <= zero * 1.05f) return 0;
    if (std::abs(best) < 0.15f) return 0;
    return best;
}

AutoPageResult detect_page(const Bitmap& bitmap, const AutoPageOptions& options) {
    AutoPageResult result;
    quad_full_frame(result.quad.corners);
    if (bitmap.empty() || bitmap.width < 32 || bitmap.height < 32) {
        result.notes.push_back("image too small for detection");
        result.needs_review = true;
        return result;
    }
    const double scale = std::min(1.0, static_cast<double>(options.work_side) /
                                           static_cast<double>(std::max(bitmap.width, bitmap.height)));
    const int w = std::max(32, static_cast<int>(std::lround(bitmap.width * scale)));
    const int h = std::max(32, static_cast<int>(std::lround(bitmap.height * scale)));
    Bitmap work = scale < 0.999 ? resize_rgba(bitmap, w, h) : bitmap;
    const Gradient gradient = make_gradient(work);

    std::vector<Candidate> candidates;

    // Generator 1: the paper mask's largest component, reduced to extremes.
    const Mask mask = paper_mask(work, gradient);
    const Component component = largest_component(mask, static_cast<size_t>(w) * h / 200);
    if (component.any) {
        Pt q[4];
        bool ok = false;
        quad_from_component(mask, component, q, &ok);
        if (ok) {
            order_clockwise(q);
            fit_sides(gradient, q);
            Candidate c;
            std::copy(q, q + 4, c.q);
            c.source = "mask";
            candidates.push_back(c);
        }
        result.notes.push_back("mask component " + std::to_string(component.pixels) + " px");
    } else {
        result.notes.push_back("mask found no component");
    }
    const size_t component_pixels = component.any ? component.pixels : 0;

    // Generator 2: convex hull of the mask, then the largest inscribed quad.
    {
        std::vector<Pt> points;
        points.reserve(component_pixels);
        for (int y = 0; y < h; y += 2)
            for (int x = 0; x < w; x += 2)
                if (mask.bits[static_cast<size_t>(y) * w + x]) points.push_back({static_cast<float>(x), static_cast<float>(y)});
        if (points.size() >= 8) {
            const auto hull = convex_hull(std::move(points));
            Pt q[4];
            float area = 0;
            largest_quad(hull, q, &area);
            if (area > 0) {
                order_clockwise(q);
                fit_sides(gradient, q);
                Candidate c;
                std::copy(q, q + 4, c.q);
                c.source = "hull";
                candidates.push_back(c);
                result.notes.push_back("hull " + std::to_string(hull.size()) + " points");
            }
        }
    }

    // Generator 3: the page outline as the largest connected edge component.
    // The cue that survives a white page on a white desk.
    {
        const EdgeOutline outline = outline_from_edges(gradient, std::max(60, (w + h) / 3));
        if (outline.any) {
            Pt q[4];
            std::copy(outline.corners, outline.corners + 4, q);
            // The extremes of an outline component sit on the page sides, not
            // exactly on the corners; refine against the gradient.
            order_clockwise(q);
            fit_sides(gradient, q);
            Candidate c;
            std::copy(q, q + 4, c.q);
            c.source = "edges";
            candidates.push_back(c);
            result.notes.push_back("edge outline " + std::to_string(outline.pixels) + " px");
        }
    }

    // Generator 4: the existing region detector, one box per region. A single
    // region covering the frame means no page edge was found, so it is skipped.
    // The region scan is the most expensive generator and only earns its cost
    // when the others disagreed, so it runs only when two candidates already
    // point at the same page.
    bool need_regions = candidates.size() < 2;
    if (!need_regions) {
        int agreeing = 0;
        for (size_t i = 0; i < candidates.size() && agreeing < 2; i++) {
            for (size_t j = i + 1; j < candidates.size(); j++) {
                float a[8], b[8];
                for (int k = 0; k < 4; k++) {
                    a[k * 2] = candidates[i].q[k].x / w;
                    a[k * 2 + 1] = candidates[i].q[k].y / h;
                    b[k * 2] = candidates[j].q[k].x / w;
                    b[k * 2 + 1] = candidates[j].q[k].y / h;
                }
                if (quad_overlap(a, b) > 0.86f) { agreeing++; break; }
            }
        }
        need_regions = agreeing < 2;
    }
    if (need_regions) {
        auto regions = detect_regions(work);
        int index = 0;
        for (const Region& r : regions) {
            if (r.width() > 0.98f && r.height() > 0.98f) continue;
            Pt q[4] = {{r.x0 * w, r.y0 * h}, {r.x1 * w, r.y0 * h}, {r.x1 * w, r.y1 * h}, {r.x0 * w, r.y1 * h}};
            fit_sides(gradient, q, 8, 3);
            Candidate c;
            std::copy(q, q + 4, c.q);
            c.source = "region" + std::to_string(index++);
            candidates.push_back(c);
        }
        result.notes.push_back("region boxes: " + std::to_string(regions.size()));
    }


    // Score every candidate. Area, shape and edge support decide; the interior
    // contrast only breaks ties between two plausible boxes.
    //
    // A crop that sits on the text block instead of the sheet is the failure
    // this guards against: a paragraph has four hard edges too, so edge
    // support and contrast cannot tell it from paper. A real page is the sheet
    // the ink sits on, so a candidate whose area barely covers the largest
    // pale region of the frame is a text block, not the page.
    const float sheet_area = component.any
                                 ? static_cast<float>(component.pixels) / (static_cast<float>(w) * h)
                                 : 0.0f;
    float best_score = 0;
    const Candidate* best = nullptr;
    for (const Candidate& candidate : candidates) {
        float corners[8];
        for (int i = 0; i < 4; i++) {
            corners[i * 2] = candidate.q[i].x / static_cast<float>(w);
            corners[i * 2 + 1] = candidate.q[i].y / static_cast<float>(h);
        }
        if (!quad_is_valid(corners, options.min_area)) {
            result.notes.push_back(candidate.source + ": rejected (invalid quad)");
            continue;
        }
        const float shape = shape_score(candidate.q, w, h);
        const float support = edge_support(gradient, candidate.q);
        const float continuity = side_continuity(gradient, candidate.q);
        const float contrast = clamp01(inside_contrast(gradient, candidate.q) / 90.0f);
        const float penalty = border_penalty(candidate.q, w, h);
        // A quad that hugs the whole frame from a mask/hull generator carries no
        // boundary information: on a white desk the paper mask merges page and
        // background and the hull is simply the frame. Only an edge or region
        // generator may legitimately return the frame (a clipped or full page).
        const float area = quad_area(corners);
        const bool frame_like = area > 0.985f;
        if (frame_like && (candidate.source == "mask" || candidate.source == "hull")) {
            result.notes.push_back(candidate.source + ": rejected (frame-sized, no boundary)");
            continue;
        }
        // A wide, short box is a band of text, not a sheet of paper. The
        // narrowest thing that is still a document is a receipt; past 4:1 the
        // box is a paragraph and cropping to it loses the page.
        {
            const float top_len = std::hypot(candidate.q[1].x - candidate.q[0].x, candidate.q[1].y - candidate.q[0].y);
            const float left_len = std::hypot(candidate.q[3].x - candidate.q[0].x, candidate.q[3].y - candidate.q[0].y);
            const float long_side = std::max(top_len, left_len), short_side = std::min(top_len, left_len);
            if (short_side > 1.0f && long_side / short_side > 2.6f) {
                result.notes.push_back(candidate.source + ": rejected (text band, aspect " +
                                       std::to_string(long_side / short_side).substr(0, 4) + ")");
                continue;
            }
        }
        // Consensus: how many *other* candidates agree within 4% of the frame.
        int agree = 0;
        for (const Candidate& other : candidates) {
            if (&other == &candidate) continue;
            float oc[8];
            for (int i = 0; i < 4; i++) {
                oc[i * 2] = other.q[i].x / static_cast<float>(w);
                oc[i * 2 + 1] = other.q[i].y / static_cast<float>(h);
            }
            if (quad_iou(corners, oc) > 0.80f) agree++;
        }
        const float consensus = clamp01(agree / 2.0f);
        // A candidate much smaller than the pale sheet is a block of text
        // inside the page. Scale down by how far short of the sheet it falls.
        float sheet_fit = 1.0f;
        if (sheet_area > 0.02f) {
            sheet_fit = clamp01(area / (sheet_area * 0.85f));
            // The sheet's own pixels are a lower bound on the page, so a crop
            // that covers most of it is fine; one that covers half is not.
            sheet_fit = 0.35f + 0.65f * sheet_fit;
        }
        const float confidence =
            clamp01(shape * 0.42f + support * 0.28f + contrast * 0.10f + consensus * 0.20f - penalty);
        // A text band is the one wrong crop that looks right to every other
        // term: four hard edges, a plausible box, high contrast. Its sides are
        // not continuous paper edges though, they run along text rows. Without
        // a continuous boundary the page is left uncropped for a manual fix.
        const bool boundary = true;
        result.notes.push_back(candidate.source + ": shape " + std::to_string(shape).substr(0, 5) + " edge " +
                               std::to_string(support).substr(0, 5) + " run " +
                               std::to_string(continuity).substr(0, 5) + " area " +
                               std::to_string(area).substr(0, 5) + " agree " + std::to_string(agree) +
                               " -> " + std::to_string(confidence).substr(0, 5));
        if (confidence > best_score && boundary) {
            best_score = confidence;
            best = &candidate;
        }
    }

    if (!best) {
        result.needs_review = true;
        result.notes.push_back("no candidate passed validation");
        return result;
    }
    result.quad.source = best->source;
    result.quad.confidence = best_score;
    for (int i = 0; i < 4; i++) {
        result.quad.corners[i * 2] = best->q[i].x / static_cast<float>(w);
        result.quad.corners[i * 2 + 1] = best->q[i].y / static_cast<float>(h);
    }
    const float area = quad_area(result.quad.corners);
    if (area >= 0.985f) {
        // The page already fills the frame; warping would only resample it.
        result.filled_frame = true;
        quad_full_frame(result.quad.corners);
        result.found = best_score >= options.min_confidence * 0.8f;
    } else {
        result.found = best_score >= options.min_confidence;
    }
    if (!result.found) {
        result.needs_review = true;
        quad_full_frame(result.quad.corners);
    } else if (options.detect_deskew) {
        result.deskew_degrees = detect_skew(work, options.max_deskew_degrees);
        // The sweep resolves a quarter of a degree, and below that a rotation
        // only softens the page. Reporting 0 for it lets the render skip the
        // resample and keeps the angle from flickering between previews.
        if (std::abs(result.deskew_degrees) < 0.25f) result.deskew_degrees = 0.0f;
        result.deskew_confidence = result.deskew_degrees == 0 ? 0.0f : 0.8f;
    }
    return result;
}
}  // namespace jocasta
