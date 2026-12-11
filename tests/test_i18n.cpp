#include "doctest.h"

#include <cstdint>
#include <cstring>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "i18n/jalali.h"
#include "i18n/locale.h"

using namespace jocasta;

namespace {
JalaliDate j(int y, int m, int d) { return {y, m, d}; }
CivilDate g(int y, int m, int d) { return {y, m, d}; }
bool same(const CivilDate& a, const CivilDate& b) {
    return a.year == b.year && a.month == b.month && a.day == b.day;
}
bool same(const JalaliDate& a, const JalaliDate& b) {
    return a.year == b.year && a.month == b.month && a.day == b.day;
}
bool is_zero(const CivilDate& d) { return d.year == 0 && d.month == 0 && d.day == 0; }
bool is_zero(const JalaliDate& d) { return d.year == 0 && d.month == 0 && d.day == 0; }
}  // namespace

TEST_CASE("Gregorian to Jalali conversion matches known new years") {
    struct Case { CivilDate gregorian; JalaliDate jalali; };
    const Case cases[] = {
        {g(2020, 3, 20), j(1399, 1, 1)},
        {g(2021, 3, 21), j(1400, 1, 1)},
        {g(2022, 3, 21), j(1401, 1, 1)},
        {g(2023, 3, 21), j(1402, 1, 1)},
        {g(2024, 3, 20), j(1403, 1, 1)},
        {g(2025, 3, 21), j(1404, 1, 1)},
        {g(2026, 3, 21), j(1405, 1, 1)},
        {g(1979, 2, 11), j(1357, 11, 22)},
        {g(2000, 1, 1), j(1378, 10, 11)},
    };
    for (const Case& c : cases) {
        JalaliDate got = gregorian_to_jalali(c.gregorian);
        CHECK(got.year == c.jalali.year);
        CHECK(got.month == c.jalali.month);
        CHECK(got.day == c.jalali.day);
    }
}

TEST_CASE("Jalali to Gregorian round-trips every day of a leap year") {
    for (int month = 1; month <= 12; month++) {
        int days = jalali_month_days(1403, month);
        for (int day = 1; day <= days; day++) {
            JalaliDate source = j(1403, month, day);
            CivilDate gregorian = jalali_to_gregorian(source);
            JalaliDate back = gregorian_to_jalali(gregorian);
            CHECK(back.year == source.year);
            CHECK(back.month == source.month);
            CHECK(back.day == source.day);
        }
    }
    for (int month = 1; month <= 12; month++) {
        int days = jalali_month_days(1404, month);
        for (int day = 1; day <= days; day++) {
            JalaliDate source = j(1404, month, day);
            JalaliDate back = gregorian_to_jalali(jalali_to_gregorian(source));
            CHECK(back.year == source.year);
            CHECK(back.month == source.month);
            CHECK(back.day == source.day);
        }
    }
}

TEST_CASE("Jalali leap years and month boundaries") {
    CHECK(jalali_is_leap(1399));
    CHECK(jalali_is_leap(1403));
    CHECK_FALSE(jalali_is_leap(1402));
    CHECK_FALSE(jalali_is_leap(1404));
    CHECK(jalali_month_days(1403, 6) == 31);
    CHECK(jalali_month_days(1403, 7) == 30);
    CHECK(jalali_month_days(1403, 12) == 30);
    CHECK(jalali_month_days(1404, 12) == 29);
    CHECK(valid_jalali_date(1403, 12, 30));
    CHECK_FALSE(valid_jalali_date(1404, 12, 30));
    CHECK_FALSE(valid_jalali_date(1403, 13, 1));
    CHECK(valid_gregorian_date(2024, 2, 29));
    CHECK_FALSE(valid_gregorian_date(2023, 2, 29));
}

TEST_CASE("date ranges cross month and year boundaries") {
    JalaliDate start = j(1403, 6, 31);
    JalaliDate end = j(1403, 7, 1);
    CivilDate a = jalali_to_gregorian(start);
    CivilDate b = jalali_to_gregorian(end);
    CHECK(days_from_civil(b) - days_from_civil(a) == 1);

    JalaliDate year_end = j(1403, 12, 30);
    JalaliDate next_year = j(1404, 1, 1);
    CHECK(days_from_civil(jalali_to_gregorian(next_year)) -
              days_from_civil(jalali_to_gregorian(year_end)) == 1);
}

