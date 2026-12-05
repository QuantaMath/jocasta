#include "print/layout.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>

#include "common.h"

namespace jocasta {
namespace {

struct PaperRow {
    PaperKind kind;
    const char* name;
    const char* media;
    float width;
    float height;
};

constexpr PaperRow kPapers[] = {
    {PaperKind::a4, "A4", "A4", 210.0f, 297.0f},
    {PaperKind::a3, "A3", "A3", 297.0f, 420.0f},
    {PaperKind::a5, "A5", "A5", 148.0f, 210.0f},
    {PaperKind::letter, "Letter", "Letter", 215.9f, 279.4f},
    {PaperKind::legal, "Legal", "Legal", 215.9f, 355.6f},
};

std::string replace_all(std::string text, const std::string& needle, const std::string& value) {
    if (needle.empty()) return text;
    size_t at = 0;
    while ((at = text.find(needle, at)) != std::string::npos) {
        text.replace(at, needle.size(), value);
        at += value.size();
    }
    return text;
}

int logical_sheet_count(const PrintOptions& options, int page_count) {
    int columns = 1, rows = 1;
    nup_grid(options.pages_per_sheet, &columns, &rows);
    const int per_sheet = columns * rows;
    if (page_count <= 0 || per_sheet < 1) return 0;
    return (page_count + per_sheet - 1) / per_sheet;
}

// Zero-based output sheets in the order they are composed. An empty range
// keeps every sheet; a malformed one behaves as if the range were empty. A
// range whose entries are all outside the job selects no sheets.
std::vector<int> selected_sheets(const PrintOptions& options, int total) {
    std::vector<int> selected;
    if (total <= 0) return selected;
    if (options.sheet_range.empty() ||
        !parse_sheet_range(options.sheet_range, total, selected)) {
        selected.resize(static_cast<size_t>(total));
        for (int i = 0; i < total; i++) selected[static_cast<size_t>(i)] = i;
    }
    return selected;
}

}  // namespace

PaperSize paper_from_kind(PaperKind kind) {
    for (const auto& row : kPapers) {
        if (row.kind == kind) return PaperSize{row.kind, row.width, row.height};
    }
    return PaperSize{PaperKind::a4, 210.0f, 297.0f};
}

const char* paper_name(PaperKind kind) {
    for (const auto& row : kPapers) {
        if (row.kind == kind) return row.name;
    }
    return "Custom";
}

const char* paper_media_name(const PaperSize& paper) {
    for (const auto& row : kPapers) {
        if (row.kind == paper.kind) return row.media;
    }
    return "Custom";
}

int paper_kind_count() { return static_cast<int>(sizeof kPapers / sizeof kPapers[0]) + 1; }

PageSizeMm sheet_size(const PrintOptions& options) {
    float w = options.paper.width_mm;
    float h = options.paper.height_mm;
    if (w <= 0) w = 210.0f;
    if (h <= 0) h = 297.0f;
    // Keep the table's portrait orientation as the base, then apply landscape.
    if (w > h) std::swap(w, h);
    if (options.landscape) std::swap(w, h);
    return {w, h};
}

void nup_grid(int pages_per_sheet, int* columns, int* rows) {
    int n = pages_per_sheet;
    if (n < 1) n = 1;
    int cols = 1, rws = 1;
    switch (n) {
        case 1: cols = 1; rws = 1; break;
        case 2: cols = 2; rws = 1; break;
        case 4: cols = 2; rws = 2; break;
        case 6: cols = 3; rws = 2; break;
        case 9: cols = 3; rws = 3; break;
        case 16: cols = 4; rws = 4; break;
        default:
            // Closest square that holds the count.
            cols = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(n))));
            rws = (n + cols - 1) / cols;
            break;
    }
    if (columns) *columns = cols;
    if (rows) *rows = rws;
}

int sheet_count_for(const PrintOptions& options, int page_count) {
    const int total = logical_sheet_count(options, page_count);
    return static_cast<int>(selected_sheets(options, total).size());
}

