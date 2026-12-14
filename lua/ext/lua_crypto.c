/** @file lua_crypto.c
 *  @brief 脚本里的 `crypto` 模块：MD5 / SHA / Base64 / AES。
 *
 *  接口说明见 lua/api/crypto.lua。这里只做一件事：把仓库里裁剪过的 mbedtls
 *  （mbedtls/ 目录）包成脚本好用的形状——**不自己再实现一遍算法**。串口脚本
 *  里算签名、校验帧、解密响应都要用到这些东西，原来 translate.lua 里那份纯 Lua
 *  MD5 + AES 只是当时没有选择（见该文件头）。
 *
 *  移植来源：**mbedtls-4.3.0**（密码学实现来自其中的 TF-PSA-Crypto 1.3.0 子模块）。
 *  mbedtls/ 下拷了哪 8 个文件、为什么这么裁、怎么升级，全写在 mbedtls/README.md。
 *
 *  ---------------------------------------------------------------------------
 *  为什么是 mbedtls 的"私有"头
 *  ---------------------------------------------------------------------------
 *  本工程用的是 mbedtls-4.3.0。从 4.0 起上游把 `mbedtls/md5.h`、`mbedtls/aes.h`
 *  这些低层 API 全删了，只留 PSA（psa_crypto_*）一套。走 PSA 要把 psa_crypto.c
 *  连同密钥槽管理、ITS 存储一起链进来，为了几个哈希多几万行不值得；crypto 的
 *  需求是"一串字节进、一串字节出"，不需要密钥对象。
 *
 *  所以这里抄的是 `tf-psa-crypto/drivers/builtin/src/` 里的底层实现，头文件在
 *  `mbedtls/private/`（上游自己也用它编 PSA 的后端）。代价是要打开上游给内部
 *  代码留的开关 `MBEDTLS_ALLOW_PRIVATE_ACCESS`——它只影响 `mbedtls_md5_context`
 *  这类结构体成员叫 `total` 还是 `private_total`，**不影响算法与 ABI**，只要
 *  mbedtls/ 下的 .c 与本文件用同一套开关编就行（它们自己经
 *  tf_psa_crypto_common.h 打开的，同一个结果）。
 *
 *  ---------------------------------------------------------------------------
 *  错误怎么报（两种，别混）
 *  ---------------------------------------------------------------------------
 *    · **调用方式错**（参数不是字符串、opts 不是表、算法名不认识）→ `luaL_error`
 *      抛错，和 bytes / regex 一致：这是脚本写错了，越早炸越好。
 *    · **数据不对**（密钥长度不是 16/24/32、密文不是 16 的倍数、PKCS7 填充坏、
 *      base64 里有脏字符）→ 返回 `nil, "中文原因"`。这类错误在"翻译接口返回了
 *      一段脏数据"时是**正常分支**，抛异常会让调用方没法优雅处理。translate.lua
 *      的 `local ct, err = ...` 就是按这个约定写的。
 *
 *  ---------------------------------------------------------------------------
 *  线程
 *  ---------------------------------------------------------------------------
 *  全部函数都在虚拟机自己的线程里跑（Lua 侧本来就没有别的入口）。mbedtls 这些
 *  底层函数只用栈上上下文，没有静态可变状态，因此不需要加锁。
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lua_ext_internal.h"

/* 上游内部开关：让 mbedtls/private 下的头声明出 mbedtls_aes_* / mbedtls_md5_*
 * 等函数。用 #ifndef 包一层，免得和 tf_psa_crypto_common.h 里的同名定义撞车
 * （MSVC 只是 C4005 警告，但没必要留）。 */
#ifndef MBEDTLS_ALLOW_PRIVATE_ACCESS
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#endif

#include "mbedtls/private/aes.h"
#include "mbedtls/private/md5.h"
#include "mbedtls/private/sha1.h"
#include "mbedtls/private/sha256.h"
#include "mbedtls/private/sha512.h"
#include "mbedtls/base64.h"

/* 配置漏了模块时，宁可在编译期炸掉，也不要在运行期"算出来一串零"。 */
#if !defined(MBEDTLS_MD5_C) || !defined(MBEDTLS_SHA1_C) || \
    !defined(MBEDTLS_SHA256_C) || !defined(MBEDTLS_SHA512_C)
