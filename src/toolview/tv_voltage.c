/* ============================================================================
 *  tv_voltage.c —— 电阻分压计算器（对应 tktools/voltage_divider.py）
 * ----------------------------------------------------------------------------
 *  · 电路画布复刻 Python 原脚本的 300×400 布局（放大 1.3 倍）：背景 PNG
 *    （assets/images/tool_voltage_bg.png，RCDATA 107）按 (81,40) 放置，Vin /
 *    R1 / R2 / Vout / RL 输入框、负载复选框、说明、R1/R2、Vout/Vin 与功率
 *    按 create_window / create_text 的坐标叠加在图上或画布对应位置。
 *  · 正向计算：输入 Vin、R1、R2（可选负载 RL，勾选后与 R2 并联），计算 Vout、
 *    R1/R2、Vout/Vin 与回路功率 Ptot；修改 R1/R2/RL 自动联动更新。
 *  · 计算触发与 tktools 一致：输入框改动只记 dirty 不计算；按 Enter 或离开输入框
 *    （失焦/点击输入框外）时按字段语义计算——Vin/R1/R2/RL 算 Vout 与功率，
 *    R1/R2 匹配比例，Vout 或 Vout/Vin 按输出电压比例匹配；勾选负载立即重算。
 *  · 反向匹配：按 R1/R2、Vout、Vout/Vin 从原脚本 ResSerie.SERIE（E192，192 个
 *    基值）匹配全部可行标准电阻组合（最多 192 组，按误差升序），结果显示在
 *    右侧与电路画布等高（520 点）的面板内（超出表内滚动），列出序号 / R1 / R2 /
 *    实际比例 / 相对误差，可点击行或「下一组」应用。
 *  · 数值输入支持 SI 前缀 p / n / u / m / k / M / G 与单位 V / Ω（可省略），
 *    例如 3.3V、10k、100k、1.65V、470m、2M。输出自动选前缀并保留合适位数。
 * ==========================================================================*/
#include "toolview_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const double k_val_mult[8] = {
    1e-12, 1e-9, 1e-6, 1e-3, 1.0, 1e3, 1e6, 1e9
};
static const char *const k_str_mult[8] = { "p", "n", "u", "m", "", "k", "M", "G" };

/* 解析 "3.3V" / "10k" / "100k" / "1.65V" 这类数值；成功返回 true。 */
static bool tv_parse_elec(const char *s, double *out) {
    if (!s || !out) return false;
    while (*s == ' ' || *s == '\t') s++;
    const char *num = s;
    int digits = 0;
    while ((*s >= '0' && *s <= '9') || *s == '.') {
        if (*s >= '0' && *s <= '9') digits++;
        s++;
    }
    if (digits == 0) return false;
    size_t nlen = (size_t)(s - num);
    if (nlen >= 40) return false;
    char nbuf[48];
    memcpy(nbuf, num, nlen);
    nbuf[nlen] = 0;
    char *end = NULL;
    double val = strtod(nbuf, &end);
    if (end == nbuf || *end || !isfinite(val)) return false;

    double mult = 1.0;
    if (*s == 'p' || *s == 'n' || *s == 'u' || *s == 'm' ||
        *s == 'k' || *s == 'M' || *s == 'G') {
        for (int i = 0; i < 8; i++) {
            if (k_str_mult[i][0] == *s) { mult = k_val_mult[i]; break; }
        }
        s++;
    }
    /* 单位只允许 V 或 Ω（可省略），其余字符判非法 */
    if (*s) {
        if (strcmp(s, "V") == 0) {
            s += 1;
        } else if (strcmp(s, "\xce\xa9") == 0) {   /* Ω (UTF-8) */
            s += 2;
        } else {
            return false;
        }
    }
    while (*s == ' ' || *s == '\t') s++;
    if (*s) return false;
    *out = val * mult;
    return true;
}

