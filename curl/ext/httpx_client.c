/* ============================================================================
 *  curl/ext/httpx_client.c —— 客户端生命周期、后台线程、两条队列
 * ----------------------------------------------------------------------------
 *  这个文件是"跨线程"的那一半：作业队列（前台 → 后台）、完成队列（后台 →
 *  前台）、libuv 线程的起停。curl 的 socket / timer 回调在 httpx_multi.c，
 *  建 easy handle 在 httpx_request.c。
 *
 *  为什么非要单独一条线程
 *  ----------------------
 *  主线程是 IMGUI 的帧循环，一帧里不能有任何阻塞调用。libcurl 的 multi 接口
 *  本身是非阻塞的，但它要求"驱动者"不停地被唤醒；把它挂到 libuv 的事件循环
 *  上、让 uv_run 去阻塞等 IOCP，主线程就彻底没事了。libuv 的 uv_run 在没有
 *  事件时阻塞在内核里，不是 sleep 轮询。
 * ==========================================================================*/
#include "httpx_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------------------
 * curl 全局初始化：进程级一次，且必须"线程起来之前"做
 * --------------------------------------------------------------------------*/
static uv_once_t g_once = UV_ONCE_INIT;
static uv_mutex_t g_mu;
static int        g_inited;      /* 0 未做 / 1 成功 / -1 失败 */
static int        g_clients;     /* 活着的客户端数，最后一个走了才 cleanup */

static void g_setup(void) {
    uv_mutex_init(&g_mu);
}

int httpx_global_init(void) {
    int rc;
    uv_once(&g_once, g_setup);
    uv_mutex_lock(&g_mu);
    if (g_inited == 0)
        g_inited = (curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK) ? 1 : -1;
    rc = (g_inited == 1) ? 0 : -1;
    if (rc == 0) g_clients++;
    uv_mutex_unlock(&g_mu);
    return rc;
}

void httpx_global_cleanup(void) {
    uv_once(&g_once, g_setup);
    uv_mutex_lock(&g_mu);
    if (g_clients > 0) g_clients--;
    if (g_clients == 0 && g_inited == 1) {
        /* 顺序要点：所有 easy / multi 都已销毁（在 *_free 里），这里才收全局。
         * 反过来先 cleanup 再 cleanup multi 会踩已经释放的全局状态。 */
        curl_global_cleanup();
        g_inited = 0;
    }
    uv_mutex_unlock(&g_mu);
}

/* ----------------------------------------------------------------------------
 * 日志
 * --------------------------------------------------------------------------*/
void httpx_log(httpx_client *c, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    int n;
    if (!c || !c->host.log) return;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof buf) n = (int)sizeof buf - 1;
    c->host.log(c->host.user, buf, (size_t)n);
}

/* ----------------------------------------------------------------------------
 * 完成队列（后台线程写、前台线程读）
 * --------------------------------------------------------------------------*/
void httpx_push_done(httpx_client *c, httpx_req *req) {
    httpx_done_slot *s = (httpx_done_slot *)calloc(1, sizeof *s);
    int wake = 0;
    if (!s) {
        /* 连一条记录都拿不到：请求的所有权已经转到这里（调用方不会再碰它），
         * 必须同时把 req 释放掉并把 pending 计数减回去，否则请求内存和计数一
         * 起漏；和正常完成一样唤醒前台，让它按新计数推进。 */
        httpx_log(c, "httpx: 完成队列内存不足，丢弃 %s", req->url);
        uv_mutex_lock(&c->mu);
        if (c->pending > 0) c->pending--;
        uv_mutex_unlock(&c->mu);
        httpx_req_free(req);
        if (c->host.wake) c->host.wake(c->host.user);
        return;
    }
    s->req = req;
    httpx_req_fill_result(req, &s->res, req->cancelled ? HTTPX_ERR_ABORTED
                                                      : HTTPX_OK);

    uv_mutex_lock(&c->mu);
    if (c->pending > 0) c->pending--;
    if (c->done_tail) c->done_tail->next = s; else c->done_head = s;
    c->done_tail = s;
    wake = 1;
    uv_mutex_unlock(&c->mu);

    if (wake && c->host.wake) c->host.wake(c->host.user);
}

