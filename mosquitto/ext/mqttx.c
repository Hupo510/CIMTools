/** @file mqttx.c
 *  @brief libuv + libmosquitto 异步 MQTT 客户端（线程/队列模型同 curl/ext/httpx）。
 *
 *  后台线程：一个 libuv 事件循环 + uv_async 接收前台的作业（连接、发布、订阅、
 *  断开、销毁）。每个会话的 mosquitto 实例使用非阻塞 socket，由 uv_poll 监听
 *  可读/可写（仅在有输出或握手需要写时挂可写），uv_timer 每 200ms 推进 keepalive
 *  与连接超时。mosquitto 的同步回调在后台线程里被调用，立即转成 mqttx_event
 *  拷贝进前台事件队列，并调用 host.wake 唤醒界面线程。
 *
 *  前台线程：mqttx_client_pump 把事件队列中的回调按顺序派发给 mqttx_conn->cb。
 *  所有 mosquitto/mbedtls 调用因此只发生在后台线程；Lua/UI 只在前台线程。
 */
#include "mqttx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <uv.h>
#include <mosquitto.h>

#define MQTX_DEFAULT_PORT       1883
#define MQTX_DEFAULT_KEEPALIVE  60
#define MQTX_DEFAULT_TIMEOUT_MS 10000
#define MQTX_TIMER_MS           200
#define MQTX_DISC_FORCE_MS      1500

enum {
    MJ_CONNECT = 1,
    MJ_PUBLISH,
    MJ_SUBSCRIBE,
    MJ_UNSUBSCRIBE,
    MJ_DISCONNECT,
    MJ_DESTROY
};

enum {
    SESS_CONNECTING = 0,
    SESS_CONNECTED,
    SESS_CLOSED
};

typedef struct mqttx_job {
    struct mqttx_job *next;
    int kind;
    uint64_t id;

    /* MJ_CONNECT 参数（全部深拷贝） */
    mqttx_opts opts;
    char *cp_host;
    char *cp_client_id;
    char *cp_username;
    char *cp_password;
    char *cp_cafile;
    char *cp_capath;
    char *cp_certfile;
    char *cp_keyfile;
    char *cp_tls_version;
    char *cp_will_topic;
    void *will_payload;
    char *cp_ws_path;
    char *cp_alpn;
    mqttx_prop *up_props;
    int up_count;

    /* PUBLISH / SUBSCRIBE / UNSUBSCRIBE */
    char *topic;
    void *payload;
    size_t payload_len;
    int qos;
    int retain;
    /* MJ_PUBLISH 的 MQTT 5.0 属性（has_pprops=1 时有效） */
    int has_pprops;
    char *pp_content_type;
    char *pp_response_topic;
    char *pp_corr_data;
    mqttx_prop *pp_props;
    int pp_count;
    int pp_pfi;
    uint32_t pp_expiry;
    int pp_alias;
    uint32_t pp_subid;
} mqttx_job;

typedef struct mqttx_ev_slot {
    struct mqttx_ev_slot *next;
    uint64_t id;
    mqttx_event ev;
    char *topic;
    void *payload;
} mqttx_ev_slot;

typedef struct mqttx_sess {
    struct mqttx_sess *next;
    mqttx_client *client;
    uint64_t id;
    struct mosquitto *mosq;
    uv_poll_t poll;
    uv_timer_t timer;
    int poll_init;
    int timer_init;
    int poll_events;
    int poll_closing;
    int timer_closing;
    int closes_pending;
    int state;              /* SESS_* */
    int connected;
    int need_close;
    int closing;
    int disconnect_sent;    /* 已向前台推送过 DISCONNECTED */
    int user_disconnecting;
    uint64_t connect_deadline;
    uint64_t force_close_at;
    int timeout_ms;
    int protocol;           /* 3/4/5：发布属性仅 5 支持 */
    struct { int mid; char topic[256]; } psub[16];
    int psub_n;
    struct { int mid; char topic[256]; } punsub[16];
    int punsub_n;
} mqttx_sess;

struct mqttx_conn {
    mqttx_client *c;
    uint64_t id;
    mqttx_event_fn cb;
    void *user;
    struct mqttx_conn *next;    /* client->conns（仅前台线程维护） */
};


struct mqttx_client {
    mqttx_host host;
    uv_thread_t thread;
    uv_mutex_t mu;
    uv_sem_t ready;
    uv_loop_t loop;
    uv_async_t async;
    int thread_started;
    int init_failed;            /* 后台线程建 loop/async 失败：mqttx_client_new 据此返回 NULL */
    int stop;                   /* 前台写（持 mu），后台读（持 mu） */
    int next_id;                /* 仅前台线程 */
    mqttx_conn *conns;          /* 仅前台线程：在册前台句柄 */
    mqttx_job *job_head, *job_tail;       /* mu 保护 */
    mqttx_ev_slot *ev_head, *ev_tail;     /* mu 保护 */
    mqttx_sess *sessions;       /* 仅后台线程 */
};

/* ==========================================================================*/
/*  小工具                                                                     */
/* ==========================================================================*/

static char *mx_strdup(const char *s)
{
    size_t n;
    char *p;
    if(!s) return NULL;
    n = strlen(s);
    p = (char *)malloc(n + 1);
    if(p) memcpy(p, s, n + 1);
    return p;
}

static void *mx_memdup(const void *p, size_t n)
{
    void *q;
    if(!p || n == 0) return NULL;
    q = malloc(n);
    if(q) memcpy(q, p, n);
    return q;
}

static const char *mx_strerror(int rc)
{
    const char *s = mosquitto_strerror(rc);
    return (s && s[0]) ? s : "未知 MQTT 错误";
}

static const char *mx_connack_text(int rc)
{
    if(rc == 0) return "";
    if(rc >= 1 && rc <= 5){
        static const char *const msg[] = {
            "", "协议版本不被支持", "客户端标识无效", "服务端不可用",
            "用户名或密码错误", "未授权"
        };
        return msg[rc];
    }
    {
        const char *s = mosquitto_connack_string(rc);
        if(s && s[0]) return s;
    }
    return "连接被拒绝";
}