/* 按 SI 前缀格式化（对应 Python format_result）：< 8 字符尽量保留 1..3 位小数。 */
void tv_format_size(double value, const char *unit, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!isfinite(value)) {
        snprintf(out, cap, "--");
        return;
    }
    int idx = 0;
    for (int i = 0; i < 8; i++) {
        if (value < k_val_mult[i]) break;
        idx++;
    }
    if (idx > 0) idx--;
    if (idx > 7) idx = 7;
    double v = value / k_val_mult[idx];
    const char *prefix = k_str_mult[idx];
    const char *u = unit ? unit : "";
    for (int decimals = 3; decimals >= 1; decimals--) {
        char num[64];
        snprintf(num, sizeof num, "%.*f", decimals, v);
        size_t len = strlen(num);
        while (len > 0 && num[len - 1] == '0') len--;
        if (len > 0 && num[len - 1] == '.') len--;
        num[len] = 0;
        char res[128];
        snprintf(res, sizeof res, "%s%s%s", num, prefix, u);
        snprintf(out, cap, "%s", res);
        if (strlen(res) < 8) break;
    }
}

static bool tv_serie_has(int v) {
    for (int i = 0; i < 192; i++) {
        if (tv_vol_serie[i] == v) return true;
        if (tv_vol_serie[i] > v) return false;
    }
    return false;
}

/* 科学计数法尾数/指数（保留 6 位小数，对齐 Python "{:.6e}"）。 */
static void tv_frexp10(double x, double *mant, int *expo) {
    char buf[64];
    snprintf(buf, sizeof buf, "%.6e", x);
    char *ep = strchr(buf, 'e');
    if (!ep) {
        *mant = x;
        *expo = 0;
        return;
    }
    *ep = 0;
    *mant = strtod(buf, NULL);
    *expo = atoi(ep + 1);
}

static void tv_fceil10(double x, int *out_s, int *out_e) {
    double m = 0;
    int e = 0;
    tv_frexp10(x, &m, &e);
    m *= 100.0;
    e -= 2;
    int s = (int)m;
    if (m - (double)s >= 0.5) s++;
    *out_s = s;
    *out_e = e;
}

static int tv_match_cmp(const void *a, const void *b) {
    const tv_match *ma = (const tv_match *)a;
    const tv_match *mb = (const tv_match *)b;
    if (ma->acc < mb->acc) return -1;
    if (ma->acc > mb->acc) return 1;
    return 0;
}

/* 保留精度最好的 TV_MATCH_MAX 组候选。 */
static void tv_match_push(tv_vol_state *st, double r1, double r2, double acc) {
    if (st->match_count < TV_MATCH_MAX) {
        tv_match *m = &st->matches[st->match_count++];
        m->r1 = r1;
        m->r2 = r2;
        m->acc = acc;
        return;
    }
    int worst = 0;
    for (int i = 1; i < st->match_count; i++) {
        if (st->matches[i].acc > st->matches[worst].acc) worst = i;
    }
    if (acc < st->matches[worst].acc) {
        st->matches[worst].r1 = r1;
        st->matches[worst].r2 = r2;
        st->matches[worst].acc = acc;
    }
}

static void tv_vol_fail(tv_vol_state *st, const char *msg) {
    snprintf(st->msg, sizeof st->msg, "%s", msg);
    st->msg_err = true;
}

static void tv_vol_ok(tv_vol_state *st, const char *msg) {
    snprintf(st->msg, sizeof st->msg, "%s", msg);
    st->msg_err = false;
}

/* 用当前 r1/r2/rl/vin 重新计算 vout、比例与功率；输入非法时报错并返回 false。 */
static bool tv_voltage_compute_vout(tv_vol_state *st) {
    double r1 = 0, r2 = 0, rl = 0, vin = 0;
    if (!tv_parse_elec(st->r1, &r1)) { tv_vol_fail(st, "R1 输入不符合规范（示例：10k）"); return false; }
    if (!tv_parse_elec(st->r2, &r2)) { tv_vol_fail(st, "R2 输入不符合规范（示例：10k）"); return false; }
    if (!tv_parse_elec(st->rl, &rl)) { tv_vol_fail(st, "RL 输入不符合规范（示例：100k）"); return false; }
    if (!tv_parse_elec(st->vin, &vin)) { tv_vol_fail(st, "Vin 输入不符合规范（示例：3.3V）"); return false; }
    if (r1 <= 0 || r2 <= 0) { tv_vol_fail(st, "R1、R2 必须大于 0"); return false; }
    if (st->rl_used && rl <= 0) { tv_vol_fail(st, "启用负载电阻时 RL 必须大于 0"); return false; }

    double ratio = r1 / r2;
    double r2e = r2;
    if (st->rl_used) r2e = (rl * r2) / (rl + r2);
    double denom = r1 + r2e;
    if (denom <= 0) { tv_vol_fail(st, "电阻之和必须大于 0"); return false; }
    double vout = (r2e / denom) * vin;
    tv_format_size(vout, "V", st->vout, sizeof st->vout);
    snprintf(st->r1r2, sizeof st->r1r2, "%.3f", ratio);
    snprintf(st->voutvin, sizeof st->voutvin, "%.3f", vin != 0 ? vout / vin : 0.0);
    double power = vin * vin / denom;
    tv_format_size(power, "W", st->power, sizeof st->power);
    return true;
}

