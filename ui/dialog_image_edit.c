// Image editor: a tab beside the metadata in the viewer. The page area shows
// the cleaned result while the tools change it, and the ops are saved in place
// as soon as the pointer is up. The original stays on disk; Revert puts the
// document back on it.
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

static void edit_history_init(app *a);
static void edit_history_push(app *a);
static void edit_history_commit(app *a, bool commit);

void edit_panel_open(app *a, jn_id id) {
    jn_doc doc;
    if (jn_get_doc(a->lib, id, &doc).code != JN_OK) return;
    if (strncmp(doc.mime, "image/", 6) != 0) {
        app_notify(a, T("Only images can be edited"), CUI_TONE_WARNING);
        return;
    }
    if (a->edit_image_id != id) {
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
        a->edit_image_ops.gamma = 1.0f;   /* neutral; 0 would clamp the slider */
        // Auto starts on, so the first preview shows the cleaned page instead
        // of the raw photo; the switches stay live once Auto is turned off.
        a->edit_image_ops.clear_shadow = true;
        a->edit_image_ops.enhance = true;
        a->edit_image_rect = (cui_rect){0};
        edit_quad_full(a->edit_image_quad);
        a->edit_image_warp = false;
        a->edit_image_corner = -1;
        a->edit_image_corner_key = 0;
        a->edit_image_preset = 0;
        a->edit_image_crop_aspect = 0.0f;
        a->edit_image_show_before = false;
        a->edit_image_redact_drag = 0;
        a->edit_image_auto = true;
        a->edit_image_preview_gen = 0;
        a->edit_image_async_gen = 0;
        a->edit_image_saved_ops = a->edit_image_ops;
        memcpy(a->edit_image_saved_quad, a->edit_image_quad, sizeof a->edit_image_quad);
        a->edit_image_saved_warp = false;
        edit_history_init(a);
    }
    a->edit_image_dirty = true;
    a->edit_image_src_dirty = true;
    a->edit_image_failed = false;
    a->edit_image_mode = 0;
    a->viewer_details = true;
    a->viewer_panel = 1;
}

void edit_panel_close(cui_ctx *ui, app *a) {
    (void)ui;
    edit_release_texture(a);
    edit_release_src(a);
    a->edit_image_id = 0;
    a->edit_image_preview_gen = 0;
    a->edit_image_async_gen = 0;
    a->edit_image_failed = false;
}

// Decodes the page once and keeps the corners usable: the crop and straighten
// views both draw this untouched image so their handles map straight onto the
// normalized fields. The cleaned preview is a second, smaller texture.
static bool edit_ensure_src(cui_ctx *ui, app *a) {
    // A request in flight must still be polled after `dirty` clears, even when
    // the previous texture is still on screen.
    if (!a->edit_image_src_dirty && !a->edit_image_async_gen &&
        (a->edit_image_src_tex || a->edit_image_failed))
        return a->edit_image_src_tex != 0;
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
        // the old frame. Starting a new request supersedes it by key, and the
        // flag clears so the next frame polls instead of posting again.
        a->edit_image_src_dirty = false;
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
    // Same trap as above: keep polling while a request is outstanding.
    if (!a->edit_image_dirty && !a->edit_image_preview_gen &&
        (a->edit_image_tex || a->edit_image_failed))
        return false;
    // Crop, straighten and redact draw the source texture, so the cleaned
    // preview is only worth building once it can be seen. Redact draws the
    // cleaned page, so a box is placed on the page the user will get.
    if (a->edit_image_mode == 1 || a->edit_image_mode == 2) return false;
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
        // once; the next frame collects the result. Clearing the flag here is
        // what stops the next frame from posting again: the in-flight request
        // is now the newest one for these ops.
        a->edit_image_dirty = false;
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
    return true;
}

/* --- history: every edit is a snapshot, so undo and redo are index moves --- */

static void edit_history_init(app *a) {
    a->edit_image_hist_count = 1;
    a->edit_image_hist_at = 0;
    a->edit_image_hist_ops[0] = a->edit_image_ops;
    memcpy(a->edit_image_hist_quad[0], a->edit_image_quad, sizeof a->edit_image_quad);
}

// Records the state the widgets just produced. Called after every change, so
// the newest snapshot always matches what the preview shows.
static void edit_history_push(app *a) { edit_history_commit(a, true); }

