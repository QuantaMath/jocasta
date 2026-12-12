#include "app/library.h"

#include "platform.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <exception>
#include <fstream>
#include <future>
#include <limits>
#include <random>
#include <sstream>
#include <thread>

#include "ingest/mime_sniff.h"
#include "ingest/text_extract.h"
#include "jobs/parallel.h"
#include "imaging/load.h"
#include "print/cups.h"
#include "rules/rule_engine.h"
#include "render/thumbs.h"

namespace fs = std::filesystem;

namespace jocasta {
namespace {

std::string json_string(std::string_view json, std::string_view key, std::string fallback) {
    std::string needle = "\"" + std::string(key) + "\"";
    size_t at = json.find(needle);
    if (at == std::string_view::npos) return fallback;
    size_t colon = json.find(':', at + needle.size());
    if (colon == std::string_view::npos) return fallback;
    size_t q1 = json.find('"', colon + 1);
    if (q1 == std::string_view::npos) return fallback;
    size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string_view::npos) return fallback;
    return std::string(json.substr(q1 + 1, q2 - q1 - 1));
}

// Reads a string member of a flat JSON object. Unlike json_string above this
// accepts whitespace around the colon and decodes the escapes json_escape()
// writes, so a folder containing a backslash or quote survives the round trip.
std::string json_object_string(std::string_view json, std::string_view key) {
    std::string needle = "\"" + std::string(key) + "\"";
    size_t at = json.find(needle);
    if (at == std::string_view::npos) return {};
    size_t p = at + needle.size();
    auto skip_ws = [&] {
        while (p < json.size() &&
               (json[p] == ' ' || json[p] == '\t' || json[p] == '\n' || json[p] == '\r'))
            p++;
    };
    skip_ws();
    if (p >= json.size() || json[p] != ':') return {};
    skip_ws();
    if (p >= json.size() || json[p] != '"') return {};
    p++;
    std::string out;
    while (p < json.size()) {
        char ch = json[p++];
        if (ch == '"') return out;
        if (ch != '\\') {
            out.push_back(ch);
            continue;
        }
        if (p >= json.size()) return {};
        switch (json[p++]) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: return {};
        }
    }
    return {};
}

// Distinct per process, generation and call: printing and scanning share tmp/.
std::string temp_token() {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    char buf[24];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(rng()));
    return buf;
}

// Removes a temporary file on scope exit unless it was consumed already.
class ScopedTempFile {
public:
    explicit ScopedTempFile(fs::path path) : path_(std::move(path)) {}
    ~ScopedTempFile() { dismiss(); }
    ScopedTempFile(const ScopedTempFile&) = delete;
    ScopedTempFile& operator=(const ScopedTempFile&) = delete;

    void dismiss() {
        if (path_.empty()) return;
        std::error_code ec;
        fs::remove(path_, ec);
        path_.clear();
    }

private:
    fs::path path_;
};

int json_int(std::string_view json, std::string_view key, int fallback) {
    std::string needle = "\"" + std::string(key) + "\"";
    size_t at = json.find(needle);
    if (at == std::string_view::npos) return fallback;
    size_t colon = json.find(':', at + needle.size());
    if (colon == std::string_view::npos) return fallback;
    size_t p = colon + 1;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\n')) p++;
    int value = 0;
    bool any = false;
    while (p < json.size() && std::isdigit(static_cast<unsigned char>(json[p]))) {
        value = value * 10 + (json[p] - '0');
        p++;
        any = true;
    }
    return any ? value : fallback;
}

}  // namespace

Library::Library() : cache_(256ull * 1024 * 1024) {}

Library::~Library() { close(); }

