/* ============================================================================
 *  uv_regexplot.c —— 串口页「正则绘图」页签
 * ----------------------------------------------------------------------------
 *  功能面板第 5 个页签。上排：正则输入（cui_select_input，下拉是历史）/ 设置 /
 *  运行·停止；下排：cui_line_plot 折线图，点「设置」时换成同样占满下排的正则
 *  测试与绘图设置面板（测试文本高亮、匹配列表、X 轴 index/time、每个捕获组的
 *  启用/名称/单位）。运行期间输入、历史、设置全部禁用。
 *
 *  数据从哪来：uv_port_drain 把串口原始接收字节先喂给 uv_rp_feed（在显示格式化
 *  之前，所以正则匹配的是设备原始行，不带界面时间戳/HEX 排版），按 \r / \n 切行，
 *  每行用 PCRE2 匹配一次（只取第一个匹配），每个启用的捕获组把子串按十进制数解析
 *  成一个样本点，非数值/未参与的组存 NAN（折线在该系列上断开）。index 模式按
 *  样本序号排 X；time 模式用每行到达时的本地 epoch 秒作 X（cui_line_plot 画成
 *  HH:MM:SS 时钟刻度）。
 *
 *  编译/测试在 tick 里做（不在 draw 路径里反复 pcre2_compile）：pattern/flags 变了
 *  由 tick 重编一次，设置面板开着时再按测试文本重算一次高亮与匹配结果；draw 只读
 *  快照。这样每帧绘制路径上没有创建型调用，也避免输入时逐键编译卡界面。
 * ============================================================================*/

#include "uartview_internal.h"
#include "cui_select_input.h"

#ifndef PCRE2_CODE_UNIT_WIDTH
#define PCRE2_CODE_UNIT_WIDTH 8
#endif
#include <pcre2.h>

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* CUI_LINE_PLOT_MAX_SERIES 与捕获组上限必须一致，否则数组会越界。 */
typedef char uv_rp_assert_series[(UV_RP_MAX_GROUPS == CUI_LINE_PLOT_MAX_SERIES) ? 1 : -1];

#define UV_RP_LINE_IDLE_MS   250u   /* 半行超过这么久没后续字节就当一行结束 */
#define UV_RP_TEST_MARK_MAX  (UV_RP_TEST_MATCHES * (UV_RP_MAX_GROUPS + 1))
#define UV_RP_TEST_SHOW      6      /* 设置面板里最多列几条匹配 */

/* ------------------------------------------------------------------------ */
/* 时间与数值解析                                                            */
/* ------------------------------------------------------------------------ */

/* 本地 epoch 秒（带毫秒小数）：cui_line_plot 的 time 模式在 x>=1e9 时按
 * localtime 画成时钟刻度；这里给 UTC epoch，显示时它自己转本地时间。 */
static double rp_epoch_now(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return ((double)u.QuadPart - 116444736000000000.0) / 10000000.0;
}

/* 捕获组子串 → double。只接受整段都是数字（允许前导/尾随空白、正负号、小数、
 * 指数、0x 十六进制——strtod 的规则）；不合法或超出 float 范围返回 NAN。 */
static double rp_parse_number(const char *s, size_t n) {
    char tmp[64];
    if (n >= sizeof tmp) n = sizeof tmp - 1;
    memcpy(tmp, s, n);
    tmp[n] = 0;
    char *p = tmp;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) return NAN;
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p) return NAN;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
    if (*end != 0) return NAN;
    if (!(v == v) || v > (double)FLT_MAX || v < -(double)FLT_MAX) return NAN;
    return v;
}

/* ------------------------------------------------------------------------ */
/* 释放与初始化                                                              */
/* ------------------------------------------------------------------------ */

static void rp_free_match_objects(uv_rp_state *rp) {
    if (rp->match_data) {
        pcre2_match_data_free((pcre2_match_data *)rp->match_data);
        rp->match_data = NULL;
    }
    if (rp->match_ctx) {
        pcre2_match_context_free((pcre2_match_context *)rp->match_ctx);
        rp->match_ctx = NULL;
    }
    if (rp->code) {
        pcre2_code_free((pcre2_code *)rp->code);
        rp->code = NULL;
    }
}

/* 丢掉当前图表（设置变了或重新运行前）。保留编译好的正则与设置。 */
static void rp_drop_plot(uv_rp_state *rp) {
    if (rp->plot_ready || rp->plot.series_count > 0) cui_line_plot_free(&rp->plot);
    rp->plot_ready = false;
    rp->series_count = 0;
}

void uv_rp_reset(uv_port *a) {
    if (!a) return;
    uv_rp_state *rp = &a->rp;
    if (rp->plot_ready || rp->plot.series_count > 0) cui_line_plot_free(&rp->plot);
    rp_free_match_objects(rp);
    free(rp->marks);
    memset(rp, 0, sizeof *rp);
}

static void rp_load_entry(uv_rp_state *rp, const cim_rp_entry *e) {
    if (!rp || !e) return;
    snprintf(rp->pattern, sizeof rp->pattern, "%s", e->pattern);
    rp->x_mode = e->x_mode == 1 ? CUI_LINE_PLOT_X_TIME : CUI_LINE_PLOT_X_INDEX;
    rp->flags = e->flags & (CUI_REGEX_ICASE | CUI_REGEX_MULTILINE | CUI_REGEX_DOTALL);
    memset(rp->groups, 0, sizeof rp->groups);
    int n = e->group_count;
    if (n < 0) n = 0;
    if (n > UV_RP_MAX_GROUPS) n = UV_RP_MAX_GROUPS;
    for (int i = 0; i < n; i++) {
        rp->groups[i].enabled = e->groups[i].enabled;
        snprintf(rp->groups[i].name, sizeof rp->groups[i].name, "%s", e->groups[i].name);
        snprintf(rp->groups[i].unit, sizeof rp->groups[i].unit, "%s", e->groups[i].unit);
    }
    rp->group_count = n;
    rp->dirty = true;
}

