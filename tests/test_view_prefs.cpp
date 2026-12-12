#include "doctest.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "app/view_prefs.h"
#include "test_util.h"

using namespace jocasta::test;

namespace {

namespace fs = std::filesystem;

void write_text(const fs::path& path, std::string_view text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void set_env(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) {
        setenv(name, value, 1);
    } else {
        unsetenv(name);
    }
#endif
}

struct EnvGuard {
    std::string name;
    std::string value;
    bool had = false;

    explicit EnvGuard(const char* n) : name(n) {
        const char* current = std::getenv(n);
        had = current != nullptr;
        if (had) value = current;
    }
    ~EnvGuard() { set_env(name.c_str(), had ? value.c_str() : nullptr); }
};

}  // namespace

TEST_CASE("view prefs defaults are list view, relevance, 50 per page") {
    jn_view_prefs p;
    jn_view_prefs_defaults(&p);
    CHECK(p.grid_mode == 0);
    CHECK(p.sort_mode == 0);
    CHECK(p.sort_dir == 1);
    CHECK(p.page_size == 50);
    CHECK(p.show_sidebar == 1);
    CHECK(p.show_preview == 1);
    CHECK(p.show_details == 1);
    CHECK(p.back_pos == 0);
}

TEST_CASE("view prefs round-trip through a file") {
    TempDir dir;
    fs::path path = dir.path / "config" / "ui.json";

    jn_view_prefs saved;
    jn_view_prefs_defaults(&saved);
    saved.grid_mode = 1;
    saved.sort_mode = 3;
    saved.sort_dir = 0;
    saved.page_size = 200;
    saved.show_sidebar = 0;
    saved.show_preview = 1;
    saved.show_details = 0;
    saved.back_pos = 2;

    REQUIRE(jn_view_prefs_save(path.string().c_str(), &saved) == 1);
    REQUIRE(fs::exists(path));

    jn_view_prefs loaded;
    jn_view_prefs_defaults(&loaded);
    REQUIRE(jn_view_prefs_load(path.string().c_str(), &loaded) == 1);
    CHECK(loaded.grid_mode == 1);
    CHECK(loaded.sort_mode == 3);
    CHECK(loaded.sort_dir == 0);
    CHECK(loaded.page_size == 200);
    CHECK(loaded.show_sidebar == 0);
    CHECK(loaded.show_preview == 1);
    CHECK(loaded.show_details == 0);
    CHECK(loaded.back_pos == 2);
}

TEST_CASE("view prefs accept every allowed page size") {
    TempDir dir;
    fs::path path = dir.path / "ui.json";
    for (int size : {50, 100, 200, 500}) {
        jn_view_prefs p;
        jn_view_prefs_defaults(&p);
        p.page_size = size;
        REQUIRE(jn_view_prefs_save(path.string().c_str(), &p) == 1);
        jn_view_prefs loaded;
        jn_view_prefs_defaults(&loaded);
        REQUIRE(jn_view_prefs_load(path.string().c_str(), &loaded) == 1);
        CHECK(loaded.page_size == size);
    }
}

TEST_CASE("view prefs load of a missing file keeps the caller's values") {
    TempDir dir;
    jn_view_prefs p;
    jn_view_prefs_defaults(&p);
    p.page_size = 100;
    CHECK(jn_view_prefs_load((dir.path / "missing.json").string().c_str(), &p) == 0);
    CHECK(p.page_size == 100);
}

TEST_CASE("view prefs reject malformed JSON and keep defaults") {
    TempDir dir;
    fs::path path = dir.path / "ui.json";
    const char* samples[] = {"", "not json", "{\"grid_mode\": 1", "{\"grid_mode\": }",
                             "{\"grid_mode\": 1} trailing", "[]"};
    for (const char* text : samples) {
        write_text(path, text);
        jn_view_prefs p;
        jn_view_prefs_defaults(&p);
        CHECK(jn_view_prefs_load(path.string().c_str(), &p) == 0);
        CHECK(p.grid_mode == 0);
        CHECK(p.sort_mode == 0);
        CHECK(p.sort_dir == 1);
        CHECK(p.page_size == 50);
        CHECK(p.show_sidebar == 1);
        CHECK(p.show_preview == 1);
    }
}

