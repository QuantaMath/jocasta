#include "rules/rule_engine.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <unordered_map>

#include "rules/regex.h"
#include "search/fold.h"

namespace jocasta {
namespace {

constexpr size_t kRegexTextCap = 1024 * 1024;

// Section 11 requires a match time limit. The Thompson NFA is already linear,
// but a document still runs every rule, so stop once the budget is exhausted.
constexpr size_t kRegexCacheLimit = 256;

// RuleEngine is often a temporary, so keep compiled patterns per worker thread
// instead of recompiling the same rule for every document.
struct RegexCache {
    std::unordered_map<std::string, Result<Regex>> entries;

    const Result<Regex>& get(const std::string& pattern) {
        auto it = entries.find(pattern);
        if (it != entries.end()) return it->second;
        if (entries.size() >= kRegexCacheLimit) entries.clear();
        return entries.emplace(pattern, Regex::compile(pattern, true)).first->second;
    }
};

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

bool contains_folded(std::string_view folded_haystack, std::string_view needle) {
    if (needle.empty()) return true;
    return folded_haystack.find(fold(needle)) != std::string::npos;
}

bool equals_folded(std::string_view folded_haystack, std::string_view value) {
    return folded_haystack == fold(value);
}

std::string_view field_value(const RuleInput& in, std::string_view field) {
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
    if (rule.pattern.empty())
        return Status::error(Error::invalid_argument, "rule pattern is empty");
    if (rule.match_type == "regex") {
        auto compiled = Regex::compile(rule.pattern, true);
        if (!compiled) return compiled.status();
    }
    return {};
}

RuleDecision RuleEngine::evaluate(const std::vector<Rule>& rules, const RuleInput& input,
                                  std::vector<std::string>* errors, int budget_ms) const {
    RuleDecision decision;
    std::vector<Rule> sorted = rules;
    std::stable_sort(sorted.begin(), sorted.end(), [](const Rule& a, const Rule& b) {
        return a.priority < b.priority;
    });
    thread_local RegexCache regex_cache;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, budget_ms));
    const std::string folded_text = fold(input.text);
    bool truncation_reported = false;
    for (const Rule& rule : sorted) {
        if (!rule.enabled) continue;
        if (std::chrono::steady_clock::now() >= deadline) {
            if (errors) errors->push_back("rule evaluation timed out");
            decision.timed_out = true;
            break;
        }
        std::string_view value = field_value(input, rule.match_field);
        const bool text_field = rule.match_field == "text";
        bool matched = false;
        if (rule.match_type == "contains") {
            matched = text_field ? contains_folded(folded_text, rule.pattern) : contains_ci(value, rule.pattern);
        } else if (rule.match_type == "equals") {
            matched = text_field ? equals_folded(folded_text, rule.pattern) : equals_ci(value, rule.pattern);
        } else if (rule.match_type == "ext") {
            std::string want = rule.pattern;
            if (!want.empty() && want.front() == '.') want.erase(want.begin());
            matched = equals_ci(input.extension, want) || equals_ci(ext_of(input.filename), want);
        } else if (rule.match_type == "regex") {
            const Result<Regex>& compiled = regex_cache.get(rule.pattern);
            if (!compiled) {
                if (errors) errors->push_back(rule.name + ": " + compiled.status().message);
                continue;
            }
            std::string_view regex_value = value;
            if (regex_value.size() > kRegexTextCap) {
                size_t cut = kRegexTextCap;
                while (cut > 0 && (static_cast<unsigned char>(regex_value[cut]) & 0xC0) == 0x80) --cut;
                regex_value = regex_value.substr(0, cut);
                if (!truncation_reported) {
                    if (errors) errors->push_back(rule.name + ": text truncated to 1 MiB");
                    truncation_reported = true;
                }
            }
            matched = compiled->search(regex_value, deadline);
            if (!matched && std::chrono::steady_clock::now() >= deadline) {
                if (errors) errors->push_back("rule evaluation timed out");
                decision.timed_out = true;
                break;
            }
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
