#include "ui.h"

void categories_options(app *a, const char *const **items, int *count, jn_id **ids, int include_none,
                               const char *none_label) {
    static char labels[JN_MAX_CATS + 2][300];
    static const char *ptrs[JN_MAX_CATS + 2];
    static jn_id ids_buf[JN_MAX_CATS + 2];
    int n = 0;
    if (include_none) {
        snprintf(labels[0], sizeof labels[0], "%s", none_label ? none_label : T("Uncategorized"));
        ptrs[0] = labels[0];
        ids_buf[0] = 0;
        n = 1;
    }
    for (int i = 0; i < a->ncats && n < JN_MAX_CATS + 1; i++) {
        snprintf(labels[n], sizeof labels[n], "%s", a->cats[i].name);
        ptrs[n] = labels[n];
        ids_buf[n] = a->cats[i].id;
        n++;
    }
    *items = ptrs;
    *count = n;
    *ids = ids_buf;
}

int index_of_id(const jn_id *ids, int count, jn_id id) {
    for (int i = 0; i < count; i++)
        if (ids[i] == id) return i;
    return 0;
}

static void split_csv(const char *csv, const char **out, int cap, int *count) {
    static char *buffer;
    static size_t buffer_cap;
    size_t len = csv ? strlen(csv) : 0;
    if (len + 1 > buffer_cap) {
        char *grown = (char *)realloc(buffer, len + 1);
        if (!grown) {
            *count = 0;
            return;
        }
        buffer = grown;
        buffer_cap = len + 1;
    }
    if (len) memcpy(buffer, csv, len);
    buffer[len] = '\0';
    int n = 0;
    char *save = NULL;
    for (char *p = strtok_r(buffer, ",", &save); p && n < cap; p = strtok_r(NULL, ",", &save)) {
        while (*p == ' ') p++;
        if (*p) out[n++] = p;
    }
    *count = n;
}

/* A tag typed but not committed with a comma or Enter still belongs to the
 * document; append it before the field is serialized. The autocomplete keeps
 * the text because the footer runs in a different CUI id scope. */
static void commit_pending_tag(app *a, char *buf, size_t cap) {
    const char *tag = a->tag_auto.pending;
    if (!tag[0]) return;
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == ' ' || buf[len - 1] == ',')) len--;
    if (len + strlen(tag) + 3 >= cap) return;
    if (len) { buf[len++] = ','; buf[len++] = ' '; }
    snprintf(buf + len, cap - len, "%s", tag);
    a->tag_auto.pending[0] = 0;
}

void dialog_open_edit(app *a, jn_id id) {
    jn_doc doc;
    if (jn_get_doc(a->lib, id, &doc).code != JN_OK) {
        app_notify(a, T("Could not load this document"), CUI_TONE_DANGER);
        return;
    }
    a->edit_id = id;
    snprintf(a->e_title, sizeof a->e_title, "%s", doc.title);
    snprintf(a->e_notes, sizeof a->e_notes, "%s", doc.notes);
    snprintf(a->e_date, sizeof a->e_date, "%s", doc.doc_date);
    snprintf(a->e_tags, sizeof a->e_tags, "%s", doc.tags);
    a->e_cat = doc.category_id;
    snprintf(a->e_category, sizeof a->e_category, "%s", doc.category_name);
    a->tag_auto.pending[0] = 0;
    a->tag_auto.reset = true;
    a->dlg_edit = true;
}

void dialog_open_bulk(app *a) {
    a->bulk_tags[0] = '\0';
    a->bulk_cat = 0;
    memset(&a->tag_auto, 0, sizeof a->tag_auto);
    a->tag_auto.reset = true;
    a->dlg_bulk = true;
}

void dialog_open_rules(app *a) {
    app_load_rules(a);
    a->dlg_rules = true;
    a->rule_selected = 0;
}

void dialog_open_integrity(app *a) {
    a->dlg_integrity = true;
    jn_get_integrity(a->lib, &a->integrity);
}

void dialog_show_audit(app *a) {
    app_reload_audit(a);
    a->dlg_audit = true;
}