static void mx_job_free(mqttx_job *j)
{
    if(!j) return;
    free(j->cp_host); free(j->cp_client_id); free(j->cp_username); free(j->cp_password);
    free(j->cp_cafile); free(j->cp_capath); free(j->cp_certfile); free(j->cp_keyfile);
    free(j->cp_tls_version); free(j->cp_will_topic); free(j->will_payload);
    free(j->cp_ws_path); free(j->cp_alpn);
    if(j->up_props){
        for(int i = 0; i < j->up_count; i++){
            free((void *)j->up_props[i].key);
            free((void *)j->up_props[i].value);
        }
        free(j->up_props);
    }
    free(j->pp_content_type); free(j->pp_response_topic); free(j->pp_corr_data);
    if(j->pp_props){
        for(int i = 0; i < j->pp_count; i++){
            free((void *)j->pp_props[i].key);
            free((void *)j->pp_props[i].value);
        }
        free(j->pp_props);
    }
    free(j->topic); free(j->payload);
    free(j);
}

static void mx_push_event_raw(mqttx_client *c, uint64_t id, const mqttx_event *ev,
                              const char *topic, const void *payload, size_t plen)
{
    mqttx_ev_slot *s;
    if(!c || !ev) return;
    s = (mqttx_ev_slot *)calloc(1, sizeof *s);
    if(!s) return;
    s->id = id;
    s->ev = *ev;
    s->ev.topic = NULL;
    s->ev.payload = NULL;
    s->ev.payload_len = 0;
    if(topic){
        s->topic = mx_strdup(topic);
        if(!s->topic){ free(s); return; }
        s->ev.topic = s->topic;
    }
    if(payload && plen > 0){
        s->payload = mx_memdup(payload, plen);
        if(!s->payload){ free(s->topic); free(s); return; }
        s->ev.payload = s->payload;
        s->ev.payload_len = plen;
    }
    uv_mutex_lock(&c->mu);
    if(c->ev_tail) c->ev_tail->next = s; else c->ev_head = s;
    c->ev_tail = s;
    uv_mutex_unlock(&c->mu);
    if(c->host.wake) c->host.wake(c->host.user);
}

static void mx_push_simple(mqttx_client *c, uint64_t id, int type, int status,
                           int mid, int qos, const char *err)
{
    mqttx_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.status = status;
    ev.mid = mid;
    ev.qos = qos;
    if(err) snprintf(ev.err, sizeof ev.err, "%s", err);
    mx_push_event_raw(c, id, &ev, NULL, NULL, 0);
}

static void mx_push_topic_simple(mqttx_client *c, uint64_t id, int type, int status,
                                 int mid, int qos, const char *err, const char *topic)
{
    mqttx_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.status = status;
    ev.mid = mid;
    ev.qos = qos;
    if(err) snprintf(ev.err, sizeof ev.err, "%s", err);
    mx_push_event_raw(c, id, &ev, topic ? topic : "", NULL, 0);
}

static void mx_pending_add(void *list, int *count, int mid, const char *topic)
{
    struct { int mid; char topic[256]; } *arr = (void *)list;
    if(!arr || !count || *count >= 16 || mid <= 0) return;
    arr[*count].mid = mid;
    snprintf(arr[*count].topic, sizeof arr[*count].topic, "%s", topic ? topic : "");
    (*count)++;
}

static const char *mx_pending_take(void *list, int *count, int mid, char *out, size_t cap)
{
    struct { int mid; char topic[256]; } *arr = (void *)list;
    int i, j;
    if(out && cap) out[0] = 0;
    if(!arr || !count) return NULL;
    for(i = 0; i < *count; i++){
        if(arr[i].mid == mid){
            if(out && cap) snprintf(out, cap, "%s", arr[i].topic);
            for(j = i; j + 1 < *count; j++) arr[j] = arr[j + 1];
            (*count)--;
            return out;
        }
    }
    return NULL;
}

/* ==========================================================================*/
/*  后台线程：会话管理                                                         */
/* ==========================================================================*/

/* 前向声明 */
static void mx_sess_poll_cb(uv_poll_t *h, int status, int events);
static void mx_sess_timer_cb(uv_timer_t *t);

static void mx_sess_update_poll_arm(mqttx_sess *s)
{
    int ev;
    if(!s || !s->poll_init || s->closing || s->poll_closing) return;
    ev = UV_READABLE;
    if(s->mosq && !s->need_close && mosquitto_want_write(s->mosq)) ev |= UV_WRITABLE;
    if(ev == s->poll_events) return;
    if(uv_poll_start(&s->poll, ev, mx_sess_poll_cb) != 0) return;
    s->poll_events = ev;
}

static void mx_sess_handle_closed(uv_handle_t *h)
{
    mqttx_sess *s = (mqttx_sess *)h->data;
    if(!s) return;
    s->closes_pending--;
    if(s->closes_pending <= 0){
        free(s);
    }
}

static void mx_sess_close(mqttx_sess *s)
{
    mqttx_client *c;
    int pending = 0;
    if(!s || s->closing) return;
    s->closing = 1;
    c = s->client;
    if(c){
        mqttx_sess **pp = &c->sessions;
        while(*pp){
            if(*pp == s){ *pp = s->next; break; }
            pp = &(*pp)->next;
        }
    }
    s->next = NULL;
    if(s->poll_init && !s->poll_closing){
        s->poll.data = s;
        uv_poll_stop(&s->poll);
        uv_close((uv_handle_t *)&s->poll, mx_sess_handle_closed);
        s->poll_closing = 1;
        pending++;
    }
    if(s->timer_init && !s->timer_closing){
        s->timer.data = s;
        uv_timer_stop(&s->timer);
        uv_close((uv_handle_t *)&s->timer, mx_sess_handle_closed);
        s->timer_closing = 1;
        pending++;
    }
    if(s->mosq){
        mosquitto_destroy(s->mosq);
        s->mosq = NULL;
    }
    s->state = SESS_CLOSED;
    s->connected = 0;
    if(pending == 0){
        free(s);
    }else{
        s->closes_pending = pending;
    }
}

static mqttx_sess *mx_sess_find(mqttx_client *c, uint64_t id)
{
    mqttx_sess *s;
    for(s = c ? c->sessions : NULL; s; s = s->next){
        if(s->id == id) return s;
    }
    return NULL;
}

/* 回调：mosquitto 后台线程内同步调用 */
static void mx_on_connect(struct mosquitto *mosq, void *obj, int rc)
{
    mqttx_sess *s = (mqttx_sess *)obj;
    (void)mosq;
    if(!s || !s->client) return;
    if(rc == 0){
        s->state = SESS_CONNECTED;
        s->connected = 1;
        mx_push_simple(s->client, s->id, MQTX_EV_CONNECTED, 0, 0, 0, "");
    }else{
        const char *txt = mx_connack_text(rc);
        mx_push_simple(s->client, s->id, MQTX_EV_CONNECTED, rc, 0, 0, txt);
    }
}

