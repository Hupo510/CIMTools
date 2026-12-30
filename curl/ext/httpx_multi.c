/* ============================================================================
 *  curl/ext/httpx_multi.c —— curl multi 的 socket / timer 回调与 uv_poll 生命周期
 * ----------------------------------------------------------------------------
 *  这里是整个组件的心脏：libcurl 说"盯着这个 socket、等这么久"，我们翻译成
 *  uv_poll_start / uv_timer_start；uv 说"socket 可读了"，我们翻译成
 *  curl_multi_socket_action()。
 *
 *  全程只用 curl_multi_socket_action，**没有 curl_multi_perform**，也没有
 *  任何 sleep 轮询 —— 空闲时线程阻塞在 IOCP 里，不烧 CPU。
 *
 *  uv_poll 的生命周期（最容易被写错的地方）
 *  ---------------------------------------
 *  * uv_poll_init_socket 在 Windows 上会**复制**一份 SOCKET 句柄，所以关掉
 *    我们的 uv_poll 不会把 curl 的 socket 关掉，反之亦然。
 *  * 因此"关 poll"必须走 uv_close，而 uv_close 是异步的：close 回调真正跑
 *    起来之前 p 这块内存还有效。为了避免 curl 在同一轮里对同一个 fd 又来
 *    一次 socket 回调时踩到正在关闭的包装，p 上带 closed 标记；新的一次
 *    回调会另开一个包装（旧的那个在 close 回调里 free）。
 *  * 唯一的 free 点在 httpx_poll_close_cb。绕开它必然内存泄漏或重复释放。
 * ==========================================================================*/
#include "httpx_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void multi_action(httpx_client *c, curl_socket_t s, int ev);
static void finish_req(httpx_client *c, httpx_req *r);

/* ----------------------------------------------------------------------------
 * uv_poll 包装的释放
 * --------------------------------------------------------------------------*/
void httpx_poll_close_cb(uv_handle_t *h) {
    httpx_poll *p = (httpx_poll *)h->data;
    if (p) free(p);
}

/* 停掉并关掉一个 poll。可重复调用（closed 标记挡住第二次）。 */
static void poll_release(httpx_client *c, httpx_poll *p) {
    if (!p || p->closed) return;
    p->closed = 1;
    uv_poll_stop(&p->handle);
    uv_close((uv_handle_t *)&p->handle, httpx_poll_close_cb);
    if (c && c->multi) curl_multi_assign(c->multi, p->sock, NULL);
}

/* ----------------------------------------------------------------------------
 * CURLMOPT_SOCKETFUNCTION
 * --------------------------------------------------------------------------*/
static void on_poll(uv_poll_t *h, int status, int events);

static int on_socket(CURL *easy, curl_socket_t s, int what, void *userp, void *socketp) {
    httpx_client *c = (httpx_client *)userp;
    httpx_poll *p = (httpx_poll *)socketp;
    unsigned int ev = 0;
    (void)easy;

    if (what == CURL_POLL_REMOVE) {
        poll_release(c, p);
        return 0;
    }

    if (!p) {
        p = (httpx_poll *)calloc(1, sizeof *p);
        if (!p) {
            httpx_log(c, "httpx: uv_poll 包装分配失败（socket %lld）", (long long)s);
            return -1;
        }
        p->client = c;
        p->sock = s;
        if (uv_poll_init_socket(&c->loop, &p->handle, s) != 0) {
            httpx_log(c, "httpx: uv_poll_init_socket 失败（socket %lld）", (long long)s);
            free(p);
            return -1;
        }
        p->handle.data = p;
        /* 挂到 socket 上：下次回调 socketp 直接是它，O(1)，不用查表 */
        if (curl_multi_assign(c->multi, s, p) != CURLM_OK) {
            httpx_log(c, "httpx: curl_multi_assign 失败（socket %lld）", (long long)s);
            p->closed = 1;
            uv_close((uv_handle_t *)&p->handle, httpx_poll_close_cb);
            return -1;
        }
    }

    if (what == CURL_POLL_IN)  ev |= UV_READABLE;
    if (what == CURL_POLL_OUT) ev |= UV_WRITABLE;
    if (what == CURL_POLL_INOUT) ev |= UV_READABLE | UV_WRITABLE;

    if (ev == 0) {
        /* curl 说"这一会儿别管这个 socket"（例如等 TLS 握手的中场）：停掉但
         * 不关，连接还活着，下一轮还会被重新拉起。 */
        if (p->events) uv_poll_stop(&p->handle);
        p->events = 0;
        return 0;
    }
    if (p->events == ev) return 0;          /* 事件没变，别反复 start */
    if (uv_poll_start(&p->handle, ev, on_poll) != 0) {
        httpx_log(c, "httpx: uv_poll_start 失败（socket %lld）", (long long)s);
        p->events = 0;
        return -1;
    }
    p->events = ev;
    return 0;
}

