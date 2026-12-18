/* ============================================================================
 *  mv_store.c —— MQTT 会话配置与收藏持久化
 * ----------------------------------------------------------------------------
 *  mqtt_sessions.json 位于 %LOCALAPPDATA%\CIMTools\mqtt_sessions.json（与
 *  request.json / config.json 同目录）。保存会话页“收藏”以及连接成功时自动
 *  记录的完整连接参数（协议/地址/证书/TLS/高级选项/用户属性/遗嘱等），首页
 *  读取该文件展示收藏会话，双击打开一个新会话页。
 *
 *      {
 *        "version": 1,
 *        "next_id": 3,
 *        "selected": 0,
 *        "sessions": [
 *          { "id": 1, "name": "生产 Broker",
 *            "saved_at": "2026-12-17 18:40:00",
 *            "config": { "scheme": 0, "address": "127.0.0.1:1883", ... } }
 *        ]
 *      }
 * ==========================================================================*/
#include "mqttview_internal.h"

#include <jansson.h>

/* ------------------------------------------------------------------------ */
/* 默认值与拷贝（全部为定长字段，直接结构赋值即可）                          */
/* ------------------------------------------------------------------------ */

void mv_cfg_apply_defaults(mv_cfg *c) {
    if (!c) return;
    if (c->scheme < 0 || c->scheme >= MV_SCHEME_COUNT) c->scheme = MV_SCHEME_MQTT;
    if (c->cert_type < 0 || c->cert_type >= MV_CERT_COUNT) c->cert_type = MV_CERT_SERVER;
    if (c->mqtt_version != 3 && c->mqtt_version != 4 && c->mqtt_version != 5)
        c->mqtt_version = 4;
    if (c->connect_timeout_s < 1) c->connect_timeout_s = 10;
    if (c->connect_timeout_s > 600) c->connect_timeout_s = 600;
    if (c->keepalive < 0) c->keepalive = 60;
    if (c->keepalive > 65535) c->keepalive = 65535;
    if (c->reconnect_period_ms < 200) c->reconnect_period_ms = 4000;
    if (c->reconnect_period_ms > 3600000) c->reconnect_period_ms = 3600000;
    if (c->receive_max < 0 || c->receive_max > 65535) c->receive_max = 0;
    if (c->max_packet_size < 0) c->max_packet_size = 0;
    if (c->topic_alias_max < 0 || c->topic_alias_max > 65535) c->topic_alias_max = 0;
    if (c->will_qos < 0 || c->will_qos > 2) c->will_qos = 0;
    if (c->user_prop_count < 0) c->user_prop_count = 0;
    if (c->user_prop_count > MV_MAX_USER_PROPS) c->user_prop_count = MV_MAX_USER_PROPS;
}

void mv_cfg_init(mv_cfg *c) {
    if (!c) return;
    memset(c, 0, sizeof *c);
    c->scheme = MV_SCHEME_MQTT;
    c->ssl_verify = true;
    c->cert_type = MV_CERT_SERVER;
    c->mqtt_version = 4;
    c->connect_timeout_s = 10;
    c->keepalive = 60;
    c->auto_reconnect = true;
    c->reconnect_period_ms = 4000;
    c->clean_start = true;
    c->request_problem_info = true;
    mv_cfg_apply_defaults(c);
}

void mv_store_init(mv_store *st) {
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->next_id = 1;
    st->selected = -1;
}

/* ------------------------------------------------------------------------ */
/* JSON 编解码                                                               */
/* ------------------------------------------------------------------------ */

static const char *mv_js(json_t *o, const char *k) {
    json_t *v = json_is_object(o) ? json_object_get(o, k) : NULL;
    return json_is_string(v) ? json_string_value(v) : NULL;
}

static bool mv_jb(json_t *o, const char *k, bool def) {
    json_t *v = json_is_object(o) ? json_object_get(o, k) : NULL;
    if (json_is_true(v)) return true;
    if (json_is_false(v)) return false;
    if (json_is_boolean(v)) return json_boolean_value(v) != 0;
    if (json_is_integer(v)) return json_integer_value(v) != 0;
    return def;
}

