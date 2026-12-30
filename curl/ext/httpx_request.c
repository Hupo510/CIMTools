/* ============================================================================
 *  curl/ext/httpx_request.c —— 请求对象：构造、setopt、收数据、出结果
 * ----------------------------------------------------------------------------
 *  这里的所有函数都跑在**后台线程**上（httpx_request / httpx_cancel 除外，
 *  它们只做拷贝入队，一个 curl 函数都不碰）。
 *
 *  两个容易踩的点
 *  -------------
 *  1. CURLOPT_PRIVATE 存的是 httpx_req*，完成时用 CURLINFO_PRIVATE 取回来。
 *     别改成全局表 —— 这张表在多线程下就是灾难。
 *  2. 写回调返回 0 会让 curl 报 CURLE_WRITE_ERROR。我们用它来掐断超大响应，
 *     并在 req->overflow 上留痕，好把错误翻译成"超过上限"而不是"写失败"。
 * ==========================================================================*/
#include "httpx_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------------------
 * 小工具
 * --------------------------------------------------------------------------*/
static char *dupstr(const char *s) {
    size_t n;
    char *p;
    if (!s) return NULL;
    n = strlen(s);
    p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

int hbuf_add(hbuf *b, const void *data, size_t n, size_t limit) {
    size_t need;
    if (n == 0) return 1;
    need = b->len + n;
    if (need < b->len) return 0;              /* 回绕 */
    if (need > limit) return 0;
    if (need + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        char *np;
        while (cap < need + 1) {
            size_t next = cap + cap / 2 + 64;
            if (next <= cap) return 0;
            cap = next;
        }
        np = (char *)realloc(b->p, cap);
        if (!np) return 0;
        b->p = np;
        b->cap = cap;
    }
    memcpy(b->p + b->len, data, n);
    b->len = need;
    b->p[b->len] = '\0';                      /* 方便当 C 字符串看；二进制安全不靠它 */
    return 1;
}

void hbuf_free(hbuf *b) {
    if (!b) return;
    free(b->p);
    b->p = NULL;
    b->len = b->cap = 0;
}

/* ----------------------------------------------------------------------------
 * 传输回调
 * --------------------------------------------------------------------------*/
static size_t on_write(char *ptr, size_t size, size_t nmemb, void *userp) {
    httpx_req *r = (httpx_req *)userp;
    size_t n = size * nmemb;
    if (r->sink)
        return r->sink(r->sink_user, ptr, n) ? n : 0;
    if (!hbuf_add(&r->body_buf, ptr, n, r->max_body)) {
        r->overflow = 1;
        return 0;                             /* → CURLE_WRITE_ERROR */
    }
    return n;
}

static size_t on_header(char *ptr, size_t size, size_t nmemb, void *userp) {
    httpx_req *r = (httpx_req *)userp;
    size_t n = size * nmemb;

    /* 1xx 的 "HTTP/1.1 100 Continue" 和跟随跳转时的新响应都会再来一段状态行。
     * 我们只留最后一段：见到新的状态行就把上一段丢掉。 */
    if (n >= 5 && memcmp(ptr, "HTTP/", 5) == 0) r->head_buf.len = 0;

    if (!hbuf_add(&r->head_buf, ptr, n, r->max_head)) {
        r->overflow = 1;
        return 0;
    }
    return n;
}

/* 取消：前台把 cancelled 置起来，这里每个传输步都会被问一次，问到就中止。
 * 返回非 0 → curl 报 CURLE_ABORTED_BY_CALLBACK。
 * 顺带把下载进度报给可选回调（uv 线程，调用方自行保证线程安全）。 */
static int on_xferinfo(void *userp, curl_off_t dltotal, curl_off_t dlnow,
                       curl_off_t ultotal, curl_off_t ulnow) {
    httpx_req *r = (httpx_req *)userp;
    (void)ultotal; (void)ulnow;
    if (r->progress) r->progress(r->progress_user, (long long)dltotal, (long long)dlnow);
    return r->cancelled ? 1 : 0;
}

/* ----------------------------------------------------------------------------
 * 建 easy handle（后台线程）
 * --------------------------------------------------------------------------*/
int httpx_req_build(httpx_client *c, httpx_req *r) {
    CURL *e = curl_easy_init();
    CURLcode rc;

    if (!e) {
        snprintf(r->curl_err, sizeof r->curl_err, "curl_easy_init 失败");
        r->curl_rc = (int)CURLE_FAILED_INIT;
        return 0;
    }
    r->easy = e;

#define SETOPT(opt, val) do { \
        CURLcode _rc = curl_easy_setopt(e, (opt), (val)); \
        if (_rc != CURLE_OK) { \
            snprintf(r->curl_err, sizeof r->curl_err, "%s 设置失败：%s", #opt, \
                     curl_easy_strerror(_rc)); \
            r->curl_rc = (int)_rc; \
            curl_easy_cleanup(e); r->easy = NULL; return 0; \
        } \
    } while (0)

    SETOPT(CURLOPT_URL, r->url);

    /* 方法 */
    if (!r->method || !r->method[0] || !strcmp(r->method, "GET")) {
        SETOPT(CURLOPT_HTTPGET, 1L);
        if (r->body) SETOPT(CURLOPT_POSTFIELDS, r->body);   /* GET 带体，少见但要支持 */
    } else if (!strcmp(r->method, "POST")) {
        SETOPT(CURLOPT_POST, 1L);
    } else if (!strcmp(r->method, "HEAD")) {
        SETOPT(CURLOPT_NOBODY, 1L);
    } else {
        SETOPT(CURLOPT_CUSTOMREQUEST, r->method);
    }
    if (r->body) {
        SETOPT(CURLOPT_POSTFIELDS, r->body);
        SETOPT(CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)r->body_len);
    }

    /* 头。注意 slist 要在 easy 销毁之后才 free，挂在 req 上，_req_free 收尾。
     * 每次 append 都要检查：返回 NULL 表示分配失败（原链表仍然有效），直接接着
     * 赋回 sl 会把原链表头丢掉——既泄漏旧节点，又把之前设的头全弄没。 */
    {
        struct curl_slist *sl = NULL, *next;
        int i, ok = 1;
        if (r->body) {                                       /* 关掉 100-continue 等待 */
            next = curl_slist_append(sl, "Expect:");
            if (next) sl = next; else ok = 0;
        }
        for (i = 0; ok && i < r->nheaders; i++) {
            next = curl_slist_append(sl, r->headers[i]);
            if (next) sl = next; else ok = 0;
        }
        if (!ok) {
            if (sl) curl_slist_free_all(sl);
            snprintf(r->curl_err, sizeof r->curl_err, "请求头内存不足");
            r->curl_rc = (int)CURLE_OUT_OF_MEMORY;
            curl_easy_cleanup(e);
            r->easy = NULL;
            return 0;
        }
        if (sl) {
            r->slist = sl;                                   /* 先挂到 req：SETOPT 失败清理时也不会漏 */
            SETOPT(CURLOPT_HTTPHEADER, sl);
        }
    }

    /* DNS 覆盖（host:port:ip）。必须在 easy 建好之后、传输开始之前设。 */
    if (r->nresolve > 0) {
        struct curl_slist *rl = NULL;
        int ok = 1, i;
        for (i = 0; i < r->nresolve; i++) {
            struct curl_slist *next = curl_slist_append(rl, r->resolve[i]);
            if (next) rl = next; else ok = 0;
        }
        if (!ok) {
            if (rl) curl_slist_free_all(rl);
            snprintf(r->curl_err, sizeof r->curl_err, "DNS 覆盖表内存不足");
            r->curl_rc = (int)CURLE_OUT_OF_MEMORY;
            curl_easy_cleanup(e);
            r->easy = NULL;
            return 0;
        }
        r->resolve_slist = rl;
        SETOPT(CURLOPT_RESOLVE, rl);
    }
    if (r->connect_only) SETOPT(CURLOPT_CONNECT_ONLY, 1L);

    /* 超时。NOSIGNAL 必须开：multi + 多线程下 curl 不能碰 SIGALRM。 */
    SETOPT(CURLOPT_NOSIGNAL, 1L);
    SETOPT(CURLOPT_TIMEOUT_MS, r->timeout_ms);
    SETOPT(CURLOPT_CONNECTTIMEOUT_MS, r->connect_timeout_ms);
    SETOPT(CURLOPT_LOW_SPEED_LIMIT, HTTPX_LOW_SPEED_BPS);
    SETOPT(CURLOPT_LOW_SPEED_TIME, HTTPX_LOW_SPEED_SEC);
    SETOPT(CURLOPT_TCP_KEEPALIVE, 1L);

    /* 跳转 */
    SETOPT(CURLOPT_FOLLOWLOCATION, r->follow ? 1L : 0L);
    SETOPT(CURLOPT_MAXREDIRS, (long)r->max_redirects);

    /* TLS：Schannel 直接用 Windows 证书库，不用随包带 CA 文件。 */
    SETOPT(CURLOPT_SSL_VERIFYPEER, r->verify ? 1L : 0L);
    SETOPT(CURLOPT_SSL_VERIFYHOST, r->verify ? 2L : 0L);
    if (r->verify)
        SETOPT(CURLOPT_SSL_OPTIONS,
               (long)(CURLSSLOPT_NATIVE_CA | CURLSSLOPT_REVOKE_BEST_EFFORT));

    SETOPT(CURLOPT_USERAGENT, r->ua);
    SETOPT(CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);

    /* 收数据 */
    SETOPT(CURLOPT_WRITEFUNCTION, on_write);
    SETOPT(CURLOPT_WRITEDATA, r);
    SETOPT(CURLOPT_HEADERFUNCTION, on_header);
    SETOPT(CURLOPT_HEADERDATA, r);
    SETOPT(CURLOPT_XFERINFOFUNCTION, on_xferinfo);
    SETOPT(CURLOPT_XFERINFODATA, r);
    SETOPT(CURLOPT_NOPROGRESS, 0L);

    SETOPT(CURLOPT_ERRORBUFFER, r->curl_err);
    SETOPT(CURLOPT_PRIVATE, r);