#error "mbedtls 配置缺摘要模块：看 mbedtls/include/psa/crypto_config.h"
#endif
#if !defined(MBEDTLS_AES_C) || !defined(MBEDTLS_BASE64_C)
#error "mbedtls 配置缺 AES / Base64 模块：看 mbedtls/include/psa/crypto_config.h"
#endif
#if !defined(MBEDTLS_CIPHER_MODE_CBC) || !defined(MBEDTLS_CIPHER_MODE_CTR)
#error "mbedtls 配置缺 CBC / CTR 分组模式：看 mbedtls/include/psa/crypto_config.h"
#endif

#define CRYPTO_KEY_MAX  32      /* AES-256 */
#define CRYPTO_BLK      16      /* AES 分组长度 */

/* ===========================================================================
 *  一、公共小工具
 * =========================================================================== */

/* lua_pushfstring / luaL_error 只认 %s %c %d %I %f %p %U（见 lua/src/lobject.c），
 * 不认 %zu / %04x——写了不会报错，只会把后面的实参打乱成乱码。所以：
 *   · 长度类一律 %I + (lua_Integer)；
 *   · mbedtls 的错误码（负数）先自己写成 "-0x2c" 文本，再用 %s 塞进去。 */
static void cr_fmt_rc(char *buf, size_t cap, int rc) {
    unsigned v = (unsigned)(-(long)rc);
    snprintf(buf, cap, "-0x%04x", v);
}

/* 取第 idx 个参数当字节串。Lua 字符串是二进制安全的，"..." 里可以有 \0。 */
static const unsigned char *cr_bytes(lua_State *L, int idx, size_t *len) {
    const char *s = luaL_checklstring(L, idx, len);
    return (const unsigned char *)s;
}

static const char k_hex_lower[] = "0123456789abcdef";

/* 把 n 字节 push 成小写十六进制。摘要的默认输出形状。 */
static void cr_push_hex(lua_State *L, const unsigned char *p, size_t n) {
    luaL_Buffer b;
    char *out = luaL_buffinitsize(L, &b, n * 2 + 1);
    for (size_t i = 0; i < n; i++) {
        out[i * 2]     = k_hex_lower[p[i] >> 4];
        out[i * 2 + 1] = k_hex_lower[p[i] & 15];
    }
    luaL_pushresultsize(&b, n * 2);
}

/* 读 opts.raw（第 idx 个参数是表或 nil）：true = 输出原始字节而不是 hex。 */
static int cr_opt_raw(lua_State *L, int idx) {
    if (lua_isnoneornil(L, idx)) return 0;
    luaL_checktype(L, idx, LUA_TTABLE);
    lua_getfield(L, idx, "raw");
    int raw = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return raw;
}

/* 摘要结果的统一出口：raw 时 push 原始字节，否则 push hex。 */
static void cr_push_digest(lua_State *L, const unsigned char *d, size_t n, int raw) {
    if (raw) lua_pushlstring(L, (const char *)d, n);
    else     cr_push_hex(L, d, n);
}

/* ===========================================================================
 *  二、摘要：MD5 / SHA-1 / SHA-256 / SHA-512
 * ---------------------------------------------------------------------------
 *  四个算法在 mbedtls 里各有一套 init/starts/update/finish，没有统一的"一次
 *  算完"入口（那是 PSA 的 psa_hash_compute）。这里逐个包，多三十行换来不依赖
 *  PSA，值。
 *
 *  `mbedtls_sha256_starts(&ctx, 0)` / `mbedtls_sha512_starts(&ctx, 0)` 的第二个
 *  参数是"要不要 SHA-224 / SHA-384"，传 0 就是标准 256 / 512。
 * =========================================================================== */

static int cr_md5(lua_State *L) {
    size_t n;
    const unsigned char *p = cr_bytes(L, 1, &n);
    int raw = cr_opt_raw(L, 2);
    unsigned char d[16];
    mbedtls_md5_context ctx;

    mbedtls_md5_init(&ctx);
    mbedtls_md5_starts(&ctx);
    mbedtls_md5_update(&ctx, p, n);
    mbedtls_md5_finish(&ctx, d);
    mbedtls_md5_free(&ctx);

    cr_push_digest(L, d, sizeof d, raw);
    return 1;
}

