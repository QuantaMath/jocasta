#include "ui.h"

#include "app/view_prefs.h"

#include <ctype.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static void copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) src = "";
    snprintf(dst, cap, "%s", src);
}

const char *format_size(int64_t bytes, char *buf, size_t cap) {
    double v = (double)bytes;
    /* The unit is not localized; only the digits change shape with the locale. */
    char num[48];
    if (v < 1024) {
        i18n_number(bytes, num, sizeof num);
        snprintf(buf, cap, "%s B", num);
    } else if (v < 1024.0 * 1024.0) {
        snprintf(num, sizeof num, "%.1f", v / 1024.0);
        snprintf(buf, cap, "%s KB", i18n_decimal(num, num, sizeof num));
    } else if (v < 1024.0 * 1024.0 * 1024.0) {
        snprintf(num, sizeof num, "%.1f", v / (1024.0 * 1024.0));
        snprintf(buf, cap, "%s MB", i18n_decimal(num, num, sizeof num));
    } else {
        snprintf(num, sizeof num, "%.2f", v / (1024.0 * 1024.0 * 1024.0));
        snprintf(buf, cap, "%s GB", i18n_decimal(num, num, sizeof num));
    }
    return buf;
}

const char *format_date(const char *iso, char *buf, size_t cap) {
    if (!iso || !iso[0]) {
        snprintf(buf, cap, "—");
        return buf;
    }
    return i18n_date(iso, buf, cap);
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

const char *app_sort_name(const app *a) {
    static char buf[32];
    const char *name;
    switch (a->sort_mode) {
        case 1: name = "added"; break;
        case 2: name = "title"; break;
        case 3: name = "size"; break;
        case 4: name = "date"; break;
        default: return "relevance";
    }
    /* The leading '-' flips a column's natural order. Title sorts ascending by
       itself; the others sort largest/newest first. Normalize so sort_dir=1
       always means descending for the viewer. */
    bool natural_asc = a->sort_mode == 2;
    bool flip = natural_asc ? a->sort_dir != 0 : a->sort_dir == 0;
    if (flip) snprintf(buf, sizeof buf, "-%s", name);
    else snprintf(buf, sizeof buf, "%s", name);
    return buf;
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
    /* Drop ids that no longer exist so a deleted category or tag cannot keep
       filtering the library by a stale rowid. */
    int keep = 0;
    for (int i = 0; i < a->ncat_filters; i++)
        for (int k = 0; k < a->ncats; k++)
            if (a->cat_filters[i] == a->cats[k].id) {
                a->cat_filters[keep++] = a->cat_filters[i];
                break;
            }
    a->ncat_filters = keep;
    keep = 0;
    for (int i = 0; i < a->ntag_filters; i++)
        for (int k = 0; k < a->ntags; k++)
            if (a->tag_filters[i] == a->tags[k].id) {
                a->tag_filters[keep++] = a->tag_filters[i];
                break;
            }
    a->ntag_filters = keep;
}

void app_refresh_preview(app *a, jn_id id) {
    a->preview_id = id;
    a->has_preview = false;
    a->preview_tex_tried = false;
    if (!id) return;
    if (jn_get_doc(a->lib, id, &a->preview).code == JN_OK) a->has_preview = true;
}

static void append_token(char *buf, size_t cap, const char *token) {
    size_t len = strlen(buf);
    if (len + 1 >= cap) return;
    snprintf(buf + len, cap - len, "%s", token);
}

static const char *type_token(int filter) {
    switch (filter) {
        case 1: return " type:pdf";
        case 2: return " type:image";
        case 3: return " type:text";
        case 4: return " type:video/%";
        case 5: return " type:audio/%";
        default: return "";
    }
}

/* Start of the range at local midnight: today, 7 days back, month 1, Jan 1. */
static void date_after_token(int filter, char *out, size_t cap) {
    out[0] = '\0';
    if (filter < 1 || filter > 4) return;
    time_t now = time(NULL);
    struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    if (filter == 2) {
        tm.tm_mday -= 6;   /* today counts as one of the seven */
        mktime(&tm);
    } else if (filter == 3) {
        tm.tm_mday = 1;
    } else if (filter == 4) {
        tm.tm_mon = 0;
        tm.tm_mday = 1;
    }
    strftime(out, cap, "%Y-%m-%d", &tm);
}

const char *app_query_with_filters(app *a, char *buf, size_t cap) {
    snprintf(buf, cap, "%s", a->q);
    const char *type = type_token(a->type_filter);
    if (type[0]) append_token(buf, cap, type);
    if (a->date_filter >= 1 && a->date_filter <= 4) {
        char date[16];
        date_after_token(a->date_filter, date, sizeof date);
        if (date[0]) {
            char token[32];
            snprintf(token, sizeof token, " after:%s", date);
            append_token(buf, cap, token);
        }
    }
    if (a->view_mode == 1) append_token(buf, cap, " in:inbox");
    else if (a->view_mode == 3) append_token(buf, cap, " in:trash");
    else if (a->view_mode == 2) append_token(buf, cap, " in:recent");
    return buf;
}

int app_page_count(app *a) {
    int total = a->total;
    if (total > 10000) total = 10000;
    int limit = a->limit > 0 ? a->limit : 50;
    int pages = (total + limit - 1) / limit;
    return pages > 0 ? pages : 1;
}

void app_go_page(app *a, int page) {
    int pages = app_page_count(a);
    if (page < 0) page = 0;
    if (page >= pages) page = pages - 1;
    a->offset = page * (a->limit > 0 ? a->limit : 50);
    app_trigger_search(a);
}

void app_set_page_size(app *a, int size) {
    if (size != 50 && size != 100 && size != 200) size = 50;
    int old_limit = a->limit > 0 ? a->limit : 50;
    int page = a->offset / old_limit;
    a->limit = size;
    a->offset = page * size;
    app_trigger_search(a);
}

static bool id_selected(const jn_id *ids, int n, jn_id id) {
    for (int i = 0; i < n; i++)
        if (ids[i] == id) return true;
    return false;
}

static void id_add(jn_id *ids, int *n, int cap, jn_id id) {
    if (!id || *n >= cap || id_selected(ids, *n, id)) return;
    ids[(*n)++] = id;
}

static void id_remove(jn_id *ids, int *n, jn_id id) {
    int keep = 0;
    for (int i = 0; i < *n; i++)
        if (ids[i] != id) ids[keep++] = ids[i];
    *n = keep;
}

bool app_cat_selected(const app *a, jn_id id) {
    return id_selected(a->cat_filters, a->ncat_filters, id);
}

bool app_tag_selected(const app *a, jn_id id) {
    return id_selected(a->tag_filters, a->ntag_filters, id);
}

void app_add_cat_filter(app *a, jn_id id) { id_add(a->cat_filters, &a->ncat_filters, JN_MAX_CATS, id); }
void app_add_tag_filter(app *a, jn_id id) { id_add(a->tag_filters, &a->ntag_filters, JN_MAX_TAGS, id); }
void app_remove_cat_filter(app *a, jn_id id) { id_remove(a->cat_filters, &a->ncat_filters, id); }
void app_remove_tag_filter(app *a, jn_id id) { id_remove(a->tag_filters, &a->ntag_filters, id); }

void app_toggle_cat_filter(app *a, jn_id id) {
    if (app_cat_selected(a, id)) app_remove_cat_filter(a, id);
    else app_add_cat_filter(a, id);
}

void app_toggle_tag_filter(app *a, jn_id id) {
    if (app_tag_selected(a, id)) app_remove_tag_filter(a, id);
    else app_add_tag_filter(a, id);
}

void app_set_cat_filter(app *a, jn_id id) {
    a->ncat_filters = 0;
    a->ntag_filters = 0;
    id_add(a->cat_filters, &a->ncat_filters, JN_MAX_CATS, id);
}

void app_set_tag_filter(app *a, jn_id id) {
    a->ntag_filters = 0;
    a->ncat_filters = 0;
    id_add(a->tag_filters, &a->ntag_filters, JN_MAX_TAGS, id);
}

void app_clear_cat_filters(app *a) { a->ncat_filters = 0; }
void app_clear_tag_filters(app *a) { a->ntag_filters = 0; }

void app_clear_facet_filters(app *a) {
    a->ncat_filters = 0;
    a->ntag_filters = 0;
    a->type_filter = 0;
    a->date_filter = 0;
    a->offset = 0;
    app_request_search(a, a->search_text);
}

void app_clear_filters(app *a) {
    a->q[0] = '\0';
    a->search_text[0] = '\0';
    a->pending_q[0] = '\0';
    a->ncat_filters = 0;
    a->ntag_filters = 0;
    a->type_filter = 0;
    a->date_filter = 0;
    a->cat_facet_search[0] = '\0';
    a->tag_facet_search[0] = '\0';
    a->view_mode = 0;
    a->search_waiting = false;
    a->offset = 0;
    app_trigger_search(a);
}

void app_trigger_search(app *a) {
    char buf[512];
    app_query_with_filters(a, buf, sizeof buf);
    uint64_t gen = 0;
    jn_search_filter filter = {
        .category_ids = a->cat_filters,
        .category_count = a->ncat_filters,
        .tag_ids = a->tag_filters,
        .tag_count = a->ntag_filters,
    };
    jn_status st = jn_search_filtered(a->lib, buf, a->offset, a->limit, &filter, app_sort_name(a),
                                      &gen);
    if (st.code == JN_OK) a->gen = gen;
    else app_status(a, st.msg);
}

void app_request_search(app *a, const char *text) {
    copy(a->pending_q, sizeof a->pending_q, text);
    a->search_due_at = cui_time(cui_app_ui(a->window)) + 0.2;
    a->search_waiting = true;
    cui_request_wakeup(cui_app_ui(a->window), 0.05f);
}

void app_search_now(app *a) {
    if (!a->search_waiting) return;
    copy(a->q, sizeof a->q, a->pending_q);
    a->offset = 0;
    a->search_waiting = false;
    app_trigger_search(a);
}

void app_tick_search(app *a) {
    if (!a->search_waiting) return;
    if (cui_time(cui_app_ui(a->window)) < a->search_due_at) {
        cui_request_wakeup(cui_app_ui(a->window), 0.05f);
        return;
    }
    app_search_now(a);
}

bool app_thumb_should_try(app *a, jn_id id) {
    double now = cui_time(cui_app_ui(a->window));
    for (int i = 0; i < a->nthumb_miss; i++)
        if (a->thumb_miss[i].id == id && a->thumb_miss[i].retry_at > now) return false;
    return true;
}

void app_thumb_missing(app *a, jn_id id) {
    double retry_at = cui_time(cui_app_ui(a->window)) + 2.0;
    for (int i = 0; i < a->nthumb_miss; i++) {
        if (a->thumb_miss[i].id == id) {
            a->thumb_miss[i].retry_at = retry_at;
            return;
        }
    }
    int slot = a->nthumb_miss;
    if (slot >= JN_THUMB_MISS) {
        slot = 0;
        for (int i = 1; i < a->nthumb_miss; i++)
            if (a->thumb_miss[i].retry_at < a->thumb_miss[slot].retry_at) slot = i;
    } else {
        a->nthumb_miss++;
    }
    a->thumb_miss[slot].id = id;
    a->thumb_miss[slot].retry_at = retry_at;
}

void app_thumb_ready(app *a, jn_id id) {
    for (int i = 0; i < a->nthumb_miss; i++) {
        if (a->thumb_miss[i].id != id) continue;
        a->thumb_miss[i] = a->thumb_miss[a->nthumb_miss - 1];
        a->nthumb_miss--;
        return;
    }
}

void app_thumb_reset(app *a) {
    a->nthumb_miss = 0;
}

void app_apply_results(app *a, jn_result_page *page) {
    jn_id sel_ids[JN_MAX_HITS];
    int nsel = 0;
    for (int i = 0; i < a->nhits && nsel < JN_MAX_HITS; i++)
        if (a->selected[i]) sel_ids[nsel++] = a->hits[i].id;
    jn_id cursor_id = a->cursor >= 0 && a->cursor < a->nhits ? a->hits[a->cursor].id : 0;

    int n = jn_result_count(page);
    if (n > JN_MAX_HITS) n = JN_MAX_HITS;
    a->total = jn_result_total(page);
    a->total_capped = jn_result_total_capped(page) != 0;
    /* A page past the end means the total shrank: go to its last page once,
       keeping the old rows and selection until the new page arrives. */
    if (n == 0 && a->total > 0 && a->offset >= a->total) {
        int limit = a->limit > 0 ? a->limit : 50;
        int last = (app_page_count(a) - 1) * limit;
        if (a->offset != last) {
            a->offset = last;
            app_trigger_search(a);
            return;
        }
    }
    memset(a->hits, 0, sizeof a->hits);
    for (int i = 0; i < n; i++) {
        const jn_hit *hit = jn_result_hit(page, i);
        if (hit) a->hits[i] = *hit;
    }
    a->nhits = n;

    memset(a->selected, 0, sizeof a->selected);
    a->cursor = -1;
    a->sel_anchor = -1;
    int restored = 0;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < nsel; k++) {
            if (a->hits[i].id != sel_ids[k]) continue;
            a->selected[i] = true;
            restored++;
            break;
        }
        if (cursor_id && a->hits[i].id == cursor_id) {
            a->cursor = i;
            a->sel_anchor = i;
        }
    }

    if (n > 0) {
        bool keep_preview = false;
        for (int i = 0; i < n; i++)
            if (a->hits[i].id == a->preview_id) keep_preview = true;
        if (!keep_preview) app_refresh_preview(a, a->hits[0].id);

        if (restored == 0) a->selected[0] = true;
        if (a->cursor < 0) {
            a->cursor = 0;
            for (int i = 0; i < n; i++) {
                if (a->selected[i]) {
                    a->cursor = i;
                    break;
                }
            }
            a->sel_anchor = a->cursor;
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

/* Drops the cached texture so the next draw reloads the file that was just
 * rewritten; the event only says "ready", not which revision. */
void app_thumb_forget(app *a, jn_id id) {
    for (int i = 0; i < a->nthumbs; i++) {
        if (a->thumbs[i].id != id) continue;
        doom(a, a->thumbs[i].tex);
        a->thumbs[i] = a->thumbs[--a->nthumbs];
        return;
    }
}

void app_open_doc(app *a, jn_id id) {
    for (int i = 0; i < a->ntab; i++) {
        if (a->tabs[i].doc_id == id) {
            a->tabs[i].meta_loaded = false;
            a->tabs[i].meta_failed = false;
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

int app_nav_index(app *a, jn_id id) {
    if (!a) return -1;
    for (int i = 0; i < a->nhits; i++)
        if (a->hits[i].id == id) return i;
    return -1;
}

void app_nav_doc(app *a, int step) {
    if (!a || a->active_tab < 0 || step == 0) return;
    jn_id id = a->tabs[a->active_tab].doc_id;
    int index = app_nav_index(a, id);
    if (index < 0) return;
    index += step;
    if (index < 0 || index >= a->nhits) return;
    app_open_doc(a, a->hits[index].id);
}

void app_close_tab(app *a, int index) {
    if (index < 0 || index >= a->ntab) return;
    doc_tab *t = &a->tabs[index];
    if (t->view) jn_view_close(t->view);
    for (int i = 0; i < t->ntex; i++) doom(a, t->texs[i].tex);
    t->view = NULL;
    t->ready = 0;
    t->ntex = 0;
    if (index < a->ntab - 1) {
        for (int i = index; i < a->ntab - 1; i++) a->tabs[i] = a->tabs[i + 1];
        /* The shift duplicates the old last tab into the vacated slot; clear it
           so no second owner of that view or its textures survives. */
        memset(&a->tabs[a->ntab - 1], 0, sizeof a->tabs[0]);
    } else {
        memset(t, 0, sizeof *t);
    }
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

void app_push_undo_categories(app *a, const jn_id *docs, const jn_id *prev_cats, int count) {
    if (!docs || !prev_cats || count <= 0) return;
    if (count > JN_MAX_HITS) count = JN_MAX_HITS;
    app_push_undo(a, 4, docs[count - 1], 0, "");
    a->undo.ndocs = count;
    for (int i = 0; i < count; i++) {
        a->undo.docs[i] = docs[i];
        a->undo.prev_cats[i] = prev_cats[i];
    }
}

int app_restore_ids(app *a, const jn_id *ids, int count) {
    int restored = 0;
    jn_status last = {0};
    for (int i = 0; i < count; i++) {
        last = jn_restore_doc(a->lib, ids[i]);
        if (last.code == JN_OK) restored++;
    }
    if (restored > 0) {
        char msg[96];
        snprintf(msg, sizeof msg, restored == 1 ? "Document restored" : "%d documents restored", restored);
        app_notify(a, msg, CUI_TONE_SUCCESS);
        app_refresh_lists(a);
        app_trigger_search(a);
        if (a->preview_id) app_refresh_preview(a, a->preview_id);
    } else if (count > 0) {
        app_notify(a, last.msg, CUI_TONE_DANGER);
    }
    return restored;
}

int app_restore_selected(app *a) {
    jn_id ids[JN_MAX_HITS];
    int count = 0;
    for (int i = 0; i < a->nhits && count < JN_MAX_HITS; i++)
        if (a->selected[i]) ids[count++] = a->hits[i].id;
    return app_restore_ids(a, ids, count);
}

void app_split_tags(const char *csv, const char **out, int cap, int *count) {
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
    char *p = buffer;
    while (p && *p && n < cap) {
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
        const char *tags[JN_MAX_TAGS];
        int count = 0;
        app_split_tags(a->undo.prev_tags, tags, JN_MAX_TAGS, &count);
        st = jn_set_tags(a->lib, a->undo.doc, tags, count);
        if (st.code == JN_OK) app_notify(a, "Tags restored", CUI_TONE_SUCCESS);
    } else if (a->undo.kind == 3) {
        st = jn_assign_category(a->lib, a->undo.doc, a->undo.prev_cat);
        if (st.code == JN_OK) app_notify(a, "Category restored", CUI_TONE_SUCCESS);
    } else if (a->undo.kind == 4) {
        int restored = 0;
        for (int i = 0; i < a->undo.ndocs; i++) {
            st = jn_assign_category(a->lib, a->undo.docs[i], a->undo.prev_cats[i]);
            if (st.code == JN_OK) restored++;
        }
        if (restored) {
            char msg[96];
            snprintf(msg, sizeof msg,
                     restored == 1 ? T("Document returned to its category")
                                   : T("%d documents returned to their categories"),
                     restored);
            app_notify(a, msg, CUI_TONE_SUCCESS);
        }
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
    a->set_locale = strcmp(jn_locale(a->lib), "fa") == 0 ? 1 : 0;
    a->set_calendar = strcmp(jn_calendar(a->lib), "jalali") == 0 ? 1 : 0;
    a->set_back_pos = a->back_pos;
    a->dlg_settings = true;
}

void app_switch_library(app *a, const char *root) {
    if (!root || !root[0]) return;
    jn_status st = jn_switch_library(a->lib, root);
    if (st.code != JN_OK) {
        app_notify(a, st.msg, CUI_TONE_DANGER);
        app_status(a, st.msg);
        return;
    }
    app_free(a);   // viewer tabs and textures belong to the old library
    a->nthumbs = 0;
    app_thumb_reset(a);
    a->search_waiting = false;
    a->ntab = 0;
    a->active_tab = -1;
    a->preview_id = 0;
    a->cursor = -1;
    a->undo.valid = false;
    a->edit_image_id = 0;

    /* Filters, page offset and results refer to the previous database's ids. */
    a->ncat_filters = 0;
    a->ntag_filters = 0;
    a->cat_facet_search[0] = '\0';
    a->tag_facet_search[0] = '\0';
    a->offset = 0;
    a->nhits = 0;
    memset(a->hits, 0, sizeof a->hits);
    memset(a->selected, 0, sizeof a->selected);
    a->sel_anchor = -1;
    a->total = 0;
    a->total_capped = false;

    /* Dialogs whose ids and pending work belong to the old library. */
    a->dlg_edit = false;
    a->edit_id = 0;
    a->dlg_bulk = false;
    a->dlg_newcat = false;
    a->newcat_parent = 0;
    a->cat_ctx = 0;
    a->dlg_cat_rename = false;
    a->cat_rename_id = 0;
    a->dlg_cat_delete = false;
    a->cat_delete_id = 0;
    a->tag_ctx = 0;
    a->dlg_tag_rename = false;
    a->tag_rename_id = 0;
    a->dlg_tag_delete = false;
    a->tag_delete_id = 0;
    a->dlg_settings = false;
    a->dlg_help = false;
    a->dlg_rules = false;
    a->rule_edit_new = false;
    a->rule_edit_id = 0;
    a->dlg_integrity = false;
    a->dlg_audit = false;
    a->dlg_about = false;
    a->palette_open = false;
    a->dlg_print = false;
    a->dlg_scan = false;

    /* Cached storage and rule results belong to the old library. */
    a->stats_loaded = false;
    a->integrity_loaded = false;
    memset(&a->integrity, 0, sizeof a->integrity);
    a->rule_preview_ready = false;
    a->rule_apply = false;
    memset(&a->rule_preview, 0, sizeof a->rule_preview);

    char msg[1200];
    snprintf(msg, sizeof msg, "%s %s", T("Library switched to"), root);
    app_notify(a, msg, CUI_TONE_SUCCESS);
    i18n_reload(a);
    app_refresh_lists(a);
    app_load_rules(a);
    app_trigger_search(a);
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

static bool prefs_path(char *out, size_t cap) {
    out[0] = '\0';
    return jn_view_prefs_path(out, (int)cap) != 0 && out[0];
}

void app_load_view_prefs(app *a) {
    jn_view_prefs prefs;
    jn_view_prefs_defaults(&prefs);
    char path[1024];
    if (prefs_path(path, sizeof path)) jn_view_prefs_load(path, &prefs);

    if (prefs.grid_mode == 0 || prefs.grid_mode == 1) a->grid_mode = prefs.grid_mode;
    if (prefs.sort_mode >= 0 && prefs.sort_mode <= 4) a->sort_mode = prefs.sort_mode;
    if (prefs.sort_dir == 0 || prefs.sort_dir == 1) a->sort_dir = prefs.sort_dir;
    if (prefs.page_size == 50 || prefs.page_size == 100 || prefs.page_size == 200)
        a->limit = prefs.page_size;
    else
        a->limit = 50;
    a->show_sidebar = prefs.show_sidebar != 0;
    a->show_preview = prefs.show_preview != 0;
    a->viewer_details = prefs.show_details != 0;
    a->back_pos = prefs.back_pos;
}

void app_save_view_prefs(app *a) {
    jn_view_prefs prefs;
    jn_view_prefs_defaults(&prefs);
    prefs.grid_mode = a->grid_mode;
    prefs.sort_mode = a->sort_mode;
    prefs.sort_dir = a->sort_dir;
    prefs.page_size = a->limit;
    prefs.show_sidebar = a->show_sidebar ? 1 : 0;
    prefs.show_preview = a->show_preview ? 1 : 0;
    prefs.show_details = a->viewer_details ? 1 : 0;
    prefs.back_pos = a->back_pos;
    char path[1024];
    if (prefs_path(path, sizeof path))
        jn_view_prefs_save(path, &prefs);
}

void app_copy_path(app *a, jn_id id) {
    if (!a || !id) return;
    char path[2048];
    jn_status st = jn_doc_path(a->lib, id, path, sizeof path);
    if (st.code != JN_OK) {
        app_status(a, st.msg);
        return;
    }
    cui_set_clipboard_text(cui_app_ui(a->window), path);
    app_status(a, "Path copied");
}

void app_copy_paths(app *a, const jn_id *ids, int count) {
    if (!a || !ids || count <= 0) return;
    static char text[8192];
    size_t used = 0;
    int copied = 0;
    for (int i = 0; i < count; i++) {
        char path[2048];
        if (jn_doc_path(a->lib, ids[i], path, sizeof path).code != JN_OK) continue;
        int wrote = snprintf(text + used, sizeof text - used, "%s%s", copied ? "\n" : "", path);
        if (wrote < 0 || (size_t)wrote >= sizeof text - used) break;
        used += (size_t)wrote;
        copied++;
    }
    if (copied == 0) {
        app_status(a, "Could not read the selected paths");
        return;
    }
    cui_set_clipboard_text(cui_app_ui(a->window), text);
    app_status(a, copied == 1 ? "Path copied" : "Paths copied");
}

#if !defined(__APPLE__)
/* Drop the file name so the folder can be opened. */
static void parent_dir(const char *path, char *out, size_t cap) {
    snprintf(out, cap, "%s", path);
    char *slash = strrchr(out, '/');
#ifdef _WIN32
    char *back = strrchr(out, '\\');
    if (back && (!slash || back > slash)) slash = back;
#endif
    if (slash) *slash = '\0';
}
#endif

void app_reveal_path(app *a, jn_id id) {
    if (!a || !id) return;
    char path[2048];
    jn_status st = jn_doc_path(a->lib, id, path, sizeof path);
    if (st.code != JN_OK) {
        app_status(a, st.msg);
        return;
    }
#ifdef _WIN32
    char dir[2048];
    parent_dir(path, dir, sizeof dir);
    if ((INT_PTR)ShellExecuteA(NULL, "open", dir, NULL, NULL, SW_SHOWNORMAL) <= 32)
        app_status(a, "Could not open the containing folder");
#else
#ifdef __APPLE__
    const char *arg = path;
#else
    char dir[2048];
    parent_dir(path, dir, sizeof dir);
    const char *arg = dir;
#endif
    pid_t pid = fork();
    if (pid < 0) {
        app_status(a, "Could not open the containing folder");
        return;
    }
    if (pid == 0) {
        /* Double fork so the opener is reparented and the app never waits on it. */
        pid_t grand = fork();
        if (grand != 0) _exit(grand < 0 ? 1 : 0);
#ifdef __APPLE__
        execlp("open", "open", "-R", arg, (char *)NULL);
#else
        execlp("xdg-open", "xdg-open", arg, (char *)NULL);
#endif
        _exit(127);
    }
    waitpid(pid, NULL, 0);
#endif
}

int app_trash_ids(app *a, const jn_id *ids, int count) {
    if (!a || !ids || count <= 0) return 0;
    jn_id done[JN_MAX_HITS];
    int n = 0;
    for (int i = 0; i < count && n < JN_MAX_HITS; i++)
        if (jn_trash_doc(a->lib, ids[i]).code == JN_OK) done[n++] = ids[i];
    if (n == 0) {
        app_notify(a, "Nothing was moved to trash", CUI_TONE_DANGER);
        return 0;
    }
    app_push_undo_many(a, done, n);
    char msg[128];
    snprintf(msg, sizeof msg, n == 1 ? "Document moved to trash" : "%d documents moved to trash", n);
    app_notify(a, msg, CUI_TONE_NEUTRAL);
    snprintf(a->toast_action, sizeof a->toast_action, "Undo");
    app_trigger_search(a);
    app_refresh_lists(a);
    return n;
}

void app_trash_one(app *a, jn_id id) {
    if (!a || !id) return;
    jn_status st = jn_trash_doc(a->lib, id);
    if (st.code != JN_OK) {
        app_notify(a, st.msg, CUI_TONE_DANGER);
        return;
    }
    app_push_undo(a, 1, id, 0, "");
    app_notify(a, "Document moved to trash", CUI_TONE_NEUTRAL);
    snprintf(a->toast_action, sizeof a->toast_action, "Undo");
    app_trigger_search(a);
    app_refresh_lists(a);
}

void app_restore_one(app *a, jn_id id) {
    if (!a || !id) return;
    jn_status st = jn_restore_doc(a->lib, id);
    if (st.code != JN_OK) {
        app_notify(a, st.msg, CUI_TONE_DANGER);
        return;
    }
    app_status(a, "Document restored");
    app_trigger_search(a);
    app_refresh_lists(a);
}

void app_init(app *a, jn_lib *lib, cui_app *window) {
    memset(a, 0, sizeof *a);
    a->lib = lib;
    a->window = window;
    a->active_tab = -1;
    a->screen = 0;
    a->limit = 50;
    a->sort_mode = 0;
    a->sort_dir = 1;
    a->grid_sort.column = -1;
    a->grid_sort.descending = true;
    a->grid_mode = 0;
    a->split_ratio = 0.64f;
    a->show_sidebar = true;
    a->show_preview = true;
    a->viewer_details = true;
    a->back_pos = 0;
    a->preview_id = 0;
    a->cursor = -1;
    a->toast_handle = -1;
    a->status_at = 0;
    a->dark = false;
    a->last_click_id = 0;
    a->page_strip_start = 0;
    a->nthumb_miss = 0;
    a->undo.valid = false;
    a->type_filter = 0;
    a->date_filter = 0;
    a->ctx_row = -1;
    a->ctx_index = -1;
    a->page_jump[0] = '\0';
    i18n_init(a);
    snprintf(a->status, sizeof a->status, "Library ready");
    app_load_view_prefs(a);
    app_refresh_lists(a);
    app_load_rules(a);
    app_trigger_search(a);
    app_set_theme(a, false);
}

void app_free(app *a) {
    for (int i = 0; i < a->ntab; i++) {
        if (a->tabs[i].view) jn_view_close(a->tabs[i].view);
        a->tabs[i].view = NULL;
        for (int t = 0; t < a->tabs[i].ntex; t++) {
            doom(a, a->tabs[i].texs[t].tex);
            a->tabs[i].texs[t].tex = 0;
        }
        a->tabs[i].ntex = 0;
    }
    a->ntab = 0;
    for (int i = 0; i < a->nthumbs; i++) {
        doom(a, a->thumbs[i].tex);
        a->thumbs[i].tex = 0;
    }
    a->nthumbs = 0;
    doom(a, a->preview_tex);
    a->preview_tex = 0;
    a->preview_tex_id = 0;
    a->preview_tex_tried = false;
    doom(a, a->print_tex);
    a->print_tex = 0;
    a->print_dirty = true;
    doom(a, a->scan_tex);
    a->scan_tex = 0;
    a->scan_tex_page = -1;
    doom(a, a->edit_image_tex);
    a->edit_image_tex = 0;
    doom(a, a->edit_image_src_tex);
    a->edit_image_src_tex = 0;
    a->edit_image_id = 0;
    a->edit_image_preview_gen = 0;
    a->edit_image_async_gen = 0;
}
