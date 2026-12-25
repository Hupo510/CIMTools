/* ============================================================================
 *  curl/ext/httpx_ws.c —— 持久 WebSocket 会话（libcurl ws + libuv 事件循环）
 * ----------------------------------------------------------------------------
 *  与 httpx_request 的一次性请求不同，WebSocket 连接是长生命周期：
 *
 *    前台线程                      后台线程（同 httpx_client 的 uv 循环）
 *    httpx_ws_open()  ──作业──►   curl_easy_setopt(CONNECT_ONLY=2) + multi
 *                                  握手完成 → CURLMSG_DONE → 保留 easy 在 multi
 *                                  建 uv_poll(活动 socket) 驱动收发
 *    send/close       ──作业──►   curl_ws_send / Close 帧
 *    pump() 事件回调  ◄──事件──    curl_ws_recv 解帧 → TEXT/BINARY/CLOSED
 *
 *  关键点：
 *   - 握手完成时绝不能让 httpx_multi.c 按普通请求把 easy 从 multi 摘掉，
 *     否则 connect-only 连接会被关闭；这里在 CURLMSG_DONE 分支单独接管。
 *   - libcurl 的 WS 默认模式会处理掩码、自动回 Pong、解码分片；curl_ws_recv
 *     返回 CURLE_AGAIN 表示暂无数据，curl_ws_send 返回 CURLE_AGAIN 时保留
 *     同一段未发送数据等待可写。
 *   - 所有会话对象保留到 httpx_client_free() 才释放，避免前台还拿着已关闭的
 *     ws 指针调用 send/close 造成悬垂。
 * ==========================================================================*/
#include "httpx_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *ws_dupstr(const char *s) {
    size_t n;
    char *p;
    if (!s) return NULL;
    n = strlen(s);
    p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

static int ws_curl_to_status(int rc) {
    switch (rc) {
    case CURLE_OK: return HTTPX_OK;
    case CURLE_UNSUPPORTED_PROTOCOL:
    case CURLE_URL_MALFORMAT: return HTTPX_ERR_URL;
    case CURLE_OPERATION_TIMEDOUT: return HTTPX_ERR_TIMEOUT;
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_RESOLVE_PROXY:
    case CURLE_COULDNT_CONNECT:
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_CERTPROBLEM:
    case CURLE_SSL_CIPHER:
    case CURLE_USE_SSL_FAILED: return HTTPX_ERR_CONNECT;
    default: return HTTPX_ERR_CURL;
    }
}

static void ws_handle_closed(uv_handle_t *h) { (void)h; }

static void ws_out_clear(httpx_ws *w) {
    httpx_ws_out *o;
    if (!w) return;
    o = w->out_head;
    while (o) {
        httpx_ws_out *n = o->next;
        free(o->buf);
        free(o);
        o = n;
    }
    w->out_head = w->out_tail = NULL;
}

static void ws_unlink_active(httpx_client *c, httpx_ws *w) {
    httpx_ws **pp;
    if (!c || !w || !w->in_active) return;
    pp = &c->ws_active;
    while (*pp) {
        if (*pp == w) { *pp = w->active_next; break; }
        pp = &(*pp)->active_next;
    }
    w->active_next = NULL;
    w->in_active = 0;
}

static void ws_push_closed(httpx_client *c, httpx_ws *w, int status, const char *err,
                           int close_code, const char *reason) {
    httpx_ws_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = HTTPX_WS_EV_CLOSED;
    ev.status = status;
    ev.http_status = w ? (long)w->handshake_status : 0;
    ev.close_code = close_code;
    if (reason) snprintf(ev.close_reason, sizeof ev.close_reason, "%s", reason);
    if (err) snprintf(ev.err, sizeof ev.err, "%s", err);
    httpx_ws_push_event(c, w, &ev, NULL, 0);
}

