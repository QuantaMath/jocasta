// Replace-in-place edit recipes: canonical JSON, revision files and a capped
// history. Pure filesystem + JSON text, no database and no image math.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "common.h"
#include "imaging/process.h"

namespace jocasta {

// One ordered processing stage. Unknown names survive a read/write round trip
// so an older build cannot silently drop a newer build's settings.
struct EditStage {
    std::string name;                       // orient | autopage | shadow | enhance | mode | rotate | crop | ...
    std::string enabled = "true";
    std::string params_json = "{}";         // canonical object body, no braces

    bool is(std::string_view other) const { return name == other; }
    bool on() const { return enabled != "false"; }
};

struct EditRecipe {
    int version = 1;
    std::vector<EditStage> stages;

    const EditStage* find(std::string_view name) const;
    EditStage* find(std::string_view name);
    // Replaces the stage in place or appends it at the end.
    void set(const EditStage& stage);
};

// Canonical JSON. The same recipe always serializes to the same bytes, so the
// hash is a valid cache key.
std::string recipe_to_json(const EditRecipe& recipe);
Result<EditRecipe> recipe_from_json(std::string_view json);

// The legacy image ops, expressed as a recipe. Keeps old callers working and
// gives the CLI one code path.
EditRecipe recipe_from_image_ops(const ImageOps& ops);
ImageOps image_ops_from_recipe(const EditRecipe& recipe);

// Stable names for the output modes, used by the recipe and the CLI.
const char* output_mode_name(OutputMode mode);
OutputMode output_mode_from_name(std::string_view name);

// A minimal JSON reader for the flat objects the recipe uses. Numbers and
// strings only; returns nullopt on malformed input.
std::optional<std::string> json_field(std::string_view object, std::string_view key);

// Historical revisions, newest first. `revision` is the value stored in the
// documents table; the render lives at <dir>/<revision>.png.
struct EditRevision {
    int64_t revision = 0;
    std::string recipe_json;
};

class RecipeStore {
public:
    explicit RecipeStore(std::filesystem::path derived_root) : root_(std::move(derived_root)) {}

    std::filesystem::path document_dir(int64_t document_id) const;
    std::filesystem::path render_path(int64_t document_id, int64_t revision) const;
    std::filesystem::path history_path(int64_t document_id) const;

    // Writes the render atomically (tmp + rename). The bytes are already
    // encoded PNG, so a Unicode path never reaches a narrow fopen.
    Status write_render(int64_t document_id, int64_t revision, const std::vector<uint8_t>& png);
    Status write_png(int64_t document_id, int64_t revision, int width, int height,
                     const std::vector<uint8_t>& rgba);
    Status remove_render(int64_t document_id, int64_t revision);
    Status remove_document(int64_t document_id);

    // Reads every kept revision, newest first. A missing file is an empty list.
    Result<std::vector<EditRevision>> history(int64_t document_id);
    // Inserts `entry` at the front and drops anything past `keep`.
    Status push_history(int64_t document_id, const EditRevision& entry, size_t keep = 10);
    bool has_render(int64_t document_id, int64_t revision) const;

private:
    std::filesystem::path root_;
};

}  // namespace jocasta
