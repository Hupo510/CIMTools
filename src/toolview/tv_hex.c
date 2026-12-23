/* ============================================================================
 *  tv_hex.c —— HEX / ASCII 互转（仿 NoteSerial/frontend/Hex_Ascii/hex_ascii.html）
 * ----------------------------------------------------------------------------
 *  · 模式：智能识别 / HEX → ASCII / ASCII → HEX；输入、模式或选项变化即时重算。
 *  · 自动识别：去掉空白后非空、偶数长度且全为 0-9 a-f A-F 视为 HEX，否则 ASCII。
 *  · HEX → ASCII：字节 0x09/0x0a/0x0d 保留为真实字符；可打印字节 0x20..0x7e
 *    原样显示（0x80..0xff 按对应 Unicode 码点 UTF-8 输出）；其余显示为「·」；
 *    勾选「控制字符显示为转义符」时 0x00/07/08/09/0a/0b/0c/0d 显示 \0 \a \b
 *    \t \n \v \f \r（且不计入可打印数）。错误：奇数长度 / 非 HEX 字符。
 *  · ASCII → HEX：按原 JS 规则逐码点：码点 <= 0xFF 输出单字节，> 0xFF 按 UTF-8
 *    拆成多字节；输出可选大写与小写、带空格或不带空格。
 *  · 界面：模式分段控件 + 三个选项 + 输入区（清空/粘贴）+ 输出区（复制结果），
 *    状态行与 HTML 一致；纯算法集中在本文件前部，便于自测。
 * ==========================================================================*/
#include "toolview_internal.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------ */
/* 输出缓冲（截断保护）                                                      */
/* ------------------------------------------------------------------------ */

typedef struct tv_hex_out {
    char *buf;
    size_t cap;
    size_t len;
} tv_hex_out;

static void tv_hex_out_ch(tv_hex_out *o, char c) {
    if (o->len + 1 < o->cap) {
        o->buf[o->len++] = c;
        o->buf[o->len] = 0;
    }
}

static void tv_hex_out_str(tv_hex_out *o, const char *s) {
    while (s && *s) tv_hex_out_ch(o, *s++);
}

