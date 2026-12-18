/* ============================================================================
 *  hv_ws.c —— HTTP 请求页的 WebSocket 模式前端逻辑
 * ----------------------------------------------------------------------------
 *  责任：
 *    - 把 hv_spec（方法/URL/请求头/认证/超时/TLS）整理成 httpx_ws 握手参数；
 *    - 作为 httpx_ws 事件回调，在 UI 线程维护会话状态与 Frame 消息列表；
 *    - 绘制响应区 Frame 页签（cui_chat_message 对话气泡 + 发送条）与 Body 页
 *      的单条消息详情（文本用代码编辑器，bin 用 cui_hex_view）。
 *  只操作用户态与 UI；收发的线程切换都在 curl/ext/httpx 内部完成。
 * ==========================================================================*/
#include "httpview_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------ */
/* 小工具                                                                    */
/* ------------------------------------------------------------------------ */

static const char *hv_ws_header_value(const hv_spec *sp, const char *name) {
    if (!sp) return NULL;
    for (int i = 0; i < sp->header_count && i < HV_MAX_HEADERS; i++) {
        const cui_kv_pair *kv = &sp->headers[i];
        if (!kv->enabled || !kv->key[0]) continue;
        if (hv_str_ieq(kv->key, name)) return kv->value;
    }
    return NULL;
}

bool hv_ws_url_scheme(const char *url) {
    if (!url) return false;
    while (*url == ' ' || *url == '\t') url++;
    return hv_str_istarts(url, "ws://") || hv_str_istarts(url, "wss://");
}

static bool hv_ws_parse_hex(const char *s, char **out, size_t *out_len) {
    size_t cap = 0, n = 0;
    char *buf = NULL;
    int hi = -1;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!s) return false;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        int v;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' || c == ':' || c == ';') continue;
        if (c == '0' && (s[1] == 'x' || s[1] == 'X')) { s++; hi = -1; continue; }
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else { free(buf); return false; }
        if (hi < 0) hi = v;
        else {
            if (n + 2 > cap) {
                size_t nc = cap ? cap * 2 : 256;
                char *nb;
                while (nc < n + 2) nc *= 2;
                nb = (char *)realloc(buf, nc);
                if (!nb) { free(buf); return false; }
                buf = nb; cap = nc;
            }
            if (n >= HV_WS_BODY_MAX) { free(buf); return false; }
            buf[n++] = (char)((hi << 4) | v);
            hi = -1;
        }
    }
    if (hi >= 0) { free(buf); return false; }     /* 半个字节 */
    if (!buf) return false;
    if (out) *out = buf; else free(buf);
    if (out_len) *out_len = n;
    return true;
}

static void hv_ws_stamp(char *time, size_t cap) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    if (time && cap) snprintf(time, cap, "%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
}

void hv_fmt_duration(int ms, char *out, size_t cap) {
    int sec;
    if (ms < 0) ms = 0;
    sec = ms / 1000;
    if (sec < 3600) snprintf(out, cap, "%02d:%02d", sec / 60, sec % 60);
    else snprintf(out, cap, "%d:%02d:%02d", sec / 3600, (sec / 60) % 60, sec % 60);
}

static size_t hv_ws_utf8_floor(const char *s, size_t n) {
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return n;
}

static void hv_ws_update_preview(hv_ws_msg *m) {
    size_t cap = sizeof m->preview;
    if (!m) return;
    m->preview[0] = 0;
    if (m->binary) {
        const size_t show_max = 32;      /* 气泡最多展示 32 字节十六进制 */
        size_t o = 0;
        if (m->len == 0) {
            snprintf(m->preview, cap, m->done ? "[HEX 0 B]（空消息）" : "[HEX 0 B] …");
            return;
        }
        o += (size_t)snprintf(m->preview, cap, "[HEX %zu B] ", m->len);
        for (size_t i = 0; i < m->len && i < show_max && o + 4 < cap; i++)
            o += (size_t)snprintf(m->preview + o, cap - o, "%02X ", (unsigned char)m->data[i]);
        if (m->len > show_max || !m->done || m->truncated) {
            size_t l = strlen(m->preview);
            if (l + 4 < cap) snprintf(m->preview + l, cap - l, "…");
        }
        return;
    }
    if (m->len == 0) {
        snprintf(m->preview, cap, "%s", m->done ? "（空消息）" : "…");
        return;
    }
    {
        const size_t show_max = 200;     /* 气泡最多展示 200 字节文本（UTF-8 安全截断） */
        size_t take = m->len < show_max ? m->len : show_max;
        size_t n = 0;
        take = hv_ws_utf8_floor(m->data, take);
        for (size_t i = 0; i < take && n + 2 < cap; i++) {
            unsigned char c = (unsigned char)m->data[i];
            if (c == '\r') continue;
            /* 气泡预览压成单行：换行/制表折成空格，避免大数据量撑成巨幅气泡 */
            if (c == '\n' || c == '\t') m->preview[n++] = ' ';
            else if (c >= 0x20) m->preview[n++] = (char)c;
            else m->preview[n++] = ' ';
        }
        m->preview[n] = 0;
        if (m->len > take || !m->done || m->truncated) {
            char sz[32], tail[96];
            hv_fmt_bytes(m->len, sz, sizeof sz);
            if (!m->done) snprintf(tail, sizeof tail, " …（接收中，已收 %s）", sz);
            else if (m->truncated) snprintf(tail, sizeof tail, " …（超过 256 KiB，仅保留前 %s）", sz);
            else snprintf(tail, sizeof tail, " …（共 %s，双击查看全文）", sz);
            size_t l = strlen(m->preview);
            if (l + strlen(tail) + 1 < cap) snprintf(m->preview + l, cap - l, "%s", tail);
        }
    }
}

