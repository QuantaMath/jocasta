/* Jocasta C facade — the only header the C99 UI (or a future network
 * client) includes. No C++ types cross this boundary. Every call returns a
 * status; long operations queue work and report through jn_poll_events. */
#ifndef JOCASTA_API_H
#define JOCASTA_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int64_t jn_id;

typedef struct jn_lib jn_lib;
typedef struct jn_view jn_view;
typedef struct jn_result_page jn_result_page;

/* API revision history.
 * 1: initial scan facade: jn_scan_to_pdf and jn_scan_preview with jn_image_ops.
 * 2: added the region_* fields at the end of jn_image_ops, normalized in the
 *    rotated frame, with crop applied inside the region; and added
 *    jn_scan_to_pdf_ex with pdfs_per_page after generation. Both are source
 *    compatible with version 1 callers (crop offsets and old call sites stay
 *    in place).
 * 3: added jn_save_image_edit, which writes a processed copy of a stored image
 *    back as a new document. Source compatible with version 2 callers.
 * 4: added the page corners (a photographed page straightened before anything
 *    else), a separate enhance amount and a brightness shift at the end of
 *    jn_image_ops. Source compatible with version 3 callers.
 * 5: added locale/calendar presentation calls, tag normalization, the shared
 *    category assignment call, and normalized_name at the end of jn_tag.
 *    Source compatible with version 4 callers.
 * 6: added replace-in-place editing: jn_get_edit, jn_apply_edit,
 *    jn_apply_image_ops, jn_revert_edit, jn_current_path, jn_export_original,
 *    and JN_EVENT_EDIT_DONE. Source compatible with version 5 callers.
 * 7: added jn_category_impact and jn_category_delete_impact; rename and
 *    delete now reject the reserved "Uncategorized" name. Source compatible
 *    with version 6 callers.
 * 8: added jn_search_filtered with per-facet id lists, and made
 *    jn_start_integrity report whether a check was already running. Source
 *    compatible with version 7 callers.
 * 9: added jn_rename_tag. Source compatible with version 8 callers. */
#define JN_API_VERSION 9

enum {
    JN_OK = 0,
    JN_PENDING = 1,
    JN_ERR_INVALID = 2,
    JN_ERR_NOT_FOUND = 3,
    JN_ERR_EXISTS = 4,
    JN_ERR_IO = 5,
    JN_ERR_DATABASE = 6,
    JN_ERR_UNSUPPORTED = 7,
    JN_ERR_LIMIT = 8,
    JN_ERR_CANCELLED = 9,
    JN_ERR_CONFLICT = 10,
    JN_ERR_INTERNAL = 11
};

typedef struct jn_status {
    int code;
    char msg[256];
} jn_status;

/* Event types mirror core/app/events.h. */
enum {
    JN_EVENT_INGEST_PROGRESS = 0,
    JN_EVENT_INGEST_DONE = 1,
    JN_EVENT_THUMB_READY = 2,
    JN_EVENT_PAGE_READY = 3,
    JN_EVENT_SEARCH_DONE = 4,
    JN_EVENT_JOB_ERROR = 5,
    JN_EVENT_INDEX_DONE = 6,
    JN_EVENT_INTEGRITY_DONE = 7,
    JN_EVENT_BACKUP_DONE = 8,
    JN_EVENT_RULES_DONE = 9,
    JN_EVENT_STATS_READY = 10,
    JN_EVENT_TEXT_SEARCH_DONE = 11,
    JN_EVENT_RENDER_DONE = 12,
    JN_EVENT_PRINT_PROGRESS = 13,
    JN_EVENT_PRINT_DONE = 14,
    JN_EVENT_SCAN_PROGRESS = 15,
    JN_EVENT_SCAN_DONE = 16,
    JN_EVENT_COPY_TEXT_DONE = 17,
    JN_EVENT_EDIT_DONE = 18,
    JN_EVENT_EDIT_PREVIEW_READY = 19
};

typedef struct jn_event {
    int type;
    jn_id document_id;
    uint64_t generation;
    int current, total;
    int code;                 /* 0 ok, 1 error, 2 cancelled, 3 duplicate */
    char message[512];
} jn_event;

