/** @file lua_regex.c
 *  @brief 脚本里的 `regex` 模块：pcre2 的 Lua 包装（编译一次、反复匹配）。
 *
 *  接口说明见 lua/api/regex.lua。设计上尽量贴着 `string.find` / `match` / `gmatch` /
 *  `gsub` 的习惯，只是把"Lua 模式"换成 PCRE2（支持 `\d`、`(?<name>…)`、环视、
 *  非贪婪、`\p{Han}` 这些）——脚本里要处理的往往是设备日志和协议文本，Lua 模式
 *  那点语法不够用。
 *
 *  ---------------------------------------------------------------------------
 *  为什么先编译成对象
 *  ---------------------------------------------------------------------------
 *  日志/协议处理是"同一条模式在一堆字符串上反复用"。pcre2_compile 比一次匹配贵
 *  一个数量级（要解析、编译成字节码），所以：
 *
 *    * `regex.new(pat)` 编译一次，返回一只 userdata；`re:find(s)` 反复用。
 *    * 一次性用法的 `regex.find(s, pat)` 也走同一条路径，只是编译出来的对象挂在
 *      栈上、用完让 GC 收——**不 malloc**。这样即使中途出错抛异常，也不会有
 *      "编译好的 code 没人 free"的泄漏。
 *    * match_data 在编译时按分组数建好，挂在对象上复用；每次 find 不再 malloc。
 *      代价是**同一只对象不能在回调里嵌套使用自己**——`re:gsub(s, function() …)`
 *      的回调里再调 `re:find` 会把 ovector 覆盖掉。所以 gsub 在调回调**之前**就把
 *      捕获组压成了 Lua 字符串，回调里怎么折腾都不影响外层。
 *
 *  ---------------------------------------------------------------------------
 *  几个必须自己兜住的坑
 *  ---------------------------------------------------------------------------
 *  1. **这是界面线程**。正则的回溯是指数级的，一条写坏的模式（`(a+)+$`）能把窗口
 *     卡死几十秒。所以每次匹配都带 match_limit / depth_limit / heap_limit
 *     （默认 10⁶ 步 / 500 层 / 4 MiB），超了报"模式可能有灾难性回溯"，而不是
 *     让界面假死。用户可以用 `match_limit` 选项放宽。
 *  2. **主题是二进制**。串口收到的字节不一定是 UTF-8；开了 UTF 的模式遇到坏字节
 *     会直接报错。所以编译时带 `PCRE2_MATCH_INVALID_UTF`（10.43+）：坏字节被当成
 *     "不可跨越的边界"，匹配在它两侧各自进行，不报错也不乱切多字节字符。真要按
 *     字节匹配就传 `utf = false`。
 *  3. **NEVER_BACKSLASH_C**。`\C` 能匹配"半个字符"，在 UTF 模式下会让偏移落在
 *     多字节字符中间，后续切片全错。直接禁掉。
 *  4. **零长度匹配**。`gsub` / `gmatch` / `split` 遇到空匹配必须自己往前走一个
 *     **字符**（不是字节，否则 UTF-8 会被切开），否则死循环。
 *  5. **递归层级**。模式里嵌套括号过深会把 C 栈打穿（pcre2 的编译是递归下降），
 *     所以 parens_nest_limit 设成 64；模式长度也限了上限（8192）。
 *
 *  ---------------------------------------------------------------------------
 *  返回值的约定（和 Lua 标准库对齐）
 *  ---------------------------------------------------------------------------
 *    * `find` 返回 `起, 止, 捕获…`（**字节**偏移，1 起、含两端），没匹配返回 nil。
 *    * `match` 返回 `捕获…`；没有捕获组时返回整个匹配。没匹配返回 nil。
 *    * 没参与匹配的捕获组返回 **nil**（不是空串）——`(a)|(b)` 里没走到的那个分支
 *      就应该是 nil，这一点和 `string.match` 一致。
 *    * `gsub` 返回 `新串, 替换次数`；替换值可以是字符串（`$1` / `${name}` /
 *      `$0` / `$$`）、函数（返回字符串，或 nil/false 表示保留原文）或表（按第一个
 *      捕获查，查不到保留原文）。
 */
#include <string.h>

#define PCRE2_CODE_UNIT_WIDTH 8
#include "pcre2.h"

#include "lua_ext_internal.h"

#define REGEX_MT        "regex"           /* userdata 的元表名 */
#define REGEX_METHODS   "regex.methods"   /* 方法表（registry 里） */

#define RE_PAT_CAP      8192u             /* 模式最长字节数 */
#define RE_NEST_LIMIT   64u               /* 括号最大嵌套层数 */
#define RE_MATCH_LIMIT  1000000u          /* 一次匹配最多走多少步 */
#define RE_DEPTH_LIMIT  500u              /* 回溯深度上限 */
#define RE_HEAP_LIMIT   4096u             /* 回溯栈/堆上限（KiB） */

enum { RE_MODE_FIND = 0, RE_MODE_MATCH = 1 };

typedef struct lua_regex {
    pcre2_code *code;
    pcre2_match_context *mc;
    pcre2_match_data *md;
    uint32_t ngroups;          /* 捕获组个数（不含整个匹配） */
    uint32_t nnames;           /* 命名组个数 */
    uint32_t cflags;           /* 编译时的选项，__tostring 用 */
    size_t patlen;
    char *pattern;             /* 指向本 userdata 的尾巴，随对象一起回收 */
} lua_regex;

