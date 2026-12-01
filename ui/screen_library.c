#include "ui.h"

#include <math.h>

static const char *const k_mode_names[] = {"All", "Inbox", "Recent", "Trash"};

static void sidebar_draw(cui_ctx *ui, app *a) {
    cui_column(ui, .width = CUI_PX(226), .height = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
               .pad = 10, .gap = 2, .scroll_y = true) {
        cui_nav_section(ui, "Library");
        if (cui_nav_item(ui, "All documents", .icon = CUI_ICON_LAYERS,
                         .selected = a->screen == 0 && a->view_mode == 0 && !a->cat_filter && !a->tag_filter)) {
            a->screen = 0;
            a->active_tab = -1;
            a->view_mode = 0;
            a->cat_filter = 0;
            a->tag_filter = 0;
            a->offset = 0;
            app_trigger_search(a);
        }
        if (cui_nav_item(ui, "Inbox", .icon = CUI_ICON_INBOX,
                         .selected = a->active_tab < 0 && a->view_mode == 1)) {
            a->screen = 0;
            a->active_tab = -1;
            a->view_mode = 1;
            a->cat_filter = 0;
            a->tag_filter = 0;
            a->offset = 0;
            app_trigger_search(a);
        }
        if (cui_nav_item(ui, "Recent", .icon = CUI_ICON_CLOCK,
                         .selected = a->active_tab < 0 && a->view_mode == 2)) {
            a->screen = 0;
            a->active_tab = -1;
            a->view_mode = 2;
            a->cat_filter = 0;
            a->tag_filter = 0;
            a->offset = 0;
            app_trigger_search(a);
        }
        if (cui_nav_item(ui, "Trash", .icon = CUI_ICON_TRASH_2,
                         .selected = a->active_tab < 0 && a->view_mode == 3)) {
            a->screen = 0;
            a->active_tab = -1;
            a->view_mode = 3;
            a->cat_filter = 0;
            a->tag_filter = 0;
            a->offset = 0;
            app_trigger_search(a);
        }
        if (cui_nav_item(ui, "Storage", .icon = CUI_ICON_DATABASE,
                         .selected = a->active_tab < 0 && a->screen == 1)) {
            a->screen = 1;
            a->active_tab = -1;
            app_reload_storage(a);
        }

        cui_nav_section(ui, "Categories");
        for (int i = 0; i < a->ncats; i++) {
            char label[300];
            int depth = 0;
            jn_id parent = a->cats[i].parent_id;
            for (int guard = 0; guard < 6 && parent; guard++) {
                depth++;
                jn_id next = 0;
                for (int k = 0; k < a->ncats; k++)
                    if (a->cats[k].id == parent) { next = a->cats[k].parent_id; break; }
                parent = next;
            }
            char pad[32] = "";
            for (int d = 0; d < depth && d < 6; d++) strcat(pad, "    ");
            snprintf(label, sizeof label, "%s%s", pad, a->cats[i].name);
            char badge[24];
            snprintf(badge, sizeof badge, "%d", a->cats[i].document_count);
            if (cui_nav_item(ui, label, .icon = depth ? CUI_ICON_FOLDER_OPEN : CUI_ICON_FOLDER,
                             .badge = badge,
                             .selected = a->cat_filter == a->cats[i].id && a->view_mode == 0)) {
                a->screen = 0;
                a->active_tab = -1;
                a->cat_filter = a->cats[i].id;
                a->tag_filter = 0;
                a->view_mode = 0;
                a->offset = 0;
                app_trigger_search(a);
            }
        }
        if (cui_button(ui, "New category", .icon = CUI_ICON_PLUS, .variant = CUI_BUTTON_GHOST,
                       .size = CUI_SIZE_SM, .full_width = true))
            a->dlg_newcat = true;

        cui_nav_section(ui, "Tags");
        for (int i = 0; i < a->ntags; i++) {
            char badge[24];
            snprintf(badge, sizeof badge, "%d", a->tags[i].document_count);
            if (cui_nav_item(ui, a->tags[i].name, .icon = CUI_ICON_TAG, .badge = badge,
                             .selected = a->tag_filter == a->tags[i].id && a->view_mode == 0)) {
                a->screen = 0;
                a->active_tab = -1;
                a->tag_filter = a->tags[i].id;
                a->cat_filter = 0;
                a->view_mode = 0;
                a->offset = 0;
                app_trigger_search(a);
            }
        }
        if (a->ntags == 0) cui_muted(ui, "Tags appear as you add them.");
    }
}

