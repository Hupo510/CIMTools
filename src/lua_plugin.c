/* ============================================================================
 *  lua_plugin.c —— Lua 插件框架实现（后台扫描 + 头解析 + 协程执行宿主）
 * ----------------------------------------------------------------------------
 *  一、后台扫描
 *    lua_plugin_registry_start() 起一个后台线程，递归枚举
 *    %LOCALAPPDATA%\CIMTools\script\plugins\ 下所有 *.lua；只读文件头（首行带
 *    `-- ==LuaPlugin==` 才继续解析到 `-- ==/LuaPlugin==` 为止），解析出的元数据
 *    放进全局只读快照，完成后通过 waker 敲醒 UI。UI 线程永远不碰目录遍历。
 *
 *  二、插件执行
 *    走向和串口脚本同一个 lua_ext 虚拟机（sys/bytes/json/regex/crypto/http），
 *    但独立一台、不绑定串口。入口函数被塞进 sys.task 协程里跑（可 yield 等
 *    HTTP），由主循环每帧 lua_plugin_tick() 推进；结果约定见 lua/Plugin.md。
 *    指令守卫沿用 lua_ext_set_guard：每次进入 VM 给一份预算，死循环会被钩子
 *    抛错并由协程里的 pcall 捕获成普通错误返回，不会卡死主线程。
 * ==========================================================================*/
#include "lua_plugin.h"

#include "appconfig.h"
#include "lua_ext.h"
#include "lua_ext_internal.h"
#include "lua.h"
#include "lauxlib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#endif

/* ============================================================================
 *  一、小工具
 * ==========================================================================*/
/* 按 UTF-8 字符边界回退：截断在半个多字节字符中间时把残片也去掉，避免留下
 * 非法 UTF-8 让界面显示成乱码方块。 */
static size_t lp_utf8_floor(const char *s, size_t n) {
    size_t i = n;
    while (i > 0 && ((unsigned char)s[i - 1] & 0xC0) == 0x80) i--;
    if (i == 0) return 0;
    unsigned char lead = (unsigned char)s[i - 1];
    size_t need = 1;
    if (lead >= 0xF0) need = 4;
    else if (lead >= 0xE0) need = 3;
    else if (lead >= 0xC0) need = 2;
    size_t have = n - (i - 1);
    return have < need ? i - 1 : n;
}

static void lp_copy(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    n = lp_utf8_floor(dst, n);
    dst[n] = 0;
}

static const char *lp_skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r') p++;
    return p;
}

static void lp_rtrim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
}

/* 拷贝一个字段值：带双引号就去掉引号（支持 \" 转义），否则取到行尾。 */
static void lp_copy_value(const char *src, char *dst, size_t cap) {
    if (!cap) return;
    src = lp_skip_ws(src);
    size_t n = 0;
    if (*src == '"') {
        src++;
        while (*src && *src != '"' && n + 1 < cap) {
            if (*src == '\\' && src[1]) src++;
            dst[n++] = *src++;
        }
    } else {
        while (*src && n + 1 < cap) dst[n++] = *src++;
    }
    while (n && (dst[n - 1] == ' ' || dst[n - 1] == '\t' || dst[n - 1] == '\r')) n--;
    n = lp_utf8_floor(dst, n);
    dst[n] = 0;
}

static bool lp_ascii_ieq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return *a == *b;
}

static bool lp_parse_quoted(const char **pp, char *dst, size_t cap) {
    const char *p = lp_skip_ws(*pp);
    if (*p != '"') return false;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        if (n + 1 < cap) dst[n++] = *p;
        p++;
    }
    if (*p != '"') return false;
    p++;
    dst[n] = 0;
    *pp = p;
    return true;
}

static bool lp_parse_double_token(const char *s, size_t len, double *out) {
    if (!len || len >= 64) return false;
    char buf[64];
    memcpy(buf, s, len);
    buf[len] = 0;
    char *end = NULL;
    double v = strtod(buf, &end);
    if (end == buf) return false;
    while (*end == ' ' || *end == '\t') end++;
    if (*end) return false;
    *out = v;
    return true;
}

static bool lp_parse_ll_full(const char *s, long long *out) {
    if (!s || !s[0]) return false;
    char *end = NULL;
    long long v = strtoll(s, &end, 10);
    if (end == s) return false;
    while (*end == ' ' || *end == '\t') end++;
    if (*end) return false;
    *out = v;
    return true;
}

static bool lp_parse_double_full(const char *s, double *out) {
    if (!s || !s[0]) return false;
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s) return false;
    while (*end == ' ' || *end == '\t') end++;
    if (*end) return false;
    *out = v;
    return true;
}

/* ============================================================================
 *  一·补、参数值规范化 / 默认值
 * ==========================================================================*/
bool lua_plugin_param_normalize(const lua_plugin_param *pr, const char *value,
                                char *out, size_t cap) {
    if (!pr || !value || !out || !cap) return false;
    out[0] = 0;
    switch (pr->type) {
    case LP_PARAM_STR:
        if (strlen(value) >= cap) return false;
        memcpy(out, value, strlen(value) + 1);
        return true;
    case LP_PARAM_ENUM:
        for (int i = 0; i < pr->enum_count; i++) {
            if (strcmp(pr->enum_values[i], value) == 0) {
                lp_copy(out, cap, value);
                return true;
            }
        }
        return false;
    case LP_PARAM_INT: {
        long long v = 0;
        if (!lp_parse_ll_full(value, &v)) return false;
        if ((pr->has_min && (double)v < pr->min_val) ||
            (pr->has_max && (double)v > pr->max_val)) return false;
        snprintf(out, cap, "%lld", v);
        return true;
    }
    case LP_PARAM_FLOAT: {
        double v = 0;
        if (!lp_parse_double_full(value, &v)) return false;
        if ((pr->has_min && v < pr->min_val) ||
            (pr->has_max && v > pr->max_val)) return false;
        snprintf(out, cap, "%.17g", v);
        return true;
    }
    case LP_PARAM_BOOL: {
        bool ok = true, v = false;
        if (lp_ascii_ieq(value, "true") || !strcmp(value, "1") ||
            lp_ascii_ieq(value, "yes") || lp_ascii_ieq(value, "on")) v = true;
        else if (lp_ascii_ieq(value, "false") || !strcmp(value, "0") ||
                 lp_ascii_ieq(value, "no") || lp_ascii_ieq(value, "off")) v = false;
        else ok = false;
        if (!ok) return false;
        lp_copy(out, cap, v ? "true" : "false");
        return true;
    }
    }
    return false;
}

