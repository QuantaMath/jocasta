#include "app/view_prefs.h"

#include <atomic>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

#include "platform.h"

namespace {

namespace fs = std::filesystem;

int clamp_int(long long value, int lo, int hi) {
    if (value < lo) return lo;
    if (value > hi) return hi;
    return static_cast<int>(value);
}

bool is_digit(char ch) { return ch >= '0' && ch <= '9'; }
bool is_hex(char ch) {
    return is_digit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

struct Cursor {
    std::string_view text;
    size_t pos = 0;

    bool eof() const { return pos >= text.size(); }
    char peek() const { return eof() ? '\0' : text[pos]; }
    void skip_ws() {
        while (!eof()) {
            char ch = text[pos];
            if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') break;
            ++pos;
        }
    }
    bool take(char ch) {
        skip_ws();
        if (eof() || text[pos] != ch) return false;
        ++pos;
        return true;
    }
};

bool literal(Cursor& c, std::string_view word) {
    if (c.text.substr(c.pos, word.size()) != word) return false;
    c.pos += word.size();
    return true;
}

bool parse_string(Cursor& c, std::string* out) {
    if (!c.take('"')) return false;
    while (!c.eof()) {
        char ch = c.text[c.pos++];
        if (ch == '"') return true;
        if (ch != '\\') {
            if (static_cast<unsigned char>(ch) < 0x20) return false;
            if (out) out->push_back(ch);
            continue;
        }
        if (c.eof()) return false;
        char esc = c.text[c.pos++];
        char decoded = esc;
        switch (esc) {
            case '"':
            case '\\':
            case '/': decoded = esc; break;
            case 'b': decoded = '\b'; break;
            case 'f': decoded = '\f'; break;
            case 'n': decoded = '\n'; break;
            case 'r': decoded = '\r'; break;
            case 't': decoded = '\t'; break;
            case 'u':
                for (int i = 0; i < 4; ++i) {
                    if (c.eof() || !is_hex(c.text[c.pos])) return false;
                    ++c.pos;
                }
                decoded = '?';  // keys we read are plain ASCII
                break;
            default: return false;
        }
        if (out) out->push_back(decoded);
    }
    return false;
}

// Integer only: fractions and exponents are rejected for known fields.
bool parse_int(Cursor& c, long long& out) {
    c.skip_ws();
    bool neg = false;
    if (c.peek() == '-') {
        neg = true;
        ++c.pos;
    }
    if (!is_digit(c.peek())) return false;
    long long value = 0;
    bool saturated = false;
    while (is_digit(c.peek())) {
        int digit = c.text[c.pos++] - '0';
        if (value > (LLONG_MAX - digit) / 10) {
            saturated = true;
        } else if (!saturated) {
            value = value * 10 + digit;
        }
    }
    if (c.peek() == '.' || c.peek() == 'e' || c.peek() == 'E') return false;
    out = neg ? (saturated ? LLONG_MIN : -value) : (saturated ? LLONG_MAX : value);
    return true;
}

bool skip_number(Cursor& c) {
    c.skip_ws();
    if (c.peek() == '-') ++c.pos;
    bool digits = false;
    while (is_digit(c.peek())) {
        ++c.pos;
        digits = true;
    }
    if (!digits) return false;
    if (c.peek() == '.') {
        ++c.pos;
        while (is_digit(c.peek())) ++c.pos;
    }
    if (c.peek() == 'e' || c.peek() == 'E') {
        ++c.pos;
        if (c.peek() == '+' || c.peek() == '-') ++c.pos;
        while (is_digit(c.peek())) ++c.pos;
    }
    return true;
}

bool skip_value(Cursor& c, int depth) {
    if (depth > 32) return false;
    c.skip_ws();
    char ch = c.peek();
    if (ch == '"') return parse_string(c, nullptr);
    if (ch == 't') return literal(c, "true");
    if (ch == 'f') return literal(c, "false");
    if (ch == 'n') return literal(c, "null");
    if (ch == '-' || is_digit(ch)) return skip_number(c);
    if (ch == '{') {
        ++c.pos;
        c.skip_ws();
        if (c.peek() == '}') {
            ++c.pos;
            return true;
        }
        for (;;) {
            if (!parse_string(c, nullptr)) return false;
            if (!c.take(':')) return false;
            if (!skip_value(c, depth + 1)) return false;
            c.skip_ws();
            if (c.peek() == ',') {
                ++c.pos;
                c.skip_ws();
                continue;
            }
            if (c.peek() == '}') {
                ++c.pos;
                return true;
            }
            return false;
        }
    }
    if (ch == '[') {
        ++c.pos;
        c.skip_ws();
        if (c.peek() == ']') {
            ++c.pos;
            return true;
        }
        for (;;) {
            if (!skip_value(c, depth + 1)) return false;
            c.skip_ws();
            if (c.peek() == ',') {
                ++c.pos;
                c.skip_ws();
                continue;
            }
            if (c.peek() == ']') {
                ++c.pos;
                return true;
            }
            return false;
        }
    }
    return false;
}

bool parse_bool(Cursor& c, int& out) {
    c.skip_ws();
    if (c.peek() == 't') {
        if (!literal(c, "true")) return false;
        out = 1;
        return true;
    }
    if (c.peek() == 'f') {
        if (!literal(c, "false")) return false;
        out = 0;
        return true;
    }
    long long value = 0;
    if (!parse_int(c, value)) return false;
    out = clamp_int(value, 0, 1);
    return true;
}

bool valid_page_size(long long value) {
    return value == 50 || value == 100 || value == 200 || value == 500;
}

bool parse_document(std::string_view text, jn_view_prefs& out) {
    Cursor c{text};
    if (!c.take('{')) return false;
    c.skip_ws();
    if (c.peek() == '}') {
        ++c.pos;
    } else {
        for (;;) {
            std::string key;
            if (!parse_string(c, &key)) return false;
            if (!c.take(':')) return false;
            bool ok = true;
            if (key == "grid_mode") {
                long long value = 0;
                ok = parse_int(c, value);
                if (ok) out.grid_mode = clamp_int(value, 0, 1);
            } else if (key == "sort_mode") {
                long long value = 0;
                ok = parse_int(c, value);
                if (ok) out.sort_mode = clamp_int(value, 0, 4);
            } else if (key == "sort_dir") {
                long long value = 0;
                ok = parse_int(c, value);
                if (ok) out.sort_dir = clamp_int(value, 0, 1);
            } else if (key == "page_size") {
                long long value = 0;
                ok = parse_int(c, value);
                if (ok) out.page_size = valid_page_size(value) ? static_cast<int>(value) : 50;
            } else if (key == "show_sidebar") {
                ok = parse_bool(c, out.show_sidebar);
            } else if (key == "show_preview") {
                ok = parse_bool(c, out.show_preview);
            } else if (key == "show_details") {
                ok = parse_bool(c, out.show_details);
            } else if (key == "back_pos") {
                long long value = 0;
                ok = parse_int(c, value);
                if (ok) out.back_pos = clamp_int(value, 0, 2);
            } else {
                ok = skip_value(c, 0);
            }
            if (!ok) return false;
            c.skip_ws();
            if (c.peek() == ',') {
                ++c.pos;
                c.skip_ws();
                continue;
            }
            if (c.peek() == '}') {
                ++c.pos;
                break;
            }
            return false;
        }
    }
    c.skip_ws();
    return c.eof();
}

}  // namespace

void jn_view_prefs_defaults(jn_view_prefs* p) {
    if (!p) return;
    p->grid_mode = 0;
    p->sort_mode = 0;
    p->sort_dir = 1;
    p->page_size = 50;
    p->show_sidebar = 1;
    p->show_preview = 1;
    p->show_details = 1;
    p->back_pos = 0;
}

int jn_view_prefs_load(const char* path, jn_view_prefs* p) {
    if (!path || !*path || !p) return 0;
    try {
        std::ifstream in(fs::path(path), std::ios::binary);
        if (!in) return 0;
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        jn_view_prefs parsed;
        jn_view_prefs_defaults(&parsed);
        if (!parse_document(text, parsed)) return 0;
        *p = parsed;
        return 1;
    } catch (...) {
        return 0;
    }
}

int jn_view_prefs_save(const char* path, const jn_view_prefs* p) {
    if (!path || !*path || !p) return 0;
    try {
        jn_view_prefs v;
        v.grid_mode = clamp_int(p->grid_mode, 0, 1);
        v.sort_mode = clamp_int(p->sort_mode, 0, 4);
        v.sort_dir = clamp_int(p->sort_dir, 0, 1);
        v.page_size = valid_page_size(p->page_size) ? p->page_size : 50;
        v.show_sidebar = p->show_sidebar ? 1 : 0;
        v.show_preview = p->show_preview ? 1 : 0;
        v.show_details = p->show_details ? 1 : 0;
        v.back_pos = clamp_int(p->back_pos, 0, 2);

        std::string json;
        json += "{\n";
        json += "  \"grid_mode\": " + std::to_string(v.grid_mode) + ",\n";
        json += "  \"sort_mode\": " + std::to_string(v.sort_mode) + ",\n";
        json += "  \"sort_dir\": " + std::to_string(v.sort_dir) + ",\n";
        json += "  \"page_size\": " + std::to_string(v.page_size) + ",\n";
        json += "  \"show_sidebar\": " + std::to_string(v.show_sidebar) + ",\n";
        json += "  \"show_preview\": " + std::to_string(v.show_preview) + ",\n";
        json += "  \"show_details\": " + std::to_string(v.show_details) + ",\n";
        json += "  \"back_pos\": " + std::to_string(v.back_pos) + "\n";
        json += "}\n";

        fs::path target(path);
        if (target.filename().empty()) return 0;
        fs::path parent = target.parent_path();
        if (!parent.empty()) {
            std::error_code ec;
            fs::create_directories(parent, ec);
            if (ec) return 0;
        }

        static std::atomic<unsigned long> serial{0};
        std::string temp_name = target.filename().string() + ".tmp." +
                                std::to_string(jocasta::process_id()) + "." +
                                std::to_string(serial.fetch_add(1));
        fs::path temp = parent.empty() ? fs::path(temp_name) : parent / temp_name;

        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            if (!out) return 0;
            out.write(json.data(), static_cast<std::streamsize>(json.size()));
            out.flush();
            if (!out) {
                out.close();
                std::error_code ignored;
                fs::remove(temp, ignored);
                return 0;
            }
        }

        std::error_code ec;
        fs::rename(temp, target, ec);
        if (ec) {
            // Windows cannot rename over an existing file.
            std::error_code ignored;
            fs::remove(target, ignored);
            ec.clear();
            fs::rename(temp, target, ec);
            if (ec) {
                fs::remove(temp, ignored);
                return 0;
            }
        }
        return 1;
    } catch (...) {
        return 0;
    }
}

int jn_view_prefs_path(char* out, int cap) {
    if (!out || cap <= 0) return 0;
    try {
        fs::path base;
        const char* xdg = std::getenv("XDG_CONFIG_HOME");
        if (xdg && *xdg) {
            base = fs::path(xdg);
        } else {
            const char* home = std::getenv("HOME");
#ifdef _WIN32
            if (!home || !*home) home = std::getenv("USERPROFILE");
#endif
            if (!home || !*home) return 0;
            base = fs::path(home) / ".config";
        }
        std::string text = jocasta::path_to_utf8(base / "jocasta" / "ui.json");
        if (text.size() + 1 > static_cast<size_t>(cap)) return 0;
        std::memcpy(out, text.c_str(), text.size() + 1);
        return 1;
    } catch (...) {
        return 0;
    }
}