typedef struct re_opts {
    uint32_t cflags;
    uint32_t match_limit;
    uint32_t depth_limit;
    uint32_t heap_limit;
} re_opts;

/* ===========================================================================
 *  一、编译
 * =========================================================================== */

/* PCRE2_LITERAL 只肯跟极少数选项共存（UCP / NEVER_BACKSLASH_C / EXTENDED 都会报
 * "invalid option bits"）。字面量匹配下这些也确实没有意义，统一削掉——不论选项是
 * 用简写串还是表给的，都要削。 */
static void re_fix_literal(re_opts *o) {
    if (o->cflags & PCRE2_LITERAL)
        o->cflags &= PCRE2_LITERAL | PCRE2_CASELESS | PCRE2_ANCHORED |
                     PCRE2_ENDANCHORED | PCRE2_UTF | PCRE2_MATCH_INVALID_UTF;
}

static void re_read_opts(lua_State *L, int idx, re_opts *o) {
    o->cflags = PCRE2_UTF | PCRE2_UCP | PCRE2_NEVER_BACKSLASH_C | PCRE2_MATCH_INVALID_UTF;
    o->match_limit = RE_MATCH_LIMIT;
    o->depth_limit = RE_DEPTH_LIMIT;
    o->heap_limit = RE_HEAP_LIMIT;

    /* 简写：regex.new(pat, "imsx") —— 一个字母一个开关，跟命令行工具的写法一致。
     * b 是"按字节"，关掉 UTF/UCP。 */
    if (lua_type(L, idx) == LUA_TSTRING) {
        size_t n = 0;
        const char *f = lua_tolstring(L, idx, &n);
        for (size_t i = 0; i < n; i++) {
            switch (f[i]) {
            case 'i': o->cflags |= PCRE2_CASELESS; break;
            case 'm': o->cflags |= PCRE2_MULTILINE; break;
            case 's': o->cflags |= PCRE2_DOTALL; break;
            case 'x': o->cflags |= PCRE2_EXTENDED; break;
            case 'U': o->cflags |= PCRE2_UNGREEDY; break;
            case 'A': o->cflags |= PCRE2_ANCHORED; break;
            case 'L': o->cflags |= PCRE2_LITERAL; break;
            case 'b':
                o->cflags &= ~(PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF);
                break;
            default:
                luaL_error(L, "regex：看不懂的选项字母 '%c'（可用 imsxUALb）", f[i]);
            }
        }
    }
    if (!lua_istable(L, idx)) { re_fix_literal(o); return; }

    struct { const char *name; uint32_t flag; } flags[] = {
        {"caseless", PCRE2_CASELESS}, {"multiline", PCRE2_MULTILINE},
        {"dotall", PCRE2_DOTALL},     {"extended", PCRE2_EXTENDED},
        {"ungreedy", PCRE2_UNGREEDY}, {"anchored", PCRE2_ANCHORED},
        {"literal", PCRE2_LITERAL},   {"dupnames", PCRE2_DUPNAMES},
        {"dollar_endonly", PCRE2_DOLLAR_ENDONLY},
        {"no_auto_capture", PCRE2_NO_AUTO_CAPTURE},
    };
    for (size_t i = 0; i < sizeof flags / sizeof flags[0]; i++) {
        lua_getfield(L, idx, flags[i].name);
        if (lua_toboolean(L, -1)) o->cflags |= flags[i].flag;
        lua_pop(L, 1);
    }

    /* utf = false 按字节匹配（二进制协议、GBK 日志这类不是 UTF-8 的输入） */
    lua_getfield(L, idx, "utf");
    if (!lua_isnil(L, -1) && !lua_toboolean(L, -1))
        o->cflags &= ~(PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF);
    lua_pop(L, 1);

    struct { const char *name; uint32_t *dst; uint32_t lo, hi; } nums[] = {
        {"match_limit", &o->match_limit, 1000u, 100000000u},
        {"depth_limit", &o->depth_limit, 10u, 100000u},
        {"heap_limit",  &o->heap_limit,  64u, 1048576u},
    };
    for (size_t i = 0; i < sizeof nums / sizeof nums[0]; i++) {
        lua_getfield(L, idx, nums[i].name);
        if (lua_isnumber(L, -1)) {
            lua_Integer v = lua_tointeger(L, -1);
            if (v >= (lua_Integer)nums[i].lo && v <= (lua_Integer)nums[i].hi)
                *nums[i].dst = (uint32_t)v;
        }
        lua_pop(L, 1);
    }
    re_fix_literal(o);
}

/* 建一只空对象（尾部带 pattern 的副本）。出错时调用方 luaL_error，对象留在栈上
 * 等 GC —— 所以这里的字段必须是能安全 __gc 的半成品。 */
static lua_regex *re_alloc(lua_State *L, const char *pat, size_t plen) {
    lua_regex *re = (lua_regex *)lua_newuserdatauv(L, sizeof(lua_regex) + plen + 1, 0);
    memset(re, 0, sizeof *re);
    re->pattern = (char *)(re + 1);
    memcpy(re->pattern, pat, plen);
    re->pattern[plen] = 0;
    re->patlen = plen;
    luaL_setmetatable(L, REGEX_MT);
    return re;
}

