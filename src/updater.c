/* ============================================================================
 *  updater.c —— GitHub Releases 检查更新
 * ----------------------------------------------------------------------------
 *  一、流程
 *      updater_check(manual)
 *        → httpx GET releases/latest（Accept + UA 头，15 s 超时）
 *        → up_done（主线程，updater_tick 泵出来）
 *            解析 tag_name（必须 v?数字.数字.数字，其余一律忽略）
 *            比当前版本（version.h）→ AVAILABLE / UPTODATE / ERROR
 *            AVAILABLE 时顺带取 body（changelog）、html_url、
 *            名为 CIMTools.exe 的裸 exe 资产（url/size/digest），以及可选的
 *            CIMTools.exe.deflate（raw DEFLATE 压缩的同一 exe，下载更小）
 *        → 成功检查记 update.last_check（state.json）
 *
 *  二、为什么只认三段数字 tag
 *      releases/latest 已排除 draft/prerelease，但 tag 仍可能是别的形态
 *      （ nightly、v1.2 ）。解析不了就当"没有可用更新"，绝不拿陌生字符串
 *      去拼下载 URL。
 *
 *  三、线程
 *      所有 libcurl 调用在 httpx 的 uv 线程；up_done 只在主线程跑，
 *      所以这里读写 g_up 不需要锁。jansson 对象只在 up_done 里用，用完即 decref。
 *
 *  四、下载（步骤 15/16）
 *      边下边写 <配置目录>\update\CIMTools-<版本>.*.part（httpx sink，uv 线程），
 *      重启/中断后按 .part 长度发 Range 续传；完成后校验 SHA256 才落最终 exe。
 * ==========================================================================*/
#include "updater.h"
#include "appconfig.h"
#include "version.h"
#include "httpx.h"
#include "ghaccel.h"

#include <cui/cui.h>
#include <jansson.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* SHA256 用 mbedtls（与 lua_crypto.c 同一套）：4.x 里这些入口在 private 头，
 * 需要 MBEDTLS_ALLOW_PRIVATE_ACCESS（只影响头声明，不改库）。 */
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include "mbedtls/private/sha256.h"

#define UP_API_URL "https://api.github.com/repos/Hupo510/CIMTools/releases/latest"
#define UP_EXE_ASSET "CIMTools.exe"   /* 发布脚本上传的裸 exe 资产名（release.ps1） */
#define UP_DEFLATE_ASSET "CIMTools.exe.deflate"   /* 同一 exe 的 raw DEFLATE 压缩资产 */
#define UP_AUTO_DELAY_MS 5000         /* 启动后延迟自动检查，避开启动高峰 */
#define UP_AUTO_INTERVAL_SEC 86400    /* 自动检查至多每天一次 */
#define UP_DL_RETRIES 3               /* 下载失败自动重试次数（网络类错误） */
#define UP_DL_RETRY_MS 2000           /* 重试间隔 */
#define UP_DL_TIMEOUT_MS 600000L      /* 整请求超时；慢网给足 10 分钟 */
#define UP_MAX_BYTES (64LL << 20)     /* 载荷/解压结果上限，防 API 给出离谱大小 */
#define UP_PART_MAX_AGE_SEC (7LL * 86400)   /* 启动清理：超过 7 天没动的 .part/.meta */

static struct {
    httpx_client *http;
    updater_info info;
    unsigned long long start;   /* init 时的 GetTickCount64 */
    bool auto_done;             /* 本次进程生命周期已触发过自动检查 */

    /* 本次 Release 的压缩资产信息（up_done 解析，updater_check 时清空）。 */
    char deflate_url[1024];
    char deflate_sha256[65];
    long long deflate_size;
    char exe_api_url[1024];       /* API 资产地址（Accept: application/octet-stream 会 302） */
    char deflate_api_url[1024];

    /* 检查更新：等待 ghaccel 解析 api.github.com / 加速回退状态。 */
    bool check_waiting;
    bool check_accel;
    bool check_tried_direct;
    unsigned long long check_wait_tick;

    /* 下载/续传状态。请求在途时 dl_f 是打开的 .part（独占写＝跨进程锁）。 */
    HANDLE dl_f;
    long long dl_base;          /* 本次请求开始前 .part 已有的字节数 */
    long long dl_expect;        /* 载荷总字节数（压缩资产是压缩后大小） */
    long long dl_received;      /* 本次请求已写入字节数（uv 线程写） */
    int dl_compressed;          /* 1 = 载荷是 raw DEFLATE，完成时解压 */
    int dl_use_deflate;         /* 本次下载优先用压缩资产 */
    int dl_sink_err;            /* 1 = 超出预期大小，2 = 写盘失败 */
    int dl_tries;               /* 已自动重试次数 */
    unsigned long long dl_retry_at;   /* 非 0 = 到这个 tick 后重试 */
    char dl_url[4096];          /* 当前下载 URL（加速时是 API 资产地址，跳转后更新） */
    int dl_redirects;
    bool dl_accel;              /* 当前请求用了伪造 SNI 加速 */
    bool dl_force_direct;       /* 加速失败后强制直连当前 URL */
} g_up;

static void up_dl_close(void);
static void up_dl_start(void);
static void up_dl_failed(const char *fmt, ...);
static void up_dl_done(void *user, httpx_req *req, const httpx_result *res);

/* ---- 小工具 --------------------------------------------------------------- */

static void up_fail(const char *fmt, ...);

/* 本 exe 完整路径（宽字符）。失败返回 false。 */
static bool up_self_path(wchar_t *out, size_t cap) {
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)cap);
    return n > 0 && n < cap;
}

static void up_sha256_hex(const void *data, size_t n, char out[65]) {
    unsigned char d[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, (const unsigned char *)data, n);
    mbedtls_sha256_finish(&ctx, d);
    mbedtls_sha256_free(&ctx);
    for (int i = 0; i < 32; i++) snprintf(out + i * 2, 3, "%02x", d[i]);
    out[64] = 0;
}

