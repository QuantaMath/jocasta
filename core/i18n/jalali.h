// Jalali (Solar Hijri) calendar adapter. Storage and comparisons stay on
// Gregorian ISO dates; only presentation calls into this module.
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace jocasta {

struct CivilDate {
    int year = 0, month = 0, day = 0;
};

struct JalaliDate {
    int year = 0, month = 0, day = 0;
};

bool valid_gregorian_date(int year, int month, int day);

// Supported range is the Jalaali algorithm's break table:  -61..3177.
bool valid_jalali_date(int year, int month, int day);
bool jalali_is_leap(int year);
int jalali_month_days(int year, int month);
int gregorian_month_days(int year, int month);

JalaliDate gregorian_to_jalali(CivilDate date);
CivilDate jalali_to_gregorian(JalaliDate date);

// "YYYY-MM-DD" helpers. A timestamp is accepted and its date part used.
std::optional<CivilDate> parse_iso_date(std::string_view text);

// Days since 1970-01-01, used for timezone shifts without a timezone database.
int64_t days_from_civil(CivilDate date);
CivilDate civil_from_days(int64_t days);

}  // namespace jocasta
