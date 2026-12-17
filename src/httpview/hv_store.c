/* ============================================================================
 *  hv_store.c —— 请求规格生命周期与 request.json 持久化
 * ----------------------------------------------------------------------------
 *  request.json 位于 %LOCALAPPDATA%\CIMTools\request.json（与 config.json 同目录），
 *  保存收藏的接口与 API Explorer 的选中项：
 *
 *      {
 *        "version": 1,
 *        "selected": 0,
 *        "favorites": [
 *          {
 *            "id": 1,
 *            "name": "GET /v1/orders",
 *            "tag": "api.example.com",
 *            "method": 0,                      // CUI_HTTP_GET = 0 … OPTIONS = 6, WEBSOCKET = 7
 *            "url": "https://api.example.com/v1/orders?status=open",
 *            "params": [ { "key": "status", "value": "open", "enabled": true } ],
 *            "headers": [ { "key": "Accept", "value": "application/json", "enabled": true } ],
 *            "auth": { "kind": 0, "a": "", "b": "", "in": "header" },
 *            "body": {
 *                "kind": 0,                 // 0 none / 1 form-data / 2 urlencoded / 3 raw / 4 binary / 5 GraphQL
 *                "text": "",                // raw 文本 或 GraphQL query
 *                "raw_lang": 0,             // 0 Text / 1 JSON / 2 XML / 3 HTML / 4 JavaScript（仅 raw）
 *                "fields": [],              // form-data / urlencoded 字段 [{key,value,enabled}]
 *                "file": "",                // binary 文件路径
 *                "gql_vars": ""             // GraphQL variables（JSON 文本）
 *            },
 *            "options": { "follow": true, "verify": true, "timeout_ms": 30000 }
 *          }
 *        ]
 *      }
 *
 *  写盘用临时文件 + MoveFileExW 原子替换（与 plugin_settings.c 同一套），读失败
 *  保留空收藏并把原因写进 store.err，不影响页面打开。
 *  当前写 version = 2；读 version < 2 的旧文件时把旧 body.kind（1 JSON / 2 Text /
 *  3 XML / 4 Form）映射为新语义（raw 子格式 / urlencoded）。
 * ==========================================================================*/

#include "httpview_internal.h"

#include <jansson.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* ------------------------------------------------------------------------ */
/* 规格生命周期                                                              */
/* ------------------------------------------------------------------------ */

void hv_spec_init(hv_spec *s) {
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->method = CUI_HTTP_GET;
    s->auth_kind = HV_AUTH_NONE;
    snprintf(s->auth_in, sizeof s->auth_in, "header");
    s->body_kind = HV_BODY_NONE;
    s->timeout_ms = 30000;
    snprintf(s->timeout_text, sizeof s->timeout_text, "30000");
    s->follow = true;
    s->verify = true;
}

bool hv_spec_copy(hv_spec *dst, const hv_spec *src, size_t body_cap) {
    if (!dst || !src) return false;
    hv_spec t = *src;
    t.body = NULL;
    t.body_cap = 0;
    if (body_cap > 0) {
        t.body = (char *)calloc(1, body_cap);
        if (!t.body) return false;
        t.body_cap = body_cap;
        if (src->body) snprintf(t.body, body_cap, "%s", src->body);
    } else if (src->body) {
        size_t n = strlen(src->body) + 1;
        t.body = (char *)malloc(n);
        if (!t.body) return false;
        memcpy(t.body, src->body, n);
        t.body_cap = n;
    }
    if (t.method < 0 || t.method > CUI_HTTP_WEBSOCKET) t.method = CUI_HTTP_GET;
    if (t.auth_kind < 0 || t.auth_kind >= HV_AUTH_COUNT) t.auth_kind = HV_AUTH_NONE;
    if (t.body_kind < 0 || t.body_kind >= HV_BODY_COUNT) t.body_kind = HV_BODY_NONE;
    if (t.raw_lang < 0 || t.raw_lang >= HV_RAW_COUNT) t.raw_lang = HV_RAW_TEXT;
    if (t.body_field_count < 0) t.body_field_count = 0;
    if (t.body_field_count > HV_MAX_BODY_FIELDS) t.body_field_count = HV_MAX_BODY_FIELDS;
    t.body_file[sizeof t.body_file - 1] = 0;
    t.gql_vars[sizeof t.gql_vars - 1] = 0;
    if (t.param_count < 0) t.param_count = 0;
    if (t.param_count > HV_MAX_PARAMS) t.param_count = HV_MAX_PARAMS;
    if (t.header_count < 0) t.header_count = 0;
    if (t.header_count > HV_MAX_HEADERS) t.header_count = HV_MAX_HEADERS;
    if (!t.auth_in[0]) snprintf(t.auth_in, sizeof t.auth_in, "header");
    if (t.timeout_ms < 100 || t.timeout_ms > 600000) t.timeout_ms = 30000;
    if (!t.timeout_text[0]) snprintf(t.timeout_text, sizeof t.timeout_text, "%d", t.timeout_ms);
    *dst = t;
    return true;
}

