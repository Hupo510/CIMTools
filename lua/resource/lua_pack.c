/* ============================================================================
 *  lua_pack.c —— 内嵌 script 资源包（api 接口说明 + examples 示例 + plugins）
 * ----------------------------------------------------------------------------
 *  exe 里带着一份压缩包（assets/lua.pak，由 make_pack.py 生成，app.rc 以
 *  `LUA_PACK RCDATA "lua.pak"` 声明成资源），启动时同步到
 *  %LOCALAPPDATA%\CIMTools\script\。同步是**按文件比对**的，不是全量覆盖：
 *
 *      文件不存在             → 写入
 *      内容与包里一致         → 不动（连修改时间都不改）
 *      内容是上次部署的旧版本 → 覆盖成新版
 *      内容被用户改过         → 保留用户的，不再覆盖
 *      清单里有但包里已没有   → 上次部署且用户没改过的旧文件顺手删除（例如插件
 *                               移动/改名留下的旧副本）；用户改过的不动
 *
 *  怎么认出"上次部署的旧版本"：script\.lua-pack.txt 记着每个文件上次部署时
 *  的 FNV-1a 哈希。当前盘上的哈希 == 记录值 → 说明用户没动过，可以安全升级；
 *  不相等 → 用户改过，写盘会把他的改动吃掉，所以只在记录里更新成"用户版本"。
 *  记录文件以 '.' 开头，脚本扫描本来就会跳过点文件，不会出现在选择器里。
 *
 *  资源包格式见 make_pack.py 的说明；解压缩用 CUI 内嵌字体同一个解码器
 *  （cui_inflate_raw），不再引第三方库。
 *
 *  取资源用 Win32 的 FindResource 三连（FindResource → SizeofResource →
 *  LoadResource → LockResource），不生成"unsigned char 大数组"的 .c：改一次脚本
 *  就是几万行 diff 的日子结束了，二进制也省掉 C 源码级别的膨胀。资源数据在 exe
 *  映像里，不需要释放（LoadResource 的 HGLOBAL 不是真内存句柄）。
 * ==========================================================================*/

#include <windows.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lua_pack.h"
#include "appconfig.h"
#include "cui/cui.h"

/* 资源名与类型：必须与 assets/app.rc 里那条 RCDATA 一致（rc.exe 会把字符串名
 * 统一成大写存储，查找本身也不区分大小写，这里按习惯写大写）。 */
#define PACK_RES_NAME   L"LUA_PACK"
#define PACK_RES_TYPE   MAKEINTRESOURCEW(10)     /* RT_RCDATA */

#define PACK_MAGIC       "LUAPACK\n"
#define PACK_HEAD        16u          /* 魔数 8 + total_raw 4 + count 4 */
#define PACK_MAX_ENTRIES 512u
#define PACK_MAX_FILE    (4u * 1024u * 1024u)   /* 单条解压上限：资源包只放脚本 */
#define PACK_MAX_REL     192
#define MANIFEST_NAME    L".lua-pack.txt"
/* 旧版本的清单名。改名后第一次启动时把老清单搬过来，否则"没有记录"会被当成
 * 头一次部署，把用户改过的脚本覆盖掉。 */
#define MANIFEST_OLD     L".cimtools-pack.txt"

/* ------------------------------------------------------------------------ */
/* 小工具                                                                    */
/* ------------------------------------------------------------------------ */

static unsigned pk_rd16(const unsigned char *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static unsigned pk_rd32(const unsigned char *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

/* FNV-1a 64：只用来判"内容和上次部署的一样不一样"，不需要密码学强度。 */
static unsigned long long pk_hash(const void *p, size_t n) {
    const unsigned char *b = (const unsigned char *)p;
    unsigned long long h = 0xcbf29ce484222325ull;
    while (n--) { h ^= *b++; h *= 1099511628211ull; }
    return h;
}

/* 读整个文件。文件不存在返回 NULL；空文件返回一块 1 字节的缓冲、*len = 0
 * （"存在但为空"和"不存在"必须区分：前者不该被当成缺失而重写）。 */
static unsigned char *pk_read(const wchar_t *path, size_t *len) {
    HANDLE h;
    LARGE_INTEGER sz;
    DWORD got = 0;
    unsigned char *buf;

    *len = 0;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(h);
        return NULL;
    }
    buf = (unsigned char *)malloc((size_t)sz.QuadPart ? (size_t)sz.QuadPart : 1);
    if (!buf) { CloseHandle(h); return NULL; }
    if (sz.QuadPart && !ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL)) {
        free(buf);
        CloseHandle(h);
        return NULL;
    }
    CloseHandle(h);
    *len = got;
    return buf;
}