static int hv_ws_msg_drop_oldest(hv_request *req) {
    if (!req || req->ws_msg_count <= 0) return 0;
    free(req->ws_msgs[0].data);
    if (req->ws_msg_count > 1)
        memmove(&req->ws_msgs[0], &req->ws_msgs[1],
                sizeof(req->ws_msgs[0]) * (size_t)(req->ws_msg_count - 1));
    req->ws_msg_count--;
    memset(&req->ws_msgs[req->ws_msg_count], 0, sizeof req->ws_msgs[0]);
    if (req->ws_sel >= 0) req->ws_sel = req->ws_sel > 0 ? req->ws_sel - 1 : -1;
    if (req->ws_rx_idx >= 0) req->ws_rx_idx = req->ws_rx_idx > 0 ? req->ws_rx_idx - 1 : -1;
    return 1;
}

static int hv_ws_msg_add(hv_request *req, bool outgoing, bool binary) {
    hv_ws_msg *m;
    int idx;
    if (!req) return -1;
    if (req->ws_msg_count >= HV_WS_MAX_MSGS) hv_ws_msg_drop_oldest(req);
    idx = req->ws_msg_count++;
    m = &req->ws_msgs[idx];
    memset(m, 0, sizeof *m);
    m->outgoing = outgoing;
    m->binary = binary;
    m->done = outgoing;
    m->tick_ms = GetTickCount64();
    hv_ws_stamp(m->time, sizeof m->time);
    m->data = (char *)malloc(1);
    if (m->data) { m->data[0] = 0; m->cap = 1; }
    return idx;
}

static void hv_ws_msg_append(hv_request *req, int idx, const void *data, size_t n) {
    hv_ws_msg *m;
    if (!req || idx < 0 || idx >= req->ws_msg_count || !data || n == 0) return;
    m = &req->ws_msgs[idx];
    if (m->truncated) return;
    if (m->len >= HV_WS_MSG_MAX) { m->truncated = true; return; }
    if (n > HV_WS_MSG_MAX - m->len) { n = HV_WS_MSG_MAX - m->len; m->truncated = true; }
    if (m->len + n + 1 > m->cap) {
        size_t nc = m->cap ? m->cap : 256;
        char *nb;
        while (nc < m->len + n + 1) {
            if (nc > (size_t)HV_WS_MSG_MAX) { nc = HV_WS_MSG_MAX + 1; break; }
            nc *= 2;
        }
        if (nc > HV_WS_MSG_MAX + 1) nc = HV_WS_MSG_MAX + 1;
        nb = (char *)realloc(m->data, nc);
        if (!nb) return;
        m->data = nb;
        m->cap = nc;
    }
    if (!m->data) return;
    memcpy(m->data + m->len, data, n);
    m->len += n;
    m->data[m->len] = 0;
}

void hv_ws_clear(hv_request *req) {
    if (!req) return;
    for (int i = 0; i < req->ws_msg_count && i < HV_WS_MAX_MSGS; i++) {
        free(req->ws_msgs[i].data);
        req->ws_msgs[i].data = NULL;
    }
    req->ws_msg_count = 0;
    req->ws_rx_idx = -1;
    req->ws_sel = -1;
    req->ws_scroll_bottom = false;
    req->ws_scroll_settle = false;
    req->ws_input[0] = 0;
    req->ws_input_kind = 0;
}

