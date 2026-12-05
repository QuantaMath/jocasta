// A small regular-expression engine with a bounded cost. It compiles to a
// Thompson NFA, so matching is linear in text length and cannot backtrack
// catastrophically (Section 11 requires a match time limit for rules).
//
// Supported: literals, ., ^, $, [abc], [a-z], [^...], \d \w \s (and negated
// forms), groups, alternation, *, +, ?, {m}, {m,}, {m,n}. Byte-oriented.
#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "common.h"

namespace jocasta {

class Regex {
public:
    Regex() = default;

    static Result<Regex> compile(std::string_view pattern, bool case_insensitive = false);
    bool valid() const { return !program_.empty(); }
    // Returns false early once `deadline` passes; callers that need a hard
    // time bound pass their own. The default never aborts.
    bool search(std::string_view text,
                std::chrono::steady_clock::time_point deadline =
                    std::chrono::steady_clock::time_point::max()) const;

private:
    struct Range { uint32_t lo, hi; };
    enum class Op : uint8_t { Char, Class, Any, Split, Jump, Start, End, Match };
    struct Instr {
        Op op = Op::Match;
        uint32_t c = 0;
        int out = -1;
        int out1 = -1;
        bool negate = false;
        std::vector<Range> ranges;
    };
    std::vector<Instr> program_;
    bool icase_ = true;
    int start_ = 0;

    friend struct RegexParser;
};

}  // namespace jocasta