typedef struct jn_doc {
    jn_id id;
    char title[512];
    char orig_name[256];
    char rel_path[512];
    char mime[128];
    int64_t size_bytes;
    int page_count;
    int width, height;
    jn_id category_id;        /* 0 = uncategorized */
    char category_name[256];
    char doc_date[32];
    char added_at[32];
    char modified_at[32];
    int trashed;
    char notes[2048];
    char tags[1024];          /* comma separated */
} jn_doc;

typedef struct jn_doc_patch {
    int set_title, set_notes, set_doc_date, set_category;
    const char *title, *notes, *doc_date;
    jn_id category_id;        /* 0 clears the category */
} jn_doc_patch;

typedef struct jn_category {
    jn_id id;
    jn_id parent_id;          /* 0 = root */
    char name[256];
    int document_count;
    int sort_order;
} jn_category;

/* What jn_delete_category would move. destination_name is the parent name,
 * or empty for Uncategorized. system is nonzero for a protected category. */
typedef struct jn_category_impact {
    jn_id id;
    jn_id parent_id;          /* 0 = root */
    char name[256];
    char destination_name[256];
    int document_count;       /* every document that will move */
    int child_count;          /* direct children that will move up */
    int system;
} jn_category_impact;

typedef struct jn_tag {
    jn_id id;
    char name[256];
    int color;
    int document_count;
    char normalized_name[256];   /* stable matching key; display name is `name` */
} jn_tag;

typedef struct jn_rule {
    jn_id id;
    char name[256];
    int priority;
    char match_field[32];     /* filename | text | mime | folder */
    char match_type[32];      /* contains | regex | ext | equals */
    char pattern[512];
    jn_id set_category_id;    /* 0 = none */
    jn_id add_tag_id;         /* 0 = none */
    int enabled;
} jn_rule;

typedef struct jn_audit_entry {
    jn_id id;
    char at[32];
    char action[64];
    jn_id document_id;
    char detail[256];
} jn_audit_entry;

typedef struct jn_hit {
    jn_id id;
    char title[512];
    char mime[128];
    char snippet[1024];
    char category_name[256];
    char tags[1024];
    char added_at[32];
    char doc_date[32];
    int64_t size_bytes;
} jn_hit;

typedef struct jn_facet {
    char name[128];
    int64_t count;
    int64_t bytes;
} jn_facet;

#define JN_MAX_FACETS 64
#define JN_MAX_ISSUES 256

typedef struct jn_stats {
    int64_t total_documents;
    int64_t total_bytes;
    int64_t trashed_documents;
    int64_t trashed_bytes;
    int64_t duplicates_avoided;
    int64_t pending_jobs;
    int facet_count[4];
    jn_facet facets[4][JN_MAX_FACETS];   /* type, category, tag, year */
} jn_stats;

typedef struct jn_integrity_issue {
    int kind;                 /* 0 missing, 1 orphan, 2 size, 3 hash */
    jn_id document_id;
    char rel_path[512];
    char detail[256];
} jn_integrity_issue;

typedef struct jn_integrity {
    int64_t scanned, orphans, missing, size_mismatches, hash_mismatches;
    uint64_t bytes_hashed;
    int full_hash, cancelled;
    int issue_count;
    jn_integrity_issue issues[JN_MAX_ISSUES];
} jn_integrity;

typedef struct jn_rule_preview_row {
    jn_id document_id;
    char title[512];
    char category[256];
    char tags[512];
    char rules[512];
} jn_rule_preview_row;

typedef struct jn_rule_preview {
    int scanned, matched, dry_run, done;
    char error[256];
    int row_count;
    jn_rule_preview_row rows[200];
} jn_rule_preview;

typedef struct jn_bitmap {
    const uint8_t *pixels;    /* RGBA8, owned by the view until the next call */
    int width, height, stride;
} jn_bitmap;

typedef struct jn_rect {
    float x, y, width, height;
} jn_rect;

/* Printing ------------------------------------------------------------------ */