/* ------------------------------------------------------------------------ */
/* 握手参数：URL / 认证 / 请求头                                             */
/* ------------------------------------------------------------------------ */

#define HV_WS_HDR_CAP (HV_MAX_HEADERS + 2)

static bool hv_ws_prepare(hv_spec *sp, char *url, size_t url_cap,
                          char hdrs[][320], const char **hdr_ptrs, int hdr_cap,
                          char *auth_buf, size_t auth_cap, int *out_n,
                          char *err, size_t err_cap) {
    const char *src = sp->url;
    size_t ul, nh = 0;
    if (err && err_cap) err[0] = 0;
    *out_n = 0;
    while (*src == ' ' || *src == '\t') src++;
    ul = strlen(src);
    while (ul > 0 && (src[ul - 1] == ' ' || src[ul - 1] == '\t')) ul--;
    if (ul == 0) {
        snprintf(err, err_cap, "请先填写 WebSocket 地址（ws:// 或 wss://）");
        return false;
    }
    if (ul >= url_cap) ul = url_cap - 1;
    memcpy(url, src, ul);
    url[ul] = 0;
    if (!hv_str_istarts(url, "ws://") && !hv_str_istarts(url, "wss://")) {
        if (hv_str_istarts(url, "http://") || hv_str_istarts(url, "https://"))
            snprintf(err, err_cap, "WebSocket 地址请以 ws:// 或 wss:// 开头（https 请改用 wss://）");
        else
            snprintf(err, err_cap, "WebSocket 地址必须以 ws:// 或 wss:// 开头");
        return false;
    }

    /* 认证：与 HTTP 请求同一套规则；API Key 在 Query 时追加到 URL */
    auth_buf[0] = 0;
    const char *auth_check = "Authorization";
    bool auth_ok = true;
    if (sp->auth_kind == HV_AUTH_BEARER && sp->auth_a[0]) {
        snprintf(auth_buf, auth_cap, "Authorization: Bearer %s", sp->auth_a);
    } else if (sp->auth_kind == HV_AUTH_BASIC && (sp->auth_a[0] || sp->auth_b[0])) {
        char cred[1200], b64[1700];
        snprintf(cred, sizeof cred, "%s:%s", sp->auth_a, sp->auth_b);
        hv_b64_encode((const unsigned char *)cred, strlen(cred) > 768 ? 768 : strlen(cred),
                      b64, sizeof b64);
        snprintf(auth_buf, auth_cap, "Authorization: Basic %s", b64);
    } else if (sp->auth_kind == HV_AUTH_APIKEY && sp->auth_a[0]) {
        if (hv_str_ieq(hv_auth_in_str(sp), "query")) {
            if (sp->auth_b[0] && !hv_url_append_query(url, url_cap, sp->auth_a, sp->auth_b))
                auth_ok = false;
        } else if (sp->auth_b[0]) {
            snprintf(auth_buf, auth_cap, "%s: %s", sp->auth_a, sp->auth_b);
            auth_check = sp->auth_a;
        }
    }
    if (!auth_ok) {
        snprintf(err, err_cap, "URL 过长，无法追加 API Key 查询参数");
        return false;
    }

    for (int i = 0; i < sp->header_count && i < HV_MAX_HEADERS && nh < (size_t)hdr_cap; i++) {
        const cui_kv_pair *kv = &sp->headers[i];
        if (!kv->enabled || !kv->key[0]) continue;
        if (kv->value[0]) snprintf(hdrs[nh], 320, "%s: %s", kv->key, kv->value);
        else snprintf(hdrs[nh], 320, "%s:", kv->key);
        hdr_ptrs[nh] = hdrs[nh];
        nh++;
    }
    if (auth_buf[0] && !hv_ws_header_value(sp, auth_check) && nh < (size_t)hdr_cap) {
        hdr_ptrs[nh++] = auth_buf;
    }
    *out_n = (int)nh;
    return true;
}

/* ------------------------------------------------------------------------ */
/* 连接 / 断开 / 事件回调                                                    */
/* ------------------------------------------------------------------------ */

static void hv_ws_local_error(http_page *p, hv_request *req, const char *msg) {
    hv_resp_clear(p, req);
    req->has_response = true;
    req->resp_status = 0;
    req->resp_seconds = 0;
    req->resp_bytes = 0;
    hv_str_copy(req->resp_err, sizeof req->resp_err, msg ? msg : "WebSocket 请求无效");
    req->resp_tab = HV_RESP_BODY;
    req->loading = false;
    req->pending = false;
    req->ws_state = HV_WS_IDLE;
    if (p && p->ui) cui_toast(p->ui, req->resp_err, .tone = CUI_TONE_WARNING);
}