#undef SETOPT

    rc = CURLE_OK;
    (void)rc;
    return 1;
}

/* ----------------------------------------------------------------------------
 * 把 curl 的返回码翻译成我们的结果（后台线程）
 * --------------------------------------------------------------------------*/
void httpx_req_fill_result(httpx_req *r, httpx_result *res, int status) {
    memset(res, 0, sizeof *res);

    if (status == HTTPX_OK && r->curl_rc != (int)CURLE_OK) {
        switch (r->curl_rc) {
        case CURLE_UNSUPPORTED_PROTOCOL:
        case CURLE_URL_MALFORMAT:
            status = HTTPX_ERR_URL;
            break;
        case CURLE_COULDNT_RESOLVE_HOST:
        case CURLE_COULDNT_RESOLVE_PROXY:
        case CURLE_COULDNT_CONNECT:
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_PEER_FAILED_VERIFICATION:
        case CURLE_SSL_CACERT_BADFILE:
        case CURLE_SSL_CERTPROBLEM:
        case CURLE_SSL_CIPHER:
        case CURLE_SSL_ENGINE_NOTFOUND:
        case CURLE_SSL_ENGINE_SETFAILED:
        case CURLE_SSL_ISSUER_ERROR:
        case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
        case CURLE_USE_SSL_FAILED:
            status = HTTPX_ERR_CONNECT;
            break;
        case CURLE_OPERATION_TIMEDOUT:
            status = HTTPX_ERR_TIMEOUT;
            break;
        case CURLE_ABORTED_BY_CALLBACK:
            status = HTTPX_ERR_ABORTED;
            break;
        case CURLE_WRITE_ERROR:
            status = r->overflow ? HTTPX_ERR_TOO_LARGE : HTTPX_ERR_WRITE;
            break;
        case CURLE_TOO_MANY_REDIRECTS:
            status = HTTPX_ERR_CURL;
            break;
        default:
            status = HTTPX_ERR_CURL;
            break;
        }
    }

    res->status      = status;
    res->http_status = r->http_status;
    res->curl_rc     = r->curl_rc;
    res->body        = r->body_buf.p ? r->body_buf.p : "";
    res->body_len    = r->body_buf.len;
    res->heads       = r->head_buf.p ? r->head_buf.p : "";
    res->heads_len   = r->head_buf.len;
    res->connect_ms = r->connect_ms;

    if (status == HTTPX_OK) {
        res->err[0] = '\0';
    } else if (status == HTTPX_ERR_ABORTED) {
        snprintf(res->err, sizeof res->err, "请求已取消");
    } else if (status == HTTPX_ERR_TOO_LARGE) {
        snprintf(res->err, sizeof res->err, "响应超过上限（体 %llu / 头 %llu 字节）",
                 (unsigned long long)r->max_body, (unsigned long long)r->max_head);
    } else if (r->curl_err[0]) {
        snprintf(res->err, sizeof res->err, "%s", r->curl_err);
    } else {
        snprintf(res->err, sizeof res->err, "%s", curl_easy_strerror((CURLcode)r->curl_rc));
    }
}

