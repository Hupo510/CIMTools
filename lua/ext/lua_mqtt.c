/** @file lua_mqtt.c
 *  @brief 脚本里的 `mqtt` 模块：基于 mosquitto/ext/mqttx（libuv + libmosquitto）。
 *
 *  API 与 http.websocket 同风格——协程里同步写、后台异步跑：
 *
 *      local conn, err = mqtt.connect{ host = "127.0.0.1", port = 1883 }
 *      local qos, err = conn:subscribe("dev/+/temp", 1)
 *      local ok, err = conn:publish("dev/a/temp", "25.3", { qos = 1, retain = true })
 *      local msg, err = conn:recv(3000)      -- { topic=, payload=, qos=, retain=, mid= }
 *      conn:disconnect()
 *
 *  后台线程由 mqttx 管（libuv 事件循环 + 非阻塞 mosquitto socket + mbedtls TLS）；
 *  mqttx_client_pump 在界面线程把事件回调进 mq_on_event，再用任务状态
 *  LEX_TASK_WAIT_MQTT 唤醒挂起的协程。所有等待操作同一连接上串行（RECV 例外，
 *  它只消费消息队列）；连接从握手成功到断开期间以 registry 锚点保活 userdata，
 *  断开/失败/VM 关闭时解锚点，__gc 释放队列并销毁前台句柄。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"

#include "mqttx.h"

#include "lua_ext_internal.h"

#define LEX_MQ_MT           "cimtools.mqtt.conn"
#define LEX_MQ_QUEUE_MAX    512
#define LEX_MQ_QUEUE_BYTES  (32u * 1024u * 1024u)
#define LEX_MQ_SEND_MAX     (16u * 1024u * 1024u)

enum {
    MQOP_CONNECT = 1,
    MQOP_PUBLISH,
    MQOP_SUBSCRIBE,
    MQOP_UNSUBSCRIBE,
    MQOP_RECV
};

enum {
    MQSTATE_CONNECTING = 0,
    MQSTATE_CONNECTED,
    MQSTATE_DISCONNECTED
};

typedef struct lex_mq_msg {
    struct lex_mq_msg *next;
    char *topic;
    void *payload;
    size_t len;
    int qos;
    int retain;
    int mid;
} lex_mq_msg;

struct lex_mq_conn {
    struct lex_mq_conn *next;   /* vm->mq_conns（userdata 内嵌） */
    lua_ext_vm *vm;
    mqttx_conn *mconn;
    int anchor_ref;
    int state;
    int closing;
    int counted;                /* 已计入 vm->mq_busy */
    int busy_kind;              /* 0 或 MQOP_PUBLISH/SUBSCRIBE/UNSUBSCRIBE */
    char host[256];
    int port;
    char close_err[400];
    lex_mq_msg *q_head, *q_tail;
    int q_count;
    size_t q_bytes;
};

/* ==========================================================================*/
/*  小工具                                                                     */
/* ==========================================================================*/

static int lex_mq_push_err(lua_State *L, const char *msg)
{
    lua_pushnil(L);
    lua_pushstring(L, msg ? msg : "MQTT 错误");
    return 2;
}

static const char *lex_mq_opt_str(lua_State *L, int idx, const char *k)
{
    const char *s = NULL;
    lua_getfield(L, idx, k);
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TSTRING)
            luaL_error(L, "mqtt：opts.%s 必须是字符串", k);
        s = lua_tostring(L, -1);
    }
    lua_pop(L, 1);
    return s;
}

static lua_Integer lex_mq_opt_int(lua_State *L, int idx, const char *k, lua_Integer def)
{
    lua_Integer v = def;
    lua_getfield(L, idx, k);
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TNUMBER)
            luaL_error(L, "mqtt：opts.%s 必须是数字", k);
        v = lua_tointeger(L, -1);
    }
    lua_pop(L, 1);
    return v;
}

static int lex_mq_opt_bool(lua_State *L, int idx, const char *k, int def)
{
    int v = def;
    lua_getfield(L, idx, k);
    if (!lua_isnil(L, -1)) v = lua_toboolean(L, -1) ? 1 : 0;
    lua_pop(L, 1);
    return v;
}

static void mq_msg_free(lex_mq_msg *m)
{
    if (!m) return;
    free(m->topic);
    free(m->payload);
    free(m);
}

static void mq_queue_clear(lex_mq_conn *mq)
{
    lex_mq_msg *m;
    if (!mq) return;
    m = mq->q_head;
    while (m) {
        lex_mq_msg *n = m->next;
        mq_msg_free(m);
        m = n;
    }
    mq->q_head = mq->q_tail = NULL;
    mq->q_count = 0;
    mq->q_bytes = 0;
}

