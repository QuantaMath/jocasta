// Cross-feature integration tests: Persian localization, normalized tag
// identity, shared category assignment and restart persistence. The legacy C
// facade is the oracle; literals below are the values it actually returns.
#include "doctest.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "jocasta_api.h"
#include "test_util.h"

using namespace jocasta::test;

namespace {

constexpr int kPollAttempts = 6000;
constexpr int kPollSleepMs = 5;

void drain_jobs(jn_lib* lib, int timeout_ms = 30000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline && jn_pending_jobs(lib) > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollSleepMs));
}

// Imports one file and returns the document id from the import progress event.
// Returns 0 when the import did not finish or did not create a document.
jn_id import_document(jn_lib* lib, const std::filesystem::path& file) {
    const std::string path = jocasta::path_to_utf8(file);
    const char* paths[] = {path.c_str()};
    uint64_t batch = 0;
    if (jn_import_paths(lib, paths, 1, 0, &batch).code != JN_OK || batch == 0) return 0;

    jn_id id = 0;
    bool done = false;
    for (int i = 0; i < kPollAttempts && !done; i++) {
        jn_event events[32];
        int count = 0;
        if (jn_poll_events(lib, events, 32, &count).code != JN_OK) break;
        for (int k = 0; k < count; k++) {
            if (events[k].type == JN_EVENT_INGEST_PROGRESS && events[k].generation == batch &&
                events[k].code == 0 && events[k].document_id != 0)
                id = events[k].document_id;
            if (events[k].type == JN_EVENT_INGEST_DONE && events[k].generation == batch) done = true;
        }
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(kPollSleepMs));
    }
    if (!done) return 0;
    drain_jobs(lib);
    return id;
}

jn_result_page* search_page(jn_lib* lib, const char* query, jn_id category_id, jn_id tag_id,
                            const char* sort) {
    uint64_t generation = 0;
    if (jn_search_ex(lib, query, 0, 50, category_id, tag_id, sort, &generation).code != JN_OK)
        return nullptr;
    for (int i = 0; i < kPollAttempts; i++) {
        jn_result_page* page = nullptr;
        if (jn_search_page(lib, generation, &page).code == JN_OK) return page;
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollSleepMs));
    }
    return nullptr;
}

jn_result_page* filtered_search_page(jn_lib* lib, const char* query, const jn_search_filter* filter) {
    uint64_t generation = 0;
    if (jn_search_filtered(lib, query, 0, 50, filter, nullptr, &generation).code != JN_OK) return nullptr;
    for (int i = 0; i < kPollAttempts; i++) {
        jn_result_page* page = nullptr;
        if (jn_search_page(lib, generation, &page).code == JN_OK) return page;
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollSleepMs));
    }
    return nullptr;
}

const jn_hit* page_find(const jn_result_page* page, jn_id id) {
    for (int i = 0; i < jn_result_count(page); i++) {
        const jn_hit* hit = jn_result_hit(page, i);
        if (hit && hit->id == id) return hit;
    }
    return nullptr;
}

std::vector<std::string> split_tags(const char* text) {
    std::vector<std::string> out;
    const std::string joined = text ? text : "";
    size_t start = 0;
    while (start < joined.size()) {
        const size_t comma = joined.find(", ", start);
        if (comma == std::string::npos) {
            out.push_back(joined.substr(start));
            break;
        }
        out.push_back(joined.substr(start, comma - start));
        start = comma + 2;
    }
    return out;
}

const jn_tag* find_tag(const jn_tag* tags, int count, const char* name) {
    for (int i = 0; i < count; i++)
        if (std::string(tags[i].name) == name) return &tags[i];
    return nullptr;
}

const jn_tag* find_tag_id(const jn_tag* tags, int count, jn_id id) {
    for (int i = 0; i < count; i++)
        if (tags[i].id == id) return &tags[i];
    return nullptr;
}

int count_tag_id(const jn_tag* tags, int count, jn_id id) {
    int matches = 0;
    for (int i = 0; i < count; i++)
        if (tags[i].id == id) matches++;
    return matches;
}

bool contains_tag(const std::vector<std::string>& tags, const char* name) {
    return std::find(tags.begin(), tags.end(), std::string(name)) != tags.end();
}

}  // namespace

