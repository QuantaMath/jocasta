#include "imaging/autoedit.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <opencv2/imgproc.hpp>

#include "imaging/autopage.h"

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
        out_w = std::max(1, static_cast<int>(std::lround(std::abs(nw * cs) + std::abs(nh * sn))));
        out_h = std::max(1, static_cast<int>(std::lround(std::abs(nw * sn) + std::abs(nh * cs))));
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
    Bitmap work = proxy;
    if (options.proxy_side > 0 && std::max(work.width, work.height) > options.proxy_side) {
        const float scale = static_cast<float>(options.proxy_side) /
                            static_cast<float>(std::max(work.width, work.height));
        work = resize_rgba(work, std::max(32, static_cast<int>(std::lround(work.width * scale))),
                           std::max(32, static_cast<int>(std::lround(work.height * scale))));
    }
    AutoPageOptions page;
    page.work_side = std::max(64, std::max(work.width, work.height));
    page.min_confidence = options.min_confidence;
    page.max_deskew_degrees = options.max_skew_deg;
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
    // The gain map is estimated once, here, at a fixed working size. Its
    // normalized coordinates make it valid for the full-resolution render.
    ShadowOptions shadow;
    shadow.work_side = options.shadow_side;
    result.bg = shadow_gain_map(work, shadow);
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