// `commit` false skips the snapshot: a slider drag rewrites the ops every
// frame, and one drag should cost one undo step. The panel passes
// `!cui_mouse_down`, so the release records the final value.
static void edit_history_commit(app *a, bool commit) {
    if (!commit) return;
    if (a->edit_image_hist_count <= 0) return;
    // A no-op change (the same ops) must not fill the stack.
    const jn_image_ops *current = &a->edit_image_hist_ops[a->edit_image_hist_at];
    if (memcmp(current, &a->edit_image_ops, sizeof a->edit_image_ops) == 0 &&
        memcmp(a->edit_image_hist_quad[a->edit_image_hist_at], a->edit_image_quad, sizeof a->edit_image_quad) == 0)
        return;
    int at = a->edit_image_hist_at + 1;
    if (at >= 10) {
        // Slide the window: drop the oldest snapshot.
        for (int i = 1; i < 10; i++) {
            a->edit_image_hist_ops[i - 1] = a->edit_image_hist_ops[i];
            memcpy(a->edit_image_hist_quad[i - 1], a->edit_image_hist_quad[i], sizeof a->edit_image_quad);
        }
        at = 9;
        a->edit_image_hist_count = 9;
    }
    a->edit_image_hist_ops[at] = a->edit_image_ops;
    memcpy(a->edit_image_hist_quad[at], a->edit_image_quad, sizeof a->edit_image_quad);
    a->edit_image_hist_at = at;
    a->edit_image_hist_count = at + 1;
}

static void edit_history_apply(app *a) {
    a->edit_image_ops = a->edit_image_hist_ops[a->edit_image_hist_at];
    memcpy(a->edit_image_quad, a->edit_image_hist_quad[a->edit_image_hist_at], sizeof a->edit_image_quad);
    bool any_quad = false;
    for (int i = 0; i < 8; i++)
        if (a->edit_image_quad[i] != 0.0f) any_quad = true;
    a->edit_image_warp = any_quad;
    a->edit_image_dirty = true;
    a->edit_image_src_dirty = true;
}

// Reset means the untouched image: every tool goes neutral, so the preview is
// the stored original. Nothing is written until Apply.
static void edit_reset(app *a) {
    memset(&a->edit_image_ops, 0, sizeof a->edit_image_ops);
    a->edit_image_ops.gamma = 1.0f;   /* neutral; 0 would clamp the slider */
    a->edit_image_rect = (cui_rect){0};
    a->edit_image_crop_aspect = 0.0f;
    a->edit_image_preset = 0;
    edit_quad_full(a->edit_image_quad);
    a->edit_image_warp = false;
    a->edit_image_auto = false;
    a->edit_image_show_before = false;
    a->edit_image_dirty = true;
    a->edit_image_src_dirty = true;
    edit_history_push(a);
}

// Presets replace the tools but keep the geometry, so picking one does not
// throw away corners or a crop the user just placed.
static void edit_apply_preset(app *a, int preset) {
    jn_apply_preset(&a->edit_image_ops, preset);
    a->edit_image_auto = preset == JN_PRESET_DOCUMENT || preset == JN_PRESET_NONE;
    a->edit_image_dirty = true;
    edit_history_push(a);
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
    edit_history_push(a);
}

// The preview follows every widget; only Apply writes to the library.
bool edit_panel_unsaved(const app *a) {
    return a->edit_image_ops.redact_count != a->edit_image_saved_ops.redact_count ||
           memcmp(&a->edit_image_ops, &a->edit_image_saved_ops, sizeof a->edit_image_ops) != 0 ||
           memcmp(a->edit_image_quad, a->edit_image_saved_quad, sizeof a->edit_image_quad) != 0 ||
           a->edit_image_warp != a->edit_image_saved_warp;
}