TEST_CASE("integration: Persian and mixed-script tags attach to a document and list") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "library").c_str(), &lib).code == JN_OK);

    const jn_id document_id = import_document(lib, data_path("sample.pdf"));
    REQUIRE(document_id != 0);

    jn_id persian_id = 0;
    jn_id mixed_id = 0;
    REQUIRE(jn_ensure_tag(lib, "کتاب", &persian_id).code == JN_OK);
    REQUIRE(persian_id > 0);
    REQUIRE(jn_ensure_tag(lib, "پروژه Alpha", &mixed_id).code == JN_OK);
    REQUIRE(mixed_id > 0);
    CHECK(persian_id != mixed_id);

    const char* names[] = {"کتاب", "پروژه Alpha"};
    REQUIRE(jn_set_tags(lib, document_id, names, 2).code == JN_OK);

    jn_doc doc{};
    REQUIRE(jn_get_doc(lib, document_id, &doc).code == JN_OK);
    const std::vector<std::string> attached = split_tags(doc.tags);
    REQUIRE(attached.size() == 2);
    CHECK(contains_tag(attached, "کتاب"));
    CHECK(contains_tag(attached, "پروژه Alpha"));

    jn_tag tags[16] = {};
    int count = 0;
    REQUIRE(jn_list_tags(lib, tags, 16, &count).code == JN_OK);
    CHECK(count == 2);

    const jn_tag* persian = find_tag(tags, count, "کتاب");
    REQUIRE(persian);
    CHECK(persian->id == persian_id);
    CHECK(std::string(persian->normalized_name) == "کتاب");
    CHECK(persian->document_count == 1);

    const jn_tag* mixed = find_tag(tags, count, "پروژه Alpha");
    REQUIRE(mixed);
    CHECK(mixed->id == mixed_id);
    CHECK(std::string(mixed->normalized_name) == "پروژه alpha");
    CHECK(mixed->document_count == 1);

    jn_close(lib);
}

TEST_CASE("integration: Persian tag search matches Persian and Arabic spellings") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "library").c_str(), &lib).code == JN_OK);

    const jn_id document_id = import_document(lib, data_path("sample.pdf"));
    REQUIRE(document_id != 0);

    jn_id persian_id = 0;
    REQUIRE(jn_ensure_tag(lib, "کتاب", &persian_id).code == JN_OK);
    const char* names[] = {"کتاب"};
    REQUIRE(jn_set_tags(lib, document_id, names, 1).code == JN_OK);

    // A plain text query for the Persian tag name finds the tagged document.
    jn_result_page* page = search_page(lib, "کتاب", 0, 0, "");
    REQUIRE(page);
    CHECK(jn_result_total(page) == 1);
    REQUIRE(page_find(page, document_id));
    jn_result_free(page);

    // The tag filter in jn_search_ex finds the same document.
    page = search_page(lib, "", 0, persian_id, "");
    REQUIRE(page);
    CHECK(jn_result_count(page) == 1);
    const jn_hit* hit = page_find(page, document_id);
    REQUIRE(hit);
    CHECK(contains_tag(split_tags(hit->tags), "کتاب"));
    jn_result_free(page);

    // Arabic Yeh (U+064A) and Arabic Kaf (U+0643) fold onto the Persian tag.
    char persian_norm[256] = {0};
    char arabic_norm[256] = {0};
    REQUIRE(jn_normalize_tag("کتاب", persian_norm, sizeof persian_norm).code == JN_OK);
    REQUIRE(jn_normalize_tag("كتاب", arabic_norm, sizeof arabic_norm).code == JN_OK);
    CHECK(std::string(persian_norm) == std::string(arabic_norm));

    jn_id arabic_kaf_id = 0;
    REQUIRE(jn_ensure_tag(lib, "كتاب", &arabic_kaf_id).code == JN_OK);
    CHECK(arabic_kaf_id == persian_id);

    // "كتابي" uses Arabic kaf and Arabic yeh; "کتابی" uses their Persian forms.
    jn_id persian_yeh_id = 0;
    jn_id arabic_yeh_id = 0;
    REQUIRE(jn_ensure_tag(lib, "کتابی", &persian_yeh_id).code == JN_OK);
    REQUIRE(jn_ensure_tag(lib, "كتابي", &arabic_yeh_id).code == JN_OK);
    CHECK(arabic_yeh_id == persian_yeh_id);
    CHECK(persian_yeh_id != persian_id);

    const char* both[] = {"کتاب", "کتابی"};
    REQUIRE(jn_set_tags(lib, document_id, both, 2).code == JN_OK);

    // The Arabic spelling of the query reaches the same document through FTS.
    page = search_page(lib, "كتاب", 0, 0, "");
    REQUIRE(page);
    REQUIRE(page_find(page, document_id));
    jn_result_free(page);

    // An Arabic-created id is a valid tag filter against the document.
    page = search_page(lib, "", 0, arabic_yeh_id, "");
    REQUIRE(page);
    REQUIRE(page_find(page, document_id));
    jn_result_free(page);

    jn_close(lib);
}