static lex_mq_msg *mq_queue_pop(lex_mq_conn *mq)
{
    lex_mq_msg *m = mq->q_head;
    if (!m) return NULL;
    mq->q_head = m->next;
    if (!mq->q_head) mq->q_tail = NULL;
    mq->q_count--;
    mq->q_bytes -= m->len;
    m->next = NULL;
    return m;
}

static void mq_queue_push(lex_mq_conn *mq, lex_mq_msg *m)
{
    if (!mq || !m) { mq_msg_free(m); return; }
    if (m->len > LEX_MQ_QUEUE_BYTES) { mq_msg_free(m); return; }
    while (mq->q_head && (mq->q_count >= LEX_MQ_QUEUE_MAX ||
                          mq->q_bytes + m->len > LEX_MQ_QUEUE_BYTES)) {
        mq_msg_free(mq_queue_pop(mq));
    }
    if (mq->q_tail) mq->q_tail->next = m; else mq->q_head = m;
    mq->q_tail = m;
    mq->q_count++;
    mq->q_bytes += m->len;
}

static void mq_unref_anchor(lex_mq_conn *mq)
{
    if (!mq) return;
    if (mq->anchor_ref != LUA_NOREF && mq->vm && mq->vm->L) {
        luaL_unref(mq->vm->L, LUA_REGISTRYINDEX, mq->anchor_ref);
        mq->anchor_ref = LUA_NOREF;
    }
}

/* ---- 任务结果投递 -------------------------------------------------------- */

static lex_task *mq_find_waiter(lua_ext_vm *vm, lex_mq_conn *mq, int kind)
{
    lex_task *t;
    if (!vm || !mq) return NULL;
    for (t = vm->tasks; t; t = t->next) {
        if (t->state == LEX_TASK_WAIT_MQTT && t->wait_mq == mq && t->wait_mq_kind == kind)
            return t;
    }
    return NULL;
}

static void mq_clear_task_refs(lua_State *L, lex_task *t)
{
    if (t->value_ref != LUA_NOREF && t->value_ref != LUA_REFNIL)
        luaL_unref(L, LUA_REGISTRYINDEX, t->value_ref);
    if (t->value2_ref != LUA_NOREF)
        luaL_unref(L, LUA_REGISTRYINDEX, t->value2_ref);
    t->value_ref = LUA_NOREF;
    t->value2_ref = LUA_NOREF;
}

static void mq_task_ready(lex_task *t)
{
    t->due = 0;
    t->wait_mq = NULL;
    t->wait_mq_kind = 0;
    t->state = LEX_TASK_READY;
}

static void mq_give_nil_err(lua_ext_vm *vm, lex_task *t, const char *err)
{
    lua_State *L = vm->L;
    mq_clear_task_refs(L, t);
    t->value_ref = LUA_REFNIL;
    lua_pushstring(L, err ? err : "MQTT 错误");
    t->value2_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    mq_task_ready(t);
}

static void mq_give_bool(lua_ext_vm *vm, lex_task *t, int ok)
{
    lua_State *L = vm->L;
    mq_clear_task_refs(L, t);
    lua_pushboolean(L, ok ? 1 : 0);
    t->value_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    t->value2_ref = LUA_NOREF;
    mq_task_ready(t);
}

static void mq_give_int(lua_ext_vm *vm, lex_task *t, lua_Integer v)
{
    lua_State *L = vm->L;
    mq_clear_task_refs(L, t);
    lua_pushinteger(L, v);
    t->value_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    t->value2_ref = LUA_NOREF;
    mq_task_ready(t);
}

static void mq_give_conn(lua_ext_vm *vm, lex_mq_conn *mq, lex_task *t)
{
    lua_State *L = vm->L;
    mq_clear_task_refs(L, t);
    if (mq->anchor_ref != LUA_NOREF) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, mq->anchor_ref);
        t->value_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    } else {
        t->value_ref = LUA_REFNIL;
    }
    t->value2_ref = LUA_NOREF;
    mq_task_ready(t);
}

static void mq_push_msg_table(lua_State *L, const lex_mq_msg *m)
{
    lua_createtable(L, 0, 5);
    lua_pushstring(L, m->topic ? m->topic : "");
    lua_setfield(L, -2, "topic");
    lua_pushlstring(L, m->payload ? (const char *)m->payload : "", m->len);
    lua_setfield(L, -2, "payload");
    lua_pushinteger(L, m->qos);
    lua_setfield(L, -2, "qos");
    lua_pushboolean(L, m->retain ? 1 : 0);
    lua_setfield(L, -2, "retain");
    lua_pushinteger(L, m->mid);
    lua_setfield(L, -2, "mid");
}

static void mq_give_msg(lua_ext_vm *vm, lex_task *t, const lex_mq_msg *m)
{
    lua_State *L = vm->L;
    mq_clear_task_refs(L, t);
    mq_push_msg_table(L, m);
    t->value_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    t->value2_ref = LUA_NOREF;
    mq_task_ready(t);
}

