/* ============================================================================
 *  tv_base64.c —— Base64 编解码工具（仿 HEX/ASCII 工具界面）
 * ----------------------------------------------------------------------------
 *  · 输入格式：自动 / ASCII / Hex / Base64。
 *      - 自动：优先 HEX（去空白后偶数长度且全为 HEX 字符），其次规范 Base64
 *        （忽略空白，带 = 填充或长度 >= 8 且为 4 的倍数），否则按 ASCII 文本。
 *      - ASCII：按所选字符编码（共享 src/char_encoding.h，默认 UTF-8）编码为字节。
 *      - Hex：解析 HEX 字节串（忽略空白，要求偶数长度）。
 *      - Base64：解码 Base64；自动忽略空格、制表符、回车、换行等空白字符；
 *        支持缺省填充（长度为 4n+2 / 4n+3），显式 = 只能位于末尾 1~2 位且总长 4 的倍数。
 *  · 输出显示：自动 / ASCII / Hex / Base64。
 *      - 自动：输入为 Base64 时按所选编码可解码且无不可打印字符则显示 ASCII，
 *        否则回退 Hex；输入为 ASCII/Hex 时自动编码为 Base64 文本。
 *      - ASCII：按所选编码解码并渲染（控制字符可转义、不可打印显示「·」）。
 *      - Hex：直接用 CUI 的 cui_hex_view 组件显示字节（复制结果按大写/空格选项
 *        生成 HEX 文本）。
 *      - Base64：把字节编码为标准 Base64 文本（带 = 填充、无换行）。
 *  · 字符编码选择与编解码、HEX 解析/格式化、ASCII 渲染均复用共享模块。
 * ==========================================================================*/
#include "toolview_internal.h"

#include "char_encoding.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------ */
/* Base64 算法                                                               */
/* ------------------------------------------------------------------------ */

static int tv_b64_value(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* 去掉空白后是否像规范 Base64（自动识别用；无显式填充要求长度 >= 8 且为 4 的倍数）。 */
static bool tv_b64_looks_like_base64(const char *s) {
    if (!s) return false;
    size_t len = 0;
    int pad = 0;
    bool pad_started = false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (ce_is_space(*p)) continue;
        if (*p == '=') {
            pad_started = true;
            if (++pad > 2) return false;
            len++;
            continue;
        }
        if (pad_started) return false;
        if (tv_b64_value(*p) < 0) return false;
        len++;
    }
    if (len == 0) return false;
    if (pad > 0) return len % 4 == 0;
    return len >= 8 && len % 4 == 0;
}

/* Base64 解码（忽略空白）。返回 0 成功；1 非法字符；2 长度/填充非法；3 输出溢出。 */
static int tv_b64_decode(const char *src, uint8_t *out, size_t outcap, size_t *outlen) {
    if (outlen) *outlen = 0;
    if (!src) return 2;
    int quad[4];
    int q = 0, eq_in_quad = 0;
    size_t total = 0, n = 0;
    bool saw_pad = false;
    int pad_total = 0;

    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        if (ce_is_space(*p)) continue;
        if (*p == '=') {
            saw_pad = true;
            if (++pad_total > 2) return 2;
            quad[q++] = 0;
            eq_in_quad++;
        } else {
            if (saw_pad) return 2;
            int v = tv_b64_value(*p);
            if (v < 0) return 1;
            quad[q++] = v;
        }
        total++;
        if (q == 4) {
            int bytes = 3 - eq_in_quad;
            if (bytes < 1 || bytes > 3) return 2;
            if (n + (size_t)bytes > outcap) return 3;
            out[n++] = (uint8_t)((quad[0] << 2) | (quad[1] >> 4));
            if (bytes >= 2) out[n++] = (uint8_t)(((quad[1] & 0xF) << 4) | (quad[2] >> 2));
            if (bytes >= 3) out[n++] = (uint8_t)(((quad[2] & 0x3) << 6) | quad[3]);
            q = 0;
            eq_in_quad = 0;
        }
    }
    if (total == 0) return 2;
    if (q == 1) return 2;
    if (q >= 2) {
        if (saw_pad) return 2;    /* 显式填充必须凑满 4 的倍数 */
        int bytes = q == 2 ? 1 : 2;
        if (n + (size_t)bytes > outcap) return 3;
        out[n++] = (uint8_t)((quad[0] << 2) | (quad[1] >> 4));
        if (bytes >= 2) out[n++] = (uint8_t)(((quad[1] & 0xF) << 4) | 0);
    }
    if (outlen) *outlen = n;
    return 0;
}

