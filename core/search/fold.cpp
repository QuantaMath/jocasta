#include "search/fold.h"

#include <array>
#include <cstdint>

#include <mupdf/ucdn.h>

namespace jocasta {
namespace {

// Precomposed Latin letters whose base form is an ASCII letter. This covers
// Latin-1, Latin Extended-A, and the Turkish/Romanian letters in Extended-B.
struct LatinMap { uint32_t cp; const char* base; };

constexpr LatinMap kLatin[] = {
    {0x00C0, "a"}, {0x00C1, "a"}, {0x00C2, "a"}, {0x00C3, "a"}, {0x00C4, "a"}, {0x00C5, "a"},
    {0x00C6, "ae"}, {0x00C7, "c"}, {0x00C8, "e"}, {0x00C9, "e"}, {0x00CA, "e"}, {0x00CB, "e"},
    {0x00CC, "i"}, {0x00CD, "i"}, {0x00CE, "i"}, {0x00CF, "i"}, {0x00D0, "d"}, {0x00D1, "n"},
    {0x00D2, "o"}, {0x00D3, "o"}, {0x00D4, "o"}, {0x00D5, "o"}, {0x00D6, "o"}, {0x00D8, "o"},
    {0x00D9, "u"}, {0x00DA, "u"}, {0x00DB, "u"}, {0x00DC, "u"}, {0x00DD, "y"}, {0x00DE, "th"},
    {0x00DF, "ss"},
    {0x00E0, "a"}, {0x00E1, "a"}, {0x00E2, "a"}, {0x00E3, "a"}, {0x00E4, "a"}, {0x00E5, "a"},
    {0x00E6, "ae"}, {0x00E7, "c"}, {0x00E8, "e"}, {0x00E9, "e"}, {0x00EA, "e"}, {0x00EB, "e"},
    {0x00EC, "i"}, {0x00ED, "i"}, {0x00EE, "i"}, {0x00EF, "i"}, {0x00F0, "d"}, {0x00F1, "n"},
    {0x00F2, "o"}, {0x00F3, "o"}, {0x00F4, "o"}, {0x00F5, "o"}, {0x00F6, "o"}, {0x00F8, "o"},
    {0x00F9, "u"}, {0x00FA, "u"}, {0x00FB, "u"}, {0x00FC, "u"}, {0x00FD, "y"}, {0x00FE, "th"},
    {0x00FF, "y"},
    {0x0100, "a"}, {0x0101, "a"}, {0x0102, "a"}, {0x0103, "a"}, {0x0104, "a"}, {0x0105, "a"},
    {0x0106, "c"}, {0x0107, "c"}, {0x0108, "c"}, {0x0109, "c"}, {0x010A, "c"}, {0x010B, "c"},
    {0x010C, "c"}, {0x010D, "c"}, {0x010E, "d"}, {0x010F, "d"}, {0x0110, "d"}, {0x0111, "d"},
    {0x0112, "e"}, {0x0113, "e"}, {0x0114, "e"}, {0x0115, "e"}, {0x0116, "e"}, {0x0117, "e"},
    {0x0118, "e"}, {0x0119, "e"}, {0x011A, "e"}, {0x011B, "e"}, {0x011C, "g"}, {0x011D, "g"},
    {0x011E, "g"}, {0x011F, "g"}, {0x0120, "g"}, {0x0121, "g"}, {0x0122, "g"}, {0x0123, "g"},
    {0x0124, "h"}, {0x0125, "h"}, {0x0126, "h"}, {0x0127, "h"}, {0x0128, "i"}, {0x0129, "i"},
    {0x012A, "i"}, {0x012B, "i"}, {0x012C, "i"}, {0x012D, "i"}, {0x012E, "i"}, {0x012F, "i"},
    {0x0130, "i"}, {0x0131, "i"}, {0x0132, "ij"}, {0x0133, "ij"}, {0x0134, "j"}, {0x0135, "j"},
    {0x0136, "k"}, {0x0137, "k"}, {0x0138, "k"}, {0x0139, "l"}, {0x013A, "l"}, {0x013B, "l"},
    {0x013C, "l"}, {0x013D, "l"}, {0x013E, "l"}, {0x013F, "l"}, {0x0140, "l"}, {0x0141, "l"},
    {0x0142, "l"}, {0x0143, "n"}, {0x0144, "n"}, {0x0145, "n"}, {0x0146, "n"}, {0x0147, "n"},
    {0x0148, "n"}, {0x0149, "n"}, {0x014A, "n"}, {0x014B, "n"}, {0x014C, "o"}, {0x014D, "o"},
    {0x014E, "o"}, {0x014F, "o"}, {0x0150, "o"}, {0x0151, "o"}, {0x0152, "oe"}, {0x0153, "oe"},
    {0x0154, "r"}, {0x0155, "r"}, {0x0156, "r"}, {0x0157, "r"}, {0x0158, "r"}, {0x0159, "r"},
    {0x015A, "s"}, {0x015B, "s"}, {0x015C, "s"}, {0x015D, "s"}, {0x015E, "s"}, {0x015F, "s"},
    {0x0160, "s"}, {0x0161, "s"}, {0x0162, "t"}, {0x0163, "t"}, {0x0164, "t"}, {0x0165, "t"},
    {0x0166, "t"}, {0x0167, "t"}, {0x0168, "u"}, {0x0169, "u"}, {0x016A, "u"}, {0x016B, "u"},
    {0x016C, "u"}, {0x016D, "u"}, {0x016E, "u"}, {0x016F, "u"}, {0x0170, "u"}, {0x0171, "u"},
    {0x0172, "u"}, {0x0173, "u"}, {0x0174, "w"}, {0x0175, "w"}, {0x0176, "y"}, {0x0177, "y"},
    {0x0178, "y"}, {0x0179, "z"}, {0x017A, "z"}, {0x017B, "z"}, {0x017C, "z"}, {0x017D, "z"},
    {0x017E, "z"}, {0x017F, "s"},
    {0x0218, "s"}, {0x0219, "s"}, {0x021A, "t"}, {0x021B, "t"},
    {0x0243, "b"}, {0x0244, "u"}, {0x0245, "v"}, {0x0246, "e"}, {0x0247, "e"},
    {0x0248, "j"}, {0x0249, "j"}, {0x024A, "q"}, {0x024B, "q"}, {0x024C, "r"}, {0x024D, "r"},
    {0x024E, "y"}, {0x024F, "y"},
    // Capital sharp S has only a case mapping (to U+00DF), not a
    // compatibility decomposition, so ucdn leaves it alone.
    {0x1E9E, "ss"},
};

const char* latin_base(uint32_t cp) {
    // The table is sorted; binary search keeps folding fast on long texts.
    size_t lo = 0, hi = std::size(kLatin);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (kLatin[mid].cp < cp) lo = mid + 1;
        else hi = mid;
    }
    return lo < std::size(kLatin) && kLatin[lo].cp == cp ? kLatin[lo].base : nullptr;
}

// Folds one codepoint after applying NFKD. Compatibility decomposition makes
// precomposed and combining-mark spellings produce the same text; the marks
// are then dropped by is_combining_mark(). ucdn recurses already, so the depth
// guard only bounds a malformed decomposition.
void fold_codepoint(std::string& out, uint32_t cp, int depth = 0) {
    if (is_combining_mark(cp)) return;
    // Persian and Arabic spell the same letter with different code points;
    // folding them together makes search and tags agree on identity.
    if (cp == 0x064A || cp == 0x0649) cp = 0x06CC;   // Arabic yeh / alef maksura -> Persian yeh
    if (cp == 0x0643) cp = 0x06A9;                   // Arabic kaf -> Persian keheh
    if (cp == 0x0640) return;                        // tatweel is visual only
    if (cp >= 0x0660 && cp <= 0x0669) cp = '0' + (cp - 0x0660);
    if (cp >= 0x06F0 && cp <= 0x06F9) cp = '0' + (cp - 0x06F0);
    if (cp >= 'A' && cp <= 'Z') { out.push_back(char(cp - 'A' + 'a')); return; }
    if (cp >= 'a' && cp <= 'z') { out.push_back(char(cp)); return; }
    if (cp >= '0' && cp <= '9') { out.push_back(char(cp)); return; }
    if (cp < 0x80) { out.push_back(char(cp)); return; }
    if (const char* base = latin_base(cp)) {
        out.append(base);
        return;
    }
    if (depth < 8) {
        uint32_t parts[18];
        int n = ucdn_compat_decompose(cp, parts);
        if (n > 0) {
            for (int k = 0; k < n; k++) fold_codepoint(out, parts[k], depth + 1);
            return;
        }
    }
    // Keep other scripts intact (Greek, Cyrillic, CJK, Arabic) with a basic
    // lowercase mapping where one exists in the ASCII-adjacent ranges.
    if (cp >= 0x0410 && cp <= 0x042F) cp += 0x20;   // Cyrillic А-Я
    if (cp >= 0x0391 && cp <= 0x03A9) cp += 0x20;   // Greek Α-Ω
    utf8_append(out, cp);
}

}  // namespace