static bool pk_write(const wchar_t *path, const void *data, size_t len) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD put = 0;
    if (h == INVALID_HANDLE_VALUE) return false;
    if (len && !WriteFile(h, data, (DWORD)len, &put, NULL)) { CloseHandle(h); return false; }
    CloseHandle(h);
    return put == (DWORD)len || len == 0;
}

/* 脚本根目录（%LOCALAPPDATA%\CIMTools\script），不含结尾反斜杠。 */
static bool pk_dir(wchar_t *out, size_t cap) {
    const wchar_t *base = cim_config_dir_w();
    if (!base || !base[0]) return false;
    if (_snwprintf(out, cap, L"%ls\\script", base) < 0) return false;
    out[cap - 1] = 0;
    return true;
}

/* 逐级建目录。rel 用 '\' 分隔，可以带子目录（api\sys.lua）。 */
static void pk_mkdirs(const wchar_t *base, const wchar_t *rel) {
    wchar_t buf[MAX_PATH * 2];
    size_t n;

    if (_snwprintf(buf, MAX_PATH * 2, L"%ls", base) < 0) return;
    CreateDirectoryW(buf, NULL);
    if (!rel || !rel[0]) return;
    n = wcslen(buf);
    /* base 不带结尾反斜杠，rel 是"api\sys.lua"这种相对路径：先把分隔符补上，
     * 否则第一段会直接粘在 base 后面（scriptapi）。 */
    if (n + 1 >= MAX_PATH * 2) return;
    buf[n++] = L'\\';
    /* 边拼边建：每遇到一个分隔符，此时 buf 正好是"到这一段为止"的目录，
     * 先建它再往下拼。最后一个分隔符之后是文件名，不建。 */
    for (const wchar_t *p = rel; *p; p++) {
        if (*p == L'\\') {
            buf[n] = 0;
            CreateDirectoryW(buf, NULL);
        }
        if (n + 1 >= MAX_PATH * 2) return;
        buf[n++] = *p;
    }
    buf[n] = 0;
}

/* 相对路径只允许 "a/b/c.lua" 这种形式：拒绝绝对路径、'..'、盘符与反斜杠，
 * 免得一个坏资源包把文件写到 script 目录外面去。 */
static bool pk_rel_ok(const char *rel) {
    if (!rel[0] || rel[0] == '/' || rel[0] == '\\') return false;
    if (rel[0] == '.' && (rel[1] == '.' || rel[1] == '/')) return false;
    if (strstr(rel, "..")) return false;
    if (strchr(rel, ':') || strchr(rel, '\\')) return false;
    return true;
}

/* UTF-8 相对路径（'/'）→ 宽字符（'\'）。 */
static bool pk_wide(const char *rel, wchar_t *out, size_t cap) {
    wchar_t tmp[PACK_MAX_REL];
    if (!MultiByteToWideChar(CP_UTF8, 0, rel, -1, tmp, PACK_MAX_REL)) return false;
    for (wchar_t *p = tmp; *p; p++) if (*p == L'/') *p = L'\\';
    if (wcslen(tmp) >= cap) return false;
    wcscpy(out, tmp);
    return true;
}

/* ------------------------------------------------------------------------ */
/* 部署清单（上次部署时每个文件的哈希）                                       */
/* ------------------------------------------------------------------------ */

typedef struct pk_rec {
    char rel[PACK_MAX_REL];
    unsigned long long hash;
    bool keep;                 /* true = 盘上这份是用户改过的，别再覆盖 */
    bool seen;                 /* 本次资源包里还有这个文件 */
} pk_rec;