/* 结束后台会话并通知前台（CLOSED 事件里带最终状态）。可安全重复调用。 */
static void ws_finalize(httpx_client *c, httpx_ws *w, int status, const char *err,
                        int close_code, const char *reason) {
    if (!w || w->state == HTTPX_WS_STATE_CLOSED) return;
    w->state = HTTPX_WS_STATE_CLOSED;

    ws_unlink_active(c, w);
    ws_out_clear(w);

    if (w->easy) {
        if (c && c->multi) curl_multi_remove_handle(c->multi, w->easy);
        curl_easy_cleanup(w->easy);
        w->easy = NULL;
    }
    if (w->slist) {
        curl_slist_free_all(w->slist);
        w->slist = NULL;
    }
    if (w->poll_init && !w->poll_closing) {
        uv_poll_stop(&w->poll);
        w->poll_closing = 1;
        w->poll_events = 0;
        uv_close((uv_handle_t *)&w->poll, ws_handle_closed);
    }
    if (w->timer_init && !w->timer_closing) {
        uv_timer_stop(&w->timer);
        w->timer_closing = 1;
        uv_close((uv_handle_t *)&w->timer, ws_handle_closed);
    }
    hbuf_free(&w->head_buf);

    if (c) ws_push_closed(c, w, status, err, close_code, reason);
}

/* ------------------------------------------------------------------------ */
/* 收发驱动（后台线程）                                                      */
/* ------------------------------------------------------------------------ */

static void ws_on_poll(uv_poll_t *h, int status, int events);

static void ws_poll_arm(httpx_ws *w) {
    int ev;
    if (!w || !w->poll_init || w->poll_closing || w->state == HTTPX_WS_STATE_CLOSED) return;
    ev = UV_READABLE;
    if (w->out_head) ev |= UV_WRITABLE;
    if (w->poll_events == ev) return;
    if (uv_poll_start(&w->poll, ev, ws_on_poll) != 0) return;
    w->poll_events = ev;
}

static void ws_try_send(httpx_client *c, httpx_ws *w);

static void ws_on_close_timer(uv_timer_t *t) {
    httpx_ws *w = (httpx_ws *)t->data;
    httpx_client *c;
    if (!w) return;
    c = w->client;
    ws_finalize(c, w, HTTPX_OK, "", w->close_code, w->close_reason);
}

static void ws_try_recv(httpx_client *c, httpx_ws *w) {
    char buf[16384];
    if (!w || !w->easy) return;
    for (;;) {
        size_t n = 0;
        const struct curl_ws_frame *meta = NULL;
        CURLcode rc;
        unsigned int fl;
        if (w->state != HTTPX_WS_STATE_OPEN && w->state != HTTPX_WS_STATE_CLOSING) return;
        rc = curl_ws_recv(w->easy, buf, sizeof buf, &n, &meta);
        if (rc == CURLE_AGAIN) return;
        if (rc != CURLE_OK) {
            if (rc == CURLE_GOT_NOTHING) {
                ws_finalize(c, w, HTTPX_OK, "", 0, "");
            } else {
                const char *msg = w->curl_err[0] ? w->curl_err : curl_easy_strerror(rc);
                ws_finalize(c, w, ws_curl_to_status((int)rc), msg, 0, "");
            }
            return;
        }
        if (!meta && n == 0) return;
        fl = meta ? (unsigned int)meta->flags : 0;
        if (fl & CURLWS_CLOSE) {
            int code = 0;
            char reason[128] = {0};
            if (n >= 2) {
                code = ((unsigned char)buf[0] << 8) | (unsigned char)buf[1];
                if (n > 2) {
                    size_t rn = n - 2;
                    if (rn >= sizeof reason) rn = sizeof reason - 1;
                    memcpy(reason, buf + 2, rn);
                    reason[rn] = 0;
                }
            }
            /* 对端发起关闭：回一个 Close 帧后收尾；拿不到可写就交给定时器 */
            if (w->state == HTTPX_WS_STATE_OPEN) {
                httpx_ws_out *o;
                size_t len = n;
                ws_out_clear(w);
                w->close_code = code;
                snprintf(w->close_reason, sizeof w->close_reason, "%s", reason);
                w->state = HTTPX_WS_STATE_CLOSING;
                o = (httpx_ws_out *)calloc(1, sizeof *o);
                if (o) {
                    o->buf = (char *)malloc((len ? len : 2) + 1);
                    if (o->buf) {
                        if (len) memcpy(o->buf, buf, len);
                        else {
                            o->buf[0] = 3;         /* Close 1000 = 0x03E8 */
                            o->buf[1] = (char)-24; /* 0xE8 */
                            len = 2;
                        }
                        o->len = len;
                        o->flags = CURLWS_CLOSE;
                        w->out_head = w->out_tail = o;
                    } else {
                        free(o);
                    }
                }
                if (w->timer_init && !w->timer_closing)
                    uv_timer_start(&w->timer, ws_on_close_timer, HTTPX_WS_CLOSE_WAIT_MS, 0);
                ws_poll_arm(w);
                ws_try_send(c, w);
            } else {
                ws_finalize(c, w, HTTPX_OK, "", code, reason);
            }
            return;
        }
        if (fl & (CURLWS_TEXT | CURLWS_BINARY)) {
            httpx_ws_event ev;
            int more = (fl & CURLWS_CONT) ? 1 : 0;
            int done = (!more && (!meta || meta->bytesleft <= 0)) ? 1 : 0;
            memset(&ev, 0, sizeof ev);
            ev.type = (fl & CURLWS_BINARY) ? HTTPX_WS_EV_BINARY : HTTPX_WS_EV_TEXT;
            ev.status = HTTPX_OK;
            ev.http_status = (long)w->handshake_status;
            ev.message_start = w->rx_open ? 0 : 1;
            ev.message_done = done;
            ev.more_fragments = more;
            httpx_ws_push_event(c, w, &ev, buf, n);
            w->rx_open = done ? 0 : 1;
            continue;
        }
        /* PING 在默认模式下由 libcurl 自动回 PONG；PONG 等控制帧不进入聊天列表 */
        if (n == 0 && meta && meta->flags == 0) return;
    }
}

