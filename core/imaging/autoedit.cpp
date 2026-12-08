#include "imaging/autoedit.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <future>
// fitLine and getPerspectiveTransform sit in imgproc for OpenCV 4 and moved to
// the geometry/calib3d modules in OpenCV 5, so pull in whichever exists.
#if __has_include(<opencv2/geometry.hpp>)
#include <opencv2/geometry.hpp>
#endif
#if __has_include(<opencv2/calib3d.hpp>)
#include <opencv2/calib3d.hpp>
#endif
#include <opencv2/imgproc.hpp>

#include "imaging/autopage.h"
#include "jobs/parallel.h"

namespace jocasta {
namespace {

cv::Mat view(const Bitmap& bitmap) {
    return cv::Mat(bitmap.height, bitmap.width, CV_8UC4, const_cast<uint8_t*>(bitmap.pixels.data()),
                   static_cast<size_t>(bitmap.stride));
}

Bitmap to_bitmap(const cv::Mat& mat) {
    Bitmap out;
    out.width = mat.cols;
    out.height = mat.rows;
    out.stride = mat.cols * 4;
    out.pixels.resize(static_cast<size_t>(out.stride) * static_cast<size_t>(out.height));
    if (mat.step[0] == static_cast<size_t>(out.stride)) {
        std::memcpy(out.pixels.data(), mat.data, out.pixels.size());
    } else {
        for (int y = 0; y < mat.rows; y++)
            std::memcpy(&out.pixels[static_cast<size_t>(y) * out.stride], mat.ptr<uint8_t>(y),
                        static_cast<size_t>(out.stride));
    }
    return out;
}

// A page side as a line through a point with a unit direction, from cv::fitLine.
struct SideLine {
    double px = 0, py = 0, dx = 1, dy = 0;
    double weight = 0;   // total length of the segments that voted for it
};

bool intersect(const SideLine& a, const SideLine& b, double& x, double& y) {
    const double det = a.dx * b.dy - a.dy * b.dx;
    if (std::abs(det) < 1e-6) return false;
    const double t = ((b.px - a.px) * b.dy - (b.py - a.py) * b.dx) / det;
    x = a.px + a.dx * t;
    y = a.py + a.dy * t;
    return true;
}

// Fits one line to a set of segments. cv::fitLine minimises the perpendicular
// distance, which is what a page side needs: a long side must not dominate
// just because its segments are longer.
SideLine fit_line(const std::vector<cv::Vec4i>& segments) {
    SideLine line;
    if (segments.empty()) return line;
    std::vector<cv::Point2f> points;
    points.reserve(segments.size() * 2);
    for (const cv::Vec4i& s : segments) {
        points.emplace_back(static_cast<float>(s[0]), static_cast<float>(s[1]));
        points.emplace_back(static_cast<float>(s[2]), static_cast<float>(s[3]));
        line.weight += std::hypot(s[2] - s[0], s[3] - s[1]);
    }
    cv::Vec4f fitted;
    cv::fitLine(points, fitted, cv::DIST_L2, 0, 0.01, 0.01);
    line.px = fitted[2];
    line.py = fitted[3];
    line.dx = fitted[0];
    line.dy = fitted[1];
    return line;
}

// The fallback page detector: Canny edges, Hough segments, then one line per
// page side. A page whose paper and desk have the same colour still has an
// edge, which is exactly the case the mask and hull generators miss. The four
// side lines intersect at sub-pixel corners. Returns false when the segments
// do not describe a page.
bool detect_by_lines(const Bitmap& work, float (&quad)[8], float& confidence) {
    cv::Mat gray;
    cv::cvtColor(view(work), gray, cv::COLOR_RGBA2GRAY);
    cv::GaussianBlur(gray, gray, cv::Size(5, 5), 0);
    // Canny's thresholds follow the image, because a fixed pair misses the low
    // contrast edge of white paper on a white desk. A quarter of the median
    // keeps noise out while still catching a faint border.
    cv::Scalar mean, deviation;
    cv::meanStdDev(gray, mean, deviation);
    const double high = std::max(24.0, mean[0] * 0.42);
    cv::Mat edges;
    cv::Canny(gray, edges, high * 0.4, high);
    const double min_len = 0.18 * std::min(gray.cols, gray.rows);
    std::vector<cv::Vec4i> segments;
    cv::HoughLinesP(edges, segments, 1, CV_PI / 180.0, 45, min_len, 12);
    if (segments.size() < 4) return false;

    // Two orientation families: a page side is either nearer horizontal or
    // nearer vertical, whatever the page rotation inside the frame.
    std::vector<cv::Vec4i> horizontal, vertical;
    for (const cv::Vec4i& s : segments) {
        const double ax = std::abs(s[2] - s[0]), ay = std::abs(s[3] - s[1]);
        if (ax >= ay) horizontal.push_back(s);
        else vertical.push_back(s);
    }
    if (horizontal.size() < 2 || vertical.size() < 2) return false;

    // Split each family into the two sides by their position along the normal.
    // Splitting by count would drop a third segment from one side into the
    // other whenever Hough finds an extra line, so the split sits halfway
    // between the outermost two.
    auto split_sides = [](std::vector<cv::Vec4i>& family, std::vector<cv::Vec4i>& first,
                          std::vector<cv::Vec4i>& second) {
        auto offset = [](const cv::Vec4i& s) {
            const double ax = std::abs(s[2] - s[0]), ay = std::abs(s[3] - s[1]);
            return ax >= ay ? (s[1] + s[3]) * 0.5 : (s[0] + s[2]) * 0.5;
        };
        double low = 1e18, high = -1e18;
        for (const cv::Vec4i& s : family) {
            low = std::min(low, offset(s));
            high = std::max(high, offset(s));
        }
        const double split = (low + high) * 0.5;
        for (const cv::Vec4i& s : family) (offset(s) <= split ? first : second).push_back(s);
    };
    std::vector<cv::Vec4i> top, bottom, left, right;
    split_sides(horizontal, top, bottom);
    split_sides(vertical, left, right);

    const SideLine lines[4] = {fit_line(top), fit_line(right), fit_line(bottom), fit_line(left)};
    // Adjacent sides must meet at a real corner: parallel lines mean the
    // segments belong to text rows or a table, not a page. Corners are emitted
    // top-left first, the order every other quad in the app uses.
    double xs[4], ys[4];
    for (int i = 0; i < 4; i++) {
        if (!intersect(lines[(i + 3) % 4], lines[i], xs[i], ys[i])) return false;
    }
    const double w = work.width, h = work.height;
    float corners[8];
    for (int i = 0; i < 4; i++) {
        if (!std::isfinite(xs[i]) || !std::isfinite(ys[i])) return false;
        corners[i * 2] = static_cast<float>(xs[i] / w);
        corners[i * 2 + 1] = static_cast<float>(ys[i] / h);
    }
    if (!quad_is_valid(corners, 0.12f)) return false;
    if (quad_area(corners) > 0.995f) return false;
    std::copy(corners, corners + 8, quad);
    // Confidence is the share of each page side the segments cover. A table
    // inside a page leaves whole sides unaccounted for and stays below the
    // gate; a page whose four sides are found scores near 1.
    double coverage = 0;
    for (int i = 0; i < 4; i++) {
        const int j = (i + 1) % 4;
        const double side = std::hypot(xs[j] - xs[i], ys[j] - ys[i]);
        if (side < 8) return false;
        const double seen = lines[i].weight / side;
        if (seen < 0.2) return false;
        coverage += std::min(1.0, seen);
    }
    confidence = static_cast<float>(coverage / 4.0);
    return true;
}

}  // namespace

Result<Bitmap> warp_page(const Bitmap& source, const float (&quad)[8], float deskew_deg, std::stop_token stop) {
    if (source.empty()) return Status::error(Error::invalid_argument, "nothing to warp");
    if (auto st = validate_quad(source, quad); !st) return st;
    if (!std::isfinite(deskew_deg) || std::abs(deskew_deg) > 45.0f)
        return Status::error(Error::invalid_argument, "the deskew angle is out of range");
    if (stop.stop_requested()) return Status::error(Error::cancelled, "the edit was cancelled");
    const int w = source.width, h = source.height;
    const double q[4][2] = {{quad[0] * w, quad[1] * h}, {quad[2] * w, quad[3] * h},
                            {quad[4] * w, quad[5] * h}, {quad[6] * w, quad[7] * h}};
    auto side = [](const double p[2], const double r[2]) { return std::hypot(p[0] - r[0], p[1] - r[1]); };
    const int nw = std::max(8, static_cast<int>(std::lround((side(q[0], q[1]) + side(q[3], q[2])) * 0.5)));
    const int nh = std::max(8, static_cast<int>(std::lround((side(q[0], q[3]) + side(q[1], q[2])) * 0.5)));
    // The page quad lands on a rectangle of the same average side lengths as
    // warp_quad used, so a stored quad keeps its framing.
    const cv::Point2f src[4] = {{static_cast<float>(q[0][0]), static_cast<float>(q[0][1])},
                                {static_cast<float>(q[1][0]), static_cast<float>(q[1][1])},
                                {static_cast<float>(q[3][0]), static_cast<float>(q[3][1])},
                                {static_cast<float>(q[2][0]), static_cast<float>(q[2][1])}};
    const cv::Point2f dst[4] = {{0.0f, 0.0f}, {static_cast<float>(nw), 0.0f}, {0.0f, static_cast<float>(nh)},
                                {static_cast<float>(nw), static_cast<float>(nh)}};
    cv::Mat transform = cv::getPerspectiveTransform(dst, src);
    // warp_quad samples at destination pixel centres while warpPerspective
    // samples at integer coordinates, so every composed transform ends with a
    // half-pixel destination shift.
    cv::Mat half = cv::Mat::eye(3, 3, CV_64F);
    half.at<double>(0, 2) = 0.5;
    half.at<double>(1, 2) = 0.5;
    int out_w = nw, out_h = nh;
    if (std::abs(deskew_deg) >= 0.01f) {
        // The fine rotation composes with the warp instead of resampling the
        // warped page again. The signs and half-pixel offsets match
        // rotate_fine exactly.
        const double rad = static_cast<double>(deskew_deg) * 3.14159265358979323846 / 180.0;
        const double cs = std::cos(rad), sn = std::sin(rad);
        // A rotating canvas has to grow to hold the page, and the worst-case
        // growth is the page's bounding box. Cropping to the largest upright
        // rectangle inside the rotated page instead keeps the desk out of the
        // four corners: the growth would otherwise show up as dark triangles
        // once the border is replicated.
        const double a = std::abs(rad), sin_a = std::sin(a), cos_a = std::cos(a);
        const double long_side = std::max(nw, nh), short_side = std::min(nw, nh);
        const bool wide = nw >= nh;
        double crop_w = nw, crop_h = nh;
        if (short_side <= 2.0 * sin_a * cos_a * long_side) {
            const double half = 0.5 * short_side;
            crop_w = wide ? half / sin_a : half / cos_a;
            crop_h = wide ? half / cos_a : half / sin_a;
        } else {
            const double cos_2a = cos_a * cos_a - sin_a * sin_a;
            crop_w = (nw * cos_a - nh * sin_a) / cos_2a;
            crop_h = (nh * cos_a - nw * sin_a) / cos_2a;
        }
        out_w = std::max(1, static_cast<int>(std::lround(crop_w)));
        out_h = std::max(1, static_cast<int>(std::lround(crop_h)));
        cv::Mat rotate = cv::Mat::eye(3, 3, CV_64F);
        rotate.at<double>(0, 0) = cs;
        rotate.at<double>(0, 1) = sn;
        rotate.at<double>(0, 2) = cs * (0.5 - out_w / 2.0) + sn * (0.5 - out_h / 2.0) + nw / 2.0;
        rotate.at<double>(1, 0) = -sn;
        rotate.at<double>(1, 1) = cs;
        rotate.at<double>(1, 2) = -sn * (0.5 - out_w / 2.0) + cs * (0.5 - out_h / 2.0) + nh / 2.0;
        transform = transform * rotate;
    } else {
        transform = transform * half;
    }
    cv::Mat warped;
    // `transform` samples destination -> source, so warpPerspective must not
    // invert it again.
    cv::warpPerspective(view(source), warped, transform, cv::Size(out_w, out_h),
                        cv::INTER_LINEAR | cv::WARP_INVERSE_MAP, cv::BORDER_REPLICATE);
    return to_bitmap(warped);
}

PageAnalysis analyze(const Bitmap& proxy, const AnalyzeOptions& options) {
    PageAnalysis result;
    if (proxy.empty()) {
        result.needs_review = true;
        return result;
    }
    // Both stages work on the same fixed 640 px copy: detection normalizes the
    // quad, so it needs no more, and the gain map is a smooth field. Sharing
    // the copy also means the proxy is downscaled once instead of twice.
    const int work_side = options.work_side;
    Bitmap work = proxy;
    if (work_side > 0 && std::max(work.width, work.height) > work_side) {
        const float scale = static_cast<float>(work_side) /
                            static_cast<float>(std::max(work.width, work.height));
        work = resize_rgba(work, std::max(32, static_cast<int>(std::lround(work.width * scale))),
                           std::max(32, static_cast<int>(std::lround(work.height * scale))));
    }
    AutoPageOptions page;
    page.work_side = work_side;
    page.min_confidence = options.min_confidence;
    page.max_deskew_degrees = options.max_skew_deg;
    // Geometry and illumination are independent, but each already fans out
    // across the pool, so running them one after the other is faster than
    // halving the threads of both.
    const AutoPageResult detected = detect_page(work, page);
    std::copy(detected.quad.corners, detected.quad.corners + 8, result.quad);
    result.confidence = detected.quad.confidence;
    result.found = detected.found;
    result.needs_review = detected.needs_review || !detected.found;
    result.skew_deg = detected.deskew_degrees;
    // A page that already fills the frame has no geometry to apply: the quad
    // stays at the full frame and the warp becomes a no-op.
    if (detected.filled_frame) {
        quad_full_frame(result.quad);
        result.found = false;
    }
    // The mask and hull generators both need a colour difference between paper
    // and desk. White-on-white has none, so when they fail the sides come from
    // the edge segments instead.
    if (!result.found) {
        float line_quad[8], line_confidence = 0;
        if (detect_by_lines(work, line_quad, line_confidence) &&
            line_confidence >= options.min_confidence) {
            std::copy(line_quad, line_quad + 8, result.quad);
            result.confidence = line_confidence;
            result.found = true;
            result.needs_review = false;
        }
    }
    // The gain map has to share the rendered page's frame. Estimating it on the
    // camera frame stretches the desk border into the page, which shows up as a
    // halo along the page edge, so the working copy is warped with the same
    // geometry first. It is a 640 px copy, so this is a couple of milliseconds.
    Bitmap page_view = work;
    if (result.found && !result.needs_review) {
        if (auto warped = warp_page(work, result.quad, 0.0f)) page_view = std::move(*warped);
    }
    ShadowOptions shadow;
    shadow.work_side = work_side;
    result.bg = shadow_gain_map(page_view, shadow);
    return result;
}

Result<Bitmap> render(const Bitmap& full, const ImageOps& ops, const PageAnalysis& analysis,
                      std::stop_token stop) {
    ImageOps applied = ops;
    if (analysis.found && !analysis.needs_review) {
        // The analysis owns the geometry when the caller stored none.
        if (!applied.has_quad()) std::copy(analysis.quad, analysis.quad + 8, applied.quad);
        if (applied.deskew_degrees == 0.0f) applied.deskew_degrees = analysis.skew_deg;
    }
    Bitmap page = full;
    if (auto st = process_image(page, applied, stop, &analysis.bg); !st) return st;
    return page;
}

}  // namespace jocasta
