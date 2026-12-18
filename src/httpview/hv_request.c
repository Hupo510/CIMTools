/* ============================================================================
 *  hv_request.c —— 单个 HTTP 请求页
 * ----------------------------------------------------------------------------
 *  布局（上 / 中 / 下）：
 *
 *    ┌──────────────────────────────────────────────────────────────┐
 *    │ GET ▾ │ https://…                                  │  Send   │ ★ │
 *    ├──────────────────────────────────────────────────────────────┤
 *    │ Params │ Authorization │ Headers │ Body │ Options │ Content   │
 *    │   （当前页签内容，可滚动）                                     │
 *    ├──────────────────────────────────────────────────────────────┤
 *    │ Body │ Headers │ Content          Status: 200 OK Duration: … │
 *    │   （响应体按格式自动渲染 / 响应头列表 / 原始响应报文）           │
 *    └──────────────────────────────────────────────────────────────┘
 *
 *  上段用 CUI 的 cui_request_bar（方法下拉含 WEBSOCKET + URL 输入框 +
 *  Send/Cancel；WebSocket 下变 Connect/Disconnect），后面跟一个收藏星标按钮。中段用 cui_tabs；Params / Headers 用
 *  cui_kv_editor；Body 用单选切换 none / form-data / x-www-form-urlencoded /
 *  raw（Text/JSON/XML/HTML/JavaScript）/ binary（文件选择）/ GraphQL（Query +
 *  Variables 双编辑器）；Options 用开关与输入框；Content 预览原始请求包。
 *  下段由 hv_response.c 负责。
 * ==========================================================================*/

#include "httpview_internal.h"

#include <jansson.h>
#include <stdarg.h>

/* ------------------------------------------------------------------------ */
/* 小工具                                                                    */
/* ------------------------------------------------------------------------ */

static void hv_rid(char *out, size_t cap, const hv_request *req, const char *name) {
    snprintf(out, cap, "http.r%llu.%s", (unsigned long long)req->id, name);
}

static bool hv_key_matches(const char *key, const char *name) {
    if (!key || !name) return false;
    while (*key == ' ' || *key == '\t') key++;
    size_t kn = strlen(key);
    while (kn > 0 && (key[kn - 1] == ' ' || key[kn - 1] == '\t')) kn--;
    size_t nn = strlen(name);
    if (kn != nn) return false;
    for (size_t i = 0; i < nn; i++) {
        int a = (unsigned char)key[i], b = (unsigned char)name[i];
        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b) return false;
    }
    return true;
}

static bool hv_spec_has_header(const hv_spec *sp, const char *name) {
    if (!sp) return false;
    for (int i = 0; i < sp->header_count && i < HV_MAX_HEADERS; i++) {
        if (!sp->headers[i].enabled) continue;
        if (hv_key_matches(sp->headers[i].key, name)) return true;
    }
    return false;
}

static void hv_req_fail(http_page *p, hv_request *req, const char *msg) {
    hv_resp_clear(p, req);
    req->has_response = true;
    req->resp_status = 0;
    req->resp_seconds = 0;
    req->resp_bytes = 0;
    req->resp_ctype[0] = 0;
    req->resp_status_line[0] = 0;
    hv_str_copy(req->resp_err, sizeof req->resp_err, msg ? msg : "请求失败");
    req->resp_tab = HV_RESP_BODY;
    req->loading = false;
}

/* ------------------------------------------------------------------------ */
/* 发送 / 取消                                                               */
/* ------------------------------------------------------------------------ */

void hv_req_cancel(http_page *p, hv_request *req) {
    if (!req) return;
    if (req->spec.method == CUI_HTTP_WEBSOCKET) {
        hv_ws_disconnect(p, req, "用户断开");
        return;
    }
    if (!req->loading) return;
    if (req->in_flight) httpx_cancel(req->in_flight);
}

/* 一次请求的线格式拆解：URL / 方法 / 头列表 / 体 / 超时，以及原始报文预览
 * 需要的 Host 与请求目标。发送与 Content 页签共用 build_wire，保证预览与真正
 * 发出的请求一致（不含 libcurl 内部可能添加的 Connection 等头）。 */
#define HV_FORM_BOUNDARY "----CIMToolsFormBoundary7MA4YWxkTrZu0gW"

typedef struct hv_wire {
    char url[HV_URL_CAP + 512];
    const char *method;
    const char *hdrs[HV_MAX_HEADERS + 6];
    int nhdrs;
    char hdr_store[HV_MAX_HEADERS][320];
    char auth_hdr[1600];
    char ct_line[200];
    const char *body;                       /* NULL = 不发送体；"" = 显式空体 */
    size_t body_len;                        /* 实际发送 / 预览的字节数 */
    size_t body_full_len;                   /* 完整长度（binary 预览截断时 > body_len） */
    bool body_binary;                       /* 预览时按 \\xHH 转义 */
    bool body_truncated;
    char *body_alloc;                       /* 生成的请求体（form/urlencoded/graphql/binary） */
    int timeout;
    char host[200];
    char target[HV_URL_CAP + 64];
    char err[200];
} hv_wire;

static void hv_wire_free(hv_wire *w) {
    if (!w) return;
    free(w->body_alloc);
    w->body_alloc = NULL;
    w->body = NULL;
}

/* ---- 可追加字符串缓冲（生成各类请求体） ---------------------------------- */
typedef struct hv_sb {
    char *p;
    size_t len, cap;
    bool oom;
} hv_sb;

static void hv_sb_reserve(hv_sb *b, size_t extra) {
    if (b->oom) return;
    if (extra > (size_t)-1 - b->len - 1) { b->oom = true; return; }
    size_t need = b->len + extra + 1;
    if (need <= b->cap) return;
    size_t nc = b->cap ? b->cap : 256;
    while (nc < need) {
        if (nc > (size_t)-1 / 2) { nc = need; break; }
        nc *= 2;
    }
    char *np = (char *)realloc(b->p, nc);
    if (!np) { b->oom = true; return; }
    b->p = np;
    b->cap = nc;
}

