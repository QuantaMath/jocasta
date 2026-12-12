#include "ui.h"

#include <time.h>

#ifndef _WIN32
#include <pwd.h>
#include <unistd.h>
#endif

static void import_via_dialog(app *a) {
    char path[1024];
    if (!cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
            .kind = CUI_FILE_OPEN, .title = T("Import documents")}, path, sizeof path))
        return;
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
    } else {
        app_status(a, st.msg);
    }
}

static void handle_events(app *a) {
    jn_event events[48];
    int count = 0;
    if (jn_poll_events(a->lib, events, 48, &count).code != JN_OK) return;
    for (int i = 0; i < count; i++) {
        jn_event *ev = &events[i];
        switch (ev->type) {
            case JN_EVENT_INGEST_PROGRESS:
                a->importing = true;
                a->imp_cur = ev->current;
                a->imp_total = ev->total;
                snprintf(a->imp_msg, sizeof a->imp_msg, "%s", ev->message);
                if (ev->code == 1) app_status(a, ev->message);
                break;
            case JN_EVENT_INGEST_DONE:
                a->importing = false;
                app_notify(a, ev->message[0] ? ev->message : "Import finished",
                           ev->code == 1 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS);
                app_refresh_lists(a);
                app_trigger_search(a);
                a->stats_loaded = false;
                break;
            case JN_EVENT_SEARCH_DONE: {
                if (ev->generation != a->gen) break;
                jn_result_page *page = NULL;
                int code = jn_search_page(a->lib, a->gen, &page).code;
                if (code == JN_OK && page) {
                    app_apply_results(a, page);
                    jn_result_free(page);
                }
                break;
            }
            case JN_EVENT_STATS_READY:
                if (jn_get_stats(a->lib, &a->stats).code == JN_OK) a->stats_loaded = true;
                break;
            case JN_EVENT_INTEGRITY_DONE:
                if (jn_get_integrity(a->lib, &a->integrity).code == JN_OK) {
                    a->integrity_loaded = true;
                    a->dlg_integrity = true;
                }
                break;
            case JN_EVENT_RULES_DONE: {
                jn_rule_preview preview;
                if (jn_get_rule_preview(a->lib, &preview).code == JN_OK) {
                    a->rule_preview = preview;
                    a->rule_preview_ready = preview.done;
                }
                if (a->rule_apply) {
                    a->rule_apply = false;
                    app_refresh_lists(a);
                    app_trigger_search(a);
                    app_notify(a, "Rules applied", CUI_TONE_SUCCESS);
                }
                break;
            }
            case JN_EVENT_BACKUP_DONE:
                app_notify(a, ev->code == 0 ? "Backup written" : "Backup failed",
                           ev->code == 0 ? CUI_TONE_SUCCESS : CUI_TONE_DANGER);
                if (ev->code != 0) app_status(a, ev->message);
                break;
            case JN_EVENT_THUMB_READY:
                app_thumb_ready(a, ev->document_id);
                app_thumb_forget(a, ev->document_id);
                break;
            case JN_EVENT_INDEX_DONE:
                if (!a->importing) app_trigger_search(a);
                break;
            case JN_EVENT_JOB_ERROR:
                app_print_events(a, ev);
                app_status(a, ev->message);
                break;
            case JN_EVENT_PRINT_PROGRESS:
            case JN_EVENT_PRINT_DONE:
                app_print_events(a, ev);
                break;
            case JN_EVENT_SCAN_PROGRESS:
            case JN_EVENT_SCAN_DONE:
                app_scan_events(a, ev);
                break;
            case JN_EVENT_EDIT_DONE: {
                // Keep the viewer open: the tab reopens its view on the next
                // frame so the render shows in place.
                for (int k = 0; k < a->ntab; k++) {
                    if (a->tabs[k].doc_id != ev->document_id) continue;
                    a->tabs[k].reopen = true;
                    a->tabs[k].meta_loaded = false;
                    break;
                }
                app_refresh_lists(a);
                a->stats_loaded = false;
                if (ev->code == 0) {
                    app_notify(a, ev->message, CUI_TONE_SUCCESS);
                    a->preview_id = ev->document_id;
                } else if (ev->code == 1) {
                    app_notify(a, ev->message, CUI_TONE_DANGER);
                } else if (ev->code == 3) {
                    app_notify(a, ev->message, CUI_TONE_WARNING);
                }
                break;
            }
            case JN_EVENT_COPY_TEXT_DONE: {
                doc_tab *tab = NULL;
                for (int k = 0; k < a->ntab; k++) {
                    if (a->tabs[k].doc_id == ev->document_id) {
                        tab = &a->tabs[k];
                        break;
                    }
                }
                if (!tab || !tab->view || tab->copy_gen != ev->generation) break;
                static char text[(4 << 20) + 1];
                jn_status st = jn_view_take_page_text(tab->view, ev->generation, text, sizeof text);
                if (st.code == JN_PENDING) break;
                if (st.code != JN_OK) {
                    app_notify(a, st.msg, CUI_TONE_DANGER);
                    break;
                }
                if (text[0]) {
                    cui_set_clipboard_text(cui_app_ui(a->window), text);
                    app_notify(a, "Page text copied", CUI_TONE_SUCCESS);
                } else {
                    app_notify(a, "This page has no text layer", CUI_TONE_WARNING);
                }
                break;
            }
            default:
                break;
        }
    }
    if (count == (int)(sizeof events / sizeof events[0]))
        cui_request_wakeup(cui_app_ui(a->window), 0.0f);
}