void Library::load_config() {
    LibraryConfig config;
    std::ifstream in(root_ / "config.json");
    if (!in) {
        std::lock_guard lock(config_mu_);
        config_ = std::move(config);
        return;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string json = ss.str();
    config.import_mode = json_string(json, "import_mode", config.import_mode);
    config.thumbnail_size = std::clamp(json_int(json, "thumbnail_size", 256), 64, 1024);
    config.cache_mb = std::clamp(json_int(json, "cache_mb", 256), 32, 4096);
    config.trash_retention_days = std::clamp(json_int(json, "trash_retention_days", 30), 0, 3650);
    config.max_file_mb = std::clamp(json_int(json, "max_file_mb", 2048), 1, 65536);
    config.edit_memory_mb = std::clamp(json_int(json, "edit_memory_mb", 1536), 128, 65536);
    config.workers = std::clamp(json_int(json, "workers", 0), 0, 32);
    config.files_dir = json_string(json, "files_dir", "");
    config.locale = parse_locale(json_string(json, "locale", "en"));
    config.calendar = parse_calendar(json_string(json, "calendar", "gregorian"));
    std::lock_guard lock(config_mu_);
    config_ = std::move(config);
    locale_.set_config({config_.locale, config_.calendar});
}

Status Library::save_config(const LibraryConfig& config) {
    if (!open_) return Status::error(Error::conflict, "library is not open");
    {
        std::lock_guard lock(config_mu_);
        config_ = config;
    }
    std::ofstream out(root_ / "config.json", std::ios::trunc);
    if (!out) return Status::error(Error::io, "cannot write config.json");
    out << "{\n"
        << "  \"import_mode\": \"" << config.import_mode << "\",\n"
        << "  \"thumbnail_size\": " << config.thumbnail_size << ",\n"
        << "  \"cache_mb\": " << config.cache_mb << ",\n"
        << "  \"trash_retention_days\": " << config.trash_retention_days << ",\n"
        << "  \"max_file_mb\": " << config.max_file_mb << ",\n"
        << "  \"edit_memory_mb\": " << config.edit_memory_mb << ",\n"
        << "  \"workers\": " << config.workers << ",\n"
        << "  \"locale\": \"" << locale_tag(config.locale) << "\",\n"
        << "  \"calendar\": \"" << calendar_tag(config.calendar) << "\",\n"
        << "  \"files_dir\": \"" << json_escape(config.files_dir) << "\"\n"
        << "}\n";
    locale_.set_config({config.locale, config.calendar});
    cache_.set_budget(static_cast<size_t>(config.cache_mb) * 1024 * 1024);
    memory_governor().set_budget(static_cast<size_t>(config.edit_memory_mb) * 1024 * 1024);
    return out ? Status{} : Status::error(Error::io, "could not write config.json");
}

LibraryConfig Library::config_snapshot() const {
    std::lock_guard lock(config_mu_);
    return config_;
}

LibraryConfig Library::config() const { return config_snapshot(); }

LocaleConfig Library::locale_config() const { return locale_.config(); }

Status Library::set_locale(Locale locale) {
    LibraryConfig cfg = config_snapshot();
    cfg.locale = locale;
    return save_config(cfg);
}

Status Library::set_calendar(Calendar calendar) {
    LibraryConfig cfg = config_snapshot();
    cfg.calendar = calendar;
    return save_config(cfg);
}

const fs::path& Library::files_root() const {
    static const fs::path none;
    return store_ ? store_->files_root() : none;
}

Status Library::open(const fs::path& root, LibraryConfig config) {
    if (open_) return Status::error(Error::conflict, "library is already open");
    // Drop whatever an earlier failed open left behind.
    close();
    std::error_code ec;
    root_ = fs::absolute(root, ec);
    if (ec) return Status::error(Error::io, "cannot resolve library path: " + ec.message());
    fs::create_directories(root_, ec);
    if (ec) return Status::error(Error::io, "cannot create library folder: " + ec.message());
    if (!fs::is_directory(root_, ec) || ec)
        return Status::error(Error::io, "library path is not a folder: " + root_.string());

    repo_ = make_sqlite_repo();
    if (auto st = repo_->open(root_ / "library.db"); !st) return st;
    load_config();
    fs::path files_root;
    if (!config_.files_dir.empty()) {
        files_root = fs::absolute(config_.files_dir, ec);
        if (ec) return Status::error(Error::io, "cannot resolve the files folder: " + ec.message());
    }
    store_ = std::make_unique<BlobStore>(root_, files_root);
    if (auto st = store_->ensure_layout(); !st) return st;
    store_->clear_tmp();
    derived_ = std::make_unique<RecipeStore>(root_ / "derived");

    // Explicit values passed by the caller override the file.
    if (config.workers != 0) config_.workers = config.workers;
    if (!config.import_mode.empty() && config.import_mode != "copy") config_.import_mode = config.import_mode;

    int workers = config_.workers;
    if (workers <= 0) {
        unsigned hw = std::thread::hardware_concurrency();
        workers = hw > 2 ? static_cast<int>(hw) - 1 : 2;
    }
    config_.workers = workers;
    jobs_ = std::make_unique<JobQueue>(workers);
    set_thread_budget(workers);
    memory_governor().set_budget(static_cast<size_t>(config_.edit_memory_mb) * 1024 * 1024);
    search_ = std::make_unique<SearchService>(*repo_);
    cache_.set_budget(static_cast<size_t>(config_.cache_mb) * 1024 * 1024);
    repo_->requeue_running_jobs();
    open_ = true;

    // Resume persisted follow-up jobs. Interrupted ingest jobs are reported and
    // dropped: the source path may no longer exist. pending_jobs() has no
    // offset, so widen the window until every queued record has been seen.
    std::set<int64_t> resumed;
    for (int limit = 500;; limit = limit > std::numeric_limits<int>::max() / 2
                                         ? std::numeric_limits<int>::max()
                                         : limit * 2) {
        auto pending = repo_->pending_jobs(limit);
        if (!pending) break;
        const LibraryConfig cfg = config_snapshot();
        for (const JobRecord& job : *pending) {
            if (!resumed.insert(job.id).second) continue;
            if (job.kind == "thumb" && job.document_id) {
                int64_t id = *job.document_id;
                jobs_->post("thumb:" + std::to_string(id),
                            [this, id, job_id = job.id, thumbnail_size = cfg.thumbnail_size,
                             limits = cfg.limits](std::stop_token stop) {
                    (void)stop;
                    auto d = repo_->get_document(id);
                    if (!d) { repo_->fail_job(job_id, "document missing"); return; }
                    fs::path abs = store_->absolute(d->rel_path);
                    auto png = render_thumbnail_png(d->mime, abs, thumbnail_size, limits);
                    if (!png) { repo_->fail_job(job_id, png.status().message); return; }
                    std::string bytes(reinterpret_cast<const char*>(png->data()), png->size());
                    auto written = store_->write_thumbnail(d->sha256, bytes);
                    if (!written) {
                        repo_->fail_job(job_id, written.status().message);
                        events_.push(make_event(EventType::job_error, id, 0, 0, 0, 1, written.status().message));
                        return;
                    }
                    repo_->finish_job(job_id);
                    events_.push(make_event(EventType::thumb_ready, id, 0, 0, 0, 0, {}));
                });
            } else if (job.kind == "extract" && job.document_id) {
                int64_t id = *job.document_id;
                jobs_->post("extract:" + std::to_string(id),
                            [this, id, job_id = job.id, limits = cfg.limits](std::stop_token stop) {
                    auto d = repo_->get_document(id);
                    if (!d) { repo_->fail_job(job_id, "document missing"); return; }
                    fs::path abs = store_->absolute(d->rel_path);
                    auto text = extract_text(d->mime, abs, limits, stop);
                    if (!text) { repo_->fail_job(job_id, text.status().message); return; }
                    if (text->incomplete) {
                        repo_->fail_job(job_id, "interrupted");
                        return;
                    }
                    Status stored = repo_->set_text(id, text->body, text->has_text_layer);
                    if (stored && text->page_count) stored = repo_->set_page_count(id, text->page_count);
                    if (!stored) {
                        repo_->fail_job(job_id, stored.message);
                        events_.push(make_event(EventType::job_error, id, 0, 0, 0, 1, stored.message));
                        return;
                    }
                    apply_text_rules(id, text->body);
                    repo_->finish_job(job_id);
                    events_.push(make_event(EventType::index_done, id, 0, 0, 0, 0, {}));
                });
            } else {
                repo_->fail_job(job.id, "interrupted");
            }
        }
        if (static_cast<int>(pending->size()) < limit || limit == std::numeric_limits<int>::max()) break;
    }
    return {};
}

void Library::close() {
    // Also cleans up the pieces an open() that failed partway left behind.
    if (jobs_) {
        jobs_->cancel_all();
        jobs_.reset();
    }
    // Nothing pushes after the workers are gone. Drop their queued events so a
    // reopened handle does not deliver the previous library's results.
    {
        Event drained;
        while (events_.pop(drained)) {
        }
    }
    if (repo_) repo_->close();
    repo_.reset();
    store_.reset();
    search_.reset();
    cache_.clear();
    {
        std::lock_guard lock(inflight_mu_);
        inflight_.clear();
        inflight_token_ = 0;
        failed_renders_.clear();
    }
    // No worker survives the reset above, so a cancelled long job cannot still
    // hold these guards into the next library.
    integrity_running_ = false;
    rules_running_ = false;
    // Cached results are keyed by document id, which another library reuses.
    {
        std::lock_guard lock(state_mu_);
        last_search_.reset();
        last_search_gen_ = 0;
        stats_.reset();
        integrity_.reset();
        rules_preview_.reset();
        print_preview_.reset();
        print_preview_gen_ = 0;
        preview_generation_ = 0;
        preview_done_generation_ = 0;
        preview_result_.reset();
        preview_error_.clear();
        last_error_.clear();
    }
    open_ = false;
}

void Library::set_last_error(std::string error) {
    std::lock_guard lock(state_mu_);
    last_error_ = std::move(error);
}

std::string Library::last_error() const {
    std::lock_guard lock(state_mu_);
    return last_error_;
}

uint64_t Library::import_paths(const std::vector<std::string>& paths, std::optional<bool> move) {
    uint64_t gen = next_generation_.fetch_add(1);
    if (!open_ || !jobs_ || !repo_ || !store_ || paths.empty()) return 0;
    // A dropped folder stands for everything inside it. The UI can hand over
    // only a limited number of drop entries, so expansion belongs here rather
    // than in each caller.
    std::vector<std::string> files;
    files.reserve(paths.size());
    for (const auto& path : paths) {
        std::error_code ec;
        if (fs::is_directory(path, ec) && !ec) {
            for (auto it = fs::recursive_directory_iterator(
                     path, fs::directory_options::skip_permission_denied, ec);
                 it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (ec) break;
                std::error_code file_ec;
                if (it->is_regular_file(file_ec) && !file_ec) files.push_back(it->path().string());
            }
        } else {
            files.push_back(path);
        }
    }
    if (files.empty()) return 0;
    // A file can arrive both on its own and through its folder; ingest it once.
    std::sort(files.begin(), files.end());
    files.erase(std::unique(files.begin(), files.end()), files.end());
    const LibraryConfig cfg = config_snapshot();
    bool do_move = move.value_or(cfg.import_mode == "move");
    const uint64_t max_bytes = static_cast<uint64_t>(cfg.max_file_mb) * 1024 * 1024;
    const RenderLimits limits = cfg.limits;
    // A cancel can land before a worker picks the job up; the cleanup then
    // emits the terminal event so the UI does not wait on a run that never was.
    auto started = std::make_shared<std::atomic<bool>>(false);
    jobs_->post("batch:" + std::to_string(gen), [this, files = std::move(files), gen, do_move, max_bytes, limits, started](std::stop_token stop) {
        started->store(true);
        IngestOptions options;
        options.move = do_move;
        options.max_bytes = max_bytes;
        options.limits = limits;
        IngestService ingest(*repo_, *store_);
        int imported = 0, duplicates = 0, failed = 0, cancelled = 0;
        const int total = static_cast<int>(files.size());
        for (int i = 0; i < total; i++) {
            if (stop.stop_requested()) { cancelled = 1; break; }
            events_.push(make_event(EventType::ingest_progress, 0, gen, i + 1, total, 0, files[static_cast<size_t>(i)]));
            ImportOutcome outcome = ingest.import_one(files[static_cast<size_t>(i)], options, stop);
            if (outcome.kind == ImportOutcome::Kind::imported) {
                imported++;
                queue_followups(outcome.document_id, outcome.mime);
                events_.push({EventType::ingest_progress, outcome.document_id, gen, i + 1, total, 0,
                              outcome.title});
            } else if (outcome.kind == ImportOutcome::Kind::duplicate) {
                duplicates++;
                events_.push({EventType::ingest_progress, outcome.duplicate_of, gen, i + 1, total, 3,
                              "Duplicate: " + files[static_cast<size_t>(i)]});
            } else if (outcome.kind == ImportOutcome::Kind::cancelled) {
                cancelled = 1;
                break;
            } else {
                failed++;
                events_.push({EventType::ingest_progress, 0, gen, i + 1, total, 1,
                              files[static_cast<size_t>(i)] + ": " + outcome.error});
            }
        }
        repo_->checkpoint();
        char summary[256];
        std::snprintf(summary, sizeof summary, "%d imported, %d duplicates, %d failed%s", imported, duplicates,
                      failed, cancelled ? " (cancelled)" : "");
        Event done;
        done.type = EventType::ingest_done;
        done.generation = gen;
        done.current = imported;
        done.total = total;
        done.code = cancelled ? 2 : (failed ? 1 : 0);
        done.message = summary;
        events_.push(std::move(done));
    }, [this, gen, started] {
        if (started->load()) return;
        events_.push(make_event(EventType::ingest_done, 0, gen, 0, 0, 2, "Import cancelled"));
    });
    return gen;
}

void Library::cancel_batch(uint64_t generation) {
    if (!jobs_) return;
    jobs_->cancel_prefix("batch:" + std::to_string(generation));
    jobs_->cancel("scan:" + std::to_string(generation));
}

void Library::queue_followups(int64_t document_id, std::string_view mime) {
    if (!repo_ || !store_ || !jobs_) return;
    const LibraryConfig cfg = config_snapshot();
    if (mime_is_image(mime) || mime_is_pdf(mime)) {
        auto job = repo_->enqueue_job("thumb", document_id, "");
        int64_t job_id = job.value_or(0);
        const int thumbnail_size = cfg.thumbnail_size;
        const RenderLimits limits = cfg.limits;
        jobs_->post("thumb:" + std::to_string(document_id),
                    [this, document_id, job_id, thumbnail_size, limits](std::stop_token stop) {
            (void)stop;
            auto d = repo_->get_document(document_id);
            if (!d) { if (job_id) repo_->fail_job(job_id, "document missing"); return; }
            fs::path abs = store_->absolute(d->rel_path);
            auto png = render_thumbnail_png(d->mime, abs, thumbnail_size, limits);
            if (!png) {
                if (job_id) repo_->fail_job(job_id, png.status().message);
                events_.push(make_event(EventType::job_error, document_id, 0, 0, 0, 1, png.status().message));
                return;
            }
            std::string bytes(reinterpret_cast<const char*>(png->data()), png->size());
            auto written = store_->write_thumbnail(d->sha256, bytes);
            if (!written) {
                if (job_id) repo_->fail_job(job_id, written.status().message);
                events_.push(make_event(EventType::job_error, document_id, 0, 0, 0, 1, written.status().message));
                return;
            }
            if (job_id) repo_->finish_job(job_id);
            events_.push(make_event(EventType::thumb_ready, document_id, 0, 0, 0, 0, {}));
        });
    }
    if (mime_is_pdf(mime) || mime_is_text(mime)) {
        auto job = repo_->enqueue_job("extract", document_id, "");
        int64_t job_id = job.value_or(0);
        const RenderLimits limits = cfg.limits;
        jobs_->post("extract:" + std::to_string(document_id),
                    [this, document_id, job_id, limits](std::stop_token stop) {
            auto d = repo_->get_document(document_id);
            if (!d) { if (job_id) repo_->fail_job(job_id, "document missing"); return; }
            fs::path abs = store_->absolute(d->rel_path);
            auto text = extract_text(d->mime, abs, limits, stop);
            if (!text) {
                if (job_id) repo_->fail_job(job_id, text.status().message);
                events_.push(make_event(EventType::job_error, document_id, 0, 0, 0, 1, text.status().message));
                return;
            }
            if (text->incomplete) {
                if (job_id) repo_->fail_job(job_id, "interrupted");
                return;
            }
            Status stored = repo_->set_text(document_id, text->body, text->has_text_layer);
            if (stored && text->page_count) stored = repo_->set_page_count(document_id, text->page_count);
            if (!stored) {
                if (job_id) repo_->fail_job(job_id, stored.message);
                events_.push(make_event(EventType::job_error, document_id, 0, 0, 0, 1, stored.message));
                return;
            }
            apply_text_rules(document_id, text->body);
            if (job_id) repo_->finish_job(job_id);
            events_.push(make_event(EventType::index_done, document_id, 0, 0, 0, 0, {}));
        });
    }
}

void Library::apply_text_rules(int64_t document_id, std::string_view body) {
    if (body.empty() || !repo_) return;
    auto rules = repo_->rules();
    auto doc = repo_->get_document(document_id);
    if (!rules || !doc) return;
    RuleInput input;
    input.filename = doc->orig_name;
    input.mime = doc->mime;
    input.extension = extension_of_path(doc->rel_path);
    input.text = std::string(body);
    input.folder = json_object_string(doc->extra_json, "source_folder");
    const int budget_ms = config_snapshot().limits.text_timeout_ms;
    RuleDecision decision = RuleEngine{}.evaluate(*rules, input, nullptr, budget_ms);
    // A deadline cut the pass short; applying half a decision would persist it.
    if (decision.timed_out) return;
    if (!decision.category_id && decision.tag_ids.empty()) return;
    std::optional<int64_t> category;
    if (decision.category_id && !doc->category_id) category = decision.category_id;
    repo_->apply_classification(document_id, category, decision.tag_ids);
}

uint64_t Library::search(std::string raw, int offset, int limit, int64_t category_id, int64_t tag_id,
                         std::string sort) {
    std::vector<int64_t> category_ids;
    std::vector<int64_t> tag_ids;
    if (category_id) category_ids.push_back(category_id);
    if (tag_id) tag_ids.push_back(tag_id);
    return search_filtered(std::move(raw), offset, limit, std::move(category_ids), std::move(tag_ids),
                           std::move(sort));
}

uint64_t Library::search_filtered(std::string raw, int offset, int limit,
                                  std::vector<int64_t> category_ids, std::vector<int64_t> tag_ids,
                                  std::string sort) {
    uint64_t gen = next_generation_.fetch_add(1);
    if (!open_ || !jobs_ || !search_) return 0;
    jobs_->post("search", [this, raw = std::move(raw), offset, limit, gen,
                           category_ids = std::move(category_ids), tag_ids = std::move(tag_ids),
                           sort = std::move(sort)](std::stop_token stop) {
        if (stop.stop_requested()) return;
        auto result = search_->search_filtered(raw, offset, limit, category_ids, tag_ids, sort);
        if (stop.stop_requested()) return;
        if (!result) {
            set_last_error(result.status().message);
            events_.push(make_event(EventType::job_error, 0, gen, 0, 0, 1, result.status().message));
            return;
        }
        {
            std::lock_guard lock(state_mu_);
            // A newer search may already have finished; never replace it.
            if (last_search_gen_ > gen) return;
            last_search_ = std::make_shared<SearchPage>(std::move(*result));
            last_search_gen_ = gen;
        }
        events_.push(make_event(EventType::search_done, 0, gen, 0, 0, 0, {}));
    });
    return gen;
}

bool Library::search_result(uint64_t generation, std::shared_ptr<SearchPage>& out) {
    std::lock_guard lock(state_mu_);
    if (!open_ || !last_search_ || last_search_gen_ != generation) return false;
    out = last_search_;
    return true;
}

Result<Document> Library::document(int64_t id) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    return repo_->get_document(id);
}
Result<std::vector<Category>> Library::categories() {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    return repo_->categories();
}
Result<std::vector<Tag>> Library::tags() {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    return repo_->tags();
}
Result<std::vector<Rule>> Library::rules() {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    return repo_->rules();
}
Result<std::vector<AuditEntry>> Library::audit(int limit) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    return repo_->audit_entries(limit);
}

