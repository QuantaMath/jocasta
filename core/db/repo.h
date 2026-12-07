// The storage seam. No SQL exists outside core/db; a future PostgresRepo
// implements this same interface for the LAN phase.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common.h"
#include "search/query_parser.h"

namespace jocasta {

struct Document {
    int64_t id = 0;
    std::string sha256;
    std::string title;
    std::string orig_name;
    std::string rel_path;
    std::string mime;
    int64_t size_bytes = 0;
    int page_count = 0;
    int width = 0;
    int height = 0;
    std::optional<int64_t> category_id;
    std::string doc_date;
    std::string added_at;
    std::string modified_at;
    std::string status = "active";
    std::string trashed_at;
    std::string notes;
    std::string extra_json;
    std::vector<std::string> tags;
    // Replace-in-place edit. Revision 0 means the original is current; the
    // derived render then lives under derived/<id>/<revision>.
    int64_t edit_revision = 0;
    std::string edit_recipe;
    std::string edit_sha256;
    std::string edit_mime;
};

struct DocText {
    int64_t document_id = 0;
    std::string body;
    bool has_text_layer = false;
};

struct DocPatch {
    std::optional<std::string> title;
    std::optional<std::string> notes;
    std::optional<std::string> doc_date;
    std::optional<int64_t> category_id;
    bool clear_category = false;
    bool clear_doc_date = false;
};

struct Category {
    int64_t id = 0;
    std::optional<int64_t> parent_id;
    std::string name;
    int sort_order = 0;
    int document_count = 0;
};

// What deleting one category would move, for the confirmation a caller shows
// before it calls delete_category().
struct CategoryImpact {
    int64_t id = 0;
    std::optional<int64_t> parent_id;
    std::string name;
    std::string destination_name;  // empty means Uncategorized
    int document_count = 0;        // every document that will move, any status
    int child_count = 0;           // direct children that will move up
    bool system = false;           // reserved: cannot be renamed or deleted
};

struct Tag {
    int64_t id = 0;
    std::string name;
    std::string normalized_name;
    std::string created_at;
    std::string updated_at;
    int color = 0;
    int document_count = 0;
};

struct Rule {
    int64_t id = 0;
    std::string name;
    int priority = 100;
    std::string match_field;   // filename | text | mime | folder
    std::string match_type;    // contains | regex | ext | equals
    std::string pattern;
    std::optional<int64_t> set_category_id;
    std::optional<int64_t> add_tag_id;
    bool enabled = true;
};

struct JobRecord {
    int64_t id = 0;
    std::string kind;
    std::optional<int64_t> document_id;
    std::string payload;
    std::string state;
    int attempts = 0;
    std::string error;
    std::string created_at;
};

struct AuditEntry {
    int64_t id = 0;
    std::string at;
    std::string action;
    std::optional<int64_t> document_id;
    std::string detail;
};

struct SearchHit {
    int64_t id = 0;
    std::string title;
    std::string mime;
    std::string snippet;
    std::string category_name;
    std::string tags_text;
    std::string added_at;
    std::string doc_date;
    int64_t size_bytes = 0;
    double rank = 0;
};

struct SearchPage {
    std::vector<SearchHit> hits;
    int total = 0;
    bool total_capped = false;   // total stopped at the cap; show "10000+"
    int offset = 0;
    int limit = 50;
    std::string query;
};

// Result totals above this are reported as the cap so a common word does not
// pay a full FTS scan just for a number the UI rounds to "10000+".
inline constexpr int kSearchTotalCap = 10000;

struct ListSpec {
    std::string status = "active";   // active | trashed
    std::optional<int64_t> category_id;
    std::optional<int64_t> tag_id;
    bool inbox_only = false;
    std::string sort = "added";      // added | title | size | date
    bool descending = true;
    int offset = 0;
    int limit = 100;
};

struct FileRecord {
    int64_t id = 0;
    std::string sha256;
    std::string rel_path;
    int64_t size_bytes = 0;
    std::string status;
};

struct TypeCount { std::string name; int64_t count = 0; int64_t bytes = 0; };
struct YearCount { std::string year; int64_t count = 0; int64_t bytes = 0; };

struct LibraryStats {
    int64_t total_documents = 0;
    int64_t total_bytes = 0;
    int64_t trashed_documents = 0;
    int64_t trashed_bytes = 0;
    int64_t duplicates_avoided = 0;   // import attempts rejected as duplicates
    int64_t pending_jobs = 0;
    std::vector<TypeCount> by_type;
    std::vector<TypeCount> by_category;
    std::vector<TypeCount> by_tag;
    std::vector<YearCount> by_year;
};

class IDocumentRepo;

class IDocumentRepo {
public:
    virtual ~IDocumentRepo() = default;

