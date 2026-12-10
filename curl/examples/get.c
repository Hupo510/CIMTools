/* ============================================================================
 *  curl/examples/get.c —— 最简单的异步 GET
 * ----------------------------------------------------------------------------
 *  跑法：
 *      bash tools/build_http.sh curl/examples/get.c --run
 *      build/http/get.exe https://example.com/
 *
 *  这个例子只想说明三件事：
 *    1. httpx_client_new() 之后请求就能发，HTTP 在后台线程上跑；
 *    2. 主线程只需要每次循环调一下 httpx_client_pump()，回调在那里发生；
 *    3. 结果在回调里用完就没了 —— 要留就自己拷走。
 *
 *  这里用一个 uv_async 当"有事了"的信号。真实程序里换成 PostMessage /
 *  InvalidateRect 就行：总之让主循环赶紧转一圈去 pump。
 * ==========================================================================*/
#include <uv.h>

#include "httpx.h"

#include <stdio.h>
#include <string.h>

static uv_async_t g_wake;
static int         g_done;

/* 后台线程把结果放进完成队列后，从这里把我们叫醒 */
static void on_wake(void *user) {
    (void)user;
    uv_async_send(&g_wake);          /* 线程安全，可以从任何线程调 */
}

static void on_async(uv_async_t *h) {
    (void)h;                          /* 真正干活的是下面的 pump */
}

static void on_done(void *user, httpx_req *req, const httpx_result *res) {
    (void)user;
    (void)req;

    if (res->status != HTTPX_OK) {
        printf("请求失败：%s\n", res->err);
        if (res->curl_rc) printf("  curl_rc=%d\n", res->curl_rc);
    } else {
        printf("HTTP %ld，%zu 字节\n", res->http_status, res->body_len);

        /* 只想要响应头里的某个字段时，原始头自己切一下就行（头名大小写
         * 不敏感，这里图省事没做）；响应体可能含 0 字节，别当字符串用。 */
        if (res->heads_len) {
            const char *p = strstr(res->heads, "\r\n\r\n");
            size_t n = p ? (size_t)(p - res->heads) : res->heads_len;
            printf("--- 响应头（前 %zu 字节）---\n%.*s\n", n, (int)n, res->heads);
        }
        printf("--- 响应体 ---\n%.*s\n", (int)res->body_len, res->body);
    }
    g_done = 1;
}

int main(int argc, char **argv) {
    const char *url = argc > 1 ? argv[1] : "http://example.com/";
    httpx_host host;
    httpx_client *client;
    uv_loop_t loop;

    uv_loop_init(&loop);
    uv_async_init(&loop, &g_wake, on_async);

    memset(&host, 0, sizeof host);
    host.wake = on_wake;

    client = httpx_client_new(&host);
    if (!client) {
        printf("客户端创建失败\n");
        return 1;
    }
    printf("GET %s\n", url);

    if (!httpx_get(client, url, on_done, NULL)) {
        printf("请求没提交出去（URL 为空？）\n");
        httpx_client_free(client);
        return 1;
    }

    /* 主循环：阻塞在 uv_run(ONCE) 上等事件，不是空转。
     * 真实 GUI 程序里这一步换成"每帧调一次 httpx_client_pump"。 */
    while (!g_done) {
        uv_run(&loop, UV_RUN_ONCE);
        httpx_client_pump(client);
    }

    httpx_client_free(client);
    uv_close((uv_handle_t *)&g_wake, NULL);
    uv_run(&loop, UV_RUN_DEFAULT);
    uv_loop_close(&loop);
    return 0;
}