static int cr_sha1(lua_State *L) {
    size_t n;
    const unsigned char *p = cr_bytes(L, 1, &n);
    int raw = cr_opt_raw(L, 2);
    unsigned char d[20];
    mbedtls_sha1_context ctx;

    mbedtls_sha1_init(&ctx);
    mbedtls_sha1_starts(&ctx);
    mbedtls_sha1_update(&ctx, p, n);
    mbedtls_sha1_finish(&ctx, d);
    mbedtls_sha1_free(&ctx);

    cr_push_digest(L, d, sizeof d, raw);
    return 1;
}

static int cr_sha256(lua_State *L) {
    size_t n;
    const unsigned char *p = cr_bytes(L, 1, &n);
    int raw = cr_opt_raw(L, 2);
    unsigned char d[32];
    mbedtls_sha256_context ctx;

    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, p, n);
    mbedtls_sha256_finish(&ctx, d);
    mbedtls_sha256_free(&ctx);

    cr_push_digest(L, d, sizeof d, raw);
    return 1;
}

static int cr_sha512(lua_State *L) {
    size_t n;
    const unsigned char *p = cr_bytes(L, 1, &n);
    int raw = cr_opt_raw(L, 2);
    unsigned char d[64];
    mbedtls_sha512_context ctx;

    mbedtls_sha512_init(&ctx);
    mbedtls_sha512_starts(&ctx, 0);
    mbedtls_sha512_update(&ctx, p, n);
    mbedtls_sha512_finish(&ctx, d);
    mbedtls_sha512_free(&ctx);

    cr_push_digest(L, d, sizeof d, raw);
    return 1;
}

/* 算法名归一化：认 "sha-256" / "sha256" / "SHA256" 这些写法。返回 0 = 不认识。 */
static int cr_hash_id(const char *name) {
    char norm[16];
    size_t k = 0;
    for (; *name && k + 1 < sizeof norm; name++) {
        char c = *name;
        if (c == '-' || c == '_' || c == ' ') continue;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        norm[k++] = c;
    }
    norm[k] = '\0';

    if (strcmp(norm, "md5") == 0)    return 1;
    if (strcmp(norm, "sha1") == 0)   return 2;
    if (strcmp(norm, "sha256") == 0) return 3;
    if (strcmp(norm, "sha512") == 0) return 4;
    return 0;
}

/* crypto.hash(name, data [, opts]) —— 算法名在运行期才知道时用这个；
 * 固定算法直接用 crypto.md5 之类，省一次查表。
 *
 * 实现上把参数摆成 (data, opts) 再转给上面四个函数，省掉四份重复的包装。 */
static int cr_hash(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    int id = cr_hash_id(name);
    if (id == 0)
        return luaL_error(L, "crypto：不认识的摘要算法 '%s'（可用 md5 / sha1 / sha256 / sha512）",
                          name);

    /* 把栈摆成 (data, opts)：rotate 把顶上的算法名转到 1 号位再削掉。 */
    lua_settop(L, 3);
    lua_rotate(L, 1, -1);
    lua_settop(L, 2);

    switch (id) {
    case 1: return cr_md5(L);
    case 2: return cr_sha1(L);
    case 3: return cr_sha256(L);
    default: return cr_sha512(L);
    }
}

/* ===========================================================================
 *  三、Base64
 * ---------------------------------------------------------------------------
 *  编码直接用 mbedtls_base64_encode，URL-safe 变体只是最后替换两个字符（和不补位）。
 *
 *  解码先自己"洗"一遍再交给 mbedtls：
 *    · mbedtls 的解码器只认标准字母表、不做容错——而串口 / HTTP 里拿到的 base64
 *      常带换行（PEM、多行配置），URL-safe 变体（- _）也常见。清洗规则：跳过
 *      空白与 '='，把 - _ 换成 + /。
 *    · 脏字符**不静默吞**：报出位置（第几个字符），跟 bytes 模块的口径一致。
 *    · 长度不对（末尾落单一个字符 = 6 位凑不满一字节）也报错，不猜。
 * =========================================================================== */

