/* ============================================================================
 *  curl/ext/httpx_internal.h —— httpx 的内部结构，外部不要 include
 * ----------------------------------------------------------------------------
 *  这一层有四个 .c：httpx_client.c（线程与队列）、httpx_multi.c（socket /
 *  timer 回调与 uv_poll 生命周期）、httpx_request.c（一次性 HTTP：建 easy handle、
 *  收数据）、httpx_ws.c（持久 WebSocket：connect-only 握手、uv_poll 驱动收发）。
 *  拆开是为了让"跨线程"和"同线程"两半各自看得清。
 * ==========================================================================*/
#ifndef HTTPX_INTERNAL_H
#define HTTPX_INTERNAL_H

#include <curl/curl.h>
#include <uv.h>

#include "httpx.h"

/* ---- 默认值 -------------------------------------------------------------- */
#define HTTPX_TIMEOUT_MS        30000L
#define HTTPX_CONNECT_TIMEOUT   10000L
#define HTTPX_MAX_REDIRECTS     5
#define HTTPX_MAX_BODY_DEF      (8u * 1024u * 1024u)   /* 8 MiB */
#define HTTPX_MAX_HEAD_DEF      (64u * 1024u)          /* 64 KiB */
#define HTTPX_MAX_CONNECTIONS   16L
#define HTTPX_UA_DEF            "CIMTools/1.0"
#define HTTPX_LOW_SPEED_BPS     1024L      /* 低于 1 KB/s 且持续 30 秒算超时 */
#define HTTPX_LOW_SPEED_SEC     30L
#define HTTPX_WS_TIMEOUT_MS     30000L     /* WS 握手总超时 */
#define HTTPX_WS_CONNECT_MS     10000L     /* WS 连接超时 */
#define HTTPX_WS_CLOSE_WAIT_MS  600        /* 发 Close 帧/等对端关闭的宽限时间 */

/* 对象类型：挂在 easy handle 的 CURLOPT_PRIVATE 上，完成回调里区分请求/WS */
enum { HTTPX_OBJ_REQ = 0x485251, HTTPX_OBJ_WS = 0x485257 };

/* ---- 可增长缓冲（二进制安全） -------------------------------------------- */
typedef struct hbuf {
    char  *p;
    size_t len;
    size_t cap;
} hbuf;

/* 追加；超过 limit 返回 0（调用方据此中止传输）。成功返回 1。 */
int  hbuf_add(hbuf *b, const void *data, size_t n, size_t limit);
void hbuf_free(hbuf *b);

/* ---- 排队给后台线程的作业 ------------------------------------------------ */
typedef enum {
    HTTPX_JOB_ADD = 1,     /* 建 easy handle 并挂到 multi */
    HTTPX_JOB_CANCEL = 2,  /* 从 multi 摘掉并清 easy */
    HTTPX_JOB_STOP = 3,    /* 停机：清干净所有在途请求后 uv_stop */
    HTTPX_JOB_WS_OPEN = 4, /* 建立 WS easy 并开始握手 */
    HTTPX_JOB_WS_SEND = 5, /* 入队一帧（data 为拷贝的负载，flags 为 CURLWS_*） */
    HTTPX_JOB_WS_CLOSE = 6 /* 请求关闭（data 为 Close 负载：2 字节码 + 原因） */
} httpx_job_kind;

typedef struct httpx_job {
    struct httpx_job *next;
    int               kind;
    httpx_req        *req;
    httpx_ws         *ws;
    void             *data;    /* WS_SEND/WS_CLOSE 的负载拷贝（作业销毁时要 free） */
    size_t            len;
    int               flags;
} httpx_job;

/* ---- 后台线程交给前台的一条完成记录 -------------------------------------- */
typedef struct httpx_done_slot {
    struct httpx_done_slot *next;
    httpx_req              *req;
    httpx_result            res;      /* body / heads 指向 req 的缓冲 */
} httpx_done_slot;

/* ---- 一个被 uv_poll 盯着的 socket ---------------------------------------- */
/* 用 curl_multi_assign 挂到 socket 上，所以 socket 回调里 O(1) 就能拿到，
 * 不用自己维护 fd 表（Windows 的 curl_socket_t 是 SOCKET，值域很大）。 */
