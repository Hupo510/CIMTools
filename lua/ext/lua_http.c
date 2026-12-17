/** @file lua_http.c
 *  @brief 脚本里的 `http` 模块：**在协程里同步地写**、**在后台异步地跑**。
 *
 *  脚本侧看到的是这一对（接口说明见 lua/api/http.lua）：
 *
 *      local res, err = http.get("https://example.com/api")
 *      local res, err = http.post(url, body, { headers = { … } })
 *      local res, err = http.request({ url = …, method = "PUT", body = … })
 *
 *      local ws, err = http.websocket("ws://host/path", { headers = { … } })
 *      ws:send("hello") / ws:send_binary(bin) / ws:ping()
 *      local data, kind = ws:recv(1000)
 *      ws:close(1000, "bye")
 *
 *  调用点写起来是阻塞的：函数返回时结果已经在手上。但**它不会把界面卡住**——
 *  真正干活的是 curl/ext/httpx 那条线程（libuv 事件循环 + curl multi），本模块
 *  只做三件事：
 *
 *      1. 把参数翻译成 httpx_opts，把请求交出去；
 *      2. 把当前协程挂到任务表上（LEX_TASK_WAIT_HTTP）并 yield ——这一让，同一帧里
 *         排在后面的协程、sys.wait 的定时任务、订阅回调全都照跑；
 *      3. 结果回来时（宿主每帧的 lua_ext_pump）把 res 表塞回那个协程，让它接着
 *         从 yield 那行往下走。
 *
 *  ---------------------------------------------------------------------------
 *  为什么不做"回调式"接口
 *  ---------------------------------------------------------------------------
 *  能 yield 的协程已经把"异步"表达完了，再加一套 on_done 回调只是多一条要维护的
 *  路径（回调里还能不能 yield？出错报到哪？取消时谁来收尾？）。要"发完就不管"，
 *  写 `sys.task(function() http.post(…) end)` 即可，语义一样清楚。
 *
 *  ---------------------------------------------------------------------------
 *  几条必须守住的规矩
 *  ---------------------------------------------------------------------------
 *  · **只能在任务/订阅回调里调**。脚本顶层没有"暂停"这回事，那里 yield 会直接
 *    报错，所以入口先检查 vm->running，给出和 sys.wait 一样的提示。
 *  · **回调里只碰 Lua，不碰 curl**。httpx 保证用户回调在 pump 的调用线程（就是
 *    界面线程）上跑，所以这里可以放心 push 值、拿 registry 引用。
 *  · **虚拟机关闭时先拆客户端再删任务**。httpx_client_free 的语义是"在途请求
 *    静默丢弃、不回调"，顺序反了就会让回调去写已经 free 的 lex_task。
 *  · **客户端懒建**。脚本一次都不发 HTTP 就不起后台线程、不做 curl_global_init：
 *    串口页可能同时跑着好几路脚本，白起几条线程不值。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"

#include "httpx.h"

#include "lua_ext_internal.h"

#define LEX_HTTP_HDR_MAX   32      /* 一次请求最多带多少条头 */
#define LEX_HTTP_CT_DEF    "application/x-www-form-urlencoded"

/* WebSocket */
#define LEX_WS_MT          "cimtools.http.websocket"
#define LEX_WS_QUEUE_MAX   256                          /* 接收队列最多缓存多少条消息 */
#define LEX_WS_QUEUE_BYTES (16u * 1024u * 1024u)       /* 接收队列总字节上限 */
#define LEX_WS_MSG_MAX     (16u * 1024u * 1024u)       /* 单条接收消息上限，超过会以 1009 关闭 */
#define LEX_WS_SEND_MAX    (16u * 1024u * 1024u)       /* 单条发送消息上限 */

/* 一个在途请求。task 指向等它的协程；协程不会在等待期间死掉（只有关闭虚拟机
 * 才会整表拆掉，而那条路径先拆客户端、不会回调），所以这里不需要失效标记。 */
struct lex_http_job {
    lua_ext_vm *vm;
    httpx_req *req;
    lex_task *task;
    struct lex_http_job *next;
};

/* 一条排队等 ws:recv 取走的消息 / 关闭通知。 */
typedef struct lex_ws_ev {
    struct lex_ws_ev *next;
    int kind;                   /* 1 = text，2 = binary，3 = closed */
    char *data;
    size_t len;
    char text[400];             /* closed：已格式化的原因 */
} lex_ws_ev;

/* WebSocket 用户数据（内嵌在 Lua userdata 里）。
 *
 * 生命周期：
 *   · 建好就挂到 vm->ws_all，并拿一个 registry 锚点（anchor_ref）——后台回调的
 *     user 指针指向这块 userdata，所以从连接到 CLOSED 之间不能让它被 GC 收走；
 *   · 收到 CLOSED（或 stop_all/关闭虚拟机）后解掉锚点，之后由 __gc 摘链并释放；
 *   · 关闭虚拟机时先 httpx_client_free 再摘链，回调不会再来。 */
struct lex_ws {
    struct lex_ws *next;        /* vm->ws_all */
    lua_ext_vm *vm;             /* 虚拟机关闭后为 NULL */
    httpx_ws *ws;               /* 底层会话；CLOSED 后为 NULL */
    int anchor_ref;             /* registry 里的保活引用，LUA_NOREF = 无 */
    int opened;
    int closed;
    int closing;
    int stopped;                /* stop_all 关闭中，只等收尾不回调脚本 */
    char *url;
    char *hs_headers;           /* 101 响应头原文（ws:headers()） */
    size_t hs_len;
    lex_ws_ev *q_head, *q_tail;
    int q_count;
    size_t q_bytes;
    int rx_active;              /* 正在聚合分片消息 */
    int rx_binary;
    int rx_overflow;            /* 当前消息超 LEX_WS_MSG_MAX，已请求 1009 关闭 */
    char *rx_buf;
    size_t rx_len, rx_cap;
    char close_text[400];       /* 已关闭时的说明（recv 返回） */
};

