/** @file lua_bytes.c
 *  @brief 脚本里的 `bytes` 模块：可变字节缓冲 + 二进制打包/解包 + hex / base64。
 *
 *  脚本侧看到的是 `bytes.new()` 造出来的一只"可写字节串"，以及一整套把数字、
 *  字符串按二进制格式码拼成一帧 / 拆开一帧的函数。接口说明见 lua/api/bytes.lua，
 *  用户文档见 lua/ext/README.md 的「bytes 模块」一节。
 *
 *  ---------------------------------------------------------------------------
 *  为什么不直接用 luaL_Buffer 当存储
 *  ---------------------------------------------------------------------------
 *  Lua 内部确实有一套"可增长的字节缓冲"，就是 lauxlib 的 luaL_Buffer（UBox
 *  userdata + `newsize += newsize>>1` 的 1.5 倍扩容，见 lauxlib.c 的
 *  newbuffsize）。本文件的扩容策略跟它**一样**，但缓冲本身不能复用它：
 *
 *    * 它是**追加专用**的。内容分两段放——前 1 KB 在栈上的 init 区，超了才搬进
 *      box（buffonstack）——拿不到"第 i 个字节"的稳定地址，随机读、切片、按位置
 *      unpack 全做不了。
 *    * 它是**一次性**的。luaL_pushresult 把内容变成 Lua 字符串，box 交回 GC；
 *      下一次调用从头再要内存，没有"跨调用保留容量"这回事。
 *    * Lua 5.5 也没有把一块已有内存"收编"成字符串的公开接口（luaS_buffit 那种
 *      内部函数没有，pushlstring 一定复制一次），所以 `b:str()` 的拷贝省不掉。
 *
 *  真正复用的两处：**分配器**（lua_getallocf，内存算在虚拟机账上，超了由 Lua 抛
 *  "not enough memory"，GC 释放也用同一个分配器），以及**一次性产字符串**的地方
 *  —— hex / base64 用 luaL_buffinitsize 直接写进最终字符串，`bytes.pack` 用
 *  luaL_Buffer 边打包边写（省掉一只临时缓冲，实测比 string.pack 还快一点）。
 *  要"留着、能随时读写"的那种缓冲，只能自己管，就是本文件的 lua_bytes。
 *
 *  ---------------------------------------------------------------------------
 *  这条路径上省掉了什么
 *  ---------------------------------------------------------------------------
 *  串口脚本的典型循环是"收一帧 → 解 → 组下一帧发出去"，每帧几十字节但一秒几十
 *  次。这条路径上每一次多余的内存分配和拷贝都会变成帧率。所以：
 *
 *    * 缓冲的 malloc 块**只增不减**，`b:write` 平摊下来是 memmove，不重新分配；
 *      `clear()` / `drop()` 也不还给系统，留给下一帧。
 *    * 分配器就是 Lua 的（lua_Alloc），不直接调 malloc：超了是 Lua 自己抛
 *      "not enough memory"，而不是我们返回 NULL 到处判断；GC 释放时也用同一个。
 *    * `b:pack` 直接往这只缓冲上追加，不先造字符串再拷一遍；`b:unpack` 直接在
 *      字节上读，不先 `b:str()` 复制一份整帧（参考实现这两处各多一次全量拷贝）。
 *    * hex / base64 的输出长度是能算准的，一次 luaL_buffinitsize 拿够空间再逐字节
 *      写，不用 luaL_addchar 那种"每次检查一次容量"的写法，也不用 snprintf 格式化
 *      每个字节（参考实现 hex 每字节一次 snprintf，是最慢的一处）。
 *
 *  ---------------------------------------------------------------------------
 *  相对参考实现（lpack + 那只 ByteArray）修掉的问题
 *  ---------------------------------------------------------------------------
 *    * `b:write(b)`（自己追加自己）用的是 memcpy，源和目的重叠是未定义行为，
 *      而且扩容会把源指针搬走。这里先记相对偏移再扩容，最后 memmove。
 *    * `ensure_cap` 的 1.5 倍扩容写成 `(capacity/2)*3`：capacity 为 1 时结果是 0，
 *      死循环；容量接近 SIZE_MAX 时溢出。这里带溢出判断，溢出就退化成"刚好够"。
 *    * 扩容失败直接 realloc 到临时变量再判断 NULL，参考实现有一处把 realloc 的
 *      返回值直接赋回去，失败时原指针就丢了。
 *    * unpack 一个 `I999999999` 这样的格式会无限 push 撑爆 C 栈——这里每个格式码
 *      推结果前先 luaL_checkstack。
 *    * `__index` 每次取方法都线性 strcmp 一遍方法表；这里方法在 registry 的哈希表
 *      里，rawget 一次就到。
 *    * hex 的 `maxlinelen` 与 `withspace` 同时打开时换行个数算错（会多算），而且
 *      末尾总留一个空格；这里换行优先于分隔符、末尾不留分隔符。
 *    * fromhex 参考实现"只挑最长的那段合法十六进制"，其余数据**静默丢掉**；
 *      这里逐字符扫，分隔符随便用，半字节落单直接报错并指出位置。
 *
 *  ---------------------------------------------------------------------------
 *  格式码与 Lua 5.3+ 的 string.pack 的关系
 *  ---------------------------------------------------------------------------
 *  字母尽量对齐 `string.pack`（`z` / `x` / `a` / `j` / `J` / `n`），但有一条硬
 *  冲突：**这里的数字是"重复次数"，不是 string.pack 的"字节数"**。因为参考实现
 *  （以及按它写的脚本）里 `>IIHA10` 的 `10` 是 `A` 的长度、`I` 后面跟数字是重复，
 *  两种含义没法共存。所以 `i4` 在这里是"4 个 int32"，不是"4 字节的 int"。
 *  固定宽度靠字母本身：b/c=1、h/H=2、i/I=4、j/J=8、f=4、d=8。详见 lua/api/bytes.lua。
 */
