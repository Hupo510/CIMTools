/* ============================================================================
 *  hv_common.c —— HTTP 页面零散小工具
 * ----------------------------------------------------------------------------
 *  字符串比较、Base64、查询参数编码追加、字节数格式化、标签标题推导。
 *  都是纯函数，不碰 UI 与全局状态。
 * ==========================================================================*/

#include "httpview_internal.h"

void hv_str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || !cap) return;
    if (!src) src = "";
    snprintf(dst, cap, "%s", src);
}

static int hv_lower(int c) {
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

bool hv_str_ieq(const char *a, const char *b) {
    if (!a || !b) return a == b;
    while (*a && *b) {
        if (hv_lower((unsigned char)*a) != hv_lower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == *b;
}

bool hv_str_istarts(const char *s, const char *prefix) {
    if (!s || !prefix) return false;
    while (*prefix) {
        if (hv_lower((unsigned char)*s) != hv_lower((unsigned char)*prefix)) return false;
        s++; prefix++;
    }
    return true;
}

bool hv_str_icontains(const char *s, const char *needle) {
    if (!s || !needle) return false;
    if (!*needle) return true;
    for (; *s; s++) {
        const char *a = s, *b = needle;
        while (*a && *b && hv_lower((unsigned char)*a) == hv_lower((unsigned char)*b)) { a++; b++; }
        if (!*b) return true;
    }
    return false;
}

/* 截到 cap-1 字节，不把多字节 UTF-8 字符从中间切开。 */
static void hv_utf8_truncate(char *s, size_t cap) {
    if (!s || !cap) return;
    size_t n = strlen(s);
    if (n < cap) return;
    n = cap - 1;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    s[n] = 0;
}

size_t hv_b64_encode(const unsigned char *in, size_t n, char *out, size_t cap) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    if (!out || !cap) return 0;
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned)in[i] << 16;
        if (i + 1 < n) v |= (unsigned)in[i + 1] << 8;
        if (i + 2 < n) v |= in[i + 2];
        char q[4];
        q[0] = tbl[(v >> 18) & 63];
        q[1] = tbl[(v >> 12) & 63];
        q[2] = i + 1 < n ? tbl[(v >> 6) & 63] : '=';
        q[3] = i + 2 < n ? tbl[v & 63] : '=';
        if (o + 5 > cap) break;
        memcpy(out + o, q, 4);
        o += 4;
    }
    out[o] = 0;
    return o;
}

static size_t hv_url_enc_len(const char *s) {
    size_t n = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.' || c == '~';
        n += keep ? 1 : 3;
    }
    return n;
}

static bool hv_url_enc_append(char *out, size_t cap, size_t *len, const char *s) {
    static const char hex[] = "0123456789ABCDEF";
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.' || c == '~';
        if (keep) {
            if (*len + 2 > cap) return false;
            out[(*len)++] = (char)c;
        } else {
            if (*len + 4 > cap) return false;
            out[(*len)++] = '%';
            out[(*len)++] = hex[c >> 4];
            out[(*len)++] = hex[c & 15];
        }
    }
    out[*len] = 0;
    return true;
}

bool hv_url_encode_append(char *out, size_t cap, size_t *len, const char *s) {
    if (!out || !cap || !len || *len >= cap) return false;
    return hv_url_enc_append(out, cap, len, s ? s : "");
}

bool hv_url_append_query(char *url, size_t cap, const char *key, const char *val) {
    if (!url || !key || !key[0]) return false;
    char tail[256];
    tail[0] = 0;
    char *hash = strchr(url, '#');
    if (hash) {
        if (strlen(hash) >= sizeof tail) return false;
        strcpy(tail, hash);
        *hash = 0;
    }
    size_t len = strlen(url);
    size_t need = len + 1 + hv_url_enc_len(key) + 1 + (val && val[0] ? hv_url_enc_len(val) : 0) +
                  strlen(tail) + 1;
    if (need > cap) {
        if (hash) strcpy(url + len, tail);
        return false;
    }
    bool has_q = strchr(url, '?') != NULL;
    url[len++] = has_q ? '&' : '?';
    url[len] = 0;
    bool ok = hv_url_enc_append(url, cap - strlen(tail), &len, key);
    if (ok && val && val[0]) {
        url[len++] = '=';
        url[len] = 0;
        ok = hv_url_enc_append(url, cap - strlen(tail), &len, val);
    }
    /* 容量已按最坏长度预留，编码追加不会失败；失败也保持原 URL 不追加片段 */
    if (!ok) {
        if (tail[0]) memcpy(url + len, tail, strlen(tail) + 1);
        return false;
    }
    if (tail[0]) {
        memcpy(url + len, tail, strlen(tail) + 1);
    }
    return true;
}

