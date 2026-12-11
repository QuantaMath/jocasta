#include "search/query_parser.h"

#include "common.h"

#include <cctype>
#include <charconv>
#include <cmath>

#include "search/fold.h"

namespace jocasta {
namespace {

std::string unquote(std::string_view s) {
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
        return std::string(s.substr(1, s.size() - 2));
    return std::string(s);
}

bool is_date(std::string_view s) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
    auto digit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };
    if (!digit(s[0]) || !digit(s[1]) || !digit(s[2]) || !digit(s[3]) ||
        !digit(s[5]) || !digit(s[6]) || !digit(s[8]) || !digit(s[9]))
        return false;
    const int year = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
    const int month = (s[5] - '0') * 10 + (s[6] - '0');
    const int day = (s[8] - '0') * 10 + (s[9] - '0');
    if (year < 1 || month < 1 || month > 12 || day < 1) return false;
    static const int month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int limit = month_days[month - 1];
    if (month == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) limit = 29;
    return day <= limit;
}

}  // namespace

std::string fts_quote(std::string_view token) {
    std::string out = "\"";
    for (char c : token) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out += "\"";
    return out;
}

std::string fts_prefix(std::string_view token) {
    // Prefix queries only accept bare tokens; quote when punctuation would
    // otherwise be parsed as syntax.
    bool simple = !token.empty();
    for (char c : token)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || static_cast<unsigned char>(c) >= 0x80 || c == '_'))
            simple = false;
    if (simple) return std::string(token) + "*";
    return fts_quote(token) + "*";
}

std::string mime_pattern_for_type(std::string_view type) {
    std::string t = ascii_lower(trim(type));
    if (t.empty()) return {};
    if (t == "pdf") return "application/pdf";
    if (t == "image" || t == "images" || t == "photo") return "image/%";
    if (t == "text" || t == "txt") return "text/%";
    if (t == "png") return "image/png";
    if (t == "jpg" || t == "jpeg") return "image/jpeg";
    if (t == "gif") return "image/gif";
    if (t == "bmp") return "image/bmp";
    if (t == "webp") return "image/webp";
    if (t.find('/') != std::string::npos) return t;
    return "application/octet-stream";
}

std::optional<uint64_t> parse_size(std::string_view text) {
    std::string s = ascii_lower(trim(text));
    if (s.empty()) return std::nullopt;
    size_t pos = 0;
    while (pos < s.size() && (std::isdigit(static_cast<unsigned char>(s[pos])) || s[pos] == '.')) pos++;
    if (pos == 0) return std::nullopt;
    double value = 0;
    try {
        value = std::stod(s.substr(0, pos));
    } catch (...) {
        return std::nullopt;
    }
    std::string unit = trim(s.substr(pos));
    double mult = 1;
    if (unit == "kb" || unit == "k") mult = 1024.0;
    else if (unit == "mb" || unit == "m") mult = 1024.0 * 1024.0;
    else if (unit == "gb" || unit == "g") mult = 1024.0 * 1024.0 * 1024.0;
    else if (unit == "tb" || unit == "t") mult = 1024.0 * 1024.0 * 1024.0 * 1024.0;
    else if (!unit.empty() && unit != "b") return std::nullopt;
    if (value < 0) return std::nullopt;
    return static_cast<uint64_t>(std::llround(value * mult));
}

