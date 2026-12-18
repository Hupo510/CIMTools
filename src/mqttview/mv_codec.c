/* ============================================================================
 *  mv_codec.c —— MQTT 发布负载编码 / 格式转换（对照 MQTTX 的 payloadEncoder）
 * ----------------------------------------------------------------------------
 *  发送区支持 6 种负载格式（与 MQTTX 一致）：
 *    Plaintext  原文 UTF-8
 *    JSON       校验 JSON 后按原文发送
 *    Base64     严格校验 Base64 后解码为字节发送
 *    Hex        忽略空白、严格校验偶数位十六进制后解码为字节发送
 *    CBOR       编辑区写 JSON，发送时编码为 CBOR（RFC 8949 子集）
 *    MsgPack    编辑区写 JSON，发送时编码为 MessagePack 子集
 *  切换格式时按 MQTTX convertPayload 规则转换编辑区文本：先把旧格式的
 *  Base64/Hex 解码为文本，再按新格式编码（Base64/Hex 编码、JSON/CBOR 美化）。
 * ==========================================================================*/
#include "mqttview_internal.h"

#include <jansson.h>
#include <math.h>
#include <mbedtls/base64.h>

const char *mv_payload_format_name(int fmt) {
    switch (fmt) {
        case MV_FMT_JSON: return "JSON";
        case MV_FMT_BASE64: return "Base64";
        case MV_FMT_HEX: return "Hex";
        case MV_FMT_CBOR: return "CBOR";
        case MV_FMT_MSGPACK: return "MsgPack";
        case MV_FMT_PLAINTEXT:
        default: return "Plaintext";
    }
}

const char *mv_payload_placeholder(int fmt) {
    switch (fmt) {
        case MV_FMT_JSON: return "JSON 文本，如 {\"temp\": 25.3, \"ok\": true}";
        case MV_FMT_BASE64: return "Base64 文本（发送时解码为字节），如 SGVsbG8=";
        case MV_FMT_HEX: return "十六进制（可含空格，发送时解码为字节），如 48 65 6C 6C 6F";
        case MV_FMT_CBOR: return "JSON 文本（发送时编码为 CBOR），如 {\"temp\": 25}";
        case MV_FMT_MSGPACK: return "JSON 文本（发送时编码为 MessagePack），如 {\"temp\": 25}";
        case MV_FMT_PLAINTEXT:
        default: return "消息内容（UTF-8 文本，支持多行）";
    }
}

/* ------------------------------------------------------------------------ */
/* 小工具                                                                    */
/* ------------------------------------------------------------------------ */

static bool mv_is_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int mv_hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

typedef struct mv_buf {
    unsigned char *p;
    size_t n, cap;
} mv_buf;

static bool mb_reserve(mv_buf *b, size_t extra) {
    if (b->cap - b->n >= extra) return true;
    size_t need = b->n + extra;
    if (need < b->cap * 2) need = b->cap * 2;
    if (need < 64) need = 64;
    if (need > (size_t)4 * 1024 * 1024) {
        if (b->n + extra > (size_t)4 * 1024 * 1024) return false;
        need = b->n + extra;
    }
    unsigned char *np = (unsigned char *)realloc(b->p, need);
    if (!np) return false;
    b->p = np;
    b->cap = need;
    return true;
}

static bool mb_put(mv_buf *b, const void *data, size_t len) {
    if (len == 0) return true;
    if (!mb_reserve(b, len)) return false;
    memcpy(b->p + b->n, data, len);
    b->n += len;
    return true;
}

static bool mb_u8(mv_buf *b, unsigned v) {
    unsigned char c = (unsigned char)v;
    return mb_put(b, &c, 1);
}

static bool mb_be16(mv_buf *b, unsigned v) {
    unsigned char t[2] = { (unsigned char)(v >> 8), (unsigned char)v };
    return mb_put(b, t, 2);
}

static bool mb_be32(mv_buf *b, uint32_t v) {
    unsigned char t[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16),
                           (unsigned char)(v >> 8), (unsigned char)v };
    return mb_put(b, t, 4);
}

static bool mb_be64(mv_buf *b, uint64_t v) {
    unsigned char t[8];
    for (int i = 0; i < 8; i++) t[i] = (unsigned char)(v >> (56 - i * 8));
    return mb_put(b, t, 8);
}

static bool mb_be_double(mv_buf *b, double d) {
    uint64_t bits;
    memcpy(&bits, &d, sizeof bits);
    return mb_be64(b, bits);
}

/* ------------------------------------------------------------------------ */
/* Base64 / Hex                                                              */
/* ------------------------------------------------------------------------ */