static void preview_draw(cui_ctx *ui, app *a) {
    cui_column(ui, .width = CUI_PX(336), .height = CUI_FILL, .pad = 16, .gap = 12, .scroll_y = true,
               .bg = CUI_COLOR_SURFACE) {
        if (!a->has_preview || !a->preview_id) {
            cui_spacer(ui);
            cui_empty_state(ui, "Nothing selected", .icon = CUI_ICON_EYE,
                            .description = "Select a document to see its details and preview.");
            cui_spacer(ui);
            return;
        }
        cui_row(ui, .gap = 8) {
            cui_icon(ui, file_icon(a->preview.mime), 22, CUI_COLOR_ACCENT);
            cui_column(ui, .gap = 2, .width = CUI_FILL) {
                cui_text(ui, a->preview.title, .font = CUI_FONT_MEDIUM, .size = 17, .nowrap = true);
                cui_muted(ui, file_kind(a->preview.mime));
            }
        }
        int tw = 0, th = 0;
        cui_texture tex = app_thumb_texture(ui, a, a->preview.id, 300, &tw, &th);
        if (tex) {
            cui_image(ui, tex, .width = CUI_FILL, .height = CUI_PX(220), .radius = 10);
        } else {
            cui_skeleton_group(ui) {
                cui_skeleton(ui, CUI_FILL, 200);
            }
        }
        char buf[128];
        cui_column(ui, .gap = 6) {
            cui_row(ui, .gap = 8) {
                cui_muted(ui, "Size");
                cui_spacer(ui);
                cui_text(ui, format_size(a->preview.size_bytes, buf, sizeof buf));
            }
            if (a->preview.page_count > 0) {
                cui_row(ui, .gap = 8) {
                    cui_muted(ui, "Pages");
                    cui_spacer(ui);
                    cui_textf(ui, "%d", a->preview.page_count);
                }
            }
            if (a->preview.width > 0) {
                cui_row(ui, .gap = 8) {
                    cui_muted(ui, "Dimensions");
                    cui_spacer(ui);
                    cui_textf(ui, "%d × %d", a->preview.width, a->preview.height);
                }
            }
            cui_row(ui, .gap = 8) {
                cui_muted(ui, "Added");
                cui_spacer(ui);
                cui_text(ui, format_date(a->preview.added_at, buf, sizeof buf));
            }
            cui_row(ui, .gap = 8) {
                cui_muted(ui, "Category");
                cui_spacer(ui);
                cui_text(ui, a->preview.category_name[0] ? a->preview.category_name : "Uncategorized");
            }
        }
        if (a->preview.tags[0]) {
            cui_label(ui, "Tags");
            cui_row(ui, .gap = 6, .wrap = true) {
                char tags[1024];
                snprintf(tags, sizeof tags, "%s", a->preview.tags);
                char *save = NULL;
                for (char *t = strtok_r(tags, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
                    while (*t == ' ') t++;
                    cui_badge(ui, t, .tone = CUI_TONE_NEUTRAL);
                }
            }
        }
        if (a->preview.notes[0]) {
            cui_label(ui, "Notes");
            cui_text(ui, a->preview.notes);
        }
        cui_row(ui, .gap = 8) {
            if (cui_button(ui, "Open", .variant = CUI_BUTTON_PRIMARY, .icon = CUI_ICON_EYE)) {
                if (a->preview.trashed) app_notify(a, "Restore the document before opening it", CUI_TONE_WARNING);
                else app_open_doc(a, a->preview_id);
            }
            if (cui_button(ui, "Edit###preview-edit", .icon = CUI_ICON_PENCIL)) dialog_open_edit(a, a->preview_id);
        }
        if (a->preview.trashed) {
            if (cui_button(ui, "Restore", .icon = CUI_ICON_UNDO_2, .full_width = true)) {
                jn_status st = jn_restore_doc(a->lib, a->preview_id);
                if (st.code == JN_OK) {
                    app_notify(a, "Document restored", CUI_TONE_SUCCESS);
                    app_refresh_preview(a, a->preview_id);
                    app_trigger_search(a);
                } else app_status(a, st.msg);
            }
        } else if (cui_button(ui, "Move to trash", .icon = CUI_ICON_TRASH_2, .variant = CUI_BUTTON_DANGER,
                              .full_width = true)) {
            char tags[1024];
            snprintf(tags, sizeof tags, "%s", a->preview.tags);
            app_push_undo(a, 1, a->preview_id, a->preview.category_id, tags);
            jn_status st = jn_trash_doc(a->lib, a->preview_id);
            if (st.code == JN_OK) {
                app_notify(a, "Moved to trash", CUI_TONE_NEUTRAL);
                a->toast_action[0] = 'U'; a->toast_action[1] = 'n'; a->toast_action[2] = 'd';
                a->toast_action[3] = 'o'; a->toast_action[4] = '\0';
                app_refresh_preview(a, a->preview_id);
                app_trigger_search(a);
            } else app_status(a, st.msg);
        }
    }
}

static void grid_cell(cui_ctx *ui, app *a, int index) {
    jn_hit *hit = &a->hits[index];
    cui_push_id_int(ui, index);
    bool selected = a->selected[index];
    bool clicked = cui_card_begin(ui, &(cui_card_opts){.width = CUI_PX(168), .height = CUI_PX(224),
                                                       .pad = 8, .gap = 6, .selected = selected,
                                                       .hoverable = true});
    if (cui_checkbox(ui, "", &a->selected[index])) {
        a->cursor = index;
        a->sel_anchor = index;
        app_refresh_preview(a, hit->id);
    }
    int tw = 0, th = 0;
    cui_texture tex = app_thumb_texture(ui, a, hit->id, 140, &tw, &th);
    if (tex) cui_image(ui, tex, .width = CUI_FILL, .height = CUI_PX(118), .radius = 8);
    else cui_skeleton(ui, CUI_FILL, 118);
    cui_text(ui, hit->title, .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
    cui_muted(ui, file_kind(hit->mime));
    cui_card_end(ui);
    if (clicked) {
        app_select_click(a, index, cui_key_mods(ui));
        app_refresh_preview(a, hit->id);
        double now = cui_time(ui);
        if (a->last_click_id == hit->id && now - a->last_click_at < 0.4) app_open_doc(a, hit->id);
        a->last_click_id = hit->id;
        a->last_click_at = now;
    }
    cui_pop_id(ui);
}

static void center_draw(cui_ctx *ui, app *a) {
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 14, .gap = 10) {
        cui_row(ui, .gap = 10) {
            char heading[300];
            if (a->tag_filter) {
                const char *name = "Tag";
                for (int i = 0; i < a->ntags; i++)
                    if (a->tags[i].id == a->tag_filter) name = a->tags[i].name;
                snprintf(heading, sizeof heading, "Tag: %s", name);
            } else if (a->cat_filter) {
                const char *name = "Category";
                for (int i = 0; i < a->ncats; i++)
                    if (a->cats[i].id == a->cat_filter) name = a->cats[i].name;
                snprintf(heading, sizeof heading, "%s", name);
            } else {
                snprintf(heading, sizeof heading, "%s", k_mode_names[a->view_mode]);
            }
            cui_heading(ui, heading, 2);
            cui_spacer(ui);
            if (a->importing)
                cui_badge(ui, "Importing…", .tone = CUI_TONE_INFO);
            if (cui_button(ui, "Create PDF", .icon = CUI_ICON_IMAGE, .variant = CUI_BUTTON_GHOST,
                           .tooltip = "Create a PDF from images (Ctrl Shift P)"))
                dialog_open_scan(a);
            if (cui_button(ui, "Import", .icon = CUI_ICON_UPLOAD, .variant = CUI_BUTTON_PRIMARY,
                           .shortcut = "Ctrl O")) {
                a->dlg_about = false;
                char path[1024];
                if (cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_OPEN, .title = "Import documents"}, path, sizeof path)) {
                    const char *paths[] = {path};
                    uint64_t batch = 0;
                    jn_status st = jn_import_paths(a->lib, paths, 1, 0, &batch);
                    if (st.code == JN_OK) {
                        a->batch = batch;
                        a->importing = true;
                        a->imp_cur = 0;
                        a->imp_total = 1;
                        snprintf(a->imp_msg, sizeof a->imp_msg, "%s", path);
                        app_status(a, "Import queued");
                    } else app_status(a, st.msg);
                }
            }
        }
        cui_row(ui, .gap = 8) {
            if (a->focus_search) {
                cui_focus_id(ui, cui_make_id(ui, "search"));
                a->focus_search = false;
            }
            int changed = cui_search(ui, "search", a->search_text, sizeof a->search_text,
                                     .placeholder = "Search words, \"phrases\", tag:name, type:pdf, size:>5mb",
                                     .size = CUI_SIZE_MD, .width = CUI_FILL);
            if (changed & CUI_CHANGED) {
                snprintf(a->q, sizeof a->q, "%s", a->search_text);
                a->offset = 0;
                app_trigger_search(a);
            }
            if (cui_icon_button(ui, a->grid_mode ? CUI_ICON_LIST : CUI_ICON_GRID_3X3,
                                .tooltip = a->grid_mode ? "List view" : "Thumbnail grid")) {
                a->grid_mode = !a->grid_mode;
            }
        }
        if (a->cat_filter || a->tag_filter || a->view_mode != 0) {
            cui_row(ui, .gap = 6) {
                if (a->cat_filter) {
                    bool selected = true;
                    if (cui_chip(ui, "Category filter", &selected, .icon = CUI_ICON_FOLDER)) {
                        a->cat_filter = 0;
                        a->offset = 0;
                        app_trigger_search(a);
                    }
                }
                if (a->tag_filter) {
                    bool selected = true;
                    if (cui_chip(ui, "Tag filter", &selected, .icon = CUI_ICON_TAG)) {
                        a->tag_filter = 0;
                        a->offset = 0;
                        app_trigger_search(a);
                    }
                }
                if (a->view_mode != 0) {
                    bool selected = true;
                    if (cui_chip(ui, k_mode_names[a->view_mode], &selected)) {
                        a->view_mode = 0;
                        a->offset = 0;
                        app_trigger_search(a);
                    }
                }
                cui_spacer(ui);
                static const char *const sorts[] = {"Relevance", "Added", "Title", "Size", "Date"};
                if (cui_select(ui, "sort", sorts, 5, &a->sort_mode, .width = CUI_PX(140))) {
                    a->offset = 0;
                    app_trigger_search(a);
                }
            }
        }
        if (a->nhits == 0 && !a->importing) {
            cui_spacer(ui);
            int dropped = cui_dropzone(ui, "import-zone", .title = "Drop files to import",
                                       .description = "PDF, images, text and any other file is stored safely",
                                       .height = 200);
            if (dropped > 0) {
                const char *paths[64];
                int n = dropped < 64 ? dropped : 64;
                for (int i = 0; i < n; i++) paths[i] = cui_dropped_file(ui, i);
                uint64_t batch = 0;
                if (jn_import_paths(a->lib, paths, n, 0, &batch).code == JN_OK) {
                    a->batch = batch;
                    a->importing = true;
                    a->imp_cur = 0;
                    a->imp_total = n;
                    snprintf(a->imp_msg, sizeof a->imp_msg, "%d file(s)", n);
                }
            } else if (dropped < 0) {
                char path[1024];
                if (cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_OPEN, .title = "Import documents"}, path, sizeof path)) {
                    const char *paths[] = {path};
                    uint64_t batch = 0;
                    if (jn_import_paths(a->lib, paths, 1, 0, &batch).code == JN_OK) {
                        a->batch = batch;
                        a->importing = true;
                        a->imp_cur = 0;
                        a->imp_total = 1;
                    }
                }
            }
            cui_spacer(ui);
        } else if (a->grid_mode) {
            cui_scroll(ui, .id = "grid", .gap = 10, .fade_edges = true) {
                for (int start = 0; start < a->nhits; start += 3) {
                    cui_row(ui, .gap = 10) {
                        for (int i = start; i < start + 3 && i < a->nhits; i++) grid_cell(ui, a, i);
                    }
                }
            }
        } else {
            static const cui_grid_column columns[] = {
                {"Title", 300, CUI_TEXT_LEFT, true, false, 0, false},
                {"Type", 76, CUI_TEXT_LEFT, false, false, 2, false},
                {"Category", 130, CUI_TEXT_LEFT, false, false, 3, false},
                {"Tags", 150, CUI_TEXT_LEFT, false, false, 4, false},
                {"Added", 102, CUI_TEXT_LEFT, false, false, 5, false},
                {"Size", 80, CUI_TEXT_RIGHT, false, false, 6, false},
            };
            int first = 0, last = 0;
            if (cui_data_grid_begin(ui, "documents", columns, 6, a->nhits, &first, &last,
                                    .selected = a->selected, .striped = true, .cursor = &a->cursor,
                                    .anchor = &a->sel_anchor)) {
                for (int r = first; r < last; r++) {
                    cui_push_id_int(ui, r);
                    bool clicked = cui_data_grid_row(ui, r);
                    jn_hit *hit = &a->hits[r];
                    cui_data_grid_cell_text(ui, hit->title);
                    cui_data_grid_cell_text(ui, file_kind(hit->mime));
                    cui_data_grid_cell_text(ui, hit->category_name);
                    cui_data_grid_cell_text(ui, hit->tags);
                    char date[32];
                    cui_data_grid_cell_text(ui, format_date(hit->added_at, date, sizeof date));
                    char size[32];
                    cui_data_grid_cell_text(ui, format_size(hit->size_bytes, size, sizeof size));
                    if (clicked) {
                        app_refresh_preview(a, hit->id);
                        double now = cui_time(ui);
                        if (a->last_click_id == hit->id && now - a->last_click_at < 0.4)
                            app_open_doc(a, hit->id);
                        a->last_click_id = hit->id;
                        a->last_click_at = now;
                    }
                    cui_pop_id(ui);
                }
                cui_data_grid_end(ui);
            }
        }

        if (a->importing) {
            float value = a->imp_total > 0 ? (float)a->imp_cur / (float)a->imp_total : 0;
            if (a->imp_total == 0) {
                cui_progress(ui, 0, .indeterminate = true, .label = "Importing");
            } else {
                cui_progress(ui, value, .label = "Importing", .show_value = true);
            }
            cui_muted(ui, a->imp_msg);
        }

        cui_row(ui, .gap = 8) {
            cui_muted(ui, "");
            char count[128];
            int page = a->limit ? a->offset / a->limit + 1 : 1;
            int pages = a->limit ? (a->total + a->limit - 1) / a->limit : 1;
            if (pages < 1) pages = 1;
            snprintf(count, sizeof count, "%d%s document%s · page %d of %d", a->total,
                     a->total_capped ? "+" : "", a->total == 1 && !a->total_capped ? "" : "s", page, pages);
            cui_secondary(ui, count);
            cui_spacer(ui);
            int nsel = app_selected_count(a);
            if (nsel > 0) {
                char badge[64];
                if (nsel == a->nhits) snprintf(badge, sizeof badge, "All %d selected", nsel);
                else snprintf(badge, sizeof badge, "%d selected", nsel);
                cui_badge(ui, badge, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                int nimg = 0;
                for (int i = 0; i < a->nhits; i++)
                    if (a->selected[i] && strncmp(a->hits[i].mime, "image/", 6) == 0) nimg++;
                if (nimg > 0 && cui_button(ui, "Create PDF", .icon = CUI_ICON_IMAGE, .size = CUI_SIZE_SM,
                                           .tooltip = "Create a PDF from the selected images")) {
                    jn_id ids[JN_MAX_HITS];
                    int n = 0;
                    for (int i = 0; i < a->nhits; i++)
                        if (a->selected[i]) ids[n++] = a->hits[i].id;
                    dialog_open_scan_docs(a, ids, n);
                }
                if (cui_button(ui, "Print", .icon = CUI_ICON_PRINTER, .size = CUI_SIZE_SM,
                               .tooltip = "Print selection (Ctrl P)"))
                    dialog_open_print(a);
                if (cui_button(ui, "Edit###bulk-edit", .icon = CUI_ICON_PENCIL, .size = CUI_SIZE_SM,
                               .tooltip = "Edit selection"))
                    dialog_open_bulk(a);
                if (cui_button(ui, "Trash", .icon = CUI_ICON_TRASH_2, .variant = CUI_BUTTON_DANGER,
                               .size = CUI_SIZE_SM, .tooltip = "Move selection to trash (Delete)")) {
                    jn_id trashed_ids[JN_MAX_HITS];
                    int trashed = 0;
                    for (int i = 0; i < a->nhits; i++)
                        if (a->selected[i] && jn_trash_doc(a->lib, a->hits[i].id).code == JN_OK)
                            trashed_ids[trashed++] = a->hits[i].id;
                    if (trashed) {
                        app_push_undo_many(a, trashed_ids, trashed);
                        char msg[128];
                        snprintf(msg, sizeof msg, "%d document(s) moved to trash", trashed);
                        app_notify(a, msg, CUI_TONE_NEUTRAL);
                        snprintf(a->toast_action, sizeof a->toast_action, "Undo");
                        app_trigger_search(a);
                        app_refresh_lists(a);
                    }
                }
                if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = "Clear selection")) {
                    app_select_all(a, false);
                    app_refresh_preview(a, a->preview_id);
                }
            }
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_LEFT, .disabled = a->offset == 0,
                                .tooltip = "Previous page")) {
                a->offset = a->offset > 0 ? a->offset - a->limit : 0;
                if (a->offset < 0) a->offset = 0;
                app_trigger_search(a);
            }
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_RIGHT,
                                .disabled = a->offset + a->limit >= a->total,
                                .tooltip = "Next page")) {
                if (a->offset + a->limit < a->total) a->offset += a->limit;
                app_trigger_search(a);
            }
        }
    }
}