/* Base64 编码（标准字母表、带 = 填充、无换行）。返回 false 表示输出缓冲区不足。 */
static bool tv_b64_encode(const uint8_t *bytes, size_t nbytes, char *out, size_t outcap) {
    static const char k_b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!out || outcap == 0) return false;
    size_t need = ((nbytes + 2) / 3) * 4;
    if (need + 1 > outcap) {
        out[0] = 0;
        return false;
    }
    size_t o = 0;
    for (size_t i = 0; i < nbytes; i += 3) {
        unsigned b0 = bytes[i];
        unsigned b1 = (i + 1 < nbytes) ? bytes[i + 1] : 0;
        unsigned b2 = (i + 2 < nbytes) ? bytes[i + 2] : 0;
        out[o++] = k_b64[b0 >> 2];
        out[o++] = k_b64[((b0 & 0x03) << 4) | (b1 >> 4)];
        out[o++] = (i + 1 < nbytes) ? k_b64[((b1 & 0x0F) << 2) | (b2 >> 6)] : '=';
        out[o++] = (i + 2 < nbytes) ? k_b64[b2 & 0x3F] : '=';
    }
    out[o] = 0;
    return true;
}

/* ------------------------------------------------------------------------ */
/* 状态计算                                                                  */
/* ------------------------------------------------------------------------ */

static const char *tv_b64_in_name(int mode) {
    switch (mode) {
        case 1: return "ASCII";
        case 2: return "HEX";
        case 3: return "Base64";
        default: return "自动";
    }
}

static const char *tv_b64_out_name(int mode) {
    switch (mode) {
        case 1: return "ASCII";
        case 2: return "Hex";
        case 3: return "Base64";
        default: return "自动";
    }
}

static void tv_b64_decode_error(char *status, size_t cap, int derr, const char *enc) {
    if (derr == CE_ERR_ENCODING)
        snprintf(status, cap, "不支持的字符编码：%s。", enc);
    else if (derr == CE_ERR_INVALID)
        snprintf(status, cap, "按 %s 解码失败：输入含无效的 %s 字节序列。", enc, enc);
    else if (derr == CE_ERR_OVERFLOW)
        snprintf(status, cap, "解码结果超过缓冲区上限。");
    else
        snprintf(status, cap, "按 %s 解码失败。", enc);
}