/* <配置目录>\update\ 建好（递归一层就够：配置目录本身已存在）。 */
static bool up_update_dir(wchar_t *out, size_t cap) {
    const wchar_t *cfg = cim_config_dir_w();
    if (!cfg || !cfg[0]) return false;
    _snwprintf(out, cap, L"%s\\update", cfg);
    out[cap - 1] = 0;
    CreateDirectoryW(out, NULL);   /* 已存在不算错 */
    return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}

/* 启动清理：删上次更新留下的 .bak（别的实例还在跑就删不掉，忽略）。
 * update\ 里的 .part/.meta 是断点续传数据，必须保留；只清 7 天没动过的陈旧
 * 文件，避免换版本/长期失败后无限堆积。都在界面启动早期调，失败不影响启动。 */
static void up_cleanup(void) {
    wchar_t self[1024], bak[1100];
    if (up_self_path(self, 1024)) {
        _snwprintf(bak, 1100, L"%s.bak", self);
        bak[1099] = 0;
        DeleteFileW(bak);
    }
    wchar_t dir[1024];
    if (!up_update_dir(dir, 1024)) return;
    static const wchar_t *pats[] = { L"*.part", L"*.meta" };
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER n;
    n.LowPart = now.dwLowDateTime;
    n.HighPart = now.dwHighDateTime;
    for (size_t k = 0; k < sizeof pats / sizeof pats[0]; k++) {
        wchar_t pat[1100];
        _snwprintf(pat, 1100, L"%s\\%s", dir, pats[k]);
        pat[1099] = 0;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            ULARGE_INTEGER t;
            t.LowPart = fd.ftLastWriteTime.dwLowDateTime;
            t.HighPart = fd.ftLastWriteTime.dwHighDateTime;
            if (n.QuadPart - t.QuadPart > (ULONGLONG)UP_PART_MAX_AGE_SEC * 10000000ULL) {
                wchar_t full[2200];
                _snwprintf(full, 2200, L"%s\\%s", dir, fd.cFileName);
                full[2199] = 0;
                DeleteFileW(full);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

/* ---- 版本解析与比较 ------------------------------------------------------ */

/* "v1.2.3" / "1.2.3" → 三段非负整数。多余后缀（-beta 等）、缺段、负数都拒绝。 */
static bool ver_parse(const char *s, int v[3]) {
    if (!s) return false;
    if (s[0] == 'v' || s[0] == 'V') s++;
    char tail = 0;
    if (sscanf(s, "%d.%d.%d%c", &v[0], &v[1], &v[2], &tail) != 3) return false;
    return v[0] >= 0 && v[1] >= 0 && v[2] >= 0;
}

/* a>b → 1，a==b → 0，a<b → -1；任一解析失败按"相等"处理（调用方先验过）。 */
static int ver_cmp(const int a[3], const int b[3]) {
    for (int i = 0; i < 3; i++)
        if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    return 0;
}

/* ---- URL / 加速路由 ------------------------------------------------------- */

/* 拆 https://host/path?query → host 与 path（含查询串）。只接受 https。 */
static bool up_url_split(const char *url, char *host, size_t hcap,
                         char *path, size_t pcap) {
    if (!url || _strnicmp(url, "https://", 8) != 0) return false;
    const char *h = url + 8;
    const char *slash = strchr(h, '/');
    const char *q = strchr(h, '?');
    const char *end = slash ? slash : q;
    if (!end) end = h + strlen(h);
    size_t hn = (size_t)(end - h);
    if (hn == 0 || hn >= hcap) return false;
    memcpy(host, h, hn);
    host[hn] = 0;
    if (slash) snprintf(path, pcap, "%s", slash);
    else if (q) snprintf(path, pcap, "/%s", q);
    else snprintf(path, pcap, "/");
    return true;
}

/* 取 URL 的加速路由：拆出 host/path，再由 ghaccel_route 给出 (ip, sni)。 */
static bool up_url_route(const char *url, char *host, size_t hcap, char *path, size_t pcap,
                         char *sni, size_t snicap, char *ip, size_t ipcap) {
    if (!up_url_split(url, host, hcap, path, pcap)) return false;
    return ghaccel_route(host, ip, ipcap, sni, snicap);
}

/* 从响应头取 Location（最后一次响应）。 */
static bool up_location(const char *heads, size_t heads_len, char *out, size_t cap) {
    const char *p = heads, *end = heads + heads_len;
    while (p && p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        size_t n = eol ? (size_t)(eol - p) : (size_t)(end - p);
        if (n > 9 && _strnicmp(p, "Location:", 9) == 0) {
            const char *v = p + 9;
            while (v < p + n && (*v == ' ' || *v == '\t')) v++;
            size_t vn = (size_t)(p + n - v);
            while (vn > 0 && (v[vn - 1] == '\r' || v[vn - 1] == ' ' || v[vn - 1] == '\t')) vn--;
            if (vn == 0 || vn >= cap) return false;
            memcpy(out, v, vn);
            out[vn] = 0;
            return true;
        }
        if (!eol) break;
        p = eol + 1;
    }
    return false;
}

static void up_done(void *user, httpx_req *req, const httpx_result *res);

/* 提交一次 Release 检查。accel=true 时若 api.github.com 有路由，则用伪造 SNI
 * （URL 主机=SNI、Host=api.github.com、RESOLVE 到优选 IP）；g_up.check_accel
 * 记录本次是否用了加速。返回 false = 请求提交失败。 */
static bool up_check_request(bool accel) {
    httpx_opts o;
    httpx_opts_default(&o);
    o.url = UP_API_URL;
    o.timeout_ms = 15000;
    o.user_agent = "CIMTools/" CIM_VER_STR;
    const char *accept = "Accept: application/vnd.github+json";
    const char *hdrs[2] = { accept, NULL };
    int nh = 1;
    char fake[1200], resolve[160], hosthdr[160];
    const char *rlist[1];
    bool used = false;
    if (accel) {
        char host[128], path[1024], sni[64], ip[64];
        if (up_url_route(UP_API_URL, host, sizeof host, path, sizeof path,
                         sni, sizeof sni, ip, sizeof ip)) {
            snprintf(fake, sizeof fake, "https://%s%s", sni, path);
            snprintf(resolve, sizeof resolve, "%s:443:%s", sni, ip);
            snprintf(hosthdr, sizeof hosthdr, "Host: %s", host);
            hdrs[nh++] = hosthdr;
            rlist[0] = resolve;
            o.url = fake;
            o.follow = 0;
            o.resolve = rlist;
            o.nresolve = 1;
            used = true;
        }
    }
    o.headers = hdrs;
    o.nheaders = nh;
    g_up.check_accel = used;
#ifdef CIM_HARNESS
    fprintf(stderr, "cim: check accel=%d host=api.github.com\n", used ? 1 : 0);
#endif
    return httpx_request(g_up.http, &o, up_done, NULL) != NULL;
}

/* ---- 完成回调（主线程） -------------------------------------------------- */

static void up_fail(const char *fmt, ...) {
    updater_info *i = &g_up.info;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(i->err, sizeof i->err, fmt, ap);
    va_end(ap);
    i->state = UP_ERROR;
}

static void up_done(void *user, httpx_req *req, const httpx_result *res) {
    (void)user; (void)req;
    updater_info *i = &g_up.info;
    g_up.deflate_url[0] = 0;
    g_up.deflate_size = 0;
    g_up.deflate_sha256[0] = 0;
    g_up.exe_api_url[0] = 0;
    g_up.deflate_api_url[0] = 0;

    /* 加速请求失败/遇到跳转：回退直连一次，避免把网络问题误报成 API 错误。 */
    if (g_up.check_accel && !g_up.check_tried_direct
        && (res->status != HTTPX_OK || res->http_status == 0
            || (res->http_status >= 300 && res->http_status < 400)
            || res->http_status >= 500)) {
        g_up.check_accel = false;
        g_up.check_tried_direct = true;
        if (up_check_request(false)) return;
    }

    if (res->status != HTTPX_OK) { up_fail("网络请求失败：%s", res->err[0] ? res->err : "未知错误"); return; }
    if (res->http_status == 404) { up_fail("仓库还没有发布正式 Release"); return; }
    if (res->http_status != 200) { up_fail("GitHub API 返回 HTTP %ld", res->http_status); return; }

    json_t *root = json_loadb(res->body, res->body_len, 0, NULL);
    if (!json_is_object(root)) {
        if (root) json_decref(root);
        up_fail("更新信息不是有效 JSON");
        return;
    }

    const char *tag = json_string_value(json_object_get(root, "tag_name"));
    int v[3];
    if (!ver_parse(tag, v)) {
        up_fail("无法识别的版本 tag：%s", tag ? tag : "(空)");
        json_decref(root);
        return;
    }

    const int cur[3] = { CIM_VER_MAJOR, CIM_VER_MINOR, CIM_VER_PATCH };
    if (ver_cmp(v, cur) > 0) {
        snprintf(i->latest, sizeof i->latest, "%d.%d.%d", v[0], v[1], v[2]);
        const char *body = json_string_value(json_object_get(root, "body"));
        if (body) snprintf(i->notes, sizeof i->notes, "%s", body);
        const char *page = json_string_value(json_object_get(root, "html_url"));
        if (page) snprintf(i->page_url, sizeof i->page_url, "%s", page);

        /* 裸 exe 资产：发布脚本固定命名 CIMTools.exe（zip 是给网页下载用户的）。
         * 压缩资产 CIMTools.exe.deflate 可选：有就优先下它，省 ~45% 流量。
         * digest 是 GitHub 给的 "sha256:<hex>"，没有就留空，下载侧再走
         * SHA256SUMS.txt 兜底。 */
        json_t *assets = json_object_get(root, "assets");
        size_t n = json_is_array(assets) ? json_array_size(assets) : 0;
        for (size_t k = 0; k < n; k++) {
            json_t *a = json_array_get(assets, k);
            const char *name = json_string_value(json_object_get(a, "name"));
            if (!name) continue;
            const char *url = json_string_value(json_object_get(a, "browser_download_url"));
            const char *api_url = json_string_value(json_object_get(a, "url"));
            json_t *sz = json_object_get(a, "size");
            const char *dg = json_string_value(json_object_get(a, "digest"));
            bool digest_ok = dg && !strncmp(dg, "sha256:", 7) && strlen(dg + 7) == 64;
            if (!strcmp(name, UP_EXE_ASSET)) {
                if (url) snprintf(i->exe_url, sizeof i->exe_url, "%s", url);
                if (api_url) snprintf(g_up.exe_api_url, sizeof g_up.exe_api_url, "%s", api_url);
                if (json_is_integer(sz)) i->exe_size = (long long)json_integer_value(sz);
                if (digest_ok) snprintf(i->sha256, sizeof i->sha256, "%s", dg + 7);
            } else if (!strcmp(name, UP_DEFLATE_ASSET)) {
                if (url) snprintf(g_up.deflate_url, sizeof g_up.deflate_url, "%s", url);
                if (api_url) snprintf(g_up.deflate_api_url, sizeof g_up.deflate_api_url, "%s", api_url);
                if (json_is_integer(sz)) g_up.deflate_size = (long long)json_integer_value(sz);
                if (digest_ok) snprintf(g_up.deflate_sha256, sizeof g_up.deflate_sha256, "%s", dg + 7);
            }
        }

        /* 自动检查尊重"跳过此版本"；手动检查照样显示。 */
        if (!i->manual && !strcmp(i->latest, cim_config_update_skip()))
            i->state = UP_UPTODATE;
        else
            i->state = UP_AVAILABLE;
    } else {
        i->state = UP_UPTODATE;
    }

    /* 成功拿到并解析了 Release 信息才记时间（失败不记，下次启动再试）。 */
    cim_config_set_update_last_check((long long)time(NULL));
    json_decref(root);
}

/* ---- 对外接口 ------------------------------------------------------------- */

void updater_init(void (*wake)(void *user), void *user) {
    if (g_up.http) return;
    httpx_host host = { .user = user, .wake = wake };
    g_up.http = httpx_client_new(&host);
    g_up.start = GetTickCount64();
    up_cleanup();
}

void updater_shutdown(void) {
    up_dl_close();
    if (g_up.http) httpx_client_free(g_up.http);
    g_up.http = NULL;
    memset(&g_up.info, 0, sizeof g_up.info);
    g_up.auto_done = false;
    g_up.dl_retry_at = 0;
    g_up.dl_base = g_up.dl_expect = g_up.dl_received = 0;
}

void updater_check(bool manual) {
    /* 下载/待安装期间不重查：updater_check 会 memset 快照，与 uv 线程的
     * 进度写、以及 READY 的安装路径冲突。 */
    if (!g_up.http || g_up.info.state == UP_CHECKING
        || g_up.info.state == UP_DOWNLOADING || g_up.info.state == UP_READY) return;
    if (!manual) {
        if (!cim_config_update_auto_check()) return;
        long long last = cim_config_update_last_check();
        if (last > 0 && (long long)time(NULL) - last < UP_AUTO_INTERVAL_SEC) return;
    }
    memset(&g_up.info, 0, sizeof g_up.info);
    g_up.info.state = UP_CHECKING;
    g_up.info.manual = manual;
    g_up.check_waiting = false;
    g_up.check_accel = false;
    g_up.check_tried_direct = false;
    g_up.check_wait_tick = 0;

    if (ghaccel_enabled()) {
        /* 预热下载常用的主机，等下载开始时路由已就绪。 */
        ghaccel_probe("api.github.com");
        ghaccel_probe("github.com");
        ghaccel_probe("release-assets.githubusercontent.com");
        ghaccel_probe("objects.githubusercontent.com");
        char ip[64], sni[64];
        if (ghaccel_route("api.github.com", ip, sizeof ip, sni, sizeof sni)) {
            if (!up_check_request(true)) up_fail("更新请求提交失败");
        } else {
            g_up.check_waiting = true;
            g_up.check_wait_tick = GetTickCount64();
        }
    } else {
        g_up.check_tried_direct = true;
        if (!up_check_request(false)) up_fail("更新请求提交失败");
    }
}

void updater_tick(void) {
    if (!g_up.http) return;
    httpx_client_pump(g_up.http);
    if (g_up.info.state == UP_CHECKING && g_up.check_waiting) {
        char ip[64], sni[64];
        if (ghaccel_route("api.github.com", ip, sizeof ip, sni, sizeof sni)) {
            g_up.check_waiting = false;
            if (!up_check_request(true)) up_fail("更新请求提交失败");
        } else if (!ghaccel_enabled()
                   || GetTickCount64() - g_up.check_wait_tick > 6000) {
            /* 加速解析超时/不可用：直连检查（系统 DNS + 真实 SNI）。 */
            g_up.check_waiting = false;
            g_up.check_tried_direct = true;
            if (!up_check_request(false)) up_fail("更新请求提交失败");
        }
    }
    if (g_up.info.state == UP_DOWNLOADING && g_up.dl_retry_at
        && GetTickCount64() >= g_up.dl_retry_at) {
        g_up.dl_retry_at = 0;
        up_dl_start();
    }
    if (!g_up.auto_done && GetTickCount64() - g_up.start >= UP_AUTO_DELAY_MS) {
        g_up.auto_done = true;
        updater_check(false);
    }
}

const updater_info *updater_snapshot(void) {
    return &g_up.info;
}

/* ---- 下载与校验 -----------------------------------------------------------
 *  载荷选择：Release 有 CIMTools.exe.deflate（raw DEFLATE 压缩的裸 exe）就
 *  优先下它，解压后仍用裸 exe 的 SHA256 校验；没有就下裸 CIMTools.exe。
 *  压缩资产解压/哈希失败时丢弃并回退裸 exe 一次。
 *
 *  断点续传：流式写 <配置目录>\update\CIMTools-<版本>.exe.part（压缩资产用
 *  .deflate.part），旁边 .meta 记录载荷身份（sha、大小、模式）。重启/重试时
 *  .part 长度 < 总长且 .meta 匹配 → 带 Range: bytes=<len>- 续传；服务器回 200
 *  （忽略 Range）或 206 的 Content-Range 起点/总长不符 → 清空重下。完成后
 *  核对长度并校验 SHA256 才落最终 exe。网络失败保留 .part 自动重试
 *  （UP_DL_RETRIES 次），用尽转 UP_ERROR，界面可手动重试。
 *
 *  并发：.part 以 FILE_SHARE_READ 打开（独占写），第二个实例打开失败会报错，
 *  不会两个进程同时追加同一个文件。
 * --------------------------------------------------------------------------*/

static void up_dl_close(void) {
    if (g_up.dl_f) CloseHandle(g_up.dl_f);
    g_up.dl_f = NULL;
}

/* <配置目录>\update\CIMTools-<版本><suffix>。失败返回 false。 */
static bool up_update_path(wchar_t *out, size_t cap, const wchar_t *suffix) {
    wchar_t dir[1024], ver_w[64];
    if (!up_update_dir(dir, 1024)) return false;
    MultiByteToWideChar(CP_UTF8, 0, g_up.info.latest, -1, ver_w, 64);
    _snwprintf(out, cap, L"%s\\CIMTools-%s%s", dir, ver_w, suffix);
    out[cap - 1] = 0;
    return true;
}

static long long up_file_size(const wchar_t *path) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fa)) return -1;
    if (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return -1;
    return ((long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
}

static bool up_read_text(const wchar_t *path, char *buf, size_t cap) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, (DWORD)(cap - 1), &got, NULL);
    CloseHandle(f);
    if (!ok) return false;
    buf[got] = 0;
    return true;
}

static bool up_write_text(const wchar_t *path, const char *text) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD len = (DWORD)strlen(text), wr = 0;
    BOOL ok = WriteFile(f, text, len, &wr, NULL) && wr == len;
    CloseHandle(f);
    return ok;
}