static bool any_dialog_open(const app *a) {
    return a->dlg_edit || a->dlg_bulk || a->dlg_newcat || a->dlg_cat_rename || a->dlg_cat_delete ||
           a->dlg_tag_rename || a->dlg_tag_delete ||
           a->dlg_settings || a->dlg_help ||
           a->dlg_rules || a->dlg_integrity || a->dlg_audit || a->dlg_about || a->dlg_print ||
           a->dlg_scan || a->palette_open;
}

static void handle_shortcuts(cui_ctx *ui, app *a) {
    bool typing = cui_wants_keyboard(ui);
    if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_K)) a->palette_open = true;
    if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_O)) import_via_dialog(a);
    if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_F)) {
        a->focus_search = true;
        a->screen = 0;
        a->active_tab = -1;
    }
    if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_COMMA)) app_open_settings(a);
    if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_P) && !a->palette_open) dialog_open_print(a);
    if (cui_shortcut(ui, CUI_MOD_PRIMARY | CUI_MOD_SHIFT, CUI_KEY_P) && !a->palette_open) dialog_open_scan(a);
    if (cui_shortcut(ui, 0, CUI_KEY_F1)) a->dlg_help = true;
    if (cui_shortcut(ui, CUI_MOD_PRIMARY | CUI_MOD_SHIFT, CUI_KEY_D)) app_set_theme(a, !a->dark);
    if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_G)) {
        a->grid_mode = !a->grid_mode;
        app_save_view_prefs(a);
    }
    if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_W) && a->active_tab >= 0 && !any_dialog_open(a))
        app_close_tab(a, a->active_tab);

    if (a->active_tab >= 0) {
        doc_tab *t = &a->tabs[a->active_tab];
        if (!typing) {
            if (cui_key_pressed(ui, CUI_KEY_PAGE_DOWN)) {
                if (t->page + 1 < t->pages) {
                    t->page++;
                    t->find_count = 0;
                    snprintf(t->goto_buf, sizeof t->goto_buf, "%d", t->page + 1);
                }
            }
            if (cui_key_pressed(ui, CUI_KEY_PAGE_UP) && t->page > 0) {
                t->page--;
                t->find_count = 0;
                snprintf(t->goto_buf, sizeof t->goto_buf, "%d", t->page + 1);
            }
            if (cui_key_pressed(ui, CUI_KEY_LEFT_BRACKET) && a->view_mode != 3)
                app_nav_doc(a, -1);
            if (cui_key_pressed(ui, CUI_KEY_RIGHT_BRACKET) && a->view_mode != 3)
                app_nav_doc(a, 1);
            if (cui_key_pressed(ui, CUI_KEY_ESCAPE) && !any_dialog_open(a))
                a->active_tab = -1;
        }
        return;
    }

    if (!typing) {
        if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_A) && a->screen == 0) app_select_all(a, true);
        if (cui_key_pressed(ui, CUI_KEY_ENTER)) {
            bool cursor_row = a->screen == 0 && !any_dialog_open(a) &&
                              a->cursor >= 0 && a->cursor < a->nhits;
            if (cursor_row) app_open_doc(a, a->hits[a->cursor].id);
            else if (a->preview_id) app_open_doc(a, a->preview_id);
        }
        if (a->view_mode == 3 && cui_shortcut(ui, CUI_MOD_PRIMARY | CUI_MOD_SHIFT, CUI_KEY_R))
            app_restore_selected(a);
        if (cui_key_pressed(ui, CUI_KEY_DELETE) && a->view_mode != 3) {
            jn_id ids[JN_MAX_HITS];
            int n = 0;
            for (int i = 0; i < a->nhits && n < JN_MAX_HITS; i++)
                if (a->selected[i]) ids[n++] = a->hits[i].id;
            app_trash_ids(a, ids, n);
        }
        if (cui_key_pressed(ui, CUI_KEY_ESCAPE) && a->screen == 0 && !any_dialog_open(a) &&
            (a->q[0] || a->search_text[0] || a->ncat_filters || a->ntag_filters ||
             a->type_filter || a->date_filter || a->view_mode != 0)) {
            app_clear_filters(a);
            app_search_now(a);
        }
    }
}