typedef struct lex_hdrs {
    char *v[LEX_HTTP_HDR_MAX];
    int n;
} lex_hdrs;

/* ==========================================================================*/
/*  一、小工具                                                                 */
/* ==========================================================================*/

static lua_ext_vm *http_vm(lua_State *L) {
    return (lua_ext_vm *)lua_touserdata(L, lua_upvalueindex(1));
}

static char *hdup(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static void hdr_free(lex_hdrs *h) {
    int i;
    for (i = 0; i < h->n; i++) free(h->v[i]);
    h->n = 0;
}

/* 头加满了要报错，但**先把自己已经攒的释放掉**：luaL_error 是 longjmp，
 * 不会回来走调用方的清理路径。 */
static void hdr_overflow(lua_State *L, lex_hdrs *h) {
    hdr_free(h);
    luaL_error(L, "http：请求头最多 %d 条", LEX_HTTP_HDR_MAX);
}

static int hdr_add(lua_State *L, lex_hdrs *h, const char *s, size_t n) {
    char *p;
    if (h->n >= LEX_HTTP_HDR_MAX) { hdr_overflow(L, h); return 0; }
    p = hdup(s, n);
    if (!p) luaL_error(L, "http：内存不足（请求头）");
    h->v[h->n++] = p;
    return 1;
}

/* 已经有了某个头吗（名字大小写不敏感，只比冒号前那一段）。 */
static int hdr_has(const lex_hdrs *h, const char *name) {
    size_t nl = strlen(name);
    int i;
    for (i = 0; i < h->n; i++) {
        if (_strnicmp(h->v[i], name, nl) == 0 && h->v[i][nl] == ':') return 1;
    }
    return 0;
}

/* 失败时统一给 `nil, err`。err 以"哪一类错"开头，脚本里要分支就比这个前缀，
 * 比去认 curl 的英文原文可靠（Schannel 的报错文案会变）。 */
static const char *status_prefix(int st) {
    switch (st) {
    case HTTPX_ERR_TIMEOUT:   return "超时";
    case HTTPX_ERR_CONNECT:   return "连接失败";
    case HTTPX_ERR_URL:       return "URL 不合法";
    case HTTPX_ERR_TOO_LARGE: return "响应过大";
    case HTTPX_ERR_ABORTED:   return "已取消";
    case HTTPX_ERR_INIT:      return "初始化失败";
    case HTTPX_ERR_WRITE:     return "接收失败";
    default:                  return "请求失败";
    }
}

static int push_local_err(lua_State *L, const char *msg) {
    lua_pushnil(L);
    lua_pushstring(L, msg);
    return 2;
}

/* ==========================================================================*/
/*  二、参数表 → httpx_opts                                                    */
/* ==========================================================================*/

/* 读一个可选字符串字段。返回的指针指向表里的字符串对象（表还在栈上），
 * 在 httpx_request 拷贝完之前一直有效。注意只认**字符串**：数字用下面的
 * opt_int，别让 `timeout = "3000"` 这种东西静默生效或不生效。 */
static const char *opt_str(lua_State *L, int idx, const char *k) {
    const char *s = NULL;
    lua_getfield(L, idx, k);
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TSTRING)
            luaL_error(L, "http：opts.%s 必须是字符串", k);
        s = lua_tostring(L, -1);
    }
    lua_pop(L, 1);
    return s;
}

/* 同上，但要长度：请求体是二进制（图片、protobuf）时不能用 strlen。 */
static const char *opt_lstr(lua_State *L, int idx, const char *k, size_t *len) {
    const char *s = NULL;
    *len = 0;
    lua_getfield(L, idx, k);
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TSTRING)
            luaL_error(L, "http：opts.%s 必须是字符串", k);
        s = lua_tolstring(L, -1, len);
    }
    lua_pop(L, 1);
    return s;
}

static lua_Integer opt_int(lua_State *L, int idx, const char *k, lua_Integer def) {
    lua_Integer v = def;
    lua_getfield(L, idx, k);
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TNUMBER)
            luaL_error(L, "http：opts.%s 必须是数字", k);
        v = lua_tointeger(L, -1);
    }
    lua_pop(L, 1);
    return v;
}

/* 布尔字段有一点特殊：**"没写"和"写了 false"必须分得开**。httpx_opts 里
 * follow / verify 的 0 有歧义（0 也表示"用默认值"），所以默认值只能在这里定：
 * 没写就是开，写了就按写的来。 */
static int opt_bool(lua_State *L, int idx, const char *k, int def) {
    int v = def;
    lua_getfield(L, idx, k);
    if (!lua_isnil(L, -1)) v = lua_toboolean(L, -1) ? 1 : 0;
    lua_pop(L, 1);
    return v;
}

/* headers 两种写法都认：
 *     { "Accept: application/json", "X-Token: abc" }        数组
 *     { ["Accept"] = "application/json", ["X-Token"] = "abc" }  映射
 * 数组形式给"要重复同一个头名"（比如多个 Cookie）留了路；映射形式写起来更顺。
 * 混写时按数组走，映射那部分不看 —— 不猜，文档里写清。
 */