Status Library::update_document(int64_t id, const DocPatch& patch) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    // Category changes go through the shared assignment operation, even when
    // a caller reaches them through the general metadata patch.
    bool wants_category = patch.category_id.has_value() || patch.clear_category;
    std::optional<int64_t> category = patch.clear_category ? std::nullopt : patch.category_id;
    DocPatch rest = patch;
    rest.category_id.reset();
    rest.clear_category = false;
    /* Validate the category before committing metadata so a rejected category
     * does not leave a half-applied edit behind. */
    if (wants_category) {
        if (auto st = validate_category(category); !st) return st;
    }
    if (auto st = repo_->update_document(id, rest); !st) return st;
    if (wants_category) {
        if (auto st = assign_category(id, category); !st) return st;
    }
    repo_->audit("edit", id, patch.title.value_or(""));
    return {};
}

Status Library::set_tags(int64_t id, const std::vector<std::string>& tags) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    if (auto st = repo_->set_tags(id, tags); !st) return st;
    repo_->audit("tags", id, {});
    return {};
}

Status Library::set_category(int64_t id, std::optional<int64_t> category_id) {
    return assign_category(id, category_id);
}

Status Library::validate_category(std::optional<int64_t> category_id) {
    if (!category_id) return {};
    auto categories = repo_->categories();
    if (!categories) return categories.status();
    for (const Category& category : *categories)
        if (category.id == *category_id) return {};
    return Status::error(Error::not_found, "category not found");
}

