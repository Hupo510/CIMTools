/* ============================================================================
 *  curl/examples/post-json.c —— POST JSON，带自定义头、超时与取消
 * ----------------------------------------------------------------------------
 *  跑法：
 *      bash tools/build_http.sh curl/examples/post-json.c --run
 *      build/http/post-json.exe https://httpbin.org/post
 *
 *  演示的是实际业务里最常要的那几样：
 *    * 请求体 + Content-Type
 *    * 自定义请求头（鉴权 token 之类）
 *    * 超时
 *    * 用户按了"取消"怎么收场 —— 回调照样会来一次，status 是 ABORTED
 *
 *  另附一个坑：body 是二进制安全的，别用 printf("%s") 打，长度看 body_len。
 * ==========================================================================*/
#include <uv.h>

#include "httpx.h"

#include <stdio.h>
#include <string.h>

static uv_async_t g_wake;
static uv_timer_t g_cancel;          /* 演示：1.5 秒后自动取消 */
static uv_loop_t  g_loop;
static int        g_done;
static httpx_req *g_req;

static void on_wake(void *user) {
    (void)user;
    uv_async_send(&g_wake);
}

static void on_async(uv_async_t *h) { (void)h; }

static void on_cancel(uv_timer_t *t) {
    (void)t;
    if (g_req) {
        printf("（1.5 秒还没回来，取消它）\n");
        httpx_cancel(g_req);
        g_req = NULL;
    }
}

static void on_done(void *user, httpx_req *req, const httpx_result *res) {
    (void)user;
    (void)req;

    switch (res->status) {
    case HTTPX_OK:
        printf("HTTP %ld，%zu 字节\n", res->http_status, res->body_len);
        printf("%.*s\n", (int)res->body_len, res->body);
        break;
    case HTTPX_ERR_ABORTED:
        printf("已取消（这仍然是一次正常回调，用来收回自己的上下文）\n");
        break;
    case HTTPX_ERR_TIMEOUT:
        printf("超时：%s\n", res->err);
        break;
    default:
        printf("失败(%d)：%s  curl_rc=%d\n", res->status, res->err, res->curl_rc);
        break;
    }
    g_done = 1;
}

int main(int argc, char **argv) {
    const char *url = argc > 1 ? argv[1] : "http://example.com/";
    static const char body[] =
        "{\"device\":\"CIMTools\",\"temp\":23.5,\"tags\":[\"a\",\"b\"]}";
    const char *hdrs[3];
    httpx_host host;
    httpx_client *client;
    httpx_opts o;

    uv_loop_init(&g_loop);
    uv_async_init(&g_loop, &g_wake, on_async);
    uv_timer_init(&g_loop, &g_cancel);

    memset(&host, 0, sizeof host);
    host.wake = on_wake;

    client = httpx_client_new(&host);
    if (!client) { printf("客户端创建失败\n"); return 1; }

    /* 先取默认值再改字段：httpx_opts 里全 0 表示"用默认"，
     * 想显式关掉 follow / verify 就必须走 httpx_opts_default()。 */
    httpx_opts_default(&o);
    o.url    = url;
    o.method = "POST";
    o.body   = body;
    o.body_len = sizeof body - 1;
    o.timeout_ms = 10000;

    hdrs[0] = "Content-Type: application/json";
    hdrs[1] = "X-Client: CIMTools/1.0";
    hdrs[2] = NULL;
    o.headers  = hdrs;
    o.nheaders = 2;

    printf("POST %s（%zu 字节）\n", url, o.body_len);
    g_req = httpx_request(client, &o, on_done, NULL);
    if (!g_req) { printf("请求没提交出去\n"); httpx_client_free(client); return 1; }

    uv_timer_start(&g_cancel, on_cancel, 1500, 0);

    while (!g_done) {
        uv_run(&g_loop, UV_RUN_ONCE);
        httpx_client_pump(client);
    }

    httpx_client_free(client);
    uv_close((uv_handle_t *)&g_cancel, NULL);
    uv_close((uv_handle_t *)&g_wake, NULL);
    uv_run(&g_loop, UV_RUN_DEFAULT);
    uv_loop_close(&g_loop);
    return 0;
}
