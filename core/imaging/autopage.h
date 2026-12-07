// Auto page: find the paper quadrilateral in a photo and the residual text
// angle. Detection runs on a downscaled working copy and returns normalized
// corners, so the result applies unchanged at full resolution. Pure image math.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "render/engine.h"

namespace jocasta {

// Corners clockwise from the top left, normalized in the image frame.
struct PageQuad {
    float corners[8] = {0, 0, 1, 0, 1, 1, 0, 1};
    float confidence = 0.0f;     // 0..1; below the threshold the caller declines
    std::string source;          // which generator produced it, for the report
};

struct AutoPageOptions {
    int work_side = 1000;            // detection resolution (long side)
    float min_confidence = 0.45f;    // below this, leave the geometry alone
    float min_area = 0.15f;          // a page smaller than this is not a page
    bool detect_deskew = true;
    float max_deskew_degrees = 15.0f;
};

struct AutoPageResult {
    bool found = false;              // a page was detected with enough confidence
    bool needs_review = false;       // something was found but it is doubtful
    PageQuad quad;
    float deskew_degrees = 0.0f;     // residual rotation to apply after the warp
    float deskew_confidence = 0.0f;
    bool filled_frame = false;       // the page already fills the frame: warp is a no-op
    // Diagnostics, one line per candidate generator. Surfaced in the CLI report.
    std::vector<std::string> notes;
};

// Detects the page. Never throws and never returns a self-intersecting quad:
// doubtful results set `needs_review` and leave the geometry at full frame.
AutoPageResult detect_page(const Bitmap& bitmap, const AutoPageOptions& options = {});

// Residual text angle in degrees, positive clockwise. 0 when the evidence is
// weak (a blank page, a page with no text, or a rotation beyond the limit).
float detect_skew(const Bitmap& bitmap, float max_degrees = 15.0f);

// True when the four corners form a convex, non-crossed quadrilateral. Shared
// by detection, the facade and the renderer.
bool quad_is_valid(const float (&corners)[8], float min_area = 1e-3f);

// Fills `out` with a quad that covers the whole frame.
void quad_full_frame(float (&out)[8]);

// Area of the quad as a fraction of the unit square (0..1).
float quad_area(const float (&corners)[8]);

// Intersection-over-union of two quads, for tests and the report.
float quad_iou(const float (&a)[8], const float (&b)[8]);

}  // namespace jocasta