static void read_headers(lua_State *L, int idx, lex_hdrs *h) {
    lua_getfield(L, idx, "headers");
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return; }

    if (lua_rawlen(L, -1) > 0) {
        size_t i, n = lua_rawlen(L, -1);
        for (i = 1; i <= n; i++) {
            size_t len = 0;
            const char *s;
            lua_rawgeti(L, -1, (lua_Integer)i);
            if (lua_type(L, -1) != LUA_TSTRING)
                luaL_error(L, "http：opts.headers[%d] 必须是 \"Name: value\" 形式的字符串", (int)i);
            s = lua_tolstring(L, -1, &len);
            hdr_add(L, h, s, len);
            lua_pop(L, 1);
        }
    } else {
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            const char *k;
            size_t klen = 0, vlen = 0;
            const char *v;
            char *line;
            size_t total;

            /* 先看条数再分配：hdr_add 里也有这道检查，但那时 line 已经 malloc
             * 出来了，而 hdr_overflow 是 longjmp，line 就漏了。 */
            if (h->n >= LEX_HTTP_HDR_MAX) hdr_overflow(L, h);

            if (lua_type(L, -2) != LUA_TSTRING) {
                lua_pop(L, 2);
                hdr_free(h);
                luaL_error(L, "http：opts.headers 的键必须是字符串（头名）");
            }
            k = lua_tolstring(L, -2, &klen);
            /* 值允许数字/布尔：`["Content-Length"] = 5` 这种不用先 tostring */
            v = luaL_tolstring(L, -1, &vlen);        /* 压一个字符串 */
            total = klen + 2 + vlen + 1;
            line = (char *)malloc(total);
            if (!line) { lua_pop(L, 3); hdr_free(h); luaL_error(L, "http：内存不足（请求头）"); }
            memcpy(line, k, klen);
            line[klen] = ':';
            line[klen + 1] = ' ';
            memcpy(line + klen + 2, v, vlen);
            line[total - 1] = '\0';
            lua_pop(L, 1);                           /* tolstring 的结果 */
            hdr_add(L, h, line, total - 1);
            free(line);
            lua_pop(L, 1);                           /* 值；key 留着给 lua_next */
        }
    }
    lua_pop(L, 1);
}

/* 把 opts 表里的可选字段读进 o（url / method / body 由各入口自己定，因为
 * get/post 的实参位置与 request 不一样）。 */
static void read_opts(lua_State *L, int idx, httpx_opts *o, lex_hdrs *h) {
    lua_Integer n;

    o->body = opt_lstr(L, idx, "body", &o->body_len);
    o->user_agent = opt_str(L, idx, "user_agent");

    n = opt_int(L, idx, "timeout", 0);
    if (n > 0) o->timeout_ms = (long)n;
    n = opt_int(L, idx, "connect_timeout", 0);
    if (n > 0) o->connect_timeout_ms = (long)n;
    n = opt_int(L, idx, "max_redirects", 0);
    if (n > 0) o->max_redirects = (int)n;
    n = opt_int(L, idx, "max_body", 0);
    if (n > 0) o->max_body = (size_t)n;

    o->follow = opt_bool(L, idx, "follow", 1);
    o->verify = opt_bool(L, idx, "verify", 1);

    read_headers(L, idx, h);
}

/* WebSocket 握手只认这几个字段：timeout 是握手总超时、connect_timeout 是连接超时、
 * verify 是否校验 TLS、headers 附加握手头、user_agent 默认 "CIMTools/1.0"。 */
static void read_ws_opts(lua_State *L, int idx, httpx_ws_opts *o, lex_hdrs *h) {
    lua_Integer n;
    const char *ua = opt_str(L, idx, "user_agent");
    if (ua) o->user_agent = ua;
    n = opt_int(L, idx, "timeout", 0);
    if (n > 0) o->timeout_ms = (long)n;
    n = opt_int(L, idx, "connect_timeout", 0);
    if (n > 0) o->connect_timeout_ms = (long)n;
    o->verify = opt_bool(L, idx, "verify", 1);
    read_headers(L, idx, h);
}

/* ==========================================================================*/
/*  三、提交 + 挂起                                                            */
/* ==========================================================================*/

static void on_http_wake(void *user);
static void on_http_done(void *user, httpx_req *req, const httpx_result *res);

static httpx_client *http_client(lua_ext_vm *vm) {
    httpx_host host;
    if (vm->http) return vm->http;
    memset(&host, 0, sizeof host);
    host.user = vm;
    host.wake = on_http_wake;
    /* 日志回调故意不接：它是**后台线程**调的，接到 lex_print 上就等于从别的线程
     * 往日志视图里写东西。socket/timer 的异常最后都会变成请求的失败结果。 */
    vm->http = httpx_client_new(&host);
    return vm->http;
}

static int http_go(lua_State *L, lua_ext_vm *vm, httpx_opts *o, lex_hdrs *h) {
    httpx_client *c;
    lex_http_job *job;
    httpx_req *req;

    /* 顶层没有"暂停"这回事：lua_yield 会直接报 "attempt to yield from outside a
     * coroutine"，那条消息对写脚本的人毫无帮助，所以先自己拦一道。 */
    if (!vm->running) {
        hdr_free(h);
        return luaL_error(L, "http 请求只能在 sys.task 创建的任务或订阅回调里调用");
    }
    if (!o->url || !o->url[0]) {
        hdr_free(h);
        return push_local_err(L, "URL 不能为空");
    }

    c = http_client(vm);
    if (!c) {
        hdr_free(h);
        return push_local_err(L, "HTTP 客户端起不来（线程或内存不足）");
    }

    job = (lex_http_job *)calloc(1, sizeof *job);
    if (!job) {
        hdr_free(h);
        return push_local_err(L, "内存不足");
    }

    o->headers = (const char **)h->v;
    o->nheaders = h->n;
    job->vm = vm;
    job->task = vm->running;
    req = httpx_request(c, o, on_http_done, job);
    hdr_free(h);                 /* httpx_request 已经拷贝过一份，之后与它无关 */
    if (!req) {
        free(job);
        return push_local_err(L, "提交失败（URL 为空或内存不足）");
    }
    job->req = req;
    job->next = vm->http_jobs;
    vm->http_jobs = job;
    vm->http_busy++;

    /* 挂起。due = 0：没有到期时刻，唤醒只来自完成回调。 */
    vm->running->state = LEX_TASK_WAIT_HTTP;
    vm->running->due = 0;
    return lua_yield(L, 0);
}

/* ==========================================================================*/
/*  四、结果回来                                                                */
/* ==========================================================================*/

static void push_result(lua_State *L, const httpx_result *res) {
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, (lua_Integer)res->http_status);
    lua_setfield(L, -2, "status");
    /* body 二进制安全：可能含 \0（图片、protobuf），别当 C 字符串用 */
    lua_pushlstring(L, res->body, res->body_len);
    lua_setfield(L, -2, "body");
    lua_pushlstring(L, res->heads, res->heads_len);
    lua_setfield(L, -2, "headers");
    lua_pushboolean(L, res->http_status >= 200 && res->http_status < 300);
    lua_setfield(L, -2, "ok");
}

