// Composition root: repository, content store, jobs, search, viewer sessions.
// The C facade (and later the LAN server) sit on top of this class only.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "app/events.h"
#include "common.h"
#include "db/repo.h"
#include "edit/recipe_store.h"
#include "i18n/locale.h"
#include "imaging/process.h"
#include "imaging/pyramid.h"
#include "ingest/ingest.h"
#include "jobs/job_queue.h"
#include "pdf/build_pdf.h"
#include "print/composer.h"
#include "print/print_types.h"
#include "render/engine.h"
#include "render/page_cache.h"
#include "search/search_service.h"
#include "storage/blob_store.h"
#include "storage/integrity.h"

namespace jocasta {

struct LibraryConfig {
    std::string import_mode = "copy";        // copy | move
    std::string files_dir;                   // originals; empty = <library>/files
    int thumbnail_size = 256;
    int cache_mb = 256;
    int trash_retention_days = 30;
    int max_file_mb = 2048;
    int workers = 0;                          // 0 = cores - 1, at least 2
    int edit_memory_mb = 1536;                // cap for in-flight edit and batch renders
    Locale locale = Locale::english;
    Calendar calendar = Calendar::gregorian;
    RenderLimits limits;
};

struct ViewHandle {
    int64_t document_id = 0;
    /* Unique per open call. Job keys carry it, so closing an old view cannot
       cancel the open of a newer one for the same document (Original toggle). */
    uint64_t serial = 0;
    std::string mime;
    std::filesystem::path path;
    std::unique_ptr<IViewEngine> engine;
    std::atomic<int> pages{0};
    std::atomic<bool> ready{false};
    std::atomic<bool> failed{false};
    std::atomic<bool> closed{false};
    std::string error;              // guarded by state_mu
    std::mutex engine_mu;
    std::mutex state_mu;            // publishes open results to readers

    std::string error_text() {
        std::lock_guard lock(state_mu);
        return error;
    }
    std::mutex text_mu;             // guards the find_* and copy_text_* state
    std::vector<RectF> text_hits;
    std::string find_needle;
    std::atomic<bool> find_done{true};
    uint64_t find_generation = 0;
    std::string copy_text;
    uint64_t copy_text_gen = 0;
    uint64_t copy_text_requested_gen = 0;
    std::string copy_text_error;
};

struct RulePreviewRow {
    int64_t document_id = 0;
    std::string title;
    std::string category;
    std::vector<std::string> tags;
    std::vector<std::string> rules;
};

struct RulePreview {
    std::vector<RulePreviewRow> rows;
    int scanned = 0;
    int matched = 0;
    bool dry_run = true;
    bool done = false;
    std::string error;
};

class Library {
public:
    Library();
    ~Library();

    Status open(const std::filesystem::path& root, LibraryConfig config = {});
    void close();
    bool is_open() const { return open_; }
    const std::filesystem::path& root() const { return root_; }
    // Where originals live: <root>/files unless config files_dir points elsewhere.
    const std::filesystem::path& files_root() const;
    LibraryConfig config() const;
    // Same as config(), named for workers that must not touch config_ directly.
    LibraryConfig config_snapshot() const;
    Status save_config(const LibraryConfig& config);
    // Locale is persisted with the library so every client of the same library
    // follows the same presentation setting.
    LocaleConfig locale_config() const;
    const LocaleService& locale_service() const { return locale_; }
    Status set_locale(Locale locale);
    Status set_calendar(Calendar calendar);

    EventSink& events() { return events_; }
    int pending_jobs() const { return jobs_ ? jobs_->pending() : 0; }

    // Import (Section 9). Returns a batch generation for progress events.
    uint64_t import_paths(const std::vector<std::string>& paths, std::optional<bool> move = std::nullopt);
    void cancel_batch(uint64_t generation);

    // Search: queue and poll. The last result for a generation is cached.
    uint64_t search(std::string raw, int offset, int limit, int64_t category_id = 0, int64_t tag_id = 0,
                    std::string sort = {});
    uint64_t search_filtered(std::string raw, int offset, int limit,
                             std::vector<int64_t> category_ids, std::vector<int64_t> tag_ids,
                             std::string sort = {});
    bool search_result(uint64_t generation, std::shared_ptr<SearchPage>& out);
    std::string last_error() const;

    // Reads (fast, used by the UI outside the frame loop when cached).
    Result<Document> document(int64_t id);
    Result<std::vector<Category>> categories();
    Result<std::vector<Tag>> tags();
    Result<std::vector<Rule>> rules();
    Result<std::vector<AuditEntry>> audit(int limit = 100);

