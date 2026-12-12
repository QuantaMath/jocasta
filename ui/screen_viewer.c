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
    if (tab->ready && tab->find[0] && tab->find_gen == 0) {
        // A reopen (or an Enter pressed before the view was ready) leaves the
        // query without a request; start it now that the view can serve it.
        tab->find_count = 0;
        tab->find_gen = jn_view_find_text(tab->view, tab->page, tab->find);
        tab->find_done = tab->find_gen == 0;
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

// Reopens the view so the original/edited path and the cached page textures
// are both rebuilt. The tab keeps its title, page and zoom.
static void viewer_reopen(cui_ctx *ui, app *a, doc_tab *t) {
    if (!t->view) return;
    jn_view *view = NULL;
    jn_status st = t->show_original ? jn_view_open_original(a->lib, t->doc_id, &view)
                                    : jn_view_open(a->lib, t->doc_id, &view);
    if (st.code != JN_OK) {
        app_status(a, st.msg);
        return;
    }
    jn_view_close(t->view);
    t->view = view;
    t->ready = 0;
    t->failed = 0;
    t->size_known = 0;
    viewer_drop_textures(ui, t);
    t->find_count = 0;
    t->find_gen = 0;
    t->find_done = true;
}

void set_page(app *a, doc_tab *t, int page) {
    (void)a;
    if (page < 0) page = 0;
    if (t->pages > 0 && page >= t->pages) page = t->pages - 1;
    t->page = page;
    t->find_count = 0;
    t->find_done = true;
    snprintf(t->goto_buf, sizeof t->goto_buf, "%d", page + 1);
}

static void meta_changed(app *a, doc_tab *t) {
    app_refresh_lists(a);
    app_refresh_preview(a, t->doc_id);
    app_trigger_search(a);
}

/* The dropdown appends to the same CSV the tag input shows, so one buffer
 * stays the source of truth for both controls. */
static bool append_tag(char *csv, size_t cap, const char *name) {
    char key[256];
    if (jn_normalize_tag(name, key, sizeof key).code != JN_OK || !key[0]) return false;
    const char *tags[JN_MAX_TAGS];
    int n = 0;
    app_split_tags(csv, tags, JN_MAX_TAGS, &n);
    for (int i = 0; i < n; i++) {
        char have[256];
        if (jn_normalize_tag(tags[i], have, sizeof have).code == JN_OK && strcmp(have, key) == 0)
            return false;
    }
    size_t len = strlen(csv);
    if (len + strlen(name) + 3 >= cap) return false;
    if (len) { csv[len++] = ','; csv[len++] = ' '; }
    snprintf(csv + len, cap - len, "%s", name);
    return true;
}

static void viewer_details_draw(cui_ctx *ui, app *a, doc_tab *t) {
    if (!t->meta_loaded && !t->meta_failed) {
        jn_doc doc;
        if (jn_get_doc(a->lib, t->doc_id, &doc).code == JN_OK) {
            snprintf(t->m_title, sizeof t->m_title, "%s", doc.title);
            snprintf(t->m_tags, sizeof t->m_tags, "%s", doc.tags);
            snprintf(t->m_date, sizeof t->m_date, "%s", doc.doc_date);
            snprintf(t->m_notes, sizeof t->m_notes, "%s", doc.notes);
            t->m_cat = doc.category_id;
            t->m_revision = 0;
            jn_get_edit(a->lib, t->doc_id, NULL, 0, &t->m_revision);
            t->m_size = doc.size_bytes;
            snprintf(t->m_added, sizeof t->m_added, "%s", doc.added_at);
            t->meta_loaded = true;
            t->meta_dirty = 0;
            memset(&t->tag_auto, 0, sizeof t->tag_auto);
            t->tag_auto.reset = true;
        } else {
            t->meta_failed = true;
        }
    }
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 12, .gap = 8,
               .scroll_y = true, .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
               .border_color = CUI_COLOR_BORDER, .radius = 10) {
        cui_label(ui, "Metadata");
        if (!t->meta_loaded) {
            cui_muted(ui, "Metadata unavailable.");
        } else {
            int pages = t->pages > 0 ? t->pages : 1;
            char num[32];
            i18n_number(pages, num, sizeof num);
            cui_textf(ui, "%s %s", num, T(pages == 1 ? "Page" : "pages"));
            if (t->m_size >= 1048576)
                cui_textf(ui, "%.1f MB", (double)t->m_size / (1024.0 * 1024.0));
            else if (t->m_size >= 1024)
                cui_textf(ui, "%.1f KB", (double)t->m_size / 1024.0);
            else if (t->m_size > 0) {
                i18n_number(t->m_size, num, sizeof num);
                cui_textf(ui, "%s B", num);
            }
            if (t->m_added[0]) {
                char added[64];
                cui_muted(ui, "Added");
                cui_textf(ui, "%s", format_date(t->m_added, added, sizeof added));
            }
            cui_separator(ui);

            int r = cui_input(ui, "vd-title", t->m_title, sizeof t->m_title, .label = T("Title"));
            if (r & CUI_CHANGED) t->meta_dirty |= 1u;
            if ((r & (CUI_SUBMITTED | CUI_BLURRED)) && (t->meta_dirty & 1u)) {
                jn_doc_patch patch = {0};
                patch.set_title = 1;
                patch.title = t->m_title;
                jn_status st = jn_update_doc(a->lib, t->doc_id, &patch);
                if (st.code == JN_OK) {
                    t->meta_dirty &= ~1u;
                    snprintf(t->title, sizeof t->title, "%.255s", t->m_title);
                    meta_changed(a, t);
                } else {
                    app_status(a, st.msg);
                }
            }

            r = cui_input(ui, "vd-date", t->m_date, sizeof t->m_date, .label = T("Document date"),
                          .placeholder = "YYYY-MM-DD");
            if (r & CUI_CHANGED) t->meta_dirty |= 2u;
            if ((r & (CUI_SUBMITTED | CUI_BLURRED)) && (t->meta_dirty & 2u)) {
                jn_doc_patch patch = {0};
                patch.set_doc_date = 1;
                patch.doc_date = t->m_date;
                jn_status st = jn_update_doc(a->lib, t->doc_id, &patch);
                if (st.code == JN_OK) {
                    t->meta_dirty &= ~2u;
                    meta_changed(a, t);
                } else {
                    app_status(a, st.msg);
                }
            }

            const char *const *items = NULL;
            int count = 0;
            jn_id *ids = NULL;
            categories_options(a, &items, &count, &ids, 1, T("Uncategorized"));
            int cat_index = index_of_id(ids, count, t->m_cat);
            if (cui_select(ui, "vd-cat", items, count, &cat_index, .label = T("Category"))) {
                t->m_cat = ids[cat_index];
                jn_status st = jn_assign_category(a->lib, t->doc_id, t->m_cat);
                if (st.code == JN_OK) {
                    meta_changed(a, t);
                } else {
                    app_status(a, st.msg);
                }
            }

            /* Same autocomplete as the edit dialog: chips commit on comma or
             * Enter, and the suggestions come from the library tag list. */
            if (tag_autocomplete_draw(ui, a, "vd", &t->tag_auto, t->m_tags, sizeof t->m_tags,
                                      "Tags")) {
                const char *tags[JN_MAX_TAGS];
                int n = 0;
                app_split_tags(t->m_tags, tags, JN_MAX_TAGS, &n);
                jn_status st = jn_set_tags(a->lib, t->doc_id, tags, n);
                if (st.code == JN_OK) {
                    t->meta_dirty &= ~8u;
                    meta_changed(a, t);
                } else {
                    app_status(a, st.msg);
                }
            }

            /* Pick a tag that already exists instead of typing it. The list
             * closes to a placeholder each frame so the control adds one tag
             * per pick; removal stays on the chips above. */
            if (a->ntags > 0) {
                static const char *tag_ptrs[JN_MAX_TAGS];
                for (int i = 0; i < a->ntags; i++) tag_ptrs[i] = a->tags[i].name;
                int picked = -1;
                if (cui_select(ui, "vd-tag-add", tag_ptrs, a->ntags, &picked,
                               .label = T("Add tag"), .placeholder = T("Select a tag"))) {
                    if (append_tag(t->m_tags, sizeof t->m_tags, a->tags[picked].name)) {
                        const char *tags[JN_MAX_TAGS];
                        int n = 0;
                        app_split_tags(t->m_tags, tags, JN_MAX_TAGS, &n);
                        jn_status st = jn_set_tags(a->lib, t->doc_id, tags, n);
                        if (st.code == JN_OK) {
                            t->meta_dirty &= ~8u;
                            t->tag_auto.reset = true;
                            meta_changed(a, t);
                        } else {
                            app_status(a, st.msg);
                        }
                    }
                }
            }

            r = cui_textarea(ui, "vd-notes", t->m_notes, sizeof t->m_notes, .label = T("Notes"),
                             .height = 120);
            if (r & CUI_CHANGED) t->meta_dirty |= 16u;
            if ((r & (CUI_SUBMITTED | CUI_BLURRED)) && (t->meta_dirty & 16u)) {
                jn_doc_patch patch = {0};
                patch.set_notes = 1;
                patch.notes = t->m_notes;
                jn_status st = jn_update_doc(a->lib, t->doc_id, &patch);
                if (st.code == JN_OK) {
                    t->meta_dirty &= ~16u;
                    meta_changed(a, t);
                } else {
                    app_status(a, st.msg);
                }
            }
        }
    }
}

