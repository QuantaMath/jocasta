#include "rules/regex.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <utility>

namespace jocasta {
namespace {

bool ascii_ieq(uint32_t a, uint32_t b) {
    if (a >= 'A' && a <= 'Z') a += 32;
    if (b >= 'A' && b <= 'Z') b += 32;
    return a == b;
}

struct OutSlot { int instr; bool second; };

struct Frag {
    int start = -1;
    std::vector<OutSlot> outs;
};

}  // namespace

struct RegexParser {
    // Instruction budget for the compiled program, including instructions
    // copied by clone_frag() during repetition expansion.
    static constexpr int kMaxProgramNodes = 4000;
    static constexpr int kMaxRepetition = 1000;

    Regex& re;
    std::string_view p;
    size_t i = 0;
    bool failed = false;
    std::string error;
    int nodes = 0;

    RegexParser(Regex& r, std::string_view pattern) : re(r), p(pattern) {}

    bool eof() const { return i >= p.size(); }
    char peek() const { return eof() ? '\0' : p[i]; }
    char take() { return eof() ? '\0' : p[i++]; }

    int emit(Regex::Op op) {
        if (failed) return -1;
        if (++nodes > kMaxProgramNodes) { failed = true; error = "pattern too complex"; return -1; }
        re.program_.push_back(Regex::Instr{});
        re.program_.back().op = op;
        return static_cast<int>(re.program_.size()) - 1;
    }

    void patch(const std::vector<OutSlot>& outs, int target) {
        for (const auto& o : outs) {
            if (o.instr < 0) continue;
            if (o.second) re.program_[static_cast<size_t>(o.instr)].out1 = target;
            else re.program_[static_cast<size_t>(o.instr)].out = target;
        }
    }

    Frag empty_frag() {
        int j = emit(Regex::Op::Jump);
        if (j < 0) return {};
        return Frag{j, {{j, false}}};
    }

    Frag literal(uint32_t c) {
        int n = emit(Regex::Op::Char);
        if (n < 0) return {};
        re.program_[static_cast<size_t>(n)].c = c;
        return Frag{n, {{n, false}}};
    }

    Frag any() {
        int n = emit(Regex::Op::Any);
        if (n < 0) return {};
        return Frag{n, {{n, false}}};
    }

    Frag anchor(Regex::Op op) {
        int n = emit(op);
        if (n < 0) return {};
        return Frag{n, {{n, false}}};
    }

    Frag concat(Frag a, Frag b) {
        patch(a.outs, b.start);
        a.outs = b.outs;
        return a;
    }

    Frag alternate(Frag a, Frag b) {
        int s = emit(Regex::Op::Split);
        if (s < 0) return {};
        re.program_[static_cast<size_t>(s)].out = a.start;
        re.program_[static_cast<size_t>(s)].out1 = b.start;
        a.outs.insert(a.outs.end(), b.outs.begin(), b.outs.end());
        return Frag{s, a.outs};
    }

    // Repetitions need independent copies: reusing one fragment would make
    // every repetition share the same exit slot.
    Frag clone_frag(const Frag& src) {
        if (failed) return {};
        std::unordered_map<int, int> map;
        auto copy = [&](auto&& self, int idx) -> int {
            if (idx < 0) return -1;
            if (failed) return -1;
            auto it = map.find(idx);
            if (it != map.end()) return it->second;
            // Cloned instructions count against the same budget as emitted ones.
            if (++nodes > kMaxProgramNodes) {
                failed = true;
                error = "pattern too complex";
                return -1;
            }
            int n = static_cast<int>(re.program_.size());
            Regex::Instr instr = re.program_[static_cast<size_t>(idx)];
            re.program_.push_back(std::move(instr));
            map[idx] = n;
            re.program_[static_cast<size_t>(n)].out = self(self, re.program_[static_cast<size_t>(idx)].out);
            re.program_[static_cast<size_t>(n)].out1 = self(self, re.program_[static_cast<size_t>(idx)].out1);
            return n;
        };
        Frag out;
        out.start = copy(copy, src.start);
        if (failed) return {};
        for (const auto& slot : src.outs) {
            auto it = map.find(slot.instr);
            if (it != map.end()) out.outs.push_back({it->second, slot.second});
        }
        return out;
    }