/* 编译并压一只对象到栈上。optsidx 是选项表/简写串的位置（可以是 none/nil）。 */
static lua_regex *re_compile(lua_State *L, const char *pat, size_t plen, int optidx) {
    if (plen > RE_PAT_CAP)
        luaL_error(L, "regex：模式太长（%d 字节，上限 %d）", (int)plen, (int)RE_PAT_CAP);
    if (plen == 0)
        luaL_error(L, "regex：模式不能是空串");

    re_opts o;
    re_read_opts(L, optidx, &o);

    lua_regex *re = re_alloc(L, pat, plen);

    pcre2_compile_context *cc = pcre2_compile_context_create(NULL);
    if (!cc) luaL_error(L, "regex：内存不足");
    pcre2_set_parens_nest_limit(cc, RE_NEST_LIMIT);
    pcre2_set_max_pattern_length(cc, RE_PAT_CAP);

    int errcode = 0;
    PCRE2_SIZE erroff = 0;
    pcre2_code *code = pcre2_compile((PCRE2_SPTR)pat, plen, o.cflags,
                                     &errcode, &erroff, cc);
    pcre2_compile_context_free(cc);

    if (!code) {
        PCRE2_UCHAR msg[192];
        pcre2_get_error_message(errcode, msg, sizeof msg);
        /* erroff 是字节偏移。缺右括号这类错误是在"扫到结尾"时才发现的，偏移会等于
         * 长度甚至越界，这时候说"第 5 个字节"反而让人找不到——报"结尾"。 */
        if (erroff >= plen)
            luaL_error(L, "regex：模式结尾处有错：%s", (const char *)msg);
        luaL_error(L, "regex：模式第 %d 个字节处有错：%s", (int)erroff + 1, (const char *)msg);
    }

    re->code = code;
    re->cflags = o.cflags;
    re->mc = pcre2_match_context_create(NULL);
    re->md = pcre2_match_data_create_from_pattern(code, NULL);
    if (!re->mc || !re->md) luaL_error(L, "regex：内存不足");
    pcre2_set_match_limit(re->mc, o.match_limit);
    pcre2_set_depth_limit(re->mc, o.depth_limit);
    pcre2_set_heap_limit(re->mc, o.heap_limit);

    uint32_t n = 0;
    pcre2_pattern_info(code, PCRE2_INFO_CAPTURECOUNT, &n);
    re->ngroups = n;
    n = 0;
    pcre2_pattern_info(code, PCRE2_INFO_NAMECOUNT, &n);
    re->nnames = n;
    return re;
}

static lua_regex *re_check(lua_State *L, int idx) {
    return (lua_regex *)luaL_checkudata(L, idx, REGEX_MT);
}

static lua_regex *re_test(lua_State *L, int idx) {
    return (lua_regex *)luaL_testudata(L, idx, REGEX_MT);
}

/* ===========================================================================
 *  二、匹配
 * =========================================================================== */

/* 往后挪一个**字符**。UTF-8 的续字节是 10xxxxxx，跳过它们；坏字节/单字节字符
 * 直接 +1，不会越界也不会卡住。 */
/* 空匹配之后往前走一个"字符"。UTF 模式下要跨过整个多字节字符（否则会把 UTF-8
 * 切开）；**按字节模式下就老老实实走 1 个字节**——那里 0x80..0xBF 是正常的数据
 * 字节，不是续字节，跳过它们等于把数据吃掉。 */