typedef enum jn_paper {
    JN_PAPER_A4 = 0, JN_PAPER_A3, JN_PAPER_A5, JN_PAPER_LETTER, JN_PAPER_LEGAL, JN_PAPER_CUSTOM
} jn_paper;

typedef enum jn_fit_mode { JN_FIT_PAGE = 0, JN_FIT_FILL, JN_FIT_ACTUAL, JN_FIT_SCALE } jn_fit_mode;

typedef enum jn_duplex { JN_DUPLEX_SIMPLEX = 0, JN_DUPLEX_LONG_EDGE, JN_DUPLEX_SHORT_EDGE } jn_duplex;

typedef struct jn_print_options {
    char printer[256];        /* destination name; empty uses the system default */
    int copies;
    char sheet_range[128];    /* "1-3,7"; empty prints every sheet */
    int paper;                /* jn_paper */
    float paper_width_mm;     /* JN_PAPER_CUSTOM only */
    float paper_height_mm;
    int landscape;
    int fit;                  /* jn_fit_mode */
    int scale_percent;        /* JN_FIT_SCALE */
    float margin_left_mm, margin_top_mm, margin_right_mm, margin_bottom_mm;
    int grayscale;
    int duplex;               /* jn_duplex */
    int pages_per_sheet;      /* 1, 2, 4, 6, 9, 16 */
    int page_numbers;
    char header[256];         /* supports {title} {date} {page} {pages} {printer} */
    char footer[256];
    int header_rule;
    char title[256];          /* job name and {title} */
} jn_print_options;

typedef struct jn_printer {
    char name[128];
    char state[96];           /* "idle", "disabled", … */
    char location[256];
    int accepting;
    int is_default;
} jn_printer;

/* Fills `out` with sensible defaults (A4, fit, 10 mm margins, one copy). */
void jn_print_defaults(jn_print_options *out);

/* Lists printer destinations. Returns JN_ERR_NOT_FOUND when no print service is
 * present. */
jn_status jn_printers(jn_lib *lib, jn_printer *out, int cap, int *count);

/* Composes one sheet for the preview. Asynchronous: poll with
 * jn_print_preview_page() until it stops returning JN_PENDING. The bitmap
 * stays valid until the next preview call. */
jn_status jn_print_preview(jn_lib *lib, const jn_id *documents, int count, const jn_print_options *options,
                           int sheet, int dpi, uint64_t *generation);
jn_status jn_print_preview_page(jn_lib *lib, uint64_t generation, jn_bitmap *out);

/* Composes every sheet and sends it to the printer. Progress arrives as
 * JN_EVENT_PRINT_PROGRESS and completion as JN_EVENT_PRINT_DONE. */
jn_status jn_print_start(jn_lib *lib, const jn_id *documents, int count, const jn_print_options *options,
                         uint64_t *generation);

/* Writes the same composition to a PDF file. Blocking; use for Export. */
jn_status jn_print_export(jn_lib *lib, const jn_id *documents, int count, const jn_print_options *options,
                          const char *path);

/* Scan to PDF ---------------------------------------------------------------- */

/* Per-image processing for one page. All rectangles are normalized to the
 * image after `rotation`, with (0,0) at the top left and (1,1) at the bottom
 * right. `region` selects one sub-document inside a multi-page scan; `crop`
 * trims inside that region. A rectangle is unset when all four values are
 * zero, otherwise it must be finite, inside 0..1 with x1 > x0 and y1 > y0.
 * `strength` 0 selects the default (0.6); other finite values are clamped to
 * 0..1. `rotation` must be 0, 90, 180 or 270. Invalid values are rejected. */
