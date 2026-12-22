/* ============================================================================
 *  tv_time.c —— 时间戳转换（对应 tktools/timestamp.py，参考 tool.lu/timestamp）
 * ----------------------------------------------------------------------------
 *  · 时间戳 ⇄ 日期时间：时间戳支持秒 (s) / 毫秒 (ms)（可带小数），日期时间输入
 *    `YYYY-MM-DD HH:MM:SS[.fff]`；双向结果同时给出秒与毫秒时间戳。
 *  · 时区可选（默认 Asia/Shanghai 北京时间），换算按固定 UTC 偏移（不含夏令时）；
 *    日期与时间戳的互算使用纯算术 civil-from-days，不依赖本机时区设置。
 *  · 「当前时间」每秒刷新秒/毫秒时间戳与所选时区时间；「填入当前」一键填入当前时间戳。
 * ==========================================================================*/
#include "toolview_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

typedef struct tv_tz_info {
    const char *label;       /* 下拉显示的时区名（含固定 UTC 偏移） */
    int offset_min;          /* 相对 UTC 的分钟偏移（东区为正） */
} tv_tz_info;

static const tv_tz_info k_tzones[TV_TZ_COUNT] = {
    { "Asia/Shanghai (UTC+08:00) 北京", 480 },
    { "UTC (UTC+00:00)", 0 },
    { "Asia/Tokyo (UTC+09:00)", 540 },
    { "Asia/Singapore (UTC+08:00)", 480 },
    { "Asia/Kolkata (UTC+05:30)", 330 },
    { "Asia/Dubai (UTC+04:00)", 240 },
    { "Europe/Moscow (UTC+03:00)", 180 },
    { "Europe/Paris (UTC+01:00)", 60 },
    { "Europe/London (UTC+00:00)", 0 },
    { "America/New_York (UTC-05:00)", -300 },
    { "America/Chicago (UTC-06:00)", -360 },
    { "America/Los_Angeles (UTC-08:00)", -480 },
    { "America/Sao_Paulo (UTC-03:00)", -180 },
    { "Australia/Sydney (UTC+10:00)", 600 },
    { "Pacific/Auckland (UTC+12:00)", 720 },
    { "Pacific/Honolulu (UTC-10:00)", -600 },
};

/* ------------------------------------------------------------------------ */
/* 时间换算（Howard Hinnant 的 days_from_civil / civil_from_days）            */
/* ------------------------------------------------------------------------ */

static long long tv_days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (unsigned)((153 * ((int)m + ((int)m > 2 ? -3 : 9)) + 2) / 5 + (int)d - 1);
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (long long)era * 146097LL + (long long)doe - 719468LL;
}

static void tv_civil_from_days(long long z, int *y, int *m, int *d) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097LL);
    const unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    const long long yr = (long long)yoe + era * 400LL;
    const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const unsigned mp = (5u * doy + 2u) / 153u;
    const unsigned dd = doy - (153u * mp + 2u) / 5u + 1u;
    const unsigned mm = (unsigned)((int)mp + (mp < 10u ? 3 : -9));
    *y = (int)(yr + (mm <= 2u));
    *m = (int)mm;
    *d = (int)dd;
}

static bool tv_is_leap_year(int y) {
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

static int tv_days_in_month(int y, int m) {
    static const int k_days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12) return 0;
    if (m == 2 && tv_is_leap_year(y)) return 29;
    return k_days[m - 1];
}

/* 当前 UTC 毫秒时间戳。 */
static long long tv_now_ms_epoch(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER q;
    q.LowPart = ft.dwLowDateTime;
    q.HighPart = ft.dwHighDateTime;
    /* FILETIME：1601-01-01 起的 100ns 计数；换算成 1970-01-01 起的毫秒 */
    return ((long long)q.QuadPart - 116444736000000000LL) / 10000LL;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
#endif
}

