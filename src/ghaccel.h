/* ============================================================================
 *  ghaccel.h —— GitHub 访问加速：DoH 优选 IP + TCP 测速 + 伪造 SNI 路由
 * ----------------------------------------------------------------------------
 *  所有网络操作异步：DoH 与 TCP 测速都走 httpx（libuv + libcurl multi），
 *  结果在主线程 ghaccel_tick() 里汇总；UI 与 updater 只读快照/路由。
 *
 *  ghaccel_route() 给出 (ip, sni) 后，调用方以
 *      URL 主机 = sni（TLS SNI 与证书校验都按它）
 *      Host: 真实域名
 *      CURLOPT_RESOLVE: sni:443:ip
 *  发请求。github.com / www.github.com 都是 GitHub 的有效证书主机，所以
 *  伪造 SNI 的同时仍然保持证书链与主机名校验（不是关闭校验）。
 * ==========================================================================*/
#ifndef CIMTOOLS_GHACCEL_H
#define CIMTOOLS_GHACCEL_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GH_ACCEL_MAX_HOSTS 8
#define GH_ACCEL_MAX_IPS   12

enum {
    GH_ACCEL_IDLE = 0,
    GH_ACCEL_RESOLVING,
    GH_ACCEL_PROBING,
    GH_ACCEL_READY,
    GH_ACCEL_ERROR
};

typedef struct gh_accel_host_info {
    char   host[128];
    int    state;                         /* GH_ACCEL_* */
    int    count;                         /* 解析到的 IP 数 */
    char   ip[GH_ACCEL_MAX_IPS][64];
    double ms[GH_ACCEL_MAX_IPS];          /* 0 = 不可达/未测 */
    char   best_ip[64];
    double best_ms;
    char   sni[64];                       /* 该主机使用的伪造 SNI */
    char   err[128];
} gh_accel_host_info;

typedef struct gh_accel_snapshot {
    int count;
    gh_accel_host_info hosts[GH_ACCEL_MAX_HOSTS];
} gh_accel_snapshot;

void ghaccel_init(void (*wake)(void *user), void *user);
void ghaccel_tick(void);
void ghaccel_shutdown(void);
bool ghaccel_enabled(void);

/* 开始（或刷新）一个主机的 DoH 解析 + TCP 测速；正在跑时忽略。 */
void ghaccel_probe(const char *host);

/* 取当前最优路由（缓存 30 分钟，过期自动失效）。返回 false = 尚无可用路由。 */
bool ghaccel_route(const char *host, char *ip, size_t ipcap, char *sni, size_t snicap);

const gh_accel_snapshot *ghaccel_snapshot(void);
int ghaccel_selftest(void);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_GHACCEL_H */
