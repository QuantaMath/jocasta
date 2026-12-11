// Print dialog: destination, copies, paper, layout, appearance and a live
// preview composed by the core. The preview is the exact sheet that prints.
#include "ui.h"

#include <math.h>

static const char *const kPaperLabels[] = {"A4", "A3", "A5", "Letter", "Legal", "Custom"};
static const char *const kFitLabels[] = {"Fit", "Fill", "100%", "Scale"};
static const char *const kNupLabels[] = {"1", "2", "4", "6", "9", "16"};
static const char *const kDuplexLabels[] = {"Single-sided", "Long edge", "Short edge"};

// Generation of the print job in flight; preview generations live in
// a->print_gen. Events from an older job must not close or retarget this dialog.
static uint64_t s_print_gen;

static void print_release_preview(app *a) {
    if (a->print_tex) {
        // The texture belongs to this frame's context; the caller destroys it.
        if (a->ndoomed < (int)(sizeof a->doomed / sizeof a->doomed[0])) a->doomed[a->ndoomed++] = a->print_tex;
        a->print_tex = 0;
    }
    a->print_tex_w = a->print_tex_h = 0;
}

void dialog_open_print(app *a) { dialog_open_print_doc(a, 0); }

void dialog_open_print_doc(app *a, jn_id focus) {
    jn_print_defaults(&a->print);
    // Prefer the selection; fall back to the document in focus.
    a->nprint_ids = 0;
    for (int i = 0; i < a->nhits; i++) {
        if (a->selected[i]) a->print_ids[a->nprint_ids++] = a->hits[i].id;
    }
    if (a->nprint_ids == 0) {
        jn_id id = focus ? focus : a->preview_id;
        if (id) a->print_ids[a->nprint_ids++] = id;
    }
    if (a->nprint_ids == 0) {
        app_status(a, T("Select a document to print"));
        return;
    }
    if (a->nprint_ids == 1) {
        jn_doc doc;
        if (jn_get_doc(a->lib, a->print_ids[0], &doc).code == JN_OK)
            snprintf(a->print.title, sizeof a->print.title, "%.255s", doc.title);
    } else {
        char count[32];
        snprintf(a->print.title, sizeof a->print.title, T("%s documents"),
                 i18n_number(a->nprint_ids, count, sizeof count));
    }
    snprintf(a->print.header, sizeof a->print.header, "{title}");
    a->print_printer = -1;
    a->print_sheet = 0;
    a->print_sheets = 1;
    a->print_gen = 0;
    s_print_gen = 0;
    a->print_pending = false;
    a->print_sending = false;
    a->print_dirty = true;
    a->printers_loaded = false;
    print_release_preview(a);
    a->dlg_print = true;
}

static void load_printers(app *a) {
    int count = 0;
    if (jn_printers(a->lib, a->printers, 32, &count).code == JN_OK) a->nprinters = count;
    else a->nprinters = 0;
    a->printers_loaded = true;
    a->print_printer = -1;
    for (int i = 0; i < a->nprinters; i++) {
        if (a->printers[i].is_default) a->print_printer = i;
    }
    if (a->print_printer >= 0)
        snprintf(a->print.printer, sizeof a->print.printer, "%s", a->printers[a->print_printer].name);
    else
        a->print.printer[0] = '\0';
}

static void request_preview(app *a) {
    if (a->print_pending || a->nprint_ids == 0) return;
    // A narrower page range or N-up count can leave the current sheet outside
    // the job; show the nearest sheet instead of an out-of-range error.
    if (a->print_sheets > 0 && a->print_sheet >= a->print_sheets) a->print_sheet = a->print_sheets - 1;
    if (a->print_sheet < 0) a->print_sheet = 0;
    a->print_pending = true;
    a->print_dirty = false;
    jn_status st = jn_print_preview(a->lib, a->print_ids, a->nprint_ids, &a->print, a->print_sheet, 110,
                                    &a->print_gen);
    if (st.code != JN_OK && st.code != JN_PENDING) {
        a->print_pending = false;
        app_status(a, st.msg);
    }
}

