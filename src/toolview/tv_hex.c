/* ============================================================================
 *  tv_hex.c —— HEX / ASCII 互转（仿 NoteSerial/frontend/Hex_Ascii/hex_ascii.html）
 * ----------------------------------------------------------------------------
 *  · 模式：智能识别 / HEX → ASCII / ASCII → HEX；输入、模式、编码或选项变化即时重算。
 *  · 字符编码（libiconv 1.19，默认 UTF-8）：HEX→ASCII 时把字节按所选编码解码为
 *    UTF-8 文本显示；ASCII→HEX 时把输入 UTF-8 文本按所选编码编码成字节再转 HEX。
 *    下拉选项按 VSCode 编码列表标注「编码名 代码」（如 `Western (Windows 1252)
 *    windows1252`），截图列表去重后 46 项 + UTF-8 / UTF-16 LE 共 48 项（见 k_encs）。
 *  · 自动识别：去掉空白后非空、偶数长度且全为 0-9 a-f A-F 视为 HEX，否则 ASCII。
 *  · HEX → ASCII：先按所选编码解码；输出时 0x09/0x0a/0x0d 保留真实字符，可打印
 *    字符原样显示，其余控制/不可打印字符显示为「·」；勾选「控制字符显示为转义符」时
 *    U+0000/07/08/09/0a/0b/0c/0d 显示 \0 \a \b \t \n \v \f \r（不计可打印）。
 *    错误：奇数长度 / 非 HEX 字符 / 该编码下无效字节序列。
 *  · ASCII → HEX：输出大写/小写、带空格/不带空格由选项控制；输入含所选编码无法
 *    表示的字符时报错。纯算法集中在本文件前部，便于自测。
 * ==========================================================================*/
#include "toolview_internal.h"

#include <errno.h>
#include <iconv.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------ */
/* 可选字符编码（iconv 名称）                                                */
/* ------------------------------------------------------------------------ */

typedef struct tv_hex_enc {
    const char *label;       /* 下拉显示名 */
    const char *iconv_name;  /* libiconv 编码名 */
} tv_hex_enc;

#define TV_HEX_ENC_COUNT 48
/* 选项文案与 VSCode 的编码选择列表一致（"名称 代码"），按截图顺序排列并去重：
 * 三张截图分别有 2 处/6 处重叠（CP866、CP1125；Windows1254、ISO8859-9、
 * CP857、Windows1258、GBK、GB18030），这里按代码去重后共 46 项；另补首部
 * VSCode 列表开头的 UTF-8 与 UTF-16 LE（默认 UTF-8），共 48 项。
 * 右侧为对应 libiconv 规范编码名（均已确认在 libiconv 1.19 别名表中）。 */