    // Mutations.
    Status update_document(int64_t id, const DocPatch& patch);
    Status set_tags(int64_t id, const std::vector<std::string>& tags);
    // The single category-assignment operation. Validates the document and
    // category, is idempotent, and records the change once. Every UI surface
    // (dialog, context menu, keyboard action, drag) calls this through the
    // facade; no caller writes the category itself.
    Status assign_category(int64_t id, std::optional<int64_t> category_id);
    Status set_category(int64_t id, std::optional<int64_t> category_id);
    Status trash_document(int64_t id);
    Status restore_document(int64_t id);
    Status purge_document(int64_t id);
    Status purge_all_trash();
    Status create_category(std::string_view name, std::optional<int64_t> parent, int64_t* out_id);
    // What delete_category would move, for a confirmation before the call.
    Result<CategoryImpact> category_impact(int64_t id);
    Status rename_category(int64_t id, std::string_view name);
    Status delete_category(int64_t id);
    Status ensure_tag(std::string_view name, int64_t* out_id);
    Status rename_tag(int64_t id, std::string_view name);
    Status delete_tag(int64_t id);
    Status save_rule(const Rule& rule, int64_t* out_id);
    Status delete_rule(int64_t id);

    // Long-running operations, run on workers and reported by events.
    void refresh_stats();
    std::shared_ptr<LibraryStats> stats();
    bool start_integrity(bool full_hash);
    std::shared_ptr<IntegrityReport> integrity();
    void start_backup(const std::filesystem::path& destination);
    void reindex_search();
    void start_rules(bool dry_run, const std::vector<int64_t>& document_ids);
    std::shared_ptr<RulePreview> rules_preview();

    // Viewer sessions. `show_original` opens the untouched file even when the
    // document has an edit, for the viewer's before/after toggle.
    std::shared_ptr<ViewHandle> open_view(int64_t document_id, bool show_original = false);
    void close_view(const std::shared_ptr<ViewHandle>& view);
    std::shared_ptr<const Bitmap> get_page(const std::shared_ptr<ViewHandle>& view, int page, float scale,
                                           bool* pending, bool* failed, std::string* error);
    uint64_t find_text(const std::shared_ptr<ViewHandle>& view, int page, std::string needle);
    bool find_results(const std::shared_ptr<ViewHandle>& view, std::vector<RectF>& hits);
    std::string page_text(const std::shared_ptr<ViewHandle>& view, int page);
    // Queues page-text extraction on a worker; returns 0 when the view cannot
    // serve it. The result is read with take_page_text() after copy_text_done.
    uint64_t request_page_text(const std::shared_ptr<ViewHandle>& view, int page);
    // JN_OK with the text once the job has finished, an error when it failed.
    // While the job is still running `pending` (when given) is set to true.
    Status take_page_text(const std::shared_ptr<ViewHandle>& view, uint64_t generation, std::string& out,
                          bool* pending = nullptr);
    SizeF page_size(const std::shared_ptr<ViewHandle>& view, int page);

    std::filesystem::path thumbnail_path(int64_t document_id);
    std::filesystem::path original_path(int64_t document_id);
    uint64_t free_disk_bytes();

    // Printing (Section 12 extension). The composed PDF is the print payload.
    Result<std::vector<PrinterInfo>> printers();
    // Renders one composed sheet asynchronously; returns a generation to poll
    // with print_preview_result().
    uint64_t print_preview(const std::vector<int64_t>& documents, const PrintOptions& options, int sheet,
                           int dpi);
    bool print_preview_result(uint64_t generation, std::shared_ptr<const Bitmap>& out);
    // Composes every sheet and sends it to the printer. Progress arrives as events.
    uint64_t print_start(const std::vector<int64_t>& documents, const PrintOptions& options);
    // Writes the same composition to `path`; synchronous, used by Export.
    Status print_export(const std::vector<int64_t>& documents, const PrintOptions& options,
                        const std::filesystem::path& path);

    // Scan to PDF: process images, assemble one PDF (or one per page when
    // pdfs_per_page is set), import it into the library and apply a category
    // and tags. Runs on a worker.
    //
    // scan_progress events report total = pages + batches (processing the pages
    // plus writing the batches). Results arrive as scan_done events; an event
    // with current == total is terminal. On success one scan_done per created
    // document is emitted (code 0, current = i + 1, total = created count) and
    // the message is the summary. A failure or a cancellation after some
    // documents were created first emits those documents with
    // total = created count + 1, then one terminal event with document_id 0,
    // current = total = created count and code 1 (failed) or 2 (cancelled). A
    // batch where every page already exists emits one terminal event code 3; a
    // failure before anything was created emits one terminal event code 1.
    struct ScanPage {
        std::filesystem::path path;   // source image on disk
        ImageOps ops;                 // per-page processing
    };
    struct ScanRequest {
        std::vector<ScanPage> pages;
        PdfBuildOptions build;
        // Empty: per-page documents are titled "Page N"; otherwise the document
        // keeps the title derived from the imported temp name.
        std::string title;
        int64_t category_id = 0;      // 0 leaves the imported PDF uncategorized
        std::vector<std::string> tags;
        bool pdfs_per_page = false;   // one PDF (and document) per page
    };
    uint64_t scan_to_pdf(ScanRequest request);