void edit_panel_apply(app *a) {
    if (a->edit_image_failed || !a->edit_image_id || !edit_panel_unsaved(a)) return;
    jn_image_ops ops = a->edit_image_ops;
    if (a->edit_image_warp) edit_quad_apply(&ops, a->edit_image_quad);
    else edit_quad_zero(&ops);
    // Replace in place: the original file stays untouched and Revert puts the
    // document back on it.
    uint64_t gen = 0;   // required by the API; the done event carries the id
    jn_status st = jn_apply_image_ops(a->lib, a->edit_image_id, &ops, &gen);
    (void)gen;
    if (st.code != JN_OK) {
        app_notify(a, st.msg, CUI_TONE_DANGER);
        return;
    }
    a->edit_image_saved_ops = a->edit_image_ops;
    memcpy(a->edit_image_saved_quad, a->edit_image_quad, sizeof a->edit_image_quad);
    a->edit_image_saved_warp = a->edit_image_warp;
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
        // The keyboard corner stays visible so arrows have a target.
        const bool active = hover == i || a->edit_image_corner_key == i;
        cui_draw_circle(ui, pts[i], active ? 9 : 7, CUI_COLOR_ACCENT);
        cui_draw_circle(ui, pts[i], 3.5f, (cui_color){255, 255, 255, 255});
    }
}

static void edit_draw_warp(cui_ctx *ui, app *a, cui_size height) {
    if (!edit_ensure_src(ui, a)) {
        cui_muted(ui, "Preparing the page…");
        return;
    }
    cui_canvas_result cr = cui_canvas(ui, "edit-warp", CUI_FILL, height, edit_paint_warp, a, 0);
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

    // Keyboard straightening: 1..4 pick a corner, arrows nudge it and Shift
    // makes the step coarse. A focused control keeps the keys.
    if (cui_wants_keyboard(ui)) return;
    if (cui_key_pressed(ui, CUI_KEY_1)) a->edit_image_corner_key = 0;
    if (cui_key_pressed(ui, CUI_KEY_2)) a->edit_image_corner_key = 1;
    if (cui_key_pressed(ui, CUI_KEY_3)) a->edit_image_corner_key = 2;
    if (cui_key_pressed(ui, CUI_KEY_4)) a->edit_image_corner_key = 3;
    const float step = (cui_key_mods(ui) & CUI_MOD_SHIFT) ? 0.02f : 0.002f;
    float dx = 0, dy = 0;
    if (cui_key_pressed(ui, CUI_KEY_LEFT)) dx = -step;
    else if (cui_key_pressed(ui, CUI_KEY_RIGHT)) dx = step;
    if (cui_key_pressed(ui, CUI_KEY_UP)) dy = -step;
    else if (cui_key_pressed(ui, CUI_KEY_DOWN)) dy = step;
    if (dx != 0 || dy != 0) {
        const int at = a->edit_image_corner_key * 2;
        a->edit_image_quad[at] = edit_clamp(a->edit_image_quad[at] + dx, 0.0f, 1.0f);
        a->edit_image_quad[at + 1] = edit_clamp(a->edit_image_quad[at + 1] + dy, 0.0f, 1.0f);
        a->edit_image_warp = true;
        a->edit_image_dirty = true;
    }
    cui_muted(ui, "Drag the four corners, or press 1-4 and use the arrow keys.");
}

/* --- redact: drag a box over the cleaned page ---------------------------- */

static void edit_redact_box(const jn_image_ops *ops, int i, float *box) {
    box[0] = ops->redact_x0[i];
    box[1] = ops->redact_y0[i];
    box[2] = ops->redact_x1[i];
    box[3] = ops->redact_y1[i];
}

static void edit_paint_redact(cui_ctx *ui, cui_rect r, void *user) {
    app *a = user;
    if (!a->edit_image_tex) return;
    cui_rect page = edit_page_rect(r, a->edit_image_w, a->edit_image_h);
    cui_draw_image(ui, a->edit_image_tex, page, (cui_rect){0, 0, 1, 1}, CUI_CORNERS(0),
                   (cui_color){255, 255, 255, 255});
    // Existing boxes, plus the one being dragged.
    for (int i = 0; i < a->edit_image_ops.redact_count; i++) {
        float b[4];
        edit_redact_box(&a->edit_image_ops, i, b);
        cui_rect box = {page.x + b[0] * page.w, page.y + b[1] * page.h, (b[2] - b[0]) * page.w, (b[3] - b[1]) * page.h};
        cui_draw_rect(ui, box, CUI_CORNERS(0), (cui_color){255, 255, 255, 210});
        cui_draw_rect_border(ui, box, CUI_CORNERS(0), (cui_color){0, 0, 0, 0}, CUI_COLOR_DANGER, 1.5f);
    }
    if (a->edit_image_redact_drag) {
        const float *b = a->edit_image_redact_box;
        cui_rect box = {page.x + b[0] * page.w, page.y + b[1] * page.h, (b[2] - b[0]) * page.w, (b[3] - b[1]) * page.h};
        cui_draw_rect_border(ui, box, CUI_CORNERS(0), (cui_color){255, 255, 255, 120}, CUI_COLOR_DANGER, 1.5f);
    }
}

