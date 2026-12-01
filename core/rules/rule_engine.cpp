#include "rules/rule_engine.h"

#include <algorithm>
#include <cctype>

#include "rules/regex.h"
#include "search/fold.h"

namespace jocasta {
namespace {

constexpr size_t kRegexTextCap = 1024 * 1024;

std::string ext_of(std::string_view filename) {
    size_t dot = filename.find_last_of('.');
    if (dot == std::string_view::npos) return {};
    std::string out(filename.substr(dot + 1));
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool contains_ci(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    return fold(haystack).find(fold(needle)) != std::string::npos;
}

bool equals_ci(std::string_view a, std::string_view b) { return fold(a) == fold(b); }

std::string field_value(const RuleInput& in, std::string_view field) {
    if (field == "filename") return in.filename;
    if (field == "text") return in.text;
    if (field == "mime") return in.mime;
    if (field == "folder") return in.folder;
    return {};
}

}  // namespace

Status RuleEngine::validate(const Rule& rule) {
    if (rule.name.empty()) return Status::error(Error::invalid_argument, "rule needs a name");
    if (rule.match_field != "filename" && rule.match_field != "text" && rule.match_field != "mime" &&
        rule.match_field != "folder")
        return Status::error(Error::invalid_argument, "unknown match field: " + rule.match_field);
    if (rule.match_type != "contains" && rule.match_type != "regex" && rule.match_type != "ext" &&
        rule.match_type != "equals")
        return Status::error(Error::invalid_argument, "unknown match type: " + rule.match_type);
    if (rule.pattern.empty() && rule.match_type != "regex")
        return Status::error(Error::invalid_argument, "rule pattern is empty");
    if (rule.match_type == "regex") {
        auto compiled = Regex::compile(rule.pattern, true);
        if (!compiled) return compiled.status();
    }
    return {};
}

RuleDecision RuleEngine::evaluate(const std::vector<Rule>& rules, const RuleInput& input,
                                  std::vector<std::string>* errors) const {
    RuleDecision decision;
    std::vector<Rule> sorted = rules;
    std::stable_sort(sorted.begin(), sorted.end(), [](const Rule& a, const Rule& b) {
        return a.priority < b.priority;
    });
    for (const Rule& rule : sorted) {
        if (!rule.enabled) continue;
        std::string value = field_value(input, rule.match_field);
        bool matched = false;
        if (rule.match_type == "contains") {
            matched = contains_ci(value, rule.pattern);
        } else if (rule.match_type == "equals") {
            matched = equals_ci(value, rule.pattern);
        } else if (rule.match_type == "ext") {
            std::string want = rule.pattern;
            if (!want.empty() && want.front() == '.') want.erase(want.begin());
            matched = equals_ci(input.extension, want) || equals_ci(ext_of(input.filename), want);
        } else if (rule.match_type == "regex") {
            auto compiled = Regex::compile(rule.pattern, true);
            if (!compiled) {
                if (errors) errors->push_back(rule.name + ": " + compiled.status().message);
                continue;
            }
            if (value.size() > kRegexTextCap) value.resize(kRegexTextCap);
            matched = compiled->search(value);
        }
        if (!matched) continue;
        decision.matched_rule_ids.push_back(rule.id);
        if (rule.set_category_id && !decision.category_id) decision.category_id = rule.set_category_id;
        if (rule.add_tag_id &&
            std::find(decision.tag_ids.begin(), decision.tag_ids.end(), *rule.add_tag_id) == decision.tag_ids.end())
            decision.tag_ids.push_back(*rule.add_tag_id);
    }
    return decision;
}

}  // namespace jocasta