void hv_spec_free(hv_spec *s) {
    if (!s) return;
    free(s->body);
    s->body = NULL;
    s->body_cap = 0;
}

const char *hv_spec_body(const hv_spec *s) {
    return (s && s->body) ? s->body : "";
}

const char *hv_auth_in_str(const hv_spec *s) {
    if (!s || !s->auth_in[0]) return "header";
    return hv_str_ieq(s->auth_in, "query") ? "query" : "header";
}

/* ------------------------------------------------------------------------ */
/* 请求规格 <-> JSON                                                         */
/* ------------------------------------------------------------------------ */

static const char *hv_js(json_t *o, const char *k) {
    json_t *v = json_is_object(o) ? json_object_get(o, k) : NULL;
    return json_is_string(v) ? json_string_value(v) : NULL;
}

static bool hv_jb(json_t *o, const char *k, bool def) {
    json_t *v = json_is_object(o) ? json_object_get(o, k) : NULL;
    if (json_is_true(v)) return true;
    if (json_is_false(v)) return false;
    return def;
}

static int hv_ji(json_t *o, const char *k, int def) {
    json_t *v = json_is_object(o) ? json_object_get(o, k) : NULL;
    if (json_is_integer(v)) {
        json_int_t n = json_integer_value(v);
        if (n > 1000000000) n = 1000000000;
        if (n < -1000000000) n = -1000000000;
        return (int)n;
    }
    return def;
}

static void hv_load_pairs(json_t *arr, cui_kv_pair *out, int *count, int cap) {
    *count = 0;
    if (!json_is_array(arr) || !out) return;
    size_t i;
    json_t *v;
    json_array_foreach(arr, i, v) {
        if (*count >= cap) break;
        if (!json_is_object(v)) continue;
        cui_kv_pair *p = &out[(*count)++];
        memset(p, 0, sizeof *p);
        hv_str_copy(p->key, sizeof p->key, hv_js(v, "key"));
        hv_str_copy(p->value, sizeof p->value, hv_js(v, "value"));
        p->enabled = hv_jb(v, "enabled", true);
        p->secret = hv_jb(v, "secret", false);
    }
}

static json_t *hv_save_pairs(const cui_kv_pair *pairs, int count, int cap) {
    json_t *arr = json_array();
    if (!arr) return NULL;
    if (count < 0) count = 0;
    if (count > cap) count = cap;
    for (int i = 0; i < count; i++) {
        json_t *o = json_object();
        if (!o) { json_decref(arr); return NULL; }
        json_object_set_new(o, "key", json_string(pairs[i].key));
        json_object_set_new(o, "value", json_string(pairs[i].value));
        json_object_set_new(o, "enabled", json_boolean(pairs[i].enabled));
        if (pairs[i].secret) json_object_set_new(o, "secret", json_boolean(true));
        if (json_array_append_new(arr, o) != 0) { json_decref(arr); return NULL; }
    }
    return arr;
}