#include <stdint.h>
#include <string.h>

#include "lua_ext_internal.h"

#define BYTES_MT       "bytes"                    /* userdata 的元表名，注册在 registry 里 */
#define BYTES_METHODS  "bytes.methods"            /* 方法表（registry 里） */

#define BYTES_MIN_CAP  64u        /* 首次分配的最小容量：小帧不至于每加一个字节就 realloc */
#define BYTES_MAX_FILL 8          /* b:write 里嵌套表的递归深度上限 */

typedef struct lua_bytes {
    unsigned char *p;
    size_t len;
    size_t cap;
} lua_bytes;

/* ===========================================================================
 *  一、内存与缓冲区
 * =========================================================================== */

/* 统一走 Lua 的分配器。newsz 为 0 表示释放，此时允许返回 NULL。 */
static void *b_realloc(lua_State *L, void *old, size_t oldsz, size_t newsz) {
    void *ud;
    lua_Alloc f = lua_getallocf(L, &ud);
    void *q = f(ud, old, oldsz, newsz);
    if (q == NULL && newsz > 0)
        luaL_error(L, "bytes：内存不足（要 %zu 字节）", newsz);
    return q;
}

/* 保证 cap >= need。只增不减——清空内容不还内存，下一帧接着用。
 * 扩容是 1.5 倍（和 lauxlib 的 newbuffsize 同一个算法：newsize += newsize>>1），
 * 额外 +16 是让 64 起步的小缓冲少长几轮；溢出时退化成"刚好够"。 */
static void b_reserve(lua_State *L, lua_bytes *b, size_t need) {
    if (need <= b->cap) return;
    size_t cap = b->cap ? b->cap : BYTES_MIN_CAP;
    while (cap < need) {
        size_t next = cap + (cap >> 1) + 16;   /* 1.5 倍 + 16：小缓冲一次多长一点，少几次 realloc */
        if (next <= cap) { cap = need; break; }/* 溢出：不涨倍数了，刚好够用 */
        cap = next;
    }
    b->p = (unsigned char *)b_realloc(L, b->p, b->cap, cap);
    b->cap = cap;
}

/* 追加。data 允许指向自己这块内存（b:write(b)）：先记偏移再扩容，最后 memmove。 */
static void b_append(lua_State *L, lua_bytes *b, const void *data, size_t n) {
    if (n == 0) return;
    if (n > (size_t)-1 - b->len) luaL_error(L, "bytes：长度溢出");
    const unsigned char *src = (const unsigned char *)data;
    size_t off = (size_t)-1;
    if (b->p && (uintptr_t)src >= (uintptr_t)b->p &&
        (uintptr_t)src < (uintptr_t)b->p + b->cap)
        off = (size_t)(src - b->p);            /* 源在自己体内，扩容后要重算 */
    b_reserve(L, b, b->len + n);
    if (off != (size_t)-1) src = b->p + off;
    memmove(b->p + b->len, src, n);
    b->len += n;
}

/* 追加 n 个 0（A 的补位、x 的填充）。 */
static void b_append_zero(lua_State *L, lua_bytes *b, size_t n) {
    if (n == 0) return;
    b_reserve(L, b, b->len + n);
    memset(b->p + b->len, 0, n);
    b->len += n;
}

/* pack 的输出目标，两种：
 *   b  —— `b:pack()` 往自己身上追加；
 *   lb —— `bytes.pack()` 直接产字符串。这里复用 Lua 自己的 luaL_Buffer，省掉一只
 *         临时 bytes（userdata + malloc）——一千帧/秒的循环里少一半分配。
 * 两条路都只有一次拷贝，所以不用为了统一去将就哪一个。 */
typedef struct pack_sink {
    lua_bytes *b;
    luaL_Buffer *lb;
} pack_sink;

static void sink_append(lua_State *L, pack_sink *sink, const void *p, size_t n) {
    if (n == 0) return;
    if (sink->b) b_append(L, sink->b, p, n);
    else luaL_addlstring(sink->lb, (const char *)p, n);
}

static void sink_zero(lua_State *L, pack_sink *sink, size_t n) {
    if (n == 0) return;
    if (sink->b) {
        b_append_zero(L, sink->b, n);
    } else {
        char *q = luaL_prepbuffsize(sink->lb, n);
        memset(q, 0, n);
        luaL_addsize(sink->lb, n);
    }
}

static lua_bytes *b_new(lua_State *L) {
    lua_bytes *b = (lua_bytes *)lua_newuserdatauv(L, sizeof *b, 0);
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
    luaL_setmetatable(L, BYTES_MT);
    return b;
}

static lua_bytes *b_check(lua_State *L, int idx) {
    return (lua_bytes *)luaL_checkudata(L, idx, BYTES_MT);
}

static lua_bytes *b_test(lua_State *L, int idx) {
    return (lua_bytes *)luaL_testudata(L, idx, BYTES_MT);
}

/* 把内容 push 成标准 Lua 字符串（二进制安全，可以含 \0）。 */
static void b_push_str(lua_State *L, const lua_bytes *b) {
    if (b->len == 0) lua_pushliteral(L, "");
    else lua_pushlstring(L, (const char *)b->p, b->len);
}

/* ===========================================================================
 *  二、hex / base64
 * =========================================================================== */

static const char k_hex_lower[] = "0123456789abcdef";
static const char k_hex_upper[] = "0123456789ABCDEF";

