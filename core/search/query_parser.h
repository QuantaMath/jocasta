// Parses the user query syntax into FTS terms and structured filters.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace jocasta {

struct SizeConstraint {
    enum class Op { lt, lte, gt, gte, eq } op = Op::eq;
    uint64_t bytes = 0;
};

struct ParsedQuery {
    std::string raw;
    std::string fts_expr;                 // FTS5 MATCH expression, empty without positive terms
    std::vector<std::string> terms;       // folded positive terms, for tests and highlighting
    std::vector<std::string> excluded;    // folded excluded terms
    std::vector<std::string> tags;
    std::vector<std::string> categories;
    std::vector<std::string> mimes;
    std::optional<std::string> before;    // ISO date, exclusive upper bound
    std::optional<std::string> after;     // ISO date, inclusive lower bound
    std::optional<SizeConstraint> size;
    std::vector<std::string> excluded_tags;
    std::vector<std::string> excluded_categories;
    std::vector<std::string> excluded_mimes;
    std::optional<std::string> excluded_before;
    std::optional<std::string> excluded_after;
    std::optional<SizeConstraint> excluded_size;
    std::string name_fragment;            // folded token for the trigram table
    std::string sort = "relevance";       // relevance | added | title | size | date
    int64_t category_id = 0;              // sidebar selection, 0 = unset
    int64_t tag_id = 0;                   // sidebar selection, 0 = unset
    std::vector<int64_t> category_ids;    // multi-select facet; any id matches
    std::vector<int64_t> tag_ids;         // multi-select facet; any id matches
    bool simple_token = false;            // one short token, no operators
    bool trash = false;
    bool inbox = false;
    bool has_positive = false;
};

ParsedQuery parse_query(std::string_view raw);

// Escapes one folded token for inclusion in an FTS5 MATCH expression.
std::string fts_quote(std::string_view token);
std::string fts_prefix(std::string_view token);

// Maps type:pdf / type:image / type:text to a SQL LIKE pattern, or empty.
std::string mime_pattern_for_type(std::string_view type);

// Parses "5mb", "1.5 GB", "2048" into bytes. Returns nullopt on bad input.
std::optional<uint64_t> parse_size(std::string_view text);

}  // namespace jocasta