static void mq_dispatch_recv(lua_ext_vm *vm, lex_mq_conn *mq)
{
    while (mq->q_head) {
        lex_task *t = mq_find_waiter(vm, mq, MQOP_RECV);
        lex_mq_msg *m;
        if (!t) break;
        m = mq_queue_pop(mq);
        mq_give_msg(vm, t, m);
        mq_msg_free(m);
    }
}

/* ==========================================================================*/
/*  mqttx 事件回调（界面线程，由 mqttx_client_pump 调用）                       */
/* ==========================================================================*/

static void mq_on_event(void *user, mqttx_conn *conn, const mqttx_event *ev)
{
    lex_mq_conn *mq = (lex_mq_conn *)user;
    lua_ext_vm *vm;
    (void)conn;
    if (!mq || !ev) return;
    vm = mq->vm;
    if (!vm || !vm->L) return;
    if (!mq->mconn) return;

    switch (ev->type) {
    case MQTX_EV_CONNECTED: {
        lex_task *t;
        if (ev->status == 0) {
            mq->state = MQSTATE_CONNECTED;
            if (!mq->counted) {
                mq->counted = 1;
                vm->mq_busy++;
            }
            t = mq_find_waiter(vm, mq, MQOP_CONNECT);
            if (t) mq_give_conn(vm, mq, t);
            else {
                /* 没人等握手：保持连接但释放锚点？不会有这种路径；保守断开 */
                mq->state = MQSTATE_DISCONNECTED;
                snprintf(mq->close_err, sizeof mq->close_err, "连接未被使用");
                mq->counted = 0;
                if (vm->mq_busy > 0) vm->mq_busy--;
                mqttx_conn_destroy(mq->mconn);
                mq->mconn = NULL;
                mq_unref_anchor(mq);
            }
        } else {
            char em[440];
            snprintf(em, sizeof em, "连接被拒绝：%s",
                     ev->err[0] ? ev->err : "未知原因");
            t = mq_find_waiter(vm, mq, MQOP_CONNECT);
            if (t) mq_give_nil_err(vm, t, em);
            mq->state = MQSTATE_DISCONNECTED;
            snprintf(mq->close_err, sizeof mq->close_err, "%s", em);
            if (mq->counted) {
                mq->counted = 0;
                if (vm->mq_busy > 0) vm->mq_busy--;
            }
            mqttx_conn_destroy(mq->mconn);
            mq->mconn = NULL;
            mq_unref_anchor(mq);
        }
        return;
    }

    case MQTX_EV_DISCONNECTED: {
        lex_task *t;
        const char *msg = ev->err[0] ? ev->err : "连接已关闭";
        int was_counted = mq->counted;
        if (was_counted) {
            mq->counted = 0;
            if (vm->mq_busy > 0) vm->mq_busy--;
        }
        mq->state = MQSTATE_DISCONNECTED;
        mq->closing = 0;
        snprintf(mq->close_err, sizeof mq->close_err, "%s", msg);
        t = mq_find_waiter(vm, mq, MQOP_CONNECT);
        if (t) {
            char em[440];
            snprintf(em, sizeof em, "连接失败：%s", msg);
            mq_give_nil_err(vm, t, em);
        }
        t = mq_find_waiter(vm, mq, MQOP_RECV);
        if (t) mq_give_nil_err(vm, t, mq->close_err);
        t = mq_find_waiter(vm, mq, MQOP_PUBLISH);
        if (t) { mq->busy_kind = 0; mq_give_nil_err(vm, t, mq->close_err); }
        t = mq_find_waiter(vm, mq, MQOP_SUBSCRIBE);
        if (t) { mq->busy_kind = 0; mq_give_nil_err(vm, t, mq->close_err); }
        t = mq_find_waiter(vm, mq, MQOP_UNSUBSCRIBE);
        if (t) { mq->busy_kind = 0; mq_give_nil_err(vm, t, mq->close_err); }
        mq->busy_kind = 0;
        if (mq->mconn) {
            mqttx_conn_destroy(mq->mconn);
            mq->mconn = NULL;
        }
        mq_unref_anchor(mq);
        return;
    }

    case MQTX_EV_MESSAGE: {
        lex_mq_msg *m = (lex_mq_msg *)calloc(1, sizeof *m);
        if (!m) return;
        m->topic = (char *)malloc((ev->topic ? strlen(ev->topic) : 0) + 1);
        if (!m->topic) { free(m); return; }
        strcpy(m->topic, ev->topic ? ev->topic : "");
        m->len = ev->payload_len;
        if (m->len > 0 && ev->payload) {
            m->payload = malloc(m->len);
            if (!m->payload) { mq_msg_free(m); return; }
            memcpy(m->payload, ev->payload, m->len);
        }
        m->qos = ev->qos;
        m->retain = ev->retain;
        m->mid = ev->mid;
        mq_queue_push(mq, m);
        mq_dispatch_recv(vm, mq);
        return;
    }

    case MQTX_EV_PUBLISHED: {
        lex_task *t = mq_find_waiter(vm, mq, MQOP_PUBLISH);
        if (!t) return;
        if (mq->busy_kind == MQOP_PUBLISH) mq->busy_kind = 0;
        if (ev->status == 0) mq_give_bool(vm, t, 1);
        else mq_give_nil_err(vm, t, ev->err[0] ? ev->err : "发布失败");
        return;
    }

    case MQTX_EV_SUBSCRIBED: {
        lex_task *t = mq_find_waiter(vm, mq, MQOP_SUBSCRIBE);
        if (!t) return;
        if (mq->busy_kind == MQOP_SUBSCRIBE) mq->busy_kind = 0;
        if (ev->status == 0) mq_give_int(vm, t, ev->qos);
        else mq_give_nil_err(vm, t, ev->err[0] ? ev->err : "订阅失败");
        return;
    }

    case MQTX_EV_UNSUBSCRIBED: {
        lex_task *t = mq_find_waiter(vm, mq, MQOP_UNSUBSCRIBE);
        if (!t) return;
        if (mq->busy_kind == MQOP_UNSUBSCRIBE) mq->busy_kind = 0;
        if (ev->status == 0) mq_give_bool(vm, t, 1);
        else mq_give_nil_err(vm, t, ev->err[0] ? ev->err : "取消订阅失败");
        return;
    }

    default:
        return;
    }
}

