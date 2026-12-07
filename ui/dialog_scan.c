// Scan to PDF wizard: pick images, clean them up page by page, choose the page
// geometry, then file the finished PDF under a category and tags.
#include "ui.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>

static const char *const kScanSteps[] = {"Images", "Process", "PDF", "Organize"};
static const char *const kScanPageLabels[] = {"A4", "Letter", "Image size"};

static bool scan_add_path(app *a, const char *path);

// The preview is rebuilt only when the active page or its processing changes.
// Without the revision, the cropper re-decoded the full image every frame.
static struct {
    const app *owner;
    int page;
    bool crop;
    bool failed;
    uint64_t ops;
} s_scan_tex_cache;

static uint64_t scan_hash_u32(uint64_t hash, uint32_t value) {
    for (int i = 0; i < 4; i++) {
        hash ^= (value >> (i * 8)) & 0xffu;
        hash *= 1099511628211ull;
    }
    return hash;
}

static uint32_t scan_float_bits(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

static uint64_t scan_ops_hash(const jn_image_ops *ops, bool crop) {
    uint64_t hash = 1469598103934665603ull;
    hash = scan_hash_u32(hash, (uint32_t)ops->rotation);
    hash = scan_hash_u32(hash, ops->autocrop != 0);
    hash = scan_hash_u32(hash, ops->enhance != 0);
    hash = scan_hash_u32(hash, ops->clear_shadow != 0);
    hash = scan_hash_u32(hash, scan_float_bits(ops->strength));
    hash = scan_hash_u32(hash, scan_float_bits(ops->enhance_strength));
    hash = scan_hash_u32(hash, scan_float_bits(ops->brightness));
    hash = scan_hash_u32(hash, scan_float_bits(ops->deskew_degrees));
    hash = scan_hash_u32(hash, (uint32_t)ops->output_mode);
    const float quad[8] = {ops->quad_x0, ops->quad_y0, ops->quad_x1, ops->quad_y1,
                           ops->quad_x2, ops->quad_y2, ops->quad_x3, ops->quad_y3};
    for (int i = 0; i < 8; i++) hash = scan_hash_u32(hash, scan_float_bits(quad[i]));

    hash = scan_hash_u32(hash, scan_float_bits(ops->region_x0));
    hash = scan_hash_u32(hash, scan_float_bits(ops->region_y0));
    hash = scan_hash_u32(hash, scan_float_bits(ops->region_x1));
    hash = scan_hash_u32(hash, scan_float_bits(ops->region_y1));
    // The cropper always works on the page before its crop.
    if (!crop) {
        hash = scan_hash_u32(hash, scan_float_bits(ops->crop_x0));
        hash = scan_hash_u32(hash, scan_float_bits(ops->crop_y0));
        hash = scan_hash_u32(hash, scan_float_bits(ops->crop_x1));
        hash = scan_hash_u32(hash, scan_float_bits(ops->crop_y1));
    }
    return hash;
}

static void scan_release_texture(app *a) {
    if (a->scan_tex) {
        if (a->ndoomed < (int)(sizeof a->doomed / sizeof a->doomed[0])) a->doomed[a->ndoomed++] = a->scan_tex;
        a->scan_tex = 0;
    }
    a->scan_tex_w = a->scan_tex_h = 0;
    a->scan_tex_page = -1;
    memset(&s_scan_tex_cache, 0, sizeof s_scan_tex_cache);
}

void dialog_open_scan(app *a) {
    a->scan_step = 0;
    a->scan_count = 0;
    a->scan_active = 0;
    a->scan_page_size = 0;
    a->scan_margin = 10.0f;
    a->scan_title[0] = '\0';
    a->scan_category = 0;
    a->scan_tags[0] = '\0';
    a->scan_apply_all = true;
    a->scan_pdf_per_page = false;
    a->scan_sensitivity = 0.5f;
    a->scan_auto_page = true;
    a->scan_running = false;
    a->scan_gen = 0;
    a->scan_progress_cur = a->scan_progress_total = 0;
    a->scan_progress_msg[0] = '\0';
    a->scan_crop_mode = false;
    a->scan_crop_rect = (cui_rect){0};
    for (int i = 0; i < JN_MAX_SCAN; i++) {
        a->scan_paths[i][0] = '\0';
        a->scan_names[i][0] = '\0';
        a->scan_ops[i] = (jn_image_ops){.strength = 0.6f};
        a->scan_order[i] = i;
        a->scan_confidence[i] = 0.0f;
        a->scan_review[i] = 0;
    }
    scan_release_texture(a);
    a->dlg_scan = true;
}

void dialog_open_scan_docs(app *a, const jn_id *ids, int count) {
    dialog_open_scan(a);
    int skipped = 0;
    for (int i = 0; i < count && a->scan_count < JN_MAX_SCAN; i++) {
        jn_doc doc;
        if (jn_get_doc(a->lib, ids[i], &doc).code != JN_OK) {
            skipped++;
            continue;
        }
        if (strncmp(doc.mime, "image/", 6) != 0) {
            skipped++;
            continue;
        }
        char path[1024];
        if (jn_doc_path(a->lib, ids[i], path, sizeof path).code != JN_OK) {
            skipped++;
            continue;
        }
        if (!scan_add_path(a, path)) break;
        snprintf(a->scan_names[a->scan_count - 1], sizeof a->scan_names[0], "%.255s", doc.title);
        // Name the PDF after the first image and keep its category and tags.
        if (a->scan_count == 1) {
            snprintf(a->scan_title, sizeof a->scan_title, "%s", doc.title);
            a->scan_category = doc.category_id;
            snprintf(a->scan_tags, sizeof a->scan_tags, "%.511s", doc.tags);
        }
    }
    if (a->scan_count == 0) {
        a->dlg_scan = false;
        app_notify(a, T("Select one or more images first"), CUI_TONE_WARNING);
        return;
    }
    if (skipped) {
        char msg[128], added[32], dropped[32];
        snprintf(msg, sizeof msg, T("Added %s image(s); %s skipped"),
                 i18n_number(a->scan_count, added, sizeof added),
                 i18n_number(skipped, dropped, sizeof dropped));
        app_notify(a, msg, CUI_TONE_NEUTRAL);
    }
}

static void scan_refresh_order(app *a) {
    // scan_order holds page indices; compact it after an add or remove.
    int n = 0;
    for (int i = 0; i < JN_MAX_SCAN && n < a->scan_count; i++) {
        if (a->scan_order[i] >= 0 && a->scan_order[i] < a->scan_count) a->scan_order[n++] = a->scan_order[i];
    }
    for (int i = n; i < JN_MAX_SCAN; i++) a->scan_order[i] = i;
}

static bool scan_add_path(app *a, const char *path) {
    if (a->scan_count >= JN_MAX_SCAN) {
        app_notify(a, T("That is the most pages one PDF can hold"), CUI_TONE_WARNING);
        return false;
    }
    snprintf(a->scan_paths[a->scan_count], sizeof a->scan_paths[0], "%s", path);
    const char *base = strrchr(path, '/');
#ifdef _WIN32
    const char *backslash = strrchr(path, '\\');
    if (backslash && (!base || backslash > base)) base = backslash;
#endif
    snprintf(a->scan_names[a->scan_count], sizeof a->scan_names[0], "%s", base ? base + 1 : path);
    a->scan_ops[a->scan_count] = (jn_image_ops){.strength = 0.6f};
    a->scan_count++;
    scan_refresh_order(a);
    return true;
}

static void scan_add_files(app *a) {
    char path[1024];
    if (!cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
            .kind = CUI_FILE_OPEN, .title = T("Add an image")}, path, sizeof path))
        return;
    if (scan_add_path(a, path)) scan_release_texture(a);
}

