// Locale is a presentation property: UI strings, digits, date presentation and
// writing direction. Internal storage stays Gregorian ISO, and comparisons
// never see a localized string.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

#include "i18n/jalali.h"

namespace jocasta {

enum class Locale { english = 0, persian = 1 };
enum class Calendar { gregorian = 0, jalali = 1 };
enum class DateStyle { short_date = 0, long_date = 1 };

struct LocaleConfig {
    Locale locale = Locale::english;
    Calendar calendar = Calendar::gregorian;
};

Locale parse_locale(std::string_view tag);
const char* locale_tag(Locale locale);
Calendar parse_calendar(std::string_view tag);
const char* calendar_tag(Calendar calendar);
bool locale_rtl(Locale locale);

// Replaces Persian/Arabic-Indic digits with ASCII digits and leaves other
// characters alone, so numeric input is locale independent.
std::string to_western_digits(std::string_view text);
// Formats an integer in the locale's digits and separators.
std::string format_number(int64_t value, Locale locale, bool grouping = true);
// Accepts both Persian/Arabic-Indic and ASCII digits and either decimal mark.
bool parse_localized_int(std::string_view text, int64_t* out);
// Renders a preset decimal string ("1.5") with the locale's digits and decimal
// mark. Size and other measures keep their unit but localize the number.
std::string localize_decimal(std::string_view text, Locale locale);

// ISO date or timestamp -> localized calendar date. Short is "1403-01-01";
// long is "1 فروردین 1403". An invalid date is returned unchanged.
std::string format_date(std::string_view iso, Locale locale, Calendar calendar,
                        DateStyle style = DateStyle::short_date);
const char* month_name(int month, Locale locale, Calendar calendar);

// A UTC ISO timestamp rendered in a fixed offset (minutes east of UTC). The
// application passes the machine's current offset; tests pass 0 or 210.
std::string format_timestamp(std::string_view iso_utc, Locale locale, Calendar calendar,
                             int offset_minutes, DateStyle style = DateStyle::short_date);
int local_utc_offset_minutes();

// Money is presentation only. `amount` is in major units; `unit` is placed as
// a suffix for Persian and as a prefix for English.
std::string format_currency(double amount, std::string_view unit, Locale locale);

// Central service. One instance lives in Library and is read by the C facade.
class LocaleService {
public:
    LocaleConfig config() const;
    void set_config(LocaleConfig config);
    Locale locale() const { return config().locale; }
    Calendar calendar() const { return config().calendar; }
    bool rtl() const { return locale_rtl(locale()); }

    std::string date(std::string_view iso, DateStyle style = DateStyle::short_date) const;
    std::string timestamp(std::string_view iso_utc, int offset_minutes = 0,
                          DateStyle style = DateStyle::short_date) const;
    std::string number(int64_t value) const;
    std::string currency(double amount, std::string_view unit) const;

private:
    mutable std::mutex mu_;
    LocaleConfig config_;
};

}  // namespace jocasta