static void mq_on_wake(void *user)
{
    lua_ext_vm *vm = (lua_ext_vm *)user;
    if (vm && vm->host.wake) vm->host.wake(vm->host.user);
}

static mqttx_client *mq_client(lua_ext_vm *vm)
{
    mqttx_host host;
    if (vm->mqtt) return vm->mqtt;
    memset(&host, 0, sizeof host);
    host.user = vm;
    host.wake = mq_on_wake;
    vm->mqtt = mqttx_client_new(&host);
    return vm->mqtt;
}

/* ==========================================================================*/
/*  Lua 侧的 mqtt 模块                                                         */
/* ==========================================================================*/

static lex_mq_conn *mq_check(lua_State *L, int idx)
{
    return (lex_mq_conn *)luaL_checkudata(L, idx, LEX_MQ_MT);
}

/* mqtt.connect(opts) -> conn | nil, err */
static int lex_l_mq_connect(lua_State *L)
{
    lua_ext_vm *vm = (lua_ext_vm *)lua_touserdata(L, lua_upvalueindex(1));
    mqttx_opts o;
    mqttx_client *c;
    lex_mq_conn *mq;
    const char *host, *s;
    lua_Integer port, keepalive, timeout, proto_def = 4;
    const char *wt = NULL, *wp = NULL;
    size_t wplen = 0;
    int wqos = 0, wretain = 0;
    int has_will = 0;

    luaL_checktype(L, 1, LUA_TTABLE);
    if (!vm || !vm->running)
        return luaL_error(L, "mqtt.connect 只能在 sys.task 创建的任务或订阅回调里调用");

    host = lex_mq_opt_str(L, 1, "host");
    if (!host || !host[0]) return lex_mq_push_err(L, "host 不能为空");
    port = lex_mq_opt_int(L, 1, "port", 1883);
    if (port <= 0 || port > 65535) return lex_mq_push_err(L, "port 必须在 1..65535 之间");
    keepalive = lex_mq_opt_int(L, 1, "keepalive", 60);
    if (keepalive < 0 || keepalive > 65535) return lex_mq_push_err(L, "keepalive 必须在 0..65535 之间");
    timeout = lex_mq_opt_int(L, 1, "timeout", 10000);
    if (timeout <= 0) timeout = 10000;

    memset(&o, 0, sizeof o);
    o.request_response_information = -1;
    o.request_problem_information = -1;
    o.host = host;
    o.port = (int)port;
    o.keepalive = (int)keepalive;
    o.clean_start = lex_mq_opt_bool(L, 1, "clean_start", 1);
    o.timeout_ms = (int)timeout;
    o.client_id = lex_mq_opt_str(L, 1, "client_id");
    if (o.client_id && !o.client_id[0]) o.client_id = NULL;
    if (!o.clean_start && !o.client_id)
        return lex_mq_push_err(L, "clean_start=false 时必须提供非空 client_id");
    o.username = lex_mq_opt_str(L, 1, "username");
    o.password = lex_mq_opt_str(L, 1, "password");

    /* protocol: "3.1" / "3.1.1"(默认) / "5"（也接受数字 3/4/5） */
    lua_getfield(L, 1, "protocol");
    if (lua_isnil(L, -1)) {
        o.protocol = 4;
    } else if (lua_type(L, -1) == LUA_TNUMBER) {
        lua_Integer p = lua_tointeger(L, -1);
        if (p != 3 && p != 4 && p != 5) { lua_pop(L, 1); return lex_mq_push_err(L, "protocol 必须是 3 / 4 / 5"); }
        o.protocol = (int)p;
    } else if (lua_type(L, -1) == LUA_TSTRING) {
        s = lua_tostring(L, -1);
        if (!strcmp(s, "3.1")) o.protocol = 3;
        else if (!strcmp(s, "3.1.1")) o.protocol = 4;
        else if (!strcmp(s, "5") || !strcmp(s, "5.0")) o.protocol = 5;
        else { lua_pop(L, 1); return lex_mq_push_err(L, "protocol 只支持 \"3.1\" / \"3.1.1\" / \"5\""); }
    } else {
        lua_pop(L, 1);
        return lex_mq_push_err(L, "protocol 必须是字符串或数字");
    }
    lua_pop(L, 1);
    (void)proto_def;

    o.tls = lex_mq_opt_bool(L, 1, "tls", 0);
    if (o.tls) {
        o.cafile = lex_mq_opt_str(L, 1, "ca_file");
        o.capath = lex_mq_opt_str(L, 1, "ca_path");
        o.certfile = lex_mq_opt_str(L, 1, "cert_file");
        o.keyfile = lex_mq_opt_str(L, 1, "key_file");
        o.verify = lex_mq_opt_bool(L, 1, "verify", 1);
        o.insecure = lex_mq_opt_bool(L, 1, "insecure", 0);
        o.tls_version = lex_mq_opt_str(L, 1, "tls_version");
        if ((o.certfile && !o.keyfile) || (!o.certfile && o.keyfile))
            return lex_mq_push_err(L, "TLS 客户端证书与私钥必须成对提供（cert_file/key_file）");
        if (o.tls_version && strcmp(o.tls_version, "tlsv1.2") && strcmp(o.tls_version, "tlsv1.3"))
            return lex_mq_push_err(L, "tls_version 只支持 \"tlsv1.2\" / \"tlsv1.3\"");
    }

    /* will 表：{ topic=, payload=, qos=, retain= } */
    lua_getfield(L, 1, "will");
    if (!lua_isnil(L, -1)) {
        if (!lua_istable(L, -1)) { lua_pop(L, 1); return lex_mq_push_err(L, "will 必须是表"); }
        lua_getfield(L, -1, "topic");
        if (!lua_isstring(L, -1)) { lua_pop(L, 2); return lex_mq_push_err(L, "will.topic 必须是非空字符串"); }
        wt = lua_tostring(L, -1);
        has_will = 1;
        lua_pop(L, 1);
        lua_getfield(L, -1, "payload");
        if (!lua_isnil(L, -1)) {
            if (lua_type(L, -1) != LUA_TSTRING) { lua_pop(L, 2); return lex_mq_push_err(L, "will.payload 必须是字符串"); }
            wp = lua_tolstring(L, -1, &wplen);
        }
        lua_pop(L, 1);
        wqos = (int)lex_mq_opt_int(L, -1, "qos", 0);
        if (wqos < 0 || wqos > 2) { lua_pop(L, 1); return lex_mq_push_err(L, "will.qos 必须是 0/1/2"); }
        wretain = lex_mq_opt_bool(L, -1, "retain", 0);
    }
    lua_pop(L, 1);
    if (has_will) {
        o.will_topic = wt;
        o.will_payload = wp;
        o.will_payload_len = wplen;
        o.will_qos = wqos;
        o.will_retain = wretain;
    }

    c = mq_client(vm);
    if (!c) return lex_mq_push_err(L, "MQTT 客户端初始化失败（线程或内存不足）");

    mq = (lex_mq_conn *)lua_newuserdatauv(L, sizeof *mq, 0);
    memset(mq, 0, sizeof *mq);
    mq->vm = vm;
    mq->state = MQSTATE_CONNECTING;
    mq->anchor_ref = LUA_NOREF;
    mq->port = (int)port;
    snprintf(mq->host, sizeof mq->host, "%s", host);
    luaL_setmetatable(L, LEX_MQ_MT);
    mq->anchor_ref = luaL_ref(L, LUA_REGISTRYINDEX);

    mq->mconn = mqttx_connect(c, &o, mq_on_event, mq);
    if (!mq->mconn) {
        mq->vm = NULL;
        luaL_unref(L, LUA_REGISTRYINDEX, mq->anchor_ref);
        mq->anchor_ref = LUA_NOREF;
        return lex_mq_push_err(L, "提交 MQTT 连接失败（内存不足）");
    }
    mq->next = vm->mq_conns;
    vm->mq_conns = mq;

    vm->running->state = LEX_TASK_WAIT_MQTT;
    vm->running->wait_mq = mq;
    vm->running->wait_mq_kind = MQOP_CONNECT;
    vm->running->due = vm->now + (uint64_t)timeout + 1500;
    return lua_yield(L, 0);
}