static void ws_on_poll(uv_poll_t *h, int status, int events) {
    httpx_ws *w = (httpx_ws *)h->data;
    httpx_client *c;
    if (!w || !w->client) return;
    c = w->client;
    if (w->state != HTTPX_WS_STATE_OPEN && w->state != HTTPX_WS_STATE_CLOSING) return;

    if (status < 0) {
        ws_finalize(c, w, HTTPX_ERR_CONNECT, "连接异常断开", 0, "");
        return;
    }
    if (events & UV_READABLE) {
        ws_try_recv(c, w);
        if (w->state == HTTPX_WS_STATE_CLOSED) return;
    }
    if (events & UV_WRITABLE) {
        ws_try_send(c, w);
        if (w->state == HTTPX_WS_STATE_CLOSED) return;
    }
    if (events & UV_DISCONNECT) {
        if (w->state == HTTPX_WS_STATE_CLOSING)
            ws_finalize(c, w, HTTPX_OK, "", w->close_code, w->close_reason);
        else
            ws_finalize(c, w, HTTPX_ERR_CONNECT, "连接已断开", 0, "");
        return;
    }
    ws_poll_arm(w);
}

/* 发送队列：按 curl_ws_send 约定，部分成功推进 off，CURLE_AGAIN 保留剩余等待可写 */
static void ws_try_send(httpx_client *c, httpx_ws *w) {
    if (!w || !w->easy) return;
    while (w->out_head && (w->state == HTTPX_WS_STATE_OPEN || w->state == HTTPX_WS_STATE_CLOSING)) {
        httpx_ws_out *o = w->out_head;
        size_t rem = o->len - o->off;
        size_t sent = 0;
        CURLcode rc;
        rc = curl_ws_send(w->easy, o->buf + o->off, rem, &sent, 0, o->flags);
        if (sent > rem) sent = rem;
        o->off += sent;
        if (rc == CURLE_AGAIN) {
            ws_poll_arm(w);
            return;
        }
        if (rc != CURLE_OK) {
            const char *msg = w->curl_err[0] ? w->curl_err : curl_easy_strerror(rc);
            ws_finalize(c, w, ws_curl_to_status((int)rc), msg, w->close_code, w->close_reason);
            return;
        }
        if (o->len == 0 || o->off >= o->len) {
            int is_close = (o->flags & CURLWS_CLOSE) != 0;
            w->out_head = o->next;
            if (!w->out_head) w->out_tail = NULL;
            free(o->buf);
            free(o);
            if (is_close && w->state == HTTPX_WS_STATE_CLOSING) {
                ws_finalize(c, w, HTTPX_OK, "", w->close_code, w->close_reason);
                return;
            }
            continue;
        }
        /* 本次已消费部分；交给下一轮可写事件，避免在同一次回调里空转 */
        if (sent == 0) {
            ws_poll_arm(w);
            return;
        }
    }
    ws_poll_arm(w);
}

/* ------------------------------------------------------------------------ */
/* 握手                                                                      */
/* ------------------------------------------------------------------------ */