static void poll_preview(cui_ctx *ui, app *a) {
    if (!a->print_pending) return;
    jn_bitmap bitmap = {0};
    jn_status st = jn_print_preview_page(a->lib, a->print_gen, &bitmap);
    if (st.code == JN_PENDING) {
        // The worker publishes the bitmap only on success. Once the queue is
        // idle the preview can never arrive; stop the spinner and allow a retry.
        // The worker's job_error event carries the actual message.
        if (jn_pending_jobs(a->lib) == 0) {
            // The job was dropped before it produced a bitmap; the old sheet
            // no longer matches the request, so show the retry state.
            a->print_pending = false;
            print_release_preview(a);
        }
        return;
    }
    a->print_pending = false;
    if (st.code != JN_OK) {
        app_status(a, st.msg);
        return;
    }
    print_release_preview(a);
    a->print_tex = cui_image_create(ui, bitmap.width, bitmap.height, bitmap.pixels);
    a->print_tex_w = bitmap.width;
    a->print_tex_h = bitmap.height;
}

void app_print_events(app *a, const jn_event *ev) {
    if (ev->type == JN_EVENT_JOB_ERROR) {
        // jn_print_preview_page() stays PENDING when the preview job fails, so
        // the job's error is the only signal that ends the wait. Match the
        // generation so an older preview cannot stop the current spinner.
        if (a->print_pending && ev->generation == a->print_gen) {
            a->print_pending = false;
            print_release_preview(a);
        }
        return;
    }
    if (ev->type == JN_EVENT_PRINT_PROGRESS) {
        if (strcmp(ev->message, "preview") == 0) {
            if (ev->generation != a->print_gen) return;
            if (ev->total > 0) a->print_sheets = ev->total;
            return;
        }
        if (ev->generation != s_print_gen) return;
        if (ev->total > 0) a->print_sheets = ev->total;
        if (!a->print_sending && ev->current > 0) a->print_sheet = ev->current - 1;
        if (ev->message[0]) app_status(a, ev->message);
        return;
    }
    if (ev->type == JN_EVENT_PRINT_DONE) {
        if (ev->generation != s_print_gen) return;
        s_print_gen = 0;
        a->print_sending = false;
        if (ev->code == 0) {
            // lp prints "request id is NAME-N (1 file(s))"; say what happened.
            app_notify(a, T("Sent to the printer"), CUI_TONE_SUCCESS);
            app_status(a, ev->message[0] ? ev->message : T("Print job sent"));
            a->dlg_print = false;
            print_release_preview(a);
        } else {
            app_notify(a, ev->message[0] ? ev->message : T("Printing failed"), CUI_TONE_DANGER);
            app_status(a, ev->message);
        }
    }
}

static void export_pdf(app *a) {
    char path[1024];
    if (!cui_app_file_dialog(a->window, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE, .title = T("Export print output"), .filter_name = T("PDF"), .filter = "pdf",
            .default_name = "print.pdf"}, path, sizeof path))
        return;
    jn_status st = jn_print_export(a->lib, a->print_ids, a->nprint_ids, &a->print, path);
    if (st.code == JN_OK) {
        char msg[1200];
        snprintf(msg, sizeof msg, T("Exported %s"), path);
        app_notify(a, msg, CUI_TONE_SUCCESS);
    } else {
        app_notify(a, st.msg, CUI_TONE_DANGER);
    }
}

static void submit_print(app *a) {
    uint64_t gen = 0;
    jn_status st = jn_print_start(a->lib, a->print_ids, a->nprint_ids, &a->print, &gen);
    if (st.code != JN_OK) {
        app_notify(a, st.msg, CUI_TONE_DANGER);
        return;
    }
    s_print_gen = gen;
    a->print_sending = true;
    app_status(a, T("Composing the print job…"));
}

/* Preview column ---------------------------------------------------------- */