void lua_plugin_param_default_text(const lua_plugin_param *pr, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!pr) return;
    if (pr->type == LP_PARAM_ENUM) {
        if (pr->has_default) lp_copy(out, cap, pr->default_str);
        else if (pr->enum_count) lp_copy(out, cap, pr->enum_values[0]);
        return;
    }
    if (pr->has_default) {
        lp_copy(out, cap, pr->default_str);
        return;
    }
    switch (pr->type) {
    case LP_PARAM_INT:
    case LP_PARAM_FLOAT: lp_copy(out, cap, "0"); break;
    case LP_PARAM_BOOL:  lp_copy(out, cap, "false"); break;
    case LP_PARAM_STR:
    default: break;
    }
}

/* ============================================================================
 *  二、头解析
 * ==========================================================================*/
static const char *const LP_OPEN  = "==LuaPlugin==";
static const char *const LP_CLOSE = "==/LuaPlugin==";

static void lp_parse_type_list(const char *rest, lua_plugin *pl) {
    const char *p = rest;
    while (*p) {
        const char *start = p;
        while (*p && *p != ',') p++;
        const char *end = p;
        while (start < end && (*start == ' ' || *start == '\t' || *start == '"' || *start == '\'')) start++;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '"' || end[-1] == '\'')) end--;
        size_t n = (size_t)(end - start);
        if (n && n < LP_TYPE_CAP && pl->type_count < LP_TYPES_MAX) {
            char token[LP_TYPE_CAP];
            memcpy(token, start, n);
            token[n] = 0;
            bool dup = false;
            for (int i = 0; i < pl->type_count; i++)
                if (strcmp(pl->types[i], token) == 0) { dup = true; break; }
            if (!dup) {
                lp_copy(pl->types[pl->type_count], LP_TYPE_CAP, token);
                if (lp_ascii_ieq(token, "annotate")) pl->type_annotate = true;
                pl->type_count++;
            }
        }
        if (*p == ',') p++;
    }
}

static void lp_parse_param_default(const char *val, lua_plugin_param *pr) {
    if (!val) return;
    switch (pr->type) {
    case LP_PARAM_STR:
        lp_copy(pr->default_str, sizeof pr->default_str, val);
        pr->has_default = true;
        break;
    case LP_PARAM_INT: {
        long long v = 0;
        if (lp_parse_ll_full(val, &v)) {
            snprintf(pr->default_str, sizeof pr->default_str, "%lld", v);
            pr->has_default = true;
        }
        break;
    }
    case LP_PARAM_FLOAT: {
        double v = 0;
        if (lp_parse_double_full(val, &v)) {
            snprintf(pr->default_str, sizeof pr->default_str, "%.17g", v);
            pr->has_default = true;
        }
        break;
    }
    case LP_PARAM_BOOL: {
        bool ok = true, v = false;
        if (lp_ascii_ieq(val, "true") || !strcmp(val, "1") || lp_ascii_ieq(val, "yes") || lp_ascii_ieq(val, "on")) v = true;
        else if (lp_ascii_ieq(val, "false") || !strcmp(val, "0") || lp_ascii_ieq(val, "no") || lp_ascii_ieq(val, "off")) v = false;
        else ok = false;
        if (ok) {
            lp_copy(pr->default_str, sizeof pr->default_str, v ? "true" : "false");
            pr->has_default = true;
        }
        break;
    }
    case LP_PARAM_ENUM: {
        for (int i = 0; i < pr->enum_count; i++) {
            if (strcmp(pr->enum_values[i], val) == 0) {
                lp_copy(pr->default_str, sizeof pr->default_str, val);
                pr->has_default = true;
                break;
            }
        }
        break;
    }
    }
}