static void hv_sb_put(hv_sb *b, const char *s, size_t n) {
    if (b->oom || n == 0) return;
    hv_sb_reserve(b, n);
    if (b->oom) return;
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

static void hv_sb_puts(hv_sb *b, const char *s) {
    if (s) hv_sb_put(b, s, strlen(s));
}

static void hv_sb_putc(hv_sb *b, char c) { hv_sb_put(b, &c, 1); }

static char *hv_sb_finish(hv_sb *b) {
    if (b->oom) { free(b->p); b->p = NULL; b->len = b->cap = 0; return NULL; }
    if (!b->p) {
        b->p = (char *)malloc(1);
        if (!b->p) return NULL;
        b->p[0] = 0;
        b->cap = 1;
    }
    return b->p;
}

static const char *hv_raw_lang_ctype(int rl) {
    switch (rl) {
    case HV_RAW_JSON: return "application/json";
    case HV_RAW_XML: return "application/xml";
    case HV_RAW_HTML: return "text/html; charset=utf-8";
    case HV_RAW_JAVASCRIPT: return "application/javascript; charset=utf-8";
    default: return "text/plain; charset=utf-8";
    }
}

static const char *hv_raw_lang_editor(int rl) {
    switch (rl) {
    case HV_RAW_JSON: return "json";
    case HV_RAW_XML: return "xml";
    case HV_RAW_HTML: return "html";
    case HV_RAW_JAVASCRIPT: return "javascript";
    default: return "text";
    }
}

static const char *hv_raw_lang_placeholder(int rl) {
    switch (rl) {
    case HV_RAW_JSON: return "{ \"key\": \"value\" }";
    case HV_RAW_XML: return "<root><item>value</item></root>";
    case HV_RAW_HTML: return "<!doctype html><html>…</html>";
    case HV_RAW_JAVASCRIPT: return "console.log(\"hello\");";
    default: return "请求体文本…";
    }
}

/* multipart/form-data：只发送启用的、字段名非空的文本字段。boundary 固定，
 * 以便 Content 预览与真正发送的报文完全一致。 */
static char *hv_build_form_data(const hv_spec *sp, size_t *out_len) {
    hv_sb b = {0};
    for (int i = 0; i < sp->body_field_count && i < HV_MAX_BODY_FIELDS; i++) {
        const cui_kv_pair *kv = &sp->body_fields[i];
        if (!kv->enabled || !kv->key[0]) continue;
        hv_sb_puts(&b, "--" HV_FORM_BOUNDARY "\r\n");
        hv_sb_puts(&b, "Content-Disposition: form-data; name=\"");
        for (const char *q = kv->key; *q; q++) {
            if (*q == '"' || *q == '\\') hv_sb_putc(&b, '\\');
            hv_sb_putc(&b, *q);
        }
        hv_sb_puts(&b, "\"\r\n\r\n");
        hv_sb_puts(&b, kv->value);
        hv_sb_puts(&b, "\r\n");
    }
    hv_sb_puts(&b, "--" HV_FORM_BOUNDARY "--\r\n");
    char *r = hv_sb_finish(&b);
    if (r && out_len) *out_len = b.len;
    return r;
}

static void hv_sb_put_urlenc(hv_sb *b, const char *s) {
    static const char hex[] = "0123456789ABCDEF";
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (keep) {
            hv_sb_putc(b, (char)c);
        } else {
            char e[3] = { '%', hex[c >> 4], hex[c & 15] };
            hv_sb_put(b, e, 3);
        }
    }
}

static char *hv_build_urlencoded(const hv_spec *sp, size_t *out_len) {
    hv_sb b = {0};
    bool first = true;
    for (int i = 0; i < sp->body_field_count && i < HV_MAX_BODY_FIELDS; i++) {
        const cui_kv_pair *kv = &sp->body_fields[i];
        if (!kv->enabled || !kv->key[0]) continue;
        if (!first) hv_sb_putc(&b, '&');
        first = false;
        hv_sb_put_urlenc(&b, kv->key);
        hv_sb_putc(&b, '=');
        hv_sb_put_urlenc(&b, kv->value);
    }
    char *r = hv_sb_finish(&b);
    if (r && out_len) *out_len = b.len;
    return r;
}

static void hv_sb_put_json_str(hv_sb *b, const char *s) {
    static const char hex[] = "0123456789abcdef";
    hv_sb_putc(b, '"');
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        switch (c) {
        case '"': hv_sb_puts(b, "\\\""); break;
        case '\\': hv_sb_puts(b, "\\\\"); break;
        case '\b': hv_sb_puts(b, "\\b"); break;
        case '\f': hv_sb_puts(b, "\\f"); break;
        case '\n': hv_sb_puts(b, "\\n"); break;
        case '\r': hv_sb_puts(b, "\\r"); break;
        case '\t': hv_sb_puts(b, "\\t"); break;
        default:
            if (c < 0x20) {
                char e[6] = { '\\', 'u', '0', '0', hex[c >> 4], hex[c & 15] };
                hv_sb_put(b, e, 6);
            } else {
                hv_sb_putc(b, (char)c);
            }
            break;
        }
    }
    hv_sb_putc(b, '"');
}

/* GraphQL：{"query":"…","variables":{…}}；variables 为空则省略，非法 JSON 报错。 */
static char *hv_build_graphql(const hv_spec *sp, size_t *out_len, char *err, size_t err_cap) {
    const char *q = sp->body ? sp->body : "";
    const char *vars = sp->gql_vars;
    while (*vars == ' ' || *vars == '\t' || *vars == '\r' || *vars == '\n') vars++;
    size_t vn = strlen(vars);
    while (vn > 0 && (vars[vn - 1] == ' ' || vars[vn - 1] == '\t' ||
                      vars[vn - 1] == '\r' || vars[vn - 1] == '\n')) vn--;
    json_t *vobj = NULL;
    if (vn > 0) {
        json_error_t je;
        vobj = json_loadb(vars, vn, 0, &je);
        if (!vobj) {
            if (err && err_cap)
                snprintf(err, err_cap, "GraphQL Variables 不是合法 JSON：%s",
                         je.text[0] ? je.text : "语法错误");
            return NULL;
        }
    }
    hv_sb b = {0};
    hv_sb_puts(&b, "{\"query\":");
    hv_sb_put_json_str(&b, q);
    if (vobj) {
        char *vd = json_dumps(vobj, JSON_COMPACT | JSON_ENSURE_ASCII);
        json_decref(vobj);
        if (!vd) {
            free(b.p);
            if (err && err_cap) snprintf(err, err_cap, "GraphQL Variables 序列化失败");
            return NULL;
        }
        hv_sb_puts(&b, ",\"variables\":");
        hv_sb_puts(&b, vd);
        free(vd);
    }
    hv_sb_putc(&b, '}');
    char *r = hv_sb_finish(&b);
    if (r && out_len) *out_len = b.len;
    return r;
}