Status Library::assign_category(int64_t id, std::optional<int64_t> category_id) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    auto doc = repo_->get_document(id);
    if (!doc) return doc.status();
    if (auto st = validate_category(category_id); !st) return st;
    // Assigning the current category is a successful no-op, not a second
    // audit entry or modified_at bump.
    if (doc->category_id == category_id) return {};
    if (auto st = repo_->set_category(id, category_id); !st) return st;
    repo_->audit("category", id, category_id ? std::to_string(*category_id) : "");
    return {};
}

Status Library::trash_document(int64_t id) {
    if (!repo_ || !store_) return Status::error(Error::conflict, "library is not open");
    auto doc = repo_->get_document(id);
    if (!doc) return doc.status();
    if (doc->status == "trashed") return {};
    if (auto st = repo_->set_status(id, "trashed"); !st) return st;
    if (auto moved = store_->to_trash(doc->rel_path); !moved) {
        // Keep the row trashed and report; the integrity check finds the state.
        return Status::error(Error::io, "document marked trashed, but the file could not be moved: " +
                                            moved.status().message);
    }
    repo_->audit("trash", id, doc->title);
    return {};
}

Status Library::restore_document(int64_t id) {
    if (!repo_ || !store_) return Status::error(Error::conflict, "library is not open");
    auto doc = repo_->get_document(id);
    if (!doc) return doc.status();
    if (doc->status != "trashed") return {};
    auto moved = store_->from_trash(doc->rel_path);
    if (!moved) return moved.status();
    if (auto st = repo_->set_status(id, "active"); !st) return st;
    repo_->audit("restore", id, doc->title);
    return {};
}

Status Library::purge_document(int64_t id) {
    if (!repo_ || !store_) return Status::error(Error::conflict, "library is not open");
    auto doc = repo_->get_document(id);
    if (!doc) return doc.status();
    if (doc->status != "trashed") return Status::error(Error::invalid_argument, "only trashed documents can be purged");
    if (auto st = repo_->delete_document(id); !st) return st;   // row first: no row points at a missing file
    if (!BlobStore::is_valid_rel_path(doc->rel_path)) {
        // The row is gone; a path that cannot resolve must not be joined with
        // trash/, which would target the directory itself.
        repo_->audit("purge", id, doc->title);
        return {};
    }
    std::string_view rel = doc->rel_path;
    fs::path trash = store_->files_root() / "trash" / store_->absolute(rel).filename();
    std::error_code ec;
    fs::remove(trash, ec);
    store_->purge_file(rel);
    store_->purge_file(store_->thumbnail_rel(doc->sha256));
    if (derived_) derived_->remove_document(id);
    pyramid_.erase(static_cast<uint64_t>(id));
    repo_->audit("purge", 0, doc->title);
    return {};
}

Status Library::purge_all_trash() {
    if (!repo_ || !store_) return Status::error(Error::conflict, "library is not open");
    ListSpec spec;
    spec.status = "trashed";
    spec.limit = 500;
    int guard = 0;
    for (;;) {
        auto page = repo_->list(spec);
        if (!page || page->hits.empty() || ++guard > 100) break;
        for (const auto& hit : page->hits)
            if (auto st = purge_document(hit.id); !st) return st;
    }
    return {};
}

Status Library::create_category(std::string_view name, std::optional<int64_t> parent, int64_t* out_id) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    auto created = repo_->create_category(name, parent);
    if (!created) return created.status();
    if (out_id) *out_id = *created;
    repo_->audit("category-create", 0, std::string(name));
    return {};
}

Result<CategoryImpact> Library::category_impact(int64_t id) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    return repo_->category_impact(id);
}

Status Library::rename_category(int64_t id, std::string_view name) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    auto st = repo_->rename_category(id, name);
    if (st) repo_->audit("category-rename", 0, std::string(name));
    return st;
}

Status Library::delete_category(int64_t id) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    // Capture the label before the row goes, so the audit entry names it.
    auto before = repo_->category_impact(id);
    auto st = repo_->delete_category(id);
    if (st && before) repo_->audit("category-delete", 0, before->name);
    return st;
}

Status Library::ensure_tag(std::string_view name, int64_t* out_id) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    auto tag = repo_->ensure_tag(name);
    if (!tag) return tag.status();
    if (out_id) *out_id = *tag;
    return {};
}

Status Library::rename_tag(int64_t id, std::string_view name) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    return repo_->rename_tag(id, name);
}

Status Library::delete_tag(int64_t id) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    return repo_->delete_tag(id);
}

Status Library::save_rule(const Rule& rule, int64_t* out_id) {
    if (auto st = RuleEngine::validate(rule); !st) return st;
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    auto saved = repo_->save_rule(rule);
    if (!saved) return saved.status();
    if (out_id) *out_id = *saved;
    return {};
}

Status Library::delete_rule(int64_t id) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    return repo_->delete_rule(id);
}

void Library::refresh_stats() {
    if (!open_ || !jobs_ || !repo_) return;
    jobs_->post("stats", [this](std::stop_token stop) {
        if (stop.stop_requested()) return;
        auto s = repo_->stats();
        if (!s) {
            events_.push(make_event(EventType::job_error, 0, 0, 0, 0, 1, s.status().message));
            return;
        }
        {
            std::lock_guard lock(state_mu_);
            stats_ = std::make_shared<LibraryStats>(std::move(*s));
        }
        events_.push(make_event(EventType::stats_ready, 0, 0, 0, 0, 0, {}));
    });
}

std::shared_ptr<LibraryStats> Library::stats() {
    std::lock_guard lock(state_mu_);
    return stats_;
}

bool Library::start_integrity(bool full_hash) {
    if (!open_ || !jobs_ || !repo_ || !store_ || integrity_running_.exchange(true)) return false;
    jobs_->post("integrity", [this, full_hash](std::stop_token stop) {
        IntegrityChecker checker(*repo_, *store_);
        IntegrityReport report = checker.check(full_hash, stop);
        {
            std::lock_guard lock(state_mu_);
            integrity_ = std::make_shared<IntegrityReport>(report);
        }
        integrity_running_ = false;
        events_.push(make_event(EventType::integrity_done, 0, 0, 0, 0, report.cancelled ? 2 : 0, {}));
    });
    return true;
}

std::shared_ptr<IntegrityReport> Library::integrity() {
    std::lock_guard lock(state_mu_);
    return integrity_;
}

void Library::start_backup(const fs::path& destination) {
    if (!open_ || !jobs_ || !repo_) return;
    jobs_->post("backup", [this, destination](std::stop_token stop) {
        if (stop.stop_requested()) return;
        auto st = repo_->backup_to(destination);
        events_.push(make_event(EventType::backup_done, 0, 0, 0, 0, st ? 0 : 1, st ? destination.string() : st.message));
    });
}

void Library::reindex_search() {
    if (!open_ || !jobs_ || !repo_) return;
    jobs_->post("reindex", [this](std::stop_token stop) {
        if (stop.stop_requested()) return;
        auto st = repo_->rebuild_search_index();
        events_.push(make_event(EventType::index_done, 0, 0, 0, 0, st ? 0 : 1, st ? "" : st.message));
    });
}