void hv_ws_connect(http_page *p, hv_request *req) {
    if (!p || !req || req->loading || !req->used) return;
    hv_spec *sp = &req->spec;
    if (!p->client) {
        hv_ws_local_error(p, req, "HTTP 客户端未初始化");
        return;
    }
    char url[HV_URL_CAP];
    char hdr_store[HV_WS_HDR_CAP][320];
    const char *hdr_ptrs[HV_WS_HDR_CAP];
    char auth_buf[1600];
    int nh = 0;
    char err[200];
    if (!hv_ws_prepare(sp, url, sizeof url, hdr_store, hdr_ptrs, HV_WS_HDR_CAP,
                       auth_buf, sizeof auth_buf, &nh, err, sizeof err)) {
        hv_ws_local_error(p, req, err);
        return;
    }
    if (strcmp(url, sp->url) != 0) hv_str_copy(sp->url, sizeof sp->url, url);

    hv_ws_clear(req);
    hv_resp_clear(p, req);
    req->ws = NULL;
    req->ws_state = HV_WS_CONNECTING;
    req->ws_opened_once = false;
    req->ws_opened_ms = 0;
    req->ws_closed_ms = 0;
    req->ws_duration_ms = 0;
    req->ws_close_code = 0;
    req->ws_close_reason[0] = 0;
    req->ws_sel = -1;
    req->ws_rx_idx = -1;
    req->ws_scroll_bottom = false;
    req->ws_scroll_settle = false;
    req->resp_err[0] = 0;
    req->resp_tab = HV_RESP_BODY;
    req->started_ms = GetTickCount64();
    req->loading = true;
    req->pending = true;

    httpx_ws_opts o;
    httpx_ws_opts_default(&o);
    o.url = url;
    o.headers = nh > 0 ? hdr_ptrs : NULL;
    o.nheaders = nh;
    o.verify = sp->verify ? 1 : 0;
    o.timeout_ms = hv_parse_timeout(sp);
    o.connect_timeout_ms = o.timeout_ms < 10000 ? o.timeout_ms : 10000;
    o.user_agent = NULL;

    httpx_ws *w = httpx_ws_open(p->client, &o, hv_ws_on_event, req);
    if (!w) {
        hv_ws_local_error(p, req, "无法创建 WebSocket 会话（内存不足或客户端未就绪）");
        return;
    }
    req->ws = w;
}

void hv_ws_disconnect(http_page *p, hv_request *req, const char *reason) {
    (void)p;
    if (!req) return;
    if (req->ws_state == HV_WS_CLOSING) return;
    if (!req->ws) {
        if (req->ws_state != HV_WS_IDLE && req->ws_state != HV_WS_CLOSED) {
            req->ws_state = HV_WS_IDLE;
            req->loading = false;
            req->pending = false;
        }
        return;
    }
    req->ws_state = HV_WS_CLOSING;
    req->loading = false;
    httpx_ws_close(req->ws, 1000, reason ? reason : "");
}