    virtual Status open(const std::filesystem::path& db_path) = 0;
    virtual void close() = 0;
    virtual int schema_version() = 0;

    virtual Result<int64_t> insert_document(const Document& doc, const DocText& text,
                                            const std::vector<std::string>& tags) = 0;
    virtual Result<Document> get_document(int64_t id) = 0;
    virtual Result<DocText> get_text(int64_t id) = 0;
    virtual Result<int64_t> find_by_sha(std::string_view sha256) = 0;
    virtual Status update_document(int64_t id, const DocPatch& patch) = 0;
    virtual Status set_tags(int64_t id, const std::vector<std::string>& names) = 0;
    virtual Status get_tags(int64_t id, std::vector<std::string>& out) = 0;
    virtual Status set_text(int64_t id, std::string_view body, bool has_text_layer) = 0;
    virtual Status set_page_count(int64_t id, int pages) = 0;
    virtual Status set_dimensions(int64_t id, int width, int height) = 0;
    virtual Status set_extra_json(int64_t id, std::string_view json) = 0;
    virtual Status set_edit(int64_t id, int64_t revision, std::string_view recipe, std::string_view sha256,
                            std::string_view mime) = 0;
    virtual Status clear_edit(int64_t id) = 0;
    virtual Status set_status(int64_t id, std::string_view status) = 0;
    virtual Status delete_document(int64_t id) = 0;
    virtual Status increment_duplicates_avoided() = 0;

    virtual Result<SearchPage> search(const ParsedQuery& query, int offset, int limit) = 0;
    virtual Result<SearchPage> list(const ListSpec& spec) = 0;
    virtual Result<SearchPage> name_fragment(std::string_view fragment, int limit) = 0;
    // Filtered, paged trigram lookup used to extend a simple-token search.
    virtual Result<SearchPage> name_fragment(const ParsedQuery& query, int offset, int limit) {
        (void)offset;
        return name_fragment(query.name_fragment, limit);
    }

    virtual Result<std::vector<Category>> categories() = 0;
    virtual Result<CategoryImpact> category_impact(int64_t id) = 0;
    virtual Result<int64_t> create_category(std::string_view name, std::optional<int64_t> parent) = 0;
    virtual Status rename_category(int64_t id, std::string_view name) = 0;
    virtual Status delete_category(int64_t id) = 0;
    virtual Status set_category(int64_t document_id, std::optional<int64_t> category_id) = 0;

    virtual Result<std::vector<Tag>> tags() = 0;
    virtual Result<int64_t> ensure_tag(std::string_view name) = 0;
    virtual Status rename_tag(int64_t id, std::string_view name) = 0;
    virtual Status delete_tag(int64_t id) = 0;

    virtual Result<std::vector<Rule>> rules() = 0;
    virtual Result<int64_t> save_rule(const Rule& rule) = 0;
    virtual Status delete_rule(int64_t id) = 0;
    virtual Status apply_classification(int64_t document_id, std::optional<int64_t> category_id,
                                        const std::vector<int64_t>& add_tag_ids) = 0;

    virtual Result<int64_t> enqueue_job(std::string_view kind, std::optional<int64_t> document_id,
                                        std::string_view payload) = 0;
    virtual Result<std::vector<JobRecord>> pending_jobs(int limit) = 0;
    virtual Status finish_job(int64_t id) = 0;
    virtual Status fail_job(int64_t id, std::string_view error) = 0;
    virtual Status requeue_running_jobs() = 0;

    virtual Status audit(std::string_view action, std::optional<int64_t> document_id, std::string_view detail) = 0;
    virtual Result<std::vector<AuditEntry>> audit_entries(int limit) = 0;

    virtual Result<LibraryStats> stats() = 0;
    virtual Result<std::vector<FileRecord>> document_files() = 0;
    virtual Status set_file_size(int64_t id, int64_t size) = 0;
    virtual Status rebuild_search_index() = 0;
    virtual Status backup_to(const std::filesystem::path& path) = 0;
    virtual Status checkpoint() = 0;

};

std::unique_ptr<IDocumentRepo> make_sqlite_repo();

}  // namespace jocasta