    // Applies `ops` to a stored image and imports the result as a new PNG
    // document, keeping the original's category and tags. Runs on a worker;
    // one ingest_done event carries the new document id (code 3 when the
    // edited pixels duplicate an existing document).
    uint64_t save_image_edit(int64_t document_id, const ImageOps& ops);

    // Replace-in-place edit. The original stays untouched; the render lands in
    // derived/<id>/<revision>.png and every surface reads the current version.
    // One edit_done event reports the result (code 0 ok, 1 failed with the
    // recipe kept, 2 cancelled, 3 no-op).
    uint64_t apply_edit(int64_t document_id, EditRecipe recipe);
    uint64_t revert_edit(int64_t document_id);
    // Current recipe JSON (empty when the original is current) and revision.
    Result<std::string> edit_recipe(int64_t document_id, int64_t* revision = nullptr);
    // Path of the current version: the derived render when present, else the
    // stored original. Empty when the document has no readable file.
    std::filesystem::path current_path(int64_t document_id);
    // Writes the untouched original to `out_path`. Used by Export original.
    Status export_original(int64_t document_id, const std::filesystem::path& out_path);
    // The document whose stored original has these bytes, or 0. Content-based,
    // so a caller can pass a copy of the file it processed.
    int64_t document_for_file(const std::filesystem::path& path);
    // Drops every cached render, thumbnail and open view for one document.
    void invalidate_document(int64_t document_id);

    // Asynchronous preview. The UI starts a request, keeps drawing, and polls
    // for the result; the UI thread never decodes or filters. Only the newest
    // request for a source is kept, so a slider drag cannot queue a backlog.
    // `request_preview` returns the generation to poll, or 0 on bad input.
    uint64_t request_preview(std::string source_key, const std::filesystem::path& path, const ImageOps& ops,
                             int max_side);
    // JN-style poll: 0 when `generation` is the newest result, 1 while pending
    // or superseded, 2 when the request failed. `out` is filled on success and
    // stays valid until the next poll.
    int poll_preview(uint64_t generation, std::shared_ptr<const Bitmap>* out);
    // Decoded source at a pyramid level, loading and caching it on first use.
    // Used by detection so a page is decoded once per session.
    Result<std::shared_ptr<const Bitmap>> pyramid_source(const std::filesystem::path& path, int target_long_side);

private:
    Status validate_category(std::optional<int64_t> category_id);
    void load_config();
    void queue_followups(int64_t document_id, std::string_view mime);
    void apply_text_rules(int64_t document_id, std::string_view body);
    void set_last_error(std::string error);

    std::filesystem::path root_;
    LibraryConfig config_;
    mutable std::mutex config_mu_;
    bool open_ = false;
    std::unique_ptr<IDocumentRepo> repo_;
    std::unique_ptr<BlobStore> store_;
    std::unique_ptr<JobQueue> jobs_;
    std::unique_ptr<SearchService> search_;
    std::unique_ptr<RecipeStore> derived_;
    ImagePyramid pyramid_;
    PageCache cache_;
    EventSink events_;
    LocaleService locale_;
    std::atomic<uint64_t> next_generation_{1};
    std::atomic<uint64_t> next_view_serial_{1};

    mutable std::mutex state_mu_;
    std::shared_ptr<SearchPage> last_search_;
    uint64_t last_search_gen_ = 0;
    std::shared_ptr<LibraryStats> stats_;
    std::shared_ptr<IntegrityReport> integrity_;
    std::shared_ptr<RulePreview> rules_preview_;
    std::shared_ptr<const Bitmap> print_preview_;
    uint64_t print_preview_gen_ = 0;
    // Newest preview request and its result, guarded by state_mu_.
    uint64_t preview_generation_ = 0;
    uint64_t preview_done_generation_ = 0;
    std::shared_ptr<const Bitmap> preview_result_;
    std::string preview_error_;
    std::string last_error_;
    std::atomic<bool> integrity_running_{false};
    std::atomic<bool> rules_running_{false};
    std::mutex inflight_mu_;
    // Key -> token of the post that owns it, so a superseded job's cleanup
    // cannot clear bookkeeping belonging to its replacement.
    std::unordered_map<std::string, uint64_t> inflight_;
    uint64_t inflight_token_ = 0;
    std::set<std::string> failed_renders_;
};

}  // namespace jocasta