void library_draw(cui_ctx *ui, app *a) {
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        if (a->show_sidebar) sidebar_draw(ui, a);
        center_draw(ui, a);
        if (a->show_preview) preview_draw(ui, a);
    }
}

cui_texture app_thumb_texture(cui_ctx *ui, app *a, jn_id id, int box, int *out_w, int *out_h) {
    (void)box;
    for (int i = 0; i < a->nthumbs; i++) {
        if (a->thumbs[i].id == id) {
            a->thumbs[i].used = ++a->thumb_tick;
            if (out_w) *out_w = a->thumbs[i].w;
            if (out_h) *out_h = a->thumbs[i].h;
            return a->thumbs[i].tex;
        }
    }
    char path[1024];
    if (jn_thumb_path(a->lib, id, path, sizeof path).code != JN_OK) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    int w = 0, h = 0;
    cui_texture tex = cui_image_load(ui, path, &w, &h);
    if (!tex) return 0;
    int slot = a->nthumbs;
    if (slot >= (int)(sizeof a->thumbs / sizeof a->thumbs[0])) {
        slot = 0;
        for (int i = 1; i < a->nthumbs; i++)
            if (a->thumbs[i].used < a->thumbs[slot].used) slot = i;
        cui_image_destroy(ui, a->thumbs[slot].tex);
        a->nthumbs--;
        slot = a->nthumbs;
    }
    a->thumbs[slot].id = id;
    a->thumbs[slot].tex = tex;
    a->thumbs[slot].w = w;
    a->thumbs[slot].h = h;
    a->thumbs[slot].used = ++a->thumb_tick;
    a->nthumbs++;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return tex;
}
