#include "ui.h"

#include <math.h>

static const char *const k_mode_names[] = {"All", "Inbox", "Recent", "Trash"};

/* Toolbar sort mode -> list header column, -1 when the mode has no column. */
static int sort_column_for_mode(int mode) {
    switch (mode) {
        case 1: return 4;
        case 2: return 0;
        case 3: return 5;
        default: return -1;
    }
}

/* The row and card share one menu. Capture the ids before an action rebuilds the list. */
static void item_menu(cui_ctx *ui, app *a, jn_id id) {
    jn_id target = id;
    jn_id ids[JN_MAX_HITS];
    int nids = 0;
    bool any_image = false;
    bool target_selected = false;
    for (int i = 0; i < a->nhits; i++) {
        if (!a->selected[i]) continue;
        ids[nids++] = a->hits[i].id;
        if (a->hits[i].id == target) target_selected = true;
        if (strncmp(a->hits[i].mime, "image/", 6) == 0) any_image = true;
    }
    if (!target_selected) {
        /* A right click outside the selection acts on the item under the cursor. */
        for (int i = 0; i < a->nhits; i++) {
            if (a->hits[i].id != target) continue;
            ids[0] = target;
            nids = 1;
            any_image = strncmp(a->hits[i].mime, "image/", 6) == 0;
            break;
        }
    }
    /* Right-clicking a row inside the selection acts on the whole selection;
       anywhere else it acts on the row under the cursor alone. */
    bool multi = target_selected && nids > 1;
    char head[48], copy[48], edit[48], trash[48], restore[48];
    snprintf(head, sizeof head, "%d selected", nids);
    snprintf(copy, sizeof copy, "Copy %d paths", nids);
    snprintf(edit, sizeof edit, "Edit %d documents", nids);
    snprintf(trash, sizeof trash, "Move %d to trash", nids);
    snprintf(restore, sizeof restore, "Restore %d", nids);
    if (multi) cui_menu_label(ui, head);
    if (cui_menu_item(ui, "Open", .icon = CUI_ICON_FILE)) app_open_doc(a, target);
    if (cui_menu_item(ui, "Open in new tab", .icon = CUI_ICON_EXTERNAL_LINK)) app_open_doc(a, target);
    if (cui_menu_item(ui, "Reveal stored file", .icon = CUI_ICON_FOLDER_OPEN)) app_reveal_path(a, target);
    if (multi) {
        if (cui_menu_item(ui, copy, .icon = CUI_ICON_COPY)) app_copy_paths(a, ids, nids);
    } else if (cui_menu_item(ui, "Copy path", .icon = CUI_ICON_COPY)) {
        app_copy_path(a, target);
    }
    cui_menu_separator(ui);
    if (multi) {
        if (cui_menu_item(ui, edit, .icon = CUI_ICON_PENCIL)) dialog_open_bulk(a);
    } else if (cui_menu_item(ui, "Edit metadata", .icon = CUI_ICON_PENCIL)) {
        dialog_open_edit(a, target);
    }
    if (cui_menu_item(ui, "Create PDF", .icon = CUI_ICON_IMAGE, .disabled = !any_image) && nids > 0)
        dialog_open_scan_docs(a, ids, nids);
    if (a->view_mode != 3) {
        if (cui_menu_item(ui, multi ? trash : "Move to trash", .icon = CUI_ICON_TRASH_2, .danger = true)) {
            if (multi) app_trash_ids(a, ids, nids);
            else app_trash_one(a, target);
        }
    } else if (cui_menu_item(ui, multi ? restore : "Restore", .icon = CUI_ICON_UNDO_2)) {
        if (multi) app_restore_ids(a, ids, nids);
        else app_restore_one(a, target);
    }
}

typedef struct { const char *icon; const char *title; } title_paint;

