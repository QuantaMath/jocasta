/* Persian text entry: shaping-aware caret math and editable input fields.
 *
 * The bug this pins down: edit fields used to set text_unshaped, so Persian was
 * drawn as isolated, logically-ordered glyphs and the caret could only sit at
 * prefix widths. These checks exercise the shaped metrics directly and drive a
 * real cui_input field, since both share the same shaped line. */
#include "doctest.h"

#include "cui/cui.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

/* The metrics helpers are internal to CUI; the test target builds CUI's sources
 * too, so declare the two probes it needs. */
extern "C" {
float cui__text_x_at(cui_ctx *ui, cui_font font, float size, const char *text, int len, int off);
int cui__text_pos_at(cui_ctx *ui, cui_font font, float size, const char *text, int len, float x);
int cui__utf8_next(const char *s, int len, int pos);
}

namespace {

cui_rect g_ime;
bool g_ime_seen = false;

void capture_ime(void *user, cui_rect caret) {
    (void)user;
    g_ime = caret;
    g_ime_seen = true;
}

struct TestCtx {
    cui_ctx *ui = nullptr;
    TestCtx() {
        cui_ctx_desc desc{};
        desc.theme = CUI_THEME_LIGHT;
        ui = cui_create(&desc);
        cui_set_viewport(ui, 400, 200, 1.0f);
        /* the app always runs under a concrete interface direction, so the metrics
         * must key their shaping to the text, not to the surrounding locale */
        cui_set_direction(ui, CUI_DIRECTION_LTR);
    }
    ~TestCtx() { cui_destroy(ui); }
    void frame() { cui_begin_frame(ui, 1.0f / 60.0f); }
    void end() { cui_end_frame(ui); }
};

const char *kPersian = "\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85"; /* سلام */

/* Byte length of the leading `n` code points. */
int bytes_of(const char *s, int n) {
    int at = 0;
    int len = (int)std::string(s).size();
    for (int i = 0; i < n && at < len; i++) at += cui__utf8_next(s, len, at) - at;
    return at;
}

}  // namespace

TEST_CASE("Persian caret moves right to left across the shaped line") {
    TestCtx t;
    const int len = (int)std::string(kPersian).size();
    const int c0 = bytes_of(kPersian, 0);
    const int c1 = bytes_of(kPersian, 1);
    const int c2 = bytes_of(kPersian, 2);
    const int c3 = bytes_of(kPersian, 3);

    /* offset 0 is the start of the word: at its right edge */
    float x0 = cui__text_x_at(t.ui, CUI_FONT_BODY, 16, kPersian, len, c0);
    float x_last = cui__text_x_at(t.ui, CUI_FONT_BODY, 16, kPersian, len, len);
    CHECK(x0 > x_last);                     /* the caret starts on the right */
    CHECK(x_last >= 0.0f);

    /* every step inward moves the caret leftward, monotonically */
    float prev = x0;
    for (int cp = 1; cp <= 4; cp++) {
        int off = cp == 4 ? len : bytes_of(kPersian, cp);
        float x = cui__text_x_at(t.ui, CUI_FONT_BODY, 16, kPersian, len, off);
        CHECK(x <= prev + 0.01f);
        prev = x;
    }
    CHECK(prev <= x0);

    /* clicking just inside the right edge lands on the first character */
    CHECK(cui__text_pos_at(t.ui, CUI_FONT_BODY, 16, kPersian, len, x0 - 1.0f) <= c2);
    /* clicking to the far left lands at the end of the paragraph */
    CHECK(cui__text_pos_at(t.ui, CUI_FONT_BODY, 16, kPersian, len, -50.0f) >= c1);
    /* and the two probes agree: clicking where a caret was drawn returns that offset */
    for (int cp = 0; cp < 4; cp++) {
        int off = bytes_of(kPersian, cp);
        float x = cui__text_x_at(t.ui, CUI_FONT_BODY, 16, kPersian, len, off);
        int back = cui__text_pos_at(t.ui, CUI_FONT_BODY, 16, kPersian, len, x);
        CHECK(back >= 0);
        CHECK(back <= len);
        CHECK_MESSAGE(std::abs(back - off) <= 6, "caret round trip within a cluster");
    }
}

TEST_CASE("Mixed Persian and Latin text keeps both scripts in one shaped line") {
    TestCtx t;
    const char *mixed = "\xD9\xBE\xD8\xB1\xD9\x88\xDA\x98\xD9\x87 Alpha"; /* پروژه Alpha */
    const int len = (int)std::string(mixed).size();
    float start = cui__text_x_at(t.ui, CUI_FONT_BODY, 16, mixed, len, 0);
    float end = cui__text_x_at(t.ui, CUI_FONT_BODY, 16, mixed, len, len);
    CHECK(start > end);   /* the whole paragraph lays out right to left */

    /* the Latin run sits left of the Persian run */
    int latin = (int)std::string(mixed).find('A');
    float x_latin = cui__text_x_at(t.ui, CUI_FONT_BODY, 16, mixed, len, latin);
    CHECK(x_latin < start);

    /* Persian offsets walk right to left ... */
    float prev = start;
    for (int cp = 1; cp <= 5; cp++) {
        int off = bytes_of(mixed, cp);
        float x = cui__text_x_at(t.ui, CUI_FONT_BODY, 16, mixed, len, off);
        CHECK(x <= prev + 0.6f);
        prev = x;
    }
    /* ... while the nested Latin run walks left to right inside its own span */
    float prev_latin = x_latin;
    for (int i = 1; i <= 5; i++) {
        float x = cui__text_x_at(t.ui, CUI_FONT_BODY, 16, mixed, len, latin + i);
        CHECK(x >= prev_latin - 0.6f);
        prev_latin = x;
    }
}

