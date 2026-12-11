// Replace-in-place edit orchestration: render the recipe from the ORIGINAL,
// store the derived file, point the document at it, and invalidate every cache
// that may hold the previous version. Kept beside library.cpp so the
// composition root stays readable.
#include "app/library.h"

#include "platform.h"

#include <algorithm>
#include <exception>
#include <fstream>
#include <map>
#include <mutex>
#include <utility>

#include "imaging/load.h"
#include "ingest/mime_sniff.h"
#include "jobs/parallel.h"
#include "render/thumbs.h"
#include "storage/sha256.h"

namespace fs = std::filesystem;

namespace jocasta {
namespace {

std::string sha256_hex(const std::vector<uint8_t>& bytes) {
    Sha256 hash;
    if (!bytes.empty()) hash.update(bytes.data(), bytes.size());
    return Sha256::hex(hash.finish());
}

// The newest edit request per document owns publication, so an older job that
// finishes late cannot commit or announce over its replacement.
std::mutex edit_epoch_mu;
std::map<std::pair<const Library*, int64_t>, uint64_t> edit_epochs;

uint64_t begin_edit_epoch(const Library* library, int64_t document_id) {
    std::lock_guard lock(edit_epoch_mu);
    return ++edit_epochs[{library, document_id}];
}

template <typename Fn>
bool with_current_edit_epoch(const Library* library, int64_t document_id, uint64_t epoch, Fn&& fn) {
    std::lock_guard lock(edit_epoch_mu);
    auto it = edit_epochs.find({library, document_id});
    if (it == edit_epochs.end() || it->second != epoch) return false;
    fn();
    return true;
}

}  // namespace

uint64_t Library::apply_edit(int64_t document_id, EditRecipe recipe) {
    uint64_t gen = next_generation_.fetch_add(1);
    if (!open_ || !jobs_ || !repo_ || !store_ || !derived_) return 0;
    const LibraryConfig cfg = config_snapshot();
    const uint64_t epoch = begin_edit_epoch(this, document_id);
    jobs_->post("edit:" + std::to_string(document_id),
                [this, document_id, recipe = std::move(recipe), gen, epoch, cfg](std::stop_token stop) {
        auto fail = [&](int code, std::string message) {
            with_current_edit_epoch(this, document_id, epoch, [&] {
                events_.push(make_event(EventType::edit_done, document_id, gen, 0, 0, code,
                                        std::move(message)));
            });
        };
        try {
            auto doc = repo_->get_document(document_id);
            if (!doc) { fail(1, "The document is gone"); return; }
            if (!mime_is_image(doc->mime)) {
                fail(1, "Only images can be edited in place");
                return;
            }
            const fs::path original = store_->absolute(doc->rel_path);
            auto bitmap = load_image_rgba(original, cfg.limits.max_image_megapixels);
            if (!bitmap) { fail(1, bitmap.status().message); return; }
            if (stop.stop_requested()) { fail(2, "Edit cancelled"); return; }

            // Always render from the ORIGINAL: no generation loss on re-edit.
            const ImageOps ops = image_ops_from_recipe(recipe);
            if (auto st = process_image(*bitmap, ops, stop); !st) {
                fail(st.code == Error::cancelled ? 2 : 1, st.message);
                return;
            }
            if (stop.stop_requested()) { fail(2, "Edit cancelled"); return; }
            if (auto reserved = MemoryReservation(bitmap->bytes(), stop); !reserved.granted()) {
                fail(2, "Edit cancelled");
                return;
            }

            const std::string recipe_json = recipe_to_json(recipe);
            const int64_t revision = doc->edit_revision + 1;
            if (auto st = derived_->write_png(document_id, revision, bitmap->width, bitmap->height,
                                              bitmap->pixels); !st) {
                fail(1, st.message);
                return;
            }
            // Hash the rendered file so revert and thumbnail invalidation have
            // one stable key.
            std::vector<uint8_t> bytes;
            {
                std::ifstream in(derived_->render_path(document_id, revision), std::ios::binary);
                if (in) bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
            const std::string render_sha = sha256_hex(bytes);
            if (stop.stop_requested()) { fail(2, "Edit cancelled"); return; }
            Status edited;
            const bool current = with_current_edit_epoch(this, document_id, epoch, [&] {
                edited = repo_->set_edit(document_id, revision, recipe_json, render_sha, "image/png");
            });
            if (!current) return;
            if (!edited) {
                derived_->remove_render(document_id, revision);
                fail(1, "Could not record the edit: " + edited.message);
                return;
            }
            derived_->push_history(document_id, EditRevision{revision, recipe_json});
            repo_->audit("edit", document_id, recipe_json.substr(0, 200));

            invalidate_document(document_id);

            // Thumbnails and text now come from the current version. Failures
            // here are reported but never roll the edit back.
            std::string warning;
            fs::path render = derived_->render_path(document_id, revision);
            auto png = render_thumbnail_png("image/png", render, cfg.thumbnail_size, cfg.limits);
            if (png) {
                std::string body(reinterpret_cast<const char*>(png->data()), png->size());
                if (auto written = store_->write_thumbnail(doc->sha256, body); !written)
                    warning = written.status().message;
            } else {
                warning = png.status().message;
            }
            if (!warning.empty()) {
                fail(1, "The edit was saved, but its thumbnail failed: " + warning);
                return;
            }
            repo_->checkpoint();
            with_current_edit_epoch(this, document_id, epoch, [&] {
                events_.push(make_event(EventType::edit_done, document_id, gen, 0, 0, 0, "Edit applied"));
                events_.push(make_event(EventType::thumb_ready, document_id, 0, 0, 0, 0, {}));
            });
        } catch (const std::exception& e) {
            fail(1, std::string("The edit failed: ") + e.what());
        } catch (...) {
            fail(1, "The edit failed");
        }
    });
    return gen;
}

uint64_t Library::revert_edit(int64_t document_id) {
    uint64_t gen = next_generation_.fetch_add(1);
    if (!open_ || !jobs_ || !repo_ || !store_ || !derived_) return 0;
    const LibraryConfig cfg = config_snapshot();
    const uint64_t epoch = begin_edit_epoch(this, document_id);
    jobs_->post("edit:" + std::to_string(document_id),
                [this, document_id, gen, epoch, cfg](std::stop_token stop) {
        auto fail = [&](int code, std::string message) {
            with_current_edit_epoch(this, document_id, epoch, [&] {
                events_.push(make_event(EventType::edit_done, document_id, gen, 0, 0, code,
                                        std::move(message)));
            });
        };
        try {
            auto doc = repo_->get_document(document_id);
            if (!doc) { fail(1, "The document is gone"); return; }
            if (doc->edit_revision == 0) {
                with_current_edit_epoch(this, document_id, epoch, [&] {
                    events_.push(make_event(EventType::edit_done, document_id, gen, 0, 0, 3,
                                            "This document shows its original"));
                });
                return;
            }
            if (stop.stop_requested()) { fail(2, "Revert cancelled"); return; }
            Status cleared;
            const bool current = with_current_edit_epoch(this, document_id, epoch, [&] {
                cleared = repo_->clear_edit(document_id);
            });
            if (!current) return;
            if (!cleared) {
                fail(1, "Could not revert: " + cleared.message);
                return;
            }
            // The rendered files stay for the history; only the pointer moves.
            invalidate_document(document_id);
            const fs::path original = store_->absolute(doc->rel_path);
            auto png = render_thumbnail_png(doc->mime, original, cfg.thumbnail_size, cfg.limits);
            if (png) {
                std::string body(reinterpret_cast<const char*>(png->data()), png->size());
                if (auto written = store_->write_thumbnail(doc->sha256, body); !written) {
                    fail(1, "Reverted, but the thumbnail failed: " + written.status().message);
                    return;
                }
            } else {
                fail(1, "Reverted, but the thumbnail failed: " + png.status().message);
                return;
            }
            repo_->audit("revert", document_id, doc->title);
            repo_->checkpoint();
            with_current_edit_epoch(this, document_id, epoch, [&] {
                events_.push(make_event(EventType::edit_done, document_id, gen, 0, 0, 0,
                                        "Reverted to the original"));
                events_.push(make_event(EventType::thumb_ready, document_id, 0, 0, 0, 0, {}));
            });
        } catch (const std::exception& e) {
            fail(1, std::string("The revert failed: ") + e.what());
        } catch (...) {
            fail(1, "The revert failed");
        }
    });
    return gen;
}

Result<std::string> Library::edit_recipe(int64_t document_id, int64_t* revision) {
    if (!repo_) return Status::error(Error::conflict, "library is not open");
    auto doc = repo_->get_document(document_id);
    if (!doc) return doc.status();
    if (revision) *revision = doc->edit_revision;
    return doc->edit_recipe;
}

fs::path Library::current_path(int64_t document_id) {
    if (!repo_ || !store_) return {};
    auto doc = repo_->get_document(document_id);
    if (!doc) return {};
    if (doc->edit_revision > 0 && derived_) {
        const fs::path rendered = derived_->render_path(document_id, doc->edit_revision);
        std::error_code ec;
        if (fs::is_regular_file(rendered, ec)) return rendered;
    }
    return store_->absolute(doc->rel_path);
}

Status Library::export_original(int64_t document_id, const fs::path& out_path) {
    if (!repo_ || !store_) return Status::error(Error::conflict, "library is not open");
    auto doc = repo_->get_document(document_id);
    if (!doc) return doc.status();
    const fs::path source = store_->absolute(doc->rel_path);
    if (source.empty()) return Status::error(Error::not_found, "the original is missing");
    std::error_code ec;
    fs::copy_file(source, out_path, fs::copy_options::overwrite_existing, ec);
    if (ec) return Status::error(Error::io, "cannot export the original: " + ec.message());
    return {};
}

int64_t Library::document_for_file(const fs::path& path) {
    if (!repo_) return 0;
    std::ifstream in(path, std::ios::binary);
    if (!in) return 0;
    Sha256 hash;
    std::vector<char> buffer(1 << 16);
    while (in) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = in.gcount();
        if (got > 0) hash.update(buffer.data(), static_cast<size_t>(got));
    }
    auto found = repo_->find_by_sha(Sha256::hex(hash.finish()));
    return found ? *found : 0;
}

uint64_t Library::request_preview(std::string source_key, const fs::path& path, const ImageOps& ops, int max_side) {
    uint64_t gen = next_generation_.fetch_add(1);
    if (!open_ || !jobs_) return 0;
    {
        std::lock_guard lock(state_mu_);
        preview_generation_ = gen;
        preview_error_.clear();
    }
    const LibraryConfig cfg = config_snapshot();
    // The key makes a newer request for the same source replace the older one;
    // a stale result is then dropped by the generation check instead of
    // overwriting a newer texture.
    jobs_->post("preview:" + source_key,
                [this, path, ops, max_side, gen, cfg](std::stop_token stop) {
        if (stop.stop_requested()) return;
        auto bitmap = load_image_rgba(path, cfg.limits.max_image_megapixels);
        if (!bitmap) {
            std::lock_guard lock(state_mu_);
            if (preview_generation_ == gen) preview_error_ = bitmap.status().message;
            return;
        }
        if (stop.stop_requested()) return;
        if (max_side > 0 && (bitmap->width > max_side || bitmap->height > max_side)) {
            const float scale = static_cast<float>(max_side) /
                                static_cast<float>(std::max(bitmap->width, bitmap->height));
            *bitmap = resize_rgba(*bitmap, static_cast<int>(bitmap->width * scale),
                                  static_cast<int>(bitmap->height * scale));
        }
        if (auto st = process_image(*bitmap, ops, stop); !st) {
            std::lock_guard lock(state_mu_);
            if (preview_generation_ == gen) preview_error_ = st.message;
            return;
        }
        if (stop.stop_requested()) return;
        std::lock_guard lock(state_mu_);
        if (preview_generation_ != gen) return;   // a newer request already exists
        preview_result_ = std::make_shared<const Bitmap>(std::move(*bitmap));
        preview_done_generation_ = gen;
        preview_error_.clear();
    });
    return gen;
}

int Library::poll_preview(uint64_t generation, std::shared_ptr<const Bitmap>* out) {
    std::lock_guard lock(state_mu_);
    if (preview_done_generation_ == generation && preview_result_) {
        if (out) *out = preview_result_;
        return 0;
    }
    if (!preview_error_.empty() && preview_generation_ == generation) return 2;
    return 1;
}

Result<std::shared_ptr<const Bitmap>> Library::pyramid_source(const fs::path& path, int target_long_side) {
    // The pyramid is invalidated by document id, so it must be keyed by one.
    // A path that is not a stored document is decoded without the shared cache.
    uint64_t key = 0;
    if (repo_ && store_) {
        if (auto files = repo_->document_files()) {
            for (const FileRecord& file : *files) {
                if (!file.rel_path.empty() && store_->absolute(file.rel_path) == path) {
                    key = static_cast<uint64_t>(file.id);
                    break;
                }
                if (derived_ && path.parent_path() == derived_->document_dir(file.id)) {
                    key = static_cast<uint64_t>(file.id);
                    break;
                }
            }
        }
    }
    ImagePyramid transient;
    ImagePyramid& pyramid = key != 0 ? pyramid_ : transient;
    if (key != 0) {
        const int level = pyramid_level_for(4096, 4096, target_long_side);
        if (auto cached = pyramid_.level(key, level)) return cached;
    }
    auto bitmap = load_image_rgba(path, config_snapshot().limits.max_image_megapixels);
    if (!bitmap) return bitmap.status();
    const int want = pyramid_level_for(bitmap->width, bitmap->height, target_long_side);
    pyramid.set(key, std::move(*bitmap));
    auto level_bitmap = pyramid.level(key, want);
    if (!level_bitmap) return Status::error(Error::internal, "the image pyramid could not be built");
    return level_bitmap;
}

void Library::invalidate_document(int64_t document_id) {
    cache_.erase_document(document_id);
    if (derived_) pyramid_.erase(static_cast<uint64_t>(document_id));
    // Open tabs hold a viewer engine pointed at the old file. Dropping the
    // cached pages forces a reopen, which resolves current_path() again.
    {
        std::lock_guard lock(inflight_mu_);
        const std::string prefix = "render:" + std::to_string(document_id) + ":";
        for (auto it = inflight_.begin(); it != inflight_.end();) {
            if (it->first.rfind(prefix, 0) == 0) it = inflight_.erase(it);
            else ++it;
        }
        failed_renders_.clear();
    }
    if (jobs_) jobs_->cancel_prefix("render:" + std::to_string(document_id) + ":");
    // A preview of the old version must not be reused.
    {
        std::lock_guard lock(state_mu_);
        preview_generation_ = next_generation_.fetch_add(1);
        preview_result_.reset();
        preview_done_generation_ = 0;
        preview_error_.clear();
    }
}

}  // namespace jocasta
