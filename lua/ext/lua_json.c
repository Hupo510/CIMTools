/** @file lua_json.c
 *  @brief 脚本里的 `json` 模块：jansson 的 Lua 包装（编码 / 解码 / 校验）。
 *
 *  脚本侧看到的是 `json.encode(v)` / `json.decode(s)` 这一对，接口说明见
 *  lua/api/json.lua。这里只做"Lua 值 ↔ jansson 树"的搬运和取舍，解析、转义、
 *  浮点数最短表示这些脏活全部交给 jansson——它已经在工程里（appconfig 用它读写
 *  两份配置文件），再包一层解析器只会多一份要维护的方言。
 *
 *  ---------------------------------------------------------------------------
 *  两种值模型对不上的地方，以及这里的取舍
 *  ---------------------------------------------------------------------------
 *  JSON 的类型比 Lua 少，但有一条比 Lua 多：**整数与实数分开**。jansson 有
 *  json_integer（int64）和 json_real（double）两种，Lua 5.3+ 也分 integer /
 *  float，所以这一层能一一对上：`1` 进 `1` 出，`1.0` 也还是 `1.0`。
 *
 *  其余几处必须**自己定规矩**，不定的话就是静默出错：
 *
 *    1. **空表的歧义**。`{}` 既可能是空对象也可能是空数组，Lua 表本身没这个
 *       信息。默认按**对象**编码（跟 cjson 一致，因为 `{name=1}` 才是常见写法）；
 *       真要空数组用 `json.array({})` 标记一下。
 *    2. **null 不是 nil**。nil 在 Lua 表里等于"这个键不存在"，拿它当 null 会让
 *       `{"a": null}` 解码后再编码变成 `{}`。所以 JSON 的 null 解码成一只
 *       **lightuserdata 哨兵** `json.null`，编码时再认出来。cjson 用同一套办法。
 *    3. **NaN / Inf 直接报错**。jansson 的 json_real 不拦，dump 出来是 `nan` /
 *       `inf`——那不是合法 JSON，对面按标准解析必炸。这里在编码前就拒绝，比让
 *       串口对端收到一段坏数据好定位。
 *    4. **字符串必须是合法 UTF-8**。jansson 只在**解析**时校验 UTF-8，编码时
 *       原样拷贝；把二进制（比如 hex 收的帧）塞进去，dump 出来是坏 JSON。所以
 *       这里编码前先扫一遍，报出第一个坏字节的位置，并提示改用 `b:base64()`。
 *       字符串里的 `\0` 是允许的（dump 成 `\u0000`），解码时要带 `allow_nul`。
 *    5. **自引用的表**。表里放自己会一直递归下去，靠深度上限截住（默认 100 层，
 *       `depth` 选项可调），错误里会说"可能是表自己引用自己"。
 *    6. **键必须是字符串或数字**。数字键按 `tostring` 转成字符串——Lua 里
 *       `{[1]=x}` 和 `{x}` 是同一张表，报错反而更难解释；但数字键和字符串键
 *       撞成同一个 JSON 键（`1` 与 `"1"` 同时存在）时报错，不静默丢一个。
 *
 *  ---------------------------------------------------------------------------
 *  为什么先建一棵 jansson 树，而不是边遍历边吐字符串
 *  ---------------------------------------------------------------------------
 *  边遍历边拼要自己处理逗号、缩进、转义、浮点格式，等于把 jansson 的 dump.c
 *  再写一遍。建树这一步的表遍历反正躲不掉（要判断是数组还是对象，本来就得把
 *  键全扫一遍），多出来的只是一次 json_t 的 malloc —— 脚本里的 JSON 都是几十
 *  字节到几 KB，这点分配换成"转义和浮点格式永远正确"很划算。
 *
 *  dump 用的是 json_dump_callback 直接往 luaL_Buffer 里写：jansson 内部本来就
 *  有一层自己的缓冲，回调省掉"先 dump 成一块 malloc 内存、再拷进 Lua 字符串"
 *  的最后一次全量拷贝。缓冲区在 json_decref 之后才 pushresult —— 万一 pushresult
 *  时内存不足抛错，jansson 那棵树已经放掉了，不会漏。
 */
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "jansson.h"