static void edit_draw_redact(cui_ctx *ui, app *a, cui_size height) {
    if (!a->edit_image_tex) {
        cui_muted(ui, "Preparing preview…");
        return;
    }
    cui_canvas_result cr = cui_canvas(ui, "edit-redact", CUI_FILL, height, edit_paint_redact, a, 0);
    cui_rect page = edit_page_rect(cr.rect, a->edit_image_w, a->edit_image_h);
    if (page.w <= 0 || page.h <= 0) return;
    const cui_vec2 m = cui_mouse_pos(ui);
    const float nx = edit_clamp((m.x - page.x) / page.w, 0.0f, 1.0f);
    const float ny = edit_clamp((m.y - page.y) / page.h, 0.0f, 1.0f);
    if (cr.hovered && cui_mouse_clicked(ui, CUI_MOUSE_LEFT)) {
        a->edit_image_redact_drag = 1;
        a->edit_image_redact_box[0] = a->edit_image_redact_box[2] = nx;
        a->edit_image_redact_box[1] = a->edit_image_redact_box[3] = ny;
    } else if (a->edit_image_redact_drag && cui_mouse_down(ui, CUI_MOUSE_LEFT)) {
        a->edit_image_redact_box[2] = nx;
        a->edit_image_redact_box[3] = ny;
    } else if (a->edit_image_redact_drag) {
        a->edit_image_redact_drag = 0;
        const float x0 = edit_min(a->edit_image_redact_box[0], a->edit_image_redact_box[2]);
        const float y0 = edit_min(a->edit_image_redact_box[1], a->edit_image_redact_box[3]);
        const float x1 = edit_max(a->edit_image_redact_box[0], a->edit_image_redact_box[2]);
        const float y1 = edit_max(a->edit_image_redact_box[1], a->edit_image_redact_box[3]);
        jn_image_ops *ops = &a->edit_image_ops;
        // A click or a stray drag is not a box; it also keeps undo clean.
        if ((x1 - x0) * page.w >= 4 && (y1 - y0) * page.h >= 4 && ops->redact_count < 16) {
            const int i = ops->redact_count++;
            ops->redact_x0[i] = x0;
            ops->redact_y0[i] = y0;
            ops->redact_x1[i] = x1;
            ops->redact_y1[i] = y1;
            a->edit_image_dirty = true;
            edit_history_push(a);
        }
    }
    cui_muted(ui, "Drag a box over anything that must not appear in the saved page.");
}

// The crop handles live on the source texture, so the crop can be drawn while
// the rest of the panel keeps its place.
static void edit_draw_crop(cui_ctx *ui, app *a, cui_size height) {
    if (!edit_ensure_src(ui, a)) {
        cui_muted(ui, "Preparing the page…");
        return;
    }
    jn_image_ops *ops = &a->edit_image_ops;
    if (ops->crop_x1 > ops->crop_x0 && ops->crop_y1 > ops->crop_y0) {
        a->edit_image_rect = (cui_rect){ops->crop_x0 * a->edit_image_src_w,
                                        ops->crop_y0 * a->edit_image_src_h,
                                        (ops->crop_x1 - ops->crop_x0) * a->edit_image_src_w,
                                        (ops->crop_y1 - ops->crop_y0) * a->edit_image_src_h};
    }
    // A preset aspect only constrains the next drag; Free is 0.
    if (cui_cropper_ex(ui, "edit-crop", a->edit_image_src_tex, a->edit_image_src_w,
                       a->edit_image_src_h, &a->edit_image_rect,
                       &(cui_cropper_opts){.width = CUI_FILL, .height = height,
                                           .aspect = a->edit_image_crop_aspect})) {
        ops->crop_x0 = a->edit_image_rect.x / (float)a->edit_image_src_w;
        ops->crop_y0 = a->edit_image_rect.y / (float)a->edit_image_src_h;
        ops->crop_x1 = (a->edit_image_rect.x + a->edit_image_rect.w) / (float)a->edit_image_src_w;
        ops->crop_y1 = (a->edit_image_rect.y + a->edit_image_rect.h) / (float)a->edit_image_src_h;
        a->edit_image_dirty = true;
    }
    cui_muted(ui, "Drag the handles; the rest of the image is removed.");
}

