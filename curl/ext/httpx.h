/* ============================================================================
 *  curl/ext/httpx.h —— 异步 HTTP 客户端（libuv 事件循环 + libcurl multi）
 * ----------------------------------------------------------------------------
 *  这个组件的全部意义是一句话：把 libcurl 的 multi 接口挂到一条 libuv 事件
 *  循环上，让 HTTP 请求完全不占调用线程。
 *
 *  线程模型（**唯一需要记住的一件事**）
 *  ------------------------------------
 *     创建线程（UI / 主线程）              后台线程（uv 事件循环）
 *     ----------------------              --------------------------
 *     httpx_client_new()  ------------->  curl_multi_init + uv_run()
 *     httpx_request()     排队  ------>   curl_easy_init / add_handle
 *                                          socket / timer 回调
 *                                          curl_multi_socket_action
 *     httpx_client_pump() <----------     完成队列（uv_async 唤醒）
 *       逐条回调给用户
 *
 *  * 所有 libcurl 调用都在**后台线程**上执行，创建线程一次 curl 都不碰
 *    （唯一的例外是 curl_global_init/cleanup：这两个按 libcurl 的规定必须在
 *    任何线程起来之前、所有 easy/multi 销毁之后调用，见 README）。
 *  * 用户回调永远在**调用 httpx_client_pump 的那个线程**上执行 —— 也就是
 *    创建线程。所以回调里碰 UI、碰 Lua 虚拟机都是安全的。
 *  * httpx_request / httpx_cancel / httpx_client_pump / httpx_client_free
 *    只能在创建线程上调；不要从别的线程调。要从别的线程发请求，先投递回
 *    创建线程。
 *
 *  典型用法（每帧调一次 pump）
 *  ---------------------------
 *      static httpx_client *g_http;
 *
 *      void on_done(void *user, httpx_req *req, const httpx_result *res) {
 *          if (res->status == HTTPX_OK)
 *              printf("%ld %.*s\n", res->http_status,
 *                     (int)res->body_len, res->body);
 *          else
 *              printf("失败：%s\n", res->err);
 *      }
 *
 *      g_http = httpx_client_new(NULL);            // NULL = 不要唤醒/日志
 *      httpx_get(g_http, "https://example.com/", on_done, NULL);
 *
 *      // 主循环里每帧一次（非阻塞，只搬已经完成的请求）
 *      httpx_client_pump(g_http);
 *
 *  生命周期约定
 *  ------------
 *  * httpx_req 由客户端持有。回调返回之后它就失效了（会被释放），要留什么
 *    自己在回调里拷走。
 *  * httpx_cancel() 之后回调**仍会**被调用一次，status == HTTPX_ERR_ABORTED。
 *  * httpx_client_free() 会等后台线程退出，之后所有资源释放。**还没回调的
 *    请求被静默丢弃**，不会回调 —— 想拿到通知就先 httpx_cancel + pump 一次。
 * ==========================================================================*/
#ifndef HTTPX_H
#define HTTPX_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------------
 * 返回码
 * --------------------------------------------------------------------------*/
typedef enum httpx_status {
    HTTPX_OK = 0,        /* 传输完成，报文已收全（HTTP 4xx/5xx 也算 OK，看 http_status） */
    HTTPX_ERR_INIT,      /* curl_global_init 或线程/句柄创建失败 */
    HTTPX_ERR_URL,       /* URL 不合法（curl 在 setopt 阶段就拒了） */
    HTTPX_ERR_CONNECT,   /* 连不上：DNS、拒绝连接、证书校验失败都在这一类 */
    HTTPX_ERR_TIMEOUT,   /* 超过 timeout_ms / connect_timeout_ms */
    HTTPX_ERR_TOO_LARGE, /* 响应体或响应头超过 max_body / max_head */
    HTTPX_ERR_WRITE,     /* 写回调返回 0（本地内存不够） */
    HTTPX_ERR_ABORTED,   /* 被 httpx_cancel 或客户端关闭中止 */
    HTTPX_ERR_CURL       /* 其它 curl 错误，看 result.curl_rc / result.err */
} httpx_status;

