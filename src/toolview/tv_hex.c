/* ============================================================================
 *  tv_hex.c —— HEX / ASCII 互转（仿 NoteSerial/frontend/Hex_Ascii/hex_ascii.html）
 * ----------------------------------------------------------------------------
 *  · 模式：智能识别 / HEX → ASCII / ASCII → HEX；输入、模式、编码或选项变化即时重算。
 *  · 字符编码选项与 libiconv 编解码、HEX 解析/格式化、ASCII 渲染均来自共享模块
 *    src/char_encoding.c（默认 UTF-8，48 项 VSCode 编码列表去重选项，供多个页面共用）。
 *  · 自动识别：去掉空白后非空、偶数长度且全为 0-9 a-f A-F 视为 HEX，否则 ASCII。
 *  · HEX → ASCII：先按所选编码解码；输出时 0x09/0x0a/0x0d 保留真实字符，可打印
 *    字符原样显示，其余控制/不可打印字符显示为「·」；勾选「控制字符显示为转义符」时
 *    U+0000/07/08/09/0a/0b/0c/0d 显示 \0 \a \b \t \n \v \f \r（不计可打印）。
 *    错误：奇数长度 / 非 HEX 字符 / 该编码下无效字节序列。
 *  · ASCII → HEX：输出大写/小写、带空格/不带空格由选项控制；输入含所选编码无法
 *    表示的字符时报错。纯算法在共享模块中，便于自测与复用。
 * ==========================================================================*/
#include "toolview_internal.h"

#include "char_encoding.h"

#include <stdio.h>
#include <string.h>

/* 按当前状态重算输出与状态行（对应 HTML 的 run()，编码经共享 libiconv 模块）。 */
static void tv_hex_run(tv_hex_state *st) {
    if (!st) return;
    st->in_status[0] = 0;
    st->out_status[0] = 0;
    st->in_err = false;
    st->out_err = false;
    if (st->encoding < 0 || st->encoding >= CE_ENCODING_COUNT) st->encoding = 0;
    const char *enc = ce_encoding_iconv_name(st->encoding);

    int resolved;
    if (st->mode == 1) resolved = 1;
    else if (st->mode == 2) resolved = 2;
    else resolved = ce_looks_like_hex(st->input) ? 1 : 2;

    snprintf(st->mode_label, sizeof st->mode_label, "%s（%s）",
             resolved == 1 ? "HEX → ASCII" : "ASCII → HEX",
             st->mode == 0 ? "自动识别" : "手动");

    if (ce_is_blank(st->input)) {
        st->output[0] = 0;
        return;
    }

    if (resolved == 1) {
        unsigned char bytes[TV_HEX_INPUT_CAP / 2];
        size_t nbytes = 0;
        int perr = ce_hex_parse(st->input, bytes, sizeof bytes, &nbytes);
        if (perr) {
            st->output[0] = 0;
            st->out_err = true;
            st->in_err = true;
            snprintf(st->out_status, sizeof st->out_status, "%s",
                     perr == 1 ? "HEX 长度必须为偶数（每两个字符表示一个字节）。"
                               : "输入包含非 HEX 字符（仅允许 0-9 a-f A-F）。");
            snprintf(st->in_status, sizeof st->in_status, "%s",
                     "提示：输入疑似 HEX 但格式有误，已切换为 HEX→ASCII 解析。");
            return;
        }
        size_t dlen = 0;
        int derr = ce_decode_bytes(bytes, nbytes, st->encoding,
                                   st->decoded, sizeof st->decoded, &dlen);
        if (derr) {
            st->output[0] = 0;
            st->out_err = true;
            if (derr == CE_ERR_ENCODING)
                snprintf(st->out_status, sizeof st->out_status,
                         "不支持的字符编码：%s。", enc);
            else if (derr == CE_ERR_INVALID)
                snprintf(st->out_status, sizeof st->out_status,
                         "按 %s 解码失败：输入含无效的 %s 字节序列。", enc, enc);
            else if (derr == CE_ERR_OVERFLOW)
                snprintf(st->out_status, sizeof st->out_status, "解码结果超过缓冲区上限。");
            else
                snprintf(st->out_status, sizeof st->out_status, "按 %s 解码失败。", enc);
            return;
        }
        int printable = 0;
        bool unp = false;
        (void)ce_render_ascii(st->decoded, dlen, st->escape, st->output, sizeof st->output,
                              &printable, &unp);
        if (unp)
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。（不可打印字符以 · 显示）",
                     (int)nbytes, printable);
        else
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。", (int)nbytes, printable);
    } else {
        unsigned char bytes[TV_HEX_INPUT_CAP * 2 + 16];
        size_t nbytes = 0;
        int eerr = ce_encode_text(st->input, strlen(st->input), st->encoding,
                                  bytes, sizeof bytes, &nbytes);
        if (eerr) {
            st->output[0] = 0;
            st->out_err = true;
            if (eerr == CE_ERR_ENCODING)
                snprintf(st->out_status, sizeof st->out_status,
                         "不支持的字符编码：%s。", enc);
            else if (eerr == CE_ERR_INVALID)
                snprintf(st->out_status, sizeof st->out_status,
                         "按 %s 编码失败：输入含无法用 %s 表示的字符。", enc, enc);
            else if (eerr == CE_ERR_OVERFLOW)
                snprintf(st->out_status, sizeof st->out_status, "HEX 输出超过缓冲区上限。");
            else
                snprintf(st->out_status, sizeof st->out_status, "按 %s 编码失败。", enc);
            return;
        }
        (void)ce_hex_format(bytes, nbytes, st->upper, st->spaced, st->output, sizeof st->output);
        snprintf(st->out_status, sizeof st->out_status, "共 %d 字节。", (int)nbytes);
    }
}