static size_t re_next_char(const lua_regex *re, const char *s, size_t len, size_t i) {
    if (i >= len) return len;
    i++;
    if (re->cflags & PCRE2_UTF)
        while (i < len && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
    return i;
}

/* 在 s[pos..len) 上匹配一次。返回 0 = 没匹配上，>0 = 命中（分组数的近似值）。
 * 真正的错误（超限、内存不够）直接抛 Lua 错误。 */
static int re_run(lua_State *L, lua_regex *re, const char *s, size_t len, size_t pos) {
    /* UTF 模式要求起点落在字符边界上：用户给的偏移可能落在多字节字符中间
     * （比如按字节数切了一刀），往前挪到边界比报错友好。按字节模式下**不能**挪：
     * 0xAA 这类字节长得就像续字节，一挪就把整段二进制数据跳过（症状是"第一个
     * 0xAA55 帧头找不到，只找到第二个"）。 */
    if (re->cflags & PCRE2_UTF)
        while (pos < len && ((unsigned char)s[pos] & 0xC0) == 0x80) pos++;

    int rc = pcre2_match(re->code, (PCRE2_SPTR)s, len, pos, 0, re->md, re->mc);
    if (rc == PCRE2_ERROR_NOMATCH) return 0;
    if (rc < 0) {
        if (rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_DEPTHLIMIT ||
            rc == PCRE2_ERROR_HEAPLIMIT)
            luaL_error(L, "regex：匹配超过上限（模式可能有灾难性回溯，"
                          "可用 match_limit / depth_limit 放宽）");
        if (rc == PCRE2_ERROR_NOMEMORY)
            luaL_error(L, "regex：内存不足");
        PCRE2_UCHAR msg[192];
        if (pcre2_get_error_message(rc, msg, sizeof msg) < 0)
            luaL_error(L, "regex：匹配失败（错误码 %d）", rc);
        luaL_error(L, "regex：匹配失败：%s", (const char *)msg);
        return 0;                                  /* 到不了，哄编译器 */
    }
    return rc;
}

/* 把捕获组压栈，返回压了几个。没参与匹配的组压 nil。 */
static int re_push_caps(lua_State *L, lua_regex *re, const char *s, PCRE2_SIZE *ov) {
    int n = 0;
    for (uint32_t i = 1; i <= re->ngroups; i++) {
        PCRE2_SIZE a = ov[2 * (size_t)i];
        if (a == PCRE2_UNSET) lua_pushnil(L);
        else lua_pushlstring(L, s + a, ov[2 * (size_t)i + 1] - a);
        n++;
    }
    return n;
}

static void re_push_whole(lua_State *L, const char *s, PCRE2_SIZE *ov) {
    lua_pushlstring(L, s + ov[0], ov[1] - ov[0]);
}

/* 按 Lua 习惯压结果：find 是 `起, 止, 捕获…`，match 是 `捕获…`（没有捕获组就是
 * 整个匹配）。 */
static int re_push_match(lua_State *L, lua_regex *re, const char *s, PCRE2_SIZE *ov, int mode) {
    luaL_checkstack(L, (int)re->ngroups + 4, "regex：捕获组太多");
    if (mode == RE_MODE_FIND) {
        lua_pushinteger(L, (lua_Integer)ov[0] + 1);
        lua_pushinteger(L, (lua_Integer)ov[1]);
        return 2 + re_push_caps(L, re, s, ov);
    }
    if (re->ngroups == 0) {
        re_push_whole(L, s, ov);
        return 1;
    }
    return re_push_caps(L, re, s, ov);
}

/* 把 1 起的 init 换算成 0 起的字节偏移。越界返回 (size_t)-1 = 别匹配了。 */
static size_t re_start(lua_State *L, int idx, size_t len) {
    if (lua_isnoneornil(L, idx)) return 0;
    lua_Integer init = luaL_checkinteger(L, idx);
    if (init < 0) {
        init = (lua_Integer)len + init + 1;
        if (init < 1) init = 1;
    }
    if (init < 1) init = 1;
    if ((size_t)init > len + 1) return (size_t)-1;
    return (size_t)init - 1;
}

/* 在参数 sidx（字符串）、iidx（init）上跑一次，按 mode 压结果。 */
static int re_do_at(lua_State *L, lua_regex *re, const char *s, size_t len,
                    size_t pos, int mode) {
    if (pos == (size_t)-1) return 0;
    if (!re_run(L, re, s, len, pos)) return 0;
    return re_push_match(L, re, s, pcre2_get_ovector_pointer(re->md), mode);
}

static int re_do(lua_State *L, lua_regex *re, int sidx, int iidx, int mode) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, sidx, &len);
    size_t pos = re_start(L, iidx, len);
    return re_do_at(L, re, s, len, pos, mode);
}

/* ===========================================================================
 *  三、替换（gsub）
 * =========================================================================== */

/* 自己管的堆缓冲。**不能**用 luaL_Buffer：gsub 的回调会调 Lua 函数，Lua 栈一
 * 重新分配，luaL_Buffer 里指向栈的那段内容就悬空了（手册里明说了不能在 lua_call
 * 之间用）。 */
typedef struct sbuf {
    char *p;
    size_t len, cap;
} sbuf;

static void sb_need(lua_State *L, sbuf *b, size_t add) {
    if (add <= b->cap - b->len) return;
    size_t need = b->len + add;
    size_t cap = b->cap ? b->cap : 128;
    while (cap < need) {
        size_t next = cap + (cap >> 1) + 32;
        if (next <= cap) { cap = need; break; }
        cap = next;
    }
    char *q = (char *)realloc(b->p, cap);
    if (!q) {
        free(b->p);
        b->p = NULL;
        b->len = b->cap = 0;
        luaL_error(L, "regex：内存不足（要 %d 字节）", (int)cap);
    }
    b->p = q;
    b->cap = cap;
}

static void sb_add(lua_State *L, sbuf *b, const char *s, size_t n) {
    if (n == 0) return;
    sb_need(L, b, n);
    memcpy(b->p + b->len, s, n);
    b->len += n;
}

static int re_name_index(lua_regex *re, const char *name, size_t n) {
    uint32_t esz = 0;
    PCRE2_SPTR tab = NULL;
    if (pcre2_pattern_info(re->code, PCRE2_INFO_NAMEENTRYSIZE, &esz) != 0) return -1;
    if (pcre2_pattern_info(re->code, PCRE2_INFO_NAMETABLE, &tab) != 0) return -1;
    if (!tab || !esz) return -1;
    for (uint32_t i = 0; i < re->nnames; i++) {
        const unsigned char *e = (const unsigned char *)tab + (size_t)i * esz;
        const char *nm = (const char *)e + 2;
        if (strlen(nm) == n && memcmp(nm, name, n) == 0)
            return (e[0] << 8) | e[1];
    }
    return -1;
}

/* 把第 g 组追加到输出。没参与匹配的组当空串（和 PCRE2_SUBSTITUTE_UNSET_EMPTY
 * 一致）——替换串里写 `$1` 的用户不想因为分支没走到就去处理 nil。 */
static void re_add_group(lua_State *L, sbuf *b, lua_regex *re, const char *s,
                         PCRE2_SIZE *ov, long g) {
    if (g < 0 || (uint32_t)g > re->ngroups)
        luaL_error(L, "regex：替换串里的 $%d 超出分组范围（这个模式有 %d 组）",
                   (int)g, (int)re->ngroups);
    PCRE2_SIZE a = ov[2 * (size_t)g];
    if (a == PCRE2_UNSET) return;
    sb_add(L, b, s + a, ov[2 * (size_t)g + 1] - a);
}