ParsedQuery parse_query(std::string_view raw) {
    ParsedQuery q;
    q.raw = trim(raw);

    struct Token { std::string text; bool phrase = false; bool negated = false; };
    std::vector<Token> tokens;
    size_t i = 0;
    const std::string_view s = q.raw;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) i++;
        if (i >= s.size()) break;
        Token tok;
        if (s[i] == '-') { tok.negated = true; i++; }
        if (i < s.size() && s[i] == '"') {
            tok.phrase = true;
            i++;
            while (i < s.size() && s[i] != '"') {
                tok.text.push_back(s[i]);
                i++;
            }
            if (i < s.size()) i++;
        } else {
            // A leading field name may be followed by a quoted value that
            // contains spaces (tag:"Book 2024").
            size_t start = i;
            while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i])) && s[i] != ':') i++;
            if (i < s.size() && s[i] == ':') {
                tok.text.assign(s.substr(start, i - start));
                tok.text.push_back(':');
                i++;
                if (i < s.size() && s[i] == '"') {
                    i++;
                    while (i < s.size() && s[i] != '"') {
                        tok.text.push_back(s[i]);
                        i++;
                    }
                    if (i < s.size()) i++;
                } else {
                    while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) {
                        tok.text.push_back(s[i]);
                        i++;
                    }
                }
            } else {
                i = start;
                while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) {
                    tok.text.push_back(s[i]);
                    i++;
                }
            }
        }
        if (!tok.text.empty()) tokens.push_back(std::move(tok));
    }

    bool positive_seen = false;
    for (const Token& tok : tokens) {
        std::string text = tok.text;
        std::string lower = ascii_lower(text);
        size_t colon = text.find(':');
        if (!tok.phrase && colon != std::string::npos && colon > 0) {
            std::string field = ascii_lower(text.substr(0, colon));
            std::string value = unquote(text.substr(colon + 1));
            if (!value.empty()) {
                if (field == "tag") {
                    (tok.negated ? q.excluded_tags : q.tags).push_back(value);
                    continue;
                }
                if (field == "cat" || field == "category") {
                    (tok.negated ? q.excluded_categories : q.categories).push_back(value);
                    continue;
                }
                if (field == "type" || field == "mime") {
                    std::string pattern = mime_pattern_for_type(value);
                    if (!pattern.empty()) (tok.negated ? q.excluded_mimes : q.mimes).push_back(pattern);
                    continue;
                }
                if (field == "in") {
                    std::string v = ascii_lower(value);
                    if (v == "trash" || v == "trashed") { q.trash = !tok.negated; continue; }
                    if (v == "inbox") { q.inbox = !tok.negated; continue; }
                    if (v == "recent") { q.sort = "added"; continue; }
                    if (v == "all") continue;
                }
                if (field == "before") {
                    if (is_date(value)) { (tok.negated ? q.excluded_before : q.before) = value; continue; }
                }
                if (field == "after") {
                    if (is_date(value)) { (tok.negated ? q.excluded_after : q.after) = value; continue; }
                }
                if (field == "size") {
                    std::string v = value;
                    SizeConstraint c;
                    if (v.rfind(">=", 0) == 0) { c.op = SizeConstraint::Op::gte; v = v.substr(2); }
                    else if (v.rfind("<=", 0) == 0) { c.op = SizeConstraint::Op::lte; v = v.substr(2); }
                    else if (v.rfind(">", 0) == 0) { c.op = SizeConstraint::Op::gt; v = v.substr(1); }
                    else if (v.rfind("<", 0) == 0) { c.op = SizeConstraint::Op::lt; v = v.substr(1); }
                    else if (v.rfind("=", 0) == 0) { c.op = SizeConstraint::Op::eq; v = v.substr(1); }
                    if (auto bytes = parse_size(v)) {
                        c.bytes = *bytes;
                        (tok.negated ? q.excluded_size : q.size) = c;
                        continue;
                    }
                }
            }
        }
        bool prefix = false;
        if (!tok.phrase && !text.empty() && text.back() == '*') { prefix = true; text.pop_back(); }
        std::string folded = fold(text);
        if (folded.empty()) continue;
        if (tok.negated) {
            q.excluded.push_back(folded);
        } else {
            positive_seen = true;
            q.terms.push_back(folded);
            std::string m = prefix ? fts_prefix(folded) : fts_quote(folded);
            if (!q.fts_expr.empty()) q.fts_expr += " ";
            q.fts_expr += m;
        }
    }
    q.has_positive = positive_seen;
    if (!q.excluded.empty()) {
        if (q.has_positive) {
            for (const auto& e : q.excluded) q.fts_expr += " NOT " + fts_quote(e);
        } else {
            // Exclusion-only queries are filtered in SQL; the MATCH expression
            // then covers every indexed document.
            q.fts_expr = "\"\"";   // never matches; handled specially by the repo
            q.has_positive = false;
        }
    }
    if (q.terms.size() == 1 && q.excluded.empty()) {
        const std::string& t = q.terms.front();
        if (t.find(' ') == std::string::npos && t.size() >= 3 && t.size() <= 48 &&
            q.tags.empty() && q.categories.empty() && q.mimes.empty() && !q.before && !q.after && !q.size &&
            q.excluded_tags.empty() && q.excluded_categories.empty() && q.excluded_mimes.empty() &&
            !q.excluded_before && !q.excluded_after && !q.excluded_size) {
            q.simple_token = true;
            q.name_fragment = t;
        }
    }
    return q;
}

}  // namespace jocasta