/* ----------------------------------------------------------------------------
 * uv_poll 可读可写 → curl_multi_socket_action
 * --------------------------------------------------------------------------*/
static void on_poll(uv_poll_t *h, int status, int events) {
    httpx_poll *p = (httpx_poll *)h->data;
    httpx_client *c;
    int flags = 0;

    if (!p || !(c = p->client)) return;

    if (status < 0) flags |= CURL_CSELECT_ERR;
    /* Windows 上对端优雅关闭会以 UV_DISCONNECT 送到，此时 events 里可能既
     * 没有可读也没有可写。不转成 ERR 的话 curl 会拿到"什么都没发生"，
     * 于是一直等下去直到超时。 */
    if (events & UV_DISCONNECT) flags |= CURL_CSELECT_ERR;
    if (events & UV_READABLE) flags |= CURL_CSELECT_IN;
    if (events & UV_WRITABLE) flags |= CURL_CSELECT_OUT;

    multi_action(c, p->sock, flags);
}

/* ----------------------------------------------------------------------------
 * CURLMOPT_TIMERFUNCTION + uv_timer
 * --------------------------------------------------------------------------*/
static void on_timeout(uv_timer_t *t) {
    httpx_client *c = (httpx_client *)t->data;
    if (c) multi_action(c, CURL_SOCKET_TIMEOUT, 0);
}

static int on_timer(CURLM *multi, long timeout_ms, void *userp) {
    httpx_client *c = (httpx_client *)userp;
    (void)multi;
    if (!c) return 0;

    if (timeout_ms < 0) {
        /* -1 = 没有定时任务。别把 uv_timer_stop 当成"立刻超时"用。 */
        uv_timer_stop(&c->timer);
        return 0;
    }
    /* timeout_ms == 0 表示"尽快再叫我一次"，uv 的 0 超时正是下一个循环迭代，
     * 不是忙等：只有 curl 真的有活儿时才要 0。 */
    uv_timer_start(&c->timer, on_timeout, (uint64_t)timeout_ms, 0);
    return 0;
}

/* ----------------------------------------------------------------------------
 * 驱动 + 收割
 * --------------------------------------------------------------------------*/
static void finish_req(httpx_client *c, httpx_req *r) {
    if (!r || r->finished) return;
    r->finished = 1;
    httpx_push_done(c, r);
}

static void check_done(httpx_client *c) {
    CURLMsg *msg;
    int left = 0;

    while ((msg = curl_multi_info_read(c->multi, &left)) != NULL) {
        httpx_req *r = NULL;
        void *priv = NULL;
        int kind = 0;
        if (msg->msg != CURLMSG_DONE) continue;

        /* 通过 CURLOPT_PRIVATE 找回请求或 WS 会话（两者首字段都是 kind） */
        curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &priv);
        if (priv) memcpy(&kind, priv, sizeof kind);
        if (kind == HTTPX_OBJ_WS) {
            httpx_ws *w = (httpx_ws *)priv;
            httpx_ws_handshake_done(c, w, (int)msg->data.result);
            continue;
        }
        if (!priv) {                  /* 不该发生，兜一下底 */
            curl_multi_remove_handle(c->multi, msg->easy_handle);
            curl_easy_cleanup(msg->easy_handle);
            continue;
        }
        r = (httpx_req *)priv;
        r->curl_rc = (int)msg->data.result;
        curl_easy_getinfo(msg->easy_handle, CURLINFO_RESPONSE_CODE, &r->http_status);
        {
            curl_off_t ct = 0;
            if (curl_easy_getinfo(msg->easy_handle, CURLINFO_CONNECT_TIME_T, &ct) == CURLE_OK && ct > 0)
                r->connect_ms = (double)ct / 1000.0;
        }

        /* 摘句柄 + 清 easy + 关 poll（会走 on_socket 的 POLL_REMOVE 分支） */
        httpx_multi_remove(c, r);
        finish_req(c, r);
    }
}