static void scan_add_folder(app *a) {
    char path[1024];
    if (!cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
            .kind = CUI_FILE_FOLDER, .title = T("Add every image in a folder")}, path, sizeof path))
        return;
    DIR *dir = opendir(path);
    if (!dir) {
        app_status(a, T("Could not open that folder"));
        return;
    }
    int added = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && a->scan_count < JN_MAX_SCAN) {
        if (entry->d_name[0] == '.') continue;
        const char *dot = strrchr(entry->d_name, '.');
        if (!dot) continue;
        char ext[8];
        snprintf(ext, sizeof ext, "%s", dot + 1);
        for (char *p = ext; *p; p++) *p = (char)tolower((unsigned char)*p);
        if (strcmp(ext, "jpg") && strcmp(ext, "jpeg") && strcmp(ext, "png") && strcmp(ext, "bmp") &&
            strcmp(ext, "tif") && strcmp(ext, "tiff") && strcmp(ext, "webp"))
            continue;
        char full[1400];
#ifdef _WIN32
        snprintf(full, sizeof full, "%s\\%s", path, entry->d_name);
#else
        snprintf(full, sizeof full, "%s/%s", path, entry->d_name);
#endif
        if (scan_add_path(a, full)) added++;
    }
    closedir(dir);
    if (added) {
        scan_release_texture(a);
        char msg[96], count[32];
        snprintf(msg, sizeof msg, T("Added %s image(s)"),
                 i18n_number(added, count, sizeof count));
        app_notify(a, msg, CUI_TONE_SUCCESS);
    } else {
        app_notify(a, T("No images in that folder"), CUI_TONE_WARNING);
    }
}

static jn_scan_page scan_page(const app *a, int index) {
    jn_scan_page page;
    memset(&page, 0, sizeof page);
    snprintf(page.path, sizeof page.path, "%s", a->scan_paths[index]);
    page.ops = a->scan_ops[index];
    return page;
}