static void mx_on_disconnect(struct mosquitto *mosq, void *obj, int rc)
{
    mqttx_sess *s = (mqttx_sess *)obj;
    (void)mosq;
    if(!s || !s->client) return;
    s->connected = 0;
    s->need_close = 1;
    if(!s->disconnect_sent){
        s->disconnect_sent = 1;
        mx_push_simple(s->client, s->id, MQTX_EV_DISCONNECTED, rc, 0, 0,
                       rc ? mx_strerror(rc) : "");
    }
}

static void mx_on_publish(struct mosquitto *mosq, void *obj, int mid)
{
    mqttx_sess *s = (mqttx_sess *)obj;
    (void)mosq;
    if(!s || !s->client) return;
    mx_push_simple(s->client, s->id, MQTX_EV_PUBLISHED, 0, mid, 0, "");
}

static void mx_on_message(struct mosquitto *mosq, void *obj, const struct mosquitto_message *msg)
{
    mqttx_sess *s = (mqttx_sess *)obj;
    mqttx_event ev;
    (void)mosq;
    if(!s || !s->client || !msg) return;
    memset(&ev, 0, sizeof ev);
    ev.type = MQTX_EV_MESSAGE;
    ev.mid = msg->mid;
    ev.qos = msg->qos;
    ev.retain = msg->retain ? 1 : 0;
    ev.payload_len = msg->payloadlen > 0 ? (size_t)msg->payloadlen : 0;
    mx_push_event_raw(s->client, s->id, &ev, msg->topic ? msg->topic : "",
                      msg->payload, ev.payload_len);
}

static void mx_on_subscribe(struct mosquitto *mosq, void *obj, int mid,
                            int qos_count, const int *granted_qos)
{
    mqttx_sess *s = (mqttx_sess *)obj;
    int granted = 0;
    (void)mosq;
    if(!s || !s->client) return;
    if(qos_count > 0 && granted_qos) granted = granted_qos[0];
    {
        char topic[256];
        mx_pending_take(s->psub, &s->psub_n, mid, topic, sizeof topic);
        if(granted >= 0x80){
            char err[64];
            snprintf(err, sizeof err, "订阅被拒绝（0x%02X）", granted);
            mx_push_topic_simple(s->client, s->id, MQTX_EV_SUBSCRIBED, granted, mid, 0, err, topic[0] ? topic : NULL);
        }else{
            mx_push_topic_simple(s->client, s->id, MQTX_EV_SUBSCRIBED, 0, mid, granted & 0x03, "", topic[0] ? topic : NULL);
        }
    }
}

static void mx_on_unsubscribe(struct mosquitto *mosq, void *obj, int mid)
{
    mqttx_sess *s = (mqttx_sess *)obj;
    (void)mosq;
    if(!s || !s->client) return;
    {
        char topic[256];
        mx_pending_take(s->punsub, &s->punsub_n, mid, topic, sizeof topic);
        mx_push_topic_simple(s->client, s->id, MQTX_EV_UNSUBSCRIBED, 0, mid, 0, "", topic[0] ? topic : NULL);
    }
}

