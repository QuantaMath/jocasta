#include "doctest.h"

#include "rules/regex.h"

using namespace jocasta;

TEST_CASE("regex literals, anchors and case folding") {
    auto re = Regex::compile("invoice", true);
    REQUIRE(re);
    CHECK(re->search("An INVOICE from the office"));
    CHECK_FALSE(re->search("receipt"));

    auto start = Regex::compile("^foo");
    REQUIRE(start);
    CHECK(start->search("foobar"));
    CHECK_FALSE(start->search("xfoo"));

    auto end = Regex::compile("bar$");
    REQUIRE(end);
    CHECK(end->search("foobar"));
    CHECK_FALSE(end->search("barx"));
}

TEST_CASE("regex quantifiers, classes and alternation") {
    auto re = Regex::compile("^inv(oice|entory)-[0-9]{3}$");
    REQUIRE(re);
    CHECK(re->search("invoice-123"));
    CHECK(re->search("inventory-007"));
    CHECK_FALSE(re->search("invoice-12"));
    CHECK_FALSE(re->search("invoic-123"));

    auto plus = Regex::compile("ab+c");
    REQUIRE(plus);
    CHECK(plus->search("ac") == false);
    CHECK(plus->search("abc"));
    CHECK(plus->search("abbbbc"));

    auto opt = Regex::compile("colou?r");
    REQUIRE(opt);
    CHECK(opt->search("color"));
    CHECK(opt->search("colour"));

    auto cls = Regex::compile("^[A-Z][a-z]+$");
    REQUIRE(cls);
    CHECK(cls->search("Jocasta"));
    CHECK_FALSE(cls->search("jocasta"));
}

TEST_CASE("regex escapes and predefined classes") {
    auto re = Regex::compile("\\d{4}-\\d{2}-\\d{2}");
    REQUIRE(re);
    CHECK(re->search("date 2026-11-30 rest"));
    CHECK_FALSE(re->search("date 26-11-30"));

    auto word = Regex::compile("\\w+@\\w+\\.com");
    REQUIRE(word);
    CHECK(word->search("mail me: user@example.com"));
}

TEST_CASE("regex rejects invalid patterns") {
    CHECK_FALSE(Regex::compile("("));
    CHECK_FALSE(Regex::compile("[a-"));
    CHECK_FALSE(Regex::compile("a**"));
    CHECK_FALSE(Regex::compile(std::string(2000, 'a')));
}

TEST_CASE("regex cannot backtrack catastrophically") {
    auto re = Regex::compile("(a+)+$");
    REQUIRE(re);
    std::string nasty(200, 'a');
    nasty += 'b';
    // Thompson NFA: linear time, no stack overflow, no hang.
    CHECK_FALSE(re->search(nasty));
}