// One scan or photo can hold several sheets. Splitting runs the detector on
// the active page and appends each piece as its own page right after it, so
// the piece stays in the wizard and can still be rotated and cropped.
static void scan_split(app *a) {
    if (a->scan_active >= a->scan_count) return;
    if (a->scan_count >= JN_MAX_SCAN) {
        app_notify(a, T("That is the most pages one PDF can hold"), CUI_TONE_WARNING);
        return;
    }
    jn_scan_page page = scan_page(a, a->scan_active);
    // Detection sees the whole page, so the piece framing is cleared first.
    page.ops.region_x0 = page.ops.region_y0 = page.ops.region_x1 = page.ops.region_y1 = 0;
    page.ops.crop_x0 = page.ops.crop_y0 = page.ops.crop_x1 = page.ops.crop_y1 = 0;
    jn_rect regions[JN_MAX_SCAN];
    int count = 0;
    jn_status st = jn_detect_regions(a->lib, &page, a->scan_sensitivity, regions, JN_MAX_SCAN, &count);
    if (st.code != JN_OK) {
        app_status(a, st.msg);
        return;
    }
    if (count < 2) {
        app_notify(a, T("No separate sheets found in this image"), CUI_TONE_WARNING);
        return;
    }
    const int index = a->scan_active;
    const int extra = count - 1;
    if (a->scan_count + extra > JN_MAX_SCAN) {
        app_notify(a, T("Not enough room left for every piece"), CUI_TONE_WARNING);
        return;
    }
    for (int pos = a->scan_count - 1; pos > index; pos--) {
        const int dst = pos + extra;
        snprintf(a->scan_paths[dst], sizeof a->scan_paths[0], "%s", a->scan_paths[pos]);
        snprintf(a->scan_names[dst], sizeof a->scan_names[0], "%s", a->scan_names[pos]);
        a->scan_ops[dst] = a->scan_ops[pos];
    }
    for (int i = 1; i <= extra; i++) {
        const int dst = index + i;
        char piece[32];
        snprintf(a->scan_paths[dst], sizeof a->scan_paths[0], "%s", a->scan_paths[index]);
        snprintf(a->scan_names[dst], sizeof a->scan_names[0], "%.240s (%s)", a->scan_names[index],
                 i18n_number(i + 1, piece, sizeof piece));
        a->scan_ops[dst] = a->scan_ops[index];
    }
    a->scan_count += extra;
    for (int i = 0; i < count; i++) {
        jn_image_ops* ops = &a->scan_ops[index + i];
        ops->region_x0 = regions[i].x;
        ops->region_y0 = regions[i].y;
        ops->region_x1 = regions[i].x + regions[i].width;
        ops->region_y1 = regions[i].y + regions[i].height;
        // A crop drawn on the full page does not map onto each piece.
        ops->crop_x0 = ops->crop_y0 = ops->crop_x1 = ops->crop_y1 = 0;
    }
    a->scan_crop_mode = false;
    a->scan_crop_rect = (cui_rect){0};
    // Rebuild the display order: the pieces take the split page's slot.
    int order[JN_MAX_SCAN];
    int n = 0;
    for (int pos = 0; pos < a->scan_count - extra; pos++) {
        const int idx = a->scan_order[pos];
        if (idx == index) {
            for (int i = 0; i <= extra; i++) order[n++] = index + i;
        } else {
            order[n++] = idx > index ? idx + extra : idx;
        }
    }
    for (int pos = 0; pos < JN_MAX_SCAN; pos++) a->scan_order[pos] = pos < n ? order[pos] : pos;
    scan_release_texture(a);
    char msg[96], count_buf[32];
    snprintf(msg, sizeof msg, T("Split into %s pages"),
             i18n_number(count, count_buf, sizeof count_buf));
    app_notify(a, msg, CUI_TONE_SUCCESS);
}

// Rotates a normalized rect by a clockwise delta so it keeps framing the same
// content after the page turns.
static void scan_rotate_rect(float *x0, float *y0, float *x1, float *y1, int degrees) {
    if (!(*x1 > *x0 && *y1 > *y0)) return;
    const float xa = *x0, ya = *y0, xb = *x1, yb = *y1;
    switch (((degrees % 360) + 360) % 360) {
    case 90:
        *x0 = 1.0f - yb;
        *y0 = xa;
        *x1 = 1.0f - ya;
        *y1 = xb;
        break;
    case 180:
        *x0 = 1.0f - xb;
        *y0 = 1.0f - yb;
        *x1 = 1.0f - xa;
        *y1 = 1.0f - ya;
        break;
    case 270:
        *x0 = ya;
        *y0 = 1.0f - xb;
        *x1 = yb;
        *y1 = 1.0f - xa;
        break;
    }
}

static void scan_rotate(app *a, int degrees) {
    if (a->scan_active >= a->scan_count) return;
    jn_image_ops *ops = &a->scan_ops[a->scan_active];
    scan_rotate_rect(&ops->region_x0, &ops->region_y0, &ops->region_x1, &ops->region_y1, degrees);
    scan_rotate_rect(&ops->crop_x0, &ops->crop_y0, &ops->crop_x1, &ops->crop_y1, degrees);
    ops->rotation = ((ops->rotation + degrees) % 360 + 360) % 360;
    scan_release_texture(a);
}

