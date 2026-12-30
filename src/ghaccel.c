/* ============================================================================
 *  ghaccel.c —— GitHub 访问加速：DoH 优选 IP + TCP 测速 + 伪造 SNI 路由
 * ----------------------------------------------------------------------------
 *  一、解析：阿里 DoH（dns.alidns.com）与腾讯 DNSPod（doh.pub），每个域名
 *      带多个 ECS 子网各查一次，合并去重得到不同地区/运营商视角的 A 记录。
 *  二、测速：对每个 IP 发一次 TCP 443 连接（httpx connect_only，libcurl
 *      multi 跑在 libuv 线程），按 connect_ms 升序取最优。
 *  三、缓存：每主机 30 分钟；ghaccel_route() 读取时过期即失效。
 *  四、线程：所有回调经 httpx_client_pump（本文件 ghaccel_tick，主线程）交付；
 *      g 只在主线程读写，无需锁。UI 每帧调 ghaccel_tick 或由 updater 调。
 * ==========================================================================*/
#include "ghaccel.h"
#include "httpx.h"
#include "version.h"

#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#define GH_DOH_TIMEOUT_MS    5000
#define GH_PROBE_TIMEOUT_MS  4000
#define GH_TTL_MS            (30ULL * 60ULL * 1000ULL)

/* DoH 提供方与 ECS 子网：与参考项目 GithubProxy 的 dns_resolver.py 同源思路，
 * 取 3 个典型运营商视角，避免每个域名打 16 个请求。 */
static const char *const k_providers[] = {
    "https://dns.alidns.com/resolve?name=%s&type=A",
    "https://doh.pub/resolve?name=%s&type=A",
};
static const char *const k_ecs[] = {
    "61.135.169.0/24",    /* 华北联通 */
    "120.196.165.0/24",   /* 华南移动 */
    "8.8.4.0/24",         /* 海外 */
};

typedef struct {
    char host[128];
    int state;                            /* GH_ACCEL_* */
    char ips[GH_ACCEL_MAX_IPS][64];
    double ms[GH_ACCEL_MAX_IPS];
    int ok[GH_ACCEL_MAX_IPS];
    int nip;
    int doh_pending;
    int probe_done;
    char err[128];
    unsigned long long done_tick;
} gh_host;

static struct {
    httpx_client *http;
    gh_host hosts[GH_ACCEL_MAX_HOSTS];
    int count;
    gh_accel_snapshot snap;
    bool dirty;
} g;

typedef struct { char host[128]; } gh_doh_ctx;
typedef struct { char host[128]; char ip[64]; } gh_probe_ctx;

static bool gh_is_ipv4(const char *s) {
    unsigned char a[4];
    return s && InetPtonA(AF_INET, s, a) == 1;
}

/* api.github.com 用 github.com 的证书；其余（github.com / 存储域名）用
 * www.github.com，避免与真实 Host 的 SNI 相同。两者都是 GitHub 有效证书主机。 */
static const char *gh_sni_for(const char *host) {
    if (host && !_stricmp(host, "api.github.com")) return "github.com";
    return "www.github.com";
}

static gh_host *gh_find(const char *host) {
    for (int i = 0; i < g.count; i++)
        if (!_stricmp(g.hosts[i].host, host)) return &g.hosts[i];
    return NULL;
}

static gh_host *gh_get(const char *host) {
    gh_host *h = gh_find(host);
    if (h) return h;
    if (g.count >= GH_ACCEL_MAX_HOSTS) return NULL;
    h = &g.hosts[g.count++];
    memset(h, 0, sizeof *h);
    snprintf(h->host, sizeof h->host, "%s", host);
    g.dirty = true;
    return h;
}

static void gh_add_ip(gh_host *h, const char *ip) {
    if (!gh_is_ipv4(ip) || h->nip >= GH_ACCEL_MAX_IPS) return;
    for (int i = 0; i < h->nip; i++)
        if (!strcmp(h->ips[i], ip)) return;
    snprintf(h->ips[h->nip], sizeof h->ips[h->nip], "%s", ip);
    h->ms[h->nip] = 0;
    h->ok[h->nip] = 0;
    h->nip++;
}

static void gh_probe_done(void *user, httpx_req *req, const httpx_result *res);
static void gh_start_probes(gh_host *h);

static void gh_probe_finish(gh_host *h) {
    int any = 0;
    for (int i = 0; i < h->nip; i++) if (h->ok[i]) any = 1;
    h->done_tick = GetTickCount64();
    if (any) {
        h->state = GH_ACCEL_READY;
        h->err[0] = 0;
    } else {
        h->state = GH_ACCEL_ERROR;
        snprintf(h->err, sizeof h->err, "所有 IP 连接失败");
    }
    g.dirty = true;
}

