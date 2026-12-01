#pragma once

#include <filesystem>
#include <string>

#include "common.h"
#include "render/engine.h"

namespace jocasta {

struct ExtractedText {
    std::string body;
    bool has_text_layer = false;
    int page_count = 0;
};

// PDF text through MuPDF, plain text files read directly, images empty.
Result<ExtractedText> extract_text(std::string_view mime, const std::filesystem::path& path,
                                  const RenderLimits& limits = {});

}  // namespace jocasta