void Library::start_rules(bool dry_run, const std::vector<int64_t>& document_ids) {
    if (!open_ || !jobs_ || !repo_ || rules_running_.exchange(true)) return;
    const int budget_ms = config_snapshot().limits.text_timeout_ms;
    jobs_->post("rules", [this, dry_run, document_ids, budget_ms](std::stop_token stop) {
        auto preview = std::make_shared<RulePreview>();
        preview->dry_run = dry_run;
        auto rules = repo_->rules();
        if (!rules) {
            preview->error = rules.status().message;
            preview->done = true;
            rules_running_ = false;
            {
                std::lock_guard lock(state_mu_);
                rules_preview_ = preview;
            }
            events_.push(make_event(EventType::rules_done, 0, 0, 0, 0, 1, preview->error));
            return;
        }
        std::vector<int64_t> ids = document_ids;
        if (ids.empty()) {
            ListSpec spec;
            spec.limit = 500;
            spec.offset = 0;
            int guard = 0;
            while (++guard < 50) {
                if (stop.stop_requested()) break;
                auto page = repo_->list(spec);
                if (!page || page->hits.empty()) break;
                for (const auto& hit : page->hits) ids.push_back(hit.id);
                if (static_cast<int>(page->hits.size()) < spec.limit) break;
                spec.offset += spec.limit;
            }
        }
        // Categories and tags are stable for the pass: look them up once.
        auto all_categories = repo_->categories();
        auto all_tags = repo_->tags();
        bool needs_text = false;
        for (const auto& rule : *rules)
            if (rule.enabled && rule.match_field == "text") { needs_text = true; break; }
        for (int64_t id : ids) {
            if (stop.stop_requested()) break;
            auto doc = repo_->get_document(id);
            if (!doc) continue;
            std::string body;
            if (needs_text) {
                auto text = repo_->get_text(id);
                if (text) body = std::move(text->body);
            }
            RuleInput input;
            input.filename = doc->orig_name;
            input.mime = doc->mime;
            input.extension = extension_of_path(doc->rel_path);
            input.folder = json_object_string(doc->extra_json, "source_folder");
            input.text = std::move(body);
            RuleDecision decision = RuleEngine{}.evaluate(*rules, input, nullptr, budget_ms);
            if (decision.timed_out) continue;
            preview->scanned++;
            if (decision.matched_rule_ids.empty()) continue;
            preview->matched++;
            RulePreviewRow row;
            row.document_id = id;
            row.title = doc->title;
            if (decision.category_id && all_categories) {
                for (const auto& c : *all_categories)
                    if (c.id == *decision.category_id) row.category = c.name;
            }
            if (all_tags)
                for (const auto& t : *all_tags)
                    if (std::find(decision.tag_ids.begin(), decision.tag_ids.end(), t.id) != decision.tag_ids.end())
                        row.tags.push_back(t.name);
            for (int64_t rid : decision.matched_rule_ids)
                for (const auto& r : *rules)
                    if (r.id == rid) row.rules.push_back(r.name);
            if (dry_run) preview->rows.push_back(std::move(row));
            if (!dry_run) {
                std::optional<int64_t> category;
                if (decision.category_id && !doc->category_id) category = decision.category_id;
                repo_->apply_classification(id, category, decision.tag_ids);
            }
            // The row list is only for the preview; an apply run keeps going.
            if (dry_run && preview->rows.size() >= 500) break;
        }
        preview->done = true;
        {
            std::lock_guard lock(state_mu_);
            rules_preview_ = preview;
        }
        rules_running_ = false;
        events_.push(make_event(EventType::rules_done, 0, 0, 0, 0, 0, {}));
    });
}

std::shared_ptr<RulePreview> Library::rules_preview() {
    std::lock_guard lock(state_mu_);
    return rules_preview_;
}

std::shared_ptr<ViewHandle> Library::open_view(int64_t document_id, bool show_original) {
    if (!repo_ || !store_ || !jobs_) return {};
    auto doc = repo_->get_document(document_id);
    if (!doc) return {};
    if (!mime_is_pdf(doc->mime) && !mime_is_image(doc->mime)) return {};
    auto view = std::make_shared<ViewHandle>();
    view->document_id = document_id;
    view->serial = next_view_serial_.fetch_add(1);
    view->mime = doc->mime;
    // The current version: the derived render when one exists, else the
    // original. Every surface goes through current_path so they cannot drift.
    view->path = show_original ? fs::path{} : current_path(document_id);
    if (view->path.empty()) view->path = store_->absolute(doc->rel_path);
    const RenderLimits limits = config_snapshot().limits;
    jobs_->post("viewopen:" + std::to_string(document_id) + ":" + std::to_string(view->serial),
                [this, view, limits](std::stop_token stop) {
        if (stop.stop_requested() || view->closed) return;
        auto engine = make_view_engine(view->mime, limits);
        if (!engine) {
            {
                std::lock_guard lock(view->state_mu);
                view->error = "no viewer for this file type";
            }
            view->failed = true;
            return;
        }
        auto st = engine->open(view->path);
        if (!st) {
            {
                std::lock_guard lock(view->state_mu);
                view->error = st.message;
            }
            view->failed = true;
            return;
        }
        {
            std::lock_guard lock(view->engine_mu);
            view->pages = engine->pageCount();
            view->engine = std::move(engine);
        }
        view->ready = true;
        events_.push(make_event(EventType::render_done, view->document_id, 0, 0, 0, 0, {}));
    });
    return view;
}

void Library::close_view(const std::shared_ptr<ViewHandle>& view) {
    if (!view) return;
    view->closed = true;
    if (jobs_) {
        // The open job is keyed by this view's serial: another view of the
        // same document (the Original toggle) has its own key and survives.
        jobs_->cancel("viewopen:" + std::to_string(view->document_id) + ":" + std::to_string(view->serial));
        jobs_->cancel_prefix("render:" + std::to_string(view->document_id) + ":" +
                             std::to_string(view->serial) + ":");
        jobs_->cancel("find:" + std::to_string(view->document_id));
        jobs_->cancel_prefix("copytext:" + std::to_string(view->document_id) + ":");
    }
    cache_.erase_document(view->document_id);
    {
        std::lock_guard lock(inflight_mu_);
        std::string prefix = "render:" + std::to_string(view->document_id) + ":" +
                             std::to_string(view->serial) + ":";
        for (auto it = inflight_.begin(); it != inflight_.end();) {
            if (it->first.rfind(prefix, 0) == 0) it = inflight_.erase(it);
            else ++it;
        }
        for (auto it = failed_renders_.begin(); it != failed_renders_.end();) {
            if (it->rfind(prefix, 0) == 0) it = failed_renders_.erase(it);
            else ++it;
        }
    }
}

std::shared_ptr<const Bitmap> Library::get_page(const std::shared_ptr<ViewHandle>& view, int page, float scale,
                                                bool* pending, bool* failed, std::string* error) {
    if (pending) *pending = false;
    if (failed) *failed = false;
    if (!view) {
        if (failed) *failed = true;
        if (error) *error = "no view";
        return {};
    }
    if (view->failed) {
        if (failed) *failed = true;
        if (error) {
            std::lock_guard lock(view->state_mu);
            *error = view->error;
        }
        return {};
    }
    if (!view->ready) {
        if (pending) *pending = true;
        return {};
    }
    if (scale <= 0) scale = 1;
    int bucket = std::max(1, static_cast<int>(std::lround(scale * 20.0f)));
    // The key carries the view so the edited and Original views of one
    // document never share a cache slot.
    PageKey key{view->document_id, page, bucket, 0, view->serial};
    if (auto hit = cache_.get(key)) return hit;
    if (!jobs_) {
        if (failed) *failed = true;
        if (error) *error = "library is not open";
        return {};
    }

    std::string job_key = "render:" + std::to_string(view->document_id) + ":" +
                          std::to_string(view->serial) + ":" + std::to_string(page) + ":" +
                          std::to_string(bucket);
    bool post = false;
    uint64_t token = 0;
    {
        std::lock_guard lock(inflight_mu_);
        if (failed_renders_.count(job_key)) {
            if (failed) *failed = true;
            if (error) *error = "this page could not be rendered";
            return {};
        }
        if (inflight_.find(job_key) == inflight_.end()) {
            token = ++inflight_token_;
            inflight_.emplace(job_key, token);
            post = true;
        }
    }
    if (post) {
        // close_view() may have cleared the key and a reopened view may have
        // queued a replacement under it; only the token owner may clear it.
        auto cleanup = [this, job_key, token] {
            std::lock_guard lock(inflight_mu_);
            auto it = inflight_.find(job_key);
            if (it != inflight_.end() && it->second == token) inflight_.erase(it);
        };
        jobs_->post(
            job_key,
            [this, view, key, page, scale, job_key, token](std::stop_token stop) {
                if (stop.stop_requested() || view->closed) return;
                Bitmap bitmap;
                Status st;
                {
                    std::lock_guard lock(view->engine_mu);
                    if (!view->engine) st = Status::error(Error::conflict, "view engine is not open");
                    else st = view->engine->render(page, scale, bitmap);
                }
                if (st) {
                    bool owned = false;
                    {
                        std::lock_guard lock(inflight_mu_);
                        auto it = inflight_.find(job_key);
                        owned = it != inflight_.end() && it->second == token;
                    }
                    // A render superseded by an edit or a close must not put the
                    // old bitmap back into the cache.
                    if (!owned || view->closed) return;
                    auto bmp = std::make_shared<const Bitmap>(std::move(bitmap));
                    cache_.put(key, bmp);
                    events_.push(make_event(EventType::render_done, view->document_id, 0, page, 0, 0, {}));
                } else {
                    bool owned = false;
                    {
                        std::lock_guard lock(inflight_mu_);
                        auto it = inflight_.find(job_key);
                        owned = it != inflight_.end() && it->second == token;
                        if (owned) failed_renders_.insert(job_key);
                    }
                    if (owned)
                        events_.push(make_event(EventType::job_error, view->document_id, 0, page, 0, 1, st.message));
                }
            },
            cleanup);
    }
    if (pending) *pending = true;
    return {};
}