static bool hv_req_build_wire(hv_request *req, hv_wire *w, bool preview) {
    hv_spec *sp = &req->spec;
    memset(w, 0, sizeof *w);
    w->method = "GET";
    w->err[0] = 0;

    /* 去首尾空白 + 协议校验 */
    const char *src = sp->url;
    while (*src == ' ' || *src == '\t') src++;
    size_t ul = strlen(src);
    while (ul > 0 && (src[ul - 1] == ' ' || src[ul - 1] == '\t')) ul--;
    if (ul == 0) {
        snprintf(w->err, sizeof w->err, "请先填写请求 URL");
        return false;
    }
    if (ul >= sizeof w->url) ul = sizeof w->url - 1;
    memcpy(w->url, src, ul);
    w->url[ul] = 0;
    if (!hv_str_istarts(w->url, "http://") && !hv_str_istarts(w->url, "https://")) {
        snprintf(w->err, sizeof w->err, "URL 必须以 http:// 或 https:// 开头");
        return false;
    }

    int m = sp->method;
    if (m < 0 || m > CUI_HTTP_WEBSOCKET) m = 0;
    w->method = (m == CUI_HTTP_WEBSOCKET) ? "GET" : cui_http_method_name(m);

    /* Host 与 origin-form 请求目标（GET /path?query HTTP/1.1） */
    const char *auth = strstr(w->url, "://");
    auth = auth ? auth + 3 : w->url;
    const char *p = auth;
    while (*p && *p != '/' && *p != '?' && *p != '#') p++;
    size_t hn = (size_t)(p - auth);
    if (hn >= sizeof w->host) hn = sizeof w->host - 1;
    memcpy(w->host, auth, hn);
    w->host[hn] = 0;
    if (*p == '/') {
        const char *e = p;
        while (*e && *e != '#') e++;
        size_t tn = (size_t)(e - p);
        if (tn >= sizeof w->target - 1) tn = sizeof w->target - 2;
        memcpy(w->target, p, tn);
        w->target[tn] = 0;
    } else if (*p == '?') {
        const char *e = p;
        while (*e && *e != '#') e++;
        size_t tn = (size_t)(e - p);
        if (tn + 1 >= sizeof w->target) tn = sizeof w->target - 2;
        w->target[0] = '/';
        memcpy(w->target + 1, p, tn);
        w->target[tn + 1] = 0;
    } else {
        hv_str_copy(w->target, sizeof w->target, "/");
    }

    /* ---- 认证：Authorization 头或 API Key（头 / 查询参数） ---- */
    w->auth_hdr[0] = 0;
    const char *api_hdr_name = NULL;
    if (sp->auth_kind == HV_AUTH_BEARER && sp->auth_a[0]) {
        snprintf(w->auth_hdr, sizeof w->auth_hdr, "Authorization: Bearer %s", sp->auth_a);
    } else if (sp->auth_kind == HV_AUTH_BASIC && (sp->auth_a[0] || sp->auth_b[0])) {
        char cred[1200];
        snprintf(cred, sizeof cred, "%s:%s", sp->auth_a, sp->auth_b);
        char b64[1700];
        size_t n = strlen(cred);
        if (n > 768) n = 768;
        hv_b64_encode((const unsigned char *)cred, n, b64, sizeof b64);
        snprintf(w->auth_hdr, sizeof w->auth_hdr, "Authorization: Basic %s", b64);
    } else if (sp->auth_kind == HV_AUTH_APIKEY && sp->auth_a[0]) {
        if (hv_str_ieq(hv_auth_in_str(sp), "query")) {
            if (sp->auth_b[0] && !hv_url_append_query(w->url, sizeof w->url, sp->auth_a, sp->auth_b)) {
                snprintf(w->err, sizeof w->err, "URL 过长，无法追加 API Key 查询参数");
                return false;
            }
        } else if (sp->auth_b[0]) {
            snprintf(w->auth_hdr, sizeof w->auth_hdr, "%s: %s", sp->auth_a, sp->auth_b);
            api_hdr_name = sp->auth_a;
        }
    }

    /* ---- 自动 Content-Type（按 Body 类型） ---- */
    const char *ct = NULL;
    char ct_buf[160];
    switch (sp->body_kind) {
    case HV_BODY_FORM_DATA:
        snprintf(ct_buf, sizeof ct_buf, "multipart/form-data; boundary=%s", HV_FORM_BOUNDARY);
        ct = ct_buf;
        break;
    case HV_BODY_URLENCODED: ct = "application/x-www-form-urlencoded"; break;
    case HV_BODY_RAW: ct = hv_raw_lang_ctype(sp->raw_lang); break;
    case HV_BODY_BINARY: ct = "application/octet-stream"; break;
    case HV_BODY_GRAPHQL: ct = "application/json"; break;
    default: break;
    }

    /* ---- 请求头：用户启用的 + 自动认证头 + 自动 Content-Type ---- */
    int nh = 0;
    for (int i = 0; i < sp->header_count && i < HV_MAX_HEADERS && nh < HV_MAX_HEADERS; i++) {
        cui_kv_pair *kv = &sp->headers[i];
        if (!kv->enabled || !kv->key[0]) continue;
        char *line = w->hdr_store[nh];
        if (kv->value[0]) snprintf(line, 320, "%s: %s", kv->key, kv->value);
        else snprintf(line, 320, "%s:", kv->key);
        w->hdrs[nh++] = line;
    }
    if (w->auth_hdr[0]) {
        const char *check = api_hdr_name ? api_hdr_name : "Authorization";
        if (!hv_spec_has_header(sp, check)) w->hdrs[nh++] = w->auth_hdr;
    }
    if (ct && !hv_spec_has_header(sp, "Content-Type")) {
        snprintf(w->ct_line, sizeof w->ct_line, "Content-Type: %s", ct);
        w->hdrs[nh++] = w->ct_line;
    }

    /* ---- 请求体（按 Body 类型生成） ---- */
    const char *body = NULL;
    size_t body_len = 0, full_len = 0;
    bool binary = false, truncated = false;
    char *alloc = NULL;
    switch (sp->body_kind) {
    case HV_BODY_FORM_DATA:
        alloc = hv_build_form_data(sp, &body_len);
        if (!alloc) {
            snprintf(w->err, sizeof w->err, "生成 multipart/form-data 请求体失败（内存不足）");
            return false;
        }
        body = alloc;
        break;
    case HV_BODY_URLENCODED:
        alloc = hv_build_urlencoded(sp, &body_len);
        if (!alloc) {
            snprintf(w->err, sizeof w->err, "生成 application/x-www-form-urlencoded 请求体失败（内存不足）");
            return false;
        }
        body = alloc;
        break;
    case HV_BODY_RAW:
        body = sp->body ? sp->body : "";
        body_len = strlen(body);
        break;
    case HV_BODY_BINARY: {
        char ferr[180] = {0};
        alloc = hv_read_file(sp->body_file, preview ? HV_BINARY_PREVIEW : 0,
                             &body_len, &full_len, ferr, sizeof ferr);
        if (!alloc) {
            snprintf(w->err, sizeof w->err, "%s", ferr[0] ? ferr : "读取二进制请求体失败");
            return false;
        }
        body = alloc;
        binary = true;
        truncated = preview && body_len < full_len;
        break;
    }
    case HV_BODY_GRAPHQL:
        alloc = hv_build_graphql(sp, &body_len, w->err, sizeof w->err);
        if (!alloc) return false;
        body = alloc;
        break;
    default:
        if (m == CUI_HTTP_POST || m == CUI_HTTP_PUT || m == CUI_HTTP_PATCH) {
            /* 带体方法但 body 为「无」：显式送空体（Content-Length: 0），并删掉
             * libcurl 给 POST 默认加的 application/x-www-form-urlencoded，避免
             * 服务端把空 POST 当成表单；顺带压掉 Expect: 100-continue 的等待。 */
            body = "";
            body_len = 0;
            if (!hv_spec_has_header(sp, "Content-Type") && nh < HV_MAX_HEADERS + 5)
                w->hdrs[nh++] = "Content-Type:";
            if (!hv_spec_has_header(sp, "Expect") && nh < HV_MAX_HEADERS + 5)
                w->hdrs[nh++] = "Expect:";
        }
        break;
    }

    w->body = body;
    w->body_len = body_len;
    w->body_full_len = (sp->body_kind == HV_BODY_BINARY) ? full_len : body_len;
    w->body_binary = binary;
    w->body_truncated = truncated;
    w->body_alloc = alloc;
    w->nhdrs = nh;
    w->timeout = hv_parse_timeout(sp);
    return true;
}