typedef struct httpx_poll {
    uv_poll_t     handle;
    httpx_client *client;
    curl_socket_t sock;
    unsigned int  events;    /* 当前 uv_poll_start 的事件位 */
    int           closed;    /* uv_close 已经叫过，close_cb 之后整块 free */
} httpx_poll;

/* ---- WebSocket 会话 ------------------------------------------------------ */
typedef struct httpx_ws_out {
    struct httpx_ws_out *next;
    char   *buf;
    size_t  len;
    size_t  off;             /* 已交给 curl 的字节数（CURLE_OK 后推进） */
    unsigned int flags;      /* CURLWS_TEXT / BINARY / PING / CLOSE */
} httpx_ws_out;

typedef struct httpx_ws_evslot {
    struct httpx_ws_evslot *next;
    httpx_ws       *ws;
    httpx_ws_event  ev;
    char           *data;    /* 事件负载副本（OPEN 响应头 / 帧数据） */
} httpx_ws_evslot;

typedef enum {
    HTTPX_WS_STATE_INIT = 0, /* 已创建、等后台处理 OPEN 作业 */
    HTTPX_WS_STATE_HANDSHAKE,
    HTTPX_WS_STATE_OPEN,
    HTTPX_WS_STATE_CLOSING,
    HTTPX_WS_STATE_CLOSED
} httpx_ws_state;

struct httpx_ws {
    int           kind;      /* HTTPX_OBJ_WS（必须放首位，供 CURLOPT_PRIVATE 区分） */
    httpx_client *client;    /* 只读 */
    httpx_ws_event_fn cb;
    void         *user;

    /* 前台拷贝、后台只读 */
    char   *url;
    char   *ua;
    char  **headers;
    int     nheaders;
    int     verify;
    long    timeout_ms;
    long    connect_timeout_ms;

    /* 仅后台线程读写 */
    CURL              *easy;
    struct curl_slist *slist;
    curl_socket_t      sock;
    uv_poll_t          poll;
    uv_timer_t         timer;
    int                poll_init, poll_closing, poll_events;
    int                timer_init, timer_closing;
    int                state;         /* httpx_ws_state */
    int                in_active;     /* 是否挂在 client->ws_active 上 */
    httpx_ws_out      *out_head, *out_tail;
    int                rx_open;       /* 正在收一条逻辑消息的后续分片 */
    int                close_code;
    char               close_reason[128];
    int                handshake_status;
    char               curl_err[CURL_ERROR_SIZE];
    hbuf               head_buf;      /* 握手响应头 */
    ULONGLONG          opened_ms;

    httpx_ws          *active_next;   /* client->ws_active（后台线程） */
    httpx_ws          *all_next;      /* client->ws_all（创建线程/销毁时） */
};

/* ---- 请求 ---------------------------------------------------------------- */
struct httpx_req {
    int           kind;      /* HTTPX_OBJ_REQ（必须放首位） */
    httpx_client *client;    /* 只读 */
    httpx_done_fn done;
    void         *user;

    /* 以下字段在提交时一次填好，后台线程只读 */
    char   *method;
    char   *url;
    char   *ua;
    char   *body;
    size_t  body_len;
    char  **headers;
    int     nheaders;
    long    timeout_ms;
    long    connect_timeout_ms;
    int     follow;
    int     max_redirects;
    int     verify;
    size_t  max_body;
    size_t  max_head;
    httpx_progress_fn progress;   /* 可选，uv 线程调用 */
    void             *progress_user;
    httpx_sink_fn     sink;       /* 可选，uv 线程调用；给了就不进 body_buf */
    void             *sink_user;
    char             **resolve;   /* CURLOPT_RESOLVE 条目（已拷贝） */
    int                nresolve;
    int                connect_only;

    /* 只有后台线程读写 */
    CURL              *easy;
    struct curl_slist *slist;        /* 请求头，easy 销毁之后才 free */
    struct curl_slist *resolve_slist;
    struct httpx_req  *prev, *next;  /* client->active 链 */
    hbuf               body_buf;
    hbuf               head_buf;
    char               curl_err[CURL_ERROR_SIZE];
    long               http_status;
    int                curl_rc;
    int                overflow;     /* 触到 max_body / max_head 上限 */
    int                finished;     /* 已经 push_done 过，别再碰 */
    double             connect_ms;   /* check_done 里取，easy 释放后仍可用 */

