#include "doctest.h"

#include <string>

#include "text/tag_norm.h"

using namespace jocasta;

TEST_CASE("tag normalization folds Persian and Arabic letter variants") {
    // Arabic yeh/kaf and Persian yeh/keheh are the same tag for matching.
    CHECK(normalize_tag("كتاب") == normalize_tag("کتاب"));
    CHECK(normalize_tag("يادگيري") == normalize_tag("یادگیری"));
    CHECK(normalize_tag("مدرسه") == normalize_tag("مدرسه"));
    CHECK(normalize_tag("  چند   واژه  ") == "چند واژه");
}

TEST_CASE("tag normalization keeps half-space matchable and display intact") {
    const char* with_zwnj = "می\u200Cرود";
    const char* without = "میرود";
    CHECK(normalize_tag(with_zwnj) == normalize_tag(without));
    // The display spelling keeps the ZWNJ the user typed.
    CHECK(clean_tag_display(with_zwnj) == with_zwnj);
    CHECK(clean_tag_display("  کتاب  ") == "کتاب");
}

TEST_CASE("tag normalization handles digits and mixed scripts") {
    CHECK(normalize_tag("۱۴۰۳") == "1403");
    CHECK(normalize_tag("١٤٠٣") == "1403");
    CHECK(normalize_tag("Book 2024") == "book 2024");
    CHECK(normalize_tag("کتاب ۲۰۲۴") == normalize_tag("کتاب 2024"));
    CHECK(normalize_tag("  ") == "");
    CHECK(normalize_tag("\u200C") == "");
}

TEST_CASE("tag normalization is stable and idempotent") {
    std::string once = normalize_tag("  می\u200Cرود  ");
    std::string twice = normalize_tag(once);
    CHECK(once == twice);
}

TEST_CASE("tag normalization folds variants inside mixed words") {
    // Arabic kaf/yeh next to Persian letters, mid-word rather than alone.
    CHECK(normalize_tag("م\u0643تب") == normalize_tag("م\u06A9تب"));
    CHECK(normalize_tag("عل\u0649") == normalize_tag("عل\u06CC"));
    CHECK(normalize_tag("عل\u0649") == normalize_tag("علی"));
    CHECK(normalize_tag("يادگيري كتاب") == normalize_tag("یادگیری کتاب"));
    CHECK(normalize_tag("م\u064Aخواهم") == normalize_tag("میخواهم"));
}

TEST_CASE("tag normalization folds Arabic-Indic digits in words") {
    CHECK(normalize_tag("کتاب \u0662\u0660\u0662\u0664") == normalize_tag("کتاب 2024"));
    CHECK(normalize_tag("کتاب \u06F2\u06F0\u06F2\u06F4") == normalize_tag("کتاب 2024"));
    CHECK(normalize_tag("Book \u0662\u0660\u0662\u0664") == "book 2024");
}

TEST_CASE("tag keys drop joiners and tatweel while display keeps them") {
    const std::string with_zwnj = "می\u200Cرود";
    const std::string normalized = normalize_tag(with_zwnj);
    CHECK(normalized.find("\u200C") == std::string::npos);
    CHECK(normalized == normalize_tag("میرود"));
    CHECK(clean_tag_display("  می\u200Cرود  ") == with_zwnj);

    // ZWJ and tatweel are visual-only in the key but preserved for display.
    CHECK(normalize_tag("a\u200Db") == "ab");
    CHECK(clean_tag_display("a\u200Db") == "a\u200Db");
    CHECK(normalize_tag("ك\u0640ت\u0640ا\u0640ب") == normalize_tag("کتاب"));
    CHECK(clean_tag_display("ك\u0640ت\u0640ا\u0640ب") == "ك\u0640ت\u0640ا\u0640ب");
}

TEST_CASE("tag normalization strips Latin diacritics and case") {
    CHECK(normalize_tag("Café") == "cafe");
    CHECK(normalize_tag("CAFÉ") == "cafe");
    CHECK(normalize_tag("Ångström") == "angstrom");
    CHECK(normalize_tag("naïve") == "naive");
    // Display keeps the spelling the user typed.
    CHECK(clean_tag_display("Café") == "Café");
}

TEST_CASE("tag normalization handles empty and separator-only input") {
    CHECK(normalize_tag("") == "");
    CHECK(normalize_tag(" \t\n\r ") == "");
    CHECK(normalize_tag("\u200C\u200D\u0640") == "");
    CHECK(clean_tag_display("") == "");
    CHECK(clean_tag_display(" \t\n ") == "");
    CHECK(clean_tag_display("\u200C") == "\u200C");
}

TEST_CASE("precomposed Arabic letters keep one stable key") {
    // NFKD can split these; the normalized key must match the decomposed
    // spelling and must not change on a second pass.
    const char* pairs[][2] = {
        {"\u0623", "\u0627\u0654"},  // alef with hamza above
        {"\u0622", "\u0627\u0653"},  // alef with madda
        {"\u0625", "\u0627\u0655"},  // alef with hamza below
        {"\u0624", "\u0648\u0654"},  // waw with hamza
        {"\u0626", "\u064A\u0654"},  // yeh with hamza
        {"\u06C0", "\u06D5\u0654"},  // heh with yeh above
    };
    for (const auto& pair : pairs) {
        std::string once = normalize_tag(pair[0]);
        CHECK(once == normalize_tag(pair[1]));
        CHECK(normalize_tag(once) == once);
    }
}

TEST_CASE("tag normalization is idempotent across scripts") {
    const char* inputs[] = {
        "",           "   ",          "كتاب",        "کتاب ۲۰۲۴",
        "مصطفى",      "می\u200Cرود",  "كتـــاب",     "Café",
        "Ångström",   "Book 2024",    "\u200C",      "کتاب\u200C ۲۰۲۴",
        "عل\u0649",   "١٢٣٤",      "\u0623",     "\u0622",
        "\u0625",     "\u0624",     "\u0626",     "\u06C0",
    };
    for (const char* input : inputs) {
        std::string once = normalize_tag(input);
        CHECK(normalize_tag(once) == once);
        CHECK(normalize_tag(normalize_tag(once)) == once);
    }
}