/* ==========================================================================*/
/*  连接方法                                                                   */
/* ==========================================================================*/

static int mq_method_publish(lua_State *L)
{
    lex_mq_conn *mq = mq_check(L, 1);
    lua_ext_vm *vm = mq->vm;
    const char *topic = luaL_checkstring(L, 2);
    size_t len = 0;
    const char *payload = luaL_checklstring(L, 3, &len);
    lua_Integer qos = 0, timeout = 30000;
    int retain = 0;

    if (!lua_isnoneornil(L, 4)) {
        if (lua_istable(L, 4)) {
            qos = lex_mq_opt_int(L, 4, "qos", 0);
            retain = lex_mq_opt_bool(L, 4, "retain", 0);
            timeout = lex_mq_opt_int(L, 4, "timeout", 30000);
        } else if (lua_isnumber(L, 4)) {
            qos = lua_tointeger(L, 4);
        } else {
            luaL_error(L, "mqtt：publish 的第 4 参数必须是 opts 表或 qos 数字");
        }
    }
    if (qos < 0 || qos > 2) return lex_mq_push_err(L, "qos 必须是 0/1/2");
    if (!topic[0]) return lex_mq_push_err(L, "topic 不能为空");
    if (len > LEX_MQ_SEND_MAX) return lex_mq_push_err(L, "消息过大（最大 16 MiB）");
    if (!mq->mconn || mq->state != MQSTATE_CONNECTED)
        return lex_mq_push_err(L, mq->close_err[0] ? mq->close_err : "连接已断开");
    if (mq->busy_kind)
        return lex_mq_push_err(L, "连接上已有未完成的操作");
    if (!vm || !vm->running)
        return luaL_error(L, "conn:publish 等待确认只能在 sys.task 创建的任务或订阅回调里调用");
    if (!mqttx_publish(mq->mconn, topic, payload, len, (int)qos, retain ? true : false))
        return lex_mq_push_err(L, "提交发布失败（内存不足或连接已关闭）");
    mq->busy_kind = MQOP_PUBLISH;
    vm->running->state = LEX_TASK_WAIT_MQTT;
    vm->running->wait_mq = mq;
    vm->running->wait_mq_kind = MQOP_PUBLISH;
    vm->running->due = timeout > 0 ? vm->now + (uint64_t)timeout : 0;
    return lua_yield(L, 0);
}