/* 后台线程：处理一条作业 */
static void mx_process_job(mqttx_client *c, mqttx_job *j)
{
    mqttx_sess *s;

    switch(j->kind){
    case MJ_CONNECT: {
        const mqttx_opts *o = &j->opts;
        struct mosquitto *mosq;
        int rc;
        intptr_t raw_sock;
        int timeout_ms = o->timeout_ms > 0 ? o->timeout_ms : MQTX_DEFAULT_TIMEOUT_MS;
        s = (mqttx_sess *)calloc(1, sizeof *s);
        if(!s){
            mx_push_simple(c, j->id, MQTX_EV_DISCONNECTED, MOSQ_ERR_NOMEM, 0, 0, "内存不足");
            return;
        }
        s->client = c;
        s->id = j->id;
        s->timeout_ms = timeout_ms;
        s->protocol = o->protocol;
        s->state = SESS_CONNECTING;

        mosq = mosquitto_new((o->client_id && o->client_id[0]) ? o->client_id : NULL,
                             o->clean_start ? true : false, s);
        if(!mosq){
            mx_push_simple(c, j->id, MQTX_EV_DISCONNECTED, MOSQ_ERR_NOMEM, 0, 0,
                           "创建 MQTT 客户端失败（客户端 ID 无效或内存不足）");
            free(s);
            return;
        }
        s->mosq = mosq;
        mosquitto_connect_callback_set(mosq, mx_on_connect);
        mosquitto_disconnect_callback_set(mosq, mx_on_disconnect);
        mosquitto_publish_callback_set(mosq, mx_on_publish);
        mosquitto_message_callback_set(mosq, mx_on_message);
        mosquitto_subscribe_callback_set(mosq, mx_on_subscribe);
        mosquitto_unsubscribe_callback_set(mosq, mx_on_unsubscribe);

        if(o->protocol == MQTT_PROTOCOL_V31 || o->protocol == MQTT_PROTOCOL_V311 ||
           o->protocol == MQTT_PROTOCOL_V5){
            mosquitto_int_option(mosq, MOSQ_OPT_PROTOCOL_VERSION, o->protocol);
        }
        mosquitto_int_option(mosq, MOSQ_OPT_TCP_NODELAY, 1);
        if(o->ws){
            /* mosq_t_ws = 2：内置 WebSocket 传输；路径默认 /mqtt */
            mosquitto_int_option(mosq, MOSQ_OPT_TRANSPORT, 2);
            mosquitto_string_option(mosq, MOSQ_OPT_HTTP_PATH,
                                    (o->ws_path && o->ws_path[0]) ? o->ws_path : "/mqtt");
        }

        if((o->username || o->password) &&
           mosquitto_username_pw_set(mosq, o->username, o->password) != MOSQ_ERR_SUCCESS){
            goto fail_client;
        }
        if(o->will_topic && o->will_topic[0]){
            if(o->will_payload_len > 2147483647u ||
               mosquitto_will_set(mosq, o->will_topic, (int)o->will_payload_len,
                                  o->will_payload, o->will_qos, o->will_retain ? true : false)
                   != MOSQ_ERR_SUCCESS){
                goto fail_client;
            }
        }
        if(o->tls){
            int use_os = (o->cafile && o->cafile[0]) || (o->capath && o->capath[0]) ? 0 : 1;
            if(use_os) mosquitto_int_option(mosq, MOSQ_OPT_TLS_USE_OS_CERTS, 1);
            mosquitto_tls_insecure_set(mosq, o->insecure ? true : false);
            rc = mosquitto_tls_set(mosq,
                                   (o->cafile && o->cafile[0]) ? o->cafile : NULL,
                                   (o->capath && o->capath[0]) ? o->capath : NULL,
                                   (o->certfile && o->certfile[0]) ? o->certfile : NULL,
                                   (o->keyfile && o->keyfile[0]) ? o->keyfile : NULL,
                                   NULL);
            if(rc == MOSQ_ERR_SUCCESS){
                rc = mosquitto_tls_opts_set(mosq, o->verify ? 1 : 0, /* 0=不校验证书, 非0=校验证书 */
                                            (o->tls_version && o->tls_version[0]) ? o->tls_version : NULL,
                                            NULL);
            }
            if(rc == MOSQ_ERR_SUCCESS && o->alpn && o->alpn[0]){
                rc = mosquitto_string_option(mosq, MOSQ_OPT_TLS_ALPN, o->alpn);
            }
            if(rc != MOSQ_ERR_SUCCESS){
                char eb[220];
                snprintf(eb, sizeof eb, "TLS 配置失败：%s", mx_strerror(rc));
                mx_push_simple(c, j->id, MQTX_EV_DISCONNECTED, rc, 0, 0, eb);
                mosquitto_destroy(mosq);
                free(s);
                return;
            }
        }

        {
            mosquitto_property *cprops = NULL;
            int prc = MOSQ_ERR_SUCCESS;
            int port_val = o->port > 0 ? o->port : MQTX_DEFAULT_PORT;
            int ka_val = o->keepalive > 0 ? o->keepalive : MQTX_DEFAULT_KEEPALIVE;
            if(o->protocol == MQTT_PROTOCOL_V5){
                if(o->session_expiry_set)
                    prc = mosquitto_property_add_int32(&cprops, MQTT_PROP_SESSION_EXPIRY_INTERVAL,
                                                       o->session_expiry_interval);
                if(prc == MOSQ_ERR_SUCCESS && o->receive_maximum > 0 && o->receive_maximum <= 65535)
                    prc = mosquitto_property_add_int16(&cprops, MQTT_PROP_RECEIVE_MAXIMUM,
                                                       (uint16_t)o->receive_maximum);
                if(prc == MOSQ_ERR_SUCCESS && o->maximum_packet_size > 0)
                    prc = mosquitto_property_add_int32(&cprops, MQTT_PROP_MAXIMUM_PACKET_SIZE,
                                                       o->maximum_packet_size);
                if(prc == MOSQ_ERR_SUCCESS && o->topic_alias_maximum > 0 && o->topic_alias_maximum <= 65535)
                    prc = mosquitto_property_add_int16(&cprops, MQTT_PROP_TOPIC_ALIAS_MAXIMUM,
                                                       (uint16_t)o->topic_alias_maximum);
                if(prc == MOSQ_ERR_SUCCESS && o->request_response_information >= 0)
                    prc = mosquitto_property_add_byte(&cprops, MQTT_PROP_REQUEST_RESPONSE_INFORMATION,
                                                      o->request_response_information ? 1 : 0);
                if(prc == MOSQ_ERR_SUCCESS && o->request_problem_information >= 0)
                    prc = mosquitto_property_add_byte(&cprops, MQTT_PROP_REQUEST_PROBLEM_INFORMATION,
                                                      o->request_problem_information ? 1 : 0);
                for(int i = 0; prc == MOSQ_ERR_SUCCESS && i < o->user_prop_count && i < MQTTX_MAX_USER_PROPS; i++){
                    if(!o->user_props || !o->user_props[i].key || !o->user_props[i].key[0]) continue;
                    prc = mosquitto_property_add_string_pair(&cprops, MQTT_PROP_USER_PROPERTY,
                                                             o->user_props[i].key,
                                                             o->user_props[i].value ? o->user_props[i].value : "");
                }
                if(prc == MOSQ_ERR_SUCCESS){
                    rc = mosquitto_connect_bind_async_v5(mosq, o->host, port_val, ka_val, NULL, cprops);
                }else{
                    rc = prc;
                }
                mosquitto_property_free_all(&cprops);
            }else{
                rc = mosquitto_connect_async(mosq, o->host, port_val, ka_val);
            }
        }
        if(rc != MOSQ_ERR_SUCCESS){
            char eb[220];
            snprintf(eb, sizeof eb, "连接 %s 失败：%s", o->host, mx_strerror(rc));
            mx_push_simple(c, j->id, MQTX_EV_DISCONNECTED, rc, 0, 0, eb);
            mosquitto_destroy(mosq);
            free(s);
            return;
        }

        raw_sock = mosquitto_socket(mosq);
        if(raw_sock == (intptr_t)INVALID_SOCKET ||
           uv_poll_init_socket(&c->loop, &s->poll, (uv_os_sock_t)raw_sock) != 0){
            mx_push_simple(c, j->id, MQTX_EV_DISCONNECTED, MOSQ_ERR_ERRNO, 0, 0,
                           "无法监听 MQTT socket");
            mosquitto_destroy(mosq);
            free(s);
            return;
        }
        s->poll_init = 1;
        s->poll.data = s;
        if(uv_timer_init(&c->loop, &s->timer) != 0){
            mx_push_simple(c, j->id, MQTX_EV_DISCONNECTED, MOSQ_ERR_ERRNO, 0, 0,
                           "无法创建 MQTT 定时器");
            uv_close((uv_handle_t *)&s->poll, mx_sess_handle_closed);
            s->poll_closing = 1;
            s->closes_pending = 1;
            mosquitto_destroy(mosq);
            s->mosq = NULL;
            return;
        }
        s->timer_init = 1;
        s->timer.data = s;
        uv_timer_start(&s->timer, mx_sess_timer_cb, MQTX_TIMER_MS, MQTX_TIMER_MS);
        s->connect_deadline = uv_now(&c->loop) + (uint64_t)timeout_ms;
        s->next = c->sessions;
        c->sessions = s;
        mx_sess_update_poll_arm(s);
        return;

fail_client:
        mx_push_simple(c, j->id, MQTX_EV_DISCONNECTED, MOSQ_ERR_INVAL, 0, 0,
                       "MQTT 连接参数无效");
        mosquitto_destroy(mosq);
        free(s);
        return;
    }

    case MJ_PUBLISH:
        s = mx_sess_find(c, j->id);
        if(!s || !s->mosq || !s->connected){
            mx_push_simple(c, j->id, MQTX_EV_PUBLISHED, MOSQ_ERR_NO_CONN, 0, 0, "连接已断开");
            return;
        }
        if(j->payload_len > 2147483647u){
            mx_push_simple(c, j->id, MQTX_EV_PUBLISHED, MOSQ_ERR_PAYLOAD_SIZE, 0, 0,
                           "消息体过长");
            return;
        }
        {
            int mid = 0;
            int rc = MOSQ_ERR_SUCCESS;
            mosquitto_property *props = NULL;
            if(j->has_pprops){
                if(s->protocol != 5){
                    mx_push_simple(c, j->id, MQTX_EV_PUBLISHED, MOSQ_ERR_NOT_SUPPORTED, 0, 0,
                                   "发布属性需要 MQTT 5.0 协议");
                    return;
                }
                if(j->pp_pfi >= 0)
                    rc = mosquitto_property_add_byte(&props, MQTT_PROP_PAYLOAD_FORMAT_INDICATOR,
                                                     (uint8_t)(j->pp_pfi ? 1 : 0));
                if(rc == MOSQ_ERR_SUCCESS && j->pp_expiry > 0)
                    rc = mosquitto_property_add_int32(&props, MQTT_PROP_MESSAGE_EXPIRY_INTERVAL,
                                                      j->pp_expiry);
                if(rc == MOSQ_ERR_SUCCESS && j->pp_alias > 0)
                    rc = mosquitto_property_add_int16(&props, MQTT_PROP_TOPIC_ALIAS,
                                                      (uint16_t)j->pp_alias);
                if(rc == MOSQ_ERR_SUCCESS && j->pp_response_topic && j->pp_response_topic[0])
                    rc = mosquitto_property_add_string(&props, MQTT_PROP_RESPONSE_TOPIC,
                                                       j->pp_response_topic);
                if(rc == MOSQ_ERR_SUCCESS && j->pp_corr_data && j->pp_corr_data[0]){
                    size_t cl = strlen(j->pp_corr_data);
                    if(cl > 65535u) cl = 65535u;
                    rc = mosquitto_property_add_binary(&props, MQTT_PROP_CORRELATION_DATA,
                                                       j->pp_corr_data, (uint16_t)cl);
                }
                if(rc == MOSQ_ERR_SUCCESS && j->pp_content_type && j->pp_content_type[0])
                    rc = mosquitto_property_add_string(&props, MQTT_PROP_CONTENT_TYPE,
                                                       j->pp_content_type);
                if(rc == MOSQ_ERR_SUCCESS && j->pp_subid > 0)
                    rc = mosquitto_property_add_varint(&props, MQTT_PROP_SUBSCRIPTION_IDENTIFIER,
                                                       j->pp_subid);
                for(int i = 0; rc == MOSQ_ERR_SUCCESS && i < j->pp_count; i++){
                    if(!j->pp_props[i].key || !j->pp_props[i].key[0]) continue;
                    rc = mosquitto_property_add_string_pair(&props, MQTT_PROP_USER_PROPERTY,
                                                            j->pp_props[i].key,
                                                            j->pp_props[i].value ? j->pp_props[i].value : "");
                }
                if(rc == MOSQ_ERR_SUCCESS)
                    rc = mosquitto_publish_v5(s->mosq, &mid, j->topic, (int)j->payload_len,
                                              j->payload, j->qos, j->retain ? true : false, props);
                mosquitto_property_free_all(&props);
            }else{
                rc = mosquitto_publish(s->mosq, &mid, j->topic, (int)j->payload_len,
                                       j->payload, j->qos, j->retain ? true : false);
            }
            if(rc != MOSQ_ERR_SUCCESS){
                mx_push_simple(c, j->id, MQTX_EV_PUBLISHED, rc, mid, 0, mx_strerror(rc));
            }
            mx_sess_update_poll_arm(s);
        }
        return;

    case MJ_SUBSCRIBE:
        s = mx_sess_find(c, j->id);
        if(!s || !s->mosq || !s->connected){
            mx_push_topic_simple(c, j->id, MQTX_EV_SUBSCRIBED, MOSQ_ERR_NO_CONN, 0, 0, "连接已断开", j->topic);
            return;
        }
        {
            int mid = 0;
            char *topic = mx_strdup(j->topic);
            int rc = mosquitto_subscribe(s->mosq, &mid, j->topic, j->qos);
            if(rc != MOSQ_ERR_SUCCESS){
                mx_push_topic_simple(c, j->id, MQTX_EV_SUBSCRIBED, rc, mid, 0, mx_strerror(rc), topic);
            }else{
                mx_pending_add(s->psub, &s->psub_n, mid, topic);
            }
            free(topic);
            mx_sess_update_poll_arm(s);
        }
        return;

    case MJ_UNSUBSCRIBE:
        s = mx_sess_find(c, j->id);
        if(!s || !s->mosq || !s->connected){
            mx_push_topic_simple(c, j->id, MQTX_EV_UNSUBSCRIBED, MOSQ_ERR_NO_CONN, 0, 0, "连接已断开", j->topic);
            return;
        }
        {
            int mid = 0;
            char *topic = mx_strdup(j->topic);
            int rc = mosquitto_unsubscribe(s->mosq, &mid, j->topic);
            if(rc != MOSQ_ERR_SUCCESS){
                mx_push_topic_simple(c, j->id, MQTX_EV_UNSUBSCRIBED, rc, mid, 0, mx_strerror(rc), topic);
            }else{
                mx_pending_add(s->punsub, &s->punsub_n, mid, topic);
            }
            free(topic);
            mx_sess_update_poll_arm(s);
        }
        return;

    case MJ_DISCONNECT:
        s = mx_sess_find(c, j->id);
        if(!s) return;
        if(s->mosq && !s->need_close){
            int rc = mosquitto_disconnect(s->mosq);
            if(rc != MOSQ_ERR_SUCCESS){
                s->need_close = 1;
                if(!s->disconnect_sent){
                    s->disconnect_sent = 1;
                    mx_push_simple(c, s->id, MQTX_EV_DISCONNECTED, rc, 0, 0, mx_strerror(rc));
                }
            }else{
                s->user_disconnecting = 1;
                s->force_close_at = uv_now(&c->loop) + MQTX_DISC_FORCE_MS;
                mosquitto_loop_write(s->mosq, 20);
            }
        }
        if(s->need_close) mx_sess_close(s);
        else mx_sess_update_poll_arm(s);
        return;

    case MJ_DESTROY:
        s = mx_sess_find(c, j->id);
        if(s) mx_sess_close(s);
        return;

    default:
        return;
    }
}

