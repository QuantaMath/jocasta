// Image editor: straighten a photographed page, crop, auto-crop, shadow
// removal, enhance, brightness and the output mode. Saving applies the edit in
// place: the original stays on disk and the document points at the render.
#include "ui.h"

#include <math.h>

static float edit_min(float a, float b) { return a < b ? a : b; }
static float edit_max(float a, float b) { return a > b ? a : b; }
static float edit_clamp(float v, float lo, float hi) { return edit_min(edit_max(v, lo), hi); }

// The corners live as eight floats; all zero means the straighten is off.
static void edit_quad_zero(jn_image_ops *ops) {
    ops->quad_x0 = ops->quad_y0 = ops->quad_x1 = ops->quad_y1 = 0;
    ops->quad_x2 = ops->quad_y2 = ops->quad_x3 = ops->quad_y3 = 0;
}

// The full frame, clockwise from the top left.
static void edit_quad_full(float *quad) {
    quad[0] = 0; quad[1] = 0;
    quad[2] = 1; quad[3] = 0;
    quad[4] = 1; quad[5] = 1;
    quad[6] = 0; quad[7] = 1;
}

static void edit_quad_apply(jn_image_ops *ops, const float *quad) {
    ops->quad_x0 = quad[0]; ops->quad_y0 = quad[1];
    ops->quad_x1 = quad[2]; ops->quad_y1 = quad[3];
    ops->quad_x2 = quad[4]; ops->quad_y2 = quad[5];
    ops->quad_x3 = quad[6]; ops->quad_y3 = quad[7];
}

static void edit_release_texture(app *a) {
    if (a->edit_image_tex) {
        if (a->ndoomed < (int)(sizeof a->doomed / sizeof a->doomed[0])) a->doomed[a->ndoomed++] = a->edit_image_tex;
        a->edit_image_tex = 0;
    }
    a->edit_image_w = a->edit_image_h = 0;
}

static void edit_release_src(app *a) {
    if (a->edit_image_src_tex) {
        if (a->ndoomed < (int)(sizeof a->doomed / sizeof a->doomed[0])) a->doomed[a->ndoomed++] = a->edit_image_src_tex;
        a->edit_image_src_tex = 0;
    }
    a->edit_image_src_w = a->edit_image_src_h = 0;
}

void dialog_open_image_edit(app *a, jn_id id) {
    a->dlg_edit_image = false;
    jn_doc doc;
    if (jn_get_doc(a->lib, id, &doc).code != JN_OK) return;
    if (strncmp(doc.mime, "image/", 6) != 0) {
        app_notify(a, T("Only images can be edited"), CUI_TONE_WARNING);
        return;
    }
    if (jn_doc_path(a->lib, id, a->edit_image_path, sizeof a->edit_image_path).code != JN_OK) {
        app_notify(a, T("The stored image is missing"), CUI_TONE_DANGER);
        return;
    }
    edit_release_texture(a);
    edit_release_src(a);
    a->edit_image_id = id;
    memset(&a->edit_image_ops, 0, sizeof a->edit_image_ops);
    a->edit_image_ops.strength = 0.6f;
    a->edit_image_ops.enhance_strength = 0.6f;
    // Auto starts on, so the first preview shows the cleaned page instead of
    // the raw photo; the switches stay live once Auto is turned off.
    a->edit_image_ops.clear_shadow = true;
    a->edit_image_ops.enhance = true;
    a->edit_image_dirty = true;
    a->edit_image_src_dirty = true;
    a->edit_image_failed = false;
    a->edit_image_mode = 0;
    a->edit_image_rect = (cui_rect){0};
    edit_quad_full(a->edit_image_quad);
    a->edit_image_warp = false;
    a->edit_image_corner = -1;
    a->edit_image_auto = true;
    a->edit_image_preview_gen = 0;
    a->edit_image_async_gen = 0;
    a->dlg_edit_image = true;
}