/* 把 UTC 毫秒时间戳按固定时区偏移格式化为日期时间文本。 */
static void tv_format_datetime(long long ms, int offset_min, bool with_ms, char *out, size_t cap) {
    if (!out || cap == 0) return;
    long long local_ms = ms + (long long)offset_min * 60000LL;
    long long sec = local_ms / 1000;
    long long msec = local_ms % 1000;
    if (msec < 0) { msec += 1000; sec -= 1; }
    long long days = sec / 86400;
    long long sod = sec % 86400;
    if (sod < 0) { sod += 86400; days -= 1; }
    int y = 0, mo = 0, d = 0;
    tv_civil_from_days(days, &y, &mo, &d);
    int hh = (int)(sod / 3600);
    int mi = (int)((sod % 3600) / 60);
    int ss = (int)(sod % 60);
    if (with_ms)
        snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d.%03d", y, mo, d, hh, mi, ss, (int)msec);
    else
        snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, hh, mi, ss);
}

/* 解析时间戳输入：unit_ms=false 按秒、true 按毫秒，允许小数（秒可到毫秒精度）。
 * 返回 UTC 毫秒时间戳。 */
static bool tv_parse_ts_ms(const char *s, bool unit_ms, long long *out_ms) {
    if (!s || !out_ms) return false;
    while (*s == ' ' || *s == '\t') s++;
    bool neg = false;
    if (*s == '+' || *s == '-') { neg = (*s == '-'); s++; }
    int digits = 0;
    unsigned long long whole = 0;
    while (*s >= '0' && *s <= '9') {
        digits++;
        if (whole > 900000000000000ULL) return false;
        whole = whole * 10ULL + (unsigned long long)(*s - '0');
        s++;
    }
    int frac_ms = 0;
    int frac_digits = 0;
    if (*s == '.') {
        s++;
        while (*s >= '0' && *s <= '9') {
            if (frac_digits < 3) frac_ms = frac_ms * 10 + (int)(*s - '0');
            frac_digits++;
            s++;
        }
        for (int i = frac_digits; i < 3; i++) frac_ms *= 10;
    }
    if (digits == 0 && frac_digits == 0) return false;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    if (*s) return false;

    unsigned long long total;
    if (unit_ms) {
        if (whole > 9000000000000000ULL) return false;
        total = whole;
    } else {
        if (whole > 9000000000000ULL) return false;
        total = whole * 1000ULL + (unsigned long long)frac_ms;
    }
    long long v = (long long)total;
    *out_ms = neg ? -v : v;
    return true;
}

/* 解析日期时间输入（按所选时区），输出 UTC 毫秒时间戳。 */
static bool tv_parse_datetime_ms(const char *s, int offset_min, long long *out_ms) {
    if (!s || !out_ms) return false;
    while (*s == ' ' || *s == '\t') s++;
    int y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0, consumed = 0;
    if (sscanf(s, "%d-%d-%d %d:%d:%d%n", &y, &mo, &d, &hh, &mi, &ss, &consumed) != 6)
        return false;
    if (y < 1 || y > 9999 || mo < 1 || mo > 12) return false;
    if (d < 1 || d > tv_days_in_month(y, mo)) return false;
    if (hh < 0 || hh > 23 || mi < 0 || mi > 59 || ss < 0 || ss > 59) return false;
    const char *p = s + consumed;
    int frac_ms = 0;
    if (*p == '.') {
        p++;
        int fd = 0;
        while (*p >= '0' && *p <= '9') {
            if (fd < 3) frac_ms = frac_ms * 10 + (int)(*p - '0');
            fd++;
            p++;
        }
        if (fd == 0) return false;
        for (int i = fd; i < 3; i++) frac_ms *= 10;
    }
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p) return false;
    long long days = tv_days_from_civil(y, (unsigned)mo, (unsigned)d);
    long long sec = days * 86400LL + (long long)hh * 3600LL + (long long)mi * 60LL + ss;
    sec -= (long long)offset_min * 60LL;
    *out_ms = sec * 1000LL + (long long)frac_ms;
    return true;
}