static bool mv_b64_decode(const char *in, unsigned char **out, size_t *out_len,
                          char *err, size_t err_cap) {
    *out = NULL; *out_len = 0;
    size_t n = 0;
    char *norm = (char *)malloc(strlen(in) + 1);
    if (!norm) { if (err) snprintf(err, err_cap, "内存不足"); return false; }
    for (const char *p = in; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (mv_is_ws(c)) continue;
        norm[n++] = (char)c;
    }
    norm[n] = 0;
    if (n == 0) { free(norm); return true; }
    if (n % 4 != 0) {
        free(norm);
        if (err) snprintf(err, err_cap, "Base64 格式错误：去掉空白后长度必须是 4 的倍数");
        return false;
    }
    size_t pad = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)norm[i];
        if (c == '=') {
            if (i < n - 2) { free(norm); if (err) snprintf(err, err_cap, "Base64 格式错误：填充符 '=' 只能出现在末尾"); return false; }
            pad++;
            continue;
        }
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '+' || c == '/')) {
            free(norm);
            if (err) snprintf(err, err_cap, "Base64 格式错误：包含非法字符");
            return false;
        }
        if (pad > 0) { free(norm); if (err) snprintf(err, err_cap, "Base64 格式错误：填充符 '=' 只能出现在末尾"); return false; }
    }
    if (pad > 2) {
        free(norm);
        if (err) snprintf(err, err_cap, "Base64 格式错误：填充符过多");
        return false;
    }
    size_t cap = (n / 4) * 3 + 1;
    unsigned char *buf = (unsigned char *)malloc(cap);
    if (!buf) { free(norm); if (err) snprintf(err, err_cap, "内存不足"); return false; }
    size_t olen = 0;
    int rc = mbedtls_base64_decode(buf, cap, &olen, (const unsigned char *)norm, n);
    free(norm);
    if (rc != 0) {
        free(buf);
        if (err) snprintf(err, err_cap, "Base64 解码失败");
        return false;
    }
    *out = buf;
    *out_len = olen;
    return true;
}

static bool mv_b64_encode(const unsigned char *in, size_t len, char **out, size_t *out_len,
                          char *err, size_t err_cap) {
    *out = NULL; *out_len = 0;
    size_t cap = ((len + 2) / 3) * 4 + 4;
    char *buf = (char *)malloc(cap);
    if (!buf) { if (err) snprintf(err, err_cap, "内存不足"); return false; }
    size_t olen = 0;
    int rc = mbedtls_base64_encode((unsigned char *)buf, cap, &olen, in, len);
    if (rc != 0) {
        free(buf);
        if (err) snprintf(err, err_cap, "Base64 编码失败");
        return false;
    }
    buf[olen] = 0;
    *out = buf;
    *out_len = olen;
    return true;
}

static bool mv_hex_decode(const char *in, unsigned char **out, size_t *out_len,
                          char *err, size_t err_cap) {
    *out = NULL; *out_len = 0;
    char *digits = (char *)malloc(strlen(in) + 1);
    if (!digits) { if (err) snprintf(err, err_cap, "内存不足"); return false; }
    size_t n = 0;
    for (const char *p = in; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (mv_is_ws(c)) continue;
        if (mv_hexval(c) < 0) {
            free(digits);
            if (err) snprintf(err, err_cap, "十六进制格式错误：包含非 0-9 / A-F 字符");
            return false;
        }
        digits[n++] = (char)c;
    }
    if (n % 2 != 0) {
        free(digits);
        if (err) snprintf(err, err_cap, "十六进制格式错误：字符数必须为偶数");
        return false;
    }
    size_t blen = n / 2;
    unsigned char *buf = (unsigned char *)malloc(blen ? blen : 1);
    if (!buf) { free(digits); if (err) snprintf(err, err_cap, "内存不足"); return false; }
    for (size_t i = 0; i < blen; i++) {
        buf[i] = (unsigned char)((mv_hexval(digits[i * 2]) << 4) | mv_hexval(digits[i * 2 + 1]));
    }
    free(digits);
    *out = buf;
    *out_len = blen;
    return true;
}

/* 转成与 MQTTX 相同的展示：小写十六进制，每 2 字节（4 个字符）插一个空格 */
static bool mv_hex_encode(const unsigned char *in, size_t len, char **out, size_t *out_len,
                          char *err, size_t err_cap) {
    static const char hex[] = "0123456789abcdef";
    *out = NULL; *out_len = 0;
    size_t cap = len * 2 + len / 2 + 2;
    char *buf = (char *)malloc(cap);
    if (!buf) { if (err) snprintf(err, err_cap, "内存不足"); return false; }
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        buf[o++] = hex[in[i] >> 4];
        buf[o++] = hex[in[i] & 15];
        if ((i & 1) == 1 && i + 1 < len) buf[o++] = ' ';
    }
    buf[o] = 0;
    *out = buf;
    *out_len = o;
    return true;
}

/* ------------------------------------------------------------------------ */
/* JSON → CBOR（RFC 8949 子集）                                                */
/* ------------------------------------------------------------------------ */

