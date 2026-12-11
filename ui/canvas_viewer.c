#include "ui.h"

#include <math.h>

#define VIEWER_MIN_ZOOM 0.08f
#define VIEWER_MAX_ZOOM 12.0f

typedef struct paint_args {
    app *a;
    doc_tab *t;
    int page;
    int mode;      /* 0 single with pan/zoom, 1 continuous fit width */
    float zoom, cx, cy;
    float scale;
} paint_args;

static int bucket_of(float scale) {
    int b = (int)lroundf(scale * 20.0f);
    return b < 1 ? 1 : b;
}

page_tex *viewer_find_texture(doc_tab *tab, int page, int bucket, int rotation) {
    for (int i = 0; i < tab->ntex; i++) {
        page_tex *t = &tab->texs[i];
        if (t->page == page && t->bucket == bucket && t->rotation == rotation) {
            t->used = ++tab->stamp;
            return t;
        }
    }
    return NULL;
}

static page_tex *closest_texture(doc_tab *tab, int page) {
    page_tex *best = NULL;
    for (int i = 0; i < tab->ntex; i++) {
        page_tex *t = &tab->texs[i];
        if (t->page != page) continue;
        if (!best || t->used > best->used) best = t;
    }
    if (best) best->used = ++tab->stamp;
    return best;
}

static void rotate_bitmap(const unsigned char *src, int w, int h, int rot, unsigned char **out, int *ow, int *oh) {
    if (rot % 360 == 0) {
        *out = NULL;
        *ow = w;
        *oh = h;
        return;
    }
    int r = ((rot % 360) + 360) % 360;
    int nw = (r == 180) ? w : h;
    int nh = (r == 180) ? h : w;
    unsigned char *dst = (unsigned char *)malloc((size_t)nw * nh * 4);
    if (!dst) { *out = NULL; *ow = w; *oh = h; return; }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int dx = 0, dy = 0;
            if (r == 90) { dx = h - 1 - y; dy = x; }
            else if (r == 180) { dx = w - 1 - x; dy = h - 1 - y; }
            else { dx = y; dy = w - 1 - x; }
            memcpy(dst + ((size_t)dy * nw + dx) * 4, src + ((size_t)y * w + x) * 4, 4);
        }
    }
    *out = dst;
    *ow = nw;
    *oh = nh;
}

void viewer_ensure_texture(cui_ctx *ui, app *a, doc_tab *tab, int page, float render_scale) {
    (void)a;
    if (!tab->view || !tab->ready || page < 0 || (tab->pages > 0 && page >= tab->pages)) return;
    int bucket = bucket_of(render_scale);
    if (viewer_find_texture(tab, page, bucket, tab->rotation)) return;
    jn_bitmap bmp;
    memset(&bmp, 0, sizeof bmp);
    jn_status st = jn_view_get_page(tab->view, page, render_scale, &bmp);
    if (st.code != JN_OK || !bmp.pixels) return;

    unsigned char *rotated = NULL;
    int w = bmp.width, h = bmp.height;
    const unsigned char *pixels = bmp.pixels;
    rotate_bitmap(bmp.pixels, bmp.width, bmp.height, tab->rotation, &rotated, &w, &h);
    if (rotated) pixels = rotated;
    cui_texture tex = cui_image_create(ui, w, h, pixels);
    free(rotated);
    if (!tex) return;

    if (tab->ntex >= JN_PAGE_TEX) {
        int victim = 0;
        for (int i = 1; i < tab->ntex; i++)
            if (tab->texs[i].used < tab->texs[victim].used) victim = i;
        cui_image_destroy(ui, tab->texs[victim].tex);
        tab->texs[victim] = tab->texs[tab->ntex - 1];
        tab->ntex--;
    }
    page_tex *slot = &tab->texs[tab->ntex++];
    slot->tex = tex;
    slot->page = page;
    slot->bucket = bucket;
    slot->rotation = tab->rotation;
    slot->w = w;
    slot->h = h;
    slot->render_scale = render_scale;
    slot->used = ++tab->stamp;
}

void viewer_drop_textures(cui_ctx *ui, doc_tab *tab) {
    for (int i = 0; i < tab->ntex; i++) {
        if (tab->texs[i].tex) cui_image_destroy(ui, tab->texs[i].tex);
        tab->texs[i].tex = 0;
    }
    tab->ntex = 0;
}