// Decodes the page once and keeps the corners usable: the crop and straighten
// views both draw this untouched image so their handles map straight onto the
// normalized fields. The cleaned preview is a second, smaller texture.
static bool edit_ensure_src(cui_ctx *ui, app *a) {
    if (!a->edit_image_src_dirty && (a->edit_image_src_tex || a->edit_image_failed)) return a->edit_image_src_tex != 0;
    jn_scan_page page;
    memset(&page, 0, sizeof page);
    snprintf(page.path, sizeof page.path, "%s", a->edit_image_path);
    page.ops.rotation = a->edit_image_ops.rotation;
    // Crop handles sit on the frame the core crops, and the core autocrops
    // then crops, so the crop view needs the same steps. The corner view needs
    // the plain page.
    if (a->edit_image_mode == 1) {
        page.ops.autocrop = a->edit_image_ops.autocrop;
        if (a->edit_image_warp) edit_quad_apply(&page.ops, a->edit_image_quad);
    }
    jn_bitmap bitmap = {0};
    if (a->edit_image_src_dirty) {
        // The page or the frame changed: the in-flight result (if any) is for
        // the old frame. Starting a new request supersedes it by key.
        a->edit_image_async_gen = 0;
        if (jn_edit_preview(a->lib, &page, 1400, &a->edit_image_async_gen).code != JN_OK) {
            a->edit_image_failed = true;
            return false;
        }
        return false;
    }
    if (!a->edit_image_async_gen) return false;
    {
        jn_status poll = jn_edit_preview_poll(a->lib, a->edit_image_async_gen, &bitmap);
        if (poll.code == JN_PENDING) return false;   /* keep drawing the last texture */
        a->edit_image_async_gen = 0;
        if (poll.code != JN_OK) {
            a->edit_image_failed = true;
            app_status(a, poll.msg);
            return false;
        }
    }
    edit_release_src(a);
    a->edit_image_src_dirty = false;
    a->edit_image_src_tex = cui_image_create(ui, bitmap.width, bitmap.height, bitmap.pixels);
    a->edit_image_src_w = bitmap.width;
    a->edit_image_src_h = bitmap.height;
    if (!a->edit_image_src_tex) a->edit_image_failed = true;
    return a->edit_image_src_tex != 0;
}

// Returns true when the texture changed, so the caller can ask for the frame
// that shows it.
static bool edit_ensure_preview(cui_ctx *ui, app *a) {
    if (!a->edit_image_dirty && (a->edit_image_tex || a->edit_image_failed)) return false;
    // Crop and straighten draw the source texture, so the cleaned preview is
    // only worth building once it can be seen.
    if (a->edit_image_mode != 0) return false;
    // A drag rewrites the ops every frame; a smaller preview keeps up with it.
    const int side = cui_mouse_down(ui, CUI_MOUSE_LEFT) ? 480 : 1200;
    jn_scan_page page;
    memset(&page, 0, sizeof page);
    snprintf(page.path, sizeof page.path, "%s", a->edit_image_path);
    page.ops = a->edit_image_ops;
    // The corners stay off until Straighten is used; crop mode draws on the
    // untouched page, so the crop shows up here.
    if (a->edit_image_warp) edit_quad_apply(&page.ops, a->edit_image_quad);
    else edit_quad_zero(&page.ops);
    jn_bitmap bitmap = {0};
    if (a->edit_image_dirty) {
        // New ops: supersede whatever was in flight. The UI thread returns at
        // once; the next frame collects the result.
        a->edit_image_preview_gen = 0;
        if (jn_edit_preview(a->lib, &page, side, &a->edit_image_preview_gen).code != JN_OK) {
            a->edit_image_failed = true;
            return true;
        }
        return false;
    }
    if (!a->edit_image_preview_gen) return false;
    {
        jn_status poll = jn_edit_preview_poll(a->lib, a->edit_image_preview_gen, &bitmap);
        if (poll.code == JN_PENDING) return false;   /* the previous texture keeps showing */
        a->edit_image_preview_gen = 0;
        a->edit_image_dirty = false;
        if (poll.code != JN_OK) {
            a->edit_image_failed = true;
            app_status(a, poll.msg);
            return true;
        }
    }
    edit_release_texture(a);
    a->edit_image_tex = cui_image_create(ui, bitmap.width, bitmap.height, bitmap.pixels);
    a->edit_image_w = bitmap.width;
    a->edit_image_h = bitmap.height;
    a->edit_image_failed = a->edit_image_tex == 0;
    return true;
}