uint64_t Library::find_text(const std::shared_ptr<ViewHandle>& view, int page, std::string needle) {
    if (!view || !view->ready || !jobs_) return 0;
    uint64_t gen = next_generation_.fetch_add(1);
    {
        std::lock_guard lock(view->text_mu);
        view->find_done = false;
        view->find_needle = needle;
        view->find_generation = gen;
    }
    jobs_->post("find:" + std::to_string(view->document_id),
                [this, view, page, needle = std::move(needle), gen](std::stop_token stop) {
                    if (stop.stop_requested() || view->closed) return;
                    std::vector<RectF> hits;
                    {
                        std::lock_guard lock(view->engine_mu);
                        if (view->engine) hits = view->engine->findText(page, needle);
                    }
                    bool current = false;
                    {
                        std::lock_guard lock(view->text_mu);
                        if (view->find_generation == gen && view->find_needle == needle) {
                            view->text_hits = std::move(hits);
                            view->find_done = true;
                            current = true;
                        }
                    }
                    if (current)
                        events_.push(make_event(EventType::text_search_done, view->document_id, gen, page, 0, 0, {}));
                });
    return gen;
}

bool Library::find_results(const std::shared_ptr<ViewHandle>& view, std::vector<RectF>& hits) {
    if (!view) return false;
    std::lock_guard lock(view->text_mu);
    if (!view->find_done) return false;
    hits = view->text_hits;
    return true;
}

std::string Library::page_text(const std::shared_ptr<ViewHandle>& view, int page) {
    if (!view || !view->ready) return {};
    std::lock_guard lock(view->engine_mu);
    return view->engine ? view->engine->pageText(page) : std::string();
}

uint64_t Library::request_page_text(const std::shared_ptr<ViewHandle>& view, int page) {
    if (!view || !view->ready || view->closed || !jobs_) return 0;
    const uint64_t gen = next_generation_.fetch_add(1);
    const std::string key = "copytext:" + std::to_string(view->document_id) + ":" + std::to_string(page);
    // Only the latest page matters; a superseded extraction must not overwrite
    // the result the UI is waiting for.
    {
        std::lock_guard lock(view->text_mu);
        view->copy_text_requested_gen = gen;
    }
    jobs_->cancel_prefix("copytext:" + std::to_string(view->document_id) + ":");
    const uint64_t job = jobs_->post(key, [this, view, page, gen](std::stop_token stop) {
        // A cancelled extraction still publishes its status, so a caller cannot
        // wait on "Copying..." for a result that will never arrive.
        auto publish_cancel = [&] {
            {
                std::lock_guard lock(view->text_mu);
                if (view->copy_text_requested_gen != gen) return;
                view->copy_text.clear();
                view->copy_text_error = "page text extraction was cancelled";
                view->copy_text_gen = gen;
            }
            events_.push(make_event(EventType::copy_text_done, view->document_id, gen, page, 0, 2,
                                    "Page text extraction was cancelled"));
        };
        if (stop.stop_requested()) { publish_cancel(); return; }
        if (view->closed) return;
        std::string text;
        std::string error;
        {
            std::lock_guard lock(view->engine_mu);
            if (!view->engine) error = "view engine is not open";
            else text = view->engine->pageText(page);
        }
        if (stop.stop_requested()) { publish_cancel(); return; }
        if (view->closed) return;
        int code = 0;
        std::string message;
        if (!error.empty()) {
            code = 1;
            message = error;
        } else if (text.empty()) {
            code = 3;
            message = "This page has no text layer";
        }
        {
            std::lock_guard lock(view->text_mu);
            if (view->copy_text_requested_gen != gen) return;
            view->copy_text = std::move(text);
            view->copy_text_error = error;
            view->copy_text_gen = gen;
        }
        events_.push(make_event(EventType::copy_text_done, view->document_id, gen, page, 0, code,
                                std::move(message)));
    });
    return job ? gen : 0;
}

Status Library::take_page_text(const std::shared_ptr<ViewHandle>& view, uint64_t generation, std::string& out,
                               bool* pending) {
    if (pending) *pending = false;
    if (!view || generation == 0) return Status::error(Error::invalid_argument, "bad page text request");
    std::lock_guard lock(view->text_mu);
    if (view->copy_text_gen != generation) {
        if (pending) *pending = true;
        return {};
    }
    if (!view->copy_text_error.empty()) return Status::error(Error::internal, view->copy_text_error);
    out = view->copy_text;
    return {};
}

SizeF Library::page_size(const std::shared_ptr<ViewHandle>& view, int page) {
    if (!view || !view->ready) return {595, 842};
    std::lock_guard lock(view->engine_mu);
    return view->engine ? view->engine->pageSize(page) : SizeF{595, 842};
}

fs::path Library::thumbnail_path(int64_t document_id) {
    if (!repo_ || !store_) return {};
    auto doc = repo_->get_document(document_id);
    if (!doc) return {};
    return store_->thumbnail_path(doc->sha256);
}

fs::path Library::original_path(int64_t document_id) {
    if (!repo_ || !store_) return {};
    auto doc = repo_->get_document(document_id);
    if (!doc) return {};
    return store_->absolute(doc->rel_path);
}

uint64_t Library::free_disk_bytes() { return store_ ? store_->free_disk_bytes() : 0; }

namespace {

// Resolves the stored originals for a print job. A document that disappeared
// since the click is reported once and skipped. `current` maps a document id to
// its current version (the edit render when one exists), so print and export
// show what the library shows.
ComposeInput build_compose_input(IDocumentRepo& repo, BlobStore& store, const std::vector<int64_t>& documents,
                                 const PrintOptions& options,
                                 const std::function<std::filesystem::path(int64_t)>& current = {}) {
    ComposeInput input;
    input.options = options;
    for (int64_t id : documents) {
        auto doc = repo.get_document(id);
        if (!doc) continue;
        if (doc->status == "trashed") continue;
        PrintSource source;
        source.document_index = static_cast<int>(id);
        source.title = doc->title;
        source.path = current ? current(id) : std::filesystem::path{};
        if (source.path.empty()) source.path = store.absolute(doc->rel_path);
        input.sources.push_back(std::move(source));
    }
    // {title} and the job name fall back to the first document.
    if (input.options.title.empty() && !input.sources.empty()) input.options.title = input.sources.front().title;
    return input;
}

}  // namespace

Result<std::vector<PrinterInfo>> Library::printers() {
    if (!open_) return Status::error(Error::conflict, "library is not open");
    return list_printers();
}