TEST_CASE("integration: multi-select search facets OR their ids and AND the facets") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "library").c_str(), &lib).code == JN_OK);

    const jn_id pdf = import_document(lib, data_path("sample.pdf"));
    const jn_id png = import_document(lib, data_path("photo.png"));
    const jn_id txt = import_document(lib, data_path("notes.txt"));
    REQUIRE(pdf != 0);
    REQUIRE(png != 0);
    REQUIRE(txt != 0);

    jn_id red = 0;
    jn_id blue = 0;
    REQUIRE(jn_ensure_tag(lib, "Red", &red).code == JN_OK);
    REQUIRE(jn_ensure_tag(lib, "Blue", &blue).code == JN_OK);
    const char* red_names[] = {"Red"};
    const char* blue_names[] = {"Blue"};
    REQUIRE(jn_set_tags(lib, pdf, red_names, 1).code == JN_OK);
    REQUIRE(jn_set_tags(lib, png, blue_names, 1).code == JN_OK);

    jn_id work = 0;
    jn_id other = 0;
    REQUIRE(jn_create_category(lib, "Work", 0, &work).code == JN_OK);
    REQUIRE(jn_create_category(lib, "Other", 0, &other).code == JN_OK);
    REQUIRE(jn_assign_category(lib, pdf, work).code == JN_OK);
    REQUIRE(jn_assign_category(lib, png, other).code == JN_OK);

    jn_id tag_ids[] = {red, blue};
    jn_search_filter filter{};
    filter.tag_ids = tag_ids;
    filter.tag_count = 2;
    jn_result_page* page = filtered_search_page(lib, "", &filter);
    REQUIRE(page);
    CHECK(jn_result_count(page) == 2);
    CHECK(page_find(page, pdf) != nullptr);
    CHECK(page_find(page, png) != nullptr);
    CHECK(page_find(page, txt) == nullptr);
    jn_result_free(page);

    jn_id work_id[] = {work};
    filter.category_ids = work_id;
    filter.category_count = 1;
    tag_ids[0] = red;
    tag_ids[1] = blue;
    page = filtered_search_page(lib, "", &filter);
    REQUIRE(page);
    CHECK(jn_result_count(page) == 1);
    CHECK(page_find(page, pdf) != nullptr);
    CHECK(page_find(page, png) == nullptr);
    jn_result_free(page);

    jn_id both_categories[] = {work, other};
    filter.category_ids = both_categories;
    filter.category_count = 2;
    jn_id only_blue[] = {blue};
    filter.tag_ids = only_blue;
    filter.tag_count = 1;
    page = filtered_search_page(lib, "", &filter);
    REQUIRE(page);
    CHECK(jn_result_count(page) == 1);
    CHECK(page_find(page, png) != nullptr);
    CHECK(page_find(page, pdf) == nullptr);
    jn_result_free(page);

    jn_close(lib);
}

TEST_CASE("integration: Arabic and Persian spellings share one tag identity") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "library").c_str(), &lib).code == JN_OK);

    jn_id arabic_id = 0;
    jn_id persian_id = 0;
    REQUIRE(jn_ensure_tag(lib, "كتاب", &arabic_id).code == JN_OK);
    REQUIRE(jn_ensure_tag(lib, "کتاب", &persian_id).code == JN_OK);
    CHECK(arabic_id == persian_id);

    jn_id arabic_yeh_id = 0;
    jn_id persian_yeh_id = 0;
    REQUIRE(jn_ensure_tag(lib, "كتابي", &arabic_yeh_id).code == JN_OK);
    REQUIRE(jn_ensure_tag(lib, "کتابی", &persian_yeh_id).code == JN_OK);
    CHECK(arabic_yeh_id == persian_yeh_id);
    CHECK(arabic_id != arabic_yeh_id);

    jn_tag tags[16] = {};
    int count = 0;
    REQUIRE(jn_list_tags(lib, tags, 16, &count).code == JN_OK);
    // Two identities, not four spellings.
    CHECK(count == 2);
    CHECK(count_tag_id(tags, count, arabic_id) == 1);
    CHECK(count_tag_id(tags, count, arabic_yeh_id) == 1);

    // The first spelling supplies the display name; the normalized key folds
    // it to the Persian form used for matching.
    const jn_tag* tag = find_tag_id(tags, count, arabic_id);
    REQUIRE(tag);
    CHECK(std::string(tag->name) == "كتاب");
    CHECK(std::string(tag->normalized_name) == "کتاب");

    jn_close(lib);
}