static void edit_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_edit) return;
    if (!cui_dialog_begin(ui, T("Edit document"), &a->dlg_edit, &(cui_dialog_opts){.description = T("Metadata only; the stored file is immutable."), .width = 560})) return;
    cui_column(ui, .gap = 10) {
        cui_input(ui, "e-title", a->e_title, sizeof a->e_title, .label = T("Title"));
        cui_input(ui, "e-date", a->e_date, sizeof a->e_date, .label = T("Document date"),
                  .placeholder = "YYYY-MM-DD");
        const char *const *items = NULL;
        int count = 0;
        jn_id *ids = NULL;
        categories_options(a, &items, &count, &ids, 1, T("Uncategorized"));
        int cat_index = index_of_id(ids, count, a->e_cat);
        if (cui_select(ui, "e-cat", items, count, &cat_index, .label = T("Category")))
            a->e_cat = ids[cat_index];
        tag_autocomplete_draw(ui, a, "e", &a->tag_auto, a->e_tags, sizeof a->e_tags, "Tags");
        cui_textarea(ui, "e-notes", a->e_notes, sizeof a->e_notes, .label = T("Notes"), .height = 120);
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###edit-cancel")) a->dlg_edit = false;
    if (cui_button(ui, "Save###edit-save", .variant = CUI_BUTTON_PRIMARY)) {
        jn_doc before;
        bool have_before = jn_get_doc(a->lib, a->edit_id, &before).code == JN_OK;
        jn_doc_patch patch = {0};
        patch.set_title = 1;
        patch.title = a->e_title;
        patch.set_notes = 1;
        patch.notes = a->e_notes;
        patch.set_doc_date = 1;
        patch.doc_date = a->e_date;
        jn_status st = jn_update_doc(a->lib, a->edit_id, &patch);
        if (st.code == JN_OK) {
            const char *tags[JN_MAX_TAGS];
            int n = 0;
            commit_pending_tag(a, a->e_tags, sizeof a->e_tags);
            split_csv(a->e_tags, tags, JN_MAX_TAGS, &n);
            st = jn_set_tags(a->lib, a->edit_id, tags, n);
        }
        if (st.code == JN_OK) st = jn_assign_category(a->lib, a->edit_id, a->e_cat);
        if (st.code == JN_OK) {
            if (have_before && before.category_id != a->e_cat)
                app_push_undo(a, 3, a->edit_id, before.category_id, before.tags);
            else if (have_before)
                app_push_undo(a, 2, a->edit_id, before.category_id, before.tags);
            app_notify(a, T("Document updated"), CUI_TONE_SUCCESS);
            a->dlg_edit = false;
            app_refresh_lists(a);
            app_refresh_preview(a, a->edit_id);
            app_trigger_search(a);
        } else {
            app_status(a, st.msg);
        }
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void bulk_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_bulk) return;
    int count = app_selected_count(a);
    if (!cui_dialog_begin(ui, T("Edit selection"), &a->dlg_bulk,
                          &(cui_dialog_opts){.description = T("Apply tags and a category to the selected documents."),
                                             .width = 480})) return;
    cui_column(ui, .gap = 10) {
        cui_textf(ui, "%d %s", count, T("document(s) selected"));
        tag_autocomplete_draw(ui, a, "b", &a->tag_auto, a->bulk_tags, sizeof a->bulk_tags,
                              "Replace tags with");
        const char *const *items = NULL;
        int n = 0;
        jn_id *ids = NULL;
        categories_options(a, &items, &n, &ids, 1, T("No change"));
        int idx = index_of_id(ids, n, a->bulk_cat);
        if (cui_select(ui, "b-cat", items, n, &idx, .label = T("Category")))
            a->bulk_cat = ids[idx];
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###bulk-cancel")) a->dlg_bulk = false;
    if (cui_button(ui, "Apply###bulk-apply", .variant = CUI_BUTTON_PRIMARY)) {
        int failures = 0;
        jn_id moved[JN_MAX_HITS], prev_cats[JN_MAX_HITS];
        int nmoved = 0;
        commit_pending_tag(a, a->bulk_tags, sizeof a->bulk_tags);
        for (int i = 0; i < a->nhits; i++) {
            if (!a->selected[i]) continue;
            jn_id id = a->hits[i].id;
            if (a->bulk_tags[0]) {
                const char *tags[JN_MAX_TAGS];
                int tn = 0;
                split_csv(a->bulk_tags, tags, JN_MAX_TAGS, &tn);
                if (jn_set_tags(a->lib, id, tags, tn).code != JN_OK) failures++;
            }
            if (a->bulk_cat != 0) {
                jn_doc before;
                jn_id prev = 0;
                bool have_prev = jn_get_doc(a->lib, id, &before).code == JN_OK;
                if (have_prev) prev = before.category_id;
                if (jn_assign_category(a->lib, id, a->bulk_cat).code != JN_OK) failures++;
                else if (have_prev && prev != a->bulk_cat && nmoved < JN_MAX_HITS) {
                    moved[nmoved] = id;
                    prev_cats[nmoved] = prev;
                    nmoved++;
                }
            }
        }
        if (failures) app_notify(a, T("Some documents could not be updated"), CUI_TONE_WARNING);
        else {
            if (nmoved) {
                app_push_undo_categories(a, moved, prev_cats, nmoved);
                snprintf(a->toast_action, sizeof a->toast_action, "Undo");
            }
            app_notify(a, T("Selection updated"), CUI_TONE_SUCCESS);
        }
        a->dlg_bulk = false;
        app_refresh_lists(a);
        app_trigger_search(a);
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

void dialog_open_category_rename(app *a, jn_id id) {
    for (int i = 0; i < a->ncats; i++) {
        if (a->cats[i].id != id) continue;
        snprintf(a->cat_rename_name, sizeof a->cat_rename_name, "%s", a->cats[i].name);
        break;
    }
    a->cat_rename_id = id;
    a->dlg_cat_rename = true;
}

void dialog_open_category_delete(app *a, jn_id id) {
    if (jn_category_delete_impact(a->lib, id, &a->cat_impact).code != JN_OK) return;
    a->cat_delete_id = id;
    a->dlg_cat_delete = true;
}

static void category_rename_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_cat_rename) return;
    if (!cui_dialog_begin(ui, T("Rename category"), &a->dlg_cat_rename, &(cui_dialog_opts){.width = 420})) return;
    cui_column(ui, .gap = 10) {
        cui_input(ui, "cr-name", a->cat_rename_name, sizeof a->cat_rename_name, .label = T("Name"),
                  .autofocus = true);
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###cat-rename-cancel")) a->dlg_cat_rename = false;
    if (cui_button(ui, "Save", .variant = CUI_BUTTON_PRIMARY)) {
        jn_status st = jn_rename_category(a->lib, a->cat_rename_id, a->cat_rename_name);
        if (st.code == JN_OK) {
            app_notify(a, T("Category renamed"), CUI_TONE_SUCCESS);
            a->dlg_cat_rename = false;
            app_refresh_lists(a);
            app_trigger_search(a);
        } else {
            app_status(a, st.msg);
        }
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void category_delete_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_cat_delete) return;
    char title[300];
    snprintf(title, sizeof title, "%s###cat-delete", T("Delete category"));
    if (!cui_dialog_begin(ui, title, &a->dlg_cat_delete, &(cui_dialog_opts){.width = 480})) return;
    const char *destination = a->cat_impact.destination_name[0] ? a->cat_impact.destination_name
                                                                : T("Uncategorized");
    cui_column(ui, .gap = 8) {
        cui_text(ui, a->cat_impact.name, .font = CUI_FONT_MEDIUM);
        char line[512];
        snprintf(line, sizeof line, T("%d document(s) move to \"%s\"."),
                 a->cat_impact.document_count, destination);
        cui_text(ui, line);
        if (a->cat_impact.child_count > 0) {
            char kids[512];
            snprintf(kids, sizeof kids,
                     a->cat_impact.child_count == 1 ? T("1 subcategory moves up one level.")
                                                    : T("%d subcategories move up one level."),
                     a->cat_impact.child_count);
            cui_text(ui, kids);
        }
        cui_muted(ui, T("No documents are deleted."));
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###cat-delete-cancel")) a->dlg_cat_delete = false;
    if (cui_button(ui, "Delete", .variant = CUI_BUTTON_DANGER)) {
        jn_status st = jn_delete_category(a->lib, a->cat_delete_id);
        if (st.code == JN_OK) {
            app_remove_cat_filter(a, a->cat_delete_id);
            app_notify(a, T("Category deleted"), CUI_TONE_SUCCESS);
            a->dlg_cat_delete = false;
            app_refresh_lists(a);
            app_trigger_search(a);
            if (a->preview_id) app_refresh_preview(a, a->preview_id);
        } else {
            app_status(a, st.msg);
        }
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

/* A tag rename or delete changes the tag text a tab cached, so re-read it. */
static void refresh_tab_meta(app *a) {
    for (int i = 0; i < a->ntab; i++) {
        a->tabs[i].meta_loaded = false;
        a->tabs[i].meta_failed = false;
    }
}

void dialog_open_tag_rename(app *a, jn_id id) {
    for (int i = 0; i < a->ntags; i++) {
        if (a->tags[i].id != id) continue;
        snprintf(a->tag_rename_name, sizeof a->tag_rename_name, "%s", a->tags[i].name);
        break;
    }
    a->tag_rename_id = id;
    a->dlg_tag_rename = true;
}

void dialog_open_tag_delete(app *a, jn_id id) {
    a->tag_delete_docs = 0;
    for (int i = 0; i < a->ntags; i++)
        if (a->tags[i].id == id) { a->tag_delete_docs = a->tags[i].document_count; break; }
    a->tag_delete_id = id;
    a->dlg_tag_delete = true;
}

static void tag_rename_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_tag_rename) return;
    if (!cui_dialog_begin(ui, T("Rename tag"), &a->dlg_tag_rename, &(cui_dialog_opts){.width = 420})) return;
    cui_column(ui, .gap = 10) {
        cui_input(ui, "tr-name", a->tag_rename_name, sizeof a->tag_rename_name, .label = T("Name"),
                  .autofocus = true);
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###tag-rename-cancel")) a->dlg_tag_rename = false;
    if (cui_button(ui, "Save", .variant = CUI_BUTTON_PRIMARY)) {
        jn_status st = jn_rename_tag(a->lib, a->tag_rename_id, a->tag_rename_name);
        if (st.code == JN_OK) {
            app_notify(a, T("Tag renamed"), CUI_TONE_SUCCESS);
            a->dlg_tag_rename = false;
            app_refresh_lists(a);
            app_trigger_search(a);
            refresh_tab_meta(a);
            if (a->preview_id) app_refresh_preview(a, a->preview_id);
        } else {
            app_status(a, st.msg);
        }
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void tag_delete_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_tag_delete) return;
    char title[300];
    snprintf(title, sizeof title, "%s###tag-delete", T("Delete tag"));
    if (!cui_dialog_begin(ui, title, &a->dlg_tag_delete, &(cui_dialog_opts){.width = 480})) return;
    char name[300] = "";
    for (int i = 0; i < a->ntags; i++)
        if (a->tags[i].id == a->tag_delete_id) { snprintf(name, sizeof name, "%s", a->tags[i].name); break; }
    cui_column(ui, .gap = 8) {
        cui_text(ui, name, .font = CUI_FONT_MEDIUM);
        char line[512];
        snprintf(line, sizeof line, T("%d document(s) lose this tag."), a->tag_delete_docs);
        cui_text(ui, line);
        cui_muted(ui, T("No documents or files are deleted."));
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###tag-delete-cancel")) a->dlg_tag_delete = false;
    if (cui_button(ui, "Delete", .variant = CUI_BUTTON_DANGER)) {
        jn_status st = jn_delete_tag(a->lib, a->tag_delete_id);
        if (st.code == JN_OK) {
            app_remove_tag_filter(a, a->tag_delete_id);
            app_notify(a, T("Tag deleted"), CUI_TONE_SUCCESS);
            a->dlg_tag_delete = false;
            app_refresh_lists(a);
            app_trigger_search(a);
            refresh_tab_meta(a);
            if (a->preview_id) app_refresh_preview(a, a->preview_id);
        } else {
            app_status(a, st.msg);
        }
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void newcat_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_newcat) return;
    if (!cui_dialog_begin(ui, T("New category"), &a->dlg_newcat, &(cui_dialog_opts){.width = 420})) return;
    cui_column(ui, .gap = 10) {
        cui_input(ui, "nc-name", a->newcat_name, sizeof a->newcat_name, .label = T("Name"), .autofocus = true);
        const char *const *items = NULL;
        int count = 0;
        jn_id *ids = NULL;
        categories_options(a, &items, &count, &ids, 1, T("Top level"));
        int idx = index_of_id(ids, count, a->newcat_parent);
        if (cui_select(ui, "nc-parent", items, count, &idx, .label = T("Parent")))
            a->newcat_parent = ids[idx];
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###newcat-cancel")) a->dlg_newcat = false;
    if (cui_button(ui, "Create", .variant = CUI_BUTTON_PRIMARY)) {
        jn_id id = 0;
        jn_status st = jn_create_category(a->lib, a->newcat_name, a->newcat_parent, &id);
        if (st.code == JN_OK) {
            app_notify(a, T("Category created"), CUI_TONE_SUCCESS);
            a->dlg_newcat = false;
            a->newcat_name[0] = '\0';
            app_refresh_lists(a);
        } else {
            app_status(a, st.msg);
        }
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void settings_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_settings) return;
    if (!cui_dialog_begin(ui, T("Settings"), &a->dlg_settings,
                          &(cui_dialog_opts){.description = T("Stored in config.json in the library."), .width = 620})) return;
    char buf[32];
    cui_column(ui, .gap = 10) {
        cui_label(ui, "Library folder");
        cui_row(ui, .gap = 8, .width = CUI_FILL) {
            char shown[1200];
            snprintf(shown, sizeof shown, "%s###lib-path", a->lib_root);
            cui_input(ui, "s-libroot", a->lib_root, sizeof a->lib_root, .hint = T("Folder that holds library.db"));
            (void)shown;
            if (cui_button(ui, "Browse###lib-browse", .icon = CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM)) {
                char picked[1024];
                if (cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_FOLDER, .title = T("Choose a library folder")}, picked, sizeof picked))
                    snprintf(a->lib_root, sizeof a->lib_root, "%s", picked);
            }
            if (cui_button(ui, "Open###lib-open", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_PRIMARY,
                           .disabled = !a->lib_root[0] || strcmp(a->lib_root, jn_library_root(a->lib)) == 0)) {
                char root[1024];
                snprintf(root, sizeof root, "%s", a->lib_root);
                a->dlg_settings = false;
                app_switch_library(a, root);
            }
        }
        cui_muted(ui, "Switching opens another library; the current one stays on disk untouched.");

        cui_label(ui, "Documents folder");
        cui_row(ui, .gap = 8, .width = CUI_FILL) {
            cui_input(ui, "s-filesdir", a->set_files_dir, sizeof a->set_files_dir,
                      .hint = T("Empty keeps files inside the library folder"));
            if (cui_button(ui, "Browse###files-browse", .icon = CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM)) {
                char picked[1024];
                if (cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_FOLDER, .title = T("Choose a folder for stored documents")}, picked, sizeof picked))
                    snprintf(a->set_files_dir, sizeof a->set_files_dir, "%s", picked);
            }
            if (cui_button(ui, "Use default###files-default", .size = CUI_SIZE_SM, .disabled = !a->set_files_dir[0]))
                a->set_files_dir[0] = '\0';
        }
        cui_muted(ui, "Applies to the next start. Existing documents stay where they are.");

        cui_separator(ui);
        cui_label(ui, "Appearance");
        /* Language and calendar share a row; six numeric fields share two rows.
           The dialog then fits the smallest window without scrolling. */
        cui_row(ui, .gap = 8, .width = CUI_FILL) {
            /* Two options each; buttons with a selected state read clearly in
               both directions and need no popup. */
            cui_label(ui, "Language");
            if (cui_button(ui, "English###locale-en", .size = CUI_SIZE_SM,
                           .variant = a->set_locale ? CUI_BUTTON_OUTLINE : CUI_BUTTON_PRIMARY))
                a->set_locale = 0;
            if (cui_button(ui, "Persian###locale-fa", .size = CUI_SIZE_SM,
                           .variant = a->set_locale ? CUI_BUTTON_PRIMARY : CUI_BUTTON_OUTLINE))
                a->set_locale = 1;
            cui_label(ui, "Calendar");
            if (cui_button(ui, "Gregorian###cal-greg", .size = CUI_SIZE_SM,
                           .variant = a->set_calendar ? CUI_BUTTON_OUTLINE : CUI_BUTTON_PRIMARY))
                a->set_calendar = 0;
            if (cui_button(ui, "Jalali###cal-jalali", .size = CUI_SIZE_SM,
                           .variant = a->set_calendar ? CUI_BUTTON_PRIMARY : CUI_BUTTON_OUTLINE))
                a->set_calendar = 1;
        }
        bool move = a->set_move;
        if (cui_switch(ui, T("Move files on import (instead of copy)"), &move)) a->set_move = move;
        cui_row(ui, .gap = 8, .width = CUI_FILL) {
            cui_label(ui, "Back arrow");
            if (cui_button(ui, "In front of tab###back-tab", .size = CUI_SIZE_SM,
                           .variant = a->set_back_pos == 0 ? CUI_BUTTON_PRIMARY : CUI_BUTTON_OUTLINE))
                a->set_back_pos = 0;
            if (cui_button(ui, "Before Library###back-library", .size = CUI_SIZE_SM,
                           .variant = a->set_back_pos == 1 ? CUI_BUTTON_PRIMARY : CUI_BUTTON_OUTLINE))
                a->set_back_pos = 1;
            if (cui_button(ui, "Before Command###back-command", .size = CUI_SIZE_SM,
                           .variant = a->set_back_pos == 2 ? CUI_BUTTON_PRIMARY : CUI_BUTTON_OUTLINE))
                a->set_back_pos = 2;
        }
        cui_muted(ui, "Closes the open tab. Saved with the rest of the settings.");
        cui_row(ui, .gap = 8, .width = CUI_FILL) {
            snprintf(buf, sizeof buf, "%d", a->set_thumb);
            if (cui_input(ui, "s-thumb", buf, sizeof buf, .label = T("Thumbnail size (px)")) & CUI_CHANGED)
                a->set_thumb = atoi(buf);
            snprintf(buf, sizeof buf, "%d", a->set_cache);
            if (cui_input(ui, "s-cache", buf, sizeof buf, .label = T("Page cache (MB)")) & CUI_CHANGED)
                a->set_cache = atoi(buf);
            snprintf(buf, sizeof buf, "%d", a->set_trash);
            if (cui_input(ui, "s-trash", buf, sizeof buf, .label = T("Trash retention (days)")) & CUI_CHANGED)
                a->set_trash = atoi(buf);
        }
        cui_row(ui, .gap = 8, .width = CUI_FILL) {
            snprintf(buf, sizeof buf, "%d", a->set_maxmb);
            if (cui_input(ui, "s-max", buf, sizeof buf, .label = T("Maximum import size (MB)")) & CUI_CHANGED)
                a->set_maxmb = atoi(buf);
            snprintf(buf, sizeof buf, "%d", a->set_workers);
            if (cui_input(ui, "s-workers", buf, sizeof buf, .label = T("Worker threads (0 = automatic)")) & CUI_CHANGED)
                a->set_workers = atoi(buf);
        }
        cui_muted(ui, "Changes to the worker count apply after restarting Jocasta.");
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###settings-cancel")) a->dlg_settings = false;
    if (cui_button(ui, "Save###settings-save", .variant = CUI_BUTTON_PRIMARY)) {
        jn_config cfg = {0};
        cfg.move_on_import = a->set_move;
        cfg.thumbnail_size = a->set_thumb;
        cfg.cache_mb = a->set_cache;
        cfg.trash_days = a->set_trash;
        cfg.max_file_mb = a->set_maxmb;
        cfg.workers = a->set_workers;
        snprintf(cfg.files_dir, sizeof cfg.files_dir, "%s", a->set_files_dir);
        jn_status st = jn_save_config(a->lib, &cfg);
        if (st.code == JN_OK) st = jn_set_locale(a->lib, a->set_locale ? "fa" : "en");
        if (st.code == JN_OK) st = jn_set_calendar(a->lib, a->set_calendar ? "jalali" : "gregorian");
        if (st.code == JN_OK) {
            a->back_pos = a->set_back_pos;
            app_save_view_prefs(a);
            i18n_reload(a);
            app_notify(a, T("Settings saved"), CUI_TONE_SUCCESS);
            a->dlg_settings = false;
        } else {
            app_status(a, st.msg);
        }
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void help_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_help) return;
    if (!cui_dialog_begin(ui, T("Keyboard shortcuts"), &a->dlg_help, &(cui_dialog_opts){.width = 520})) return;
    static const char *const keys[] = {
        "Ctrl K", "Command palette", "Ctrl O", "Import files", "Ctrl F", "Focus search",
        "Ctrl ,", "Settings", "Ctrl P", "Print the selection or document",
        "Ctrl Shift P", "Create a PDF from images",
        "F1", "This help", "Enter", "Open selected document",
        "Delete", "Move selection to trash", "Ctrl A", "Select all results",
        "PageUp / PageDown", "Previous / next page", "Ctrl + wheel", "Zoom the page",
    };
    cui_column(ui, .gap = 6) {
        for (int i = 0; i < (int)(sizeof keys / sizeof keys[0]); i += 2) {
            cui_row(ui, .gap = 12) {
                cui_kbd(ui, keys[i]);
                cui_text(ui, keys[i + 1]);
            }
        }
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Close###help-close", .variant = CUI_BUTTON_PRIMARY)) a->dlg_help = false;
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void rules_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_rules) return;
    if (!cui_dialog_begin(ui, T("Classification rules"), &a->dlg_rules,
                          &(cui_dialog_opts){.description = T("Rules run in priority order. A dry run previews changes before applying."),
                                             .width = 780})) return;
    app_load_rules(a);
    cui_row(ui, .gap = 16, .width = CUI_FILL) {
        cui_column(ui, .width = CUI_PCT(46), .gap = 6) {
            cui_label(ui, "Rules");
            for (int i = 0; i < a->nrules; i++) {
                char label[400];
                snprintf(label, sizeof label, "%d · %s", a->rules[i].priority, a->rules[i].name);
                if (cui_list_item(ui, label, .selected = a->rule_selected == i,
                                  .subtitle = a->rules[i].pattern,
                                  .icon = a->rules[i].enabled ? CUI_ICON_CHECK : CUI_ICON_X)) {
                    a->rule_selected = i;
                    a->rule_edit_new = false;
                    a->rule_edit_id = a->rules[i].id;
                }
            }
            cui_row(ui, .gap = 6) {
                if (cui_button(ui, "New", .icon = CUI_ICON_PLUS, .size = CUI_SIZE_SM)) {
                    memset(&a->rule_edit, 0, sizeof a->rule_edit);
                    a->rule_edit.priority = 100;
                    snprintf(a->rule_edit.name, sizeof a->rule_edit.name, "%s", T("New rule"));
                    snprintf(a->rule_edit.match_field, sizeof a->rule_edit.match_field, "filename");
                    snprintf(a->rule_edit.match_type, sizeof a->rule_edit.match_type, "contains");
                    a->rule_edit.enabled = 1;
                    a->rule_edit.set_category_id = 0;
                    a->rule_edit.add_tag_id = 0;
                    snprintf(a->rule_name, sizeof a->rule_name, "%s", T("New rule"));
                    a->rule_pattern[0] = '\0';
                    snprintf(a->rule_priority, sizeof a->rule_priority, "%d", 100);
                    a->rule_field = 0;
                    a->rule_type = 0;
                    a->rule_category = 0;
                    a->rule_tag = 0;
                    a->rule_enabled = true;
                    a->rule_edit_new = true;
                    a->rule_edit_id = 0;
                }
                if (cui_button(ui, "Delete", .icon = CUI_ICON_TRASH_2, .size = CUI_SIZE_SM,
                               .variant = CUI_BUTTON_DANGER, .disabled = a->nrules == 0)) {
                    if (a->rule_selected < a->nrules)
                        jn_delete_rule(a->lib, a->rules[a->rule_selected].id);
                    a->rule_selected = 0;
                }
            }
        }
        cui_column(ui, .width = CUI_FILL, .gap = 8) {
            if (a->nrules > 0 && a->rule_selected < a->nrules && !a->rule_edit_new) {
                jn_rule *r = &a->rules[a->rule_selected];
                a->rule_edit_id = r->id;
                snprintf(a->rule_name, sizeof a->rule_name, "%s", r->name);
                snprintf(a->rule_pattern, sizeof a->rule_pattern, "%s", r->pattern);
                snprintf(a->rule_priority, sizeof a->rule_priority, "%d", r->priority);
                a->rule_field = strcmp(r->match_field, "text") == 0 ? 1 : strcmp(r->match_field, "mime") == 0 ? 2 :
                                strcmp(r->match_field, "folder") == 0 ? 3 : 0;
                a->rule_type = strcmp(r->match_type, "regex") == 0 ? 1 : strcmp(r->match_type, "ext") == 0 ? 2 :
                               strcmp(r->match_type, "equals") == 0 ? 3 : 0;
                a->rule_category = r->set_category_id;
                a->rule_tag = r->add_tag_id;
                a->rule_enabled = r->enabled != 0;
                a->rule_edit_new = true;
            }
            if (!a->rule_edit_new) {
                cui_muted(ui, "Select a rule to edit or create a new one.");
            } else {
                cui_input(ui, "r-name", a->rule_name, sizeof a->rule_name, .label = T("Name"));
                const char *const fields[] = {T("Filename"), T("Extracted text"), T("MIME type"), T("Source folder")};
                const char *const types[] = {T("Contains"), T("Regex"), T("Extension"), T("Equals")};
                cui_row(ui, .gap = 8) {
                    if (cui_select(ui, "r-field", fields, 4, &a->rule_field, .label = T("Match field")))
                        a->rule_edit_new = true;
                    if (cui_select(ui, "r-type", types, 4, &a->rule_type, .label = T("Match type")))
                        a->rule_edit_new = true;
                }
                cui_input(ui, "r-pattern", a->rule_pattern, sizeof a->rule_pattern, .label = T("Pattern"));
                cui_input(ui, "r-priority", a->rule_priority, sizeof a->rule_priority, .label = T("Priority"));
                const char *const *items = NULL;
                int count = 0;
                jn_id *ids = NULL;
                categories_options(a, &items, &count, &ids, 1, T("No category"));
                int idx = index_of_id(ids, count, a->rule_category);
                if (cui_select(ui, "r-cat", items, count, &idx, .label = T("Set category")))
                    a->rule_category = ids[idx];
                static char tag_labels[JN_MAX_TAGS + 1][300];
                static const char *tag_ptrs[JN_MAX_TAGS + 1];
                static jn_id tag_ids[JN_MAX_TAGS + 1];
                int tn = 0;
                snprintf(tag_labels[0], sizeof tag_labels[0], "%s", T("No tag"));
                tag_ptrs[0] = tag_labels[0];
                tag_ids[0] = 0;
                tn = 1;
                for (int i = 0; i < a->ntags; i++) {
                    snprintf(tag_labels[tn], sizeof tag_labels[tn], "%s", a->tags[i].name);
                    tag_ptrs[tn] = tag_labels[tn];
                    tag_ids[tn] = a->tags[i].id;
                    tn++;
                }
                int tidx = index_of_id(tag_ids, tn, a->rule_tag);
                if (cui_select(ui, "r-tag", tag_ptrs, tn, &tidx, .label = T("Add tag")))
                    a->rule_tag = tag_ids[tidx];
                bool enabled = a->rule_enabled;
                if (cui_checkbox(ui, T("Enabled"), &enabled)) a->rule_enabled = enabled;
                cui_row(ui, .gap = 8) {
                    if (cui_button(ui, "Save rule", .variant = CUI_BUTTON_PRIMARY)) {
                        jn_rule rule;
                        memset(&rule, 0, sizeof rule);
                        rule.id = a->rule_edit_id;
                        snprintf(rule.name, sizeof rule.name, "%s", a->rule_name);
                        snprintf(rule.pattern, sizeof rule.pattern, "%s", a->rule_pattern);
                        rule.priority = atoi(a->rule_priority);
                        static const char *const field_names[] = {"filename", "text", "mime", "folder"};
                        static const char *const type_names[] = {"contains", "regex", "ext", "equals"};
                        snprintf(rule.match_field, sizeof rule.match_field, "%s", field_names[a->rule_field]);
                        snprintf(rule.match_type, sizeof rule.match_type, "%s", type_names[a->rule_type]);
                        rule.set_category_id = a->rule_category;
                        rule.add_tag_id = a->rule_tag;
                        rule.enabled = a->rule_enabled ? 1 : 0;
                        jn_id rid = 0;
                        jn_status st = jn_save_rule(a->lib, &rule, &rid);
                        if (st.code == JN_OK) {
                            app_notify(a, T("Rule saved"), CUI_TONE_SUCCESS);
                            app_load_rules(a);
                            a->rule_edit_new = false;
                        } else app_status(a, st.msg);
                    }
                    if (cui_button(ui, "Dry run", .icon = CUI_ICON_PLAY)) {
                        jn_run_rules(a->lib, 1);
                        a->rule_preview_ready = false;
                        a->rule_apply = false;
                        app_status(a, T("Dry run started"));
                    }
                    if (cui_button(ui, "Apply###rules-apply", .variant = CUI_BUTTON_OUTLINE, .disabled = !a->rule_preview_ready)) {
                        jn_run_rules(a->lib, 0);
                        a->rule_apply = true;
                        app_status(a, T("Applying rules…"));
                    }
                }
            }
            if (a->rule_preview_ready) {
                cui_label(ui, "Dry-run preview");
                cui_muted(ui, "Scanned documents; rows below would change.");
                int first = 0, last = 0;
                const cui_grid_column cols[] = {
                    {T("Document"), 260, CUI_TEXT_LEFT, false, false, 0, false},
                    {T("Category"), 130, CUI_TEXT_LEFT, false, false, 0, false},
                    {T("Tags"), 160, CUI_TEXT_LEFT, false, false, 0, false},
                    {T("Rules"), 180, CUI_TEXT_LEFT, false, false, 0, false},
                };
                int rows = a->rule_preview.row_count;
                if (cui_data_grid_begin(ui, "preview", cols, 4, rows, &first, &last, .striped = true)) {
                    for (int r = first; r < last; r++) {
                        cui_data_grid_row(ui, r);
                        cui_data_grid_cell_text(ui, a->rule_preview.rows[r].title);
                        cui_data_grid_cell_text(ui, a->rule_preview.rows[r].category);
                        cui_data_grid_cell_text(ui, a->rule_preview.rows[r].tags);
                        cui_data_grid_cell_text(ui, a->rule_preview.rows[r].rules);
                    }
                    cui_data_grid_end(ui);
                }
            }
        }
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Close###rules-close")) a->dlg_rules = false;
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void integrity_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_integrity) return;
    if (!cui_dialog_begin(ui, T("Library integrity"), &a->dlg_integrity,
                          &(cui_dialog_opts){.description = T("Checks stored originals against the database."),
                                             .width = 720})) return;
    jn_status st = jn_get_integrity(a->lib, &a->integrity);
    if (st.code == JN_OK) a->integrity_loaded = true;
    if (!a->integrity_loaded) {
        cui_row(ui, .gap = 8) { cui_spinner(ui, 20); cui_text(ui, "Checking…"); }
    } else {
        char buf[32];
        snprintf(buf, sizeof buf, "%lld", (long long)a->integrity.scanned);
        cui_row(ui, .gap = 20) {
            cui_metric(ui, T("Scanned"), buf);
            snprintf(buf, sizeof buf, "%lld", (long long)a->integrity.missing);
            cui_metric(ui, T("Missing"), buf);
            snprintf(buf, sizeof buf, "%lld", (long long)a->integrity.orphans);
            cui_metric(ui, T("Orphans"), buf);
            snprintf(buf, sizeof buf, "%lld", (long long)a->integrity.size_mismatches);
            cui_metric(ui, T("Size"), buf);
            snprintf(buf, sizeof buf, "%lld", (long long)a->integrity.hash_mismatches);
            cui_metric(ui, T("Hash"), buf);
        }
        if (a->integrity.issue_count == 0)
            cui_alert(ui, T("No problems found"), .tone = CUI_TONE_SUCCESS, .dismissible = false);
        else {
            const cui_grid_column cols[] = {
                {T("Issue"), 130, CUI_TEXT_LEFT, false, false, 0, false},
                {T("Path"), 360, CUI_TEXT_LEFT, false, false, 0, false},
                {T("Detail"), 220, CUI_TEXT_LEFT, false, false, 0, false},
            };
            int first = 0, last = 0;
            if (cui_data_grid_begin(ui, "integrity", cols, 3, a->integrity.issue_count, &first, &last,
                                    .striped = true)) {
                const char *const kinds[] = {T("Missing"), T("Orphan"), T("Size"), T("Hash")};
                for (int r = first; r < last; r++) {
                    cui_data_grid_row(ui, r);
                    int k = a->integrity.issues[r].kind;
                    cui_data_grid_cell_text(ui, k >= 0 && k < 4 ? kinds[k] : "?");
                    cui_data_grid_cell_text(ui, a->integrity.issues[r].rel_path);
                    cui_data_grid_cell_text(ui, a->integrity.issues[r].detail);
                }
                cui_data_grid_end(ui);
            }
        }
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Check", .icon = CUI_ICON_REFRESH_CW)) {
        jn_status st = jn_start_integrity(a->lib, 0);
        if (st.code == JN_OK) a->integrity_loaded = false;
        else app_status(a, st.msg);
    }
    if (cui_button(ui, "Full hash")) {
        jn_status st = jn_start_integrity(a->lib, 1);
        if (st.code == JN_OK) a->integrity_loaded = false;
        else app_status(a, st.msg);
    }
    if (cui_button(ui, "Close###integrity-close")) a->dlg_integrity = false;
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void audit_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_audit) return;
    if (!cui_dialog_begin(ui, T("Audit log"), &a->dlg_audit, &(cui_dialog_opts){.width = 720})) return;
    const cui_grid_column cols[] = {
        {T("Time"), 160, CUI_TEXT_LEFT, false, false, 0, false},
        {T("Action"), 120, CUI_TEXT_LEFT, false, false, 0, false},
        {T("Document"), 90, CUI_TEXT_LEFT, false, false, 0, false},
        {T("Detail"), 320, CUI_TEXT_LEFT, false, false, 0, false},
    };
    int first = 0, last = 0;
    if (cui_data_grid_begin(ui, "audit", cols, 4, a->naudit, &first, &last, .striped = true)) {
        for (int r = first; r < last; r++) {
            cui_data_grid_row(ui, r);
            cui_data_grid_cell_text(ui, a->audit[r].at);
            cui_data_grid_cell_text(ui, a->audit[r].action);
            char id[32];
            snprintf(id, sizeof id, "%lld", (long long)a->audit[r].document_id);
            cui_data_grid_cell_text(ui, id);
            cui_data_grid_cell_text(ui, a->audit[r].detail);
        }
        cui_data_grid_end(ui);
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Close###audit-close")) a->dlg_audit = false;
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

void dialogs_draw(cui_ctx *ui, app *a) {
    edit_dialog(ui, a);
    bulk_dialog(ui, a);
    newcat_dialog(ui, a);
    category_rename_dialog(ui, a);
    category_delete_dialog(ui, a);
    tag_rename_dialog(ui, a);
    tag_delete_dialog(ui, a);
    settings_dialog(ui, a);
    help_dialog(ui, a);
    rules_dialog(ui, a);
    integrity_dialog(ui, a);
    audit_dialog(ui, a);
    print_dialog_draw(ui, a);
    scan_dialog_draw(ui, a);
}

void commands_draw(cui_ctx *ui, app *a) {
    const cui_command cmds[] = {
        {T("Import files"), CUI_ICON_UPLOAD, T("Library"), "Ctrl O"},
        {T("Focus search"), CUI_ICON_SEARCH, T("Library"), "Ctrl F"},
        {T("Create PDF from images…"), CUI_ICON_IMAGE, T("Library"), "Ctrl Shift P"},
        {T("Create PDF from selected images"), CUI_ICON_IMAGE, T("Library"), ""},
        {T("Print…"), CUI_ICON_PRINTER, T("Library"), "Ctrl P"},
        {T("New category"), CUI_ICON_PLUS, T("Organization"), ""},
        {T("Run classification (dry run)"), CUI_ICON_PLAY, T("Organization"), ""},
        {T("Check library integrity"), CUI_ICON_SHIELD, T("Maintenance"), ""},
        {T("Open storage dashboard"), CUI_ICON_DATABASE, T("Maintenance"), ""},
        {T("Toggle theme"), CUI_ICON_MOON, T("Appearance"), ""},
        {T("Settings"), CUI_ICON_SETTINGS, T("Appearance"), "Ctrl ,"},
        {T("Keyboard shortcuts"), CUI_ICON_KEYBOARD, T("Help"), "F1"},
    };
    int chosen = cui_command_palette(ui, &a->palette_open, cmds, (int)(sizeof cmds / sizeof cmds[0]));
    if (chosen < 0) return;
    switch (chosen) {
        case 0: {
            char path[1024];
            if (cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
                    .kind = CUI_FILE_OPEN, .title = T("Import documents")}, path, sizeof path)) {
                const char *paths[] = {path};
                uint64_t batch = 0;
                if (jn_import_paths(a->lib, paths, 1, 0, &batch).code == JN_OK) {
                    a->batch = batch;
                    a->importing = true;
                    a->imp_total = 1;
                    snprintf(a->imp_msg, sizeof a->imp_msg, "%s", path);
                }
            }
            break;
        }
        case 1: a->focus_search = true; break;
        case 2: dialog_open_scan(a); break;
        case 3: {
            jn_id ids[JN_MAX_HITS];
            int n = 0;
            for (int i = 0; i < a->nhits; i++)
                if (a->selected[i]) ids[n++] = a->hits[i].id;
            if (n) dialog_open_scan_docs(a, ids, n);
            else app_notify(a, T("Select one or more images first"), CUI_TONE_WARNING);
            break;
        }
        case 4: dialog_open_print(a); break;
        case 5: a->dlg_newcat = true; break;
        case 6:
            jn_run_rules(a->lib, 1);
            a->rule_preview_ready = false;
            dialog_open_rules(a);
            break;
        case 7:
            jn_start_integrity(a->lib, 0);
            a->integrity_loaded = false;
            a->dlg_integrity = true;
            break;
        case 8: a->screen = 1; a->active_tab = -1; app_reload_storage(a); break;
        case 9: app_set_theme(a, !a->dark); break;
        case 10: app_open_settings(a); break;
        case 11: a->dlg_help = true; break;
        default: break;
    }
}