static void tv_voltage_apply_match(tv_vol_state *st) {
    if (st->match_count <= 0) return;
    if (st->match_idx < 0 || st->match_idx >= st->match_count) st->match_idx = 0;
    const tv_match *m = &st->matches[st->match_idx];
    tv_format_size(m->r1, "", st->r1, sizeof st->r1);
    tv_format_size(m->r2, "", st->r2, sizeof st->r2);
    (void)tv_voltage_compute_vout(st);
}

/* R1/R2 比例 → 标准电阻组合（对应 ResSerie.match_res）。 */
static bool tv_voltage_match_res(tv_vol_state *st) {
    double ratio = 0;
    if (!tv_parse_elec(st->r1r2, &ratio)) {
        tv_vol_fail(st, "R1/R2 输入不符合规范（示例：1）");
        return false;
    }
    if (ratio <= 0) { tv_vol_fail(st, "R1/R2 必须大于 0"); return false; }
    double mant = 0;
    int expo = 0;
    tv_frexp10(ratio, &mant, &expo);
    st->match_count = 0;
    st->match_idx = 0;
    for (int i = 0; i < 192; i++) {
        int r2 = tv_vol_serie[i];
        int r1 = 0, e = 0;
        tv_fceil10((double)r2 * mant, &r1, &e);
        if (!tv_serie_has(r1)) continue;
        double r1v = (double)r1;
        if (e != 0) r1v *= pow(10.0, (double)e);
        double acc = fabs(mant - r1v / (double)r2);
        r1v *= 100.0;
        double r2v = (double)r2 * pow(10.0, (double)(2 - expo));
        tv_match_push(st, r1v, r2v, acc);
    }
    if (st->match_count <= 0) {
        tv_vol_fail(st, "未能得到 R1/R2 匹配结果");
        return false;
    }
    qsort(st->matches, (size_t)st->match_count, sizeof st->matches[0], tv_match_cmp);
    st->match_idx = 0;
    st->match_kind = 1;
    st->match_target = ratio;
    st->match_rl = 0;
    st->match_rl_used = false;
    snprintf(st->match_label, sizeof st->match_label, "R1/R2 目标 = %.6g", ratio);
    tv_voltage_apply_match(st);
    char msg[160];
    snprintf(msg, sizeof msg, "R1/R2 匹配到 %d 组标准电阻（第 1 组），点「下一组」查看其余。",
             st->match_count);
    tv_vol_ok(st, msg);
    return true;
}