/* 后台线程：read/write 出异常时可由 mosquitto 回调置 need_close；这里统一收尾 */
static void mx_sess_after_io(mqttx_sess *s)
{
    if(!s || s->closing) return;
    if(s->need_close || !s->mosq){
        mx_sess_close(s);
        return;
    }
    mx_sess_update_poll_arm(s);
}

static void mx_sess_poll_cb(uv_poll_t *h, int status, int events)
{
    mqttx_sess *s = (mqttx_sess *)h->data;
    mqttx_client *c;
    if(!s || s->closing) return;
    c = s->client;
    if(status < 0){
        s->need_close = 1;
        if(!s->disconnect_sent){
            s->disconnect_sent = 1;
            mx_push_simple(c, s->id, MQTX_EV_DISCONNECTED, MOSQ_ERR_CONN_LOST, 0, 0,
                           "socket 异常");
        }
        mx_sess_close(s);
        return;
    }
    if(!s->mosq) return;

    if(events & UV_READABLE){
        (void)mosquitto_loop_read(s->mosq, 20);
        if(s->need_close){ mx_sess_close(s); return; }
    }
    if(s->mosq && !s->need_close && (events & (UV_WRITABLE | UV_READABLE))){
        (void)mosquitto_loop_write(s->mosq, 20);
    }
    mx_sess_after_io(s);
}