// Copies the active page's processing onto every page. Regions and crops stay
// page-local because each page can frame a different sheet.
static void scan_apply_to_all(app *a) {
    if (a->scan_active >= a->scan_count) return;
    const jn_image_ops source = a->scan_ops[a->scan_active];
    for (int i = 0; i < a->scan_count; i++) {
        if (i == a->scan_active) continue;
        a->scan_ops[i].rotation = source.rotation;
        a->scan_ops[i].autocrop = source.autocrop;
        a->scan_ops[i].enhance = source.enhance;
        a->scan_ops[i].clear_shadow = source.clear_shadow;
        a->scan_ops[i].strength = source.strength;
        a->scan_ops[i].enhance_strength = source.enhance_strength;
        a->scan_ops[i].output_mode = source.output_mode;
        // Corners are page geometry, so they stay page-local; the deskew and the
        // mode are processing and follow the source page.
        a->scan_ops[i].deskew_degrees = source.deskew_degrees;
    }
}

static void images_step(cui_ctx *ui, app *a) {
    cui_row(ui, .gap = 8, .width = CUI_FILL) {
        if (cui_button(ui, "Add image###scan-add", .icon = CUI_ICON_IMAGE)) scan_add_files(a);
        if (cui_button(ui, "Add folder###scan-add-folder", .icon = CUI_ICON_FOLDER_OPEN)) scan_add_folder(a);
        cui_spacer(ui);
        cui_muted(ui, "Drag rows to reorder the pages");
    }
    if (a->scan_count == 0) {
        cui_empty_state(ui, "No images yet",
                        .description = T("Add photos or scans of the pages you want in the PDF."),
                        .icon = CUI_ICON_IMAGE);
        return;
    }
    cui_scroll_begin(ui, &(cui_scroll_opts){.id = "scan-pages", .height = CUI_PX(360)});
    cui_reorder_begin(ui, "scan-order", a->scan_order, a->scan_count);
    for (int pos = 0; pos < a->scan_count; pos++) {
        int index = a->scan_order[pos];
        if (index < 0 || index >= a->scan_count) continue;
        cui_reorder_item_begin(ui, pos);
        cui_row(ui, .gap = 10, .width = CUI_FILL) {
            char badge[16];
            i18n_number(pos + 1, badge, sizeof badge);
            cui_badge(ui, badge, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            cui_text(ui, a->scan_names[index][0] ? a->scan_names[index] : a->scan_paths[index]);
            cui_spacer(ui);
            if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .tooltip = T("Remove this page"))) {
                for (int i = pos; i < JN_MAX_SCAN - 1; i++) a->scan_order[i] = a->scan_order[i + 1];
                // Drop the page and shift the indices above it down by one.
                for (int i = index; i < a->scan_count - 1; i++) {
                    snprintf(a->scan_paths[i], sizeof a->scan_paths[i], "%s", a->scan_paths[i + 1]);
                    snprintf(a->scan_names[i], sizeof a->scan_names[i], "%s", a->scan_names[i + 1]);
                    a->scan_ops[i] = a->scan_ops[i + 1];
                }
                a->scan_count--;
                for (int i = 0; i < JN_MAX_SCAN; i++)
                    if (a->scan_order[i] > index) a->scan_order[i]--;
                scan_refresh_order(a);
                // Pages above the removed one shift down, so the active index
                // must follow the same page instead of pointing at its neighbour.
                if (index < a->scan_active) a->scan_active--;
                if (a->scan_active >= a->scan_count) a->scan_active = a->scan_count ? a->scan_count - 1 : 0;
                scan_release_texture(a);
            }
        }
        cui_reorder_item_end(ui);
    }
    cui_reorder_end(ui);
    cui_scroll_end(ui);
}

static void page_list(cui_ctx *ui, app *a) {
    cui_column(ui, .gap = 4, .width = CUI_PX(150)) {
        for (int pos = 0; pos < a->scan_count; pos++) {
            int index = a->scan_order[pos];
            if (index < 0 || index >= a->scan_count) continue;
            char label[96], page_num[32], page_text[48];
            snprintf(page_text, sizeof page_text, T("Page %s"),
                     i18n_number(pos + 1, page_num, sizeof page_num));
            snprintf(label, sizeof label, "%s###scan-page-%d", page_text, index);
            if (cui_nav_item(ui, label, .selected = index == a->scan_active,
                             .badge = a->scan_review[index] ? T("Check") : NULL)) {
                if (a->scan_active != index) {
                    a->scan_active = index;
                    scan_release_texture(a);
                }
            }
        }
    }
}