static void gh_start_probes(gh_host *h) {
    h->state = GH_ACCEL_PROBING;
    h->probe_done = 0;
    g.dirty = true;
    for (int i = 0; i < h->nip; i++) {
        gh_probe_ctx *c = (gh_probe_ctx *)malloc(sizeof *c);
        if (!c) { h->ok[i] = 0; h->ms[i] = 0; h->probe_done++; continue; }
        snprintf(c->host, sizeof c->host, "%s", h->host);
        snprintf(c->ip, sizeof c->ip, "%s", h->ips[i]);
        char url[160];
        snprintf(url, sizeof url, "http://%s:443/", h->ips[i]);
        httpx_opts o;
        httpx_opts_default(&o);
        o.url = url;
        o.timeout_ms = GH_PROBE_TIMEOUT_MS;
        o.connect_timeout_ms = 3000;
        o.follow = 0;
        o.max_body = 1024;
        o.connect_only = 1;                 /* 只建 TCP 连接，不发 HTTP */
        o.user_agent = "CIMTools/" CIM_VER_STR;
        if (httpx_request(g.http, &o, gh_probe_done, c)) {
            /* 回调里计数 */
        } else {
            free(c);
            h->ok[i] = 0;
            h->ms[i] = 0;
            h->probe_done++;
        }
    }
    if (h->probe_done >= h->nip) gh_probe_finish(h);
}

static void gh_probe_done(void *user, httpx_req *req, const httpx_result *res) {
    (void)req;
    gh_probe_ctx *c = (gh_probe_ctx *)user;
    gh_host *h = gh_find(c->host);
    if (!h) { free(c); return; }
    int idx = -1;
    for (int i = 0; i < h->nip; i++)
        if (!strcmp(h->ips[i], c->ip)) { idx = i; break; }
#ifdef CIM_HARNESS
    fprintf(stderr, "cim: probe %s status=%d rc=%d ms=%.1f err=%s\n",
            c->ip, res->status, res->curl_rc, res->connect_ms, res->err);
#endif
    free(c);
    if (idx >= 0) {
        if (res->status == HTTPX_OK && res->connect_ms > 0) {
            h->ms[idx] = res->connect_ms;
            h->ok[idx] = 1;
        } else {
            h->ms[idx] = 0;
            h->ok[idx] = 0;
        }
    }
    h->probe_done++;
    if (h->probe_done >= h->nip) gh_probe_finish(h);
}

static void gh_doh_done(void *user, httpx_req *req, const httpx_result *res) {
    (void)req;
    gh_doh_ctx *c = (gh_doh_ctx *)user;
    gh_host *h = gh_find(c->host);
    free(c);
    if (!h) return;
    if (h->doh_pending > 0) h->doh_pending--;
    if (res->status == HTTPX_OK && res->http_status == 200) {
        json_t *root = json_loadb(res->body, res->body_len, 0, NULL);
        if (root) {
            json_t *ans = json_object_get(root, "Answer");
            if (json_is_array(ans)) {
                size_t n = json_array_size(ans);
                for (size_t i = 0; i < n; i++) {
                    json_t *a = json_array_get(ans, i);
                    json_t *ty = json_object_get(a, "type");
                    const char *data = json_string_value(json_object_get(a, "data"));
                    if (json_is_integer(ty) && json_integer_value(ty) == 1 && data)
                        gh_add_ip(h, data);
                }
            }
            json_decref(root);
        }
    }
    if (h->doh_pending == 0) {
        if (h->nip > 0) {
            gh_start_probes(h);
        } else {
            h->state = GH_ACCEL_ERROR;
            snprintf(h->err, sizeof h->err, "DNS 解析失败（DoH 无 A 记录）");
            g.dirty = true;
        }
    }
}

void ghaccel_init(void (*wake)(void *user), void *user) {
    if (g.http) return;
    httpx_host host = { .user = user, .wake = wake };
    g.http = httpx_client_new(&host);
    g.count = 0;
    memset(&g.snap, 0, sizeof g.snap);
    g.dirty = true;
}

void ghaccel_shutdown(void) {
    if (g.http) httpx_client_free(g.http);
    g.http = NULL;
    g.count = 0;
    memset(&g.snap, 0, sizeof g.snap);
    g.dirty = false;
}

bool ghaccel_enabled(void) {
    return g.http != NULL;
}

