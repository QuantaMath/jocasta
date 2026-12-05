#include "ui.h"

#include <math.h>

void viewer_poll(doc_tab *tab, app *a) {
    (void)a;
    if (!tab->view) return;
    if (!tab->ready && !tab->failed) {
        int pages = 0, ready = 0, failed = 0;
        char error[256] = {0};
        jn_view_info(tab->view, &pages, &ready, &failed, error, sizeof error);
        if (ready) {
            tab->ready = 1;
            tab->pages = pages > 0 ? pages : 1;
        }
        if (failed) {
            tab->failed = 1;
            snprintf(tab->error, sizeof tab->error, "%s", error);
        }
    }
    if (tab->ready && !tab->size_known) {
        float w = 0, h = 0;
        if (jn_view_page_size(tab->view, tab->page, &w, &h).code == JN_OK && w > 0 && h > 0) {
            tab->pw = w;
            tab->ph = h;
            tab->size_known = 1;
            tab->cx = w / 2;
            tab->cy = h / 2;
        }
    }
    if (!tab->find_done) {
        jn_rect hits[JN_FIND_HITS];
        int n = jn_view_find_hits(tab->view, hits, JN_FIND_HITS);
        if (n >= 0) {
            tab->find_count = n;
            for (int i = 0; i < n && i < JN_FIND_HITS; i++) tab->hits[i] = hits[i];
            tab->find_done = true;
        }
    }
}

static void set_page(app *a, doc_tab *t, int page) {
    (void)a;
    if (page < 0) page = 0;
    if (t->pages > 0 && page >= t->pages) page = t->pages - 1;
    t->page = page;
    t->find_count = 0;
    t->find_done = true;
    snprintf(t->goto_buf, sizeof t->goto_buf, "%d", page + 1);
}