void hv_req_send(http_page *p, hv_request *req) {
    if (!p || !req || req->loading || !req->used) return;
    hv_spec *sp = &req->spec;
    if (sp->method == CUI_HTTP_WEBSOCKET) {
        hv_ws_connect(p, req);
        return;
    }
    hv_wire w;
    if (!hv_req_build_wire(req, &w, false)) {
        char msg[200];
        hv_str_copy(msg, sizeof msg, w.err[0] ? w.err : "请求参数无效");
        hv_wire_free(&w);
        hv_req_fail(p, req, msg);
        return;
    }
    if (strcmp(w.url, sp->url) != 0) hv_str_copy(sp->url, sizeof sp->url, w.url);
    sp->timeout_ms = w.timeout;
    snprintf(sp->timeout_text, sizeof sp->timeout_text, "%d", w.timeout);

    if (!p->client) {
        hv_wire_free(&w);
        hv_req_fail(p, req, "HTTP 客户端未初始化（httpx_client_new 失败）");
        return;
    }

    httpx_opts o;
    httpx_opts_default(&o);
    o.url = w.url;
    o.method = w.method;
    o.body = w.body;
    o.body_len = w.body_len;
    o.headers = w.nhdrs > 0 ? w.hdrs : NULL;
    o.nheaders = w.nhdrs;
    o.timeout_ms = w.timeout;
    o.follow = sp->follow ? 1 : 0;
    o.verify = sp->verify ? 1 : 0;

    httpx_req *h = httpx_request(p->client, &o, hv_page_on_done, req);
    hv_wire_free(&w);
    if (!h) {
        hv_req_fail(p, req, "无法提交请求（参数无效或内存不足）");
        return;
    }
    req->in_flight = h;
    req->pending = true;
    req->loading = true;
    req->started_ms = GetTickCount64();
}

/* ---- 原始 HTTP 请求包预览（Content 页签） -------------------------------- */

static void hv_raw_put(char *out, size_t cap, size_t *at, const char *s, size_t n) {
    if (!out || cap == 0 || !at) return;
    if (*at + 1 >= cap) return;
    if (n > cap - 1 - *at) n = cap - 1 - *at;
    memcpy(out + *at, s, n);
    *at += n;
    out[*at] = 0;
}

static void hv_raw_putf(char *out, size_t cap, size_t *at, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof tmp) n = (int)sizeof tmp - 1;
    hv_raw_put(out, cap, at, tmp, (size_t)n);
}

/* 用已拆解好的 hv_wire 拼出可读的 HTTP/1.1 请求包（请求行 + Host/User-Agent/
 * Accept + 全部请求头 + Content-Length + 空行 + 请求体）。 */
static void hv_render_raw_wire(hv_request *req, const hv_wire *w, char *buf, size_t cap) {
    if (buf && cap) buf[0] = 0;
    size_t o = 0;
    hv_raw_putf(buf, cap, &o, "%s %s HTTP/1.1\r\n", w->method, w->target);
    if (w->host[0] && !hv_spec_has_header(&req->spec, "Host"))
        hv_raw_putf(buf, cap, &o, "Host: %s\r\n", w->host);
    if (!hv_spec_has_header(&req->spec, "User-Agent"))
        hv_raw_putf(buf, cap, &o, "User-Agent: CIMTools/1.0\r\n");
    if (!hv_spec_has_header(&req->spec, "Accept"))
        hv_raw_putf(buf, cap, &o, "Accept: */*\r\n");
    for (int i = 0; i < w->nhdrs; i++)
        hv_raw_putf(buf, cap, &o, "%s\r\n", w->hdrs[i]);
    if (w->body && !hv_spec_has_header(&req->spec, "Content-Length"))
        hv_raw_putf(buf, cap, &o, "Content-Length: %zu\r\n",
                    w->body_full_len ? w->body_full_len : w->body_len);
    hv_raw_put(buf, cap, &o, "\r\n", 2);
    if (w->body && w->body_len > 0) {
        if (w->body_binary) {
            static const char hex[] = "0123456789ABCDEF";
            for (size_t i = 0; i < w->body_len; i++) {
                unsigned char c = (unsigned char)w->body[i];
                if (o + 5 >= cap) break;
                if (c >= 0x20 && c <= 0x7E) {
                    buf[o++] = (char)c;
                } else {
                    buf[o++] = '\\';
                    buf[o++] = 'x';
                    buf[o++] = hex[c >> 4];
                    buf[o++] = hex[c & 15];
                }
            }
            buf[o] = 0;
        } else {
            size_t room = cap > 1 + o ? cap - 1 - o : 0;
            size_t bn = w->body_len < room ? w->body_len : room;
            if (bn) hv_raw_put(buf, cap, &o, w->body, bn);
        }
        if (w->body_truncated) {
            const char *note = "\r\n…（二进制文件过大，Content 仅显示前 64 KiB；完整内容随请求发送）";
            if (o + strlen(note) + 1 < cap) hv_raw_put(buf, cap, &o, note, strlen(note));
        }
    }
}