// Rebuilds the preview only when the active page, its processing or the view
// changes. In crop mode the page is shown before its crop, so a dragged
// rectangle maps straight onto the normalized ops fields.
static void scan_ensure_preview(cui_ctx *ui, app *a, bool crop) {
    if (a->scan_active >= a->scan_count) return;
    const uint64_t ops = scan_ops_hash(&a->scan_ops[a->scan_active], crop);
    if (s_scan_tex_cache.owner == a && s_scan_tex_cache.page == a->scan_active &&
        s_scan_tex_cache.crop == crop && s_scan_tex_cache.ops == ops &&
        (a->scan_tex || s_scan_tex_cache.failed))
        return;
    jn_scan_page page = scan_page(a, a->scan_active);
    if (crop) page.ops.crop_x0 = page.ops.crop_y0 = page.ops.crop_x1 = page.ops.crop_y1 = 0;
    jn_bitmap bitmap = {0};
    jn_status st = jn_scan_preview(a->lib, &page, 1200, &bitmap);
    if (st.code != JN_OK) {
        // Remember the failure: retrying the blocking decode every frame while
        // the wizard is open would freeze the UI on an unreadable image.
        scan_release_texture(a);
        s_scan_tex_cache.owner = a;
        s_scan_tex_cache.page = a->scan_active;
        s_scan_tex_cache.crop = crop;
        s_scan_tex_cache.ops = ops;
        s_scan_tex_cache.failed = true;
        app_status(a, st.msg);
        return;
    }
    scan_release_texture(a);
    a->scan_tex = cui_image_create(ui, bitmap.width, bitmap.height, bitmap.pixels);
    a->scan_tex_w = bitmap.width;
    a->scan_tex_h = bitmap.height;
    a->scan_tex_page = a->scan_active;
    s_scan_tex_cache.owner = a;
    s_scan_tex_cache.page = a->scan_active;
    s_scan_tex_cache.crop = crop;
    s_scan_tex_cache.ops = ops;
    s_scan_tex_cache.failed = a->scan_tex == 0;
}

// Detects the paper outline on one page and writes the resolved corners and
// deskew into its ops, so the render never re-detects (the recipe rule). A
// doubtful page keeps the full frame and is flagged for review instead of
// being guessed.
static void scan_auto_page(app *a, int page) {
    if (page < 0 || page >= a->scan_count) return;
    jn_page_quad quad;
    jn_status st = jn_auto_page(a->lib, a->scan_paths[page], &quad);
    jn_image_ops *ops = &a->scan_ops[page];
    if (st.code != JN_OK) {
        a->scan_confidence[page] = 0.0f;
        a->scan_review[page] = 1;
        app_status(a, st.msg);
        return;
    }
    a->scan_confidence[page] = quad.confidence;
    if (quad.found && !quad.needs_review) {
        ops->quad_x0 = quad.corners[0]; ops->quad_y0 = quad.corners[1];
        ops->quad_x1 = quad.corners[2]; ops->quad_y1 = quad.corners[3];
        ops->quad_x2 = quad.corners[4]; ops->quad_y2 = quad.corners[5];
        ops->quad_x3 = quad.corners[6]; ops->quad_y3 = quad.corners[7];
        ops->deskew_degrees = quad.deskew_degrees;
        a->scan_review[page] = 0;
    } else {
        ops->quad_x0 = ops->quad_y0 = ops->quad_x1 = ops->quad_y1 = 0;
        ops->quad_x2 = ops->quad_y2 = ops->quad_x3 = ops->quad_y3 = 0;
        ops->deskew_degrees = 0;
        a->scan_review[page] = 1;
    }
    scan_release_texture(a);
}

static void scan_auto_page_all(app *a) {
    for (int i = 0; i < a->scan_count; i++) scan_auto_page(a, i);
    scan_release_texture(a);
}

