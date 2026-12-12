#include "ui.h"

#include <ctype.h>
#include <math.h>

static const char *cat_filter_name(const app *a, jn_id id) {
    for (int i = 0; i < a->ncats; i++)
        if (a->cats[i].id == id) return a->cats[i].name;
    return NULL;
}

static const char *tag_filter_name(const app *a, jn_id id) {
    for (int i = 0; i < a->ntags; i++)
        if (a->tags[i].id == id) return a->tags[i].name;
    return NULL;
}

static bool text_contains_ci(const char *haystack, const char *needle) {
    if (!needle || !needle[0]) return true;
    size_t n = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        size_t i = 0;
        while (i < n && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == n) return true;
    }
    return false;
}

static const char *mode_name(int mode) {
    switch (mode) {
    case 1: return T("Inbox");
    case 2: return T("Recent");
    case 3: return T("Trash");
    default: return T("All");
    }
}

static bool rect_has_point(cui_rect r, cui_vec2 p) {
    return p.x >= r.x && p.x <= r.x + r.w && p.y >= r.y && p.y <= r.y + r.h;
}

static const char *dragged_title(const app *a, jn_id id) {
    for (int i = 0; i < a->nhits; i++)
        if (a->hits[i].id == id) return a->hits[i].title;
    if (a->has_preview && a->preview_id == id) return a->preview.title;
    return "";
}