#include "lua_ext_internal.h"

#define JSON_SET_ARRAY   "json.arrays"    /* 被 json.array() 标记过的表（弱键集） */
#define JSON_SET_OBJECT  "json.objects"   /* 被 json.object() 标记过的表 */
#define JSON_DEPTH_DEF   100              /* 默认嵌套上限 */
#define JSON_ERR_CAP     256
#define JSON_PATH_CAP    192

/* JSON 的 null 在 Lua 侧的样子：一只 lightuserdata。不能是 nil（表里存不住），
 * 也不能是普通表（会被当成对象编码成 {}）。 */
static const char json_null_tag = 0;
#define JSON_NULL_PTR ((void *)(uintptr_t)&json_null_tag)

/* ===========================================================================
 *  一、选项
 * =========================================================================== */

typedef struct jopts {
    int indent;          /* > 0 = 缩进这么多格；0 = 单行紧凑 */
    int sort;            /* 键排序 */
    int ascii;           /* 非 ASCII 转成 \uXXXX */
    int escape_slash;    /* "/" 也转义成 \/ */
    int precision;       /* 实数有效位数（1..31，0 = 库默认） */
    int any;             /* 解码：允许顶层是标量（不止 {} / []） */
    int eof;             /* 解码：整段必须恰好是一个值（默认开） */
    int dup;             /* 解码：允许重复键（默认允许，后值胜） */
    int nul;             /* 解码：允许字符串里有 \u0000 */
    int depth;           /* 嵌套上限 */
} jopts;

static void jopts_read(lua_State *L, int idx, jopts *o) {
    memset(o, 0, sizeof *o);
    o->eof = 1;
    o->dup = 1;
    o->depth = JSON_DEPTH_DEF;

    /* json.encode(v, 2) 这种简写：第二个参数直接给缩进格数 */
    if (lua_type(L, idx) == LUA_TNUMBER) {
        lua_Integer n = lua_tointeger(L, idx);
        o->indent = n < 0 ? 0 : n > 31 ? 31 : (int)n;
        return;
    }
    if (!lua_istable(L, idx)) return;

    struct { const char *name; int *dst; } bools[] = {
        {"sort", &o->sort}, {"ascii", &o->ascii}, {"escape_slash", &o->escape_slash},
        {"any", &o->any}, {"eof", &o->eof}, {"duplicates", &o->dup}, {"allow_nul", &o->nul},
    };
    for (size_t i = 0; i < sizeof bools / sizeof bools[0]; i++) {
        lua_getfield(L, idx, bools[i].name);
        if (!lua_isnil(L, -1)) *bools[i].dst = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }

    lua_getfield(L, idx, "indent");
    if (lua_isnumber(L, -1)) {
        lua_Integer n = lua_tointeger(L, -1);
        o->indent = n < 0 ? 0 : n > 31 ? 31 : (int)n;
    } else if (lua_toboolean(L, -1)) {
        o->indent = 2;                       /* indent = true 当 2 格 */
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "precision");
    if (lua_isnumber(L, -1)) {
        lua_Integer n = lua_tointeger(L, -1);
        o->precision = n < 1 ? 0 : n > 31 ? 31 : (int)n;
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "depth");
    if (lua_isnumber(L, -1)) {
        lua_Integer n = lua_tointeger(L, -1);
        if (n >= 1 && n <= 10000) o->depth = (int)n;
    }
    lua_pop(L, 1);
}

/* ===========================================================================
 *  二、UTF-8 校验
 * =========================================================================== */