static void edit_reset(app *a) {
    memset(&a->edit_image_ops, 0, sizeof a->edit_image_ops);
    a->edit_image_ops.strength = 0.6f;
    a->edit_image_ops.enhance_strength = 0.6f;
    a->edit_image_ops.clear_shadow = true;
    a->edit_image_ops.enhance = true;
    a->edit_image_rect = (cui_rect){0};
    edit_quad_full(a->edit_image_quad);
    a->edit_image_warp = false;
    a->edit_image_auto = true;
    a->edit_image_dirty = true;
    // Reset drops the rotation, so the untouched page has to be decoded again.
    a->edit_image_src_dirty = true;
}

// A rotation turns the frame, so a crop drawn in the old frame no longer maps;
// the page corners go back to the full frame for the same reason.
static void edit_rotate(app *a, int degrees) {
    a->edit_image_ops.rotation = (a->edit_image_ops.rotation + degrees) % 360;
    a->edit_image_ops.crop_x0 = a->edit_image_ops.crop_y0 = 0;
    a->edit_image_ops.crop_x1 = a->edit_image_ops.crop_y1 = 0;
    a->edit_image_rect = (cui_rect){0};
    edit_quad_full(a->edit_image_quad);
    a->edit_image_warp = false;
    a->edit_image_dirty = true;
    a->edit_image_src_dirty = true;
}

/* --- the straighten view: four corner handles over the untouched page ----- */

static cui_rect edit_page_rect(cui_rect r, int iw, int ih) {
    float z = edit_min((r.w - 24) / (float)iw, (r.h - 24) / (float)ih);
    if (!(z > 0)) z = 0.01f;
    return (cui_rect){r.x + (r.w - iw * z) * 0.5f, r.y + (r.h - ih * z) * 0.5f, iw * z, ih * z};
}

static int edit_corner_hit(cui_rect r, int iw, int ih, const float *quad, float mx, float my) {
    cui_rect page = edit_page_rect(r, iw, ih);
    int best = -1;
    float best_d = 16;
    for (int i = 0; i < 4; i++) {
        float dx = mx - (page.x + quad[i * 2] * page.w), dy = my - (page.y + quad[i * 2 + 1] * page.h);
        float d = sqrtf(dx * dx + dy * dy);
        if (d < best_d) { best_d = d; best = i; }
    }
    return best;
}

// Runs in the paint pass, so the page and its handles sit above the dialog
// surface instead of under it.
static void edit_paint_warp(cui_ctx *ui, cui_rect r, void *user) {
    app *a = user;
    cui_rect page = edit_page_rect(r, a->edit_image_src_w, a->edit_image_src_h);
    cui_draw_image(ui, a->edit_image_src_tex, page, (cui_rect){0, 0, 1, 1}, CUI_CORNERS(0),
                   (cui_color){255, 255, 255, 255});
    const float *quad = a->edit_image_quad;
    cui_vec2 m = cui_mouse_pos(ui);
    int hover = a->edit_image_corner >= 0
                    ? a->edit_image_corner
                    : edit_corner_hit(r, a->edit_image_src_w, a->edit_image_src_h, quad, m.x, m.y);
    cui_vec2 pts[4];
    for (int i = 0; i < 4; i++)
        pts[i] = (cui_vec2){page.x + quad[i * 2] * page.w, page.y + quad[i * 2 + 1] * page.h};
    cui_draw_polyline(ui, pts, 4, 2, CUI_COLOR_ACCENT, true);
    for (int i = 0; i < 4; i++) {
        cui_draw_circle(ui, pts[i], hover == i ? 9 : 7, CUI_COLOR_ACCENT);
        cui_draw_circle(ui, pts[i], 3.5f, (cui_color){255, 255, 255, 255});
    }
}