/* 在界面线程、**不在任何 resume 里面**执行（httpx_client_pump 由 lua_ext_pump
 * 调用）。所以这里可以放心动 Lua 栈、拿 registry 引用。 */
static void on_http_done(void *user, httpx_req *req, const httpx_result *res) {
    lex_http_job *job = (lex_http_job *)user;
    lua_ext_vm *vm = job->vm;
    lua_State *L = vm->L;
    lex_task *t = job->task;
    int top = lua_gettop(L);
    char msg[512];

    (void)req;

    if (t) {
        if (res->status == HTTPX_OK) {
            push_result(L, res);
            t->value_ref = luaL_ref(L, LUA_REGISTRYINDEX);
            t->narg = 1;
        } else {
            lua_pushnil(L);
            t->value_ref = luaL_ref(L, LUA_REGISTRYINDEX);
            snprintf(msg, sizeof msg, "%s：%s", status_prefix(res->status), res->err);
            lua_pushstring(L, msg);
            t->value2_ref = luaL_ref(L, LUA_REGISTRYINDEX);
            t->narg = 2;
        }
        t->due = 0;
        t->state = LEX_TASK_READY;
    }

    lua_settop(L, top);

    /* 从作业表上摘下来。表很短（最多就是协程数），顺序找足够。 */
    {
        lex_http_job **pp = &vm->http_jobs;
        while (*pp) {
            if (*pp == job) { *pp = job->next; break; }
            pp = &(*pp)->next;
        }
    }
    if (vm->http_busy > 0) vm->http_busy--;
    free(job);
}

/* 后台线程调：只转手给宿主，不碰 Lua、不碰客户端状态。 */
static void on_http_wake(void *user) {
    lua_ext_vm *vm = (lua_ext_vm *)user;
    if (vm && vm->host.wake) vm->host.wake(vm->host.user);
}

/* ==========================================================================*/
/*  四·二、WebSocket（http.websocket / ws:recv / ws:send …）                    */
/* ==========================================================================*/
/*
 *  模型与 http.* 相同：脚本在协程里同步写，后台线程跑 libcurl。
 *    http.websocket(url, opts)  -> 发起握手，当前协程挂 LEX_TASK_WAIT_WS(kind=0)，
 *                                  等 OPEN 回调把 ws 用户数据交回；失败交 nil, err。
 *    ws:recv([timeout])         -> 有排队消息立刻返回；否则挂 WAIT_WS(kind=1)，
 *                                  等收到完整逻辑消息（分片在 C 侧聚合）被唤醒；
 *                                  超时由 lex_http_pump 里的 ws_expire_timeouts 唤醒。
 *    ws:send / send_binary      -> 只入队（httpx_ws_send_* 拷贝数据），不等待。
 *  事件回调 ws_on_event 在 lex_http_pump（界面线程）里跑，和任务表同线程，
 *  所以可以直接改任务引用 / 压 registry，与 on_http_done 同一套约定。
 */

static void ws_events_clear(lex_ws *w) {
    lex_ws_ev *e;
    if (!w) return;
    e = w->q_head;
    while (e) {
        lex_ws_ev *n = e->next;
        free(e->data);
        free(e);
        e = n;
    }
    w->q_head = w->q_tail = NULL;
    w->q_count = 0;
    w->q_bytes = 0;
}

static void ws_rx_reset(lex_ws *w) {
    if (!w) return;
    free(w->rx_buf);
    w->rx_buf = NULL;
    w->rx_len = w->rx_cap = 0;
    w->rx_active = 0;
    w->rx_binary = 0;
    w->rx_overflow = 0;
}

static void ws_ev_free(lex_ws_ev *e) {
    if (!e) return;
    free(e->data);
    free(e);
}

static lex_ws_ev *ws_event_pop(lex_ws *w) {
    lex_ws_ev *e = w->q_head;
    if (!e) return NULL;
    w->q_head = e->next;
    if (!w->q_head) w->q_tail = NULL;
    w->q_count--;
    w->q_bytes -= e->len;
    e->next = NULL;
    return e;
}

static int ws_event_enqueue(lex_ws *w, int kind, char *data, size_t len, const char *text) {
    lex_ws_ev *e;
    if (!w || w->stopped) { free(data); return 0; }
    if (len > LEX_WS_QUEUE_BYTES) { free(data); return 0; }
    while (w->q_head && (w->q_count >= LEX_WS_QUEUE_MAX ||
                         w->q_bytes + len > LEX_WS_QUEUE_BYTES)) {
        lex_ws_ev *old = ws_event_pop(w);
        ws_ev_free(old);
    }
    e = (lex_ws_ev *)calloc(1, sizeof *e);
    if (!e) { free(data); return 0; }
    e->kind = kind;
    e->data = data;
    e->len = len;
    if (text) snprintf(e->text, sizeof e->text, "%s", text);
    if (w->q_tail) w->q_tail->next = e; else w->q_head = e;
    w->q_tail = e;
    w->q_count++;
    w->q_bytes += len;
    return 1;
}

static lex_task *ws_find_waiter(lex_ws *w, int kind) {
    lex_task *t;
    if (!w || !w->vm) return NULL;
    for (t = w->vm->tasks; t; t = t->next) {
        if (t->state == LEX_TASK_WAIT_WS && t->wait_ws == w && t->wait_ws_kind == kind)
            return t;
    }
    return NULL;
}

static void ws_clear_task_refs(lua_State *L, lex_task *t) {
    if (t->value_ref != LUA_NOREF && t->value_ref != LUA_REFNIL)
        luaL_unref(L, LUA_REGISTRYINDEX, t->value_ref);
    if (t->value2_ref != LUA_NOREF)
        luaL_unref(L, LUA_REGISTRYINDEX, t->value2_ref);
    t->value_ref = LUA_NOREF;
    t->value2_ref = LUA_NOREF;
}