static bool up_read_file(const wchar_t *path, void *buf, size_t len) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    DWORD got = 0;
    bool ok = GetFileSizeEx(f, &sz) && (unsigned long long)sz.QuadPart == len;
    if (ok) ok = ReadFile(f, buf, (DWORD)len, &got, NULL) && got == len;
    CloseHandle(f);
    return ok;
}

static bool up_write_file(const wchar_t *path, const void *buf, size_t len) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = WriteFile(f, buf, (DWORD)len, &wr, NULL) && wr == len;
    CloseHandle(f);
    if (!ok) DeleteFileW(path);
    return ok;
}

/* "Content-Range: bytes <start>-<end>/<total>" → start/total（只认最后一次响应）。 */
static bool up_content_range(const char *heads, size_t heads_len,
                             long long *start, long long *total) {
    const char *p = heads, *end = heads + heads_len;
    while (p && p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        size_t n = eol ? (size_t)(eol - p) : (size_t)(end - p);
        if (n > 13 && _strnicmp(p, "Content-Range:", 14) == 0) {
            const char *v = p + 14;
            while (v < p + n && (*v == ' ' || *v == '\t')) v++;
            size_t vn = (size_t)(p + n - v);
            char val[64];
            if (vn >= sizeof val) vn = sizeof val - 1;
            memcpy(val, v, vn);
            val[vn] = 0;
            long long a = 0, b = 0, t = 0;
            if (_strnicmp(val, "bytes ", 6) == 0
                && sscanf(val + 6, "%lld-%lld/%lld", &a, &b, &t) == 3) {
                *start = a;
                *total = t;
                return true;
            }
            return false;
        }
        if (!eol) break;
        p = eol + 1;
    }
    return false;
}