void hv_fmt_bytes(size_t v, char *out, size_t cap) {
    if (!out || !cap) return;
    if (v < 1024u) snprintf(out, cap, "%u B", (unsigned)v);
    else if (v < 1024u * 1024u) snprintf(out, cap, "%.1f KB", (double)v / 1024.0);
    else snprintf(out, cap, "%.2f MB", (double)v / (1024.0 * 1024.0));
}

/* 从 URL 里切出 host 与 path（去掉 scheme / query / fragment）。 */
static void hv_split_url(const char *url, char *host, size_t host_cap,
                         char *path, size_t path_cap) {
    if (host && host_cap) host[0] = 0;
    if (path && path_cap) path[0] = 0;
    if (!url) return;
    const char *p = url;
    while (*p == ' ' || *p == '\t') p++;
    const char *scheme = strstr(p, "://");
    if (scheme) {
        const char *q = p;
        bool ok = true;
        for (const char *s = p; s < scheme; s++) {
            if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '+' || *s == '-' || *s == '.')) {
                ok = false; break;
            }
        }
        if (ok) p = scheme + 3;
        (void)q;
    }
    const char *auth_end = p;
    while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') auth_end++;
    if (host && host_cap) {
        size_t n = (size_t)(auth_end - p);
        if (n >= host_cap) n = host_cap - 1;
        memcpy(host, p, n);
        host[n] = 0;
    }
    if (path && path_cap) {
        const char *pe = auth_end;
        if (*pe == '/') {
            const char *end = pe;
            while (*end && *end != '?' && *end != '#') end++;
            size_t n = (size_t)(end - pe);
            if (n >= path_cap) n = path_cap - 1;
            memcpy(path, pe, n);
            path[n] = 0;
        } else {
            hv_str_copy(path, path_cap, "/");
        }
    }
}

void hv_request_label(const hv_request *req, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!req) return;
    int m = req->spec.method;
    if (m < 0 || m > CUI_HTTP_WEBSOCKET) m = 0;
    const char *method = cui_http_method_name(m);
    char host[128], path[192];
    hv_split_url(req->spec.url, host, sizeof host, path, sizeof path);
    char target[320];
    if (!req->spec.url[0]) {
        snprintf(target, sizeof target, "新请求");
    } else if (host[0]) {
        if (strcmp(path, "/") == 0) snprintf(target, sizeof target, "%s", host);
        else snprintf(target, sizeof target, "%s%s", host, path);
    } else {
        snprintf(target, sizeof target, "%s", req->spec.url);
    }
    /* 去掉控制字符与 '#'，避免破坏 doc_tabs 的 "##" 键分隔 */
    for (char *s = target; *s; s++) {
        if (*s == '#' || *s == '\r' || *s == '\n' || *s == '\t') *s = ' ';
    }
    snprintf(out, cap, "%s %s", method ? method : "GET", target);
    hv_utf8_truncate(out, cap > 48 ? 48 : cap);
}

void hv_auto_name_tag(const hv_spec *spec, char *name, size_t name_cap,
                      char *tag, size_t tag_cap) {
    if (name && name_cap) name[0] = 0;
    if (tag && tag_cap) tag[0] = 0;
    if (!spec) return;
    int m = spec->method;
    if (m < 0 || m > CUI_HTTP_WEBSOCKET) m = 0;
    const char *method = cui_http_method_name(m);
    char host[128], path[192];
    hv_split_url(spec->url, host, sizeof host, path, sizeof path);
    if (name && name_cap) {
        if (path[0]) snprintf(name, name_cap, "%s %s", method ? method : "GET", path);
        else snprintf(name, name_cap, "%s 请求", method ? method : "GET");
        hv_utf8_truncate(name, name_cap > 96 ? 96 : name_cap);
    }
    if (tag && tag_cap) {
        if (host[0]) snprintf(tag, tag_cap, "%s", host);
        else snprintf(tag, tag_cap, "通用");
        hv_utf8_truncate(tag, tag_cap > 48 ? 48 : tag_cap);
    }
}