static int hex_nib(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex_is_sep(int c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == ',' || c == ':' || c == '-' || c == '_';
}

/* 把十六进制文本解出来追加到 b。
 *
 * 宽松但**不猜**：分隔符任意（空格 / 逗号 / 冒号 / 换行…），`0x` 前缀随便加，
 * 大小写混写都行；半字节落单或出现非十六进制字符就报错并指出位置——静默丢数据
 * 比报错难查得多。 */
static void b_add_hex(lua_State *L, lua_bytes *b, const char *s, size_t n) {
    size_t start = b->len;
    int hi = -1;
    b_reserve(L, b, b->len + n / 2 + 1);
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)s[i];
        if (c == '0' && i + 1 < n && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
            i++;                                     /* 跳过 0x 前缀，它不是一个数字 */
            continue;
        }
        int v = hex_nib(c);
        if (v < 0) {
            if (hex_is_sep(c)) continue;
            b->len = start;
            luaL_error(L, "bytes：十六进制里有非法字符 '%c'（第 %zu 个字符）",
                       (c >= 0x20 && c < 0x7F) ? c : '?', i + 1);
        }
        if (hi < 0) { hi = v; continue; }
        b->p[b->len++] = (unsigned char)((hi << 4) | v);
        hi = -1;
    }
    if (hi >= 0) {
        b->len = start;
        luaL_error(L, "bytes：十六进制是奇数个字符，最后半个字节没有配对");
    }
}

/* 编码成十六进制 push 出去。width > 0 时每 width 个字节换一行（换行优先于分隔符）。 */
static void b_push_hex(lua_State *L, const unsigned char *p, size_t n,
                       int upper, const char *sep, size_t seplen, size_t width) {
    if (n == 0) { lua_pushliteral(L, ""); return; }
    const char *alpha = upper ? k_hex_upper : k_hex_lower;
    size_t per = 2 + seplen + (width ? 1 : 0);
    if (per > ((size_t)-1) / n) luaL_error(L, "bytes：内容太长，hex 输出会溢出");
    luaL_Buffer buf;
    char *out = luaL_buffinitsize(L, &buf, n * per);
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (i > 0) {
            if (width && i % width == 0) out[k++] = '\n';
            else if (seplen) { memcpy(out + k, sep, seplen); k += seplen; }
        }
        unsigned v = p[i];
        out[k++] = alpha[v >> 4];
        out[k++] = alpha[v & 15];
    }
    luaL_pushresultsize(&buf, k);
}

