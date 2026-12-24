/** @file lua_ext_internal.h
 *  @brief lua/ext 内部共享：虚拟机结构、主题总线的 C 接口。
 *
 *  lua_sys.c 是总线的实现（订阅表 / 缓存 / 协程调度），lua_serial.c 只是往总线
 *  上挂几条"主题通道"。两边都要看到 vm 与这几个函数，但外面（uartview.c）只
 *  需要 lua_ext.h，所以这层是内部头，不要 include 到宿主里。
 */
#ifndef LUA_EXT_INTERNAL_H
#define LUA_EXT_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lua.h"
#include "lauxlib.h"

#include "lua_ext.h"

#define LEX_TOPIC_CAP   192     /* 主题最长长度（"serial/rts/get" 才 14） */
#define LEX_TASK_MAX    64      /* 一个虚拟机最多同时挂 64 个协程 */
#define LEX_SUB_MAX     32      /* 订阅条数上限 */
#define LEX_RETAIN_MAX  32      /* 缓存主题数上限（sys.request 的"直接返回"靠它） */
#define LEX_PROV_MAX    16      /* 主题处理者条数上限 */
#define LEX_ERR_CAP     512

/* 主题处理者：由 C 实现，挂在**精确主题**上（不带通配符）。
 *
 *  pub 在有人 publish 这个主题时调用，参数已经在 L 的栈上（第 1 个起）；
 *  get 在 sys.request 这个主题时调用，自己把结果 push 到 L 上并返回结果个数。
 *  serial/tx 只有 pub（发布即动作），serial/rts/get 只有 get（取值即应答）。
 *
 *  L 一定是**当前正在执行的那个线程**（脚本在协程里就传协程），不是主线程——
 *  否则 push 出来的值不在 C 函数的返回栈上，request 会拿到调用参数而不是结果。
 */
typedef void (*lex_pub_fn)(lua_ext_vm *vm, lua_State *L, const char *topic, int narg);
typedef int (*lex_get_fn)(lua_ext_vm *vm, lua_State *L, const char *topic);

typedef struct lex_prov {
    char topic[LEX_TOPIC_CAP];
    lex_pub_fn pub;
    lex_get_fn get;
} lex_prov;

typedef struct lex_sub {
    char topic[LEX_TOPIC_CAP];   /* 订阅时写的主题，可含 # / + */
    int fn_ref;                  /* 回调函数在 registry 里的引用 */
} lex_sub;

typedef struct lex_retain {
    char topic[LEX_TOPIC_CAP];
    char *data;                  /* malloc 的字节串，可以是二进制 */
    size_t len;
} lex_retain;

enum {
    LEX_TASK_DEAD = 0,
    LEX_TASK_READY,        /* 等下一轮 pump 就 resume */
    LEX_TASK_WAIT_MS,      /* sys.wait */
    LEX_TASK_WAIT_TOPIC,   /* sys.request 等这个主题的发布 */
    LEX_TASK_WAIT_HTTP,    /* http.* 等请求完成（回调里转 READY，没有到期时刻） */
    LEX_TASK_WAIT_WS,      /* http.websocket 握手 / ws:recv 等帧（lua_http.c 投递结果） */
    LEX_TASK_WAIT_MQTT,    /* mqtt.connect / publish / subscribe / recv 等事件（lua_mqtt.c） */
    LEX_TASK_RUNNING       /* 正在 resume，出这个状态说明协程自己 yield 了 */
};

typedef struct lex_task {
    lua_State *co;               /* 协程；它同时在 registry 里有一份引用（ref） */
    int ref;
    int state;
    int narg;                    /* 恢复时要交回去的实参个数（首次 resume 是函数+参数） */
    int value_ref;               /* resume 前要压进去的第 1 个返回值（registry 引用） */
    int value2_ref;              /* 第 2 个返回值（http 失败时的 err；通常 NO_REF） */
    uint64_t due;                /* WAIT_MS 的到期时刻 */
    char topic[LEX_TOPIC_CAP];   /* WAIT_TOPIC 等的主题，可含通配符 */
    void *wait_ws;               /* WAIT_WS：等的 WebSocket 句柄（lua_http.c 的 lex_ws） */
    int wait_ws_kind;            /* WAIT_WS：0 = 等握手，1 = 等下一帧 */
    void *wait_mq;               /* WAIT_MQTT：等的 MQTT 连接（lua_mqtt.c 的 lex_mq_conn） */
    int wait_mq_kind;            /* WAIT_MQTT：MQOP_* 操作类型 */
    struct lex_task *next;
} lex_task;

/* 一个在途 HTTP 请求。由 lua_http.c 申请，完成回调里销账；虚拟机关闭时整表释放
 * （先 free 客户端再放这张表 —— 客户端拆的时候不会回调，见 lex_http_shutdown）。 */
typedef struct lex_http_job lex_http_job;
typedef struct lex_ws lex_ws;
typedef struct lex_mq_conn lex_mq_conn;
struct mqttx_client;

struct lua_ext_vm {
    lua_State *L;
    lua_ext_host host;
    uint64_t now;                /* pump 传进来的宿主时钟 */
    uint64_t deadline;           /* 最近的 WAIT_MS 到期时刻（0 = 没有） */
    lex_task *tasks;
    int task_count;
    lex_task *running;           /* 正在跑的 task（sys.wait / sys.request 认它） */
    lex_sub subs[LEX_SUB_MAX];
    int sub_count;
    lex_retain retain[LEX_RETAIN_MAX];
    int retain_count;
    lex_prov prov[LEX_PROV_MAX];
    int prov_count;