typedef struct jn_image_ops {
    int rotation;             /* clockwise: 0, 90, 180 or 270 */
    int autocrop;             /* trim the uniform border */
    int enhance;              /* auto-levels plus contrast */
    int clear_shadow;         /* flatten uneven lighting from phone photos */
    float strength;           /* 0..1 for enhance and clear_shadow */
    float crop_x0, crop_y0, crop_x1, crop_y1;   /* normalized; all zero = no crop */
    float region_x0, region_y0, region_x1, region_y1; /* sub-document; all zero = whole image */
    /* Four page corners clockwise from the top left, normalized in the rotated
     * frame. All zero disables the straighten; otherwise the page is warped
     * onto a rectangle before the region and crop apply. */
    float quad_x0, quad_y0, quad_x1, quad_y1, quad_x2, quad_y2, quad_x3, quad_y3;
    float enhance_strength;   /* 0..1 for enhance alone; 0 follows `strength` */
    float brightness;         /* -1..1 added to every channel; 0 leaves it alone */
    float deskew_degrees;     /* residual rotation after the corners, -15..15 */
    int output_mode;          /* jn_output_mode: final conversion, 0 leaves colour */
    /* Tone and detail tools; each is neutral at 0 (gamma at 1). */
    float contrast;           /* -1..1 around mid-grey */
    float gamma;              /* 0.2..5, 1 leaves it alone */
    float sharpen;            /* 0..1 unsharp for text */
    float denoise;            /* 0..1 edge-preserving smoothing */
    float show_through;       /* 0..1 reverse-side ink suppression */
    int auto_white_balance;   /* neutralise a colour cast */
    float white_balance_r, white_balance_g, white_balance_b;  /* -1..1 manual tint */
    int flip_horizontal, flip_vertical;
    /* Redaction boxes, normalized in the output frame (after crop), filled with
     * white last. Up to JN_MAX_REDACTIONS; each needs x1 > x0 and y1 > y0. */
    int redact_count;
    float redact_x0[16], redact_y0[16], redact_x1[16], redact_y1[16];
} jn_image_ops;

typedef enum jn_edit_preset {
    JN_PRESET_NONE = 0,
    JN_PRESET_DOCUMENT,
    JN_PRESET_RECEIPT,
    JN_PRESET_WHITEBOARD,
    JN_PRESET_BOOK,
    JN_PRESET_ID_CARD,
    JN_PRESET_PHOTO
} jn_edit_preset;

/* Replaces the cleaning and tone fields of `ops` with the preset's values and
 * leaves the geometry (rotation, corners, crop, flips, redactions) alone. An
 * unknown preset is treated as JN_PRESET_DOCUMENT. */
void jn_apply_preset(jn_image_ops *ops, int preset);

/* Final conversion, applied after the crop. */
typedef enum jn_output_mode {
    JN_MODE_COLOR = 0,
    JN_MODE_ENHANCED = 1,
    JN_MODE_GRAY = 2,
    JN_MODE_BW = 3,
    JN_MODE_INK_SAVER = 4,
    JN_MODE_MAGIC_COLOR = 5,  /* saturation, S-curve and paper pull: scanner look */
    JN_MODE_LIGHTEN = 6       /* lift shadows only; never darkens a pixel */
} jn_output_mode;

typedef enum jn_page_sizing {
    JN_PAGE_FIT = 0,          /* fixed page size, image scaled to fit the margin box */
    JN_PAGE_IMAGE = 1         /* page takes the image's aspect ratio */
} jn_page_sizing;

typedef struct jn_pdf_options {
    int sizing;               /* jn_page_sizing */
    float page_width_mm;
    float page_height_mm;
    float margin_mm;
} jn_pdf_options;

typedef struct jn_scan_page {
    char path[1024];
    jn_image_ops ops;
} jn_scan_page;

/* Composes the images into a single PDF, imports it, then applies `category_id`
 * (0 = none) and the tags. Equivalent to jn_scan_to_pdf_ex with pdfs_per_page
 * 0; kept so API version 1 call sites keep compiling unchanged. Asynchronous,
 * with the same event contract as jn_scan_to_pdf_ex. */
jn_status jn_scan_to_pdf(jn_lib *lib, const jn_scan_page *pages, int count, const jn_pdf_options *options,
                         const char *title, jn_id category_id, const char *const *tags, int tag_count,
                         uint64_t *generation);