uint64_t Library::print_preview(const std::vector<int64_t>& documents, const PrintOptions& options, int sheet,
                                int dpi) {
    uint64_t gen = next_generation_.fetch_add(1);
    if (!open_ || !jobs_ || !repo_ || !store_ || documents.empty()) return 0;
    std::string key = "print-preview:" + std::to_string(gen);
    jobs_->post(key, [this, documents, options, sheet, dpi, gen](std::stop_token stop) {
        if (stop.stop_requested()) return;
        ComposeInput input = build_compose_input(*repo_, *store_, documents, options,
                                            [this](int64_t id) { return current_path(id); });
        auto pages = collect_pages(input);
        if (!pages) {
            events_.push(make_event(EventType::job_error, 0, gen, 0, 0, 1, pages.status().message));
            return;
        }
        auto bitmap = render_sheet(input, *pages, sheet, dpi);
        if (stop.stop_requested()) return;
        if (!bitmap) {
            events_.push(make_event(EventType::job_error, 0, gen, 0, 0, 1, bitmap.status().message));
            return;
        }
        {
            std::lock_guard lock(state_mu_);
            print_preview_ = std::make_shared<const Bitmap>(std::move(*bitmap));
            print_preview_gen_ = gen;
        }
        int total = sheet_count_for(options, static_cast<int>(pages->size()));
        events_.push(make_event(EventType::print_progress, 0, gen, sheet + 1, total, 0, "preview"));
    });
    return gen;
}

bool Library::print_preview_result(uint64_t generation, std::shared_ptr<const Bitmap>& out) {
    std::lock_guard lock(state_mu_);
    if (print_preview_gen_ < generation || !print_preview_) return false;
    out = print_preview_;
    return true;
}

uint64_t Library::print_start(const std::vector<int64_t>& documents, const PrintOptions& options) {
    uint64_t gen = next_generation_.fetch_add(1);
    if (!open_ || !jobs_ || !repo_ || !store_ || documents.empty()) return 0;
    jobs_->post("print:" + std::to_string(gen), [this, documents, options, gen](std::stop_token stop) {
        ComposeInput input = build_compose_input(*repo_, *store_, documents, options,
                                            [this](int64_t id) { return current_path(id); });
        auto pages = collect_pages(input);
        if (!pages) {
            events_.push(make_event(EventType::print_done, 0, gen, 0, 0, 1, pages.status().message));
            return;
        }
        int total = sheet_count_for(options, static_cast<int>(pages->size()));
        events_.push(make_event(EventType::print_progress, 0, gen, 0, total, 0, "Composing sheets"));
        std::error_code ec;
        fs::path pdf = root_ / "tmp" / ("print-" + std::to_string(gen) + ".pdf");
        fs::create_directories(pdf.parent_path(), ec);
        if (auto st = write_pdf(input, *pages, pdf); !st) {
            events_.push(make_event(EventType::print_done, 0, gen, 0, total, 1, st.message));
            return;
        }
        if (stop.stop_requested()) {
            fs::remove(pdf, ec);
            events_.push(make_event(EventType::print_done, 0, gen, 0, total, 2, "Print cancelled"));
            return;
        }
        events_.push(make_event(EventType::print_progress, 0, gen, total, total, 0, "Sending to the printer"));
        std::string message;
        Status sent = submit_print(options, pdf.string(), &message);
        fs::remove(pdf, ec);
        events_.push(make_event(EventType::print_done, 0, gen, total, total, sent.ok() ? 0 : 1,
                                sent.ok() ? (message.empty() ? "Print job sent" : message) : message));
    });
    return gen;
}

Status Library::print_export(const std::vector<int64_t>& documents, const PrintOptions& options,
                             const fs::path& path) {
    if (!open_ || !repo_ || !store_) return Status::error(Error::conflict, "library is not open");
    if (documents.empty()) return Status::error(Error::invalid_argument, "nothing to print");
    ComposeInput input = build_compose_input(*repo_, *store_, documents, options,
                                            [this](int64_t id) { return current_path(id); });
    auto pages = collect_pages(input);
    if (!pages) return pages.status();
    return write_pdf(input, *pages, path);
}

uint64_t Library::scan_to_pdf(ScanRequest request) {
    uint64_t gen = next_generation_.fetch_add(1);
    if (!open_ || !jobs_ || !repo_ || !store_ || request.pages.empty()) return 0;
    const LibraryConfig cfg = config_snapshot();
    // A cancel can land before the worker picks the job up, in which case the
    // body never runs. The cleanup then emits the terminal event itself, so a
    // caller always sees a cancellation instead of waiting forever.
    auto started = std::make_shared<std::atomic<bool>>(false);
    jobs_->post("scan:" + std::to_string(gen),
                [this, request = std::move(request), gen, cfg, started](std::stop_token stop) {
        started->store(true);
        const int page_count = static_cast<int>(request.pages.size());
        const int batches = request.pdfs_per_page ? page_count : 1;
        const int progress_total = page_count + batches;
        std::vector<int64_t> created;
        int skipped = 0;
        std::string warnings;
        bool checkpointed = false;

        auto add_warning = [&warnings](std::string text) {
            if (text.empty()) return;
            if (!warnings.empty()) warnings += "; ";
            warnings += std::move(text);
        };

        // Every exit checkpoints once. A failing checkpoint is reported, not
        // retried, and never hides the documents that were imported.
        auto checkpoint_now = [&]() {
            if (checkpointed) return;
            checkpointed = true;
            if (auto st = repo_->checkpoint(); !st) add_warning("checkpoint failed: " + st.message);
        };

        auto summary = [&](size_t count) {
            std::string text = std::to_string(count) + (count == 1 ? " PDF created" : " PDFs created");
            if (skipped) text += ", " + std::to_string(skipped) + " duplicate(s) skipped";
            if (!warnings.empty()) text += "; " + warnings;
            return text;
        };

        // Success: one event per created document, terminal at current == total.
        auto succeed = [&]() {
            checkpoint_now();
            const int count = static_cast<int>(created.size());
            const std::string message = summary(created.size());
            for (int i = 0; i < count; i++)
                events_.push(make_event(EventType::scan_done, created[static_cast<size_t>(i)], gen, i + 1, count,
                                        0, message));
        };

        // Failure or cancellation: report the documents that do exist with a
        // total of created + 1 so they are not terminal, then one terminal event.
        auto fail = [&](int code, std::string message) {
            checkpoint_now();
            if (!warnings.empty()) message += "; " + warnings;
            const int count = static_cast<int>(created.size());
            for (int i = 0; i < count; i++)
                events_.push(make_event(EventType::scan_done, created[static_cast<size_t>(i)], gen, i + 1,
                                        count + 1, 0, "PDF created"));
            events_.push(make_event(EventType::scan_done, 0, gen, count, count, code, message));
        };

        auto cancelled_message = [&]() {
            return "Scan cancelled; " + std::to_string(created.size()) + " document(s) created";
        };

        try {
            std::error_code ec;
            const fs::path tmp_dir = store_->files_root() / "tmp";
            fs::create_directories(tmp_dir, ec);
            if (ec) {
                fail(1, "Scan failed: cannot create " + tmp_dir.string() + ": " + ec.message());
                return;
            }

            // Stream the pages: each one is decoded, cleaned and appended to the
            // PDF as soon as its turn comes, so a 100-page batch holds one page
            // at a time instead of all of them (F4). Pages are written in order.
            // The pages render on a bounded fan-out: one thread per in-flight
            // page, capped by the budget so a batch cannot starve the rest of
            // the app. Each page stays serial internally, since the pool is
            // already busy across pages.
            const int page_threads = std::clamp(thread_budget() / 2, 1, 4);
            auto process_page = [&](int index) -> Result<Bitmap> {
                const auto& page = request.pages[static_cast<size_t>(index)];
                auto bitmap = load_image_rgba(page.path, cfg.limits.max_image_megapixels);
                if (!bitmap) return bitmap.status();
                // One page at a time keeps the pool to itself.
                const std::optional<SerialScope> serial =
                    page_threads > 1 ? std::optional<SerialScope>(std::in_place) : std::nullopt;
                if (auto st = process_image(*bitmap, page.ops, stop); !st) return st;
                return std::move(*bitmap);
            };

            auto open_writer = [&](PdfImageWriter& writer, int batch) {
                const fs::path temp = tmp_dir / ("scan-" + std::to_string(process_id()) + "-" +
                                                 std::to_string(gen) + "-" + std::to_string(batch) + "-" +
                                                 temp_token() + ".pdf");
                return std::make_pair(writer.open(request.build, temp), temp);
            };

            PdfImageWriter combined;
            fs::path combined_path;
            if (!request.pdfs_per_page) {
                auto opened = open_writer(combined, 0);
                if (!opened.first) { fail(1, "Scan failed: " + opened.first.message); return; }
                combined_path = opened.second;
            }
            ScopedTempFile remove_combined(combined_path);

            auto import_pdf = [&](PdfImageWriter& writer, const fs::path& temp, int batch) -> bool {
                Status written = writer.finish();
                if (!written) { fail(1, "Scan failed: " + written.message); return false; }
                if (stop.stop_requested()) {
                    fail(2, cancelled_message());
                    return false;
                }
                IngestOptions options;
                options.max_bytes = static_cast<uint64_t>(cfg.max_file_mb) * 1024 * 1024;
                options.limits = cfg.limits;
                IngestService ingest(*repo_, *store_);
                ImportOutcome outcome = ingest.import_one(temp, options, stop);
                if (outcome.kind == ImportOutcome::Kind::cancelled) { fail(2, cancelled_message()); return false; }
                if (outcome.kind == ImportOutcome::Kind::duplicate) {
                    skipped++;
                    return true;
                }
                if (outcome.kind != ImportOutcome::Kind::imported) {
                    fail(1, "Scan failed: " +
                                (outcome.error.empty() ? std::string("import failed") : outcome.error));
                    return false;
                }
                std::string title = request.title;
                if (request.pdfs_per_page) {
                    if (title.empty()) title = "Page";
                    title += " " + std::to_string(created.size() + 1);
                }
                if (!title.empty()) {
                    DocPatch patch;
                    patch.title = title;
                    if (auto st = repo_->update_document(outcome.document_id, patch); !st)
                        add_warning("title update failed: " + st.message);
                }
                if (request.category_id) {
                    if (auto st = assign_category(outcome.document_id, request.category_id); !st)
                        add_warning("category update failed: " + st.message);
                }
                if (!request.tags.empty()) {
                    if (auto st = repo_->set_tags(outcome.document_id, request.tags); !st)
                        add_warning("tag update failed: " + st.message);
                }
                queue_followups(outcome.document_id, outcome.mime);
                created.push_back(outcome.document_id);
                (void)batch;
                return true;
            };

            PdfImageWriter single;
            fs::path single_path;
            int single_batch = 0;
            // Pages render ahead of the writer in a window of `page_threads`,
            // and the writer still consumes them in page order. A window keeps
            // the cores busy across pages without holding more than a few
            // full-resolution bitmaps in memory.
            std::vector<std::future<Result<Bitmap>>> pending;
            auto start_page = [&](int index) {
                pending.push_back(std::async(std::launch::async, [&, index] { return process_page(index); }));
            };
            auto take_page = [&](int index) -> Result<Bitmap> {
                auto result = pending.front().get();
                pending.erase(pending.begin());
                if (result && index + page_threads < page_count) start_page(index + page_threads);
                return result;
            };
            for (int i = 0; i < page_count && i < page_threads; i++) start_page(i);
            for (int i = 0; i < page_count; i++) {
                if (stop.stop_requested()) { fail(2, cancelled_message()); return; }
                events_.push(make_event(EventType::scan_progress, 0, gen, i + 1, progress_total, 0,
                                        "Processing " + request.pages[static_cast<size_t>(i)].path.filename().string()));
                auto result = take_page(i);
                if (!result) {
                    const bool cancelled = result.status().code == Error::cancelled || stop.stop_requested();
                    fail(cancelled ? 2 : 1,
                         cancelled ? cancelled_message() : "Scan failed: " + result.status().message);
                    return;
                }

                if (request.pdfs_per_page) {
                    auto opened = open_writer(single, single_batch++);
                    if (!opened.first) { fail(1, "Scan failed: " + opened.first.message); return; }
                    single_path = opened.second;
                    ScopedTempFile remove_single(single_path);
                    if (auto st = single.add_page(*result); !st) { fail(1, "Scan failed: " + st.message); return; }
                    events_.push(make_event(EventType::scan_progress, 0, gen, page_count + i + 1,
                                            progress_total, 0, "Writing PDF " + std::to_string(i + 1)));
                    if (!import_pdf(single, single_path, i)) return;
                    remove_single.dismiss();
                } else {
                    if (auto st = combined.add_page(*result); !st) { fail(1, "Scan failed: " + st.message); return; }
                }
            }
            if (!request.pdfs_per_page) {
                events_.push(make_event(EventType::scan_progress, 0, gen, page_count + 1, progress_total, 0,
                                        "Writing the PDF"));
                if (!import_pdf(combined, combined_path, 0)) return;
                remove_combined.dismiss();
            }

            if (created.empty()) {
                if (skipped) {
                    checkpoint_now();
                    std::string message = "Every page already exists in the library";
                    if (!warnings.empty()) message += "; " + warnings;
                    events_.push(make_event(EventType::scan_done, 0, gen, 0, 0, 3, message));
                    return;
                }
                fail(1, "Scan failed: no document was created");
                return;
            }
            succeed();
        } catch (const std::exception& e) {
            fail(1, "Scan failed: " + std::string(e.what()));
        } catch (...) {
            fail(1, "Scan failed");
        }
    }, [this, gen, started] {
        if (started->load()) return;
        events_.push(make_event(EventType::scan_done, 0, gen, 0, 0, 2, "Scan cancelled"));
    });
    return gen;
}

