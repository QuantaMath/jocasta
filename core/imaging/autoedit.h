// CamScanner-style page cleanup as two pure steps: analyze a small proxy once,
// then render the full-resolution page once from that analysis. Preview, batch
// and undo all call render, so a page never depends on how it was displayed.
#pragma once

#include <stop_token>

#include "imaging/shadow.h"
#include "imaging/process.h"

namespace jocasta {

// Everything the full-resolution render needs that is expensive to compute.
struct PageAnalysis {
    float quad[8] = {0, 0, 1, 0, 1, 1, 0, 1};
    float confidence = 0.0f;      // 0..1; below the option gate the page is left uncropped
    float skew_deg = 0.0f;        // residual text angle, positive clockwise
    bool needs_review = false;    // detected, but not well enough to crop unattended
    ShadowGainMap bg;             // illumination estimate from the proxy
    bool found = false;           // a page quad passed the confidence gate
};

struct AnalyzeOptions {
    int proxy_side = 900;          // nothing larger is looked at
    int shadow_side = 1024;        // fixed, so preview and full agree
    float min_confidence = 0.45f;  // below this, no crop
    float max_skew_deg = 15.0f;
};

// Detects the page and estimates the illumination. `proxy` should already be
// about `proxy_side` pixels on its long side; a larger one is downscaled here.
PageAnalysis analyze(const Bitmap& proxy, const AnalyzeOptions& options = {});

// Renders `full` through the recipe. `analysis` may come from a proxy of the
// same image: its gain map is resolution independent, and its geometry is in
// normalized coordinates, so no measurement runs again at full size.
Result<Bitmap> render(const Bitmap& full, const ImageOps& ops, const PageAnalysis& analysis,
                      std::stop_token stop = {});

// One page warp: the quad and the residual rotation composed into a single
// homography, so the page is resampled exactly once. The output rectangle is
// the quad's average side lengths; the fine rotation grows the canvas by its
// bounding box and replicates the border, matching rotate_fine.
Result<Bitmap> warp_page(const Bitmap& source, const float (&quad)[8], float deskew_deg,
                         std::stop_token stop = {});

}  // namespace jocasta