/* 投递两个字符串返回值：
 *   first_nil = 1 → nil, s2（超时 / 关闭）
 *   first_nil = 0 → s1, s2（s1 是二进制安全的 Lua 字符串）
 * 字符串长度为 0 且指针为 NULL 也压成 ""（空帧）。 */
static void ws_give_two(lua_ext_vm *vm, lex_task *t, int first_nil,
                        const char *s1, size_t l1, const char *s2) {
    lua_State *L = vm->L;
    ws_clear_task_refs(L, t);
    if (first_nil) {
        t->value_ref = LUA_REFNIL;
    } else {
        lua_pushlstring(L, s1 ? s1 : "", l1);
        t->value_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    if (s2) {
        lua_pushstring(L, s2);
        t->value2_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    } else {
        t->value2_ref = LUA_NOREF;
    }
    t->due = 0;
    t->wait_ws = NULL;
    t->wait_ws_kind = 0;
    t->state = LEX_TASK_READY;
}

/* 握手成功：把 ws 用户数据本身作为返回值投给等着的协程（value_ref 指向它）。 */
static void ws_give_handle(lex_ws *w, lex_task *t) {
    lua_ext_vm *vm = w->vm;
    lua_State *L = vm->L;
    ws_clear_task_refs(L, t);
    if (w->anchor_ref != LUA_NOREF) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, w->anchor_ref);
        t->value_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    } else {
        t->value_ref = LUA_REFNIL;
    }
    t->value2_ref = LUA_NOREF;
    t->due = 0;
    t->wait_ws = NULL;
    t->wait_ws_kind = 0;
    t->state = LEX_TASK_READY;
}

/* 把队列里的消息逐条交给等着 ws:recv 的协程（没有等待者就留在队列里）。 */
static void ws_dispatch(lex_ws *w) {
    if (!w || !w->vm) return;
    while (w->q_head) {
        lex_task *t = ws_find_waiter(w, 1);
        lex_ws_ev *e;
        if (!t) break;
        e = ws_event_pop(w);
        if (e->kind == 3) {
            ws_give_two(w->vm, t, 1, NULL, 0, e->text[0] ? e->text : "已关闭");
        } else {
            ws_give_two(w->vm, t, 0, e->data, e->len,
                        e->kind == 2 ? "binary" : "text");
        }
        ws_ev_free(e);
    }
}

static void ws_compose_close(lex_ws *w, const httpx_ws_event *ev) {
    if (!w->opened) {
        if (ev->http_status > 0 && ev->http_status != 101)
            snprintf(w->close_text, sizeof w->close_text,
                     "握手失败：HTTP %ld", ev->http_status);
        else if (ev->status != HTTPX_OK)
            snprintf(w->close_text, sizeof w->close_text, "%s：%s",
                     status_prefix(ev->status),
                     ev->err[0] ? ev->err : "WebSocket 连接失败");
        else
            snprintf(w->close_text, sizeof w->close_text, "握手已取消");
    } else if (ev->status != HTTPX_OK || ev->err[0]) {
        snprintf(w->close_text, sizeof w->close_text, "已关闭：%s：%s",
                 status_prefix(ev->status),
                 ev->err[0] ? ev->err : "连接已断开");
    } else if (ev->close_code > 0 && ev->close_reason[0]) {
        snprintf(w->close_text, sizeof w->close_text, "已关闭：%d %s",
                 ev->close_code, ev->close_reason);
    } else if (ev->close_code > 0) {
        snprintf(w->close_text, sizeof w->close_text, "已关闭：%d", ev->close_code);
    } else {
        snprintf(w->close_text, sizeof w->close_text, "已关闭");
    }
}

static void ws_rx_append(lex_ws *w, const char *data, size_t n) {
    if (n == 0) return;
    if (n > LEX_WS_MSG_MAX || w->rx_len > LEX_WS_MSG_MAX - n) {
        ws_rx_reset(w);
        w->rx_overflow = 1;
        w->closing = 1;
        if (w->ws) httpx_ws_close(w->ws, 1009, "message too big");
        return;
    }
    if (w->rx_len + n > w->rx_cap) {
        size_t nc = w->rx_cap ? w->rx_cap : 256;
        char *nb;
        while (nc < w->rx_len + n) {
            if (nc > LEX_WS_MSG_MAX / 2) { nc = LEX_WS_MSG_MAX; break; }
            nc *= 2;
        }
        nb = (char *)realloc(w->rx_buf, nc);
        if (!nb) {
            ws_rx_reset(w);
            w->rx_overflow = 1;
            return;
        }
        w->rx_buf = nb;
        w->rx_cap = nc;
    }
    memcpy(w->rx_buf + w->rx_len, data, n);
    w->rx_len += n;
}