static int mv_ji(json_t *o, const char *k, int def) {
    json_t *v = json_is_object(o) ? json_object_get(o, k) : NULL;
    if (json_is_integer(v)) {
        json_int_t n = json_integer_value(v);
        if (n > 2000000000) n = 2000000000;
        if (n < -2000000000) n = -2000000000;
        return (int)n;
    }
    return def;
}

static void mv_cfg_to_json(const mv_cfg *c, json_t *o) {
    if (!c || !json_is_object(o)) return;
    json_object_set_new(o, "scheme", json_integer(c->scheme));
    json_object_set_new(o, "address", json_string(c->address));
    json_object_set_new(o, "client_id", json_string(c->client_id));
    json_object_set_new(o, "username", json_string(c->username));
    json_object_set_new(o, "password", json_string(c->password));
    json_object_set_new(o, "ssl_verify", json_boolean(c->ssl_verify));
    json_object_set_new(o, "alpn", json_string(c->alpn));
    json_object_set_new(o, "cert_type", json_integer(c->cert_type));
    json_object_set_new(o, "ca_file", json_string(c->ca_file));
    json_object_set_new(o, "cert_file", json_string(c->cert_file));
    json_object_set_new(o, "key_file", json_string(c->key_file));
    json_object_set_new(o, "mqtt_version", json_integer(c->mqtt_version));
    json_object_set_new(o, "connect_timeout_s", json_integer(c->connect_timeout_s));
    json_object_set_new(o, "keepalive", json_integer(c->keepalive));
    json_object_set_new(o, "auto_reconnect", json_boolean(c->auto_reconnect));
    json_object_set_new(o, "reconnect_period_ms", json_integer(c->reconnect_period_ms));
    json_object_set_new(o, "clean_start", json_boolean(c->clean_start));
    json_object_set_new(o, "session_expiry", json_integer((json_int_t)c->session_expiry));
    json_object_set_new(o, "receive_max", json_integer(c->receive_max));
    json_object_set_new(o, "max_packet_size", json_integer(c->max_packet_size));
    json_object_set_new(o, "topic_alias_max", json_integer(c->topic_alias_max));
    json_object_set_new(o, "request_response_info", json_boolean(c->request_response_info));
    json_object_set_new(o, "request_problem_info", json_boolean(c->request_problem_info));
    json_object_set_new(o, "will_topic", json_string(c->will_topic));
    json_object_set_new(o, "will_qos", json_integer(c->will_qos));
    json_object_set_new(o, "will_retain", json_boolean(c->will_retain));
    json_object_set_new(o, "will_payload", json_string(c->will_payload));

    json_t *props = json_array();
    if (props) {
        for (int i = 0; i < c->user_prop_count && i < MV_MAX_USER_PROPS; i++) {
            const cui_kv_pair *p = &c->user_props[i];
            if (!p->key[0] && !p->value[0]) continue;
            json_t *po = json_object();
            if (!po) continue;
            json_object_set_new(po, "key", json_string(p->key));
            json_object_set_new(po, "value", json_string(p->value));
            json_object_set_new(po, "enabled", json_boolean(p->enabled));
            json_array_append_new(props, po);
        }
        json_object_set_new(o, "user_props", props);
    }
}