static void mx_sess_timer_cb(uv_timer_t *t)
{
    mqttx_sess *s = (mqttx_sess *)t->data;
    mqttx_client *c;
    uint64_t now;
    if(!s || s->closing) return;
    c = s->client;
    now = uv_now(&c->loop);

    if(s->state == SESS_CONNECTING && !s->need_close && now >= s->connect_deadline){
        s->need_close = 1;
        if(!s->disconnect_sent){
            s->disconnect_sent = 1;
            mx_push_simple(c, s->id, MQTX_EV_DISCONNECTED, MOSQ_ERR_TIMEOUT, 0, 0,
                           "连接超时");
        }
        mx_sess_close(s);
        return;
    }
    if(s->mosq && !s->need_close){
        (void)mosquitto_loop_misc(s->mosq);
        if(s->need_close){ mx_sess_close(s); return; }
        if(s->mosq){
            (void)mosquitto_loop_write(s->mosq, 20);
            if(s->need_close){ mx_sess_close(s); return; }
        }
    }
    if(s->force_close_at && now >= s->force_close_at){
        if(s->user_disconnecting && !s->disconnect_sent){
            s->disconnect_sent = 1;
            mx_push_simple(c, s->id, MQTX_EV_DISCONNECTED, 0, 0, 0, "");
        }
        mx_sess_close(s);
        return;
    }
    mx_sess_after_io(s);
}

static void mx_async_cb(uv_async_t *h)
{
    mqttx_client *c = (mqttx_client *)h->data;
    mqttx_job *jobs, *j;
    int stop;
    if(!c) return;
    uv_mutex_lock(&c->mu);
    jobs = c->job_head;
    c->job_head = c->job_tail = NULL;
    stop = c->stop;
    uv_mutex_unlock(&c->mu);

    for(j = jobs; j; ){
        mqttx_job *n = j->next;
        if(!stop) mx_process_job(c, j);
        mx_job_free(j);
        j = n;
    }
    if(stop){
        /* 关闭所有会话并结束事件循环 */
        while(c->sessions){
            mqttx_sess *s = c->sessions;
            mx_sess_close(s);
        }
        uv_close((uv_handle_t *)&c->async, NULL);
    }
}

static void mx_worker_main(void *arg)
{
    mqttx_client *c = (mqttx_client *)arg;
    if(uv_loop_init(&c->loop) != 0){
        c->init_failed = 1;
        uv_sem_post(&c->ready);
        return;
    }
    if(uv_async_init(&c->loop, &c->async, mx_async_cb) != 0){
        uv_loop_close(&c->loop);
        c->init_failed = 1;
        uv_sem_post(&c->ready);
        return;
    }
    c->async.data = c;
    mosquitto_lib_init();
    uv_sem_post(&c->ready);
    uv_run(&c->loop, UV_RUN_DEFAULT);
    uv_loop_close(&c->loop);
    mosquitto_lib_cleanup();
}

/* ==========================================================================*/
/*  前台 API                                                                  */
/* ==========================================================================*/

static int mx_push_job(mqttx_client *c, mqttx_job *j)
{
    if(!c || !j) return 0;
    uv_mutex_lock(&c->mu);
    if(c->stop){
        uv_mutex_unlock(&c->mu);
        return 0;
    }
    if(c->job_tail) c->job_tail->next = j; else c->job_head = j;
    c->job_tail = j;
    uv_mutex_unlock(&c->mu);
    uv_async_send(&c->async);
    return 1;
}