    Frag repeat(Frag body, int min, int max, bool greedy) {
        Frag result;
        bool have = false;
        for (int k = 0; k < min; k++) {
            Frag copy = clone_frag(body);
            if (failed) return {};
            if (!have) { result = copy; have = true; }
            else result = concat(result, copy);
        }
        if (max < 0) {
            Frag loop = clone_frag(body);
            if (failed) return {};
            int s = emit(Regex::Op::Split);
            if (s < 0) return {};
            if (!have) {
                result.start = s;
                result.outs.clear();
                have = true;
            } else {
                patch(result.outs, s);
            }
            if (greedy) {
                re.program_[static_cast<size_t>(s)].out = loop.start;
                re.program_[static_cast<size_t>(s)].out1 = -1;
            } else {
                re.program_[static_cast<size_t>(s)].out = -1;
                re.program_[static_cast<size_t>(s)].out1 = loop.start;
            }
            patch(loop.outs, s);
            result.outs.clear();
            result.outs.push_back({s, greedy ? true : false});
            return result;
        }
        for (int k = min; k < max; k++) {
            Frag opt = clone_frag(body);
            if (failed) return {};
            int s = emit(Regex::Op::Split);
            if (s < 0) return {};
            if (greedy) {
                re.program_[static_cast<size_t>(s)].out = opt.start;
                re.program_[static_cast<size_t>(s)].out1 = -1;
            } else {
                re.program_[static_cast<size_t>(s)].out = -1;
                re.program_[static_cast<size_t>(s)].out1 = opt.start;
            }
            opt.outs.push_back({s, greedy ? true : false});
            if (!have) { result = Frag{s, opt.outs}; have = true; }
            else result = concat(result, Frag{s, opt.outs});
        }
        if (!have) return empty_frag();
        return result;
    }

    Frag parse_alt() {
        Frag left = parse_seq();
        while (!failed && peek() == '|') {
            take();
            Frag right = parse_seq();
            left = alternate(left, right);
        }
        return left;
    }

    Frag parse_seq() {
        bool have = false;
        Frag result;
        while (!failed && !eof() && peek() != ')' && peek() != '|') {
            Frag atom = parse_atom();
            if (failed) return {};
            atom = parse_quantifier(atom);
            if (!have) { result = atom; have = true; }
            else result = concat(result, atom);
        }
        if (!have) return empty_frag();
        return result;
    }

    Frag parse_quantifier(Frag atom) {
        if (failed || eof()) return atom;
        char c = peek();
        int min = 0, max = 0;
        bool bounded = false;
        if (c == '*') { min = 0; max = -1; take(); }
        else if (c == '+') { min = 1; max = -1; take(); }
        else if (c == '?') { min = 0; max = 1; take(); }
        else if (c == '{') {
            size_t save = i;
            take();
            int a = 0, b = 0;
            bool digits = false;
            while (!eof() && std::isdigit(static_cast<unsigned char>(peek()))) {
                int d = take() - '0';
                if (a <= kMaxRepetition) a = a * 10 + d;
                digits = true;
            }
            if (!digits) { i = save; return atom; }
            if (peek() == '}') { take(); min = max = a; bounded = true; }
            else if (peek() == ',') {
                take();
                bool has_b = false;
                while (!eof() && std::isdigit(static_cast<unsigned char>(peek()))) {
                    int d = take() - '0';
                    if (b <= kMaxRepetition) b = b * 10 + d;
                    has_b = true;
                }
                if (peek() != '}') { i = save; return atom; }
                take();
                min = a; max = has_b ? b : -1; bounded = true;
            } else { i = save; return atom; }
            if (bounded && max >= 0 && max < min) { failed = true; error = "bad repetition"; return {}; }
            if (bounded && (min > kMaxRepetition || max > kMaxRepetition)) {
                failed = true;
                error = "repetition too large";
                return {};
            }
        }
        if (c == '*' || c == '+' || c == '?' || bounded) {
            if (peek() == '?') take();
            Frag out = repeat(atom, min, max, true);
            if (!failed && !eof() && (peek() == '*' || peek() == '+' || peek() == '?')) {
                failed = true;
                error = "stacked quantifiers";
            }
            return out;
        }
        return atom;
    }