static bool lp_parse_param(const char *sub, const char *rest, lua_plugin_param *out) {
    memset(out, 0, sizeof *out);
    size_t sn = strlen(sub);
    if (!sn || sn >= sizeof out->name) return false;
    memcpy(out->name, sub, sn);
    out->name[sn] = 0;

    const char *p = lp_skip_ws(rest);
    const char *tok = p;
    while (*p && *p != ' ' && *p != '\t' && *p != '\r') p++;
    size_t tlen = (size_t)(p - tok);
    if (!tlen) return false;
    const char *colon = (const char *)memchr(tok, ':', tlen);
    const char *type_s = tok;
    size_t type_len = colon ? (size_t)(colon - tok) : tlen;
    const char *spec = colon ? colon + 1 : tok + tlen;
    size_t spec_len = colon ? tlen - type_len - 1 : 0;
    if (type_len >= 24) return false;
    char tname[24];
    memcpy(tname, type_s, type_len);
    tname[type_len] = 0;

    if (lp_ascii_ieq(tname, "str") || lp_ascii_ieq(tname, "string")) out->type = LP_PARAM_STR;
    else if (lp_ascii_ieq(tname, "int") || lp_ascii_ieq(tname, "integer")) out->type = LP_PARAM_INT;
    else if (lp_ascii_ieq(tname, "float") || lp_ascii_ieq(tname, "number")) out->type = LP_PARAM_FLOAT;
    else if (lp_ascii_ieq(tname, "bool") || lp_ascii_ieq(tname, "boolean")) out->type = LP_PARAM_BOOL;
    else if (lp_ascii_ieq(tname, "enum")) out->type = LP_PARAM_ENUM;
    else return false;

    if (spec_len) {
        size_t copy = spec_len < sizeof out->spec - 1 ? spec_len : sizeof out->spec - 1;
        memcpy(out->spec, spec, copy);
        out->spec[copy] = 0;
    }

    if (out->type == LP_PARAM_ENUM) {
        const char *q = spec, *end = spec + spec_len;
        while (q < end) {
            const char *s = q;
            while (q < end && *q != ',' && *q != '|') q++;
            const char *e = q;
            while (s < e && (*s == ' ' || *s == '\t')) s++;
            while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
            size_t n = (size_t)(e - s);
            if (n && n < LP_PARAM_ENUM_CAP && out->enum_count < LP_PARAM_ENUM_MAX) {
                memcpy(out->enum_values[out->enum_count], s, n);
                out->enum_values[out->enum_count][n] = 0;
                out->enum_count++;
            }
            if (q < end) q++;
        }
        if (!out->enum_count) return false;
    } else if (out->type == LP_PARAM_INT || out->type == LP_PARAM_FLOAT) {
        const char *sep = NULL;
        for (size_t i = 0; i + 1 < spec_len; i++) {
            if ((spec[i] == '.' && spec[i + 1] == '.') || spec[i] == '~') { sep = spec + i; break; }
        }
        if (sep) {
            size_t sep_len = (*sep == '~') ? 1 : 2;
            double lo = 0, hi = 0;
            size_t l1 = (size_t)(sep - spec);
            size_t l2 = spec_len - l1 - sep_len;
            bool ok1 = lp_parse_double_token(spec, l1, &lo);
            bool ok2 = lp_parse_double_token(sep + sep_len, l2, &hi);
            if (ok1 && ok2 && lo <= hi) {
                out->has_min = out->has_max = true;
                out->min_val = lo;
                out->max_val = hi;
            }
        }
    }

    /* 其余部分：default=值 / "描述" / 自由文本描述 */
    p = lp_skip_ws(p);
    while (*p) {
        if (!strncmp(p, "default=", 8)) {
            p += 8;
            p = lp_skip_ws(p);
            char val[64];
            size_t vn = 0;
            if (*p == '"') {
                p++;
                while (*p && *p != '"' && vn + 1 < sizeof val) val[vn++] = *p++;
                if (*p == '"') p++;
            } else {
                while (*p && *p != ' ' && *p != '\t' && *p != '\r' && vn + 1 < sizeof val) val[vn++] = *p++;
            }
            val[vn] = 0;
            lp_parse_param_default(val, out);
            p = lp_skip_ws(p);
            continue;
        }
        char seg[160];
        size_t sn2 = 0;
        if (*p == '"') {
            p++;
            while (*p && *p != '"' && sn2 + 1 < sizeof seg) seg[sn2++] = *p++;
            if (*p == '"') p++;
        } else {
            while (*p && *p != ' ' && *p != '\t' && *p != '\r' && sn2 + 1 < sizeof seg) seg[sn2++] = *p++;
        }
        seg[sn2] = 0;
        /* 独立单词 temp / temporary / 临时：标记这是临时参数（不进取设置抽屉，
         * 由调用方在当前 Lua 虚拟机首次调用时弹框询问）。 */
        if (sn2 && (lp_ascii_ieq(seg, "temp") || lp_ascii_ieq(seg, "temporary") ||
                    !strcmp(seg, "临时"))) {
            out->temporary = true;
        } else if (sn2) {
            size_t cur = strlen(out->desc);
            if (cur && cur + 1 < sizeof out->desc) out->desc[cur++] = ' ';
            if (cur + sn2 < sizeof out->desc) {
                memcpy(out->desc + cur, seg, sn2);
                out->desc[cur + sn2] = 0;
            }
        }
        p = lp_skip_ws(p);
    }
    return true;
}

static bool lp_parse_header(const char *data, size_t len, lua_plugin *pl) {
    if (!data || len < 16) return false;
    size_t start = 0;
    if (len >= 3 && (unsigned char)data[0] == 0xEF &&
        (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF) start = 3;

    /* 首行必须是 -- ==LuaPlugin== */
    const char *nl = (const char *)memchr(data + start, '\n', len - start);
    size_t first_len = nl ? (size_t)(nl - (data + start)) : len - start;
    char line[512];
    size_t c0 = first_len < sizeof line - 1 ? first_len : sizeof line - 1;
    memcpy(line, data + start, c0);
    line[c0] = 0;
    lp_rtrim(line);
    const char *p = lp_skip_ws(line);
    if (p[0] != '-' || p[1] != '-') return false;
    p = lp_skip_ws(p + 2);
    if (strncmp(p, LP_OPEN, 13) != 0) return false;
    p += 13;

    bool closed = false;
    const char *cur = nl ? nl + 1 : data + len;
    const char *end_data = data + len;
    while (cur < end_data) {
        const char *eol = (const char *)memchr(cur, '\n', (size_t)(end_data - cur));
        size_t ll = eol ? (size_t)(eol - cur) : (size_t)(end_data - cur);
        size_t cp = ll < sizeof line - 1 ? ll : sizeof line - 1;
        memcpy(line, cur, cp);
        line[cp] = 0;
        lp_rtrim(line);
        cur = eol ? eol + 1 : end_data;

        const char *q = lp_skip_ws(line);
        if (q[0] != '-' || q[1] != '-') continue;
        q = lp_skip_ws(q + 2);
        if (strncmp(q, LP_CLOSE, 14) == 0) { closed = true; break; }
        if (*q != '@') continue;
        q++;
        char key[32];
        size_t kn = 0;
        while ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
               (*q >= '0' && *q <= '9') || *q == '_' || *q == '-') {
            if (kn + 1 < sizeof key) key[kn++] = *q;
            q++;
        }
        key[kn] = 0;
        char sub[64];
        sub[0] = 0;
        if (*q == ':') {
            q++;
            size_t sn = 0;
            while (*q && *q != ' ' && *q != '\t' && *q != '\r') {
                if (sn + 1 < sizeof sub) sub[sn++] = *q;
                q++;
            }
            sub[sn] = 0;
        }
        q = lp_skip_ws(q);

        if (!strcmp(key, "name")) lp_copy_value(q, pl->name, sizeof pl->name);
        else if (!strcmp(key, "version")) lp_copy_value(q, pl->version, sizeof pl->version);
        else if (!strcmp(key, "author")) lp_copy_value(q, pl->author, sizeof pl->author);
        else if (!strcmp(key, "description")) lp_copy_value(q, pl->description, sizeof pl->description);
        else if (!strcmp(key, "namespace")) lp_copy_value(q, pl->namespace, sizeof pl->namespace);
        else if (!strcmp(key, "type")) lp_parse_type_list(q, pl);
        else if (!strcmp(key, "menu")) {
            if (pl->menu_count < LP_MENUS_MAX) {
                lua_plugin_menu *m = &pl->menus[pl->menu_count];
                memset(m, 0, sizeof *m);
                lp_copy(m->type, sizeof m->type, sub);
                const char *mp = q;
                if (lp_parse_quoted(&mp, m->path, sizeof m->path)) {
                    mp = lp_skip_ws(mp);
                    if (*mp == ':') {
                        mp++;
                        if (lp_parse_quoted(&mp, m->action, sizeof m->action) &&
                            m->path[0] && m->action[0]) {
                            pl->menu_count++;
                        }
                    }
                }
            }
        } else if (!strcmp(key, "param")) {
            if (sub[0] && pl->param_count < LP_PARAMS_MAX) {
                if (lp_parse_param(sub, q, &pl->params[pl->param_count]))
                    pl->param_count++;
            }
        }
    }
    if (!closed || !pl->name[0] || pl->type_count == 0) return false;
    pl->valid = true;
    return true;
}