/* ----------------------------------------------------------------------------
 * 作业队列（前台线程写、后台线程读）
 * --------------------------------------------------------------------------*/
static int push_job(httpx_client *c, int kind, httpx_req *req) {
    httpx_job *j = (httpx_job *)calloc(1, sizeof *j);
    if (!j) return 0;
    j->kind = kind;
    j->req = req;
    uv_mutex_lock(&c->mu);
    if (c->job_tail) c->job_tail->next = j; else c->job_head = j;
    c->job_tail = j;
    uv_mutex_unlock(&c->mu);
    return 1;
}

/* 前台：把请求排进队，同时 pending++ —— 两件事必须在同一把锁里做，
 * 否则后台可能先回调完、前台后 ++，计数就永远下不去了。 */
int httpx_submit(httpx_client *c, httpx_req *r) {
    if (!c) return 0;
    uv_mutex_lock(&c->mu);
    if (!push_job(c, HTTPX_JOB_ADD, r)) { uv_mutex_unlock(&c->mu); return 0; }
    c->pending++;
    uv_mutex_unlock(&c->mu);
    uv_async_send(&c->async);
    return 1;
}

int httpx_submit_cancel(httpx_client *c, httpx_req *r) {
    if (!c) return 0;
    if (!push_job(c, HTTPX_JOB_CANCEL, r)) return 0;
    uv_async_send(&c->async);
    return 1;
}

/* 前台：把 WebSocket 作业排进队；data 所有权转交后台（失败时调用方自己释放）。 */
int httpx_submit_ws(httpx_client *c, int kind, httpx_ws *ws,
                    void *data, size_t len, int flags) {
    httpx_job *j;
    if (!c || !ws) return 0;
    j = (httpx_job *)calloc(1, sizeof *j);
    if (!j) return 0;
    j->kind = kind;
    j->ws = ws;
    j->data = data;
    j->len = len;
    j->flags = flags;
    uv_mutex_lock(&c->mu);
    if (c->job_tail) c->job_tail->next = j; else c->job_head = j;
    c->job_tail = j;
    uv_mutex_unlock(&c->mu);
    uv_async_send(&c->async);
    return 1;
}

/* 后台线程：把一条 WebSocket 事件放进队列并唤醒创建线程。 */
void httpx_ws_push_event(httpx_client *c, httpx_ws *ws, const httpx_ws_event *ev,
                         const void *data, size_t len) {
    httpx_ws_evslot *s;
    if (!c || !ws || !ev) return;
    s = (httpx_ws_evslot *)calloc(1, sizeof *s);
    if (!s) return;
    s->ws = ws;
    s->ev = *ev;
    s->ev.data = NULL;
    s->ev.data_len = 0;
    if (data || len > 0) {
        s->data = (char *)malloc(len + 1);
        if (!s->data) { free(s); return; }
        if (len > 0 && data) memcpy(s->data, data, len);
        s->data[len] = 0;
        s->ev.data = s->data;
        s->ev.data_len = len;
    }
    uv_mutex_lock(&c->mu);
    if (c->ev_tail) c->ev_tail->next = s; else c->ev_head = s;
    c->ev_tail = s;
    uv_mutex_unlock(&c->mu);
    if (c->host.wake) c->host.wake(c->host.user);
}

/* 后台线程：直接判"中止"并交给前台。给还没建 easy 就被取消的请求用。 */
static void abort_req(httpx_client *c, httpx_req *r) {
    if (!r || r->finished) return;
    r->cancelled = 1;
    r->finished = 1;
    httpx_push_done(c, r);
}

/* 后台线程：把队列里的作业一口气做完。返回时返回队列里最后一个作业是不是
 * STOP（决定还要不要继续跑循环）。 */
