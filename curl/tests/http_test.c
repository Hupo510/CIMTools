/* ============================================================================
 *  curl/tests/http_test.c —— httpx 自测（自带本地 HTTP 服务，不联外网）
 * ----------------------------------------------------------------------------
 *  跑法：
 *      bash tools/build_http.sh curl/tests/http_test.c --run
 *
 *  为什么自带服务：这些东西要验的是"事件循环 + curl multi"的接线对不对，
 *  不是 example.com 今天通不通。本地一个最小 HTTP/1.1 服务（也是 libuv 写的）
 *  能把 200 / 404 / 302 / chunked / 大响应 / 慢响应 / 直接断连 全部造出来，
 *  而且结果稳定、可重复。
 *
 *  这个文件里的等待**不是**轮询：主线程阻塞在 uv_run(UV_RUN_ONCE) 上，靠服务
 *  端事件或 httpx 的 wake 回调（uv_async）把它叫醒。空闲时一点 CPU 都不烧。
 * ==========================================================================*/
#include <uv.h>
#include <curl/curl.h>

#include "httpx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------------------
 * 断言
 * --------------------------------------------------------------------------*/
static int g_ok, g_fail;

static void okf(int cond, const char *what) {
    if (cond) { g_ok++;  printf("ok   %s\n", what); }
    else      { g_fail++; printf("FAIL %s\n", what); }
}

static void okq(int cond, const char *what, const char *got) {
    if (cond) { g_ok++;  printf("ok   %s\n", what); }
    else      { g_fail++; printf("FAIL %s（实际：%s）\n", what, got ? got : "(null)"); }
}

/* ============================================================================
 * 一、本地最小 HTTP 服务
 * ==========================================================================*/

#define REQ_MAX 8192

typedef struct conn {
    uv_tcp_t    tcp;
    uv_timer_t  timer;
    char        buf[REQ_MAX];
    size_t      len;
    int         closing;
} conn;

static uv_loop_t *g_srv_loop;
static uv_tcp_t   g_srv;
static unsigned short g_port;

/* uv_write 不拷贝缓冲区：写完之前 p[] 里的内存必须一直有效，只能在回调里放。 */
typedef struct wreq {
    uv_write_t w;
    char      *p[2];
} wreq;

static void conn_free(conn *c) { free(c); }

static void maybe_close(conn *c) {
    if (c->closing) return;
    c->closing = 1;
    uv_close((uv_handle_t *)&c->timer, NULL);
    uv_close((uv_handle_t *)&c->tcp, (uv_close_cb)conn_free);
}

static void on_write_done(uv_write_t *w, int status) {
    wreq *r = (wreq *)w;
    (void)status;
    free(r->p[0]);
    free(r->p[1]);
    free(r);
}

/* 发一段文本；keep=1 表示发完不关 */
static void send_raw(conn *c, const char *data, size_t len, int keep) {
    uv_buf_t b;
    wreq *w = (wreq *)calloc(1, sizeof *w);
    char *p = (char *)malloc(len);
    if (!w || !p) { free(w); free(p); maybe_close(c); return; }
    memcpy(p, data, len);
    b = uv_buf_init(p, (unsigned)len);
    w->p[0] = p;
    if (uv_write(&w->w, (uv_stream_t *)&c->tcp, &b, 1, on_write_done) != 0) {
        free(p);
        free(w);
        maybe_close(c);
        return;
    }
    if (!keep) maybe_close(c);
}

static void send_text(conn *c, int code, const char *reason,
                      const char *ctype, const char *body, size_t blen) {
    char head[512];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %llu\r\n"
                     "Connection: close\r\n\r\n",
                     code, reason, ctype, (unsigned long long)blen);
    uv_buf_t b[2];
    wreq *w = (wreq *)calloc(1, sizeof *w);
    char *hp = (char *)malloc((size_t)n);
    char *bp = (char *)malloc(blen ? blen : 1);
    if (!w || !hp || !bp) { free(w); free(hp); free(bp); maybe_close(c); return; }
    memcpy(hp, head, (size_t)n);
    if (blen) memcpy(bp, body, blen);
    b[0] = uv_buf_init(hp, (unsigned)n);
    b[1] = uv_buf_init(bp, (unsigned)blen);
    w->p[0] = hp;
    w->p[1] = bp;
    if (uv_write(&w->w, (uv_stream_t *)&c->tcp, b, 2, on_write_done) != 0) {
        free(hp); free(bp); free(w); maybe_close(c); return;
    }
    maybe_close(c);
}