void hv_ws_on_event(void *user, httpx_ws *ws, const httpx_ws_event *ev) {
    hv_request *req = (hv_request *)user;
    http_page *p;
    if (!req || !ev) return;
    p = req->owner;
    if (!p) return;

    if (ev->type == HTTPX_WS_EV_CLOSED) {
        if (ws != req->ws) return;
        req->ws = NULL;
        req->pending = false;
        req->loading = false;
        if (req->closing || !req->used) {
            req->closing = false;
            req->ws_state = HV_WS_IDLE;
            hv_ws_clear(req);
            return;
        }
        {
            ULONGLONG now = GetTickCount64();
            req->ws_closed_ms = now;
            req->ws_state = HV_WS_CLOSED;
            req->ws_close_code = ev->close_code;
            hv_str_copy(req->ws_close_reason, sizeof req->ws_close_reason, ev->close_reason);
            if (req->ws_opened_ms)
                req->ws_duration_ms = now > req->ws_opened_ms ? (int)(now - req->ws_opened_ms) : 0;
            if (req->ws_rx_idx >= 0 && req->ws_rx_idx < req->ws_msg_count) {
                req->ws_msgs[req->ws_rx_idx].done = true;
                hv_ws_update_preview(&req->ws_msgs[req->ws_rx_idx]);
            }
            req->ws_rx_idx = -1;
            if (ev->status != HTTPX_OK || ev->err[0]) {
                const char *msg = ev->err[0] ? ev->err : "WebSocket 连接已断开";
                hv_str_copy(req->resp_err, sizeof req->resp_err, msg);
                if (!req->ws_opened_once) {
                    req->has_response = true;
                    req->resp_status = (int)ev->http_status;
                    req->resp_seconds = req->started_ms && now > req->started_ms
                                            ? (double)(now - req->started_ms) / 1000.0 : 0.0;
                    req->resp_bytes = 0;
                    req->resp_tab = HV_RESP_BODY;
                }
            } else {
                req->resp_err[0] = 0;
            }
        }
        return;
    }

    if (ws != req->ws || !req->used || req->closing) return;

    if (ev->type == HTTPX_WS_EV_OPEN) {
        ULONGLONG now = GetTickCount64();
        req->ws_state = HV_WS_OPEN;
        req->loading = false;
        req->ws_opened_once = true;
        req->ws_opened_ms = now;
        req->ws_closed_ms = 0;
        req->ws_duration_ms = 0;
        req->ws_close_code = 0;
        req->ws_close_reason[0] = 0;
        req->resp_err[0] = 0;
        req->has_response = true;
        req->resp_status = (int)ev->http_status;
        req->resp_seconds = req->started_ms && now > req->started_ms
                                ? (double)(now - req->started_ms) / 1000.0 : 0.0;
        req->resp_bytes = 0;
        free(req->resp_body); req->resp_body = NULL; req->resp_body_len = 0;
        free(req->resp_heads); req->resp_heads = NULL; req->resp_heads_len = 0;
        if (ev->data && ev->data_len) {
            req->resp_heads = (char *)malloc(ev->data_len + 1);
            if (req->resp_heads) {
                memcpy(req->resp_heads, ev->data, ev->data_len);
                req->resp_heads[ev->data_len] = 0;
                req->resp_heads_len = ev->data_len;
            }
        }
        hv_resp_parse_headers(req);
        req->resp_tab = HV_RESP_FRAME;
        req->ws_sel = -1;
        req->ws_rx_idx = -1;
        req->ws_scroll_bottom = true;
        return;
    }

    if (ev->type == HTTPX_WS_EV_TEXT || ev->type == HTTPX_WS_EV_BINARY) {
        bool binary = ev->type == HTTPX_WS_EV_BINARY;
        int idx = req->ws_rx_idx;
        if (ev->message_start || idx < 0 || idx >= req->ws_msg_count ||
            req->ws_msgs[idx].done || req->ws_msgs[idx].outgoing ||
            req->ws_msgs[idx].binary != binary) {
            idx = hv_ws_msg_add(req, false, binary);
        }
        if (idx < 0) return;
        req->ws_rx_idx = idx;
        hv_ws_msg_append(req, idx, ev->data, ev->data_len);
        if (ev->message_done) {
            req->ws_msgs[idx].done = true;
            req->ws_rx_idx = -1;
        }
        hv_ws_update_preview(&req->ws_msgs[idx]);
        req->ws_scroll_bottom = true;
        return;
    }
}

void hv_ws_append_out(hv_request *req, bool binary, const void *data, size_t len) {
    int idx;
    if (!req) return;
    idx = hv_ws_msg_add(req, true, binary);
    if (idx < 0) return;
    hv_ws_msg_append(req, idx, data, len);
    req->ws_msgs[idx].done = true;
    hv_ws_update_preview(&req->ws_msgs[idx]);
    req->ws_scroll_bottom = true;
}

/* ------------------------------------------------------------------------ */
/* Frame 页签                                                                 */
/* ------------------------------------------------------------------------ */