static pk_rec *pk_rec_find(pk_rec *recs, int n, const char *rel) {
    for (int i = 0; i < n; i++) if (!strcmp(recs[i].rel, rel)) return &recs[i];
    return NULL;
}

/* 清单是纯文本，一行一条：`<16 位十六进制> <d|k> <相对路径>`。
 * 坏行直接跳过——清单只是优化，丢了最多多写一次文件，不能让启动失败。 */
static int pk_rec_parse(const char *text, size_t len, pk_rec *recs, int cap) {
    int n = 0;
    size_t i = 0;
    while (i < len && n < cap) {
        size_t j = i;
        while (j < len && text[j] != '\n') j++;
        if (j > i) {
            unsigned long long h = 0;
            char rel[PACK_MAX_REL];
            rel[0] = 0;
            /* 格式固定：16 位哈希 + 空格 + d/k + 空格 + 相对路径 */
            if (j - i > 19 && text[i + 16] == ' ' && text[i + 18] == ' ' &&
                (text[i + 17] == 'd' || text[i + 17] == 'k')) {
                int ok = 1;
                for (int k = 0; k < 16; k++) {
                    char c = text[i + k];
                    h <<= 4;
                    if (c >= '0' && c <= '9') h |= (unsigned long long)(c - '0');
                    else if (c >= 'a' && c <= 'f') h |= (unsigned long long)(c - 'a' + 10);
                    else { ok = 0; break; }
                }
                if (ok) {
                    size_t p = i + 19;
                    size_t rn = j - p;
                    if (rn && rn < PACK_MAX_REL) {
                        memcpy(rel, text + p, rn);
                        rel[rn] = 0;
                        if (pk_rel_ok(rel)) {
                            snprintf(recs[n].rel, sizeof recs[n].rel, "%s", rel);
                            recs[n].hash = h;
                            recs[n].keep = (text[i + 17] == 'k');
                            recs[n].seen = false;
                            n++;
                        }
                    }
                }
            }
        }
        i = j + 1;
    }
    return n;
}

static int pk_rec_cmp(const void *a, const void *b) {
    return strcmp(((const pk_rec *)a)->rel, ((const pk_rec *)b)->rel);
}

/* 由记录数组生成清单文本；返回 malloc 的字符串（NUL 结尾），*len 不含结尾 0。 */
static char *pk_rec_text(pk_rec *recs, int n, size_t *len) {
    size_t cap = (size_t)n * (16 + 1 + 1 + 1 + PACK_MAX_REL + 1) + 1;
    char *out = (char *)malloc(cap);
    size_t o = 0;
    if (!out) { *len = 0; return NULL; }
    qsort(recs, (size_t)n, sizeof *recs, pk_rec_cmp);
    for (int i = 0; i < n; i++) {
        o += (size_t)snprintf(out + o, cap - o, "%016llx %c %s\n",
                              recs[i].hash, recs[i].keep ? 'k' : 'd', recs[i].rel);
    }
    *len = o;
    return out;
}

/* ------------------------------------------------------------------------ */
/* 部署                                                                      */
/* ------------------------------------------------------------------------ */

/* 从 exe 自己的资源段取出 assets/lua.pak 的原始字节（不解压、不拷贝）。
 * 数据生命周期 = 模块生命周期，指针别 free。找不到（打包/声明漏了）返回 NULL，
 * 调用方一律当"资源不可用"降级处理，不影响启动。 */
static const unsigned char *pk_resource(size_t *len) {
    HMODULE mod = GetModuleHandleW(NULL);
    HRSRC res;
    DWORD size;
    HGLOBAL handle;
    const void *data;

    *len = 0;
    if (mod == NULL) return NULL;
    res = FindResourceW(mod, PACK_RES_NAME, PACK_RES_TYPE);
    if (res == NULL) return NULL;
    size = SizeofResource(mod, res);
    if (size == 0) return NULL;
    handle = LoadResource(mod, res);
    if (handle == NULL) return NULL;
    data = LockResource(handle);
    if (data == NULL) return NULL;
    *len = (size_t)size;
    return (const unsigned char *)data;
}