static void paint_page(cui_ctx *ui, cui_rect r, void *user) {
    paint_args *args = (paint_args *)user;
    doc_tab *t = args->t;
    int page = args->page;
    cui_draw_rect(ui, r, CUI_CORNERS(0), CUI_COLOR_SURFACE_MUTED);

    page_tex *tex = viewer_find_texture(t, page, bucket_of(args->scale), t->rotation);
    if (!tex) tex = closest_texture(t, page);
    if (!tex) {
        float pulse = 0.5f + 0.5f * sinf((float)cui_time(ui) * 3.0f);
        cui_draw_rect(ui, (cui_rect){r.x + 20, r.y + 20, r.w - 40, r.h - 40}, CUI_CORNERS(8),
                      (cui_color){200, 200, 200, (uint8_t)(40 + 30 * pulse)});
        const char *msg = T("Rendering page…");
        float tw = 110;
        cui_draw_text(ui, CUI_FONT_BODY, 13, (cui_vec2){r.x + r.w / 2 - tw / 2, r.y + r.h / 2},
                      CUI_COLOR_TEXT_MUTED, msg, (int)strlen(msg));
        return;
    }

    float zoom = args->zoom;
    float dw = (float)tex->w * zoom / tex->render_scale;
    float dh = (float)tex->h * zoom / tex->render_scale;
    float x0 = r.x + r.w / 2 - args->cx * zoom;
    float y0 = r.y + r.h / 2 - args->cy * zoom;
    cui_rect dest = {x0, y0, dw, dh};
    cui_push_clip(ui, r);
    cui_draw_rect_border(ui, dest, CUI_CORNERS(2), (cui_color){255, 255, 255, 255}, CUI_COLOR_BORDER, 1);
    cui_draw_image(ui, tex->tex, dest, (cui_rect){0, 0, 1, 1}, CUI_CORNERS(0), (cui_color){255, 255, 255, 255});

    if (t->find_count > 0 && t->rotation == 0) {
        for (int i = 0; i < t->find_count && i < JN_FIND_HITS; i++) {
            jn_rect *hit = &t->hits[i];
            cui_rect hr = {x0 + hit->x * zoom, y0 + hit->y * zoom, hit->width * zoom, hit->height * zoom};
            cui_draw_rect(ui, hr, CUI_CORNERS(2), (cui_color){255, 214, 64, 110});
        }
    }
    cui_pop_clip(ui);
}

static void fit_to_rect(doc_tab *t, cui_rect r) {
    if (!t->size_known || t->pw <= 0 || t->ph <= 0 || r.w < 40 || r.h < 40) return;
    if (t->fit == 0) {
        t->zoom = (r.w - 16) / t->pw;
        t->cx = t->pw / 2;
        t->cy = t->ph / 2;
    } else if (t->fit == 1) {
        float zx = (r.w - 16) / t->pw;
        float zy = (r.h - 16) / t->ph;
        t->zoom = zx < zy ? zx : zy;
        t->cx = t->pw / 2;
        t->cy = t->ph / 2;
    } else if (t->fit == 2) {
        t->zoom = 1;
        t->cx = t->pw / 2;
        t->cy = t->ph / 2;
    }
    if (t->zoom < 0.05f) t->zoom = 0.05f;
}

void viewer_clamp(doc_tab *tab, cui_rect rect) {
    if (!tab || !tab->size_known || tab->pw <= 0 || tab->ph <= 0 || rect.w < 2 || rect.h < 2) return;
    float dw = tab->pw * tab->zoom;
    float dh = tab->ph * tab->zoom;
    if (dw <= rect.w) {
        tab->cx = tab->pw / 2;
    } else {
        float half = rect.w / (2 * tab->zoom);
        if (tab->cx < half) tab->cx = half;
        if (tab->cx > tab->pw - half) tab->cx = tab->pw - half;
    }
    if (dh <= rect.h) {
        tab->cy = tab->ph / 2;
    } else {
        float half = rect.h / (2 * tab->zoom);
        if (tab->cy < half) tab->cy = half;
        if (tab->cy > tab->ph - half) tab->cy = tab->ph - half;
    }
}

void viewer_zoom_at(doc_tab *tab, float factor, float mx, float my) {
    if (!tab || !tab->size_known || tab->pw <= 0 || tab->ph <= 0) return;
    cui_rect rect = tab->last_rect;
    float old_zoom = tab->zoom;
    float zoom = old_zoom * factor;
    if (zoom < VIEWER_MIN_ZOOM) zoom = VIEWER_MIN_ZOOM;
    if (zoom > VIEWER_MAX_ZOOM) zoom = VIEWER_MAX_ZOOM;
    if (zoom == old_zoom) return;
    int valid = rect.w >= 2 && rect.h >= 2;
    float old_dw = tab->pw * old_zoom;
    float old_dh = tab->ph * old_zoom;
    if (valid && old_dw <= rect.w && old_dh <= rect.h) {
        tab->cx = tab->pw / 2;
        tab->cy = tab->ph / 2;
    } else if (valid && mx >= 0 && my >= 0 && mx <= rect.w && my <= rect.h) {
        float ox = mx - rect.w / 2;
        float oy = my - rect.h / 2;
        float px = tab->cx + ox / old_zoom;
        float py = tab->cy + oy / old_zoom;
        tab->cx = px - ox / zoom;
        tab->cy = py - oy / zoom;
    } else {
        tab->cx = tab->pw / 2;
        tab->cy = tab->ph / 2;
    }
    tab->zoom = zoom;
    tab->fit = 3;
    viewer_clamp(tab, rect);
}