static int cr_b64_encode(lua_State *L) {
    size_t n = 0, olen = 0;
    const unsigned char *p = cr_bytes(L, 1, &n);
    int urlsafe = 0, nopad = 0;

    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_getfield(L, 2, "urlsafe");
        urlsafe = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 2, "nopad");
        nopad = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }

    size_t cap = (n / 3 + 1) * 4 + 4;    /* 上界：每 3 字节 4 字符 + 补位 + 结尾 */
    char *out = (char *)malloc(cap);
    if (out == NULL) return luaL_error(L, "crypto：内存不足（base64 编码 %I 字节）", (lua_Integer)n);

    int rc = mbedtls_base64_encode((unsigned char *)out, cap, &olen, p, n);
    if (rc != 0) {
        free(out);
        char code[16];
        cr_fmt_rc(code, sizeof code, rc);
        return luaL_error(L, "crypto：base64 编码失败（mbedtls %s）", code);
    }

    size_t len = olen;
    if (urlsafe) {
        for (size_t i = 0; i < len; i++) {
            if (out[i] == '+') out[i] = '-';
            else if (out[i] == '/') out[i] = '_';
        }
    }
    if (nopad) {                         /* 与 urlsafe 独立：两个开关各管一件事 */
        while (len > 0 && out[len - 1] == '=') len--;
    }
    lua_pushlstring(L, out, len);
    free(out);
    return 1;
}

/* 把 s 洗成 mbedtls 认的标准 base64，写进 tmp（容量 >= n + 4）。
 * 返回清洗后的长度；碰到脏字符返回 SIZE_MAX 并把位置（1 起）写进 *bad。
 *
 * 两处必须自己补：
 *   · **`=` 全部丢掉再重新补**。mbedtls 的 mbedtls_base64_decode 见到不带补位
 *     的串（长度不是 4 的倍数）直接报 BUFFER/INVALID，而 URL-safe 的 JWT、
 *     手工截掉的串都是不带补位的。清洗时把 '=' 当分隔跳过，末尾按 4 的余数补回。
 *   · 余数 1（只剩 6 位）是**真错**，不是少补位，报告给调用方。 */
#define CR_B64_BAD ((size_t)-1)

static size_t cr_b64_clean(const unsigned char *s, size_t n, unsigned char *tmp, size_t *bad) {
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        int c = s[i];
        if (c == '=' || c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
        else if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '+' || c == '/')) {
            *bad = i + 1;
            return CR_B64_BAD;
        }
        tmp[k++] = (unsigned char)c;
    }
    if (k % 4 == 1) {                    /* 6 位落单，凑不满一个字节 */
        *bad = 0;                        /* 0 = 不是脏字符，是长度问题 */
        return CR_B64_BAD;
    }
    while (k % 4 != 0) tmp[k++] = '=';
    return k;
}

static int cr_b64_decode(lua_State *L) {
    size_t n = 0, bad = 0;
    const unsigned char *p = cr_bytes(L, 1, &n);
    if (n == 0) { lua_pushliteral(L, ""); return 1; }

    unsigned char *clean = (unsigned char *)malloc(n + 4);
    if (clean == NULL) return luaL_error(L, "crypto：内存不足（base64 解码 %I 字节）", (lua_Integer)n);

    size_t cn = cr_b64_clean(p, n, clean, &bad);
    if (cn == CR_B64_BAD) {
        free(clean);
        lua_pushnil(L);
        if (bad == 0) {
            lua_pushliteral(L, "base64 长度不合法（末尾多出一个字符）");
        } else {
            int c = (int)p[bad - 1];
            lua_pushfstring(L, "base64 里有非法字符 '%c'（第 %I 个字符）",
                            (c >= 0x20 && c < 0x7F) ? c : '?', (lua_Integer)bad);
        }
        return 2;
    }

    size_t cap = cn / 4 * 3 + 3, olen = 0;
    unsigned char *out = (unsigned char *)malloc(cap);
    if (out == NULL) {
        free(clean);
        return luaL_error(L, "crypto：内存不足（base64 解码 %I 字节）", (lua_Integer)n);
    }

    int rc = mbedtls_base64_decode(out, cap, &olen, clean, cn);
    free(clean);
    if (rc != 0) {
        free(out);
        lua_pushnil(L);
        char code[16];
        cr_fmt_rc(code, sizeof code, rc);
        lua_pushfstring(L, "base64 解码失败（mbedtls %s）", code);
        return 2;
    }

    lua_pushlstring(L, (const char *)out, olen);
    free(out);
    return 1;
}