/* 严格校验（拒绝超长编码、代理区、> U+10FFFF），合法返回 SIZE_MAX，否则返回
 * 第一个坏字节的下标。jansson 编码时不校验，这一步只能自己做。 */
static size_t utf8_bad(const unsigned char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = s[i];
        if (c < 0x80) { i++; continue; }
        size_t need;
        unsigned char lo = 0x80, hi = 0xBF;
        if (c >= 0xC2 && c <= 0xDF) need = 1;
        else if (c == 0xE0) { need = 2; lo = 0xA0; }
        else if (c >= 0xE1 && c <= 0xEC) need = 2;
        else if (c == 0xED) { need = 2; hi = 0x9F; }
        else if (c >= 0xEE && c <= 0xEF) need = 2;
        else if (c == 0xF0) { need = 3; lo = 0x90; }
        else if (c >= 0xF1 && c <= 0xF3) need = 3;
        else if (c == 0xF4) { need = 3; hi = 0x8F; }
        else return i;                              /* 0x80..0xC1、0xF5..0xFF */

        if (i + need >= n) return i;                /* 被截断 */
        if (s[i + 1] < lo || s[i + 1] > hi) return i;
        for (size_t k = 2; k <= need; k++)
            if (s[i + k] < 0x80 || s[i + k] > 0xBF) return i;
        i += need + 1;
    }
    return SIZE_MAX;
}

/* ===========================================================================
 *  三、编码：Lua 值 → jansson 树
 * =========================================================================== */

typedef struct jenc {
    lua_State *L;
    int max_depth;
    char err[JSON_ERR_CAP];
    char path[JSON_PATH_CAP];
    size_t pathlen;
} jenc;

static json_t *jenc_fail(jenc *e, const char *fmt, ...) {
    size_t at = 0;
    if (e->pathlen > 1 && e->pathlen < sizeof e->path)
        at = (size_t)snprintf(e->err, sizeof e->err, "%s：", e->path);
    if (at >= sizeof e->err) at = 0;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->err + at, sizeof e->err - at, fmt, ap);
    va_end(ap);
    return NULL;
}

static void path_push_index(jenc *e, lua_Integer i) {
    size_t keep = e->pathlen;
    int n = snprintf(e->path + keep, sizeof e->path - keep, "[%lld]", (long long)i);
    if (n > 0 && keep + (size_t)n < sizeof e->path) e->pathlen = keep + (size_t)n;
    else e->path[keep] = 0;
}

static void path_push_key(jenc *e, const char *k, size_t klen) {
    size_t keep = e->pathlen;
    int ident = klen > 0 && klen <= 24;
    for (size_t i = 0; ident && i < klen; i++) {
        unsigned char c = (unsigned char)k[i];
        if (i == 0 ? !(c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
                   : !(c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                       (c >= '0' && c <= '9')))
            ident = 0;
    }
    int n;
    if (ident)
        n = snprintf(e->path + keep, sizeof e->path - keep, ".%.*s", (int)klen, k);
    else
        n = snprintf(e->path + keep, sizeof e->path - keep, "[\"%.32s\"]", k);
    if (n > 0 && keep + (size_t)n < sizeof e->path) e->pathlen = keep + (size_t)n;
    else e->path[keep] = 0;
}

static void path_pop(jenc *e, size_t keep) {
    e->pathlen = keep;
    e->path[keep] = 0;
}

/* 查这张表有没有被 json.array() / json.object() 标记过。标记存在 registry 的
 * 弱键集里，而不是给表换元表——用户的表可能已经有自己的元表（比如带 __index
 * 的默认值表），我们不能抢。 */
static int json_marked(lua_State *L, int idx, const char *setname) {
    lua_getfield(L, LUA_REGISTRYINDEX, setname);
    lua_pushvalue(L, idx);
    lua_rawget(L, -2);
    int marked = lua_toboolean(L, -1);
    lua_pop(L, 2);
    return marked;
}

static json_t *jenc_value(jenc *e, int idx, int depth);

/* 建数组。n 是最大下标，中间的洞补 null（和 Lua 里"跳到下一个非 nil 值"的
 * 直觉一致，也保证解回来以后下标还对得上）。 */
static json_t *jenc_array(jenc *e, int idx, lua_Integer n, int depth) {
    lua_State *L = e->L;
    json_t *arr = json_array();
    if (!arr) return jenc_fail(e, "内存不足");
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        size_t keep = e->pathlen;
        path_push_index(e, i);
        json_t *v = jenc_value(e, lua_gettop(L), depth + 1);
        path_pop(e, keep);
        lua_pop(L, 1);
        if (!v) { json_decref(arr); return NULL; }
        if (json_array_append_new(arr, v)) {      /* 失败时 jansson 已经把 v 放掉 */
            json_decref(arr);
            return jenc_fail(e, "内存不足");
        }
    }
    return arr;
}