/* 底层事件回调（界面线程，由 httpx_client_pump → lex_http_pump 调）。 */
static void ws_on_event(void *user, httpx_ws *hws, const httpx_ws_event *ev) {
    lex_ws *w = (lex_ws *)user;
    if (!w || !ev) return;

    if (ev->type == HTTPX_WS_EV_OPEN) {
        if (w->closed) return;
        if (w->stopped) {
            if (hws) httpx_ws_close(hws, 1000, "");
            return;
        }
        w->opened = 1;
        free(w->hs_headers);
        w->hs_headers = NULL;
        w->hs_len = 0;
        if (ev->data && ev->data_len) {
            w->hs_headers = (char *)malloc(ev->data_len + 1);
            if (w->hs_headers) {
                memcpy(w->hs_headers, ev->data, ev->data_len);
                w->hs_headers[ev->data_len] = '\0';
                w->hs_len = ev->data_len;
            }
        }
        {
            lex_task *t = ws_find_waiter(w, 0);
            if (t) {
                ws_give_handle(w, t);
            } else {
                /* 没人等握手（任务被 stop_all 删了）——直接关掉 */
                w->stopped = 1;
                if (hws) httpx_ws_close(hws, 1000, "");
            }
        }
        return;
    }

    if (ev->type == HTTPX_WS_EV_TEXT || ev->type == HTTPX_WS_EV_BINARY) {
        int binary = ev->type == HTTPX_WS_EV_BINARY;
        if (w->stopped || w->closed) return;
        if (w->rx_overflow) {
            if (ev->message_done) {
                w->rx_overflow = 0;
                w->rx_active = 0;
            }
            return;
        }
        if (ev->message_start || !w->rx_active) {
            ws_rx_reset(w);
            w->rx_active = 1;
            w->rx_binary = binary;
        }
        ws_rx_append(w, ev->data, ev->data_len);
        if (ev->message_done) {
            if (!w->rx_overflow) {
                char *data = w->rx_buf;
                size_t len = w->rx_len;
                int kind = w->rx_binary ? 2 : 1;
                w->rx_buf = NULL;
                w->rx_len = w->rx_cap = 0;
                w->rx_active = 0;
                w->rx_binary = 0;
                if (ws_event_enqueue(w, kind, data, len, NULL))
                    ws_dispatch(w);
                else
                    free(data);
            }
        }
        return;
    }

    if (ev->type == HTTPX_WS_EV_CLOSED) {
        if (w->closed) return;
        w->closed = 1;
        w->closing = 0;
        w->ws = NULL;
        ws_rx_reset(w);
        ws_compose_close(w, ev);
        if (!w->opened) {
            if (!w->stopped) {
                lex_task *t = ws_find_waiter(w, 0);
                if (t) ws_give_two(w->vm, t, 1, NULL, 0, w->close_text);
            }
        } else if (!w->stopped) {
            if (ws_event_enqueue(w, 3, NULL, 0, w->close_text))
                ws_dispatch(w);
        }
        if (w->stopped) ws_events_clear(w);
        /* 连接没了：解掉保活引用，用户数据之后可由 __gc 释放。任务返回值/
         * 脚本变量仍各自持有引用时自然继续活着。 */
        if (w->anchor_ref != LUA_NOREF && w->vm && w->vm->L) {
            luaL_unref(w->vm->L, LUA_REGISTRYINDEX, w->anchor_ref);
            w->anchor_ref = LUA_NOREF;
        }
        return;
    }
}

/* 把到期的 ws:recv 超时唤醒成 (nil, "超时")。在 lex_http_pump 里调用（vm->now
 * 已由 lua_ext_pump 更新）。 */
static void ws_expire_timeouts(lua_ext_vm *vm) {
    lex_task *t;
    if (!vm || !vm->L) return;
    for (t = vm->tasks; t; t = t->next) {
        if (t->state != LEX_TASK_WAIT_WS || t->wait_ws_kind != 1 || !t->due) continue;
        if (t->due > vm->now) continue;
        ws_give_two(vm, t, 1, NULL, 0, "超时");
    }
}

static lex_ws *ws_new(lua_State *L, lua_ext_vm *vm, const char *url) {
    lex_ws *w = (lex_ws *)lua_newuserdatauv(L, sizeof *w, 0);
    memset(w, 0, sizeof *w);
    w->vm = vm;
    w->anchor_ref = LUA_NOREF;
    w->url = hdup(url, strlen(url));
    if (!w->url) {
        w->vm = NULL;
        luaL_error(L, "http：内存不足（WebSocket 地址）");
    }
    luaL_setmetatable(L, LEX_WS_MT);
    w->anchor_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    w->next = vm->ws_all;
    vm->ws_all = w;
    return w;
}

static lex_ws *ws_check(lua_State *L, int idx) {
    return (lex_ws *)luaL_checkudata(L, idx, LEX_WS_MT);
}

static int lex_l_ws_gc(lua_State *L) {
    lex_ws *w = (lex_ws *)luaL_checkudata(L, 1, LEX_WS_MT);
    if (w->ws && w->vm) {
        w->stopped = 1;
        httpx_ws_close(w->ws, 1000, "");
        w->ws = NULL;
    }
    ws_events_clear(w);
    ws_rx_reset(w);
    free(w->url);
    w->url = NULL;
    free(w->hs_headers);
    w->hs_headers = NULL;
    w->hs_len = 0;
    if (w->anchor_ref != LUA_NOREF && w->vm && w->vm->L) {
        luaL_unref(w->vm->L, LUA_REGISTRYINDEX, w->anchor_ref);
        w->anchor_ref = LUA_NOREF;
    }
    if (w->vm) {
        lex_ws **pp = &w->vm->ws_all;
        while (*pp) {
            if (*pp == w) { *pp = w->next; break; }
            pp = &(*pp)->next;
        }
        w->vm = NULL;
    }
    w->next = NULL;
    return 0;
}

static int lex_l_ws_tostring(lua_State *L) {
    lex_ws *w = ws_check(L, 1);
    lua_pushfstring(L, "http.websocket(%s)", w->url ? w->url : "");
    return 1;
}

/* http.websocket(url [, opts]) -> ws | nil, err */
static int lex_l_http_websocket(lua_State *L) {
    lua_ext_vm *vm = http_vm(L);
    const char *url = luaL_checkstring(L, 1);
    lex_hdrs h;
    httpx_ws_opts o;
    httpx_client *c;
    lex_ws *w;

    memset(&h, 0, sizeof h);
    if (!vm->running) {
        hdr_free(&h);
        return luaL_error(L, "http.websocket 只能在 sys.task 创建的任务或订阅回调里调用");
    }
    if (!url[0]) {
        hdr_free(&h);
        return push_local_err(L, "URL 不能为空");
    }
    if (_strnicmp(url, "ws://", 5) != 0 && _strnicmp(url, "wss://", 6) != 0) {
        hdr_free(&h);
        return push_local_err(L, "URL 不合法：WebSocket 地址必须以 ws:// 或 wss:// 开头");
    }
    httpx_ws_opts_default(&o);
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        read_ws_opts(L, 2, &o, &h);
    }
    c = http_client(vm);
    if (!c) {
        hdr_free(&h);
        return push_local_err(L, "WebSocket 客户端起不来（线程或内存不足）");
    }
    w = ws_new(L, vm, url);
    o.url = url;
    o.headers = (const char **)h.v;
    o.nheaders = h.n;
    w->ws = httpx_ws_open(c, &o, ws_on_event, w);
    hdr_free(&h);
    if (!w->ws) {
        if (w->anchor_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, w->anchor_ref);
            w->anchor_ref = LUA_NOREF;
        }
        w->closed = 1;
        return push_local_err(L, "提交失败（WebSocket 客户端未就绪或内存不足）");
    }

    vm->running->state = LEX_TASK_WAIT_WS;
    vm->running->wait_ws = w;
    vm->running->wait_ws_kind = 0;
    vm->running->due = 0;
    return lua_yield(L, 0);
}

