#include "doctest.h"

#include "search/query_parser.h"

using namespace jocasta;

TEST_CASE("plain words become an AND FTS expression") {
    auto q = parse_query("invoice budget");
    CHECK(q.has_positive);
    CHECK(q.fts_expr.find("\"invoice\"") != std::string::npos);
    CHECK(q.fts_expr.find("\"budget\"") != std::string::npos);
    CHECK(q.terms.size() == 2);
    CHECK_FALSE(q.simple_token);
}

TEST_CASE("phrases, exclusions and prefixes") {
    auto q = parse_query("\"exact phrase\" -draft report*");
    CHECK(q.terms.size() == 2);
    CHECK(q.excluded.size() == 1);
    CHECK(q.excluded[0] == "draft");
    CHECK(q.fts_expr.find("\"exact phrase\"") != std::string::npos);
    CHECK(q.fts_expr.find("report*") != std::string::npos);
    CHECK(q.fts_expr.find("NOT") != std::string::npos);
}

TEST_CASE("field filters parse and are removed from FTS terms") {
    auto q = parse_query("tag:Invoice cat:Finance type:pdf before:2026-01-01 after:2025-06-01 size:>5mb");
    CHECK(q.tags.size() == 1);
    CHECK(q.tags[0] == "Invoice");
    CHECK(q.categories.size() == 1);
    CHECK(q.categories[0] == "Finance");
    CHECK(q.mimes.size() == 1);
    CHECK(q.mimes[0] == "application/pdf");
    REQUIRE(q.before);
    CHECK(*q.before == "2026-01-01");
    REQUIRE(q.after);
    REQUIRE(q.size);
    CHECK(q.size->op == SizeConstraint::Op::gt);
    CHECK(q.size->bytes == 5ull * 1024 * 1024);
    CHECK(q.terms.empty());
}

TEST_CASE("date bounds must be real YYYY-MM-DD calendar dates") {
    auto leap = parse_query("after:2024-02-29 before:2024-12-31");
    REQUIRE(leap.after);
    CHECK(*leap.after == "2024-02-29");
    REQUIRE(leap.before);
    CHECK(*leap.before == "2024-12-31");

    for (const char* text : {"after:2024-1-1", "after:12-34-56", "after:2024-99-99",
                             "after:2023-02-29", "after:2024-04-31", "before:2024-00-10"}) {
        auto q = parse_query(text);
        CHECK_FALSE(q.after);
        CHECK_FALSE(q.before);
    }
}

TEST_CASE("Turkish query terms are folded identically to the index") {
    auto q = parse_query("Çağrı");
    CHECK(q.terms.size() == 1);
    CHECK(q.terms[0] == "cagri");
    CHECK(q.simple_token);
    CHECK(q.name_fragment == "cagri");
}

TEST_CASE("type aliases map to MIME patterns") {
    CHECK(mime_pattern_for_type("image") == "image/%");
    CHECK(mime_pattern_for_type("pdf") == "application/pdf");
    CHECK(mime_pattern_for_type("text") == "text/%");
    CHECK(mime_pattern_for_type("png") == "image/png");
}

TEST_CASE("size parsing accepts units and rejects junk") {
    CHECK(parse_size("5mb") == 5ull * 1024 * 1024);
    CHECK(parse_size("1.5 GB") == 1610612736ull);
    CHECK(parse_size("2048") == 2048ull);
    CHECK_FALSE(parse_size("abc"));
    CHECK_FALSE(parse_size("5 parsecs"));
}

TEST_CASE("empty query is not an FTS query") {
    auto q = parse_query("   ");
    CHECK_FALSE(q.has_positive);
    CHECK(q.fts_expr.empty());
}

TEST_CASE("field values may be quoted and negated") {
    auto q = parse_query("tag:\"Book 2024\" -cat:Archive");
    REQUIRE(q.tags.size() == 1);
    CHECK(q.tags[0] == "Book 2024");
    REQUIRE(q.excluded_categories.size() == 1);
    CHECK(q.excluded_categories[0] == "Archive");

    auto trash = parse_query("-in:trash");
    CHECK_FALSE(trash.trash);
}

TEST_CASE("a prefix operator survives punctuation") {
    auto q = parse_query("node.js*");
    REQUIRE(q.terms.size() == 1);
    CHECK(q.fts_expr == "\"node.js\"*");
}