static json_t *jenc_object(jenc *e, int idx, int depth) {
    lua_State *L = e->L;
    int t = lua_absindex(L, idx);
    json_t *obj = json_object();
    if (!obj) return jenc_fail(e, "内存不足");

    lua_pushnil(L);
    while (lua_next(L, t)) {
        int vidx = lua_gettop(L);
        /* 键的副本：lua_tolstring 会**就地**把数字键改成字符串，直接作用在键上
         * 会把 lua_next 的游标搞乱（手册里专门提醒过）。 */
        lua_pushvalue(L, vidx - 1);
        size_t klen = 0;
        const char *key = lua_tolstring(L, -1, &klen);
        if (!key) {
            lua_pop(L, 3);
            json_decref(obj);
            return jenc_fail(e, "键的类型是 %s，只能是字符串或数字", luaL_typename(L, vidx - 1));
        }
        /* 数字键 1 和字符串键 "1" 会撞成同一个 JSON 键：报错，别静默丢一个 */
        if (json_object_get(obj, key) != NULL) {
            lua_pop(L, 3);
            json_decref(obj);
            return jenc_fail(e, "键 \"%.32s\" 重复（数字键和同名的字符串键）", key);
        }

        size_t keep = e->pathlen;
        path_push_key(e, key, klen);
        json_t *v = jenc_value(e, vidx, depth + 1);
        path_pop(e, keep);
        lua_pop(L, 1);                            /* 键副本 */
        if (!v) {
            lua_pop(L, 1);                        /* 值 */
            json_decref(obj);
            return NULL;
        }
        if (json_object_set_new(obj, key, v)) {
            lua_pop(L, 1);
            json_decref(obj);
            return jenc_fail(e, "内存不足");
        }
        lua_pop(L, 1);                            /* 值；顶上剩键，交给 lua_next */
    }
    return obj;
}

static json_t *jenc_table(jenc *e, int idx, int depth) {
    lua_State *L = e->L;
    int t = lua_absindex(L, idx);

    int marked_array = json_marked(L, t, JSON_SET_ARRAY);
    int marked_object = json_marked(L, t, JSON_SET_OBJECT);

    /* 扫一遍：数组判据 = 键全是从 1 开始连续的整数。这一步本来也躲不掉
     * （对象要走 lua_next，数组要按下标取），顺手把 maxk 和个数都拿到。 */
    lua_Integer maxk = 0;
    size_t count = 0;
    int ints_only = 1;
    lua_pushnil(L);
    while (lua_next(L, t)) {
        if (!lua_isinteger(L, -2)) ints_only = 0;
        else {
            lua_Integer k = lua_tointeger(L, -2);
            if (k < 1) ints_only = 0;
            else if (k > maxk) maxk = k;
        }
        count++;
        lua_pop(L, 1);
    }

    if (marked_array) {
        if (count != (size_t)maxk || maxk > INT_MAX) {
            if (count != (size_t)maxk)
                return jenc_fail(e, "被 json.array() 标记的表里有非连续整数键（共 %zu 个键）", count);
            return jenc_fail(e, "数组太长（%lld 个元素）", (long long)maxk);
        }
        return jenc_array(e, t, maxk, depth);
    }
    if (marked_object) return jenc_object(e, t, depth);

    int is_array = count > 0 && ints_only && (size_t)maxk == count && maxk <= INT_MAX;
    if (is_array) return jenc_array(e, t, maxk, depth);
    return jenc_object(e, t, depth);
}

