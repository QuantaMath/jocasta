#ifndef JOCASTA_UI_H
#define JOCASTA_UI_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cui/cui.h>
#include <cui/cui_app.h>
#include <cui/cui_icons.h>

#include "jocasta_api.h"

#define JN_MAX_HITS 200
#define JN_MAX_TABS 10
#define JN_PAGE_TEX 8
#define JN_MAX_CATS 128
#define JN_MAX_TAGS 256
#define JN_MAX_RULES 64
#define JN_FIND_HITS 128
#define JN_MAX_SCAN 64
#define JN_THUMB_MISS 128

typedef struct page_tex {
    cui_texture tex;
    int page;
    int bucket;
    int rotation;
    int w, h;
    float render_scale;
    uint64_t used;
} page_tex;

typedef struct tag_autocomplete {
    char query[256];
    char pending[96];     /* text typed but not yet committed to the CSV */
    bool reset;           /* clear leftover text on the next draw */
} tag_autocomplete;

typedef struct doc_tab {
    jn_id doc_id;
    char title[256];
    char mime[128];
    jn_view *view;
    int pages;
    int ready;
    int failed;
    char error[256];
    int page;
    int rotation;
    int fit;              /* 0 fit width, 1 fit page, 2 100% */
    float zoom;
    float cx, cy;         /* page point at the view center */
    float pw, ph;
    int size_known;
    page_tex texs[JN_PAGE_TEX];
    int ntex;
    uint64_t stamp;
    bool dragging;
    float last_mx, last_my;
    bool continuous;
    char find[128];
    bool find_done;
    int find_count;
    jn_rect hits[JN_FIND_HITS];
    uint64_t find_gen;
    uint64_t copy_gen;
    cui_rect last_rect;
    bool info_loaded;
    char goto_buf[16];
    bool meta_loaded;
    bool meta_failed;
    unsigned meta_dirty;  /* bit 0 title, 1 date, 2 tags, 3 notes */
    char m_title[512];
    char m_tags[1024];
    char m_date[32];
    char m_notes[2048];
    int64_t m_size;
    char m_added[32];
    jn_id m_cat;
    int m_revision;        /* 0 = showing the original */
    bool show_original;    /* viewer override for an edited document */
    bool reopen;           /* the render changed: reopen the view before drawing */
    tag_autocomplete tag_auto;
} doc_tab;

typedef struct thumb_entry {
    jn_id id;
    cui_texture tex;
    int w, h;
    uint64_t used;
} thumb_entry;

typedef struct undo_entry {
    int kind;             /* 1 trash, 2 tags, 3 category, 4 category batch */
    jn_id doc;
    jn_id prev_cat;
    char prev_tags[1024];
    /* kind 1: every document in the batch, so Undo restores the whole set. */
    jn_id docs[JN_MAX_HITS];
    /* kind 4: the category each document had before a batch move. */
    jn_id prev_cats[JN_MAX_HITS];
    int ndocs;
    bool valid;
} undo_entry;