/* ============================================================================
 *  三、后台扫描
 * ==========================================================================*/
#define LP_HEADER_READ (32 * 1024)   /* 头解析只读前 32 KiB，足够容纳插件头 */

static bool lp_read_head(const wchar_t *path, char **out, size_t *out_len) {
    *out = NULL;
    *out_len = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0) { CloseHandle(h); return false; }
    size_t want = (size_t)sz.QuadPart;
    if (want > LP_HEADER_READ) want = LP_HEADER_READ;
    char *buf = (char *)malloc(want + 1);
    if (!buf) { CloseHandle(h); return false; }
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, (DWORD)want, &got, NULL);
    CloseHandle(h);
    if (!ok || !got) { free(buf); return false; }
    buf[got] = 0;
    *out = buf;
    *out_len = got;
    return true;
}

static void lp_wide_to_utf8(const wchar_t *w, char *dst, size_t cap) {
    if (!cap) return;
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, dst, (int)cap, NULL, NULL))
        dst[0] = 0;
}

static int lp_cmp_plugin(const void *a, const void *b) {
    return _stricmp(((const lua_plugin *)a)->rel_path, ((const lua_plugin *)b)->rel_path);
}

static void lp_scan_dir(const wchar_t *dir, const wchar_t *rel, int depth,
                        lua_plugin *items, int *count, int cap) {
    if (depth > 8) return;
    wchar_t pattern[LP_PATH_CAP];
    if (_snwprintf(pattern, LP_PATH_CAP, L"%ls\\*", dir) < 0) return;
    pattern[LP_PATH_CAP - 1] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        wchar_t full[LP_PATH_CAP];
        if (_snwprintf(full, LP_PATH_CAP, L"%ls\\%ls", dir, fd.cFileName) < 0) continue;
        full[LP_PATH_CAP - 1] = 0;
        wchar_t rel_next[LP_REL_PATH_CAP];
        if (rel[0]) {
            if (_snwprintf(rel_next, LP_REL_PATH_CAP, L"%ls/%ls", rel, fd.cFileName) < 0) continue;
        } else {
            if (_snwprintf(rel_next, LP_REL_PATH_CAP, L"%ls", fd.cFileName) < 0) continue;
        }
        rel_next[LP_REL_PATH_CAP - 1] = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            lp_scan_dir(full, rel_next, depth + 1, items, count, cap);
            continue;
        }
        size_t nl = wcslen(fd.cFileName);
        if (nl <= 4 || _wcsicmp(fd.cFileName + nl - 4, L".lua") != 0) continue;
        if (*count >= cap) continue;
        char *src = NULL;
        size_t len = 0;
        if (!lp_read_head(full, &src, &len)) continue;
        lua_plugin tmp;
        memset(&tmp, 0, sizeof tmp);
        bool ok = lp_parse_header(src, len, &tmp);
        free(src);
        if (!ok) continue;
        lp_wide_to_utf8(rel_next, tmp.rel_path, sizeof tmp.rel_path);
        wcsncpy(tmp.full_path, full, LP_PATH_CAP - 1);
        tmp.full_path[LP_PATH_CAP - 1] = 0;
        items[(*count)++] = tmp;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static SRWLOCK g_reg_lock = SRWLOCK_INIT;
static HANDLE g_reg_thread = NULL;
static bool g_reg_started = false;
static bool g_reg_ready = false;
static char g_reg_error[160];
static lua_plugin *g_reg_items = NULL;
static int g_reg_count = 0;
static void (*g_reg_wake)(void *user) = NULL;
static void *g_reg_wake_user = NULL;

static void lp_reg_notify(void) {
    void (*fn)(void *) = NULL;
    void *user = NULL;
    AcquireSRWLockShared(&g_reg_lock);
    fn = g_reg_wake;
    user = g_reg_wake_user;
    ReleaseSRWLockShared(&g_reg_lock);
    if (fn) fn(user);
}

static unsigned __stdcall lp_scan_proc(void *arg) {
    (void)arg;
    lua_plugin *arr = (lua_plugin *)calloc(LP_MAX_PLUGINS, sizeof *arr);
    int count = 0;
    char err[160] = {0};
    if (!arr) {
        lp_copy(err, sizeof err, "内存不足，无法扫描插件目录");
    } else {
        const wchar_t *base = cim_config_dir_w();
        if (!base || !base[0]) {
            lp_copy(err, sizeof err, "无法取得配置目录");
        } else {
            wchar_t dir[LP_PATH_CAP];
            if (_snwprintf(dir, LP_PATH_CAP, L"%ls\\script\\plugins", base) < 0)
                lp_copy(err, sizeof err, "插件目录路径过长");
            else {
                dir[LP_PATH_CAP - 1] = 0;
                lp_scan_dir(dir, L"", 0, arr, &count, LP_MAX_PLUGINS);
                qsort(arr, (size_t)count, sizeof *arr, lp_cmp_plugin);
            }
        }
    }
    AcquireSRWLockExclusive(&g_reg_lock);
    free(g_reg_items);
    g_reg_items = arr;
    g_reg_count = arr ? count : 0;
    lp_copy(g_reg_error, sizeof g_reg_error, err);
    g_reg_ready = true;
    ReleaseSRWLockExclusive(&g_reg_lock);
    lp_reg_notify();
    return 0;
}

void lua_plugin_registry_set_waker(void (*wake)(void *user), void *user) {
    AcquireSRWLockExclusive(&g_reg_lock);
    g_reg_wake = wake;
    g_reg_wake_user = user;
    ReleaseSRWLockExclusive(&g_reg_lock);
}

void lua_plugin_registry_start(void) {
    AcquireSRWLockExclusive(&g_reg_lock);
    if (g_reg_started) { ReleaseSRWLockExclusive(&g_reg_lock); return; }
    g_reg_started = true;
    g_reg_ready = false;
    g_reg_error[0] = 0;
    ReleaseSRWLockExclusive(&g_reg_lock);

    uintptr_t h = _beginthreadex(NULL, 0, lp_scan_proc, NULL, 0, NULL);
    if (!h) {
        AcquireSRWLockExclusive(&g_reg_lock);
        g_reg_ready = true;
        lp_copy(g_reg_error, sizeof g_reg_error, "无法创建插件扫描线程");
        ReleaseSRWLockExclusive(&g_reg_lock);
        lp_reg_notify();
        return;
    }
    AcquireSRWLockExclusive(&g_reg_lock);
    g_reg_thread = (HANDLE)h;
    ReleaseSRWLockExclusive(&g_reg_lock);
}