/* 展开替换串：`$0` 整个匹配、`$1`…`$99` 分组、`${name}` 命名组、`$$` 一个字面
 * `$`；其余字符原样。和 pcre2_substitute 的语法比，这里**不解释 `\n`**——这本来
 * 就是 Lua 字符串，想要换行直接写 "\n"，少一层转义更容易看。 */
static void re_expand(lua_State *L, sbuf *b, lua_regex *re, const char *s,
                      PCRE2_SIZE *ov, const char *r, size_t rlen) {
    size_t i = 0;
    while (i < rlen) {
        if (r[i] != '$') {
            sb_add(L, b, r + i, 1);
            i++;
            continue;
        }
        if (i + 1 >= rlen) {                     /* 结尾孤零零一个 $：原样输出 */
            sb_add(L, b, "$", 1);
            break;
        }
        char c = r[i + 1];
        if (c == '$') {
            sb_add(L, b, "$", 1);
            i += 2;
            continue;
        }
        if (c == '{') {
            size_t j = i + 2;
            while (j < rlen && r[j] != '}') j++;
            if (j >= rlen) {                     /* 没有右括号：当成字面 $ */
                sb_add(L, b, "$", 1);
                i++;
                continue;
            }
            const char *nm = r + i + 2;
            size_t nlen = j - i - 2;
            int all_digits = nlen > 0;
            for (size_t k = 0; k < nlen; k++)
                if (nm[k] < '0' || nm[k] > '9') all_digits = 0;
            if (all_digits) {
                long g = 0;
                for (size_t k = 0; k < nlen && g < 100000; k++) g = g * 10 + (nm[k] - '0');
                re_add_group(L, b, re, s, ov, g);
            } else {
                /* luaL_error 不支持 %.*s（会多吞一个实参），先把名字抄进小缓冲 */
                char nb[64];
                size_t nl = nlen < sizeof nb - 1 ? nlen : sizeof nb - 1;
                memcpy(nb, nm, nl);
                nb[nl] = 0;
                if (!re->nnames)
                    luaL_error(L, "regex：替换串里有 ${%s}，但这个模式没有命名分组", nb);
                int g = re_name_index(re, nm, nlen);
                if (g < 0)
                    luaL_error(L, "regex：替换串里的 ${%s} 在模式里找不到对应的命名分组", nb);
                re_add_group(L, b, re, s, ov, g);
            }
            i = j + 1;
            continue;
        }
        if (c >= '0' && c <= '9') {
            long g = 0;
            size_t j = i + 1;
            while (j < rlen && r[j] >= '0' && r[j] <= '9' && g < 1000)
                g = g * 10 + (r[j++] - '0');
            re_add_group(L, b, re, s, ov, g);
            i = j;
            continue;
        }
        sb_add(L, b, "$", 1);                    /* 不认识的 $x：保留原样 */
        i++;
    }
}

/* 替换值取成一段文本；返回 0 表示"保留原文"（函数返回 nil/false、表里查不到）。 */
static int re_repl_value(lua_State *L) {
    int t = lua_type(L, -1);
    if (t == LUA_TNIL || (t == LUA_TBOOLEAN && !lua_toboolean(L, -1))) return 0;
    if (t != LUA_TSTRING && t != LUA_TNUMBER)
        luaL_error(L, "regex：替换值算出来是 %s，只能是字符串、数字或 nil/false",
                   luaL_typename(L, -1));
    return 1;
}

/* re:gsub(s, repl [, n]) */
static int re_gsub(lua_State *L, lua_regex *re, int sidx, int ridx, size_t maxn) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, sidx, &len);
    int rtype = lua_type(L, ridx);
    if (rtype != LUA_TSTRING && rtype != LUA_TNUMBER &&
        rtype != LUA_TFUNCTION && rtype != LUA_TTABLE)
        return luaL_error(L, "regex：替换值只能是字符串、函数或表（给的是 %s）",
                          luaL_typename(L, ridx));
    luaL_checkstack(L, (int)re->ngroups + 6, "regex.gsub：捕获组太多");

    int rt = lua_absindex(L, ridx);
    sbuf out = {0};
    size_t pos = 0, count = 0;

    while (maxn == 0 || count < maxn) {
        if (!re_run(L, re, s, len, pos)) break;
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(re->md);
        PCRE2_SIZE m0 = ov[0], m1 = ov[1];

        sb_add(L, &out, s + pos, m0 - pos);       /* 匹配前面的原文 */

        int keep_orig = 0;
        if (rtype == LUA_TSTRING || rtype == LUA_TNUMBER) {
            size_t rlen = 0;
            const char *r = lua_tolstring(L, rt, &rlen);
            re_expand(L, &out, re, s, ov, r, rlen);
        } else if (rtype == LUA_TFUNCTION) {
            /* 实参先压好：回调里如果再动这只 re，ov 就变了 */
            int nargs = re->ngroups ? re_push_caps(L, re, s, ov)
                                    : (re_push_whole(L, s, ov), 1);
            lua_pushvalue(L, rt);
            lua_insert(L, -(nargs + 1));
            lua_call(L, nargs, 1);
            if (re_repl_value(L)) {
                size_t n = 0;
                const char *v = lua_tolstring(L, -1, &n);
                sb_add(L, &out, v, n);
            } else keep_orig = 1;
            lua_pop(L, 1);
        } else {
            /* 表：键是第一个捕获组，没有捕获组就是整个匹配 */
            if (re->ngroups) {
                if (ov[2] == PCRE2_UNSET) lua_pushnil(L);
                else lua_pushlstring(L, s + ov[2], ov[3] - ov[2]);
            } else re_push_whole(L, s, ov);
            lua_gettable(L, rt);
            if (re_repl_value(L)) {
                size_t n = 0;
                const char *v = lua_tolstring(L, -1, &n);
                sb_add(L, &out, v, n);
            } else keep_orig = 1;
            lua_pop(L, 1);
        }
        if (keep_orig) sb_add(L, &out, s + m0, m1 - m0);
        count++;

        if (m0 == m1) {                           /* 空匹配：自己往前走，别原地转圈 */
            if (m1 >= len) { pos = len; break; }
            size_t next = re_next_char(re, s, len, m1);
            sb_add(L, &out, s + m1, next - m1);
            pos = next;
        } else pos = m1;
    }
    sb_add(L, &out, s + pos, len - pos);

    lua_pushlstring(L, out.p ? out.p : "", out.len);
    free(out.p);
    lua_pushinteger(L, (lua_Integer)count);
    return 2;
}

