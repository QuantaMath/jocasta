#include "i18n/jalali.h"

#include <array>
#include <cstdio>
#include <cstdlib>

namespace jocasta {
namespace {

constexpr int kBreaks[] = {-61, 9, 38, 199, 426, 686, 756, 818, 1111, 1181,
                           1210, 1635, 2060, 2097, 2192, 2262, 2324, 2394,
                           2456, 3178};
constexpr int kBreakCount = static_cast<int>(std::size(kBreaks));

// The Jalaali reference algorithm uses truncating division. C++ integer
// division matches it; floor division differs for the negative month terms
// such as (gm - 8) / 6 and shifts the year by one.
long jdiv(long a, long b) { return a / b; }
long jmod(long a, long b) { return a % b; }

struct JalCal {
    int leap = 0;    // 0 means a leap year, as in the reference algorithm.
    int gregorian_year = 0;
    int march = 0;   // day of March when the year starts.
};

bool jal_cal(int jy, JalCal* out) {
    if (jy < kBreaks[0] || jy >= kBreaks[kBreakCount - 1]) return false;
    int leap_j = -14;
    int jp = kBreaks[0];
    int jump = 0;
    int jm = 0;
    int i = 1;
    for (; i < kBreakCount; i++) {
        jm = kBreaks[i];
        jump = jm - jp;
        if (jy < jm) break;
        leap_j += jdiv(jump, 33) * 8 + jdiv(jmod(jump, 33), 4);
        jp = jm;
    }
    int n = jy - jp;
    leap_j += jdiv(n, 33) * 8 + jdiv(jmod(n, 33) + 3, 4);
    if (jmod(jump, 33) == 4 && jump - n == 4) leap_j++;
    int gy = jy + 621;
    int leap_g = jdiv(gy, 4) - jdiv((jdiv(gy, 100) + 1) * 3, 4) - 150;
    int march = 20 + leap_j - leap_g;
    if (jump - n < 6) n = n - jump + jdiv(jump + 4, 33) * 33;
    int leap = jmod(jmod(n + 1, 33) - 1, 4);
    if (leap == -1) leap = 4;
    out->leap = leap;
    out->gregorian_year = gy;
    out->march = march;
    return true;
}

long g2d(int gy, int gm, int gd) {
    long d = jdiv((gy + jdiv(gm - 8, 6) + 100100) * 1461L, 4) +
             jdiv(153L * jmod(gm + 9, 12) + 2, 5) + gd - 34840408;
    d = d - jdiv(jdiv(gy + 100100 + jdiv(gm - 8, 6), 100) * 3, 4) + 752;
    return d;
}

CivilDate d2g(long jdn) {
    long j = 4 * jdn + 139361631;
    j = j + jdiv(jdiv(4 * jdn + 183187720, 146097) * 3, 4) * 4 - 3908;
    long i = jdiv(jmod(j, 1461), 4) * 5 + 308;
    CivilDate date;
    date.day = static_cast<int>(jdiv(jmod(i, 153), 5) + 1);
    date.month = static_cast<int>(jmod(jdiv(i, 153), 12) + 1);
    date.year = static_cast<int>(jdiv(j, 1461) - 100100 + jdiv(8 - date.month, 6));
    return date;
}

long j2d(int jy, int jm, int jd) {
    JalCal r;
    jal_cal(jy, &r);
    return g2d(r.gregorian_year, 3, r.march) + (jm - 1) * 31L -
           jdiv(jm, 7) * (jm - 7) + jd - 1;
}

}  // namespace

bool valid_gregorian_date(int year, int month, int day) {
    if (year < 1 || month < 1 || month > 12 || day < 1) return false;
    static constexpr int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int limit = days[month - 1];
    if (month == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) limit = 29;
    return day <= limit;
}

namespace {

// The break table bounds the only years the algorithm can convert.
bool jalali_year_supported(int year) {
    return year >= kBreaks[0] && year < kBreaks[kBreakCount - 1];
}

}  // namespace

bool jalali_is_leap(int year) {
    JalCal r;
    return jal_cal(year, &r) && r.leap == 0;
}

int jalali_month_days(int year, int month) {
    if (month < 1 || month > 12 || !jalali_year_supported(year)) return 0;
    if (month <= 6) return 31;
    if (month <= 11) return 30;
    return jalali_is_leap(year) ? 30 : 29;
}

int gregorian_month_days(int year, int month) {
    static constexpr int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 0;
    if (month == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) return 29;
    return days[month - 1];
}

bool valid_jalali_date(int year, int month, int day) {
    if (month < 1 || month > 12 || day < 1) return false;
    // jalali_month_days returns 0 outside the break table, so an unsupported
    // year is rejected instead of being converted to a garbage Gregorian date.
    return day <= jalali_month_days(year, month);
}

JalaliDate gregorian_to_jalali(CivilDate date) {
    JalaliDate out;
    if (!valid_gregorian_date(date.year, date.month, date.day)) return out;
    long jdn = g2d(date.year, date.month, date.day);
    int gy = d2g(jdn).year;
    int jy = gy - 621;
    JalCal r;
    if (!jal_cal(jy, &r)) return out;
    long jdn1f = g2d(gy, 3, r.march);
    long k = jdn - jdn1f;
    if (k >= 0) {
        if (k <= 185) {
            out.year = jy;
            out.month = 1 + static_cast<int>(k / 31);
            out.day = static_cast<int>(k % 31) + 1;
            return out;
        }
        k -= 186;
    } else {
        jy -= 1;
        k += 179;
        if (r.leap == 1) k++;
    }
    out.year = jy;
    out.month = 7 + static_cast<int>(k / 30);
    out.day = static_cast<int>(k % 30) + 1;
    return out;
}

CivilDate jalali_to_gregorian(JalaliDate date) {
    if (!valid_jalali_date(date.year, date.month, date.day)) return {};
    return d2g(j2d(date.year, date.month, date.day));
}

std::optional<CivilDate> parse_iso_date(std::string_view text) {
    int year = 0, month = 0, day = 0;
    if (text.size() < 10 || text[4] != '-' || text[7] != '-') return std::nullopt;
    // Anything longer than a bare date must be a timestamp; rejecting other
    // trailing bytes keeps malformed dates from being silently truncated.
    if (text.size() > 10 && text[10] != 'T' && text[10] != ' ') return std::nullopt;
    auto digits = [](std::string_view s, int at, int count, int* out) {
        int value = 0;
        for (int i = 0; i < count; i++) {
            char c = s[at + i];
            if (c < '0' || c > '9') return false;
            value = value * 10 + (c - '0');
        }
        *out = value;
        return true;
    };
    if (!digits(text, 0, 4, &year) || !digits(text, 5, 2, &month) || !digits(text, 8, 2, &day))
        return std::nullopt;
    if (!valid_gregorian_date(year, month, day)) return std::nullopt;
    return CivilDate{year, month, day};
}

int64_t days_from_civil(CivilDate date) {
    int y = date.year;
    unsigned m = static_cast<unsigned>(date.month);
    unsigned d = static_cast<unsigned>(date.day);
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

CivilDate civil_from_days(int64_t z) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int y = static_cast<int>(yoe) + static_cast<int>(era) * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m = mp + (mp < 10 ? 3 : -9);
    CivilDate out;
    out.year = y + (m <= 2);
    out.month = static_cast<int>(m);
    out.day = static_cast<int>(d);
    return out;
}

}  // namespace jocasta
