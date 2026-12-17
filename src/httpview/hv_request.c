/* ============================================================================
 *  hv_request.c —— 单个 HTTP 请求页
 * ----------------------------------------------------------------------------
 *  布局（上 / 中 / 下）：
 *
 *    ┌──────────────────────────────────────────────────────────────┐
 *    │ GET ▾ │ https://…                                  │  Send   │ ★ │
 *    ├──────────────────────────────────────────────────────────────┤
 *    │ Params │ Authorization │ Headers │ Body │ Options             │
 *    │   （当前页签内容，可滚动）                                     │
 *    ├──────────────────────────────────────────────────────────────┤
 *    │ Body │ Headers                              200 OK 123ms 1.2KB│
 *    │   （响应体按格式自动渲染 / 响应头列表）                         │
 *    └──────────────────────────────────────────────────────────────┘
 *
 *  上段用 CUI 的 cui_request_bar（方法下拉 + URL 输入框 + Send/Cancel），
 *  后面跟一个收藏星标按钮。中段用 cui_tabs；Params / Headers 用
 *  cui_kv_editor，Body 用 cui_code_editor，Options 用开关与输入框。
 *  下段由 hv_response.c 负责。
 * ==========================================================================*/

#include "httpview_internal.h"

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
    (void)p;
    if (!req || !req->loading) return;
    if (req->in_flight) httpx_cancel(req->in_flight);
}

/* 一次请求的线格式拆解：URL / 方法 / 头列表 / 体 / 超时，以及原始报文预览
 * 需要的 Host 与请求目标。发送与 Content 页签共用 build_wire，保证预览与真正
 * 发出的请求一致（不含 libcurl 内部可能添加的 Connection 等头）。 */
typedef struct hv_wire {
    char url[HV_URL_CAP + 512];
    const char *method;
    const char *hdrs[HV_MAX_HEADERS + 6];
    int nhdrs;
    char hdr_store[HV_MAX_HEADERS][320];
    char auth_hdr[1600];
    char ct_line[96];
    const char *body;                       /* NULL = 不发送体；"" = 显式空体 */
    size_t body_len;
    int timeout;
    char host[200];
    char target[HV_URL_CAP + 64];
    char err[160];
} hv_wire;

static bool hv_req_build_wire(hv_request *req, hv_wire *w) {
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
    if (m < 0 || m > 6) m = 0;
    w->method = cui_http_method_name(m);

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
    const char *ct = NULL;
    switch (sp->body_kind) {
    case HV_BODY_JSON: ct = "application/json"; break;
    case HV_BODY_TEXT: ct = "text/plain; charset=utf-8"; break;
    case HV_BODY_XML: ct = "application/xml"; break;
    case HV_BODY_FORM: ct = "application/x-www-form-urlencoded"; break;
    default: break;
    }
    if (ct && sp->body && !hv_spec_has_header(sp, "Content-Type")) {
        snprintf(w->ct_line, sizeof w->ct_line, "Content-Type: %s", ct);
        w->hdrs[nh++] = w->ct_line;
    }

    const char *body = NULL;
    size_t body_len = 0;
    if (sp->body_kind != HV_BODY_NONE && sp->body) {
        body = sp->body;
        body_len = strlen(sp->body);
    } else if (m == CUI_HTTP_POST || m == CUI_HTTP_PUT || m == CUI_HTTP_PATCH) {
        /* 带体方法但 body 为「无」：显式送空体（Content-Length: 0），并删掉
         * libcurl 给 POST 默认加的 application/x-www-form-urlencoded，避免
         * 服务端把空 POST 当成表单；顺带压掉 Expect: 100-continue 的等待。 */
        body = "";
        body_len = 0;
        if (!hv_spec_has_header(sp, "Content-Type")) w->hdrs[nh++] = "Content-Type:";
        if (!hv_spec_has_header(sp, "Expect")) w->hdrs[nh++] = "Expect:";
    }
    w->body = body;
    w->body_len = body_len;
    w->nhdrs = nh;
    w->timeout = hv_parse_timeout(sp);
    return true;
}

