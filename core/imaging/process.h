// Page preparation for the scan-to-PDF wizard: rotate, region selection,
// autocrop, shadow removal, enhance and crop on an RGBA bitmap. Pure image
// math, no MuPDF.
#pragma once

#include <stop_token>

#include "imaging/shadow.h"
#include "render/engine.h"

namespace jocasta {

struct ImageOps {
    int rotation = 0;            // clockwise: 0, 90, 180, 270
    bool autocrop = false;       // trim the uniform border
    bool enhance = false;        // auto-levels and a little contrast
    bool clear_shadow = false;   // flatten uneven lighting (phone photos)
    float strength = 0.6f;       // 0..1 for enhance and clear_shadow
    float enhance_strength = 0.0f;  // 0 uses `strength`, so old callers keep their look
    float brightness = 0.0f;        // -1..1 added to every channel; 0 leaves it alone
    // Four corners of a photographed page, normalized and clockwise from the
    // top left. Warped onto a straight rectangle before anything else so the
    // paper fills the frame; all zero means off.
    float quad[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    // One sub-document inside a scan that holds several. Normalized, in the
    // rotated frame; empty means the whole image.
    float region_x0 = 0.0f, region_y0 = 0.0f, region_x1 = 0.0f, region_y1 = 0.0f;
    // Normalized crop inside the region; an empty rect means none.
    float crop_x0 = 0.0f, crop_y0 = 0.0f, crop_x1 = 0.0f, crop_y1 = 0.0f;
    // Residual rotation after the corners, in degrees clockwise, -15..15. Used
    // by auto page to finish straightening text the corners cannot see.
    float deskew_degrees = 0.0f;
    // Final conversion, applied after the crop. `color` leaves the page alone.
    OutputMode output_mode = OutputMode::color;

    // Tone and detail tools. Each is neutral at its default, so an old caller
    // that leaves them alone renders exactly what it did before.
    float contrast = 0.0f;       // -1..1 around mid-grey; 0 leaves it alone
    float gamma = 1.0f;          // 0.2..5; >1 brightens midtones
    float sharpen = 0.0f;        // 0..1 unsharp amount for text
    float denoise = 0.0f;        // 0..1 edge-preserving smoothing
    float show_through = 0.0f;   // 0..1 suppression of ink from the reverse side
    bool auto_white_balance = false;  // neutralise a colour cast
    // -1..1 per channel on top of the auto pass, for a manual colour correction.
    float white_balance_r = 0.0f, white_balance_g = 0.0f, white_balance_b = 0.0f;
    bool flip_horizontal = false;
    bool flip_vertical = false;
    // Redaction boxes, normalized in the output frame (after the crop). Each is
    // filled with white last, so no later tone pass can lift the cover.
    int redact_count = 0;
    float redact[16][4] = {};

    bool has_region() const { return region_x1 > region_x0 && region_y1 > region_y0; }
    bool has_crop() const { return crop_x1 > crop_x0 && crop_y1 > crop_y0; }
    // True when any field is set, even if the rect is inverted: an inverted
    // rect is a caller error, not "no crop".
    bool crop_touched() const {
        return crop_x0 != 0.0f || crop_y0 != 0.0f || crop_x1 != 0.0f || crop_y1 != 0.0f;
    }
    bool region_touched() const {
        return region_x0 != 0.0f || region_y0 != 0.0f || region_x1 != 0.0f || region_y1 != 0.0f;
    }
    bool has_quad() const {
        for (float v : quad)
            if (v != 0.0f) return true;
        return false;
    }
};

// Applies the enabled steps in a fixed order: rotate, flip, quad, deskew,
// region, autocrop, clear_shadow, enhance, white balance, denoise,
// show-through, brightness, contrast, gamma, sharpen, crop, output mode,
// redact. Returns an error only when the result would be empty. The optional
// stop token is checked between stages and inside the wide passes, so a batch
// cancels within one stage.
//
// `cached_bg` is the illumination estimate from an earlier `analyze()` of the
// same image. It is resolution independent, so passing it keeps a preview and
// a full render on one gain field and skips the estimate. A `nullptr` or empty
// map estimates one here.
Status process_image(Bitmap& bitmap, const ImageOps& ops, std::stop_token stop = {},
                     const ShadowGainMap* cached_bg = nullptr);

// Named starting points for the editor. Each returns `base` with its cleaning
// and tone tools replaced; geometry (rotation, corners, crop) is kept.
enum class EditPreset { none, document, receipt, whiteboard, book, id_card, photo };
ImageOps edit_preset_ops(const ImageOps& base, EditPreset preset);

// Fills each normalized rectangle with opaque white. Rectangles outside the
// frame are clipped; an inverted or non-finite one is rejected before any
// pixel changes.
Status apply_redactions(Bitmap& bitmap, const float (*rects)[4], int count);

// Warps the quadrilateral (four normalized corners, clockwise from the top
// left) onto a straight rectangle of the same average side lengths. Rejects
// degenerate and self-intersecting corners without touching the bitmap, and
// keeps alpha.
Status warp_quad(Bitmap& bitmap, const float (&quad)[8]);

// Checks the normalized corners without mutating anything: finite, non-zero
// area, and no crossed edges. Shared by warp_quad, process_image and the
// facade so every entry point rejects the same quads.
Status validate_quad(const Bitmap& bitmap, const float (&quad)[8]);

// Keeps the normalized rectangle and drops the rest.
Status crop_region(Bitmap& bitmap, float x0, float y0, float x1, float y1);

// Rotates in place by a multiple of 90 degrees clockwise.
Status rotate_image(Bitmap& bitmap, int degrees);

// Rotates by an arbitrary small angle (clockwise, degrees) and grows the
// canvas by the rotated bounding box; uncovered corners take the nearest
// border colour. Used for deskew.
Status rotate_fine(Bitmap& bitmap, float degrees);

// Mirrors the pixels in place. Both flags can be set at once.
void flip_image(Bitmap& bitmap, bool horizontal, bool vertical);

}  // namespace jocasta