/* ------------------------------------------------------------------------ */
/* 状态与转换                                                                */
/* ------------------------------------------------------------------------ */

static void tv_time_format_now(tv_time_state *st) {
    if (st->tz < 0 || st->tz >= TV_TZ_COUNT) st->tz = 0;
    tv_format_datetime(st->last_now_ms, k_tzones[st->tz].offset_min, false,
                       st->now_text, sizeof st->now_text);
}

static void tv_time_refresh_now(tv_time_state *st, bool force) {
    if (!force) {
        long long now_ms = tv_now_ms_epoch();
        if (now_ms == st->last_now_ms) return;
        st->last_now_ms = now_ms;
    } else {
        st->last_now_ms = tv_now_ms_epoch();
    }
    snprintf(st->now_sec, sizeof st->now_sec, "%lld", st->last_now_ms / 1000LL);
    snprintf(st->now_ms, sizeof st->now_ms, "%lld", st->last_now_ms);
    tv_time_format_now(st);
}

static bool tv_time_convert_ts(tv_time_state *st) {
    long long ms = 0;
    if (!tv_parse_ts_ms(st->ts, st->ts_unit == 1, &ms)) {
        st->ts_err = true;
        st->has_result_text = false;
        st->result_text[0] = 0;
        return false;
    }
    st->ts_err = false;
    if (st->tz < 0 || st->tz >= TV_TZ_COUNT) st->tz = 0;
    tv_format_datetime(ms, k_tzones[st->tz].offset_min, st->ts_unit == 1,
                       st->result_text, sizeof st->result_text);
    st->has_result_text = true;
    return true;
}

static bool tv_time_convert_text(tv_time_state *st) {
    long long ms = 0;
    if (st->tz < 0 || st->tz >= TV_TZ_COUNT) st->tz = 0;
    if (!tv_parse_datetime_ms(st->text, k_tzones[st->tz].offset_min, &ms)) {
        st->text_err = true;
        st->has_result_ts = false;
        st->result_sec[0] = 0;
        st->result_ms[0] = 0;
        return false;
    }
    st->text_err = false;
    long long sec = ms / 1000LL;
    if (ms < 0 && ms % 1000LL != 0) sec -= 1;
    snprintf(st->result_sec, sizeof st->result_sec, "%lld", sec);
    snprintf(st->result_ms, sizeof st->result_ms, "%lld", ms);
    st->has_result_ts = true;
    return true;
}

static void tv_time_reconvert(tv_time_state *st) {
    if (st->has_result_text && !st->ts_err) (void)tv_time_convert_ts(st);
    if (st->has_result_ts && !st->text_err) (void)tv_time_convert_text(st);
}

static void tv_time_init_state(tv_time_state *st) {
    memset(st, 0, sizeof *st);
    st->tz = 0;              /* Asia/Shanghai */
    st->ts_unit = 0;         /* 秒 */
    tv_time_refresh_now(st, true);
    snprintf(st->ts, sizeof st->ts, "%s", st->now_sec);
    snprintf(st->text, sizeof st->text, "%s", st->now_text);
    (void)tv_time_convert_ts(st);
    (void)tv_time_convert_text(st);
    st->inited = true;
}

void tv_time_tick(tv_page *p) {
    if (!p) return;
    tv_time_state *st = &p->tm;
    if (!st->inited) tv_time_init_state(st);
    else tv_time_refresh_now(st, false);
}

static void tv_time_label(cui_ctx *ui, const char *text) {
    cui_text(ui, text, .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY,
             .width = CUI_PX(84.0f), .nowrap = true, .line_height = 1.3f);
}