static void hv_ws_send_input(cui_ctx *ui, hv_request *req) {
    if (!req || req->ws_state != HV_WS_OPEN || !req->ws) return;
    if (!req->ws_input[0]) {
        cui_toast(ui, "请输入要发送的内容", .tone = CUI_TONE_WARNING);
        return;
    }
    if (req->ws_input_kind == 1) {
        char *bytes = NULL;
        size_t n = 0;
        if (!hv_ws_parse_hex(req->ws_input, &bytes, &n) || n == 0) {
            free(bytes);
            cui_toast(ui, "请输入合法的十六进制字节（如 48 65 6C 6C 6F）", .tone = CUI_TONE_WARNING);
            return;
        }
        if (n > HV_WS_BODY_MAX) {
            free(bytes);
            cui_toast(ui, "单条消息过长（最大 64 KiB）", .tone = CUI_TONE_WARNING);
            return;
        }
        if (!httpx_ws_send_binary(req->ws, bytes, n)) {
            free(bytes);
            cui_toast(ui, "发送失败：WebSocket 会话已关闭或内存不足", .tone = CUI_TONE_DANGER);
            return;
        }
        hv_ws_append_out(req, true, bytes, n);
        free(bytes);
    } else {
        size_t n = strlen(req->ws_input);
        if (n > HV_WS_BODY_MAX) {
            cui_toast(ui, "单条消息过长（最大 64 KiB）", .tone = CUI_TONE_WARNING);
            return;
        }
        if (!httpx_ws_send_text(req->ws, req->ws_input, n)) {
            cui_toast(ui, "发送失败：WebSocket 会话已关闭或内存不足", .tone = CUI_TONE_DANGER);
            return;
        }
        hv_ws_append_out(req, false, req->ws_input, n);
    }
    req->ws_input[0] = 0;
    req->ws_scroll_bottom = true;
}

