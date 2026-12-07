#include "text/tag_norm.h"

#include <cstdint>

#include "search/fold.h"

namespace jocasta {
namespace {

constexpr uint32_t kZwnj = 0x200C;
constexpr uint32_t kZwj = 0x200D;
constexpr uint32_t kTatweel = 0x0640;
constexpr uint32_t kArabicYeh = 0x064A;
constexpr uint32_t kAlefMaksura = 0x0649;
constexpr uint32_t kArabicKaf = 0x0643;
constexpr uint32_t kPersianYeh = 0x06CC;
constexpr uint32_t kPersianKeheh = 0x06A9;

bool is_space(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x00A0 || cp == 0x202F;
}

bool is_arabic_mark(uint32_t cp) {
    return (cp >= 0x064B && cp <= 0x065F) || cp == 0x0670 || (cp >= 0x06D6 && cp <= 0x06ED);
}

uint32_t fold_tag_codepoint(uint32_t cp) {
    // Persian and Arabic share letters with different code points. Matching
    // both spellings is the whole point of a normalized key.
    if (cp == kArabicYeh || cp == kAlefMaksura) return kPersianYeh;
    if (cp == kArabicKaf) return kPersianKeheh;
    if (cp >= 0x0660 && cp <= 0x0669) return '0' + (cp - 0x0660);
    if (cp >= 0x06F0 && cp <= 0x06F9) return '0' + (cp - 0x06F0);
    return cp;
}

}  // namespace

std::string clean_tag_display(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    bool pending_space = false;
    size_t at = 0;
    while (at < name.size()) {
        uint32_t cp = 0;
        size_t n = utf8_decode(name, at, &cp);
        if (n == 0) break;
        at += n;
        if (is_space(cp)) {
            pending_space = !out.empty();
            continue;
        }
        if (pending_space) {
            out.push_back(' ');
            pending_space = false;
        }
        utf8_append(out, cp);
    }
    return out;
}

std::string normalize_tag(std::string_view name) {
    std::string cleaned = clean_tag_display(name);
    std::string folded;
    folded.reserve(cleaned.size());
    size_t at = 0;
    while (at < cleaned.size()) {
        uint32_t cp = 0;
        size_t n = utf8_decode(cleaned, at, &cp);
        if (n == 0) break;
        at += n;
        // Joiners and tatweel are visual only. Dropping them lets "میرود"
        // match "میرود" while the display text keeps the half-space.
        if (cp == kZwnj || cp == kZwj || cp == kTatweel) continue;
        if (is_arabic_mark(cp)) continue;
        utf8_append(folded, fold_tag_codepoint(cp));
    }
    // fold() lowercases and strips Latin diacritics. NFKD can decompose a
    // precomposed Arabic letter and leave a mark behind, so strip Arabic
    // marks once more; otherwise a second normalization would differ.
    std::string result;
    std::string once = fold(folded);
    result.reserve(once.size());
    size_t pos = 0;
    while (pos < once.size()) {
        uint32_t cp = 0;
        size_t n = utf8_decode(once, pos, &cp);
        if (n == 0) break;
        pos += n;
        if (is_arabic_mark(cp)) continue;
        utf8_append(result, fold_tag_codepoint(cp));
    }
    return result;
}

}  // namespace jocasta
