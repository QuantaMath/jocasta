#include "ui.h"

static const char *fmt_i64(int64_t v) {
    static char bufs[4][64];
    static int slot = 0;
    slot = (slot + 1) % 4;
    i18n_number(v, bufs[slot], sizeof bufs[slot]);
    return bufs[slot];
}

static void facet_chart(cui_ctx *ui, app *a, int which, const char *title) {
    const jn_facet *facets = a->stats.facets[which];
    int n = a->stats.facet_count[which];
    if (n > 24) n = 24;
    static float values[24];
    static const char *labels[24];
    for (int i = 0; i < n; i++) {
        values[i] = (float)facets[i].count;
        labels[i] = facets[i].name;
    }
    cui_card(ui, .width = CUI_FILL, .gap = 8) {
        cui_label(ui, title);
        if (n == 0) {
            cui_muted(ui, "No data yet.");
        } else {
            cui_series series = {T("Documents"), values, n, CUI_COLOR_ACCENT};
            if (which == 1)
                cui_donut_chart(ui, "cat-donut", values, labels, n, .height = 220);
            else
                cui_bar_chart(ui, which == 3 ? "year-bars" : "type-bars", &series, 1, .height = 220,
                              .labels = labels, .label_count = n);
        }
    }
}

void storage_draw(cui_ctx *ui, app *a) {
    if (!a->stats_loaded) {
        jn_status st = jn_get_stats(a->lib, &a->stats);
        if (st.code == JN_OK) {
            a->stats_loaded = true;
        } else if (st.code != JN_PENDING) {
            app_status(a, st.msg);
        }
        if (!a->stats_loaded) jn_refresh_stats(a->lib);
    }
    static bool purge_open = false;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 18, .gap = 14, .scroll_y = true) {
        cui_row(ui, .gap = 10) {
            cui_heading(ui, "Storage", 2);
            cui_spacer(ui);
            if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM)) app_reload_storage(a);
            if (cui_button(ui, "Rules", .icon = CUI_ICON_FILTER, .size = CUI_SIZE_SM)) dialog_open_rules(a);
            if (cui_button(ui, "Integrity", .icon = CUI_ICON_SHIELD, .size = CUI_SIZE_SM)) {
                jn_status st = jn_start_integrity(a->lib, 0);
                if (st.code == JN_OK) a->integrity_loaded = false;
                else app_status(a, st.msg);
                a->dlg_integrity = true;
            }
            if (cui_button(ui, "Backup", .icon = CUI_ICON_SAVE, .size = CUI_SIZE_SM)) {
                char path[1024];
                if (cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_SAVE, .title = T("Save a library backup"),
                        .default_name = "jocasta-backup.db"}, path, sizeof path)) {
                    jn_status st = jn_start_backup(a->lib, path);
                    if (st.code == JN_OK) app_status(a, T("Backup started"));
                    else app_status(a, st.msg);
                }
            }
        }

        cui_row(ui, .gap = 12, .wrap = true) {
            char buf[64];
            cui_card(ui, .width = CUI_PX(180), .gap = 6) {
                cui_metric(ui, T("Documents"), fmt_i64(a->stats.total_documents));
            }
            cui_card(ui, .width = CUI_PX(180), .gap = 6) {
                cui_metric(ui, T("Stored size"), format_size(a->stats.total_bytes, buf, sizeof buf));
            }
            cui_card(ui, .width = CUI_PX(180), .gap = 6) {
                cui_metric(ui, T("Trash"), format_size(a->stats.trashed_bytes, buf, sizeof buf));
            }
            cui_card(ui, .width = CUI_PX(180), .gap = 6) {
                cui_metric(ui, T("Duplicates avoided"), fmt_i64(a->stats.duplicates_avoided));
            }
            cui_card(ui, .width = CUI_PX(180), .gap = 6) {
                cui_metric(ui, T("Free disk"), format_size((int64_t)jn_free_disk_bytes(a->lib), buf, sizeof buf));
            }
        }

        if (!a->stats_loaded) {
            cui_skeleton_group(ui) {
                cui_skeleton(ui, CUI_FILL, 18);
                cui_skeleton(ui, CUI_FILL, 220);
            }
        } else {
            cui_row(ui, .gap = 14, .wrap = true) {
                facet_chart(ui, a, 0, "By type");
                facet_chart(ui, a, 1, "By category");
            }
            cui_row(ui, .gap = 14, .wrap = true) {
                facet_chart(ui, a, 3, "By year");
                cui_card(ui, .width = CUI_PX(360), .gap = 8) {
                    cui_label(ui, "By tag");
                    if (a->stats.facet_count[2] == 0) cui_muted(ui, "No tags yet.");
                    for (int i = 0; i < a->stats.facet_count[2] && i < 16; i++) {
                        char name[180];
                        snprintf(name, sizeof name, "%s", a->stats.facets[2][i].name);
                        cui_row(ui, .gap = 8) {
                            cui_badge(ui, name, .tone = CUI_TONE_NEUTRAL);
                            cui_spacer(ui);
                            char count[32];
                            i18n_number(a->stats.facets[2][i].count, count, sizeof count);
                            cui_textf(ui, "%s", count);
                        }
                    }
                }
            }
        }

        cui_row(ui, .gap = 8, .wrap = true) {
            if (cui_button(ui, "Purge trash", .icon = CUI_ICON_TRASH_2, .variant = CUI_BUTTON_DANGER,
                           .disabled = a->stats.trashed_documents == 0))
                purge_open = true;
            if (cui_button(ui, "Rebuild search index", .icon = CUI_ICON_REFRESH_CW)) {
                jn_reindex(a->lib);
                app_status(a, T("Search index rebuild queued"));
            }
            if (cui_button(ui, "Audit log", .icon = CUI_ICON_HISTORY)) dialog_show_audit(a);
            if (a->stats.pending_jobs > 0)
                cui_badge(ui, "Background jobs running", .tone = CUI_TONE_INFO);
        }

        if (a->integrity_loaded) {
            char missing[32], orphans[32], size_bad[32], hash_bad[32], buf[256];
            i18n_number(a->integrity.missing, missing, sizeof missing);
            i18n_number(a->integrity.orphans, orphans, sizeof orphans);
            i18n_number(a->integrity.size_mismatches, size_bad, sizeof size_bad);
            i18n_number(a->integrity.hash_mismatches, hash_bad, sizeof hash_bad);
            snprintf(buf, sizeof buf, "%s %s · %s %s · %s %s · %s %s",
                     missing, T("missing"), orphans, T("orphans"),
                     size_bad, T("size"), hash_bad, T("hash"));
            cui_alert(ui, T("Last integrity check"), .description = buf,
                      .tone = (a->integrity.missing || a->integrity.orphans || a->integrity.hash_mismatches)
                                  ? CUI_TONE_WARNING
                                  : CUI_TONE_SUCCESS,
                      .dismissible = false);
        }
    }

    if (purge_open) {
        cui_dialog(ui, "Purge everything in trash?", &purge_open,
                   .description = T("The trashed files and their rows are deleted permanently.")) {
            cui_dialog_footer(ui) {
                if (cui_button(ui, "Cancel###purge-cancel")) purge_open = false;
                if (cui_button(ui, "Purge", .variant = CUI_BUTTON_DANGER)) {
                    jn_status st = jn_purge_trash(a->lib);
                    if (st.code == JN_OK) app_notify(a, T("Trash purged"), CUI_TONE_SUCCESS);
                    else app_status(a, st.msg);
                    purge_open = false;
                    app_reload_storage(a);
                }
            }
        }
    }
}