/* ===========================================================================
 *  四、AES
 * ---------------------------------------------------------------------------
 *  只包"一次性加解密一段字节"，不暴露上下文对象（脚本里没有超长流要反复喂，
 *  真有的话切块调用也够）。
 *
 *  模式：
 *    · ECB / CBC 是分组模式，长度必须 16 的倍数；默认 PKCS7 补 / 去填充（和
 *      translate.lua 原来那份纯 Lua 实现、以及 Python 的 `if_padding=True` 一致）。
 *      padding = "none" 时要求调用方自己对齐。
 *    · CTR / CFB / OFB 是流模式，**不补填充**（补了对端也不会去），长度随意，
 *      但要 16 字节 IV。
 *
 *  密钥 16 / 24 / 32 字节 = AES-128 / 192 / 256，IV 一律 16 字节。
 *
 *  **流模式的密钥表用 setkey_enc，即使在做解密**：CTR / CFB / OFB 都是"用加密
 *  方向的密钥表异或"，mbedtls 的文档也明确要求这样；用 setkey_dec 会得到完全
 *  对不上的结果，且不报错——这是最容易踩的坑。
 *
 *  解密出的明文在返回前做 PKCS7 校验：末字节 n 必须在 1..16 且最后 n 字节都是 n。
 *  不合法返回 nil, "PKCS7 填充不合法" —— 密钥错时这是第一道能看出来的信号，
 *  比返回一段乱码好。
 * =========================================================================== */

enum { CR_AES_ECB = 0, CR_AES_CBC, CR_AES_CTR, CR_AES_CFB, CR_AES_OFB };
enum { CR_PAD_NONE = 0, CR_PAD_PKCS7 };

typedef struct cr_aes_opts {
    int mode;
    int pad;
    unsigned char iv[CRYPTO_BLK];        /* 拷一份：mbedtls 会就地改 IV */
} cr_aes_opts;