/* 按 Unicode 码点输出 UTF-8。 */
static void tv_hex_out_utf8(tv_hex_out *o, unsigned cp) {
    if (cp < 0x80) {
        tv_hex_out_ch(o, (char)cp);
    } else if (cp < 0x800) {
        tv_hex_out_ch(o, (char)(0xC0 | (cp >> 6)));
        tv_hex_out_ch(o, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        tv_hex_out_ch(o, (char)(0xE0 | (cp >> 12)));
        tv_hex_out_ch(o, (char)(0x80 | ((cp >> 6) & 0x3F)));
        tv_hex_out_ch(o, (char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        tv_hex_out_ch(o, (char)(0xF0 | (cp >> 18)));
        tv_hex_out_ch(o, (char)(0x80 | ((cp >> 12) & 0x3F)));
        tv_hex_out_ch(o, (char)(0x80 | ((cp >> 6) & 0x3F)));
        tv_hex_out_ch(o, (char)(0x80 | (cp & 0x3F)));
    }
}

/* ------------------------------------------------------------------------ */
/* 算法                                                                      */
/* ------------------------------------------------------------------------ */

static bool tv_hex_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static bool tv_hex_is_hex(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int tv_hex_digit(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 字符串是否「看起来像 HEX」：去空白后非空、偶数长度且全是十六进制字符。 */
static bool tv_hex_looks_like_hex(const char *s) {
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (tv_hex_space(*p)) continue;
        if (!tv_hex_is_hex(*p)) return false;
        n++;
    }
    return n > 0 && (n % 2) == 0;
}

/* 是否只含空白（对应 JS `raw.trim() === ""`）。 */
static bool tv_hex_is_blank(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (!tv_hex_space(*p)) return false;
    }
    return true;
}

/* HEX 文本 → ASCII 文本。
 * 返回 0 成功；1 奇数长度错误；2 含非 HEX 字符错误。
 * 成功时 *total_out 为字节数，*printable_out 为可打印数。 */
static int tv_hex_h2a(const char *src, bool escape, char *out, size_t outcap,
                      int *total_out, int *printable_out) {
    size_t compact = 0;
    bool bad = false;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        if (tv_hex_space(*p)) continue;
        compact++;
        if (!tv_hex_is_hex(*p)) bad = true;
    }
    if (compact % 2 != 0) {
        if (out && outcap) out[0] = 0;
        return 1;
    }
    if (bad || compact == 0) {
        if (out && outcap) out[0] = 0;
        return 2;
    }

    tv_hex_out o = { out, outcap, 0 };
    if (outcap) out[0] = 0;
    int total = 0, printable = 0;
    int hi = -1;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        if (tv_hex_space(*p)) continue;
        int d = tv_hex_digit(*p);
        if (hi < 0) {
            hi = d;
            continue;
        }
        unsigned b = (unsigned)((hi << 4) | d);
        hi = -1;
        total++;
        if (escape) {
            const char *esc = NULL;
            switch (b) {
                case 0x00: esc = "\\0"; break;
                case 0x07: esc = "\\a"; break;
                case 0x08: esc = "\\b"; break;
                case 0x09: esc = "\\t"; break;
                case 0x0A: esc = "\\n"; break;
                case 0x0B: esc = "\\v"; break;
                case 0x0C: esc = "\\f"; break;
                case 0x0D: esc = "\\r"; break;
                default: break;
            }
            if (esc) {
                tv_hex_out_str(&o, esc);
                continue;
            }
        }
        if (b == 0x09 || b == 0x0A || b == 0x0D) {
            tv_hex_out_ch(&o, (char)b);
            printable++;
        } else if (b >= 0x20 && b != 0x7F) {
            /* JS String.fromCharCode(b)：0x80..0xff 为对应 Unicode 码点，按 UTF-8 输出 */
            tv_hex_out_utf8(&o, b);
            printable++;
        } else {
            tv_hex_out_utf8(&o, 0x00B7);   /* · */
        }
    }
    if (total_out) *total_out = total;
    if (printable_out) *printable_out = printable;
    return 0;
}

/* 向 HEX 输出追加一个字节（按 upper/spaced 控制大小写与空格）。 */
static void tv_hex_emit_byte(tv_hex_out *o, unsigned b, bool upper, bool spaced, int index) {
    if (spaced && index > 0) tv_hex_out_ch(o, ' ');
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    tv_hex_out_ch(o, digits[(b >> 4) & 0x0F]);
    tv_hex_out_ch(o, digits[b & 0x0F]);
}

/* 从 UTF-8 解一个码点；非法序列退化为单字节。返回消费的字节数。 */
static int tv_hex_decode_utf8(const unsigned char *p, unsigned *cp_out) {
    unsigned c = p[0];
    if (c < 0x80) {
        *cp_out = c;
        return 1;
    }
    if ((c & 0xE0) == 0xC0 && p[1] && (p[1] & 0xC0) == 0x80) {
        unsigned cp = ((c & 0x1F) << 6) | (p[1] & 0x3F);
        if (cp >= 0x80) {
            *cp_out = cp;
            return 2;
        }
    } else if ((c & 0xF0) == 0xE0 && p[1] && (p[1] & 0xC0) == 0x80 &&
               p[2] && (p[2] & 0xC0) == 0x80) {
        unsigned cp = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        if (cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF)) {
            *cp_out = cp;
            return 3;
        }
    } else if ((c & 0xF8) == 0xF0 && p[1] && (p[1] & 0xC0) == 0x80 &&
               p[2] && (p[2] & 0xC0) == 0x80 && p[3] && (p[3] & 0xC0) == 0x80) {
        unsigned cp = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) |
                      ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        if (cp >= 0x10000 && cp <= 0x10FFFF) {
            *cp_out = cp;
            return 4;
        }
    }
    *cp_out = c;
    return 1;
}