    /* HTTP。客户端懒建：脚本一次都不发请求就不起后台线程。 */
    struct httpx_client *http;
    lex_http_job *http_jobs;
    int http_busy;               /* 在途请求数（http.pending 用，也是 job 表长度） */
    lex_ws *ws_all;              /* WebSocket 用户数据链表（lua_http.c 维护） */
    struct mqttx_client *mqtt;   /* MQTT 异步客户端（懒建，lua_mqtt.c 维护） */
    lex_mq_conn *mq_conns;       /* Lua MQTT 连接链表（userdata 指针，关闭时摘链） */
    int mq_busy;                 /* 已连接 MQTT 会话数（lua_ext_alive 用） */

    /* 中断守卫：每 guard_count 条指令问一次 guard(guard_user)，false 就抛错。
     * 钩子本身常驻（只装一次），回调为空时立刻返回。 */
    bool (*guard)(void *user);
    void *guard_user;
    int guard_count;

    char err[LEX_ERR_CAP];
    int errors;

    /* sys.exit 的请求。Lua 侧只能抛错终止当前这一段，收拾残局是宿主的事
     * （stop_all 不能在 resume 进行中做）。exit_msg 非空表示"字符串参数"模式：
     * 它当错误信息报，退出码固定 1。 */
    bool exit_pending;
    int exit_code;
    char exit_msg[LEX_ERR_CAP];

    /* 顶层 chunk 正在 lua_pcall 里跑。lua_ext_alive 要把它算进"没结束"——
     * 脚本可能还没建任何协程，这时候只有这一个信号能说明"命令还在跑"。 */
    bool in_run;
};

/* ---- 总线（lua_sys.c） ---- */
void lex_bus_init(lua_ext_vm *vm);
void lex_bus_cleanup(lua_ext_vm *vm);
/* 从 C 侧发布：data 可以是二进制；retain=true 时同时更新 request 的缓存。
 * L 是"当前线程"：脚本里发布就传协程，宿主投递 rx 就传主线程。 */
void lex_bus_publish(lua_ext_vm *vm, lua_State *L, const char *topic,
                     const char *data, size_t len, bool retain);
/* 挂一个主题处理者（精确主题）。 */
void lex_bus_bind(lua_ext_vm *vm, const char *topic, lex_pub_fn pub, lex_get_fn get);
/* MQTT 主题匹配：pattern 可含 + / #，topic 是具体主题。匹配返回 true。 */
bool lex_topic_match(const char *pattern, const char *topic);
/* 把 Lua 值（string / 字节数组 table / number / boolean）转成字节串。
 * 返回 malloc 的缓冲（调用方 free），失败返回 NULL、*len=0。 */
char *lex_value_bytes(lua_State *L, int idx, size_t *len);
/* 往宿主的 print 通道写一行（带 '\n' 由它补）。 */
void lex_print(lua_ext_vm *vm, const char *fmt, ...);
/* 记录一次脚本错误（同时 print 出去），保留最后一条给宿主显示。 */
void lex_fail(lua_ext_vm *vm, const char *fmt, ...);

/* ---- serial 通道（lua_serial.c） ---- */
void lex_serial_register(lua_ext_vm *vm);

/* ---- bytes 模块（lua_bytes.c） ---- */
void lex_bytes_register(lua_ext_vm *vm);

/* ---- json 模块（lua_json.c，包装 jansson） ---- */
void lex_json_register(lua_ext_vm *vm);

/* ---- regex 模块（lua_regex.c，包装 pcre2） ---- */
void lex_regex_register(lua_ext_vm *vm);

/* ---- crypto 模块（lua_crypto.c，包装 mbedtls 的 md5/sha/aes/base64 + 自带 CRC） ---- */
void lex_crypto_register(lua_ext_vm *vm);

/* ---- python 模块（lua_python.c，内嵌 CPython 解释器供 Lua 调用） ---- */
void lex_python_register(lua_ext_vm *vm);

/* ---- mqtt 模块（lua_mqtt.c，包装 mosquitto/ext/mqttx） ---- */
void lex_mqtt_register(lua_ext_vm *vm);
void lex_mqtt_pump(lua_ext_vm *vm);
void lex_mqtt_stop_all(lua_ext_vm *vm);
void lex_mqtt_shutdown(lua_ext_vm *vm);

/* ---- http 模块（lua_http.c，包装 curl/ext/httpx，含 WebSocket） ---- */
void lex_http_register(lua_ext_vm *vm);
/* stop_all：取消在途 HTTP 请求并关闭所有 WebSocket 连接（不回调已丢弃的任务）。 */
void lex_http_stop_all(lua_ext_vm *vm);
/* 把已经返回的结果搬给等着的协程（lua_ext_pump 每帧先调它）。 */
void lex_http_pump(lua_ext_vm *vm);
/* 关虚拟机之前拆掉：丢弃在途请求、释放客户端与作业表（不会回调）。 */
void lex_http_shutdown(lua_ext_vm *vm);

#endif /* LUA_EXT_INTERNAL_H */