static void mv_cfg_from_json(mv_cfg *c, json_t *o) {
    mv_cfg_init(c);
    if (!json_is_object(o)) return;
    c->scheme = mv_ji(o, "scheme", MV_SCHEME_MQTT);
    mv_str_copy(c->address, sizeof c->address, mv_js(o, "address"));
    mv_str_copy(c->client_id, sizeof c->client_id, mv_js(o, "client_id"));
    mv_str_copy(c->username, sizeof c->username, mv_js(o, "username"));
    mv_str_copy(c->password, sizeof c->password, mv_js(o, "password"));
    c->ssl_verify = mv_jb(o, "ssl_verify", true);
    mv_str_copy(c->alpn, sizeof c->alpn, mv_js(o, "alpn"));
    c->cert_type = mv_ji(o, "cert_type", MV_CERT_SERVER);
    mv_str_copy(c->ca_file, sizeof c->ca_file, mv_js(o, "ca_file"));
    mv_str_copy(c->cert_file, sizeof c->cert_file, mv_js(o, "cert_file"));
    mv_str_copy(c->key_file, sizeof c->key_file, mv_js(o, "key_file"));
    c->mqtt_version = mv_ji(o, "mqtt_version", 4);
    c->connect_timeout_s = mv_ji(o, "connect_timeout_s", 10);
    c->keepalive = mv_ji(o, "keepalive", 60);
    c->auto_reconnect = mv_jb(o, "auto_reconnect", true);
    c->reconnect_period_ms = mv_ji(o, "reconnect_period_ms", 4000);
    c->clean_start = mv_jb(o, "clean_start", true);
    {
        json_t *v = json_object_get(o, "session_expiry");
        if (json_is_integer(v)) {
            json_int_t n = json_integer_value(v);
            if (n < 0) n = 0;
            if (n > 0xFFFFFFFFLL) n = 0xFFFFFFFFLL;
            c->session_expiry = (uint32_t)n;
        }
    }
    c->receive_max = mv_ji(o, "receive_max", 0);
    c->max_packet_size = mv_ji(o, "max_packet_size", 0);
    c->topic_alias_max = mv_ji(o, "topic_alias_max", 0);
    c->request_response_info = mv_jb(o, "request_response_info", false);
    c->request_problem_info = mv_jb(o, "request_problem_info", true);
    mv_str_copy(c->will_topic, sizeof c->will_topic, mv_js(o, "will_topic"));
    c->will_qos = mv_ji(o, "will_qos", 0);
    c->will_retain = mv_jb(o, "will_retain", false);
    mv_str_copy(c->will_payload, sizeof c->will_payload, mv_js(o, "will_payload"));

    c->user_prop_count = 0;
    json_t *props = json_object_get(o, "user_props");
    if (json_is_array(props)) {
        size_t i;
        json_t *v;
        json_array_foreach(props, i, v) {
            if (c->user_prop_count >= MV_MAX_USER_PROPS) break;
            if (!json_is_object(v)) continue;
            cui_kv_pair *p = &c->user_props[c->user_prop_count++];
            memset(p, 0, sizeof *p);
            mv_str_copy(p->key, sizeof p->key, mv_js(v, "key"));
            mv_str_copy(p->value, sizeof p->value, mv_js(v, "value"));
            p->enabled = mv_jb(v, "enabled", true);
        }
    }
    mv_cfg_apply_defaults(c);
}

/* ------------------------------------------------------------------------ */
/* 文件读写                                                                  */
/* ------------------------------------------------------------------------ */

static bool mv_store_wpath(wchar_t *out, size_t cap) {
    if (!out || cap < 32) return false;
    out[0] = 0;
    const wchar_t *dir = cim_config_dir_w();
    if (dir && dir[0]) {
        if (_snwprintf(out, cap, L"%ls\\mqtt_sessions.json", dir) < 0) return false;
    } else {
        wchar_t base[512];
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, (DWORD)(sizeof base / sizeof base[0]));
        if (n == 0 || n >= sizeof base / sizeof base[0]) return false;
        wchar_t d[600];
        if (_snwprintf(d, sizeof d / sizeof d[0], L"%ls\\CIMTools", base) < 0) return false;
        CreateDirectoryW(d, NULL);
        if (_snwprintf(out, cap, L"%ls\\mqtt_sessions.json", d) < 0) return false;
    }
    out[cap - 1] = 0;
    return true;
}