/* ----------------------------------------------------------------------------
 * 一次请求的结果。**只在回调期间有效**，不要存起来。
 * --------------------------------------------------------------------------*/
typedef struct httpx_result {
    int     status;       /* httpx_status */
    long    http_status;  /* 200 / 404 …；没拿到响应头时为 0 */
    int     curl_rc;      /* CURLE_*，排查用；成功是 0 */

    /* 人类可读的错误说明（成功时是空串）。内嵌，不涉及额外释放。 */
    char    err[256];

    /* 响应体。二进制安全，可能含 0 字节，别当 C 字符串用。 */
    const char *body;
    size_t      body_len;

    /* 原始响应头（不含请求头），形如 "HTTP/1.1 200 OK\r\nServer: …\r\n\r\n"。
     * 有跳转时是**最后一次**响应的头。原样保留，没做解析 —— 要取某个字段
     * 自己按 "\r\n" 切，注意头名大小写不敏感。 */
    const char *heads;
    size_t      heads_len;

    /* 建连耗时（毫秒，含 TLS 握手；connect_only 测速时有效，未知为 0）。 */
    double      connect_ms;
} httpx_result;

/* ----------------------------------------------------------------------------
 * 请求参数。字段全部为 0 就是"GET url，30 秒超时，跟随 5 次跳转，校验证书"。
 * 字符串/数组都在 httpx_request() 里**拷贝一份**，调用返回后即可释放。
 * --------------------------------------------------------------------------*/
/* 可选的下载进度回调。**在 uv 线程调用**：只许做原子写/投消息这类轻量动作，
 * 不许碰 UI、不许阻塞。dltotal 可能为 0（服务器没给 Content-Length）。
 * NULL = 不报告进度（默认，既有调用方零影响）。 */
typedef void (*httpx_progress_fn)(void *user, long long dltotal, long long dlnow);

/* 可选的流式接收回调。**在 uv 线程调用**：数据块到达即交付，不再进内存
 * body_buf。返回非 0 继续，返回 0 中止传输（结果 status 为 HTTPX_ERR_WRITE）。
 * 与 progress 一样，NULL = 不启用（默认，既有调用方零影响）。 */
typedef int (*httpx_sink_fn)(void *user, const char *data, size_t len);

typedef struct httpx_opts {
    const char  *url;        /* 必填。http:// 或 https:// */

    /* 方法。NULL 等价 "GET"。给了 body 但没给 method 时按 "POST" 处理。 */
    const char  *method;

    /* 请求体。body_len 为 0 且 body 非 NULL 时按 strlen 算。 */
    const char  *body;
    size_t       body_len;

    /* 请求头，形如 {"Content-Type: application/json", "X-Token: abc", NULL}。
     * 不用以 NULL 结尾也可以，但下面这个计数得对。 */
    const char **headers;
    int          nheaders;

    /* 总超时（毫秒），含连接、TLS 握手、等响应。0 = 30000。
     * 想只限制连接阶段，用 connect_timeout_ms。 */
    long         timeout_ms;
    long         connect_timeout_ms;   /* 0 = 10000 */

    int          follow;               /* 跟随 3xx。默认（0 时）跟随 */
    int          max_redirects;        /* 默认 5 */
    int          verify;               /* 校验 TLS 证书与主机名。默认（0 时）校验；
                                        * 要跳过就先显式设 verify = 0 且 follow 用默认值
                                        * ——见下面的 httpx_opts_default() */

    /* 上限，防一个 2 GB 的响应把内存吃光。0 = 默认（体 8 MiB、头 64 KiB）。 */
    size_t       max_body;
    size_t       max_head;

    const char  *user_agent;           /* NULL = "CIMTools/1.0" */

    httpx_progress_fn progress;        /* 可选进度回调，见上 */
    void             *progress_user;

    httpx_sink_fn     sink;            /* 可选流式接收，见上；给了就不缓存 body */
    void             *sink_user;

    /* 覆盖 DNS：条目形如 "host:port:ip"（CURLOPT_RESOLVE）。用于优选 IP 直连。 */
    const char      **resolve;
    int               nresolve;
    int               connect_only;    /* 只建连接不传 HTTP（TCP 测速用） */
} httpx_opts;