static bool cbor_head(mv_buf *b, unsigned major, uint64_t v) {
    if (v < 24) return mb_u8(b, (major << 5) | (unsigned)v);
    if (v <= 0xFF) return mb_u8(b, (major << 5) | 24) && mb_u8(b, (unsigned)v);
    if (v <= 0xFFFF) return mb_u8(b, (major << 5) | 25) && mb_be16(b, (unsigned)v);
    if (v <= 0xFFFFFFFFu) return mb_u8(b, (major << 5) | 26) && mb_be32(b, (uint32_t)v);
    return mb_u8(b, (major << 5) | 27) && mb_be64(b, v);
}

static bool cbor_value(mv_buf *b, json_t *v);

static bool cbor_string(mv_buf *b, const char *s, size_t len) {
    return cbor_head(b, 3, len) && mb_put(b, s, len);
}

static bool cbor_value(mv_buf *b, json_t *v) {
    if (json_is_object(v)) {
        if (!cbor_head(b, 5, json_object_size(v))) return false;
        const char *key;
        json_t *val;
        json_object_foreach(v, key, val) {
            if (!cbor_string(b, key, strlen(key))) return false;
            if (!cbor_value(b, val)) return false;
        }
        return true;
    }
    if (json_is_array(v)) {
        if (!cbor_head(b, 4, json_array_size(v))) return false;
        size_t i;
        json_t *val;
        json_array_foreach(v, i, val) {
            if (!cbor_value(b, val)) return false;
        }
        return true;
    }
    if (json_is_string(v)) {
        return cbor_string(b, json_string_value(v), json_string_length(v));
    }
    if (json_is_integer(v)) {
        json_int_t i = json_integer_value(v);
        if (i >= 0) return cbor_head(b, 0, (uint64_t)i);
        return cbor_head(b, 1, (uint64_t)(-(i + 1)));
    }
    if (json_is_real(v)) {
        return mb_u8(b, 0xFB) && mb_be_double(b, json_real_value(v));
    }
    if (json_is_true(v)) return mb_u8(b, 0xF5);
    if (json_is_false(v)) return mb_u8(b, 0xF4);
    if (json_is_null(v)) return mb_u8(b, 0xF6);
    return false;
}

/* ------------------------------------------------------------------------ */
/* JSON → MessagePack 子集                                                    */
/* ------------------------------------------------------------------------ */

static bool mp_value(mv_buf *b, json_t *v) {
    if (json_is_object(v)) {
        size_t n = json_object_size(v);
        if (n <= 15) { if (!mb_u8(b, 0x80 | (unsigned)n)) return false; }
        else if (n <= 0xFFFF) { if (!mb_u8(b, 0xDE) || !mb_be16(b, (unsigned)n)) return false; }
        else { if (!mb_u8(b, 0xDF) || !mb_be32(b, (uint32_t)n)) return false; }
        const char *key;
        json_t *val;
        json_object_foreach(v, key, val) {
            size_t kl = strlen(key);
            if (kl <= 31) { if (!mb_u8(b, 0xA0 | (unsigned)kl)) return false; }
            else if (kl <= 0xFF) { if (!mb_u8(b, 0xD9) || !mb_u8(b, (unsigned)kl)) return false; }
            else if (kl <= 0xFFFF) { if (!mb_u8(b, 0xDA) || !mb_be16(b, (unsigned)kl)) return false; }
            else { if (!mb_u8(b, 0xDB) || !mb_be32(b, (uint32_t)kl)) return false; }
            if (!mb_put(b, key, kl)) return false;
            if (!mp_value(b, val)) return false;
        }
        return true;
    }
    if (json_is_array(v)) {
        size_t n = json_array_size(v);
        if (n <= 15) { if (!mb_u8(b, 0x90 | (unsigned)n)) return false; }
        else if (n <= 0xFFFF) { if (!mb_u8(b, 0xDC) || !mb_be16(b, (unsigned)n)) return false; }
        else { if (!mb_u8(b, 0xDD) || !mb_be32(b, (uint32_t)n)) return false; }
        size_t i;
        json_t *val;
        json_array_foreach(v, i, val) {
            if (!mp_value(b, val)) return false;
        }
        return true;
    }
    if (json_is_string(v)) {
        const char *s = json_string_value(v);
        size_t l = json_string_length(v);
        if (l <= 31) { if (!mb_u8(b, 0xA0 | (unsigned)l)) return false; }
        else if (l <= 0xFF) { if (!mb_u8(b, 0xD9) || !mb_u8(b, (unsigned)l)) return false; }
        else if (l <= 0xFFFF) { if (!mb_u8(b, 0xDA) || !mb_be16(b, (unsigned)l)) return false; }
        else { if (!mb_u8(b, 0xDB) || !mb_be32(b, (uint32_t)l)) return false; }
        return mb_put(b, s, l);
    }
    if (json_is_integer(v)) {
        json_int_t i = json_integer_value(v);
        if (i >= 0) {
            uint64_t u = (uint64_t)i;
            if (u <= 0x7F) return mb_u8(b, (unsigned)u);
            if (u <= 0xFF) return mb_u8(b, 0xCC) && mb_u8(b, (unsigned)u);
            if (u <= 0xFFFF) return mb_u8(b, 0xCD) && mb_be16(b, (unsigned)u);
            if (u <= 0xFFFFFFFFu) return mb_u8(b, 0xCE) && mb_be32(b, (uint32_t)u);
            return mb_u8(b, 0xCF) && mb_be64(b, u);
        }
        if (i >= -32) return mb_u8(b, (unsigned char)(0xE0 | (int)(i + 32)));
        if (i >= -128) return mb_u8(b, 0xD0) && mb_u8(b, (unsigned char)(int)i);
        if (i >= -32768) return mb_u8(b, 0xD1) && mb_be16(b, (unsigned)(int16_t)i);
        if (i >= -2147483647LL - 1LL) return mb_u8(b, 0xD2) && mb_be32(b, (uint32_t)(int32_t)i);
        return mb_u8(b, 0xD3) && mb_be64(b, (uint64_t)i);
    }
    if (json_is_real(v)) {
        return mb_u8(b, 0xCB) && mb_be_double(b, json_real_value(v));
    }
    if (json_is_true(v)) return mb_u8(b, 0xC3);
    if (json_is_false(v)) return mb_u8(b, 0xC2);
    if (json_is_null(v)) return mb_u8(b, 0xC0);
    return false;
}