static int drain_jobs(httpx_client *c) {
    httpx_job *head;
    int stop = 0;

    uv_mutex_lock(&c->mu);
    head = c->job_head;
    c->job_head = c->job_tail = NULL;
    uv_mutex_unlock(&c->mu);

    while (head) {
        httpx_job *j = head;
        head = j->next;
        switch (j->kind) {
        case HTTPX_JOB_ADD:
            if (j->req->cancelled) abort_req(c, j->req);
            else                   httpx_multi_add(c, j->req);
            break;
        case HTTPX_JOB_CANCEL:
            if (!j->req->finished) {
                /* 还挂着就摘掉；没建起来（easy 为空）直接判中止。
                 * httpx_cancel 已经把 cancelled 置 1，结果会被填成 ABORTED。 */
                if (j->req->easy) httpx_multi_remove(c, j->req);
                abort_req(c, j->req);
            }
            break;
        case HTTPX_JOB_STOP:
            stop = 1;
            break;
        case HTTPX_JOB_WS_OPEN:
            httpx_ws_worker_open(c, j->ws);
            break;
        case HTTPX_JOB_WS_SEND: {
            void *data = j->data;
            j->data = NULL;
            httpx_ws_worker_send(c, j->ws, data, j->len, j->flags);
            break;
        }
        case HTTPX_JOB_WS_CLOSE: {
            void *data = j->data;
            j->data = NULL;
            httpx_ws_worker_close(c, j->ws, data, j->len);
            break;
        }
        default:
            break;
        }
        free(j);
        if (stop) {
            /* STOP 之后排着的东西一律不做：客户端要关了。剩下的作业记录由
             * httpx_client_free 统一释放。 */
            break;
        }
    }

    if (head) {
        /* 把没做的那截塞回队头，free() 会清掉 */
        uv_mutex_lock(&c->mu);
        if (head) {
            httpx_job *tail = head;
            while (tail->next) tail = tail->next;
            tail->next = c->job_head;
            c->job_head = head;
            if (!c->job_tail) c->job_tail = tail;
        }
        uv_mutex_unlock(&c->mu);
    }
    return stop;
}

static void on_async(uv_async_t *h) {
    httpx_client *c = (httpx_client *)h->data;
    int stop;
    if (!c) return;
    stop = drain_jobs(c);
    if (stop) uv_stop(&c->loop);
}

/* ----------------------------------------------------------------------------
 * 后台线程
 * --------------------------------------------------------------------------*/
static void client_thread(void *arg) {
    httpx_client *c = (httpx_client *)arg;
    int stop;

    /* curl_multi_init 在这里做，而不是 new() 里：整个 multi 从生到死都只被
     * 这一条线程碰，"所有 libcurl 调用都在事件循环线程"才是真话。 */
    httpx_multi_setup(c);

    uv_mutex_lock(&c->mu);
    c->ready = 1;
    uv_cond_signal(&c->cv);
    stop = c->want_stop;
    uv_mutex_unlock(&c->mu);

    if (!stop && c->multi)
        uv_run(&c->loop, UV_RUN_DEFAULT);   /* 阻塞在内核，不是轮询 */

    /* uv_stop 之后还有可能在途请求：摘干净、各发一条 ABORTED */
    httpx_multi_teardown(c);

    uv_mutex_lock(&c->mu);
    c->stop_done = 1;
    uv_cond_signal(&c->cv);
    uv_mutex_unlock(&c->mu);
}

/* ----------------------------------------------------------------------------
 * 建 / 拆
 * --------------------------------------------------------------------------*/
void httpx_opts_default(httpx_opts *o) {
    if (!o) return;
    memset(o, 0, sizeof *o);
    o->follow          = 1;
    o->verify          = 1;
    o->max_redirects   = HTTPX_MAX_REDIRECTS;
    o->timeout_ms      = HTTPX_TIMEOUT_MS;
    o->connect_timeout_ms = HTTPX_CONNECT_TIMEOUT;
    o->max_body        = HTTPX_MAX_BODY_DEF;
    o->max_head        = HTTPX_MAX_HEAD_DEF;
}