/* The only category-assignment path, shared by drag and the context menu. */
static void assign_to_category(app *a, const jn_id *ids, int count, jn_id category_id) {
    if (count <= 0) return;
    char failure[256] = "";
    int failures = 0;
    jn_id moved[JN_MAX_HITS], prev_cats[JN_MAX_HITS];
    int nmoved = 0;
    for (int i = 0; i < count; i++) {
        /* Read the current category first: the assign call is the only place
           the old value is still available, and Undo needs it. */
        jn_doc before;
        jn_id prev = 0;
        bool have_prev = jn_get_doc(a->lib, ids[i], &before).code == JN_OK;
        if (have_prev) prev = before.category_id;
        jn_status st = jn_assign_category(a->lib, ids[i], category_id);
        if (st.code != JN_OK) {
            failures++;
            if (!failure[0]) snprintf(failure, sizeof failure, "%s", st.msg);
            continue;
        }
        if (have_prev && prev != category_id && nmoved < JN_MAX_HITS) {
            moved[nmoved] = ids[i];
            prev_cats[nmoved] = prev;
            nmoved++;
        }
    }
    /* A partial move still changes the lists, so refresh after either outcome. */
    app_refresh_lists(a);
    app_trigger_search(a);
    if (a->preview_id) app_refresh_preview(a, a->preview_id);
    if (failures) {
        app_status(a, failure);
        return;
    }
    if (nmoved) {
        app_push_undo_categories(a, moved, prev_cats, nmoved);
        snprintf(a->toast_action, sizeof a->toast_action, "Undo");
    }
    app_notify(a, T("Moved to category"), CUI_TONE_SUCCESS);
}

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
    char head[96], copy[96], edit[96], trash[96], restore[96], count[32];
    i18n_number(nids, count, sizeof count);
    snprintf(head, sizeof head, T("%s selected"), count);
    snprintf(copy, sizeof copy, T("Copy %s paths"), count);
    snprintf(edit, sizeof edit, T("Edit %s documents"), count);
    snprintf(trash, sizeof trash, T("Move %s to trash"), count);
    snprintf(restore, sizeof restore, T("Restore %s"), count);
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
    cui_menu_separator(ui);
    cui_menu_opts sub = {.icon = CUI_ICON_FOLDER, .variant = CUI_BUTTON_GHOST};
    if (cui_menu_begin(ui, T("Category###assign"), &sub)) {
        jn_id chosen_cat = 0;
        bool chose = false;
        if (cui_menu_item(ui, T("Uncategorized"), .icon = CUI_ICON_FOLDER)) {
            chose = true;
        } else {
            for (int i = 0; i < a->ncats; i++) {
                cui_menu_item_opts io = {.icon = a->cats[i].parent_id ? CUI_ICON_FOLDER_OPEN : CUI_ICON_FOLDER};
                cui_push_id_int(ui, (int)a->cats[i].id);
                bool picked = cui_menu_item_ex(ui, a->cats[i].name, &io);
                cui_pop_id(ui);
                if (picked) {
                    chosen_cat = a->cats[i].id;
                    chose = true;
                    break;
                }
            }
        }
        cui_menu_end(ui);
        if (chose) assign_to_category(a, ids, nids, chosen_cat);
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
    a->ncat_rects = 0;
    cui_column(ui, .id = "library-sidebar", .width = CUI_PX(226), .height = CUI_FILL,
               .bg = CUI_COLOR_SURFACE_MUTED, .pad = 10, .gap = 2, .scroll_y = true) {
        cui_nav_section(ui, "Library");
        if (cui_nav_item(ui, "All documents", .icon = CUI_ICON_LAYERS,
                         .selected = a->screen == 0 && a->view_mode == 0 && !a->ncat_filters && !a->ntag_filters)) {
            a->screen = 0;
            a->active_tab = -1;
            a->view_mode = 0;
            app_clear_cat_filters(a);
            app_clear_tag_filters(a);
            a->offset = 0;
            app_trigger_search(a);
        }
        if (cui_nav_item(ui, "Inbox", .icon = CUI_ICON_INBOX,
                         .selected = a->active_tab < 0 && a->view_mode == 1)) {
            a->screen = 0;
            a->active_tab = -1;
            a->view_mode = 1;
            app_clear_cat_filters(a);
            app_clear_tag_filters(a);
            a->offset = 0;
            app_trigger_search(a);
        }
        if (cui_nav_item(ui, "Recent", .icon = CUI_ICON_CLOCK,
                         .selected = a->active_tab < 0 && a->view_mode == 2)) {
            a->screen = 0;
            a->active_tab = -1;
            a->view_mode = 2;
            app_clear_cat_filters(a);
            app_clear_tag_filters(a);
            a->offset = 0;
            app_trigger_search(a);
        }
        if (cui_nav_item(ui, "Trash", .icon = CUI_ICON_TRASH_2,
                         .selected = a->active_tab < 0 && a->view_mode == 3)) {
            a->screen = 0;
            a->active_tab = -1;
            a->view_mode = 3;
            app_clear_cat_filters(a);
            app_clear_tag_filters(a);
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
            snprintf(badge, sizeof badge, "%s", i18n_number(a->cats[i].document_count,
                                                            (char[32]){0}, 32));
            if (cui_nav_item(ui, label, .icon = depth ? CUI_ICON_FOLDER_OPEN : CUI_ICON_FOLDER,
                             .badge = badge,
                             .selected = app_cat_selected(a, a->cats[i].id) && a->view_mode == 0)) {
                a->screen = 0;
                a->active_tab = -1;
                app_set_cat_filter(a, a->cats[i].id);
                a->view_mode = 0;
                a->offset = 0;
                app_trigger_search(a);
            }
            /* Right click opens Rename/Delete for this category. */
            if (a->cat_ctx == a->cats[i].id) {
                if (!cui_context_menu_begin(ui, "catctx")) a->cat_ctx = 0;
                else {
                    if (cui_menu_item(ui, "Rename…", .icon = CUI_ICON_PENCIL))
                        dialog_open_category_rename(a, a->cats[i].id);
                    if (cui_menu_item(ui, "Delete…", .icon = CUI_ICON_TRASH_2, .danger = true))
                        dialog_open_category_delete(a, a->cats[i].id);
                    cui_context_menu_end(ui);
                }
            } else if (a->cat_ctx == 0 && cui_context_menu_begin(ui, "catctx")) {
                a->cat_ctx = a->cats[i].id;
                if (cui_menu_item(ui, "Rename…", .icon = CUI_ICON_PENCIL))
                    dialog_open_category_rename(a, a->cats[i].id);
                if (cui_menu_item(ui, "Delete…", .icon = CUI_ICON_TRASH_2, .danger = true))
                    dialog_open_category_delete(a, a->cats[i].id);
                cui_context_menu_end(ui);
            }
            if (a->ncat_rects < JN_MAX_CATS) {
                a->cat_rects[a->ncat_rects] = cui_last_rect(ui);
                a->cat_ids[a->ncat_rects] = a->cats[i].id;
                a->ncat_rects++;
            }
        }
        if (cui_button(ui, "New category", .icon = CUI_ICON_PLUS, .variant = CUI_BUTTON_GHOST,
                       .size = CUI_SIZE_SM, .full_width = true))
            a->dlg_newcat = true;

        cui_nav_section(ui, "Tags");
        for (int i = 0; i < a->ntags; i++) {
            char badge[24];
            snprintf(badge, sizeof badge, "%s", i18n_number(a->tags[i].document_count,
                                                            (char[32]){0}, 32));
            if (cui_nav_item(ui, a->tags[i].name, .icon = CUI_ICON_TAG, .badge = badge,
                             .selected = app_tag_selected(a, a->tags[i].id) && a->view_mode == 0)) {
                a->screen = 0;
                a->active_tab = -1;
                app_set_tag_filter(a, a->tags[i].id);
                a->view_mode = 0;
                a->offset = 0;
                app_trigger_search(a);
            }
            /* Right click opens Rename/Delete for this tag. Deleting a tag only
               unlinks it; documents and their files stay. */
            if (a->tag_ctx == a->tags[i].id) {
                if (!cui_context_menu_begin(ui, "tagctx")) a->tag_ctx = 0;
                else {
                    if (cui_menu_item(ui, "Rename…", .icon = CUI_ICON_PENCIL))
                        dialog_open_tag_rename(a, a->tags[i].id);
                    if (cui_menu_item(ui, "Delete…", .icon = CUI_ICON_TRASH_2, .danger = true))
                        dialog_open_tag_delete(a, a->tags[i].id);
                    cui_context_menu_end(ui);
                }
            } else if (a->tag_ctx == 0 && cui_context_menu_begin(ui, "tagctx")) {
                a->tag_ctx = a->tags[i].id;
                if (cui_menu_item(ui, "Rename…", .icon = CUI_ICON_PENCIL))
                    dialog_open_tag_rename(a, a->tags[i].id);
                if (cui_menu_item(ui, "Delete…", .icon = CUI_ICON_TRASH_2, .danger = true))
                    dialog_open_tag_delete(a, a->tags[i].id);
                cui_context_menu_end(ui);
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
    cui_column(ui, .id = "library-preview", .width = CUI_PX(336), .height = CUI_FILL,
               .pad = 16, .gap = 12, .scroll_y = true, .bg = CUI_COLOR_SURFACE) {
        if (!a->has_preview || !a->preview_id) {
            cui_spacer(ui);
            cui_empty_state(ui, "Nothing selected", .icon = CUI_ICON_EYE,
                            .description = T("Select a document to see its details and preview."));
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
                    cui_text(ui, i18n_number(a->preview.page_count, buf, sizeof buf));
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
    /* A press inside the card arms a drag; moving past the slop turns it into
       one. The card's rect is queryable right after it opens. */
    if (a->drag_doc == 0 && cui_mouse_down(ui, CUI_MOUSE_LEFT) && !a->drag_armed) {
        cui_vec2 mp = cui_mouse_pos(ui);
        /* card_begin keys its state by this id; the rect is the previous frame's. */
        cui_rect card = cui_get_rect(ui, cui_make_id(ui, "card"));
        if (card.w > 0 && rect_has_point(card, mp)) {
            a->drag_doc = hit->id;
            a->drag_armed = true;
            a->drag_active = false;
            a->drag_x0 = mp.x;
            a->drag_y0 = mp.y;
        }
    }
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
    /* A press on the card arms a drag; moving past the slop turns it into one.
       cui_last_rect is the card's own rect here, before any child opens. */
    if (a->drag_doc == 0 && cui_mouse_down(ui, CUI_MOUSE_LEFT)) {
        cui_rect card = cui_last_rect(ui);
        cui_vec2 mp = cui_mouse_pos(ui);
        if (card.h > 0 && rect_has_point(card, mp) && !a->drag_armed) {
            a->drag_doc = hit->id;
            a->drag_armed = true;
            a->drag_active = false;
            a->drag_x0 = mp.x;
            a->drag_y0 = mp.y;
        }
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

static void facet_button_label(char *buf, size_t cap, const char *field, const char *single, int count,
                               const char *suffix) {
    char summary[96];
    if (count == 1 && single)
        snprintf(summary, sizeof summary, "%s", single);
    else if (count > 0)
        snprintf(summary, sizeof summary, T("%s selected"),
                 i18n_number(count, (char[32]){0}, 32));
    else
        snprintf(summary, sizeof summary, "%s", T("Any"));
    snprintf(buf, cap, "%s: %s###%s", field, summary, suffix);
}

static bool facet_type(cui_ctx *ui, app *a) {
    const char *const names[] = {T("PDF"), T("Image"), T("Text"), T("Video"), T("Audio")};
    int current = a->type_filter >= 1 && a->type_filter <= 5 ? a->type_filter - 1 : -1;
    char label[128];
    facet_button_label(label, sizeof label, T("Type"), current >= 0 ? names[current] : NULL,
                       current >= 0 ? 1 : 0, "type-facet");
    bool changed = false;
    if (cui_button(ui, label, .icon = CUI_ICON_FILE, .size = CUI_SIZE_SM,
                   .variant = current >= 0 ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST))
        cui_popover_toggle(ui, "type-facet");
    if (cui_popover_begin(ui, "type-facet",
                          &(cui_popover_opts){.width = 200, .pad = 8, .gap = 4})) {
        cui_menu_label(ui, T("Type"));
        for (int i = 0; i < 5; i++) {
            char item[96];
            snprintf(item, sizeof item, "%s###type-%d", names[i], i);
            if (cui_button(ui, item, .full_width = true, .size = CUI_SIZE_SM,
                           .variant = i == current ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST)) {
                a->type_filter = i + 1;
                changed = true;
                cui_popover_close(ui, "type-facet");
            }
        }
        cui_popover_end(ui);
    }
    return changed;
}

static bool facet_date(cui_ctx *ui, app *a) {
    const char *const names[] = {T("Today"), T("This week"), T("This month"), T("This year")};
    int current = a->date_filter >= 1 && a->date_filter <= 4 ? a->date_filter - 1 : -1;
    char label[128];
    facet_button_label(label, sizeof label, T("Date"), current >= 0 ? names[current] : NULL,
                       current >= 0 ? 1 : 0, "date-facet");
    bool changed = false;
    if (cui_button(ui, label, .icon = CUI_ICON_CLOCK, .size = CUI_SIZE_SM,
                   .variant = current >= 0 ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST))
        cui_popover_toggle(ui, "date-facet");
    if (cui_popover_begin(ui, "date-facet",
                          &(cui_popover_opts){.width = 200, .pad = 8, .gap = 4})) {
        cui_menu_label(ui, T("Date"));
        for (int i = 0; i < 4; i++) {
            char item[96];
            snprintf(item, sizeof item, "%s###date-%d", names[i], i);
            if (cui_button(ui, item, .full_width = true, .size = CUI_SIZE_SM,
                           .variant = i == current ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST)) {
                a->date_filter = i + 1;
                changed = true;
                cui_popover_close(ui, "date-facet");
            }
        }
        cui_popover_end(ui);
    }
    return changed;
}

static bool facet_category(cui_ctx *ui, app *a) {
    const char *single = a->ncat_filters == 1 ? cat_filter_name(a, a->cat_filters[0]) : NULL;
    char label[160];
    facet_button_label(label, sizeof label, T("Category"), single, a->ncat_filters, "cat-facet");
    bool changed = false;
    if (cui_button(ui, label, .icon = CUI_ICON_FOLDER, .size = CUI_SIZE_SM,
                   .variant = a->ncat_filters ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST))
        cui_popover_toggle(ui, "cat-facet");
    if (cui_popover_begin(ui, "cat-facet",
                          &(cui_popover_opts){.width = 300, .pad = 10, .gap = 8})) {
        cui_input(ui, "cat-facet-search", a->cat_facet_search, sizeof a->cat_facet_search,
                  .placeholder = T("Search categories"), .size = CUI_SIZE_SM, .clearable = true);
        char select_label[96];
        char clear_label[96];
        snprintf(select_label, sizeof select_label, "%s###cat-select-all", T("Select all"));
        snprintf(clear_label, sizeof clear_label, "%s###cat-clear-all", T("Clear"));
        cui_row(ui, .gap = 8) {
            if (cui_button(ui, select_label, .variant = CUI_BUTTON_LINK, .size = CUI_SIZE_SM)) {
                for (int i = 0; i < a->ncats; i++)
                    if (text_contains_ci(a->cats[i].name, a->cat_facet_search))
                        app_add_cat_filter(a, a->cats[i].id);
                changed = true;
            }
            if (cui_button(ui, clear_label, .variant = CUI_BUTTON_LINK, .size = CUI_SIZE_SM)) {
                app_clear_cat_filters(a);
                changed = true;
            }
        }
        cui_scroll(ui, .id = "cat-facet-list", .height = CUI_PX(280), .width = CUI_FILL) {
            cui_column(ui, .gap = 0, .width = CUI_FILL) {
                bool any = false;
                for (int i = 0; i < a->ncats; i++) {
                    if (!text_contains_ci(a->cats[i].name, a->cat_facet_search)) continue;
                    any = true;
                    bool on = app_cat_selected(a, a->cats[i].id);
                    cui_push_id_int(ui, (int)a->cats[i].id);
                    if (cui_checkbox(ui, a->cats[i].name, &on, .full_width = true, .pad_y = 5)) {
                        app_toggle_cat_filter(a, a->cats[i].id);
                        changed = true;
                    }
                    cui_pop_id(ui);
                }
                if (!any) cui_muted(ui, T("No matches"));
            }
        }
        cui_popover_end(ui);
    }
    return changed;
}

static bool facet_tag(cui_ctx *ui, app *a) {
    const char *single = a->ntag_filters == 1 ? tag_filter_name(a, a->tag_filters[0]) : NULL;
    char label[160];
    facet_button_label(label, sizeof label, T("Tag"), single, a->ntag_filters, "tag-facet");
    bool changed = false;
    if (cui_button(ui, label, .icon = CUI_ICON_TAG, .size = CUI_SIZE_SM,
                   .variant = a->ntag_filters ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST))
        cui_popover_toggle(ui, "tag-facet");
    if (cui_popover_begin(ui, "tag-facet",
                          &(cui_popover_opts){.width = 300, .pad = 10, .gap = 8})) {
        cui_input(ui, "tag-facet-search", a->tag_facet_search, sizeof a->tag_facet_search,
                  .placeholder = T("Search tags"), .size = CUI_SIZE_SM, .clearable = true);
        char select_label[96];
        char clear_label[96];
        snprintf(select_label, sizeof select_label, "%s###tag-select-all", T("Select all"));
        snprintf(clear_label, sizeof clear_label, "%s###tag-clear-all", T("Clear"));
        cui_row(ui, .gap = 8) {
            if (cui_button(ui, select_label, .variant = CUI_BUTTON_LINK, .size = CUI_SIZE_SM)) {
                for (int i = 0; i < a->ntags; i++)
                    if (text_contains_ci(a->tags[i].name, a->tag_facet_search))
                        app_add_tag_filter(a, a->tags[i].id);
                changed = true;
            }
            if (cui_button(ui, clear_label, .variant = CUI_BUTTON_LINK, .size = CUI_SIZE_SM)) {
                app_clear_tag_filters(a);
                changed = true;
            }
        }
        cui_scroll(ui, .id = "tag-facet-list", .height = CUI_PX(280), .width = CUI_FILL) {
            cui_column(ui, .gap = 0, .width = CUI_FILL) {
                bool any = false;
                for (int i = 0; i < a->ntags; i++) {
                    if (!text_contains_ci(a->tags[i].name, a->tag_facet_search)) continue;
                    any = true;
                    bool on = app_tag_selected(a, a->tags[i].id);
                    cui_push_id_int(ui, (int)a->tags[i].id);
                    if (cui_checkbox(ui, a->tags[i].name, &on, .full_width = true, .pad_y = 5)) {
                        app_toggle_tag_filter(a, a->tags[i].id);
                        changed = true;
                    }
                    cui_pop_id(ui);
                }
                if (!any) cui_muted(ui, T("No matches"));
            }
        }
        cui_popover_end(ui);
    }
    return changed;
}

static void filter_bar_draw(cui_ctx *ui, app *a) {
    bool changed = false;
    bool clear_all = false;
    char clear_label[96];
    snprintf(clear_label, sizeof clear_label, "%s###clear-filters", T("Clear filters"));
    cui_row(ui, .gap = 8, .wrap = true, .width = CUI_FILL) {
        changed |= facet_type(ui, a);
        changed |= facet_category(ui, a);
        changed |= facet_tag(ui, a);
        changed |= facet_date(ui, a);
        if (a->ncat_filters || a->ntag_filters || a->type_filter || a->date_filter) {
            if (cui_button(ui, clear_label, .variant = CUI_BUTTON_LINK, .size = CUI_SIZE_SM))
                clear_all = true;
        }
    }
    jn_id remove_cat = 0;
    jn_id remove_tag = 0;
    if (a->ncat_filters || a->ntag_filters || a->view_mode != 0) {
        cui_row(ui, .gap = 6, .wrap = true, .width = CUI_FILL) {
            for (int i = a->ncat_filters - 1; i >= 0; i--) {
                const char *name = cat_filter_name(a, a->cat_filters[i]);
                if (!name) continue;
                bool selected = true;
                cui_push_id_int(ui, (int)a->cat_filters[i]);
                if (cui_chip(ui, name, &selected, .icon = CUI_ICON_FOLDER))
                    remove_cat = a->cat_filters[i];
                cui_pop_id(ui);
            }
            for (int i = a->ntag_filters - 1; i >= 0; i--) {
                const char *name = tag_filter_name(a, a->tag_filters[i]);
                if (!name) continue;
                bool selected = true;
                cui_push_id_int(ui, (int)a->tag_filters[i]);
                if (cui_chip(ui, name, &selected, .icon = CUI_ICON_TAG))
                    remove_tag = a->tag_filters[i];
                cui_pop_id(ui);
            }
            if (a->view_mode != 0) {
                bool selected = true;
                if (cui_chip(ui, mode_name(a->view_mode), &selected, .icon = CUI_ICON_LAYERS)) {
                    a->view_mode = 0;
                    changed = true;
                }
            }
        }
    }
    if (remove_cat) {
        app_remove_cat_filter(a, remove_cat);
        changed = true;
    }
    if (remove_tag) {
        app_remove_tag_filter(a, remove_tag);
        changed = true;
    }
    if (clear_all) app_clear_facet_filters(a);
    else if (changed) {
        a->offset = 0;
        app_request_search(a, a->search_text);
    }
}

static void center_draw(cui_ctx *ui, app *a) {
    if (a->ctx_row >= a->nhits) a->ctx_row = -1;
    if (a->ctx_index >= a->nhits) a->ctx_index = -1;
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 14, .gap = 10) {
        cui_row(ui, .gap = 10) {
            char heading[300];
            if (a->ntag_filters || a->ncat_filters) {
                char cat_part[160] = "";
                char tag_part[160] = "";
                if (a->ncat_filters == 1) {
                    const char *name = cat_filter_name(a, a->cat_filters[0]);
                    snprintf(cat_part, sizeof cat_part, "%s", name ? name : T("Category"));
                } else if (a->ncat_filters > 1) {
                    snprintf(cat_part, sizeof cat_part, T("%s categories"),
                             i18n_number(a->ncat_filters, (char[32]){0}, 32));
                }
                if (a->ntag_filters == 1) {
                    const char *name = tag_filter_name(a, a->tag_filters[0]);
                    snprintf(tag_part, sizeof tag_part, T("Tag: %s"), name ? name : T("Tag"));
                } else if (a->ntag_filters > 1) {
                    snprintf(tag_part, sizeof tag_part, T("%s tags"),
                             i18n_number(a->ntag_filters, (char[32]){0}, 32));
                }
                snprintf(heading, sizeof heading, "%s%s%s", cat_part, cat_part[0] && tag_part[0] ? " · " : "",
                         tag_part);
            } else {
                snprintf(heading, sizeof heading, "%s", mode_name(a->view_mode));
            }
            cui_heading(ui, heading, 2);
            cui_spacer(ui);
            if (a->importing)
                cui_badge(ui, "Importing…", .tone = CUI_TONE_INFO);
            if (cui_button(ui, "Create PDF", .icon = CUI_ICON_IMAGE, .variant = CUI_BUTTON_GHOST,
                           .tooltip = T("Create a PDF from images (Ctrl Shift P)")))
                dialog_open_scan(a);
            if (cui_button(ui, "Import", .icon = CUI_ICON_UPLOAD, .variant = CUI_BUTTON_PRIMARY,
                           .shortcut = "Ctrl O")) {
                a->dlg_about = false;
                char path[1024];
                if (cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_OPEN, .title = T("Import documents")}, path, sizeof path)) {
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
                                     .placeholder = T("Search words, \"phrases\", tag:name, type:pdf, size:>5mb"),
                                     .size = CUI_SIZE_MD, .width = CUI_FILL);
            if (changed & CUI_CHANGED) app_request_search(a, a->search_text);
            if (changed & CUI_SUBMITTED) app_search_now(a);
            if (cui_icon_button(ui, a->grid_mode ? CUI_ICON_LIST : CUI_ICON_GRID_3X3,
                                .tooltip = a->grid_mode ? T("List view") : T("Thumbnail grid"))) {
                a->grid_mode = !a->grid_mode;
                app_save_view_prefs(a);
            }
            const char *const sorts[] = {T("Relevance"), T("Added"), T("Title"), T("Size"), T("Date")};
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
                                .tooltip = a->sort_dir ? T("Descending") : T("Ascending"),
                                .disabled = a->sort_mode == 0)) {
                a->sort_dir = !a->sort_dir;
                a->grid_sort.descending = a->sort_dir != 0;
                a->offset = 0;
                app_trigger_search(a);
                app_save_view_prefs(a);
            }
        }
        filter_bar_draw(ui, a);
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
            if (a->q[0] || a->search_text[0] || a->ncat_filters || a->ntag_filters ||
                a->type_filter || a->date_filter || a->view_mode != 0) {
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
                int dropped = cui_dropzone(ui, "import-zone", .title = T("Drop files to import"),
                                           .description = T("PDF, images, text and any other file is stored safely"),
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
                            .kind = CUI_FILE_OPEN, .title = T("Import documents")}, path, sizeof path)) {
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
            cui_grid_column columns[] = {
                {T("Title"), 260, CUI_TEXT_LEFT, true, false, 0, false},
                {T("Type"), 76, CUI_TEXT_LEFT, false, false, 3, false},
                {T("Category"), 130, CUI_TEXT_LEFT, false, false, 4, false},
                {T("Tags"), 150, CUI_TEXT_LEFT, false, false, 5, false},
                {T("Added"), 102, CUI_TEXT_LEFT, true, false, 2, false},
                {T("Size"), 80, CUI_TEXT_RIGHT, true, false, 1, false},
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
                    if (tr.pressed && a->drag_doc == 0) {
                        cui_vec2 mp = cui_mouse_pos(ui);
                        a->drag_doc = hit->id;
                        a->drag_armed = true;
                        a->drag_active = false;
                        a->drag_x0 = mp.x;
                        a->drag_y0 = mp.y;
                    }
                    /* The data grid already applies the row click and its modifiers. */
                    if (tr.clicked) cui_focus_id(ui, grid_id);
                    cui_tooltip(ui, hit->title);
                    cui_data_grid_cell_text(ui, T(file_kind(hit->mime)));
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
                cui_progress(ui, 0, .indeterminate = true, .label = T("Importing"));
            } else {
                cui_progress(ui, value, .label = T("Importing"), .show_value = true);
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
                                .tooltip = T("First page"))) {
                app_go_page(a, 0);
                app_save_view_prefs(a);
            }
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_LEFT, .size = CUI_SIZE_SM, .disabled = page <= 0,
                                .tooltip = T("Previous page"))) {
                app_go_page(a, page - 1);
                app_save_view_prefs(a);
            }
            char page_now[32], page_all[32], page_label[128];
            snprintf(page_label, sizeof page_label, T("Page %s of %s"),
                     i18n_number(page + 1, page_now, sizeof page_now),
                     i18n_number(pages, page_all, sizeof page_all));
            cui_text(ui, page_label, .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_RIGHT, .size = CUI_SIZE_SM,
                                .disabled = page >= pages - 1, .tooltip = T("Next page"))) {
                app_go_page(a, page + 1);
                app_save_view_prefs(a);
            }
            if (cui_icon_button(ui, CUI_ICON_CHEVRONS_RIGHT, .size = CUI_SIZE_SM,
                                .disabled = page >= pages - 1, .tooltip = T("Last page"))) {
                app_go_page(a, pages - 1);
                app_save_view_prefs(a);
            }
            char range[160], range_first[32], range_last[32], range_total[32];
            int first_row = a->nhits > 0 ? a->offset + 1 : 0;
            int last_row = a->offset + a->nhits;
            snprintf(range, sizeof range, T("%s–%s of %s%s"),
                     i18n_number(first_row, range_first, sizeof range_first),
                     i18n_number(last_row, range_last, sizeof range_last),
                     i18n_number(a->total, range_total, sizeof range_total),
                     a->total_capped ? "+" : "");
            cui_text(ui, range, .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            int jumped = cui_input(ui, "page-jump", a->page_jump, sizeof a->page_jump,
                                   .size = CUI_SIZE_SM, .width = CUI_PX(56), .placeholder = T("Page"));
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
                char badge[128], nsel_text[32];
                i18n_number(nsel, nsel_text, sizeof nsel_text);
                if (nsel == a->nhits) snprintf(badge, sizeof badge, T("All %s selected"), nsel_text);
                else snprintf(badge, sizeof badge, T("%s selected"), nsel_text);
                cui_badge(ui, badge, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                int nimg = 0;
                for (int i = 0; i < a->nhits; i++)
                    if (a->selected[i] && strncmp(a->hits[i].mime, "image/", 6) == 0) nimg++;
                if (nimg > 0 && cui_button(ui, "Create PDF", .icon = CUI_ICON_IMAGE, .size = CUI_SIZE_SM,
                                           .tooltip = T("Create a PDF from the selected images"))) {
                    jn_id ids[JN_MAX_HITS];
                    int n = 0;
                    for (int i = 0; i < a->nhits; i++)
                        if (a->selected[i]) ids[n++] = a->hits[i].id;
                    dialog_open_scan_docs(a, ids, n);
                }
                if (cui_button(ui, "Print", .icon = CUI_ICON_PRINTER, .size = CUI_SIZE_SM,
                               .tooltip = T("Print selection (Ctrl P)")))
                    dialog_open_print(a);
                if (cui_button(ui, "Edit###bulk-edit", .icon = CUI_ICON_PENCIL, .size = CUI_SIZE_SM,
                               .tooltip = T("Edit selection")))
                    dialog_open_bulk(a);
                if (a->view_mode == 3) {
                    if (cui_button(ui, "Restore", .icon = CUI_ICON_UNDO_2, .size = CUI_SIZE_SM,
                                   .tooltip = T("Restore selection (Ctrl Shift R)")))
                        app_restore_selected(a);
                } else if (cui_button(ui, "Trash", .icon = CUI_ICON_TRASH_2, .variant = CUI_BUTTON_DANGER,
                                      .size = CUI_SIZE_SM, .tooltip = T("Move selection to trash (Delete)"))) {
                    jn_id ids[JN_MAX_HITS];
                    int n = 0;
                    for (int i = 0; i < a->nhits && n < JN_MAX_HITS; i++)
                        if (a->selected[i]) ids[n++] = a->hits[i].id;
                    app_trash_ids(a, ids, n);
                }
                if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = T("Clear selection"))) {
                    app_select_all(a, false);
                    app_refresh_preview(a, a->preview_id);
                }
            }
        }
    }
}