void viewer_draw(cui_ctx *ui, app *a, doc_tab *t) {
    int nav_step = 0;
    // An edit finished: reopen so the view resolves the new render.
    if (t->reopen) {
        t->reopen = false;
        viewer_reopen(ui, a, t);
    }
    // The editor belongs to one document; follow the active tab.
    if (a->viewer_panel == 1 && a->edit_image_id != t->doc_id) {
        if (strncmp(t->mime, "image/", 6) == 0) edit_panel_open(a, t->doc_id);
        else a->viewer_panel = 0;
    }
    viewer_poll(t, a);
    float dpi = cui_dpi_scale(ui);
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 12, .gap = 8) {
            /* Toolbar */
            cui_row(ui, .gap = 6, .wrap = true) {
                if (cui_button(ui, "Library###viewer-back", .icon = CUI_ICON_CHEVRON_LEFT, .size = CUI_SIZE_SM))
                    a->active_tab = -1;
                if (a->view_mode != 3) {
                    int nav_idx = app_nav_index(a, t->doc_id);
                    if (cui_icon_button(ui, CUI_ICON_CHEVRON_LEFT, .size = CUI_SIZE_SM,
                                        .disabled = nav_idx <= 0, .tooltip = T("Previous document"),
                                        .shortcut = "["))
                        nav_step = -1;
                    if (cui_icon_button(ui, CUI_ICON_CHEVRON_RIGHT, .size = CUI_SIZE_SM,
                                        .disabled = nav_idx < 0 || nav_idx + 1 >= a->nhits,
                                        .tooltip = T("Next document"), .shortcut = "]"))
                        nav_step = 1;
                    if (nav_idx >= 0) {
                        char nav_label[96], nth[32], total[32];
                        i18n_number(nav_idx + 1, nth, sizeof nth);
                        i18n_number(a->nhits, total, sizeof total);
                        snprintf(nav_label, sizeof nav_label, "%s %s %s", nth, T("of"), total);
                        cui_muted(ui, nav_label);
                    }
                }
                if (cui_button(ui, "Details", .size = CUI_SIZE_SM, .selected = a->viewer_details,
                               .tooltip = T("Show document metadata"))) {
                    a->viewer_details = !a->viewer_details;
                    app_save_view_prefs(a);
                }
                cui_label(ui, t->title);
                cui_spacer(ui);
                if (cui_button(ui, "Fit width", .size = CUI_SIZE_SM, .selected = t->fit == 0,
                               .tooltip = T("Fit the page width")))
                    t->fit = 0;
                if (cui_button(ui, "Fit page", .size = CUI_SIZE_SM, .selected = t->fit == 1,
                               .tooltip = T("Fit the whole page"))) {
                    t->fit = 1;
                }
                if (cui_button(ui, "100%", .size = CUI_SIZE_SM, .selected = t->fit == 2)) {
                    t->fit = 2;
                }
                if (cui_icon_button(ui, CUI_ICON_ZOOM_OUT, .size = CUI_SIZE_SM, .tooltip = T("Zoom out")))
                    viewer_zoom_center(t, 0.85f);
                if (cui_icon_button(ui, CUI_ICON_ZOOM_IN, .size = CUI_SIZE_SM, .tooltip = T("Zoom in")))
                    viewer_zoom_center(t, 1.15f);
                if (cui_icon_button(ui, CUI_ICON_ROTATE_CCW, .size = CUI_SIZE_SM, .tooltip = T("Rotate 90°"))) {
                    t->rotation = (t->rotation + 90) % 360;
                    if (t->pw > 0 && t->ph > 0) {
                        float tmp = t->pw;
                        t->pw = t->ph;
                        t->ph = tmp;
                        t->cx = t->pw / 2;
                        t->cy = t->ph / 2;
                        viewer_clamp(t, t->last_rect);
                    }
                    viewer_drop_textures(ui, t);
                }
                bool cont = t->continuous;
                if (cui_checkbox(ui, T("Scroll"), &cont)) t->continuous = cont;
                if (strncmp(t->mime, "image/", 6) == 0 &&
                    cui_button(ui, "Edit", .icon = CUI_ICON_PENCIL, .size = CUI_SIZE_SM,
                               .selected = a->viewer_details && a->viewer_panel == 1 &&
                                           a->edit_image_id == t->doc_id,
                               .tooltip = T("Crop, enhance and clear shadows"))) {
                    if (a->viewer_panel == 1 && a->viewer_details && a->edit_image_id == t->doc_id) {
                        a->viewer_panel = 0;
                    } else {
                        edit_panel_open(a, t->doc_id);
                    }
                    app_save_view_prefs(a);
                }
                if (t->m_revision > 0) {
                    bool original = t->show_original;
                    if (cui_checkbox(ui, T("Original"), &original)) {
                        t->show_original = original;
                        // The view is pinned to a path at open time; reopen so
                        // the override resolves to the other file.
                        viewer_reopen(ui, a, t);
                    }
                    if (cui_button(ui, "Revert", .icon = CUI_ICON_UNDO_2, .size = CUI_SIZE_SM,
                                   .tooltip = T("Go back to the untouched original"))) {
                        uint64_t gen = 0;
                        jn_status st = jn_revert_edit(a->lib, t->doc_id, &gen);
                        if (st.code == JN_OK) app_notify(a, T("Reverting…"), CUI_TONE_NEUTRAL);
                        else app_notify(a, st.msg, CUI_TONE_DANGER);
                    }
                }
                if (cui_button(ui, "Copy text", .icon = CUI_ICON_COPY, .size = CUI_SIZE_SM,
                               .tooltip = T("Copy this page's text"))) {
                    uint64_t gen = jn_view_request_page_text(t->view, t->page);
                    if (gen) {
                        t->copy_gen = gen;
                        app_status(a, T("Copying…"));
                    } else {
                        app_notify(a, T("Could not copy page text"), CUI_TONE_WARNING);
                    }
                }
                if (cui_button(ui, "Print", .icon = CUI_ICON_PRINTER, .size = CUI_SIZE_SM,
                               .tooltip = T("Print this document (Ctrl P)"), .shortcut = "Ctrl P"))
                    dialog_open_print_doc(a, t->doc_id);
            }

            cui_row(ui, .gap = 8) {
                if (cui_icon_button(ui, CUI_ICON_CHEVRON_LEFT, .disabled = t->page <= 0, .tooltip = T("Previous page")))
                    set_page(a, t, t->page - 1);
                int go = cui_input(ui, "goto", t->goto_buf, sizeof t->goto_buf, .width = CUI_PX(64),
                                   .size = CUI_SIZE_SM);
                if (go & CUI_SUBMITTED) set_page(a, t, atoi(t->goto_buf) - 1);
                cui_secondary(ui, "of");
                char page_total[32];
                i18n_number(t->pages > 0 ? t->pages : 1, page_total, sizeof page_total);
                cui_textf(ui, "%s", page_total);
                if (cui_icon_button(ui, CUI_ICON_CHEVRON_RIGHT,
                                    .disabled = t->pages > 0 && t->page >= t->pages - 1,
                                    .tooltip = T("Next page")))
                    set_page(a, t, t->page + 1);
                cui_spacer(ui);
                int changed = cui_search(ui, "find", t->find, sizeof t->find, .width = CUI_PX(240),
                                         .placeholder = T("Find in document"), .size = CUI_SIZE_SM);
                if ((changed & CUI_SUBMITTED) && t->find[0] && t->page >= 0) {
                    t->find_count = 0;
                    t->find_gen = jn_view_find_text(t->view, t->page, t->find);
                    if (t->find_gen) {
                        t->find_done = false;
                    } else {
                        t->find_done = true;
                        app_status(a, T("Search is not ready yet"));
                    }
                }
                if (t->find[0]) {
                    if (t->find_done) {
                        char hits[32];
                        i18n_number(t->find_count, hits, sizeof hits);
                        cui_textf(ui, "%s %s", hits, T(t->find_count == 1 ? "hit" : "hits"));
                    } else {
                        cui_secondary(ui, "searching…");
                    }
                }
            }

            if (a->viewer_details && a->viewer_panel == 1 && a->edit_image_id == t->doc_id)
                edit_panel_stage(ui, a, t);
            else if (t->continuous) {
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
                            char label[32];
                            i18n_number(i + 1, label, sizeof label);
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
        if (a->viewer_details) {
            cui_column(ui, .width = CUI_PX(320), .height = CUI_FILL, .gap = 8) {
                const char *tabs[2] = {T("Metadata"), T("Edit")};
                int panel = a->viewer_panel;
                if (cui_segmented(ui, "viewer-panel", tabs, 2, &panel, .full_width = true) &&
                    panel != a->viewer_panel) {
                    a->viewer_panel = panel;
                    if (panel == 1) {
                        if (strncmp(t->mime, "image/", 6) == 0) edit_panel_open(a, t->doc_id);
                        else app_notify(a, T("Only images can be edited"), CUI_TONE_WARNING);
                    }
                }
                if (a->viewer_panel == 1 && a->edit_image_id == t->doc_id) edit_panel_draw(ui, a, t);
                else viewer_details_draw(ui, a, t);
            }
        }
    }
    if (nav_step) app_nav_doc(a, nav_step);
}