void hv_draw_resp_chat(cui_ctx *ui, http_page *p, hv_request *req, float mid_h) {
    (void)p; (void)mid_h;
    if (!ui || !req) return;
    char scrollid[96], compid[96], selid[96], disid[96];
    snprintf(scrollid, sizeof scrollid, "http.r%llu.wschat.scroll", (unsigned long long)req->id);
    snprintf(compid, sizeof compid, "http.r%llu.wschat.comp", (unsigned long long)req->id);
    snprintf(selid, sizeof selid, "http.r%llu.wschat.kind", (unsigned long long)req->id);
    snprintf(disid, sizeof disid, "http.r%llu.wschat.dis", (unsigned long long)req->id);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 6) {
        /* 消息滚动区 */
        /* 新消息到达当帧内容高度尚未刷新，scroll_to 只能按旧高度夹取；
         * 连续对齐两帧，等布局稳定后停在真正的底部。 */
        if (req->ws_scroll_bottom) cui_scroll_to(ui, scrollid, 1e9f);
        cui_scroll(ui, .id = scrollid, .width = CUI_FILL, .height = CUI_FILL, .gap = 2) {
            if (req->ws_msg_count == 0) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .align = CUI_ALIGN_CENTER,
                           .gap = 6, .pad_y = 28) {
                    cui_icon(ui, CUI_ICON_MESSAGE_SQUARE, 30, CUI_COLOR_TEXT_MUTED);
                    cui_text(ui, req->ws_state == HV_WS_OPEN ? "已连接，等待消息…" : "暂无消息",
                             .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
                    if (req->ws_state == HV_WS_OPEN)
                        cui_text(ui, "在下方输入消息发送；左侧为服务端、右侧为本端；双击气泡在 Body 查看完整内容。",
                                 .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                }
            } else {
                cui_id sid = cui_make_id(ui, scrollid);
                cui_rect vr = cui_get_rect(ui, sid);
                cui_vec2 mp = cui_mouse_pos(ui);
                bool down_click = cui_mouse_clicked(ui, CUI_MOUSE_LEFT);
                bool dbl_click = cui_mouse_double_clicked(ui, CUI_MOUSE_LEFT);
                for (int i = 0; i < req->ws_msg_count; i++) {
                    hv_ws_msg *m = &req->ws_msgs[i];
                    char mid[96];
                    snprintf(mid, sizeof mid, "http.r%llu.wsmsg.%d", (unsigned long long)req->id, i);
                    cui_id boxid = cui_make_id(ui, mid);
                    cui_rect rr = cui_get_rect(ui, boxid);
                    bool in_row = rr.w > 0 && mp.x >= rr.x && mp.x <= rr.x + rr.w &&
                                  mp.y >= rr.y && mp.y <= rr.y + rr.h;
                    bool in_view = vr.w > 0 && mp.x >= vr.x && mp.x <= vr.x + vr.w &&
                                   mp.y >= vr.y && mp.y <= vr.y + vr.h;
                    bool hover = in_row && in_view;
                    bool selected = req->ws_sel == i;
                    if (down_click && hover) {
                        req->ws_sel = i;
                        selected = true;
                        if (dbl_click) req->resp_tab = HV_RESP_BODY;   /* 双击气泡跳到 Body 详情 */
                    }
                    cui_color row_bg;
                    memset(&row_bg, 0, sizeof row_bg);
                    if (selected) row_bg = CUI_COLOR_ACCENT_SUBTLE;
                    else if (hover) row_bg = CUI_COLOR_HOVER;

                    cui_box(ui, .id = mid, .width = CUI_FILL, .height = CUI_FIT,
                            .pad_x = 6, .pad_y = 3, .radius = 10, .bg = row_bg) {
                        const char *txt = m->preview[0] ? m->preview : "（空消息）";
                        cui_chat_message(ui, txt,
                            .mine = m->outgoing,
                            .author = m->outgoing ? NULL : "服务端",
                            .time = m->time,
                            .status = m->outgoing ? (m->done ? "已发送" : "发送中") : NULL,
                            .grouped = false,
                            .last_in_group = true,
                            .no_avatar = true);
                    }
                }
            }
            if (req->ws_state == HV_WS_CLOSING) {
                cui_chat_divider(ui, "正在断开连接…");
            } else if (req->ws_state == HV_WS_CLOSED) {
                char lab[260];
                if (req->resp_err[0])
                    snprintf(lab, sizeof lab, "连接已断开：%s", req->resp_err);
                else if (req->ws_close_code > 0 && req->ws_close_reason[0])
                    snprintf(lab, sizeof lab, "连接已关闭（%d %s）", req->ws_close_code, req->ws_close_reason);
                else if (req->ws_close_code > 0)
                    snprintf(lab, sizeof lab, "连接已关闭（%d）", req->ws_close_code);
                else
                    snprintf(lab, sizeof lab, "连接已关闭");
                cui_chat_divider(ui, lab);
            }
        }
        if (req->ws_scroll_bottom) {
            if (req->ws_scroll_settle) req->ws_scroll_bottom = req->ws_scroll_settle = false;
            else req->ws_scroll_settle = true;
        }

        /* 发送条 */
        if (req->ws_state == HV_WS_OPEN) {
            static const char *const kinds[2] = { "Text", "Binary (HEX)" };
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_text(ui, "发送格式", .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                int k = req->ws_input_kind;
                if (k < 0 || k > 1) k = 0;
                if (cui_select(ui, selid, kinds, 2, &k, .width = CUI_PX(150)))
                    req->ws_input_kind = k;
                cui_text(ui, req->ws_input_kind == 1
                                 ? "按十六进制字节发送，如 48 65 6C 6C 6F（可带空格/0x）"
                                 : "按 UTF-8 文本发送；Enter 或点击「发送」",
                         .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true, .width = CUI_GROW(1));
            }
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .pad_x = 12, .pad_y = 8,
                    .bg = CUI_COLOR_SURFACE, .border = 1, .border_color = CUI_COLOR_BORDER,
                    .radius = 12) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    const char *ph = req->ws_input_kind == 1
                                         ? "输入十六进制字节，如 48 65 6C 6C 6F"
                                         : "输入消息，Enter 发送";
                    int r = cui_input(ui, compid, req->ws_input, sizeof req->ws_input,
                                      .placeholder = ph, .borderless = true,
                                      .width = CUI_GROW(1));
                    bool has = req->ws_input[0] != 0;
                    if (cui_button(ui, "发送", .size = CUI_SIZE_SM, .icon = CUI_ICON_SEND,
                                   .variant = CUI_BUTTON_PRIMARY, .disabled = !has)) {
                        hv_ws_send_input(ui, req);
                    } else if ((r & CUI_SUBMITTED) && has) {
                        hv_ws_send_input(ui, req);
                    }
                }
            }
        } else {
            const char *hint = "点击 Connect 连接后可发送消息";
            if (req->ws_state == HV_WS_CONNECTING) hint = "正在建立 WebSocket 连接…";
            else if (req->ws_state == HV_WS_CLOSING) hint = "正在断开连接…";
            else if (req->ws_state == HV_WS_CLOSED) hint = "连接已关闭，点击 Connect 重新连接";
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_input(ui, disid, req->ws_input, sizeof req->ws_input,
                          .placeholder = hint, .disabled = true, .width = CUI_GROW(1));
                cui_button(ui, "发送", .size = CUI_SIZE_SM, .icon = CUI_ICON_SEND, .disabled = true);
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Body 页签：选中消息详情                                                    */
/* ------------------------------------------------------------------------ */

void hv_draw_ws_body(cui_ctx *ui, http_page *p, hv_request *req, float mid_h) {
    (void)p; (void)mid_h;
    if (!ui || !req) return;

    if (!req->ws_opened_once) {
        if (req->ws_state == HV_WS_CONNECTING) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER,
                       .align = CUI_ALIGN_CENTER, .gap = 10) {
                cui_spinner(ui, 24);
                cui_text(ui, "正在与服务器握手（HTTP Upgrade）…", .size = 13,
                         .color = CUI_COLOR_TEXT_SECONDARY);
                if (req->spec.url[0])
                    cui_text(ui, req->spec.url, .size = 12, .color = CUI_COLOR_TEXT_MUTED);
            }
        } else if (req->resp_err[0]) {
            char desc[420];
            if (req->resp_status > 0) {
                const char *reason = cui_http_reason(req->resp_status);
                snprintf(desc, sizeof desc, "HTTP %d%s%s\n%s", req->resp_status,
                         reason && reason[0] ? " " : "", reason ? reason : "", req->resp_err);
            } else {
                snprintf(desc, sizeof desc, "%s", req->resp_err);
            }
            cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .pad_x = 12, .pad_y = 12) {
                cui_alert(ui, "WebSocket 连接失败", .description = desc,
                          .tone = CUI_TONE_DANGER, .icon = CUI_ICON_CIRCLE_ALERT);
            }
        } else {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER,
                       .align = CUI_ALIGN_CENTER, .gap = 8) {
                cui_icon(ui, CUI_ICON_LINK, 28, CUI_COLOR_TEXT_MUTED);
                cui_text(ui, req->spec.method == CUI_HTTP_WEBSOCKET ? "尚未建立 WebSocket 连接"
                                                                    : "当前不是 WebSocket 请求",
                         .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "点击 Connect 握手；连接后 Frame 页显示对话，点击消息可在此查看详情。",
                         .size = 12, .color = CUI_COLOR_TEXT_MUTED);
            }
        }
        return;
    }

    if (req->ws_sel < 0 || req->ws_sel >= req->ws_msg_count) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER,
                   .align = CUI_ALIGN_CENTER, .gap = 8) {
            cui_icon(ui, CUI_ICON_MESSAGE_SQUARE, 28, CUI_COLOR_TEXT_MUTED);
            cui_text(ui, "未选中消息", .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, "在 Frame 页签点击或双击任意一条消息，这里显示完整内容、方向、大小与时间。",
                     .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        }
        return;
    }

    hv_ws_msg *m = &req->ws_msgs[req->ws_sel];
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_badge(ui, m->outgoing ? "↑ 发送" : "↓ 接收",
                      .tone = m->outgoing ? CUI_TONE_INFO : CUI_TONE_SUCCESS,
                      .size = CUI_SIZE_SM, .dot = true);
            cui_badge(ui, m->binary ? "Binary" : "Text",
                      .tone = m->binary ? CUI_TONE_WARNING : CUI_TONE_NEUTRAL,
                      .size = CUI_SIZE_SM);
            if (!m->done) cui_badge(ui, "接收中", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            if (m->truncated) cui_badge(ui, "已截断", .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
            char sz[48];
            if (m->len < 1024) snprintf(sz, sizeof sz, "%zu 字节", m->len);
            else {
                char h[32];
                hv_fmt_bytes(m->len, h, sizeof h);
                snprintf(sz, sizeof sz, "%s（%zu 字节）", h, m->len);
            }
            cui_text(ui, sz, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, m->time, .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        }
        if (m->truncated) {
            cui_text(ui, "消息超过 256 KiB，仅保留前 256 KiB。", .size = 12,
                     .color = CUI_COLOR_WARNING);
        }
        if (!m->done) {
            cui_text(ui, "分片消息仍在接收中，以下为目前已收到的内容。", .size = 12,
                     .color = CUI_COLOR_WARNING);
        }
        cui_separator(ui);
        if (m->binary) {
            char hexid[96];
            snprintf(hexid, sizeof hexid, "http.r%llu.wsbody.hex.%d",
                     (unsigned long long)req->id, req->ws_sel);
            cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
                cui_hex_view(ui, hexid, (const uint8_t *)(m->data ? m->data : ""), m->len, NULL,
                             .width = CUI_FILL, .height = -1, .size = 12, .base = 0);
            }
        } else {
            char edid[96];
            const char *s = m->data ? m->data : "";
            const char *t = s;
            bool json = false;
            while (*t == ' ' || *t == '\t' || *t == '\r' || *t == '\n') t++;
            if (*t == '{' || *t == '[') json = true;
            snprintf(edid, sizeof edid, "http.r%llu.wsbody.ed.%d",
                     (unsigned long long)req->id, req->ws_sel);
            cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true) {
                cui_code_editor(ui, edid, m->data ? m->data : (char *)"", m->cap ? m->cap : 1,
                                .lang = json ? "json" : "text", .height = -1, .size = 12,
                                .read_only = true, .no_line_numbers = true);
            }
        }
    }
}
