/** @file lua_http.c
 *  @brief 脚本里的 `http` 模块：**在协程里同步地写**、**在后台异步地跑**。
 *
 *  脚本侧看到的是这一对（接口说明见 lua/api/http.lua）：
 *
 *      local res, err = http.get("https://example.com/api")
 *      local res, err = http.post(url, body, { headers = { … } })
 *      local res, err = http.request({ url = …, method = "PUT", body = … })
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

/* 一个在途请求。task 指向等它的协程；协程不会在等待期间死掉（只有关闭虚拟机
 * 才会整表拆掉，而那条路径先拆客户端、不会回调），所以这里不需要失效标记。 */
struct lex_http_job {
    lua_ext_vm *vm;
    httpx_req *req;
    lex_task *task;
    struct lex_http_job *next;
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
    { "request", lex_l_http_request },
    { "get",     lex_l_http_get },
    { "post",    lex_l_http_post },
    { "pending", lex_l_http_pending },
    { NULL, NULL }
};

/* ==========================================================================*/
/*  六、生命周期（由 lua_sys.c 调用）                                          */
/* ==========================================================================*/

void lex_http_register(lua_ext_vm *vm) {
    lua_State *L;
    if (!vm || !vm->L) return;
    L = vm->L;

    lua_newtable(L);
    lua_pushlightuserdata(L, vm);
    luaL_setfuncs(L, lex_http_funcs, 1);
    lua_pushliteral(L, "1.0");
    lua_setfield(L, -2, "version");
    lua_setglobal(L, "http");
}

void lex_http_pump(lua_ext_vm *vm) {
    if (vm && vm->http) httpx_client_pump(vm->http);
}

void lex_http_shutdown(lua_ext_vm *vm) {
    if (!vm) return;
    /* 先 free 客户端：它会 join 后台线程，在途请求按"丢弃、不回调"处理。
     * 之后作业表就只是些没人认领的记录，直接 free 即可。 */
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
}