static json_t *jenc_value(jenc *e, int idx, int depth) {
    lua_State *L = e->L;
    /* 每层要压"键的副本 + 值"，递归几十层就超过 Lua 给 C 函数预留的那几个空位。
     * 不 checkstack 的话多出来的部分会直接写到栈外面（Release 下没有断言），
     * 症状是"编码看着成功了，进程退出时崩"——务必保留这一行。 */
    luaL_checkstack(L, 4, "json.encode：嵌套太深（表里可能有自己引用自己）");
    if (depth > e->max_depth)
        return jenc_fail(e, "嵌套超过 %d 层（表里可能有自己引用自己）", e->max_depth);

    switch (lua_type(L, idx)) {
    case LUA_TNIL:
        return json_null();
    case LUA_TBOOLEAN:
        return lua_toboolean(L, idx) ? json_true() : json_false();
    case LUA_TNUMBER:
        if (lua_isinteger(L, idx)) return json_integer((json_int_t)lua_tointeger(L, idx));
        {
            double d = (double)lua_tonumber(L, idx);
            if (!isfinite(d))
                return jenc_fail(e, "%g 不能放进 JSON（NaN / Inf 没有对应的 JSON 写法）", d);
            return json_real(d);
        }
    case LUA_TSTRING: {
        size_t n = 0;
        const char *s = lua_tolstring(L, idx, &n);
        size_t bad = utf8_bad((const unsigned char *)s, n);
        if (bad != SIZE_MAX)
            return jenc_fail(e, "字符串第 %d 个字节不是合法 UTF-8（二进制先 b:base64() 再放进来）",
                             (int)bad + 1);
        json_t *j = json_stringn(s, n);            /* 可以含 \0，dump 成 \u0000 */
        if (!j) return jenc_fail(e, "内存不足");
        return j;
    }
    case LUA_TTABLE:
        return jenc_table(e, idx, depth);
    case LUA_TLIGHTUSERDATA:
        if (lua_touserdata(L, idx) == JSON_NULL_PTR) return json_null();
        break;
    case LUA_TUSERDATA:
        if (luaL_testudata(L, idx, "bytes") != NULL)
            return jenc_fail(e, "bytes 对象不能直接放进 JSON（先 b:str() 或 b:base64()）");
        break;
    default:
        break;
    }
    return jenc_fail(e, "类型 %s 不能放进 JSON", luaL_typename(L, idx));
}

/* ===========================================================================
 *  四、解码：jansson 树 → Lua 值
 * =========================================================================== */

/* 递归把树摊到 Lua 上。出错就直接抛——C 栈帧会被丢掉，栈不齐没关系，但 jansson
 * 那棵树要手动放掉，所以把 root 一路传下来。 */