/* ws:recv([timeout_ms]) -> data, "text"|"binary" | nil, "超时" | nil, "已关闭…" */
static int lex_l_ws_recv(lua_State *L) {
    lex_ws *w = ws_check(L, 1);
    lua_Integer to = luaL_optinteger(L, 2, -1);
    lex_ws_ev *e = ws_event_pop(w);

    if (e) {
        if (e->kind == 3) {
            lua_pushnil(L);
            lua_pushstring(L, e->text[0] ? e->text : "已关闭");
        } else {
            lua_pushlstring(L, e->data ? e->data : "", e->len);
            lua_pushstring(L, e->kind == 2 ? "binary" : "text");
        }
        ws_ev_free(e);
        return 2;
    }
    if (w->closed)
        return push_local_err(L, w->close_text[0] ? w->close_text : "已关闭");
    if (to == 0)
        return push_local_err(L, "超时");

    if (!w->vm || !w->vm->running)
        return luaL_error(L, "ws:recv 等待消息只能在 sys.task 创建的任务或订阅回调里调用");
    w->vm->running->state = LEX_TASK_WAIT_WS;
    w->vm->running->wait_ws = w;
    w->vm->running->wait_ws_kind = 1;
    w->vm->running->due = to > 0 ? w->vm->now + (uint64_t)to : 0;
    return lua_yield(L, 0);
}

static int ws_send_common(lua_State *L, int binary, int ping) {
    lex_ws *w = ws_check(L, 1);
    size_t len = 0;
    const char *data = ping ? luaL_optlstring(L, 2, "", &len)
                            : luaL_checklstring(L, 2, &len);
    if (!w->ws || w->closed || w->closing || !w->opened)
        return push_local_err(L, "连接已关闭");
    if (ping) {
        if (len > 125) return push_local_err(L, "Ping 负载最多 125 字节");
        if (!httpx_ws_send_ping(w->ws, data, len))
            return push_local_err(L, "发送失败（连接已关闭或内存不足）");
    } else {
        int ok;
        if (len > LEX_WS_SEND_MAX)
            return push_local_err(L, "消息过长（单条最多 16 MiB）");
        ok = binary ? httpx_ws_send_binary(w->ws, data, len)
                    : httpx_ws_send_text(w->ws, data, len);
        if (!ok) return push_local_err(L, "发送失败（连接已关闭或内存不足）");
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lex_l_ws_send(lua_State *L) { return ws_send_common(L, 0, 0); }
static int lex_l_ws_send_binary(lua_State *L) { return ws_send_common(L, 1, 0); }
static int lex_l_ws_ping(lua_State *L) { return ws_send_common(L, 0, 1); }

/* ws:close([code[, reason]]) —— 发送 Close 帧；之后 recv 会拿到「已关闭」。 */
static int lex_l_ws_close(lua_State *L) {
    lex_ws *w = ws_check(L, 1);
    lua_Integer code = luaL_optinteger(L, 2, 1000);
    const char *reason = luaL_optstring(L, 3, "");
    size_t rlen = strlen(reason);
    if (code <= 0 || code > 65535)
        return luaL_error(L, "ws:close：关闭码必须在 1..65535 之间");
    if (rlen > 123)
        return push_local_err(L, "关闭原因最多 123 字节");
    if (!w->ws || w->closed)
        return push_local_err(L, "连接已关闭");
    httpx_ws_close(w->ws, (int)code, reason);
    w->closing = 1;
    lua_pushboolean(L, 1);
    return 1;
}

static int lex_l_ws_state(lua_State *L) {
    lex_ws *w = ws_check(L, 1);
    const char *st = "closed";
    if (w->closed) st = "closed";
    else if (w->closing) st = "closing";
    else if (w->opened) st = "open";
    else st = "connecting";
    lua_pushstring(L, st);
    return 1;
}

/* 握手 101 响应头原文（OPEN 事件带回来的）；还没握手成功时是 nil。 */
static int lex_l_ws_headers(lua_State *L) {
    lex_ws *w = ws_check(L, 1);
    if (!w->hs_headers) lua_pushnil(L);
    else lua_pushlstring(L, w->hs_headers, w->hs_len);
    return 1;
}

static const luaL_Reg lex_ws_methods[] = {
    { "send",        lex_l_ws_send },
    { "send_binary", lex_l_ws_send_binary },
    { "ping",        lex_l_ws_ping },
    { "recv",        lex_l_ws_recv },
    { "close",       lex_l_ws_close },
    { "state",       lex_l_ws_state },
    { "headers",     lex_l_ws_headers },
    { NULL, NULL }
};

/* ==========================================================================*/
/*  五、Lua 侧的 http 表                                                       */
/* ==========================================================================*/

/* http.request(opts) —— 全字段可控。opts 必须给 url。 */
static int lex_l_http_request(lua_State *L) {
    lua_ext_vm *vm = http_vm(L);
    httpx_opts o;
    lex_hdrs h;

    memset(&h, 0, sizeof h);
    luaL_checktype(L, 1, LUA_TTABLE);
    httpx_opts_default(&o);
    o.url = opt_str(L, 1, "url");
    o.method = opt_str(L, 1, "method");
    read_opts(L, 1, &o, &h);
    return http_go(L, vm, &o, &h);
}

/* http.get(url[, opts]) —— 永远是 GET（opts.method 在这里不看：写着 get 的
 * 代码去发 POST，读的人只会更困惑；要别的方法用 http.request）。 */
static int lex_l_http_get(lua_State *L) {
    lua_ext_vm *vm = http_vm(L);
    const char *url = luaL_checkstring(L, 1);
    httpx_opts o;
    lex_hdrs h;

    memset(&h, 0, sizeof h);
    httpx_opts_default(&o);
    o.url = url;
    o.method = "GET";
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        read_opts(L, 2, &o, &h);
    }
    return http_go(L, vm, &o, &h);
}

/* http.post(url, body[, opts]) —— 默认 Content-Type 用表单，要发 JSON 就
 * `headers = { ["Content-Type"] = "application/json" }`。 */
static int lex_l_http_post(lua_State *L) {
    lua_ext_vm *vm = http_vm(L);
    const char *url = luaL_checkstring(L, 1);
    size_t blen = 0;
    const char *body = NULL;
    httpx_opts o;
    lex_hdrs h;

    memset(&h, 0, sizeof h);
    if (!lua_isnoneornil(L, 2)) body = luaL_checklstring(L, 2, &blen);

    httpx_opts_default(&o);
    o.url = url;
    o.method = "POST";
    o.body = body;
    o.body_len = blen;
    if (!lua_isnoneornil(L, 3)) {
        luaL_checktype(L, 3, LUA_TTABLE);
        read_opts(L, 3, &o, &h);
    }
    if (body && !hdr_has(&h, "Content-Type")) {
        static const char ct[] = "Content-Type: " LEX_HTTP_CT_DEF;
        hdr_add(L, &h, ct, sizeof ct - 1);
    }
    return http_go(L, vm, &o, &h);
}

/* 在途请求数。排查"脚本卡住了"很有用：是请求没回来，还是别的地方堵了。 */
static int lex_l_http_pending(lua_State *L) {
    lua_ext_vm *vm = http_vm(L);
    lua_pushinteger(L, (lua_Integer)vm->http_busy);
    return 1;
}

static const luaL_Reg lex_http_funcs[] = {
    { "request",   lex_l_http_request },
    { "get",       lex_l_http_get },
    { "post",      lex_l_http_post },
    { "pending",   lex_l_http_pending },
    { "websocket", lex_l_http_websocket },
    { NULL, NULL }
};

/* ==========================================================================*/
/*  六、生命周期（由 lua_sys.c 调用）                                          */
/* ==========================================================================*/

void lex_http_register(lua_ext_vm *vm) {
    lua_State *L;
    if (!vm || !vm->L) return;
    L = vm->L;

    /* WebSocket 用户数据的元表：方法分离成 __index 表，避免 __gc/__tostring
     * 被当成普通方法暴露给脚本。 */
    luaL_newmetatable(L, LEX_WS_MT);
    lua_pushcfunction(L, lex_l_ws_gc);
    lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, lex_l_ws_tostring);
    lua_setfield(L, -2, "__tostring");
    lua_newtable(L);
    luaL_setfuncs(L, lex_ws_methods, 0);
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);

    lua_newtable(L);
    lua_pushlightuserdata(L, vm);
    luaL_setfuncs(L, lex_http_funcs, 1);
    lua_pushliteral(L, "1.1");
    lua_setfield(L, -2, "version");
    lua_setglobal(L, "http");
}