static void edit_paint_preview(cui_ctx *ui, cui_rect r, void *user) {
    app *a = user;
    const bool before = a->edit_image_show_before && a->edit_image_src_tex;
    cui_texture tex = before ? a->edit_image_src_tex : a->edit_image_tex;
    const int w = before ? a->edit_image_src_w : a->edit_image_w;
    const int h = before ? a->edit_image_src_h : a->edit_image_h;
    if (!tex || w <= 0 || h <= 0) return;
    cui_rect page = edit_page_rect(r, w, h);
    cui_draw_image(ui, tex, page, (cui_rect){0, 0, 1, 1}, CUI_CORNERS(4),
                   (cui_color){255, 255, 255, 255});
}

// The stage in the page area: the tool being used, else the live result.
void edit_panel_stage(cui_ctx *ui, app *a, doc_tab *t) {
    (void)t;
    if (a->edit_image_mode == 2) {
        edit_draw_warp(ui, a, CUI_FILL);
        return;
    }
    if (a->edit_image_mode == 3) {
        edit_draw_redact(ui, a, CUI_FILL);
        return;
    }
    if (a->edit_image_mode == 1) {
        edit_draw_crop(ui, a, CUI_FILL);
        return;
    }
    if (a->edit_image_tex || a->edit_image_src_tex) {
        // Before/after share one frame, so the comparison lines up.
        cui_canvas(ui, "edit-stage", CUI_FILL, CUI_FILL, edit_paint_preview, a, 0);
        return;
    }
    if (a->edit_image_failed) {
        cui_alert(ui, T("This image could not be opened"), .tone = CUI_TONE_DANGER, .dismissible = false);
        return;
    }
    cui_skeleton_group(ui) { cui_skeleton(ui, CUI_FILL, 420); }
    cui_muted(ui, "Preparing preview…");
}

