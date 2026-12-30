/* ============================================================================
 *  updater.h —— GitHub Releases 检查更新（只查不装，下载安装见步骤 4）
 * ----------------------------------------------------------------------------
 *  数据源：GET https://api.github.com/repos/Hupo510/CIMTools/releases/latest
 *  （该端点自动排除 draft/prerelease）。用 curl/ext/httpx 后台请求，jansson
 *  解析 tag_name / body / assets，与 src/version.h 的当前版本比较。
 *
 *  线程模型与 httpx 铁律一致：请求在 uv 线程跑，完成回调只在 updater_tick()
 *  （界面主线程）里交付；本模块不画任何 UI，界面读 updater_snapshot() 自行
 *  画对话框/toast。
 *
 *  自动检查：updater_tick() 在启动 5 秒后触发一次 updater_check(false)，
 *  受 config.json 的 update.auto_check 与 state.json 的 update.last_check
 *  （24 小时间隔）约束；手动检查不受间隔限制。
 * ==========================================================================*/
#ifndef CIMTOOLS_UPDATER_H
#define CIMTOOLS_UPDATER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UP_IDLE = 0,      /* 还没查过 */
    UP_CHECKING,      /* 请求在途 */
    UP_AVAILABLE,     /* 发现新版本（latest/notes/exe_url 有效） */
    UP_UPTODATE,      /* 已是最新（或该版本被用户跳过） */
    UP_ERROR,         /* 失败，err 有原因 */
    UP_DOWNLOADING,   /* 新版 exe 下载在途 */
    UP_READY          /* 下载完成且 SHA256 校验通过，new_exe 可安装 */
} updater_state;

typedef struct {
    int  state;               /* updater_state */
    bool manual;              /* 本次检查是否手动触发（决定失败要不要弹提示） */
    char latest[32];          /* 最新版本号，不带 v 前缀 */
    char notes[8192];         /* Release 正文（更新日志），超长截断 */
    char page_url[512];       /* Release 页面（html_url），浏览器打开用 */
    char exe_url[1024];       /* 裸 exe 资产（CIMTools.exe）下载地址 */
    char sha256[65];          /* 期望 SHA256（小写 hex）；API 没给 digest 时为空 */
    long long exe_size;       /* 资产字节数，0 = 未知 */
    char err[256];            /* 失败原因（成功时为空串） */
    char new_exe[1024];       /* UP_READY 时：已校验的新 exe 完整路径（UTF-8） */
    /* 下载进度：uv 线程经 InterlockedExchange64 写入，UI 逐帧读（显示用途，
     * 两个值短暂不一致无碍）。dl_total 为 0 表示服务器没给 Content-Length。 */
    long long dl_total;
    long long dl_now;
} updater_info;

/* 建 httpx 客户端。wake 与其余模块相同：后台完成时敲醒主循环。 */
void updater_init(void (*wake)(void *user), void *user);
/* 停客户端、清状态。进程退出前调一次（可重复调）。 */
void updater_shutdown(void);
/* 每帧调：泵完成队列 + 启动延迟自动检查调度。 */
void updater_tick(void);
/* 触发一次检查。正在查时忽略；manual=false 走自动检查的开关与间隔约束。 */
void updater_check(bool manual);
/* 下载新版本到 <配置目录>\update\：优先下 CIMTools.exe.deflate（raw DEFLATE）
 * 解压，没有则下裸 CIMTools.exe；流式写 .part + Range 断点续传，网络失败自动
 * 重试。最终按裸 exe 的 SHA256（Release 资产 digest，缺失则拒绝下载）校验后
 * 转 UP_READY。UP_ERROR 状态下也可调用（手动重试，沿用已有 .part）。 */
void updater_download(void);
/* 安装 UP_READY 的新版本：探测本 exe 目录可写 → 启动新 exe 的 --apply-update
 * 模式（等本进程退出后替换并重启）。返回 true 表示更新进程已启动，调用方
 * 应随即退出应用（cui_app_quit）；false 表示不可自动更新，err 有原因，
 * 界面回退到「打开下载页」。 */
bool updater_apply(void);
/* 当前快照（进程内有效，逐帧读）。 */
const updater_info *updater_snapshot(void);
/* 版本解析/比较自测，返回失败条数（0 = 全过）。--selftest 用。 */
int updater_selftest(void);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_UPDATER_H */
