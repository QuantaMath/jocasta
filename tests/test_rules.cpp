#include "doctest.h"

#include "rules/rule_engine.h"

using namespace jocasta;

namespace {
Rule rule(std::string field, std::string type, std::string pattern, int priority, int64_t category,
          int64_t tag) {
    Rule r;
    r.name = field + ":" + pattern;
    r.priority = priority;
    r.match_field = std::move(field);
    r.match_type = std::move(type);
    r.pattern = std::move(pattern);
    if (category) r.set_category_id = category;
    if (tag) r.add_tag_id = tag;
    return r;
}
}

TEST_CASE("filename contains, extension and regex matching") {
    RuleEngine engine;
    RuleInput input;
    input.filename = "Invoice-March.pdf";
    input.mime = "application/pdf";
    input.extension = "pdf";
    input.folder = "/home/me/Finance/2026";
    input.text = "total due";

    std::vector<Rule> rules = {
        rule("filename", "contains", "invoice", 10, 1, 10),
        rule("filename", "ext", ".pdf", 20, 0, 11),
        rule("mime", "equals", "application/pdf", 30, 0, 12),
    };
    RuleDecision d = engine.evaluate(rules, input);
    CHECK(d.matched_rule_ids.size() == 3);
    CHECK(d.category_id == 1);
    CHECK(d.tag_ids.size() == 3);
}

TEST_CASE("the first category wins in priority order, every rule adds tags") {
    RuleEngine engine;
    RuleInput input;
    input.filename = "budget.txt";
    std::vector<Rule> rules = {
        rule("filename", "contains", "budget", 5, 7, 0),
        rule("filename", "contains", "budget", 1, 9, 3),
        rule("filename", "contains", "budget", 2, 0, 4),
    };
    RuleDecision d = engine.evaluate(rules, input);
    CHECK(d.category_id == 9);   // priority 1
    CHECK(d.tag_ids.size() == 2);
    CHECK(d.tag_ids[0] == 3);
    CHECK(d.tag_ids[1] == 4);
}

TEST_CASE("text regex matching and invalid patterns are skipped") {
    RuleEngine engine;
    RuleInput input;
    input.filename = "scan.pdf";
    input.text = "Invoice number INV-2026-0042 due";
    std::vector<Rule> rules = {
        rule("text", "regex", "INV-[0-9]{4}-[0-9]{4}", 1, 2, 0),
        rule("text", "regex", "(", 2, 3, 0),
    };
    std::vector<std::string> errors;
    RuleDecision d = engine.evaluate(rules, input, &errors);
    CHECK(d.category_id == 2);
    CHECK(d.matched_rule_ids.size() == 1);
    CHECK(errors.size() == 1);
}

TEST_CASE("disabled rules do not match and folder rules work") {
    RuleEngine engine;
    RuleInput input;
    input.folder = "/data/scans/2026";
    Rule r = rule("folder", "contains", "scans", 1, 5, 0);
    r.enabled = false;
    CHECK(engine.evaluate({r}, input).matched_rule_ids.empty());
    r.enabled = true;
    CHECK(engine.evaluate({r}, input).category_id == 5);
}

TEST_CASE("rule validation reports bad fields and patterns") {
    Rule r;
    r.name = "bad";
    r.match_field = "nope";
    r.match_type = "contains";
    r.pattern = "x";
    CHECK_FALSE(RuleEngine::validate(r));
    r.match_field = "filename";
    r.match_type = "regex";
    r.pattern = "(";
    CHECK_FALSE(RuleEngine::validate(r));
    r.pattern = "^x$";
    CHECK(RuleEngine::validate(r));
    r.pattern = "";
    CHECK_FALSE(RuleEngine::validate(r));
}
