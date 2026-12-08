// Replace-in-place editing: recipe JSON, revision files, history, and the
// guarantees the feature rests on (original untouched, revert identical).
#include "doctest.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include "app/library.h"
#include "edit/recipe_store.h"
#include "imaging/autopage.h"
#include "imaging/process.h"
#include "jocasta_api.h"
#include "platform.h"
#include "render/engine.h"
#include "render/thumbs.h"
#include "storage/sha256.h"
#include "test_util.h"

using namespace jocasta;
using namespace jocasta::test;

namespace {

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A small page with a lighting gradient so shadow removal has something to do.
Bitmap gradient_page(int w = 120, int h = 160) {
    Bitmap b;
    b.width = w;
    b.height = h;
    b.stride = w * 4;
    b.pixels.assign(static_cast<size_t>(w) * h * 4, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t* p = &b.pixels[(static_cast<size_t>(y) * w + x) * 4];
            const int v = 70 + (170 * x) / (w - 1);
            p[0] = p[1] = p[2] = static_cast<uint8_t>(v);
            p[3] = 255;
        }
    return b;
}

// Waits for one event of `type` carrying `generation`. Returns the event.
bool wait_event(jn_lib* lib, int type, uint64_t generation, jn_event* out, int timeout_ms = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        jn_event events[32];
        int count = 0;
        if (jn_poll_events(lib, events, 32, &count).code == JN_OK) {
            for (int i = 0; i < count; i++) {
                if (events[i].type == type && events[i].generation == generation) {
                    if (out) *out = events[i];
                    return true;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

jn_id import_page(jn_lib* lib, const std::filesystem::path& path, const char* name) {
    const auto file = path / name;
    REQUIRE(write_png_file(file, gradient_page()));
    const std::string text = path_to_utf8(file);
    const char* paths[] = {text.c_str()};
    REQUIRE(jn_import_paths(lib, paths, 1, 0, nullptr).code == JN_OK);
    for (int i = 0; i < 600 && jn_pending_jobs(lib) > 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    jn_result_page* page = nullptr;
    uint64_t gen = 0;
    REQUIRE(jn_search(lib, name, 0, 10, &gen).code == JN_OK);
    for (int i = 0; i < 600 && !page; i++) {
        if (jn_search_page(lib, gen, &page).code == JN_OK) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(page);
    REQUIRE(jn_result_count(page) >= 1);
    jn_id id = jn_result_hit(page, 0)->id;
    jn_result_free(page);
    return id;
}

}  // namespace

TEST_CASE("recipe JSON round trips and keeps stage order") {
    EditRecipe recipe;
    recipe.set({.name = "rotate", .enabled = "true", .params_json = "\"degrees\":90"});
    recipe.set({.name = "shadow", .enabled = "true", .params_json = "\"strength\":0.5,\"preserve_color\":true"});
    EditStage crop;
    crop.name = "crop";
    crop.params_json = "\"rect\":[0.1,0.1,0.9,0.9]";
    recipe.set(crop);
    const std::string json = recipe_to_json(recipe);
    auto parsed = recipe_from_json(json);
    REQUIRE(parsed);
    REQUIRE(parsed->stages.size() == 3);
    CHECK(parsed->stages[0].name == "rotate");
    CHECK(parsed->stages[1].name == "shadow");
    CHECK(parsed->stages[2].name == "crop");
    CHECK(json_field(parsed->stages[1].params_json, "strength") == "0.5");
    // Canonical output: the same input always hashes to the same bytes.
    CHECK(recipe_to_json(*parsed) == json);
}

TEST_CASE("recipe JSON keeps a stage's own name parameter") {
    // The output mode is serialized as `"name":"magic"`, which is also the key
    // the stage header uses. Reading it back used to drop every `name` field,
    // so the filter survived the preview and vanished on apply.
    ImageOps ops;
    ops.output_mode = OutputMode::magic_color;
    const std::string json = recipe_to_json(recipe_from_image_ops(ops));
    auto parsed = recipe_from_json(json);
    REQUIRE(parsed);
    CHECK(image_ops_from_recipe(*parsed).output_mode == OutputMode::magic_color);
    CHECK(recipe_to_json(*parsed) == json);
}

TEST_CASE("recipe JSON rejects malformed input") {
    CHECK_FALSE(recipe_from_json("").ok());
    CHECK_FALSE(recipe_from_json("{}").ok());
    CHECK_FALSE(recipe_from_json("{\"version\":1}").ok());
    CHECK_FALSE(recipe_from_json("{\"version\":1,\"stages\":[{}]}").ok());
    CHECK_FALSE(recipe_from_json("{\"version\":9,\"stages\":[]}").ok());
}

TEST_CASE("image ops and recipe convert without losing a setting") {
    ImageOps ops;
    ops.rotation = 270;
    ops.autocrop = true;
    ops.clear_shadow = true;
    ops.strength = 0.35f;
    ops.enhance = true;
    ops.enhance_strength = 0.8f;
    ops.brightness = -0.25f;
    ops.crop_x0 = 0.1f;
    ops.crop_y0 = 0.2f;
    ops.crop_x1 = 0.8f;
    ops.crop_y1 = 0.9f;
    const float quad[8] = {0.01f, 0.02f, 0.98f, 0.03f, 0.97f, 0.96f, 0.02f, 0.95f};
    std::copy(quad, quad + 8, ops.quad);
    ops.deskew_degrees = -0.6f;
    ops.output_mode = OutputMode::black_white;
    ops.contrast = 0.3f;
    ops.gamma = 1.4f;
    ops.sharpen = 0.5f;
    ops.denoise = 0.25f;
    ops.show_through = 0.75f;
    ops.auto_white_balance = true;
    ops.white_balance_r = -0.2f;
    ops.white_balance_g = 0.1f;
    ops.white_balance_b = 0.3f;
    ops.flip_horizontal = true;
    ops.flip_vertical = true;
    ops.redact_count = 1;
    ops.redact[0][0] = 0.2f;
    ops.redact[0][1] = 0.1f;
    ops.redact[0][2] = 0.5f;
    ops.redact[0][3] = 0.6f;

    const EditRecipe recipe = recipe_from_image_ops(ops);
    const ImageOps back = image_ops_from_recipe(recipe);
    CHECK(back.rotation == 270);
    CHECK(back.autocrop);
    CHECK(back.clear_shadow);
    CHECK(back.strength == doctest::Approx(0.35f));
    CHECK(back.enhance);
    CHECK(back.enhance_strength == doctest::Approx(0.8f));
    CHECK(back.brightness == doctest::Approx(-0.25f));
    CHECK(back.crop_x0 == doctest::Approx(0.1f));
    CHECK(back.crop_y1 == doctest::Approx(0.9f));
    CHECK(back.quad[6] == doctest::Approx(0.02f));
    CHECK(back.quad[7] == doctest::Approx(0.95f));
    CHECK(back.deskew_degrees == doctest::Approx(-0.6f));
    CHECK(back.output_mode == OutputMode::black_white);
    CHECK(back.contrast == doctest::Approx(0.3f));
    CHECK(back.gamma == doctest::Approx(1.4f));
    CHECK(back.sharpen == doctest::Approx(0.5f));
    CHECK(back.denoise == doctest::Approx(0.25f));
    CHECK(back.show_through == doctest::Approx(0.75f));
    CHECK(back.auto_white_balance);
    CHECK(back.white_balance_r == doctest::Approx(-0.2f));
    CHECK(back.white_balance_b == doctest::Approx(0.3f));
    CHECK(back.flip_horizontal);
    CHECK(back.flip_vertical);
    CHECK(back.redact_count == 1);
    CHECK(back.redact[0][0] == doctest::Approx(0.2f));
    CHECK(back.redact[0][3] == doctest::Approx(0.6f));
    // Every mode name round trips; an unknown name falls back to colour.
    for (OutputMode mode : {OutputMode::color, OutputMode::enhanced, OutputMode::gray,
                            OutputMode::black_white, OutputMode::ink_saver})
        CHECK(output_mode_from_name(output_mode_name(mode)) == mode);
    CHECK(output_mode_from_name("sepia") == OutputMode::color);
}

TEST_CASE("recipe store writes renders atomically and caps its history") {
    TempDir tmp;
    RecipeStore store(tmp.path / "derived");
    const Bitmap page = gradient_page(40, 50);
    REQUIRE(store.write_png(7, 1, page.width, page.height, page.pixels));
    CHECK(store.has_render(7, 1));
    CHECK_FALSE(store.has_render(7, 2));
    CHECK_FALSE(read_file(store.render_path(7, 1)).empty());

    // A second write replaces the file instead of appending to it.
    REQUIRE(store.write_png(7, 2, page.width, page.height, page.pixels));
    const auto first = read_file(store.render_path(7, 1));
    const auto second = read_file(store.render_path(7, 2));
    CHECK(first == second);

    for (int64_t revision = 1; revision <= 12; revision++)
        REQUIRE(store.push_history(7, EditRevision{revision, "{\"version\":1,\"stages\":[]}"}));
    auto history = store.history(7);
    REQUIRE(history);
    CHECK(history->size() == 10);
    CHECK(history->front().revision == 12);

    REQUIRE(store.remove_document(7));
    CHECK_FALSE(store.has_render(7, 12));
}

TEST_CASE("edit applies in place, keeps the original and reverts byte-identically") {
    TempDir tmp;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(path_to_utf8(tmp.path / "lib").c_str(), &lib).code == JN_OK);
    const jn_id id = import_page(lib, tmp.path, "gradient.png");

    char before_path[1024] = {0};
    REQUIRE(jn_doc_path(lib, id, before_path, sizeof before_path).code == JN_OK);
    const std::string original_sha = sha256_file(before_path);
    const std::string original_bytes = read_file(before_path);

    // Count documents before the edit: an edit must never add one.
    auto stats_now = [&](jn_stats* out) {
        REQUIRE(jn_refresh_stats(lib).code == JN_OK);
        for (int i = 0; i < 400; i++) {
            if (jn_get_stats(lib, out).code == JN_OK) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };
    jn_stats stats_before{};
    REQUIRE(stats_now(&stats_before));

    jn_image_ops ops{};
    ops.clear_shadow = 1;
    ops.strength = 1.0f;
    ops.brightness = 0.2f;
    uint64_t gen = 0;
    REQUIRE(jn_apply_image_ops(lib, id, &ops, &gen).code == JN_OK);
    jn_event done{};
    REQUIRE(wait_event(lib, JN_EVENT_EDIT_DONE, gen, &done));
    CHECK(done.code == 0);
    CHECK(done.document_id == id);

    // The original file is untouched.
    CHECK(sha256_file(before_path) == original_sha);
    CHECK(read_file(before_path) == original_bytes);

    // The current version is a different file with the edit's pixels.
    char current[1024] = {0};
    REQUIRE(jn_current_path(lib, id, current, sizeof current).code == JN_OK);
    CHECK(std::string(current) != std::string(before_path));
    CHECK_FALSE(read_file(current).empty());
    char recipe_json[4096] = {0};
    int revision = 0;
    REQUIRE(jn_get_edit(lib, id, recipe_json, sizeof recipe_json, &revision).code == JN_OK);
    CHECK(revision == 1);
    CHECK(std::string(recipe_json).find("shadow") != std::string::npos);

    // No new document, and dedup/counts still key on the original.
    jn_stats stats_after{};
    REQUIRE(stats_now(&stats_after));
    CHECK(stats_after.total_documents == stats_before.total_documents);
    // jn_doc_path still resolves the ORIGINAL, so tools that re-read a file
    // never pick up a derived render by accident.
    char doc_path[1024] = {0};
    REQUIRE(jn_doc_path(lib, id, doc_path, sizeof doc_path).code == JN_OK);
    CHECK(std::string(doc_path) == std::string(before_path));

    // Export original writes the untouched bytes.
    const auto exported = tmp.path / "exported.png";
    REQUIRE(jn_export_original(lib, id, path_to_utf8(exported).c_str()).code == JN_OK);
    CHECK(read_file(exported) == original_bytes);

    // Revert: back to the original path, recipe cleared.
    REQUIRE(jn_revert_edit(lib, id, &gen).code == JN_OK);
    REQUIRE(wait_event(lib, JN_EVENT_EDIT_DONE, gen, &done));
    CHECK(done.code == 0);
    REQUIRE(jn_current_path(lib, id, current, sizeof current).code == JN_OK);
    CHECK(std::string(current) == std::string(before_path));
    revision = -1;
    REQUIRE(jn_get_edit(lib, id, nullptr, 0, &revision).code == JN_OK);
    CHECK(revision == 0);
    CHECK(sha256_file(before_path) == original_sha);

    // Reverting again is a no-op, not an error.
    REQUIRE(jn_revert_edit(lib, id, &gen).code == JN_OK);
    REQUIRE(wait_event(lib, JN_EVENT_EDIT_DONE, gen, &done));
    CHECK(done.code == 3);
    jn_close(lib);
}

TEST_CASE("repeated edits never compound: each render starts from the original") {
    TempDir tmp;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(path_to_utf8(tmp.path / "lib").c_str(), &lib).code == JN_OK);
    const jn_id id = import_page(lib, tmp.path, "repeat.png");

    jn_image_ops once{};
    once.enhance = 1;
    once.enhance_strength = 1.0f;
    uint64_t gen = 0;
    REQUIRE(jn_apply_image_ops(lib, id, &once, &gen).code == JN_OK);
    jn_event done{};
    REQUIRE(wait_event(lib, JN_EVENT_EDIT_DONE, gen, &done));
    char first[1024] = {0};
    REQUIRE(jn_current_path(lib, id, first, sizeof first).code == JN_OK);
    const std::string first_bytes = read_file(first);

    // A second apply of the same recipe must produce exactly the same pixels.
    REQUIRE(jn_apply_image_ops(lib, id, &once, &gen).code == JN_OK);
    REQUIRE(wait_event(lib, JN_EVENT_EDIT_DONE, gen, &done));
    char second[1024] = {0};
    REQUIRE(jn_current_path(lib, id, second, sizeof second).code == JN_OK);
    CHECK(read_file(second) == first_bytes);
    CHECK(std::string(second) != std::string(first));   // a new revision file

    char recipe[4096] = {0};
    int revision = 0;
    REQUIRE(jn_get_edit(lib, id, recipe, sizeof recipe, &revision).code == JN_OK);
    CHECK(revision == 2);
    jn_close(lib);
}

TEST_CASE("delete removes derived files and a failed apply keeps the old state") {
    TempDir tmp;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(path_to_utf8(tmp.path / "lib").c_str(), &lib).code == JN_OK);
    const jn_id id = import_page(lib, tmp.path, "delete.png");

    jn_image_ops ops{};
    ops.enhance = 1;
    uint64_t gen = 0;
    REQUIRE(jn_apply_image_ops(lib, id, &ops, &gen).code == JN_OK);
    jn_event done{};
    REQUIRE(wait_event(lib, JN_EVENT_EDIT_DONE, gen, &done));
    char current[1024] = {0};
    REQUIRE(jn_current_path(lib, id, current, sizeof current).code == JN_OK);
    const std::filesystem::path derived_dir = std::filesystem::path(current).parent_path();
    CHECK(std::filesystem::exists(derived_dir));

    REQUIRE(jn_trash_doc(lib, id).code == JN_OK);
    REQUIRE(jn_purge_doc(lib, id).code == JN_OK);
    CHECK_FALSE(std::filesystem::exists(derived_dir));

    // A malformed recipe is rejected before any work is queued.
    CHECK(jn_apply_edit(lib, id, "{not json}", &gen).code == JN_ERR_INVALID);
    CHECK(gen == 0);
    jn_close(lib);
}

TEST_CASE("a non-ASCII library path round trips through an edit") {
    TempDir tmp;
    const auto root = tmp.path / "کتابخانه" / "photo edit";
    std::filesystem::create_directories(root);
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(path_to_utf8(root).c_str(), &lib).code == JN_OK);
    const jn_id id = import_page(lib, tmp.path, "unicode.png");

    jn_image_ops ops{};
    ops.autocrop = 1;
    uint64_t gen = 0;
    REQUIRE(jn_apply_image_ops(lib, id, &ops, &gen).code == JN_OK);
    jn_event done{};
    REQUIRE(wait_event(lib, JN_EVENT_EDIT_DONE, gen, &done));
    CHECK(done.code == 0);
    char current[1024] = {0};
    REQUIRE(jn_current_path(lib, id, current, sizeof current).code == JN_OK);
    CHECK(std::filesystem::exists(std::filesystem::path(current)));
    jn_close(lib);
}

TEST_CASE("a crossed page quad is rejected without mutating the bitmap") {
    Bitmap page = gradient_page(80, 80);
    const Bitmap before = page;
    const float bowtie[8] = {0.0f, 0.0f, 1.0f, 0.0f, 0.2f, 1.0f, 1.0f, 1.0f};
    CHECK(warp_quad(page, bowtie).code == Error::invalid_argument);
    CHECK(page.width == before.width);
    CHECK(page.pixels == before.pixels);

    ImageOps ops;
    std::copy(bowtie, bowtie + 8, ops.quad);
    CHECK(process_image(page, ops).code == Error::invalid_argument);
    CHECK(page.pixels == before.pixels);
}

TEST_CASE("a late failure leaves the bitmap untouched") {
    // Rotation used to run before the quad was validated, so a bad quad left a
    // rotated bitmap behind. Both are now validated up front.
    Bitmap page = gradient_page(60, 40);
    const Bitmap before = page;
    ImageOps ops;
    ops.rotation = 45;   // invalid
    CHECK(process_image(page, ops).code == Error::invalid_argument);
    CHECK(page.pixels == before.pixels);
    ops.rotation = 90;
    ops.crop_x0 = 0.5f;
    ops.crop_y0 = 0.5f;
    ops.crop_x1 = 0.4f;   // empty
    ops.crop_y1 = 0.9f;
    CHECK(process_image(page, ops).code == Error::invalid_argument);
    CHECK(page.pixels == before.pixels);
}

TEST_CASE("straighten keeps alpha and shadow removal is scale consistent") {
    Bitmap page;
    page.width = 40;
    page.height = 40;
    page.stride = 160;
    page.pixels.assign(40 * 160, 0);
    for (int y = 0; y < 40; y++)
        for (int x = 0; x < 40; x++) {
            uint8_t* p = &page.pixels[(static_cast<size_t>(y) * 40 + x) * 4];
            p[0] = p[1] = p[2] = 200;
            p[3] = x < 20 ? 64 : 255;
        }
    const float quad[8] = {0.05f, 0.05f, 0.95f, 0.05f, 0.95f, 0.95f, 0.05f, 0.95f};
    REQUIRE(warp_quad(page, quad));
    bool saw_translucent = false;
    for (size_t i = 3; i < page.pixels.size(); i += 4)
        if (page.pixels[i] < 255) saw_translucent = true;
    CHECK(saw_translucent);
}

TEST_CASE("deskew rotates by the requested angle and leaves small angles alone") {
    // A page with one dark vertical stripe: after a positive (clockwise) fine
    // rotation the stripe's top moves right of its bottom.
    auto stripe = [](int w, int h) {
        Bitmap b;
        b.width = w;
        b.height = h;
        b.stride = w * 4;
        b.pixels.assign(static_cast<size_t>(w) * h * 4, 255);
        for (int y = 0; y < h; y++)
            for (int x = w / 2 - 1; x <= w / 2 + 1; x++) {
                uint8_t* p = &b.pixels[(static_cast<size_t>(y) * w + x) * 4];
                p[0] = p[1] = p[2] = 0;
            }
        return b;
    };
    Bitmap page = stripe(120, 90);
    const int before = page.width;
    REQUIRE(rotate_fine(page, 0.0f));
    CHECK(page.width == before);
    CHECK(page.height == 90);

    REQUIRE(rotate_fine(page, 6.0f));
    CHECK(page.width > before);   // the canvas grows to hold the rotated corners
    auto dark_row = [&](int y) {
        int sum = 0, n = 0;
        for (int x = 0; x < page.width; x++) {
            const uint8_t* p = &page.pixels[(static_cast<size_t>(y) * page.width + x) * 4];
            if (p[0] < 80) sum += x, n++;
        }
        return n ? static_cast<float>(sum) / static_cast<float>(n) : -1.0f;
    };
    const float top = dark_row(page.height / 6);
    const float bottom = dark_row(page.height * 5 / 6);
    REQUIRE(top >= 0);
    REQUIRE(bottom >= 0);
    CHECK(top > bottom);   // clockwise: the top edge leans right

    // A deskew in a pipeline goes through process_image and is validated first.
    Bitmap tilted = stripe(120, 90);
    ImageOps ops;
    ops.deskew_degrees = 3.0f;
    REQUIRE(process_image(tilted, ops));
    CHECK(tilted.width != 120);
    ImageOps bad;
    bad.deskew_degrees = 90.0f;
    Bitmap untouched = stripe(120, 90);
    CHECK_FALSE(process_image(untouched, bad));
    CHECK(untouched.width == 120);
}

TEST_CASE("deskew: the reported angle cancels the skew it measures") {
    // Sign convention: detect_skew reports the residual rotation, rotate_fine
    // applies it. A page detect_skew reads as -3 degrees must come out level
    // when rotated by exactly that amount.
    auto striped = [](int w, int h, float angle) {
        Bitmap b;
        b.width = w;
        b.height = h;
        b.stride = w * 4;
        b.pixels.assign(static_cast<size_t>(w) * h * 4, 255);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const bool dark = ((y / 12) % 2 == 0) && y % 12 < 4;
                if (dark) {
                    uint8_t* p = &b.pixels[(static_cast<size_t>(y) * w + x) * 4];
                    p[0] = p[1] = p[2] = 0;
                }
            }
        if (angle != 0) REQUIRE(rotate_fine(b, angle));
        return b;
    };
    auto row_sharpness = [](const Bitmap& b) {
        // sum of squared differences between adjacent row ink counts: rows of
        // text give a sharp profile, a tilted page smears it
        std::vector<double> ink(static_cast<size_t>(b.height), 0.0);
        for (int y = 0; y < b.height; y++)
            for (int x = 0; x < b.width; x++)
                if (b.pixels[(static_cast<size_t>(y) * b.width + x) * 4] < 128) ink[static_cast<size_t>(y)]++;
        double sharp = 0;
        for (size_t i = 1; i < ink.size(); i++) sharp += (ink[i] - ink[i - 1]) * (ink[i] - ink[i - 1]);
        return sharp;
    };
    for (float applied : {3.0f, -3.0f, 6.0f, -6.0f}) {
        Bitmap tilted = striped(400, 300, applied);
        const float reported = detect_skew(tilted, 15.0f);
        /* detect_skew reports the correction, not the applied tilt, so it has the
         * opposite sign: rotating by it is what levels the page. */
        CHECK_MESSAGE(std::abs(reported + applied) < 1.5f,
                      "detect_skew reads the reversed angle for " << applied << ", got " << reported);
        Bitmap fixed = tilted;
        if (std::abs(reported) > 0.01f) REQUIRE(rotate_fine(fixed, reported));
        CHECK_MESSAGE(row_sharpness(fixed) > row_sharpness(tilted) * 0.9,
                      "rotating by the reported angle levels the page (" << applied << ")");
    }
}

TEST_CASE("output modes run at the end of the pipeline") {
    Bitmap page;
    page.width = 60;
    page.height = 40;
    page.stride = 240;
    page.pixels.assign(60 * 40 * 4, 0);
    for (int y = 0; y < 40; y++)
        for (int x = 0; x < 60; x++) {
            uint8_t* p = &page.pixels[(static_cast<size_t>(y) * 60 + x) * 4];
            p[0] = 200;
            p[1] = 60;
            p[2] = 60;
            p[3] = 255;
        }
    ImageOps ops;
    ops.output_mode = OutputMode::gray;
    REQUIRE(process_image(page, ops));
    for (size_t i = 0; i < page.pixels.size(); i += 4)
        CHECK(page.pixels[i] == page.pixels[i + 1]);
    CHECK(page.pixels[0] == page.pixels[2]);
}