/* 读第 idx 个参数里的 opts。返回 NULL 表示没问题，否则是错误文本（交给 nil,err）。 */
static const char *cr_aes_read_opts(lua_State *L, int idx, cr_aes_opts *o) {
    memset(o, 0, sizeof *o);
    o->mode = CR_AES_ECB;
    o->pad = CR_PAD_PKCS7;

    if (lua_isnoneornil(L, idx)) return NULL;
    if (!lua_istable(L, idx)) return "opts 必须是表（{mode=, iv=, padding=}）";

    lua_getfield(L, idx, "mode");
    if (!lua_isnil(L, -1)) {
        const char *m = luaL_checkstring(L, -1);
        if (strcmp(m, "ecb") == 0 || strcmp(m, "ECB") == 0)      o->mode = CR_AES_ECB;
        else if (strcmp(m, "cbc") == 0 || strcmp(m, "CBC") == 0) o->mode = CR_AES_CBC;
        else if (strcmp(m, "ctr") == 0 || strcmp(m, "CTR") == 0) o->mode = CR_AES_CTR;
        else if (strcmp(m, "cfb") == 0 || strcmp(m, "CFB") == 0) o->mode = CR_AES_CFB;
        else if (strcmp(m, "ofb") == 0 || strcmp(m, "OFB") == 0) o->mode = CR_AES_OFB;
        else {
            lua_pop(L, 1);
            return "mode 只认 ecb / cbc / ctr / cfb / ofb";
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "padding");
    if (!lua_isnil(L, -1)) {
        const char *p = luaL_checkstring(L, -1);
        if (strcmp(p, "pkcs7") == 0 || strcmp(p, "PKCS7") == 0) o->pad = CR_PAD_PKCS7;
        else if (strcmp(p, "none") == 0 || strcmp(p, "NONE") == 0) o->pad = CR_PAD_NONE;
        else {
            lua_pop(L, 1);
            return "padding 只认 pkcs7 / none";
        }
    }
    lua_pop(L, 1);

    if (o->mode != CR_AES_ECB) {         /* 其余模式都要 IV；ECB 给了也不用 */
        lua_getfield(L, idx, "iv");
        if (!lua_isstring(L, -1)) {
            lua_pop(L, 1);
            return "这个模式要 opts.iv（16 字节）";
        }
        size_t ivlen = 0;
        const char *iv = lua_tolstring(L, -1, &ivlen);
        if (ivlen != CRYPTO_BLK) {
            lua_pop(L, 1);
            return "opts.iv 必须是 16 字节";
        }
        memcpy(o->iv, iv, CRYPTO_BLK);
        lua_pop(L, 1);
    }

    /* 流模式不补填充：这是算法语义，不是调用方选项，直接按 none 处理——
     * 免得脚本写了 padding="pkcs7" 却以为对端会去掉。 */
    if (o->mode == CR_AES_CTR || o->mode == CR_AES_CFB || o->mode == CR_AES_OFB)
        o->pad = CR_PAD_NONE;

    return NULL;
}

/* 做 PKCS7 填充，返回 malloc 的缓冲（长度 *outlen），失败返回 NULL。 */
static unsigned char *cr_pkcs7_pad(const unsigned char *in, size_t n, size_t *outlen) {
    size_t cap = (n / CRYPTO_BLK + 1) * CRYPTO_BLK;   /* 满块时也要多补一整块 */
    unsigned char *out = (unsigned char *)malloc(cap);
    if (out == NULL) return NULL;
    if (n) memcpy(out, in, n);
    unsigned char pad = (unsigned char)(cap - n);
    memset(out + n, pad, pad);
    *outlen = cap;
    return out;
}

/* 校验并去掉 PKCS7 填充。返回去掉后的长度；0 表示填充不合法。 */
static size_t cr_pkcs7_strip(const unsigned char *p, size_t n) {
    if (n == 0 || n % CRYPTO_BLK != 0) return 0;
    unsigned char pad = p[n - 1];
    if (pad == 0 || pad > CRYPTO_BLK) return 0;
    for (size_t i = n - pad; i < n; i++)
        if (p[i] != pad) return 0;
    return n - pad;
}

static void cr_push_nil_err(lua_State *L, const char *msg) {
    lua_pushnil(L);
    lua_pushstring(L, msg);
}

/* 加密 / 解密的唯一路径：enc=1 加密，0 解密。 */
static int cr_aes_crypt(lua_State *L, int enc) {
    size_t n = 0, klen = 0;
    const unsigned char *p = cr_bytes(L, 1, &n);     /* data */
    const unsigned char *key = cr_bytes(L, 2, &klen);

    if (klen != 16 && klen != 24 && klen != 32) {
        lua_pushnil(L);
        lua_pushfstring(L, "AES 密钥必须是 16 / 24 / 32 字节（现在是 %I）", (lua_Integer)klen);
        return 2;
    }

    cr_aes_opts o;
    const char *oerr = cr_aes_read_opts(L, 3, &o);
    if (oerr) { cr_push_nil_err(L, oerr); return 2; }

    int is_block = (o.mode == CR_AES_ECB || o.mode == CR_AES_CBC);
    if (is_block && o.pad == CR_PAD_NONE && n % CRYPTO_BLK != 0) {
        lua_pushnil(L);
        lua_pushfstring(L, "%s 不补填充时长度必须是 16 的倍数（现在是 %I）",
                        o.mode == CR_AES_ECB ? "ECB" : "CBC", (lua_Integer)n);
        return 2;
    }

    /* 输入先搬一份：填充要改、mbedtls 的 in/out 也允许同一块但语义上分开更清楚。 */
    size_t inlen = n;
    unsigned char *in = NULL;
    if (is_block && enc && o.pad == CR_PAD_PKCS7) {
        in = cr_pkcs7_pad(p, n, &inlen);
    } else if (n > 0) {
        in = (unsigned char *)malloc(n);
        if (in) memcpy(in, p, n);
    }
    if (n > 0 && in == NULL) return luaL_error(L, "crypto：内存不足（AES 输入 %I 字节）", (lua_Integer)n);

    size_t outcap = inlen;
    unsigned char *out = (unsigned char *)malloc(outcap > 0 ? outcap : 1);
    if (out == NULL) {
        free(in);
        return luaL_error(L, "crypto：内存不足（AES 输出 %I 字节）", (lua_Integer)outcap);
    }

    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);

    /* 流模式的密钥表一律用"加密"方向（见本节注释），分组模式按方向取。 */
    int rc = (!is_block || enc)
             ? mbedtls_aes_setkey_enc(&ctx, key, (unsigned int)(klen * 8))
             : mbedtls_aes_setkey_dec(&ctx, key, (unsigned int)(klen * 8));
    if (rc != 0) {
        mbedtls_aes_free(&ctx);
        free(in);
        free(out);
        lua_pushnil(L);
        char code[16];
        cr_fmt_rc(code, sizeof code, rc);
        lua_pushfstring(L, "AES 设置密钥失败（mbedtls %s）", code);
        return 2;
    }

    unsigned char iv[CRYPTO_BLK];        /* 每次都从原值开始：mbedtls 会改它 */
    memcpy(iv, o.iv, CRYPTO_BLK);

    if (o.mode == CR_AES_ECB) {
        for (size_t off = 0; off < inlen; off += CRYPTO_BLK) {
            rc = mbedtls_aes_crypt_ecb(&ctx, enc ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                       in + off, out + off);
            if (rc != 0) break;
        }
    } else if (o.mode == CR_AES_CBC) {
        rc = mbedtls_aes_crypt_cbc(&ctx, enc ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                   inlen, iv, in, out);
    } else {
        size_t off = 0;
        unsigned char nonce[CRYPTO_BLK], stream[CRYPTO_BLK];
        memcpy(nonce, o.iv, CRYPTO_BLK);
        memset(stream, 0, sizeof stream);
        if (o.mode == CR_AES_CTR) {
            rc = mbedtls_aes_crypt_ctr(&ctx, inlen, &off, nonce, stream, in, out);
        } else if (o.mode == CR_AES_CFB) {
            rc = mbedtls_aes_crypt_cfb128(&ctx, enc ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                          inlen, &off, nonce, in, out);
        } else {
            rc = mbedtls_aes_crypt_ofb(&ctx, inlen, &off, nonce, in, out);
        }
    }
    mbedtls_aes_free(&ctx);
    free(in);

    if (rc != 0) {
        free(out);
        lua_pushnil(L);
        char code[16];
        cr_fmt_rc(code, sizeof code, rc);
        lua_pushfstring(L, "AES 计算失败（mbedtls %s）", code);
        return 2;
    }

    size_t outlen = inlen;
    if (!enc && is_block && o.pad == CR_PAD_PKCS7) {
        outlen = cr_pkcs7_strip(out, inlen);
        if (outlen == 0) {
            free(out);
            lua_pushnil(L);
            lua_pushliteral(L, "PKCS7 填充不合法（密钥对不对？）");
            return 2;
        }
    }

    lua_pushlstring(L, (const char *)out, outlen);
    free(out);
    return 1;
}

static int cr_aes_encrypt(lua_State *L) { return cr_aes_crypt(L, 1); }
static int cr_aes_decrypt(lua_State *L) { return cr_aes_crypt(L, 0); }

/* ===========================================================================
 *  五、注册
 * =========================================================================== */

static const luaL_Reg crypto_module[] = {
    {"md5",            cr_md5},
    {"sha1",           cr_sha1},
    {"sha256",         cr_sha256},
    {"sha512",         cr_sha512},
    {"hash",           cr_hash},
    {"base64_encode",  cr_b64_encode},
    {"base64_decode",  cr_b64_decode},
    {"aes_encrypt",    cr_aes_encrypt},
    {"aes_decrypt",    cr_aes_decrypt},
    {NULL, NULL}
};

void lex_crypto_register(lua_ext_vm *vm) {
    lua_State *L = vm->L;
    luaL_newlib(L, crypto_module);
    lua_setglobal(L, "crypto");
}