void lua_plugin_registry_shutdown(void) {
    HANDLE th = NULL;
    AcquireSRWLockExclusive(&g_reg_lock);
    th = g_reg_thread;
    g_reg_thread = NULL;
    ReleaseSRWLockExclusive(&g_reg_lock);
    if (th) {
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
    }
    AcquireSRWLockExclusive(&g_reg_lock);
    free(g_reg_items);
    g_reg_items = NULL;
    g_reg_count = 0;
    g_reg_ready = false;
    g_reg_started = false;
    g_reg_wake = NULL;
    g_reg_wake_user = NULL;
    ReleaseSRWLockExclusive(&g_reg_lock);
}

bool lua_plugin_registry_scanning(void) {
    bool scanning;
    AcquireSRWLockShared(&g_reg_lock);
    scanning = g_reg_started && !g_reg_ready;
    ReleaseSRWLockShared(&g_reg_lock);
    return scanning;
}

bool lua_plugin_registry_ready(void) {
    bool ready;
    AcquireSRWLockShared(&g_reg_lock);
    ready = g_reg_ready;
    ReleaseSRWLockShared(&g_reg_lock);
    return ready;
}

int lua_plugin_registry_count(void) {
    int n;
    AcquireSRWLockShared(&g_reg_lock);
    n = g_reg_ready ? g_reg_count : 0;
    ReleaseSRWLockShared(&g_reg_lock);
    return n;
}

const lua_plugin *lua_plugin_registry_at(int index) {
    /* 扫描完成后的快照不再变化；UI 只在 ready 后取用。 */
    AcquireSRWLockShared(&g_reg_lock);
    bool ready = g_reg_ready;
    int n = g_reg_count;
    ReleaseSRWLockShared(&g_reg_lock);
    if (!ready || index < 0 || index >= n) return NULL;
    return &g_reg_items[index];
}

const char *lua_plugin_registry_error(void) {
    return g_reg_error;
}

/* ============================================================================
 *  四、插件执行宿主
 * ==========================================================================*/
#define LP_SCRIPT_MAX (256 * 1024)
#define LP_MODULE_MAX 32

typedef struct {
    char rel_path[LP_REL_PATH_CAP];
    int ref;                       /* registry 引用；LUA_NOREF = chunk 没返回值 */
} lp_module;

typedef struct {
    bool active;
    bool done;
    bool abandoned;
    int box_ref;
    lua_plugin_result result;
    char action[LP_MENU_ACTION_CAP];
} lp_job;

static lua_ext_vm *g_vm = NULL;
static int g_spawn_ref = LUA_NOREF;
static lp_module g_modules[LP_MODULE_MAX];
static int g_module_count = 0;
static lp_job g_job = { false, false, false, LUA_NOREF, {0}, "" };
static int g_guard_budget = 0;

static const char k_spawn_helper[] =
    "local sys_task = sys.task\n"
    "return function(fn, box, input, params)\n"
    "  sys_task(function()\n"
    "    local ok, r1, r2 = pcall(fn, input, params)\n"
    "    box.ok = ok\n"
    "    box.r1 = r1\n"
    "    box.r2 = r2\n"
    "    box.done = true\n"
    "  end)\n"
    "end\n";

static bool lp_guard(void *user) {
    (void)user;
    if (--g_guard_budget <= 0) return false;
    return true;
}

static void lp_host_print(void *user, const char *text, size_t len) {
    (void)user; (void)text; (void)len;
}
static int lp_host_write(void *user, const char *data, size_t len) {
    (void)user; (void)data; (void)len; return -1;
}
static void lp_host_wake(void *user) {
    (void)user;
    lp_reg_notify();
}

static bool lp_read_script(const wchar_t *path, char **out, size_t *out_len) {
    *out = NULL;
    *out_len = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > LP_SCRIPT_MAX) {
        CloseHandle(h);
        return false;
    }
    char *buf = (char *)malloc((size_t)sz.QuadPart + 1);
    if (!buf) { CloseHandle(h); return false; }
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL);
    CloseHandle(h);
    if (!ok) { free(buf); return false; }
    buf[got] = 0;
    *out = buf;
    *out_len = got;
    return true;
}

static bool lp_runtime_ensure(char *err, size_t errcap) {
    if (g_vm) return true;
    lua_ext_host h;
    memset(&h, 0, sizeof h);
    h.print = lp_host_print;
    h.write = lp_host_write;
    h.wake = lp_host_wake;
    g_vm = lua_ext_open(&h);
    if (!g_vm) {
        if (err && errcap) snprintf(err, errcap, "无法创建插件 Lua 虚拟机");
        return false;
    }
    /* 插件脚本用 require("hexbase") 这样的模块名加载同目录/子目录脚本：默认
     * package.path 只有进程工作目录的 .\?.lua，桌面启动时根本找不到部署目录。
     * 把 %config%\script\plugins 下的 ?.lua 与 ?\init.lua 插到最前面。 */
    {
        const wchar_t *base = cim_config_dir_w();
        wchar_t wdir[LP_PATH_CAP];
        if (base && base[0] &&
            _snwprintf(wdir, LP_PATH_CAP,
                       L"%ls\\script\\plugins\\?.lua;%ls\\script\\plugins\\?\\init.lua",
                       base, base) > 0) {
            wdir[LP_PATH_CAP - 1] = 0;
            char u8[LP_PATH_CAP * 4];
            lp_wide_to_utf8(wdir, u8, sizeof u8);
            if (u8[0]) lua_ext_add_package_path(g_vm, u8);
        }
    }
    lua_ext_set_guard(g_vm, lp_guard, NULL, 2000);
    lua_State *L = g_vm->L;
    g_guard_budget = 500;
    int st = luaL_loadbufferx(L, k_spawn_helper, sizeof k_spawn_helper - 1, "=plugin.spawn", "t");
    if (st == LUA_OK) st = lua_pcall(L, 0, 1, 0);
    if (st != LUA_OK) {
        const char *msg = lua_tostring(L, -1);
        if (err && errcap) snprintf(err, errcap, "插件运行时初始化失败：%s", msg ? msg : "未知错误");
        lua_settop(L, 0);
        lua_ext_close(g_vm);
        g_vm = NULL;
        return false;
    }
    g_spawn_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    g_module_count = 0;
    for (int i = 0; i < LP_MODULE_MAX; i++) {
        g_modules[i].rel_path[0] = 0;
        g_modules[i].ref = LUA_NOREF;
    }
    return true;
}