typedef struct app {
    jn_lib *lib;
    cui_app *window;

    int screen;           /* 0 library, 1 storage */
    int active_tab;       /* -1 library/storage, else doc tab */
    doc_tab tabs[JN_MAX_TABS];
    int ntab;

    bool dark;
    int view_mode;        /* 0 all, 1 inbox, 2 recent, 3 trash */
    jn_id cat_filters[JN_MAX_CATS];  /* any selected category matches */
    int ncat_filters;
    jn_id tag_filters[JN_MAX_TAGS];  /* any selected tag matches */
    int ntag_filters;
    int type_filter;      /* 0 any, 1 PDF, 2 image, 3 text, 4 video, 5 audio */
    int date_filter;      /* 0 any, 1 today, 2 last 7 days, 3 this month, 4 this year */
    char cat_facet_search[64];
    char tag_facet_search[64];
    int ctx_row;          /* list row owning the context menu, -1 for none */
    int ctx_index;        /* grid card owning the context menu, -1 for none */

    /* Internal drag-to-category. The sidebar publishes its category rectangles
       once per frame; the library starts a drag from a row or card and the
       release calls the shared assignment operation. */
    jn_id drag_doc;
    bool drag_armed;
    bool drag_active;
    float drag_x0, drag_y0;
    cui_rect cat_rects[JN_MAX_CATS];
    jn_id cat_ids[JN_MAX_CATS];
    int ncat_rects;
    char page_jump[16];   /* page number typed into the jump field */
    char q[256];
    char search_text[256];
    char pending_q[256];
    double search_due_at;
    bool search_waiting;
    uint64_t gen;
    jn_hit hits[JN_MAX_HITS];
    int nhits;
    int total;
    bool total_capped;    /* total stopped at the cap; shown as "10000+" */
    int offset;
    int limit;
    bool selected[JN_MAX_HITS];
    int sel_anchor;       /* row Shift ranges start from, -1 for none */
    int sort_mode;        /* 0 relevance, 1 added, 2 title, 3 size, 4 date */
    int sort_dir;         /* 0 ascending, 1 descending */
    cui_table_sort grid_sort;   /* list header column and direction */
    int grid_mode;        /* 0 list, 1 thumbnails */
    int cursor;
    double last_click_at;
    jn_id last_click_id;

    jn_category cats[JN_MAX_CATS];
    int ncats;
    jn_tag tags[JN_MAX_TAGS];
    int ntags;

    jn_id preview_id;
    jn_doc preview;
    bool has_preview;
    cui_texture preview_tex;
    int preview_w, preview_h;
    jn_id preview_tex_id;
    bool preview_tex_tried;

    bool importing;
    int imp_cur, imp_total;
    char imp_msg[512];
    uint64_t batch;

    bool dlg_edit;
    jn_id edit_id;
    char e_title[512];
    char e_notes[2048];
    char e_date[32];
    jn_id e_cat;
    char e_tags[512];
    char e_category[256];
    tag_autocomplete tag_auto;

    bool dlg_bulk;
    char bulk_tags[512];
    jn_id bulk_cat;

    bool dlg_newcat;
    char newcat_name[256];
    jn_id newcat_parent;

    /* Category rename / delete. One dialog at a time; the id names its target. */
    jn_id cat_ctx;        /* sidebar category owning the context menu, 0 for none */
    bool dlg_cat_rename;
    jn_id cat_rename_id;
    char cat_rename_name[256];
    bool dlg_cat_delete;
    jn_id cat_delete_id;
    jn_category_impact cat_impact;

    /* Tag rename / delete: the same shape as the category pair. Deleting a tag
       only unlinks it from documents; the documents and their files stay. */
    jn_id tag_ctx;        /* sidebar tag owning the context menu, 0 for none */
    bool dlg_tag_rename;
    jn_id tag_rename_id;
    char tag_rename_name[256];
    bool dlg_tag_delete;
    jn_id tag_delete_id;
    int tag_delete_docs;

    bool dlg_settings;
    bool set_move;
    int set_thumb;
    int set_cache;
    int set_trash;
    int set_maxmb;
    int set_workers;
    int set_locale;        /* 0 English, 1 Persian */
    int set_calendar;      /* 0 Gregorian, 1 Jalali */
    char set_files_dir[1024];
    char lib_root[1024];

    bool dlg_help;
    bool dlg_rules;
    bool dlg_integrity;
    bool dlg_audit;
    bool dlg_about;
    bool palette_open;
    bool focus_search;
    int rule_selected;
    char rule_name[256];
    char rule_pattern[512];
    char rule_priority[16];
    int rule_field;
    int rule_type;
    jn_id rule_category;
    jn_id rule_tag;
    bool rule_enabled;

    jn_rule rules[JN_MAX_RULES];
    int nrules;
    jn_rule rule_edit;
    bool rule_edit_new;
    jn_id rule_edit_id;

    jn_rule_preview rule_preview;
    bool rule_preview_ready;
    bool rule_apply;

    jn_stats stats;
    bool stats_loaded;
    jn_integrity integrity;
    bool integrity_loaded;
    bool integrity_running;

    jn_audit_entry audit[100];
    int naudit;

    /* Print dialog */
    bool dlg_print;
    jn_print_options print;
    jn_id print_ids[JN_MAX_HITS];
    int nprint_ids;
    jn_printer printers[32];
    int nprinters;
    int print_printer;             /* index into printers, -1 for the system default */
    bool printers_loaded;
    int print_sheet;
    int print_sheets;
    uint64_t print_gen;
    bool print_pending;
    bool print_sending;
    cui_texture print_tex;
    int print_tex_w, print_tex_h;
    bool print_dirty;              /* options changed: recompose the preview */
    char print_paper_items[6][16];

    /* Scan-to-PDF wizard */
    bool dlg_scan;
    int scan_step;                 /* 0 images, 1 processing, 2 pdf, 3 organize */
    int scan_count;
    char scan_paths[JN_MAX_SCAN][1024];
    char scan_names[JN_MAX_SCAN][256];   /* shown in the list; the file's basename by default */
    int scan_order[JN_MAX_SCAN];
    jn_image_ops scan_ops[JN_MAX_SCAN];
    /* Auto page results, kept beside the ops so the wizard can badge a page
       that needs review and re-apply the corners without re-detecting. */
    float scan_confidence[JN_MAX_SCAN];
    unsigned char scan_review[JN_MAX_SCAN];
    bool scan_auto_page;
    int scan_active;               /* page shown in the processing step */
    int scan_page_size;            /* 0 A4, 1 Letter, 2 image size */
    float scan_margin;
    char scan_title[512];
    jn_id scan_category;
    char scan_tags[512];
    bool scan_apply_all;
    bool scan_running;
    uint64_t scan_gen;
    int scan_progress_cur, scan_progress_total;
    char scan_progress_msg[256];
    cui_texture scan_tex;
    int scan_tex_w, scan_tex_h;
    int scan_tex_page;
    bool scan_crop_mode;           /* the cropper is open for the active page */
    cui_rect scan_crop_rect;       /* cropper rect in preview pixels */
    bool scan_pdf_per_page;        /* one PDF per page instead of a single file */
    float scan_sensitivity;        /* how faint a sheet edge detection accepts */

    /* Image edit panel: lives in the viewer beside the metadata. Every change
       shows in the page area at once and is saved once the pointer is up, so
       there is no Apply step. */
    jn_id edit_image_id;
    char edit_image_path[1024];
    jn_image_ops edit_image_ops;
    jn_image_ops edit_image_saved_ops;   /* what the last save persisted */
    float edit_image_saved_quad[8];
    bool edit_image_saved_warp;
    cui_texture edit_image_tex;
    int edit_image_w, edit_image_h;
    bool edit_image_dirty;         /* the preview no longer matches the ops */
    bool edit_image_failed;
    int edit_image_mode;           /* 0 preview, 1 crop, 2 straighten, 3 redact */
    cui_rect edit_image_rect;      /* cropper rect in preview pixels */
    float edit_image_crop_aspect;  /* width / height kept by the cropper, 0 for free */
    cui_texture edit_image_src_tex; /* the page before the straighten, for the corners */
    int edit_image_src_w, edit_image_src_h;
    bool edit_image_src_dirty;
    float edit_image_quad[8];      /* page corners, normalized, clockwise from top left */
    bool edit_image_warp;          /* the corners are applied on save */
    int edit_image_corner;         /* the corner being dragged, -1 for none */
    int edit_image_corner_key;     /* corner selected by keyboard, 0..3 */
    int edit_image_preset;         /* 0 document .. 5 photo, shown by the picker */
    bool edit_image_auto;          /* the cleaning amounts are the defaults */
    uint64_t edit_image_preview_gen; /* async preview request, 0 when idle */
    uint64_t edit_image_async_gen;   /* async source request for crop/straighten */
    /* Undo/redo for the editor: a snapshot of the ops and corners after each
       change, with `edit_image_hist_at` pointing at the current one. A new
       change truncates anything after it, like a text editor. */
    jn_image_ops edit_image_hist_ops[10];
    float edit_image_hist_quad[10][8];
    int edit_image_hist_count;
    int edit_image_hist_at;
    /* Before/after and redaction: the untouched page for comparison, and a
       box being dragged in redact mode (normalized to the preview, which is
       the output frame). */
    bool edit_image_show_before;
    int edit_image_redact_drag;
    float edit_image_redact_box[4];

    char toast[256];
    int toast_tone;
    int toast_handle;
    char toast_action[64];
    bool toast_pending;
    undo_entry undo;

    char status[512];
    char status_right[256];
    double status_at;

    int find_page;
    bool find_active;

    float split_ratio;
    bool show_sidebar;
    bool show_preview;
    bool viewer_details;
    int back_pos;          /* tab back arrow: 0 tab strip, 1 before Library, 2 before Command */
    int set_back_pos;
    int viewer_panel;      /* 0 metadata, 1 edit */
    int page_strip_start;
    bool drop_target;
    char last_path[1024];

    uint64_t thumb_stamp;
    int thumb_version;
    int sort_pending;
    int pending_jobs_hint;
    thumb_entry thumbs[128];
    int nthumbs;
    struct { jn_id id; double retry_at; } thumb_miss[JN_THUMB_MISS];
    int nthumb_miss;
    uint64_t thumb_tick;
    cui_texture doomed[128];
    int ndoomed;
} app;