static void process_step(cui_ctx *ui, app *a) {
    if (a->scan_count == 0) return;
    if (a->scan_active >= a->scan_count) a->scan_active = 0;
    scan_ensure_preview(ui, a, a->scan_crop_mode);
    cui_row(ui, .gap = 14, .width = CUI_FILL) {
        page_list(ui, a);
        cui_column(ui, .gap = 8, .width = CUI_FILL) {
            if (a->scan_crop_mode && a->scan_tex) {
                jn_image_ops *ops = &a->scan_ops[a->scan_active];
                if ((ops->crop_x1 > ops->crop_x0 && ops->crop_y1 > ops->crop_y0)) {
                    a->scan_crop_rect = (cui_rect){ops->crop_x0 * a->scan_tex_w, ops->crop_y0 * a->scan_tex_h,
                                                   (ops->crop_x1 - ops->crop_x0) * a->scan_tex_w,
                                                   (ops->crop_y1 - ops->crop_y0) * a->scan_tex_h};
                }
                if (cui_cropper_ex(ui, "scan-crop", a->scan_tex, a->scan_tex_w, a->scan_tex_h,
                                   &a->scan_crop_rect, &(cui_cropper_opts){.width = CUI_FILL,
                                                                           .height = CUI_PX(300)})) {
                    ops->crop_x0 = a->scan_crop_rect.x / (float)a->scan_tex_w;
                    ops->crop_y0 = a->scan_crop_rect.y / (float)a->scan_tex_h;
                    ops->crop_x1 = (a->scan_crop_rect.x + a->scan_crop_rect.w) / (float)a->scan_tex_w;
                    ops->crop_y1 = (a->scan_crop_rect.y + a->scan_crop_rect.h) / (float)a->scan_tex_h;
                }
            } else if (a->scan_tex) {
                cui_image(ui, a->scan_tex, .width = CUI_FILL, .height = CUI_PX(300), .radius = 6);
            } else {
                cui_muted(ui, "Preview unavailable for this file.");
            }
            cui_muted(ui, a->scan_crop_mode ? "Drag the handles; the rest of the page is removed."
                                            : "Preview is the processed page as it will sit in the PDF.");
        }
        cui_column(ui, .gap = 8, .width = CUI_PX(260)) {
            cui_label(ui, "Rotation");
            cui_row(ui, .gap = 6) {
                if (cui_button(ui, "Left###scan-rot-l", .icon = CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM))
                    scan_rotate(a, -90);
                if (cui_button(ui, "Right###scan-rot-r", .icon = CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM))
                    scan_rotate(a, 90);
                char deg180[8];
                i18n_number(180, deg180, sizeof deg180);
                char label180[32];
                snprintf(label180, sizeof label180, "%s###scan-rot-180", deg180);
                if (cui_button(ui, label180, .size = CUI_SIZE_SM)) scan_rotate(a, 180);
            }
            jn_image_ops *ops = &a->scan_ops[a->scan_active];
            {
                bool auto_page = a->scan_auto_page;
                if (cui_switch(ui, T("Auto page"), &auto_page)) {
                    a->scan_auto_page = auto_page;
                    if (auto_page) scan_auto_page(a, a->scan_active);
                    else {
                        // Off means the page is used as shot; clear the resolved
                        // geometry so nothing from the earlier run lingers.
                        ops->quad_x0 = ops->quad_y0 = ops->quad_x1 = ops->quad_y1 = 0;
                        ops->quad_x2 = ops->quad_y2 = ops->quad_x3 = ops->quad_y3 = 0;
                        ops->deskew_degrees = 0;
                        a->scan_review[a->scan_active] = 0;
                        scan_release_texture(a);
                    }
                }
                if (a->scan_review[a->scan_active])
                    cui_alert(ui, T("This page needs a check: the outline was unclear."),
                              .tone = CUI_TONE_WARNING, .dismissible = false);
                else if (a->scan_auto_page)
                    cui_muted(ui, "The page was straightened automatically.");
                if (cui_button(ui, "Detect on all pages###scan-auto-all", .icon = CUI_ICON_SPARKLES,
                               .size = CUI_SIZE_SM)) {
                    a->scan_auto_page = true;
                    scan_auto_page_all(a);
                }
            }
            bool autocrop = ops->autocrop != 0;
            if (cui_switch(ui, T("Auto-crop the border"), &autocrop)) {
                ops->autocrop = autocrop;
                scan_release_texture(a);
            }
            bool shadow = ops->clear_shadow != 0;
            if (cui_switch(ui, T("Clear shadows"), &shadow)) {
                ops->clear_shadow = shadow;
                scan_release_texture(a);
            }
            bool enhance = ops->enhance != 0;
            if (cui_switch(ui, T("Enhance contrast"), &enhance)) {
                ops->enhance = enhance;
                scan_release_texture(a);
            }
            float strength = ops->strength;
            // The cached preview keys on this value, so it rebuilds next frame.
            if (cui_slider(ui, T("Shadow strength"), &strength, 0.0f, 1.0f, .step = 0.05f, .show_value = true))
                ops->strength = strength;
            {
                const char *modes[7] = {T("Original"), T("Magic Color"), T("Black & white"),
                                        T("Grayscale"), T("Lighten"), T("Enhanced"), T("Ink saver")};
                const int values[7] = {JN_MODE_COLOR, JN_MODE_MAGIC_COLOR, JN_MODE_BW, JN_MODE_GRAY,
                                       JN_MODE_LIGHTEN, JN_MODE_ENHANCED, JN_MODE_INK_SAVER};
                int picked = 0;
                for (int i = 0; i < 7; i++)
                    if (values[i] == ops->output_mode) picked = i;
                if (cui_select(ui, "scan-mode", modes, 7, &picked, .label = T("Filter"))) {
                    ops->output_mode = values[picked];
                    scan_release_texture(a);
                }
            }
            cui_separator(ui);
            bool crop_mode = a->scan_crop_mode;
            if (cui_button(ui, crop_mode ? "Done cropping###scan-crop-toggle" : "Crop…###scan-crop-toggle",
                           .icon = CUI_ICON_PENCIL, .size = CUI_SIZE_SM,
                           .variant = crop_mode ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY)) {
                a->scan_crop_mode = !a->scan_crop_mode;
                scan_release_texture(a);
            }
            if ((a->scan_ops[a->scan_active].crop_x1 > a->scan_ops[a->scan_active].crop_x0 && a->scan_ops[a->scan_active].crop_y1 > a->scan_ops[a->scan_active].crop_y0)) {
                if (cui_button(ui, "Reset crop###scan-crop-reset", .size = CUI_SIZE_SM)) {
                    a->scan_ops[a->scan_active].crop_x0 = a->scan_ops[a->scan_active].crop_y0 = 0;
                    a->scan_ops[a->scan_active].crop_x1 = a->scan_ops[a->scan_active].crop_y1 = 0;
                    a->scan_crop_rect = (cui_rect){0};
                    scan_release_texture(a);
                }
            }
            if (cui_button(ui, "Apply processing to all pages###scan-all", .icon = CUI_ICON_CHECK_CHECK,
                           .size = CUI_SIZE_SM))
                scan_apply_to_all(a);
            cui_separator(ui);
            cui_label(ui, "Several documents in one image");
            cui_muted(ui, "Cut this page into one page per sheet.");
            // A page that already came from a split is one sheet; nothing to find.
            const jn_image_ops *active_ops = &a->scan_ops[a->scan_active];
            const bool has_region = active_ops->region_x1 > active_ops->region_x0 &&
                                    active_ops->region_y1 > active_ops->region_y0;
            cui_row(ui, .gap = 6) {
                if (cui_button(ui, "Split this scan###scan-split", .icon = CUI_ICON_COPY,
                               .size = CUI_SIZE_SM, .disabled = has_region))
                    scan_split(a);
                if (has_region && cui_button(ui, "Clear split###scan-split-clear", .icon = CUI_ICON_X,
                                             .size = CUI_SIZE_SM)) {
                    a->scan_ops[a->scan_active].region_x0 = a->scan_ops[a->scan_active].region_y0 = 0;
                    a->scan_ops[a->scan_active].region_x1 = a->scan_ops[a->scan_active].region_y1 = 0;
                    scan_release_texture(a);
                }
            }
            cui_slider(ui, T("Edge sensitivity"), &a->scan_sensitivity, 0.0f, 1.0f, .step = 0.05f,
                       .show_value = true, .format = "%.2f");
        }
    }
}