static const char k_b64_std[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char k_b64_url[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

/* 两个字母表一起认：URL-safe 用的 - _ 在这里也当 62 / 63，解码时不用先判断格式。 */
static int b64_val(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

static int b64_is_space(int c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void b_push_b64(lua_State *L, const unsigned char *p, size_t n, int url) {
    if (n == 0) { lua_pushliteral(L, ""); return; }
    const char *t = url ? k_b64_url : k_b64_std;
    luaL_Buffer buf;
    char *out = luaL_buffinitsize(L, &buf, (n / 3 + 1) * 4);
    size_t k = 0, i = 0;
    for (; i + 2 < n; i += 3) {
        unsigned v = ((unsigned)p[i] << 16) | ((unsigned)p[i + 1] << 8) | p[i + 2];
        out[k++] = t[(v >> 18) & 63];
        out[k++] = t[(v >> 12) & 63];
        out[k++] = t[(v >> 6) & 63];
        out[k++] = t[v & 63];
    }
    if (n - i == 1) {
        unsigned v = (unsigned)p[i] << 16;
        out[k++] = t[(v >> 18) & 63];
        out[k++] = t[(v >> 12) & 63];
        if (!url) { out[k++] = '='; out[k++] = '='; }
    } else if (n - i == 2) {
        unsigned v = ((unsigned)p[i] << 16) | ((unsigned)p[i + 1] << 8);
        out[k++] = t[(v >> 18) & 63];
        out[k++] = t[(v >> 12) & 63];
        out[k++] = t[(v >> 6) & 63];
        if (!url) out[k++] = '=';
    }
    luaL_pushresultsize(&buf, k);
}

/* 解 base64 追加到 b。空白跳过，结尾的 = 可有可无（未补位的 URL-safe 也能读）。 */
static void b_add_b64(lua_State *L, lua_bytes *b, const char *s, size_t n) {
    size_t start = b->len;
    unsigned acc = 0;
    int nbits = 0;
    b_reserve(L, b, b->len + n / 4 * 3 + 3);
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)s[i];
        if (c == '=') continue;                 /* 补位符号，不参与计算 */
        int v = b64_val(c);
        if (v < 0) {
            if (b64_is_space(c)) continue;
            b->len = start;
            luaL_error(L, "bytes：base64 里有非法字符 '%c'（第 %zu 个字符）",
                       (c >= 0x20 && c < 0x7F) ? c : '?', i + 1);
        }
        acc = (acc << 6) | (unsigned)v;
        nbits += 6;
        if (nbits >= 8) {
            nbits -= 8;
            b->p[b->len++] = (unsigned char)((acc >> nbits) & 0xFF);
        }
    }
    if (nbits >= 6) {                            /* 只剩 6 位 = 最后那个字符凑不成字节 */
        b->len = start;
        luaL_error(L, "bytes：base64 长度不合法（末尾多出一个字符）");
    }
}

/* ===========================================================================
 *  三、按字节序读写定长整数
 * =========================================================================== */

/* 目标字节序与"大端"标志：put/get 只认 big，不认机器——机器序在这里被消化掉，
 * 所以整条路径不依赖宿主是否小端，也不会出现未对齐访问。 */
static void put_uint(unsigned char *p, uint64_t v, size_t sz, int big) {
    if (big) for (size_t i = 0; i < sz; i++) p[i] = (unsigned char)(v >> (8 * (sz - 1 - i)));
    else     for (size_t i = 0; i < sz; i++) p[i] = (unsigned char)(v >> (8 * i));
}

static uint64_t get_uint(const unsigned char *p, size_t sz, int big) {
    uint64_t v = 0;
    if (big) for (size_t i = 0; i < sz; i++) v = (v << 8) | p[i];
    else     for (size_t i = sz; i-- > 0;)   v = (v << 8) | p[i];
    return v;
}

/* 把 sz 字节补成有符号 64 位。直接 (int32_t)uint32 越界是"实现定义"，
 * 这样写与编译器无关。 */
static int64_t sign_extend(uint64_t v, size_t sz) {
    if (sz >= 8) return (int64_t)v;
    uint64_t m = (uint64_t)1 << (sz * 8 - 1);
    return (int64_t)((v ^ m) - m);
}

static int host_is_big(void) {
    uint16_t x = 1;
    unsigned char c;
    memcpy(&c, &x, 1);
    return c == 0;
}

/* 整段倒序：浮点走"按本机位模式拷进缓冲、需要时整体翻转"这条路，比拆成整数
 * 再拼回去少一次逻辑，也不用管 float / double / lua_Number 各是几位。 */
static void reverse_bytes(unsigned char *p, size_t n) {
    for (size_t i = 0, j = n - 1; i < j; i++, j--) {
        unsigned char t = p[i];
        p[i] = p[j];
        p[j] = t;
    }
}

/* ===========================================================================
 *  四、pack
 * =========================================================================== */

/* 读格式里的数字：**重复次数**（`A` 例外，它是字节数）。 */
static size_t read_count(lua_State *L, const char **fp, int *has) {
    const char *f = *fp;
    size_t n = 1;
    *has = 0;
    if (*f >= '0' && *f <= '9') {
        *has = 1;
        n = 0;
        while (*f >= '0' && *f <= '9') {
            if (n > 100000000u) luaL_error(L, "bytes：格式里的数字太大");
            n = n * 10 + (size_t)(*f++ - '0');
        }
    }
    *fp = f;
    return n;
}

#define PACK_INT(CASE, CT, SZ, CAST)                              \
    case CASE:                                                    \
        for (size_t k = 0; k < n; k++) {                          \
            CT v = (CT)luaL_checkinteger(L, arg++);               \
            unsigned char t[SZ];                                  \
            put_uint(t, (uint64_t)CAST(v), SZ, swap);             \
            sink_append(L, sink, t, SZ);                          \
        }                                                         \
        break

/* 按格式把实参写进 sink。base 是第一个数据实参的下标（方法调用比模块函数多一个 self）。 */
static void pack_into(lua_State *L, pack_sink *sink, const char *f, int base) {
    int arg = base;
    int native_big = host_is_big();
    int swap = native_big;                      /* 默认本机序，与 string.pack / lpack 一致 */
    const char *fstart = f;

    while (*f) {
        int c = *f++;
        int has;
        size_t n = read_count(L, &f, &has);
        switch (c) {
        case '<': swap = 0; break;
        case '>': case '!': swap = 1; break;    /* '!' = 网络序，和 '>' 同义 */
        case '=': swap = native_big; break;
        case ' ': case ',': case '\t': case '\r': case '\n': break;

        case 'x':                               /* n 个填充 0 字节 */
            sink_zero(L, sink, n);
            break;

        case 'A': {                             /* 定长字符串：n 是**字节数**，短了补 0 */
            size_t l;
            const char *s = luaL_checklstring(L, arg++, &l);
            if (!has) {                         /* 不带数字 = 原样整段（长度由内容决定） */
                sink_append(L, sink, s, l);
                break;
            }
            if (l > n)
                luaL_error(L, "bytes.pack：A%zu 只放 %zu 字节，给的是 %zu 字节", n, n, l);
            sink_append(L, sink, s, l);
            sink_zero(L, sink, n - l);
            break;
        }
        case 'z': {                             /* 以 \0 结尾的字符串 */
            size_t l;
            const char *s = luaL_checklstring(L, arg++, &l);
            sink_append(L, sink, s, l);
            sink_zero(L, sink, 1);
            break;
        }
        case 'a': case 'p': case 'P': {          /* 长度前缀 + 内容：a=u32, P=u16, p=u8 */
            size_t l;
            const char *s = luaL_checklstring(L, arg++, &l);
            size_t ps = (c == 'p') ? 1 : (c == 'P') ? 2 : 4;
            if ((uint64_t)l >= ((uint64_t)1 << (ps * 8)))
                luaL_error(L, "bytes.pack：长度为 %zu，超过 %zu 字节前缀能表示的上限",
                           l, ps * 8);
            unsigned char hdr[4];
            put_uint(hdr, l, ps, swap);
            sink_append(L, sink, hdr, ps);
            sink_append(L, sink, s, l);
            break;
        }

        /* 有符号 / 无符号定长整数。数字是重复次数，所以 `>IIII` 与 `>I4` 等价。 */
        PACK_INT('c', int8_t,   1, (uint64_t)(int64_t));
        PACK_INT('b', uint8_t,  1, (uint64_t));
        PACK_INT('h', int16_t,  2, (uint64_t)(int64_t));
        PACK_INT('H', uint16_t, 2, (uint64_t));
        PACK_INT('i', int32_t,  4, (uint64_t)(int64_t));
        PACK_INT('I', uint32_t, 4, (uint64_t));
        PACK_INT('l', int32_t,  4, (uint64_t)(int64_t));   /* Windows 的 long 就是 4 字节 */
        PACK_INT('L', uint32_t, 4, (uint64_t));
        PACK_INT('j', int64_t,  8, (uint64_t)(int64_t));
        PACK_INT('J', uint64_t, 8, (uint64_t));

        /* 浮点：f=4、d=8、n=本机 lua_Number 的宽度。先按本机位模式拷出来，
         * 字节序与目标不一致时整段翻转。 */
        case 'f': case 'd': case 'n': {
            size_t sz = (c == 'f') ? 4 : (c == 'd') ? 8 : sizeof(lua_Number);
            for (size_t k = 0; k < n; k++) {
                unsigned char t[8];
                if (c == 'f') {
                    float fv = (float)luaL_checknumber(L, arg++);
                    memcpy(t, &fv, 4);
                } else if (c == 'd') {
                    double dv = (double)luaL_checknumber(L, arg++);
                    memcpy(t, &dv, 8);
                } else {
                    lua_Number nv = (lua_Number)luaL_checknumber(L, arg++);
                    memcpy(t, &nv, sz);
                }
                if (swap != native_big) reverse_bytes(t, sz);
                sink_append(L, sink, t, sz);
            }
            break;
        }
        default:
            luaL_error(L, "bytes.pack：格式里不认识的代码 '%c'（第 %d 个字符）",
                       (c >= 0x20 && c < 0x7F) ? c : '?', (int)(f - 1 - fstart) + 1);
        }
    }
}

/* ===========================================================================
 *  五、unpack
 * =========================================================================== */

/* 读格式。成功返回推了几个值；数据不够返回 -1，*ppos 停在出问题的位置，
 * *need 是那一段要多少字节（报错 / partial 模式都用得上）。 */
static int unpack_run(lua_State *L, const unsigned char *s, size_t len,
                      size_t *ppos, const char *f, size_t *need) {
    size_t i = *ppos - 1;                        /* 0 基游标 */
    int nres = 0;
    int native_big = host_is_big();
    int swap = native_big;
    const char *fstart = f;
    *need = 0;

    while (*f) {
        int c = *f++;
        int has;
        size_t n = read_count(L, &f, &has);
        switch (c) {
        case '<': swap = 0; break;
        case '>': case '!': swap = 1; break;
        case '=': swap = native_big; break;
        case ' ': case ',': case '\t': case '\r': case '\n': break;

        case 'x':
            if (n > len - i) { *ppos = i + 1; *need = n; return -1; }
            i += n;
            break;

        case 'A':                                /* 不带数字 = 剩下多少要多少 */
            if (!has) n = len - i;
            if (n > len - i) { *ppos = i + 1; *need = n; return -1; }
            lua_pushlstring(L, (const char *)s + i, n);
            i += n;
            nres++;
            break;

        case 'z': {
            const char *z = (const char *)memchr(s + i, 0, len - i);
            if (z == NULL) { *ppos = i + 1; *need = 1; return -1; }
            lua_pushlstring(L, (const char *)s + i, (size_t)(z - (const char *)s) - i);
            i = (size_t)(z - (const char *)s) + 1;
            nres++;
            break;
        }
        case 'a': case 'p': case 'P': {
            size_t ps = (c == 'p') ? 1 : (c == 'P') ? 2 : 4;
            if (ps > len - i) { *ppos = i + 1; *need = ps; return -1; }
            uint64_t l = get_uint(s + i, ps, swap);
            i += ps;
            if (l > len - i) { *ppos = i + 1; *need = (size_t)l; return -1; }
            lua_pushlstring(L, (const char *)s + i, (size_t)l);
            i += (size_t)l;
            nres++;
            break;
        }

        case 'c': case 'b': case 'h': case 'H': case 'i': case 'I':
        case 'l': case 'L': case 'j': case 'J': {
            size_t sz = (c == 'c' || c == 'b') ? 1
                      : (c == 'h' || c == 'H') ? 2
                      : (c == 'j' || c == 'J') ? 8 : 4;
            int sgn = (c == 'c' || c == 'h' || c == 'i' || c == 'l' || c == 'j');
            luaL_checkstack(L, (int)n + 1, "bytes.unpack：要推的结果太多");
            for (size_t k = 0; k < n; k++) {
                if (sz > len - i) { *ppos = i + 1; *need = sz; return -1; }
                uint64_t v = get_uint(s + i, sz, swap);
                i += sz;
                lua_pushinteger(L, sgn ? (lua_Integer)sign_extend(v, sz) : (lua_Integer)v);
                nres++;
            }
            break;
        }

        case 'f': case 'd': case 'n': {
            size_t sz = (c == 'f') ? 4 : (c == 'd') ? 8 : sizeof(lua_Number);
            luaL_checkstack(L, (int)n + 1, "bytes.unpack：要推的结果太多");
            for (size_t k = 0; k < n; k++) {
                if (sz > len - i) { *ppos = i + 1; *need = sz; return -1; }
                unsigned char t[8];
                memcpy(t, s + i, sz);
                if (swap != native_big) reverse_bytes(t, sz);
                i += sz;
                if (c == 'f') {
                    float fv;
                    memcpy(&fv, t, 4);
                    lua_pushnumber(L, (lua_Number)fv);
                } else if (c == 'd') {
                    double dv;
                    memcpy(&dv, t, 8);
                    lua_pushnumber(L, (lua_Number)dv);
                } else {
                    lua_Number nv;
                    memcpy(&nv, t, sz);
                    lua_pushnumber(L, nv);
                }
                nres++;
            }
            break;
        }
        default:
            luaL_error(L, "bytes.unpack：格式里不认识的代码 '%c'（第 %d 个字符）",
                       (c >= 0x20 && c < 0x7F) ? c : '?', (int)(f - 1 - fstart) + 1);
        }
    }
    *ppos = i + 1;
    return nres;
}

/* pos 参数：1 基，负数从尾部算，允许 len+1（空串位置）。 */
static size_t pos_arg(lua_State *L, int idx, size_t len) {
    if (lua_isnoneornil(L, idx)) return 1;
    lua_Integer v = luaL_checkinteger(L, idx);
    if (v < 0) v = (lua_Integer)len + v + 1;
    luaL_argcheck(L, v >= 1 && (size_t)v <= len + 1, idx, "位置越界");
    return (size_t)v;
}

/* unpack 的共同实现。返回值：推到栈上的结果个数（值… + 下一个位置）。 */
static int unpack_common(lua_State *L, const unsigned char *s, size_t len,
                         size_t pos, const char *f, int partial) {
    int base = lua_gettop(L);
    size_t need = 0;
    int n = unpack_run(L, s, len, &pos, f, &need);
    if (n < 0) {
        size_t have = len >= (pos - 1) ? len - (pos - 1) : 0;
        if (!partial) {
            luaL_error(L, "bytes.unpack：数据不够——从第 %zu 字节起要 %zu 字节，只剩 %zu 字节",
                       pos, need, have);
        }
        lua_settop(L, base);
        lua_pushnil(L);
        lua_pushinteger(L, (lua_Integer)need);
        return 2;
    }
    luaL_checkstack(L, 1, "bytes.unpack");
    lua_pushinteger(L, (lua_Integer)pos);
    return n + 1;
}

/* ===========================================================================
 *  六、userdata 的方法
 * =========================================================================== */

/* 往 b 里写一个值：字节数 / 字符串 / bytes / 字节表（可嵌套，深度有限）。 */
static void write_value(lua_State *L, lua_bytes *b, int idx, int depth) {
    int t = lua_type(L, idx);
    if (t == LUA_TNUMBER) {
        lua_Integer v = luaL_checkinteger(L, idx);
        luaL_argcheck(L, v >= 0 && v <= 255, idx, "字节值要在 0..255");
        unsigned char c = (unsigned char)v;
        b_append(L, b, &c, 1);
        return;
    }
    if (t == LUA_TSTRING) {
        size_t l;
        const char *s = lua_tolstring(L, idx, &l);
        b_append(L, b, s, l);
        return;
    }
    if (t == LUA_TTABLE) {
        if (depth >= BYTES_MAX_FILL) luaL_error(L, "bytes：表嵌套太深（%d 层封顶）", BYTES_MAX_FILL);
        lua_Integer n = luaL_len(L, idx);
        luaL_argcheck(L, n >= 0, idx, "表长度不合法");
        for (lua_Integer i = 1; i <= n; i++) {
            lua_rawgeti(L, idx, i);             /* idx 是正数下标，push 不会让它漂移 */
            write_value(L, b, lua_gettop(L), depth + 1);
            lua_pop(L, 1);
        }
        return;
    }
    lua_bytes *o = b_test(L, idx);
    if (o == NULL) luaL_argerror(L, idx, "要字节数、字符串、bytes 或字节表");
    b_append(L, b, o->p, o->len);
}

/* b:write(...) —— 依次追加，返回 self 以便链式拼接。 */
static int b_mt_write(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    int n = lua_gettop(L);
    for (int i = 2; i <= n; i++) write_value(L, b, i, 0);
    lua_settop(L, 1);
    return 1;
}

/* b:fromhex(s) / b:frombase64(s) —— 解码后追加，返回 self。 */
static int b_mt_fromhex(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    size_t n;
    const char *s = luaL_checklstring(L, 2, &n);
    b_add_hex(L, b, s, n);
    lua_settop(L, 1);
    return 1;
}

static int b_mt_frombase64(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    size_t n;
    const char *s = luaL_checklstring(L, 2, &n);
    b_add_b64(L, b, s, n);
    lua_settop(L, 1);
    return 1;
}

/* b:hex([opt]) —— opt 可以是 boolean（是否大写）、string（分隔符）或表
 * {upper=, sep=, width=}。 */
static int b_mt_hex(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    int upper = 0;
    const char *sep = NULL;
    size_t seplen = 0;
    size_t width = 0;

    int t = lua_type(L, 2);
    if (t == LUA_TBOOLEAN) {
        upper = lua_toboolean(L, 2);
    } else if (t == LUA_TSTRING) {
        sep = lua_tolstring(L, 2, &seplen);
    } else if (t == LUA_TTABLE) {
        lua_getfield(L, 2, "upper");
        upper = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 2, "sep");
        if (lua_type(L, -1) == LUA_TSTRING) sep = lua_tolstring(L, -1, &seplen);
        lua_pop(L, 1);
        lua_getfield(L, 2, "width");
        if (lua_isinteger(L, -1)) {
            lua_Integer w = lua_tointeger(L, -1);
            if (w > 0) width = (size_t)w;
        }
        lua_pop(L, 1);
    } else if (t != LUA_TNONE && t != LUA_TNIL) {
        luaL_argerror(L, 2, "要 boolean / 分隔符字符串 / 选项表");
    }
    b_push_hex(L, b->p, b->len, upper, sep, seplen, width);
    return 1;
}

/* b:base64([urlsafe]) */
static int b_mt_base64(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    b_push_b64(L, b->p, b->len, lua_toboolean(L, 2));
    return 1;
}

static int b_mt_str(lua_State *L) {
    b_push_str(L, b_check(L, 1));
    return 1;
}

static int b_mt_len(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)b_check(L, 1)->len);
    return 1;
}