/* state.c ------------------------------------------------------------------ */
void app_init(app *a, jn_lib *lib, cui_app *window);
void app_free(app *a);
void app_refresh_lists(app *a);
void app_refresh_preview(app *a, jn_id id);
void app_trigger_search(app *a);
void app_apply_results(app *a, jn_result_page *page);
void app_notify(app *a, const char *text, int tone);
void app_status(app *a, const char *text);
int app_selected_count(app *a);
/* Click one item: plain replaces, Ctrl/Super toggles, Shift extends from the anchor. */
void app_select_click(app *a, int index, int mods);
void app_select_all(app *a, bool value);
const char *app_query_with_filters(app *a, char *buf, size_t cap);
const char *app_sort_name(const app *a);
/* View preferences live in a per-user file; loading validates every field. */
void app_load_view_prefs(app *a);
void app_save_view_prefs(app *a);
int app_page_count(app *a);
void app_go_page(app *a, int page);
void app_set_page_size(app *a, int size);
/* Multi-select facets store ids, so a list reload cannot re-map a filter. */
bool app_cat_selected(const app *a, jn_id id);
bool app_tag_selected(const app *a, jn_id id);
void app_add_cat_filter(app *a, jn_id id);
void app_add_tag_filter(app *a, jn_id id);
void app_remove_cat_filter(app *a, jn_id id);
void app_remove_tag_filter(app *a, jn_id id);
void app_toggle_cat_filter(app *a, jn_id id);
void app_toggle_tag_filter(app *a, jn_id id);
/* Sidebar shortcut: replace a facet with one id and clear the other facet. */
void app_set_cat_filter(app *a, jn_id id);
void app_set_tag_filter(app *a, jn_id id);
void app_clear_cat_filters(app *a);
void app_clear_tag_filters(app *a);
/* Clears type, date, category and tag but keeps the text query and view mode. */
void app_clear_facet_filters(app *a);
void app_clear_filters(app *a);
void app_copy_path(app *a, jn_id id);
/* One path per line, in selection order. */
void app_copy_paths(app *a, const jn_id *ids, int count);
void app_reveal_path(app *a, jn_id id);
/* Move a set to trash as one undo step; returns how many moved. */
int app_trash_ids(app *a, const jn_id *ids, int count);
void app_trash_one(app *a, jn_id id);
void app_restore_one(app *a, jn_id id);
void app_request_search(app *a, const char *text);
void app_search_now(app *a);
void app_tick_search(app *a);
bool app_thumb_should_try(app *a, jn_id id);
void app_thumb_missing(app *a, jn_id id);
void app_thumb_ready(app *a, jn_id id);
void app_thumb_forget(app *a, jn_id id);
void app_thumb_reset(app *a);
void app_open_settings(app *a);
void app_switch_library(app *a, const char *root);
void app_open_doc(app *a, jn_id id);
int app_nav_index(app *a, jn_id id);
void app_nav_doc(app *a, int step);
void app_split_tags(const char *csv, const char **out, int cap, int *count);
void app_close_tab(app *a, int index);
void app_drain_textures(cui_ctx *ui, app *a);
cui_texture app_thumb_texture(cui_ctx *ui, app *a, jn_id id, int box, int *out_w, int *out_h);
void app_undo(app *a);
void app_push_undo(app *a, int kind, jn_id doc, jn_id prev_cat, const char *prev_tags);
/* Kind 1 for a whole selection: Undo restores every document in it. */
void app_push_undo_many(app *a, const jn_id *docs, int count);
/* Kind 4: Undo puts every document back in the category it had before. */
void app_push_undo_categories(app *a, const jn_id *docs, const jn_id *prev_cats, int count);
/* Restore a set of trashed documents; returns how many succeeded. */
int app_restore_ids(app *a, const jn_id *ids, int count);
/* Restore every selected trashed document; returns how many succeeded. */
int app_restore_selected(app *a);
void app_set_theme(app *a, bool dark);
void app_load_rules(app *a);
void app_reload_audit(app *a);
void app_reload_storage(app *a);
const char *format_size(int64_t bytes, char *buf, size_t cap);
const char *format_date(const char *iso, char *buf, size_t cap);
const char *file_icon(const char *mime);
const char *file_kind(const char *mime);
jn_id app_preview_doc_id(app *a);