/* Composes the images into a PDF, imports it, then applies `category_id`
 * (0 = none) and the tags. `pdfs_per_page` nonzero writes and imports one
 * document per page instead of a single PDF; it comes after `generation` so
 * old positional calls cannot shift a pointer into an int slot.
 *
 * Asynchronous. `*generation` is set to 0 on entry and receives the request id
 * on success. Every event carries that id:
 *  - JN_EVENT_SCAN_PROGRESS while pages are processed and PDFs written.
 *  - One JN_EVENT_SCAN_DONE per created document, code 0, current 1..N and
 *    total N, with that document's id.
 *  - A terminal JN_EVENT_SCAN_DONE with code 1 (error) or 2 (cancelled) and a
 *    message.
 *  - A single code 3 event with document_id 0 when every page duplicates an
 *    existing document; nothing new was created.
 *
 * Limits: count 1..4096, tag_count 0..256, title at most 4095 bytes and each
 * tag at most 1023 bytes, excluding the NUL. Every page path must be
 * NUL-terminated inside jn_scan_page.path. Invalid operations (rotation not
 * 0/90/180/270, non-finite strength, a partially set or out-of-range
 * region/crop rectangle) are rejected with JN_ERR_INVALID before any work is
 * queued. */
jn_status jn_scan_to_pdf_ex(jn_lib *lib, const jn_scan_page *pages, int count, const jn_pdf_options *options,
                            const char *title, jn_id category_id, const char *const *tags, int tag_count,
                            uint64_t *generation, int pdfs_per_page);

/* Auto page ----------------------------------------------------------------
 * Finds the paper outline and the residual text angle in one image. BLOCKING
 * (it decodes the image and scans a downscaled copy on the calling thread);
 * use jn_auto_page_async from the UI. Fills `out` and returns JN_OK even when
 * no page is found: `found` is then 0, `needs_review` is 1 and `corners` stays
 * at the full frame, so a caller can always apply the result safely. */
typedef struct jn_page_quad {
    float corners[8];      /* clockwise from the top left, normalized */
    float confidence;      /* 0..1 */
    float deskew_degrees;  /* rotation that straightens the text */
    int found;             /* 1 when confidence passed the threshold */
    int needs_review;      /* 1 when the page is doubtful: leave geometry alone */
    int filled_frame;      /* 1 when the page already fills the frame */
    char source[32];       /* which detector produced it */
} jn_page_quad;

jn_status jn_auto_page(jn_lib *lib, const char *path, jn_page_quad *out);

/* Finds the separate documents inside one image (several receipts on a flatbed,
 * two sheets photographed together). BLOCKING: it decodes the full image,
 * rotates it and scans it on the calling thread. Rects are normalized to the
 * rotated frame, in reading order, in the same coordinate space as
 * jn_image_ops.region_*; pass one back as a page region to keep that piece.
 * The result is always at least one region (the whole image when nothing is
 * found). `*count` is set to 0 on entry and receives min(regions, cap); extra
 * regions are silently truncated, so pass a generous cap. `sensitivity` must
 * be finite; finite values are clamped to 0..1. An invalid rotation is
 * rejected with JN_ERR_INVALID. */
jn_status jn_detect_regions(jn_lib *lib, const jn_scan_page *page, float sensitivity,
                            jn_rect *out, int cap, int *count);

/* Preview -------------------------------------------------------------------
 * jn_edit_preview queues the same work jn_scan_preview does on the job pool and
 * returns immediately with a generation. Poll jn_edit_preview_poll with that
 * generation until it stops returning JN_PENDING; only the newest request for a
 * source is kept, so a slider drag can start one per frame without a backlog.
 * The bitmap is owned by the library until the next preview call. */
jn_status jn_edit_preview(jn_lib *lib, const jn_scan_page *page, int max_side, uint64_t *generation);
jn_status jn_edit_preview_poll(jn_lib *lib, uint64_t generation, jn_bitmap *out);

/* Processes one page and returns it scaled to fit `max_side` pixels, for the
 * wizard previews. Blocking. Invalid operations are rejected before the image
 * is loaded. The bitmap stays valid until the next call. */
