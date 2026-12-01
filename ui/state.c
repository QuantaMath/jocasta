#include "ui.h"

#include <ctype.h>
#include <time.h>

static void copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) src = "";
    snprintf(dst, cap, "%s", src);
}

const char *format_size(int64_t bytes, char *buf, size_t cap) {
    double v = (double)bytes;
    if (v < 1024) snprintf(buf, cap, "%lld B", (long long)bytes);
    else if (v < 1024.0 * 1024.0) snprintf(buf, cap, "%.1f KB", v / 1024.0);
    else if (v < 1024.0 * 1024.0 * 1024.0) snprintf(buf, cap, "%.1f MB", v / (1024.0 * 1024.0));
    else snprintf(buf, cap, "%.2f GB", v / (1024.0 * 1024.0 * 1024.0));
    return buf;
}

const char *format_date(const char *iso, char *buf, size_t cap) {
    if (!iso || !iso[0]) {
        snprintf(buf, cap, "—");
        return buf;
    }
    snprintf(buf, cap, "%.10s", iso);
    return buf;
}

const char *file_kind(const char *mime) {
    if (!mime) return "File";
    if (strcmp(mime, "application/pdf") == 0) return "PDF";
    if (strncmp(mime, "image/", 6) == 0) return "Image";
    if (strncmp(mime, "text/", 5) == 0) return "Text";
    return "File";
}

const char *file_icon(const char *mime) {
    if (!mime) return CUI_ICON_FILE;
    if (strcmp(mime, "application/pdf") == 0) return CUI_ICON_FILE_TEXT;
    if (strncmp(mime, "image/", 6) == 0) return CUI_ICON_IMAGE;
    if (strncmp(mime, "text/", 5) == 0) return CUI_ICON_FILE_TEXT;
    return CUI_ICON_FILE;
}

const char *sort_name(int mode) {
    switch (mode) {
        case 1: return "added";
        case 2: return "title";
        case 3: return "size";
        case 4: return "date";
        default: return "relevance";
    }
}

void app_notify(app *a, const char *text, int tone) {
    copy(a->toast, sizeof a->toast, text);
    a->toast_tone = tone;
    a->toast_pending = true;
}

void app_status(app *a, const char *text) {
    copy(a->status, sizeof a->status, text);
    a->status_at = (double)time(NULL);
}

void app_refresh_lists(app *a) {
    int n = 0;
    if (jn_list_categories(a->lib, a->cats, JN_MAX_CATS, &n).code == JN_OK) a->ncats = n;
    n = 0;
    if (jn_list_tags(a->lib, a->tags, JN_MAX_TAGS, &n).code == JN_OK) a->ntags = n;
}

void app_refresh_preview(app *a, jn_id id) {
    a->preview_id = id;
    a->has_preview = false;
    a->preview_tex_tried = false;
    if (!id) return;
    if (jn_get_doc(a->lib, id, &a->preview).code == JN_OK) a->has_preview = true;
}

const char *app_query_with_filters(app *a, char *buf, size_t cap) {
    snprintf(buf, cap, "%s", a->q);
    if (a->view_mode == 1) snprintf(buf + strlen(buf), cap - strlen(buf), " in:inbox");
    else if (a->view_mode == 3) snprintf(buf + strlen(buf), cap - strlen(buf), " in:trash");
    else if (a->view_mode == 2) snprintf(buf + strlen(buf), cap - strlen(buf), " in:recent");
    return buf;
}

void app_trigger_search(app *a) {
    char buf[512];
    app_query_with_filters(a, buf, sizeof buf);
    uint64_t gen = 0;
    jn_status st = jn_search_ex(a->lib, buf, a->offset, a->limit, a->cat_filter, a->tag_filter,
                                sort_name(a->sort_mode), &gen);
    if (st.code == JN_OK) a->gen = gen;
    else app_status(a, st.msg);
}

void app_apply_results(app *a, jn_result_page *page) {
    int n = jn_result_count(page);
    if (n > JN_MAX_HITS) n = JN_MAX_HITS;
    memset(a->hits, 0, sizeof a->hits);
    for (int i = 0; i < n; i++) {
        const jn_hit *hit = jn_result_hit(page, i);
        if (hit) a->hits[i] = *hit;
    }
    a->nhits = n;
    a->total = jn_result_total(page);
    a->total_capped = jn_result_total_capped(page) != 0;
    memset(a->selected, 0, sizeof a->selected);
    a->cursor = n > 0 ? 0 : -1;
    a->sel_anchor = n > 0 ? 0 : -1;
    if (n > 0) {
        bool keep = false;
        for (int i = 0; i < n; i++)
            if (a->hits[i].id == a->preview_id) keep = true;
        if (!keep) {
            a->selected[0] = true;
            app_refresh_preview(a, a->hits[0].id);
        }
    } else {
        a->preview_id = 0;
        a->has_preview = false;
    }
}

int app_selected_count(app *a) {
    int n = 0;
    for (int i = 0; i < a->nhits; i++) n += a->selected[i] ? 1 : 0;
    return n;
}