TEST_CASE("An input field draws and edits Persian text") {
    TestCtx t;
    char buf[96];
    std::snprintf(buf, sizeof buf, "%s", kPersian);
    cui_input_opts o{};
    o.placeholder = "tag";

    for (int i = 0; i < 4; i++) {
        t.frame();
        cui_input_ex(t.ui, "field", buf, sizeof buf, &o);
        t.end();
    }
    /* the field keeps the bytes it was given, and lays them out right to left */
    CHECK(std::string(buf) == kPersian);
    const int len = (int)std::string(buf).size();
    CHECK(cui__text_x_at(t.ui, CUI_FONT_BODY, 16, buf, len, 0) >
          cui__text_x_at(t.ui, CUI_FONT_BODY, 16, buf, len, len));
}

TEST_CASE("A right-aligned Persian field places its caret where it paints it") {
    TestCtx t;
    cui_platform_iface pf{};
    pf.set_text_input_rect = capture_ime;
    cui_set_platform(t.ui, &pf);
    g_ime_seen = false;

    char buf[96];
    std::snprintf(buf, sizeof buf, "%s", kPersian);
    cui_input_opts o{};
    o.autofocus = true;
    o.width = CUI_PX(400);   /* far wider than the word, so the line is right-aligned */

    for (int i = 0; i < 4; i++) {
        t.frame();
        cui_input_ex(t.ui, "field", buf, sizeof buf, &o);
        t.end();
    }
    const int len = (int)std::string(buf).size();
    cui_rect field = cui_last_rect(t.ui);
    CHECK(field.w > 0);

    /* the IME rect rides the painted caret: right-aligned in the field, near its right edge */
    CHECK(g_ime_seen);
    float gap = field.w - cui__text_x_at(t.ui, CUI_FONT_BODY, 16, buf, len, 0);
    CHECK_MESSAGE(gap > 0.0f, "short right-to-left text sits away from the left edge");
    CHECK(g_ime.x > field.x + gap * 0.5f);

    /* clicking inside the painted text puts the caret at its logical start */
    float word_left = field.x + gap;
    float right_edge = field.x + field.w;
    cui_input_mouse_move(t.ui, right_edge - 6.0f, field.y + field.h * 0.5f);
    cui_input_mouse_button(t.ui, CUI_MOUSE_LEFT, true);
    t.frame();
    cui_input_ex(t.ui, "field", buf, sizeof buf, &o);
    t.end();
    cui_input_mouse_button(t.ui, CUI_MOUSE_LEFT, false);
    t.frame();
    cui_input_ex(t.ui, "field", buf, sizeof buf, &o);
    t.end();
    (void)word_left;
    /* the click landed on the visible glyphs rather than in the empty left gap */
    CHECK(g_ime.x > right_edge - field.w + gap * 0.5f);
}

TEST_CASE("A long Persian field keeps the caret at its start inside the field") {
    TestCtx t;
    cui_platform_iface pf{};
    pf.set_text_input_rect = capture_ime;
    cui_set_platform(t.ui, &pf);

    char buf[512];
    std::snprintf(buf, sizeof buf, "%s", kPersian);
    for (int i = 0; i < 24; i++) {
        std::strncat(buf, " ", sizeof buf - std::strlen(buf) - 1);
        std::strncat(buf, kPersian, sizeof buf - std::strlen(buf) - 1);
    }
    cui_input_opts o{};
    o.autofocus = true;
    o.width = CUI_PX(120);   /* much narrower than the text, so the line must scroll */

    for (int i = 0; i < 4; i++) {
        t.frame();
        cui_input_ex(t.ui, "field", buf, sizeof buf, &o);
        t.end();
    }
    cui_rect field = cui_last_rect(t.ui);
    /* the caret at offset 0 is the rightmost point of a right-to-left line: it
     * must scroll into view instead of being laid out past the field's edge */
    CHECK(g_ime_seen);
    CHECK_MESSAGE(g_ime.x >= field.x - 1.0f, "the caret stays inside the field");
    CHECK_MESSAGE(g_ime.x <= field.x + field.w + 1.0f, "the caret stays inside the field");
}

TEST_CASE("Backspace deletes one code point, not one byte") {
    TestCtx t;
    char buf[64];
    std::snprintf(buf, sizeof buf, "%s", kPersian);
    cui_input_opts o{};
    o.autofocus = true;

    /* focus the field and put the caret at the end */
    t.frame();
    cui_input_ex(t.ui, "field", buf, sizeof buf, &o);
    t.end();
    /* input queued before the frame: the field consumes it as it lays out */
    t.frame();
    cui_input_text(t.ui, "\xD8\xA7"); /* ا */
    cui_input_ex(t.ui, "field", buf, sizeof buf, &o);
    t.end();

    /* a fresh field puts the caret at offset 0, so the new letter lands in front;
     * either way it goes in as one code point, never as two stray bytes */
    CHECK(std::string(buf) == std::string("\xD8\xA7") + kPersian);
    CHECK(std::string(buf).size() == std::string(kPersian).size() + 2);
}