/* The back arrow closes the active tab. Settings place it ahead of each tab
   label, ahead of Library, or ahead of Command. */
static bool tab_back_button(cui_ctx *ui, app *a) {
    return cui_icon_button(ui, CUI_ICON_ARROW_LEFT, .size = CUI_SIZE_SM, .tooltip = T("Back"),
                           .shortcut = "Ctrl W",
                           .color = a->active_tab >= 0 ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED);
}

static void top_bar(cui_ctx *ui, app *a) {
    int back_tab = -1;
    bool back_clicked = false;
    cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 8, .bg = CUI_COLOR_SURFACE) {
        cui_row(ui, .gap = 6) {
            cui_icon(ui, CUI_ICON_LAYERS, 20, CUI_COLOR_ACCENT);
            cui_text(ui, "Jocasta", .font = CUI_FONT_MEDIUM, .size = 16, .nowrap = true);
        }
        if (a->back_pos == 1 && a->ntab > 0 && tab_back_button(ui, a)) back_clicked = true;
        if (cui_button(ui, "Library###top-library", .size = CUI_SIZE_SM, .selected = a->active_tab < 0 && a->screen == 0,
                       .variant = CUI_BUTTON_GHOST)) {
            a->active_tab = -1;
            a->screen = 0;
        }
        if (cui_button(ui, "Storage", .size = CUI_SIZE_SM, .selected = a->active_tab < 0 && a->screen == 1,
                       .variant = CUI_BUTTON_GHOST)) {
            a->active_tab = -1;
            a->screen = 1;
            app_reload_storage(a);
        }
        for (int i = 0; i < a->ntab; i++) {
            cui_row(ui, .gap = 2) {
                char label[280];
                snprintf(label, sizeof label, "%.22s", a->tabs[i].title);
                if (a->back_pos == 0) {
                    cui_push_id_int(ui, i + 1000);
                    if (tab_back_button(ui, a)) back_tab = i;
                    cui_pop_id(ui);
                }
                cui_push_id_int(ui, i + 100);
                if (cui_button(ui, label, .size = CUI_SIZE_SM, .selected = a->active_tab == i,
                               .variant = CUI_BUTTON_GHOST)) {
                    a->active_tab = i;
                    a->screen = 0;
                }
                cui_pop_id(ui);
            }
        }
        cui_spacer(ui);
        if (a->back_pos == 2 && a->ntab > 0 && tab_back_button(ui, a)) back_clicked = true;
        if (back_clicked && a->active_tab >= 0) back_tab = a->active_tab;
        if (back_tab >= 0) app_close_tab(a, back_tab);
        if (cui_button(ui, "Command", .icon = CUI_ICON_COMMAND, .size = CUI_SIZE_SM,
                       .variant = CUI_BUTTON_GHOST, .tooltip = "Command palette", .shortcut = "Ctrl K"))
            a->palette_open = true;
        if (cui_icon_button(ui, a->dark ? CUI_ICON_SUN : CUI_ICON_MOON, .size = CUI_SIZE_SM,
                            .tooltip = a->dark ? "Switch to light theme" : "Switch to dark theme"))
            app_set_theme(a, !a->dark);
    }
    cui_separator(ui);
}

