/** @file mqttx.h
 *  @brief 基于 libuv + libmosquitto 的异步 MQTT 客户端封装（类比 curl/ext/httpx.h）。
 *
 *  结构：一个 mqttx_client 拥有一个后台线程（libuv 事件循环），线程上可以同时
 *  跑多个 mqttx_conn 会话；前台线程通过 mqttx_connect / publish / subscribe 等
 *  投递作业，后台线程推进 mosquitto 的非阻塞 socket 与 mbedtls TLS，事件经线程
 *  安全队列回到 mqttx_client_pump（由前台每帧调用）里的回调。
 *
 *  线程约定：
 *    · 除 mqttx_client_pump 的回调外，所有 mqttx_* 调用都在调用线程（界面线程）；
 *    · event_fn 回调在 mqttx_client_pump 的调用线程执行，可安全操作 UI/Lua；
 *    · 会话句柄 mqttx_conn 可在任意时刻 destroy，之后后台以 id 忽略残留作业。
 */
#ifndef MQTTX_H
#define MQTTX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mqttx_client mqttx_client;
typedef struct mqttx_conn mqttx_conn;

/* 用户属性键值对（MQTT 5.0 CONNECT user property）。 */
#define MQTTX_MAX_USER_PROPS 32
typedef struct mqttx_prop {
    const char *key;
    const char *value;
} mqttx_prop;

/* 连接参数。所有字符串在调用时拷贝，调用后不必保活。 */
typedef struct mqttx_opts {
    const char *host;           /* 必填 */
    int         port;           /* 0 = 1883 */
    const char *client_id;      /* NULL/空串 = 自动生成（要求 clean_start=1） */
    const char *username;
    const char *password;
    int         keepalive;      /* 秒，默认 60；0 表示关闭心跳 */
    int         clean_start;    /* 默认 1 */
    int         protocol;       /* 3 = 3.1, 4 = 3.1.1（默认）, 5 = 5.0 */
    int         timeout_ms;     /* 连接/握手/等 CONNACK 总超时，默认 10000 */
    int         tls;            /* 1 启用 TLS（mqtts，mbedtls 实现） */
    const char *cafile;         /* PEM CA 文件；NULL/空 = 使用系统证书库（Windows） */
    const char *capath;         /* 额外 CA 目录 */
    const char *certfile;       /* 客户端证书（可选） */
    const char *keyfile;        /* 客户端私钥（可选，需与 certfile 同时给） */
    int         verify;         /* 1 校验证书链（默认）；0 不校验 */
    int         insecure;       /* 1 跳过主机名匹配（仍校验证书链） */
    const char *tls_version;    /* "tlsv1.2" / "tlsv1.3" / NULL=默认(1.2/1.3) */
    const char *will_topic;     /* 可选遗嘱 */
    const void *will_payload;
    size_t      will_payload_len;
    int         will_qos;
    int         will_retain;

    /* ---- 调试工作台扩展（Lua 调用方 memset 后保持 0 即可） ---- */
    int         ws;                     /* 1 = MQTT over WebSocket（transport=ws） */
    const char *ws_path;                /* WebSocket 路径，默认 "/mqtt" */
    const char *alpn;                   /* TLS ALPN 协议名，逗号分隔 */
    int         session_expiry_set;     /* 1 = 发送会话过期时间（秒） */
    uint32_t    session_expiry_interval;
    int         receive_maximum;        /* 0 = 不发送；1..65535 */
    uint32_t    maximum_packet_size;    /* 0 = 不发送 */
    int         topic_alias_maximum;    /* 0 = 不发送；1..65535 */
    int         request_response_information; /* -1 = 不发送；0/1 */
    int         request_problem_information;  /* -1 = 不发送；0/1 */
    const mqttx_prop *user_props;       /* CONNECT 用户属性 */
    int         user_prop_count;
} mqttx_opts;