static void hv_draw_content_tab(cui_ctx *ui, http_page *p, hv_request *req) {
    char ed[64];
    hv_rid(ed, sizeof ed, req, "content.ed");
    if (req->spec.method == CUI_HTTP_WEBSOCKET) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8) {
            cui_text(ui, "WebSocket 握手请求", .font = CUI_FONT_MEDIUM, .size = 13,
                     .color = CUI_COLOR_FOREGROUND);
            cui_text(ui, "握手由 libcurl 发起：GET 目标地址并自动附带 Upgrade: websocket、Connection: Upgrade、Sec-WebSocket-Key / Version；认证与 Headers 页签中启用的请求头会一并发送。连接成功后可在 Headers 页签查看服务端的 101 响应头。",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            if (req->spec.url[0])
                cui_text(ui, req->spec.url, .size = 12, .color = CUI_COLOR_TEXT_MUTED,
                         .font = CUI_FONT_MONO);
        }
        return;
    }
    if (!req->spec.url[0]) {
        cui_text(ui, "填写 URL 后在这里查看将发送的原始 HTTP 请求包（请求行、请求头与请求体）。",
                 .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        return;
    }
    hv_wire w;
    if (!hv_req_build_wire(req, &w, true)) {
        char msg[220];
        hv_str_copy(msg, sizeof msg, w.err[0] ? w.err : "无法生成请求包");
        hv_wire_free(&w);
        cui_text(ui, msg, .size = 12, .color = CUI_COLOR_DANGER);
        return;
    }
    /* 请求体可能按 JSON 转义（GraphQL）或二进制转义（条件最多 4 倍），容量留 6 倍余量 */
    size_t need = w.body_len * 6 + 65536;
    size_t cap = 0;
    char *buf = hv_raw_buf(p, need, &cap);
    if (!buf) {
        hv_wire_free(&w);
        cui_text(ui, "原始请求包缓冲不可用（内存不足）", .size = 12, .color = CUI_COLOR_DANGER);
        return;
    }
    hv_render_raw_wire(req, &w, buf, cap);
    hv_wire_free(&w);
    cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
        cui_code_editor(ui, ed, buf, cap, .lang = "text", .height = -1, .size = 12,
                        .read_only = true, .no_line_numbers = true);
    }
}

/* ------------------------------------------------------------------------ */
/* 中段：五个参数页签                                                        */
/* ------------------------------------------------------------------------ */