static void hv_pct_decode(const char *s, size_t n, char *out, size_t cap) {
    size_t o = 0;
    if (!out || cap == 0) return;
    for (size_t i = 0; i < n && o + 1 < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '+') {
            out[o++] = ' ';
        } else if (c == '%' && i + 2 < n &&
                   ((s[i + 1] >= '0' && s[i + 1] <= '9') || (s[i + 1] >= 'a' && s[i + 1] <= 'f') || (s[i + 1] >= 'A' && s[i + 1] <= 'F')) &&
                   ((s[i + 2] >= '0' && s[i + 2] <= '9') || (s[i + 2] >= 'a' && s[i + 2] <= 'f') || (s[i + 2] >= 'A' && s[i + 2] <= 'F'))) {
            int hi = s[i + 1] <= '9' ? s[i + 1] - '0' : (s[i + 1] | 32) - 'a' + 10;
            int lo = s[i + 2] <= '9' ? s[i + 2] - '0' : (s[i + 2] | 32) - 'a' + 10;
            out[o++] = (char)((hi << 4) | lo);
            i += 2;
        } else {
            out[o++] = (char)c;
        }
    }
    out[o] = 0;
}

static void hv_legacy_form_to_fields(hv_spec *s) {
    const char *p = s->body;
    while (p && *p && s->body_field_count < HV_MAX_BODY_FIELDS) {
        const char *amp = strchr(p, '&');
        size_t n = amp ? (size_t)(amp - p) : strlen(p);
        if (n > 0) {
            const char *eq = memchr(p, '=', n);
            size_t kn = eq ? (size_t)(eq - p) : n;
            const char *vs = eq ? eq + 1 : p + n;
            size_t vn = eq ? n - kn - 1 : 0;
            cui_kv_pair *kv = &s->body_fields[s->body_field_count++];
            memset(kv, 0, sizeof *kv);
            kv->enabled = true;
            hv_pct_decode(p, kn, kv->key, sizeof kv->key);
            hv_pct_decode(vs, vn, kv->value, sizeof kv->value);
        }
        if (!amp) break;
        p = amp + 1;
    }
}

static void hv_spec_from_json(hv_spec *s, json_t *o, int version) {
    hv_spec_init(s);
    if (!json_is_object(o)) return;
    int m = hv_ji(o, "method", CUI_HTTP_GET);
    if (m < 0 || m > CUI_HTTP_WEBSOCKET) m = CUI_HTTP_GET;
    s->method = m;
    hv_str_copy(s->url, sizeof s->url, hv_js(o, "url"));
    hv_load_pairs(json_object_get(o, "params"), s->params, &s->param_count, HV_MAX_PARAMS);
    hv_load_pairs(json_object_get(o, "headers"), s->headers, &s->header_count, HV_MAX_HEADERS);

    json_t *auth = json_object_get(o, "auth");
    if (json_is_object(auth)) {
        int k = hv_ji(auth, "kind", HV_AUTH_NONE);
        if (k < 0 || k >= HV_AUTH_COUNT) k = HV_AUTH_NONE;
        s->auth_kind = k;
        hv_str_copy(s->auth_a, sizeof s->auth_a, hv_js(auth, "a"));
        hv_str_copy(s->auth_b, sizeof s->auth_b, hv_js(auth, "b"));
        const char *in = hv_js(auth, "in");
        hv_str_copy(s->auth_in, sizeof s->auth_in, in && in[0] ? in : "header");
    }

    json_t *body = json_object_get(o, "body");
    if (json_is_object(body)) {
        int k = hv_ji(body, "kind", HV_BODY_NONE);
        bool legacy_form = false;
        if (version < 2) {
            /* v1：1 = JSON、2 = Text、3 = XML、4 = Form(URL-encoded) */
            switch (k) {
            case 1: s->body_kind = HV_BODY_RAW; s->raw_lang = HV_RAW_JSON; break;
            case 2: s->body_kind = HV_BODY_RAW; s->raw_lang = HV_RAW_TEXT; break;
            case 3: s->body_kind = HV_BODY_RAW; s->raw_lang = HV_RAW_XML; break;
            case 4: s->body_kind = HV_BODY_URLENCODED; legacy_form = true; break;
            default: s->body_kind = HV_BODY_NONE; break;
            }
        } else {
            if (k < 0 || k >= HV_BODY_COUNT) k = HV_BODY_NONE;
            s->body_kind = k;
            int rl = hv_ji(body, "raw_lang", HV_RAW_TEXT);
            if (rl < 0 || rl >= HV_RAW_COUNT) rl = HV_RAW_TEXT;
            s->raw_lang = rl;
            hv_load_pairs(json_object_get(body, "fields"), s->body_fields,
                          &s->body_field_count, HV_MAX_BODY_FIELDS);
            hv_str_copy(s->body_file, sizeof s->body_file, hv_js(body, "file"));
            hv_str_copy(s->gql_vars, sizeof s->gql_vars, hv_js(body, "gql_vars"));
        }
        const char *text = hv_js(body, "text");
        if (text) {
            size_t n = strlen(text) + 1;
            s->body = (char *)malloc(n);
            if (s->body) { memcpy(s->body, text, n); s->body_cap = n; }
        }
        /* v1 的 Form 类型是整段 URL-encoded 文本；迁移成字段列表，保持发送语义 */
        if (legacy_form && s->body && s->body[0]) hv_legacy_form_to_fields(s);
    }

    json_t *opt = json_object_get(o, "options");
    if (json_is_object(opt)) {
        s->follow = hv_jb(opt, "follow", true);
        s->verify = hv_jb(opt, "verify", true);
        int t = hv_ji(opt, "timeout_ms", 30000);
        if (t < 100 || t > 600000) t = 30000;
        s->timeout_ms = t;
    }
    snprintf(s->timeout_text, sizeof s->timeout_text, "%d", s->timeout_ms);
}

