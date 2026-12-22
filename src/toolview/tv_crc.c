/* ============================================================================
 *  tv_crc.c —— CRC 计算器（对应 tktools/crcsum.py）
 * ----------------------------------------------------------------------------
 *  · 15 种常用 CRC 模型 + 自定义（宽度 8/16/32，INIT / POLY / XOROUT、REFIN/REFOUT）
 *  · 输入支持 ASCII 文本、HEX 字节串，或从文件导入二进制数据（原生文件对话框）
 *  · 输出 HEX 与 BIN 结果，可一键复制；算法与原 Python 脚本逐位等价
 *    （不查表、按位反射，宽度/多项式/初值/异或/输入输出翻转均一致）
 * ==========================================================================*/
#include "toolview_internal.h"

#include <cui/cui_app.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* 名称与 tktools/crcsum.py 的 MODEL_NAMES 一致：型号后保留对应多项式公式，
 * 便于在模型下拉中直接对照算法。 */
const tv_crc_model tv_crc_models[TV_CRC_MODELS] = {
    { "自定义", 8, 0x00000000u, 0x00000007u, 0x00000000u, false, false },
    { "CRC-8 x8+x2+x+1", 8, 0x00000000u, 0x00000007u, 0x00000000u, false, false },
    { "CRC-8/ITU x8+x2+x+1", 8, 0x00000000u, 0x00000007u, 0x00000055u, false, false },
    { "CRC-8/ROHC x8+x2+x+1", 8, 0x000000FFu, 0x00000007u, 0x00000000u, true, true },
    { "CRC-8/MAXIM x8+x5+x4+1", 8, 0x00000000u, 0x00000031u, 0x00000000u, true, true },
    { "CRC-16/IBM x16+x15+x2+1", 16, 0x00000000u, 0x00008005u, 0x00000000u, true, true },
    { "CRC-16/MAXIM x16+x15+x2+1", 16, 0x00000000u, 0x00008005u, 0x0000FFFFu, true, true },
    { "CRC-16/USB x16+x15+x2+1", 16, 0x0000FFFFu, 0x00008005u, 0x0000FFFFu, true, true },
    { "CRC-16/MODBUS x16+x15+x2+1", 16, 0x0000FFFFu, 0x00008005u, 0x00000000u, true, true },
    { "CRC-16/CCITT x16+x12+x5+1", 16, 0x00000000u, 0x00001021u, 0x00000000u, true, true },
    { "CRC-16/CCITT-FALSE x16+x12+x5+1", 16, 0x0000FFFFu, 0x00001021u, 0x00000000u, false, false },
    { "CRC-16/X25 x16+x12+x5+1", 16, 0x0000FFFFu, 0x00001021u, 0x0000FFFFu, true, true },
    { "CRC-16/XMODEM x16+x12+x5+1", 16, 0x00000000u, 0x00001021u, 0x00000000u, false, false },
    { "CRC-16/DNP x16+x13+x12+x11+x10+x8+x6+x5+x2+1", 16, 0x00000000u, 0x00003D65u, 0x0000FFFFu, true, true },
    { "CRC-32 x32+x26+x23+x22+x16+x12+x11+x10+x8+x7+x5+x4+x2+x+1", 32, 0xFFFFFFFFu, 0x04C11DB7u, 0xFFFFFFFFu, true, true },
    { "CRC-32/MPEG-2 x32+x26+x23+x22+x16+x12+x11+x10+x8+x7+x5+x4+x2+x+1", 32, 0xFFFFFFFFu, 0x04C11DB7u, 0x00000000u, false, false },
};

void tv_crc_free_file(tv_crc_state *st) {
    if (!st) return;
    free(st->file_data);
    st->file_data = NULL;
    st->file_len = 0;
    st->has_file = false;
    st->file_name[0] = 0;
}

/* 按位翻转低 width 位。 */
static uint32_t tv_crc_reverse(uint32_t v, int width) {
    uint32_t r = 0;
    for (int i = 0; i < width; i++) {
        r = (r << 1) | ((v >> i) & 1u);
    }
    return r;
}

static void tv_crc_format_hex(uint32_t v, int width, char *out, size_t cap) {
    int digits = (width + 3) / 4;
    if (digits < 1) digits = 1;
    if (digits > 8) digits = 8;
    snprintf(out, cap, "%0*X", digits, v);
}

