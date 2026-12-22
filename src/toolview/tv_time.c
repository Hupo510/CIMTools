/* ============================================================================
 *  tv_time.c —— 时间戳转换（对应 tktools/timestamp.py）
 * ----------------------------------------------------------------------------
 *  时间戳（Unix 秒）⇄ 北京时间（YYYY-MM-DD HH:MM:SS，本机本地时区）。
 *  · 时间戳/北京时间两个输入框按 Enter 或点对应按钮转换；
 *  · 「当前时间」每秒刷新（toolview_page_tick 预约重绘）；
 *  · 「填入当前时间」把当前时间戳与北京时间同时填入输入框，便于二次计算。
 * ==========================================================================*/
#include "toolview_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void tv_time_format(time_t ts, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    struct tm tmv;
#ifdef _WIN32
    if (localtime_s(&tmv, &ts) != 0) return;
#else
    struct tm *pt = localtime(&ts);
    if (!pt) return;
    tmv = *pt;
#endif
    strftime(out, cap, "%Y-%m-%d %H:%M:%S", &tmv);
}

static void tv_time_refresh_now(tv_time_state *st, bool force) {
    time_t now = time(NULL);
    if (!force && now == st->last_now) return;
    st->last_now = now;
    snprintf(st->now_ts, sizeof st->now_ts, "%lld", (long long)now);
    tv_time_format(now, st->now_text, sizeof st->now_text);
}

static void tv_time_init_state(tv_time_state *st) {
    memset(st, 0, sizeof *st);
    time_t now = time(NULL);
    snprintf(st->ts, sizeof st->ts, "%lld", (long long)now);
    tv_time_format(now, st->text, sizeof st->text);
    tv_time_refresh_now(st, true);
    st->inited = true;
}

static bool tv_parse_ts(const char *s, long long *out) {
    if (!s || !out) return false;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) return false;
    errno = 0;
    char *end = NULL;
    long long v = strtoll(s, &end, 10);
    if (end == s || errno == ERANGE) return false;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
    if (*end) return false;
    *out = v;
    return true;
}

static bool tv_parse_time_text(const char *s, long long *out) {
    if (!s || !out) return false;
    int Y = 0, M = 0, D = 0, h = 0, m = 0, sec = 0;
    char tail = 0;
    if (sscanf(s, " %d-%d-%d %d:%d:%d %c", &Y, &M, &D, &h, &m, &sec, &tail) != 6) return false;
    if (Y < 1970 || Y > 9999 || M < 1 || M > 12 || D < 1 || D > 31 ||
        h < 0 || h > 23 || m < 0 || m > 59 || sec < 0 || sec > 59) return false;
    struct tm tmv;
    memset(&tmv, 0, sizeof tmv);
    tmv.tm_year = Y - 1900;
    tmv.tm_mon = M - 1;
    tmv.tm_mday = D;
    tmv.tm_hour = h;
    tmv.tm_min = m;
    tmv.tm_sec = sec;
    tmv.tm_isdst = -1;
    time_t t = mktime(&tmv);
    if (t == (time_t)-1) return false;
    /* mktime 会把 2 月 30 日之类归一化到 3 月，回读核对一次以拒绝非法日期 */
    struct tm back;
#ifdef _WIN32
    if (localtime_s(&back, &t) != 0) return false;
#else
    struct tm *pb = localtime(&t);
    if (!pb) return false;
    back = *pb;
#endif
    if (back.tm_year != Y - 1900 || back.tm_mon != M - 1 || back.tm_mday != D ||
        back.tm_hour != h || back.tm_min != m || back.tm_sec != sec) return false;
    *out = (long long)t;
    return true;
}

/* 时间戳 → 北京时间文本 */
static bool tv_time_from_ts(tv_time_state *st) {
    long long v = 0;
    if (!tv_parse_ts(st->ts, &v)) {
        st->ts_err = true;
        return false;
    }
    st->ts_err = false;
    snprintf(st->ts, sizeof st->ts, "%lld", v);
    tv_time_format((time_t)v, st->text, sizeof st->text);
    st->text_err = false;
    return true;
}

/* 北京时间文本 → 时间戳 */
static bool tv_time_to_ts(tv_time_state *st) {
    long long v = 0;
    if (!tv_parse_time_text(st->text, &v)) {
        st->text_err = true;
        return false;
    }
    st->text_err = false;
    snprintf(st->ts, sizeof st->ts, "%lld", v);
    st->ts_err = false;
    return true;
}

void tv_time_tick(tv_page *p) {
    if (!p) return;
    tv_time_state *st = &p->tm;
    if (!st->inited) tv_time_init_state(st);
    else tv_time_refresh_now(st, false);
}