static void status_bar(cui_ctx *ui, app *a) {
    cui_row(ui, .width = CUI_FILL, .pad_x = 14, .pad_y = 6, .gap = 10, .bg = CUI_COLOR_SURFACE_MUTED) {
        if (a->importing) {
            char cur[32], total[32], msg[600];
            i18n_number(a->imp_cur, cur, sizeof cur);
            i18n_number(a->imp_total, total, sizeof total);
            snprintf(msg, sizeof msg, "%s %s/%s · %s", T("Importing"), cur, total, a->imp_msg);
            cui_secondary(ui, msg);
        } else if (a->status[0]) {
            cui_secondary(ui, a->status);
        }
        cui_spacer(ui);
        if (a->pending_jobs_hint > 0) cui_badge(ui, "Working", .tone = CUI_TONE_INFO);
        char count[32];
        i18n_number(a->total, count, sizeof count);
        cui_textf(ui, "%s%s %s", count, a->total_capped ? "+" : "",
                  T(a->total == 1 && !a->total_capped ? "Document" : "Documents"));
        if (a->ntab > 0) {
            i18n_number(a->ntab, count, sizeof count);
            cui_textf(ui, "· %s %s", count, T(a->ntab == 1 ? "Tab" : "Tabs"));
        }
        cui_muted(ui, "Ctrl K");
    }
}