/* One-line title with an optional type icon, clipped by the canvas. */
static void paint_title(cui_ctx *ui, cui_rect rect, void *user) {
    title_paint *p = user;
    float x = rect.x + 2;
    if (p->icon) {
        float icon_size = 14;
        cui_rect icon_rect = {x, rect.y + (rect.h - icon_size) * 0.5f, icon_size, icon_size};
        cui_draw_icon(ui, p->icon, icon_rect, icon_size, CUI_COLOR_TEXT_MUTED);
        x += icon_size + 6;
    }
    cui_text_metrics metrics = cui_measure_text(ui, CUI_FONT_MEDIUM, 13, p->title, -1);
    float top = rect.y + (rect.h - metrics.height) * 0.5f;
    cui_draw_text(ui, CUI_FONT_MEDIUM, 13, (cui_vec2){x, top}, CUI_COLOR_FOREGROUND,
                  p->title, -1);
}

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

/* Only images and PDFs get a rendered thumbnail; a text record is never
   "still loading", so it gets a type mark instead of a skeleton. */
static bool has_thumbnail(const char *mime) {
    return mime && (strncmp(mime, "image/", 6) == 0 || strcmp(mime, "application/pdf") == 0);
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
        } else if (has_thumbnail(a->preview.mime)) {
            cui_skeleton_group(ui) {
                cui_skeleton(ui, CUI_FILL, 200);
            }
        } else {
            cui_box(ui, .width = CUI_FILL, .height = CUI_PX(200), .radius = 10,
                    .bg = CUI_COLOR_SURFACE_MUTED, .dir = CUI_ROW,
                    .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                cui_icon(ui, file_icon(a->preview.mime), 40, CUI_COLOR_TEXT_MUTED);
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
                bool preview_selected = false;
                for (int i = 0; i < a->nhits; i++)
                    if (a->selected[i] && a->hits[i].id == a->preview_id) preview_selected = true;
                if (preview_selected && app_selected_count(a) > 1) app_restore_selected(a);
                else app_restore_ids(a, &a->preview_id, 1);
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

static void grid_cell(cui_ctx *ui, app *a, int index, int width) {
    jn_hit *hit = &a->hits[index];
    int thumb_h = (int)(width * 0.7f);
    cui_push_id_int(ui, index);
    bool selected = a->selected[index];
    bool clicked = cui_card_begin(ui, &(cui_card_opts){.id = "card", .width = CUI_PX(width),
                                                       .height = CUI_PX(thumb_h + 106), .pad = 8, .gap = 6,
                                                       .selected = selected, .hoverable = true});
    /* CUI opens the menu on a right click over the previous component; the
       first card it opens for this frame is the one to track. */
    if (a->ctx_index == index) {
        if (!cui_context_menu_begin(ui, "cardctx")) a->ctx_index = -1;
        else {
            item_menu(ui, a, hit->id);
            cui_context_menu_end(ui);
        }
    } else if (a->ctx_index < 0 && cui_context_menu_begin(ui, "cardctx")) {
        a->ctx_index = index;
        item_menu(ui, a, hit->id);
        cui_context_menu_end(ui);
    }
    if (cui_checkbox(ui, "", &a->selected[index])) {
        a->cursor = index;
        a->sel_anchor = index;
        app_refresh_preview(a, hit->id);
    }
    int tw = 0, th = 0;
    cui_texture tex = app_thumb_texture(ui, a, hit->id, width, &tw, &th);
    if (tex) cui_image(ui, tex, .width = CUI_FILL, .height = CUI_PX(thumb_h), .radius = 8);
    else if (has_thumbnail(hit->mime)) cui_skeleton(ui, CUI_FILL, thumb_h);
    else {
        cui_box(ui, .width = CUI_FILL, .height = CUI_PX(thumb_h), .radius = 8,
                .bg = CUI_COLOR_SURFACE_MUTED, .dir = CUI_ROW,
                .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_icon(ui, file_icon(hit->mime), 28, CUI_COLOR_TEXT_MUTED);
        }
    }
    cui_text(ui, hit->title, .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
    char date[32], size_buf[32], meta[96];
    format_date(hit->doc_date[0] ? hit->doc_date : hit->added_at, date, sizeof date);
    format_size(hit->size_bytes, size_buf, sizeof size_buf);
    snprintf(meta, sizeof meta, "%s · %s", date, size_buf);
    cui_text(ui, meta, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
    cui_card_end(ui);
    if (clicked) {
        app_select_click(a, index, cui_click_mods(ui));
        app_refresh_preview(a, hit->id);
        double now = cui_time(ui);
        if (a->last_click_id == hit->id && now - a->last_click_at < 0.4) app_open_doc(a, hit->id);
        a->last_click_id = hit->id;
        a->last_click_at = now;
    }
    cui_pop_id(ui);
}

static void center_draw(cui_ctx *ui, app *a) {
    if (a->ctx_row >= a->nhits) a->ctx_row = -1;
    if (a->ctx_index >= a->nhits) a->ctx_index = -1;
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
            if (changed & CUI_CHANGED) app_request_search(a, a->search_text);
            if (changed & CUI_SUBMITTED) app_search_now(a);
            if (cui_icon_button(ui, a->grid_mode ? CUI_ICON_LIST : CUI_ICON_GRID_3X3,
                                .tooltip = a->grid_mode ? "List view" : "Thumbnail grid")) {
                a->grid_mode = !a->grid_mode;
                app_save_view_prefs(a);
            }
            static const char *const sorts[] = {"Relevance", "Added", "Title", "Size", "Date"};
            int mode = a->sort_mode;
            if (cui_select(ui, "sort", sorts, 5, &a->sort_mode, .width = CUI_PX(140)) &&
                a->sort_mode != mode) {
                a->grid_sort.column = sort_column_for_mode(a->sort_mode);
                a->grid_sort.descending = a->sort_dir != 0;
                a->offset = 0;
                app_trigger_search(a);
                app_save_view_prefs(a);
            }
            if (cui_icon_button(ui, a->sort_dir ? CUI_ICON_CHEVRON_DOWN : CUI_ICON_CHEVRON_UP,
                                .tooltip = a->sort_dir ? "Descending" : "Ascending",
                                .disabled = a->sort_mode == 0)) {
                a->sort_dir = !a->sort_dir;
                a->grid_sort.descending = a->sort_dir != 0;
                a->offset = 0;
                app_trigger_search(a);
                app_save_view_prefs(a);
            }
        }
        {
            static const char *const type_opts[] = {"PDF", "Image", "Text", "Video", "Audio"};
            static const char *const date_opts[] = {"Today", "This week", "This month", "This year"};
            const char *cat_opts[32];
            const char *tag_opts[32];
            int ncat_opts = a->ncats < 32 ? a->ncats : 32;
            int ntag_opts = a->ntags < 32 ? a->ntags : 32;
            for (int i = 0; i < ncat_opts; i++) cat_opts[i] = a->cats[i].name;
            for (int i = 0; i < ntag_opts; i++) tag_opts[i] = a->tags[i].name;
            const cui_filter_field fields[4] = {
                {"Type", CUI_ICON_FILE, type_opts, 5},
                {"Category", CUI_ICON_FOLDER, cat_opts, ncat_opts},
                {"Tag", CUI_ICON_TAG, tag_opts, ntag_opts},
                {"Date", CUI_ICON_CLOCK, date_opts, 4},
            };
            app_sync_filter_masks(a);
            /* sync is void; the bar reports the change that has to be applied. */
            if (cui_filter_bar(ui, "filters", fields, 4, a->filter_mask, NULL, 0)) {
                app_apply_filter_masks(a);
                a->offset = 0;
                app_request_search(a, a->search_text);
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
            }
        }
        /* Grid geometry: cards shrink with the panes instead of a fixed column count. */
        cui_vec2 win = cui_app_size(a->window);
        float avail = win.x - (a->show_sidebar ? 226.0f : 0.0f) -
                      (a->show_preview ? 336.0f : 0.0f) - 28.0f;
        if (avail < 280.0f) avail = 280.0f;
        int cols = (int)((avail + 10.0f) / 150.0f);
        if (cols < 2) cols = 2;
        if (cols > 6) cols = 6;
        int card_w = (int)((avail - (cols - 1) * 10.0f) / cols);
        if (card_w < 140) card_w = 140;
        if (card_w > 260) card_w = 260;
        int thumb_h = (int)(card_w * 0.7f);
        int card_h = thumb_h + 106;
        float row_h = (float)(card_h + 10);

        if (a->search_waiting) {
            if (a->grid_mode) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10, .clip = true) {
                    for (int r = 0; r < 2; r++)
                        cui_row(ui, .gap = 10, .width = CUI_FILL) {
                            for (int c = 0; c < cols; c++)
                                cui_card(ui, .width = CUI_PX(card_w), .height = CUI_PX(card_h), .muted = true) {
                                    cui_skeleton(ui, CUI_FILL, (float)thumb_h);
                                    cui_skeleton(ui, CUI_PCT(70), 12);
                                    cui_skeleton(ui, CUI_PCT(45), 10);
                                }
                        }
                }
            } else {
                cui_column(ui, .gap = 10, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
                    for (int r = 0; r < 8; r++)
                        cui_row(ui, .gap = 10, .width = CUI_FILL) {
                            cui_skeleton(ui, CUI_PCT(38), 14);
                            cui_skeleton(ui, CUI_PCT(12), 14);
                            cui_skeleton(ui, CUI_PCT(18), 14);
                            cui_skeleton(ui, CUI_PCT(16), 14);
                            cui_skeleton(ui, CUI_FILL, 14);
                        }
                }
            }
        } else if (a->nhits == 0 && !a->importing) {
            if (a->q[0] || a->cat_filter || a->tag_filter || a->type_filter || a->date_filter ||
                a->view_mode != 0) {
                cui_spacer(ui);
                cui_column(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_icon(ui, CUI_ICON_SEARCH, 28, CUI_COLOR_TEXT_MUTED);
                    cui_text(ui, "No documents match", .font = CUI_FONT_MEDIUM, .size = 15);
                    cui_muted(ui, "Try different words or clear the filters.");
                    if (cui_button(ui, "Clear", .icon = CUI_ICON_X))
                        app_clear_filters(a);
                }
                cui_spacer(ui);
            } else {
                cui_spacer(ui);
                int dropped = cui_dropzone(ui, "import-zone", .title = "Drop files to import",
                                           .description = "PDF, images, text and any other file is stored safely",
                                           .height = 200);
                if (dropped > 0) {
                    const char *paths[1024];
                    int n = dropped < 1024 ? dropped : 1024;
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
            }
        } else if (a->grid_mode) {
            int rows = (a->nhits + cols - 1) / cols;
            int first = 0, last = 0;
            cui_virtual_list_begin(ui, "grid", rows, row_h, CUI_FILL, &first, &last);
            for (int r = first; r < last; r++) {
                cui_row(ui, .gap = 10, .width = CUI_FILL, .height = CUI_PX(row_h)) {
                    int start = r * cols;
                    for (int i = start; i < start + cols && i < a->nhits; i++)
                        grid_cell(ui, a, i, card_w);
                }
            }
            cui_virtual_list_end(ui);
        } else {
            /* Narrow panes drop Tags, then Category: Type and Added carry
               more of what a document list is scanned for. */
            static const cui_grid_column columns[] = {
                {"Title", 260, CUI_TEXT_LEFT, true, false, 0, false},
                {"Type", 76, CUI_TEXT_LEFT, false, false, 3, false},
                {"Category", 130, CUI_TEXT_LEFT, false, false, 4, false},
                {"Tags", 150, CUI_TEXT_LEFT, false, false, 5, false},
                {"Added", 102, CUI_TEXT_LEFT, true, false, 2, false},
                {"Size", 80, CUI_TEXT_RIGHT, true, false, 1, false},
            };
            int first = 0, last = 0;
            int prev_cursor = a->cursor;
            cui_table_sort prev_sort = a->grid_sort;
            cui_id grid_id = cui_make_id(ui, "documents");
            if (cui_data_grid_begin(ui, "documents", columns, 6, a->nhits, &first, &last,
                                    .selected = a->selected, .striped = true, .cursor = &a->cursor,
                                    .anchor = &a->sel_anchor, .sort = &a->grid_sort)) {
                for (int r = first; r < last; r++) {
                    cui_push_id_int(ui, r);
                    bool clicked = cui_data_grid_row(ui, r);
                    jn_hit *hit = &a->hits[r];
                    /* CUI opens the menu on a right click over the previous
                       component; the first row it opens for is the target. */
                    if (a->ctx_row == r) {
                        if (!cui_context_menu_begin(ui, "rowctx")) a->ctx_row = -1;
                        else {
                            item_menu(ui, a, hit->id);
                            cui_context_menu_end(ui);
                        }
                    } else if (a->ctx_row < 0 && cui_context_menu_begin(ui, "rowctx")) {
                        a->ctx_row = r;
                        item_menu(ui, a, hit->id);
                        cui_context_menu_end(ui);
                    }
                    cui_data_grid_cell(ui);
                    title_paint tp = {file_icon(hit->mime), hit->title};
                    cui_canvas_result tr = cui_canvas(ui, "row-title", CUI_FILL, CUI_FILL,
                                                      paint_title, &tp, sizeof tp);
                    /* The data grid already applies the row click and its modifiers. */
                    if (tr.clicked) cui_focus_id(ui, grid_id);
                    cui_tooltip(ui, hit->title);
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
            if (a->grid_sort.column != prev_sort.column ||
                a->grid_sort.descending != prev_sort.descending) {
                int mode = a->grid_sort.column == 0 ? 2 : a->grid_sort.column == 4 ? 1 :
                           a->grid_sort.column == 5 ? 3 : -1;
                if (mode >= 0) {
                    a->sort_mode = mode;
                    a->sort_dir = a->grid_sort.descending ? 1 : 0;
                    a->offset = 0;
                    app_trigger_search(a);
                    app_save_view_prefs(a);
                }
            }
            if (a->cursor != prev_cursor && a->cursor >= 0 && a->cursor < a->nhits) {
                /* Keep the range anchor while Shift extends the selection. */
                if (!(cui_key_mods(ui) & CUI_MOD_SHIFT)) a->sel_anchor = a->cursor;
                app_refresh_preview(a, a->hits[a->cursor].id);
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

        int pages = app_page_count(a);
        int page = a->limit > 0 ? a->offset / a->limit : 0;
        if (page < 0) page = 0;
        if (page >= pages) page = pages - 1;
        /* Paging gets its own line; selection actions follow below, so neither
           squeezes the other in a narrow centre pane. */
        cui_row(ui, .gap = 6) {
            static const char *const sizes[] = {"50", "100", "200"};
            int size_index = a->limit == 100 ? 1 : a->limit == 200 ? 2 : 0;
            int picked = size_index;
            if (cui_select(ui, "page-size", sizes, 3, &picked, .width = CUI_PX(72)) &&
                picked != size_index) {
                app_set_page_size(a, 50 * (picked + 1));
                app_save_view_prefs(a);
                pages = app_page_count(a);
                page = a->limit > 0 ? a->offset / a->limit : 0;
            }
            if (cui_icon_button(ui, CUI_ICON_CHEVRONS_LEFT, .size = CUI_SIZE_SM, .disabled = page <= 0,
                                .tooltip = "First page")) {
                app_go_page(a, 0);
                app_save_view_prefs(a);
            }
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_LEFT, .size = CUI_SIZE_SM, .disabled = page <= 0,
                                .tooltip = "Previous page")) {
                app_go_page(a, page - 1);
                app_save_view_prefs(a);
            }
            char page_label[64];
            snprintf(page_label, sizeof page_label, "Page %d of %d", page + 1, pages);
            cui_text(ui, page_label, .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_RIGHT, .size = CUI_SIZE_SM,
                                .disabled = page >= pages - 1, .tooltip = "Next page")) {
                app_go_page(a, page + 1);
                app_save_view_prefs(a);
            }
            if (cui_icon_button(ui, CUI_ICON_CHEVRONS_RIGHT, .size = CUI_SIZE_SM,
                                .disabled = page >= pages - 1, .tooltip = "Last page")) {
                app_go_page(a, pages - 1);
                app_save_view_prefs(a);
            }
            char range[80];
            int first_row = a->nhits > 0 ? a->offset + 1 : 0;
            int last_row = a->offset + a->nhits;
            snprintf(range, sizeof range, "%d-%d of %d%s", first_row, last_row, a->total,
                     a->total_capped ? "+" : "");
            cui_text(ui, range, .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            int jumped = cui_input(ui, "page-jump", a->page_jump, sizeof a->page_jump,
                                   .size = CUI_SIZE_SM, .width = CUI_PX(56), .placeholder = "Page");
            if (jumped & CUI_SUBMITTED) {
                int target = atoi(a->page_jump);
                if (target > 0) {
                    app_go_page(a, target - 1);
                    app_save_view_prefs(a);
                }
                a->page_jump[0] = '\0';
            }
        }
        int nsel = app_selected_count(a);
        if (nsel > 0) {
            cui_row(ui, .gap = 6) {
                cui_spacer(ui);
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
                if (a->view_mode == 3) {
                    if (cui_button(ui, "Restore", .icon = CUI_ICON_UNDO_2, .size = CUI_SIZE_SM,
                                   .tooltip = "Restore selection (Ctrl Shift R)"))
                        app_restore_selected(a);
                } else if (cui_button(ui, "Trash", .icon = CUI_ICON_TRASH_2, .variant = CUI_BUTTON_DANGER,
                                      .size = CUI_SIZE_SM, .tooltip = "Move selection to trash (Delete)")) {
                    jn_id ids[JN_MAX_HITS];
                    int n = 0;
                    for (int i = 0; i < a->nhits && n < JN_MAX_HITS; i++)
                        if (a->selected[i]) ids[n++] = a->hits[i].id;
                    app_trash_ids(a, ids, n);
                }
                if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = "Clear selection")) {
                    app_select_all(a, false);
                    app_refresh_preview(a, a->preview_id);
                }
            }
        }
    }
}

void library_draw(cui_ctx *ui, app *a) {
    /* Pane toggles live outside this file; catch their effect once it is visible. */
    static bool prev_sidebar = true, prev_preview = true;
    if (a->show_sidebar != prev_sidebar || a->show_preview != prev_preview) {
        prev_sidebar = a->show_sidebar;
        prev_preview = a->show_preview;
        app_save_view_prefs(a);
    }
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
    if (jn_thumb_path(a->lib, id, path, sizeof path).code != JN_OK) {
        app_thumb_missing(a, id);
        return 0;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        app_thumb_missing(a, id);
        return 0;
    }
    fclose(f);
    int w = 0, h = 0;
    cui_texture tex = cui_image_load(ui, path, &w, &h);
    if (!tex) {
        app_thumb_missing(a, id);
        return 0;
    }
    app_thumb_ready(a, id);
    int slot = a->nthumbs;
    if (slot >= (int)(sizeof a->thumbs / sizeof a->thumbs[0])) {
        /* Replace the least recently used entry. Move the last entry into its
           place so no slot keeps a texture that has just been destroyed. */
        slot = 0;
        for (int i = 1; i < a->nthumbs; i++)
            if (a->thumbs[i].used < a->thumbs[slot].used) slot = i;
        cui_image_destroy(ui, a->thumbs[slot].tex);
        a->thumbs[slot] = a->thumbs[a->nthumbs - 1];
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