/* 把 opts 填成默认值（全部字段 0 其实也等价，但 follow / verify 的 0 有歧义，
 * 想要"不跟随/不校验"就必须走这个函数再改字段）。 */
void httpx_opts_default(httpx_opts *o);

/* ----------------------------------------------------------------------------
 * 宿主钩子。都可为空。
 * --------------------------------------------------------------------------*/
typedef struct httpx_host {
    void *user;

    /* 后台线程把结果放进完成队列后调用一次。宿主在这里 PostMessage 一个
     * 空消息 / 调 cui_invalidate，让主循环赶紧跑一帧去 httpx_client_pump。
     * 不实现也能工作，只是结果要等下一次自然重绘才送到。 */
    void (*wake)(void *user);

    /* 诊断日志。后台线程调，主要给 socket / timer 异常用，量很小。 */
    void (*log)(void *user, const char *msg, size_t len);
} httpx_host;

typedef struct httpx_client httpx_client;
typedef struct httpx_req    httpx_req;

/* 完成回调。user 就是 httpx_request 的最后一个参数。
 * **回调返回后 req 会被释放**，res 里的指针也一样。 */
typedef void (*httpx_done_fn)(void *user, httpx_req *req, const httpx_result *res);

/* ----------------------------------------------------------------------------
 * 客户端
 * --------------------------------------------------------------------------*/

/* 建客户端并**立刻**起后台线程（内部会等 curl_multi_init 完成才返回，所以
 * 返回的句柄随时可以发请求）。失败返回 NULL。host 可为 NULL。 */
httpx_client *httpx_client_new(const httpx_host *host);

/* 把已经完成的请求逐条回调出去。**非阻塞**，没有活儿就立刻返回。
 * 必须在本线程（创建线程）每帧调一次。返回本次回调了几条。 */
int httpx_client_pump(httpx_client *c);

/* 还没回调出去的请求数（含已排队未开始的）。 */
size_t httpx_client_pending(httpx_client *c);

/* 停线程、清资源。内部会先把在途请求全部中止。可传 NULL。 */
void httpx_client_free(httpx_client *c);

/* ----------------------------------------------------------------------------
 * 请求
 * --------------------------------------------------------------------------*/

/* 提交一个请求。返回的句柄只用于 httpx_cancel，不要拿它做别的。
 * 参数不合法（url 为空、客户端已停）时返回 NULL 并**不会**回调。 */
httpx_req *httpx_request(httpx_client *c, const httpx_opts *opts,
                         httpx_done_fn done, void *user);

/* 两个最常用的简写。 */
httpx_req *httpx_get(httpx_client *c, const char *url,
                     httpx_done_fn done, void *user);
httpx_req *httpx_post(httpx_client *c, const char *url,
                      const char *body, size_t body_len, const char *content_type,
                      httpx_done_fn done, void *user);

/* 取消。回调仍会来一次（HTTPX_ERR_ABORTED），除非整只客户端已经 free。
 * 重复取消、取消已完成的请求都是空操作。 */
void httpx_cancel(httpx_req *req);