/* ===========================================================================
 *  四、方法
 * =========================================================================== */

/* re:find(s [, init]) / re:match(s [, init]) */
static int m_find(lua_State *L) { return re_do(L, re_check(L, 1), 2, 3, RE_MODE_FIND); }
static int m_match(lua_State *L) { return re_do(L, re_check(L, 1), 2, 3, RE_MODE_MATCH); }

/* re:test(s [, init]) */
static int m_test(lua_State *L) {
    lua_regex *re = re_check(L, 1);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 2, &len);
    size_t pos = re_start(L, 3, len);
    lua_pushboolean(L, pos != (size_t)-1 && re_run(L, re, s, len, pos) != 0);
    return 1;
}

/* re:gmatch(s) —— 迭代器。上值：对象、主串、下一个起点（-1 = 结束）。 */
static int m_gmatch_iter(lua_State *L) {
    lua_regex *re = (lua_regex *)lua_touserdata(L, lua_upvalueindex(1));
    size_t len = 0;
    const char *s = luaL_checklstring(L, lua_upvalueindex(2), &len);
    lua_Integer ipos = lua_tointeger(L, lua_upvalueindex(3));
    if (ipos < 0) return 0;                       /* -1 = 上一轮已经走到头 */

    size_t pos = (size_t)ipos;
    if (!re_run(L, re, s, len, pos)) {
        lua_pushinteger(L, -1);
        lua_replace(L, lua_upvalueindex(3));
        return 0;
    }
    PCRE2_SIZE *ov = pcre2_get_ovector_pointer(re->md);
    /* 下一个起点先算好，再把 ov 里的偏移压成字符串 */
    size_t next;
    if (ov[0] == ov[1]) {
        if (ov[1] >= len) next = (size_t)-1;
        else next = re_next_char(re, s, len, ov[1]);
    } else next = ov[1];

    int n = re_push_match(L, re, s, ov, RE_MODE_MATCH);
    lua_pushinteger(L, next == (size_t)-1 ? -1 : (lua_Integer)next);
    lua_replace(L, lua_upvalueindex(3));
    return n;
}

static int m_gmatch(lua_State *L) {
    re_check(L, 1);                               /* 类型检查；对象直接当上值 */
    size_t len = 0;
    luaL_checklstring(L, 2, &len);                /* 主串也直接当上值，不用本地副本 */
    size_t pos = re_start(L, 3, len);

    lua_pushvalue(L, 1);                          /* 对象 */
    lua_pushvalue(L, 2);                          /* 主串 */
    lua_pushinteger(L, pos == (size_t)-1 ? -1 : (lua_Integer)pos);
    lua_pushcclosure(L, m_gmatch_iter, 3);
    return 1;
}

/* re:findall(s) —— 一次拿全。没有捕获组时是一维字符串表，有捕获组时是二维表。 */
static int m_findall(lua_State *L) {
    lua_regex *re = re_check(L, 1);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 2, &len);
    size_t pos = re_start(L, 3, len);
    luaL_checkstack(L, (int)re->ngroups + 6, "regex.findall：捕获组太多");

    lua_newtable(L);
    int n = 0;
    while (pos != (size_t)-1 && re_run(L, re, s, len, pos)) {
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(re->md);
        if (re->ngroups) {
            lua_createtable(L, (int)re->ngroups, 0);
            int row = lua_gettop(L);
            re_push_caps(L, re, s, ov);
            /* rawseti 弹的是**栈顶**，而栈顶是最后一个捕获，所以下标要倒着填 */
            for (uint32_t i = 0; i < re->ngroups; i++)
                lua_rawseti(L, row, (lua_Integer)(re->ngroups - i));
        } else {
            re_push_whole(L, s, ov);
        }
        lua_rawseti(L, -2, ++n);
        if (ov[1] == ov[0]) pos = ov[1] >= len ? (size_t)-1 : re_next_char(re, s, len, ov[1]);
        else pos = ov[1];
    }
    return 1;
}

/* re:gsub(s, repl [, n]) */
static int m_gsub(lua_State *L) {
    lua_regex *re = re_check(L, 1);
    size_t maxn = 0;
    if (!lua_isnoneornil(L, 4)) {
        lua_Integer n = luaL_checkinteger(L, 4);
        if (n < 0) n = 0;
        maxn = (size_t)n;
    }
    return re_gsub(L, re, 2, 3, maxn);
}