/* ------------------------------------------------------------------------ */
/* 界面                                                                      */
/* ------------------------------------------------------------------------ */

static void tv_hex_status_line(cui_ctx *ui, const char *msg, cui_color color) {
    cui_box(ui, .width = CUI_FILL, .height = CUI_PX(20.0f)) {
        if (msg && msg[0])
            cui_text(ui, msg, .size = 12.0f, .color = color, .nowrap = true);
    }
}

void tv_hex_draw(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    tv_hex_state *st = &p->hex;
    if (!st->inited) {
        memset(st, 0, sizeof *st);
        st->mode = 0;
        st->encoding = 0;     /* 默认 UTF-8 */
        st->upper = true;
        st->spaced = true;
        st->escape = false;
        st->inited = true;
        tv_hex_run(st);
    }

    tv_draw_tool_header(ui, p, TV_TOOL_HEX);

    static const char *const k_modes[3] = { "智能识别", "HEX → ASCII", "ASCII → HEX" };
    bool rerun = false;
    bool clear_clicked = false;
    bool paste_clicked = false;
    int r_in = 0;

    cui_scroll(ui, .id = "tv.hex.scroll", .width = CUI_FILL, .height = CUI_FILL) {
        /* 高度 CUI_FILL：滚动区只有这一个子项时会被撑到视口高，内部两张卡片按 GROW 均分剩余高度 */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                   .pad_left = 16, .pad_right = 16, .pad_top = 12, .pad_bottom = 16, .gap = 12) {

            /* 模式工具栏 */
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 12,
                    .align = CUI_ALIGN_CENTER, .wrap = true) {
                int mode = st->mode;
                if (mode < 0 || mode >= 3) mode = 0;
                if (cui_segmented(ui, "tv.hex.mode", k_modes, 3, &mode, .size = CUI_SIZE_SM)) {
                    if (mode != st->mode) {
                        st->mode = mode;
                        rerun = true;
                    }
                }
                cui_text(ui, "当前模式：", .size = 12.0f,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                cui_text(ui, st->mode_label, .font = CUI_FONT_MEDIUM, .size = 12.0f,
                         .color = CUI_COLOR_ACCENT, .nowrap = true);
            }

            /* 选项 + 字符编码（同一行：选项靠左，编码选择靠右） */
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 18,
                    .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (cui_checkbox(ui, "HEX 输出大写", &st->upper)) rerun = true;
                if (cui_checkbox(ui, "HEX 输出带空格", &st->spaced)) rerun = true;
                if (cui_checkbox(ui, "控制字符显示为转义符", &st->escape)) rerun = true;
                cui_spacer(ui);
                cui_text(ui, "字符编码：", .size = 12.0f,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                if (ce_encoding_select(ui, "tv.hex.encoding", &st->encoding, CUI_PX(280.0f)))
                    rerun = true;
            }

            /* 输入区 */
            cui_box(ui, .width = CUI_FILL, .height = CUI_GROW(1), .min_height = 220.0f, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 8) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                        .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "输入区", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                             .color = CUI_COLOR_FOREGROUND, .nowrap = true);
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
                r_in = cui_textarea(ui, "tv.hex.input", st->input, sizeof st->input,
                                    .placeholder = "在此粘贴或输入文本，例如：48 65 6C 6C 6F 或 Hello",
                                    .height = -1.0f, .min_height = 130.0f, .font = CUI_FONT_MONO, .width = CUI_FILL);
                if (r_in & CUI_CHANGED) rerun = true;
                tv_hex_status_line(ui, st->in_status,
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
            if (rerun) {
                tv_hex_run(st);
                cui_textarea_scroll_to(ui, "tv.hex.output", 0.0f);
            }

            /* 输出区 */
            cui_box(ui, .width = CUI_FILL, .height = CUI_GROW(1), .min_height = 220.0f, .radius = 10.0f, .border = 1,
                    .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 8) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                        .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "输出区", .font = CUI_FONT_MEDIUM, .size = 14.0f,
                             .color = CUI_COLOR_FOREGROUND, .nowrap = true);
                    cui_spacer(ui);
                    if (cui_button(ui, "复制结果", .size = CUI_SIZE_SM,
                                   .variant = CUI_BUTTON_OUTLINE, .icon = CUI_ICON_COPY)) {
                        if (st->output[0]) {
                            cui_set_clipboard_text(ui, st->output);
                            cui_toast(ui, "已复制转换结果", .tone = CUI_TONE_SUCCESS);
                        }
                    }
                }
                (void)cui_textarea(ui, "tv.hex.output", st->output, sizeof st->output,
                                   .placeholder = "转换结果将显示在这里…",
                                   .height = -1.0f, .min_height = 130.0f, .read_only = true,
                                   .font = CUI_FONT_MONO, .width = CUI_FILL);
                tv_hex_status_line(ui, st->out_status,
                                   st->out_err ? CUI_COLOR_DANGER : CUI_COLOR_SUCCESS);
            }

            cui_text(ui, "自动识别 HEX 与 ASCII · 输入即自动同步转换 · 支持含空格/换行的 HEX 串",
                     .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        }
    }
}