bool lua_plugin_runtime_ensure(char *err, size_t errcap) {
    if (err && errcap) err[0] = 0;
    return lp_runtime_ensure(err, errcap);
}

bool lua_plugin_runtime_ready(void) {
    return g_vm != NULL;
}

/* ---- 临时参数：存在当前 VM 的 registry["plugin_temp_params"] 表里 ----
 * 结构是 { [插件键] = { [参数名] = 规范化后的值文本 } }，插件键优先 @namespace，
 * 没有就是相对路径。表挂在 VM 的 registry 上，随 lua_ext_close 一起销毁；以后
 * 若重建/多开 VM，各 VM 的临时参数天然互相独立，各自都要重新询问一次。 */
static const char k_temp_table_field[] = "plugin_temp_params";

static const char *lp_plugin_key(const lua_plugin *pl) {
    if (!pl) return "";
    return pl->namespace[0] ? pl->namespace : pl->rel_path;
}

static const lua_plugin_param *lp_find_param(const lua_plugin *pl, const char *name) {
    if (!pl || !name || !name[0]) return NULL;
    for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++)
        if (strcmp(pl->params[i].name, name) == 0) return &pl->params[i];
    return NULL;
}

/* 把临时参数表压到栈顶；create=false 时没有就返回 false（栈上不留东西）。 */
static bool lp_temp_push_table(lua_State *L, bool create) {
    lua_getfield(L, LUA_REGISTRYINDEX, k_temp_table_field);
    if (lua_istable(L, -1)) return true;
    lua_pop(L, 1);
    if (!create) return false;
    lua_newtable(L);
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, k_temp_table_field);
    return true;
}

bool lua_plugin_temp_get(const lua_plugin *pl, const char *name, char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    if (!g_vm || !pl || !name || !name[0] || !out || !cap) return false;
    lua_State *L = g_vm->L;
    int top = lua_gettop(L);
    bool found = false;
    if (lp_temp_push_table(L, false)) {                     /* 总表 */
        lua_getfield(L, -1, lp_plugin_key(pl));             /* 总表, 插件表 */
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, name);                      /* 总表, 插件表, 值 */
            if (lua_isstring(L, -1)) {
                const char *s = lua_tostring(L, -1);
                lp_copy(out, cap, s ? s : "");
                found = true;
            }
        }
    }
    lua_settop(L, top);
    return found;
}

bool lua_plugin_temp_set(const lua_plugin *pl, const char *name, const char *value) {
    if (!pl || !name || !name[0]) return false;
    const lua_plugin_param *pr = lp_find_param(pl, name);
    if (!pr || !pr->temporary) return false;
    char norm[LP_PARAM_VALUE_CAP];
    if (!lua_plugin_param_normalize(pr, value, norm, sizeof norm)) return false;
    if (!lp_runtime_ensure(NULL, 0)) return false;
    lua_State *L = g_vm->L;
    int top = lua_gettop(L);
    if (!lp_temp_push_table(L, true)) { lua_settop(L, top); return false; }
    lua_getfield(L, -1, lp_plugin_key(pl));                 /* 总表, 插件表(或 nil) */
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);                                      /* 总表 */
        lua_newtable(L);                                    /* 总表, 插件表 */
        lua_pushvalue(L, -1);                               /* 总表, 插件表, 插件表 */
        lua_setfield(L, -3, lp_plugin_key(pl));             /* 总表, 插件表 */
    }
    lua_pushstring(L, norm);
    lua_setfield(L, -2, name);
    lua_settop(L, top);
    return true;
}

int lua_plugin_temp_missing(const lua_plugin *pl, bool *missing) {
    if (!pl || !missing) return -1;
    for (int i = 0; i < LP_PARAMS_MAX; i++) missing[i] = false;
    if (!lp_runtime_ensure(NULL, 0)) return -1;
    int n = 0;
    char buf[LP_PARAM_VALUE_CAP];
    for (int i = 0; i < pl->param_count && i < LP_PARAMS_MAX; i++) {
        const lua_plugin_param *pr = &pl->params[i];
        if (!pr->temporary) continue;
        if (!lua_plugin_temp_get(pl, pr->name, buf, sizeof buf)) {
            missing[i] = true;
            n++;
        }
    }
    return n;
}

bool lua_plugin_temp_reset(const lua_plugin *pl) {
    if (!pl) return false;
    if (!g_vm) return true;   /* VM 尚未创建：没有任何临时参数记录 */
    lua_State *L = g_vm->L;
    int top = lua_gettop(L);
    if (lp_temp_push_table(L, false)) {          /* 总表 */
        lua_pushnil(L);
        lua_setfield(L, -2, lp_plugin_key(pl)); /* 总表[插件键] = nil */
    }
    lua_settop(L, top);
    return true;
}

static lp_module *lp_module_find(const char *rel_path) {
    for (int i = 0; i < g_module_count; i++)
        if (!strcmp(g_modules[i].rel_path, rel_path)) return &g_modules[i];
    return NULL;
}