static void preview_column(cui_ctx *ui, app *a) {
    cui_column(ui, .width = CUI_PCT(46), .gap = 8) {
        cui_row(ui, .gap = 6, .width = CUI_FILL) {
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_LEFT, .size = CUI_SIZE_SM, .disabled = a->print_sheet <= 0)) {
                a->print_sheet--;
                a->print_dirty = true;
            }
            char label[64], current[32], total[32];
            snprintf(label, sizeof label, T("Sheet %s of %s"),
                     i18n_number(a->print_sheet + 1, current, sizeof current),
                     i18n_number(a->print_sheets > 0 ? a->print_sheets : 1, total, sizeof total));
            cui_secondary(ui, label);
            cui_spacer(ui);
            if (cui_icon_button(ui, CUI_ICON_CHEVRON_RIGHT, .size = CUI_SIZE_SM,
                                .disabled = a->print_sheet + 1 >= a->print_sheets)) {
                a->print_sheet++;
                a->print_dirty = true;
            }
        }
        // Paper-shaped frame so the preview reads as a sheet.
        float ratio = 210.0f / 297.0f;   // A4 portrait, width / height
        if (a->print.paper == JN_PAPER_A3) ratio = 297.0f / 420.0f;
        if (a->print.paper == JN_PAPER_A5) ratio = 148.0f / 210.0f;
        if (a->print.paper == JN_PAPER_LETTER) ratio = 215.9f / 279.4f;
        if (a->print.paper == JN_PAPER_LEGAL) ratio = 215.9f / 355.6f;
        if (a->print.paper == JN_PAPER_CUSTOM && a->print.paper_height_mm > 0)
            ratio = a->print.paper_width_mm / a->print.paper_height_mm;
        if (a->print.landscape) ratio = 1.0f / ratio;
        float width = 300.0f;
        float height = width / ratio;
        if (height > 420.0f) {
            height = 420.0f;
            width = height * ratio;
        }
        if (width > 300.0f) {
            width = 300.0f;
            height = width / ratio;
        }
        cui_card_begin(ui, &(cui_card_opts){.width = CUI_PX(width + 16), .height = CUI_PX(height + 16), .pad = 8});
        if (a->print_tex) {
            cui_image(ui, a->print_tex, .width = CUI_PX(width), .height = CUI_PX(height), .radius = 2);
        } else if (a->print_pending) {
            cui_skeleton(ui, CUI_PX(width), height);
        } else {
            cui_muted(ui, "No preview");
        }
        cui_card_end(ui);
        if (!a->print_tex && !a->print_pending &&
            cui_button(ui, "Retry preview###print-retry", .size = CUI_SIZE_SM,
                       .variant = CUI_BUTTON_SECONDARY)) {
            a->print_dirty = true;
            a->print_sheet = 0;
        }
        cui_muted(ui, "The preview is composed from the same sheets that print.");
    }
}

/* Options column ---------------------------------------------------------- */

