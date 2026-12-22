/* ============================================================================
 *  tv_ref.c —— 参考表类工具：ASCII表 / 标准电容表 / 标准电阻表
 * ----------------------------------------------------------------------------
 *  数据来自 tv_tables.c（由 tktools 的 ascii_tab.py / cond_std.py /
 *  res_serie.py 生成）。
 *  · ASCII表：0..255 全表，列出十进制/OCT/HEX/BIN/字符/HTML代码/转义或实体/描述，
 *    顶部可按字符/缩写/描述过滤。
 *  · 标准电容表：标准电容值表（pF/nF/μF 共 11 列）+ 常见电容耐压表（按类型）。
 *  · 标准电阻表：复刻 res_serie.py 的 6 列合并单元格对照表（E6..E192 共 192 行，
 *    同值跨行合并），表头固定、表体滚动，自绘 canvas。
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

#define TV_RES_ROW_H 22.0f

/* 自绘合并单元格表格：6 列（E6..E192）共享 192 行，相同基值的单元格纵向合并，
 * 与 tktools/res_serie.py 的 HTML <table rowspan> 结构一致。 */
static void tv_res_paint(cui_ctx *ui, cui_rect r, void *user) {
    (void)user;
    if (!ui || r.w <= 1.0f || r.h <= 1.0f) return;
    cui_color fg = cui_color_of(ui, CUI_COLOR_FOREGROUND);
    cui_color border = cui_alpha(cui_color_of(ui, CUI_COLOR_BORDER), 0.85f);
    cui_color stripe = cui_alpha(cui_color_of(ui, CUI_COLOR_FOREGROUND), 0.028f);
    float col_w = r.w / (float)TV_RES_COLS;

    for (int row = 0; row < TV_RES_ROWS; row++) {
        if (row & 1) {
            cui_rect sr = { r.x, r.y + (float)row * TV_RES_ROW_H, r.w, TV_RES_ROW_H };
            cui_draw_rect(ui, sr, CUI_CORNERS(0), stripe);
        }
    }
    for (int i = 0; i < TV_RES_CELL_COUNT; i++) {
        const tv_res_cell *c = &tv_res_cells[i];
        cui_rect cell = {
            r.x + col_w * (float)c->col,
            r.y + (float)c->row * TV_RES_ROW_H,
            col_w,
            (float)c->span * TV_RES_ROW_H
        };
        cui_draw_rect_border(ui, cell, CUI_CORNERS(0), (cui_color){ 0 }, border, 1.0f);
        cui_text_metrics m = cui_measure_text(ui, CUI_FONT_BODY, 12.5f, c->value, -1);
        cui_draw_text(ui, CUI_FONT_BODY, 12.5f,
                      (cui_vec2){ cell.x + (cell.w - m.width) * 0.5f,
                                  cell.y + (cell.h - m.height) * 0.5f },
                      fg, c->value, -1);
    }
}

void tv_draw_res(cui_ctx *ui, tv_page *p) {
    (void)p;
    if (!ui) return;
    tv_draw_tool_header(ui, p, TV_TOOL_RES);

    static const char *const k_heads[TV_RES_COLS] = {
        "E6 (±20%)", "E12 (±10%)", "E24 (±5%)",
        "E48 (±2%)", "E96 (±1%)", "E192 (±0.5%)"
    };

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT,
                .pad_left = 16, .pad_right = 16, .pad_top = 6, .pad_bottom = 8) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 2) {
                cui_text(ui, "E 系列标准电阻值对照表（单位 Ω，基准值 ×10ⁿ）",
                         .font = CUI_FONT_MEDIUM, .size = 14.0f, .color = CUI_COLOR_FOREGROUND);
                cui_text(ui, "公式：Val = d × 10^(i/N)，i = 0..N-1；六列自上而下对照，相同基准值合并为同一单元格。",
                         .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY);
            }
        }
        /* 表头固定在顶部，不随 192 行数据滚动 */
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT,
                .pad_left = 16, .pad_right = 16) {
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID,
                    .columns = TV_RES_COLS, .gap = 0.0f) {
                for (int c = 0; c < TV_RES_COLS; c++) {
                    cui_box(ui, .width = CUI_FILL, .height = CUI_PX(34.0f),
                            .bg = CUI_COLOR_SURFACE_MUTED,
                            .border = 1.0f, .border_color = CUI_COLOR_BORDER) {
                        cui_row(ui, .width = CUI_FILL, .height = CUI_FILL,
                                .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                            cui_text(ui, k_heads[c], .font = CUI_FONT_MEDIUM, .size = 12.5f,
                                     .color = CUI_COLOR_FOREGROUND, .nowrap = true);
                        }
                    }
                }
            }
        }
        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL,
                .pad_left = 16, .pad_right = 16, .pad_top = 4, .pad_bottom = 12) {
            cui_scroll(ui, .id = "tv.res.scroll", .width = CUI_FILL, .height = CUI_FILL) {
                cui_canvas(ui, "tv.res.table", CUI_FILL,
                           CUI_PX(TV_RES_ROWS * TV_RES_ROW_H), tv_res_paint, NULL, 0);
            }
        }
    }
}