/* ASCII 文本 → HEX 文本：码点 <= 0xFF 输出单字节，> 0xFF 按 UTF-8 拆成多字节。 */
static void tv_hex_a2h(const char *src, bool upper, bool spaced, char *out, size_t outcap,
                       int *bytes_out) {
    tv_hex_out o = { out, outcap, 0 };
    if (outcap) out[0] = 0;
    int nbytes = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p) {
        unsigned cp = 0;
        int used = tv_hex_decode_utf8(p, &cp);
        if (cp <= 0xFF) {
            tv_hex_emit_byte(&o, cp & 0xFF, upper, spaced, nbytes++);
        } else {
            unsigned char utf8[4];
            int n = 0;
            if (cp < 0x800) {
                utf8[n++] = (unsigned char)(0xC0 | (cp >> 6));
                utf8[n++] = (unsigned char)(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                utf8[n++] = (unsigned char)(0xE0 | (cp >> 12));
                utf8[n++] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
                utf8[n++] = (unsigned char)(0x80 | (cp & 0x3F));
            } else {
                utf8[n++] = (unsigned char)(0xF0 | (cp >> 18));
                utf8[n++] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
                utf8[n++] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
                utf8[n++] = (unsigned char)(0x80 | (cp & 0x3F));
            }
            for (int i = 0; i < n; i++) tv_hex_emit_byte(&o, utf8[i], upper, spaced, nbytes++);
        }
        p += used;
    }
    if (bytes_out) *bytes_out = nbytes;
}

/* 按当前状态重算输出与状态行（对应 HTML 的 run()）。 */
static void tv_hex_run(tv_hex_state *st) {
    if (!st) return;
    st->in_status[0] = 0;
    st->out_status[0] = 0;
    st->in_err = false;
    st->out_err = false;

    int resolved;
    if (st->mode == 1) resolved = 1;
    else if (st->mode == 2) resolved = 2;
    else resolved = tv_hex_looks_like_hex(st->input) ? 1 : 2;

    snprintf(st->mode_label, sizeof st->mode_label, "%s（%s）",
             resolved == 1 ? "HEX → ASCII" : "ASCII → HEX",
             st->mode == 0 ? "自动识别" : "手动");

    if (tv_hex_is_blank(st->input)) {
        st->output[0] = 0;
        return;
    }

    if (resolved == 1) {
        int total = 0, printable = 0;
        int err = tv_hex_h2a(st->input, st->escape, st->output, sizeof st->output,
                             &total, &printable);
        if (err) {
            st->output[0] = 0;
            st->out_err = true;
            st->in_err = true;
            snprintf(st->out_status, sizeof st->out_status, "%s",
                     err == 1 ? "HEX 长度必须为偶数（每两个字符表示一个字节）。"
                              : "输入包含非 HEX 字符（仅允许 0-9 a-f A-F）。");
            snprintf(st->in_status, sizeof st->in_status, "%s",
                     "提示：输入疑似 HEX 但格式有误，已切换为 HEX→ASCII 解析。");
        } else if (total != printable) {
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。（不可打印字符以 · 显示）", total, printable);
        } else {
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。", total, printable);
        }
    } else {
        int nbytes = 0;
        tv_hex_a2h(st->input, st->upper, st->spaced, st->output, sizeof st->output, &nbytes);
        snprintf(st->out_status, sizeof st->out_status, "共 %d 字节。", nbytes);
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
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT,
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

            /* 选项 */
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 18,
                    .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (cui_checkbox(ui, "HEX 输出大写", &st->upper)) rerun = true;
                if (cui_checkbox(ui, "HEX 输出带空格", &st->spaced)) rerun = true;
                if (cui_checkbox(ui, "控制字符显示为转义符", &st->escape)) rerun = true;
            }

            /* 输入区 */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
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
                                    .height = 150.0f, .font = CUI_FONT_MONO, .width = CUI_FILL);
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
            if (rerun) tv_hex_run(st);

            /* 输出区 */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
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
                                   .height = 150.0f, .read_only = true,
                                   .font = CUI_FONT_MONO, .width = CUI_FILL);
                tv_hex_status_line(ui, st->out_status,
                                   st->out_err ? CUI_COLOR_DANGER : CUI_COLOR_SUCCESS);
            }

            cui_text(ui, "自动识别 HEX 与 ASCII · 输入即自动同步转换 · 支持含空格/换行的 HEX 串",
                     .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = false);
        }
    }
}