int hv_parse_timeout(const hv_spec *spec) {
    if (!spec) return 30000;
    const char *s = spec->timeout_text;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) return 30000;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || v < 100 || v > 600000) return 30000;
    return (int)v;
}

/* ------------------------------------------------------------------------ */
/* 二进制请求体：UTF-8 路径 -> 本地文件                                       */
/* ------------------------------------------------------------------------ */

#ifdef _WIN32
static bool hv_path_to_wide(const char *utf8_path, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    if (!utf8_path || !utf8_path[0]) return false;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8_path, -1, out, (int)cap);
    if (n <= 0) n = MultiByteToWideChar(CP_ACP, 0, utf8_path, -1, out, (int)cap);
    if (n <= 0) { out[0] = 0; return false; }
    out[cap - 1] = 0;
    return true;
}
#endif

bool hv_file_info(const char *utf8_path, size_t *size_out, char *err, size_t err_cap) {
    if (size_out) *size_out = 0;
    if (err && err_cap) err[0] = 0;
    if (!utf8_path || !utf8_path[0]) {
        if (err && err_cap) snprintf(err, err_cap, "请先选择要发送的二进制文件");
        return false;
    }
#ifdef _WIN32
    wchar_t wp[1024];
    if (!hv_path_to_wide(utf8_path, wp, sizeof wp / sizeof wp[0])) {
        if (err && err_cap) snprintf(err, err_cap, "文件路径无效");
        return false;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(wp, GetFileExInfoStandard, &fad)) {
        if (err && err_cap) {
            DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
                snprintf(err, err_cap, "文件不存在");
            else
                snprintf(err, err_cap, "无法读取文件信息（错误 %lu）", (unsigned long)e);
        }
        return false;
    }
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        if (err && err_cap) snprintf(err, err_cap, "路径是目录，不是文件");
        return false;
    }
    ULARGE_INTEGER li;
    li.HighPart = fad.nFileSizeHigh;
    li.LowPart = fad.nFileSizeLow;
    if (li.QuadPart > (ULONGLONG)HV_BINARY_MAX) {
        if (err && err_cap)
            snprintf(err, err_cap, "文件过大（%llu 字节，最大 32 MiB）",
                     (unsigned long long)li.QuadPart);
        return false;
    }
    if (size_out) *size_out = (size_t)li.QuadPart;
    return true;
#else
    if (err && err_cap) snprintf(err, err_cap, "当前平台不支持文件请求体");
    return false;
#endif
}

/* max_read：最多读取的字节数（0 = 读完整文件，上限 HV_BINARY_MAX）。
 * 返回的缓冲 malloc 分配、附加 NUL 结尾；full_out 给完整文件大小（可能大于
 * 实际读取的 *read_out，用于 Content 预览只显示前一段）。 */
char *hv_read_file(const char *utf8_path, size_t max_read, size_t *read_out,
                   size_t *full_out, char *err, size_t err_cap) {
    if (read_out) *read_out = 0;
    if (full_out) *full_out = 0;
    size_t full = 0;
    if (!hv_file_info(utf8_path, &full, err, err_cap)) return NULL;
    if (full_out) *full_out = full;
    size_t want = full;
    if (max_read > 0 && want > max_read) want = max_read;
#ifdef _WIN32
    wchar_t wp[1024];
    if (!hv_path_to_wide(utf8_path, wp, sizeof wp / sizeof wp[0])) {
        if (err && err_cap) snprintf(err, err_cap, "文件路径无效");
        return NULL;
    }
    FILE *f = _wfopen(wp, L"rb");
    if (!f) {
        if (err && err_cap) {
            DWORD e = GetLastError();
            snprintf(err, err_cap, "无法打开文件（错误 %lu）", (unsigned long)e);
        }
        return NULL;
    }
    char *buf = (char *)malloc(want + 1);
    if (!buf) {
        fclose(f);
        if (err && err_cap) snprintf(err, err_cap, "内存不足，无法读取文件");
        return NULL;
    }
    size_t got = want > 0 ? fread(buf, 1, want, f) : 0;
    fclose(f);
    if (want > 0 && got != want) {
        free(buf);
        if (err && err_cap) snprintf(err, err_cap, "读取文件失败（只读到 %zu / %zu 字节）", got, want);
        return NULL;
    }
    buf[got] = 0;
    if (read_out) *read_out = got;
    return buf;
#else
    if (err && err_cap) snprintf(err, err_cap, "当前平台不支持文件请求体");
    return NULL;
#endif
}