TEST_CASE("timestamp formatting applies a timezone and the selected calendar") {
    // 21:30 UTC plus Iran's +03:30 lands on the next Jalali day.
    CHECK(format_timestamp("2024-03-20T21:30:00Z", Locale::persian, Calendar::jalali, 210) ==
          "۱۴۰۳-۰۱-۰۲ ۰۱:۰۰");
    CHECK(format_timestamp("2024-03-20T21:30:00Z", Locale::english, Calendar::gregorian, 210) ==
          "2024-03-21 01:00");
    CHECK(format_timestamp("2024-03-20T02:00:00Z", Locale::english, Calendar::gregorian, -300) ==
          "2024-03-19 21:00");
    CHECK(format_timestamp("2024-03-20T12:00:00Z", Locale::english, Calendar::gregorian, 0) ==
          "2024-03-20 12:00");
}

TEST_CASE("date presentation supports both calendars and styles") {
    CHECK(format_date("2024-03-20", Locale::english, Calendar::gregorian) == "2024-03-20");
    CHECK(format_date("2024-03-20", Locale::english, Calendar::jalali) == "1403-01-01");
    CHECK(format_date("2024-03-20", Locale::persian, Calendar::jalali) == "۱۴۰۳-۰۱-۰۱");
    CHECK(format_date("2024-03-20", Locale::persian, Calendar::jalali, DateStyle::long_date) ==
          "۱ فروردین ۱۴۰۳");
    CHECK(format_date("2024-03-20", Locale::persian, Calendar::gregorian, DateStyle::long_date) ==
          "۲۰ March ۲۰۲۴");
    CHECK(format_date("not a date", Locale::persian, Calendar::jalali) == "not a date");
}

TEST_CASE("number and currency formatting use locale digits") {
    CHECK(format_number(1234567, Locale::english) == "1,234,567");
    CHECK(format_number(1234567, Locale::persian) == "۱٬۲۳۴٬۵۶۷");
    CHECK(format_number(-9876, Locale::persian) == "-۹٬۸۷۶");
    CHECK(format_number(42, Locale::persian, false) == "۴۲");
    CHECK(format_currency(1234.5, "ریال", Locale::persian) == "۱٬۲۳۴٫۵۰ ریال");
    CHECK(format_currency(12.05, "USD", Locale::english) == "USD 12.05");
}

TEST_CASE("Persian and Western digit input parse the same value") {
    int64_t value = 0;
    CHECK(parse_localized_int("۱۲۳۴", &value));
    CHECK(value == 1234);
    CHECK(parse_localized_int("۱٬۲۳۴", &value));
    CHECK(value == 1234);
    CHECK(parse_localized_int("-۱۲۳", &value));
    CHECK(value == -123);
    CHECK(parse_localized_int("1234", &value));
    CHECK(value == 1234);
    CHECK_FALSE(parse_localized_int("12x", &value));
    CHECK(to_western_digits("۱۲۳۴۵۶۷۸۹۰") == "1234567890");
    CHECK(to_western_digits("١٢٣٤٥٦٧٨٩٠") == "1234567890");
}

TEST_CASE("Jalali leap years fill a full 33-year cycle") {
    int leap_count = 0;
    for (int year = 1391; year < 1391 + 33; ++year) {
        bool leap = jalali_is_leap(year);
        if (leap) leap_count++;
        // Esfand has the extra day; every other month is unaffected.
        CHECK(jalali_month_days(year, 12) == (leap ? 30 : 29));
        CivilDate start = jalali_to_gregorian(j(year, 1, 1));
        CivilDate next = jalali_to_gregorian(j(year + 1, 1, 1));
        CHECK(days_from_civil(next) - days_from_civil(start) == (leap ? 366 : 365));
    }
    CHECK(leap_count == 8);

    // Pin the leap years themselves so a shift in the cycle is visible.
    const int expected[] = {1391, 1395, 1399, 1403, 1408, 1412, 1416, 1420};
    int index = 0;
    for (int year = 1391; year < 1391 + 33; ++year) {
        if (jalali_is_leap(year)) {
            REQUIRE(index < 8);
            CHECK(year == expected[index]);
            index++;
        }
    }
}

