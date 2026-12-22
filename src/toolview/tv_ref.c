/* ============================================================================
 *  tv_ref.c —— 参考表类工具：ASCII表 / 标准电容表 / 标准电阻表
 * ----------------------------------------------------------------------------
 *  数据来自 tv_tables.c（由 tktools 的 ascii_tab.py / cond_std.py /
 *  res_serie.py 生成）。
 *  · ASCII表：0..255 全表，列出十进制/OCT/HEX/BIN/字符/HTML代码/转义或实体/描述，
 *    顶部可按字符/缩写/描述过滤。
 *  · 标准电容表：标准电容值表（pF/nF/μF 共 11 列）+ 常见电容耐压表（按类型）。
 *  · 标准电阻表：E6/E12/E24/E48/E96/E192 六个系列页签，网格展示全部基准值。
 * ==========================================================================*/
#include "toolview_internal.h"

#include <stdio.h>
#include <string.h>

/* UTF-8 字节串的 ASCII 不区分大小写子串匹配（中文按原字节比较即可）。 */
static bool tv_contains_ci(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return true;
    if (!hay) return false;
    for (const char *h = hay; *h; h++) {
        const char *a = h, *b = needle;
        while (*a && *b) {
            unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
            if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
            if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
            if (ca != cb) break;
            a++;
            b++;
        }
        if (!*b) return true;
    }
    return false;
}

/* ------------------------------------------------------------------------ */
/* ASCII表                                                                   */
/* ------------------------------------------------------------------------ */

static bool tv_ascii_match(int code, const char *filter) {
    if (!filter || !filter[0]) return true;
    const tv_ascii_row *r = &tv_ascii_rows[code];
    if (tv_contains_ci(r->ch, filter) || tv_contains_ci(r->desc, filter) ||
        tv_contains_ci(r->html, filter) || tv_contains_ci(r->esc, filter)) return true;
    char tmp[16];
    snprintf(tmp, sizeof tmp, "%d", code);
    if (tv_contains_ci(tmp, filter)) return true;
    snprintf(tmp, sizeof tmp, "%02X", code);
    if (tv_contains_ci(tmp, filter)) return true;
    return false;
}