// Returns the corner the pointer is over, for the cursor; the dialog passes it
// to the canvas so the handles light up.
static void edit_draw_warp(cui_ctx *ui, app *a, float height) {
    if (!edit_ensure_src(ui, a)) return;
    cui_canvas_result cr = cui_canvas(ui, "edit-warp", CUI_FILL, CUI_PX(height), edit_paint_warp, a, 0);
    cui_rect page = edit_page_rect(cr.rect, a->edit_image_src_w, a->edit_image_src_h);
    cui_vec2 m = cui_mouse_pos(ui);
    if (cr.hovered && cui_mouse_clicked(ui, CUI_MOUSE_LEFT)) {
        int hit = edit_corner_hit(cr.rect, a->edit_image_src_w, a->edit_image_src_h, a->edit_image_quad, m.x, m.y);
        if (hit >= 0) {
            a->edit_image_corner = hit;
            // Same reason as rotation: a crop drawn in the unwarped frame no
            // longer maps once the page is squared up, so it is dropped.
            a->edit_image_ops.crop_x0 = a->edit_image_ops.crop_y0 = 0;
            a->edit_image_ops.crop_x1 = a->edit_image_ops.crop_y1 = 0;
            a->edit_image_rect = (cui_rect){0};
            a->edit_image_dirty = true;
        }
    }
    if (a->edit_image_corner >= 0 && cui_mouse_down(ui, CUI_MOUSE_LEFT) && page.w > 0 && page.h > 0) {
        float nx = (m.x - page.x) / page.w, ny = (m.y - page.y) / page.h;
        a->edit_image_quad[a->edit_image_corner * 2] = edit_clamp(nx, 0.0f, 1.0f);
        a->edit_image_quad[a->edit_image_corner * 2 + 1] = edit_clamp(ny, 0.0f, 1.0f);
        a->edit_image_warp = true;
        a->edit_image_dirty = true;
    }
    if (!cui_mouse_down(ui, CUI_MOUSE_LEFT)) a->edit_image_corner = -1;
}