bool mv_store_load(mv_store *st) {
    if (!st) return false;
    mv_store_init(st);
    wchar_t path[1200];
    if (!mv_store_wpath(path, sizeof path / sizeof path[0])) return true;
    FILE *f = _wfopen(path, L"rb");
    if (!f) return true;                 /* 文件不存在：空列表，不是错误 */
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return true; }
    long sz = ftell(f);
    if (sz < 0 || sz > 8 * 1024 * 1024) { fclose(f); return true; }
    rewind(f);
    char *bytes = (char *)malloc((size_t)sz + 1);
    if (!bytes) { fclose(f); return false; }
    size_t got = fread(bytes, 1, (size_t)sz, f);
    fclose(f);
    bytes[got] = 0;
    if (got == 0) { free(bytes); return true; }
    json_error_t je;
    json_t *root = json_loadb(bytes, got, 0, &je);
    free(bytes);
    if (!json_is_object(root)) {
        snprintf(st->err, sizeof st->err, "mqtt_sessions.json 解析失败：第 %d 行第 %d 列，%s",
                 je.line, je.column, je.text[0] ? je.text : "不是 JSON 对象");
        if (root) json_decref(root);
        return false;
    }
    st->next_id = mv_ji(root, "next_id", 1);
    if (st->next_id < 1) st->next_id = 1;
    json_t *arr = json_object_get(root, "sessions");
    if (json_is_array(arr)) {
        size_t i;
        json_t *v;
        json_array_foreach(arr, i, v) {
            if (st->fav_count >= MV_MAX_FAVS) break;
            if (!json_is_object(v)) continue;
            mv_fav *fav = &st->favs[st->fav_count];
            memset(fav, 0, sizeof *fav);
            fav->id = mv_ji(v, "id", 0);
            if (fav->id <= 0) fav->id = st->next_id;
            if (fav->id >= st->next_id) st->next_id = fav->id + 1;
            mv_str_copy(fav->name, sizeof fav->name, mv_js(v, "name"));
            mv_str_copy(fav->saved_at, sizeof fav->saved_at, mv_js(v, "saved_at"));
            json_t *cfg = json_object_get(v, "config");
            mv_cfg_from_json(&fav->cfg, cfg);
            if (!fav->name[0]) {
                snprintf(fav->name, sizeof fav->name, "%s%s", mv_scheme_name(fav->cfg.scheme), fav->cfg.address);
            }
            st->fav_count++;
        }
    }
    st->selected = mv_ji(root, "selected", -1);
    if (st->selected < -1) st->selected = -1;
    if (st->selected >= st->fav_count) st->selected = st->fav_count - 1;
    json_decref(root);
    return true;
}

bool mv_store_save(mv_store *st) {
    if (!st) return false;
    st->err[0] = 0;
    wchar_t path[1200];
    if (!mv_store_wpath(path, sizeof path / sizeof path[0])) {
        snprintf(st->err, sizeof st->err, "无法取得配置目录（mqtt_sessions.json 未保存）");
        return false;
    }
    json_t *root = json_object();
    if (!root) return false;
    json_object_set_new(root, "version", json_integer(1));
    json_object_set_new(root, "next_id", json_integer(st->next_id > 0 ? st->next_id : 1));
    json_object_set_new(root, "selected", json_integer(st->selected));
    json_t *arr = json_array();
    if (!arr) { json_decref(root); return false; }
    for (int i = 0; i < st->fav_count && i < MV_MAX_FAVS; i++) {
        mv_fav *f = &st->favs[i];
        json_t *o = json_object();
        if (!o) { json_decref(arr); json_decref(root); return false; }
        json_object_set_new(o, "id", json_integer(f->id));
        json_object_set_new(o, "name", json_string(f->name));
        json_object_set_new(o, "saved_at", json_string(f->saved_at));
        json_t *cfg = json_object();
        if (cfg) {
            mv_cfg_to_json(&f->cfg, cfg);
            json_object_set_new(o, "config", cfg);
        }
        if (json_array_append_new(arr, o) != 0) { json_decref(arr); json_decref(root); return false; }
    }
    json_object_set_new(root, "sessions", arr);
    char *text = json_dumps(root, JSON_INDENT(2) | JSON_ENSURE_ASCII);
    json_decref(root);
    if (!text) {
        snprintf(st->err, sizeof st->err, "序列化 mqtt_sessions.json 失败");
        return false;
    }
    size_t len = strlen(text);
    wchar_t tmp[1300];
    if (_snwprintf(tmp, sizeof tmp / sizeof tmp[0], L"%ls.tmp", path) < 0) tmp[0] = 0;
    tmp[sizeof tmp / sizeof tmp[0] - 1] = 0;
    bool ok = false;
    FILE *f = tmp[0] ? _wfopen(tmp, L"wb") : NULL;
    if (!f) {
        snprintf(st->err, sizeof st->err, "无法写入 mqtt_sessions.json");
        free(text);
        return false;
    }
    ok = fwrite(text, 1, len, f) == len;
    if (ok && fputc('\n', f) == EOF) ok = false;
    if (fflush(f) != 0) ok = false;
    if (fclose(f) != 0) ok = false;
    free(text);
    if (ok) {
        bool moved = false;
        for (int i = 0; i < 10; i++) {
            if (MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) { moved = true; break; }
            DWORD e = GetLastError();
            if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION) break;
            Sleep(10);
        }
        ok = moved;
    }
    if (!ok) {
        _wremove(tmp);
        if (!st->err[0]) snprintf(st->err, sizeof st->err, "写入 mqtt_sessions.json 失败");
    }
    return ok;
}