/* MQTT 5.0 PUBLISH 属性（对应 MQTTX 的发布 Meta）。所有字符串/数组在调用时深拷贝；
 * 数值留空约定：payload_format_indicator = -1、message_expiry_interval = 0、
 * topic_alias = 0、subscription_identifier = 0 表示不发送该属性。 */
typedef struct mqttx_pub_props {
    const mqttx_prop *user_props;
    int         user_prop_count;
    const char *content_type;              /* UTF-8 字符串，NULL/空 = 不发送 */
    const char *response_topic;            /* 响应主题，NULL/空 = 不发送 */
    const char *correlation_data;          /* 关联数据（按 UTF-8 字节写入），NULL/空 = 不发送 */
    int         payload_format_indicator;  /* -1 = 不发送；0/1 发送字节属性 */
    uint32_t    message_expiry_interval;   /* 0 = 不发送；其余为秒 */
    int         topic_alias;               /* 0 = 不发送；1..65535 */
    uint32_t    subscription_identifier;   /* 0 = 不发送；1..268435455 */
} mqttx_pub_props;


enum mqttx_event_type {
    MQTX_EV_CONNECTED = 1,      /* status = CONNACK 返回码（0 成功） */
    MQTX_EV_DISCONNECTED,       /* status = 0（用户断开）或错误码；err 说明 */
    MQTX_EV_MESSAGE,            /* topic/payload/qos/retain/mid */
    MQTX_EV_PUBLISHED,          /* status = 0 或错误码；mid */
    MQTX_EV_SUBSCRIBED,         /* status = 0 或错误码；qos = granted qos；mid */
    MQTX_EV_UNSUBSCRIBED        /* status = 0 或错误码；mid */
};

typedef struct mqttx_event {
    int         type;           /* mqttx_event_type */
    int         status;
    int         mid;
    int         qos;
    int         retain;
    const char *topic;          /* MESSAGE 有效 */
    const void *payload;        /* MESSAGE 有效，二进制安全 */
    size_t      payload_len;
    char        err[256];
} mqttx_event;

typedef void (*mqttx_event_fn)(void *user, mqttx_conn *conn, const mqttx_event *ev);

typedef struct mqttx_host {
    void *user;
    void (*wake)(void *user);   /* 后台线程有事件时调用（可 NULL）；需线程安全 */
} mqttx_host;

/* 创建客户端并启动后台 libuv 线程；失败返回 NULL。 */
mqttx_client *mqttx_client_new(const mqttx_host *host);
/* 前台线程调用：把完成/事件队列逐条回调出去，返回回调条数（非阻塞）。 */
int mqttx_client_pump(mqttx_client *c);
/* 停线程并释放。仍在册的前台会话句柄由调用方先 mqttx_conn_destroy。 */
void mqttx_client_free(mqttx_client *c);

/* 新建连接（立即投递 CONNECT 作业，事件异步回来）。失败返回 NULL。 */
mqttx_conn *mqttx_connect(mqttx_client *c, const mqttx_opts *opts,
                          mqttx_event_fn cb, void *user);
/* MQTT 5.0 发布（可带 PUBLISH 属性）。topic 允许为空串但此时必须给 topic_alias。 */
bool mqttx_publish_v5(mqttx_conn *conn, const char *topic, const void *payload,
                      size_t len, int qos, bool retain, const mqttx_pub_props *props);
bool mqttx_publish(mqttx_conn *conn, const char *topic, const void *payload,
                   size_t len, int qos, bool retain);
bool mqttx_subscribe(mqttx_conn *conn, const char *topic, int qos);
bool mqttx_unsubscribe(mqttx_conn *conn, const char *topic);
void mqttx_disconnect(mqttx_conn *conn);
/* 销毁前台会话句柄（释放 conn 本身）；后台会话稍后由 DESTROY 作业清理。 */
void mqttx_conn_destroy(mqttx_conn *conn);

#ifdef __cplusplus
}
#endif

#endif /* MQTTX_H */