static void send_big(conn *c, size_t n) {
    char head[256];
    int hn = snprintf(head, sizeof head,
                      "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                      "Content-Length: %llu\r\nConnection: close\r\n\r\n",
                      (unsigned long long)n);
    uv_buf_t b[2];
    wreq *w = (wreq *)calloc(1, sizeof *w);
    char *hp = (char *)malloc((size_t)hn);
    char *body = (char *)malloc(n);
    size_t i;
    if (!w || !hp || !body) { free(w); free(hp); free(body); maybe_close(c); return; }
    memcpy(hp, head, (size_t)hn);
    for (i = 0; i < n; i++) body[i] = (char)('a' + (i % 26));
    b[0] = uv_buf_init(hp, (unsigned)hn);
    b[1] = uv_buf_init(body, (unsigned)n);
    w->p[0] = hp;
    w->p[1] = body;
    if (uv_write(&w->w, (uv_stream_t *)&c->tcp, b, 2, on_write_done) != 0) {
        free(hp); free(body); free(w); maybe_close(c); return;
    }
    maybe_close(c);
}

static void send_chunked(conn *c) {
    static const char r[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "Transfer-Encoding: chunked\r\n"
        "Connection: close\r\n\r\n"
        "5\r\nhello\r\n"
        "6\r\n world\r\n"
        "0\r\n\r\n";
    send_raw(c, r, sizeof r - 1, 0);
}

static void slow_fire(uv_timer_t *t) {
    conn *c = (conn *)t->data;
    send_text(c, 200, "OK", "text/plain", "late", 4);
}

/* 把请求行和头找出来，返回响应结束位置（0 表示还没收全） */
static void handle(conn *c) {
    char *end = NULL, *line;
    char path[512] = {0};
    long clen = 0;
    size_t hdrlen;
    char *cl;

    c->buf[c->len] = '\0';
    end = strstr(c->buf, "\r\n\r\n");
    if (!end) return;
    hdrlen = (size_t)(end - c->buf) + 4;

    line = strchr(c->buf, ' ');
    if (line) {
        char *sp = strchr(line + 1, ' ');
        size_t n = sp ? (size_t)(sp - line - 1) : 0;
        if (n > 0 && n < sizeof path) { memcpy(path, line + 1, n); path[n] = '\0'; }
    }
    cl = strstr(c->buf, "Content-Length:");
    if (cl) clen = strtol(cl + 15, NULL, 10);
    if (c->len < hdrlen + (size_t)clen) return;      /* 体还没收全 */

    if (!strncmp(path, "/hello", 6)) {
        send_text(c, 200, "OK", "text/plain", "hello", 5);
    } else if (!strncmp(path, "/echo", 5)) {
        send_text(c, 200, "OK", "application/octet-stream",
                  c->buf + hdrlen, (size_t)clen);
    } else if (!strncmp(path, "/404", 4)) {
        send_text(c, 404, "Not Found", "text/plain", "nope", 4);
    } else if (!strncmp(path, "/redir", 6)) {
        static const char r[] =
            "HTTP/1.1 302 Found\r\nLocation: /hello\r\n"
            "Content-Length: 0\r\nConnection: close\r\n\r\n";
        send_raw(c, r, sizeof r - 1, 0);
    } else if (!strncmp(path, "/chunked", 8)) {
        send_chunked(c);
    } else if (!strncmp(path, "/hdr", 4)) {
        const char *h = strstr(c->buf, "X-Test:");
        char val[256] = "none";
        if (h) {
            const char *v = h + 7;
            const char *e;
            while (*v == ' ') v++;
            e = strstr(v, "\r\n");
            if (e && (size_t)(e - v) < sizeof val) {
                memcpy(val, v, (size_t)(e - v));
                val[e - v] = '\0';
            }
        }
        send_text(c, 200, "OK", "text/plain", val, strlen(val));
    } else if (!strncmp(path, "/big", 4)) {
        const char *q = strstr(path, "n=");
        size_t n = q ? (size_t)strtoul(q + 2, NULL, 10) : 1000;
        send_big(c, n);
    } else if (!strncmp(path, "/slow", 5)) {
        const char *q = strstr(path, "ms=");
        unsigned ms = q ? (unsigned)strtoul(q + 3, NULL, 10) : 200;
        c->timer.data = c;
        uv_timer_start(&c->timer, slow_fire, ms, 0);
    } else if (!strncmp(path, "/drop", 5)) {
        maybe_close(c);              /* 连上就断，一个字节都不回 */
    } else {
        send_text(c, 400, "Bad Request", "text/plain", "?", 1);
    }
}

static void on_alloc(uv_handle_t *h, size_t suggested, uv_buf_t *b) {
    (void)h;
    b->base = (char *)malloc(suggested);
    b->len = b->base ? (unsigned)suggested : 0;
}

static void on_read(uv_stream_t *s, ssize_t nread, const uv_buf_t *b) {
    conn *c = (conn *)s->data;
    if (nread > 0) {
        if (c->len + (size_t)nread < sizeof c->buf) {
            memcpy(c->buf + c->len, b->base, (size_t)nread);
            c->len += (size_t)nread;
            handle(c);
        } else {
            maybe_close(c);
        }
    } else if (nread < 0) {
        maybe_close(c);
    }
    if (b->base) free(b->base);
}

static void on_conn(uv_stream_t *srv, int status) {
    conn *c = (conn *)calloc(1, sizeof *c);
    if (!c) return;
    if (status < 0) { free(c); return; }
    uv_tcp_init(g_srv_loop, &c->tcp);
    uv_timer_init(g_srv_loop, &c->timer);
    c->tcp.data = c;
    if (uv_accept(srv, (uv_stream_t *)&c->tcp) != 0) { maybe_close(c); return; }
    uv_read_start((uv_stream_t *)&c->tcp, on_alloc, on_read);
}

static int server_start(unsigned short *out_port) {
    struct sockaddr_in a;
    int len = (int)sizeof a;

    g_srv_loop = (uv_loop_t *)calloc(1, sizeof *g_srv_loop);
    if (!g_srv_loop || uv_loop_init(g_srv_loop) != 0) return -1;
    if (uv_tcp_init(g_srv_loop, &g_srv) != 0) return -1;
    uv_ip4_addr("127.0.0.1", 0, &a);
    if (uv_tcp_bind(&g_srv, (const struct sockaddr *)&a, 0) != 0) return -1;
    if (uv_listen((uv_stream_t *)&g_srv, 32, on_conn) != 0) return -1;
    if (uv_tcp_getsockname(&g_srv, (struct sockaddr *)&a, &len) != 0) return -1;
    *out_port = ntohs(a.sin_port);
    return 0;
}

/* ============================================================================
 * 二、httpx 侧的接线
 * ==========================================================================*/

static httpx_client *g_client;
static uv_async_t    g_wake;        /* 后台线程 → 主线程的"有事了"信号 */
static uv_loop_t    *g_main_loop;   /* 和服务端循环是同一个 */

/* 一次回调的快照：回调返回后 body/heads 就失效了，必须拷走 */
typedef struct snap {
    int   status;
    long  http_status;
    int   curl_rc;
    char  err[256];
    char *body;  size_t body_len;
    char *heads; size_t heads_len;
} snap;

#define SNAP_MAX 16
static snap g_snap[SNAP_MAX];
static int  g_got;
static int  g_want = 1;

/* 回调必须回到创建线程。这一条是整套线程模型的对外承诺，光看代码不算数。 */
static uv_thread_t g_main_tid;
static int         g_wrong_thread;

static void snap_free(snap *s) {
    free(s->body); s->body = NULL; s->body_len = 0;
    free(s->heads); s->heads = NULL; s->heads_len = 0;
}

static void snap_take(snap *d, const httpx_result *r) {
    memset(d, 0, sizeof *d);
    d->status = r->status;
    d->http_status = r->http_status;
    d->curl_rc = r->curl_rc;
    memcpy(d->err, r->err, sizeof d->err);
    if (r->body_len) {
        d->body = (char *)malloc(r->body_len + 1);
        if (d->body) {
            memcpy(d->body, r->body, r->body_len);
            d->body[r->body_len] = '\0';
            d->body_len = r->body_len;
        }
    }
    if (r->heads_len) {
        d->heads = (char *)malloc(r->heads_len + 1);
        if (d->heads) {
            memcpy(d->heads, r->heads, r->heads_len);
            d->heads[r->heads_len] = '\0';
            d->heads_len = r->heads_len;
        }
    }
}

/* user 传的是槽位号（并发用例靠它把结果按请求对回去）；传 NULL 就按到达顺序 */
static void on_done(void *user, httpx_req *req, const httpx_result *r) {
    int slot = (int)(intptr_t)user;
    uv_thread_t self = uv_thread_self();
    (void)req;
    if (!uv_thread_equal(&g_main_tid, &self)) g_wrong_thread++;
    if (slot < 0 || slot >= SNAP_MAX || user == NULL) slot = g_got;
    if (slot < SNAP_MAX) snap_take(&g_snap[slot], r);
    g_got++;
}

static void on_wake(void *user) {
    (void)user;
    /* 后台线程调过来：uv_async_send 是线程安全的，把主循环叫醒 */
    uv_async_send(&g_wake);
}

static void wake_cb(uv_async_t *h) { (void)h; }

/* 跑到本用例的所有回调都到齐（或超时）为止。不是轮询：uv_run(ONCE) 阻塞。 */
static int pump_until(int want, double timeout_ms) {
    uint64_t t0 = uv_now(g_main_loop);
    while (g_got < want) {
        uv_run(g_main_loop, UV_RUN_ONCE);       /* 阻塞到有事件 */
        httpx_client_pump(g_client);
        if (uv_now(g_main_loop) - t0 > (uint64_t)timeout_ms) return -1;
    }
    return 0;
}

static void reset_case(int want) {
    int i;
    for (i = 0; i < SNAP_MAX; i++) snap_free(&g_snap[i]);
    g_got = 0;
    g_want = want;
}

/* 失败时把 status / http_status / curl_rc 一起打出来，省得靠猜 */
static void oks(const char *what, int want) {
    if (g_snap[0].status == want) {
        g_ok++;
        printf("ok   %s\n", what);
    } else {
        g_fail++;
        printf("FAIL %s（status=%d 期望 %d，http=%ld，curl_rc=%d：%s）\n",
               what, g_snap[0].status, want, g_snap[0].http_status,
               g_snap[0].curl_rc, g_snap[0].err);
    }
}

/* 找一个确定没人监听的端口：绑上、拿到号、关掉。比写死 127.0.0.1:1 可靠。 */
static unsigned short dead_port(void) {
    uv_tcp_t t;
    struct sockaddr_in a;
    int len = (int)sizeof a;
    unsigned short p = 0;
    if (uv_tcp_init(g_main_loop, &t) != 0) return 1;
    uv_ip4_addr("127.0.0.1", 0, &a);
    if (uv_tcp_bind(&t, (const struct sockaddr *)&a, 0) == 0 &&
        uv_tcp_getsockname(&t, (struct sockaddr *)&a, &len) == 0)
        p = ntohs(a.sin_port);
    uv_close((uv_handle_t *)&t, NULL);
    uv_run(g_main_loop, UV_RUN_NOWAIT);     /* 让 close 落地，端口才真的空出来 */
    return p;
}

static char g_url[256];

static void urlf(const char *path) {
    snprintf(g_url, sizeof g_url, "http://127.0.0.1:%u%s", (unsigned)g_port, path);
}

/* ============================================================================
 * 三、用例
 * ==========================================================================*/
static uv_timer_t g_cancel_timer;
static httpx_req *g_cancel_req;

static void cancel_fire(uv_timer_t *t) {
    (void)t;
    if (g_cancel_req) { httpx_cancel(g_cancel_req); g_cancel_req = NULL; }
}

int main(void) {
    httpx_host host;
    int i;

    if (server_start(&g_port) != 0) {
        printf("本地 HTTP 服务起不来\n");
        return 1;
    }

    g_main_loop = g_srv_loop;      /* 服务端和测试共用一个循环 */
    g_main_tid = uv_thread_self();
    uv_async_init(g_main_loop, &g_wake, wake_cb);
    uv_timer_init(g_main_loop, &g_cancel_timer);

    memset(&host, 0, sizeof host);
    host.wake = on_wake;
    g_client = httpx_client_new(&host);
    if (!g_client) { printf("httpx_client_new 失败\n"); return 1; }

    printf("== httpx 自测  (%s)  服务端口 %u ==\n\n", httpx_version(), (unsigned)g_port);

    /* ---- 1. 基本 GET ---- */
    reset_case(1);
    urlf("/hello");
    okf(httpx_get(g_client, g_url, on_done, NULL) != NULL, "GET /hello 提交成功");
    okf(pump_until(1, 5000) == 0, "GET /hello 在 5 秒内回调");
    okf(g_snap[0].status == HTTPX_OK, "GET /hello status == HTTPX_OK");
    okf(g_snap[0].http_status == 200, "GET /hello http_status == 200");
    okq(g_snap[0].body_len == 5 && !memcmp(g_snap[0].body, "hello", 5),
        "GET /hello 响应体是 hello", g_snap[0].body);
    okf(g_snap[0].heads_len > 0 && strstr(g_snap[0].heads, "200 OK") != NULL,
        "GET /hello 拿到原始响应头");

    /* ---- 2. POST 回显 ---- */
    reset_case(1);
    urlf("/echo");
    okf(httpx_post(g_client, g_url, "{\"a\":1}", 7, "application/json",
                   on_done, NULL) != NULL, "POST /echo 提交成功");
    okf(pump_until(1, 5000) == 0, "POST /echo 回调");
    okq(g_snap[0].body_len == 7 && !memcmp(g_snap[0].body, "{\"a\":1}", 7),
        "POST 的请求体原样回来了", g_snap[0].body);

    /* ---- 3. 跟随 302 ---- */
    reset_case(1);
    urlf("/redir");
    httpx_get(g_client, g_url, on_done, NULL);
    okf(pump_until(1, 5000) == 0, "302 回调");
    okf(g_snap[0].http_status == 200, "302 自动跟到了最终 200");
    okq(g_snap[0].body_len == 5 && !memcmp(g_snap[0].body, "hello", 5),
        "跳转后的响应体来自 /hello", g_snap[0].body);

    /* ---- 4. 404 不算错误 ---- */
    reset_case(1);
    urlf("/404");
    httpx_get(g_client, g_url, on_done, NULL);
    okf(pump_until(1, 5000) == 0, "404 回调");
    okf(g_snap[0].status == HTTPX_OK, "404 的 status 仍然是 HTTPX_OK");
    okf(g_snap[0].http_status == 404, "http_status == 404");

    /* ---- 5. chunked ---- */
    reset_case(1);
    urlf("/chunked");
    httpx_get(g_client, g_url, on_done, NULL);
    okf(pump_until(1, 5000) == 0, "chunked 回调");
    okq(g_snap[0].body_len == 11 && !memcmp(g_snap[0].body, "hello world", 11),
        "chunked 拼成了 hello world", g_snap[0].body);

    /* ---- 6. 大响应 100 KB ---- */
    reset_case(1);
    urlf("/big?n=102400");
    httpx_get(g_client, g_url, on_done, NULL);
    okf(pump_until(1, 10000) == 0, "100 KB 响应回调");
    okf(g_snap[0].status == HTTPX_OK && g_snap[0].body_len == 102400,
        "100 KB 响应体长度正确");

    /* ---- 7. max_body 上限 ---- */
    {
        httpx_opts o;
        reset_case(1);
        urlf("/big?n=50000");
        httpx_opts_default(&o);
        o.url = g_url;
        o.max_body = 1000;
        httpx_request(g_client, &o, on_done, NULL);
        okf(pump_until(1, 10000) == 0, "超限响应回调");
        okf(g_snap[0].status == HTTPX_ERR_TOO_LARGE, "max_body 超限报 HTTPX_ERR_TOO_LARGE");
        okf(g_snap[0].err[0] != '\0', "超限时有可读错误说明");
    }

    /* ---- 8. 超时 ---- */
    {
        httpx_opts o;
        reset_case(1);
        urlf("/slow?ms=2000");
        httpx_opts_default(&o);
        o.url = g_url;
        o.timeout_ms = 300;
        httpx_request(g_client, &o, on_done, NULL);
        okf(pump_until(1, 10000) == 0, "超时用例回调");
        okf(g_snap[0].status == HTTPX_ERR_TIMEOUT, "300ms 超时 → HTTPX_ERR_TIMEOUT");
    }

    /* ---- 9. 取消在途请求 ---- */
    reset_case(1);
    urlf("/slow?ms=3000");
    g_cancel_req = httpx_get(g_client, g_url, on_done, NULL);
    okf(g_cancel_req != NULL, "待取消的请求提交成功");
    /* 80 ms 之后再取消：这时候请求已经在途了（连上也发出了），走的是
     * "从 multi 上摘掉"这条路，而不是"还没建 easy 就作废"。 */
    uv_timer_start(&g_cancel_timer, cancel_fire, 80, 0);
    okf(pump_until(1, 3000) == 0, "取消后仍有且仅有一次回调");
    oks("取消 → HTTPX_ERR_ABORTED", HTTPX_ERR_ABORTED);

    /* ---- 10. 连不上 ---- */
    reset_case(1);
    snprintf(g_url, sizeof g_url, "http://127.0.0.1:%u/none", (unsigned)dead_port());
    httpx_get(g_client, g_url, on_done, NULL);
    okf(pump_until(1, 15000) == 0, "拒绝连接的回调");
    oks("连不上 → HTTPX_ERR_CONNECT", HTTPX_ERR_CONNECT);

    /* ---- 11. 服务端直接断连 ---- */
    reset_case(1);
    urlf("/drop");
    httpx_get(g_client, g_url, on_done, NULL);
    okf(pump_until(1, 10000) == 0, "对端断连的回调");
    okf(g_snap[0].status != HTTPX_OK, "对端直接断连被识别为失败");

    /* ---- 12. 自定义请求头 ---- */
    {
        httpx_opts o;
        const char *hdrs[1];
        reset_case(1);
        urlf("/hdr");
        hdrs[0] = "X-Test: abc123";
        httpx_opts_default(&o);
        o.url = g_url;
        o.headers = hdrs;
        o.nheaders = 1;
        httpx_request(g_client, &o, on_done, NULL);
        okf(pump_until(1, 5000) == 0, "自定义头回调");
        okq(g_snap[0].body_len == 6 && !memcmp(g_snap[0].body, "abc123", 6),
            "自定义请求头送到了服务端", g_snap[0].body);
    }

    /* ---- 13. 并发 8 个 ---- */
    {
        char urls[8][256];
        reset_case(8);
        for (i = 0; i < 8; i++) {
            httpx_opts o;
            snprintf(urls[i], sizeof urls[i], "http://127.0.0.1:%u/big?n=%d",
                     (unsigned)g_port, 1000 + i);
            httpx_opts_default(&o);
            o.url = urls[i];
            o.timeout_ms = 8000;
            /* user 传槽位号：并发下回调顺序是不确定的，只能按请求对回来 */
            httpx_request(g_client, &o, on_done, (void *)(intptr_t)i);
        }
        okf(pump_until(8, 20000) == 0, "8 个并发请求全部回调");
        {
            int all_ok = 1;
            for (i = 0; i < 8; i++) {
                if (g_snap[i].status != HTTPX_OK) { all_ok = 0; break; }
                if (g_snap[i].body_len != (size_t)(1000 + i)) { all_ok = 0; break; }
            }
            okf(all_ok, "8 个并发请求各自的状态与长度都对");
        }
    }

    /* ---- 14. 非法参数 ---- */
    okf(httpx_request(g_client, NULL, on_done, NULL) == NULL, "opts 为 NULL 返回 NULL");
    {
        httpx_opts o;
        httpx_opts_default(&o);
        o.url = "";
        okf(httpx_request(g_client, &o, on_done, NULL) == NULL, "空 URL 返回 NULL");
    }

    /* ---- 15. 收尾：没有残留 ---- */
    okq(httpx_client_pending(g_client) == 0, "所有请求都已收口（pending == 0）",
        "pending != 0");
    okf(g_wrong_thread == 0, "所有回调都发生在创建线程上");

    httpx_client_free(g_client);
    okf(1, "httpx_client_free 之后进程仍然正常");

    /* ---- 16. 还有在途请求时直接 free：不能挂、不能崩 ---- */
    {
        httpx_host h2;
        httpx_client *c2;
        char u[256];
        int k;
        memset(&h2, 0, sizeof h2);
        c2 = httpx_client_new(&h2);
        if (c2) {
            snprintf(u, sizeof u, "http://127.0.0.1:%u/slow?ms=5000", (unsigned)g_port);
            for (k = 0; k < 4; k++) httpx_get(c2, u, on_done, NULL);
            okf(httpx_client_pending(c2) == 4, "4 个在途请求挂着");
            httpx_client_free(c2);       /* 中止 + 等线程退出 + 清资源 */
            okf(1, "带着 4 个在途请求 free 也没有卡死");
        } else {
            okf(0, "第二个客户端创建失败");
        }
    }

    printf("\n%s：%d 项通过，%d 项失败\n",
           g_fail == 0 ? "ALL OK" : "FAILS", g_ok, g_fail);
    return g_fail == 0 ? 0 : 1;
}