jn_status jn_scan_preview(jn_lib *lib, const jn_scan_page *page, int max_side, jn_bitmap *out);

/* Applies jn_image_ops to a stored image and imports the result as a new PNG
 * document titled "<title> (edited)", keeping the original's category and
 * tags. Asynchronous; one JN_EVENT_INGEST_DONE carries the new document id.
 * code 0 saved, 3 the edited pixels duplicate an existing document, 1 failed,
 * 2 cancelled. Rejects a non-image document (JN_ERR_UNSUPPORTED) and invalid
 * operations (JN_ERR_INVALID) before any work is queued. */
jn_status jn_save_image_edit(jn_lib *lib, jn_id id, const jn_image_ops *ops, uint64_t *generation);

/* Replace-in-place editing ---------------------------------------------------
 * A document keeps an immutable ORIGINAL and optionally one EDIT: a recipe
 * (opaque JSON here) plus a rendered PNG under derived/<id>/<revision>. The
 * current version is the edit render when present, else the original, and the
 * viewer, thumbnails, print, export and the PDF creator all read it. Applying
 * an edit never creates a document, never changes the original hash, and never
 * stacks on the previous render: every apply starts from the original. */

/* Copies the current recipe JSON into `json` and the revision into `*revision`.
 * Both may be null. `json` is NUL-terminated and truncated to `cap`. A document
 * with no edit yields an empty string and revision 0. */
jn_status jn_get_edit(jn_lib *lib, jn_id id, char *json, int cap, int *revision);

/* Replaces the current edit with `recipe_json`. Asynchronous; one
 * JN_EVENT_EDIT_DONE with the request generation: code 0 applied, 1 failed
 * (the previous state is kept and the message says why), 2 cancelled,
 * 3 identical to the current render (nothing written). Rejects malformed JSON
 * (JN_ERR_INVALID), a missing document (JN_ERR_NOT_FOUND) and a non-image
 * (JN_ERR_UNSUPPORTED) before any work is queued. */
jn_status jn_apply_edit(jn_lib *lib, jn_id id, const char *recipe_json, uint64_t *generation);

/* Same as jn_apply_edit with the legacy operations, converted to a recipe. */
jn_status jn_apply_image_ops(jn_lib *lib, jn_id id, const jn_image_ops *ops, uint64_t *generation);

/* Drops the edit so the original is current again. Asynchronous; one
 * JN_EVENT_EDIT_DONE: 0 reverted, 1 failed, 2 cancelled, 3 the original was
 * already current. */
jn_status jn_revert_edit(jn_lib *lib, jn_id id, uint64_t *generation);

/* Absolute path of the current version (the edit render or the original).
 * `out` receives a NUL-terminated path truncated to `cap`. */
jn_status jn_current_path(jn_lib *lib, jn_id id, char *out, int cap);

/* Copies the untouched ORIGINAL of one document to `path`, overwriting it.
 * Blocking; the caller owns `path`. */
jn_status jn_export_original(jn_lib *lib, jn_id id, const char *path);

/* Lifecycle ----------------------------------------------------------------- */
jn_status jn_open(const char *root, jn_lib **out);
void jn_close(jn_lib *lib);
const char *jn_version(void);
const char *jn_last_error(jn_lib *lib);
int jn_pending_jobs(jn_lib *lib);
uint64_t jn_free_disk_bytes(jn_lib *lib);

typedef struct jn_config {
    int move_on_import;
    int thumbnail_size;
    int cache_mb;
    int trash_days;
    int max_file_mb;
    int workers;
    /* Folder for originals; empty keeps them under the library root. */
    char files_dir[1024];
} jn_config;

jn_status jn_get_config(jn_lib *lib, jn_config *out);
jn_status jn_save_config(jn_lib *lib, const jn_config *config);

/* Library location --------------------------------------------------------- */
/* Absolute path of the folder that holds library.db and config.json. */
const char *jn_library_root(jn_lib *lib);
/* Absolute folder that holds files/, trash/ and thumbs/ for originals. */
const char *jn_files_root(jn_lib *lib);