/* ----------------------------------------------------------------------------
 * 释放（最后一步，之后 req 指针失效）
 * --------------------------------------------------------------------------*/
void httpx_req_free(httpx_req *r) {
    int i;
    if (!r) return;
    /* 正常路径下 easy 已经在 multi_remove 里清了；这里兜住"还没建就被取消" */
    if (r->easy) { curl_easy_cleanup(r->easy); r->easy = NULL; }
    if (r->slist) { curl_slist_free_all(r->slist); r->slist = NULL; }
    if (r->resolve_slist) { curl_slist_free_all(r->resolve_slist); r->resolve_slist = NULL; }
    for (i = 0; i < r->nheaders; i++) free(r->headers[i]);
    free(r->headers);
    for (i = 0; i < r->nresolve; i++) free(r->resolve[i]);
    free(r->resolve);
    free(r->method);
    free(r->url);
    free(r->ua);
    free(r->body);
    hbuf_free(&r->body_buf);
    hbuf_free(&r->head_buf);
    free(r);
}

/* ----------------------------------------------------------------------------
 * 前台接口
 * --------------------------------------------------------------------------*/
httpx_req *httpx_request(httpx_client *c, const httpx_opts *o,
                         httpx_done_fn done, void *user) {
    httpx_req *r;
    int i;

    if (!c || !o || !o->url || !o->url[0]) return NULL;

    r = (httpx_req *)calloc(1, sizeof *r);
    if (!r) return NULL;

    r->kind = HTTPX_OBJ_REQ;
    r->client = c;
    r->done   = done;
    r->user   = user;

    r->url    = dupstr(o->url);
    r->method = dupstr(o->method);
    r->ua     = dupstr(o->user_agent ? o->user_agent : HTTPX_UA_DEF);

    if (o->body) {
        r->body_len = o->body_len ? o->body_len : strlen(o->body);
        r->body = (char *)malloc(r->body_len + 1);
        if (r->body) {
            memcpy(r->body, o->body, r->body_len);
            r->body[r->body_len] = '\0';
        }
    }
    /* 给了 body 却没给 method → 按 POST 处理，省得调用方每次都写一遍 */
    if (r->body && !r->method) r->method = dupstr("POST");
    if (!r->method) r->method = dupstr("GET");

    if (o->headers && o->nheaders > 0) {
        r->headers = (char **)calloc((size_t)o->nheaders, sizeof(char *));
        if (r->headers) {
            for (i = 0; i < o->nheaders; i++)
                r->headers[i] = dupstr(o->headers[i]);
            r->nheaders = o->nheaders;
        }
    }
    if (o->resolve && o->nresolve > 0) {
        r->resolve = (char **)calloc((size_t)o->nresolve, sizeof(char *));
        if (r->resolve) {
            for (i = 0; i < o->nresolve; i++)
                r->resolve[i] = dupstr(o->resolve[i]);
            r->nresolve = o->nresolve;
        }
    }

    r->timeout_ms         = o->timeout_ms      > 0 ? o->timeout_ms      : HTTPX_TIMEOUT_MS;
    r->connect_timeout_ms = o->connect_timeout_ms > 0 ? o->connect_timeout_ms
                                                      : HTTPX_CONNECT_TIMEOUT;
    r->follow             = o->follow != 0;
    r->max_redirects      = o->max_redirects   > 0 ? o->max_redirects   : HTTPX_MAX_REDIRECTS;
    r->verify             = o->verify != 0;
    r->max_body           = o->max_body        > 0 ? o->max_body        : HTTPX_MAX_BODY_DEF;
    r->max_head           = o->max_head        > 0 ? o->max_head        : HTTPX_MAX_HEAD_DEF;
    r->progress           = o->progress;
    r->progress_user      = o->progress_user;
    r->sink               = o->sink;
    r->sink_user          = o->sink_user;
    r->connect_only       = o->connect_only;

    if (!r->url || !r->method || !r->ua || (o->body && !r->body) ||
        (o->headers && o->nheaders > 0 && !r->headers) ||
        (o->resolve && o->nresolve > 0 && !r->resolve)) {
        httpx_req_free(r);
        return NULL;
    }

    if (!httpx_submit(c, r)) {           /* 入队 + pending++ + 唤醒后台 */
        httpx_req_free(r);
        return NULL;
    }
    return r;
}