void viewer_draw(cui_ctx *ui, app *a, doc_tab *t) {
    int close_tab = -1;
    viewer_poll(t, a);
    float dpi = cui_dpi_scale(ui);
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 12, .gap = 8) {
        /* Toolbar */
        cui_row(ui, .gap = 6, .wrap = true) {
            if (cui_button(ui, "Library###viewer-back", .icon = CUI_ICON_CHEVRON_LEFT, .size = CUI_SIZE_SM))
                a->active_tab = -1;
            cui_label(ui, t->title);
            cui_spacer(ui);
            if (cui_button(ui, "Fit width", .size = CUI_SIZE_SM, .selected = t->fit == 0,
                           .tooltip = "Fit the page width")) {
                t->fit = 0;
                t->size_known = 1;
            }
            if (cui_button(ui, "Fit page", .size = CUI_SIZE_SM, .selected = t->fit == 1,
                           .tooltip = "Fit the whole page")) {
                t->fit = 1;
            }
            if (cui_button(ui, "100%", .size = CUI_SIZE_SM, .selected = t->fit == 2)) {
                t->fit = 2;
            }
            if (cui_icon_button(ui, CUI_ICON_ZOOM_OUT, .size = CUI_SIZE_SM, .tooltip = "Zoom out")) {
                t->zoom *= 0.85f;
                if (t->zoom < 0.08f) t->zoom = 0.08f;
                t->fit = 3;
            }
            if (cui_icon_button(ui, CUI_ICON_ZOOM_IN, .size = CUI_SIZE_SM, .tooltip = "Zoom in")) {
                t->zoom *= 1.15f;
                if (t->zoom > 12.0f) t->zoom = 12.0f;
                t->fit = 3;
            }
            if (cui_icon_button(ui, CUI_ICON_ROTATE_CCW, .size = CUI_SIZE_SM, .tooltip = "Rotate 90°")) {
                t->rotation = (t->rotation + 90) % 360;
                viewer_drop_textures(ui, t);
            }
            bool cont = t->continuous;
            if (cui_checkbox(ui, "Scroll", &cont)) t->continuous = cont;
            if (strncmp(t->mime, "image/", 6) == 0 &&
                cui_button(ui, "Edit", .icon = CUI_ICON_PENCIL, .size = CUI_SIZE_SM,
                           .tooltip = "Crop, enhance and clear shadows")) {
                dialog_open_image_edit(a, t->doc_id);
            }
            if (cui_button(ui, "Copy text", .icon = CUI_ICON_COPY, .size = CUI_SIZE_SM,
                           .tooltip = "Copy this page's text")) {
                uint64_t gen = jn_view_request_page_text(t->view, t->page);
                if (gen) {
                    t->copy_gen = gen;
                    app_status(a, "Copying…");
                } else {
                    app_notify(a, "Could not copy page text", CUI_TONE_WARNING);
                }
            }
            if (cui_button(ui, "Print", .icon = CUI_ICON_PRINTER, .size = CUI_SIZE_SM,
                           .tooltip = "Print this document (Ctrl P)", .shortcut = "Ctrl P"))
                dialog_open_print_doc(a, t->doc_id);
            if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = "Close tab"))
                close_tab = (int)(t - a->tabs);   /* defer: the canvas below still uses t */
        }

        cui_row(ui, .gap = 8) {
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_LEFT, .disabled = t->page <= 0, .tooltip = "Previous page"))
                set_page(a, t, t->page - 1);
            int go = cui_input(ui, "goto", t->goto_buf, sizeof t->goto_buf, .width = CUI_PX(64),
                               .size = CUI_SIZE_SM);
            if (go & CUI_SUBMITTED) set_page(a, t, atoi(t->goto_buf) - 1);
            cui_secondary(ui, "of");
            cui_textf(ui, "%d", t->pages > 0 ? t->pages : 1);
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_RIGHT,
                                .disabled = t->pages > 0 && t->page >= t->pages - 1,
                                .tooltip = "Next page"))
                set_page(a, t, t->page + 1);
            cui_spacer(ui);
            int changed = cui_search(ui, "find", t->find, sizeof t->find, .width = CUI_PX(240),
                                     .placeholder = "Find in document", .size = CUI_SIZE_SM);
            if ((changed & CUI_SUBMITTED) && t->find[0] && t->page >= 0) {
                t->find_gen = jn_view_find_text(t->view, t->page, t->find);
                t->find_done = false;
                t->find_count = 0;
            }
            if (t->find[0]) {
                if (t->find_done) cui_textf(ui, "%d hit%s", t->find_count, t->find_count == 1 ? "" : "s");
                else cui_secondary(ui, "searching…");
            }
        }

        if (t->continuous) {
            viewer_canvas_continuous(ui, a, t);
        } else {
            viewer_canvas_single(ui, a, t);
        }

        /* Page strip: a compact, lazy thumbnail substitute with page numbers. */
        if (t->pages > 1) {
            int count = t->pages > 12 ? 12 : t->pages;
            int start = t->page - count / 2;
            if (start < 0) start = 0;
            if (start + count > t->pages) start = t->pages - count;
            cui_scroll(ui, .id = "pages", .horizontal = true, .gap = 4, .fade_edges = true, .height = CUI_PX(52)) {
                cui_row(ui, .gap = 4) {
                    for (int i = start; i < start + count; i++) {
                        char label[16];
                        snprintf(label, sizeof label, "%d", i + 1);
                        if (cui_button(ui, label, .size = CUI_SIZE_SM, .selected = i == t->page,
                                       .variant = i == t->page ? CUI_BUTTON_PRIMARY : CUI_BUTTON_GHOST))
                            set_page(a, t, i);
                    }
                }
            }
        }

        cui_row(ui, .gap = 12) {
            cui_muted(ui, t->error[0] ? t->error : "");
            cui_spacer(ui);
            if (t->mime[0]) cui_muted(ui, file_kind(t->mime));
            cui_textf(ui, "%.0f%%", t->zoom * 100.0f);
            if (t->size_known) cui_textf(ui, "· %.0f × %.0f pt", t->pw, t->ph);
            if (dpi > 1.01f) cui_textf(ui, "· %.1fx display", dpi);
        }
    }
    if (close_tab >= 0) app_close_tab(a, close_tab);
}