static int mx_copy_opts(mqttx_job *j, const mqttx_opts *o)
{
    j->opts = *o;
    j->opts.host = NULL; j->opts.client_id = NULL; j->opts.username = NULL;
    j->opts.password = NULL; j->opts.cafile = NULL; j->opts.capath = NULL;
    j->opts.certfile = NULL; j->opts.keyfile = NULL; j->opts.tls_version = NULL;
    j->opts.will_topic = NULL; j->opts.will_payload = NULL; j->opts.will_payload_len = 0;
    j->opts.ws_path = NULL; j->opts.alpn = NULL; j->opts.user_props = NULL;

    j->cp_host = mx_strdup(o->host);
    j->cp_client_id = mx_strdup(o->client_id);
    j->cp_username = mx_strdup(o->username);
    j->cp_password = mx_strdup(o->password);
    j->cp_cafile = mx_strdup(o->cafile);
    j->cp_capath = mx_strdup(o->capath);
    j->cp_certfile = mx_strdup(o->certfile);
    j->cp_keyfile = mx_strdup(o->keyfile);
    j->cp_tls_version = mx_strdup(o->tls_version);
    j->cp_will_topic = mx_strdup(o->will_topic);
    j->cp_ws_path = mx_strdup(o->ws_path);
    j->cp_alpn = mx_strdup(o->alpn);
    if(o->user_props && o->user_prop_count > 0){
        int n = o->user_prop_count;
        if(n > MQTTX_MAX_USER_PROPS) n = MQTTX_MAX_USER_PROPS;
        j->up_props = (mqttx_prop *)calloc((size_t)n, sizeof *j->up_props);
        if(!j->up_props) return 0;
        for(int i = 0; i < n; i++){
            if(!o->user_props[i].key || !o->user_props[i].key[0]) continue;
            int k = j->up_count;
            j->up_props[k].key = mx_strdup(o->user_props[i].key);
            j->up_props[k].value = mx_strdup(o->user_props[i].value ? o->user_props[i].value : "");
            if(!j->up_props[k].key || !j->up_props[k].value){
                /* up_count 未递增，mx_job_free 不会看到这一项：就地释放，避免直接漏掉 key */
                free((void *)j->up_props[k].key);
                free((void *)j->up_props[k].value);
                j->up_props[k].key = NULL;
                j->up_props[k].value = NULL;
                return 0;
            }
            j->up_count++;
        }
    }
    if(o->will_payload && o->will_payload_len > 0){
        j->will_payload = mx_memdup(o->will_payload, o->will_payload_len);
        if(!j->will_payload) return 0;
    }
    if(!j->cp_host) return 0;
    if(o->client_id && !j->cp_client_id) return 0;
    if(o->username && !j->cp_username) return 0;
    if(o->password && !j->cp_password) return 0;
    if(o->cafile && !j->cp_cafile) return 0;
    if(o->capath && !j->cp_capath) return 0;
    if(o->certfile && !j->cp_certfile) return 0;
    if(o->keyfile && !j->cp_keyfile) return 0;
    if(o->tls_version && !j->cp_tls_version) return 0;
    if(o->will_topic && !j->cp_will_topic) return 0;
    if(o->ws_path && !j->cp_ws_path) return 0;
    if(o->alpn && !j->cp_alpn) return 0;

    j->opts.host = j->cp_host;
    j->opts.client_id = j->cp_client_id;
    j->opts.username = j->cp_username;
    j->opts.password = j->cp_password;
    j->opts.cafile = j->cp_cafile;
    j->opts.capath = j->cp_capath;
    j->opts.certfile = j->cp_certfile;
    j->opts.keyfile = j->cp_keyfile;
    j->opts.tls_version = j->cp_tls_version;
    j->opts.ws_path = j->cp_ws_path;
    j->opts.alpn = j->cp_alpn;
    j->opts.user_props = j->up_props;
    j->opts.user_prop_count = j->up_count;
    j->opts.will_topic = j->cp_will_topic;
    j->opts.will_payload = j->will_payload;
    return 1;
}

mqttx_client *mqttx_client_new(const mqttx_host *host)
{
    mqttx_client *c;
    if(host) c = (mqttx_client *)calloc(1, sizeof *c);
    else c = NULL;
    if(!c) return NULL;
    if(host) c->host = *host;
    if(uv_mutex_init(&c->mu) != 0){ free(c); return NULL; }
    if(uv_sem_init(&c->ready, 0) != 0){ uv_mutex_destroy(&c->mu); free(c); return NULL; }
    if(uv_thread_create(&c->thread, mx_worker_main, c) != 0){
        uv_sem_destroy(&c->ready); uv_mutex_destroy(&c->mu); free(c); return NULL;
    }
    c->thread_started = 1;
    uv_sem_wait(&c->ready);
    if(c->init_failed){
        /* 后台线程已经自己退出：收回线程与同步对象，不把半初始化的 client 交出去
         * （否则后续 uv_async_send/uv_async_init 会碰到未初始化的 async）。 */
        uv_thread_join(&c->thread);
        c->thread_started = 0;
        uv_sem_destroy(&c->ready);
        uv_mutex_destroy(&c->mu);
        free(c);
        return NULL;
    }
    uv_sem_destroy(&c->ready);
    return c;
}

int mqttx_client_pump(mqttx_client *c)
{
    int n = 0;
    if(!c) return 0;
    for(;;){
        mqttx_ev_slot *s;
        mqttx_conn *conn = NULL;
        uv_mutex_lock(&c->mu);
        s = c->ev_head;
        if(s){
            c->ev_head = s->next;
            if(!c->ev_head) c->ev_tail = NULL;
        }
        uv_mutex_unlock(&c->mu);
        if(!s) break;
        for(conn = c->conns; conn; conn = conn->next){
            if(conn->id == s->id) break;
        }
        if(conn && conn->cb) conn->cb(conn->user, conn, &s->ev);
        free(s->topic);
        free(s->payload);
        free(s);
        n++;
    }
    return n;
}

mqttx_conn *mqttx_connect(mqttx_client *c, const mqttx_opts *opts,
                          mqttx_event_fn cb, void *user)
{
    mqttx_conn *conn;
    mqttx_job *j;
    if(!c || !opts || !opts->host || !opts->host[0]) return NULL;
    conn = (mqttx_conn *)calloc(1, sizeof *conn);
    if(!conn) return NULL;
    conn->c = c;
    conn->id = (uint64_t)(++c->next_id);
    conn->cb = cb;
    conn->user = user;
    conn->next = c->conns;
    c->conns = conn;

    j = (mqttx_job *)calloc(1, sizeof *j);
    if(!j || !mx_copy_opts(j, opts)){
        if(j) mx_job_free(j);
    }else{
        /* kind/id 必须在入队（唤醒后台）之前写好：后台线程可能立刻取走作业，
         * 先入队再赋值会看到 kind == 0 被当成无效作业丢弃，连接停在 CONNECTING。 */
        j->kind = MJ_CONNECT;
        j->id = conn->id;
        if(mx_push_job(c, j)) return conn;
        mx_job_free(j);
    }
    {
        mqttx_conn **pp = &c->conns;
        while(*pp){
            if(*pp == conn){ *pp = conn->next; break; }
            pp = &(*pp)->next;
        }
    }
    free(conn);
    return NULL;
}

static mqttx_job *mx_make_job(mqttx_conn *conn, int kind)
{
    mqttx_job *j;
    if(!conn || !conn->c) return NULL;
    j = (mqttx_job *)calloc(1, sizeof *j);
    if(!j) return NULL;
    j->kind = kind;
    j->id = conn->id;
    return j;
}