TEST_CASE("integration: ZWNJ spelling shares tag identity across attach and reopen") {
    TempDir dir;
    const std::string root = jocasta::path_to_utf8(dir.path / "library");

    jn_id tag_id = 0;
    jn_id document_id = 0;
    {
        jn_lib* lib = nullptr;
        REQUIRE(jn_open(root.c_str(), &lib).code == JN_OK);

        jn_id zwnj_id = 0;
        jn_id plain_id = 0;
        REQUIRE(jn_ensure_tag(lib, "می\u200Cرود", &zwnj_id).code == JN_OK);
        REQUIRE(jn_ensure_tag(lib, "میرود", &plain_id).code == JN_OK);
        REQUIRE(zwnj_id > 0);
        REQUIRE(zwnj_id == plain_id);
        tag_id = zwnj_id;

        document_id = import_document(lib, data_path("sample.pdf"));
        REQUIRE(document_id != 0);

        const char* names[] = {"می\u200Cرود"};
        REQUIRE(jn_set_tags(lib, document_id, names, 1).code == JN_OK);

        jn_doc doc{};
        REQUIRE(jn_get_doc(lib, document_id, &doc).code == JN_OK);
        const std::vector<std::string> attached = split_tags(doc.tags);
        REQUIRE(attached.size() == 1);
        CHECK(contains_tag(attached, "می\u200Cرود"));

        jn_tag tags[16] = {};
        int count = 0;
        REQUIRE(jn_list_tags(lib, tags, 16, &count).code == JN_OK);
        REQUIRE(count == 1);
        CHECK(count_tag_id(tags, count, tag_id) == 1);
        const jn_tag* stored = find_tag_id(tags, count, tag_id);
        REQUIRE(stored);
        // The display name keeps the half-space; only the matching key folds it.
        CHECK(std::string(stored->name).find("\xE2\x80\x8C") != std::string::npos);

        jn_close(lib);
    }

    jn_lib* lib = nullptr;
    REQUIRE(jn_open(root.c_str(), &lib).code == JN_OK);

    jn_tag tags[16] = {};
    int count = 0;
    REQUIRE(jn_list_tags(lib, tags, 16, &count).code == JN_OK);
    REQUIRE(count == 1);
    const jn_tag* stored = find_tag_id(tags, count, tag_id);
    REQUIRE(stored);
    CHECK(std::string(stored->name).find("\xE2\x80\x8C") != std::string::npos);

    jn_close(lib);
}

TEST_CASE("integration: duplicate tag spellings collapse within one set_tags call") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "library").c_str(), &lib).code == JN_OK);

    const jn_id document_id = import_document(lib, data_path("sample.pdf"));
    REQUIRE(document_id != 0);

    const char* spellings[] = {"کتاب", "كتاب", "  کتاب  "};
    REQUIRE(jn_set_tags(lib, document_id, spellings, 3).code == JN_OK);

    jn_doc doc{};
    REQUIRE(jn_get_doc(lib, document_id, &doc).code == JN_OK);
    const std::vector<std::string> attached = split_tags(doc.tags);
    REQUIRE(attached.size() == 1);
    CHECK(contains_tag(attached, "کتاب"));

    jn_tag tags[16] = {};
    int count = 0;
    REQUIRE(jn_list_tags(lib, tags, 16, &count).code == JN_OK);
    REQUIRE(count == 1);
    const jn_tag* persian = find_tag(tags, count, "کتاب");
    REQUIRE(persian);
    CHECK(persian->document_count == 1);

    const char* variants[] = {"پروژه Alpha", "پروژه alpha"};
    REQUIRE(jn_set_tags(lib, document_id, variants, 2).code == JN_OK);

    REQUIRE(jn_get_doc(lib, document_id, &doc).code == JN_OK);
    const std::vector<std::string> replaced = split_tags(doc.tags);
    REQUIRE(replaced.size() == 1);
    CHECK(contains_tag(replaced, "پروژه Alpha"));

    count = 0;
    REQUIRE(jn_list_tags(lib, tags, 16, &count).code == JN_OK);
    const jn_tag* mixed = find_tag(tags, count, "پروژه Alpha");
    REQUIRE(mixed);
    CHECK(std::string(mixed->name) == "پروژه Alpha");
    CHECK(mixed->document_count == 1);

    jn_close(lib);
}

