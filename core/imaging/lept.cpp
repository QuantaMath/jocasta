#include "imaging/lept.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <leptonica/allheaders.h>

namespace jocasta::lept {
namespace {

// Wraps an 8-bit single-channel Mat in a PIX without a copy. PIX rows are
// 32-bit aligned, so a Mat whose step differs from the word-padded width still
// copies per row; a Mats from our pipeline always match.
struct PixHolder {
    PIX* pix = nullptr;
    ~PixHolder() { if (pix) pixDestroy(&pix); }
};

PIX* to_pix(const cv::Mat& gray) {
    if (gray.empty() || gray.type() != CV_8UC1) return nullptr;
    PIX* pix = pixCreate(gray.cols, gray.rows, 8);
    if (!pix) return nullptr;
    const size_t words = static_cast<size_t>(pixGetWpl(pix));
    uint32_t* data = pixGetData(pix);
    for (int y = 0; y < gray.rows; y++) {
        const uint8_t* src = gray.ptr<uint8_t>(y);
        std::memcpy(data + static_cast<size_t>(y) * words, src, static_cast<size_t>(gray.cols));
    }
    return pix;
}

void from_pix(PIX* pix, cv::Mat& gray) {
    const int w = pixGetWidth(pix), h = pixGetHeight(pix);
    gray.create(h, w, CV_8UC1);
    // The thresholded result is bilevel; expand to 0/255 so the caller keeps
    // the 8-bit contract.
    PixHolder eight;
    PIX* source = pix;
    if (pixGetDepth(pix) != 8) {
        eight.pix = pixConvertTo8(pix, 0);
        if (!eight.pix) return;
        source = eight.pix;
    }
    const size_t words = static_cast<size_t>(pixGetWpl(source));
    const uint32_t* data = pixGetData(source);
    for (int y = 0; y < h; y++)
        std::memcpy(gray.ptr<uint8_t>(y), data + static_cast<size_t>(y) * words, static_cast<size_t>(w));
}

}  // namespace

float find_skew(const cv::Mat& gray, float max_degrees, float* confidence) {
    if (confidence) *confidence = 0.0f;
    PixHolder holder;
    holder.pix = to_pix(gray);
    if (!holder.pix) return 0.0f;
    PixHolder binary;
    binary.pix = pixThresholdToBinary(holder.pix, 128);
    if (!binary.pix) return 0.0f;
    l_float32 angle = 0.0f, conf = 0.0f;
    // A hard failure means "no text", which is a zero, not an error.
    if (pixFindSkew(binary.pix, &angle, &conf) != 0) return 0.0f;
    float result = angle;
    // pixFindSkew reads the angle counter-clockwise and saturates at about 5
    // degrees, reporting 0 confidence once it does. Inside the saturated range
    // it is the finer and cheaper measurement, so only a saturated or rejected
    // page pays for the sweep.
    if (conf <= 0.01f || std::abs(angle) >= max_degrees - 0.5f) {
        l_float32 swept = 0.0f, swept_conf = 0.0f;
        const l_float32 range = std::max(5.0f, max_degrees);
        if (pixFindSkewSweepAndSearch(binary.pix, &swept, &swept_conf, 2, 1, range, 0.1f, 0.3f) == 0 &&
            std::abs(swept) <= max_degrees) {
            angle = swept;
            conf = swept_conf;
            result = angle;
        } else {
            return 0.0f;
        }
    }
    if (confidence) *confidence = conf;
    // pixDeskew rotates by -angle in counter-clockwise radians, so the angle
    // itself is already the clockwise straightening rotation rotate_fine takes.
    return result;
}

bool binarize(cv::Mat& gray, int window, float k) {
    if (gray.empty() || gray.type() != CV_8UC1) return false;
    PixHolder source;
    source.pix = to_pix(gray);
    if (!source.pix) return false;
    // The illumination field is what Sauvola needs removed first: a phone
    // shadow otherwise reads as ink at the page edge.
    PixHolder flat;
    flat.pix = pixBackgroundNormSimple(source.pix, nullptr, nullptr);
    PIX* input = flat.pix ? flat.pix : source.pix;

    int whsize = window > 0 ? window / 2 : std::clamp(std::min(gray.cols, gray.rows) / 32, 7, 60);
    PixHolder threshold, out;
    bool ok = pixSauvolaBinarize(input, whsize, k, 1, nullptr, nullptr, &threshold.pix, &out.pix) == 0 &&
              out.pix != nullptr;
    if (!ok) {
        // Sauvola refuses a page with almost no dynamic range; Otsu still
        // returns something usable there.
        PixHolder otsu;
        ok = pixOtsuAdaptiveThreshold(input, std::max(16, gray.cols / 8), std::max(16, gray.rows / 8), 0, 0,
                                      0.1f, nullptr, &otsu.pix) == 0 &&
             otsu.pix != nullptr;
        if (!ok) return false;
        out.pix = otsu.pix;
        otsu.pix = nullptr;
    }
    from_pix(out.pix, gray);
    return true;
}

}  // namespace jocasta::lept