    /* 前台写、后台读：取消标志。用 volatile 够用 —— 后台每个传输步都会看它，
     * 最坏情况晚一步才发现，不影响正确性（真正的移除走作业队列）。 */
    volatile int cancelled;
};

/* ---- 客户端 -------------------------------------------------------------- */
struct httpx_client {
    httpx_host host;

    uv_loop_t   loop;
    uv_async_t  async;
    uv_timer_t  timer;
    uv_thread_t thread;
    int         thread_started;

    /* 仅后台线程 */
    CURL     *multi;
    httpx_req *active;      /* 在途请求双向链 */
    int       running;

    /* 跨线程：作业队列 + 完成队列 + 待办计数，都由 mu 保护 */
    uv_mutex_t       mu;
    uv_cond_t        cv;
    int              ready;        /* multi 建好了 */
    httpx_job       *job_head, *job_tail;
    httpx_done_slot *done_head, *done_tail;
    size_t           pending;
    int              want_stop;
    int              stop_done;    /* 后台线程已经退出 */

    /* WebSocket：ws_active 仅后台线程维护；ws_all 仅创建线程（open/free）维护；
     * ev_* 由 mu 保护（后台线程生产、pump 消费）。 */
    httpx_ws        *ws_active;
    httpx_ws        *ws_all;
    httpx_ws_evslot *ev_head, *ev_tail;
};

/* ---- 三个 .c 之间的内部接口 ---------------------------------------------- */

/* httpx_client.c */
void httpx_log(httpx_client *c, const char *fmt, ...);
void httpx_push_done(httpx_client *c, httpx_req *req);   /* 后台线程调用 */
int  httpx_submit(httpx_client *c, httpx_req *r);        /* 前台：入队 + 计数 + 唤醒 */
int  httpx_submit_cancel(httpx_client *c, httpx_req *r); /* 前台：取消入队 */
int  httpx_submit_ws(httpx_client *c, int kind, httpx_ws *ws,
                     void *data, size_t len, int flags);  /* 前台：WS 作业入队 */
void httpx_ws_push_event(httpx_client *c, httpx_ws *ws, const httpx_ws_event *ev,
                         const void *data, size_t len);   /* 后台线程：事件入队 */
int  httpx_global_init(void);
void httpx_global_cleanup(void);

/* httpx_multi.c */
void httpx_multi_setup(httpx_client *c);       /* 后台线程：建 multi + 装回调 */
void httpx_multi_teardown(httpx_client *c);    /* 后台线程：摘光 easy + cleanup */
void httpx_multi_add(httpx_client *c, httpx_req *r);      /* 后台线程 */
void httpx_multi_remove(httpx_client *c, httpx_req *r);   /* 后台线程 */
void httpx_poll_close_cb(uv_handle_t *h);      /* uv_poll 唯一的 free 点 */
void httpx_multi_kick(httpx_client *c);        /* 后台：踢一脚 multi 推动新添加的 easy */

/* httpx_ws.c */
void httpx_ws_worker_open(httpx_client *c, httpx_ws *ws);
void httpx_ws_worker_send(httpx_client *c, httpx_ws *ws, void *data, size_t len, int flags);
void httpx_ws_worker_close(httpx_client *c, httpx_ws *ws, void *data, size_t len);
void httpx_ws_handshake_done(httpx_client *c, httpx_ws *ws, int curl_rc);
void httpx_ws_teardown(httpx_client *c);       /* 后台线程收尾：清所有 WS 会话 */
void httpx_ws_free_all(httpx_client *c);       /* 前台销毁：释放 ws 对象与残留事件 */
void httpx_ws_free_job_data(httpx_job *j);     /* 丢弃作业时释放 WS 负载 */

/* httpx_request.c */
int  httpx_req_build(httpx_client *c, httpx_req *r);  /* 后台线程：建 easy 并挂上 */
void httpx_req_free(httpx_req *r);
void httpx_req_fill_result(httpx_req *r, httpx_result *res, int status);

#endif /* HTTPX_INTERNAL_H */