/* screen_library.c --------------------------------------------------------- */
void library_draw(cui_ctx *ui, app *a);

/* screen_viewer.c ---------------------------------------------------------- */
void viewer_draw(cui_ctx *ui, app *a, doc_tab *tab);
void viewer_poll(doc_tab *tab, app *a);
void set_page(app *a, doc_tab *tab, int page);

/* screen_storage.c --------------------------------------------------------- */
void storage_draw(cui_ctx *ui, app *a);

/* dialogs.c ---------------------------------------------------------------- */
void dialogs_draw(cui_ctx *ui, app *a);
void dialog_open_edit(app *a, jn_id id);
void dialog_open_category_rename(app *a, jn_id id);
void dialog_open_category_delete(app *a, jn_id id);
void dialog_open_tag_rename(app *a, jn_id id);
void dialog_open_tag_delete(app *a, jn_id id);
void dialog_open_bulk(app *a);
void dialog_open_rules(app *a);
void dialog_open_integrity(app *a);
void dialog_show_audit(app *a);
void dialog_open_print(app *a);
/* Opens the print dialog for the selection, else `focus` (0 = previewed document). */
void dialog_open_print_doc(app *a, jn_id focus);
void print_dialog_draw(cui_ctx *ui, app *a);
void app_print_events(app *a, const jn_event *ev);