static void hv_draw_params_tab(cui_ctx *ui, hv_request *req) {
    hv_spec *sp = &req->spec;
    char sid[64], kid[64];
    hv_rid(sid, sizeof sid, req, "params.scroll");
    hv_rid(kid, sizeof kid, req, "params.kv");
    cui_scroll(ui, .id = sid, .width = CUI_FILL, .height = CUI_FILL, .gap = 6) {
        if (cui_kv_editor(ui, kid, sp->params, &sp->param_count, HV_MAX_PARAMS,
                          .key_placeholder = "参数名", .value_placeholder = "参数值")) {
            if (!cui_url_set_params(sp->url, sizeof sp->url, sp->params, sp->param_count))
                cui_toast(ui, "URL 过长，参数未能写回", .tone = CUI_TONE_WARNING);
        }
        cui_text(ui, "查询参数与 URL 的 ? 之后保持同步；取消勾选即从 URL 移除。",
                 .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
    }
}

static void hv_draw_auth_tab(cui_ctx *ui, hv_request *req) {
    hv_spec *sp = &req->spec;
    char sid[64], aid[64], aa[64], ab[64], ain[64];
    hv_rid(sid, sizeof sid, req, "auth.scroll");
    hv_rid(aid, sizeof aid, req, "auth.kind");
    hv_rid(aa, sizeof aa, req, "auth.a");
    hv_rid(ab, sizeof ab, req, "auth.b");
    hv_rid(ain, sizeof ain, req, "auth.in");
    static const char *const kinds[] = { "无认证", "Bearer Token", "Basic Auth", "API Key" };
    static const char *const where[] = { "Header", "Query" };

    cui_scroll(ui, .id = sid, .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10) {
            int ak = sp->auth_kind;
            if (ak < 0 || ak >= HV_AUTH_COUNT) ak = HV_AUTH_NONE;
            if (cui_select(ui, aid, kinds, 4, &ak, .label = "认证方式", .width = CUI_PX(240))) {
                if (ak < 0 || ak >= HV_AUTH_COUNT) ak = HV_AUTH_NONE;
                sp->auth_kind = ak;
            }
            if (sp->auth_kind == HV_AUTH_BEARER) {
                cui_input(ui, aa, sp->auth_a, sizeof sp->auth_a, .label = "Bearer Token",
                          .placeholder = "粘贴访问令牌", .password = true, .clearable = true,
                          .width = CUI_PX(520), .font = CUI_FONT_MONO);
            } else if (sp->auth_kind == HV_AUTH_BASIC) {
                cui_input(ui, aa, sp->auth_a, sizeof sp->auth_a, .label = "用户名",
                          .placeholder = "username", .clearable = true,
                          .width = CUI_PX(520), .font = CUI_FONT_MONO);
                cui_input(ui, ab, sp->auth_b, sizeof sp->auth_b, .label = "密码",
                          .placeholder = "password", .password = true, .clearable = true,
                          .width = CUI_PX(520), .font = CUI_FONT_MONO);
            } else if (sp->auth_kind == HV_AUTH_APIKEY) {
                cui_input(ui, aa, sp->auth_a, sizeof sp->auth_a, .label = "键名",
                          .placeholder = "例如 X-API-Key", .clearable = true,
                          .width = CUI_PX(520), .font = CUI_FONT_MONO);
                cui_input(ui, ab, sp->auth_b, sizeof sp->auth_b, .label = "键值",
                          .placeholder = "API Key 的值", .password = true, .clearable = true,
                          .width = CUI_PX(520), .font = CUI_FONT_MONO);
                int pos = hv_str_ieq(hv_auth_in_str(sp), "query") ? 1 : 0;
                if (cui_select(ui, ain, where, 2, &pos, .label = "添加到", .width = CUI_PX(200)))
                    hv_str_copy(sp->auth_in, sizeof sp->auth_in, pos == 1 ? "query" : "header");
            }
            if (sp->auth_kind != HV_AUTH_NONE) {
                cui_text(ui, "认证信息在发送时自动附加到请求里，不会改动 Headers 列表（手动写了同名请求头则以手动为准）。",
                         .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            }
        }
    }
}

static void hv_draw_headers_tab(cui_ctx *ui, hv_request *req) {
    hv_spec *sp = &req->spec;
    char sid[64], kid[64];
    hv_rid(sid, sizeof sid, req, "headers.scroll");
    hv_rid(kid, sizeof kid, req, "headers.kv");
    cui_scroll(ui, .id = sid, .width = CUI_FILL, .height = CUI_FILL, .gap = 6) {
        cui_kv_editor(ui, kid, sp->headers, &sp->header_count, HV_MAX_HEADERS,
                      .key_placeholder = "Header", .value_placeholder = "值");
        cui_text(ui, "发送时只带上勾选的请求头；敏感值可用右侧锁按钮隐藏显示。",
                 .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
    }
}

static void hv_draw_body_tab(cui_ctx *ui, hv_request *req) {
    hv_spec *sp = &req->spec;
    char ed[80], rawsel[64], fileid[64], pickid[64], fieldid[64], scroll[64];
    if (sp->method == CUI_HTTP_WEBSOCKET) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER,
                   .align = CUI_ALIGN_CENTER, .gap = 8) {
            cui_icon(ui, CUI_ICON_LINK, 26, CUI_COLOR_TEXT_MUTED);
            cui_text(ui, "WebSocket 模式不使用 HTTP 请求体", .size = 13,
                     .color = CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, "握手成功后，在响应区 Frame 页签发送文本或 HEX 二进制消息；请求头与认证仍可在对应页签配置。",
                     .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        }
        return;
    }
    char qed[80], varsed[80];
    hv_rid(ed, sizeof ed, req, "body.editor");
    hv_rid(rawsel, sizeof rawsel, req, "body.rawlang");
    hv_rid(fileid, sizeof fileid, req, "body.file");
    hv_rid(pickid, sizeof pickid, req, "body.pick");
    hv_rid(fieldid, sizeof fieldid, req, "body.fields");
    hv_rid(scroll, sizeof scroll, req, "body.scroll");
    hv_rid(qed, sizeof qed, req, "body.gql.query");
    hv_rid(varsed, sizeof varsed, req, "body.gql.vars");
    static const char *const kinds[HV_BODY_COUNT] = {
        "none", "form-data", "x-www-form-urlencoded", "raw", "binary", "GraphQL"
    };
    static const char *const raw_langs[HV_RAW_COUNT] = {
        "Text", "JSON", "XML", "HTML", "JavaScript"
    };

    if (sp->body_kind < 0 || sp->body_kind >= HV_BODY_COUNT) sp->body_kind = HV_BODY_NONE;
    if (sp->raw_lang < 0 || sp->raw_lang >= HV_RAW_COUNT) sp->raw_lang = HV_RAW_TEXT;
    if (sp->body_field_count < 0) sp->body_field_count = 0;
    if (sp->body_field_count > HV_MAX_BODY_FIELDS) sp->body_field_count = HV_MAX_BODY_FIELDS;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
        /* 类型单选：对齐 Postman 的 Body 分类 */
        int last_kind = sp->body_kind;
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 16, .wrap = true,
                .align = CUI_ALIGN_CENTER) {
            for (int i = 0; i < HV_BODY_COUNT; i++)
                cui_radio(ui, kinds[i], &sp->body_kind, i, .gap = 6);
        }
        if (sp->body_kind < 0 || sp->body_kind >= HV_BODY_COUNT) sp->body_kind = last_kind;

        if (sp->body_kind == HV_BODY_NONE) {
            cui_text(ui, "当前不发送请求体。选择其他类型后即可编辑内容，发送时自动补对应 Content-Type。",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        } else if (sp->body_kind == HV_BODY_FORM_DATA || sp->body_kind == HV_BODY_URLENCODED) {
            if (sp->body_kind == HV_BODY_FORM_DATA)
                cui_text(ui, "multipart/form-data：只发送勾选且字段名非空的文本字段（自动生成 boundary；文件上传请用 binary 或手动改 Headers）。",
                         .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            else
                cui_text(ui, "application/x-www-form-urlencoded：只发送勾选且字段名非空的字段，key/value 自动百分号编码。",
                         .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, "发送时自动补默认 Content-Type（Headers 已有则用你的）。",
                     .size = 12, .color = CUI_COLOR_TEXT_MUTED);
            cui_scroll(ui, .id = scroll, .width = CUI_FILL, .height = CUI_FILL, .gap = 6) {
                cui_kv_editor(ui, fieldid, sp->body_fields, &sp->body_field_count,
                              HV_MAX_BODY_FIELDS,
                              .key_placeholder = sp->body_kind == HV_BODY_FORM_DATA ? "字段名 (name)" : "字段名",
                              .value_placeholder = "字段值", .no_secrets = true);
            }
        } else if (sp->body_kind == HV_BODY_RAW) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_text(ui, "格式", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                int rl = sp->raw_lang;
                if (cui_select(ui, rawsel, raw_langs, HV_RAW_COUNT, &rl, .width = CUI_PX(150))) {
                    if (rl < 0 || rl >= HV_RAW_COUNT) rl = HV_RAW_TEXT;
                    sp->raw_lang = rl;
                }
                char cthint[160];
                snprintf(cthint, sizeof cthint, "默认 Content-Type: %s", hv_raw_lang_ctype(sp->raw_lang));
                cui_text(ui, cthint, .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }
            if (!sp->body || sp->body_cap == 0) {
                cui_text(ui, "请求体缓冲不可用", .size = 12, .color = CUI_COLOR_DANGER);
            } else {
                snprintf(ed, sizeof ed, "http.r%llu.body.editor.%d",
                         (unsigned long long)req->id, sp->raw_lang);
                cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
                    cui_code_editor(ui, ed, sp->body, sp->body_cap,
                                    .lang = hv_raw_lang_editor(sp->raw_lang),
                                    .height = -1, .size = 12,
                                    .placeholder = hv_raw_lang_placeholder(sp->raw_lang));
                }
            }
        } else if (sp->body_kind == HV_BODY_BINARY) {
            cui_text(ui, "binary：发送所选文件的原始字节，默认 Content-Type: application/octet-stream（Headers 已有则用你的），最大 32 MiB。",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            cui_input(ui, fileid, sp->body_file, sizeof sp->body_file,
                      .label = "文件路径", .placeholder = "例如 C://Users//me//file.bin",
                      .width = CUI_PX(620), .clearable = true, .font = CUI_FONT_MONO);
            char btn[80];
            snprintf(btn, sizeof btn, "选择文件…###http.r%llu.binary",
                     (unsigned long long)req->id);
            if (cui_button(ui, btn, .size = CUI_SIZE_SM, .icon = CUI_ICON_FOLDER_OPEN))
                req->body_file_dlg = true;
            cui_file_picker(ui, pickid, &req->body_file_dlg, sp->body_file,
                            sizeof sp->body_file, .title = "选择二进制文件");
            if (sp->body_file[0]) {
                size_t fsz = 0;
                char ferr[180] = {0}, sz[32], info[900];
                if (hv_file_info(sp->body_file, &fsz, ferr, sizeof ferr)) {
                    hv_fmt_bytes(fsz, sz, sizeof sz);
                    snprintf(info, sizeof info, "已选择：%s（%s，%zu 字节）", sp->body_file, sz, fsz);
                    cui_text(ui, info, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                             .nowrap = true, .width = CUI_FILL);
                } else {
                    cui_text(ui, ferr[0] ? ferr : "无法读取文件信息", .size = 12,
                             .color = CUI_COLOR_WARNING);
                }
            }
        } else { /* HV_BODY_GRAPHQL */
            cui_text(ui, "GraphQL：发送时把 Query 与 Variables 打包成 JSON（{\"query\":…,\"variables\":…}），默认 Content-Type: application/json。",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            if (!sp->body || sp->body_cap == 0) {
                cui_text(ui, "请求体缓冲不可用", .size = 12, .color = CUI_COLOR_DANGER);
            } else {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 12) {
                    cui_column(ui, .width = CUI_GROW(1), .height = CUI_FILL, .gap = 4) {
                        cui_text(ui, "Query", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
                            cui_code_editor(ui, qed, sp->body, sp->body_cap, .lang = "graphql",
                                            .height = -1, .size = 12,
                                            .placeholder = "query { viewer { login } }");
                        }
                    }
                    cui_column(ui, .width = CUI_GROW(1), .height = CUI_FILL, .gap = 4) {
                        cui_text(ui, "Variables（JSON，可留空）", .size = 12,
                                 .color = CUI_COLOR_TEXT_SECONDARY);
                        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
                            cui_code_editor(ui, varsed, sp->gql_vars, sizeof sp->gql_vars,
                                            .lang = "json", .height = -1, .size = 12,
                                            .placeholder = "{ \"id\": 1 }");
                        }
                    }
                }
            }
        }
    }
}