typedef struct drag_overlay {
    bool visible;
    bool has_target;
    cui_rect target;
    cui_vec2 mouse;
    cui_vec2 window;
    const char *title;
} drag_overlay;

/* Painted after every pane. The zero-height canvas still runs its paint
   callback; lifting its clip lets the overlay follow the pointer anywhere. */
static void paint_drag_overlay(cui_ctx *ui, cui_rect rect, void *user) {
    drag_overlay *p = user;
    if (!p->visible) return;
    cui_pop_clip(ui);
    if (p->has_target)
        cui_draw_rect_border(ui, p->target, CUI_CORNERS(6), CUI_TRANSPARENT,
                             CUI_COLOR_ACCENT, 2.0f);
    const char *title = p->title;
    if (title && title[0]) {
        float pad = 8.0f;
        cui_text_metrics metrics = cui_measure_text(ui, CUI_FONT_BODY, 12, title, -1);
        float w = metrics.width + pad * 2.0f;
        if (w > 280.0f) w = 280.0f;
        float h = metrics.height + pad * 2.0f;
        float x = p->mouse.x + 14.0f;
        float y = p->mouse.y + 14.0f;
        if (x + w > p->window.x - 6.0f) x = p->window.x - 6.0f - w;
        if (y + h > p->window.y - 6.0f) y = p->window.y - 6.0f - h;
        if (x < 6.0f) x = 6.0f;
        if (y < 6.0f) y = 6.0f;
        cui_rect label = {x, y, w, h};
        cui_draw_rect_border(ui, label, CUI_CORNERS(6), CUI_COLOR_SURFACE_RAISED, CUI_COLOR_BORDER, 1.0f);
        cui_push_clip(ui, (cui_rect){x + pad, y, w - pad * 2.0f, h});
        cui_draw_text(ui, CUI_FONT_BODY, 12, (cui_vec2){x + pad, y + (h - metrics.height) * 0.5f},
                      CUI_COLOR_FOREGROUND, title, -1);
        cui_pop_clip(ui);
    }
    cui_push_clip(ui, rect);
}

