/* Text the components show: English by default, or an app's table (cui_set_strings).
 * Only the components that show dates link this file. */
#include "cui_internal.h"
#include <time.h>

static const cui_strings cui__english = {
    { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" },
    { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" },
    { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" },
    { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" },
    { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" },
    "Today",
    "Filter",
    "Total",
};

void cui_set_strings(cui_ctx *ui, const cui_strings *strings) { ui->strings = strings; }
const cui_strings *cui_get_strings(cui_ctx *ui) { return ui->strings; }

/* the app's entry when it set one, else English; i is wrapped into range */
#define CUI__STR(field, n, i) \
    int k = ((i) % (n) + (n)) % (n); \
    const char *s = ui->strings ? ui->strings->field[k] : NULL; \
    return s ? s : cui__english.field[k]

const char *cui__month_name(cui_ctx *ui, int m) { CUI__STR(month, 12, m); }
const char *cui__month_short(cui_ctx *ui, int m) { CUI__STR(month_short, 12, m); }
const char *cui__weekday_name(cui_ctx *ui, int d) { CUI__STR(weekday, 7, d); }
const char *cui__weekday_short(cui_ctx *ui, int d) { CUI__STR(weekday_short, 7, d); }
const char *cui__weekday_min(cui_ctx *ui, int d) { CUI__STR(weekday_min, 7, d); }
const char *cui__today_text(cui_ctx *ui) { return ui->strings && ui->strings->today ? ui->strings->today : cui__english.today; }
const char *cui__add_filter_text(cui_ctx *ui) {
    return ui->strings && ui->strings->add_filter ? ui->strings->add_filter : cui__english.add_filter;
}
const char *cui__total_text(cui_ctx *ui) {
    return ui->strings && ui->strings->total ? ui->strings->total : cui__english.total;
}

/* a byte count: "512 bytes", "4.2 KB", "18 MB" (powers of 1000) */
const char *cui__size_text(cui_ctx *ui, double v) {
    if (v < 1000) return cui__frame_printf(ui, "%.0f bytes", v);
    static const char *u[] = { "KB", "MB", "GB", "TB" };
    int k = 0;
    v /= 1000;   /* at least 1 KB here */
    while (v >= 1000 && k < 3) { v /= 1000; k++; }
    return cui__frame_printf(ui, v < 10 ? "%.1f %s" : "%.0f %s", v, u[k]);
}

const char *cui__mmss(cui_ctx *ui, float s) {
    if (!(s >= 0)) s = 0;
    int t = (int)s;
    return cui__frame_printf(ui, "%d:%02d", t / 60, t % 60);
}

/* minutes east of UTC of the local time zone at time t */
int cui__utc_offset(int64_t t64) {
    time_t t = (time_t)t64;
    struct tm lt, gt;
    /* a time out of range for struct tm fails and leaves both unset: treat it as UTC */
#if defined(_WIN32)
    if (localtime_s(&lt, &t) != 0 || gmtime_s(&gt, &t) != 0) return 0;
#else
    if (!localtime_r(&t, &lt) || !gmtime_r(&t, &gt)) return 0;
#endif
    int d = (lt.tm_year - gt.tm_year) * 366 + (lt.tm_yday - gt.tm_yday);
    if (d > 1) d = -1;
    if (d < -1) d = 1;
    return d * 1440 + (lt.tm_hour - gt.tm_hour) * 60 + (lt.tm_min - gt.tm_min);
}

/* Maps ASCII digits and the decimal point in a formatted number to the
 * locale's digit table, so widget values read in Persian too. Returns a
 * frame-allocated string; the input is left untouched. */
const char *cui__locale_number(cui_ctx *ui, const char *s) {
    if (!s || !ui->strings || !ui->strings->digit[0]) return s;
    size_t n = strlen(s);
    char *o = cui__frame_alloc(ui, n * 2 + 1);
    size_t w = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= '0' && c <= '9') {
            const char *d = ui->strings->digit[c - '0'];
            while (d && *d) o[w++] = *d++;
        } else if (c == '.' && ui->strings->decimal) {
            for (const char *d = ui->strings->decimal; *d; d++) o[w++] = *d;
        } else {
            o[w++] = (char)c;
        }
    }
    o[w] = 0;
    return o;
}