void viewer_zoom_center(doc_tab *tab, float factor) {
    viewer_zoom_at(tab, factor, -1, -1);
}

void viewer_canvas_single(cui_ctx *ui, app *a, doc_tab *t) {
    if (!t->ready || t->failed) {
        if (t->failed) {
            cui_alert(ui, T("This document could not be opened"), .tone = CUI_TONE_DANGER,
                      .description = t->error, .dismissible = false);
        } else {
            cui_skeleton_group(ui) { cui_skeleton(ui, CUI_FILL, 420); }
            cui_muted(ui, "Preparing viewer…");
        }
        return;
    }
    if (!t->size_known) {
        float w = 595, h = 842;
        if (jn_view_page_size(t->view, t->page, &w, &h).code == JN_OK && w > 0 && h > 0) {
            t->pw = w;
            t->ph = h;
            t->size_known = 1;
            t->cx = w / 2;
            t->cy = h / 2;
        }
    }
    fit_to_rect(t, t->last_rect);
    viewer_clamp(t, t->last_rect);
    float dpi = cui_dpi_scale(ui);
    float render_scale = t->zoom * dpi;
    if (render_scale > 8) render_scale = 8;
    viewer_ensure_texture(ui, a, t, t->page, render_scale);

    cui_push_id_int(ui, (int)t->doc_id + t->page * 100003);
    cui_id cid = cui_make_id(ui, "pagecanvas");
    paint_args args = {a, t, t->page, 0, t->zoom, t->cx, t->cy, render_scale};
    cui_canvas_result cr = cui_canvas(ui, "pagecanvas", CUI_FILL, CUI_FILL, paint_page, &args, sizeof args);
    t->last_rect = cr.rect;

    cui_wheel_region(ui, cid, cr.rect);
    cui_vec2 wheel;
    if (cui_wheel_take(ui, cid, &wheel) && wheel.y != 0) {
        float factor = powf(1.15f, wheel.y);
        viewer_zoom_at(t, factor, cr.mouse.x, cr.mouse.y);
    }

    if (cr.hovered && cui_mouse_down(ui, CUI_MOUSE_LEFT)) {
        if (!t->dragging) {
            t->dragging = true;
            t->fit = 3;   /* a drag is manual positioning; stop the fit modes recentering */
            t->last_mx = cr.mouse.x;
            t->last_my = cr.mouse.y;
        } else {
            float dx = cr.mouse.x - t->last_mx;
            float dy = cr.mouse.y - t->last_my;
            t->cx -= dx / t->zoom;
            t->cy -= dy / t->zoom;
            t->last_mx = cr.mouse.x;
            t->last_my = cr.mouse.y;
            viewer_clamp(t, cr.rect);
        }
    } else {
        t->dragging = false;
    }
    cui_pop_id(ui);
}

static void paint_continuous(cui_ctx *ui, cui_rect r, void *user) {
    paint_page(ui, r, user);
}

void viewer_canvas_continuous(cui_ctx *ui, app *a, doc_tab *t) {
    if (!t->ready) {
        if (!t->failed) cui_muted(ui, "Preparing viewer…");
        return;
    }
    if (!t->size_known) {
        float w = 595, h = 842;
        if (jn_view_page_size(t->view, t->page, &w, &h).code == JN_OK && w > 0 && h > 0) {
            t->pw = w;
            t->ph = h;
            t->size_known = 1;
            t->cx = w / 2;
            t->cy = h / 2;
        }
    }
    float width = t->last_rect.w > 100 ? t->last_rect.w : 800;
    float fit = (width - 32) / (t->pw > 0 ? t->pw : 595);
    if (fit <= 0.05f) fit = 0.05f;
    float height = (t->ph > 0 ? t->ph : 842) * fit + 28;
    if (height < 200) height = 200;
    if (height > 1400) height = 1400;

    cui_scroll(ui, .id = "continuous", .gap = 10) {
        int from = t->page - 1;
        int to = t->page + 4;
        if (from < 0) from = 0;
        if (to > t->pages) to = t->pages;
        for (int p = from; p < to; p++) {
            float rs = fit * cui_dpi_scale(ui);
            viewer_ensure_texture(ui, a, t, p, rs);
            cui_push_id_int(ui, p + 5000);
            paint_args args = {a, t, p, 1, fit, t->pw / 2, t->ph / 2, rs};
            cui_canvas_result cr = cui_canvas(ui, "cpage", CUI_FILL, CUI_PX(height), paint_continuous, &args,
                                              sizeof args);
            t->last_rect = (cui_rect){cr.rect.x, cr.rect.y, cr.rect.w, cr.rect.h};
            if (cr.clicked) {
                set_page(a, t, p);
                t->fit = 0;
            }
            cui_pop_id(ui);
        }
    }
}