static void pdf_step(cui_ctx *ui, app *a) {
    cui_row(ui, .gap = 14, .width = CUI_FILL) {
        page_list(ui, a);
        cui_column(ui, .gap = 10, .width = CUI_FILL) {
            scan_ensure_preview(ui, a, false);
            if (a->scan_tex)
                cui_image(ui, a->scan_tex, .width = CUI_FILL, .height = CUI_PX(320), .radius = 6);
            else
                cui_muted(ui, "Preview unavailable for this file.");
        }
        cui_column(ui, .gap = 10, .width = CUI_PX(240)) {
            int size = a->scan_page_size;
            const char *size_labels[3] = {T(kScanPageLabels[0]), T(kScanPageLabels[1]), T(kScanPageLabels[2])};
            if (cui_select(ui, "scan-size", size_labels, 3, &size, .label = T("Page size")))
                a->scan_page_size = size;
            if (a->scan_page_size != 2)
                cui_slider(ui, T("Margin (mm)"), &a->scan_margin, 0.0f, 40.0f, .step = 1.0f, .show_value = true);
            cui_muted(ui, a->scan_page_size == 2
                              ? "Every page takes its image's aspect ratio."
                              : "Each image is scaled to fit inside the margins.");
            cui_separator(ui);
            cui_muted(ui, "Images are embedded losslessly; the text stays sharp at any zoom.");
            cui_separator(ui);
            cui_switch(ui, T("One PDF per page"), &a->scan_pdf_per_page);
            cui_muted(ui, a->scan_pdf_per_page
                              ? "Every page becomes its own document in the library."
                              : "All pages become one PDF document.");
        }
    }
}

static void organize_step(cui_ctx *ui, app *a) {
    cui_column(ui, .gap = 10, .width = CUI_FILL) {
        cui_input(ui, "scan-title", a->scan_title, sizeof a->scan_title, .label = T("Title"),
                  .placeholder = T("Scanned document"), .autofocus = true);
        const char *const *items = NULL;
        int count = 0;
        jn_id *ids = NULL;
        categories_options(a, &items, &count, &ids, 1, T("Uncategorized"));
        int cat_index = index_of_id(ids, count, a->scan_category);
        if (cui_select(ui, "scan-cat", items, count, &cat_index, .label = T("Category")))
            a->scan_category = ids[cat_index];
        cui_input(ui, "scan-tags", a->scan_tags, sizeof a->scan_tags, .label = T("Tags"),
                  .hint = T("Separate tags with commas"));
        cui_separator(ui);
        char page_count[32];
        cui_textf(ui, T("%s page(s), %s"), i18n_number(a->scan_count, page_count, sizeof page_count),
                  a->scan_page_size == 0 ? T("A4") : (a->scan_page_size == 1 ? T("Letter") : T("image sized")));
        if (a->scan_progress_total > 0) {
            float value = (float)a->scan_progress_cur / (float)a->scan_progress_total;
            cui_progress(ui, value, .label = a->scan_progress_msg, .show_value = true);
        }
    }
}