/* Vout/Vin 比例 → 标准电阻组合（对应 ResSerie.match_vol）。 */
static bool tv_voltage_match_vol(tv_vol_state *st, bool from_vout) {
    double rl = 0, vin = 0, vout = 0, ratio = 0;
    if (!tv_parse_elec(st->rl, &rl)) {
        tv_vol_fail(st, "RL 输入不符合规范（示例：100k）");
        return false;
    }
    if (!tv_parse_elec(st->vin, &vin)) {
        tv_vol_fail(st, "Vin 输入不符合规范（示例：3.3V）");
        return false;
    }
    if (from_vout) {
        if (!tv_parse_elec(st->vout, &vout)) {
            tv_vol_fail(st, "Vout 输入不符合规范（示例：1.65V）");
            return false;
        }
        if (vout >= vin) {
            tv_vol_fail(st, "Vout 必须小于 Vin");
            return false;
        }
        ratio = vin != 0 ? vout / vin : 0;
    } else {
        if (!tv_parse_elec(st->voutvin, &ratio)) {
            tv_vol_fail(st, "Vout/Vin 输入不符合规范（示例：0.5）");
            return false;
        }
        if (ratio >= 1.0) {
            tv_vol_fail(st, "Vout/Vin 必须小于 1");
            return false;
        }
    }
    if (ratio <= 0) { tv_vol_fail(st, "分压比必须大于 0"); return false; }
    bool has_rl = st->rl_used && rl > 0;
    st->match_count = 0;
    st->match_idx = 0;
    for (int i = 0; i < 192; i++) {
        double r1 = (double)tv_vol_serie[i] * 100.0;
        double rf = (r1 * ratio) / (1.0 - ratio);
        if (has_rl) {
            if (rl <= rf + 1e-12) continue;
            rf = (rl * rf) / (rl - rf);
        }
        if (rf <= 0 || !isfinite(rf)) continue;
        int rp = 0, e = 0;
        tv_fceil10(rf, &rp, &e);
        if (!tv_serie_has(rp)) continue;
        double r2 = (double)rp * pow(10.0, (double)e);
        double rd = r2;
        if (has_rl) rd = (r2 * rl) / (r2 + rl);
        double rr = rd / (r1 + rd);
        double acc = fabs(ratio - rr);
        tv_match_push(st, r1, r2, acc);
    }
    if (st->match_count <= 0) {
        tv_vol_fail(st, "未能得到分压比匹配结果");
        return false;
    }
    qsort(st->matches, (size_t)st->match_count, sizeof st->matches[0], tv_match_cmp);
    st->match_idx = 0;
    st->match_kind = 2;
    st->match_target = ratio;
    st->match_rl = rl;
    st->match_rl_used = has_rl;
    if (from_vout)
        snprintf(st->match_label, sizeof st->match_label, "Vout = %.6gV（Vout/Vin = %.6f）%s",
                 vout, ratio, has_rl ? "，含负载 RL" : "");
    else
        snprintf(st->match_label, sizeof st->match_label, "Vout/Vin = %.6f%s", ratio,
                 has_rl ? "，含负载 RL" : "");
    tv_voltage_apply_match(st);
    char msg[160];
    snprintf(msg, sizeof msg, "按 %s 匹配到 %d 组标准电阻（第 1 组），点「下一组」或结果行查看其余。",
             from_vout ? "Vout" : "Vout/Vin", st->match_count);
    tv_vol_ok(st, msg);
    return true;
}

static void tv_voltage_init_state(tv_vol_state *st) {
    memset(st, 0, sizeof *st);
    snprintf(st->vin, sizeof st->vin, "3.3V");
    snprintf(st->r1, sizeof st->r1, "10k");
    snprintf(st->r2, sizeof st->r2, "10k");
    snprintf(st->vout, sizeof st->vout, "1.65V");
    snprintf(st->rl, sizeof st->rl, "100k");
    snprintf(st->r1r2, sizeof st->r1r2, "1");
    snprintf(st->voutvin, sizeof st->voutvin, "0.5");
    st->rl_used = false;
    st->inited = true;
    (void)tv_voltage_compute_vout(st);
}

/* ------------------------------------------------------------------------ */
/* 电路画布布局：复刻 tktools/voltage_divider.py 的 300×400 画布坐标          */
/* ------------------------------------------------------------------------ */
/*  PNG 电路图（138×228）放在 (81,40)，各输入框按 Python 的 create_window 坐标
 *  叠加在图上/画布对应位置；整体按 1.3 倍放大以适配桌面。 */
#define TV_VOL_S        1.3f
#define TV_VOL_CANVAS_W (300.0f * TV_VOL_S)
#define TV_VOL_CANVAS_H (400.0f * TV_VOL_S)
#define TV_VOL_IN_W     (60.0f * TV_VOL_S)
#define TV_VOL_IN_H     (22.0f * TV_VOL_S)

/* 叠放在 CUI_STACK 中的绝对定位层：铺满画布的透明盒子，用 padding 偏移内容。 */
static void tv_vol_layer_begin(cui_ctx *ui, float x, float y) {
    cui_box o;
    memset(&o, 0, sizeof o);
    o.width = CUI_FILL;
    o.height = CUI_FILL;
    o.pad_left = x;
    o.pad_top = y;
    o.align = CUI_ALIGN_START;
    cui_box_begin(ui, &o);
}

static int tv_vol_overlay_input(cui_ctx *ui, const char *id, char *buf, size_t cap,
                                const char *placeholder, cui_text_align align,
                                float px, float py) {
    int r;
    tv_vol_layer_begin(ui, px * TV_VOL_S, py * TV_VOL_S);
    r = cui_input(ui, id, buf, cap, .placeholder = placeholder,
                  .width = CUI_PX(TV_VOL_IN_W), .height = TV_VOL_IN_H,
                  .size = CUI_SIZE_SM, .pad_x = 4.0f, .radius = 4.0f,
                  .align = align);
    cui_box_end(ui);
    return r;
}