static void destination_section(cui_ctx *ui, app *a) {
    cui_label(ui, "Destination");
    if (!a->printers_loaded) {
        load_printers(a);
        a->print_dirty = true;
    }
    if (a->nprinters == 0) {
        cui_muted(ui, "No printers found. Export to PDF instead.");
        return;
    }
    for (int i = 0; i < a->nprinters && i < 8; i++) {
        jn_printer *p = &a->printers[i];
        char label[256];
        snprintf(label, sizeof label, "%s###printer-%d", p->name, i);
        bool chosen = a->print_printer == i;
        bool clicked = cui_card_begin(ui, &(cui_card_opts){.width = CUI_FILL, .pad = 6, .selected = chosen,
                                                           .hoverable = true, .id = label});
        cui_row(ui, .gap = 6) {
            if (!p->accepting) cui_badge(ui, "offline", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            else cui_badge(ui, p->state[0] ? p->state : "ready", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
            cui_text(ui, p->name, .size = 13, .nowrap = true);
            if (p->is_default) cui_badge(ui, "default", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        }
        if (p->location[0]) cui_muted(ui, p->location);
        cui_card_end(ui);
        if (clicked) {
            a->print_printer = i;
            snprintf(a->print.printer, sizeof a->print.printer, "%s", p->name);
            a->print_dirty = true;
        }
    }
    if (cui_button(ui, "Refresh printers", .icon = CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM, .variant = CUI_BUTTON_GHOST)) {
        a->printers_loaded = false;
    }
}

static void pages_section(cui_ctx *ui, app *a) {
    cui_label(ui, "Copies and sheets");
    cui_row(ui, .gap = 10, .width = CUI_FILL) {
        double copies = a->print.copies > 0 ? a->print.copies : 1;
        if (cui_number(ui, "p-copies", &copies, 1, 999, .label = T("Copies"), .step = 1, .width = CUI_PX(120))) {
            a->print.copies = (int)copies;
            a->print_dirty = true;
        }
        if (cui_input(ui, "p-range", a->print.sheet_range, sizeof a->print.sheet_range, .label = T("Sheets"),
                      .hint = T("all")) & CUI_CHANGED) {
            a->print_sheet = 0;
            a->print_dirty = true;
        }
    }
    int paper = a->print.paper;
    const char *paper_labels[6] = {T(kPaperLabels[0]), T(kPaperLabels[1]), T(kPaperLabels[2]),
                                   T(kPaperLabels[3]), T(kPaperLabels[4]), T(kPaperLabels[5])};
    if (cui_select(ui, "p-paper", paper_labels, 6, &paper, .label = T("Paper"))) {
        a->print.paper = paper;
        a->print_dirty = true;
    }
    if (a->print.paper == JN_PAPER_CUSTOM) {
        double w = a->print.paper_width_mm, h = a->print.paper_height_mm;
        cui_row(ui, .gap = 10) {
            if (cui_number(ui, "p-pw", &w, 50, 1000, .label = T("Width (mm)"), .step = 1, .width = CUI_PX(140))) {
                a->print.paper_width_mm = (float)w;
                a->print_dirty = true;
            }
            if (cui_number(ui, "p-ph", &h, 50, 1000, .label = T("Height (mm)"), .step = 1, .width = CUI_PX(140))) {
                a->print.paper_height_mm = (float)h;
                a->print_dirty = true;
            }
        }
    }
    bool landscape = a->print.landscape != 0;
    if (cui_switch(ui, T("Landscape"), &landscape)) {
        a->print.landscape = landscape ? 1 : 0;
        a->print_dirty = true;
    }
    int fit = a->print.fit;
    const char *fit_labels[4] = {T(kFitLabels[0]), T(kFitLabels[1]), T(kFitLabels[2]), T(kFitLabels[3])};
    if (cui_segmented(ui, "p-fit", fit_labels, 4, &fit, .full_width = true)) {
        a->print.fit = fit;
        a->print_dirty = true;
    }
    if (a->print.fit == JN_FIT_SCALE) {
        double scale = a->print.scale_percent;
        if (cui_number(ui, "p-scale", &scale, 10, 400, .label = T("Scale (%)"), .step = 5, .width = CUI_PX(140))) {
            a->print.scale_percent = (int)scale;
            a->print_dirty = true;
        }
    }
    int nup = 0;
    for (int i = 0; i < 6; i++) {
        if (atoi(kNupLabels[i]) == a->print.pages_per_sheet) nup = i;
    }
    char nup_buf[6][16];
    const char *nup_labels[6];
    for (int i = 0; i < 6; i++)
        nup_labels[i] = i18n_number(atoi(kNupLabels[i]), nup_buf[i], sizeof nup_buf[i]);
    if (cui_segmented(ui, "p-nup", nup_labels, 6, &nup, .full_width = true)) {
        a->print.pages_per_sheet = atoi(kNupLabels[nup]);
        a->print_sheet = 0;
        a->print_dirty = true;
    }
    cui_muted(ui, "Pages per sheet");
}

static void appearance_section(cui_ctx *ui, app *a) {
    cui_label(ui, "Appearance");
    bool gray = a->print.grayscale != 0;
    if (cui_switch(ui, T("Grayscale"), &gray)) {
        a->print.grayscale = gray ? 1 : 0;
        a->print_dirty = true;
    }
    bool numbers = a->print.page_numbers != 0;
    if (cui_switch(ui, T("Page numbers"), &numbers)) {
        a->print.page_numbers = numbers ? 1 : 0;
        a->print_dirty = true;
    }
    bool rule = a->print.header_rule != 0;
    if (cui_switch(ui, T("Header"), &rule)) {
        a->print.header_rule = rule ? 1 : 0;
        a->print_dirty = true;
    }
    if (cui_input(ui, "p-header", a->print.header, sizeof a->print.header, .label = T("Header text"),
                  .hint = T("{title} {date} {page} {pages}")) & CUI_CHANGED) {
        a->print.header_rule = a->print.header[0] ? 1 : 0;
        a->print_dirty = true;
    }
    if (cui_input(ui, "p-footer", a->print.footer, sizeof a->print.footer, .label = T("Footer text"),
                  .hint = T("optional")) & CUI_CHANGED)
        a->print_dirty = true;

    double margin = a->print.margin_left_mm;
    if (cui_number(ui, "p-margin", &margin, 0, 50, .label = T("Margin (mm)"), .step = 1, .width = CUI_PX(140))) {
        float m = (float)margin;
        a->print.margin_left_mm = a->print.margin_top_mm = a->print.margin_right_mm = a->print.margin_bottom_mm = m;
        a->print_dirty = true;
    }
    int duplex = a->print.duplex;
    const char *duplex_labels[3] = {T(kDuplexLabels[0]), T(kDuplexLabels[1]), T(kDuplexLabels[2])};
    if (cui_segmented(ui, "p-duplex", duplex_labels, 3, &duplex, .full_width = true)) {
        a->print.duplex = duplex;
        a->print_dirty = true;
    }
    cui_muted(ui, "Duplex is passed to the printer driver; the exported PDF is single-sided.");
}

void print_dialog_draw(cui_ctx *ui, app *a) {
    if (!a->dlg_print) {
        print_release_preview(a);
        return;
    }
    poll_preview(ui, a);
    if (a->print_dirty) request_preview(a);

    if (!cui_dialog_begin(ui, T("Print"), &a->dlg_print,
                          &(cui_dialog_opts){.description = T("Compose, preview and send to the printer."),
                                             .width = 860, .resizable = true})) {
        print_release_preview(a);
        return;
    }

    cui_row(ui, .gap = 18, .width = CUI_FILL) {
        preview_column(ui, a);
        cui_column(ui, .gap = 10, .width = CUI_FILL) {
            cui_scroll_begin(ui, &(cui_scroll_opts){.id = "print-options", .height = CUI_PX(470)});
            cui_column(ui, .gap = 10, .width = CUI_FILL) {
                destination_section(ui, a);
                cui_separator(ui);
                pages_section(ui, a);
                cui_separator(ui);
                appearance_section(ui, a);
            }
            cui_scroll_end(ui);
        }
    }

    cui_dialog_footer_begin(ui);
    if (cui_button(ui, "Cancel###print-cancel")) {
        a->dlg_print = false;
        print_release_preview(a);
    }
    if (cui_button(ui, "Export PDF…###print-export", .icon = CUI_ICON_DOWNLOAD)) export_pdf(a);
    if (cui_button(ui, "Print###print-send", .icon = CUI_ICON_PRINTER, .variant = CUI_BUTTON_PRIMARY,
                   .disabled = a->print_sending, .loading = a->print_sending))
        submit_print(a);
    cui_dialog_footer_end(ui);
    cui_dialog_end(ui);

    if (a->print_pending || a->print_sending) cui_request_wakeup(ui, 0.1f);
}