int lua_pack_deploy(void) {
    const unsigned char *p;
    size_t left = 0;
    unsigned total, count;
    wchar_t base[MAX_PATH], mpath[MAX_PATH];
    unsigned char *old_text = NULL;
    size_t old_len = 0;
    pk_rec *recs = NULL;
    int nrecs = 0, wrote = 0;
    unsigned raw_total = 0;

    p = pk_resource(&left);
    if (p == NULL) return -1;
    if (left < PACK_HEAD || memcmp(p, PACK_MAGIC, 8)) return -1;
    total = pk_rd32(p + 8);
    count = pk_rd32(p + 12);
    if (count > PACK_MAX_ENTRIES) return -1;
    p += PACK_HEAD;
    left -= PACK_HEAD;
    (void)total;

    if (!pk_dir(base, MAX_PATH)) return -1;
    pk_mkdirs(base, L"");

    /* 清单：旧记录（最多 PACK_MAX_ENTRIES）+ 本次包里的新记录；解析失败的旧记录丢掉即可 */
    recs = (pk_rec *)calloc((size_t)PACK_MAX_ENTRIES + count + 2, sizeof *recs);
    if (!recs) return -1;
    if (_snwprintf(mpath, MAX_PATH, L"%ls\\%ls", base, MANIFEST_NAME) < 0) mpath[0] = 0;
    if (mpath[0]) {
        old_text = pk_read(mpath, &old_len);
        if (!old_text) {                      /* 新名字没有：看看老名字还在不在 */
            wchar_t opath[MAX_PATH];
            if (_snwprintf(opath, MAX_PATH, L"%ls\\%ls", base, MANIFEST_OLD) > 0) {
                old_text = pk_read(opath, &old_len);
                if (old_text) {               /* 搬到新名字，内容原样（哈希都还认得） */
                    pk_write(mpath, old_text, old_len);
                    DeleteFileW(opath);
                }
            }
        }
        if (old_text) nrecs = pk_rec_parse((const char *)old_text, old_len, recs, PACK_MAX_ENTRIES);
    }

    for (unsigned i = 0; i < count; i++) {
        unsigned nlen, rlen, clen;
        const unsigned char *name;
        char rel[PACK_MAX_REL + 1];
        wchar_t wrel[PACK_MAX_REL], path[MAX_PATH * 2];
        unsigned char *raw = NULL, *disk = NULL;
        size_t dlen = 0;
        unsigned long long nh, dh = 0;
        bool have_disk = false, do_write = false;
        pk_rec *r;

        if (left < 2) break;
        nlen = pk_rd16(p); p += 2; left -= 2;
        if (!nlen || nlen > PACK_MAX_REL || left < (size_t)nlen + 8) break;
        name = p; p += nlen; left -= nlen;
        rlen = pk_rd32(p); p += 4;
        clen = pk_rd32(p); p += 4;
        if (left < clen || rlen > PACK_MAX_FILE) break;
        memcpy(rel, name, nlen);
        rel[nlen] = 0;
        if (!pk_rel_ok(rel)) { p += clen; left -= clen; continue; }
        {
            pk_rec *rr = pk_rec_find(recs, nrecs, rel);
            if (rr) rr->seen = true;          /* 包里有这个名字：不能当作过期旧文件删掉 */
        }

        raw = (unsigned char *)malloc(rlen ? rlen : 1);
        if (!raw) { p += clen; left -= clen; continue; }
        if (rlen && cui_inflate_raw(p, clen, raw, rlen) != rlen) {
            free(raw);
            p += clen; left -= clen;
            continue;                         /* 这一条坏了：跳过，别的照装 */
        }
        p += clen; left -= clen;
        raw_total += rlen;

        if (!pk_wide(rel, wrel, PACK_MAX_REL)) { free(raw); continue; }
        if (_snwprintf(path, MAX_PATH * 2, L"%ls\\%ls", base, wrel) < 0) { free(raw); continue; }

        nh = pk_hash(raw, rlen);
        disk = pk_read(path, &dlen);
        if (disk) { have_disk = true; dh = pk_hash(disk, dlen); }
        r = pk_rec_find(recs, nrecs, rel);
        if (r) r->seen = true;

        if (!have_disk) {
            do_write = true;                  /* 没有：装一份 */
        } else if (dh == nh) {
            do_write = false;                 /* 已经是最新的：连修改时间都不动 */
        } else if (!r) {
            do_write = true;                  /* 头一次部署：以包为准 */
        } else if (!r->keep && r->hash == dh) {
            do_write = true;                  /* 上次部署的旧版，用户没动过：升级 */
        } else {
            do_write = false;                 /* 用户改过：保留 */
        }

        bool wrote_ok = false;
        if (do_write) {
            pk_mkdirs(base, wrel);
            wrote_ok = pk_write(path, raw, rlen);
            if (wrote_ok) wrote++;
        }

        /* 记录"当前盘上这份被认可的内容"：
         *   · 写成功 / 本来就与包一致 → 包里的版本（d），下次可以继续升级；
         *   · 压根没写（用户版本）    → 盘上的版本（k），以后也别覆盖；
         *   · 想写但失败了            → 记录不动，下次启动再试。 */
        bool rec_pack = wrote_ok || (have_disk && dh == nh);
        bool rec_disk = !rec_pack && have_disk && !do_write;
        if (rec_pack || rec_disk) {
            if (!r && nrecs < (int)PACK_MAX_ENTRIES + (int)count + 1) {
                r = &recs[nrecs++];
                memset(r, 0, sizeof *r);
                snprintf(r->rel, sizeof r->rel, "%s", rel);
                r->seen = true;
            }
            if (r) {
                r->hash = rec_pack ? nh : dh;
                r->keep = !rec_pack;
            }
        }

        free(raw);
        free(disk);
    }

    /* 包里已经没有的旧记录（例如插件被移动/改名）：如果盘上还是上次部署的
     * 内容（用户没改过），就顺手删掉旧副本并从清单里去掉，免得扫描出重名插件；
     * 用户改过的保留，记录也一并去掉，以后不再碰它。 */
    {
        int kept = 0;
        for (int i = 0; i < nrecs; i++) {
            pk_rec *r = &recs[i];
            if (r->seen) {
                if (kept != i) recs[kept] = *r;
                kept++;
                continue;
            }
            if (r->keep) continue;
            wchar_t wrel[PACK_MAX_REL], path[MAX_PATH * 2];
            if (!pk_wide(r->rel, wrel, PACK_MAX_REL)) continue;
            if (_snwprintf(path, MAX_PATH * 2, L"%ls\\%ls", base, wrel) < 0) continue;
            path[MAX_PATH * 2 - 1] = 0;
            size_t dlen = 0;
            unsigned char *disk = pk_read(path, &dlen);
            if (!disk) continue;                 /* 盘上已经没有了：丢掉记录 */
            unsigned long long dh = pk_hash(disk, dlen);
            free(disk);
            if (dh != r->hash) continue;         /* 用户改过：保留文件，丢掉记录 */
            if (!DeleteFileW(path)) {            /* 删失败：留着记录下次再试 */
                if (kept != i) recs[kept] = *r;
                kept++;
            }
        }
        nrecs = kept;
    }

    /* 清单只在真的变了时写盘；顺序排过，比较就是逐字节 memcmp */
    if (mpath[0]) {
        size_t nlen = 0;
        char *ntext = pk_rec_text(recs, nrecs, &nlen);
        if (ntext && (nlen != old_len || !old_text || memcmp(ntext, old_text, nlen)))
            pk_write(mpath, ntext, nlen);
        free(ntext);
    }
    free(old_text);
    free(recs);

    if (wrote) {
        char msg[128];
        snprintf(msg, sizeof msg, "lua 脚本资源已更新 %d 个文件（共 %u 字节）\n", wrote, raw_total);
        OutputDebugStringA(msg);
    }
    return wrote;
}