httpx_req *httpx_get(httpx_client *c, const char *url,
                     httpx_done_fn done, void *user) {
    httpx_opts o;
    httpx_opts_default(&o);
    o.url = url;
    return httpx_request(c, &o, done, user);
}

httpx_req *httpx_post(httpx_client *c, const char *url,
                      const char *body, size_t body_len, const char *content_type,
                      httpx_done_fn done, void *user) {
    httpx_opts o;
    const char *hdrs[2];
    httpx_opts_default(&o);
    o.url = url;
    o.method = "POST";
    o.body = body;
    o.body_len = body_len;
    if (content_type) {
        static const char *fmt = "Content-Type: ";
        char buf[160];
        size_t n = strlen(content_type);
        if (n + strlen(fmt) < sizeof buf) {
            memcpy(buf, fmt, strlen(fmt));
            memcpy(buf + strlen(fmt), content_type, n + 1);
            hdrs[0] = buf;
            hdrs[1] = NULL;
            o.headers = hdrs;
            o.nheaders = 1;
            /* buf 是栈上的，httpx_request 会拷贝，安全 */
            return httpx_request(c, &o, done, user);
        }
    }
    return httpx_request(c, &o, done, user);
}

void httpx_cancel(httpx_req *req) {
    if (!req || req->finished) return;
    req->cancelled = 1;                  /* 让 xferinfo 立刻掉头 */
    httpx_submit_cancel(req->client, req);
}