/* ----------------------------------------------------------------------------
 * WebSocket 会话（RFC 6455，ws:// / wss://）
 * ----------------------------------------------------------------------------
 *  与一次性 HTTP 请求不同，WebSocket 是长连接：open 之后在后台线程完成握手，
 *  之后通过事件回调持续交付 OPEN / TEXT / BINARY / CLOSED。事件回调在
 *  httpx_client_pump()（创建线程）里执行，与 HTTP 完成回调同一线程，可以安全
 *  操作 UI。每个分片（chunk）一次事件：message_start / message_done 标记逻辑
 *  消息的首尾，more_fragments 表示后续还有分片。发送接口只入队，拷贝数据，
 *  在后台线程按 libcurl 的 CURLE_AGAIN 约定重试；关闭时自动发 Close 帧。
 *  会话对象由 client 持有，CLOSED 事件之后再引用它即可视为失效。
 * --------------------------------------------------------------------------*/
typedef enum httpx_ws_event_type {
    HTTPX_WS_EV_OPEN = 1,     /* 握手成功；data = 响应头原文 */
    HTTPX_WS_EV_TEXT,         /* 收到文本数据（可能是分片） */
    HTTPX_WS_EV_BINARY,       /* 收到二进制数据（可能是分片） */
    HTTPX_WS_EV_CLOSED        /* 会话结束（正常关闭或错误），之后不再有事件 */
} httpx_ws_event_type;

typedef struct httpx_ws_event {
    int     type;             /* httpx_ws_event_type */
    int     status;           /* OPEN: HTTPX_OK；CLOSED: HTTPX_OK 或 HTTPX_ERR_* */
    long    http_status;      /* 握手响应码（成功为 101，失败如 403） */
    int     close_code;       /* CLOSED：Close 帧状态码；未知为 0 */
    const char *data;         /* OPEN: 响应头；TEXT/BINARY: 数据块；其余为空 */
    size_t  data_len;
    int     message_start;    /* TEXT/BINARY：逻辑消息第一块 */
    int     message_done;     /* TEXT/BINARY：逻辑消息最后一块 */
    int     more_fragments;   /* TEXT/BINARY：当前帧之后还有分片（CURLWS_CONT） */
    char    close_reason[128];/* CLOSED：Close 帧附带的原因文本 */
    char    err[256];         /* CLOSED 的错误说明（正常关闭为空） */
} httpx_ws_event;

typedef struct httpx_ws httpx_ws;
typedef void (*httpx_ws_event_fn)(void *user, httpx_ws *ws, const httpx_ws_event *ev);

typedef struct httpx_ws_opts {
    const char *url;          /* 必填，ws:// 或 wss:// */
    const char **headers;     /* 握手附加请求头（认证/子协议等） */
    int         nheaders;
    int         verify;       /* 校验 TLS 证书；用 httpx_ws_opts_default 初始化 */
    long        timeout_ms;   /* 握手总超时（含 DNS/TLS/Upgrade），默认 30000 */
    long        connect_timeout_ms; /* 连接超时，默认 10000 */
    const char *user_agent;   /* NULL = "CIMTools/1.0" */
} httpx_ws_opts;

void httpx_ws_opts_default(httpx_ws_opts *o);

/* 新建并开始异步握手；返回句柄用于 send/close，失败返回 NULL。 */
httpx_ws *httpx_ws_open(httpx_client *c, const httpx_ws_opts *o,
                        httpx_ws_event_fn cb, void *user);

/* 入队一条消息；返回 1 已入队，0 失败（会话已关闭/内存不足）。 */
int httpx_ws_send_text(httpx_ws *ws, const char *data, size_t len);
int httpx_ws_send_binary(httpx_ws *ws, const void *data, size_t len);
int httpx_ws_send_ping(httpx_ws *ws, const void *data, size_t len);

/* 请求关闭：发送 Close 帧（code + reason），等待对端/超时后产生 CLOSED 事件。
 * 握手尚未完成时直接取消并产生 CLOSED 事件。可重复调用。 */
void httpx_ws_close(httpx_ws *ws, int code, const char *reason);

/* ----------------------------------------------------------------------------
 * 版本信息
 * --------------------------------------------------------------------------*/
const char *httpx_version(void);          /* "httpx/1.0 libcurl/8.24.0 libuv/1.53.0" */

#ifdef __cplusplus
}
#endif

#endif /* HTTPX_H */
