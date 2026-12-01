#include "ingest/text_extract.h"

#include <algorithm>
#include <fstream>

#include "ingest/mime_sniff.h"
#include "render/pdf_engine.h"

namespace jocasta {

Result<ExtractedText> extract_text(std::string_view mime, const std::filesystem::path& path,
                                   const RenderLimits& limits) {
    ExtractedText out;
    if (mime_is_pdf(mime)) {
        PdfEngine engine;
        engine.set_limits(limits);
        if (auto st = engine.open(path); !st) return st;
        out.page_count = engine.pageCount();
        out.body = engine.documentText();
        out.has_text_layer = !out.body.empty();
        return out;
    }
    if (mime_is_text(mime)) {
        std::error_code ec;
        uint64_t size = std::filesystem::file_size(path, ec);
        if (ec) return Status::error(Error::io, "cannot stat text file");
        if (size > 32ull * 1024 * 1024) {
            size = 32ull * 1024 * 1024;
        }
        std::ifstream in(path, std::ios::binary);
        if (!in) return Status::error(Error::io, "cannot read text file");
        out.body.resize(static_cast<size_t>(size));
        in.read(out.body.data(), static_cast<std::streamsize>(out.body.size()));
        out.body.resize(static_cast<size_t>(in.gcount()));
        out.body.erase(std::remove(out.body.begin(), out.body.end(), '\0'), out.body.end());
        out.has_text_layer = true;
        return out;
    }
    return out;
}

}  // namespace jocasta
