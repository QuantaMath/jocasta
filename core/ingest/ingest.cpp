#include "ingest/ingest.h"

#include <algorithm>
#include <cctype>
#include <map>

#include "ingest/mime_sniff.h"
#include "rules/rule_engine.h"

namespace jocasta {

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) out += ' ';
                else out.push_back(c);
        }
    }
    return out;
}

std::string title_from_filename(std::string_view filename) {
    std::string stem(filename);
    size_t dot = stem.find_last_of('.');
    if (dot != std::string::npos && dot > 0) stem.resize(dot);
    std::string out;
    bool last_space = true;
    for (char c : stem) {
        if (c == '_' || c == '-' || c == '.') c = ' ';
        if (c == ' ') {
            if (!last_space) out.push_back(' ');
            last_space = true;
        } else {
            out.push_back(c);
            last_space = false;
        }
    }
    out = trim(out);
    if (out.empty()) out = std::string(filename);
    return out;
}

std::string source_folder_of(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::path parent = path.parent_path();
    if (parent.empty()) parent = std::filesystem::current_path(ec);
    return parent.lexically_normal().string();
}

IngestService::IngestService(IDocumentRepo& repo, BlobStore& store) : repo_(repo), store_(store) {}

ImportOutcome IngestService::import_one(const std::filesystem::path& path, const IngestOptions& options,
                                        std::stop_token stop, const IngestProgress& progress) {
    ImportOutcome out;
    std::error_code ec;
    if (stop.stop_requested()) {
        out.kind = ImportOutcome::Kind::cancelled;
        out.error = "cancelled";
        return out;
    }
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        out.kind = ImportOutcome::Kind::skipped;
        out.error = "not a regular file";
        return out;
    }
    uint64_t size = std::filesystem::file_size(path, ec);
    if (ec) {
        out.error = "cannot read file: " + ec.message();
        return out;
    }
    if (size > options.max_bytes) {
        out.error = "file is larger than the import limit";
        return out;
    }

    SniffResult sniff = sniff_file(path);
    if (sniff.extension.empty()) sniff.extension = extension_of_path(path.string());
    out.mime = sniff.mime;
    out.title = title_from_filename(path.filename().string());

    auto staged = store_.stage(path, options.max_bytes, stop, progress);
    if (!staged) {
        out.error = staged.status().message;
        if (staged.status().code == Error::cancelled) out.kind = ImportOutcome::Kind::cancelled;
        return out;
    }
    out.sha256 = staged->sha256;

    if (stop.stop_requested()) {
        store_.discard(*staged);
        out.kind = ImportOutcome::Kind::cancelled;
        out.error = "cancelled";
        return out;
    }

    auto existing = repo_.find_by_sha(staged->sha256);
    if (!existing) {
        store_.discard(*staged);
        out.error = existing.status().message;
        return out;
    }
    if (*existing != 0) {
        store_.discard(*staged);
        out.kind = ImportOutcome::Kind::duplicate;
        out.duplicate_of = *existing;
        repo_.increment_duplicates_avoided();
        return out;
    }

    auto commit = store_.commit(*staged, sniff.extension);
    if (!commit) {
        store_.discard(*staged);
        out.error = commit.status().message;
        return out;
    }

    std::string folder = source_folder_of(path);
    Document doc;
    doc.sha256 = staged->sha256;
    doc.title = out.title;
    doc.orig_name = path.filename().string();
    doc.rel_path = commit->rel_path;
    doc.mime = sniff.mime;
    doc.size_bytes = static_cast<int64_t>(staged->size);
    doc.added_at = now_iso8601();
    doc.modified_at = doc.added_at;
    doc.extra_json = "{\"source_folder\":\"" + json_escape(folder) + "\"}";

    // Classification at import time sees the filename, type and folder. Text
    // rules run again after extraction when the text is available.
    std::vector<std::string> tags;
    std::optional<int64_t> category;
    auto rules = repo_.rules();
    if (rules) {
        RuleInput input;
        input.filename = doc.orig_name;
        input.mime = doc.mime;
        input.extension = sniff.extension;
        input.folder = folder;
        // This pass has no body yet; a text rule would match the empty string
        // and its category could never be replaced after extraction.
        std::vector<Rule> import_rules;
        import_rules.reserve(rules->size());
        for (const Rule& rule : *rules) {
            if (rule.match_field != "text") import_rules.push_back(rule);
        }
        std::vector<std::string> errors;
        RuleDecision decision = RuleEngine{}.evaluate(import_rules, input, &errors);
        // A timed-out pass is partial: leave the import unclassified so the
        // later text pass can decide.
        if (!decision.timed_out) {
            category = decision.category_id;
            if (!decision.tag_ids.empty()) {
                auto all_tags = repo_.tags();
                if (all_tags) {
                    std::map<int64_t, std::string> names;
                    for (const auto& t : *all_tags) names[t.id] = t.name;
                    for (int64_t id : decision.tag_ids)
                        if (auto it = names.find(id); it != names.end()) tags.push_back(it->second);
                }
            }
        }
    }
    doc.category_id = category;

    DocText text;
    text.has_text_layer = false;
    auto inserted = repo_.insert_document(doc, text, tags);
    if (!inserted) {
        // The original stays in files/; the integrity job reports it as an
        // orphan rather than leaving a row that points at nothing.
        out.error = inserted.status().message;
        return out;
    }
    out.document_id = *inserted;
    out.kind = ImportOutcome::Kind::imported;
    repo_.audit("import", out.document_id, doc.title);

    if (options.move) {
        // The source can already be the committed destination (for example a
        // re-import of an orphaned original); deleting it would destroy the
        // only copy.
        std::error_code same_ec;
        std::filesystem::path stored = store_.absolute(commit->rel_path);
        // Never remove the source unless it is provably a different file from
        // the committed copy; an unknown identity is treated as "keep".
        bool same = stored.empty();
        if (!same) {
            same = std::filesystem::equivalent(path, stored, same_ec);
            if (same_ec) same = true;
        }
        if (!same) std::filesystem::remove(path, ec);   // best effort; the library copy is safe
    }
    return out;
}

}  // namespace jocasta