static int mq_method_subscribe(lua_State *L)
{
    lex_mq_conn *mq = mq_check(L, 1);
    lua_ext_vm *vm = mq->vm;
    const char *topic = luaL_checkstring(L, 2);
    lua_Integer qos = 0, timeout = 30000;

    if (!lua_isnoneornil(L, 3)) {
        if (lua_istable(L, 3)) {
            qos = lex_mq_opt_int(L, 3, "qos", 0);
            timeout = lex_mq_opt_int(L, 3, "timeout", 30000);
        } else if (lua_isnumber(L, 3)) {
            qos = lua_tointeger(L, 3);
        } else {
            luaL_error(L, "mqtt：subscribe 的第 3 参数必须是 qos 数字或 opts 表");
        }
    }
    if (qos < 0 || qos > 2) return lex_mq_push_err(L, "qos 必须是 0/1/2");
    if (!topic[0]) return lex_mq_push_err(L, "topic 不能为空");
    if (!mq->mconn || mq->state != MQSTATE_CONNECTED)
        return lex_mq_push_err(L, mq->close_err[0] ? mq->close_err : "连接已断开");
    if (mq->busy_kind) return lex_mq_push_err(L, "连接上已有未完成的操作");
    if (!vm || !vm->running)
        return luaL_error(L, "conn:subscribe 等待确认只能在 sys.task 创建的任务或订阅回调里调用");
    if (!mqttx_subscribe(mq->mconn, topic, (int)qos))
        return lex_mq_push_err(L, "提交订阅失败（内存不足或连接已关闭）");
    mq->busy_kind = MQOP_SUBSCRIBE;
    vm->running->state = LEX_TASK_WAIT_MQTT;
    vm->running->wait_mq = mq;
    vm->running->wait_mq_kind = MQOP_SUBSCRIBE;
    vm->running->due = timeout > 0 ? vm->now + (uint64_t)timeout : 0;
    return lua_yield(L, 0);
}

