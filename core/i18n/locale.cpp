#include "i18n/locale.h"

#include <array>
#include <cstdio>
#include <ctime>
#include <limits>
#include <string>

namespace jocasta {
namespace {

constexpr uint32_t kPersianZero = 0x06F0;
constexpr uint32_t kArabicZero = 0x0660;

void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

size_t decode_utf8(std::string_view text, size_t at, uint32_t* cp) {
    if (at >= text.size()) {
        *cp = 0;
        return 0;
    }
    const auto* p = reinterpret_cast<const unsigned char*>(text.data() + at);
    unsigned char c = p[0];
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    if ((c & 0xE0) == 0xC0 && at + 1 < text.size()) {
        *cp = (uint32_t(c & 0x1F) << 6) | (p[1] & 0x3F);
        return 2;
    }
    if ((c & 0xF0) == 0xE0 && at + 2 < text.size()) {
        *cp = (uint32_t(c & 0x0F) << 12) | (uint32_t(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        return 3;
    }
    if ((c & 0xF8) == 0xF0 && at + 3 < text.size()) {
        *cp = (uint32_t(c & 0x07) << 18) | (uint32_t(p[1] & 0x3F) << 12) |
              (uint32_t(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        return 4;
    }
    *cp = 0xFFFD;
    return 1;
}

uint32_t locale_digit(uint32_t ascii, Locale locale) {
    if (locale == Locale::persian && ascii >= '0' && ascii <= '9')
        return kPersianZero + (ascii - '0');
    return ascii;
}

std::string localize_digits(std::string_view text, Locale locale) {
    if (locale != Locale::persian) return std::string(text);
    std::string out;
    out.reserve(text.size() + 8);
    size_t at = 0;
    while (at < text.size()) {
        uint32_t cp = 0;
        size_t n = decode_utf8(text, at, &cp);
        if (n == 0) break;
        append_utf8(out, locale_digit(cp, locale));
        at += n;
    }
    return out;
}

const char* const kPersianMonths[] = {"فروردین", "اردیبهشت", "خرداد", "تیر", "مرداد", "شهریور",
                                      "مهر", "آبان", "آذر", "دی", "بهمن", "اسفند"};
const char* const kEnglishMonths[] = {"January", "February", "March", "April", "May", "June",
                                      "July", "August", "September", "October", "November", "December"};



std::string format_civil(CivilDate date, Locale locale, Calendar calendar, DateStyle style) {
    if (calendar == Calendar::jalali) {
        JalaliDate j = gregorian_to_jalali(date);
        // Failure is reported as an all-zero date; Jalali year 0 is valid, so
        // test the month rather than the year.
        if (j.month == 0) return {};
        if (style == DateStyle::long_date) {
            std::string out = localize_digits(std::to_string(j.day), locale);
            out += ' ';
            out += kPersianMonths[j.month - 1];
            out += ' ';
            out += localize_digits(std::to_string(j.year), locale);
            return out;
        }
        char buf[24];
        std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", j.year, j.month, j.day);
        return localize_digits(buf, locale);
    }
    if (style == DateStyle::long_date) {
        std::string out = localize_digits(std::to_string(date.day), locale);
        out += ' ';
        out += kEnglishMonths[date.month - 1];
        out += ' ';
        out += localize_digits(std::to_string(date.year), locale);
        return out;
    }
    char buf[24];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", date.year, date.month, date.day);
    return localize_digits(buf, locale);
}

std::string format_time(int hour, int minute, int second, Locale locale) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%02d:%02d", hour, minute);
    std::string out = localize_digits(buf, locale);
    if (second != 0) {
        std::snprintf(buf, sizeof buf, ":%02d", second);
        out += localize_digits(buf, locale);
    }
    return out;
}

bool parse_utc_timestamp(std::string_view text, CivilDate* date, int* hour, int* minute, int* second) {
    *hour = *minute = *second = 0;
    if (text.size() < 10) return false;
    auto parsed = parse_iso_date(text);
    if (!parsed) return false;
    *date = *parsed;
    if (text.size() > 10) {
        // A timestamp must carry at least "HH:MM"; a date-only string (size
        // 10) is still accepted and formatted at midnight.
        if (text.size() < 16 || text[13] != ':') return false;
        auto number = [&](size_t at, int limit, int* out) {
            if (at + 1 >= text.size()) return false;
            if (text[at] < '0' || text[at] > '9' || text[at + 1] < '0' || text[at + 1] > '9')
                return false;
            int value = (text[at] - '0') * 10 + (text[at + 1] - '0');
            if (value >= limit) return false;
            *out = value;
            return true;
        };
        if (!number(11, 24, hour) || !number(14, 60, minute)) return false;
        if (text.size() > 16 && text[16] == ':') {
            if (text.size() < 19 || !number(17, 60, second)) return false;
        }
    }
    return true;
}

}  // namespace

Locale parse_locale(std::string_view tag) {
    if (tag == "fa" || tag == "fa-IR" || tag == "fa_IR" || tag == "persian") return Locale::persian;
    return Locale::english;
}

const char* locale_tag(Locale locale) { return locale == Locale::persian ? "fa" : "en"; }

Calendar parse_calendar(std::string_view tag) {
    if (tag == "jalali" || tag == "shamsi" || tag == "solar") return Calendar::jalali;
    return Calendar::gregorian;
}

const char* calendar_tag(Calendar calendar) {
    return calendar == Calendar::jalali ? "jalali" : "gregorian";
}

bool locale_rtl(Locale locale) { return locale == Locale::persian; }

std::string to_western_digits(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    size_t at = 0;
    while (at < text.size()) {
        uint32_t cp = 0;
        size_t n = decode_utf8(text, at, &cp);
        if (n == 0) break;
        if (cp >= kPersianZero && cp <= kPersianZero + 9) cp = '0' + (cp - kPersianZero);
        else if (cp >= kArabicZero && cp <= kArabicZero + 9) cp = '0' + (cp - kArabicZero);
        append_utf8(out, cp);
        at += n;
    }
    return out;
}

std::string format_number(int64_t value, Locale locale, bool grouping) {
    bool negative = value < 0;
    uint64_t magnitude = negative ? uint64_t(-(value + 1)) + 1 : uint64_t(value);
    std::string digits = std::to_string(magnitude);
    std::string grouped;
    for (size_t i = 0; i < digits.size(); i++) {
        if (grouping && i > 0 && (digits.size() - i) % 3 == 0) grouped += locale == Locale::persian ? "\xD9\xAC" : ",";
        grouped.push_back(digits[i]);
    }
    if (locale == Locale::persian) grouped = localize_digits(grouped, locale);
    if (negative) grouped.insert(grouped.begin(), '-');
    return grouped;
}

std::string localize_decimal(std::string_view text, Locale locale) {
    std::string out;
    for (char c : text) {
        if (c == '.') out += locale == Locale::persian ? "\xD9\xAB" : ".";
        else if (c >= '0' && c <= '9' && locale == Locale::persian)
            append_utf8(out, locale_digit(static_cast<uint32_t>(c), locale));
        else out.push_back(c);
    }
    return out;
}

bool parse_localized_int(std::string_view text, int64_t* out) {    std::string western = to_western_digits(text);
    auto is_gap = [](uint32_t cp) {
        return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == ',' ||
               cp == 0x066C || cp == 0x00A0 || cp == 0x202F || cp == 0x200C;
    };
    size_t at = 0;
    uint32_t cp = 0;
    while (at < western.size()) {
        size_t n = decode_utf8(western, at, &cp);
        if (n == 0 || !is_gap(cp)) break;
        at += n;
    }
    bool negative = false;
    if (at < western.size() && (western[at] == '-' || western[at] == '+')) {
        negative = western[at] == '-';
        at++;
    }
    // Accumulate the magnitude separately so the full int64_t range, including
    // INT64_MIN, is representable and overflow is caught before it happens.
    const uint64_t limit =
        negative ? uint64_t(std::numeric_limits<int64_t>::max()) + 1
                 : uint64_t(std::numeric_limits<int64_t>::max());
    uint64_t magnitude = 0;
    bool any = false;
    while (at < western.size()) {
        size_t n = decode_utf8(western, at, &cp);
        if (n == 0) break;
        if (cp >= '0' && cp <= '9') {
            uint64_t digit = cp - '0';
            if (magnitude > (limit - digit) / 10) return false;
            magnitude = magnitude * 10 + digit;
            any = true;
        } else if (!is_gap(cp)) {
            return false;
        }
        at += n;
    }
    if (!any) return false;
    if (negative) {
        *out = magnitude == limit ? std::numeric_limits<int64_t>::min()
                                  : -static_cast<int64_t>(magnitude);
    } else {
        *out = static_cast<int64_t>(magnitude);
    }
    return true;
}

const char* month_name(int month, Locale locale, Calendar calendar) {
    if (month < 1 || month > 12) return "";
    if (calendar == Calendar::jalali) return kPersianMonths[month - 1];
    return kEnglishMonths[month - 1];
}

std::string format_date(std::string_view iso, Locale locale, Calendar calendar, DateStyle style) {
    auto date = parse_iso_date(iso);
    if (!date) return std::string(iso);
    std::string out = format_civil(*date, locale, calendar, style);
    return out.empty() ? std::string(iso) : out;
}

int local_utc_offset_minutes() {
    std::time_t now = std::time(nullptr);
    std::tm local{};
    std::tm utc{};
#ifdef _WIN32
    localtime_s(&local, &now);
    gmtime_s(&utc, &now);
#else
    localtime_r(&now, &local);
    gmtime_r(&now, &utc);
#endif
    int local_minutes = local.tm_hour * 60 + local.tm_min;
    int utc_minutes = utc.tm_hour * 60 + utc.tm_min;
    int day_delta = local.tm_yday - utc.tm_yday;
    if (day_delta > 1) day_delta = -1;
    if (day_delta < -1) day_delta = 1;
    return (day_delta * 24 * 60) + local_minutes - utc_minutes;
}

std::string format_timestamp(std::string_view iso_utc, Locale locale, Calendar calendar,
                             int offset_minutes, DateStyle style) {
    CivilDate date;
    int hour = 0, minute = 0, second = 0;
    if (!parse_utc_timestamp(iso_utc, &date, &hour, &minute, &second)) return std::string(iso_utc);
    int64_t minutes = static_cast<int64_t>(hour) * 60 + minute + offset_minutes;
    int64_t day_shift = minutes >= 0 ? minutes / (24 * 60) : -((-minutes + 1439) / (24 * 60));
    minutes -= day_shift * 24 * 60;
    if (minutes < 0) {
        minutes += 24 * 60;
        day_shift -= 1;
    }
    date = civil_from_days(days_from_civil(date) + day_shift);
    hour = static_cast<int>(minutes / 60);
    minute = static_cast<int>(minutes % 60);
    std::string out = format_civil(date, locale, calendar, style);
    out += ' ';
    out += format_time(hour, minute, second, locale);
    return out;
}

std::string format_currency(double amount, std::string_view unit, Locale locale) {
    bool negative = amount < 0;
    if (negative) amount = -amount;
    int64_t whole = static_cast<int64_t>(amount);
    int fraction = static_cast<int>((amount - static_cast<double>(whole)) * 100.0 + 0.5);
    if (fraction >= 100) {
        whole++;
        fraction = 0;
    }
    std::string number = format_number(whole, locale);
    number += locale == Locale::persian ? "\xD9\xAB" : ".";
    char frac[16];
    std::snprintf(frac, sizeof frac, "%02d", fraction);
    number += localize_digits(frac, locale);
    if (negative) number.insert(number.begin(), '-');
    std::string out = locale == Locale::persian ? number : (std::string(unit) + " " + number);
    if (locale == Locale::persian) {
        out += ' ';
        out += unit;
    }
    return out;
}

LocaleConfig LocaleService::config() const {
    std::lock_guard lock(mu_);
    return config_;
}

void LocaleService::set_config(LocaleConfig config) {
    std::lock_guard lock(mu_);
    config_ = config;
}

std::string LocaleService::date(std::string_view iso, DateStyle style) const {
    LocaleConfig cfg = config();
    return format_date(iso, cfg.locale, cfg.calendar, style);
}

std::string LocaleService::timestamp(std::string_view iso_utc, int offset_minutes,
                                     DateStyle style) const {
    LocaleConfig cfg = config();
    return format_timestamp(iso_utc, cfg.locale, cfg.calendar, offset_minutes, style);
}

std::string LocaleService::number(int64_t value) const {
    LocaleConfig cfg = config();
    return format_number(value, cfg.locale);
}

std::string LocaleService::currency(double amount, std::string_view unit) const {
    LocaleConfig cfg = config();
    return format_currency(amount, unit, cfg.locale);
}

}  // namespace jocasta