/* re:split(s [, init]) —— 按匹配切段，**空匹配不切**（否则每两个字符之间都会
 * 插一个空串，切出来跟字符表一样，谁都不想要）。 */
static int m_split(lua_State *L) {
    lua_regex *re = re_check(L, 1);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 2, &len);
    size_t pos = re_start(L, 3, len);

    lua_newtable(L);
    int n = 0;
    size_t last = pos == (size_t)-1 ? len : pos;
    while (pos != (size_t)-1 && re_run(L, re, s, len, pos)) {
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(re->md);
        if (ov[0] == ov[1]) {                     /* 空匹配：不切，往前走一个字符 */
            if (ov[1] >= len) break;
            pos = re_next_char(re, s, len, ov[1]);
            continue;
        }
        lua_pushlstring(L, s + last, ov[0] - last);
        lua_rawseti(L, -2, ++n);
        last = ov[1];
        pos = ov[1];
    }
    lua_pushlstring(L, s + last, len - last);
    lua_rawseti(L, -2, ++n);
    return 1;
}

/* re:groups() —— 命名分组：名字 → 组号（1 起），和 $1 的下标一致。 */
static int m_groups(lua_State *L) {
    lua_regex *re = re_check(L, 1);
    uint32_t esz = 0;
    PCRE2_SPTR tab = NULL;
    pcre2_pattern_info(re->code, PCRE2_INFO_NAMEENTRYSIZE, &esz);
    pcre2_pattern_info(re->code, PCRE2_INFO_NAMETABLE, &tab);

    lua_createtable(L, 0, (int)re->nnames);
    if (tab && esz) {
        for (uint32_t i = 0; i < re->nnames; i++) {
            const unsigned char *e = (const unsigned char *)tab + (size_t)i * esz;
            lua_pushinteger(L, (lua_Integer)((e[0] << 8) | e[1]));
            lua_setfield(L, -2, (const char *)e + 2);
        }
    }
    return 1;
}

static int m_groupcount(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)re_check(L, 1)->ngroups);
    return 1;
}

static int m_source(lua_State *L) {
    lua_regex *re = re_check(L, 1);
    lua_pushlstring(L, re->pattern, re->patlen);
    return 1;
}

static int m_gc(lua_State *L) {
    lua_regex *re = re_test(L, 1);
    if (!re) return 0;
    if (re->md) { pcre2_match_data_free(re->md); re->md = NULL; }
    if (re->mc) { pcre2_match_context_free(re->mc); re->mc = NULL; }
    if (re->code) { pcre2_code_free(re->code); re->code = NULL; }
    return 0;
}

static int m_tostring(lua_State *L) {
    lua_regex *re = re_check(L, 1);
    lua_pushfstring(L, "regex(%s)", re->pattern);
    return 1;
}

static int m_index(lua_State *L) {
    lua_getfield(L, LUA_REGISTRYINDEX, REGEX_METHODS);
    lua_pushvalue(L, 2);
    lua_rawget(L, -2);
    if (lua_isnil(L, -1)) {
        const char *k = lua_tostring(L, 2);
        return luaL_error(L, "regex：没有名为 '%s' 的方法", k ? k : "?");
    }
    return 1;
}

static const luaL_Reg regex_meta[] = {
    {"__gc",       m_gc},
    {"__index",    m_index},
    {"__tostring", m_tostring},
    {NULL, NULL}
};

static const luaL_Reg regex_methods[] = {
    {"find",       m_find},
    {"match",      m_match},
    {"test",       m_test},
    {"gmatch",     m_gmatch},
    {"findall",    m_findall},
    {"gsub",       m_gsub},
    {"split",      m_split},
    {"groups",     m_groups},
    {"groupcount", m_groupcount},
    {"source",     m_source},
    {NULL, NULL}
};

/* ===========================================================================
 *  五、模块函数（一次性用法）
 * =========================================================================== */

/* 编译出来的对象压在栈上，用完让 GC 收；结果值在它上面，返回时只返回结果。
 * 参数位置：主串 1、模式 2、init/opts 依次往后。 */
static int l_new(lua_State *L) {
    size_t plen = 0;
    const char *pat = luaL_checklstring(L, 1, &plen);
    re_compile(L, pat, plen, 2);
    return 1;
}

static int l_is(lua_State *L) {
    lua_pushboolean(L, re_test(L, 1) != NULL);
    return 1;
}

/* 一次性接口的第 3 个参数既可能是 init（数字）也可能是 opts（表 / 简写串），
 * 按类型区分：数字当 init、表或字符串当 opts。
 *
 * 顺序很要紧——**必须在 re_compile 之前**把 init 算出来。re_compile 会把新对象
 * 压到栈顶，正好占住第 3 个位置；编译完再按"参数 3"去读 init，读到的是那只
 * userdata（症状：regex.find(s, pat) 报 "number expected, got regex"）。
 *
 * *opos 是 opts 的位置；没有选项时它会越过栈顶，re_compile 里 lua_type 给
 * LUA_TNONE，正好当"没选项"处理。 */
static size_t l_start(lua_State *L, size_t len, int *opos) {
    int t = lua_type(L, 3);
    if (t == LUA_TTABLE || t == LUA_TSTRING) {   /* 第 3 个是选项，没有 init */
        *opos = 3;
        return 0;
    }
    *opos = 4;
    return re_start(L, 3, len);
}