static int mq_method_unsubscribe(lua_State *L)
{
    lex_mq_conn *mq = mq_check(L, 1);
    lua_ext_vm *vm = mq->vm;
    const char *topic = luaL_checkstring(L, 2);
    lua_Integer timeout = 30000;

    if (!lua_isnoneornil(L, 3)) {
        if (lua_istable(L, 3)) timeout = lex_mq_opt_int(L, 3, "timeout", 30000);
        else luaL_error(L, "mqtt：unsubscribe 的第 3 参数必须是 opts 表");
    }
    if (!topic[0]) return lex_mq_push_err(L, "topic 不能为空");
    if (!mq->mconn || mq->state != MQSTATE_CONNECTED)
        return lex_mq_push_err(L, mq->close_err[0] ? mq->close_err : "连接已断开");
    if (mq->busy_kind) return lex_mq_push_err(L, "连接上已有未完成的操作");
    if (!vm || !vm->running)
        return luaL_error(L, "conn:unsubscribe 等待确认只能在 sys.task 创建的任务或订阅回调里调用");
    if (!mqttx_unsubscribe(mq->mconn, topic))
        return lex_mq_push_err(L, "提交取消订阅失败（内存不足或连接已关闭）");
    mq->busy_kind = MQOP_UNSUBSCRIBE;
    vm->running->state = LEX_TASK_WAIT_MQTT;
    vm->running->wait_mq = mq;
    vm->running->wait_mq_kind = MQOP_UNSUBSCRIBE;
    vm->running->due = timeout > 0 ? vm->now + (uint64_t)timeout : 0;
    return lua_yield(L, 0);
}

static int mq_method_recv(lua_State *L)
{
    lex_mq_conn *mq = mq_check(L, 1);
    lua_ext_vm *vm = mq->vm;
    lua_Integer to = luaL_optinteger(L, 2, -1);
    lex_mq_msg *m = mq_queue_pop(mq);

    if (m) {
        mq_push_msg_table(L, m);
        mq_msg_free(m);
        return 1;
    }
    if (mq->state != MQSTATE_CONNECTED)
        return lex_mq_push_err(L, mq->close_err[0] ? mq->close_err : "连接已断开");
    if (to == 0) return lex_mq_push_err(L, "超时");
    if (!vm || !vm->running)
        return luaL_error(L, "conn:recv 等待消息只能在 sys.task 创建的任务或订阅回调里调用");
    vm->running->state = LEX_TASK_WAIT_MQTT;
    vm->running->wait_mq = mq;
    vm->running->wait_mq_kind = MQOP_RECV;
    vm->running->due = to > 0 ? vm->now + (uint64_t)to : 0;
    return lua_yield(L, 0);
}

static int mq_method_disconnect(lua_State *L)
{
    lex_mq_conn *mq = mq_check(L, 1);
    if (!mq->mconn || mq->state != MQSTATE_CONNECTED)
        return lex_mq_push_err(L, mq->close_err[0] ? mq->close_err : "连接已断开");
    mq->closing = 1;
    mqttx_disconnect(mq->mconn);
    lua_pushboolean(L, 1);
    return 1;
}

static int mq_method_state(lua_State *L)
{
    lex_mq_conn *mq = mq_check(L, 1);
    const char *s = "disconnected";
    if (mq->state == MQSTATE_CONNECTING) s = "connecting";
    else if (mq->state == MQSTATE_CONNECTED) s = "connected";
    lua_pushstring(L, s);
    return 1;
}

static int mq_gc(lua_State *L)
{
    lex_mq_conn *mq = (lex_mq_conn *)luaL_checkudata(L, 1, LEX_MQ_MT);
    if (!mq) return 0;
    if (mq->vm) {
        mqttx_client *c = NULL;
        lua_ext_vm *vm = mq->vm;
        if (mq->mconn) {
            c = vm->mqtt;
            mqttx_conn_destroy(mq->mconn);
            mq->mconn = NULL;
        }
        if (mq->counted) {
            mq->counted = 0;
            if (vm->mq_busy > 0) vm->mq_busy--;
        }
        mq_queue_clear(mq);
        if (mq->anchor_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, mq->anchor_ref);
            mq->anchor_ref = LUA_NOREF;
        }
        {
            lex_mq_conn **pp = &vm->mq_conns;
            while (*pp) {
                if (*pp == mq) { *pp = mq->next; break; }
                pp = &(*pp)->next;
            }
        }
        (void)c;
        mq->vm = NULL;
    }
    mq->next = NULL;
    return 0;
}

static int mq_tostring(lua_State *L)
{
    lex_mq_conn *mq = mq_check(L, 1);
    lua_pushfstring(L, "mqtt.conn(%s:%d)", mq->host, mq->port);
    return 1;
}

