/* ============================================================================
 *  char_encoding.c —— 共享字符编码列表与字节/文本编解码工具（libiconv 1.19）
 * ----------------------------------------------------------------------------
 *  · 编码列表按 VSCode 编码列表截图标注并去重：三张截图分别有 2 处/6 处重叠
 *    （CP866、CP1125；Windows1254、ISO8859-9、CP857、Windows1258、GBK、GB18030），
 *    按代码去重后 46 项；另补 VSCode 列表开头的 UTF-8 与 UTF-16 LE（默认 UTF-8），
 *    共 48 项。下拉只显示编码名称，不重复 VSCode 短代码；右侧为对应 libiconv
 *    规范编码名（均在 libiconv 1.19 别名表中）。
 *  · 编解码均通过 iconv_open 流式处理并自行 NUL 结尾；错误区分不支持的编码、
 *    无效/无法表示的字符序列、输出缓冲区不足。
 * ==========================================================================*/
#include "char_encoding.h"

#include <errno.h>
#include <iconv.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------ */
/* 编码列表                                                                  */
/* ------------------------------------------------------------------------ */

const ce_encoding_entry ce_encodings[CE_ENCODING_COUNT] = {
    /* Unicode（默认 UTF-8） */
    { "UTF-8", "UTF-8" },
    { "UTF-16 LE", "UTF-16LE" },
    { "UTF-16 BE", "UTF-16BE" },
    /* Western / DOS */
    { "Western (Windows 1252)", "CP1252" },
    { "Western (ISO 8859-1)", "ISO-8859-1" },
    { "Western (ISO 8859-3)", "ISO-8859-3" },
    { "Western (ISO 8859-15)", "ISO-8859-15" },
    { "Western (Mac Roman)", "MACINTOSH" },
    { "DOS (CP 437)", "CP437" },
    /* Arabic / Baltic / Celtic */
    { "Arabic (Windows 1256)", "CP1256" },
    { "Arabic (ISO 8859-6)", "ISO-8859-6" },
    { "Baltic (Windows 1257)", "CP1257" },
    { "Baltic (ISO 8859-4)", "ISO-8859-4" },
    { "Celtic (ISO 8859-14)", "ISO-8859-14" },
    /* Central European */
    { "Central European (Windows 1250)", "CP1250" },
    { "Central European (ISO 8859-2)", "ISO-8859-2" },
    { "Central European (CP 852)", "CP852" },
    /* Cyrillic */
    { "Cyrillic (Windows 1251)", "CP1251" },
    { "Cyrillic (CP 866)", "CP866" },
    { "Cyrillic (CP 1125)", "CP1125" },
    { "Cyrillic (ISO 8859-5)", "ISO-8859-5" },
    { "Cyrillic (KOI8-R)", "KOI8-R" },
    { "Cyrillic (KOI8-U)", "KOI8-U" },
    /* Estonian / Greek / Hebrew / Nordic / Romanian */
    { "Estonian (ISO 8859-13)", "ISO-8859-13" },
    { "Greek (Windows 1253)", "CP1253" },
    { "Greek (ISO 8859-7)", "ISO-8859-7" },
    { "Hebrew (Windows 1255)", "CP1255" },
    { "Hebrew (ISO 8859-8)", "ISO-8859-8" },
    { "Nordic (ISO 8859-10)", "ISO-8859-10" },
    { "Romanian (ISO 8859-16)", "ISO-8859-16" },
    /* Turkish / Vietnamese */
    { "Turkish (Windows 1254)", "CP1254" },
    { "Turkish (ISO 8859-9)", "ISO-8859-9" },
    { "Turkish (CP 857)", "CP857" },
    { "Vietnamese (Windows 1258)", "CP1258" },
    /* Chinese */
    { "Simplified Chinese (GBK)", "GBK" },
    { "Simplified Chinese (GB18030)", "GB18030" },
    { "Traditional Chinese (Big5)", "CP950" },
    { "Traditional Chinese (Big5-HKSCS)", "BIG5-HKSCS" },
    /* Japanese / Korean */
    { "Japanese (Shift JIS)", "SHIFT_JIS" },
    { "Japanese (EUC-JP)", "EUC-JP" },
    { "Korean (EUC-KR)", "EUC-KR" },
    /* Thai / Latin-Thai */
    { "Thai (Windows 874)", "CP874" },
    { "Latin/Thai (ISO 8859-11)", "ISO-8859-11" },
    /* 其余 KOI8 / Chinese / DOS */
    { "Cyrillic (KOI8-RU)", "KOI8-RU" },
    { "Tajik (KOI8-T)", "KOI8-T" },
    { "Simplified Chinese (GB 2312)", "GB2312" },
    { "Nordic DOS (CP 865)", "CP865" },
    { "Western European DOS (CP 850)", "CP850" },
};