bool mqttx_publish(mqttx_conn *conn, const char *topic, const void *payload,
                   size_t len, int qos, bool retain)
{
    mqttx_job *j;
    if(!conn || !conn->c || !topic || !topic[0]) return false;
    j = mx_make_job(conn, MJ_PUBLISH);
    if(!j) return false;
    j->topic = mx_strdup(topic);
    j->payload = (payload && len > 0) ? mx_memdup(payload, len) : NULL;
    if(!j->topic || (len > 0 && !j->payload)){
        mx_job_free(j);
        return false;
    }
    j->payload_len = len;
    j->qos = qos < 0 || qos > 2 ? 0 : qos;
    j->retain = retain ? 1 : 0;
    if(!mx_push_job(conn->c, j)){
        mx_job_free(j);
        return false;
    }
    return true;
}

bool mqttx_publish_v5(mqttx_conn *conn, const char *topic, const void *payload,
                      size_t len, int qos, bool retain, const mqttx_pub_props *props)
{
    mqttx_job *j;
    if(!conn || !conn->c || !topic) return false;
    if(!topic[0]){
        if(!props || props->topic_alias <= 0) return false;
    }
    j = mx_make_job(conn, MJ_PUBLISH);
    if(!j) return false;
    j->topic = mx_strdup(topic);
    j->payload = (payload && len > 0) ? mx_memdup(payload, len) : NULL;
    if(!j->topic || (len > 0 && !j->payload)){
        mx_job_free(j);
        return false;
    }
    j->payload_len = len;
    j->qos = qos < 0 || qos > 2 ? 0 : qos;
    j->retain = retain ? 1 : 0;
    if(props){
        j->has_pprops = 1;
        j->pp_pfi = props->payload_format_indicator;
        j->pp_expiry = props->message_expiry_interval;
        j->pp_alias = props->topic_alias;
        j->pp_subid = props->subscription_identifier;
        j->pp_content_type = mx_strdup(props->content_type);
        j->pp_response_topic = mx_strdup(props->response_topic);
        j->pp_corr_data = mx_strdup(props->correlation_data);
        if(props->content_type && !j->pp_content_type){ mx_job_free(j); return false; }
        if(props->response_topic && !j->pp_response_topic){ mx_job_free(j); return false; }
        if(props->correlation_data && !j->pp_corr_data){ mx_job_free(j); return false; }
        if(props->user_props && props->user_prop_count > 0){
            int n = props->user_prop_count;
            if(n > MQTTX_MAX_USER_PROPS) n = MQTTX_MAX_USER_PROPS;
            j->pp_props = (mqttx_prop *)calloc((size_t)n, sizeof *j->pp_props);
            if(!j->pp_props){ mx_job_free(j); return false; }
            for(int i = 0; i < n; i++){
                if(!props->user_props[i].key || !props->user_props[i].key[0]) continue;
                int k = j->pp_count;
                j->pp_props[k].key = mx_strdup(props->user_props[i].key);
                j->pp_props[k].value = mx_strdup(props->user_props[i].value ? props->user_props[i].value : "");
                if(!j->pp_props[k].key || !j->pp_props[k].value){
                    /* pp_count 未递增，先就地释放这一对再交给 mx_job_free */
                    free((void *)j->pp_props[k].key);
                    free((void *)j->pp_props[k].value);
                    j->pp_props[k].key = NULL;
                    j->pp_props[k].value = NULL;
                    mx_job_free(j);
                    return false;
                }
                j->pp_count++;
            }
        }
    }
    if(!mx_push_job(conn->c, j)){
        mx_job_free(j);
        return false;
    }
    return true;
}

bool mqttx_subscribe(mqttx_conn *conn, const char *topic, int qos)
{
    mqttx_job *j;
    if(!conn || !conn->c || !topic || !topic[0]) return false;
    j = mx_make_job(conn, MJ_SUBSCRIBE);
    if(!j) return false;
    j->topic = mx_strdup(topic);
    if(!j->topic){ mx_job_free(j); return false; }
    j->qos = qos < 0 || qos > 2 ? 0 : qos;
    if(!mx_push_job(conn->c, j)){ mx_job_free(j); return false; }
    return true;
}

bool mqttx_unsubscribe(mqttx_conn *conn, const char *topic)
{
    mqttx_job *j;
    if(!conn || !conn->c || !topic || !topic[0]) return false;
    j = mx_make_job(conn, MJ_UNSUBSCRIBE);
    if(!j) return false;
    j->topic = mx_strdup(topic);
    if(!j->topic){ mx_job_free(j); return false; }
    if(!mx_push_job(conn->c, j)){ mx_job_free(j); return false; }
    return true;
}

void mqttx_disconnect(mqttx_conn *conn)
{
    mqttx_job *j;
    if(!conn || !conn->c) return;
    j = mx_make_job(conn, MJ_DISCONNECT);
    if(!j) return;
    if(!mx_push_job(conn->c, j)) mx_job_free(j);
}

void mqttx_conn_destroy(mqttx_conn *conn)
{
    mqttx_client *c;
    if(!conn) return;
    c = conn->c;
    if(c){
        mqttx_conn **pp = &c->conns;
        while(*pp){
            if(*pp == conn){ *pp = conn->next; break; }
            pp = &(*pp)->next;
        }
        {
            mqttx_job *j = (mqttx_job *)calloc(1, sizeof *j);
            if(j){
                j->kind = MJ_DESTROY;
                j->id = conn->id;
                if(!mx_push_job(c, j)) free(j);
            }
        }
    }
    free(conn);
}

void mqttx_client_free(mqttx_client *c)
{
    if(!c) return;
    if(c->thread_started){
        uv_mutex_lock(&c->mu);
        c->stop = 1;
        uv_mutex_unlock(&c->mu);
        uv_async_send(&c->async);
        uv_thread_join(&c->thread);
        c->thread_started = 0;
    }
    /* 丢弃残留作业与未派发事件 */
    {
        mqttx_job *j = c->job_head;
        while(j){ mqttx_job *n = j->next; mx_job_free(j); j = n; }
        c->job_head = c->job_tail = NULL;
    }
    {
        mqttx_ev_slot *s = c->ev_head;
        while(s){
            mqttx_ev_slot *n = s->next;
            free(s->topic); free(s->payload); free(s);
            s = n;
        }
        c->ev_head = c->ev_tail = NULL;
    }
    /* 仍在册的前台会话句柄：不释放（由调用方 __gc 释放），只摘掉 client 指针 */
    {
        mqttx_conn *conn = c->conns;
        while(conn){ conn->c = NULL; conn = conn->next; }
        c->conns = NULL;
    }
    uv_mutex_destroy(&c->mu);
    free(c);
}