/* b:cap() —— 当前申请到的容量。调试 / 看扩容策略用，正常脚本用不到。 */
static int b_mt_cap(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)b_check(L, 1)->cap);
    return 1;
}

/* b:reserve(n) —— 先要够 n 字节，之后连续 write 不会触发 realloc。 */
static int b_mt_reserve(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    lua_Integer n = luaL_checkinteger(L, 2);
    luaL_argcheck(L, n >= 0, 2, "容量不能是负数");
    b_reserve(L, b, (size_t)n);
    lua_settop(L, 1);
    return 1;
}

/* b:clear() —— 长度清零，容量留着。 */
static int b_mt_clear(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    b->len = 0;
    lua_settop(L, 1);
    return 1;
}

/* b:drop(n) —— 丢掉开头 n 个字节。
 *
 * 流式解帧的标准动作：unpack 出来一帧之后把已经消费掉的前缀扔掉，剩下的留给
 * 下一次。比 `buf = bytes.new(buf:slice(pos))` 少一次分配。 */
static int b_mt_drop(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    lua_Integer n = luaL_checkinteger(L, 2);
    luaL_argcheck(L, n >= 0, 2, "要丢的字节数不能是负的");
    if ((size_t)n >= b->len) {
        b->len = 0;
    } else if (n > 0) {
        memmove(b->p, b->p + n, b->len - (size_t)n);
        b->len -= (size_t)n;
    }
    lua_settop(L, 1);
    return 1;
}

