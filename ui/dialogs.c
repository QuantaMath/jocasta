#include "ui.h"

void categories_options(app *a, const char *const **items, int *count, jn_id **ids, int include_none,
                               const char *none_label) {
    static char labels[JN_MAX_CATS + 2][300];
    static const char *ptrs[JN_MAX_CATS + 2];
    static jn_id ids_buf[JN_MAX_CATS + 2];
    int n = 0;
    if (include_none) {
        snprintf(labels[0], sizeof labels[0], "%s", none_label ? none_label : "Uncategorized");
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

static void split_csv(const char *csv, const char **out, int *count) {
    static char buffers[8][1024];
    (void)buffers;
    static char buffer[1024];
    snprintf(buffer, sizeof buffer, "%s", csv ? csv : "");
    int n = 0;
    char *save = NULL;
    for (char *p = strtok_r(buffer, ",", &save); p && n < 32; p = strtok_r(NULL, ",", &save)) {
        while (*p == ' ') p++;
        if (*p) out[n++] = p;
    }
    *count = n;
}

void dialog_open_edit(app *a, jn_id id) {
    jn_doc doc;
    if (jn_get_doc(a->lib, id, &doc).code != JN_OK) {
        app_notify(a, "Could not load this document", CUI_TONE_DANGER);
        return;
    }
    a->edit_id = id;
    snprintf(a->e_title, sizeof a->e_title, "%s", doc.title);
    snprintf(a->e_notes, sizeof a->e_notes, "%s", doc.notes);
    snprintf(a->e_date, sizeof a->e_date, "%s", doc.doc_date);
    snprintf(a->e_tags, sizeof a->e_tags, "%s", doc.tags);
    a->e_cat = doc.category_id;
    snprintf(a->e_category, sizeof a->e_category, "%s", doc.category_name);
    a->dlg_edit = true;
}

void dialog_open_bulk(app *a) {
    a->bulk_tags[0] = '\0';
    a->bulk_cat = 0;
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
    if (!cui_dialog_begin(ui, "Edit document", &a->dlg_edit, &(cui_dialog_opts){.description = "Metadata only; the stored file is immutable.", .width = 560})) return;
    cui_column(ui, .gap = 10) {
        cui_input(ui, "e-title", a->e_title, sizeof a->e_title, .label = "Title");
        cui_input(ui, "e-date", a->e_date, sizeof a->e_date, .label = "Document date",
                  .placeholder = "YYYY-MM-DD");
        const char *const *items = NULL;
        int count = 0;
        jn_id *ids = NULL;
        categories_options(a, &items, &count, &ids, 1, "Uncategorized");
        int cat_index = index_of_id(ids, count, a->e_cat);
        if (cui_select(ui, "e-cat", items, count, &cat_index, .label = "Category"))
            a->e_cat = ids[cat_index];
        cui_input(ui, "e-tags", a->e_tags, sizeof a->e_tags, .label = "Tags",
                  .hint = "Separate tags with commas");
        cui_textarea(ui, "e-notes", a->e_notes, sizeof a->e_notes, .label = "Notes", .height = 120);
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
            const char *tags[32];
            int n = 0;
            split_csv(a->e_tags, tags, &n);
            st = jn_set_tags(a->lib, a->edit_id, tags, n);
        }
        if (st.code == JN_OK) st = jn_set_category(a->lib, a->edit_id, a->e_cat);
        if (st.code == JN_OK) {
            if (have_before && before.category_id != a->e_cat)
                app_push_undo(a, 3, a->edit_id, before.category_id, before.tags);
            else if (have_before)
                app_push_undo(a, 2, a->edit_id, before.category_id, before.tags);
            app_notify(a, "Document updated", CUI_TONE_SUCCESS);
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
    if (!cui_dialog_begin(ui, "Edit selection", &a->dlg_bulk,
                          &(cui_dialog_opts){.description = "Apply tags and a category to the selected documents.",
                                             .width = 480})) return;
    cui_column(ui, .gap = 10) {
        cui_textf(ui, "%d document(s) selected", count);
        cui_input(ui, "b-tags", a->bulk_tags, sizeof a->bulk_tags, .label = "Replace tags with",
                  .hint = "Leave empty to keep current tags");
        const char *const *items = NULL;
        int n = 0;
        jn_id *ids = NULL;
        categories_options(a, &items, &n, &ids, 1, "No change");
        int idx = index_of_id(ids, n, a->bulk_cat);
        if (cui_select(ui, "b-cat", items, n, &idx, .label = "Category"))
            a->bulk_cat = ids[idx];
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###bulk-cancel")) a->dlg_bulk = false;
    if (cui_button(ui, "Apply###bulk-apply", .variant = CUI_BUTTON_PRIMARY)) {
        int failures = 0;
        for (int i = 0; i < a->nhits; i++) {
            if (!a->selected[i]) continue;
            jn_id id = a->hits[i].id;
            if (a->bulk_tags[0]) {
                const char *tags[32];
                int tn = 0;
                split_csv(a->bulk_tags, tags, &tn);
                if (jn_set_tags(a->lib, id, tags, tn).code != JN_OK) failures++;
            }
            if (a->bulk_cat != 0) {
                if (jn_set_category(a->lib, id, a->bulk_cat).code != JN_OK) failures++;
            }
        }
        if (failures) app_notify(a, "Some documents could not be updated", CUI_TONE_WARNING);
        else app_notify(a, "Selection updated", CUI_TONE_SUCCESS);
        a->dlg_bulk = false;
        app_refresh_lists(a);
        app_trigger_search(a);
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void newcat_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_newcat) return;
    if (!cui_dialog_begin(ui, "New category", &a->dlg_newcat, &(cui_dialog_opts){.width = 420})) return;
    cui_column(ui, .gap = 10) {
        cui_input(ui, "nc-name", a->newcat_name, sizeof a->newcat_name, .label = "Name", .autofocus = true);
        const char *const *items = NULL;
        int count = 0;
        jn_id *ids = NULL;
        categories_options(a, &items, &count, &ids, 1, "Top level");
        int idx = index_of_id(ids, count, a->newcat_parent);
        if (cui_select(ui, "nc-parent", items, count, &idx, .label = "Parent"))
            a->newcat_parent = ids[idx];
    }
    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###newcat-cancel")) a->dlg_newcat = false;
    if (cui_button(ui, "Create", .variant = CUI_BUTTON_PRIMARY)) {
        jn_id id = 0;
        jn_status st = jn_create_category(a->lib, a->newcat_name, a->newcat_parent, &id);
        if (st.code == JN_OK) {
            app_notify(a, "Category created", CUI_TONE_SUCCESS);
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
    if (!cui_dialog_begin(ui, "Settings", &a->dlg_settings,
                          &(cui_dialog_opts){.description = "Stored in config.json in the library.", .width = 620})) return;
    char buf[32];
    cui_column(ui, .gap = 10) {
        cui_label(ui, "Library folder");
        cui_row(ui, .gap = 8, .width = CUI_FILL) {
            char shown[1200];
            snprintf(shown, sizeof shown, "%s###lib-path", a->lib_root);
            cui_input(ui, "s-libroot", a->lib_root, sizeof a->lib_root, .hint = "Folder that holds library.db");
            (void)shown;
            if (cui_button(ui, "Browse###lib-browse", .icon = CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM)) {
                char picked[1024];
                if (cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_FOLDER, .title = "Choose a library folder"}, picked, sizeof picked))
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
                      .hint = "Empty keeps files inside the library folder");
            if (cui_button(ui, "Browse###files-browse", .icon = CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM)) {
                char picked[1024];
                if (cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_FOLDER, .title = "Choose a folder for stored documents"}, picked, sizeof picked))
                    snprintf(a->set_files_dir, sizeof a->set_files_dir, "%s", picked);
            }
            if (cui_button(ui, "Use default###files-default", .size = CUI_SIZE_SM, .disabled = !a->set_files_dir[0]))
                a->set_files_dir[0] = '\0';
        }
        cui_muted(ui, "Applies to the next start. Existing documents stay where they are.");

        cui_separator(ui);
        bool move = a->set_move;
        if (cui_switch(ui, "Move files on import (instead of copy)", &move)) a->set_move = move;
        snprintf(buf, sizeof buf, "%d", a->set_thumb);
        if (cui_input(ui, "s-thumb", buf, sizeof buf, .label = "Thumbnail size (px)") & CUI_CHANGED)
            a->set_thumb = atoi(buf);
        snprintf(buf, sizeof buf, "%d", a->set_cache);
        if (cui_input(ui, "s-cache", buf, sizeof buf, .label = "Page cache (MB)") & CUI_CHANGED)
            a->set_cache = atoi(buf);
        snprintf(buf, sizeof buf, "%d", a->set_trash);
        if (cui_input(ui, "s-trash", buf, sizeof buf, .label = "Trash retention (days)") & CUI_CHANGED)
            a->set_trash = atoi(buf);
        snprintf(buf, sizeof buf, "%d", a->set_maxmb);
        if (cui_input(ui, "s-max", buf, sizeof buf, .label = "Maximum import size (MB)") & CUI_CHANGED)
            a->set_maxmb = atoi(buf);
        snprintf(buf, sizeof buf, "%d", a->set_workers);
        if (cui_input(ui, "s-workers", buf, sizeof buf, .label = "Worker threads (0 = automatic)") & CUI_CHANGED)
            a->set_workers = atoi(buf);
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
        if (st.code == JN_OK) {
            app_notify(a, "Settings saved", CUI_TONE_SUCCESS);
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
    if (!cui_dialog_begin(ui, "Keyboard shortcuts", &a->dlg_help, &(cui_dialog_opts){.width = 520})) return;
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
    if (!cui_dialog_begin(ui, "Classification rules", &a->dlg_rules,
                          &(cui_dialog_opts){.description = "Rules run in priority order. A dry run previews changes before applying.",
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
                    snprintf(a->rule_edit.name, sizeof a->rule_edit.name, "New rule");
                    snprintf(a->rule_edit.match_field, sizeof a->rule_edit.match_field, "filename");
                    snprintf(a->rule_edit.match_type, sizeof a->rule_edit.match_type, "contains");
                    a->rule_edit.enabled = 1;
                    a->rule_edit.set_category_id = 0;
                    a->rule_edit.add_tag_id = 0;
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
                cui_input(ui, "r-name", a->rule_name, sizeof a->rule_name, .label = "Name");
                static const char *const fields[] = {"Filename", "Extracted text", "MIME type", "Source folder"};
                static const char *const types[] = {"Contains", "Regex", "Extension", "Equals"};
                cui_row(ui, .gap = 8) {
                    if (cui_select(ui, "r-field", fields, 4, &a->rule_field, .label = "Match field"))
                        a->rule_edit_new = true;
                    if (cui_select(ui, "r-type", types, 4, &a->rule_type, .label = "Match type"))
                        a->rule_edit_new = true;
                }
                cui_input(ui, "r-pattern", a->rule_pattern, sizeof a->rule_pattern, .label = "Pattern");
                cui_input(ui, "r-priority", a->rule_priority, sizeof a->rule_priority, .label = "Priority");
                const char *const *items = NULL;
                int count = 0;
                jn_id *ids = NULL;
                categories_options(a, &items, &count, &ids, 1, "No category");
                int idx = index_of_id(ids, count, a->rule_category);
                if (cui_select(ui, "r-cat", items, count, &idx, .label = "Set category"))
                    a->rule_category = ids[idx];
                static char tag_labels[JN_MAX_TAGS + 1][300];
                static const char *tag_ptrs[JN_MAX_TAGS + 1];
                static jn_id tag_ids[JN_MAX_TAGS + 1];
                int tn = 0;
                snprintf(tag_labels[0], sizeof tag_labels[0], "No tag");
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
                if (cui_select(ui, "r-tag", tag_ptrs, tn, &tidx, .label = "Add tag"))
                    a->rule_tag = tag_ids[tidx];
                bool enabled = a->rule_enabled;
                if (cui_checkbox(ui, "Enabled", &enabled)) a->rule_enabled = enabled;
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
                            app_notify(a, "Rule saved", CUI_TONE_SUCCESS);
                            app_load_rules(a);
                            a->rule_edit_new = false;
                        } else app_status(a, st.msg);
                    }
                    if (cui_button(ui, "Dry run", .icon = CUI_ICON_PLAY)) {
                        jn_run_rules(a->lib, 1);
                        a->rule_preview_ready = false;
                        a->rule_apply = false;
                        app_status(a, "Dry run started");
                    }
                    if (cui_button(ui, "Apply###rules-apply", .variant = CUI_BUTTON_OUTLINE, .disabled = !a->rule_preview_ready)) {
                        jn_run_rules(a->lib, 0);
                        a->rule_apply = true;
                        app_status(a, "Applying rules…");
                    }
                }
            }
            if (a->rule_preview_ready) {
                cui_label(ui, "Dry-run preview");
                cui_muted(ui, "Scanned documents; rows below would change.");
                int first = 0, last = 0;
                static const cui_grid_column cols[] = {
                    {"Document", 260, CUI_TEXT_LEFT, false, false, 0, false},
                    {"Category", 130, CUI_TEXT_LEFT, false, false, 0, false},
                    {"Tags", 160, CUI_TEXT_LEFT, false, false, 0, false},
                    {"Rules", 180, CUI_TEXT_LEFT, false, false, 0, false},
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
    if (!cui_dialog_begin(ui, "Library integrity", &a->dlg_integrity,
                          &(cui_dialog_opts){.description = "Checks stored originals against the database.",
                                             .width = 720})) return;
    jn_status st = jn_get_integrity(a->lib, &a->integrity);
    if (st.code == JN_OK) a->integrity_loaded = true;
    if (!a->integrity_loaded) {
        cui_row(ui, .gap = 8) { cui_spinner(ui, 20); cui_text(ui, "Checking…"); }
    } else {
        char buf[32];
        snprintf(buf, sizeof buf, "%lld", (long long)a->integrity.scanned);
        cui_row(ui, .gap = 20) {
            cui_metric(ui, "Scanned", buf);
            snprintf(buf, sizeof buf, "%lld", (long long)a->integrity.missing);
            cui_metric(ui, "Missing", buf);
            snprintf(buf, sizeof buf, "%lld", (long long)a->integrity.orphans);
            cui_metric(ui, "Orphans", buf);
            snprintf(buf, sizeof buf, "%lld", (long long)a->integrity.size_mismatches);
            cui_metric(ui, "Size", buf);
            snprintf(buf, sizeof buf, "%lld", (long long)a->integrity.hash_mismatches);
            cui_metric(ui, "Hash", buf);
        }
        if (a->integrity.issue_count == 0)
            cui_alert(ui, "No problems found", .tone = CUI_TONE_SUCCESS, .dismissible = false);
        else {
            static const cui_grid_column cols[] = {
                {"Issue", 130, CUI_TEXT_LEFT, false, false, 0, false},
                {"Path", 360, CUI_TEXT_LEFT, false, false, 0, false},
                {"Detail", 220, CUI_TEXT_LEFT, false, false, 0, false},
            };
            int first = 0, last = 0;
            if (cui_data_grid_begin(ui, "integrity", cols, 3, a->integrity.issue_count, &first, &last,
                                    .striped = true)) {
                static const char *const kinds[] = {"Missing", "Orphan", "Size", "Hash"};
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
        jn_start_integrity(a->lib, 0);
        a->integrity_loaded = false;
    }
    if (cui_button(ui, "Full hash")) {
        jn_start_integrity(a->lib, 1);
        a->integrity_loaded = false;
    }
    if (cui_button(ui, "Close###integrity-close")) a->dlg_integrity = false;
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
}

static void audit_dialog(cui_ctx *ui, app *a) {
    if (!a->dlg_audit) return;
    if (!cui_dialog_begin(ui, "Audit log", &a->dlg_audit, &(cui_dialog_opts){.width = 720})) return;
    static const cui_grid_column cols[] = {
        {"Time", 160, CUI_TEXT_LEFT, false, false, 0, false},
        {"Action", 120, CUI_TEXT_LEFT, false, false, 0, false},
        {"Document", 90, CUI_TEXT_LEFT, false, false, 0, false},
        {"Detail", 320, CUI_TEXT_LEFT, false, false, 0, false},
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
    settings_dialog(ui, a);
    help_dialog(ui, a);
    rules_dialog(ui, a);
    integrity_dialog(ui, a);
    audit_dialog(ui, a);
    print_dialog_draw(ui, a);
    scan_dialog_draw(ui, a);
    edit_image_dialog_draw(ui, a);
}

void commands_draw(cui_ctx *ui, app *a) {
    static const cui_command cmds[] = {
        {"Import files", CUI_ICON_UPLOAD, "Library", "Ctrl O"},
        {"Focus search", CUI_ICON_SEARCH, "Library", "Ctrl F"},
        {"Create PDF from images…", CUI_ICON_IMAGE, "Library", "Ctrl Shift P"},
        {"Create PDF from selected images", CUI_ICON_IMAGE, "Library", ""},
        {"Print…", CUI_ICON_PRINTER, "Library", "Ctrl P"},
        {"New category", CUI_ICON_PLUS, "Organization", ""},
        {"Run classification (dry run)", CUI_ICON_PLAY, "Organization", ""},
        {"Check library integrity", CUI_ICON_SHIELD, "Maintenance", ""},
        {"Open storage dashboard", CUI_ICON_DATABASE, "Maintenance", ""},
        {"Toggle theme", CUI_ICON_MOON, "Appearance", ""},
        {"Settings", CUI_ICON_SETTINGS, "Appearance", "Ctrl ,"},
        {"Keyboard shortcuts", CUI_ICON_KEYBOARD, "Help", "F1"},
    };
    int chosen = cui_command_palette(ui, &a->palette_open, cmds, (int)(sizeof cmds / sizeof cmds[0]));
    if (chosen < 0) return;
    switch (chosen) {
        case 0: {
            char path[1024];
            if (cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
                    .kind = CUI_FILE_OPEN, .title = "Import documents"}, path, sizeof path)) {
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
            else app_notify(a, "Select one or more images first", CUI_TONE_WARNING);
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