void app_select_click(app *a, int index, int mods) {
    if (index < 0 || index >= a->nhits) return;
    if (mods & CUI_MOD_SHIFT) {
        int anchor = a->sel_anchor >= 0 && a->sel_anchor < a->nhits ? a->sel_anchor : index;
        int lo = anchor < index ? anchor : index;
        int hi = anchor < index ? index : anchor;
        for (int i = 0; i < a->nhits; i++) a->selected[i] = i >= lo && i <= hi;
    } else if (mods & (CUI_MOD_CTRL | CUI_MOD_SUPER)) {
        a->selected[index] = !a->selected[index];
        a->sel_anchor = index;
    } else {
        for (int i = 0; i < a->nhits; i++) a->selected[i] = i == index;
        a->sel_anchor = index;
    }
    a->cursor = index;
}

void app_select_all(app *a, bool value) {
    for (int i = 0; i < a->nhits; i++) a->selected[i] = value;
    a->sel_anchor = value && a->nhits > 0 ? 0 : -1;
}

void app_drain_textures(cui_ctx *ui, app *a) {
    for (int i = 0; i < a->ndoomed; i++) {
        if (a->doomed[i]) cui_image_destroy(ui, a->doomed[i]);
    }
    a->ndoomed = 0;
}

static void doom(app *a, cui_texture tex) {
    if (!tex) return;
    if (a->ndoomed < (int)(sizeof a->doomed / sizeof a->doomed[0])) a->doomed[a->ndoomed++] = tex;
    else cui_image_destroy(cui_app_ui(a->window), tex);
}

void app_open_doc(app *a, jn_id id) {
    for (int i = 0; i < a->ntab; i++) {
        if (a->tabs[i].doc_id == id) {
            a->active_tab = i;
            return;
        }
    }
    if (a->ntab >= JN_MAX_TABS) app_close_tab(a, 0);
    doc_tab *t = &a->tabs[a->ntab];
    memset(t, 0, sizeof *t);
    jn_view *view = NULL;
    jn_status st = jn_view_open(a->lib, id, &view);
    if (st.code != JN_OK) {
        app_status(a, st.msg);
        return;
    }
    t->view = view;
    t->doc_id = id;
    t->page = 0;
    t->rotation = 0;
    t->fit = 1;
    t->zoom = 1;
    t->cx = 0;
    t->cy = 0;
    t->find_done = true;
    jn_doc doc;
    if (jn_get_doc(a->lib, id, &doc).code == JN_OK) {
        copy(t->title, sizeof t->title, doc.title);
        copy(t->mime, sizeof t->mime, doc.mime);
        t->pages = doc.page_count > 0 ? doc.page_count : 1;
        t->fit = strncmp(doc.mime, "image/", 6) == 0 ? 2 : 1;
        snprintf(t->goto_buf, sizeof t->goto_buf, "1");
    } else {
        copy(t->title, sizeof t->title, "Document");
    }
    a->active_tab = a->ntab;
    a->ntab++;
    a->screen = 0;
}

void app_close_tab(app *a, int index) {
    if (index < 0 || index >= a->ntab) return;
    doc_tab *t = &a->tabs[index];
    if (t->view) jn_view_close(t->view);
    for (int i = 0; i < t->ntex; i++) doom(a, t->texs[i].tex);
    for (int i = index; i < a->ntab - 1; i++) a->tabs[i] = a->tabs[i + 1];
    a->ntab--;
    if (a->ntab > 0) {
        if (a->active_tab >= a->ntab) a->active_tab = a->ntab - 1;
        else if (index < a->active_tab) a->active_tab--;
    } else {
        a->active_tab = -1;
    }
}

void app_push_undo(app *a, int kind, jn_id doc, jn_id prev_cat, const char *prev_tags) {
    a->undo.valid = true;
    a->undo.kind = kind;
    a->undo.doc = doc;
    a->undo.prev_cat = prev_cat;
    a->undo.ndocs = 1;
    a->undo.docs[0] = doc;
    copy(a->undo.prev_tags, sizeof a->undo.prev_tags, prev_tags ? prev_tags : "");
}

void app_push_undo_many(app *a, const jn_id *docs, int count) {
    if (!docs || count <= 0) return;
    if (count > JN_MAX_HITS) count = JN_MAX_HITS;
    app_push_undo(a, 1, docs[count - 1], 0, "");
    a->undo.ndocs = count;
    for (int i = 0; i < count; i++) a->undo.docs[i] = docs[i];
}

static void split_tags(const char *csv, const char **out, int *count) {
    static char buffer[1024];
    copy(buffer, sizeof buffer, csv);
    int n = 0;
    char *p = buffer;
    while (p && *p && n < 32) {
        while (*p == ' ') p++;
        char *comma = strchr(p, ',');
        if (comma) *comma = '\0';
        if (*p) out[n++] = p;
        if (!comma) break;
        p = comma + 1;
    }
    *count = n;
}