httpx_client *httpx_client_new(const httpx_host *host) {
    httpx_client *c;
    int rc;

    if (httpx_global_init() != 0) return NULL;

    c = (httpx_client *)calloc(1, sizeof *c);
    if (!c) { httpx_global_cleanup(); return NULL; }
    if (host) c->host = *host;

    if (uv_mutex_init(&c->mu) != 0) goto fail;
    if (uv_cond_init(&c->cv) != 0) { uv_mutex_destroy(&c->mu); goto fail; }

    {
        /* uv_loop_init 失败时不要把没初始化的 loop 传给后续清理 */
        uv_loop_t *l = &c->loop;
        if (uv_loop_init(l) != 0) { uv_cond_destroy(&c->cv); uv_mutex_destroy(&c->mu); goto fail; }
    }
    if (uv_async_init(&c->loop, &c->async, on_async) != 0) {
        uv_loop_close(&c->loop);
        uv_cond_destroy(&c->cv); uv_mutex_destroy(&c->mu);
        goto fail;
    }
    c->async.data = c;
    /* async 一直引用着，循环才不会因为"没事干"而退出 */
    if (uv_timer_init(&c->loop, &c->timer) != 0) {
        uv_close((uv_handle_t *)&c->async, NULL);
        uv_run(&c->loop, UV_RUN_DEFAULT);
        uv_loop_close(&c->loop);
        uv_cond_destroy(&c->cv); uv_mutex_destroy(&c->mu);
        goto fail;
    }
    c->timer.data = c;

    rc = uv_thread_create(&c->thread, client_thread, c);
    if (rc != 0) {
        uv_close((uv_handle_t *)&c->async, NULL);
        uv_close((uv_handle_t *)&c->timer, NULL);
        uv_run(&c->loop, UV_RUN_DEFAULT);
        uv_loop_close(&c->loop);
        uv_cond_destroy(&c->cv); uv_mutex_destroy(&c->mu);
        goto fail;
    }
    c->thread_started = 1;

    /* 等 multi 建好：之后调用方随时可以发请求，不用关心线程还在不在忙 */
    uv_mutex_lock(&c->mu);
    while (!c->ready) uv_cond_wait(&c->cv, &c->mu);
    uv_mutex_unlock(&c->mu);

    if (!c->multi) {                     /* multi 建失败，线程会自己退出 */
        uv_thread_join(&c->thread);
        c->thread_started = 0;
        uv_close((uv_handle_t *)&c->async, NULL);
        uv_close((uv_handle_t *)&c->timer, NULL);
        uv_run(&c->loop, UV_RUN_DEFAULT);
        uv_loop_close(&c->loop);
        uv_cond_destroy(&c->cv); uv_mutex_destroy(&c->mu);
        goto fail;
    }
    return c;

fail:
    free(c);
    httpx_global_cleanup();
    return NULL;
}

/* uv_walk 的收尾回调：把还开着的 handle 一路 close 掉。必须在循环停下之后、
 * 在创建线程上做（这时 loop 不归别人了，谁都能 close）。 */
static void close_walk_cb(uv_handle_t *h, void *arg) {
    (void)arg;
    if (uv_is_closing(h)) return;
    if (h->type == UV_POLL) {
        httpx_poll *p = (httpx_poll *)h->data;
        if (p) { p->closed = 1; uv_poll_stop(&p->handle); }
        uv_close(h, httpx_poll_close_cb);
    } else {
        uv_close(h, NULL);
    }
}