size_t utf8_decode(std::string_view text, size_t offset, uint32_t* cp) {
    if (offset >= text.size()) { *cp = 0; return 0; }
    const auto* p = reinterpret_cast<const unsigned char*>(text.data() + offset);
    unsigned char c = p[0];
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0 && offset + 1 < text.size()) {
        *cp = (uint32_t(c & 0x1F) << 6) | (p[1] & 0x3F);
        return 2;
    }
    if ((c & 0xF0) == 0xE0 && offset + 2 < text.size()) {
        *cp = (uint32_t(c & 0x0F) << 12) | (uint32_t(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        return 3;
    }
    if ((c & 0xF8) == 0xF0 && offset + 3 < text.size()) {
        *cp = (uint32_t(c & 0x07) << 18) | (uint32_t(p[1] & 0x3F) << 12) |
              (uint32_t(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        return 4;
    }
    *cp = 0xFFFD;
    return 1;
}

void utf8_append(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(char(cp));
    } else if (cp < 0x800) {
        out.push_back(char(0xC0 | (cp >> 6)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(char(0xE0 | (cp >> 12)));
        out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(char(0xF0 | (cp >> 18)));
        out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(char(0x80 | (cp & 0x3F)));
    }
}

bool is_combining_mark(uint32_t cp) {
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
           (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF) ||
           (cp >= 0xFE20 && cp <= 0xFE2F);
}

std::string fold_ascii_lower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        uint32_t cp = 0;
        size_t n = utf8_decode(text, i, &cp);
        if (n == 0) break;
        if (cp >= 'A' && cp <= 'Z') cp = cp - 'A' + 'a';
        utf8_append(out, cp);
        i += n;
    }
    return out;
}

std::string fold(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        uint32_t cp = 0;
        size_t n = utf8_decode(text, i, &cp);
        if (n == 0) break;
        i += n;
        fold_codepoint(out, cp);
    }
    return out;
}

}  // namespace jocasta