SheetPlan plan_sheet(const PrintOptions& options, const std::vector<SourcePage>& pages, int sheet_index) {
    SheetPlan plan;
    PageSizeMm sheet = sheet_size(options);
    plan.width_mm = sheet.width;
    plan.height_mm = sheet.height;
    plan.paper = options.paper;
    plan.paper.width_mm = sheet.width;
    plan.paper.height_mm = sheet.height;

    int columns = 1, rows = 1;
    nup_grid(options.pages_per_sheet, &columns, &rows);
    plan.columns = columns;
    plan.rows = rows;

    // Chrome reserves a strip above and below the page area.
    bool has_header = options.header_rule || !options.header.empty();
    bool has_footer = options.page_numbers || !options.footer.empty();
    const float chrome_mm = 7.0f;
    float top = options.margins.top_mm + (has_header ? chrome_mm : 0.0f);
    float bottom = options.margins.bottom_mm + (has_footer ? chrome_mm : 0.0f);
    float left = options.margins.left_mm;
    float right = options.margins.right_mm;
    float avail_w = std::max(1.0f, sheet.width - left - right);
    float avail_h = std::max(1.0f, sheet.height - top - bottom);

    const float gap = (columns > 1 || rows > 1) ? 3.0f : 0.0f;
    float cell_w = (avail_w - gap * (columns - 1)) / columns;
    float cell_h = (avail_h - gap * (rows - 1)) / rows;
    if (cell_w <= 0) cell_w = 1.0f;
    if (cell_h <= 0) cell_h = 1.0f;

    const int per_sheet = columns * rows;
    int logical_sheet = sheet_index;
    if (!options.sheet_range.empty()) {
        // `sheet_index` is an ordinal in the selected range; map it back to the
        // source sheet so the range selects and renumbers the composed pages.
        const std::vector<int> selected =
            selected_sheets(options, logical_sheet_count(options, static_cast<int>(pages.size())));
        if (sheet_index < 0 || sheet_index >= static_cast<int>(selected.size())) return plan;
        logical_sheet = selected[static_cast<size_t>(sheet_index)];
    }
    const int first = logical_sheet * per_sheet;
    for (int slot = 0; slot < per_sheet; slot++) {
        int index = first + slot;
        if (index < 0 || index >= static_cast<int>(pages.size())) break;
        const SourcePage& src = pages[index];
        if (src.width_mm <= 0 || src.height_mm <= 0) continue;

        float scale = 1.0f;
        if (options.fit == FitMode::fit) {
            // Fit fills the cell in both directions: a small image is enlarged,
            // a large page is shrunk. 100% actual size is the explicit "actual"
            // mode, so no 1.0 cap here.
            scale = std::min(cell_w / src.width_mm, cell_h / src.height_mm);
        } else if (options.fit == FitMode::fill) {
            scale = std::max(cell_w / src.width_mm, cell_h / src.height_mm);
        } else if (options.fit == FitMode::custom) {
            scale = std::clamp(options.scale_percent, 5, 400) / 100.0f;
        }
        float draw_w = src.width_mm * scale;
        float draw_h = src.height_mm * scale;
        int col = slot % columns;
        int row = slot / columns;
        float cell_x = left + col * (cell_w + gap);
        float cell_y = top + row * (cell_h + gap);
        PlacedPage placed;
        placed.document_index = src.document_index;
        placed.page = src.page;
        placed.x_mm = cell_x + (cell_w - draw_w) / 2.0f;
        placed.y_mm = cell_y + (cell_h - draw_h) / 2.0f;
        placed.width_mm = draw_w;
        placed.height_mm = draw_h;
        plan.pages.push_back(placed);
    }
    return plan;
}

bool parse_sheet_range(const std::string& text, int sheet_count, std::vector<int>& out) {
    out.clear();
    if (text.empty()) {
        for (int i = 0; i < sheet_count; i++) out.push_back(i);
        return true;
    }
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) i++;
        if (i >= text.size()) break;
        if (!std::isdigit(static_cast<unsigned char>(text[i]))) return false;
        int from = 0;
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
            from = from * 10 + (text[i] - '0');
            i++;
        }
        int to = from;
        if (i < text.size() && text[i] == '-') {
            i++;
            if (i >= text.size() || !std::isdigit(static_cast<unsigned char>(text[i]))) return false;
            to = 0;
            while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
                to = to * 10 + (text[i] - '0');
                i++;
            }
        }
        if (from > to) std::swap(from, to);
        for (int n = from; n <= to; n++) {
            if (n >= 1 && n <= sheet_count) out.push_back(n - 1);
        }
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) i++;
        if (i < text.size()) {
            if (text[i] != ',') return false;
            i++;
        }
    }
    return true;
}

std::string expand_chrome_text(const std::string& text, const std::string& title, int page, int pages,
                               const std::string& printer, const std::string& date_iso) {
    std::string out = text;
    // {date} falls back to today when the caller passes nothing.
    std::string date = date_iso.empty() ? now_iso8601().substr(0, 10) : date_iso;
    out = replace_all(out, "{title}", title);
    out = replace_all(out, "{date}", date);
    out = replace_all(out, "{page}", std::to_string(page));
    out = replace_all(out, "{pages}", std::to_string(pages));
    out = replace_all(out, "{printer}", printer);
    return out;
}

}  // namespace jocasta