void httpx_multi_kick(httpx_client *c) {
    if (c && c->multi) multi_action(c, CURL_SOCKET_TIMEOUT, 0);
}

static void multi_action(httpx_client *c, curl_socket_t s, int ev) {
    int running = 0;
    CURLMcode mc;

    if (!c || !c->multi) return;
    mc = curl_multi_socket_action(c->multi, s, ev, &running);
    if (mc != CURLM_OK) {
        /* 这里不能抛错（在 uv 回调里），记一条日志；具体哪个请求失败由
         * curl 自己的 CURLMSG_DONE 报出来。 */
        httpx_log(c, "httpx: curl_multi_socket_action: %s", curl_multi_strerror(mc));
    }
    c->running = running;
    check_done(c);
}

/* ----------------------------------------------------------------------------
 * 建立 / 拆除
 * --------------------------------------------------------------------------*/
void httpx_multi_setup(httpx_client *c) {
    CURLM *m = curl_multi_init();
    if (!m) {
        httpx_log(c, "httpx: curl_multi_init 失败");
        return;
    }
    curl_multi_setopt(m, CURLMOPT_SOCKETFUNCTION, on_socket);
    curl_multi_setopt(m, CURLMOPT_SOCKETDATA, c);
    curl_multi_setopt(m, CURLMOPT_TIMERFUNCTION, on_timer);
    curl_multi_setopt(m, CURLMOPT_TIMERDATA, c);
    curl_multi_setopt(m, CURLMOPT_MAX_TOTAL_CONNECTIONS, HTTPX_MAX_CONNECTIONS);
    curl_multi_setopt(m, CURLMOPT_MAX_HOST_CONNECTIONS, HTTPX_MAX_CONNECTIONS);
    curl_multi_setopt(m, CURLMOPT_PIPELINING, (long)CURLPIPE_NOTHING);
    c->multi = m;
}

void httpx_multi_add(httpx_client *c, httpx_req *r) {
    CURLMcode mc;

    if (!c->multi || r->finished) return;

    if (!httpx_req_build(c, r)) {         /* 建 easy + 装 setopt + 回调 */
        finish_req(c, r);
        return;
    }

    mc = curl_multi_add_handle(c->multi, r->easy);
    if (mc != CURLM_OK) {
        r->curl_rc = (int)CURLE_FAILED_INIT;
        snprintf(r->curl_err, sizeof r->curl_err, "curl_multi_add_handle 失败：%s",
                 curl_multi_strerror(mc));
        curl_easy_cleanup(r->easy);
        r->easy = NULL;
        finish_req(c, r);
        return;
    }

    r->prev = NULL;
    r->next = c->active;
    if (c->active) c->active->prev = r;
    c->active = r;

    /* 光 add_handle 不会开始传输；用 TIMEOUT 踢一脚让它立刻进入"挑 socket" */
    multi_action(c, CURL_SOCKET_TIMEOUT, 0);
}

void httpx_multi_remove(httpx_client *c, httpx_req *r) {
    if (!r || !r->easy) return;

    /* remove_handle 会让 curl 对每个还挂着的 socket 回调 CURL_POLL_REMOVE，
     * 我们的 on_socket 在那里把 uv_poll 关掉。 */
    if (c->multi) curl_multi_remove_handle(c->multi, r->easy);
    curl_easy_cleanup(r->easy);
    r->easy = NULL;

    if (r->prev) r->prev->next = r->next;
    else if (c->active == r) c->active = r->next;
    if (r->next) r->next->prev = r->prev;
    r->prev = r->next = NULL;
}

void httpx_multi_teardown(httpx_client *c) {
    if (!c->multi) return;

    /* 还在途的请求：摘掉、清 easy、各发一条"已中止"。这些完成记录最终会在
     * httpx_client_free 里被丢弃（那时客户端正在拆，回调进来很危险）。 */
    while (c->active) {
        httpx_req *r = c->active;
        c->active = r->next;
        r->prev = r->next = NULL;

        curl_multi_remove_handle(c->multi, r->easy);
        curl_easy_cleanup(r->easy);
        r->easy = NULL;
        r->cancelled = 1;
        finish_req(c, r);
    }

    httpx_ws_teardown(c);          /* WS 会话也要摘 easy / 关 poll，再清 multi */
    curl_multi_cleanup(c->multi);
    c->multi = NULL;
}