static void jdec_value(lua_State *L, const json_t *v, int depth, int max_depth, const json_t *root) {
    if (depth > max_depth) {
        json_decref((json_t *)root);
        luaL_error(L, "json.decode：嵌套超过 %d 层", max_depth);
    }
    if (lua_checkstack(L, 4) == 0) {
        json_decref((json_t *)root);
        luaL_error(L, "json.decode：Lua 栈不够用（结构太宽）");
    }

    if (json_is_object(v)) {
        lua_createtable(L, 0, (int)json_object_size(v));
        const char *key;
        json_t *val;
        json_object_foreach((json_t *)v, key, val) {
            lua_pushstring(L, key);
            jdec_value(L, val, depth + 1, max_depth, root);
            lua_rawset(L, -3);
        }
        return;
    }
    if (json_is_array(v)) {
        size_t n = json_array_size(v);
        lua_createtable(L, n > (size_t)INT_MAX ? INT_MAX : (int)n, 0);
        /* 空数组必须打个标记：Lua 里它和空对象是同一张表，不标记的话
         * decode("[]") 再 encode 会变成 {}。非空的不用说——整数键 1..n 本身就
         * 够编码器认出来，见 jenc_table。 */
        if (n == 0) {
            lua_getfield(L, LUA_REGISTRYINDEX, JSON_SET_ARRAY);
            lua_pushvalue(L, -2);
            lua_pushboolean(L, 1);
            lua_rawset(L, -3);
            lua_pop(L, 1);
        }
        for (size_t i = 0; i < n; i++) {
            jdec_value(L, json_array_get(v, i), depth + 1, max_depth, root);
            lua_rawseti(L, -2, (lua_Integer)i + 1);
        }
        return;
    }
    if (json_is_string(v)) {
        lua_pushlstring(L, json_string_value(v), json_string_length(v));
        return;
    }
    if (json_is_integer(v)) {
        lua_pushinteger(L, (lua_Integer)json_integer_value(v));
        return;
    }
    if (json_is_real(v)) {
        lua_pushnumber(L, (lua_Number)json_real_value(v));
        return;
    }
    if (json_is_true(v)) { lua_pushboolean(L, 1); return; }
    if (json_is_false(v)) { lua_pushboolean(L, 0); return; }
    lua_pushlightuserdata(L, JSON_NULL_PTR);        /* json_null */
}

/* ===========================================================================
 *  五、模块函数
 * =========================================================================== */

/* json_dump_callback 的回调：直接写进 luaL_Buffer，省掉"先 malloc 一块、再拷进
 * 字符串"的最后一次全量拷贝。 */
static int dump_into_lua_buffer(const char *buf, size_t size, void *data) {
    luaL_addlstring((luaL_Buffer *)data, buf, size);
    return 0;
}

/* json.encode(v [, opts]) */
static int l_json_encode(lua_State *L) {
    jopts o;
    jopts_read(L, 2, &o);

    jenc e;
    memset(&e, 0, sizeof e);
    e.L = L;
    e.max_depth = o.depth;
    e.path[0] = '$';
    e.path[1] = 0;
    e.pathlen = 1;

    json_t *root = jenc_value(&e, 1, 0);
    if (!root) return luaL_error(L, "json.encode：%s", e.err);

    size_t flags = JSON_ENCODE_ANY;
    if (o.indent > 0) flags |= JSON_INDENT(o.indent);
    else flags |= JSON_COMPACT;
    if (o.sort) flags |= JSON_SORT_KEYS;
    if (o.ascii) flags |= JSON_ENSURE_ASCII;
    if (o.escape_slash) flags |= JSON_ESCAPE_SLASH;
    if (o.precision > 0) flags |= JSON_REAL_PRECISION(o.precision);

    luaL_Buffer b;
    luaL_buffinit(L, &b);
    int rc = json_dump_callback(root, dump_into_lua_buffer, &b, flags);
    json_decref(root);                 /* 先放树再 pushresult：后者失败也不会漏 */
    if (rc) {
        luaL_pushresult(&b);
        lua_pop(L, 1);
        return luaL_error(L, "json.encode：序列化失败（错误码 %d）", rc);
    }
    luaL_pushresult(&b);
    return 1;
}