void app_undo(app *a) {
    if (!a->undo.valid) return;
    jn_status st = {0};
    if (a->undo.kind == 1) {
        int restored = 0;
        for (int i = 0; i < a->undo.ndocs; i++) {
            st = jn_restore_doc(a->lib, a->undo.docs[i]);
            if (st.code == JN_OK) restored++;
        }
        if (restored) {
            char msg[96];
            snprintf(msg, sizeof msg, restored == 1 ? "Document restored" : "%d documents restored", restored);
            app_notify(a, msg, CUI_TONE_SUCCESS);
        } else st = jn_restore_doc(a->lib, a->undo.doc);
    } else if (a->undo.kind == 2) {
        const char *tags[32];
        int count = 0;
        split_tags(a->undo.prev_tags, tags, &count);
        st = jn_set_tags(a->lib, a->undo.doc, tags, count);
        if (st.code == JN_OK) app_notify(a, "Tags restored", CUI_TONE_SUCCESS);
    } else if (a->undo.kind == 3) {
        st = jn_set_category(a->lib, a->undo.doc, a->undo.prev_cat);
        if (st.code == JN_OK) app_notify(a, "Category restored", CUI_TONE_SUCCESS);
    }
    if (st.code != JN_OK) app_notify(a, st.msg, CUI_TONE_DANGER);
    a->undo.valid = false;
    app_refresh_lists(a);
    app_trigger_search(a);
    if (a->preview_id) app_refresh_preview(a, a->preview_id);
}

void app_open_settings(app *a) {
    jn_config c;
    if (jn_get_config(a->lib, &c).code == JN_OK) {
        a->set_move = c.move_on_import != 0;
        a->set_thumb = c.thumbnail_size;
        a->set_cache = c.cache_mb;
        a->set_trash = c.trash_days;
        a->set_maxmb = c.max_file_mb;
        a->set_workers = c.workers;
        snprintf(a->set_files_dir, sizeof a->set_files_dir, "%s", c.files_dir);
    }
    snprintf(a->lib_root, sizeof a->lib_root, "%s", jn_library_root(a->lib));
    a->dlg_settings = true;
}

void app_switch_library(app *a, const char *root) {
    if (!root || !root[0]) return;
    app_free(a);   // viewer tabs and textures belong to the old library
    a->nthumbs = 0;
    a->ntab = 0;
    a->active_tab = -1;
    a->preview_id = 0;
    a->cursor = -1;
    a->undo.valid = false;
    jn_status st = jn_switch_library(a->lib, root);
    if (st.code != JN_OK) {
        app_notify(a, st.msg, CUI_TONE_DANGER);
        app_status(a, st.msg);
        return;
    }
    char msg[1200];
    snprintf(msg, sizeof msg, "Library switched to %s", root);
    app_notify(a, msg, CUI_TONE_SUCCESS);
    app_refresh_lists(a);
    app_load_rules(a);
    app_trigger_search(a);
    a->stats_loaded = false;
}

void app_set_theme(app *a, bool dark) {
    a->dark = dark;
    if (a->window) cui_set_theme(cui_app_ui(a->window), dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
}

void app_load_rules(app *a) {
    int n = 0;
    if (jn_list_rules(a->lib, a->rules, JN_MAX_RULES, &n).code == JN_OK) a->nrules = n;
}

void app_reload_audit(app *a) {
    int n = 0;
    if (jn_list_audit(a->lib, a->audit, 100, &n).code == JN_OK) a->naudit = n;
}

void app_reload_storage(app *a) {
    a->stats_loaded = false;
    a->integrity_loaded = false;
    jn_refresh_stats(a->lib);
    jn_status st = jn_get_integrity(a->lib, &a->integrity);
    if (st.code == JN_OK || st.code == JN_PENDING) {
        if (st.code == JN_OK) a->integrity_loaded = true;
    }
    app_load_rules(a);
    app_reload_audit(a);
}

void app_init(app *a, jn_lib *lib, cui_app *window) {
    memset(a, 0, sizeof *a);
    a->lib = lib;
    a->window = window;
    a->active_tab = -1;
    a->screen = 0;
    a->limit = 50;
    a->sort_mode = 0;
    a->grid_mode = 0;
    a->split_ratio = 0.64f;
    a->show_sidebar = true;
    a->show_preview = true;
    a->preview_id = 0;
    a->cursor = -1;
    a->toast_handle = -1;
    a->status_at = 0;
    a->dark = false;
    a->last_click_id = 0;
    a->page_strip_start = 0;
    a->undo.valid = false;
    snprintf(a->status, sizeof a->status, "Library ready");
    app_refresh_lists(a);
    app_load_rules(a);
    app_trigger_search(a);
    app_set_theme(a, false);
}

void app_free(app *a) {
    for (int i = 0; i < a->ntab; i++) {
        if (a->tabs[i].view) jn_view_close(a->tabs[i].view);
        a->tabs[i].view = NULL;
    }
    a->ntab = 0;
}
