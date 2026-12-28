/* 组件显示的文字：默认英文，或应用提供的表（cui_set_strings）。只有显示日期的组
 * 件会链接此文件。 */
#include "cui_internal.h"
#include <time.h>

static const cui_strings cui__english = {
    { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" },
    { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" },
    { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" },
    { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" },
    { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" },
    "Today",
    false,
};

void cui_set_strings(cui_ctx *ui, const cui_strings *strings) { ui->strings = strings; }
const cui_strings *cui_get_strings(cui_ctx *ui) { return ui->strings; }

/* 应用设了条目就用它的，否则用英文；i 会被绕回范围内 */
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
bool cui__day_first(cui_ctx *ui) { return ui->strings && ui->strings->day_first; }
const char *cui__date_md(cui_ctx *ui, int month0, int day) {
    const char *mo = cui__month_short(ui, month0);
    return cui__day_first(ui) ? cui__frame_printf(ui, "%d %s", day, mo) : cui__frame_printf(ui, "%s %d", mo, day);
}
const char *cui__date_mdy(cui_ctx *ui, int month0, int day, int year) {
    const char *mo = cui__month_short(ui, month0);
    return cui__day_first(ui) ? cui__frame_printf(ui, "%d %s %d", day, mo, year) : cui__frame_printf(ui, "%s %d, %d", mo, day, year);
}

/* 字节数："512 bytes"、"4.2 KB"、"18 MB"（1000 的幂） */
const char *cui__size_text(cui_ctx *ui, double v) {
    if (v < 1000) return cui__frame_printf(ui, "%.0f bytes", v);
    static const char *u[] = { "KB", "MB", "GB", "TB" };
    int k = 0;
    v /= 1000;   /* 此处至少 1 KB */
    while (v >= 1000 && k < 3) { v /= 1000; k++; }
    return cui__frame_printf(ui, v < 10 ? "%.1f %s" : "%.0f %s", v, u[k]);
}

const char *cui__mmss(cui_ctx *ui, float s) {
    if (!(s >= 0)) s = 0;
    int t = (int)s;
    return cui__frame_printf(ui, "%d:%02d", t / 60, t % 60);
}

/* 时刻 t 本地时区相对 UTC 以东的分钟数 */
int cui__utc_offset(int64_t t64) {
    time_t t = (time_t)t64;
    struct tm lt, gt;
    /* 超出 struct tm 范围的时间会失败并让两者都不设置：按 UTC 处理 */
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