TEST_CASE("Jalali month boundaries and the last day of Esfand") {
    for (int year : {1403, 1404}) {
        for (int month = 1; month <= 12; ++month) {
            const int days = jalali_month_days(year, month);
            CHECK(days >= 29);
            CHECK(days <= 31);
            CHECK(valid_jalali_date(year, month, 1));
            CHECK(valid_jalali_date(year, month, days));
            CHECK_FALSE(valid_jalali_date(year, month, days + 1));
            if (month < 12) {
                CivilDate last = jalali_to_gregorian(j(year, month, days));
                CivilDate next = jalali_to_gregorian(j(year, month + 1, 1));
                CHECK(days_from_civil(next) - days_from_civil(last) == 1);
            }
        }
    }

    CHECK(same(jalali_to_gregorian(j(1403, 12, 30)), g(2025, 3, 20)));
    CHECK(same(jalali_to_gregorian(j(1404, 12, 29)), g(2026, 3, 20)));
    CHECK(same(jalali_to_gregorian(j(1403, 7, 1)), g(2024, 9, 22)));
    CHECK(same(gregorian_to_jalali(g(2025, 3, 20)), j(1403, 12, 30)));
    CHECK(same(gregorian_to_jalali(g(2026, 3, 20)), j(1404, 12, 29)));
}

TEST_CASE("Gregorian and Jalali dates round-trip every day from 1900 to 2100") {
    const int64_t first = days_from_civil(g(1900, 1, 1));
    const int64_t last = days_from_civil(g(2100, 12, 31));
    REQUIRE(last > first);
    int64_t checked = 0;
    int mismatches = 0;
    for (int64_t day = first; day <= last; ++day) {
        CivilDate original = civil_from_days(day);
        JalaliDate jalali = gregorian_to_jalali(original);
        CivilDate back = jalali_to_gregorian(jalali);
        const bool in_range = jalali.month >= 1 && jalali.month <= 12 && jalali.day >= 1 &&
                              jalali.day <= jalali_month_days(jalali.year, jalali.month);
        if (!same(original, back) || !in_range) mismatches++;
        checked++;
    }
    CHECK(checked == 73414);
    CHECK(mismatches == 0);
}

TEST_CASE("invalid and out-of-range dates are rejected safely") {
    // Leap days follow the Gregorian rule, including century exceptions.
    CHECK(valid_gregorian_date(2024, 2, 29));
    CHECK(valid_gregorian_date(2000, 2, 29));
    CHECK_FALSE(valid_gregorian_date(2023, 2, 29));
    CHECK_FALSE(valid_gregorian_date(1900, 2, 29));
    CHECK_FALSE(valid_gregorian_date(2024, 0, 10));
    CHECK_FALSE(valid_gregorian_date(2024, 13, 10));
    CHECK_FALSE(valid_gregorian_date(2024, 1, 0));
    CHECK_FALSE(valid_gregorian_date(2024, 1, 32));

    CHECK_FALSE(valid_jalali_date(1403, 0, 1));
    CHECK_FALSE(valid_jalali_date(1403, 13, 1));
    CHECK_FALSE(valid_jalali_date(1403, 1, 0));
    CHECK_FALSE(valid_jalali_date(1403, 1, 32));
    CHECK_FALSE(valid_jalali_date(1403, 7, 31));   // 30-day month
    CHECK_FALSE(valid_jalali_date(1404, 12, 30));  // common-year Esfand

    CHECK(same(gregorian_to_jalali(g(2024, 2, 29)), j(1402, 12, 10)));
    CHECK(same(jalali_to_gregorian(j(1402, 12, 10)), g(2024, 2, 29)));
    CHECK(is_zero(gregorian_to_jalali(g(2023, 2, 29))));
    CHECK(is_zero(jalali_to_gregorian(j(1404, 12, 30))));

    // The break table bounds the supported Jalali years.
    CHECK_FALSE(valid_jalali_date(5000, 1, 1));
    CHECK_FALSE(valid_jalali_date(-1000, 1, 1));
    CHECK(jalali_month_days(5000, 1) == 0);
    CHECK(jalali_month_days(5000, 12) == 0);
    CHECK(is_zero(jalali_to_gregorian(j(5000, 1, 1))));
    CHECK(is_zero(gregorian_to_jalali(g(1, 1, 1))));
}