    void add_predefined(Regex::Instr& in, char e) {
        switch (e) {
            case 'd': in.ranges.push_back({'0', '9'}); break;
            case 'D': in.negate = true; in.ranges.push_back({'0', '9'}); break;
            case 'w':
                in.ranges.push_back({'a', 'z'}); in.ranges.push_back({'A', 'Z'});
                in.ranges.push_back({'0', '9'}); in.ranges.push_back({'_', '_'});
                break;
            case 'W':
                in.negate = true;
                in.ranges.push_back({'a', 'z'}); in.ranges.push_back({'A', 'Z'});
                in.ranges.push_back({'0', '9'}); in.ranges.push_back({'_', '_'});
                break;
            case 's':
                in.ranges.push_back({' ', ' '}); in.ranges.push_back({'\t', '\t'});
                in.ranges.push_back({'\n', '\n'}); in.ranges.push_back({'\r', '\r'});
                in.ranges.push_back({'\f', '\f'});
                break;
            case 'S':
                in.negate = true;
                in.ranges.push_back({' ', ' '}); in.ranges.push_back({'\t', '\t'});
                in.ranges.push_back({'\n', '\n'}); in.ranges.push_back({'\r', '\r'});
                in.ranges.push_back({'\f', '\f'});
                break;
            default: break;
        }
    }

    Frag parse_class() {
        int n = emit(Regex::Op::Class);
        if (n < 0) return {};
        auto& in = re.program_[static_cast<size_t>(n)];
        if (!eof() && peek() == '^') { take(); in.negate = true; }
        bool first = true;
        while (!eof() && (peek() != ']' || first)) {
            first = false;
            uint32_t lo = 0;
            char c = take();
            if (c == '\\') {
                if (eof()) { failed = true; error = "bad class"; return {}; }
                char e = take();
                if (e == 'd' || e == 'w' || e == 's' || e == 'D' || e == 'W' || e == 'S') {
                    add_predefined(in, e);
                    continue;
                }
                lo = static_cast<unsigned char>(e);
            } else {
                lo = static_cast<unsigned char>(c);
            }
            uint32_t hi = lo;
            if (!eof() && peek() == '-' && i + 1 < p.size() && p[i + 1] != ']') {
                take();
                char e = take();
                if (e == '\\' && !eof()) e = take();
                hi = static_cast<unsigned char>(e);
                if (hi < lo) std::swap(lo, hi);
            }
            in.ranges.push_back({lo, hi});
        }
        if (peek() == ']') take();
        else { failed = true; error = "missing ]"; return {}; }
        return Frag{n, {{n, false}}};
    }

    Frag parse_atom() {
        char c = take();
        switch (c) {
            case '(': {
                if (!eof() && peek() == '?') {
                    take();
                    if (!eof() && peek() == ':') take();
                    else if (!eof() && peek() == 'i') {
                        take();
                        if (peek() == ')') { take(); return parse_alt(); }
                    }
                }
                Frag inner = parse_alt();
                if (failed) return {};
                if (peek() == ')') take();
                else { failed = true; error = "missing )"; return {}; }
                return inner;
            }
            case '[': return parse_class();
            case '.': return any();
            case '^': return anchor(Regex::Op::Start);
            case '$': return anchor(Regex::Op::End);
            case '\\': {
                if (eof()) { failed = true; error = "trailing backslash"; return {}; }
                char e = take();
                if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S') {
                    int n = emit(Regex::Op::Class);
                    if (n < 0) return {};
                    add_predefined(re.program_[static_cast<size_t>(n)], e);
                    return Frag{n, {{n, false}}};
                }
                return literal(static_cast<unsigned char>(e));
            }
            default:
                return literal(static_cast<unsigned char>(c));
        }
    }
};