static int l_find(lua_State *L) {
    size_t plen = 0;
    const char *pat = luaL_checklstring(L, 2, &plen);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    int opos = 0;
    size_t pos = l_start(L, len, &opos);
    lua_regex *re = re_compile(L, pat, plen, opos);
    return re_do_at(L, re, s, len, pos, RE_MODE_FIND);
}

static int l_match(lua_State *L) {
    size_t plen = 0;
    const char *pat = luaL_checklstring(L, 2, &plen);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    int opos = 0;
    size_t pos = l_start(L, len, &opos);
    lua_regex *re = re_compile(L, pat, plen, opos);
    return re_do_at(L, re, s, len, pos, RE_MODE_MATCH);
}

static int l_test(lua_State *L) {
    size_t plen = 0;
    const char *pat = luaL_checklstring(L, 2, &plen);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    int opos = 0;
    size_t pos = l_start(L, len, &opos);
    lua_regex *re = re_compile(L, pat, plen, opos);

    lua_pushboolean(L, pos != (size_t)-1 && re_run(L, re, s, len, pos) != 0);
    return 1;
}

static int l_gmatch(lua_State *L) {
    size_t plen = 0;
    const char *pat = luaL_checklstring(L, 2, &plen);
    size_t len = 0;
    luaL_checklstring(L, 1, &len);
    int opos = 0;
    size_t pos = l_start(L, len, &opos);
    re_compile(L, pat, plen, opos);               /* 编译结果就在栈顶 */

    int reidx = lua_gettop(L);

    lua_pushvalue(L, reidx);                      /* 上值 1：对象 */
    lua_pushvalue(L, 1);                          /* 上值 2：主串 */
    lua_pushinteger(L, pos == (size_t)-1 ? -1 : (lua_Integer)pos);   /* 上值 3：起点 */
    lua_pushcclosure(L, m_gmatch_iter, 3);
    return 1;
}

static int l_gsub(lua_State *L) {
    size_t plen = 0;
    const char *pat = luaL_checklstring(L, 2, &plen);
    /* gsub(s, pat, repl [, n [, opts]])；opts 也可以直接顶掉 n 的位置 */
    size_t maxn = 0;
    int opos = 6;
    if (!lua_isnoneornil(L, 4)) {
        if (lua_istable(L, 4) || lua_type(L, 4) == LUA_TSTRING) opos = 4;
        else {
            lua_Integer n = luaL_checkinteger(L, 4);
            if (n < 0) n = 0;
            maxn = (size_t)n;
            if (lua_istable(L, 5) || lua_type(L, 5) == LUA_TSTRING) opos = 5;
        }
    }
    lua_regex *re = re_compile(L, pat, plen, opos);
    return re_gsub(L, re, 1, 3, maxn);
}

static int l_split(lua_State *L) {
    size_t plen = 0;
    const char *pat = luaL_checklstring(L, 2, &plen);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    int opos = 0;
    size_t pos = l_start(L, len, &opos);
    lua_regex *re = re_compile(L, pat, plen, opos);

    lua_newtable(L);
    int n = 0;
    size_t last = pos == (size_t)-1 ? len : pos;
    while (pos != (size_t)-1 && re_run(L, re, s, len, pos)) {
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(re->md);
        if (ov[0] == ov[1]) {
            if (ov[1] >= len) break;
            pos = re_next_char(re, s, len, ov[1]);
            continue;
        }
        lua_pushlstring(L, s + last, ov[0] - last);
        lua_rawseti(L, -2, ++n);
        last = ov[1];
        pos = ov[1];
    }
    lua_pushlstring(L, s + last, len - last);
    lua_rawseti(L, -2, ++n);
    return 1;
}

/* regex.escape(s) —— 把一段文本变成"只匹配它自己"的模式。非字母数字的 ASCII
 * 全部加反斜杠（含空格和 #，这样在 extended 模式下也安全）；>= 0x80 的字节原样
 * 保留（它本来就是 UTF-8 文本的一部分）。 */
static int l_escape(lua_State *L) {
    size_t n = 0;
    const char *s = luaL_checklstring(L, 1, &n);
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        int word = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                   (c >= 'a' && c <= 'z') || c == '_' || c >= 0x80;
        if (!word) luaL_addchar(&b, '\\');
        luaL_addchar(&b, (char)c);
    }
    luaL_pushresult(&b);
    return 1;
}

static const luaL_Reg regex_module[] = {
    {"new",     l_new},
    {"compile", l_new},
    {"is",      l_is},
    {"find",    l_find},
    {"match",   l_match},
    {"test",    l_test},
    {"gmatch",  l_gmatch},
    {"gsub",    l_gsub},
    {"split",   l_split},
    {"escape",  l_escape},
    {NULL, NULL}
};

void lex_regex_register(lua_ext_vm *vm) {
    lua_State *L = vm->L;

    luaL_newmetatable(L, REGEX_MT);
    luaL_setfuncs(L, regex_meta, 0);
    /* 方法放 registry：元表里只留元方法，脚本改不到实现 */
    lua_newtable(L);
    luaL_setfuncs(L, regex_methods, 0);
    lua_setfield(L, LUA_REGISTRYINDEX, REGEX_METHODS);
    lua_pop(L, 1);

    luaL_newlib(L, regex_module);
    lua_setglobal(L, "regex");
}