/* 按当前状态重算：输入格式解析为字节，再按输出模式生成显示/文本。 */
static void tv_b64_run(tv_b64_state *st) {
    if (!st) return;
    st->in_status[0] = 0;
    st->out_status[0] = 0;
    st->in_err = false;
    st->out_err = false;
    st->resolved_in = 0;
    st->resolved_out = 0;
    st->has_bytes = false;
    st->nbytes = 0;
    st->text_len = 0;
    st->text[0] = 0;
    st->output[0] = 0;
    if (st->encoding < 0 || st->encoding >= CE_ENCODING_COUNT) st->encoding = 0;
    const char *enc = ce_encoding_iconv_name(st->encoding);

    if (ce_is_blank(st->input)) {
        snprintf(st->in_label, sizeof st->in_label, "%s", tv_b64_in_name(st->in_mode));
        snprintf(st->out_label, sizeof st->out_label, "%s", tv_b64_out_name(st->out_mode));
        return;
    }

    /* ---- 解析输入为字节 ---- */
    int fmt;
    if (st->in_mode == 1) fmt = 1;
    else if (st->in_mode == 2) fmt = 2;
    else if (st->in_mode == 3) fmt = 3;
    else if (ce_looks_like_hex(st->input)) fmt = 2;
    else if (tv_b64_looks_like_base64(st->input)) fmt = 3;
    else fmt = 1;
    st->resolved_in = fmt;
    snprintf(st->in_label, sizeof st->in_label, "%s（%s）",
             fmt == 1 ? "ASCII" : fmt == 2 ? "HEX" : "Base64",
             st->in_mode == 0 ? "自动识别" : "手动");

    int err = 0;
    if (fmt == 1) {
        err = ce_encode_text(st->input, strlen(st->input), st->encoding,
                             st->bytes, sizeof st->bytes, &st->nbytes);
        if (err) {
            st->in_err = true;
            if (err == CE_ERR_ENCODING)
                snprintf(st->in_status, sizeof st->in_status,
                         "不支持的字符编码：%s。", enc);
            else if (err == CE_ERR_INVALID)
                snprintf(st->in_status, sizeof st->in_status,
                         "按 %s 编码失败：输入含无法用 %s 表示的字符。", enc, enc);
            else if (err == CE_ERR_OVERFLOW)
                snprintf(st->in_status, sizeof st->in_status,
                         "ASCII 文本按 %s 编码后超过字节缓冲区上限。", enc);
            else
                snprintf(st->in_status, sizeof st->in_status, "按 %s 编码失败。", enc);
        }
    } else if (fmt == 2) {
        int perr = ce_hex_parse(st->input, st->bytes, sizeof st->bytes, &st->nbytes);
        if (perr) {
            err = 1;
            st->in_err = true;
            snprintf(st->in_status, sizeof st->in_status, "%s",
                     perr == 1 ? "HEX 长度必须为偶数（每两个字符表示一个字节）。"
                               : "输入包含非 HEX 字符（仅允许 0-9 a-f A-F）。");
        }
    } else {
        int derr = tv_b64_decode(st->input, st->bytes, sizeof st->bytes, &st->nbytes);
        if (derr) {
            err = 1;
            st->in_err = true;
            if (derr == 1)
                snprintf(st->in_status, sizeof st->in_status,
                         "输入包含非法 Base64 字符（仅允许 A-Z a-z 0-9 + / =，空白会被忽略）。");
            else if (derr == 2)
                snprintf(st->in_status, sizeof st->in_status,
                         "Base64 长度或填充不合法（显式 = 只能在末尾 1~2 位，长度应为 4 的倍数）。");
            else if (derr == 3)
                snprintf(st->in_status, sizeof st->in_status,
                         "Base64 解码结果超过字节缓冲区上限。");
            else
                snprintf(st->in_status, sizeof st->in_status, "Base64 解码失败。");
        }
    }
    if (err) {
        st->nbytes = 0;
        st->output[0] = 0;
        return;
    }
    st->has_bytes = true;
    memset(&st->hex_sel, 0, sizeof st->hex_sel);

    /* ---- 输出显示 ---- */
    if (st->out_mode == 1) {
        st->resolved_out = 1;
        snprintf(st->out_label, sizeof st->out_label, "ASCII");
        int derr = ce_decode_bytes(st->bytes, st->nbytes, st->encoding,
                                   st->text, sizeof st->text, &st->text_len);
        if (derr) {
            st->out_err = true;
            tv_b64_decode_error(st->out_status, sizeof st->out_status, derr, enc);
            return;
        }
        int printable = 0;
        bool unp = false;
        (void)ce_render_ascii(st->text, st->text_len, st->escape,
                              st->output, sizeof st->output, &printable, &unp);
        if (unp)
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。（不可打印字符以 · 显示）",
                     (int)st->nbytes, printable);
        else
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。", (int)st->nbytes, printable);
        return;
    }
    if (st->out_mode == 2) {
        st->resolved_out = 2;
        snprintf(st->out_label, sizeof st->out_label, "Hex");
        (void)ce_hex_format(st->bytes, st->nbytes, st->upper, st->spaced,
                            st->output, sizeof st->output);   /* 供复制结果使用 */
        snprintf(st->out_status, sizeof st->out_status,
                 "共 %d 字节（cui_hex_view 显示；复制结果为 HEX）。", (int)st->nbytes);
        return;
    }
    if (st->out_mode == 3) {
        st->resolved_out = 3;
        snprintf(st->out_label, sizeof st->out_label, "Base64");
        if (!tv_b64_encode(st->bytes, st->nbytes, st->output, sizeof st->output)) {
            st->out_err = true;
            snprintf(st->out_status, sizeof st->out_status, "Base64 输出超过缓冲区上限。");
            return;
        }
        snprintf(st->out_status, sizeof st->out_status,
                 "共 %d 字节，编码为 Base64（共 %d 字符）。",
                 (int)st->nbytes, (int)strlen(st->output));
        return;
    }

    /* 自动输出：
     *   · 输入解析为 Base64（解码场景）→ 能按编码解码且无不可打印字符时显示
     *     ASCII，否则回退 HEX；
     *   · 输入为 ASCII / HEX（编码场景）→ 自动编码为 Base64 文本。 */
    if (st->resolved_in != 3) {
        if (!tv_b64_encode(st->bytes, st->nbytes, st->output, sizeof st->output)) {
            st->resolved_out = 3;
            snprintf(st->out_label, sizeof st->out_label, "Base64（自动编码）");
            st->out_err = true;
            snprintf(st->out_status, sizeof st->out_status, "Base64 输出超过缓冲区上限。");
            return;
        }
        st->resolved_out = 3;
        snprintf(st->out_label, sizeof st->out_label, "Base64（自动编码）");
        snprintf(st->out_status, sizeof st->out_status,
                 "共 %d 字节，编码为 Base64（共 %d 字符）。",
                 (int)st->nbytes, (int)strlen(st->output));
        return;
    }
    int derr = ce_decode_bytes(st->bytes, st->nbytes, st->encoding,
                               st->text, sizeof st->text, &st->text_len);
    if (derr == CE_OK) {
        int printable = 0;
        bool unp = false;
        (void)ce_render_ascii(st->text, st->text_len, false,
                              st->output, sizeof st->output, &printable, &unp);
        if (!unp) {
            st->resolved_out = 1;
            snprintf(st->out_label, sizeof st->out_label, "ASCII（自动）");
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。", (int)st->nbytes, printable);
            return;
        }
    }
    st->resolved_out = 2;
    snprintf(st->out_label, sizeof st->out_label, "Hex（自动回退）");
    (void)ce_hex_format(st->bytes, st->nbytes, st->upper, st->spaced,
                        st->output, sizeof st->output);   /* 供复制结果使用 */
    snprintf(st->out_status, sizeof st->out_status,
             "共 %d 字节（ASCII 不可打印/无法解码，自动以 Hex 视图显示）。", (int)st->nbytes);
}