typedef struct tv_crc_ctx {
    int width;
    uint64_t mask, crc, poly;
    bool refin, refout;
    uint32_t xorout;
} tv_crc_ctx;

static void tv_crc_ctx_init(tv_crc_ctx *c, int width, uint32_t init, uint32_t poly,
                            bool refin, bool refout, uint32_t xorout) {
    c->width = width;
    c->mask = width >= 32 ? 0xFFFFFFFFULL : ((1ULL << width) - 1ULL);
    c->crc = (uint64_t)init & c->mask;
    c->poly = (uint64_t)tv_crc_reverse(poly & (uint32_t)c->mask, width) & c->mask;
    c->refin = refin;
    c->refout = refout;
    c->xorout = xorout;
}

static void tv_crc_ctx_feed(tv_crc_ctx *c, unsigned char byte) {
    uint32_t dat = byte;
    if (!c->refin) dat = tv_crc_reverse(dat, 8);
    c->crc ^= dat;
    for (int i = 0; i < 8; i++) {
        if (c->crc & 1ULL) c->crc = (c->crc >> 1) ^ c->poly;
        else c->crc = c->crc >> 1;
        c->crc &= c->mask;
    }
}

static uint32_t tv_crc_ctx_final(tv_crc_ctx *c) {
    uint64_t crc = c->crc;
    if (!c->refout) crc = tv_crc_reverse((uint32_t)crc, c->width) & c->mask;
    crc ^= (uint64_t)c->xorout & c->mask;
    return (uint32_t)(crc & c->mask);
}

static bool tv_crc_parse_hex32(const char *s, uint32_t *out) {
    if (!s) return false;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    if (!*s) return false;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 16);
    if (end == s || errno != 0) return false;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
    if (*end) return false;
    *out = (uint32_t)(v & 0xFFFFFFFFULL);
    return true;
}

static void tv_crc_apply_model(tv_crc_state *st) {
    if (!st || st->model <= 0 || st->model >= TV_CRC_MODELS) return;
    const tv_crc_model *m = &tv_crc_models[st->model];
    st->width = m->width;
    st->refin = m->refin;
    st->refout = m->refout;
    tv_crc_format_hex(m->init, m->width, st->init_hex, sizeof st->init_hex);
    tv_crc_format_hex(m->poly, m->width, st->poly_hex, sizeof st->poly_hex);
    tv_crc_format_hex(m->xorout, m->width, st->xorout_hex, sizeof st->xorout_hex);
}

static void tv_crc_clear_result(tv_crc_state *st) {
    st->out_hex[0] = 0;
    st->out_bin[0] = 0;
}

static bool tv_crc_fail(tv_crc_state *st, const char *msg) {
    tv_crc_clear_result(st);
    snprintf(st->msg, sizeof st->msg, "%s", msg);
    st->msg_err = true;
    return false;
}