void tv_draw_ascii(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    tv_draw_tool_header(ui, p, TV_TOOL_ASCII);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT,
                .pad_left = 16, .pad_right = 16, .pad_top = 8, .pad_bottom = 8) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_text(ui, "筛选", .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                cui_input(ui, "tv.ascii.filter", p->ascii_filter, sizeof p->ascii_filter,
                          .placeholder = "按字符/缩写/描述过滤，例如 空格、LF、0x41",
                          .clearable = true, .width = CUI_GROW(1));
                int shown = 0;
                for (int i = 0; i < TV_ASCII_COUNT; i++) if (tv_ascii_match(i, p->ascii_filter)) shown++;
                char cnt[48];
                snprintf(cnt, sizeof cnt, "%d / %d", shown, TV_ASCII_COUNT);
                cui_badge(ui, cnt, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            }
        }
        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL,
                .pad_left = 16, .pad_right = 16, .pad_bottom = 12) {
            const cui_table_column cols[8] = {
                { "十进制", CUI_PX(60),  CUI_TEXT_RIGHT,  false },
                { "OCT",    CUI_PX(56),  CUI_TEXT_RIGHT,  false },
                { "HEX",    CUI_PX(52),  CUI_TEXT_RIGHT,  false },
                { "二进制", CUI_PX(92),  CUI_TEXT_LEFT,   false },
                { "字符",   CUI_PX(62),  CUI_TEXT_CENTER, false },
                { "HTML 代码", CUI_PX(92), CUI_TEXT_LEFT,  false },
                { "转义/名称", CUI_PX(96), CUI_TEXT_LEFT,  false },
                { "描述",   CUI_FILL,     CUI_TEXT_LEFT,   false },
            };
            cui_table(ui, "tv.ascii.table", cols, 8, .height = CUI_FILL,
                      .striped = true, .compact = true) {
                for (int i = 0; i < TV_ASCII_COUNT; i++) {
                    if (!tv_ascii_match(i, p->ascii_filter)) continue;
                    const tv_ascii_row *r = &tv_ascii_rows[i];
                    char dec[8], oct[8], hex[8], bin[12];
                    snprintf(dec, sizeof dec, "%d", i);
                    snprintf(oct, sizeof oct, "%03o", i);
                    snprintf(hex, sizeof hex, "%02X", i);
                    for (int b = 7; b >= 0; b--) bin[7 - b] = (char)('0' + ((i >> b) & 1));
                    bin[8] = 0;
                    cui_table_row(ui, false);
                    cui_table_cell_text(ui, dec);
                    cui_table_cell_text(ui, oct);
                    cui_table_cell_text(ui, hex);
                    cui_table_cell_text(ui, bin);
                    cui_table_cell_text(ui, r->ch);
                    cui_table_cell_text(ui, r->html);
                    cui_table_cell_text(ui, r->esc);
                    cui_table_cell_text(ui, r->desc);
                }
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 标准电容表                                                                */
/* ------------------------------------------------------------------------ */

void tv_draw_cap(cui_ctx *ui, tv_page *p) {
    (void)p;
    if (!ui) return;
    tv_draw_tool_header(ui, p, TV_TOOL_CAP);
    cui_scroll(ui, .id = "tv.cap.scroll", .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT,
                   .pad_left = 16, .pad_right = 16, .pad_top = 10, .pad_bottom = 16, .gap = 10) {
            cui_text(ui, "标准电容值（pF / nF / μF）",
                     .font = CUI_FONT_MEDIUM, .size = 14.0f, .color = CUI_COLOR_FOREGROUND);
            cui_table_column ccols[TV_CAP_COLS];
            for (int i = 0; i < TV_CAP_COLS; i++) {
                ccols[i].title = tv_cap_head[i];
                ccols[i].width = CUI_FILL;
                ccols[i].align = CUI_TEXT_CENTER;
                ccols[i].sortable = false;
            }
            cui_table(ui, "tv.cap.table", ccols, TV_CAP_COLS, .striped = true, .compact = true) {
                for (int r = 0; r < TV_CAP_ROWS; r++) {
                    cui_table_row(ui, false);
                    for (int c = 0; c < TV_CAP_COLS; c++) {
                        cui_table_cell_text(ui, tv_cap_values[r][c]);
                    }
                }
            }
            cui_text(ui, "常见电容耐压值（V）",
                     .font = CUI_FONT_MEDIUM, .size = 14.0f, .color = CUI_COLOR_FOREGROUND);
            cui_table_column vcols[TV_CAPV_COLS];
            for (int i = 0; i < TV_CAPV_COLS; i++) {
                vcols[i].title = tv_capv_head[i];
                vcols[i].width = CUI_FILL;
                vcols[i].align = CUI_TEXT_CENTER;
                vcols[i].sortable = false;
            }
            cui_table(ui, "tv.cap.volt.table", vcols, TV_CAPV_COLS, .striped = true, .compact = true) {
                for (int r = 0; r < TV_CAPV_ROWS; r++) {
                    cui_table_row(ui, false);
                    for (int c = 0; c < TV_CAPV_COLS; c++) {
                        cui_table_cell_text(ui, tv_capv_values[r][c]);
                    }
                }
            }
            cui_text(ui, "空白表示该容值/耐压档位没有对应产品；数据来自 tktools cond_std.py。",
                     .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 标准电阻表                                                                */
/* ------------------------------------------------------------------------ */

void tv_draw_res(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    if (p->res.tab < 0 || p->res.tab >= TV_E_COUNT) p->res.tab = 0;
    tv_draw_tool_header(ui, p, TV_TOOL_RES);

    static const char *const k_tabs[TV_E_COUNT] = {
        "E6 ±20%", "E12 ±10%", "E24 ±5%", "E48 ±2%", "E96 ±1%", "E192 ±0.5%"
    };
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT,
                .pad_left = 16, .pad_right = 16, .pad_top = 4, .pad_bottom = 8) {
            cui_tabs(ui, "tv.res.tabs", k_tabs, TV_E_COUNT, &p->res.tab,
                     .size = CUI_SIZE_SM, .no_rule = true);
        }
        cui_separator(ui);
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT,
                .pad_left = 16, .pad_right = 16, .pad_top = 8, .pad_bottom = 6) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 2) {
                char title[160];
                snprintf(title, sizeof title, "%s 系列 · 允许偏差 %s · 共 %d 个基准值（×10ⁿ Ω）",
                         tv_e_names[p->res.tab], tv_e_tol[p->res.tab], tv_e_counts[p->res.tab]);
                cui_text(ui, title, .font = CUI_FONT_MEDIUM, .size = 14.0f,
                         .color = CUI_COLOR_FOREGROUND);
                cui_text(ui, "公式：Val = d × 10^(i/N)，d 为 1/10/100/1000…；N = 6/12/24/48/96/192。",
                         .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
            }
        }
        cui_scroll(ui, .id = "tv.res.scroll", .width = CUI_FILL, .height = CUI_FILL) {
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT,
                    .pad_left = 16, .pad_right = 16, .pad_bottom = 16) {
                const int *vals = tv_e_series[p->res.tab];
                int cnt = tv_e_counts[p->res.tab];
                cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID,
                        .columns = 8, .min_column_width = 72.0f, .gap = 8.0f,
                        .align = CUI_ALIGN_STRETCH) {
                    for (int i = 0; i < cnt; i++) {
                        char val[16];
                        snprintf(val, sizeof val, "%d", vals[i]);
                        cui_box(ui, .width = CUI_FILL, .height = CUI_PX(30.0f), .radius = 6.0f,
                                .bg = CUI_COLOR_SURFACE_MUTED) {
                            cui_row(ui, .width = CUI_FILL, .height = CUI_FILL,
                                    .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                                cui_text(ui, val, .font = CUI_FONT_MONO, .size = 13.0f,
                                         .color = CUI_COLOR_FOREGROUND, .tabular = true);
                            }
                        }
                    }
                }
            }
        }
    }
}