static json_t *hv_spec_to_json(const hv_spec *s) {
    json_t *o = json_object();
    if (!o) return NULL;
    json_object_set_new(o, "method", json_integer(s->method));
    json_object_set_new(o, "url", json_string(s->url));
    json_t *p = hv_save_pairs(s->params, s->param_count, HV_MAX_PARAMS);
    json_t *h = hv_save_pairs(s->headers, s->header_count, HV_MAX_HEADERS);
    if (!p || !h) { if (p) json_decref(p); if (h) json_decref(h); json_decref(o); return NULL; }
    json_object_set_new(o, "params", p);
    json_object_set_new(o, "headers", h);

    json_t *auth = json_object();
    if (!auth) { json_decref(o); return NULL; }
    json_object_set_new(auth, "kind", json_integer(s->auth_kind));
    json_object_set_new(auth, "a", json_string(s->auth_a));
    json_object_set_new(auth, "b", json_string(s->auth_b));
    json_object_set_new(auth, "in", json_string(hv_auth_in_str(s)));
    json_object_set_new(o, "auth", auth);

    json_t *body = json_object();
    if (!body) { json_decref(o); return NULL; }
    json_object_set_new(body, "kind", json_integer(s->body_kind));
    json_object_set_new(body, "text", json_string(hv_spec_body(s)));
    json_object_set_new(body, "raw_lang", json_integer(s->raw_lang));
    json_t *bfields = hv_save_pairs(s->body_fields, s->body_field_count, HV_MAX_BODY_FIELDS);
    if (!bfields) { json_decref(body); json_decref(o); return NULL; }
    json_object_set_new(body, "fields", bfields);
    json_object_set_new(body, "file", json_string(s->body_file));
    json_object_set_new(body, "gql_vars", json_string(s->gql_vars));
    json_object_set_new(o, "body", body);

    json_t *opt = json_object();
    if (!opt) { json_decref(o); return NULL; }
    json_object_set_new(opt, "follow", json_boolean(s->follow));
    json_object_set_new(opt, "verify", json_boolean(s->verify));
    int t = hv_parse_timeout(s);
    if (s->timeout_text[0] == 0) t = s->timeout_ms;
    else {
        /* 输入框里是合法数就按它，否则按已存的 timeout_ms */
        char *end = NULL;
        long v = strtol(s->timeout_text, &end, 10);
        if (end != s->timeout_text && v >= 100 && v <= 600000) t = (int)v;
        else t = (s->timeout_ms >= 100 && s->timeout_ms <= 600000) ? s->timeout_ms : 30000;
    }
    json_object_set_new(opt, "timeout_ms", json_integer(t));
    json_object_set_new(o, "options", opt);
    return o;
}