void ghaccel_probe(const char *host) {
    if (!g.http || !host || !host[0]) return;
    gh_host *h = gh_get(host);
    if (!h) return;
    if (h->state == GH_ACCEL_RESOLVING || h->state == GH_ACCEL_PROBING) return;
    h->state = GH_ACCEL_RESOLVING;
    h->err[0] = 0;
    h->nip = 0;
    h->doh_pending = 0;
    h->probe_done = 0;
    h->done_tick = 0;
    g.dirty = true;
    for (size_t p = 0; p < sizeof k_providers / sizeof k_providers[0]; p++) {
        for (size_t e = 0; e < sizeof k_ecs / sizeof k_ecs[0]; e++) {
            char url[512];
            snprintf(url, sizeof url, k_providers[p], host);
            size_t n = strlen(url);
            snprintf(url + n, sizeof url - n, "&edns_client_subnet=%s", k_ecs[e]);
            gh_doh_ctx *c = (gh_doh_ctx *)malloc(sizeof *c);
            if (!c) continue;
            snprintf(c->host, sizeof c->host, "%s", host);
            httpx_opts o;
            httpx_opts_default(&o);
            o.url = url;
            o.timeout_ms = GH_DOH_TIMEOUT_MS;
            o.max_body = 65536;
            o.user_agent = "CIMTools/" CIM_VER_STR;
            const char *hdrs[] = { "Accept: application/dns-json" };
            o.headers = hdrs;
            o.nheaders = 1;
            if (httpx_request(g.http, &o, gh_doh_done, c)) h->doh_pending++;
            else free(c);
        }
    }
    if (h->doh_pending == 0) {
        h->state = GH_ACCEL_ERROR;
        snprintf(h->err, sizeof h->err, "DNS 请求提交失败");
        g.dirty = true;
    }
}

bool ghaccel_route(const char *host, char *ip, size_t ipcap, char *sni, size_t snicap) {
    gh_host *h = gh_find(host);
    if (!h || h->state != GH_ACCEL_READY) return false;
    if (h->done_tick && GetTickCount64() - h->done_tick > GH_TTL_MS) {
        h->state = GH_ACCEL_IDLE;
        g.dirty = true;
        return false;
    }
    int best = -1;
    for (int i = 0; i < h->nip; i++) {
        if (!h->ok[i]) continue;
        if (best < 0 || h->ms[i] < h->ms[best]) best = i;
    }
    if (best < 0) return false;
    if (ip && ipcap) snprintf(ip, ipcap, "%s", h->ips[best]);
    if (sni && snicap) snprintf(sni, snicap, "%s", gh_sni_for(host));
    return true;
}

static void gh_rebuild_snapshot(void) {
    memset(&g.snap, 0, sizeof g.snap);
    for (int i = 0; i < g.count; i++) {
        gh_host *h = &g.hosts[i];
        gh_accel_host_info *o = &g.snap.hosts[i];
        snprintf(o->host, sizeof o->host, "%s", h->host);
        o->state = h->state;
        o->count = h->nip;
        for (int k = 0; k < h->nip; k++) {
            snprintf(o->ip[k], sizeof o->ip[k], "%s", h->ips[k]);
            o->ms[k] = h->ok[k] ? h->ms[k] : 0;
        }
        int best = -1;
        for (int k = 0; k < h->nip; k++) {
            if (!h->ok[k]) continue;
            if (best < 0 || h->ms[k] < h->ms[best]) best = k;
        }
        if (best >= 0) {
            snprintf(o->best_ip, sizeof o->best_ip, "%s", h->ips[best]);
            o->best_ms = h->ms[best];
        }
        snprintf(o->sni, sizeof o->sni, "%s", gh_sni_for(h->host));
        snprintf(o->err, sizeof o->err, "%s", h->err);
    }
    g.snap.count = g.count;
    g.dirty = false;
}

void ghaccel_tick(void) {
    if (g.http) httpx_client_pump(g.http);
    if (g.dirty) gh_rebuild_snapshot();
}

const gh_accel_snapshot *ghaccel_snapshot(void) {
    if (g.dirty) gh_rebuild_snapshot();
    return &g.snap;
}

int ghaccel_selftest(void) {
    int fails = 0;
    if (!gh_is_ipv4("140.82.114.6")) fails++;
    if (gh_is_ipv4("github.com")) fails++;
    if (gh_is_ipv4("999.1.1.1")) fails++;
    if (strcmp(gh_sni_for("api.github.com"), "github.com")) fails++;
    if (strcmp(gh_sni_for("github.com"), "www.github.com")) fails++;
    if (strcmp(gh_sni_for("release-assets.githubusercontent.com"), "www.github.com")) fails++;
    return fails;
}
