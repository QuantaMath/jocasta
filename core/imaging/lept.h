// Leptonica behind one narrow door: text skew and adaptive B&W. Every
// cv::Mat here is 8-bit single channel. Nothing else in the app sees a PIX.
#pragma once

#include <opencv2/core.hpp>

namespace jocasta::lept {

// Text skew in degrees, positive clockwise, from pixFindSkew. Returns 0 when
// the page has too little text to tell. `confidence` may be null.
// The result is the rotation that straightens the page, which is what
// rotate_fine and the composed warp take. pixFindSkew alone saturates near
// +/-5 degrees, so anything wider goes through its sweep-and-search variant.
float find_skew(const cv::Mat& gray, float max_degrees = 15.0f, float* confidence = nullptr);

// Background normalisation then Sauvola, both from Leptonica. Writes 0 or 255
// into `gray`. `window` <= 0 picks a size from the page. Falls back to an
// adaptive Otsu when Sauvola rejects the image. Returns false when nothing
// changed, so the caller can keep its own threshold.
bool binarize(cv::Mat& gray, int window = 0, float k = 0.34f);

}  // namespace jocasta::lept