/* Switches the open library to `root`, creating it when needed. Open viewer
 * tabs and cached thumbnails belong to the old library; close them first.
 * Returns the previous root in `previous` when the switch succeeded. */
jn_status jn_switch_library(jn_lib *lib, const char *root);

/* Events -------------------------------------------------------------------- */
jn_status jn_poll_events(jn_lib *lib, jn_event *events, int cap, int *count);

/* Import -------------------------------------------------------------------- */
jn_status jn_import_paths(jn_lib *lib, const char *const *paths, int count, int move_mode,
                          uint64_t *batch_out);
void jn_cancel_batch(jn_lib *lib, uint64_t batch);

/* Search (asynchronous; poll the page for the newest generation) ------------ */
jn_status jn_search(jn_lib *lib, const char *query, int offset, int limit, uint64_t *generation);
jn_status jn_search_ex(jn_lib *lib, const char *query, int offset, int limit, jn_id category_id,
                       jn_id tag_id, const char *sort, uint64_t *generation);
/* Multi-select facets. `category_ids` and `tag_ids` each match a document that
 * carries any one of their ids; the two facets are ANDed. A null array or a
 * zero count leaves that facet unset. */
#define JN_MAX_SEARCH_FILTER_IDS 4096
typedef struct jn_search_filter {
    const jn_id *category_ids;
    int category_count;
    const jn_id *tag_ids;
    int tag_count;
} jn_search_filter;
jn_status jn_search_filtered(jn_lib *lib, const char *query, int offset, int limit,
                             const jn_search_filter *filter, const char *sort,
                             uint64_t *generation);
jn_status jn_search_page(jn_lib *lib, uint64_t generation, jn_result_page **out);
int jn_result_count(const jn_result_page *page);
int jn_result_total(const jn_result_page *page);
/* Nonzero when the total stopped at the cap; display it as "10000+". */
int jn_result_total_capped(const jn_result_page *page);
const jn_hit *jn_result_hit(const jn_result_page *page, int index);
void jn_result_free(jn_result_page *page);

/* Documents ----------------------------------------------------------------- */
jn_status jn_get_doc(jn_lib *lib, jn_id id, jn_doc *out);
jn_status jn_update_doc(jn_lib *lib, jn_id id, const jn_doc_patch *patch);
jn_status jn_set_tags(jn_lib *lib, jn_id id, const char *const *names, int count);
jn_status jn_set_category(jn_lib *lib, jn_id id, jn_id category_id);   /* 0 clears */
/* The one category-assignment operation behind every UI surface. Validates
 * the document and category, is idempotent, and returns JN_ERR_NOT_FOUND for
 * a missing document or category. */
jn_status jn_assign_category(jn_lib *lib, jn_id id, jn_id category_id);
jn_status jn_trash_doc(jn_lib *lib, jn_id id);
jn_status jn_restore_doc(jn_lib *lib, jn_id id);
jn_status jn_purge_doc(jn_lib *lib, jn_id id);
jn_status jn_purge_trash(jn_lib *lib);

/* Organization -------------------------------------------------------------- */
jn_status jn_list_categories(jn_lib *lib, jn_category *out, int cap, int *count);
jn_status jn_create_category(jn_lib *lib, const char *name, jn_id parent_id, jn_id *out_id);
jn_status jn_rename_category(jn_lib *lib, jn_id id, const char *name);
jn_status jn_delete_category(jn_lib *lib, jn_id id);
/* What jn_delete_category would move: documents to the parent (or
 * Uncategorized), children one level up. JN_ERR_NOT_FOUND for a missing id. */
jn_status jn_category_delete_impact(jn_lib *lib, jn_id id, jn_category_impact *out);
jn_status jn_list_tags(jn_lib *lib, jn_tag *out, int cap, int *count);
jn_status jn_ensure_tag(jn_lib *lib, const char *name, jn_id *out_id);
jn_status jn_rename_tag(jn_lib *lib, jn_id id, const char *name);
jn_status jn_delete_tag(jn_lib *lib, jn_id id);
/* Stable matching key for a tag: trims, folds Persian/Arabic variants, drops
 * joiners for matching, and leaves the display spelling alone. */