/* ------------------------------------------------------------------------ */
/* 对外接口                                                                  */
/* ------------------------------------------------------------------------ */

static json_t *mv_json_load(const char *text, size_t len, char *err, size_t err_cap) {
    json_error_t je;
    json_t *root = json_loadb(text ? text : "", (int)len, 0, &je);
    if (!root) {
        if (err) {
            snprintf(err, err_cap, "JSON 格式错误：第 %d 行第 %d 列，%s",
                     je.line, je.column, je.text[0] ? je.text : "解析失败");
        }
        return NULL;
    }
    return root;
}

bool mv_payload_convert(int from, int to, const char *in, char *out, size_t out_cap,
                        char *err, size_t err_cap) {
    if (!out || out_cap == 0) return false;
    out[0] = 0;
    if (err && err_cap) err[0] = 0;
    if (from == to) {
        mv_str_copy(out, out_cap, in ? in : "");
        return true;
    }
    const char *src = in ? in : "";
    if (!src[0]) return true;              /* 空负载切换格式保持为空 */
    unsigned char *bytes = NULL;
    size_t blen = 0;
    bool owned = false;
    if (from == MV_FMT_BASE64) {
        if (!mv_b64_decode(src, &bytes, &blen, err, err_cap)) return false;
        owned = true;
    } else if (from == MV_FMT_HEX) {
        if (!mv_hex_decode(src, &bytes, &blen, err, err_cap)) return false;
        owned = true;
    } else {
        bytes = (unsigned char *)src;
        blen = strlen(src);
    }
    bool ok = true;
    if (to == MV_FMT_BASE64) {
        char *s = NULL;
        size_t sl = 0;
        ok = mv_b64_encode(bytes, blen, &s, &sl, err, err_cap);
        if (ok) {
            if (sl + 1 > out_cap) {
                if (err) snprintf(err, err_cap, "转换结果过大（超过编辑区容量）");
                ok = false;
            } else {
                memcpy(out, s, sl + 1);
            }
            free(s);
        }
    } else if (to == MV_FMT_HEX) {
        char *s = NULL;
        size_t sl = 0;
        ok = mv_hex_encode(bytes, blen, &s, &sl, err, err_cap);
        if (ok) {
            if (sl + 1 > out_cap) {
                if (err) snprintf(err, err_cap, "转换结果过大（超过编辑区容量）");
                ok = false;
            } else {
                memcpy(out, s, sl + 1);
            }
            free(s);
        }
    } else if (to == MV_FMT_JSON || to == MV_FMT_CBOR) {
        json_t *root = mv_json_load((const char *)bytes, blen, err, err_cap);
        if (!root) ok = false;
        else {
            char *text = json_dumps(root, JSON_INDENT(2));
            json_decref(root);
            if (!text) {
                if (err) snprintf(err, err_cap, "JSON 格式化失败");
                ok = false;
            } else {
                size_t tl = strlen(text);
                if (tl + 1 > out_cap) {
                    if (err) snprintf(err, err_cap, "转换结果过大（超过编辑区容量）");
                    ok = false;
                } else {
                    memcpy(out, text, tl + 1);
                }
                free(text);
            }
        }
    } else {
        /* Plaintext / MsgPack：原样作为文本 */
        if (blen + 1 > out_cap) {
            if (err) snprintf(err, err_cap, "转换结果过大（超过编辑区容量）");
            ok = false;
        } else {
            memcpy(out, bytes, blen);
            out[blen] = 0;
        }
    }
    if (owned) free(bytes);
    return ok;
}