void hv_req_send(http_page *p, hv_request *req) {
    if (!p || !req || req->loading || !req->used) return;
    hv_spec *sp = &req->spec;
    hv_wire w;
    if (!hv_req_build_wire(req, &w)) {
        hv_req_fail(p, req, w.err[0] ? w.err : "请求参数无效");
        return;
    }
    if (strcmp(w.url, sp->url) != 0) hv_str_copy(sp->url, sizeof sp->url, w.url);
    sp->timeout_ms = w.timeout;
    snprintf(sp->timeout_text, sizeof sp->timeout_text, "%d", w.timeout);

    if (!p->client) {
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

/* 把请求拼成可直接阅读的 HTTP/1.1 报文（请求行 + Host/User-Agent/Accept +
 * 全部请求头 + Content-Length + 空行 + 请求体）。失败时 buf 写入错误原因。 */
static bool hv_render_raw_request(hv_request *req, char *buf, size_t cap) {
    hv_wire w;
    if (buf && cap) buf[0] = 0;
    if (!hv_req_build_wire(req, &w)) {
        if (buf && cap) snprintf(buf, cap, "%s", w.err[0] ? w.err : "无法生成请求包");
        return false;
    }
    size_t o = 0;
    hv_raw_putf(buf, cap, &o, "%s %s HTTP/1.1\r\n", w.method, w.target);
    if (w.host[0] && !hv_spec_has_header(&req->spec, "Host"))
        hv_raw_putf(buf, cap, &o, "Host: %s\r\n", w.host);
    if (!hv_spec_has_header(&req->spec, "User-Agent"))
        hv_raw_putf(buf, cap, &o, "User-Agent: CIMTools/1.0\r\n");
    if (!hv_spec_has_header(&req->spec, "Accept"))
        hv_raw_putf(buf, cap, &o, "Accept: */*\r\n");
    for (int i = 0; i < w.nhdrs; i++)
        hv_raw_putf(buf, cap, &o, "%s\r\n", w.hdrs[i]);
    if (w.body && !hv_spec_has_header(&req->spec, "Content-Length"))
        hv_raw_putf(buf, cap, &o, "Content-Length: %zu\r\n", w.body_len);
    hv_raw_put(buf, cap, &o, "\r\n", 2);
    if (w.body && w.body_len) {
        size_t room = cap > 1 + o ? cap - 1 - o : 0;
        size_t bn = w.body_len < room ? w.body_len : room;
        if (bn) hv_raw_put(buf, cap, &o, w.body, bn);
    }
    return true;
}

static void hv_draw_content_tab(cui_ctx *ui, http_page *p, hv_request *req) {
    char ed[64];
    hv_rid(ed, sizeof ed, req, "content.ed");
    if (!req->spec.url[0]) {
        cui_text(ui, "填写 URL 后在这里查看将发送的原始 HTTP 请求包（请求行、请求头与请求体）。",
                 .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        return;
    }
    size_t cap = 0;
    char *buf = hv_raw_buf(p, HV_BODY_CAP + 65536, &cap);
    if (!buf) {
        cui_text(ui, "原始请求包缓冲不可用（内存不足）", .size = 12, .color = CUI_COLOR_DANGER);
        return;
    }
    if (!hv_render_raw_request(req, buf, cap)) {
        cui_text(ui, buf, .size = 12, .color = CUI_COLOR_DANGER);
        return;
    }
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
    char bkind[64], ed[64];
    hv_rid(bkind, sizeof bkind, req, "body.kind");
    hv_rid(ed, sizeof ed, req, "body.editor");
    static const char *const kinds[] = { "无", "JSON", "Text", "XML", "Form (URL-encoded)" };
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_text(ui, "Body 类型", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            int bk = sp->body_kind;
            if (bk < 0 || bk >= HV_BODY_COUNT) bk = HV_BODY_NONE;
            if (cui_select(ui, bkind, kinds, HV_BODY_COUNT, &bk, .width = CUI_PX(190))) {
                if (bk < 0 || bk >= HV_BODY_COUNT) bk = HV_BODY_NONE;
                sp->body_kind = bk;
            }
            if (sp->body_kind != HV_BODY_NONE)
                cui_text(ui, "发送时自动补默认 Content-Type（Headers 已有则用你的）",
                         .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        }
        if (sp->body_kind == HV_BODY_NONE) {
            cui_text(ui, "当前不发送请求体。选择 Body 类型后即可编辑内容。",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        } else if (!sp->body || sp->body_cap == 0) {
            cui_text(ui, "请求体缓冲不可用", .size = 12, .color = CUI_COLOR_DANGER);
        } else {
            const char *lang = sp->body_kind == HV_BODY_JSON ? "json" : "text";
            const char *ph = "请求体内容…";
            if (sp->body_kind == HV_BODY_JSON) ph = "{ \"key\": \"value\" }";
            else if (sp->body_kind == HV_BODY_FORM) ph = "key1=value1&key2=value2";
            else if (sp->body_kind == HV_BODY_XML) ph = "<root><item>value</item></root>";
            cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
                cui_code_editor(ui, ed, sp->body, sp->body_cap, .lang = lang,
                                .height = -1, .size = 12, .placeholder = ph);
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
            cui_switch(ui, "跟随重定向", &sp->follow,
                       .description = "自动跟随 3xx 跳转（最多 5 次）");
            cui_switch(ui, "校验 TLS 证书", &sp->verify,
                       .description = "关闭后接受自签名 / 过期证书，仅建议调试时使用");
            cui_input(ui, tid, sp->timeout_text, sizeof sp->timeout_text,
                      .label = "总超时（毫秒，100–600000）", .placeholder = "30000",
                      .width = CUI_PX(240), .digits_only = true,
                      .hint = "默认 30000");
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 收藏                                                                      */
/* ------------------------------------------------------------------------ */

static void hv_bookmark_request(cui_ctx *ui, http_page *p, hv_request *req) {
    if (!req->spec.url[0]) {
        cui_toast(ui, "请先填写请求 URL 再收藏", .tone = CUI_TONE_WARNING);
        return;
    }
    bool updating = hv_store_find_id(&p->store, req->fav_id) >= 0;
    char name[128], tag[64];
    hv_auto_name_tag(&req->spec, name, sizeof name, tag, sizeof tag);
    int idx = hv_store_update_or_add(&p->store, &req->fav_id, &req->spec, name, tag);
    if (idx < 0) {
        cui_toast(ui, "收藏失败：request.json 最多保存 64 个收藏", .tone = CUI_TONE_DANGER);
        return;
    }
    hv_store_save(&p->store);
    p->store_dirty = false;
    cui_toast(ui, updating ? "已更新收藏" : "已收藏当前接口",
              .tone = CUI_TONE_SUCCESS,
              .description = p->store.err[0] ? p->store.err : "已保存到 request.json");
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
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .pad_x = 12, .pad_y = 10) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_box(ui, .width = CUI_GROW(1), .height = CUI_FIT) {
                    char prev_url[HV_URL_CAP];
                    hv_str_copy(prev_url, sizeof prev_url, sp->url);
                    cui_request_bar_result rb = cui_request_bar(
                        ui, barid, &sp->method, sp->url, sizeof sp->url,
                        .loading = req->loading,
                        .placeholder = "https://api.example.com/v1/items");
                    if (rb.changed && strcmp(prev_url, sp->url) != 0) {
                        /* 只在 URL 文本变时从查询串重建参数表；只切方法不该把
                         * 用户禁用/暂存的参数行冲掉。 */
                        int np = cui_url_params(sp->url, sp->params, HV_MAX_PARAMS);
                        if (np < 0) np = 0;
                        sp->param_count = np;
                    }
                    if (rb.send) hv_req_send(p, req);
                    else if (rb.cancel) hv_req_cancel(p, req);
                }
                if (cui_icon_button(ui, CUI_ICON_BOOKMARK,
                                    .tooltip = req->fav_id > 0 ? "更新收藏" : "收藏当前接口",
                                    .selected = req->fav_id > 0,
                                    .variant = CUI_BUTTON_OUTLINE)) {
                    hv_bookmark_request(ui, p, req);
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
