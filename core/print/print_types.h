// Print composition types shared by layout, composer, the backends and the C
// facade. Everything here is plain data: no MuPDF, no print API, no UI.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace jocasta {

enum class PaperKind : int {
    a4 = 0,
    a3,
    a5,
    letter,
    legal,
    custom,
};

struct PaperSize {
    PaperKind kind = PaperKind::a4;
    float width_mm = 210.0f;    // portrait width
    float height_mm = 297.0f;   // portrait height
};

// The table the dialog shows. Custom sizes come from width_mm/height_mm.
PaperSize paper_from_kind(PaperKind kind);
const char* paper_name(PaperKind kind);
const char* paper_media_name(const PaperSize& paper);   // "A4", "Letter", "210x297mm"
int paper_kind_count();

enum class FitMode : int {
    fit = 0,       // scale each page down to its cell, never up
    fill,          // scale to cover the cell, cropping the overflow
    actual,        // 100%, clipped to the cell
    custom,        // scale_percent
};

enum class DuplexMode : int {
    simplex = 0,
    long_edge,
    short_edge,
};

struct Margins {
    float left_mm = 10.0f;
    float top_mm = 10.0f;
    float right_mm = 10.0f;
    float bottom_mm = 10.0f;
};

struct PrintOptions {
    std::string printer;             // destination name; empty = system default
    int copies = 1;
    std::string sheet_range;         // "1-3,7"; empty = all sheets
    PaperSize paper;
    bool landscape = false;
    FitMode fit = FitMode::fit;
    int scale_percent = 100;         // used by FitMode::custom
    Margins margins;
    bool grayscale = false;
    DuplexMode duplex = DuplexMode::simplex;
    int pages_per_sheet = 1;         // 1, 2, 4, 6, 9, 16
    bool page_numbers = false;
    std::string header;              // may contain {title} {date} {page} {pages}
    std::string footer;
    bool header_rule = true;
    std::string title;               // job name and the {title} expansion
};

struct PlacedPage {
    int document_index = 0;          // index into the composed document list
    int page = 0;                    // zero-based source page
    float x_mm = 0.0f;               // top-left inside the sheet, before rotation
    float y_mm = 0.0f;
    float width_mm = 0.0f;           // drawn size on the sheet
    float height_mm = 0.0f;
    float rotation = 0.0f;           // degrees, clockwise
};

struct SheetPlan {
    PaperSize paper;                 // already swapped for landscape
    float width_mm = 0.0f;
    float height_mm = 0.0f;
    int columns = 1;
    int rows = 1;
    std::vector<PlacedPage> pages;   // one per source page on this sheet
};

struct PrinterInfo {
    std::string name;
    std::string info;                // model / description
    std::string location;
    bool accepting = true;           // not disabled
    bool default_printer = false;
    std::string state_text;          // "idle", "disabled since …", "processing"
};

}  // namespace jocasta