static const tv_hex_enc k_encs[TV_HEX_ENC_COUNT] = {
    /* Unicode（默认 UTF-8） */
    { "UTF-8  utf8",                               "UTF-8" },
    { "UTF-16 LE  utf16le",                        "UTF-16LE" },
    { "UTF-16 BE  utf16be",                        "UTF-16BE" },
    /* Western / DOS */
    { "Western (Windows 1252)  windows1252",       "CP1252" },
    { "Western (ISO 8859-1)  iso88591",            "ISO-8859-1" },
    { "Western (ISO 8859-3)  iso88593",            "ISO-8859-3" },
    { "Western (ISO 8859-15)  iso885915",          "ISO-8859-15" },
    { "Western (Mac Roman)  macroman",             "MACINTOSH" },
    { "DOS (CP 437)  cp437",                       "CP437" },
    /* Arabic / Baltic / Celtic */
    { "Arabic (Windows 1256)  windows1256",        "CP1256" },
    { "Arabic (ISO 8859-6)  iso88596",             "ISO-8859-6" },
    { "Baltic (Windows 1257)  windows1257",        "CP1257" },
    { "Baltic (ISO 8859-4)  iso88594",             "ISO-8859-4" },
    { "Celtic (ISO 8859-14)  iso885914",           "ISO-8859-14" },
    /* Central European */
    { "Central European (Windows 1250)  windows1250", "CP1250" },
    { "Central European (ISO 8859-2)  iso88592",    "ISO-8859-2" },
    { "Central European (CP 852)  cp852",          "CP852" },
    /* Cyrillic */
    { "Cyrillic (Windows 1251)  windows1251",      "CP1251" },
    { "Cyrillic (CP 866)  cp866",                  "CP866" },
    { "Cyrillic (CP 1125)  cp1125",                "CP1125" },
    { "Cyrillic (ISO 8859-5)  iso88595",           "ISO-8859-5" },
    { "Cyrillic (KOI8-R)  koi8r",                  "KOI8-R" },
    { "Cyrillic (KOI8-U)  koi8u",                  "KOI8-U" },
    /* Estonian / Greek / Hebrew / Nordic / Romanian */
    { "Estonian (ISO 8859-13)  iso885913",         "ISO-8859-13" },
    { "Greek (Windows 1253)  windows1253",         "CP1253" },
    { "Greek (ISO 8859-7)  iso88597",              "ISO-8859-7" },
    { "Hebrew (Windows 1255)  windows1255",        "CP1255" },
    { "Hebrew (ISO 8859-8)  iso88598",             "ISO-8859-8" },
    { "Nordic (ISO 8859-10)  iso885910",           "ISO-8859-10" },
    { "Romanian (ISO 8859-16)  iso885916",         "ISO-8859-16" },
    /* Turkish / Vietnamese */
    { "Turkish (Windows 1254)  windows1254",       "CP1254" },
    { "Turkish (ISO 8859-9)  iso88599",            "ISO-8859-9" },
    { "Turkish (CP 857)  cp857",                   "CP857" },
    { "Vietnamese (Windows 1258)  windows1258",    "CP1258" },
    /* Chinese */
    { "Simplified Chinese (GBK)  gbk",             "GBK" },
    { "Simplified Chinese (GB18030)  gb18030",     "GB18030" },
    { "Traditional Chinese (Big5)  cp950",         "CP950" },
    { "Traditional Chinese (Big5-HKSCS)  big5hkscs", "BIG5-HKSCS" },
    /* Japanese / Korean */
    { "Japanese (Shift JIS)  shiftjis",            "SHIFT_JIS" },
    { "Japanese (EUC-JP)  eucjp",                  "EUC-JP" },
    { "Korean (EUC-KR)  euckr",                    "EUC-KR" },
    /* Thai / Latin-Thai */
    { "Thai (Windows 874)  windows874",            "CP874" },
    { "Latin/Thai (ISO 8859-11)  iso885911",       "ISO-8859-11" },
    /* 其余 KOI8 / Chinese / DOS */
    { "Cyrillic (KOI8-RU)  koi8ru",                "KOI8-RU" },
    { "Tajik (KOI8-T)  koi8t",                     "KOI8-T" },
    { "Simplified Chinese (GB 2312)  gb2312",      "GB2312" },
    { "Nordic DOS (CP 865)  cp865",                "CP865" },
    { "Western European DOS (CP 850)  cp850",      "CP850" },
};

/* ------------------------------------------------------------------------ */
/* 输出缓冲（截断保护）                                                      */
/* ------------------------------------------------------------------------ */

typedef struct tv_hex_out {
    char *buf;
    size_t cap;
    size_t len;
    bool overflow;
} tv_hex_out;

static void tv_hex_out_ch(tv_hex_out *o, char c) {
    if (o->len + 1 < o->cap) {
        o->buf[o->len++] = c;
        o->buf[o->len] = 0;
    } else {
        o->overflow = true;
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

/* 校验并解析 HEX 文本为字节。返回 0 成功；1 奇数长度；2 含非 HEX 字符。 */
static int tv_hex_parse(const char *src, unsigned char *bytes, size_t byte_cap, size_t *nbytes) {
    size_t compact = 0;
    bool bad = false;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        if (tv_hex_space(*p)) continue;
        compact++;
        if (!tv_hex_is_hex(*p)) bad = true;
    }
    if (compact % 2 != 0) return 1;
    if (bad || compact == 0) return 2;
    size_t n = 0;
    int hi = -1;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        if (tv_hex_space(*p)) continue;
        int d = tv_hex_digit(*p);
        if (hi < 0) {
            hi = d;
            continue;
        }
        if (n < byte_cap) bytes[n++] = (unsigned char)((hi << 4) | d);
        hi = -1;
    }
    if (nbytes) *nbytes = n;
    return 0;
}

/* 用 libiconv 把字节按 encoding 解码为 UTF-8。
 * 返回 0 成功；-1 不支持的编码；-2 输入含无效字节序列；-3 输出溢出；-4 其他错误。 */
static int tv_hex_decode_text(const unsigned char *bytes, size_t nbytes, const char *encoding,
                              char *out, size_t outcap, size_t *outlen) {
    iconv_t cd = iconv_open("UTF-8", encoding);
    if (cd == (iconv_t)(-1)) return -1;
    tv_hex_out o = { out, outcap, 0, false };
    if (outcap) out[0] = 0;
    char *inp = (char *)bytes;
    size_t inleft = nbytes;
    bool flushing = false;
    int result = 0;
    for (;;) {
        char chunk[512];
        char *outp = chunk;
        size_t outleft = sizeof chunk;
        errno = 0;
        size_t rc = iconv(cd, flushing ? NULL : &inp, flushing ? NULL : &inleft,
                          &outp, &outleft);
        size_t produced = sizeof chunk - outleft;
        for (size_t i = 0; i < produced; i++) tv_hex_out_ch(&o, chunk[i]);
        if (o.overflow) {
            result = -3;
            break;
        }
        if (rc == (size_t)-1) {
            if (errno == E2BIG) continue;
            result = (errno == EILSEQ || errno == EINVAL) ? -2 : -4;
            break;
        }
        if (flushing) break;
        if (inleft == 0) {
            flushing = true;
            continue;
        }
    }
    iconv_close(cd);
    if (result == 0 && outlen) *outlen = o.len;
    return result;
}