/* string.sub 的位置规则：0 当 1、负数从尾部算、越界夹到区间内。 */
static size_t pos_relat(lua_Integer pos, size_t len) {
    if (pos > 0) return (size_t)pos;
    if (pos == 0) return 1;
    if (pos < -(lua_Integer)len) return 1;
    return len + (size_t)pos + 1;
}

/* b:slice([i[, j]]) —— 取一段，返回**标准字符串**（直接可以发给 serial/tx）。 */
static int b_mt_slice(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    size_t len = b->len;
    size_t i = pos_relat(luaL_optinteger(L, 2, 1), len);
    size_t j = pos_relat(luaL_optinteger(L, 3, -1), len);
    if (i < 1) i = 1;
    if (j > len) j = len;
    if (i > j) lua_pushliteral(L, "");
    else lua_pushlstring(L, (const char *)b->p + i - 1, j - i + 1);
    return 1;
}

/* b:byte([i[, j]]) —— 取字节值（数字），行为同 string.byte。 */
static int b_mt_byte(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    size_t len = b->len;
    size_t i = pos_relat(luaL_optinteger(L, 2, 1), len);
    size_t j = pos_relat(luaL_optinteger(L, 3, (lua_Integer)i), len);
    if (i < 1) i = 1;
    if (j > len) j = len;
    if (i > j) return 0;
    luaL_checkstack(L, (int)(j - i) + 1, "bytes.byte：范围太大");
    for (size_t k = i; k <= j; k++) lua_pushinteger(L, (lua_Integer)b->p[k - 1]);
    return (int)(j - i + 1);
}