/* json.decode(s [, opts]) */
static int l_json_decode(lua_State *L) {
    size_t n = 0;
    const char *s = luaL_checklstring(L, 1, &n);
    jopts o;
    jopts_read(L, 2, &o);

    size_t flags = 0;
    if (o.any) flags |= JSON_DECODE_ANY;
    if (!o.eof) flags |= JSON_DISABLE_EOF_CHECK;
    if (!o.dup) flags |= JSON_REJECT_DUPLICATES;
    if (o.nul) flags |= JSON_ALLOW_NUL;

    json_error_t err;
    memset(&err, 0, sizeof err);
    json_t *root = json_loadb(s, n, flags, &err);
    if (!root)
        /* 注意：luaL_error 的格式只认 %d %s %c %I %f %p %U，%zu 会被当成 %z + 一个
         * 普通字符，后面的实参全对不上（表现为崩在 strlen 里）。 */
        return luaL_error(L, "json.decode：第 %d 行第 %d 列（第 %d 字节）：%s",
                          err.line, err.column, (int)err.position, err.text);

    jdec_value(L, root, 0, o.depth, root);
    json_decref(root);
    return 1;
}

/* json.valid(s [, opts]) —— 只判能不能解析，不解出来。 */
static int l_json_valid(lua_State *L) {
    size_t n = 0;
    const char *s = luaL_checklstring(L, 1, &n);
    jopts o;
    jopts_read(L, 2, &o);

    size_t flags = 0;
    if (o.any) flags |= JSON_DECODE_ANY;
    if (!o.eof) flags |= JSON_DISABLE_EOF_CHECK;
    if (!o.dup) flags |= JSON_REJECT_DUPLICATES;
    if (o.nul) flags |= JSON_ALLOW_NUL;

    json_error_t err;
    memset(&err, 0, sizeof err);
    json_t *root = json_loadb(s, n, flags, &err);
    if (!root) {
        lua_pushboolean(L, 0);
        lua_pushfstring(L, "第 %d 行第 %d 列：%s", err.line, err.column, err.text);
        return 2;
    }
    json_decref(root);
    lua_pushboolean(L, 1);
    return 1;
}

/* json.isnull(v) */
static int l_json_isnull(lua_State *L) {
    lua_pushboolean(L, lua_islightuserdata(L, 1) && lua_touserdata(L, 1) == JSON_NULL_PTR);
    return 1;
}

/* json.array([t]) / json.object([t]) —— 打个标记，返回同一张表。
 * 标记放 registry 的弱键集，不动表的元表：用户那张表可能已经有 __index，我们
 * 不该抢；弱键又保证表被回收时标记跟着消失，不会越积越多。 */
static int json_mark(lua_State *L, const char *setname) {
    if (lua_isnoneornil(L, 1)) lua_newtable(L);
    else luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, LUA_REGISTRYINDEX, setname);
    lua_pushvalue(L, 1);
    lua_pushboolean(L, 1);
    lua_rawset(L, -3);
    lua_pop(L, 1);
    lua_settop(L, 1);
    return 1;
}

static int l_json_array(lua_State *L) { return json_mark(L, JSON_SET_ARRAY); }
static int l_json_object(lua_State *L) { return json_mark(L, JSON_SET_OBJECT); }

static const luaL_Reg json_module[] = {
    {"encode", l_json_encode},
    {"decode", l_json_decode},
    {"valid",  l_json_valid},
    {"isnull", l_json_isnull},
    {"array",  l_json_array},
    {"object", l_json_object},
    {NULL, NULL}
};

/* 建一只弱键表，用来放"被标记成数组/对象"的表。 */
static void json_weak_set(lua_State *L, const char *name) {
    lua_newtable(L);
    lua_newtable(L);
    lua_pushliteral(L, "k");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
    lua_setfield(L, LUA_REGISTRYINDEX, name);
}

void lex_json_register(lua_ext_vm *vm) {
    lua_State *L = vm->L;

    json_weak_set(L, JSON_SET_ARRAY);
    json_weak_set(L, JSON_SET_OBJECT);

    luaL_newlib(L, json_module);
    lua_pushlightuserdata(L, JSON_NULL_PTR);
    lua_setfield(L, -2, "null");
    lua_setglobal(L, "json");
}