void scan_dialog_draw(cui_ctx *ui, app *a) {
    if (!a->dlg_scan) return;
    if (!cui_dialog_begin(ui, T("Create a PDF from images"), &a->dlg_scan,
                          &(cui_dialog_opts){.description = T("Select, clean up and file the pages."),
                                             .width = 920, .resizable = true}))
        return;
    const char *steps[4] = {T(kScanSteps[0]), T(kScanSteps[1]), T(kScanSteps[2]), T(kScanSteps[3])};
    cui_stepper(ui, steps, 4, a->scan_step);
    cui_separator(ui);
    if (a->scan_running) {
        float value = a->scan_progress_total > 0
                          ? (float)a->scan_progress_cur / (float)a->scan_progress_total
                          : 0.0f;
        cui_progress(ui, value, .label = a->scan_progress_msg, .show_value = true);
    } else if (a->scan_step == 0) {
        images_step(ui, a);
    } else if (a->scan_step == 1) {
        process_step(ui, a);
    } else if (a->scan_step == 2) {
        pdf_step(ui, a);
    } else {
        organize_step(ui, a);
    }

    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###scan-cancel")) {
        a->dlg_scan = false;
        scan_release_texture(a);
    }
    if (a->scan_step > 0 && !a->scan_running) {
        if (cui_button(ui, "Back###scan-back", .icon = CUI_ICON_ARROW_LEFT)) {
            a->scan_step--;
            scan_release_texture(a);
        }
    }
    if (a->scan_step < 3) {
        const char *label = a->scan_step == 2 ? "Next: Organize" : "Next";
        if (cui_button(ui, label, .variant = CUI_BUTTON_PRIMARY, .icon = CUI_ICON_ARROW_RIGHT,
                       .disabled = a->scan_count == 0 || a->scan_running)) {
            a->scan_step++;
            scan_release_texture(a);
        }
    } else {
        if (cui_button(ui, "Create PDF###scan-create", .variant = CUI_BUTTON_PRIMARY, .icon = CUI_ICON_SAVE,
                       .loading = a->scan_running, .disabled = a->scan_running || a->scan_count == 0)) {
            a->scan_running = true;
            a->scan_progress_cur = 0;
            a->scan_progress_total = a->scan_count + 1;
            snprintf(a->scan_progress_msg, sizeof a->scan_progress_msg, "%s", T("Preparing"));
            jn_scan_page pages[JN_MAX_SCAN];
            for (int pos = 0; pos < a->scan_count; pos++) pages[pos] = scan_page(a, a->scan_order[pos]);
            jn_pdf_options options = {0};
            options.sizing = a->scan_page_size == 2 ? JN_PAGE_IMAGE : JN_PAGE_FIT;
            options.page_width_mm = a->scan_page_size == 1 ? 215.9f : 210.0f;
            options.page_height_mm = a->scan_page_size == 1 ? 279.4f : 297.0f;
            options.margin_mm = a->scan_margin;
            const char *tags[32];
            int tag_count = 0;
            char tag_buf[512];
            snprintf(tag_buf, sizeof tag_buf, "%s", a->scan_tags);
            for (char *p = strtok(tag_buf, ","); p && tag_count < 32; p = strtok(NULL, ","))
                if (*p) tags[tag_count++] = p;
            jn_status st = jn_scan_to_pdf_ex(a->lib, pages, a->scan_count, &options,
                                             a->scan_title[0] ? a->scan_title : NULL, a->scan_category,
                                             tags, tag_count, &a->scan_gen,
                                             a->scan_pdf_per_page ? 1 : 0);
            if (st.code != JN_OK) {
                a->scan_running = false;
                app_status(a, st.msg);
            }
        }
    }
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);
    if (a->scan_running) cui_request_wakeup(ui, 0.1f);
}

void app_scan_events(app *a, const jn_event *ev) {
    if (ev->generation != a->scan_gen) return;
    if (ev->type == JN_EVENT_SCAN_PROGRESS) {
        a->scan_running = true;
        a->scan_progress_cur = ev->current;
        a->scan_progress_total = ev->total;
        snprintf(a->scan_progress_msg, sizeof a->scan_progress_msg, "%.255s", ev->message);
        return;
    }
    if (ev->type != JN_EVENT_SCAN_DONE) return;
    if (ev->code == 0) {
        if (ev->current < ev->total) {
            // More documents are coming; keep the wizard open and show progress.
            a->scan_running = true;
            a->scan_progress_cur = ev->current;
            a->scan_progress_total = ev->total;
            return;
        }
        a->scan_running = false;
        a->dlg_scan = false;
        scan_release_texture(a);
        app_notify(a, ev->message[0] ? ev->message : T("PDF created"), CUI_TONE_SUCCESS);
        app_refresh_lists(a);
        app_trigger_search(a);
        if (ev->document_id) app_refresh_preview(a, ev->document_id);
        return;
    }
    a->scan_running = false;
    if (ev->code == 3) {
        // Every page was already in the library; no documents were imported.
        a->dlg_scan = false;
        scan_release_texture(a);
        app_notify(a, ev->message[0] ? ev->message : T("Those pages already exist in the library"),
                   CUI_TONE_WARNING);
        app_refresh_lists(a);
        return;
    }
    // Error or cancel: the wizard stays open so the pages can be fixed and
    // retried. Partial batches created documents before the terminal event, so
    // make them visible instead of only reporting the failure.
    if (ev->current > 0) {
        app_refresh_lists(a);
        app_trigger_search(a);
    }
    app_notify(a, ev->message[0] ? ev->message : (ev->code == 2 ? T("Cancelled") : T("Could not create the PDF")),
               ev->code == 2 ? CUI_TONE_NEUTRAL : CUI_TONE_DANGER);
    app_status(a, ev->message);
}