static void tv_vol_overlay_text(cui_ctx *ui, const char *text, float px, float py,
                                float width, cui_font font, float size, cui_color color) {
    tv_vol_layer_begin(ui, px * TV_VOL_S, py * TV_VOL_S);
    if (width > 0.0f)
        cui_text(ui, text, .font = font, .size = size, .color = color, .nowrap = false,
                 .width = CUI_PX(width * TV_VOL_S), .line_height = 1.4f);
    else
        cui_text(ui, text, .font = font, .size = size, .color = color, .nowrap = true);
    cui_box_end(ui);
}

/* 单个候选结果的“实际比例”和相对误差（%）。 */
static void tv_vol_result_metrics(const tv_vol_state *st, const tv_match *m,
                                  double *ratio_out, double *err_pct_out) {
    double actual = 0.0;
    if (st->match_kind == 1) {
        actual = m->r2 > 0.0 ? m->r1 / m->r2 : 0.0;
    } else {
        double rd = m->r2;
        if (st->match_rl_used && st->match_rl > 0.0)
            rd = (m->r2 * st->match_rl) / (m->r2 + st->match_rl);
        actual = (m->r1 + rd) > 0.0 ? rd / (m->r1 + rd) : 0.0;
    }
    if (ratio_out) *ratio_out = actual;
    double target = st->match_target;
    if (err_pct_out)
        *err_pct_out = (target != 0.0) ? fabs(actual - target) / fabs(target) * 100.0 : 0.0;
}

enum {
    TV_VOL_F_VIN = 0,
    TV_VOL_F_R1,
    TV_VOL_F_R2,
    TV_VOL_F_RL,
    TV_VOL_F_VOUT,
    TV_VOL_F_RATIO,
    TV_VOL_F_VOUTVIN,
    TV_VOL_F_COUNT
};
static const char *const k_vol_field_ids[TV_VOL_F_COUNT] = {
    "tv.vol.vin", "tv.vol.r1", "tv.vol.r2", "tv.vol.rl",
    "tv.vol.vout", "tv.vol.r1r2", "tv.vol.voutvin"
};