/* dialog_scan.c ------------------------------------------------------------ */
void dialog_open_scan(app *a);
/* Opens the wizard with the given documents already loaded (images only). */
void dialog_open_scan_docs(app *a, const jn_id *ids, int count);
void scan_dialog_draw(cui_ctx *ui, app *a);
void app_scan_events(app *a, const jn_event *ev);

/* dialog_image_edit.c ------------------------------------------------------ */
/* Loads `id` into the editor and selects the Edit tab beside the metadata. */
void edit_panel_open(app *a, jn_id id);
/* Draws the Edit tab's tools in the viewer's right column. */
void edit_panel_draw(cui_ctx *ui, app *a, doc_tab *t);
/* Draws the editor's stage (crop, straighten, redact or the live result). */
void edit_panel_stage(cui_ctx *ui, app *a, doc_tab *t);
/* Drops the preview textures and the pending requests. */
void edit_panel_close(cui_ctx *ui, app *a);
/* Persists the current ops to the document. */
void edit_panel_apply(app *a);
/* True when the ops differ from the last saved ones. */
bool edit_panel_unsaved(const app *a);
void commands_draw(cui_ctx *ui, app *a);
/* Shared by the dialogs: category labels and id lookup. */
void categories_options(app *a, const char *const **items, int *count, jn_id **ids, int include_none,
                        const char *none_label);
int index_of_id(const jn_id *ids, int count, jn_id id);