/* 进度回调（uv 线程）：dlnow 是本次请求收到的字节，加上续传起点才是总进度。
 * 只做原子写，UI 线程读快照画进度条。 */
static void up_progress(void *user, long long dltotal, long long dlnow) {
    (void)user; (void)dltotal;
    long long v = g_up.dl_base + dlnow;
    if (v > g_up.dl_expect) v = g_up.dl_expect;
    if (v < 0) v = 0;
    InterlockedExchange64((volatile LONG64 *)&g_up.info.dl_now, v);
}

/* 流式写盘（uv 线程）。返回 0 中止传输；失败原因记在 dl_sink_err 供完成回调区分。 */
static int up_sink(void *user, const char *data, size_t len) {
    (void)user;
    if (!g_up.dl_f || len == 0) return 1;
    if (g_up.dl_base + g_up.dl_received + (long long)len > g_up.dl_expect) {
        g_up.dl_sink_err = 1;
        return 0;
    }
    DWORD written = 0;
    if (!WriteFile(g_up.dl_f, data, (DWORD)len, &written, NULL)
        || written != (DWORD)len) {
        g_up.dl_sink_err = 2;
        return 0;
    }
    g_up.dl_received += (long long)len;
    return 1;
}

static void up_dl_discard(const wchar_t *part, const wchar_t *meta) {
    if (part) DeleteFileW(part);
    if (meta) DeleteFileW(meta);
}