/* Arms on a title press, activates after the pointer travels past the click
   slop, and assigns on release over a published category rectangle. */
static void drag_update(cui_ctx *ui, app *a) {
    if (!a->drag_armed) return;
    cui_vec2 mouse = cui_mouse_pos(ui);
    bool down = cui_mouse_down(ui, CUI_MOUSE_LEFT);
    if (!a->drag_active) {
        float dx = mouse.x - a->drag_x0;
        float dy = mouse.y - a->drag_y0;
        if (dx * dx + dy * dy > 36.0f) a->drag_active = true;
    }
    if (!down) {
        if (a->drag_active) {
            for (int i = 0; i < a->ncat_rects; i++) {
                if (!rect_has_point(a->cat_rects[i], mouse)) continue;
                assign_to_category(a, &a->drag_doc, 1, a->cat_ids[i]);
                break;
            }
        }
        a->drag_doc = 0;
        a->drag_armed = false;
        a->drag_active = false;
        return;
    }
    if (!a->drag_active) return;

    int target = -1;
    for (int i = 0; i < a->ncat_rects; i++) {
        if (rect_has_point(a->cat_rects[i], mouse)) { target = i; break; }
    }
    drag_overlay overlay = {0};
    overlay.visible = true;
    overlay.mouse = mouse;
    overlay.window = cui_app_size(a->window);
    overlay.title = dragged_title(a, a->drag_doc);
    if (target >= 0) {
        overlay.has_target = true;
        overlay.target = a->cat_rects[target];
    }
    cui_canvas(ui, "drag-overlay", CUI_FILL, CUI_PX(0), paint_drag_overlay,
               &overlay, sizeof overlay);
}

void library_draw(cui_ctx *ui, app *a) {
    /* Pane toggles live outside this file; catch their effect once it is visible. */
    static bool prev_sidebar = true, prev_preview = true;
    if (a->show_sidebar != prev_sidebar || a->show_preview != prev_preview) {
        prev_sidebar = a->show_sidebar;
        prev_preview = a->show_preview;
        app_save_view_prefs(a);
    }
    /* A plain click that never crossed the drag slop clears its armed state here. */
    if (a->drag_armed && !a->drag_active && !cui_mouse_down(ui, CUI_MOUSE_LEFT)) {
        a->drag_doc = 0;
        a->drag_armed = false;
    }
    if (!a->show_sidebar) a->ncat_rects = 0;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        if (a->show_sidebar) sidebar_draw(ui, a);
        center_draw(ui, a);
        if (a->show_preview) preview_draw(ui, a);
    }
    drag_update(ui, a);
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