/* canvas_viewer.c ---------------------------------------------------------- */
void viewer_canvas_single(cui_ctx *ui, app *a, doc_tab *tab);
void viewer_canvas_continuous(cui_ctx *ui, app *a, doc_tab *tab);
void viewer_zoom_at(doc_tab *tab, float factor, float mx, float my);
void viewer_zoom_center(doc_tab *tab, float factor);
void viewer_clamp(doc_tab *tab, cui_rect rect);
void viewer_ensure_texture(cui_ctx *ui, app *a, doc_tab *tab, int page, float render_scale);
page_tex *viewer_find_texture(doc_tab *tab, int page, int bucket, int rotation);
void viewer_drop_textures(cui_ctx *ui, doc_tab *tab);

/* i18n.c ------------------------------------------------------------------- */
extern const unsigned char jocasta_font_vazirmatn[];
extern const size_t jocasta_font_vazirmatn_len;
void i18n_init(app *a);
void i18n_reload(app *a);
bool i18n_rtl(void);
const char *i18n_tr(const char *text);
const char *i18n_date(const char *iso, char *buf, size_t cap);
const char *i18n_timestamp(const char *iso, char *buf, size_t cap);
const char *i18n_number(int64_t value, char *buf, size_t cap);
const char *i18n_decimal(const char *preset, char *buf, size_t cap);

/* autocomplete.c ----------------------------------------------------------- */
bool tag_autocomplete_draw(cui_ctx *ui, app *a, const char *id, tag_autocomplete *state,
                           char *buf, size_t cap, const char *label);

#endif /* JOCASTA_UI_H */

/* Locale-aware component layer. Every screen uses these macros, so a new
 * language only adds catalog rows in i18n.c. CUI resolves direction from the
 * context, which i18n_init updates when the locale changes. */
#define T(text) i18n_tr(text)

#undef cui_text
#define cui_text(ui, text, ...) \
    cui_text_ex((ui), T(text), CUI__OPTS(cui_text_opts, __VA_ARGS__))
#undef cui_heading
#define cui_heading(ui, text, level) cui_heading((ui), T(text), (level))
#undef cui_label
#define cui_label(ui, text) cui_label((ui), T(text))
#undef cui_secondary
#define cui_secondary(ui, text) cui_secondary((ui), T(text))
#undef cui_muted
#define cui_muted(ui, text) cui_muted((ui), T(text))
#undef cui_nav_section
#define cui_nav_section(ui, text) cui_nav_section((ui), T(text))
#undef cui_tooltip
#define cui_tooltip(ui, text) cui_tooltip((ui), T(text))
#undef cui_button
#define cui_button(ui, label, ...) \
    cui_button_ex((ui), T(label), CUI__OPTS(cui_button_opts, __VA_ARGS__))
#undef cui_nav_item
#define cui_nav_item(ui, label, ...) \
    cui_nav_item_ex((ui), T(label), CUI__OPTS(cui_nav_opts, __VA_ARGS__))
#undef cui_menu_item
#define cui_menu_item(ui, label, ...) \
    cui_menu_item_ex((ui), T(label), CUI__OPTS(cui_menu_item_opts, __VA_ARGS__))
#undef cui_badge
#define cui_badge(ui, text, ...) \
    cui_badge_ex((ui), T(text), CUI__OPTS(cui_badge_opts, __VA_ARGS__))
#undef cui_chip
#define cui_chip(ui, label, sel, ...) \
    cui_chip_ex((ui), T(label), (sel), CUI__OPTS(cui_chip_opts, __VA_ARGS__))
#undef cui_toast
#define cui_toast(ui, title, ...) \
    cui_toast_ex((ui), T(title), CUI__OPTS(cui_toast_opts, __VA_ARGS__))
#undef cui_empty_state
#define cui_empty_state(ui, title, ...) \
    cui_empty_state_ex((ui), T(title), CUI__OPTS(cui_empty_opts, __VA_ARGS__))
#undef cui_list_item
#define cui_list_item(ui, title, ...) \
    cui_list_item_ex((ui), T(title), CUI__OPTS(cui_list_item_opts, __VA_ARGS__))
#undef cui_dialog
#define cui_dialog(ui, title, open, ...) \
    CUI__SCOPE_IF(cui_dialog_begin((ui), T(title), (open), CUI__OPTS(cui_dialog_opts, __VA_ARGS__)), \
                  cui_dialog_end(ui))