static bool tv_crc_compute(tv_crc_state *st) {
    if (!st) return false;
    st->msg[0] = 0;
    st->msg_err = false;
    tv_crc_clear_result(st);

    int width;
    uint32_t init = 0, poly = 0, xorout = 0;
    bool refin, refout;
    if (st->model == 0) {
        if (!tv_crc_parse_hex32(st->init_hex, &init) ||
            !tv_crc_parse_hex32(st->poly_hex, &poly) ||
            !tv_crc_parse_hex32(st->xorout_hex, &xorout) ||
            (st->width != 8 && st->width != 16 && st->width != 32)) {
            return tv_crc_fail(st, "模型参数配置错误（INIT / POLY / XOROUT 需为十六进制数）");
        }
        width = st->width;
        refin = st->refin;
        refout = st->refout;
    } else {
        const tv_crc_model *m = &tv_crc_models[st->model];
        width = m->width;
        init = m->init;
        poly = m->poly;
        xorout = m->xorout;
        refin = m->refin;
        refout = m->refout;
    }

    tv_crc_ctx ctx;
    tv_crc_ctx_init(&ctx, width, init, poly, refin, refout, xorout);
    size_t nbytes = 0;

    if (st->has_file && st->file_data) {
        for (size_t i = 0; i < st->file_len; i++) {
            tv_crc_ctx_feed(&ctx, st->file_data[i]);
            nbytes++;
        }
    } else if (st->hex_mode) {
        int hi = -1;
        for (const char *s = st->input; *s; s++) {
            unsigned char ch = (unsigned char)*s;
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v')
                continue;
            int val;
            if (ch >= '0' && ch <= '9') val = ch - '0';
            else if (ch >= 'a' && ch <= 'f') val = ch - 'a' + 10;
            else if (ch >= 'A' && ch <= 'F') val = ch - 'A' + 10;
            else return tv_crc_fail(st, "校验数据格式化错误（HEX 输入含非十六进制字符）");
            if (hi < 0) hi = val;
            else {
                tv_crc_ctx_feed(&ctx, (unsigned char)((hi << 4) | val));
                nbytes++;
                hi = -1;
            }
        }
        if (hi >= 0) return tv_crc_fail(st, "校验数据格式化错误（十六进制位数需为偶数）");
        if (nbytes == 0) return tv_crc_fail(st, "请输入待校验的数据");
    } else {
        size_t len = strlen(st->input);
        if (len == 0) return tv_crc_fail(st, "请输入待校验的数据");
        for (size_t i = 0; i < len; i++) {
            tv_crc_ctx_feed(&ctx, (unsigned char)st->input[i]);
            nbytes++;
        }
    }

    uint32_t value = tv_crc_ctx_final(&ctx);
    tv_crc_format_hex(value, width, st->out_hex, sizeof st->out_hex);
    int bi = 0;
    for (int b = width - 1; b >= 0 && bi + 1 < (int)sizeof st->out_bin; b--) {
        st->out_bin[bi++] = (char)('0' + ((value >> b) & 1u));
    }
    st->out_bin[bi] = 0;
    char okmsg[192];
    if (st->has_file)
        snprintf(okmsg, sizeof okmsg, "已计算：文件 %s（%zu 字节）", st->file_name, nbytes);
    else
        snprintf(okmsg, sizeof okmsg, "已计算：%s，%zu 字节", st->hex_mode ? "HEX" : "ASCII", nbytes);
    snprintf(st->msg, sizeof st->msg, "%s", okmsg);
    st->msg_err = false;
    return true;
}

/* UTF-8 路径打开二进制文件（Windows 用宽字符 _wfopen，避免中文路径乱码）。 */
static FILE *tv_fopen_utf8_rb(const char *path) {
#ifdef _WIN32
    int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (n > 0) {
        wchar_t *wp = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)n);
        if (wp) {
            if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, n) > 0) {
                FILE *f = _wfopen(wp, L"rb");
                free(wp);
                return f;
            }
            free(wp);
        }
    }
#endif
    return fopen(path, "rb");
}

static void tv_crc_import_file(tv_crc_state *st) {
    if (!st) return;
    cui_file_dialog_opts o;
    memset(&o, 0, sizeof o);
    o.kind = CUI_FILE_OPEN;
    o.title = "选择需要校验的文件";
    char path[TV_CRC_PATH_CAP];
    path[0] = 0;
    if (!cui_app_file_dialog(NULL, &o, path, (int)sizeof path) || !path[0]) return;
    FILE *f = tv_fopen_utf8_rb(path);
    if (!f) {
        tv_crc_fail(st, "无法打开所选文件");
        return;
    }
    unsigned char *buf = (unsigned char *)malloc(TV_CRC_FILE_CAP);
    if (!buf) {
        fclose(f);
        tv_crc_fail(st, "内存不足，无法读取文件");
        return;
    }
    size_t got = fread(buf, 1, TV_CRC_FILE_CAP, f);
    bool too_big = (got == TV_CRC_FILE_CAP && fgetc(f) != EOF);
    fclose(f);
    if (too_big) {
        free(buf);
        tv_crc_fail(st, "文件超过 512 KiB 上限");
        return;
    }
    tv_crc_free_file(st);
    st->file_data = buf;
    st->file_len = got;
    st->has_file = true;
    const char *name = path;
    for (const char *s = path; *s; s++) {
        if (*s == '\\' || *s == '/') name = s + 1;
    }
    snprintf(st->file_name, sizeof st->file_name, "%s", name);
    st->msg[0] = 0;
    st->msg_err = false;
    tv_crc_clear_result(st);
}