static const luaL_Reg lex_mq_methods[] = {
    { "publish",     mq_method_publish },
    { "subscribe",   mq_method_subscribe },
    { "unsubscribe", mq_method_unsubscribe },
    { "recv",        mq_method_recv },
    { "disconnect",  mq_method_disconnect },
    { "state",       mq_method_state },
    { NULL, NULL }
};

static const luaL_Reg lex_mq_funcs[] = {
    { "connect", lex_l_mq_connect },
    { NULL, NULL }
};

/* ==========================================================================*/
/*  生命周期                                                                    */
/* ==========================================================================*/

void lex_mqtt_register(lua_ext_vm *vm)
{
    lua_State *L;
    if (!vm || !vm->L) return;
    L = vm->L;

    luaL_newmetatable(L, LEX_MQ_MT);
    lua_pushcfunction(L, mq_gc);
    lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, mq_tostring);
    lua_setfield(L, -2, "__tostring");
    lua_newtable(L);
    luaL_setfuncs(L, lex_mq_methods, 0);
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);

    lua_newtable(L);
    lua_pushlightuserdata(L, vm);
    luaL_setfuncs(L, lex_mq_funcs, 1);
    lua_pushliteral(L, "1.0");
    lua_setfield(L, -2, "version");
    lua_setglobal(L, "mqtt");
}

void lex_mqtt_pump(lua_ext_vm *vm)
{
    lex_task *t;
    if (!vm) return;
    if (vm->mqtt) mqttx_client_pump(vm->mqtt);
    if (!vm->L) return;
    /* 超时：与 WebSocket 同一套做法，在 pump 早期把到期等待者唤醒（投 nil, "超时"）。
     * 注意 mq_give_* 会改任务状态，但不删除任务，安全。 */
    for (t = vm->tasks; t; t = t->next) {
        lex_mq_conn *mq;
        int kind;
        if (t->state != LEX_TASK_WAIT_MQTT || !t->due || t->due > vm->now) continue;
        mq = (lex_mq_conn *)t->wait_mq;
        kind = t->wait_mq_kind;
        if (!mq) {
            mq_give_nil_err(vm, t, "超时");
            continue;
        }
        if (kind == MQOP_CONNECT) {
            mq_give_nil_err(vm, t, "连接超时");
            mq->state = MQSTATE_DISCONNECTED;
            snprintf(mq->close_err, sizeof mq->close_err, "连接超时");
            if (mq->mconn) {
                mqttx_conn_destroy(mq->mconn);
                mq->mconn = NULL;
            }
            if (mq->counted) {
                mq->counted = 0;
                if (vm->mq_busy > 0) vm->mq_busy--;
            }
            mq_unref_anchor(mq);
        } else {
            if (mq->busy_kind == kind) mq->busy_kind = 0;
            mq_give_nil_err(vm, t, "超时");
        }
    }
}

void lex_mqtt_stop_all(lua_ext_vm *vm)
{
    lex_mq_conn *mq;
    if (!vm) return;
    for (mq = vm->mq_conns; mq; ) {
        lex_mq_conn *next = mq->next;
        if (mq->mconn) {
            mqttx_conn_destroy(mq->mconn);
            mq->mconn = NULL;
        }
        mq->state = MQSTATE_DISCONNECTED;
        mq->closing = 0;
        mq->busy_kind = 0;
        mq->counted = 0;
        snprintf(mq->close_err, sizeof mq->close_err, "脚本停止");
        mq_queue_clear(mq);
        if (mq->anchor_ref != LUA_NOREF && vm->L) {
            luaL_unref(vm->L, LUA_REGISTRYINDEX, mq->anchor_ref);
            mq->anchor_ref = LUA_NOREF;
        }
        mq = next;
    }
    vm->mq_busy = 0;
}

void lex_mqtt_shutdown(lua_ext_vm *vm)
{
    if (!vm) return;
    while (vm->mq_conns) {
        lex_mq_conn *mq = vm->mq_conns;
        vm->mq_conns = mq->next;
        mq->next = NULL;
        if (mq->mconn) {
            mqttx_conn_destroy(mq->mconn);
            mq->mconn = NULL;
        }
        mq->state = MQSTATE_DISCONNECTED;
        mq->busy_kind = 0;
        mq->counted = 0;
        mq_queue_clear(mq);
        if (mq->anchor_ref != LUA_NOREF && vm->L) {
            luaL_unref(vm->L, LUA_REGISTRYINDEX, mq->anchor_ref);
            mq->anchor_ref = LUA_NOREF;
        }
        mq->vm = NULL;
    }
    if (vm->mqtt) {
        mqttx_client_free(vm->mqtt);
        vm->mqtt = NULL;
    }
    vm->mq_busy = 0;
}