uint64_t Library::save_image_edit(int64_t document_id, const ImageOps& ops) {
    uint64_t gen = next_generation_.fetch_add(1);
    if (!open_ || !jobs_ || !repo_ || !store_ || document_id <= 0) return 0;
    const LibraryConfig cfg = config_snapshot();
    auto source = repo_->get_document(document_id);
    if (!source || !mime_is_image(source->mime)) return 0;
    const std::string title = source->title + " (edited)";
    const std::vector<std::string> tags = source->tags;
    const std::optional<int64_t> category = source->category_id;

    jobs_->post("edit-image:" + std::to_string(gen),
                [this, document_id, ops, gen, cfg, title, tags, category](std::stop_token stop) {
        auto fail = [&](int code, std::string message) {
            events_.push(make_event(EventType::ingest_done, 0, gen, 0, 0, code, std::move(message)));
        };
        try {
            const fs::path original = original_path(document_id);
            if (original.empty()) { fail(1, "The stored image is missing"); return; }
            auto bitmap = load_image_rgba(original, cfg.limits.max_image_megapixels);
            if (!bitmap) { fail(1, "Could not read the image: " + bitmap.status().message); return; }
            if (auto st = process_image(*bitmap, ops, stop); !st) {
                fail(st.code == Error::cancelled ? 2 : 1,
                     st.code == Error::cancelled ? "Edit cancelled" : st.message);
                return;
            }
            if (stop.stop_requested()) { fail(2, "Edit cancelled"); return; }

            std::error_code ec;
            const fs::path tmp_dir = store_->files_root() / "tmp";
            fs::create_directories(tmp_dir, ec);
            if (ec) { fail(1, "Cannot create " + tmp_dir.string() + ": " + ec.message()); return; }
            const fs::path temp = tmp_dir / ("edit-" + std::to_string(process_id()) + "-" +
                                             std::to_string(gen) + "-" + temp_token() + ".png");
            ScopedTempFile remove_temp(temp);
            if (!write_png_file(temp, *bitmap)) { fail(1, "Could not encode the edited image"); return; }

            IngestOptions options;
            options.max_bytes = static_cast<uint64_t>(cfg.max_file_mb) * 1024 * 1024;
            options.limits = cfg.limits;
            IngestService ingest(*repo_, *store_);
            ImportOutcome outcome = ingest.import_one(temp, options, stop);
            remove_temp.dismiss();
            if (outcome.kind == ImportOutcome::Kind::cancelled) { fail(2, "Edit cancelled"); return; }
            if (outcome.kind == ImportOutcome::Kind::duplicate) {
                fail(3, "The edited image is identical to an existing document");
                return;
            }
            if (outcome.kind != ImportOutcome::Kind::imported) {
                fail(1, "Could not save the edited image: " +
                            (outcome.error.empty() ? std::string("import failed") : outcome.error));
                return;
            }
            DocPatch patch;
            patch.title = title;
            repo_->update_document(outcome.document_id, patch);
            if (category) assign_category(outcome.document_id, category);
            if (!tags.empty()) repo_->set_tags(outcome.document_id, tags);
            queue_followups(outcome.document_id, outcome.mime);
            repo_->checkpoint();
            events_.push(make_event(EventType::ingest_done, outcome.document_id, gen, 1, 1, 0,
                                    "Edited image saved"));
        } catch (const std::exception& e) {
            fail(1, "Could not save the edited image: " + std::string(e.what()));
        } catch (...) {
            fail(1, "Could not save the edited image");
        }
    });
    return gen;
}
}  // namespace jocasta
