// Composition: turn a sheet plan into pixels (preview) or a PDF (print/export).
//
// Both paths use the same SheetPlan, so what the dialog shows is what prints.
// MuPDF renders source pages into the sheet; chrome text uses Base14 Helvetica,
// which needs no font embedding.
#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "common.h"
#include "print/layout.h"
#include "print/print_types.h"
#include "render/engine.h"

namespace jocasta {

// A source document opened once for the whole job.
struct PrintSource {
    int document_index = 0;
    std::string title;
    std::filesystem::path path;
};

struct ComposeInput {
    std::vector<PrintSource> sources;
    PrintOptions options;
};

// Opens every source, reads its page count and page sizes, and returns the flat
// ordered page list that the sheet plan slices.
Result<std::vector<SourcePage>> collect_pages(const ComposeInput& input);

// Renders one composed sheet at `dpi`. A sheet is A4 at 96 dpi ≈ 794×1123.
Result<Bitmap> render_sheet(const ComposeInput& input, const std::vector<SourcePage>& pages, int sheet_index,
                            int dpi);

// Writes the whole job as a multi-page PDF with the same composition.
Status write_pdf(const ComposeInput& input, const std::vector<SourcePage>& pages,
                 const std::filesystem::path& out_path);

// Grey conversion used by grayscale printing and preview.
void to_grayscale(Bitmap& bitmap);

}  // namespace jocasta