Result<Regex> Regex::compile(std::string_view pattern, bool case_insensitive) {
    if (pattern.size() > 1024)
        return Status::error(Error::invalid_argument, "regex pattern longer than 1024 bytes");
    Regex re;
    re.icase_ = case_insensitive;
    RegexParser parser(re, pattern);
    Frag body = parser.parse_alt();
    if (parser.failed)
        return Status::error(Error::invalid_argument, "invalid regex: " + parser.error);
    int match = parser.emit(Op::Match);
    if (match < 0) return Status::error(Error::invalid_argument, "regex too complex");
    parser.patch(body.outs, match);
    re.start_ = body.start;
    return re;
}

bool Regex::search(std::string_view text, std::chrono::steady_clock::time_point deadline) const {
    if (program_.empty() || start_ < 0) return false;
    const int n = static_cast<int>(program_.size());
    const int len = static_cast<int>(text.size());
    std::vector<uint8_t> mark(static_cast<size_t>(n), 0);
    std::vector<int> cur, nxt, stack;
    const bool timed = deadline != std::chrono::steady_clock::time_point::max();

    // Epsilon closure as an explicit stack: recursion depth would otherwise
    // follow the program size and could overflow a worker thread's stack.
    auto add = [&](int idx, int pos, uint8_t s, std::vector<int>& out) {
        stack.clear();
        stack.push_back(idx);
        while (!stack.empty()) {
            int at = stack.back();
            stack.pop_back();
            if (at < 0) continue;
            if (mark[static_cast<size_t>(at)] == s) continue;
            mark[static_cast<size_t>(at)] = s;
            const Instr& in = program_[static_cast<size_t>(at)];
            switch (in.op) {
                case Op::Jump:
                    stack.push_back(in.out);
                    break;
                case Op::Split:
                    stack.push_back(in.out1);
                    stack.push_back(in.out);
                    break;
                case Op::Start:
                    if (pos == 0) stack.push_back(in.out);
                    break;
                case Op::End:
                    if (pos == len) stack.push_back(in.out);
                    break;
                default:
                    out.push_back(at);
                    break;
            }
        }
    };

    uint8_t stamp = 0;
    cur.clear();
    stamp = 1;
    add(start_, 0, stamp, cur);
    for (int pos = 0; pos <= len; pos++) {
        if (timed && (pos & 63) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
        for (int idx : cur)
            if (program_[static_cast<size_t>(idx)].op == Op::Match) return true;
        if (pos == len) break;

        nxt.clear();
        uint8_t nstamp = static_cast<uint8_t>(stamp + 1);
        if (nstamp == 0) { std::fill(mark.begin(), mark.end(), 0); nstamp = 1; }
        const auto ch = static_cast<unsigned char>(text[static_cast<size_t>(pos)]);
        for (int idx : cur) {
            const Instr& in = program_[static_cast<size_t>(idx)];
            bool hit = false;
            switch (in.op) {
                case Op::Any: hit = ch != '\n'; break;
                case Op::Char: hit = icase_ ? ascii_ieq(ch, in.c) : ch == in.c; break;
                case Op::Class: {
                    bool inside = false;
                    for (const auto& r : in.ranges)
                        if (ch >= r.lo && ch <= r.hi) { inside = true; break; }
                    if (!inside && icase_ && std::isalpha(ch)) {
                        unsigned char other = static_cast<unsigned char>(
                            std::islower(ch) ? std::toupper(ch) : std::tolower(ch));
                        for (const auto& r : in.ranges)
                            if (other >= r.lo && other <= r.hi) { inside = true; break; }
                    }
                    hit = in.negate ? !inside : inside;
                    break;
                }
                default: break;
            }
            if (hit) add(in.out, pos + 1, nstamp, nxt);
        }
        // Unanchored search: every position may start a new match.
        add(start_, pos + 1, nstamp, nxt);
        cur.swap(nxt);
        stamp = nstamp;
    }
    return false;
}

}  // namespace jocasta