static void hv_draw_options_tab(cui_ctx *ui, hv_request *req) {
    hv_spec *sp = &req->spec;
    char sid[64], tid[64];
    hv_rid(sid, sizeof sid, req, "options.scroll");
    hv_rid(tid, sizeof tid, req, "options.timeout");
    cui_scroll(ui, .id = sid, .width = CUI_FILL, .height = CUI_FILL, .gap = 6) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 12) {
            if (sp->method != CUI_HTTP_WEBSOCKET)
                cui_switch(ui, "跟随重定向", &sp->follow,
                           .description = "自动跟随 3xx 跳转（最多 5 次）");
            cui_switch(ui, "校验 TLS 证书", &sp->verify,
                       .description = "关闭后接受自签名 / 过期证书，仅建议调试时使用");
            cui_input(ui, tid, sp->timeout_text, sizeof sp->timeout_text,
                      .label = sp->method == CUI_HTTP_WEBSOCKET ? "握手超时（毫秒，100–600000）"
                                                                  : "总超时（毫秒，100–600000）",
                      .placeholder = "30000", .width = CUI_PX(240), .digits_only = true,
                      .hint = sp->method == CUI_HTTP_WEBSOCKET
                                  ? "仅限制握手阶段；连接建立后不受此超时限制" : "默认 30000");
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 收藏                                                                      */
/* ------------------------------------------------------------------------ */

static bool hv_has_word(const char *s) {
    for (; s && *s; s++) {
        if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') return true;
    }
    return false;
}

/* 收藏名称输入弹层。与串口页收藏一致：星标打开弹层，输入名称后保存。
 * 返回 0 = 未操作，1 = 保存，2 = 取消；关闭弹层留给调用方（弹层作用域内
 * cui_popover_close 用同一字符串算出的 id 不同，关不掉）。 */
static int hv_fav_dialog(cui_ctx *ui, http_page *p, hv_request *req) {
    int act = 0;
    char dlg_id[96], in_id[112], line[192];
    hv_rid(dlg_id, sizeof dlg_id, req, "favdlg");
    /* 输入框 id 带打开代数：CUI 的 autofocus 只在控件首次建立状态时生效，
     * 每次重新打开用新 id 才能再次自动聚焦。 */
    snprintf(in_id, sizeof in_id, "%s.name.%u", dlg_id, req->fav_dlg_gen);
    bool updating = hv_store_find_id(&p->store, req->fav_id) >= 0;
    hv_request_label(req, line, sizeof line);
    cui_popover(ui, dlg_id, .placement = CUI_PLACE_BOTTOM_END, .width = 340) {
        cui_column(ui, .width = CUI_FILL, .gap = 10) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 2) {
                cui_text(ui, updating ? "更新收藏名称" : "收藏当前接口",
                         .size = 13, .color = CUI_COLOR_FOREGROUND);
                cui_text(ui, line, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }
            int r = cui_input(ui, in_id, req->fav_name, sizeof req->fav_name,
                              .placeholder = "给收藏起个名称，如「获取订单列表」",
                              .autofocus = req->fav_focus, .clearable = true);
            req->fav_focus = false;       /* 只在打开那一帧抢焦点 */
            bool ok = hv_has_word(req->fav_name);
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT,
                    .justify = CUI_JUSTIFY_END, .gap = 8, .align = CUI_ALIGN_CENTER) {
                if (cui_button(ui, "取消", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM))
                    act = 2;
                if (cui_button(ui, "保存", .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                               .disabled = !ok) ||
                    ((r & CUI_SUBMITTED) && ok)) {
                    act = 1;
                }
            }
        }
    }
    return act;
}

static void hv_bookmark_request(cui_ctx *ui, http_page *p, hv_request *req) {
    if (!req->spec.url[0]) {
        cui_toast(ui, "请先填写请求 URL 再收藏", .tone = CUI_TONE_WARNING);
        return;
    }
    char name[128];
    snprintf(name, sizeof name, "%s", req->fav_name);
    char *s = name;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t len = strlen(s);
    while (len && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                   s[len - 1] == '\r' || s[len - 1] == '\n')) s[--len] = 0;
    if (!len) return;
    snprintf(req->fav_name, sizeof req->fav_name, "%s", s);   /* 提示与回显用去空白后的名称 */
    bool updating = hv_store_find_id(&p->store, req->fav_id) >= 0;
    char auto_name[128], tag[64];
    hv_auto_name_tag(&req->spec, auto_name, sizeof auto_name, tag, sizeof tag);
    int idx = hv_store_update_or_add(&p->store, &req->fav_id, &req->spec, s, tag);
    if (idx < 0) {
        cui_toast(ui, "收藏失败：request.json 最多保存 64 个收藏", .tone = CUI_TONE_DANGER);
        return;
    }
    hv_store_save(&p->store);
    p->store_dirty = false;
    cui_toast(ui, updating ? "已更新收藏" : "已收藏当前接口",
              .tone = CUI_TONE_SUCCESS,
              .description = p->store.err[0] ? p->store.err : s);
}