static bool lp_module_load(const lua_plugin *pl, char *err, size_t errcap) {
    if (lp_module_find(pl->rel_path)) return true;
    if (g_module_count >= LP_MODULE_MAX) {
        snprintf(err, errcap, "插件任务/模块数已达上限（%d）", LP_MODULE_MAX);
        return false;
    }
    char *src = NULL;
    size_t len = 0;
    if (!lp_read_script(pl->full_path, &src, &len)) {
        snprintf(err, errcap, "无法读取插件脚本：%s", pl->rel_path);
        return false;
    }
    lua_State *L = g_vm->L;
    int top = lua_gettop(L);
    g_guard_budget = 1000;
    /* 编辑器可能带 UTF-8 BOM：直接给 loadbuffer 会报语法错误，这里先跳过。 */
    size_t skip = 0;
    if (len >= 3 && (unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB &&
        (unsigned char)src[2] == 0xBF) skip = 3;
    int st = luaL_loadbufferx(L, src + skip, len - skip, pl->rel_path, "t");
    free(src);
    if (st == LUA_OK) st = lua_pcall(L, 0, 1, 0);
    if (st != LUA_OK) {
        const char *msg = lua_tostring(L, -1);
        snprintf(err, errcap, "%s", msg ? msg : "插件脚本加载失败");
        lua_settop(L, top);
        return false;
    }
    int ref = LUA_NOREF;
    if (lua_isnil(L, -1)) lua_pop(L, 1);
    else ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_settop(L, top);
    lp_module *m = &g_modules[g_module_count++];
    lp_copy(m->rel_path, sizeof m->rel_path, pl->rel_path);
    m->ref = ref;
    return true;
}

bool lua_plugin_module_loaded(const lua_plugin *pl) {
    if (!g_vm || !pl || !pl->rel_path[0]) return false;
    return lp_module_find(pl->rel_path) != NULL;
}

bool lua_plugin_module_ensure(const lua_plugin *pl, char *err, size_t errcap) {
    if (err && errcap) err[0] = 0;
    if (!pl || !pl->rel_path[0]) {
        if (err && errcap) snprintf(err, errcap, "插件信息无效");
        return false;
    }
    if (!lp_runtime_ensure(err, errcap)) return false;
    if (!lp_module_load(pl, err, errcap)) return false;
    return true;
}

/* 把当前栈顶表里的 action（可用 '.' 分隔层级）压到栈顶；成功时表被替换成函数。 */
static bool lp_push_member_on_top(lua_State *L, const char *action) {
    char buf[LP_MENU_ACTION_CAP];
    lp_copy(buf, sizeof buf, action);
    char *p = buf;
    for (;;) {
        if (!lua_istable(L, -1)) return false;
        char *dot = strchr(p, '.');
        size_t len = dot ? (size_t)(dot - p) : strlen(p);
        if (!len) return false;
        lua_pushlstring(L, p, len);
        lua_gettable(L, -2);
        lua_remove(L, -2);
        if (!dot) break;
        p = dot + 1;
    }
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        return false;
    }
    return true;
}

static bool lp_push_action(lua_State *L, const lp_module *mod, const char *action,
                           char *err, size_t errcap) {
    int top = lua_gettop(L);
    if (mod && mod->ref != LUA_NOREF) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, mod->ref);
        if (lp_push_member_on_top(L, action)) return true;
        lua_settop(L, top);
    }
    lua_pushglobaltable(L);
    if (lp_push_member_on_top(L, action)) return true;
    lua_settop(L, top);
    snprintf(err, errcap, "找不到入口函数：%s", action ? action : "(空)");
    return false;
}

static void lp_push_params(lua_State *L, const lua_plugin *pl,
                           const char *const *values, int value_count) {
    lua_newtable(L);
    for (int i = 0; i < pl->param_count; i++) {
        const lua_plugin_param *pr = &pl->params[i];
        const char *ov = (values && i < value_count) ? values[i] : NULL;
        switch (pr->type) {
        case LP_PARAM_STR:
            lua_pushstring(L, ov ? ov : pr->default_str);
            break;
        case LP_PARAM_ENUM: {
            const char *pick = ov;
            if (!pick) pick = pr->has_default ? pr->default_str
                            : (pr->enum_count ? pr->enum_values[0] : "");
            lua_pushstring(L, pick);
            break;
        }
        case LP_PARAM_INT: {
            long long v = 0;
            if (!ov || !lp_parse_ll_full(ov, &v)) {
                v = 0;
                if (pr->has_default) (void)lp_parse_ll_full(pr->default_str, &v);
            }
            lua_pushinteger(L, (lua_Integer)v);
            break;
        }
        case LP_PARAM_FLOAT: {
            double v = 0;
            if (!ov || !lp_parse_double_full(ov, &v)) {
                v = 0;
                if (pr->has_default) (void)lp_parse_double_full(pr->default_str, &v);
            }
            lua_pushnumber(L, (lua_Number)v);
            break;
        }
        case LP_PARAM_BOOL: {
            bool v;
            if (ov) v = ov[0] && strcmp(ov, "false") != 0 && strcmp(ov, "0") != 0;
            else v = pr->has_default && !strcmp(pr->default_str, "true");
            lua_pushboolean(L, v);
            break;
        }
        }
        lua_setfield(L, -2, pr->name);
    }
}

static void lp_job_clear(void) {
    lua_plugin_result_free(&g_job.result);
    int box = g_job.box_ref;
    memset(&g_job, 0, sizeof g_job);
    g_job.box_ref = LUA_NOREF;
    if (g_vm && box != LUA_NOREF)
        luaL_unref(g_vm->L, LUA_REGISTRYINDEX, box);
}

bool lua_plugin_call_async(const lua_plugin *plugin, const char *action,
                           const void *input, size_t input_len,
                           const char *const *param_values, int param_value_count,
                           char *err, size_t errcap) {
    if (err && errcap) err[0] = 0;
    if (!plugin || !action || !action[0]) {
        if (err && errcap) snprintf(err, errcap, "插件或入口函数无效");
        return false;
    }
    if (g_job.active) {
        if (err && errcap) snprintf(err, errcap, "已有插件任务正在执行，请稍候");
        return false;
    }
    if (!lp_runtime_ensure(err, errcap)) return false;
    if (!lp_module_load(plugin, err, errcap)) return false;
    lp_module *mod = lp_module_find(plugin->rel_path);
    lua_State *L = g_vm->L;
    lua_settop(L, 0);

    lua_rawgeti(L, LUA_REGISTRYINDEX, g_spawn_ref);   /* spawn 必须压在参数下面 */
    if (!lp_push_action(L, mod, action, err, errcap)) {
        lua_settop(L, 0);
        return false;
    }
    lua_newtable(L);
    int box_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_rawgeti(L, LUA_REGISTRYINDEX, box_ref);
    if (input && input_len) lua_pushlstring(L, (const char *)input, input_len);
    else lua_pushliteral(L, "");
    lp_push_params(L, plugin, param_values, param_value_count);

    g_guard_budget = 1000;
    int st = lua_pcall(L, 4, 0, 0);
    if (st != LUA_OK) {
        const char *msg = lua_tostring(L, -1);
        if (err && errcap) snprintf(err, errcap, "%s", msg ? msg : "插件启动失败");
        lua_settop(L, 0);
        luaL_unref(L, LUA_REGISTRYINDEX, box_ref);
        return false;
    }
    lua_settop(L, 0);
    lp_job_clear();
    memset(&g_job, 0, sizeof g_job);
    g_job.active = true;
    g_job.box_ref = box_ref;
    lp_copy(g_job.action, sizeof g_job.action, action);
    return true;
}