static void drain_global_drops(cui_ctx *ui, app *a) {
    int n = cui_dropped_file_count(ui);
    if (n <= 0) return;
    if (n > 1024) n = 1024;
    const char *paths[1024];
    for (int i = 0; i < n; i++) paths[i] = cui_dropped_file(ui, i);
    uint64_t batch = 0;
    if (jn_import_paths(a->lib, paths, n, 0, &batch).code == JN_OK) {
        a->batch = batch;
        a->importing = true;
        a->imp_cur = 0;
        a->imp_total = n;
        char count[32];
        i18n_number(n, count, sizeof count);
        snprintf(a->imp_msg, sizeof a->imp_msg, "%s %s", count, T("dropped file(s)"));
    }
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : getenv("JOCASTA_LIBRARY");
    char default_root[1024];
    if (!root || !root[0]) {
        const char *home = getenv("HOME");
#ifdef _WIN32
        if (!home || !home[0]) home = getenv("USERPROFILE");
#else
        if (!home || !home[0]) {
            struct passwd *pw = getpwuid(getuid());
            home = pw ? pw->pw_dir : ".";
        }
#endif
        if (!home || !home[0]) home = ".";
        snprintf(default_root, sizeof default_root, "%s/Jocasta", home);
        root = default_root;
    }
    jn_lib *lib = NULL;
    jn_status st = jn_open(root, &lib);
    if (st.code != JN_OK) {
        fprintf(stderr, "Jocasta cannot open %s: %s\n", root, st.msg);
        return 1;
    }
    cui_app *window = cui_app_create(&(cui_app_desc){
        .title = "Jocasta", .width = 1360, .height = 860, .min_width = 1000, .min_height = 640,
        .app_id = "org.jocasta.Library", .follow_system_theme = false});
    if (!window) {
        jn_close(lib);
        return 1;
    }
    static app state;
    app_init(&state, lib, window);
    const char *demo = getenv("JOCASTA_DEMO");
    if (demo && strcmp(demo, "storage") == 0) {
        state.screen = 1;
        state.active_tab = -1;
        app_reload_storage(&state);
    } else if (demo && strcmp(demo, "palette") == 0) {
        state.palette_open = true;
    } else if (demo && strcmp(demo, "rules") == 0) {
        dialog_open_rules(&state);
    } else if (demo && strcmp(demo, "integrity") == 0) {
        jn_start_integrity(lib, 0);
        state.integrity_loaded = false;
        state.dlg_integrity = true;
    } else if (demo && strcmp(demo, "settings") == 0) {
        app_open_settings(&state);
    } else if (demo && strcmp(demo, "audit") == 0) {
        dialog_show_audit(&state);
    } else if (demo && strcmp(demo, "grid") == 0) {
        state.grid_mode = 1;
    } else if (demo && strcmp(demo, "scan") == 0) {
        // JOCASTA_DEMO_IMAGES=a.png,b.png presets the wizard for screenshots.
        dialog_open_scan(&state);
        const char *images = getenv("JOCASTA_DEMO_IMAGES");
        if (images) {
            char buf[4096];
            snprintf(buf, sizeof buf, "%s", images);
            for (char *p = strtok(buf, ","); p && state.scan_count < JN_MAX_SCAN; p = strtok(NULL, ",")) {
                snprintf(state.scan_paths[state.scan_count], sizeof state.scan_paths[0], "%s", p);
                state.scan_ops[state.scan_count] = (jn_image_ops){.strength = 0.6f};
                state.scan_count++;
            }
        }
    } else if (demo && strcmp(demo, "print") == 0) {
        // Opens once the first results arrive: JOCASTA_DEMO=print.
    } else if (demo && strcmp(demo, "edit") == 0) {
        // Opens once the first results arrive: JOCASTA_DEMO=edit.
    } else if (demo && (strcmp(demo, "search") == 0 || strcmp(demo, "viewer") == 0)) {
        const char *q = getenv("JOCASTA_DEMO_QUERY");
        if (q) {
            snprintf(state.search_text, sizeof state.search_text, "%s", q);
            snprintf(state.q, sizeof state.q, "%s", q);
            app_trigger_search(&state);
        }
    }
    while (cui_app_frame(window)) {
        cui_ctx *ui = cui_app_ui(window);
        app_drain_textures(ui, &state);
        handle_events(&state);
        if (demo && strcmp(demo, "viewer") == 0 && state.active_tab < 0 && state.nhits > 0)
            app_open_doc(&state, state.hits[0].id);
        if (demo && strcmp(demo, "edit") == 0 && !state.dlg_edit && state.nhits > 0) {
            static bool edit_demo_opened = false;
            if (!edit_demo_opened) {
                edit_demo_opened = true;
                dialog_open_edit(&state, state.hits[0].id);
            }
        }
        if (demo && strcmp(demo, "print") == 0 && !state.dlg_print && state.nhits > 0) {
            static bool print_demo_opened = false;
            if (!print_demo_opened) {
                print_demo_opened = true;
                dialog_open_print_doc(&state, state.hits[0].id);
            }
        }
        handle_shortcuts(ui, &state);
        app_tick_search(&state);
        state.pending_jobs_hint = jn_pending_jobs(lib);

        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
            top_bar(ui, &state);
            if (state.active_tab >= 0 && state.active_tab < state.ntab) {
                viewer_draw(ui, &state, &state.tabs[state.active_tab]);
            } else if (state.screen == 1) {
                storage_draw(ui, &state);
            } else {
                library_draw(ui, &state);
            }
            status_bar(ui, &state);
        }

        if (state.toast_pending) {
            state.toast_handle = cui_toast(ui, state.toast,
                                           .tone = (cui_tone)state.toast_tone,
                                           .action = state.toast_action[0] ? state.toast_action : NULL,
                                           .show_timer = state.toast_action[0] != 0);
            state.toast_pending = false;
            state.toast_action[0] = '\0';
        }
        if (state.toast_handle >= 0 && cui_toast_action_clicked(ui, state.toast_handle)) {
            app_undo(&state);
            state.toast_handle = -1;
        }

        dialogs_draw(ui, &state);
        commands_draw(ui, &state);
        drain_global_drops(ui, &state);

        if (state.importing || state.pending_jobs_hint > 0 || state.ntab > 0)
            cui_request_wakeup(ui, 0.05f);
    }
    app_save_view_prefs(&state);
    app_free(&state);
    jn_close(lib);
    cui_app_destroy(window);
    return 0;
}