/* ------------------------------------------------------------------------ */
/* 请求页整体绘制                                                            */
/* ------------------------------------------------------------------------ */

void hv_draw_request(cui_ctx *ui, http_page *p, int slot) {
    if (!ui || !p || slot < 0 || slot >= HV_MAX_TABS || !p->slots[slot].used) return;
    hv_request *req = &p->slots[slot];
    hv_spec *sp = &req->spec;

    char barid[64], starid[64], tabsid[64], scrollid[64];
    hv_rid(barid, sizeof barid, req, "bar");
    hv_rid(starid, sizeof starid, req, "star");
    hv_rid(tabsid, sizeof tabsid, req, "rtabs");
    hv_rid(scrollid, sizeof scrollid, req, "rtabscroll");
    static const char *const rtab_names[HV_RTAB_COUNT] = {
        "Params", "Authorization", "Headers", "Body", "Options", "Content"
    };

    cui_vec2 vp = cui_viewport_size(ui);
    float mid_h = vp.y * 0.40f;
    if (mid_h < 200.0f) mid_h = 200.0f;
    if (mid_h > 340.0f) mid_h = 340.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        /* ---- 上：方法 / URL / 发送 + 收藏 ---- */
        bool is_ws = sp->method == CUI_HTTP_WEBSOCKET;
        bool ws_live = is_ws && (req->ws_state == HV_WS_CONNECTING ||
                                 req->ws_state == HV_WS_OPEN ||
                                 req->ws_state == HV_WS_CLOSING);
        bool ws_open = is_ws && req->ws_state == HV_WS_OPEN;
        bool ws_closing = is_ws && req->ws_state == HV_WS_CLOSING;
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .pad_x = 12, .pad_y = 10) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_box(ui, .width = CUI_GROW(1), .height = CUI_FIT) {
                    char prev_url[HV_URL_CAP];
                    int prev_method = sp->method;
                    hv_str_copy(prev_url, sizeof prev_url, sp->url);
                    const char *ws_busy_label = ws_open ? "Disconnect" : (ws_closing ? "Closing…" : "Cancel");
                    cui_request_bar_result rb = cui_request_bar(
                        ui, barid, &sp->method, sp->url, sizeof sp->url,
                        .loading = req->loading,
                        .busy = ws_open || ws_closing,
                        .read_only = ws_live,
                        .placeholder = is_ws ? "ws://127.0.0.1:8080/ws"
                                             : "https://api.example.com/v1/items",
                        .action_label = is_ws ? "Connect" : "Send",
                        .action_icon = is_ws ? CUI_ICON_LINK : CUI_ICON_SEND,
                        .busy_label = is_ws ? ws_busy_label : "Cancel",
                        .busy_icon = CUI_ICON_X);
                    if (!ws_live && rb.changed) {
                        if (strcmp(prev_url, sp->url) != 0) {
                            /* 只在 URL 文本变时从查询串重建参数表；只切方法不该把
                             * 用户禁用/暂存的参数行冲掉。 */
                            int np = cui_url_params(sp->url, sp->params, HV_MAX_PARAMS);
                            if (np < 0) np = 0;
                            sp->param_count = np;
                        }
                        if (prev_method == CUI_HTTP_WEBSOCKET && sp->method != CUI_HTTP_WEBSOCKET) {
                            hv_ws_clear(req);
                            req->ws_state = HV_WS_IDLE;
                            req->ws_opened_once = false;
                            req->ws_sel = -1;
                            req->resp_tab = HV_RESP_BODY;
                        }
                    }
                    if (rb.send) hv_req_send(p, req);
                    else if (rb.cancel) hv_req_cancel(p, req);
                }
                if (cui_icon_button(ui, CUI_ICON_BOOKMARK,
                                    .tooltip = req->fav_id > 0 ? "重命名/更新收藏" : "收藏当前接口",
                                    .selected = req->fav_id > 0,
                                    .variant = CUI_BUTTON_OUTLINE)) {
                    if (!req->spec.url[0]) {
                        cui_toast(ui, "请先填写请求 URL 再收藏", .tone = CUI_TONE_WARNING);
                    } else {
                        char dlg_id[96];
                        hv_rid(dlg_id, sizeof dlg_id, req, "favdlg");
                        if (!cui_popover_is_open(ui, dlg_id)) {
                            /* 新收藏留空让用户命名；更新已有收藏时带出当前名称 */
                            int fi = hv_store_find_id(&p->store, req->fav_id);
                            if (fi >= 0)
                                hv_str_copy(req->fav_name, sizeof req->fav_name, p->store.favs[fi].name);
                            else
                                req->fav_name[0] = 0;
                            req->fav_dlg_gen++;
                            req->fav_focus = true;
                        }
                        cui_popover_toggle(ui, dlg_id);
                    }
                }
                {
                    /* 紧跟星标：弹层锚点就是它。关闭与保存写在弹层作用域之外 */
                    char dlg_id[96];
                    hv_rid(dlg_id, sizeof dlg_id, req, "favdlg");
                    int fav_act = hv_fav_dialog(ui, p, req);
                    if (fav_act) {
                        cui_popover_close(ui, dlg_id);
                        if (fav_act == 1) hv_bookmark_request(ui, p, req);
                    }
                }
            }
        }
        cui_separator(ui);

        /* ---- 中：请求参数页签 ---- */
        cui_box(ui, .width = CUI_FILL, .height = CUI_PX(mid_h), .clip = true) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .pad_x = 12, .pad_y = 4,
                        .align = CUI_ALIGN_CENTER) {
                    if (req->req_tab < 0 || req->req_tab >= HV_RTAB_COUNT) req->req_tab = HV_RTAB_PARAMS;
                    cui_tabs(ui, tabsid, rtab_names, HV_RTAB_COUNT, &req->req_tab,
                             .size = CUI_SIZE_SM, .no_rule = true);
                }
                cui_separator(ui);
                cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true,
                        .pad_x = 12, .pad_y = 8) {
                    switch (req->req_tab) {
                    case HV_RTAB_AUTH: hv_draw_auth_tab(ui, req); break;
                    case HV_RTAB_HEADERS: hv_draw_headers_tab(ui, req); break;
                    case HV_RTAB_BODY: hv_draw_body_tab(ui, req); break;
                    case HV_RTAB_OPTIONS: hv_draw_options_tab(ui, req); break;
                    case HV_RTAB_CONTENT: hv_draw_content_tab(ui, p, req); break;
                    case HV_RTAB_PARAMS:
                    default: hv_draw_params_tab(ui, req); break;
                    }
                }
            }
        }
        cui_separator(ui);

        /* ---- 下：响应（Body / Headers + 状态与耗时） ---- */
        hv_draw_response(ui, p, req, slot, mid_h);
    }
}
