#include "ingest/text_extract.h"

#include <algorithm>
#include <fstream>

#include "ingest/mime_sniff.h"
#include "render/pdf_engine.h"

namespace jocasta {

Result<ExtractedText> extract_text(std::string_view mime, const std::filesystem::path& path,
                                   const RenderLimits& limits, std::stop_token stop) {
    ExtractedText out;
    if (mime_is_pdf(mime)) {
        PdfEngine engine;
        engine.set_limits(limits);
        if (auto st = engine.open(path); !st) return st;
        out.page_count = engine.pageCount();
        out.body = engine.documentText(stop, &out.incomplete);
        out.has_text_layer = !out.body.empty();
        return out;
    }
    if (mime_is_text(mime)) {
        constexpr uint64_t kMaxText = 32ull * 1024 * 1024;
        std::error_code ec;
        uint64_t size = std::filesystem::file_size(path, ec);
        if (ec) return Status::error(Error::io, "cannot stat text file");
        if (size > kMaxText) {
            size = kMaxText;
            out.incomplete = true;
        }
        std::ifstream in(path, std::ios::binary);
        if (!in) return Status::error(Error::io, "cannot read text file");
        // Read in chunks so a cancelled job does not have to wait for the
        // whole 32 MiB to arrive.
        constexpr size_t kChunk = 256 * 1024;
        std::string chunk(kChunk, '\0');
        out.body.reserve(static_cast<size_t>(size));
        while (out.body.size() < static_cast<size_t>(size)) {
            if (stop.stop_requested()) {
                out.incomplete = true;
                break;
            }
            const size_t want = std::min(kChunk, static_cast<size_t>(size) - out.body.size());
            in.read(chunk.data(), static_cast<std::streamsize>(want));
            const std::streamsize got = in.gcount();
            if (got <= 0) break;
            out.body.append(chunk.data(), static_cast<size_t>(got));
            if (static_cast<size_t>(got) < want) break;
        }
        out.body.erase(std::remove(out.body.begin(), out.body.end(), '\0'), out.body.end());
        // A text file has a text layer by definition, even when a cancel
        // leaves the body empty; the worker discards incomplete results.
        out.has_text_layer = true;
        return out;
    }
    return out;
}

}  // namespace jocasta