void tv_time_draw(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    tv_time_state *st = &p->tm;
    if (!st->inited) tv_time_init_state(st);

    tv_draw_tool_header(ui, p, TV_TOOL_TIME);
    cui_scroll(ui, .id = "tv.time.scroll", .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT,
                   .pad_left = 20, .pad_right = 20, .pad_top = 14, .pad_bottom = 16, .gap = 10) {
            cui_text(ui, "Unix 时间戳（秒）与北京时间相互转换；输入框按 Enter 或点击按钮触发。",
                     .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY);

            int r_ts = 0, r_text = 0;
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .max_width = 760.0f) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10) {
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10,
                            .align = CUI_ALIGN_START) {
                        cui_text(ui, "时间戳", .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY,
                                 .width = CUI_PX(72), .nowrap = true, .line_height = 1.3f);
                        cui_box(ui, .width = CUI_GROW(1), .height = CUI_FIT) {
                            r_ts = cui_input(ui, "tv.time.ts", st->ts, sizeof st->ts,
                                             .placeholder = "如 1734567890",
                                             .clearable = true,
                                             .error = st->ts_err ? "请输入有效的整数时间戳" : NULL,
                                             .width = CUI_FILL);
                        }
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10,
                            .align = CUI_ALIGN_START) {
                        cui_text(ui, "北京时间", .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY,
                                 .width = CUI_PX(72), .nowrap = true, .line_height = 1.3f);
                        cui_box(ui, .width = CUI_GROW(1), .height = CUI_FIT) {
                            r_text = cui_input(ui, "tv.time.text", st->text, sizeof st->text,
                                               .placeholder = "YYYY-MM-DD HH:MM:SS",
                                               .clearable = true,
                                               .error = st->text_err ? "时间格式应为 YYYY-MM-DD HH:MM:SS" : NULL,
                                               .width = CUI_FILL);
                        }
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10,
                            .align = CUI_ALIGN_CENTER) {
                        cui_text(ui, "当前时间", .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY,
                                 .width = CUI_PX(72), .nowrap = true);
                        cui_input(ui, "tv.time.now.ts", st->now_ts, sizeof st->now_ts,
                                  .read_only = true, .width = CUI_PX(150),
                                  .font = CUI_FONT_MONO, .size = CUI_SIZE_SM);
                        cui_input(ui, "tv.time.now.text", st->now_text, sizeof st->now_text,
                                  .read_only = true, .width = CUI_GROW(1),
                                  .font = CUI_FONT_MONO, .size = CUI_SIZE_SM);
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                            .align = CUI_ALIGN_CENTER) {
                        if (cui_button(ui, "时间戳 → 北京时间", .size = CUI_SIZE_SM,
                                       .variant = CUI_BUTTON_PRIMARY)) {
                            if (!tv_time_from_ts(st))
                                cui_toast(ui, "时间戳格式有误", .tone = CUI_TONE_DANGER);
                        }
                        if (cui_button(ui, "北京时间 → 时间戳", .size = CUI_SIZE_SM,
                                       .variant = CUI_BUTTON_OUTLINE)) {
                            if (!tv_time_to_ts(st))
                                cui_toast(ui, "时间格式有误，应为 YYYY-MM-DD HH:MM:SS",
                                          .tone = CUI_TONE_DANGER);
                        }
                        cui_spacer(ui);
                        if (cui_button(ui, "填入当前时间", .size = CUI_SIZE_SM,
                                       .variant = CUI_BUTTON_GHOST, .icon = CUI_ICON_REFRESH_CW)) {
                            tv_time_refresh_now(st, true);
                            snprintf(st->ts, sizeof st->ts, "%s", st->now_ts);
                            snprintf(st->text, sizeof st->text, "%s", st->now_text);
                            st->ts_err = false;
                            st->text_err = false;
                        }
                    }
                }
            }
            if (r_ts & CUI_CHANGED) st->ts_err = false;
            if (r_text & CUI_CHANGED) st->text_err = false;
            if (r_ts & CUI_SUBMITTED) {
                if (!tv_time_from_ts(st))
                    cui_toast(ui, "时间戳格式有误", .tone = CUI_TONE_DANGER);
            }
            if (r_text & CUI_SUBMITTED) {
                if (!tv_time_to_ts(st))
                    cui_toast(ui, "时间格式有误，应为 YYYY-MM-DD HH:MM:SS",
                              .tone = CUI_TONE_DANGER);
            }
            cui_text(ui, "说明：转换使用本机本地时区（北京时间）；时间戳支持整数秒，可为负数（1970 之前）。",
                     .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
        }
    }
}