static void lp_extract_result(void) {
    lua_plugin_result *r = &g_job.result;
    memset(r, 0, sizeof *r);
    lua_State *L = g_vm->L;
    int top = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, g_job.box_ref);   /* box */
    lua_getfield(L, -1, "ok");
    bool ok = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    lua_getfield(L, -1, "r1");                          /* box, r1 */
    lua_getfield(L, -2, "r2");                          /* box, r1, r2 */

    if (!ok) {
        const char *msg = lua_tostring(L, -2);
        if (!msg) msg = "插件执行失败";
        snprintf(r->error, sizeof r->error, "%s", msg);
        r->kind = LP_RESULT_ERROR;
        lua_settop(L, top);
        return;
    }
    int t1 = lua_type(L, -2);
    if (t1 == LUA_TNIL) {
        r->kind = LP_RESULT_NIL;
        /* 允许插件用 `return nil, "失败原因"` 附带失败说明。 */
        if (lua_type(L, -1) == LUA_TSTRING) {
            const char *why = lua_tostring(L, -1);
            if (why && why[0]) snprintf(r->error, sizeof r->error, "%s", why);
        }
    } else if (t1 != LUA_TSTRING) {
        snprintf(r->error, sizeof r->error, "插件返回值必须是字符串或 nil");
        r->kind = LP_RESULT_ERROR;
    } else {
        size_t tl = 0;
        const char *ts = lua_tolstring(L, -2, &tl);
        r->text = (char *)malloc(tl + 1);
        if (!r->text) {
            snprintf(r->error, sizeof r->error, "内存不足");
            r->kind = LP_RESULT_ERROR;
        } else {
            if (tl) memcpy(r->text, ts, tl);
            r->text[tl] = 0;
            r->text_len = tl;
            int t2 = lua_type(L, -1);
            if (t2 == LUA_TNIL) {
                r->kind = LP_RESULT_TEXT;
            } else if (t2 == LUA_TTABLE) {
                size_t count = (size_t)lua_rawlen(L, -1);
                bool bad = false;
                if (count > 256) {
                    snprintf(r->error, sizeof r->error, "标记区间过多（最多 256 个）");
                    bad = true;
                } else if (count) {
                    r->ranges = (lua_plugin_range *)calloc(count, sizeof *r->ranges);
                    if (!r->ranges) {
                        snprintf(r->error, sizeof r->error, "内存不足");
                        bad = true;
                    }
                }
                for (size_t i = 1; i <= count && !bad; i++) {
                    lua_rawgeti(L, -1, (lua_Integer)i);
                    if (!lua_istable(L, -1)) {
                        snprintf(r->error, sizeof r->error,
                                 "标记区间格式应为 [[起始偏移, 长度], ...]");
                        bad = true;
                        lua_pop(L, 1);
                        break;
                    }
                    lua_rawgeti(L, -1, 1);
                    lua_rawgeti(L, -2, 2);
                    if (!lua_isinteger(L, -2) || !lua_isinteger(L, -1)) {
                        snprintf(r->error, sizeof r->error,
                                 "标记区间格式应为 [[起始偏移, 长度], ...]（整数）");
                        bad = true;
                        lua_pop(L, 3);
                        break;
                    }
                    long long off = (long long)lua_tointeger(L, -2);
                    long long len = (long long)lua_tointeger(L, -1);
                    lua_pop(L, 3);
                    if (off < 0 || len <= 0) {
                        snprintf(r->error, sizeof r->error,
                                 "标记区间越界：偏移需 >= 0，长度需 > 0");
                        bad = true;
                        break;
                    }
                    r->ranges[r->range_count].offset = off;
                    r->ranges[r->range_count].length = len;
                    r->range_count++;
                }
                if (bad) {
                    free(r->ranges);
                    r->ranges = NULL;
                    r->range_count = 0;
                    free(r->text);
                    r->text = NULL;
                    r->text_len = 0;
                    r->kind = LP_RESULT_ERROR;
                } else {
                    r->has_ranges = r->range_count > 0;
                    r->kind = LP_RESULT_TEXT;
                }
            } else {
                snprintf(r->error, sizeof r->error,
                         "第二个返回值必须是 [[起始偏移, 长度], ...] 或 nil");
                free(r->text);
                r->text = NULL;
                r->text_len = 0;
                r->kind = LP_RESULT_ERROR;
            }
        }
    }
    lua_settop(L, top);
}

void lua_plugin_tick(void) {
    if (!g_job.active || g_job.done || !g_vm) return;
    g_guard_budget = 1500;
    (void)lua_ext_pump(g_vm, GetTickCount64());
    if (lua_ext_exit_pending(g_vm)) lua_ext_clear_exit(g_vm);
    lua_State *L = g_vm->L;
    int top = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, g_job.box_ref);
    lua_getfield(L, -1, "done");
    bool done = lua_toboolean(L, -1) != 0;
    lua_settop(L, top);
    if (!done) return;
    lp_extract_result();
    int box = g_job.box_ref;
    g_job.box_ref = LUA_NOREF;
    if (box != LUA_NOREF) luaL_unref(L, LUA_REGISTRYINDEX, box);
    g_job.done = true;
    if (g_job.abandoned) lp_job_clear();
}

lua_plugin_result_kind lua_plugin_call_poll(lua_plugin_result *out) {
    if (out) memset(out, 0, sizeof *out);
    if (!g_job.active) return LP_RESULT_IDLE;
    if (!g_job.done) return LP_RESULT_PENDING;
    lua_plugin_result_kind kind = g_job.result.kind;
    if (out) {
        *out = g_job.result;
        memset(&g_job.result, 0, sizeof g_job.result);
    }
    lp_job_clear();
    return out ? kind : LP_RESULT_IDLE;
}

void lua_plugin_call_abandon(void) {
    if (!g_job.active) return;
    if (g_job.done) {
        lp_job_clear();
        return;
    }
    g_job.abandoned = true;
}

void lua_plugin_result_free(lua_plugin_result *r) {
    if (!r) return;
    free(r->text);
    free(r->ranges);
    memset(r, 0, sizeof *r);
}

bool lua_plugin_job_running(void) {
    return g_job.active;
}

void lua_plugin_runtime_shutdown(void) {
    lp_job_clear();
    if (g_vm) {
        lua_ext_close(g_vm);
        g_vm = NULL;
    }
    g_spawn_ref = LUA_NOREF;
    g_module_count = 0;
}