/* ------------------------------------------------------------------------ */
/* 界面                                                                      */
/* ------------------------------------------------------------------------ */

static void tv_b64_status_line(cui_ctx *ui, const char *msg, cui_color color) {
    cui_box(ui, .width = CUI_FILL, .height = CUI_PX(20.0f)) {
        if (msg && msg[0])
            cui_text(ui, msg, .size = 12.0f, .color = color, .nowrap = true);
    }
}

void tv_base64_draw(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    tv_b64_state *st = &p->b64;
    if (!st->inited) {
        memset(st, 0, sizeof *st);
        st->in_mode = 0;
        st->out_mode = 0;
        st->encoding = 0;     /* 默认 UTF-8 */
        st->upper = true;
        st->spaced = true;
        st->escape = false;
        st->inited = true;
        tv_b64_run(st);
    }

    tv_draw_tool_header(ui, p, TV_TOOL_BASE64);

    static const char *const k_in_modes[4] = { "自动", "ASCII", "Hex", "Base64" };
    static const char *const k_out_modes[4] = { "自动", "ASCII", "Hex", "Base64" };
    bool rerun = false;
    bool clear_clicked = false;
    bool paste_clicked = false;
    int r_in = 0;

    cui_scroll(ui, .id = "tv.b64.scroll", .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT,
                   .pad_left = 16, .pad_right = 16, .pad_top = 12, .pad_bottom = 16, .gap = 12) {

            /* 选项 + 字符编码（同一行：选项靠左，编码选择靠右） */
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 18,
                    .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (cui_checkbox(ui, "HEX 输出大写", &st->upper)) rerun = true;
                if (cui_checkbox(ui, "HEX 输出带空格", &st->spaced)) rerun = true;
                if (cui_checkbox(ui, "控制字符显示为转义符", &st->escape)) rerun = true;
                cui_spacer(ui);
                cui_text(ui, "字符编码：", .size = 12.0f,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                if (ce_encoding_select(ui, "tv.b64.encoding", &st->encoding, CUI_PX(280.0f)))
                    rerun = true;
            }

            /* 输入区 */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 8) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                        .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "输入区", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                             .color = CUI_COLOR_FOREGROUND, .nowrap = true);
                    cui_text(ui, "输入格式", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    int in_mode = st->in_mode;
                    if (in_mode < 0 || in_mode >= 4) in_mode = 0;
                    if (cui_segmented(ui, "tv.b64.inmode", k_in_modes, 4, &in_mode,
                                      .size = CUI_SIZE_SM)) {
                        if (in_mode != st->in_mode) {
                            st->in_mode = in_mode;
                            rerun = true;
                        }
                    }
                    cui_text(ui, "当前输入：", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    cui_text(ui, st->in_label, .font = CUI_FONT_MEDIUM, .size = 12.0f,
                             .color = CUI_COLOR_ACCENT, .nowrap = true);
                    cui_spacer(ui);
                    if (cui_button(ui, "清空", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .icon = CUI_ICON_TRASH_2)) {
                        clear_clicked = true;
                    }
                    if (cui_button(ui, "粘贴", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .icon = CUI_ICON_CLIPBOARD)) {
                        paste_clicked = true;
                    }
                }
                r_in = cui_textarea(ui, "tv.b64.input", st->input, sizeof st->input,
                                    .placeholder = "在此输入 ASCII 文本、HEX 字节串或 Base64（自动忽略空白）",
                                    .height = 140.0f, .font = CUI_FONT_MONO, .width = CUI_FILL);
                if (r_in & CUI_CHANGED) rerun = true;
                tv_b64_status_line(ui, st->in_status,
                                   st->in_err ? CUI_COLOR_DANGER : CUI_COLOR_TEXT_SECONDARY);
            }

            /* 在画输出区前处理输入动作与转换，保证输出当帧同步 */
            if (clear_clicked) {
                st->input[0] = 0;
                st->in_status[0] = 0;
                st->out_status[0] = 0;
                rerun = true;
            }
            if (paste_clicked) {
                const char *clip = cui_get_clipboard_text(ui);
                if (clip && clip[0]) {
                    size_t n = strlen(clip);
                    if (n > sizeof st->input - 1) {
                        n = sizeof st->input - 1;
                        while (n > 0 && ((unsigned char)clip[n] & 0xC0) == 0x80) n--;
                    }
                    memcpy(st->input, clip, n);
                    st->input[n] = 0;
                    rerun = true;
                } else {
                    cui_toast(ui, "剪贴板为空", .tone = CUI_TONE_WARNING);
                }
            }
            if (rerun) tv_b64_run(st);

            /* 输出区 */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 8) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                        .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "输出区", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                             .color = CUI_COLOR_FOREGROUND, .nowrap = true);
                    cui_text(ui, "输出显示", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    int out_mode = st->out_mode;
                    if (out_mode < 0 || out_mode >= 4) out_mode = 0;
                    if (cui_segmented(ui, "tv.b64.outmode", k_out_modes, 4, &out_mode,
                                      .size = CUI_SIZE_SM)) {
                        if (out_mode != st->out_mode) {
                            st->out_mode = out_mode;
                            rerun = true;
                        }
                    }
                    cui_text(ui, "当前输出：", .size = 12.0f,
                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                    cui_text(ui, st->out_label, .font = CUI_FONT_MEDIUM, .size = 12.0f,
                             .color = CUI_COLOR_ACCENT, .nowrap = true);
                    cui_spacer(ui);
                    if (cui_button(ui, "复制结果", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .icon = CUI_ICON_COPY)) {
                        if (st->output[0]) {
                            cui_set_clipboard_text(ui, st->output);
                            cui_toast(ui, "已复制转换结果", .tone = CUI_TONE_SUCCESS);
                        }
                    }
                }
                if (rerun) tv_b64_run(st);
                if (st->resolved_out == 2) {
                    if (st->has_bytes && st->nbytes > 0) {
                        cui_box(ui, .width = CUI_FILL, .height = CUI_PX(300.0f),
                                .radius = 8.0f, .border = 1,
                                .border_color = CUI_COLOR_BORDER,
                                .bg = CUI_COLOR_SURFACE_MUTED, .clip = true) {
                            cui_hex_view(ui, "tv.b64.hexview", st->bytes, st->nbytes,
                                         &st->hex_sel, .width = CUI_FILL, .height = -1.0f,
                                         .size = 12.0f, .base = 0);
                        }
                    } else {
                        cui_box(ui, .width = CUI_FILL, .height = CUI_PX(300.0f),
                                .radius = 8.0f, .border = 1,
                                .border_color = CUI_COLOR_BORDER,
                                .bg = CUI_COLOR_SURFACE_MUTED) {
                            cui_row(ui, .width = CUI_FILL, .height = CUI_FILL,
                                    .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                                cui_text(ui, "（无数据，Hex 将在此显示字节）",
                                         .size = 12.0f, .color = CUI_COLOR_TEXT_MUTED);
                            }
                        }
                    }
                } else {
                    (void)cui_textarea(ui, "tv.b64.output", st->output, sizeof st->output,
                                       .placeholder = "转换结果将显示在这里…",
                                       .height = 160.0f, .read_only = true,
                                       .font = CUI_FONT_MONO, .width = CUI_FILL);
                }
                tv_b64_status_line(ui, st->out_status,
                                   st->out_err ? CUI_COLOR_DANGER : CUI_COLOR_SUCCESS);
            }

            cui_text(ui, "输入格式：自动 / ASCII / Hex / Base64（Base64 忽略空白） · 输出显示：自动 / ASCII / Hex / Base64 · 自动：Base64 输入解码显示，ASCII/Hex 输入编码",
                     .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        }
    }
}
