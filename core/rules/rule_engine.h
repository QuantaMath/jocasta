// Rule-based classification (Section 11). Rules run in priority order: the
// first category assignment wins; every matching rule may add tags.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "common.h"
#include "db/repo.h"

namespace jocasta {

struct RuleInput {
    std::string filename;
    std::string mime;
    std::string extension;
    std::string folder;
    std::string text;       // capped before regex matching
};

struct RuleDecision {
    std::optional<int64_t> category_id;
    std::vector<int64_t> tag_ids;
    std::vector<int64_t> matched_rule_ids;
    bool timed_out = false;
};

class RuleEngine {
public:
    static Status validate(const Rule& rule);

    // Evaluates enabled rules. Invalid patterns are skipped and reported in
    // `errors` (never thrown). Stops at `budget_ms` and returns what matched.
    RuleDecision evaluate(const std::vector<Rule>& rules, const RuleInput& input,
                          std::vector<std::string>* errors = nullptr, int budget_ms = 2000) const;
};

}  // namespace jocasta