void edit_image_dialog_draw(cui_ctx *ui, app *a) {
    if (!a->dlg_edit_image) {
        // The header X, Esc and the scrim clear the flag without the footer.
        if (a->edit_image_tex) edit_release_texture(a);
        if (a->edit_image_src_tex) edit_release_src(a);
        return;
    }
    if (!cui_dialog_begin(ui, T("Edit image"), &a->dlg_edit_image,
                          &(cui_dialog_opts){.description = T("Saved in place; the original is kept and can be restored."),
                                             .width = 940, .resizable = true}))
        return;
    jn_image_ops *ops = &a->edit_image_ops;

    cui_row(ui, .gap = 14, .width = CUI_FILL) {
        cui_column(ui, .gap = 8, .width = CUI_FILL) {
            if (a->edit_image_mode == 2) {
                edit_draw_warp(ui, a, 420);
                cui_muted(ui, "Drag the four corners onto the page; it is squared up when saved.");
            } else if (a->edit_image_mode == 1 && edit_ensure_src(ui, a)) {
                if (ops->crop_x1 > ops->crop_x0 && ops->crop_y1 > ops->crop_y0) {
                    a->edit_image_rect = (cui_rect){ops->crop_x0 * a->edit_image_src_w,
                                                    ops->crop_y0 * a->edit_image_src_h,
                                                    (ops->crop_x1 - ops->crop_x0) * a->edit_image_src_w,
                                                    (ops->crop_y1 - ops->crop_y0) * a->edit_image_src_h};
                }
                if (cui_cropper_ex(ui, "edit-crop", a->edit_image_src_tex, a->edit_image_src_w,
                                   a->edit_image_src_h, &a->edit_image_rect,
                                   &(cui_cropper_opts){.width = CUI_FILL, .height = CUI_PX(420)})) {
                    ops->crop_x0 = a->edit_image_rect.x / (float)a->edit_image_src_w;
                    ops->crop_y0 = a->edit_image_rect.y / (float)a->edit_image_src_h;
                    ops->crop_x1 = (a->edit_image_rect.x + a->edit_image_rect.w) / (float)a->edit_image_src_w;
                    ops->crop_y1 = (a->edit_image_rect.y + a->edit_image_rect.h) / (float)a->edit_image_src_h;
                    a->edit_image_dirty = true;
                }
                cui_muted(ui, "Drag the handles; the rest of the image is removed.");
            } else if (a->edit_image_tex) {
                cui_image(ui, a->edit_image_tex, .width = CUI_FILL, .height = CUI_PX(420), .radius = 6);
                cui_muted(ui, a->edit_image_warp ? "Preview shows the straightened, cleaned page."
                                                 : "Preview shows the cleaned page.");
            } else if (a->edit_image_failed) {
                cui_alert(ui, T("This image could not be opened"), .tone = CUI_TONE_DANGER, .dismissible = false);
            } else {
                cui_muted(ui, "Preparing preview…");
            }
        }
        cui_column(ui, .gap = 8, .width = CUI_PX(270)) {
            cui_label(ui, "Rotation");
            cui_row(ui, .gap = 6) {
                if (cui_button(ui, "Left###edit-rot-l", .icon = CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM))
                    edit_rotate(a, 270);
                if (cui_button(ui, "Right###edit-rot-r", .icon = CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM))
                    edit_rotate(a, 90);
                char deg180[8];
                i18n_number(180, deg180, sizeof deg180);
                char label180[32];
                snprintf(label180, sizeof label180, "%s###edit-rot-180", deg180);
                if (cui_button(ui, label180, .size = CUI_SIZE_SM)) edit_rotate(a, 180);
            }
            bool auto_mode = a->edit_image_auto;
            if (cui_switch(ui, T("Auto"), &auto_mode)) {
                a->edit_image_auto = auto_mode;
                if (auto_mode) {
                    ops->strength = 0.6f;
                    ops->enhance_strength = 0.6f;
                    ops->brightness = 0.0f;
                    ops->clear_shadow = true;
                    ops->enhance = true;
                }
                a->edit_image_dirty = true;
            }
            bool shadow = ops->clear_shadow != 0;
            if (cui_switch(ui, T("Clear shadows"), &shadow)) {
                ops->clear_shadow = shadow;
                a->edit_image_dirty = true;
            }
            if (ops->clear_shadow && !a->edit_image_auto) {
                // The core reads 0 as "use the default", so the slider stops
                // just short of it; the switch turns the effect off.
                float v = ops->strength;
                if (cui_slider(ui, T("Shadow amount"), &v, 0.05f, 1.0f, .step = 0.05f, .show_value = true, .format = "%.2f") &&
                    v != ops->strength) {
                    ops->strength = v;
                    a->edit_image_dirty = true;
                }
            }
            bool enhance = ops->enhance != 0;
            if (cui_switch(ui, T("Enhance contrast"), &enhance)) {
                ops->enhance = enhance;
                a->edit_image_dirty = true;
            }
            if (ops->enhance && !a->edit_image_auto) {
                float v = ops->enhance_strength;
                if (cui_slider(ui, T("Enhance amount"), &v, 0.05f, 1.0f, .step = 0.05f, .show_value = true, .format = "%.2f") &&
                    v != ops->enhance_strength) {
                    ops->enhance_strength = v;
                    a->edit_image_dirty = true;
                }
            }
            if (!a->edit_image_auto) {
                // Slider units are -100..100 so the label reads like a camera's.
                float v = ops->brightness * 100.0f;
                if (cui_slider(ui, T("Brightness"), &v, -100.0f, 100.0f, .step = 1.0f, .show_value = true) &&
                    v != ops->brightness * 100.0f) {
                    ops->brightness = v / 100.0f;
                    a->edit_image_dirty = true;
                }
            } else {
                cui_muted(ui, "Auto picks the shadow, contrast and brightness amounts.");
            }
            {
                static const char *const modes[] = {"Colour", "Enhanced", "Grey", "Black & white", "Ink saver"};
                int mode = ops->output_mode;
                if (cui_select(ui, "Output###edit-mode", modes, 5, &mode, .label = T("Output"))) {
                    ops->output_mode = mode;
                    a->edit_image_dirty = true;
                }
            }
            bool autocrop = ops->autocrop != 0;
            if (cui_switch(ui, T("Auto-crop the border"), &autocrop)) {
                ops->autocrop = autocrop;
                a->edit_image_dirty = true;
            }
            cui_separator(ui);
            bool crop_mode = a->edit_image_mode == 1;
            if (cui_button(ui, crop_mode ? "Done cropping###edit-crop-toggle" : "Crop…###edit-crop-toggle",
                           .icon = CUI_ICON_PENCIL, .size = CUI_SIZE_SM,
                           .variant = crop_mode ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY)) {
                a->edit_image_mode = crop_mode ? 0 : 1;
                // Crop handles sit on the warped frame, so the source has to
                // be rebuilt whenever the corners may have moved.
                if (!crop_mode) a->edit_image_src_dirty = true;
                a->edit_image_dirty = true;
            }
            bool warp_mode = a->edit_image_mode == 2;
            if (cui_button(ui, warp_mode ? "Done straightening###edit-warp-toggle"
                                         : "Straighten page…###edit-warp-toggle",
                           .icon = CUI_ICON_IMAGE, .size = CUI_SIZE_SM,
                           .variant = warp_mode ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY)) {
                a->edit_image_mode = warp_mode ? 0 : 2;
                if (!warp_mode) a->edit_image_src_dirty = true;
            }
            if (a->edit_image_warp) {
                if (cui_button(ui, "Reset corners###edit-warp-reset", .size = CUI_SIZE_SM)) {
                    edit_quad_full(a->edit_image_quad);
                    a->edit_image_warp = false;
                    a->edit_image_dirty = true;
                }
            }
            if (ops->crop_x1 > ops->crop_x0 && ops->crop_y1 > ops->crop_y0) {
                if (cui_button(ui, "Reset crop###edit-crop-reset", .size = CUI_SIZE_SM)) {
                    ops->crop_x0 = ops->crop_y0 = ops->crop_x1 = ops->crop_y1 = 0;
                    a->edit_image_rect = (cui_rect){0};
                    a->edit_image_dirty = true;
                }
            }
        }
    }

    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###edit-cancel")) {
        a->dlg_edit_image = false;
        edit_release_texture(a);
        edit_release_src(a);
    }
    if (cui_button(ui, "Reset###edit-reset", .icon = CUI_ICON_UNDO_2)) edit_reset(a);
    if (cui_button(ui, "Apply###edit-save", .variant = CUI_BUTTON_PRIMARY, .icon = CUI_ICON_SAVE,
                   .disabled = a->edit_image_failed)) {
        if (a->edit_image_warp) edit_quad_apply(ops, a->edit_image_quad);
        else edit_quad_zero(ops);
        uint64_t gen = 0;
        // Replace in place: the original file stays untouched and Revert puts
        // the document back on it.
        jn_status st = jn_apply_image_ops(a->lib, a->edit_image_id, ops, &gen);
        if (st.code == JN_OK) {
            a->edit_save_gen = gen;
            a->dlg_edit_image = false;
            edit_release_texture(a);
            edit_release_src(a);
        } else {
            app_notify(a, st.msg, CUI_TONE_DANGER);
        }
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
    // The footer can close the dialog this frame; skip the preview then.
    if (!a->dlg_edit_image) return;
    // The widgets above are what change the ops, so the preview is rebuilt
    // after them and the next frame shows it.
    if (edit_ensure_preview(ui, a)) cui_request_redraw(ui);
    // A request in flight finishes on a worker; keep the frames coming so the
    // poll above runs and the result appears without another user action.
    if (a->edit_image_preview_gen || a->edit_image_async_gen) cui_request_redraw(ui);
}
