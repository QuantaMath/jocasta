// Sheet arithmetic for print composition: paper, N-up grids, margins, ranges.
// Pure functions so the dialog preview and the PDF writer agree exactly.
#pragma once

#include <string>
#include <vector>

#include "print/print_types.h"

namespace jocasta {

struct PageSizeMm {
    float width = 0.0f;
    float height = 0.0f;
};

// One source page waiting to be placed: which document, which page, how big.
struct SourcePage {
    int document_index = 0;
    int page = 0;
    float width_mm = 0.0f;
    float height_mm = 0.0f;
};

// Sheet size after applying orientation.
PageSizeMm sheet_size(const PrintOptions& options);

// Columns and rows for a pages-per-sheet value (1,2,4,6,9,16). Other values
// fall back to the closest supported grid.
void nup_grid(int pages_per_sheet, int* columns, int* rows);

// Sheets needed for `page_count` source pages at the configured N-up.
int sheet_count_for(const PrintOptions& options, int page_count);

// Places the pages belonging to `sheet_index` onto one sheet. `pages` is the
// full ordered list; only this sheet's slice is placed.
SheetPlan plan_sheet(const PrintOptions& options, const std::vector<SourcePage>& pages, int sheet_index);

// "1-3,7,9-10" -> zero-based indices. An empty range means every sheet.
// Returns false for malformed input; out-of-range entries are dropped.
bool parse_sheet_range(const std::string& text, int sheet_count, std::vector<int>& out);

// Expands {title} {date} {page} {pages} {printer} in header/footer text.
std::string expand_chrome_text(const std::string& text, const std::string& title, int page, int pages,
                               const std::string& printer, const std::string& date_iso);

}  // namespace jocasta