jn_status jn_normalize_tag(const char *name, char *out, int cap);

/* Locale and presentation --------------------------------------------------- */
/* Locale tags: "en", "fa". Calendar tags: "gregorian", "jalali". */
const char *jn_locale(jn_lib *lib);
int jn_locale_rtl(jn_lib *lib);
jn_status jn_set_locale(jn_lib *lib, const char *tag);
const char *jn_calendar(jn_lib *lib);
jn_status jn_set_calendar(jn_lib *lib, const char *tag);
/* Localized date from an ISO date or timestamp; long_form uses month names. */
jn_status jn_format_date(jn_lib *lib, const char *iso, int long_form, char *out, int cap);
/* Localized date and time in the machine's current UTC offset. */
jn_status jn_format_timestamp(jn_lib *lib, const char *iso_utc, char *out, int cap);
jn_status jn_format_number(jn_lib *lib, int64_t value, char *out, int cap);
/* Localizes a preset decimal string such as "1.5" for measures that keep an
 * untranslated unit (file sizes). */
jn_status jn_format_decimal(jn_lib *lib, const char *preset, char *out, int cap);
jn_status jn_format_currency(jn_lib *lib, double amount, const char *unit, char *out, int cap);
jn_status jn_list_audit(jn_lib *lib, jn_audit_entry *out, int cap, int *count);

/* Classification ------------------------------------------------------------ */
jn_status jn_list_rules(jn_lib *lib, jn_rule *out, int cap, int *count);
jn_status jn_save_rule(jn_lib *lib, const jn_rule *rule, jn_id *out_id);
jn_status jn_delete_rule(jn_lib *lib, jn_id id);
jn_status jn_run_rules(jn_lib *lib, int dry_run);
jn_status jn_get_rule_preview(jn_lib *lib, jn_rule_preview *out);

/* Storage and maintenance --------------------------------------------------- */
jn_status jn_refresh_stats(jn_lib *lib);
jn_status jn_get_stats(jn_lib *lib, jn_stats *out);
jn_status jn_start_integrity(jn_lib *lib, int full_hash);
jn_status jn_get_integrity(jn_lib *lib, jn_integrity *out);
jn_status jn_start_backup(jn_lib *lib, const char *destination);
jn_status jn_reindex(jn_lib *lib);
jn_status jn_thumb_path(jn_lib *lib, jn_id id, char *out, int cap);
/* Absolute path of the stored original, for tools that re-read the file. */
jn_status jn_doc_path(jn_lib *lib, jn_id id, char *out, int cap);

/* Viewer -------------------------------------------------------------------- */
jn_status jn_view_open(jn_lib *lib, jn_id id, jn_view **out);
/* Opens the untouched original even when the document has an applied edit. */
jn_status jn_view_open_original(jn_lib *lib, jn_id id, jn_view **out);
void jn_view_close(jn_view *view);
jn_status jn_view_info(jn_view *view, int *pages, int *ready, int *failed, char *error, int cap);
jn_status jn_view_get_page(jn_view *view, int page, float scale, jn_bitmap *out);
jn_status jn_view_page_size(jn_view *view, int page, float *width, float *height);
uint64_t jn_view_find_text(jn_view *view, int page, const char *needle);
int jn_view_find_hits(jn_view *view, jn_rect *out, int cap);   /* -1 while searching */
void jn_view_page_text(jn_view *view, int page, char *out, int cap);
/* Queues page-text extraction on a worker and returns its generation, or 0
 * when the view cannot serve the request. Completion arrives as
 * JN_EVENT_COPY_TEXT_DONE carrying the same generation; read the text with
 * jn_view_take_page_text(), which returns JN_PENDING until then. The older
 * jn_view_page_text stays available for callers that can block. */
uint64_t jn_view_request_page_text(jn_view *view, int page);
jn_status jn_view_take_page_text(jn_view *view, uint64_t generation, char *out, int cap);

#ifdef __cplusplus
}
#endif

#endif /* JOCASTA_API_H */