void edit_panel_draw(cui_ctx *ui, app *a, doc_tab *t) {
    (void)t;
    jn_image_ops *ops = &a->edit_image_ops;
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 12, .gap = 8,
               .scroll_y = true, .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
               .border_color = CUI_COLOR_BORDER, .radius = 10) {
        if (!a->edit_image_id) {
            cui_muted(ui, "Open an image to edit it.");
        } else {
        cui_row(ui, .gap = 6) {
            cui_label(ui, "Edit");
            cui_spacer(ui);
            if (cui_button(ui, "Undo###edit-undo", .icon = CUI_ICON_UNDO_2, .size = CUI_SIZE_SM,
                           .disabled = a->edit_image_hist_at <= 0, .tooltip = T("Go back one step"))) {
                a->edit_image_hist_at--;
                edit_history_apply(a);
            }
            if (cui_button(ui, "Redo###edit-redo", .icon = CUI_ICON_REDO_2, .size = CUI_SIZE_SM,
                           .disabled = a->edit_image_hist_at + 1 >= a->edit_image_hist_count,
                           .tooltip = T("Repeat the step"))) {
                a->edit_image_hist_at++;
                edit_history_apply(a);
            }
            if (cui_button(ui, "Reset###edit-reset", .icon = CUI_ICON_UNDO_2, .size = CUI_SIZE_SM))
                edit_reset(a);
        }
        // The preview is live; this row is the only thing that writes.
        cui_row(ui, .gap = 6) {
            if (cui_button(ui, "Apply###edit-apply", .icon = CUI_ICON_CHECK, .variant = CUI_BUTTON_PRIMARY,
                           .disabled = a->edit_image_failed || !edit_panel_unsaved(a),
                           .tooltip = T("Save this edit to the document"))) {
                edit_panel_apply(a);
            }
            if (cui_button(ui, "Discard###edit-discard", .variant = CUI_BUTTON_SECONDARY,
                           .disabled = !edit_panel_unsaved(a),
                           .tooltip = T("Drop the unsaved changes"))) {
                a->edit_image_ops = a->edit_image_saved_ops;
                memcpy(a->edit_image_quad, a->edit_image_saved_quad, sizeof a->edit_image_quad);
                a->edit_image_warp = a->edit_image_saved_warp;
                a->edit_image_dirty = true;
            }
            cui_spacer(ui);
        }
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
        bool show_before = a->edit_image_show_before;
        if (cui_switch(ui, T("Show original"), &show_before)) {
            a->edit_image_show_before = show_before;
            // The comparison frame is the untouched decode; ask for it the
            // first time it is needed.
            if (show_before && !a->edit_image_src_tex) {
                a->edit_image_src_dirty = true;
                edit_ensure_src(ui, a);
            }
        }
        bool auto_mode = a->edit_image_auto;
        if (cui_switch(ui, T("Auto"), &auto_mode)) {
            a->edit_image_auto = auto_mode;
            if (auto_mode) {
                // Auto is the neutral recipe: tone tools return to their
                // defaults so the preview matches the label.
                ops->strength = 0.6f;
                ops->enhance_strength = 0.6f;
                ops->brightness = 0.0f;
                ops->contrast = 0.0f;
                ops->gamma = 1.0f;
                ops->sharpen = 0.0f;
                ops->denoise = 0.0f;
                ops->show_through = 0.0f;
                ops->auto_white_balance = false;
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
            if (cui_slider(ui, T("Shadow strength"), &v, 0.05f, 1.0f, .step = 0.05f, .show_value = true, .format = "%.2f") &&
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
        if (!a->edit_image_auto) {
            float v = ops->contrast * 100.0f;
            if (cui_slider(ui, T("Contrast"), &v, -100.0f, 100.0f, .step = 1.0f, .show_value = true) &&
                v != ops->contrast * 100.0f) {
                ops->contrast = v / 100.0f;
                a->edit_image_dirty = true;
            }
            float g = ops->gamma;
            if (cui_slider(ui, T("Gamma"), &g, 0.4f, 2.5f, .step = 0.05f, .show_value = true,
                           .format = "%.2f") &&
                g != ops->gamma) {
                ops->gamma = g;
                a->edit_image_dirty = true;
            }
            float sh = ops->sharpen;
            if (cui_slider(ui, T("Sharpen"), &sh, 0.0f, 1.0f, .step = 0.05f, .show_value = true) &&
                sh != ops->sharpen) {
                ops->sharpen = sh;
                a->edit_image_dirty = true;
            }
            float dn = ops->denoise;
            if (cui_slider(ui, T("Denoise"), &dn, 0.0f, 1.0f, .step = 0.05f, .show_value = true) &&
                dn != ops->denoise) {
                ops->denoise = dn;
                a->edit_image_dirty = true;
            }
            float st = ops->show_through;
            if (cui_slider(ui, T("Show-through"), &st, 0.0f, 1.0f, .step = 0.05f, .show_value = true) &&
                st != ops->show_through) {
                ops->show_through = st;
                a->edit_image_dirty = true;
            }
            bool balance = ops->auto_white_balance != 0;
            if (cui_switch(ui, T("Auto white balance"), &balance)) {
                ops->auto_white_balance = balance;
                a->edit_image_dirty = true;
            }
        }
        cui_row(ui, .gap = 6) {
            if (cui_button(ui, "Flip###edit-flip-h", .icon = CUI_ICON_ARROW_LEFT, .size = CUI_SIZE_SM,
                           .tooltip = T("Mirror left to right"))) {
                ops->flip_horizontal = !ops->flip_horizontal;
                a->edit_image_dirty = true;
            }
            if (cui_button(ui, "Flip###edit-flip-v", .icon = CUI_ICON_ARROW_UP, .size = CUI_SIZE_SM,
                           .tooltip = T("Mirror top to bottom"))) {
                ops->flip_vertical = !ops->flip_vertical;
                a->edit_image_dirty = true;
            }
        }
        {
            /* The same five filters CamScanner offers, in the same order. */
            const char *modes[7] = {T("Original"), T("Magic Color"), T("Black & white"),
                                    T("Grayscale"), T("Lighten"), T("Enhanced"), T("Ink saver")};
            const int values[7] = {JN_MODE_COLOR, JN_MODE_MAGIC_COLOR, JN_MODE_BW, JN_MODE_GRAY,
                                   JN_MODE_LIGHTEN, JN_MODE_ENHANCED, JN_MODE_INK_SAVER};
            int picked = 0;
            for (int i = 0; i < 7; i++)
                if (values[i] == ops->output_mode) picked = i;
            if (cui_select(ui, "Filter###edit-mode", modes, 7, &picked, .label = T("Filter"))) {
                ops->output_mode = values[picked];
                a->edit_image_dirty = true;
            }
        }
        bool autocrop = ops->autocrop != 0;
        if (cui_switch(ui, T("Auto-crop the border"), &autocrop)) {
            ops->autocrop = autocrop;
            a->edit_image_dirty = true;
        }
        cui_separator(ui);
        {
            // Presets: one click sets the tools a page type needs. The
            // geometry (corners, crop, flips) is left alone.
            static const char *const preset_keys[] = {"Document", "Receipt", "Whiteboard",
                                                      "Book page", "ID card", "Photo"};
            const char *presets[6];
            for (int i = 0; i < 6; i++) presets[i] = T(preset_keys[i]);
            int picked = a->edit_image_preset;
            if (cui_select(ui, "Preset###edit-preset", presets, 6, &picked, .label = T("Preset"))) {
                if (picked >= 0 && picked < 6) {
                    a->edit_image_preset = picked;
                    edit_apply_preset(a, picked + 1);   /* JN_PRESET_DOCUMENT is 1 */
                }
            }
        }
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
        if (crop_mode) {
            // Common paper shapes; Free keeps the handles unconstrained.
            static const char *const shape_keys[] = {"Free", "A4", "Letter", "1:1", "4:3", "ID-1"};
            const char *shapes[6];
            for (int i = 0; i < 6; i++) shapes[i] = T(shape_keys[i]);
            static const float ratios[] = {0.0f, 210.0f / 297.0f, 8.5f / 11.0f, 1.0f, 4.0f / 3.0f, 85.6f / 54.0f};
            int shape = 0;
            for (int i = 1; i < 6; i++)
                if (fabsf(a->edit_image_crop_aspect - ratios[i]) < 0.001f) shape = i;
            if (cui_select(ui, "Shape###edit-crop-aspect", shapes, 6, &shape, .label = T("Crop presets")))
                a->edit_image_crop_aspect = ratios[shape];
        }
        bool warp_mode = a->edit_image_mode == 2;
        if (cui_button(ui, warp_mode ? "Done straightening###edit-warp-toggle"
                                     : "Straighten page…###edit-warp-toggle",
                       .icon = CUI_ICON_IMAGE, .size = CUI_SIZE_SM,
                       .variant = warp_mode ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY)) {
            a->edit_image_mode = warp_mode ? 0 : 2;
            if (!warp_mode) a->edit_image_src_dirty = true;
        }
        bool redact_mode = a->edit_image_mode == 3;
        if (cui_button(ui, redact_mode ? "Done redacting###edit-redact-toggle" : "Redact…###edit-redact-toggle",
                       .icon = CUI_ICON_SQUARE, .size = CUI_SIZE_SM,
                       .variant = redact_mode ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY,
                       .tooltip = T("Cover private parts of the page with white"))) {
            a->edit_image_mode = redact_mode ? 0 : 3;
            a->edit_image_dirty = true;
        }
        if (ops->redact_count > 0) {
            char label[64];
            snprintf(label, sizeof label, "Clear redactions (%d)###edit-redact-clear", ops->redact_count);
            if (cui_button(ui, label, .size = CUI_SIZE_SM)) {
                ops->redact_count = 0;
                a->edit_image_dirty = true;
            }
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
        if (a->edit_image_failed)
            cui_alert(ui, T("This image could not be opened"), .tone = CUI_TONE_DANGER, .dismissible = false);
        if (a->edit_image_failed) cui_muted(ui, T("The preview could not be built."));
        else cui_muted(ui, T("The preview follows every change. Apply saves it; the original is kept."));
        }
    }
    // The widgets above are what change the ops, so the preview is rebuilt
    // after them and the next frame shows it. A drag records one undo step on
    // release instead of one per frame.
    edit_history_commit(a, !cui_mouse_down(ui, CUI_MOUSE_LEFT));
    if (edit_ensure_preview(ui, a)) cui_request_redraw(ui);
    // A request in flight finishes on a worker; keep the frames coming so the
    // poll above runs and the result appears without another user action.
    if (a->edit_image_preview_gen || a->edit_image_async_gen) cui_request_redraw(ui);
}