TEST_CASE("date presentation rejects malformed ISO instead of truncating it") {
    const char* unchanged[] = {"",          "not a date", "2024-3-20", "2024-03-2",
                               "2024-03-200", "2024-03-20xyz", "2024-13-01",
                               "2024-00-10", "2024-01-00", "2023-02-29"};
    for (const char* text : unchanged) {
        CHECK(format_date(text, Locale::english, Calendar::gregorian) == text);
        CHECK(format_date(text, Locale::persian, Calendar::jalali) == text);
    }
    CHECK(format_date("2024-02-29", Locale::english, Calendar::gregorian) == "2024-02-29");
    CHECK(format_date("2024-02-29", Locale::english, Calendar::jalali) == "1402-12-10");
    // A timestamp is accepted; only its date part is presented.
    CHECK(format_date("2024-03-20T23:59:59Z", Locale::english, Calendar::jalali) == "1403-01-01");
    CHECK(format_date("2024-03-20 23:59:59Z", Locale::english, Calendar::jalali) == "1403-01-01");
    // Jalali year 0 is inside the break table; it must not look like failure.
    CHECK(format_date("0621-03-21", Locale::english, Calendar::jalali) == "0000-01-01");
}

TEST_CASE("presentation never rewrites the canonical Gregorian timestamp") {
    const std::string iso = "2024-03-20T21:30:00Z";
    auto before = parse_iso_date(iso);
    REQUIRE(before);
    CHECK(same(*before, g(2024, 3, 20)));

    CHECK(format_timestamp(iso, Locale::persian, Calendar::jalali, 210) ==
          "۱۴۰۳-۰۱-۰۲ ۰۱:۰۰");

    auto after = parse_iso_date(iso);
    REQUIRE(after);
    CHECK(same(*after, g(2024, 3, 20)));
}

TEST_CASE("timestamp formatting crosses day boundaries in both directions") {
    CHECK(format_timestamp("2024-03-20T00:00:00Z", Locale::english, Calendar::gregorian, -1) ==
          "2024-03-19 23:59");
    CHECK(format_timestamp("2024-03-20T23:30:00Z", Locale::english, Calendar::gregorian, 60) ==
          "2024-03-21 00:30");
    CHECK(format_timestamp("2024-12-31T23:59:00Z", Locale::english, Calendar::gregorian, 330) ==
          "2025-01-01 05:29");
    CHECK(format_timestamp("2024-01-01T00:00:00Z", Locale::english, Calendar::gregorian, -330) ==
          "2023-12-31 18:30");
    // A negative offset can step back into the previous Jalali year.
    CHECK(format_timestamp("2024-03-20T02:00:00Z", Locale::persian, Calendar::jalali, -210) ==
          "۱۴۰۲-۱۲-۲۹ ۲۲:۳۰");
    CHECK(format_timestamp("2024-03-20T12:00:05Z", Locale::english, Calendar::gregorian, 0) ==
          "2024-03-20 12:00:05");
}

TEST_CASE("timestamp formatting handles the epoch and invalid clock fields") {
    CHECK(format_timestamp("1970-01-01T00:00:00Z", Locale::english, Calendar::gregorian, 0) ==
          "1970-01-01 00:00");
    CHECK(format_timestamp("1970-01-01T00:00:00Z", Locale::english, Calendar::gregorian, -300) ==
          "1969-12-31 19:00");
    CHECK(format_timestamp("1970-01-01T00:00:00Z", Locale::english, Calendar::gregorian, 330) ==
          "1970-01-01 05:30");
    CHECK(format_timestamp("1970-01-01T00:00:00Z", Locale::persian, Calendar::jalali, 0) ==
          "۱۳۴۸-۱۰-۱۱ ۰۰:۰۰");

    const char* unchanged[] = {"2024-03-20T24:00:00Z", "2024-03-20T12:60:00Z",
                               "2024-03-20T12:00:60Z", "2024-03-20T12:00:0Z",
                               "2024-03-20T12",         "2023-02-29T00:00:00Z",
                               "2024-13-01T00:00:00Z",  "2024-03-20T12:00:xxZ"};
    for (const char* text : unchanged) {
        CHECK(format_timestamp(text, Locale::english, Calendar::gregorian, 0) == text);
    }
}

