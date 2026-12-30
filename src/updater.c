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
 *            名为 CIMTools.exe 的裸 exe 资产（url/size/digest）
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
 * ==========================================================================*/
#include "updater.h"
#include "appconfig.h"
#include "version.h"
#include "httpx.h"

#include <jansson.h>
#include <stdarg.h>
#include <stdio.h>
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
#define UP_AUTO_DELAY_MS 5000         /* 启动后延迟自动检查，避开启动高峰 */
#define UP_AUTO_INTERVAL_SEC 86400    /* 自动检查至多每天一次 */

static struct {
    httpx_client *http;
    updater_info info;
    unsigned long long start;   /* init 时的 GetTickCount64 */
    bool auto_done;             /* 本次进程生命周期已触发过自动检查 */
} g_up;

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

/* 启动清理：删上次更新留下的 .bak（别的实例还在跑就删不掉，忽略），
 * 以及 update\ 里没下完的 .part。都在界面启动早期调，失败不影响启动。 */
static void up_cleanup(void) {
    wchar_t self[1024], bak[1100];
    if (up_self_path(self, 1024)) {
        _snwprintf(bak, 1100, L"%s.bak", self);
        bak[1099] = 0;
        DeleteFileW(bak);
    }
    wchar_t dir[1024], pat[1100];
    if (!up_update_dir(dir, 1024)) return;
    _snwprintf(pat, 1100, L"%s\\*.part", dir);
    pat[1099] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        wchar_t full[2200];
        _snwprintf(full, 2200, L"%s\\%s", dir, fd.cFileName);
        full[2199] = 0;
        DeleteFileW(full);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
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
         * digest 是 GitHub 给的 "sha256:<hex>"，没有就留空，下载侧再走
         * SHA256SUMS.txt 兜底。 */
        json_t *assets = json_object_get(root, "assets");
        size_t n = json_is_array(assets) ? json_array_size(assets) : 0;
        for (size_t k = 0; k < n; k++) {
            json_t *a = json_array_get(assets, k);
            const char *name = json_string_value(json_object_get(a, "name"));
            if (!name || strcmp(name, UP_EXE_ASSET)) continue;
            const char *url = json_string_value(json_object_get(a, "browser_download_url"));
            if (url) snprintf(i->exe_url, sizeof i->exe_url, "%s", url);
            json_t *sz = json_object_get(a, "size");
            if (json_is_integer(sz)) i->exe_size = (long long)json_integer_value(sz);
            const char *dg = json_string_value(json_object_get(a, "digest"));
            if (dg && !strncmp(dg, "sha256:", 7) && strlen(dg + 7) == 64)
                snprintf(i->sha256, sizeof i->sha256, "%s", dg + 7);
            break;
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
    if (g_up.http) httpx_client_free(g_up.http);
    g_up.http = NULL;
    memset(&g_up.info, 0, sizeof g_up.info);
    g_up.auto_done = false;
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

    httpx_opts o;
    httpx_opts_default(&o);
    o.url = UP_API_URL;
    o.timeout_ms = 15000;
    o.user_agent = "CIMTools/" CIM_VER_STR;   /* GitHub API 强制要求 UA */
    const char *hdrs[] = { "Accept: application/vnd.github+json" };
    o.headers = hdrs;
    o.nheaders = 1;
    if (!httpx_request(g_up.http, &o, up_done, NULL))
        up_fail("更新请求提交失败");
}

void updater_tick(void) {
    if (!g_up.http) return;
    httpx_client_pump(g_up.http);
    if (!g_up.auto_done && GetTickCount64() - g_up.start >= UP_AUTO_DELAY_MS) {
        g_up.auto_done = true;
        updater_check(false);
    }
}

const updater_info *updater_snapshot(void) {
    return &g_up.info;
}

/* ---- 下载与校验 ----------------------------------------------------------- */

/* 进度回调（uv 线程）：只做原子写，UI 线程读快照画进度条。 */
static void up_progress(void *user, long long dltotal, long long dlnow) {
    (void)user;
    InterlockedExchange64((volatile LONG64 *)&g_up.info.dl_total, dltotal);
    InterlockedExchange64((volatile LONG64 *)&g_up.info.dl_now, dlnow);
}

/* 下载完成（主线程）：先校验再落盘——哈希不符绝不写文件。 */
static void up_dl_done(void *user, httpx_req *req, const httpx_result *res) {
    (void)user; (void)req;
    updater_info *i = &g_up.info;
    if (res->status != HTTPX_OK) { up_fail("下载失败：%s", res->err[0] ? res->err : "未知错误"); return; }
    if (res->http_status != 200) { up_fail("下载返回 HTTP %ld", res->http_status); return; }
    if (!i->sha256[0]) { up_fail("该 Release 缺少 SHA256 校验信息，拒绝安装"); return; }
    if (i->exe_size > 0 && (long long)res->body_len != i->exe_size) {
        up_fail("下载大小不符（期望 %lld 字节，实收 %zu）", i->exe_size, res->body_len);
        return;
    }
    char hex[65];
    up_sha256_hex(res->body, res->body_len, hex);
    if (_stricmp(hex, i->sha256)) { up_fail("SHA256 校验失败，文件已丢弃"); return; }

    wchar_t dir[1024], part[1400], final[1400];
    if (!up_update_dir(dir, 1024)) { up_fail("无法创建更新目录"); return; }
    wchar_t ver_w[64];
    MultiByteToWideChar(CP_UTF8, 0, i->latest, -1, ver_w, 64);
    _snwprintf(final, 1400, L"%s\\CIMTools-%s.exe", dir, ver_w);
    final[1399] = 0;
    _snwprintf(part, 1400, L"%s.part", final);
    part[1399] = 0;

    HANDLE f = CreateFileW(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) { up_fail("无法写入更新文件"); return; }
    DWORD written = 0;
    BOOL ok = WriteFile(f, res->body, (DWORD)res->body_len, &written, NULL);
    CloseHandle(f);
    if (!ok || written != res->body_len) { DeleteFileW(part); up_fail("更新文件写入不完整"); return; }
    if (!MoveFileExW(part, final, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(part);
        up_fail("无法就位更新文件");
        return;
    }
    WideCharToMultiByte(CP_UTF8, 0, final, -1, i->new_exe, sizeof i->new_exe, NULL, NULL);
    i->state = UP_READY;
}

void updater_download(void) {
    updater_info *i = &g_up.info;
    if (!g_up.http || i->state != UP_AVAILABLE || !i->exe_url[0]) return;
    i->state = UP_DOWNLOADING;
    i->err[0] = 0;
    i->dl_total = i->dl_now = 0;
    httpx_opts o;
    httpx_opts_default(&o);
    o.url = i->exe_url;
    o.timeout_ms = 120000;          /* 几 MB 的 exe，慢网给足两分钟 */
    o.max_body = 64u << 20;         /* 默认 8 MiB 不够：exe 可能更大 */
    o.user_agent = "CIMTools/" CIM_VER_STR;
    o.progress = up_progress;
    if (!httpx_request(g_up.http, &o, up_dl_done, NULL))
        up_fail("下载请求提交失败");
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
    return fails;
}