TEST_CASE("integration: category assignment is unchanged by the active locale") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "library").c_str(), &lib).code == JN_OK);

    const jn_id document_id = import_document(lib, data_path("sample.pdf"));
    REQUIRE(document_id != 0);

    REQUIRE(jn_set_locale(lib, "fa").code == JN_OK);
    CHECK(std::string(jn_locale(lib)) == "fa");
    CHECK(jn_locale_rtl(lib) == 1);

    jn_id category_id = 0;
    REQUIRE(jn_create_category(lib, "بایگانی", 0, &category_id).code == JN_OK);
    REQUIRE(category_id > 0);
    REQUIRE(jn_assign_category(lib, document_id, category_id).code == JN_OK);

    jn_doc doc{};
    REQUIRE(jn_get_doc(lib, document_id, &doc).code == JN_OK);
    CHECK(doc.category_id == category_id);
    CHECK(std::string(doc.category_name) == "بایگانی");

    jn_category categories[16] = {};
    int count = 0;
    REQUIRE(jn_list_categories(lib, categories, 16, &count).code == JN_OK);
    REQUIRE(count == 1);
    CHECK(categories[0].id == category_id);
    CHECK(std::string(categories[0].name) == "بایگانی");
    CHECK(categories[0].document_count == 1);

    // Switching the presentation locale does not rewrite stored metadata.
    REQUIRE(jn_set_locale(lib, "en").code == JN_OK);
    CHECK(std::string(jn_locale(lib)) == "en");
    CHECK(jn_locale_rtl(lib) == 0);

    REQUIRE(jn_get_doc(lib, document_id, &doc).code == JN_OK);
    CHECK(doc.category_id == category_id);
    CHECK(std::string(doc.category_name) == "بایگانی");

    count = 0;
    REQUIRE(jn_list_categories(lib, categories, 16, &count).code == JN_OK);
    REQUIRE(count == 1);
    CHECK(categories[0].id == category_id);
    CHECK(std::string(categories[0].name) == "بایگانی");

    jn_close(lib);
}

TEST_CASE("integration: locale, calendar, tags and category survive a restart") {
    TempDir dir;
    const std::string root = jocasta::path_to_utf8(dir.path / "library");

    jn_id document_id = 0;
    jn_id tag_id = 0;
    jn_id category_id = 0;
    {
        jn_lib* lib = nullptr;
        REQUIRE(jn_open(root.c_str(), &lib).code == JN_OK);

        document_id = import_document(lib, data_path("sample.pdf"));
        REQUIRE(document_id != 0);

        REQUIRE(jn_set_locale(lib, "fa").code == JN_OK);
        REQUIRE(jn_set_calendar(lib, "jalali").code == JN_OK);
        CHECK(std::string(jn_locale(lib)) == "fa");
        CHECK(std::string(jn_calendar(lib)) == "jalali");

        REQUIRE(jn_ensure_tag(lib, "کتاب", &tag_id).code == JN_OK);
        REQUIRE(jn_create_category(lib, "بایگانی", 0, &category_id).code == JN_OK);

        const char* names[] = {"کتاب", "پروژه Alpha"};
        REQUIRE(jn_set_tags(lib, document_id, names, 2).code == JN_OK);
        REQUIRE(jn_assign_category(lib, document_id, category_id).code == JN_OK);

        // Saving the whole config keeps the locale and calendar fields that
        // jn_config does not expose.
        jn_config config{};
        REQUIRE(jn_get_config(lib, &config).code == JN_OK);
        REQUIRE(jn_save_config(lib, &config).code == JN_OK);

        jn_close(lib);
    }

    jn_lib* lib = nullptr;
    REQUIRE(jn_open(root.c_str(), &lib).code == JN_OK);
    CHECK(std::string(jn_locale(lib)) == "fa");
    CHECK(std::string(jn_calendar(lib)) == "jalali");

    jn_doc doc{};
    REQUIRE(jn_get_doc(lib, document_id, &doc).code == JN_OK);
    CHECK(doc.category_id == category_id);
    CHECK(std::string(doc.category_name) == "بایگانی");
    const std::vector<std::string> attached = split_tags(doc.tags);
    REQUIRE(attached.size() == 2);
    CHECK(contains_tag(attached, "کتاب"));
    CHECK(contains_tag(attached, "پروژه Alpha"));

    jn_tag tags[16] = {};
    int count = 0;
    REQUIRE(jn_list_tags(lib, tags, 16, &count).code == JN_OK);
    REQUIRE(count == 2);
    const jn_tag* persian = find_tag_id(tags, count, tag_id);
    REQUIRE(persian);
    CHECK(std::string(persian->name) == "کتاب");
    CHECK(std::string(persian->normalized_name) == "کتاب");
    CHECK(persian->document_count == 1);
    const jn_tag* mixed = find_tag(tags, count, "پروژه Alpha");
    REQUIRE(mixed);
    CHECK(std::string(mixed->normalized_name) == "پروژه alpha");
    CHECK(mixed->document_count == 1);

    jn_category categories[16] = {};
    count = 0;
    REQUIRE(jn_list_categories(lib, categories, 16, &count).code == JN_OK);
    REQUIRE(count == 1);
    CHECK(categories[0].id == category_id);
    CHECK(std::string(categories[0].name) == "بایگانی");
    CHECK(categories[0].document_count == 1);

    jn_close(lib);
}