TEST_CASE("localized integer parsing tolerates locale whitespace and mixed digits") {
    int64_t value = 0;
    CHECK(parse_localized_int("۱۲3٤", &value));  // Persian 12, ASCII 3, Arabic-Indic 4
    CHECK(value == 1234);
    CHECK(parse_localized_int("  42  ", &value));
    CHECK(value == 42);
    CHECK(parse_localized_int("\t42\n", &value));
    CHECK(value == 42);
    CHECK(parse_localized_int("\u00A042\u00A0", &value));
    CHECK(value == 42);
    CHECK(parse_localized_int("+ 7", &value));
    CHECK(value == 7);
    CHECK(parse_localized_int("1٬234", &value));
    CHECK(value == 1234);
    CHECK(parse_localized_int("1,234,567", &value));
    CHECK(value == 1234567);
    CHECK(to_western_digits("a۱۲b٣c") == "a12b3c");

    CHECK_FALSE(parse_localized_int("", &value));
    CHECK_FALSE(parse_localized_int("   ", &value));
    CHECK_FALSE(parse_localized_int("+", &value));
    CHECK_FALSE(parse_localized_int("-", &value));
    CHECK_FALSE(parse_localized_int("१२३", &value));  // Devanagari digits
    CHECK_FALSE(parse_localized_int("12x", &value));
    CHECK_FALSE(parse_localized_int("12.5", &value));
}

TEST_CASE("localized integer parsing rejects overflow at the int64 limits") {
    int64_t value = 0;
    CHECK(parse_localized_int("9223372036854775807", &value));
    CHECK(value == INT64_MAX);
    CHECK(parse_localized_int("-9223372036854775808", &value));
    CHECK(value == INT64_MIN);
    CHECK_FALSE(parse_localized_int("9223372036854775808", &value));
    CHECK_FALSE(parse_localized_int("-9223372036854775809", &value));
    CHECK_FALSE(parse_localized_int("99999999999999999999999999", &value));
}


// The Persian catalog is handed to snprintf in a few places, so a stray
// non-ASCII percent sign that hides a conversion reads a pointer-sized value
// from an int and crashes. Every pair must carry the same conversions.
TEST_CASE("catalog translations keep the printf conversions of their source") {
    std::ifstream in(std::filesystem::path(JOCASTA_SOURCE_DIR) / "ui" / "i18n.c");
    REQUIRE(in);
    std::ostringstream text;
    text << in.rdbuf();
    const std::string src = text.str();

    auto conversions = [](const std::string& s) {
        std::vector<char> out;
        for (size_t i = 0; i + 1 < s.size(); i++) {
            if (s[i] != '%') continue;
            size_t j = i + 1;
            while (j < s.size() && std::strchr("-+ #0", s[j])) j++;
            while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) j++;
            if (j < s.size() && s[j] == '.') {
                j++;
                while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) j++;
            }
            // "100%" and "Scale (%)" hold a literal percent with no conversion.
            if (j < s.size() && s[j] != ')' && std::strchr("diouxXeEfgGaAcspn%", s[j]))
                out.push_back(s[j]);
            i = j;
        }
        return out;
    };

    const char* key = "kCatalog[] = {";
    size_t at = src.find(key);
    REQUIRE(at != std::string::npos);
    size_t end = src.find("\n};", at);
    REQUIRE(end != std::string::npos);

    int pairs = 0;
    size_t p = at;
    while ((p = src.find('{', p)) != std::string::npos && p < end) {
        size_t q = src.find('}', p);
        if (q == std::string::npos || q > end) break;
        std::string entry = src.substr(p + 1, q - p - 1);
        // Split on the comma between the two quoted strings.
        size_t first = entry.find('"'), close_first = entry.find("\",", first);
        p = q + 1;
        if (first == std::string::npos || close_first == std::string::npos) continue;
        size_t second = entry.find('"', close_first + 2);
        size_t close_second = entry.rfind('"');
        if (second == std::string::npos || close_second <= second) continue;
        std::string en = entry.substr(first + 1, close_first - first - 1);
        std::string fa = entry.substr(second + 1, close_second - second - 1);
        pairs++;
        INFO("entry: " << en);
        CHECK(conversions(en) == conversions(fa));
    }
    CHECK(pairs > 400);
}