void uv_rp_init(uv_port *a) {
    if (!a) return;
    uv_rp_reset(a);
    uv_rp_state *rp = &a->rp;
    rp->initialized = true;
    rp->x_mode = CUI_LINE_PLOT_X_INDEX;
    const cim_rp_entry *last = cim_config_rp_history_at(0);
    if (last) rp_load_entry(rp, last);
    rp->dirty = true;
}

/* ------------------------------------------------------------------------ */
/* PCRE2 编译（tick 里按需调用）                                              */
/* ------------------------------------------------------------------------ */

static void rp_compile(uv_rp_state *rp) {
    rp_free_match_objects(rp);
    rp->compile_ok = false;
    rp->compile_offset = 0;
    rp->compile_error[0] = 0;
    rp->capture_count = 0;
    rp->group_count = 0;
    memset(rp->regex_names, 0, sizeof rp->regex_names);
    snprintf(rp->compiled_pattern, sizeof rp->compiled_pattern, "%s", rp->pattern);
    rp->compiled_flags = rp->flags;
    rp->compiled_once = true;
    rp->test_done = false;
    rp->test_count = 0;
    rp->test_more = false;
    rp->mark_count = 0;
    rp->test_sig = 0;
    if (!rp->pattern[0]) return;

    uint32_t options = 0;
    if (rp->flags & CUI_REGEX_ICASE) options |= PCRE2_CASELESS;
    if (rp->flags & CUI_REGEX_MULTILINE) options |= PCRE2_MULTILINE;
    if (rp->flags & CUI_REGEX_DOTALL) options |= PCRE2_DOTALL;

    int err = 0;
    PCRE2_SIZE off = 0;
    pcre2_compile_context *cc = pcre2_compile_context_create(NULL);
    if (cc) pcre2_set_parens_nest_limit(cc, 64);
    pcre2_code *code = pcre2_compile((PCRE2_SPTR)rp->pattern, PCRE2_ZERO_TERMINATED,
                                     options, &err, &off, cc);
    if (cc) pcre2_compile_context_free(cc);
    if (!code) {
        char msg[96];
        if (pcre2_get_error_message(err, (PCRE2_UCHAR *)msg, sizeof msg) < 0)
            snprintf(msg, sizeof msg, "PCRE2 错误 %d", err);
        rp->compile_offset = (int)off;
        snprintf(rp->compile_error, sizeof rp->compile_error, u8"位置 %d：%s", (int)off, msg);
        return;
    }

    uint32_t cap = 0;
    pcre2_pattern_info(code, PCRE2_INFO_CAPTURECOUNT, &cap);
    rp->capture_count = cap > 0x7FFFFFFFu ? 0x7FFFFFFF : (int)cap;
    rp->code = code;
    rp->match_data = pcre2_match_data_create_from_pattern(code, NULL);
    rp->match_ctx = pcre2_match_context_create(NULL);
    if (rp->match_ctx) {
        pcre2_set_match_limit((pcre2_match_context *)rp->match_ctx, 200000);
        pcre2_set_depth_limit((pcre2_match_context *)rp->match_ctx, 300);
    }
    if (!rp->match_data || !rp->match_ctx) {
        rp_free_match_objects(rp);
        snprintf(rp->compile_error, sizeof rp->compile_error, u8"无法分配正则匹配上下文");
        return;
    }

    /* (?<name>...) 的组名：给空白的组名填默认值。名字表每项前两字节是大端组号。 */
    uint32_t nnames = 0, esize = 0;
    PCRE2_SPTR ntab = NULL;
    pcre2_pattern_info(code, PCRE2_INFO_NAMECOUNT, &nnames);
    pcre2_pattern_info(code, PCRE2_INFO_NAMEENTRYSIZE, &esize);
    pcre2_pattern_info(code, PCRE2_INFO_NAMETABLE, &ntab);
    if (ntab && esize > 2) {
        for (uint32_t i = 0; i < nnames; i++) {
            PCRE2_SPTR e = ntab + (size_t)i * esize;
            int idx = ((int)e[0] << 8) | (int)e[1];
            if (idx >= 1 && idx <= UV_RP_MAX_GROUPS)
                snprintf(rp->regex_names[idx - 1], sizeof rp->regex_names[idx - 1],
                         "%s", (const char *)(e + 2));
        }
    }

    rp->compile_ok = true;
    int usable = rp->capture_count;
    if (usable > UV_RP_MAX_GROUPS) usable = UV_RP_MAX_GROUPS;
    rp->group_count = usable;
    for (int g = 0; g < usable; g++) {
        if (!rp->groups[g].name[0]) {
            if (rp->regex_names[g][0])
                snprintf(rp->groups[g].name, sizeof rp->groups[g].name, "%s", rp->regex_names[g]);
            else
                snprintf(rp->groups[g].name, sizeof rp->groups[g].name, u8"组 %d", g + 1);
            rp->groups[g].enabled = true;
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 设置面板的测试匹配（tick 里按签名变化重算）                                  */
/* ------------------------------------------------------------------------ */

static unsigned int rp_test_sig(const uv_rp_state *rp) {
    unsigned int h = 2166136261u;
    const unsigned char *s = (const unsigned char *)rp->test_text;
    for (; *s; s++) { h ^= *s; h *= 16777619u; }
    h ^= (unsigned int)rp->compiled_flags;
    h *= 16777619u;
    s = (const unsigned char *)rp->compiled_pattern;
    for (; *s; s++) { h ^= *s; h *= 16777619u; }
    h ^= (unsigned int)(rp->compile_ok ? 1u : 0u);
    h *= 16777619u;
    return h;
}

static bool rp_mark_push(uv_rp_state *rp, int start, int end, int color) {
    if (end <= start) return true;
    if (rp->mark_count >= rp->mark_cap) {
        int cap = rp->mark_cap ? rp->mark_cap * 2 : 128;
        while (cap < rp->mark_count + 1) cap *= 2;
        if (cap > UV_RP_TEST_MARK_MAX) cap = UV_RP_TEST_MARK_MAX;
        if (cap <= rp->mark_cap) return false;
        cui_text_mark *p = (cui_text_mark *)realloc(rp->marks, sizeof *p * (size_t)cap);
        if (!p) return false;
        rp->marks = p;
        rp->mark_cap = cap;
    }
    rp->marks[rp->mark_count].start = start;
    rp->marks[rp->mark_count].end = end;
    rp->marks[rp->mark_count].color = color;
    rp->mark_count++;
    return true;
}

static int rp_mark_cmp(const void *a, const void *b) {
    const cui_text_mark *x = (const cui_text_mark *)a;
    const cui_text_mark *y = (const cui_text_mark *)b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    if (x->color != y->color) return x->color < y->color ? -1 : 1;
    return x->end < y->end ? -1 : x->end > y->end ? 1 : 0;
}

static void rp_run_test(uv_rp_state *rp) {
    rp->test_count = 0;
    rp->test_more = false;
    rp->mark_count = 0;
    rp->test_done = true;
    if (!rp->compile_ok || !rp->code || !rp->pattern[0]) return;
    const char *text = rp->test_text;
    size_t len = strlen(text);
    if (!len) return;

    pcre2_match_data *md = (pcre2_match_data *)rp->match_data;
    pcre2_match_context *mc = (pcre2_match_context *)rp->match_ctx;
    size_t from = 0;
    int ng = rp->capture_count < UV_RP_MAX_GROUPS ? rp->capture_count : UV_RP_MAX_GROUPS;
    while (from <= len) {
        int rc = pcre2_match((pcre2_code *)rp->code, (PCRE2_SPTR)text, len, from, 0, md, mc);
        if (rc < 0) break;
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
        if (ov[0] > ov[1] || ov[1] > (PCRE2_SIZE)INT_MAX) break;
        if (rp->test_count >= UV_RP_TEST_MATCHES) {
            rp->test_more = true;
            break;
        }
        uv_rp_test_match *m = &rp->tests[rp->test_count];
        memset(m, 0, sizeof *m);
        for (int g = 0; g <= UV_RP_MAX_GROUPS; g++) { m->gs[g] = -1; m->ge[g] = -1; }
        m->start = (int)ov[0];
        m->end = (int)ov[1];
        m->gs[0] = m->start;
        m->ge[0] = m->end;
        rp_mark_push(rp, m->start, m->end, 0);
        for (int g = 1; g <= ng; g++) {
            if (g < rc && ov[2 * g] != PCRE2_UNSET && ov[2 * g + 1] != PCRE2_UNSET &&
                ov[2 * g + 1] <= (PCRE2_SIZE)INT_MAX) {
                m->gs[g] = (int)ov[2 * g];
                m->ge[g] = (int)ov[2 * g + 1];
                rp_mark_push(rp, m->gs[g], m->ge[g], 1 + (g - 1) % 6);
            }
        }
        rp->test_count++;
        size_t next = ov[1] > ov[0] ? (size_t)ov[1] : (size_t)ov[0] + 1;
        if (next <= from) next = from + 1;
        if (next > len) break;
        from = next;
    }
    if (rp->mark_count > 1)
        qsort(rp->marks, (size_t)rp->mark_count, sizeof rp->marks[0], rp_mark_cmp);
}

/* ------------------------------------------------------------------------ */
/* 运行期：逐行匹配并追加到折线图                                             */
/* ------------------------------------------------------------------------ */

static void rp_process_line(uv_rp_state *rp, const char *line, size_t len) {
    if (!rp->running || !rp->compile_ok || !rp->code || !rp->match_data || !rp->plot_ready) return;
    if (rp->series_count <= 0) return;
    while (len && (line[len - 1] == '\r' || line[len - 1] == '\n')) len--;
    if (!len) return;

    int rc = pcre2_match((pcre2_code *)rp->code, (PCRE2_SPTR)line, len, 0, 0,
                         (pcre2_match_data *)rp->match_data,
                         (pcre2_match_context *)rp->match_ctx);
    if (rc <= 0) return;
    PCRE2_SIZE *ov = pcre2_get_ovector_pointer((pcre2_match_data *)rp->match_data);

    float vals[UV_RP_MAX_GROUPS];
    int finite_count = 0;
    for (int k = 0; k < rp->series_count; k++) {
        int g = rp->series_group[k] + 1;   /* 捕获组从 1 起，0 是整段匹配 */
        double v = NAN;
        if (g < rc && ov[2 * g] != PCRE2_UNSET && ov[2 * g + 1] != PCRE2_UNSET &&
            ov[2 * g + 1] > ov[2 * g])
            v = rp_parse_number(line + ov[2 * g], (size_t)(ov[2 * g + 1] - ov[2 * g]));
        if (v == v) finite_count++;
        vals[k] = (float)v;
    }
    if (finite_count == 0) return;   /* 匹配到了但没有可画的数值：不占一个样本 */

    bool ok;
    if (rp->plot.x_mode == CUI_LINE_PLOT_X_TIME)
        ok = cui_line_plot_append_ts(&rp->plot, vals, rp_epoch_now());
    else
        ok = cui_line_plot_append(&rp->plot, vals);
    if (ok) {
        rp->points++;
        rp->matched_lines++;
    }
}

void uv_rp_feed(uv_port *a, const unsigned char *data, size_t len,
                unsigned long long now) {
    if (!a || !data || !len) return;
    uv_rp_state *rp = &a->rp;
    if (!rp->running || !rp->code || !rp->plot_ready) return;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = data[i];
        if (c == '\r' || c == '\n') {
            if (rp->line_len) {
                rp->line[rp->line_len] = 0;
                rp_process_line(rp, rp->line, rp->line_len);
                rp->line_len = 0;
            }
            rp->line_since = 0;
            continue;
        }
        if (c == 0) continue;
        if (rp->line_len + 1 >= sizeof rp->line) {
            rp->line[rp->line_len] = 0;
            rp_process_line(rp, rp->line, rp->line_len);
            rp->line_len = 0;
        }
        rp->line[rp->line_len++] = (char)c;
        rp->line_since = now;
    }
}

/* ------------------------------------------------------------------------ */
/* 启动 / 停止与 tick                                                         */
/* ------------------------------------------------------------------------ */

static void rp_try_start(cui_ctx *ui, uv_port *a) {
    uv_rp_state *rp = &a->rp;
    rp->pending_start = false;
    if (!rp->pattern[0]) {
        rp->settings_open = true;
        if (ui) cui_toast(ui, u8"请先输入正则表达式", .tone = CUI_TONE_WARNING);
        return;
    }
    if (!rp->compiled_once || !rp->compile_ok) {
        rp->settings_open = true;
        if (ui)
            cui_toast(ui, u8"正则表达式无效",
                      .description = rp->compile_error[0] ? rp->compile_error : NULL,
                      .tone = CUI_TONE_DANGER);
        return;
    }
    if (rp->capture_count <= 0) {
        rp->settings_open = true;
        if (ui)
            cui_toast(ui, u8"正则里没有捕获组",
                      .description = u8"用 ( ) 把要绘图的数值括起来，例如：电压=(\\d+\\.\\d+)V",
                      .tone = CUI_TONE_WARNING);
        return;
    }
    int usable = rp->capture_count < UV_RP_MAX_GROUPS ? rp->capture_count : UV_RP_MAX_GROUPS;
    int ns = 0;
    for (int g = 0; g < usable; g++)
        if (rp->groups[g].enabled) ns++;
    if (ns == 0) {
        rp->settings_open = true;
        if (ui)
            cui_toast(ui, u8"请至少启用一个捕获组",
                      .description = u8"在「设置」里勾选至少一个组再运行",
                      .tone = CUI_TONE_WARNING);
        return;
    }

    rp_drop_plot(rp);
    char names[UV_RP_MAX_GROUPS][96];
    const char *namep[UV_RP_MAX_GROUPS];
    int si = 0;
    for (int g = 0; g < usable; g++) {
        if (!rp->groups[g].enabled) continue;
        const char *nm = rp->groups[g].name[0] ? rp->groups[g].name : NULL;
        char fallback[16];
        if (!nm) {
            snprintf(fallback, sizeof fallback, u8"组 %d", g + 1);
            nm = fallback;
        }
        if (rp->groups[g].unit[0])
            snprintf(names[si], sizeof names[si], "%s (%s)", nm, rp->groups[g].unit);
        else
            snprintf(names[si], sizeof names[si], "%s", nm);
        namep[si] = names[si];
        rp->series_group[si] = g;
        si++;
    }
    if (!cui_line_plot_init_ex(&rp->plot, ns, namep, NULL,
                               (cui_line_plot_x_mode)rp->x_mode)) {
        if (ui) cui_toast(ui, u8"创建图表失败", .tone = CUI_TONE_DANGER);
        return;
    }
    cui_line_plot_set_limit(&rp->plot, UV_RP_MAX_POINTS);
    rp->series_count = ns;
    rp->plot_ready = true;
    rp->points = 0;
    rp->matched_lines = 0;
    rp->line_len = 0;
    rp->line_since = 0;
    rp->running = true;
    rp->settings_open = false;

    /* 记进历史（MRU 置顶）：下次打开或切端口回来都能从下拉里直接选回这一套。 */
    cim_rp_entry e;
    memset(&e, 0, sizeof e);
    snprintf(e.pattern, sizeof e.pattern, "%s", rp->pattern);
    e.x_mode = rp->x_mode == CUI_LINE_PLOT_X_TIME ? 1 : 0;
    e.flags = rp->flags;
    e.group_count = usable;
    for (int g = 0; g < usable; g++) {
        e.groups[g].enabled = rp->groups[g].enabled;
        snprintf(e.groups[g].name, sizeof e.groups[g].name, "%s", rp->groups[g].name);
        snprintf(e.groups[g].unit, sizeof e.groups[g].unit, "%s", rp->groups[g].unit);
    }
    cim_config_rp_history_upsert(&e);
    if (ui) cui_request_wakeup(ui, 0.02f);
}

void uv_rp_tick(cui_ctx *ui, uv_port *a, unsigned long long now) {
    if (!a) return;
    uv_rp_state *rp = &a->rp;
    if (!rp->initialized) uv_rp_init(a);

    bool need_compile = !rp->compiled_once ||
                        strcmp(rp->pattern, rp->compiled_pattern) != 0 ||
                        rp->flags != rp->compiled_flags;
    if (need_compile) {
        rp_compile(rp);
        rp->dirty = true;
    }
    if (rp->dirty) {
        rp->dirty = false;
        if (!rp->running && rp->plot_ready) rp_drop_plot(rp);
        rp->test_sig = 0;
    }
    if (rp->settings_open) {
        unsigned int sig = rp_test_sig(rp);
        if (!rp->test_done || sig != rp->test_sig) {
            rp_run_test(rp);
            rp->test_sig = sig;
        }
    } else {
        rp->test_sig = 0;
        rp->test_done = false;
    }

    if (rp->pending_start) rp_try_start(ui, a);

    /* 半行超过 UV_RP_LINE_IDLE_MS 没等到后续字节：按一行结束处理，否则不带换行的
     * 设备输出永远进不了图。 */
    if (rp->running && rp->line_len && now > rp->line_since + UV_RP_LINE_IDLE_MS) {
        rp->line[rp->line_len] = 0;
        rp_process_line(rp, rp->line, rp->line_len);
        rp->line_len = 0;
        rp->line_since = 0;
        if (ui) cui_request_wakeup(ui, 0.02f);
    }
}

/* ------------------------------------------------------------------------ */
/* 设置面板                                                                    */
/* ------------------------------------------------------------------------ */

/* 截出一小段子串作显示：控制字符换空格，超长截断加省略号，UTF-8 不截半个字。 */
static void rp_fmt_value(const char *text, int a, int b, char *out, size_t cap) {
    if (!out || !cap) return;
    if (a < 0 || b < a) {
        snprintf(out, cap, u8"—");
        return;
    }
    size_t n = (size_t)(b - a);
    bool clipped = n > 24;
    if (n > 24) n = 24;
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap; i++) {
        unsigned char c = (unsigned char)text[a + (int)i];
        if (c < 0x20) c = ' ';
        out[k++] = (char)c;
    }
    out[k] = 0;
    uv_utf8_clip(out);
    if (clipped) {
        size_t l = strlen(out);
        if (l + 4 <= cap) memcpy(out + l, u8"…", 4);
    }
}

/* 一条匹配的摘要行：#序号 名称=值 名称=值 … */
static void rp_format_match(const uv_rp_state *rp, int idx, char *out, size_t cap) {
    if (!out || !cap) return;
    const uv_rp_test_match *m = &rp->tests[idx];
    int k = snprintf(out, cap, "#%d", idx + 1);
    if (k < 0) { out[0] = 0; return; }
    size_t used = (size_t)k;
    if (used >= cap) { out[cap - 1] = 0; return; }
    int ng = rp->capture_count < UV_RP_MAX_GROUPS ? rp->capture_count : UV_RP_MAX_GROUPS;
    for (int g = 1; g <= ng && used + 8 < cap; g++) {
        const char *nm = rp->groups[g - 1].name[0] ? rp->groups[g - 1].name : NULL;
        char fb[16];
        if (!nm) {
            snprintf(fb, sizeof fb, u8"组 %d", g);
            nm = fb;
        }
        char val[64];
        if (m->gs[g] >= 0)
            rp_fmt_value(rp->test_text, m->gs[g], m->ge[g], val, sizeof val);
        else
            snprintf(val, sizeof val, u8"—");
        int n = snprintf(out + used, cap - used, "  %s=%s", nm, val);
        if (n < 0) break;
        used += (size_t)n;
        if (used >= cap) {
            out[cap - 1] = 0;
            uv_utf8_clip(out);
            break;
        }
    }
}

static void rp_draw_top(cui_ctx *ui, uv_port *a) {
    uv_rp_state *rp = &a->rp;
    char base[32];
    snprintf(base, sizeof base, "uart.rp.%d", a->slot);

    /* 历史按 MRU 传入：0 号（最近）在列表最前面。 */
    const cim_rp_entry *hist[CIM_CONFIG_RP_HISTORY_MAX];
    const char *items[CIM_CONFIG_RP_HISTORY_MAX];
    int n = cim_config_rp_history_count();
    if (n > CIM_CONFIG_RP_HISTORY_MAX) n = CIM_CONFIG_RP_HISTORY_MAX;
    int ni = 0;
    for (int i = 0; i < n; i++) {
        const cim_rp_entry *e = cim_config_rp_history_at(i);
        if (!e || !e->pattern[0]) continue;
        hist[ni] = e;
        items[ni] = e->pattern;
        ni++;
    }

    char in_id[64];
    snprintf(in_id, sizeof in_id, "%s.in", base);
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6,
            .align = CUI_ALIGN_CENTER) {
        cui_select_input_result sr =
            cui_select_input(ui, in_id, items, ni, rp->pattern, sizeof rp->pattern,
                             .width = CUI_GROW(1),
                             .height = 30.0f,
                             .radius = 8.0f,
                             .pad = 3.0f,
                             .disabled = rp->running,
                             .placeholder = u8"正则表达式，例如 电压=(\\d+(?:\\.\\d+)?)V",
                             .list_title = u8"历史正则（含名称/单位设置）",
                             .empty_text = u8"暂无历史：运行成功后会自动记录",
                             .list_width = 460.0f,
                             .button_tooltip = u8"选择历史正则",
                             .placement = CUI_PLACE_BOTTOM_START);
        if ((sr.changed || sr.submitted) && !rp->running) rp->dirty = true;
        if (sr.picked >= 0 && sr.picked < ni && !rp->running) {
            rp_load_entry(rp, hist[sr.picked]);
            snprintf(rp->pattern, sizeof rp->pattern, "%s", hist[sr.picked]->pattern);
        }

        if (cui_button(ui, u8"设置",
                       .icon = CUI_CODICON_SETTINGS_GEAR,
                       .variant = rp->settings_open ? CUI_BUTTON_SECONDARY : CUI_BUTTON_OUTLINE,
                       .size = CUI_SIZE_SM,
                       .height = 30.0f,
                       .disabled = rp->running,
                       .tooltip = rp->running ? u8"运行中不可修改设置"
                                              : u8"测试正则并设置捕获组名称/单位与 X 轴")) {
            rp->settings_open = !rp->settings_open;
            if (rp->settings_open) rp->test_sig = 0;
        }

        if (cui_button(ui, rp->running ? u8"停止" : u8"运行",
                       .icon = rp->running ? CUI_CODICON_DEBUG_STOP : CUI_CODICON_PLAY,
                       .variant = rp->running ? CUI_BUTTON_DANGER : CUI_BUTTON_PRIMARY,
                       .size = CUI_SIZE_SM,
                       .height = 30.0f,
                       .tooltip = rp->running ? u8"停止匹配（保留已绘制的数据）"
                                              : u8"用上方正则匹配串口日志的每一行并绘图")) {
            if (rp->running) {
                rp->running = false;
                rp->line_len = 0;
                rp->line_since = 0;
                rp->pending_start = false;
            } else {
                rp->pending_start = true;
            }
        }
    }
}