TEST_CASE("view prefs reject wrong value types") {
    TempDir dir;
    fs::path path = dir.path / "ui.json";
    const char* samples[] = {"{\"grid_mode\": \"one\"}", "{\"page_size\": true}",
                             "{\"sort_mode\": [2]}", "{\"show_preview\": null}"};
    for (const char* text : samples) {
        write_text(path, text);
        jn_view_prefs p;
        jn_view_prefs_defaults(&p);
        CHECK(jn_view_prefs_load(path.string().c_str(), &p) == 0);
        CHECK(p.grid_mode == 0);
        CHECK(p.page_size == 50);
    }
}

TEST_CASE("view prefs clamp out-of-range values") {
    TempDir dir;
    fs::path path = dir.path / "ui.json";
    write_text(path,
               "{\"grid_mode\": 7, \"sort_mode\": 9, \"sort_dir\": -2, \"page_size\": 123, "
               "\"show_sidebar\": 4, \"show_preview\": -1, \"back_pos\": 9}");

    jn_view_prefs p;
    jn_view_prefs_defaults(&p);
    REQUIRE(jn_view_prefs_load(path.string().c_str(), &p) == 1);
    CHECK(p.grid_mode == 1);
    CHECK(p.sort_mode == 4);
    CHECK(p.sort_dir == 0);
    CHECK(p.page_size == 50);
    CHECK(p.show_sidebar == 1);
    CHECK(p.show_preview == 0);
    CHECK(p.back_pos == 2);
}

TEST_CASE("view prefs accept booleans and ignore unknown keys") {
    TempDir dir;
    fs::path path = dir.path / "ui.json";
    write_text(path,
               "{\n"
               "  \"unknown\": {\"nested\": [1, 2.5, \"x\"]},\n"
               "  \"grid_mode\": 1,\n"
               "  \"show_sidebar\": false,\n"
               "  \"show_preview\": true\n"
               "}\n");

    jn_view_prefs p;
    jn_view_prefs_defaults(&p);
    REQUIRE(jn_view_prefs_load(path.string().c_str(), &p) == 1);
    CHECK(p.grid_mode == 1);
    CHECK(p.show_sidebar == 0);
    CHECK(p.show_preview == 1);
    CHECK(p.sort_mode == 0);
    CHECK(p.sort_dir == 1);
    CHECK(p.page_size == 50);
}

TEST_CASE("view prefs save clamps the values it writes") {
    TempDir dir;
    fs::path path = dir.path / "ui.json";
    jn_view_prefs p;
    jn_view_prefs_defaults(&p);
    p.grid_mode = 5;
    p.sort_mode = -1;
    p.page_size = 77;
    REQUIRE(jn_view_prefs_save(path.string().c_str(), &p) == 1);

    jn_view_prefs loaded;
    jn_view_prefs_defaults(&loaded);
    REQUIRE(jn_view_prefs_load(path.string().c_str(), &loaded) == 1);
    CHECK(loaded.grid_mode == 1);
    CHECK(loaded.sort_mode == 0);
    CHECK(loaded.page_size == 50);
}

TEST_CASE("view prefs path honours XDG_CONFIG_HOME") {
    TempDir dir;
    EnvGuard xdg("XDG_CONFIG_HOME");
    EnvGuard home("HOME");

    fs::path xdg_dir = dir.path / "xdg";
    set_env("XDG_CONFIG_HOME", xdg_dir.string().c_str());
    set_env("HOME", (dir.path / "home").string().c_str());

    char buf[4096];
    REQUIRE(jn_view_prefs_path(buf, static_cast<int>(sizeof buf)) == 1);
    CHECK(fs::path(buf) == xdg_dir / "jocasta" / "ui.json");

    set_env("XDG_CONFIG_HOME", nullptr);
    REQUIRE(jn_view_prefs_path(buf, static_cast<int>(sizeof buf)) == 1);
    CHECK(fs::path(buf) == dir.path / "home" / ".config" / "jocasta" / "ui.json");

    char tiny[4];
    CHECK(jn_view_prefs_path(tiny, static_cast<int>(sizeof tiny)) == 0);
}