/* b:set(i, v) */
static int b_mt_set(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    lua_Integer i = luaL_checkinteger(L, 2);
    lua_Integer v = luaL_checkinteger(L, 3);
    luaL_argcheck(L, i >= 1 && (size_t)i <= b->len, 2, "下标越界");
    luaL_argcheck(L, v >= 0 && v <= 255, 3, "字节值要在 0..255");
    b->p[i - 1] = (unsigned char)v;
    lua_settop(L, 1);
    return 1;
}

/* b:pack(fmt, ...) —— 追加到自身，返回 self。 */
static int b_mt_pack(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    const char *f = luaL_checkstring(L, 2);
    pack_sink sink;
    sink.b = b;
    sink.lb = NULL;
    pack_into(L, &sink, f, 3);
    lua_settop(L, 1);
    return 1;
}

/* b:unpack(fmt[, pos[, partial]]) —— 返回 值…, 下一个位置。 */
static int b_mt_unpack(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    const char *f = luaL_checkstring(L, 2);
    size_t pos = pos_arg(L, 3, b->len);
    int partial = lua_toboolean(L, 4);
    return unpack_common(L, b->p, b->len, pos, f, partial);
}

/* ===========================================================================
 *  七、元方法
 * =========================================================================== */

static int b_mt_gc(lua_State *L) {
    lua_bytes *b = b_test(L, 1);
    if (b != NULL && b->p != NULL) {
        b_realloc(L, b->p, b->cap, 0);
        b->p = NULL;
        b->cap = 0;
        b->len = 0;
    }
    return 0;
}

/* b[1] 取字节；b.hex 之类的取方法。方法在 registry 的哈希表里，rawget 一次就到。 */
static int b_mt_index(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    if (lua_type(L, 2) == LUA_TNUMBER) {
        lua_Integer idx = luaL_checkinteger(L, 2);
        if (idx < 1 || (size_t)idx > b->len)
            luaL_error(L, "bytes：下标 %lld 越界（1..%zu）", (long long)idx, b->len);
        lua_pushinteger(L, (lua_Integer)b->p[idx - 1]);
        return 1;
    }
    lua_getfield(L, LUA_REGISTRYINDEX, BYTES_METHODS);
    lua_pushvalue(L, 2);
    lua_rawget(L, -2);
    if (!lua_isnil(L, -1)) return 1;
    const char *k = lua_tostring(L, 2);
    return luaL_error(L, "bytes：没有名为 '%s' 的方法", k ? k : "?");
}

/* b[1] = 5。只认下标，别的一律报错——免得 b.len = 0 这种手滑静默生效。 */
static int b_mt_newindex(lua_State *L) {
    lua_bytes *b = b_check(L, 1);
    if (lua_type(L, 2) != LUA_TNUMBER)
        return luaL_error(L, "bytes：只能按下标写字节（如 b[1] = 0xAA）");
    lua_Integer i = luaL_checkinteger(L, 2);
    lua_Integer v = luaL_checkinteger(L, 3);
    luaL_argcheck(L, i >= 1 && (size_t)i <= b->len, 2, "下标越界");
    luaL_argcheck(L, v >= 0 && v <= 255, 3, "字节值要在 0..255");
    b->p[i - 1] = (unsigned char)v;
    return 0;
}

static int b_mt_eq(lua_State *L) {
    lua_bytes *a = b_test(L, 1);
    lua_bytes *b = b_test(L, 2);
    lua_pushboolean(L, a != NULL && b != NULL && a->len == b->len &&
                       (a->len == 0 || memcmp(a->p, b->p, a->len) == 0));
    return 1;
}