void tv_time_draw(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    tv_time_state *st = &p->tm;
    if (!st->inited) tv_time_init_state(st);

    tv_draw_tool_header(ui, p, TV_TOOL_TIME);

    const char *tz_labels[TV_TZ_COUNT];
    for (int i = 0; i < TV_TZ_COUNT; i++) tz_labels[i] = k_tzones[i].label;

    int act_ts = 0, act_text = 0, act_fill_now = 0;
    int r_ts = 0, r_text = 0;
    bool tz_changed = false, unit_changed = false;

    cui_scroll(ui, .id = "tv.time.scroll", .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT,
                   .pad_left = 16, .pad_right = 16, .pad_top = 12, .pad_bottom = 16, .gap = 12) {
            cui_text(ui, "Unix 时间戳与日期时间互转：支持秒 / 毫秒时间戳与多时区选择，输入框按 Enter 或点击按钮转换。",
                     .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY);

            /* ---- 当前时间与时区 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 10) {
                cui_text(ui, "当前时间", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                         .color = CUI_COLOR_FOREGROUND);
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10, .align = CUI_ALIGN_CENTER) {
                    tv_time_label(ui, "时区");
                    int tz_sel = st->tz;
                    if (cui_select(ui, "tv.time.tz", tz_labels, TV_TZ_COUNT, &tz_sel,
                                   .width = CUI_PX(300.0f))) {
                        if (tz_sel != st->tz) {
                            st->tz = tz_sel;
                            tz_changed = true;
                        }
                    }
                    cui_text(ui, "换算按固定 UTC 偏移（不含夏令时）",
                             .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                }
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10, .align = CUI_ALIGN_CENTER) {
                    tv_time_label(ui, "当前时间戳");
                    cui_input(ui, "tv.time.now.sec", st->now_sec, sizeof st->now_sec,
                              .read_only = true, .width = CUI_PX(150), .font = CUI_FONT_MONO,
                              .size = CUI_SIZE_SM);
                    cui_text(ui, "秒", .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    cui_gap(ui, 8.0f);
                    cui_input(ui, "tv.time.now.ms", st->now_ms, sizeof st->now_ms,
                              .read_only = true, .width = CUI_PX(190), .font = CUI_FONT_MONO,
                              .size = CUI_SIZE_SM);
                    cui_text(ui, "毫秒", .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                }
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10, .align = CUI_ALIGN_CENTER) {
                    tv_time_label(ui, "当前日期时间");
                    cui_input(ui, "tv.time.now.text", st->now_text, sizeof st->now_text,
                              .read_only = true, .width = CUI_GROW(1), .font = CUI_FONT_MONO,
                              .size = CUI_SIZE_SM);
                }
            }

            /* ---- 时间戳 → 日期时间 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 10) {
                cui_text(ui, "时间戳 → 日期时间", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                         .color = CUI_COLOR_FOREGROUND);
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    tv_time_label(ui, "时间戳");
                    cui_box(ui, .width = CUI_GROW(1), .height = CUI_FIT) {
                        r_ts = cui_input(ui, "tv.time.ts", st->ts, sizeof st->ts,
                                         .placeholder = st->ts_unit ? "毫秒时间戳，如 1700000000123"
                                                                    : "秒时间戳，如 1700000000",
                                         .clearable = true,
                                         .error = st->ts_err ? "时间戳格式有误，请输入十进制数字（可带小数）" : NULL,
                                         .width = CUI_FILL, .font = CUI_FONT_MONO);
                    }
                    static const char *const units[2] = { "秒 (s)", "毫秒 (ms)" };
                    int usel = st->ts_unit;
                    if (cui_select(ui, "tv.time.ts.unit", units, 2, &usel,
                                   .width = CUI_PX(118.0f))) {
                        if (usel != st->ts_unit) {
                            st->ts_unit = usel;
                            unit_changed = true;
                        }
                    }
                    if (cui_button(ui, "填入当前", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .icon = CUI_ICON_CLOCK)) {
                        act_fill_now = 1;
                    }
                    if (cui_button(ui, "转换", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_PRIMARY)) {
                        act_ts = 1;
                    }
                }
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    tv_time_label(ui, "日期时间");
                    cui_input(ui, "tv.time.result.text", st->result_text, sizeof st->result_text,
                              .read_only = true, .width = CUI_GROW(1), .font = CUI_FONT_MONO,
                              .placeholder = "转换结果显示在此");
                    cui_push_id(ui, "tv.time.copy.text");
                    if (cui_button(ui, "复制", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .icon = CUI_ICON_COPY, .disabled = !st->has_result_text)) {
                        if (st->result_text[0]) cui_set_clipboard_text(ui, st->result_text);
                    }
                    cui_pop_id(ui);
                }
            }

            /* ---- 日期时间 → 时间戳 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 10) {
                cui_text(ui, "日期时间 → 时间戳", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                         .color = CUI_COLOR_FOREGROUND);
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    tv_time_label(ui, "日期时间");
                    r_text = cui_input(ui, "tv.time.text", st->text, sizeof st->text,
                                       .placeholder = "YYYY-MM-DD HH:MM:SS（可带 .毫秒）",
                                       .clearable = true,
                                       .error = st->text_err ? "格式应为 YYYY-MM-DD HH:MM:SS（可带 .fff），且日期时间有效" : NULL,
                                       .width = CUI_GROW(1), .font = CUI_FONT_MONO);
                    if (cui_button(ui, "转换", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_PRIMARY)) {
                        act_text = 1;
                    }
                }
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    tv_time_label(ui, "时间戳(秒)");
                    cui_input(ui, "tv.time.result.sec", st->result_sec, sizeof st->result_sec,
                              .read_only = true, .width = CUI_GROW(1), .font = CUI_FONT_MONO,
                              .placeholder = "秒级时间戳");
                    cui_push_id(ui, "tv.time.copy.sec");
                    if (cui_button(ui, "复制", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .icon = CUI_ICON_COPY, .disabled = !st->has_result_ts)) {
                        if (st->result_sec[0]) cui_set_clipboard_text(ui, st->result_sec);
                    }
                    cui_pop_id(ui);
                }
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    tv_time_label(ui, "时间戳(毫秒)");
                    cui_input(ui, "tv.time.result.ms", st->result_ms, sizeof st->result_ms,
                              .read_only = true, .width = CUI_GROW(1), .font = CUI_FONT_MONO,
                              .placeholder = "毫秒级时间戳");
                    cui_push_id(ui, "tv.time.copy.ms");
                    if (cui_button(ui, "复制", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .icon = CUI_ICON_COPY, .disabled = !st->has_result_ts)) {
                        if (st->result_ms[0]) cui_set_clipboard_text(ui, st->result_ms);
                    }
                    cui_pop_id(ui);
                }
            }

            cui_text(ui, "示例：1700000000 秒 → 2023-11-15 06:13:20（Asia/Shanghai）；1700000000123 毫秒 → 2023-11-15 06:13:20.123。",
                     .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
        }
    }

    if (r_ts & CUI_CHANGED) st->ts_err = false;
    if (r_text & CUI_CHANGED) st->text_err = false;

    if (tz_changed) {
        tv_time_refresh_now(st, true);
        tv_time_reconvert(st);
    }
    if (unit_changed) {
        if (st->has_result_text && !st->ts_err) (void)tv_time_convert_ts(st);
    }
    if (act_fill_now) {
        tv_time_refresh_now(st, true);
        snprintf(st->ts, sizeof st->ts, "%s",
                 st->ts_unit == 1 ? st->now_ms : st->now_sec);
        st->ts_err = false;
        act_ts = 1;
    }
    if (act_ts || (r_ts & CUI_SUBMITTED)) {
        if (!tv_time_convert_ts(st))
            cui_toast(ui, "时间戳格式有误", .tone = CUI_TONE_DANGER);
    }
    if (act_text || (r_text & CUI_SUBMITTED)) {
        if (!tv_time_convert_text(st))
            cui_toast(ui, "日期时间格式有误，应为 YYYY-MM-DD HH:MM:SS[.fff]", .tone = CUI_TONE_DANGER);
    }
}