bool mv_payload_encode(int fmt, const char *text, unsigned char **out, size_t *out_len,
                       char *err, size_t err_cap) {
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (err && err_cap) err[0] = 0;
    const char *src = text ? text : "";
    size_t len = strlen(src);
    if (len == 0) return true;             /* 空负载（如清除保留消息） */
    if (len > 4u * 1024u * 1024u) {
        if (err) snprintf(err, err_cap, "消息内容过长");
        return false;
    }
    switch (fmt) {
        case MV_FMT_JSON: {
            json_t *root = mv_json_load(src, len, err, err_cap);
            if (!root) return false;
            json_decref(root);
            unsigned char *b = (unsigned char *)malloc(len + 1);
            if (!b) { if (err) snprintf(err, err_cap, "内存不足"); return false; }
            memcpy(b, src, len + 1);
            *out = b;
            *out_len = len;
            return true;
        }
        case MV_FMT_BASE64:
            return mv_b64_decode(src, out, out_len, err, err_cap);
        case MV_FMT_HEX:
            return mv_hex_decode(src, out, out_len, err, err_cap);
        case MV_FMT_CBOR:
        case MV_FMT_MSGPACK: {
            json_t *root = mv_json_load(src, len, err, err_cap);
            if (!root) return false;
            mv_buf b;
            memset(&b, 0, sizeof b);
            bool ok = (fmt == MV_FMT_CBOR) ? cbor_value(&b, root) : mp_value(&b, root);
            json_decref(root);
            if (!ok) {
                free(b.p);
                if (err) snprintf(err, err_cap, "负载编码失败（内容过大）");
                return false;
            }
            *out = b.p;
            *out_len = b.n;
            return true;
        }
        case MV_FMT_PLAINTEXT:
        default: {
            unsigned char *b = (unsigned char *)malloc(len + 1);
            if (!b) { if (err) snprintf(err, err_cap, "内存不足"); return false; }
            memcpy(b, src, len + 1);
            *out = b;
            *out_len = len;
            return true;
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 接收消息多格式解码（对照 MQTTX decodePayloadByType / 接收显示格式选择）      */
/* ------------------------------------------------------------------------ */

typedef struct mv_rd {
    const unsigned char *p;
    size_t n, pos;
    int depth;
    int nodes;
} mv_rd;

static bool rd_u8(mv_rd *r, unsigned *out) {
    if (r->pos >= r->n) return false;
    *out = r->p[r->pos++];
    return true;
}

static bool rd_bytes(mv_rd *r, size_t k, const unsigned char **out) {
    if (k > r->n - r->pos) return false;
    if (out) *out = r->p + r->pos;
    r->pos += k;
    return true;
}

static bool rd_be(mv_rd *r, int k, uint64_t *out) {
    const unsigned char *b = NULL;
    if (!rd_bytes(r, (size_t)k, &b)) return false;
    uint64_t v = 0;
    for (int i = 0; i < k; i++) v = (v << 8) | b[i];
    *out = v;
    return true;
}

static char *mv_json_pretty(json_t *root, char *err, size_t err_cap) {
    if (!root) return NULL;
    char *s = json_dumps(root, JSON_INDENT(2));
    if (!s) {
        if (err) snprintf(err, err_cap, "JSON 序列化失败");
        return NULL;
    }
    if (strlen(s) > (size_t)1024 * 1024) {
        free(s);
        if (err) snprintf(err, err_cap, "解码结果过大");
        return NULL;
    }
    return s;
}

static char *mv_bin_to_hex_json(const unsigned char *b, size_t len) {
    static const char hx[] = "0123456789abcdef";
    char *s = (char *)malloc(len * 2 + 3);
    if (!s) return NULL;
    s[0] = '0'; s[1] = 'x';
    for (size_t i = 0; i < len; i++) {
        s[2 + i * 2] = hx[b[i] >> 4];
        s[3 + i * 2] = hx[b[i] & 15];
    }
    s[2 + len * 2] = 0;
    return s;
}

/* ---- CBOR 解码（RFC 8949 常用子集） ---- */
static double mv_half_to_double(uint16_t h) {
    int sign = (h & 0x8000) ? -1 : 1;
    int exp = (h >> 10) & 0x1F;
    int mant = h & 0x3FF;
    double v;
    if (exp == 0) v = ldexp((double)mant, -24);
    else if (exp == 31) v = mant ? 0.0 : 1.0;
    else v = ldexp(1.0 + (double)mant / 1024.0, exp - 15);
    return sign < 0 ? -v : v;
}

/* CBOR 浮点值的 major 7 需要按额外信息区分，单独处理（重新实现 7 的解析） */
static bool cbor_value_full(mv_rd *r, json_t **out);

static bool cbor_float_or_simple(mv_rd *r, unsigned ai, json_t **out) {
    *out = NULL;
    if (ai == 20) { *out = json_false(); return true; }
    if (ai == 21) { *out = json_true(); return true; }
    if (ai == 22 || ai == 23) { *out = json_null(); return true; }
    if (ai == 25) {
        uint64_t v = 0;
        if (!rd_be(r, 2, &v)) return false;
        *out = json_real(mv_half_to_double((uint16_t)v));
        return *out != NULL;
    }
    if (ai == 26) {
        uint64_t v = 0;
        if (!rd_be(r, 4, &v)) return false;
        uint32_t u = (uint32_t)v;
        float f = 0;
        memcpy(&f, &u, sizeof f);
        *out = json_real((double)f);
        return *out != NULL;
    }
    if (ai == 27) {
        uint64_t v = 0;
        if (!rd_be(r, 8, &v)) return false;
        double d = 0;
        memcpy(&d, &v, sizeof d);
        *out = json_real(d);
        return *out != NULL;
    }
    if (ai == 24) {
        unsigned v = 0;
        if (!rd_u8(r, &v)) return false;
        *out = json_integer((json_int_t)v);
        return *out != NULL;
    }
    *out = json_integer((json_int_t)ai);
    return *out != NULL;
}

static bool cbor_value_full(mv_rd *r, json_t **out) {
    *out = NULL;
    if (r->depth > 64 || ++r->nodes > 200000) return false;
    r->depth++;
    unsigned b = 0;
    if (!rd_u8(r, &b)) { r->depth--; return false; }
    unsigned major = b >> 5, ai = b & 31;
    bool ok = true;
    if (major == 7) {
        if (ai == 31) { r->depth--; return false; }
        ok = cbor_float_or_simple(r, ai, out);
        r->depth--;
        return ok && *out != NULL;
    }
    /* 其余 major 回退到按头部读取：由于已消费 1 字节，手工还原头部处理 */
    uint64_t val = 0;
    bool indef = false;
    if (ai < 24) val = ai;
    else if (ai == 24) { unsigned v; if (!rd_u8(r, &v)) { r->depth--; return false; } val = v; }
    else if (ai == 25) { if (!rd_be(r, 2, &val)) { r->depth--; return false; } }
    else if (ai == 26) { if (!rd_be(r, 4, &val)) { r->depth--; return false; } }
    else if (ai == 27) { if (!rd_be(r, 8, &val)) { r->depth--; return false; } }
    else if (ai == 31) indef = true;
    else { r->depth--; return false; }
    switch (major) {
        case 0:
            if (indef || val > (uint64_t)INT64_MAX) ok = false;
            else { *out = json_integer((json_int_t)val); ok = *out != NULL; }
            break;
        case 1:
            if (indef || val > (uint64_t)INT64_MAX) ok = false;
            else { *out = json_integer(-1 - (json_int_t)val); ok = *out != NULL; }
            break;
        case 2:
        case 3: {
            mv_buf buf;
            memset(&buf, 0, sizeof buf);
            if (indef) {
                for (;;) {
                    if (r->pos < r->n && r->p[r->pos] == 0xFF) { r->pos++; break; }
                    unsigned b2 = 0;
                    if (r->pos >= r->n) { ok = false; break; }
                    b2 = r->p[r->pos++];
                    unsigned m2 = b2 >> 5, a2 = b2 & 31;
                    uint64_t l2 = 0;
                    if (m2 != major || a2 == 31) { ok = false; break; }
                    if (a2 < 24) l2 = a2;
                    else if (a2 == 24) { unsigned v; if (!rd_u8(r, &v)) { ok = false; break; } l2 = v; }
                    else if (a2 == 25) { if (!rd_be(r, 2, &l2)) { ok = false; break; } }
                    else if (a2 == 26) { if (!rd_be(r, 4, &l2)) { ok = false; break; } }
                    else if (a2 == 27) { if (!rd_be(r, 8, &l2)) { ok = false; break; } }
                    else { ok = false; break; }
                    const unsigned char *chunk = NULL;
                    if (!rd_bytes(r, (size_t)l2, &chunk) || !mb_put(&buf, chunk, (size_t)l2)) { ok = false; break; }
                }
            } else {
                const unsigned char *chunk = NULL;
                if (!rd_bytes(r, (size_t)val, &chunk) || !mb_put(&buf, chunk, (size_t)val)) ok = false;
            }
            if (ok) {
                if (major == 3) {
                    char *s = (char *)malloc(buf.n + 1);
                    if (s) {
                        if (buf.n) memcpy(s, buf.p, buf.n);
                        s[buf.n] = 0;
                        *out = json_stringn(s, buf.n);
                        free(s);
                    }
                    if (!*out) ok = false;
                } else {
                    char *hex = mv_bin_to_hex_json(buf.p ? buf.p : (const unsigned char *)"", buf.n);
                    if (hex) { *out = json_string(hex); free(hex); }
                    if (!*out) ok = false;
                }
            }
            free(buf.p);
            break;
        }
        case 4: {
            json_t *arr = json_array();
            if (!arr) { ok = false; break; }
            for (uint64_t i = 0; indef || i < val; i++) {
                if (indef && r->pos < r->n && r->p[r->pos] == 0xFF) { r->pos++; break; }
                json_t *item = NULL;
                if (!cbor_value_full(r, &item)) { ok = false; break; }
                json_array_append_new(arr, item);
            }
            if (ok) *out = arr; else json_decref(arr);
            break;
        }
        case 5: {
            json_t *obj = json_object();
            if (!obj) { ok = false; break; }
            for (uint64_t i = 0; indef || i < val; i++) {
                if (indef && r->pos < r->n && r->p[r->pos] == 0xFF) { r->pos++; break; }
                json_t *key = NULL, *v = NULL;
                if (!cbor_value_full(r, &key) || !json_is_string(key)) {
                    if (key) json_decref(key);
                    ok = false;
                    break;
                }
                if (!cbor_value_full(r, &v)) {
                    json_decref(key);
                    ok = false;
                    break;
                }
                json_object_set_new(obj, json_string_value(key), v);
                json_decref(key);
            }
            if (ok) *out = obj; else json_decref(obj);
            break;
        }
        case 6: {
            if (indef) { ok = false; break; }
            json_t *inner = NULL;
            if (!cbor_value_full(r, &inner)) { ok = false; break; }
            *out = inner;
            break;
        }
        default:
            ok = false;
            break;
    }
    r->depth--;
    return ok && *out != NULL;
}

/* ---- MessagePack 解码（常用子集） ---- */
static bool mp_decode_value(mv_rd *r, json_t **out) {
    *out = NULL;
    if (r->depth > 64 || ++r->nodes > 200000) return false;
    r->depth++;
    unsigned b = 0;
    if (!rd_u8(r, &b)) { r->depth--; return false; }
    bool ok = true;
    if (b <= 0x7F) {
        *out = json_integer((json_int_t)b);
        ok = *out != NULL;
    } else if (b >= 0xE0) {
        *out = json_integer((json_int_t)(int)(signed char)b);
        ok = *out != NULL;
    } else if (b >= 0x80 && b <= 0x8F) {
        json_t *obj = json_object();
        for (unsigned i = 0; obj && i < (b & 0x0F); i++) {
            json_t *k = NULL, *v = NULL;
            if (!mp_decode_value(r, &k) || !json_is_string(k) || !mp_decode_value(r, &v)) {
                if (k) json_decref(k);
                if (obj) { json_decref(obj); obj = NULL; }
                ok = false;
                break;
            }
            json_object_set_new(obj, json_string_value(k), v);
            json_decref(k);
        }
        if (ok) *out = obj; else if (obj) json_decref(obj);
    } else if (b >= 0x90 && b <= 0x9F) {
        json_t *arr = json_array();
        for (unsigned i = 0; arr && i < (b & 0x0F); i++) {
            json_t *item = NULL;
            if (!mp_decode_value(r, &item)) { json_decref(arr); arr = NULL; ok = false; break; }
            json_array_append_new(arr, item);
        }
        if (ok) *out = arr;
    } else if (b >= 0xA0 && b <= 0xBF) {
        const unsigned char *s = NULL; size_t len = b & 0x1F;
        if (!rd_bytes(r, len, &s)) ok = false;
        else {
            char *t = (char *)malloc(len + 1);
            if (t) { if (len) memcpy(t, s, len); t[len] = 0; *out = json_stringn(t, len); free(t); }
            if (!*out) ok = false;
        }
    } else if (b == 0xC0) {
        *out = json_null();
    } else if (b == 0xC2) {
        *out = json_false();
    } else if (b == 0xC3) {
        *out = json_true();
    } else if (b == 0xCA) {
        uint64_t v = 0; if (!rd_be(r, 4, &v)) ok = false;
        else { uint32_t u = (uint32_t)v; float f; memcpy(&f, &u, 4); *out = json_real((double)f); ok = *out != NULL; }
    } else if (b == 0xCB) {
        uint64_t v = 0; if (!rd_be(r, 8, &v)) ok = false;
        else { double d; memcpy(&d, &v, 8); *out = json_real(d); ok = *out != NULL; }
    } else if (b == 0xCC || b == 0xCD || b == 0xCE || b == 0xCF) {
        int k = b - 0xCC + 1;
        uint64_t v = 0;
        if (!rd_be(r, k, &v) || v > (uint64_t)INT64_MAX) ok = false;
        else { *out = json_integer((json_int_t)v); ok = *out != NULL; }
    } else if (b >= 0xD0 && b <= 0xD3) {
        int k = b - 0xD0 + 1;
        uint64_t v = 0;
        if (!rd_be(r, k, &v)) ok = false;
        else {
            int64_t sv = (k == 1) ? (int64_t)(int8_t)v : (k == 2) ? (int64_t)(int16_t)v :
                         (k == 4) ? (int64_t)(int32_t)v : (int64_t)v;
            *out = json_integer((json_int_t)sv);
            ok = *out != NULL;
        }
    } else if (b == 0xD9 || b == 0xDA || b == 0xDB) {
        int k = b == 0xD9 ? 1 : b == 0xDA ? 2 : 4;
        uint64_t len = 0; const unsigned char *s = NULL;
        if (!rd_be(r, k, &len) || len > r->n || !rd_bytes(r, (size_t)len, &s)) ok = false;
        else {
            char *t = (char *)malloc((size_t)len + 1);
            if (t) { if (len) memcpy(t, s, (size_t)len); t[len] = 0; *out = json_stringn(t, (size_t)len); free(t); }
            if (!*out) ok = false;
        }
    } else if (b == 0xDC || b == 0xDD) {
        int k = b == 0xDC ? 2 : 4;
        uint64_t n = 0;
        json_t *arr = NULL;
        if (!rd_be(r, k, &n)) ok = false;
        else if (!(arr = json_array())) ok = false;
        else {
            for (uint64_t i = 0; i < n; i++) {
                json_t *item = NULL;
                if (!mp_decode_value(r, &item)) { ok = false; break; }
                json_array_append_new(arr, item);
            }
        }
        if (ok) *out = arr; else if (arr) json_decref(arr);
    } else if (b == 0xDE || b == 0xDF) {
        int k = b == 0xDE ? 2 : 4;
        uint64_t n = 0;
        json_t *obj = NULL;
        if (!rd_be(r, k, &n)) ok = false;
        else if (!(obj = json_object())) ok = false;
        else {
            for (uint64_t i = 0; i < n; i++) {
                json_t *key = NULL, *v = NULL;
                if (!mp_decode_value(r, &key) || !mp_decode_value(r, &v)) {
                    if (key) json_decref(key);
                    ok = false;
                    break;
                }
                char *ks = json_is_string(key) ? NULL : json_dumps(key, JSON_COMPACT);
                const char *kstr = json_is_string(key) ? json_string_value(key) : (ks ? ks : "?");
                json_object_set_new(obj, kstr, v);
                free(ks);
                json_decref(key);
            }
        }
        if (ok) *out = obj; else if (obj) json_decref(obj);
    } else if (b == 0xC4 || b == 0xC5 || b == 0xC6) {
        int k = b == 0xC4 ? 1 : b == 0xC5 ? 2 : 4;
        uint64_t len = 0; const unsigned char *s = NULL;
        if (!rd_be(r, k, &len) || len > r->n || !rd_bytes(r, (size_t)len, &s)) ok = false;
        else {
            char *hex = mv_bin_to_hex_json(s, (size_t)len);
            if (hex) { *out = json_string(hex); free(hex); }
            if (!*out) ok = false;
        }
    } else if (b == 0xC7 || b == 0xC8 || b == 0xC9 || (b >= 0xD4 && b <= 0xD8)) {
        int klen = b == 0xC7 ? 1 : b == 0xC8 ? 2 : b == 0xC9 ? 4 : 0;
        uint64_t len = 0; const unsigned char *s = NULL; unsigned ext = 0;
        if (klen) { if (!rd_be(r, klen, &len)) ok = false; }
        else len = (uint64_t)(b - 0xD4);
        if (ok && (!rd_u8(r, &ext) || !rd_bytes(r, (size_t)len, &s))) ok = false;
        if (ok) {
            char *hex = mv_bin_to_hex_json(s, (size_t)len);
            if (hex) { *out = json_string(hex); free(hex); }
            if (!*out) ok = false;
        }
    } else {
        ok = false;
    }
    r->depth--;
    return ok && *out != NULL;
}

char *mv_payload_decode_display(int fmt, const unsigned char *data, size_t len,
                                char *err, size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    if (!data) { data = (const unsigned char *)""; len = 0; }
    if (fmt == MV_FMT_BASE64) {
        char *s = NULL; size_t sl = 0;
        if (!mv_b64_encode(data, len, &s, &sl, err, err_cap)) return NULL;
        return s;
    }
    if (fmt == MV_FMT_HEX) {
        char *s = NULL; size_t sl = 0;
        if (!mv_hex_encode(data, len, &s, &sl, err, err_cap)) return NULL;
        return s;
    }
    if (fmt == MV_FMT_JSON) {
        json_error_t je;
        json_t *root = json_loadb((const char *)data, (int)len, 0, &je);
        if (!root) {
            if (err) snprintf(err, err_cap, "JSON 格式错误：%s", je.text[0] ? je.text : "解析失败");
            return NULL;
        }
        char *s = mv_json_pretty(root, err, err_cap);
        json_decref(root);
        return s;
    }
    if (fmt == MV_FMT_CBOR || fmt == MV_FMT_MSGPACK) {
        mv_rd r;
        memset(&r, 0, sizeof r);
        r.p = data; r.n = len;
        json_t *root = NULL;
        bool ok = (fmt == MV_FMT_CBOR) ? cbor_value_full(&r, &root) : mp_decode_value(&r, &root);
        if (!ok || !root) {
            if (root) json_decref(root);
            if (err) snprintf(err, err_cap, fmt == MV_FMT_CBOR ? "CBOR 解码失败" : "MsgPack 解码失败");
            return NULL;
        }
        char *s = mv_json_pretty(root, err, err_cap);
        json_decref(root);
        return s;
    }
    if (err) snprintf(err, err_cap, "不支持的显示格式");
    return NULL;
}