/* 左标题 + 右控件的紧凑行（复用 mv_params 的布局思路）。 */
static void tv_crc_label(cui_ctx *ui, const char *text) {
    cui_text(ui, text, .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY,
             .width = CUI_PX(108.0f), .nowrap = true, .line_height = 1.3f);
}

void tv_crc_draw(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    tv_crc_state *st = &p->crc;
    if (!st->inited) {
        st->inited = true;
        st->model = 8;             /* 默认 CRC-16/MODBUS，开箱可用；可切「自定义」 */
        st->hex_mode = 0;
        tv_crc_apply_model(st);
    }

    tv_draw_tool_header(ui, p, TV_TOOL_CRC);

    bool custom = (st->model == 0);
    int action_compute = 0, action_clear = 0;

    cui_scroll(ui, .id = "tv.crc.scroll", .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT,
                   .pad_left = 16, .pad_right = 16, .pad_top = 12, .pad_bottom = 16, .gap = 12) {

            /* ---- 校验数据 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 8) {
                cui_text(ui, "校验数据", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                         .color = CUI_COLOR_FOREGROUND);
                (void)cui_textarea(ui, "tv.crc.input", st->input, sizeof st->input,
                                   .placeholder = st->hex_mode ? "输入十六进制字节，如 01 03 00 00 00 0A"
                                                               : "输入待校验的文本（UTF-8），如 hello",
                                   .height = 96.0f, .min_height = 72.0f,
                                   .font = CUI_FONT_MONO, .width = CUI_FILL);
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10, .align = CUI_ALIGN_CENTER) {
                    cui_radio(ui, "ASCII", &st->hex_mode, 0);
                    cui_radio(ui, "HEX", &st->hex_mode, 1);
                    cui_spacer(ui);
                    if (cui_button(ui, "导入校验文件", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .icon = CUI_ICON_FOLDER_OPEN)) {
                        tv_crc_import_file(st);
                    }
                    if (st->has_file) {
                        if (cui_button(ui, "清除文件", .size = CUI_SIZE_SM,
                                       .variant = CUI_BUTTON_GHOST, .icon = CUI_ICON_X)) {
                            tv_crc_free_file(st);
                            tv_crc_clear_result(st);
                            st->msg[0] = 0;
                        }
                    }
                }
                if (st->has_file) {
                    char fmsg[260];
                    snprintf(fmsg, sizeof fmsg, "当前按文件内容校验：%s（%zu 字节）；清除后可改用上方输入框。",
                             st->file_name, st->file_len);
                    cui_text(ui, fmsg, .size = 11.5f, .color = CUI_COLOR_ACCENT, .nowrap = true);
                } else {
                    cui_text(ui, "ASCII 按 UTF-8 字节计算；HEX 自动忽略空白，要求偶数个十六进制字符。",
                             .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                }
            }

            /* ---- 模型配置 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 8) {
                cui_text(ui, "模型配置", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                         .color = CUI_COLOR_FOREGROUND);
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    tv_crc_label(ui, "参数模型 NAME");
                    int sel = st->model;
                    if (sel < 0 || sel >= TV_CRC_MODELS) sel = 0;
                    const char *names[TV_CRC_MODELS];
                    for (int i = 0; i < TV_CRC_MODELS; i++) names[i] = tv_crc_models[i].label;
                    if (cui_select(ui, "tv.crc.model", names, TV_CRC_MODELS, &sel,
                                   .width = CUI_GROW(1))) {
                        st->model = sel;
                        tv_crc_apply_model(st);
                        st->msg[0] = 0;
                        tv_crc_clear_result(st);
                    }
                }
                cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID, .columns = 2,
                        .min_column_width = 280.0f, .gap = 12.0f, .align = CUI_ALIGN_STRETCH) {
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_crc_label(ui, "宽度 WIDTH");
                        static const char *const widths[3] = { "8 位", "16 位", "32 位" };
                        int wi = st->width == 8 ? 0 : st->width == 16 ? 1 : 2;
                        if (cui_select(ui, "tv.crc.width", widths, 3, &wi,
                                       .disabled = !custom, .width = CUI_GROW(1))) {
                            st->width = wi == 0 ? 8 : wi == 1 ? 16 : 32;
                        }
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_crc_label(ui, "初始值 INIT");
                        (void)cui_input(ui, "tv.crc.init", st->init_hex, sizeof st->init_hex,
                                        .placeholder = "例如：FFFF", .disabled = !custom,
                                        .width = CUI_GROW(1), .font = CUI_FONT_MONO);
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_crc_label(ui, "多项式 POLY");
                        (void)cui_input(ui, "tv.crc.poly", st->poly_hex, sizeof st->poly_hex,
                                        .placeholder = "例如：8005", .disabled = !custom,
                                        .width = CUI_GROW(1), .font = CUI_FONT_MONO);
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        tv_crc_label(ui, "异或值 XOROUT");
                        (void)cui_input(ui, "tv.crc.xorout", st->xorout_hex, sizeof st->xorout_hex,
                                        .placeholder = "例如：0000", .disabled = !custom,
                                        .width = CUI_GROW(1), .font = CUI_FONT_MONO);
                    }
                }
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 20, .align = CUI_ALIGN_CENTER) {
                    cui_checkbox(ui, "输入数据翻转 (REFIN)", &st->refin, .disabled = !custom);
                    cui_checkbox(ui, "输出数据翻转 (REFOUT)", &st->refout, .disabled = !custom);
                }
                if (custom)
                    cui_text(ui, "自定义模型：WIDTH 8/16/32，INIT / POLY / XOROUT 填十六进制（可带 0x 前缀）。",
                             .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                else
                    cui_text(ui, "选择预置模型时参数只读；切回「自定义」即可修改。",
                             .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
            }

            /* ---- 结果输出 ---- */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 8) {
                cui_text(ui, "结果输出", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                         .color = CUI_COLOR_FOREGROUND);
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    tv_crc_label(ui, "校验结果 (HEX)");
                    (void)cui_input(ui, "tv.crc.out.hex", st->out_hex, sizeof st->out_hex,
                                    .read_only = true, .width = CUI_GROW(1), .font = CUI_FONT_MONO,
                                    .placeholder = "点击「计算」得到结果");
                    cui_push_id(ui, "tv.crc.copy.hex");
                    if (cui_button(ui, "复制结果", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .icon = CUI_ICON_COPY)) {
                        if (st->out_hex[0]) cui_set_clipboard_text(ui, st->out_hex);
                    }
                    cui_pop_id(ui);
                }
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    tv_crc_label(ui, "校验结果 (BIN)");
                    (void)cui_input(ui, "tv.crc.out.bin", st->out_bin, sizeof st->out_bin,
                                    .read_only = true, .width = CUI_GROW(1), .font = CUI_FONT_MONO);
                    cui_push_id(ui, "tv.crc.copy.bin");
                    if (cui_button(ui, "复制结果", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .icon = CUI_ICON_COPY)) {
                        if (st->out_bin[0]) cui_set_clipboard_text(ui, st->out_bin);
                    }
                    cui_pop_id(ui);
                }
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    if (cui_button(ui, "计算", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_PRIMARY,
                                   .icon = CUI_ICON_PLAY, .width = CUI_PX(140))) {
                        action_compute = 1;
                    }
                    if (cui_button(ui, "清空", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .icon = CUI_ICON_TRASH_2, .width = CUI_PX(140))) {
                        action_clear = 1;
                    }
                }
                if (st->msg[0]) {
                    cui_text(ui, st->msg, .size = 12.0f,
                             .color = st->msg_err ? CUI_COLOR_DANGER : CUI_COLOR_TEXT_SECONDARY,
                             .nowrap = true);
                }
            }
        }
    }

    if (action_compute) tv_crc_compute(st);
    if (action_clear) {
        st->input[0] = 0;
        st->hex_mode = 0;
        st->model = 0;
        st->width = 8;
        st->init_hex[0] = st->poly_hex[0] = st->xorout_hex[0] = 0;
        st->refin = st->refout = false;
        tv_crc_free_file(st);
        tv_crc_clear_result(st);
        st->msg[0] = 0;
        st->msg_err = false;
    }
}