void lex_http_pump(lua_ext_vm *vm) {
    if (!vm) return;
    if (vm->http) httpx_client_pump(vm->http);
    ws_expire_timeouts(vm);
}

/* lua_ext_stop_all 调用：任务即将整表删除，取消在途 HTTP 请求并关闭所有
 * WebSocket 连接。HTTP 作业把 task 置空，回调来了只销账；WS 标记 stopped
 * 发 Close，等 CLOSED 回调到达时解锚点（保活引用不能提前解，否则后台回调的
 * user 会指向已回收的 userdata）。 */
void lex_http_stop_all(lua_ext_vm *vm) {
    lex_http_job *j;
    lex_ws *w;
    if (!vm) return;
    for (j = vm->http_jobs; j; j = j->next) {
        if (j->req) httpx_cancel(j->req);
        j->task = NULL;
    }
    for (w = vm->ws_all; w; w = w->next) {
        w->stopped = 1;
        w->closing = 1;
        if (w->ws) httpx_ws_close(w->ws, 1000, "脚本停止");
        ws_rx_reset(w);
        ws_events_clear(w);
    }
}

void lex_http_shutdown(lua_ext_vm *vm) {
    lex_ws *w;
    if (!vm) return;
    /* 先 free 客户端：它会 join 后台线程，在途请求与 WebSocket 事件按"丢弃、
     * 不回调"处理。之后作业表就只是些没人认领的记录，直接 free 即可。 */
    if (vm->http) {
        httpx_client_free(vm->http);
        vm->http = NULL;
    }
    while (vm->http_jobs) {
        lex_http_job *j = vm->http_jobs;
        vm->http_jobs = j->next;
        free(j);
    }
    vm->http_busy = 0;

    /* 客户端已停、不会再回调：把所有 ws 用户数据与底层会话摘开。结构体本身
     * 归 Lua 所有，lua_close 时由 __gc 收尾；这里只释放 C 侧资源与锚点。 */
    w = vm->ws_all;
    vm->ws_all = NULL;
    while (w) {
        lex_ws *next = w->next;
        w->vm = NULL;
        w->ws = NULL;
        w->closed = 1;
        ws_rx_reset(w);
        ws_events_clear(w);
        free(w->url);
        w->url = NULL;
        free(w->hs_headers);
        w->hs_headers = NULL;
        w->hs_len = 0;
        if (w->anchor_ref != LUA_NOREF && vm->L) {
            luaL_unref(vm->L, LUA_REGISTRYINDEX, w->anchor_ref);
            w->anchor_ref = LUA_NOREF;
        }
        w->next = NULL;
        w = next;
    }
}