static size_t ws_on_header(char *ptr, size_t size, size_t nmemb, void *userp) {
    httpx_ws *w = (httpx_ws *)userp;
    size_t n = size * nmemb;
    if (!w) return 0;
    if (w->head_buf.len < 64u * 1024u) hbuf_add(&w->head_buf, ptr, n, 64u * 1024u);
    return n;
}

static size_t ws_on_write(char *ptr, size_t size, size_t nmemb, void *userp) {
    (void)ptr; (void)userp;
    return size * nmemb;          /* 握手阶段不应有响应体；有也丢弃 */
}

void httpx_ws_worker_open(httpx_client *c, httpx_ws *w) {
    CURL *e;
    struct curl_slist *sl = NULL;
    CURLcode rc;
    CURLMcode mc;
    int i;

    if (!w || w->state != HTTPX_WS_STATE_INIT) return;
    if (!c || !c->multi) {
        ws_finalize(c, w, HTTPX_ERR_INIT, "HTTP 客户端未初始化", 0, "");
        return;
    }
    e = curl_easy_init();
    if (!e) {
        ws_finalize(c, w, HTTPX_ERR_INIT, "curl_easy_init 失败", 0, "");
        return;
    }
    w->curl_err[0] = 0;
    for (i = 0; i < w->nheaders; i++) {
        struct curl_slist *next = curl_slist_append(sl, w->headers[i]);
        if (!next) {   /* 分配失败：原链表 sl 仍有效，别覆盖成 NULL 丢掉 */
            if (sl) curl_slist_free_all(sl);
            curl_easy_cleanup(e);
            ws_finalize(c, w, HTTPX_ERR_INIT, "请求头内存不足", 0, "");
            return;
        }
        sl = next;
    }
    w->slist = sl;

#define WS_SETOPT(opt, val) do { \
        rc = curl_easy_setopt(e, (opt), (val)); \
        if (rc != CURLE_OK) { \
            snprintf(w->curl_err, sizeof w->curl_err, "%s 设置失败：%s", #opt, curl_easy_strerror(rc)); \
            curl_slist_free_all(w->slist); w->slist = NULL; \
            curl_easy_cleanup(e); \
            ws_finalize(c, w, HTTPX_ERR_INIT, w->curl_err, 0, ""); \
            return; \
        } \
    } while (0)

    WS_SETOPT(CURLOPT_URL, w->url);
    WS_SETOPT(CURLOPT_CONNECT_ONLY, 2L);
    WS_SETOPT(CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
    WS_SETOPT(CURLOPT_NOSIGNAL, 1L);
    WS_SETOPT(CURLOPT_NOPROGRESS, 1L);
    WS_SETOPT(CURLOPT_TIMEOUT_MS, w->timeout_ms);
    WS_SETOPT(CURLOPT_CONNECTTIMEOUT_MS, w->connect_timeout_ms);
    WS_SETOPT(CURLOPT_FOLLOWLOCATION, 0L);
    WS_SETOPT(CURLOPT_TCP_KEEPALIVE, 1L);
    WS_SETOPT(CURLOPT_SSL_VERIFYPEER, w->verify ? 1L : 0L);
    WS_SETOPT(CURLOPT_SSL_VERIFYHOST, w->verify ? 2L : 0L);
    if (w->verify)
        WS_SETOPT(CURLOPT_SSL_OPTIONS, (long)(CURLSSLOPT_NATIVE_CA | CURLSSLOPT_REVOKE_BEST_EFFORT));
    WS_SETOPT(CURLOPT_USERAGENT, w->ua);
    if (w->slist) WS_SETOPT(CURLOPT_HTTPHEADER, w->slist);
    WS_SETOPT(CURLOPT_HEADERFUNCTION, ws_on_header);
    WS_SETOPT(CURLOPT_HEADERDATA, w);
    WS_SETOPT(CURLOPT_WRITEFUNCTION, ws_on_write);
    WS_SETOPT(CURLOPT_WRITEDATA, w);
    WS_SETOPT(CURLOPT_ERRORBUFFER, w->curl_err);
    WS_SETOPT(CURLOPT_PRIVATE, w);
#undef WS_SETOPT

    w->easy = e;
    w->state = HTTPX_WS_STATE_HANDSHAKE;
    mc = curl_multi_add_handle(c->multi, e);
    if (mc != CURLM_OK) {
        snprintf(w->curl_err, sizeof w->curl_err, "加入 multi 失败：%s", curl_multi_strerror(mc));
        curl_slist_free_all(w->slist); w->slist = NULL;
        curl_easy_cleanup(e); w->easy = NULL;
        ws_finalize(c, w, HTTPX_ERR_INIT, w->curl_err, 0, "");
        return;
    }
    w->active_next = c->ws_active;
    c->ws_active = w;
    w->in_active = 1;
    httpx_multi_kick(c);
}

void httpx_ws_handshake_done(httpx_client *c, httpx_ws *w, int curl_rc) {
    long code = 0;
    curl_socket_t sock = CURL_SOCKET_BAD;
    httpx_ws_event ev;

    if (!w || w->state != HTTPX_WS_STATE_HANDSHAKE) return;
    curl_easy_getinfo(w->easy, CURLINFO_RESPONSE_CODE, &code);
    w->handshake_status = (int)code;

    if (curl_rc != CURLE_OK) {
        const char *msg = w->curl_err[0] ? w->curl_err : curl_easy_strerror((CURLcode)curl_rc);
        ws_finalize(c, w, ws_curl_to_status(curl_rc), msg, 0, "");
        return;
    }
    if (code != 101) {
        char msg[160];
        snprintf(msg, sizeof msg, "WebSocket 握手失败：HTTP %ld", code);
        ws_finalize(c, w, HTTPX_ERR_CURL, msg, 0, "");
        return;
    }

    /* 握手完成：保留 easy 在 multi 上（connect-only 靠它维持连接），禁用握手超时 */
    curl_easy_setopt(w->easy, CURLOPT_TIMEOUT_MS, 0L);
    w->opened_ms = GetTickCount64();
    curl_easy_getinfo(w->easy, CURLINFO_ACTIVESOCKET, &sock);
    if (sock == CURL_SOCKET_BAD) {
        ws_finalize(c, w, HTTPX_ERR_CONNECT, "无法取得 WebSocket 连接 socket", 0, "");
        return;
    }
    w->sock = sock;
    if (uv_poll_init_socket(&c->loop, &w->poll, sock) != 0) {
        ws_finalize(c, w, HTTPX_ERR_INIT, "uv_poll_init_socket 失败", 0, "");
        return;
    }
    w->poll.data = w;
    w->poll_init = 1;
    if (uv_timer_init(&c->loop, &w->timer) != 0) {
        ws_finalize(c, w, HTTPX_ERR_INIT, "uv_timer_init 失败", 0, "");
        return;
    }
    w->timer.data = w;
    w->timer_init = 1;
    w->state = HTTPX_WS_STATE_OPEN;
    ws_poll_arm(w);

    memset(&ev, 0, sizeof ev);
    ev.type = HTTPX_WS_EV_OPEN;
    ev.status = HTTPX_OK;
    ev.http_status = code;
    httpx_ws_push_event(c, w, &ev, w->head_buf.p ? w->head_buf.p : "", w->head_buf.len);

    /* 101 可能和首帧数据一起到达，libcurl 已缓存在 recv 缓冲里，立刻尝试读一次 */
    ws_try_recv(c, w);
}

/* ------------------------------------------------------------------------ */
/* 后台收发/关闭作业                                                         */
/* ------------------------------------------------------------------------ */

static void ws_out_push(httpx_ws *w, void *buf, size_t len, unsigned int flags) {
    httpx_ws_out *o = (httpx_ws_out *)calloc(1, sizeof *o);
    if (!o) { free(buf); return; }
    o->buf = (char *)buf;
    o->len = len;
    o->off = 0;
    o->flags = flags;
    if (w->out_tail) w->out_tail->next = o; else w->out_head = o;
    w->out_tail = o;
}

void httpx_ws_worker_send(httpx_client *c, httpx_ws *w, void *data, size_t len, int flags) {
    if (!w || !data || w->state != HTTPX_WS_STATE_OPEN) {
        free(data);
        return;
    }
    ws_out_push(w, data, len, (unsigned int)flags);
    ws_poll_arm(w);
    ws_try_send(c, w);
}

void httpx_ws_worker_close(httpx_client *c, httpx_ws *w, void *data, size_t len) {
    if (!w || w->state == HTTPX_WS_STATE_CLOSED) {
        free(data);
        return;
    }
    if (w->state == HTTPX_WS_STATE_INIT || w->state == HTTPX_WS_STATE_HANDSHAKE) {
        free(data);
        ws_finalize(c, w, HTTPX_ERR_ABORTED, "连接已取消", 0, "");
        return;
    }
    if (w->state == HTTPX_WS_STATE_CLOSING) {
        free(data);
        return;
    }
    /* OPEN：丢弃未发出的业务消息，只发 Close 帧，最多等 CLOSE_WAIT 宽限 */
    ws_out_clear(w);
    if (data && len >= 2) {
        w->close_code = ((int)((unsigned char *)data)[0] << 8) | (int)((unsigned char *)data)[1];
        if (len > 2) {
            size_t rn = len - 2;
            if (rn >= sizeof w->close_reason) rn = sizeof w->close_reason - 1;
            memcpy(w->close_reason, (unsigned char *)data + 2, rn);
            w->close_reason[rn] = 0;
        } else {
            w->close_reason[0] = 0;
        }
    } else {
        w->close_code = 1000;
        w->close_reason[0] = 0;
        free(data);
        data = (char *)malloc(2);
        if (data) {
            ((char *)data)[0] = 3;         /* Close 1000 = 0x03E8 */
            ((char *)data)[1] = (char)-24; /* 0xE8 */
            len = 2;
        }
    }
    if (data) {
        ws_out_push(w, data, len, CURLWS_CLOSE);
    } else {
        ws_finalize(c, w, HTTPX_ERR_WRITE, "内存不足，无法发送关闭帧", w->close_code, w->close_reason);
        return;
    }
    w->state = HTTPX_WS_STATE_CLOSING;
    if (w->timer_init && !w->timer_closing)
        uv_timer_start(&w->timer, ws_on_close_timer, HTTPX_WS_CLOSE_WAIT_MS, 0);
    ws_poll_arm(w);
    ws_try_send(c, w);
}

/* ------------------------------------------------------------------------ */
/* 停机清理                                                                  */
/* ------------------------------------------------------------------------ */

void httpx_ws_teardown(httpx_client *c) {
    if (!c) return;
    while (c->ws_active) {
        httpx_ws *w = c->ws_active;
        c->ws_active = w->active_next;
        w->active_next = NULL;
        w->in_active = 0;
        w->state = HTTPX_WS_STATE_CLOSED;
        ws_out_clear(w);
        if (w->easy) {
            if (c->multi) curl_multi_remove_handle(c->multi, w->easy);
            curl_easy_cleanup(w->easy);
            w->easy = NULL;
        }
        if (w->slist) { curl_slist_free_all(w->slist); w->slist = NULL; }
        if (w->poll_init && !w->poll_closing) {
            uv_poll_stop(&w->poll);
            w->poll_closing = 1;
            uv_close((uv_handle_t *)&w->poll, ws_handle_closed);
        }
        if (w->timer_init && !w->timer_closing) {
            uv_timer_stop(&w->timer);
            w->timer_closing = 1;
            uv_close((uv_handle_t *)&w->timer, ws_handle_closed);
        }
        hbuf_free(&w->head_buf);
    }
}

void httpx_ws_free_job_data(httpx_job *j) {
    if (j && j->data) {
        free(j->data);
        j->data = NULL;
    }
}

void httpx_ws_free_all(httpx_client *c) {
    httpx_ws *w;
    if (!c) return;
    w = c->ws_all;
    while (w) {
        httpx_ws *n = w->all_next;
        ws_out_clear(w);
        free(w->url);
        free(w->ua);
        if (w->headers) {
            int i;
            for (i = 0; i < w->nheaders; i++) free(w->headers[i]);
            free(w->headers);
        }
        hbuf_free(&w->head_buf);
        free(w);
        w = n;
    }
    c->ws_all = NULL;
}

/* ------------------------------------------------------------------------ */
/* 前台 API                                                                  */
/* ------------------------------------------------------------------------ */

void httpx_ws_opts_default(httpx_ws_opts *o) {
    if (!o) return;
    memset(o, 0, sizeof *o);
    o->verify = 1;
    o->timeout_ms = HTTPX_WS_TIMEOUT_MS;
    o->connect_timeout_ms = HTTPX_WS_CONNECT_MS;
}

static httpx_ws *ws_alloc(httpx_client *c, const httpx_ws_opts *o,
                          httpx_ws_event_fn cb, void *user) {
    httpx_ws *w;
    int i;
    if (!c || !o || !o->url || !o->url[0] || !cb) return NULL;
    w = (httpx_ws *)calloc(1, sizeof *w);
    if (!w) return NULL;
    w->kind = HTTPX_OBJ_WS;
    w->client = c;
    w->cb = cb;
    w->user = user;
    w->url = ws_dupstr(o->url);
    w->ua = ws_dupstr(o->user_agent ? o->user_agent : HTTPX_UA_DEF);
    w->verify = o->verify;
    w->timeout_ms = o->timeout_ms > 0 ? o->timeout_ms : HTTPX_WS_TIMEOUT_MS;
    w->connect_timeout_ms = o->connect_timeout_ms > 0 ? o->connect_timeout_ms : HTTPX_WS_CONNECT_MS;
    w->state = HTTPX_WS_STATE_INIT;
    if (!w->url || !w->ua) goto fail;
    if (o->headers && o->nheaders > 0) {
        w->headers = (char **)calloc((size_t)o->nheaders, sizeof(char *));
        if (!w->headers) goto fail;
        for (i = 0; i < o->nheaders; i++) {
            w->headers[i] = ws_dupstr(o->headers[i]);
            if (!w->headers[i]) goto fail;
            w->nheaders++;
        }
    }
    return w;
fail:
    if (w->headers) {
        for (i = 0; i < w->nheaders; i++) free(w->headers[i]);
        free(w->headers);
    }
    free(w->url);
    free(w->ua);
    free(w);
    return NULL;
}

httpx_ws *httpx_ws_open(httpx_client *c, const httpx_ws_opts *o,
                        httpx_ws_event_fn cb, void *user) {
    httpx_ws *w = ws_alloc(c, o, cb, user);
    if (!w) return NULL;
    w->all_next = c->ws_all;
    c->ws_all = w;
    if (!httpx_submit_ws(c, HTTPX_JOB_WS_OPEN, w, NULL, 0, 0)) {
        /* 从 all 链表摘掉并释放 */
        httpx_ws **pp = &c->ws_all;
        while (*pp) {
            if (*pp == w) { *pp = w->all_next; break; }
            pp = &(*pp)->all_next;
        }
        free(w->url);
        free(w->ua);
        if (w->headers) {
            int i;
            for (i = 0; i < w->nheaders; i++) free(w->headers[i]);
            free(w->headers);
        }
        free(w);
        return NULL;
    }
    return w;
}

static int ws_queue_send(httpx_ws *ws, const void *data, size_t len, unsigned int flags) {
    char *copy;
    if (!ws || !ws->client || (!data && len > 0)) return 0;
    copy = (char *)malloc(len ? len : 1);
    if (!copy) return 0;
    if (len) memcpy(copy, data, len);
    if (!httpx_submit_ws(ws->client, HTTPX_JOB_WS_SEND, ws, copy, len, (int)flags)) {
        free(copy);
        return 0;
    }
    return 1;
}

int httpx_ws_send_text(httpx_ws *ws, const char *data, size_t len) {
    if (!data && len > 0) return 0;
    return ws_queue_send(ws, data, len, CURLWS_TEXT);
}

int httpx_ws_send_binary(httpx_ws *ws, const void *data, size_t len) {
    if (!data && len > 0) return 0;
    return ws_queue_send(ws, data, len, CURLWS_BINARY);
}

int httpx_ws_send_ping(httpx_ws *ws, const void *data, size_t len) {
    if (len > 125) return 0;                 /* RFC 6455 控制帧负载上限 */
    if (!data && len > 0) return 0;
    return ws_queue_send(ws, data, len, CURLWS_PING);
}

void httpx_ws_close(httpx_ws *ws, int code, const char *reason) {
    char *payload;
    size_t rn = 0, total;
    if (!ws || !ws->client) return;
    if (code <= 0) code = 1000;
    if (reason) {
        rn = strlen(reason);
        if (rn > 123) rn = 123;              /* 控制帧 <= 125 字节：2 字节码 + 原因 */
    }
    total = 2 + rn;
    payload = (char *)malloc(total);
    if (!payload) return;
    payload[0] = (char)((code >> 8) & 0xFF);
    payload[1] = (char)(code & 0xFF);
    if (rn) memcpy(payload + 2, reason, rn);
    if (!httpx_submit_ws(ws->client, HTTPX_JOB_WS_CLOSE, ws, payload, total, 0)) {
        free(payload);
    }
}