const char *ce_encoding_label(int index) {
    if (index < 0 || index >= CE_ENCODING_COUNT) index = 0;
    return ce_encodings[index].label;
}

const char *ce_encoding_iconv_name(int index) {
    if (index < 0 || index >= CE_ENCODING_COUNT) index = 0;
    return ce_encodings[index].iconv_name;
}

bool ce_encoding_select(cui_ctx *ui, const char *id, int *index, cui_size width) {
    if (!ui || !index) return false;
    const char *labels[CE_ENCODING_COUNT];
    for (int i = 0; i < CE_ENCODING_COUNT; i++) labels[i] = ce_encodings[i].label;
    int cur = (*index >= 0 && *index < CE_ENCODING_COUNT) ? *index : 0;
    int out = cur;
    if (cui_select(ui, id, labels, CE_ENCODING_COUNT, &out, .width = width) &&
        out >= 0 && out < CE_ENCODING_COUNT) {
        if (out != *index) {
            *index = out;
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------------ */
/* 输出缓冲（截断保护）                                                      */
/* ------------------------------------------------------------------------ */

typedef struct ce_out {
    char *buf;
    size_t cap;
    size_t len;
    bool overflow;
} ce_out;

static void ce_out_ch(ce_out *o, char c) {
    if (o->cap > 0 && o->len + 1 < o->cap) {
        o->buf[o->len++] = c;
        o->buf[o->len] = 0;
    } else {
        o->overflow = true;
    }
}

static void ce_out_str(ce_out *o, const char *s) {
    while (s && *s) ce_out_ch(o, *s++);
}

static void ce_out_utf8(ce_out *o, unsigned cp) {
    if (cp < 0x80) {
        ce_out_ch(o, (char)cp);
    } else if (cp < 0x800) {
        ce_out_ch(o, (char)(0xC0 | (cp >> 6)));
        ce_out_ch(o, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        ce_out_ch(o, (char)(0xE0 | (cp >> 12)));
        ce_out_ch(o, (char)(0x80 | ((cp >> 6) & 0x3F)));
        ce_out_ch(o, (char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        ce_out_ch(o, (char)(0xF0 | (cp >> 18)));
        ce_out_ch(o, (char)(0x80 | ((cp >> 12) & 0x3F)));
        ce_out_ch(o, (char)(0x80 | ((cp >> 6) & 0x3F)));
        ce_out_ch(o, (char)(0x80 | (cp & 0x3F)));
    }
}

/* ------------------------------------------------------------------------ */
/* 字符/空白/HEX 判断与格式化                                                */
/* ------------------------------------------------------------------------ */

bool ce_is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

bool ce_is_blank(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) {
        if (!ce_is_space(*p)) return false;
    }
    return true;
}

static bool ce_is_hex(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int ce_hex_digit(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool ce_looks_like_hex(const char *s) {
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p++) {
        if (ce_is_space(*p)) continue;
        if (!ce_is_hex(*p)) return false;
        n++;
    }
    return n > 0 && (n % 2) == 0;
}

int ce_hex_parse(const char *src, uint8_t *bytes, size_t byte_cap, size_t *nbytes) {
    if (nbytes) *nbytes = 0;
    if (!src) return 2;
    size_t compact = 0;
    bool bad = false;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        if (ce_is_space(*p)) continue;
        compact++;
        if (!ce_is_hex(*p)) bad = true;
    }
    if (compact % 2 != 0) return 1;
    if (bad || compact == 0) return 2;
    size_t n = 0;
    int hi = -1;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        if (ce_is_space(*p)) continue;
        int d = ce_hex_digit(*p);
        if (hi < 0) {
            hi = d;
            continue;
        }
        if (n < byte_cap && bytes) bytes[n++] = (uint8_t)((hi << 4) | d);
        hi = -1;
    }
    if (nbytes) *nbytes = n;
    return 0;
}

bool ce_hex_format(const uint8_t *bytes, size_t nbytes, bool upper, bool spaced,
                   char *out, size_t outcap) {
    if (!out || outcap == 0) return false;
    out[0] = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    ce_out o = { out, outcap, 0, false };
    for (size_t i = 0; i < nbytes; i++) {
        if (spaced && i > 0) ce_out_ch(&o, ' ');
        unsigned b = bytes ? bytes[i] : 0;
        ce_out_ch(&o, digits[(b >> 4) & 0x0F]);
        ce_out_ch(&o, digits[b & 0x0F]);
    }
    return !o.overflow;
}

/* ------------------------------------------------------------------------ */
/* Base64 算法                                                               */
/* ------------------------------------------------------------------------ */

static int ce_b64_value(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* 去掉空白后是否像规范 Base64（自动识别用；无显式填充要求长度 >= 8 且为 4 的倍数）。 */
bool ce_looks_like_base64(const char *s) {
    if (!s) return false;
    size_t len = 0;
    int pad = 0;
    bool pad_started = false;
    /* 无显式 = 时只凭纯字母很容易把英文单词误判为 Base64（如 "Hello AES" 去空白
     * 后是 8 个 Base64 字母）；此时要求出现数字或 + / 才自动识别，纯字母串交给
     * ASCII（手动选择 Base64 输入仍可正常解码）。 */
    bool has_marker = false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (ce_is_space(*p)) continue;
        if (*p == '=') {
            pad_started = true;
            if (++pad > 2) return false;
            len++;
            continue;
        }
        if (pad_started) return false;
        int v = ce_b64_value(*p);
        if (v < 0) return false;
        if ((*p >= '0' && *p <= '9') || *p == '+' || *p == '/') has_marker = true;
        len++;
    }
    if (len == 0) return false;
    if (pad > 0) return len % 4 == 0;
    return has_marker && len >= 8 && len % 4 == 0;
}

/* Base64 解码（忽略空白）。返回 0 成功；1 非法字符；2 长度/填充非法；3 输出溢出。 */
int ce_base64_decode(const char *src, uint8_t *out, size_t outcap, size_t *outlen) {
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
            int v = ce_b64_value(*p);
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
bool ce_base64_encode(const uint8_t *bytes, size_t nbytes, char *out, size_t outcap) {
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
/* libiconv 编解码                                                           */
/* ------------------------------------------------------------------------ */

int ce_decode_bytes(const uint8_t *bytes, size_t nbytes, int encoding,
                    char *out, size_t outcap, size_t *outlen) {
    if (outlen) *outlen = 0;
    if (!out || outcap == 0) return CE_ERR_OVERFLOW;
    out[0] = 0;
    const char *enc = ce_encoding_iconv_name(encoding);
    iconv_t cd = iconv_open("UTF-8", enc);
    if (cd == (iconv_t)(-1)) return CE_ERR_ENCODING;
    ce_out o = { out, outcap, 0, false };
    char *inp = (char *)(bytes ? bytes : (const uint8_t *)"");
    size_t inleft = bytes ? nbytes : 0;
    bool flushing = false;
    int result = CE_OK;
    for (;;) {
        char chunk[512];
        char *outp = chunk;
        size_t outleft = sizeof chunk;
        errno = 0;
        size_t rc = iconv(cd, flushing ? NULL : &inp, flushing ? NULL : &inleft,
                          &outp, &outleft);
        size_t produced = sizeof chunk - outleft;
        for (size_t i = 0; i < produced; i++) ce_out_ch(&o, chunk[i]);
        if (o.overflow) {
            result = CE_ERR_OVERFLOW;
            break;
        }
        if (rc == (size_t)-1) {
            if (errno == E2BIG) continue;
            result = (errno == EILSEQ || errno == EINVAL) ? CE_ERR_INVALID : CE_ERR_OTHER;
            break;
        }
        if (flushing) break;
        if (inleft == 0) {
            flushing = true;
            continue;
        }
    }
    iconv_close(cd);
    if (result == CE_OK && outlen) *outlen = o.len;
    return result;
}

int ce_encode_text(const char *utf8, size_t utf8_len, int encoding,
                   uint8_t *out, size_t outcap, size_t *outbytes) {
    if (outbytes) *outbytes = 0;
    const char *enc = ce_encoding_iconv_name(encoding);
    iconv_t cd = iconv_open(enc, "UTF-8");
    if (cd == (iconv_t)(-1)) return CE_ERR_ENCODING;
    char *inp = (char *)(utf8 ? utf8 : "");
    size_t inleft = utf8 ? utf8_len : 0;
    size_t total = 0;
    bool flushing = false;
    int result = CE_OK;
    for (;;) {
        char chunk[512];
        char *outp = chunk;
        size_t outleft = sizeof chunk;
        errno = 0;
        size_t rc = iconv(cd, flushing ? NULL : &inp, flushing ? NULL : &inleft,
                          &outp, &outleft);
        size_t produced = sizeof chunk - outleft;
        for (size_t i = 0; i < produced; i++) {
            if (!out || total >= outcap) {
                result = CE_ERR_OVERFLOW;
                break;
            }
            out[total++] = (uint8_t)chunk[i];
        }
        if (result != CE_OK) break;
        if (rc == (size_t)-1) {
            if (errno == E2BIG) continue;
            result = (errno == EILSEQ || errno == EINVAL) ? CE_ERR_INVALID : CE_ERR_OTHER;
            break;
        }
        if (flushing) break;
        if (inleft == 0) {
            flushing = true;
            continue;
        }
    }
    iconv_close(cd);
    if (result == CE_OK && outbytes) *outbytes = total;
    return result;
}

/* ------------------------------------------------------------------------ */
/* ASCII 文本渲染（转义控制字符 / 保留 tab LF CR / 其他不可打印显示「·」）  */
/* ------------------------------------------------------------------------ */

static int ce_decode_utf8(const unsigned char *p, size_t avail, unsigned *cp_out) {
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
               (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
               (p[3] & 0xC0) == 0x80) {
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

static const char *ce_esc_for(unsigned cp) {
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

bool ce_render_ascii(const char *decoded, size_t dlen, bool escape,
                     char *out, size_t outcap, int *printable_out, bool *unprintable_out) {
    if (!out || outcap == 0) {
        if (printable_out) *printable_out = 0;
        if (unprintable_out) *unprintable_out = false;
        return false;
    }
    out[0] = 0;
    ce_out o = { out, outcap, 0, false };
    int printable = 0;
    bool unp = false;
    const unsigned char *p = (const unsigned char *)decoded;
    const unsigned char *end = p + dlen;
    while (p && p < end) {
        unsigned cp = 0;
        int used = ce_decode_utf8(p, (size_t)(end - p), &cp);
        if (escape) {
            const char *esc = ce_esc_for(cp);
            if (esc) {
                ce_out_str(&o, esc);
                unp = true;
                p += used;
                continue;
            }
        }
        if (cp == 0x09 || cp == 0x0A || cp == 0x0D) {
            ce_out_ch(&o, (char)cp);
            printable++;
        } else if (cp >= 0x20 && cp != 0x7F && !(cp >= 0x80 && cp <= 0x9F)) {
            ce_out_utf8(&o, cp);
            printable++;
        } else {
            ce_out_utf8(&o, 0x00B7);   /* · */
            unp = true;
        }
        p += used;
    }
    if (printable_out) *printable_out = printable;
    if (unprintable_out) *unprintable_out = unp;
    return !o.overflow;
}