/* 从 UTF-8 解一个码点（有界；非法序列退化为单字节）。返回消费的字节数。 */
static int tv_hex_decode_utf8(const unsigned char *p, size_t avail, unsigned *cp_out) {
    unsigned c = p[0];
    if (c < 0x80) {
        *cp_out = c;
        return 1;
    }
    if ((c & 0xE0) == 0xC0 && avail >= 2 && (p[1] & 0xC0) == 0x80) {
        unsigned cp = ((c & 0x1F) << 6) | (p[1] & 0x3F);
        if (cp >= 0x80) {
            *cp_out = cp;
            return 2;
        }
    } else if ((c & 0xF0) == 0xE0 && avail >= 3 &&
               (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        unsigned cp = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        if (cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF)) {
            *cp_out = cp;
            return 3;
        }
    } else if ((c & 0xF8) == 0xF0 && avail >= 4 &&
               (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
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

static const char *tv_hex_esc_for(unsigned cp) {
    switch (cp) {
        case 0x00: return "\\0";
        case 0x07: return "\\a";
        case 0x08: return "\\b";
        case 0x09: return "\\t";
        case 0x0A: return "\\n";
        case 0x0B: return "\\v";
        case 0x0C: return "\\f";
        case 0x0D: return "\\r";
        default: return NULL;
    }
}

/* 把 iconv 解码出的 UTF-8 文本按显示选项渲染：转义控制字符 / 保留 tab LF CR /
 * 其余控制与不可打印字符显示「·」。输出可打印字符数并标记是否出现不可打印。 */
static void tv_hex_render_text(const char *decoded, size_t dlen, bool escape,
                               char *out, size_t outcap, int *printable_out,
                               bool *had_unprintable) {
    tv_hex_out o = { out, outcap, 0, false };
    if (outcap) out[0] = 0;
    int printable = 0;
    bool unp = false;
    const unsigned char *p = (const unsigned char *)decoded;
    const unsigned char *end = p + dlen;
    while (p < end) {
        unsigned cp = 0;
        int used = tv_hex_decode_utf8(p, (size_t)(end - p), &cp);
        if (escape) {
            const char *esc = tv_hex_esc_for(cp);
            if (esc) {
                tv_hex_out_str(&o, esc);
                unp = true;
                p += used;
                continue;
            }
        }
        if (cp == 0x09 || cp == 0x0A || cp == 0x0D) {
            tv_hex_out_ch(&o, (char)cp);
            printable++;
        } else if (cp >= 0x20 && cp != 0x7F && !(cp >= 0x80 && cp <= 0x9F)) {
            tv_hex_out_utf8(&o, cp);
            printable++;
        } else {
            tv_hex_out_utf8(&o, 0x00B7);   /* · */
            unp = true;
        }
        p += used;
    }
    if (printable_out) *printable_out = printable;
    if (had_unprintable) *had_unprintable = unp;
}

/* 向 HEX 输出追加一个字节（按 upper/spaced 控制大小写与空格）。 */
static void tv_hex_emit_byte(tv_hex_out *o, unsigned b, bool upper, bool spaced, int index) {
    if (spaced && index > 0) tv_hex_out_ch(o, ' ');
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    tv_hex_out_ch(o, digits[(b >> 4) & 0x0F]);
    tv_hex_out_ch(o, digits[b & 0x0F]);
}

/* 用 libiconv 把输入 UTF-8 文本按 encoding 编码为字节流并直接格式化为 HEX。
 * 返回 0 成功；-1 不支持的编码；-2 含无法表示的字符；-3 输出溢出；-4 其他错误。 */
static int tv_hex_encode_hex(const char *src, const char *encoding, bool upper, bool spaced,
                             char *out, size_t outcap, int *nbytes_out) {
    iconv_t cd = iconv_open(encoding, "UTF-8");
    if (cd == (iconv_t)(-1)) return -1;
    tv_hex_out o = { out, outcap, 0, false };
    if (outcap) out[0] = 0;
    char *inp = (char *)src;
    size_t inleft = strlen(src);
    bool flushing = false;
    int result = 0;
    int nbytes = 0;
    for (;;) {
        char chunk[512];
        char *outp = chunk;
        size_t outleft = sizeof chunk;
        errno = 0;
        size_t rc = iconv(cd, flushing ? NULL : &inp, flushing ? NULL : &inleft,
                          &outp, &outleft);
        size_t produced = sizeof chunk - outleft;
        for (size_t i = 0; i < produced; i++) {
            tv_hex_emit_byte(&o, (unsigned char)chunk[i], upper, spaced, nbytes++);
            if (o.overflow) break;
        }
        if (o.overflow) {
            result = -3;
            break;
        }
        if (rc == (size_t)-1) {
            if (errno == E2BIG) continue;
            result = (errno == EILSEQ || errno == EINVAL) ? -2 : -4;
            break;
        }
        if (flushing) break;
        if (inleft == 0) {
            flushing = true;
            continue;
        }
    }
    iconv_close(cd);
    if (result == 0 && nbytes_out) *nbytes_out = nbytes;
    return result;
}

/* 按当前状态重算输出与状态行（对应 HTML 的 run()，编码经 libiconv）。 */
static void tv_hex_run(tv_hex_state *st) {
    if (!st) return;
    st->in_status[0] = 0;
    st->out_status[0] = 0;
    st->in_err = false;
    st->out_err = false;
    if (st->encoding < 0 || st->encoding >= TV_HEX_ENC_COUNT) st->encoding = 0;
    const char *enc = k_encs[st->encoding].iconv_name;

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
        unsigned char bytes[TV_HEX_INPUT_CAP / 2];
        size_t nbytes = 0;
        int perr = tv_hex_parse(st->input, bytes, sizeof bytes, &nbytes);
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
        int derr = tv_hex_decode_text(bytes, nbytes, enc, st->decoded, sizeof st->decoded, &dlen);
        if (derr) {
            st->output[0] = 0;
            st->out_err = true;
            if (derr == -1)
                snprintf(st->out_status, sizeof st->out_status,
                         "不支持的字符编码：%s。", enc);
            else if (derr == -2)
                snprintf(st->out_status, sizeof st->out_status,
                         "按 %s 解码失败：输入含无效的 %s 字节序列。", enc, enc);
            else if (derr == -3)
                snprintf(st->out_status, sizeof st->out_status, "解码结果超过缓冲区上限。");
            else
                snprintf(st->out_status, sizeof st->out_status, "按 %s 解码失败。", enc);
            return;
        }
        int printable = 0;
        bool unp = false;
        tv_hex_render_text(st->decoded, dlen, st->escape, st->output, sizeof st->output,
                           &printable, &unp);
        if (unp)
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。（不可打印字符以 · 显示）",
                     (int)nbytes, printable);
        else
            snprintf(st->out_status, sizeof st->out_status,
                     "共 %d 字节，可打印 %d 个。", (int)nbytes, printable);
    } else {
        int nbytes = 0;
        int eerr = tv_hex_encode_hex(st->input, enc, st->upper, st->spaced,
                                     st->output, sizeof st->output, &nbytes);
        if (eerr) {
            st->output[0] = 0;
            st->out_err = true;
            if (eerr == -1)
                snprintf(st->out_status, sizeof st->out_status,
                         "不支持的字符编码：%s。", enc);
            else if (eerr == -2)
                snprintf(st->out_status, sizeof st->out_status,
                         "按 %s 编码失败：输入含无法用 %s 表示的字符。", enc, enc);
            else if (eerr == -3)
                snprintf(st->out_status, sizeof st->out_status, "HEX 输出超过缓冲区上限。");
            else
                snprintf(st->out_status, sizeof st->out_status, "按 %s 编码失败。", enc);
            return;
        }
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

            /* 选项 + 字符编码（同一行：选项靠左，编码选择靠右） */
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 18,
                    .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (cui_checkbox(ui, "HEX 输出大写", &st->upper)) rerun = true;
                if (cui_checkbox(ui, "HEX 输出带空格", &st->spaced)) rerun = true;
                if (cui_checkbox(ui, "控制字符显示为转义符", &st->escape)) rerun = true;
                cui_spacer(ui);
                cui_text(ui, "字符编码：", .size = 12.0f,
                         .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                const char *labels[TV_HEX_ENC_COUNT];
                for (int i = 0; i < TV_HEX_ENC_COUNT; i++) labels[i] = k_encs[i].label;
                int enc = st->encoding;
                if (enc < 0 || enc >= TV_HEX_ENC_COUNT) enc = 0;
                if (cui_select(ui, "tv.hex.encoding", labels, TV_HEX_ENC_COUNT, &enc,
                               .width = CUI_PX(320.0f))) {
                    if (enc != st->encoding) {
                        st->encoding = enc;
                        rerun = true;
                    }
                }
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