static bool tv_vol_rect_has(cui_rect r, float x, float y) {
    return x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

void tv_voltage_draw(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    tv_vol_state *st = &p->vol;
    if (!st->inited) tv_voltage_init_state(st);

    tv_draw_tool_header(ui, p, TV_TOOL_VOLT);

    int act_vout = 0, act_r1r2 = 0, act_vout_match = 0, act_ratio_match = 0, act_next = 0;
    int r_vin = 0, r_r1 = 0, r_r2 = 0, r_vout = 0, r_rl = 0, r_ratio = 0, r_voutvin = 0;
    bool rl_toggled = false;
    int apply_row = -1;

    cui_scroll(ui, .id = "tv.vol.scroll", .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT,
                   .pad_left = 16, .pad_right = 16, .pad_top = 12, .pad_bottom = 16, .gap = 12) {
            cui_text(ui, "按 tktools 电路图布局叠加输入框：修改输入后按 Enter 或移开焦点即计算；左侧电路图输入，右侧列出标准电阻匹配结果与误差。",
                     .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY);

            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 14, .gap = 12) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 24,
                        .align = CUI_ALIGN_START, .wrap = true) {
                    /* ---- 左侧：300×400 画布（放大 1.3 倍），背景 PNG 与输入框按原坐标叠加 ---- */
                    cui_box(ui, .dir = CUI_STACK, .width = CUI_PX(TV_VOL_CANVAS_W),
                            .height = CUI_PX(TV_VOL_CANVAS_H), .radius = 10.0f,
                            .bg = CUI_COLOR_SURFACE_MUTED, .border = 1.0f,
                            .border_color = CUI_COLOR_BORDER, .clip = true) {
                        /* 电路图 PNG：原图 138×228，放在 (81,40) */
                        tv_vol_layer_begin(ui, 81.0f * TV_VOL_S, 40.0f * TV_VOL_S);
                        if (p->voltage_bg) {
                            cui_image(ui, p->voltage_bg,
                                      .width = CUI_PX(138.0f * TV_VOL_S),
                                      .height = CUI_PX(228.0f * TV_VOL_S));
                        }
                        cui_box_end(ui);

                        /* Vin：原脚本 create_window(96, 28, anchor=CENTER) 且 justify=CENTER，
                         * 内容居中显示与输入 */
                        r_vin = tv_vol_overlay_input(ui, "tv.vol.vin", st->vin, sizeof st->vin,
                                                     "Vin", CUI_TEXT_CENTER, 66.0f, 17.0f);
                        st->field_rect[TV_VOL_F_VIN] = cui_last_rect(ui);
                        /* R1 / R2：create_window(108, 110/193, anchor=NW) */
                        r_r1 = tv_vol_overlay_input(ui, "tv.vol.r1", st->r1, sizeof st->r1,
                                                    "R1", CUI_TEXT_START, 108.0f, 110.0f);
                        st->field_rect[TV_VOL_F_R1] = cui_last_rect(ui);
                        r_r2 = tv_vol_overlay_input(ui, "tv.vol.r2", st->r2, sizeof st->r2,
                                                    "R2", CUI_TEXT_START, 108.0f, 193.0f);
                        st->field_rect[TV_VOL_F_R2] = cui_last_rect(ui);
                        /* Vout / RL：create_window(200, 110/193, anchor=NW) */
                        r_vout = tv_vol_overlay_input(ui, "tv.vol.vout", st->vout, sizeof st->vout,
                                                      "Vout", CUI_TEXT_START, 200.0f, 110.0f);
                        st->field_rect[TV_VOL_F_VOUT] = cui_last_rect(ui);
                        r_rl = tv_vol_overlay_input(ui, "tv.vol.rl", st->rl, sizeof st->rl,
                                                    "RL", CUI_TEXT_START, 200.0f, 193.0f);
                        st->field_rect[TV_VOL_F_RL] = cui_last_rect(ui);
                        /* 启用负载电阻复选框：create_window(180, 235, anchor=NW) */
                        tv_vol_layer_begin(ui, 180.0f * TV_VOL_S, 235.0f * TV_VOL_S);
                        bool rl = st->rl_used;
                        if (cui_checkbox(ui, "启用负载电阻(RL)", &rl)) {
                            if (rl != st->rl_used) {
                                st->rl_used = rl;
                                rl_toggled = true;
                            }
                        }
                        cui_box_end(ui);
                        /* 说明文字：(12, 270)，折行宽度 276 */
                        tv_vol_overlay_text(ui,
                            "根据输入的R1、R2、输入电压(Vin)可计算出输出电压(Vout)，也可根据输入的R1/R2的值或者输入电压(Vin)/输出电压(Vout)的值计算R1和R2的值：",
                            12.0f, 270.0f, 276.0f, CUI_FONT_BODY, 11.0f,
                            CUI_COLOR_TEXT_SECONDARY);
                        /* R1/R2：标签 (30,340) 左对齐，输入框 (70,330) */
                        tv_vol_layer_begin(ui, 30.0f * TV_VOL_S, (340.0f - 8.0f) * TV_VOL_S);
                        cui_text(ui, "R1/R2:", .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY,
                                 .nowrap = true);
                        cui_box_end(ui);
                        r_ratio = tv_vol_overlay_input(ui, "tv.vol.r1r2", st->r1r2,
                                                       sizeof st->r1r2, "R1/R2", CUI_TEXT_START,
                                                       70.0f, 330.0f);
                        st->field_rect[TV_VOL_F_RATIO] = cui_last_rect(ui);
                        /* Vout/Vin：标签 (155,340) 左对齐，输入框 (210,330) */
                        tv_vol_layer_begin(ui, 155.0f * TV_VOL_S, (340.0f - 8.0f) * TV_VOL_S);
                        cui_text(ui, "Vout/Vin:", .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY,
                                 .nowrap = true);
                        cui_box_end(ui);
                        r_voutvin = tv_vol_overlay_input(ui, "tv.vol.voutvin", st->voutvin,
                                                         sizeof st->voutvin, "Vout/Vin",
                                                         CUI_TEXT_START, 210.0f, 330.0f);
                        st->field_rect[TV_VOL_F_VOUTVIN] = cui_last_rect(ui);
                        /* 功率：标签 (13,365) 左对齐，数值 (171,365) */
                        tv_vol_layer_begin(ui, 13.0f * TV_VOL_S, (365.0f - 8.0f) * TV_VOL_S);
                        cui_text(ui, "该回路消耗的功率为：Ptot =", .size = 12.0f,
                                 .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                        cui_box_end(ui);
                        tv_vol_layer_begin(ui, 171.0f * TV_VOL_S, (365.0f - 8.0f) * TV_VOL_S);
                        cui_text(ui, st->power[0] ? st->power : "--", .font = CUI_FONT_MONO,
                                 .size = 12.5f, .color = CUI_COLOR_FOREGROUND, .nowrap = true);
                        cui_box_end(ui);
                    }

                    /* ---- 右侧：计算结果列表，与电路图等高，超出滚动 ---- */
                    cui_box(ui, .width = CUI_GROW(1), .min_width = 320.0f,
                            .height = CUI_PX(TV_VOL_CANVAS_H), .radius = 10.0f,
                            .border = 1.0f, .border_color = CUI_COLOR_BORDER,
                            .bg = CUI_COLOR_SURFACE_MUTED, .pad = 12.0f, .gap = 8.0f) {
                        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 8.0f) {
                            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                                    .align = CUI_ALIGN_CENTER) {
                                cui_text(ui, "计算结果", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                                         .color = CUI_COLOR_FOREGROUND, .nowrap = true);
                                if (st->match_count > 0) {
                                    char cnt[48];
                                    snprintf(cnt, sizeof cnt, "共 %d 组", st->match_count);
                                    cui_badge(ui, cnt, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                                }
                                cui_spacer(ui);
                                if (cui_button(ui, "下一组", .size = CUI_SIZE_SM,
                                               .variant = CUI_BUTTON_OUTLINE,
                                               .disabled = st->match_count <= 1)) {
                                    act_next = 1;
                                }
                            }
                            if (st->match_label[0]) {
                                cui_text(ui, st->match_label, .size = 12.0f,
                                         .color = CUI_COLOR_ACCENT, .nowrap = true);
                            }
                            if (st->msg[0]) {
                                cui_text(ui, st->msg, .size = 12.0f,
                                         .color = st->msg_err ? CUI_COLOR_DANGER
                                                              : CUI_COLOR_TEXT_SECONDARY,
                                         .nowrap = false);
                            }
                            if (st->match_count <= 0) {
                                cui_box(ui, .width = CUI_FILL, .height = CUI_GROW(1),
                                        .gap = 8.0f) {
                                    cui_text(ui, "尚无标准电阻匹配结果", .font = CUI_FONT_MEDIUM,
                                             .size = 13.0f, .color = CUI_COLOR_TEXT_SECONDARY);
                                    cui_text(ui,
                                             "在左侧输入框中修改数值后按 Enter 或移开焦点即可计算：\n"
                                             "· Vin / R1 / R2 / RL / 负载复选框 → 计算 Vout、比例与功率；\n"
                                             "· R1/R2 → 按比例匹配标准电阻组合；\n"
                                             "· Vout 或 Vout/Vin → 按输出电压比例匹配标准电阻组合。",
                                             .size = 12.0f, .color = CUI_COLOR_TEXT_MUTED,
                                             .nowrap = false, .width = CUI_FILL);
                                }
                            } else {
                                cui_table_column cols[5] = {
                                    { "序号",     CUI_PX(52.0f),  CUI_TEXT_RIGHT, false },
                                    { "R1",       CUI_PX(112.0f), CUI_TEXT_RIGHT, false },
                                    { "R2",       CUI_PX(112.0f), CUI_TEXT_RIGHT, false },
                                    { "实际比例", CUI_PX(112.0f), CUI_TEXT_RIGHT, false },
                                    { "误差（相对目标）", CUI_FILL, CUI_TEXT_RIGHT, false },
                                };
                                /* 结果表高度填满右侧剩余空间，超过自动在表内滚动 */
                                cui_table(ui, "tv.vol.results", cols, 5, .height = CUI_FILL,
                                          .striped = true, .compact = true, .selectable = true) {
                                    for (int i = 0; i < st->match_count; i++) {
                                        const tv_match *m = &st->matches[i];
                                        if (cui_table_row(ui, i == st->match_idx)) apply_row = i;
                                        double actual = 0.0, err_pct = 0.0;
                                        tv_vol_result_metrics(st, m, &actual, &err_pct);
                                        char idx[16], r1s[24], r2s[24], ratio_s[32], err_s[32];
                                        snprintf(idx, sizeof idx, "%d", i + 1);
                                        tv_format_size(m->r1, "Ω", r1s, sizeof r1s);
                                        tv_format_size(m->r2, "Ω", r2s, sizeof r2s);
                                        snprintf(ratio_s, sizeof ratio_s, "%.6f", actual);
                                        if (err_pct >= 0.001)
                                            snprintf(err_s, sizeof err_s, "%.4f%%", err_pct);
                                        else
                                            snprintf(err_s, sizeof err_s, "%.3e%%", err_pct);
                                        cui_table_cell_text(ui, idx);
                                        cui_table_cell_text(ui, r1s);
                                        cui_table_cell_text(ui, r2s);
                                        cui_table_cell_text(ui, ratio_s);
                                        cui_table_cell_text(ui, err_s);
                                    }
                                }
                                cui_text(ui, "点击行应用该组电阻；误差 = |实际比例 − 目标比例| / 目标比例 × 100%。",
                                         .size = 11.0f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
                            }
                        }
                    }
                }
            }
        }
    }

    /* 提交语义（对应 tktools 输入框回车 / 离开输入框时计算）：
     *  · CHANGED 只记 dirty，不立刻计算；
     *  · Enter（SUBMITTED）总是触发；
     *  · 焦点离开该输入框（BLURRED、焦点切到其他控件，或点击落在该输入框之外）时，
     *    仅当该字段有未提交改动才触发，避免 Enter 后点击结果行时重复计算。 */
    int flags_arr[TV_VOL_F_COUNT] = { r_vin, r_r1, r_r2, r_rl, r_vout, r_ratio, r_voutvin };
    cui_id focused_now = cui_focused_id(ui);
    cui_vec2 mpos = cui_mouse_pos(ui);
    bool left_press = cui_mouse_clicked(ui, CUI_MOUSE_LEFT);
    bool commit[TV_VOL_F_COUNT];
    for (int i = 0; i < TV_VOL_F_COUNT; i++) {
        unsigned bit = 1u << i;
        int f = flags_arr[i];
        if (f & CUI_CHANGED) st->dirty |= bit;
        bool enter = (f & CUI_SUBMITTED) != 0;
        bool blur = (f & CUI_BLURRED) != 0;
        bool lost = focused_now != cui_make_id(ui, k_vol_field_ids[i]);
        bool outside = left_press && !tv_vol_rect_has(st->field_rect[i], mpos.x, mpos.y);
        bool trigger = enter || ((blur || lost || outside) && (st->dirty & bit));
        if (trigger) st->dirty &= ~bit;
        commit[i] = trigger;
    }

    if (rl_toggled) act_vout = 1;
    if (commit[TV_VOL_F_VIN] || commit[TV_VOL_F_R1] || commit[TV_VOL_F_R2] ||
        commit[TV_VOL_F_RL])
        act_vout = 1;
    if (commit[TV_VOL_F_VOUT]) act_vout_match = 1;
    if (commit[TV_VOL_F_RATIO]) act_r1r2 = 1;
    if (commit[TV_VOL_F_VOUTVIN]) act_ratio_match = 1;

    bool recalculated = false;
    if (act_vout) {
        st->match_count = 0;
        st->match_idx = 0;
        st->match_kind = 0;
        st->match_label[0] = 0;
        if (tv_voltage_compute_vout(st)) tv_vol_ok(st, "已计算 Vout、比例与功率。");
        recalculated = true;
    }
    if (act_r1r2) {
        (void)tv_voltage_match_res(st);
        recalculated = true;
    }
    if (act_vout_match) {
        (void)tv_voltage_match_vol(st, true);
        recalculated = true;
    }
    if (act_ratio_match) {
        (void)tv_voltage_match_vol(st, false);
        recalculated = true;
    }
    if (act_next && st->match_count > 1) {
        st->match_idx = (st->match_idx + 1) % st->match_count;
        tv_voltage_apply_match(st);
        char msg[160];
        snprintf(msg, sizeof msg, "第 %d / %d 组匹配结果。", st->match_idx + 1, st->match_count);
        tv_vol_ok(st, msg);
    }
    if (!recalculated && apply_row >= 0 && apply_row < st->match_count &&
        apply_row != st->match_idx) {
        st->match_idx = apply_row;
        tv_voltage_apply_match(st);
        char msg[160];
        snprintf(msg, sizeof msg, "已选用第 %d / %d 组标准电阻。", st->match_idx + 1, st->match_count);
        tv_vol_ok(st, msg);
    }
}