/* 丢掉当前载荷的 .part/.meta（服务器忽略 Range、范围不符、压缩载荷损坏时）。 */
static void up_dl_drop_part(void) {
    wchar_t part[1400], meta[1460];
    if (!up_update_path(part, 1400, g_up.dl_compressed ? L".deflate.part" : L".exe.part"))
        return;
    _snwprintf(meta, 1460, L"%s.meta", part);
    meta[1459] = 0;
    up_dl_discard(part, meta);
}

/* 把 .part 截回指定长度（跳转响应体可能已经写进了 .part）。 */
static void up_dl_truncate_to(long long len) {
    wchar_t part[1400];
    if (!up_update_path(part, 1400, g_up.dl_compressed ? L".deflate.part" : L".exe.part"))
        return;
    HANDLE f = CreateFileW(part, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER pos;
    pos.QuadPart = len;
    SetFilePointerEx(f, pos, NULL, FILE_BEGIN);
    SetEndOfFile(f);
    CloseHandle(f);
}

/* 载荷已完整落盘（主线程）：校验（压缩载荷先解压）→ 落最终 exe → READY。
 * 校验失败视为数据损坏，丢弃 .part；压缩资产失败且裸 exe 存在时回退裸 exe。 */
static void up_dl_finalize(void) {
    updater_info *i = &g_up.info;
    bool comp = g_up.dl_compressed != 0;
    long long plen = g_up.dl_expect;
    wchar_t part[1400], final[1400], meta[1460];
    if (!up_update_path(part, 1400, comp ? L".deflate.part" : L".exe.part")
        || !up_update_path(final, 1400, L".exe")) {
        up_fail("无法创建更新目录");
        return;
    }
    _snwprintf(meta, 1460, L"%s.meta", part);
    meta[1459] = 0;

    unsigned char *payload = (unsigned char *)malloc((size_t)plen);
    if (!payload) { up_fail("内存不足"); return; }
    if (!up_read_file(part, payload, (size_t)plen)) {
        free(payload);
        up_fail("读取更新临时文件失败");
        return;
    }

    unsigned char *exe = payload;
    long long exe_len = plen;
    if (comp) {
        exe = (unsigned char *)malloc((size_t)i->exe_size);
        if (!exe) { free(payload); up_fail("内存不足"); return; }
        size_t n = cui_inflate_raw(payload, (size_t)plen, exe, (size_t)i->exe_size);
        free(payload);
        if (n != (size_t)i->exe_size) {
            free(exe);
            up_dl_discard(part, meta);
            if (i->exe_url[0]) {          /* 压缩资产不可用 → 回退裸 exe */
                g_up.dl_use_deflate = 0;
                up_dl_start();
            } else {
                up_fail("解压更新文件失败");
            }
            return;
        }
        exe_len = i->exe_size;
    }

    char hex[65];
    up_sha256_hex(exe, (size_t)exe_len, hex);
    if (_stricmp(hex, i->sha256)) {
        free(exe);
        up_dl_discard(part, meta);
        if (comp && i->exe_url[0]) {
            g_up.dl_use_deflate = 0;
            up_dl_start();
        } else {
            up_fail("SHA256 校验失败，文件已丢弃");
        }
        return;
    }

    if (comp) {
        bool wrote = up_write_file(final, exe, (size_t)exe_len);
        free(exe);
        if (!wrote) { up_fail("无法写入更新文件"); return; }
        up_dl_discard(part, meta);
    } else {
        free(exe);
        if (!MoveFileExW(part, final, MOVEFILE_REPLACE_EXISTING)) {
            up_fail("无法就位更新文件");
            return;
        }
        DeleteFileW(meta);
    }
    WideCharToMultiByte(CP_UTF8, 0, final, -1, i->new_exe, sizeof i->new_exe, NULL, NULL);
    i->state = UP_READY;
    i->err[0] = 0;
    g_up.dl_tries = 0;
    g_up.dl_retry_at = 0;
}

/* 开始或续传一次下载（主线程）。state 必须已是 UP_DOWNLOADING。 */
static void up_dl_start(void) {
    updater_info *i = &g_up.info;
    if (i->state != UP_DOWNLOADING) return;
    bool comp = g_up.dl_use_deflate != 0;
    const char *url = g_up.dl_url[0] ? g_up.dl_url
                                      : (comp ? g_up.deflate_url : i->exe_url);
    long long expect = comp ? g_up.deflate_size : i->exe_size;
    if (!url || !url[0] || expect <= 0 || expect > UP_MAX_BYTES) {
        up_fail("Release 资产信息不完整（缺少下载地址或大小）");
        return;
    }
    if (!i->sha256[0]) { up_fail("该 Release 缺少 SHA256 校验信息，拒绝安装"); return; }

    wchar_t part[1400], meta[1460];
    if (!up_update_path(part, 1400, comp ? L".deflate.part" : L".exe.part")) {
        up_fail("无法创建更新目录");
        return;
    }
    _snwprintf(meta, 1460, L"%s.meta", part);
    meta[1459] = 0;

    /* 独占写（只允许别人读）＝跨进程锁：另一个实例同时下载会打开失败。 */
    HANDLE f = CreateFileW(part, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        up_fail("无法打开更新临时文件（可能另一个实例正在下载）");
        return;
    }
    LARGE_INTEGER sz;
    long long base = 0;
    if (GetFileSizeEx(f, &sz)) base = sz.QuadPart;
    if (base < 0 || base > expect) {     /* 比预期还大：旧垃圾，清空重来 */
        LARGE_INTEGER zero = { 0 };
        SetFilePointerEx(f, zero, NULL, FILE_BEGIN);
        SetEndOfFile(f);
        base = 0;
    }

    /* .meta 记录载荷身份；对不上说明是别的版本/别的资产的残留，清空重下。 */
    char want[192], have[192];
    const char *psha = (comp && g_up.deflate_sha256[0]) ? g_up.deflate_sha256 : i->sha256;
    snprintf(want, sizeof want, "%s %lld %s\n", psha, expect, comp ? "deflate" : "bare");
    have[0] = 0;
    if (!(base > 0 && up_read_text(meta, have, sizeof have) && !strcmp(have, want))) {
        LARGE_INTEGER zero = { 0 };
        SetFilePointerEx(f, zero, NULL, FILE_BEGIN);
        SetEndOfFile(f);
        base = 0;
        if (!up_write_text(meta, want)) {
            CloseHandle(f);
            up_fail("无法写入更新临时文件");
            return;
        }
    }

    g_up.dl_expect = expect;
    g_up.dl_compressed = comp ? 1 : 0;
    g_up.dl_base = base;
    g_up.dl_received = 0;
    g_up.dl_sink_err = 0;
    i->dl_total = expect;
    i->dl_now = base;

    if (base == expect) {                /* 上次已下完整，只是没来得及校验落盘 */
        CloseHandle(f);
        up_dl_finalize();
        return;
    }

    LARGE_INTEGER pos;
    pos.QuadPart = base;
    if (!SetFilePointerEx(f, pos, NULL, FILE_BEGIN)) {
        CloseHandle(f);
        up_fail("无法定位更新临时文件");
        return;
    }
    g_up.dl_f = f;

    char range[64] = { 0 };
    const char *hdrs[4];
    int nh = 0;
    if (base > 0) {
        snprintf(range, sizeof range, "Range: bytes=%lld-", base);
        hdrs[nh++] = range;
    }
    char host[128] = { 0 }, path[4096] = { 0 }, sni[64] = { 0 }, ip[64] = { 0 };
    char fake[4600], resolve[160], hosthdr[200];
    const char *rlist[1];
    bool split = up_url_split(url, host, sizeof host, path, sizeof path);
    /* API 资产地址必须带 Accept: application/octet-stream 才会 302 到二进制；
     * 直连回退时同样需要（URL 仍是 API 资产地址）。 */
    if (split && !_stricmp(host, "api.github.com"))
        hdrs[nh++] = "Accept: application/octet-stream";
    httpx_opts o;
    httpx_opts_default(&o);
    o.url = url;
    o.follow = 1;
    if (split && !g_up.dl_force_direct
        && ghaccel_route(host, ip, sizeof ip, sni, sizeof sni)) {
        /* 伪造 SNI：URL 主机 = SNI（证书按它校验），Host 保留真实域名，
         * 连接目标用 RESOLVE 指到优选 IP。 */
        snprintf(fake, sizeof fake, "https://%s%s", sni, path);
        snprintf(resolve, sizeof resolve, "%s:443:%s", sni, ip);
        snprintf(hosthdr, sizeof hosthdr, "Host: %s", host);
        hdrs[nh++] = hosthdr;
        rlist[0] = resolve;
        o.url = fake;
        o.follow = 0;
        o.resolve = rlist;
        o.nresolve = 1;
        g_up.dl_accel = true;
    } else {
        g_up.dl_accel = false;
    }
    o.timeout_ms = UP_DL_TIMEOUT_MS;
    o.user_agent = "CIMTools/" CIM_VER_STR;
    o.progress = up_progress;
    o.sink = up_sink;
    o.headers = hdrs;
    o.nheaders = nh;
#ifdef CIM_HARNESS
    fprintf(stderr, "cim: dl accel=%d host=%s\n", g_up.dl_accel ? 1 : 0, host);
#endif
    if (!httpx_request(g_up.http, &o, up_dl_done, NULL)) {
        up_dl_close();
        up_fail("下载请求提交失败");
    }
}

/* 可重试的下载失败（主线程）：保留 .part，隔 UP_DL_RETRY_MS 再续传；
 * 次数用尽才转 UP_ERROR，由界面给「重试」。 */
static void up_dl_failed(const char *fmt, ...) {
    updater_info *i = &g_up.info;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(i->err, sizeof i->err, fmt, ap);
    va_end(ap);
    if (g_up.dl_tries < UP_DL_RETRIES) {
        g_up.dl_tries++;
        g_up.dl_retry_at = GetTickCount64() + UP_DL_RETRY_MS;
    } else {
        g_up.dl_retry_at = 0;
        i->state = UP_ERROR;
    }
}

/* 下载完成（主线程）：核对状态/长度，再交给 up_dl_finalize 校验落盘。 */
static void up_dl_done(void *user, httpx_req *req, const httpx_result *res) {
    (void)user; (void)req;
    updater_info *i = &g_up.info;
    up_dl_close();
    if (i->state != UP_DOWNLOADING) return;

    if (res->status != HTTPX_OK) {
        /* 续传时服务器忽略 Range 回了 200 整包：写到 .part 末尾必然超出预期，
         * sink 中止传输。丢掉 .part 从头重下（下次请求不带 Range）。 */
        if (g_up.dl_sink_err == 1 && g_up.dl_base > 0) {
            up_dl_drop_part();
            up_dl_start();
            return;
        }
        if (g_up.dl_sink_err == 1) { up_fail("服务器返回的数据超出预期大小"); return; }
        if (g_up.dl_sink_err == 2) { up_fail("写入更新文件失败（磁盘空间不足？）"); return; }
        if (res->status == HTTPX_ERR_WRITE) {
            up_fail("下载写入失败：%s", res->err[0] ? res->err : "未知错误");
            return;
        }
        /* 加速连接失败：先直连当前 URL 试一次（保留 .part），直连也失败才重试。 */
        if (g_up.dl_accel && !g_up.dl_force_direct) {
            g_up.dl_force_direct = true;
            up_dl_start();
            return;
        }
        up_dl_failed("下载中断：%s", res->err[0] ? res->err : "未知错误");
        return;
    }

    long st = res->http_status;
    if (st >= 300 && st < 400) {
        /* 加速请求关闭了自动跳转：手动取 Location 继续（GitHub 资产先 302 到存储域名）。
         * 跳转响应体可能已写进 .part，先截回请求前的长度。 */
        char loc[4096];
        if (g_up.dl_accel && g_up.dl_redirects < 5
            && up_location(res->heads, res->heads_len, loc, sizeof loc)) {
            up_dl_truncate_to(g_up.dl_base);
            g_up.dl_redirects++;
            g_up.dl_force_direct = false;
            snprintf(g_up.dl_url, sizeof g_up.dl_url, "%s", loc);
            up_dl_start();
            return;
        }
        if (g_up.dl_accel && !g_up.dl_force_direct) {
            g_up.dl_force_direct = true;
            up_dl_start();
            return;
        }
        up_fail("下载返回 HTTP %ld（跳转无法跟随）", st);
        return;
    }
    if (st >= 400 && g_up.dl_accel && !g_up.dl_force_direct) {
        /* 加速路由被拒/出错：直连当前 URL 再试一次。 */
        g_up.dl_force_direct = true;
        up_dl_start();
        return;
    }
    if (g_up.dl_base > 0 && st == 200) {
        /* 服务器忽略了 Range：丢掉 .part 从头重下。 */
        up_dl_drop_part();
        up_dl_start();
        return;
    }
    if (g_up.dl_base > 0) {
        long long rs = -1, rt = -1;
        if (st != 206 || !up_content_range(res->heads, res->heads_len, &rs, &rt)
            || rs != g_up.dl_base || rt != g_up.dl_expect) {
            up_dl_drop_part();
            up_dl_start();
            return;
        }
    } else if (st != 200) {
        if (st >= 500 || st == 408 || st == 429) up_dl_failed("下载返回 HTTP %ld", st);
        else up_fail("下载返回 HTTP %ld", st);
        return;
    }

    /* 传输“成功”但长度不对：短了是连接提前结束（可续传重试），长了清空重下。 */
    wchar_t part[1400];
    if (!up_update_path(part, 1400, g_up.dl_compressed ? L".deflate.part" : L".exe.part")) {
        up_fail("无法创建更新目录");
        return;
    }
    long long have = up_file_size(part);
    if (have > g_up.dl_expect) { up_dl_drop_part(); up_dl_start(); return; }
    if (have != g_up.dl_expect) {
        up_dl_failed("下载不完整（%lld/%lld 字节）", have, g_up.dl_expect);
        return;
    }
    up_dl_finalize();
}

void updater_download(void) {
    updater_info *i = &g_up.info;
    if (!g_up.http) return;
    if (i->state != UP_AVAILABLE && i->state != UP_ERROR) return;   /* ERROR = 手动重试 */
    if (!i->exe_url[0]) return;
    i->state = UP_DOWNLOADING;
    i->err[0] = 0;
    i->dl_total = i->dl_now = 0;
    g_up.dl_tries = 0;
    g_up.dl_retry_at = 0;
    g_up.dl_redirects = 0;
    g_up.dl_accel = false;
    g_up.dl_force_direct = false;
    g_up.dl_use_deflate = g_up.deflate_url[0] && g_up.deflate_size > 0
                          && i->exe_size > 0 && i->exe_size <= UP_MAX_BYTES;
    const char *api = g_up.dl_use_deflate ? g_up.deflate_api_url : g_up.exe_api_url;
    const char *browser = g_up.dl_use_deflate ? g_up.deflate_url : i->exe_url;
    char ip[64], sni[64];
    bool accel_ok = ghaccel_enabled()
                    && ghaccel_route("api.github.com", ip, sizeof ip, sni, sizeof sni);
    snprintf(g_up.dl_url, sizeof g_up.dl_url, "%s",
             (accel_ok && api[0]) ? api : browser);
    up_dl_start();
}

/* ---- 安装（自替换的发起侧） ------------------------------------------------ */

bool updater_apply(void) {
    updater_info *i = &g_up.info;
    if (i->state != UP_READY || !i->new_exe[0]) return false;

    wchar_t self[1024], new_w[1024];
    if (!up_self_path(self, 1024)) { up_fail("取不到本程序路径"); return false; }
    MultiByteToWideChar(CP_UTF8, 0, i->new_exe, -1, new_w, 1024);
    if (GetFileAttributesW(new_w) == INVALID_FILE_ATTRIBUTES) {
        up_fail("更新文件不存在，请重新下载");
        return false;
    }

    /* 目录可写探测：Program Files 这类位置普通权限写不进，回退手动下载。 */
    wchar_t probe[1100];
    _snwprintf(probe, 1100, L"%s.cim_write_test", self);
    probe[1099] = 0;
    HANDLE t = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (t == INVALID_HANDLE_VALUE) {
        up_fail("程序目录不可写（可能在受保护位置），请手动下载更新");
        return false;
    }
    CloseHandle(t);
    DeleteFileW(probe);

    /* 新 exe 以 --apply-update 模式启动：等本进程退出 → 旧 exe 改名 .bak →
     * 新 exe 移入 → 重启。替换逻辑在 main.c 的 apply_update_mode。 */
    wchar_t cmd[2400];
    _snwprintf(cmd, 2400, L"\"%s\" --apply-update \"%s\" %lu", new_w, self, GetCurrentProcessId());
    cmd[2399] = 0;
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(new_w, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        up_fail("启动更新进程失败（错误 %lu）", GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;   /* 调用方随即 cui_app_quit，更新进程等我们退出 */
}

/* ---- 自测 ----------------------------------------------------------------- */

int updater_selftest(void) {
    int fails = 0;
    static const struct { const char *a, *b; int want; } cases[] = {
        { "1.0.0",  "0.9.9",  1 },
        { "1.10.0", "1.9.0",  1 },   /* 数字比较，不是字符串比较 */
        { "1.0.0",  "1.0.0",  0 },
        { "v2.0.1", "2.0.0",  1 },
        { "1.0.0",  "1.0.1", -1 },
        { "0.0.1",  "0.0.0",  1 },
    };
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        int a[3], b[3];
        if (!ver_parse(cases[k].a, a) || !ver_parse(cases[k].b, b)) { fails++; continue; }
        if (ver_cmp(a, b) != cases[k].want) fails++;
    }
    int v[3];
    if (ver_parse("1.2", v)) fails++;          /* 缺段 */
    if (ver_parse("1.2.3-beta", v)) fails++;   /* 预发布后缀 */
    if (ver_parse("abc", v)) fails++;
    if (ver_parse("-1.0.0", v)) fails++;       /* 负数 */
    if (ver_parse("", v)) fails++;
    if (!ver_parse("v12.34.56", v) || v[0] != 12 || v[1] != 34 || v[2] != 56) fails++;
    /* SHA256 已知答案（FIPS 180-4 示例）："abc" */
    char hex[65];
    up_sha256_hex("abc", 3, hex);
    if (strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")) fails++;
    /* raw DEFLATE 已知答案：Python zlib（wbits=-15）压 "CIMTools update test" 的 22 字节 */
    static const unsigned char packed[] = {
        115, 246, 244, 13, 201, 207, 207, 41, 86, 40, 45, 72,
        73, 44, 73, 85, 40, 73, 45, 46, 1, 0
    };
    char plain[32];
    size_t dn = cui_inflate_raw(packed, sizeof packed, plain, sizeof plain);
    if (dn != 20 || memcmp(plain, "CIMTools update test", 20)) fails++;
    if (cui_inflate_raw(packed, sizeof packed, plain, 5) != 0) fails++;   /* 容量不足必须失败 */
    return fails;
}