static void rp_draw_settings(cui_ctx *ui, uv_port *a) {
    uv_rp_state *rp = &a->rp;
    char base[32];
    snprintf(base, sizeof base, "uart.rp.%d", a->slot);
    char sid[64];
    snprintf(sid, sizeof sid, "%s.settings", base);

    cui_scroll(ui, .id = sid, .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .pad_right = 10) {
            /* ── 测试区标题：flags 切换 + 匹配摘要 ── */
            static const char *const flag_labels[3] = { "i", "m", "s" };
            bool fv[3] = {
                (rp->flags & CUI_REGEX_ICASE) != 0,
                (rp->flags & CUI_REGEX_MULTILINE) != 0,
                (rp->flags & CUI_REGEX_DOTALL) != 0
            };
            char fid[64];
            snprintf(fid, sizeof fid, "%s.flags", base);
            char sum[160];
            cui_color sum_col = CUI_COLOR_TEXT_SECONDARY;
            if (!rp->pattern[0]) {
                snprintf(sum, sizeof sum, u8"输入正则后在此测试");
                sum_col = CUI_COLOR_TEXT_MUTED;
            } else if (!rp->compiled_once) {
                snprintf(sum, sizeof sum, u8"编译中…");
            } else if (!rp->compile_ok) {
                snprintf(sum, sizeof sum, u8"正则无效");
                sum_col = CUI_COLOR_DANGER;
            } else if (rp->capture_count == 0) {
                snprintf(sum, sizeof sum, u8"匹配但没有捕获组");
                sum_col = CUI_COLOR_WARNING;
            } else if (!rp->test_done) {
                snprintf(sum, sizeof sum, u8"等待测试…");
            } else if (rp->test_count == 0) {
                snprintf(sum, sizeof sum, u8"没有匹配");
            } else {
                snprintf(sum, sizeof sum, rp->test_more ? u8"匹配 %d+ 处" : u8"匹配 %d 处",
                         rp->test_count);
            }
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                    .align = CUI_ALIGN_CENTER) {
                cui_text(ui, u8"正则测试", .font = CUI_FONT_MEDIUM, .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                if (cui_toggle_group(ui, fid, flag_labels, 3, fv, .size = CUI_SIZE_SM)) {
                    rp->flags = (fv[0] ? CUI_REGEX_ICASE : 0) |
                                (fv[1] ? CUI_REGEX_MULTILINE : 0) |
                                (fv[2] ? CUI_REGEX_DOTALL : 0);
                    rp->dirty = true;
                }
                cui_text(ui, u8"i 忽略大小写 · m 多行 · s 点匹配换行",
                         .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                /* 常用数值正则示例：接在 flags 说明同一行的后面，用虚线分隔；
                 * 点击直接填入顶部正则输入框（不另起一行，用户明确要求）。 */
                cui_separator_dashed(ui, CUI_COLOR_BORDER, 3.0f, 3.0f, 4.0f);
                cui_text(ui, u8"常用示例", .size = 11,
                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                static const struct { const char *label; const char *pat; } ex[] = {
                    { u8"正整数 (\\d+)",                        "(\\d+)" },
                    { u8"整数 (-?\\d+)",                       "(-?\\d+)" },
                    { u8"浮点数 (-?\\d+(?:\\.\\d+)?)",  "(-?\\d+(?:\\.\\d+)?)" }
                };
                for (int k = 0; k < (int)(sizeof ex / sizeof ex[0]); k++) {
                    if (cui_button(ui, ex[k].label, .variant = CUI_BUTTON_OUTLINE,
                                   .size = CUI_SIZE_SM, .height = 24.0f,
                                   .disabled = rp->running,
                                   .tooltip = u8"点击填入此正则公式")) {
                        snprintf(rp->pattern, sizeof rp->pattern, "%s", ex[k].pat);
                        rp->dirty = true;
                    }
                }
                cui_spacer(ui);
                cui_text(ui, sum, .size = 11, .color = sum_col, .nowrap = true);
            }

            /* ── 测试文本编辑器：匹配与各组用颜色标出来 ── */
            char eid[64];
            snprintf(eid, sizeof eid, "%s.sample", base);
            cui_code_editor(ui, eid, rp->test_text, sizeof rp->test_text,
                            .lang = "text",
                            .width = CUI_FILL,
                            .height = 112.0f,
                            .size = 12.0f,
                            .no_line_numbers = true,
                            .placeholder = u8"在这里输入或粘贴一段串口文本做测试（仅用于测试正则，不参与绘图）",
                            .marks = rp->marks,
                            .mark_count = rp->mark_count);

            /* ── 错误/提示/匹配列表 ── */
            if (rp->pattern[0] && rp->compiled_once && !rp->compile_ok) {
                char msg[224];
                snprintf(msg, sizeof msg, u8"正则无效：%s", rp->compile_error);
                cui_text(ui, msg, .width = CUI_FILL, .size = 11, .color = CUI_COLOR_DANGER);
            } else if (rp->pattern[0] && rp->compile_ok && rp->capture_count == 0) {
                cui_text(ui, u8"正则可以匹配，但没有捕获组：请用 ( ) 括起要绘图的数值，例如 电压=(\\d+(?:\\.\\d+)?)V",
                         .width = CUI_FILL, .size = 11, .color = CUI_COLOR_WARNING);
            } else if (rp->pattern[0] && rp->compile_ok && rp->test_done && rp->test_count > 0) {
                int show = rp->test_count < UV_RP_TEST_SHOW ? rp->test_count : UV_RP_TEST_SHOW;
                for (int i = 0; i < show; i++) {
                    char line[448];
                    rp_format_match(rp, i, line, sizeof line);
                    cui_text(ui, line, .width = CUI_FILL, .size = 11,
                             .font = CUI_FONT_MONO, .color = CUI_COLOR_TEXT_SECONDARY,
                             .nowrap = true);
                }
                if (rp->test_count > show || rp->test_more) {
                    char more[128];
                    if (rp->test_more)
                        snprintf(more, sizeof more, u8"仅保留前 %d 处匹配，还有更多…",
                                 rp->test_count);
                    else
                        snprintf(more, sizeof more, u8"还有 %d 处匹配未列出（仅保留前 %d 处）",
                                 rp->test_count - show, rp->test_count);
                    cui_text(ui, more, .width = CUI_FILL, .size = 11,
                             .color = CUI_COLOR_TEXT_MUTED);
                }
            }

            /* ── X 轴模式 ── */
            cui_separator(ui);
            char xid[64];
            snprintf(xid, sizeof xid, "%s.xmode", base);
            static const char *const xlabels[2] = { "Index", "Time" };
            bool xv[2] = { rp->x_mode != CUI_LINE_PLOT_X_TIME,
                           rp->x_mode == CUI_LINE_PLOT_X_TIME };
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10,
                    .align = CUI_ALIGN_CENTER) {
                cui_text(ui, u8"X 轴", .font = CUI_FONT_MEDIUM, .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                if (cui_toggle_group(ui, xid, xlabels, 2, xv,
                                     .exclusive = true, .size = CUI_SIZE_SM)) {
                    rp->x_mode = xv[1] ? CUI_LINE_PLOT_X_TIME : CUI_LINE_PLOT_X_INDEX;
                    rp->dirty = true;
                }
                cui_text(ui, rp->x_mode == CUI_LINE_PLOT_X_TIME
                                 ? u8"Time：按每行到达时的本地时间（可不等间隔）"
                                 : u8"Index：按匹配到的样本序号（等间隔）",
                         .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }

            /* ── 捕获组：启用 / 图例名称 / 单位 ── */
            cui_separator(ui);
            int shown_groups = rp->capture_count < UV_RP_MAX_GROUPS ? rp->capture_count
                                                                     : UV_RP_MAX_GROUPS;
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                    .align = CUI_ALIGN_CENTER) {
                cui_text(ui, u8"捕获组", .font = CUI_FONT_MEDIUM, .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                if (rp->capture_count > UV_RP_MAX_GROUPS) {
                    char hint[128];
                    snprintf(hint, sizeof hint,
                             u8"正则共有 %d 个捕获组，图表最多绘制前 %d 个",
                             rp->capture_count, UV_RP_MAX_GROUPS);
                    cui_text(ui, hint, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                } else if (shown_groups > 0) {
                    cui_text(ui, u8"勾选要绘图的组，名称/单位显示在图例里，悬停显示数值",
                             .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                }
            }
            if (shown_groups <= 0) {
                cui_text(ui, u8"还没有可配置的捕获组：正则有效且包含 ( ) 时会在这里列出",
                         .width = CUI_FILL, .size = 11, .color = CUI_COLOR_TEXT_MUTED);
            } else {
                for (int g = 0; g < shown_groups; g++) {
                    char cid[64], nid[64], uid[64], lab[24];
                    snprintf(cid, sizeof cid, "%s.g%d.on", base, g);
                    snprintf(nid, sizeof nid, "%s.g%d.name", base, g);
                    snprintf(uid, sizeof uid, "%s.g%d.unit", base, g);
                    snprintf(lab, sizeof lab, u8"组 %d", g + 1);
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                            .align = CUI_ALIGN_CENTER) {
                        bool on = rp->groups[g].enabled;
                        if (cui_checkbox(ui, lab, &on, .gap = 4)) {
                            rp->groups[g].enabled = on;
                            rp->dirty = true;
                        }
                        if (cui_input(ui, nid, rp->groups[g].name,
                                      sizeof rp->groups[g].name,
                                      .placeholder = u8"图例名称", .size = CUI_SIZE_SM,
                                      .height = 26.0f, .width = CUI_GROW(1),
                                      .pad_x = 8, .radius = 6.0f) & CUI_CHANGED)
                            rp->dirty = true;
                        if (cui_input(ui, uid, rp->groups[g].unit,
                                      sizeof rp->groups[g].unit,
                                      .placeholder = u8"单位", .size = CUI_SIZE_SM,
                                      .height = 26.0f, .width = CUI_PX(92.0f),
                                      .pad_x = 8, .radius = 6.0f) & CUI_CHANGED)
                            rp->dirty = true;
                    }
                }
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 绘制入口                                                                    */
/* ------------------------------------------------------------------------ */

/* 导出当前图表全部数据为 CSV：弹系统保存框选路径，未敲扩展名时自动补 .csv。 */
static void rp_export_csv(cui_ctx *ui, uv_rp_state *rp) {
    if (!rp || rp->plot.point_count <= 0) {
        if (ui) cui_toast(ui, u8"暂无数据可导出", .tone = CUI_TONE_WARNING);
        return;
    }
    SYSTEMTIME lt;
    GetLocalTime(&lt);
    char default_name[96];
    snprintf(default_name, sizeof default_name, "regex_plot_%04d%02d%02d_%02d%02d%02d.csv",
             lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, lt.wSecond);
    cui_file_dialog_opts o;
    memset(&o, 0, sizeof o);
    o.kind = CUI_FILE_SAVE;
    o.title = u8"导出正则绘图 CSV";
    o.filter_name = u8"CSV 文件";
    o.filter = "csv";
    o.default_name = default_name;
    char path[1024] = {0};
    if (!cui_app_file_dialog(NULL, &o, path, (int)sizeof path) || !path[0]) return;
    /* 用户没敲扩展名时补 .csv（与日志另存为的处理一致）。 */
    char *leaf = path;
    for (char *q = path; *q; q++) {
        if (*q == '\\' || *q == '/') leaf = q + 1;
    }
    if (!strchr(leaf, '.') && strlen(path) + 4 < sizeof path) strcat(path, ".csv");
    if (cui_line_plot_export_csv(&rp->plot, path))
        cui_toast(ui, u8"已导出 CSV", .description = path, .tone = CUI_TONE_SUCCESS);
    else
        cui_toast(ui, u8"导出失败", .description = path, .tone = CUI_TONE_DANGER);
}

/* 清空画布：丢掉全部已绘制的样本点与计数；运行中则从零继续采集，不停止匹配。 */
static void rp_clear_canvas(uv_rp_state *rp) {
    if (!rp || !rp->plot_ready) return;
    cui_line_plot_clear(&rp->plot);
    rp->points = 0;
    rp->matched_lines = 0;
    rp->line_len = 0;
    rp->line_since = 0;
}

static void rp_draw_placeholder(cui_ctx *ui, uv_port *a) {
    char id[48];
    snprintf(id, sizeof id, "uart.rp.%d.empty", a->slot);
    cui_box(ui, .id = id, .width = CUI_FILL, .height = CUI_FILL,
            .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER, .clip = true) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6,
                   .pad_x = 24.0f, .align = CUI_ALIGN_CENTER) {
            cui_icon(ui, CUI_CODICON_GRAPH_LINE, 26.0f, CUI_COLOR_TEXT_MUTED);
            cui_text(ui, u8"正则绘图", .font = CUI_FONT_MEDIUM, .size = 13,
                     .color = CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, u8"输入正则后点击「运行」：每行匹配一次，用捕获组数值绘制折线（X 轴可选 Index / Time）",
                     .width = CUI_FILL, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                     .align = CUI_TEXT_CENTER);
        }
    }
}

void uv_draw_regex_plot(cui_ctx *ui, uv_port *a) {
    if (!ui || !a) return;
    uv_rp_state *rp = &a->rp;
    char base[32];
    snprintf(base, sizeof base, "uart.rp.%d", a->slot);
    static const char *const rp_actions[2] = { u8"导出CSV", u8"清空画布" };

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 4) {
        rp_draw_top(ui, a);
        if (rp->settings_open) {
            rp_draw_settings(ui, a);
        } else if (rp->plot_ready) {
            char pid[64];
            snprintf(pid, sizeof pid, "%s.plot", base);
            unsigned disabled = rp->plot.point_count > 0 ? 0u : 3u;
            cui_line_plot_result lr =
                cui_line_plot(ui, pid, &rp->plot,
                              .format = "%.6g",
                              .no_export = true,
                              .actions = rp_actions,
                              .action_count = 2,
                              .action_disabled = disabled);
            if (lr.action_clicked & 1u) rp_export_csv(ui, rp);
            if (lr.action_clicked & 2u) rp_clear_canvas(rp);
        } else {
            rp_draw_placeholder(ui, a);
        }
    }
}