/* ------------------------------------------------------------------------ */
/* 收藏管理                                                                  */
/* ------------------------------------------------------------------------ */

int mv_store_find_id(const mv_store *st, int id) {
    if (!st || id <= 0) return -1;
    for (int i = 0; i < st->fav_count; i++) {
        if (st->favs[i].id == id) return i;
    }
    return -1;
}

static void mv_fmt_saved_at(char *out, size_t cap) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(out, cap, "%04u-%02u-%02u %02u:%02u:%02u",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
}

static void mv_fav_auto_name(const mv_cfg *cfg, char *out, size_t cap) {
    snprintf(out, cap, "%s%s", mv_scheme_name(cfg->scheme), cfg->address);
}

/* 去掉收藏名称首尾空白（ASCII 空白）；全空白视为未命名。 */
static void mv_fav_clean_name(const char *src, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!src) return;
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
    size_t n = strlen(src);
    while (n && (src[n - 1] == ' ' || src[n - 1] == '\t' ||
                 src[n - 1] == '\r' || src[n - 1] == '\n')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, src, n);
    out[n] = 0;
}

int mv_store_upsert(mv_store *st, int *fav_id, const mv_cfg *cfg, const char *name) {
    if (!st || !cfg) return -1;
    int idx = (fav_id && *fav_id > 0) ? mv_store_find_id(st, *fav_id) : -1;
    if (idx < 0) {
        /* 未收藏的会话连接成功时按「协议 + 地址 + Client ID」归并，避免
         * 反复连接同一 Broker 在首页堆出一串重复收藏。 */
        for (int i = 0; i < st->fav_count; i++) {
            const mv_cfg *f = &st->favs[i].cfg;
            if (f->scheme == cfg->scheme && strcmp(f->address, cfg->address) == 0 &&
                strcmp(f->client_id, cfg->client_id) == 0) {
                idx = i;
                if (fav_id) *fav_id = st->favs[i].id;
                break;
            }
        }
    }
    bool is_new = idx < 0;
    if (is_new) {
        if (st->fav_count >= MV_MAX_FAVS) return -1;
        idx = st->fav_count++;
        mv_fav *f = &st->favs[idx];
        memset(f, 0, sizeof *f);
        f->id = st->next_id > 0 ? st->next_id : 1;
        st->next_id = f->id + 1;
        if (fav_id) *fav_id = f->id;
    }
    mv_fav *f = &st->favs[idx];
    f->cfg = *cfg;
    mv_cfg_apply_defaults(&f->cfg);
    char clean[MV_NAME_CAP];
    mv_fav_clean_name(name, clean, sizeof clean);
    if (clean[0]) {
        snprintf(f->name, sizeof f->name, "%s", clean);
    } else if (is_new || !f->name[0]) {
        /* 自动保存（连接成功）或旧记录没有名称：用「协议+地址」兜底，不覆盖已有命名 */
        mv_fav_auto_name(&f->cfg, f->name, sizeof f->name);
    }
    mv_fmt_saved_at(f->saved_at, sizeof f->saved_at);
    st->selected = idx;
    return idx;
}

void mv_store_remove(mv_store *st, int idx) {
    if (!st || idx < 0 || idx >= st->fav_count) return;
    for (int i = idx; i + 1 < st->fav_count; i++)
        st->favs[i] = st->favs[i + 1];
    st->fav_count--;
    if (st->selected >= st->fav_count) st->selected = st->fav_count - 1;
}
