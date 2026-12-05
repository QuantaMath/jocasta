#include "doctest.h"

#include <chrono>

#include "rules/regex.h"
#include "rules/rule_engine.h"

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

TEST_CASE("regex rejects oversized repetition without corrupting the program") {
    CHECK_FALSE(Regex::compile(".{0,4000}"));
    CHECK_FALSE(Regex::compile("a{1,100000}"));
    CHECK_FALSE(Regex::compile("((){1000}){1000}"));

    auto bounded = Regex::compile("^a{2,4}$");
    REQUIRE(bounded);
    CHECK(bounded->search("aa"));
    CHECK(bounded->search("aaaa"));
    CHECK_FALSE(bounded->search("a"));
    CHECK_FALSE(bounded->search("aaaaa"));
}

TEST_CASE("regex accepts legal bounded repetition") {
    auto re = Regex::compile("a{500}");
    REQUIRE(re);
    CHECK(re->search(std::string(500, 'a')));
    CHECK_FALSE(re->search(std::string(499, 'a')));
}

TEST_CASE("regex walks a large epsilon closure without recursion") {
    auto re = Regex::compile("(?:a?){900}");
    REQUIRE(re);
    CHECK(re->search(std::string(900, 'a')));
}

TEST_CASE("regex honours a caller deadline") {
    auto re = Regex::compile("a+");
    REQUIRE(re);
    auto expired = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    CHECK_FALSE(re->search("aaa", expired));
    CHECK(re->search("aaa"));
}

TEST_CASE("regex cannot backtrack catastrophically") {
    auto re = Regex::compile("(a+)+$");
    REQUIRE(re);
    std::string nasty(200, 'a');
    nasty += 'b';
    // Thompson NFA: linear time, no stack overflow, no hang.
    CHECK_FALSE(re->search(nasty));
}

TEST_CASE("rule evaluation returns a decision under a tiny time budget") {
    Rule rule;
    rule.name = "invoice";
    rule.priority = 1;
    rule.match_field = "filename";
    rule.match_type = "contains";
    rule.pattern = "invoice";
    RuleInput input;
    input.filename = "invoice.pdf";
    std::vector<std::string> errors;
    RuleDecision decision = RuleEngine{}.evaluate({rule}, input, &errors, 0);
    CHECK(decision.matched_rule_ids.empty());
    REQUIRE_FALSE(errors.empty());
    CHECK(errors[0].find("timed out") != std::string::npos);
}