TEST_CASE("integration: calendar presentation does not change stored dates or date sorting") {
    TempDir dir;
    jn_lib* lib = nullptr;
    REQUIRE(jn_open(jocasta::path_to_utf8(dir.path / "library").c_str(), &lib).code == JN_OK);

    const jn_id newer_id = import_document(lib, data_path("sample.pdf"));
    const jn_id older_id = import_document(lib, data_path("photo.png"));
    REQUIRE(newer_id != 0);
    REQUIRE(older_id != 0);
    REQUIRE(newer_id != older_id);

    REQUIRE(jn_set_calendar(lib, "jalali").code == JN_OK);
    CHECK(std::string(jn_calendar(lib)) == "jalali");

    // The calendar alone turns the ISO date into a Jalali date; adding the
    // Persian locale only changes the digit shapes.
    char formatted[128] = {0};
    REQUIRE(jn_format_date(lib, "2024-03-20", 0, formatted, sizeof formatted).code == JN_OK);
    CHECK(std::string(formatted) == "1403-01-01");
    REQUIRE(jn_set_locale(lib, "fa").code == JN_OK);
    REQUIRE(jn_format_date(lib, "2024-03-20", 0, formatted, sizeof formatted).code == JN_OK);
    CHECK(std::string(formatted) == "۱۴۰۳-۰۱-۰۱");

    // Import records no document-owned date; the calendar must not invent one.
    jn_doc imported{};
    REQUIRE(jn_get_doc(lib, newer_id, &imported).code == JN_OK);
    CHECK(std::string(imported.doc_date).empty());

    // The source dates are stored exactly as given, in ISO form.
    jn_doc_patch patch{};
    patch.set_doc_date = 1;
    patch.doc_date = "2024-03-20";
    REQUIRE(jn_update_doc(lib, newer_id, &patch).code == JN_OK);
    patch.doc_date = "2023-12-31";
    REQUIRE(jn_update_doc(lib, older_id, &patch).code == JN_OK);

    jn_doc newer{};
    jn_doc older{};
    REQUIRE(jn_get_doc(lib, newer_id, &newer).code == JN_OK);
    REQUIRE(jn_get_doc(lib, older_id, &older).code == JN_OK);
    CHECK(std::string(newer.doc_date) == "2024-03-20");
    CHECK(std::string(older.doc_date) == "2023-12-31");
    CHECK(std::string(newer.added_at).rfind("20", 0) == 0);   // raw Gregorian ISO timestamp

    // Sorting uses the stored ISO dates, so the newest document comes first
    // regardless of the Jalali presentation.
    jn_result_page* page = search_page(lib, "", 0, 0, "date");
    REQUIRE(page);
    REQUIRE(jn_result_count(page) == 2);
    const jn_hit* first = jn_result_hit(page, 0);
    const jn_hit* second = jn_result_hit(page, 1);
    REQUIRE(first);
    REQUIRE(second);
    CHECK(first->id == newer_id);
    CHECK(second->id == older_id);
    CHECK(std::string(first->doc_date) == "2024-03-20");
    CHECK(std::string(second->doc_date) == "2023-12-31");
    jn_result_free(page);

    jn_close(lib);
}
