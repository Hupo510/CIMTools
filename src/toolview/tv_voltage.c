/* ============================================================================
 *  tv_voltage.c —— 电阻分压计算器（对应 tktools/voltage_divider.py）
 * ----------------------------------------------------------------------------
 *  · 正向计算：输入 Vin、R1、R2（可选负载 RL，勾选“启用负载电阻”时与 R2 并联），
 *    计算 Vout、R1/R2、Vout/Vin 与回路功率 Ptot。
 *  · 反向匹配：给定 R1/R2 比例或 Vout/Vin 比例，从 E192 标准电阻表（tv_e192）
 *    匹配最接近的标准电阻组合，并可从“下一组”循环查看其余候选。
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
        if (tv_e192[i] == v) return true;
        if (tv_e192[i] > v) return false;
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
        int r2 = tv_e192[i];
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
        double r1 = (double)tv_e192[i] * 100.0;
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
    tv_voltage_apply_match(st);
    char msg[160];
    snprintf(msg, sizeof msg, "按 %s 匹配到 %d 组标准电阻（第 1 组），点「下一组」查看其余。",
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

static void tv_vol_label(cui_ctx *ui, const char *text) {
    cui_text(ui, text, .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY,
             .width = CUI_PX(112.0f), .nowrap = true, .line_height = 1.3f);
}

void tv_voltage_draw(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    tv_vol_state *st = &p->vol;
    if (!st->inited) tv_voltage_init_state(st);

    tv_draw_tool_header(ui, p, TV_TOOL_VOLT);

    int act_vout = 0, act_r1r2 = 0, act_vout_match = 0, act_ratio_match = 0, act_next = 0;
    int r_vin = 0, r_r1 = 0, r_r2 = 0, r_vout = 0, r_rl = 0, r_ratio = 0, r_voutvin = 0;
    bool changed_r1 = false, changed_r2 = false, changed_rl = false, changed_rl_used = false;

    cui_scroll(ui, .id = "tv.vol.scroll", .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT,
                   .pad_left = 16, .pad_right = 16, .pad_top = 12, .pad_bottom = 16, .gap = 12) {
            cui_text(ui, "根据输入的 R1、R2、输入电压 (Vin) 可计算输出电压 (Vout)；也可按 R1/R2 或 Vout/Vin 比例反推标准电阻组合。",
                     .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY);

            /* ---- 输入与计算结果 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 10) {
                cui_text(ui, "输入参数", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                         .color = CUI_COLOR_FOREGROUND);
                cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID, .columns = 2,
                        .min_column_width = 300.0f, .gap = 10.0f, .align = CUI_ALIGN_STRETCH) {
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_vol_label(ui, "输入电压 Vin");
                        r_vin = cui_input(ui, "tv.vol.vin", st->vin, sizeof st->vin,
                                          .placeholder = "例如：3.3V", .width = CUI_GROW(1));
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_vol_label(ui, "上拉电阻 R1");
                        r_r1 = cui_input(ui, "tv.vol.r1", st->r1, sizeof st->r1,
                                         .placeholder = "例如：10k", .width = CUI_GROW(1));
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_vol_label(ui, "下拉电阻 R2");
                        r_r2 = cui_input(ui, "tv.vol.r2", st->r2, sizeof st->r2,
                                         .placeholder = "例如：10k", .width = CUI_GROW(1));
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_vol_label(ui, "输出电压 Vout");
                        r_vout = cui_input(ui, "tv.vol.vout", st->vout, sizeof st->vout,
                                           .placeholder = "例如：1.65V", .width = CUI_GROW(1));
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_vol_label(ui, "负载电阻 RL");
                        r_rl = cui_input(ui, "tv.vol.rl", st->rl, sizeof st->rl,
                                         .placeholder = "例如：100k", .width = CUI_GROW(1));
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        bool rl = st->rl_used;
                        if (cui_checkbox(ui, "启用负载电阻 (RL)", &rl)) {
                            st->rl_used = rl;
                            changed_rl_used = true;
                        }
                    }
                }
                changed_r1 = (r_r1 & CUI_CHANGED) != 0;
                changed_r2 = (r_r2 & CUI_CHANGED) != 0;
                changed_rl = (r_rl & CUI_CHANGED) != 0;
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    if (cui_button(ui, "计算输出电压", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_PRIMARY, .icon = CUI_ICON_PLAY)) {
                        act_vout = 1;
                    }
                    if (cui_button(ui, "按 R1/R2 匹配", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .icon = CUI_ICON_REFRESH_CW)) {
                        act_r1r2 = 1;
                    }
                    if (cui_button(ui, "按 Vout 匹配", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .icon = CUI_ICON_REFRESH_CW)) {
                        act_vout_match = 1;
                    }
                    if (cui_button(ui, "按 Vout/Vin 匹配", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .icon = CUI_ICON_REFRESH_CW)) {
                        act_ratio_match = 1;
                    }
                    if (cui_button(ui, "下一组", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .disabled = st->match_count <= 1)) {
                        act_next = 1;
                    }
                }
            }

            /* ---- 比例与功率 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 10) {
                cui_text(ui, "比例与功率", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                         .color = CUI_COLOR_FOREGROUND);
                cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID, .columns = 2,
                        .min_column_width = 300.0f, .gap = 10.0f, .align = CUI_ALIGN_STRETCH) {
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_vol_label(ui, "R1 / R2");
                        r_ratio = cui_input(ui, "tv.vol.r1r2", st->r1r2, sizeof st->r1r2,
                                            .placeholder = "例如：1", .width = CUI_GROW(1));
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_vol_label(ui, "Vout / Vin");
                        r_voutvin = cui_input(ui, "tv.vol.voutvin", st->voutvin, sizeof st->voutvin,
                                              .placeholder = "例如：0.5", .width = CUI_GROW(1));
                    }
                }
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "该回路消耗的功率：Ptot =", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    cui_text(ui, st->power[0] ? st->power : "--", .font = CUI_FONT_MONO,
                             .size = 13.0f, .color = CUI_COLOR_FOREGROUND, .nowrap = true);
                    if (st->match_count > 1) {
                        char mcnt[64];
                        snprintf(mcnt, sizeof mcnt, "匹配结果：第 %d / %d 组", st->match_idx + 1,
                                 st->match_count);
                        cui_spacer(ui);
                        cui_text(ui, mcnt, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY,
                                 .nowrap = true);
                    }
                }
                if (st->msg[0]) {
                    cui_text(ui, st->msg, .size = 12.0f,
                             .color = st->msg_err ? CUI_COLOR_DANGER : CUI_COLOR_TEXT_SECONDARY,
                             .nowrap = true);
                }
                cui_text(ui, "提示：各输入框按 Enter 也会按对应模式计算；数值支持 p/n/u/m/k/M/G 前缀与 V、Ω 单位。",
                         .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
            }
        }
    }

    /* Enter 提交触发对应计算（与原 Python 脚本的输入框回车行为一致） */
    if ((r_vin & CUI_SUBMITTED) || (r_r1 & CUI_SUBMITTED) || (r_r2 & CUI_SUBMITTED) ||
        (r_rl & CUI_SUBMITTED))
        act_vout = 1;
    if (r_vout & CUI_SUBMITTED) act_vout_match = 1;
    if (r_ratio & CUI_SUBMITTED) act_r1r2 = 1;
    if (r_voutvin & CUI_SUBMITTED) act_ratio_match = 1;

    if (changed_r1 || changed_r2 || changed_rl || changed_rl_used) {
        /* 仅在当前输入都合法时静默联动更新，避免打字过程中反复弹错 */
        tv_vol_state probe = *st;
        probe.msg[0] = 0;
        probe.msg_err = false;
        if (tv_voltage_compute_vout(&probe)) {
            /* 应用更新但保留提示 */
            snprintf(st->vout, sizeof st->vout, "%s", probe.vout);
            snprintf(st->r1r2, sizeof st->r1r2, "%s", probe.r1r2);
            snprintf(st->voutvin, sizeof st->voutvin, "%s", probe.voutvin);
            snprintf(st->power, sizeof st->power, "%s", probe.power);
        }
    }
    if (act_vout) {
        st->match_count = 0;
        st->match_idx = 0;
        st->match_kind = 0;
        if (tv_voltage_compute_vout(st)) tv_vol_ok(st, "已计算 Vout、比例与功率。");
    }
    if (act_r1r2) {
        (void)tv_voltage_match_res(st);
    }
    if (act_vout_match) {
        (void)tv_voltage_match_vol(st, true);
    }
    if (act_ratio_match) {
        (void)tv_voltage_match_vol(st, false);
    }
    if (act_next && st->match_count > 1) {
        st->match_idx = (st->match_idx + 1) % st->match_count;
        tv_voltage_apply_match(st);
        char msg[160];
        snprintf(msg, sizeof msg, "第 %d / %d 组匹配结果。", st->match_idx + 1, st->match_count);
        tv_vol_ok(st, msg);
    }
}
