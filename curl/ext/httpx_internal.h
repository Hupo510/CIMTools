/* ============================================================================
 *  curl/ext/httpx_internal.h —— httpx 的内部结构，外部不要 include
 * ----------------------------------------------------------------------------
 *  这一层只有三个 .c：httpx_client.c（线程与队列）、httpx_multi.c（socket /
 *  timer 回调与 uv_poll 生命周期）、httpx_request.c（建 easy handle、收数据）。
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
    HTTPX_JOB_STOP = 3     /* 停机：清干净所有在途请求后 uv_stop */
} httpx_job_kind;

typedef struct httpx_job {
    struct httpx_job *next;
    int               kind;
    httpx_req        *req;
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

/* ---- 请求 ---------------------------------------------------------------- */
struct httpx_req {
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

    /* 只有后台线程读写 */
    CURL              *easy;
    struct curl_slist *slist;        /* 请求头，easy 销毁之后才 free */
    struct httpx_req  *prev, *next;  /* client->active 链 */
    hbuf               body_buf;
    hbuf               head_buf;
    char               curl_err[CURL_ERROR_SIZE];
    long               http_status;
    int                curl_rc;
    int                overflow;     /* 触到 max_body / max_head 上限 */
    int                finished;     /* 已经 push_done 过，别再碰 */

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
};

/* ---- 三个 .c 之间的内部接口 ---------------------------------------------- */

/* httpx_client.c */
void httpx_log(httpx_client *c, const char *fmt, ...);
void httpx_push_done(httpx_client *c, httpx_req *req);   /* 后台线程调用 */
int  httpx_submit(httpx_client *c, httpx_req *r);        /* 前台：入队 + 计数 + 唤醒 */
int  httpx_submit_cancel(httpx_client *c, httpx_req *r); /* 前台：取消入队 */
int  httpx_global_init(void);
void httpx_global_cleanup(void);

/* httpx_multi.c */
void httpx_multi_setup(httpx_client *c);       /* 后台线程：建 multi + 装回调 */
void httpx_multi_teardown(httpx_client *c);    /* 后台线程：摘光 easy + cleanup */
void httpx_multi_add(httpx_client *c, httpx_req *r);      /* 后台线程 */
void httpx_multi_remove(httpx_client *c, httpx_req *r);   /* 后台线程 */
void httpx_poll_close_cb(uv_handle_t *h);      /* uv_poll 唯一的 free 点 */

/* httpx_request.c */
int  httpx_req_build(httpx_client *c, httpx_req *r);  /* 后台线程：建 easy 并挂上 */
void httpx_req_free(httpx_req *r);
void httpx_req_fill_result(httpx_req *r, httpx_result *res, int status);

#endif /* HTTPX_INTERNAL_H */