void httpx_client_free(httpx_client *c) {
    if (!c) return;

    if (c->thread_started) {
        uv_mutex_lock(&c->mu);
        c->want_stop = 1;
        uv_mutex_unlock(&c->mu);
        push_job(c, HTTPX_JOB_STOP, NULL);
        uv_async_send(&c->async);       /* 叫醒阻塞在 IOCP 上的 uv_run */
        uv_thread_join(&c->thread);     /* 等它把在途请求收完、multi 拆掉 */
        c->thread_started = 0;
    }

    /* 线程已经走了，loop 归我们。把所有 handle 关掉再跑一遍，
     * 让 close 回调（含 uv_poll 的 free）全部落地。 */
    uv_walk(&c->loop, close_walk_cb, NULL);
    uv_run(&c->loop, UV_RUN_DEFAULT);
    uv_loop_close(&c->loop);

    /* 丢弃没来得及处理的作业（每个都带着一个还没建的请求或 WS 负载） */
    {
        httpx_job *j = c->job_head;
        while (j) {
            httpx_job *n = j->next;
            if (j->req) httpx_req_free(j->req);
            httpx_ws_free_job_data(j);
            free(j);
            j = n;
        }
        c->job_head = c->job_tail = NULL;
    }
    /* 丢弃还没回调的完成记录。刻意不回调：客户端正在拆，这时候让用户代码
     * 再进来操作一把很容易踩到半拆状态。 */
    {
        httpx_done_slot *s = c->done_head;
        while (s) { httpx_done_slot *n = s->next; httpx_req_free(s->req); free(s); s = n; }
        c->done_head = c->done_tail = NULL;
    }
    /* 丢弃还没回调的 WebSocket 事件与会话对象 */
    {
        httpx_ws_evslot *s = c->ev_head;
        while (s) {
            httpx_ws_evslot *n = s->next;
            free(s->data);
            free(s);
            s = n;
        }
        c->ev_head = c->ev_tail = NULL;
    }
    httpx_ws_free_all(c);

    uv_cond_destroy(&c->cv);
    uv_mutex_destroy(&c->mu);
    free(c);
    httpx_global_cleanup();
}

/* ----------------------------------------------------------------------------
 * 前台：把结果回调出去
 * --------------------------------------------------------------------------*/
int httpx_client_pump(httpx_client *c) {
    int n = 0;
    if (!c) return 0;

    for (;;) {
        httpx_done_slot *s;
        uv_mutex_lock(&c->mu);
        s = c->done_head;
        if (s) {
            c->done_head = s->next;
            if (!c->done_head) c->done_tail = NULL;
        }
        uv_mutex_unlock(&c->mu);
        if (!s) break;

        /* 先把槽摘下来再回调：回调里可能又发新请求、甚至取消别的请求，
         * 列表已经不在锁里了，不会互相干扰。 */
        if (s->req->cancelled) {
            /* 取消过的请求也要回调一次，让调用方有机会收回自己的上下文 */
            s->res.status = HTTPX_ERR_ABORTED;
        }
        if (s->req->done) s->req->done(s->req->user, s->req, &s->res);
        httpx_req_free(s->req);
        free(s);
        n++;
    }

    /* WebSocket 事件：同样在创建线程上逐条回调，回调期间 ws / data 有效 */
    for (;;) {
        httpx_ws_evslot *s;
        uv_mutex_lock(&c->mu);
        s = c->ev_head;
        if (s) {
            c->ev_head = s->next;
            if (!c->ev_head) c->ev_tail = NULL;
        }
        uv_mutex_unlock(&c->mu);
        if (!s) break;
        if (s->ws && s->ws->cb) s->ws->cb(s->ws->user, s->ws, &s->ev);
        free(s->data);
        free(s);
        n++;
    }
    return n;
}

size_t httpx_client_pending(httpx_client *c) {
    size_t n;
    if (!c) return 0;
    uv_mutex_lock(&c->mu);
    n = c->pending;
    uv_mutex_unlock(&c->mu);
    return n;
}

const char *httpx_version(void) {
    static char buf[96];
    static int done;
    if (!done) {
        snprintf(buf, sizeof buf, "httpx/1.0 libcurl/%s libuv/%s",
                 curl_version_info(CURLVERSION_NOW)->version, uv_version_string());
        done = 1;
    }
    return buf;
}