/* 拼接：两侧都可以是字符串 / 数字 / bytes，结果是一只新 bytes。 */
static void concat_side(lua_State *L, lua_bytes *out, int idx) {
    int t = lua_type(L, idx);
    if (t == LUA_TSTRING || t == LUA_TNUMBER) {
        size_t l;
        const char *s = lua_tolstring(L, idx, &l);
        b_append(L, out, s, l);
        return;
    }
    lua_bytes *o = b_test(L, idx);
    if (o == NULL) luaL_error(L, "bytes：只能和字符串 / 数字 / bytes 拼接");
    b_append(L, out, o->p, o->len);
}

static int b_mt_concat(lua_State *L) {
    lua_bytes *out = b_new(L);
    concat_side(L, out, 1);
    concat_side(L, out, 2);
    return 1;
}

/* ===========================================================================
 *  八、模块函数
 * =========================================================================== */

/* bytes.new([init]) —— init 是数字（容量）、字符串（内容）、bytes（副本）或 nil。 */
static int l_bytes_new(lua_State *L) {
    lua_bytes *b = b_new(L);
    int t = lua_type(L, 1);
    if (t == LUA_TNUMBER) {
        lua_Integer n = luaL_checkinteger(L, 1);
        luaL_argcheck(L, n >= 0, 1, "容量不能是负数");
        b_reserve(L, b, (size_t)n);
    } else if (t == LUA_TSTRING) {
        size_t l;
        const char *s = lua_tolstring(L, 1, &l);
        b_append(L, b, s, l);
    } else if (t == LUA_TUSERDATA) {
        lua_bytes *o = b_test(L, 1);
        if (o == NULL) luaL_argerror(L, 1, "要数字、字符串、bytes 或 nil");
        b_append(L, b, o->p, o->len);
    } else if (t != LUA_TNONE && t != LUA_TNIL) {
        luaL_argerror(L, 1, "要数字、字符串、bytes 或 nil");
    }
    return 1;
}

static int l_bytes_fromhex(lua_State *L) {
    size_t n;
    const char *s = luaL_checklstring(L, 1, &n);
    lua_bytes *b = b_new(L);
    b_add_hex(L, b, s, n);
    return 1;
}

static int l_bytes_frombase64(lua_State *L) {
    size_t n;
    const char *s = luaL_checklstring(L, 1, &n);
    lua_bytes *b = b_new(L);
    b_add_b64(L, b, s, n);
    return 1;
}

/* bytes.pack(fmt, ...) —— 返回字符串（一次性组帧，不需要 bytes 对象时用它）。
 * 走 luaL_Buffer：内容直接写进最终那块字符串内存，不造临时缓冲。 */
static int l_bytes_pack(lua_State *L) {
    const char *f = luaL_checkstring(L, 1);
    luaL_Buffer buf;
    luaL_buffinit(L, &buf);
    pack_sink sink;
    sink.b = NULL;
    sink.lb = &buf;
    pack_into(L, &sink, f, 2);
    luaL_pushresult(&buf);
    return 1;
}

/* bytes.unpack(s, fmt[, pos[, partial]]) */
static int l_bytes_unpack(lua_State *L) {
    size_t len;
    const char *s = luaL_checklstring(L, 1, &len);
    const char *f = luaL_checkstring(L, 2);
    size_t pos = pos_arg(L, 3, len);
    int partial = lua_toboolean(L, 4);
    return unpack_common(L, (const unsigned char *)s, len, pos, f, partial);
}

static int l_bytes_is(lua_State *L) {
    lua_pushboolean(L, b_test(L, 1) != NULL);
    return 1;
}

static const luaL_Reg bytes_module[] = {
    {"new",        l_bytes_new},
    {"fromhex",    l_bytes_fromhex},
    {"frombase64", l_bytes_frombase64},
    {"pack",       l_bytes_pack},
    {"unpack",     l_bytes_unpack},
    {"is",         l_bytes_is},
    {NULL, NULL}
};

static const luaL_Reg bytes_methods[] = {
    {"write",      b_mt_write},
    {"hex",        b_mt_hex},
    {"base64",     b_mt_base64},
    {"str",        b_mt_str},
    {"len",        b_mt_len},
    {"cap",        b_mt_cap},
    {"reserve",    b_mt_reserve},
    {"clear",      b_mt_clear},
    {"drop",       b_mt_drop},
    {"slice",      b_mt_slice},
    {"byte",       b_mt_byte},
    {"set",        b_mt_set},
    {"fromhex",    b_mt_fromhex},
    {"frombase64", b_mt_frombase64},
    {"pack",       b_mt_pack},
    {"unpack",     b_mt_unpack},
    {NULL, NULL}
};

static const luaL_Reg bytes_meta[] = {
    {"__gc",       b_mt_gc},
    {"__close",    b_mt_gc},       /* to-be-closed：提前释放，gc 时再看一眼是空的 */
    {"__len",      b_mt_len},
    {"__index",    b_mt_index},
    {"__newindex", b_mt_newindex},
    {"__tostring", b_mt_str},
    {"__eq",       b_mt_eq},
    {"__concat",   b_mt_concat},
    {NULL, NULL}
};

void lex_bytes_register(lua_ext_vm *vm) {
    lua_State *L = vm->L;

    luaL_newmetatable(L, BYTES_MT);
    luaL_setfuncs(L, bytes_meta, 0);
    /* 方法表单独放 registry：元表里只留元方法，脚本既拿不到也改不掉方法实现。 */
    lua_newtable(L);
    luaL_setfuncs(L, bytes_methods, 0);
    lua_setfield(L, LUA_REGISTRYINDEX, BYTES_METHODS);
    lua_pop(L, 1);                             /* 弹出元表（newmetatable 已把它存进 registry） */

    luaL_newlib(L, bytes_module);
    lua_setglobal(L, "bytes");
}
