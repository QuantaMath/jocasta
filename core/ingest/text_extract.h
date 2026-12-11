#pragma once

#include <filesystem>
#include <stop_token>
#include <string>

#include "common.h"
#include "render/engine.h"

namespace jocasta {

struct ExtractedText {
    std::string body;
    bool has_text_layer = false;
    // Set when extraction stopped early (cancellation or a size cap) and the
    // body is therefore only a fragment.
    bool incomplete = false;
    int page_count = 0;
};

// PDF text through MuPDF, plain text files read directly, images empty.
// A requested `stop` ends extraction early with the text gathered so far.
Result<ExtractedText> extract_text(std::string_view mime, const std::filesystem::path& path,
                                  const RenderLimits& limits = {}, std::stop_token stop = {});

}  // namespace jocasta