/* ------------------------------------------------------------------------ */
/* request.json 路径与读写                                                    */
/* ------------------------------------------------------------------------ */

static bool hv_request_path(wchar_t *out, size_t cap) {
    if (!out || !cap) return false;
    out[0] = 0;
#ifdef _WIN32
    const wchar_t *dir = cim_config_dir_w();
    if (!dir || !dir[0]) return false;
    if (_snwprintf(out, cap, L"%ls\\request.json", dir) < 0) { out[0] = 0; return false; }
    out[cap - 1] = 0;
    return true;
#else
    (void)cap;
    return false;
#endif
}

static char *hv_read_all(const wchar_t *path, size_t *len) {
    *len = 0;
#ifdef _WIN32
    FILE *f = _wfopen(path, L"rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || sz > 16 * 1024 * 1024) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    buf[got] = 0;
    *len = got;
    return buf;
#else
    (void)path;
    return NULL;
#endif
}

void hv_store_init(hv_store *st) {
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->next_id = 1;
    st->selected = -1;
}

bool hv_store_load(hv_store *st) {
    if (!st) return false;
    hv_store_init(st);
#ifdef _WIN32
    wchar_t path[1100];
    if (!hv_request_path(path, sizeof path / sizeof path[0])) return false;
    size_t len = 0;
    char *bytes = hv_read_all(path, &len);
    if (!bytes) return true;                /* 文件不存在：空收藏，不是错误 */
    json_error_t je;
    json_t *root = json_loadb(bytes, len, 0, &je);
    free(bytes);
    if (!json_is_object(root)) {
        snprintf(st->err, sizeof st->err, "request.json 解析失败：第 %d 行第 %d 列，%s",
                 je.line, je.column, je.text[0] ? je.text : "不是 JSON 对象");
        if (root) json_decref(root);
        return false;
    }
    int version = hv_ji(root, "version", 1);
    json_t *arr = json_object_get(root, "favorites");
    if (json_is_array(arr)) {
        size_t i;
        json_t *v;
        json_array_foreach(arr, i, v) {
            if (st->fav_count >= HV_MAX_FAVORITES) break;
            if (!json_is_object(v)) continue;
            hv_favorite *f = &st->favs[st->fav_count];
            memset(f, 0, sizeof *f);
            int id = hv_ji(v, "id", 0);
            f->id = id > 0 ? id : st->next_id;
            if (f->id >= st->next_id) st->next_id = f->id + 1;
            hv_str_copy(f->name, sizeof f->name, hv_js(v, "name"));
            hv_str_copy(f->tag, sizeof f->tag, hv_js(v, "tag"));
            hv_spec_from_json(&f->spec, v, version);
            st->fav_count++;
        }
    }
    st->selected = hv_ji(root, "selected", -1);
    if (st->selected < -1) st->selected = -1;
    if (st->selected >= st->fav_count) st->selected = st->fav_count - 1;
    json_decref(root);
    return true;
#else
    return false;
#endif
}

bool hv_store_save(hv_store *st) {
    if (!st) return false;
    st->err[0] = 0;
#ifdef _WIN32
    wchar_t path[1100];
    if (!hv_request_path(path, sizeof path / sizeof path[0])) {
        snprintf(st->err, sizeof st->err, "无法取得配置目录（request.json 未保存）");
        return false;
    }
    json_t *root = json_object();
    if (!root) return false;
    json_object_set_new(root, "version", json_integer(2));
    json_object_set_new(root, "selected", json_integer(st->selected));
    json_t *arr = json_array();
    if (!arr) { json_decref(root); return false; }
    for (int i = 0; i < st->fav_count && i < HV_MAX_FAVORITES; i++) {
        hv_favorite *f = &st->favs[i];
        json_t *o = hv_spec_to_json(&f->spec);
        if (!o) { json_decref(arr); json_decref(root); snprintf(st->err, sizeof st->err, "序列化收藏失败"); return false; }
        json_object_set_new(o, "id", json_integer(f->id));
        json_object_set_new(o, "name", json_string(f->name));
        json_object_set_new(o, "tag", json_string(f->tag));
        if (json_array_append_new(arr, o) != 0) { json_decref(arr); json_decref(root); return false; }
    }
    json_object_set_new(root, "favorites", arr);
    char *text = json_dumps(root, JSON_INDENT(2) | JSON_ENSURE_ASCII);
    json_decref(root);
    if (!text) { snprintf(st->err, sizeof st->err, "序列化 request.json 失败"); return false; }
    size_t len = strlen(text);
    wchar_t tmp[1200];
    if (_snwprintf(tmp, sizeof tmp / sizeof tmp[0], L"%ls.tmp", path) < 0) tmp[0] = 0;
    tmp[sizeof tmp / sizeof tmp[0] - 1] = 0;
    bool ok = false;
    FILE *f = tmp[0] ? _wfopen(tmp, L"wb") : NULL;
    if (!f) {
        snprintf(st->err, sizeof st->err, "无法写入 request.json");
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
        if (!st->err[0]) snprintf(st->err, sizeof st->err, "写入 request.json 失败");
    }
    return ok;
#else
    return false;
#endif
}

/* ------------------------------------------------------------------------ */
/* 收藏管理                                                                  */
/* ------------------------------------------------------------------------ */

int hv_store_find_id(const hv_store *st, int id) {
    if (!st || id <= 0) return -1;
    for (int i = 0; i < st->fav_count; i++)
        if (st->favs[i].id == id) return i;
    return -1;
}

int hv_store_add(hv_store *st, const hv_spec *spec, const char *name, const char *tag) {
    if (!st || !spec || st->fav_count >= HV_MAX_FAVORITES) return -1;
    hv_favorite *f = &st->favs[st->fav_count];
    memset(f, 0, sizeof *f);
    f->id = st->next_id > 0 ? st->next_id : 1;
    st->next_id = f->id + 1;
    hv_str_copy(f->name, sizeof f->name, name);
    hv_str_copy(f->tag, sizeof f->tag, tag);
    if (!hv_spec_copy(&f->spec, spec, 0)) return -1;
    st->fav_count++;
    return st->fav_count - 1;
}

int hv_store_update_or_add(hv_store *st, int *fav_id, const hv_spec *spec,
                           const char *name, const char *tag) {
    if (!st || !spec) return -1;
    int idx = fav_id ? hv_store_find_id(st, *fav_id) : -1;
    if (idx >= 0) {
        hv_spec tmp;
        if (!hv_spec_copy(&tmp, spec, 0)) return -1;
        hv_spec_free(&st->favs[idx].spec);
        st->favs[idx].spec = tmp;
        if (name && name[0]) hv_str_copy(st->favs[idx].name, sizeof st->favs[idx].name, name);
        if (tag && tag[0]) hv_str_copy(st->favs[idx].tag, sizeof st->favs[idx].tag, tag);
        return idx;
    }
    idx = hv_store_add(st, spec, name, tag);
    if (idx >= 0 && fav_id) *fav_id = st->favs[idx].id;
    return idx;
}

void hv_store_remove(hv_store *st, int idx) {
    if (!st || idx < 0 || idx >= st->fav_count) return;
    hv_spec_free(&st->favs[idx].spec);
    if (idx + 1 < st->fav_count)
        memmove(&st->favs[idx], &st->favs[idx + 1], sizeof(st->favs[0]) * (size_t)(st->fav_count - idx - 1));
    st->fav_count--;
    memset(&st->favs[st->fav_count], 0, sizeof st->favs[0]);
    if (st->selected == idx)
        st->selected = idx < st->fav_count ? idx : st->fav_count - 1;
    else if (st->selected > idx)
        st->selected--;
    if (st->selected >= st->fav_count) st->selected = st->fav_count - 1;
    if (st->selected < -1) st->selected = -1;
}
