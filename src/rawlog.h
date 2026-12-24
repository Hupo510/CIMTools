/* ============================================================================
 *  rawlog.h —— 原始字节流落盘
 * ----------------------------------------------------------------------------
 *  串口数据是"过了这个村没这个店"：UI 卡一帧、标签页在后台、日志视图队列
 *  满了，都不能成为丢字节的理由。所以收包线程拿到字节后走这条独立通路，
 *  不经过 UI、不经过 logview、不看任何可见性判断。
 *
 *  线程约定
 * ----------------------------------------------------------------------------
 *  open / write / flush 由**同一个线程**调用（收包线程）；close 在读线程
 *  join 之后由 UI 线程调用。计数用 Interlocked，其它线程可以随时读。
 *
 *  写盘策略
 * ----------------------------------------------------------------------------
 *  64 KB 缓冲，满了 WriteFile 一次；不满也会每 200 ms 刷一次——低速串口
 *  （115200 下 64 KB 要 5.7 秒）不能等到填满才落盘，否则崩溃丢的就是十几秒
 *  的数据。写失败时未写部分留在缓冲里等下次重试；缓冲满了仍写不进去，才把
 *  这块计入 failed（界面上有红字，不静默）。
 *  文件只共享读：正在接收时用记事本打开也能看。
 * ==========================================================================*/
#ifndef CIMTOOLS_RAWLOG_H
#define CIMTOOLS_RAWLOG_H

#include <stdbool.h>
#include <stddef.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RAWLOG_BUF_SIZE (64u * 1024u)
/* 缓冲不满也最多攒这么久（毫秒）。见上面"写盘策略"。 */
#define RAWLOG_FLUSH_MS 200u

typedef struct rawlog {
    HANDLE file;
    char path[1024];       /* UTF-8，给界面/提示用 */
    wchar_t path_w[1024];  /* 真正传给 Win32 的 */
    unsigned char *buf;    /* 复用：关掉再开不重新申请 */
    size_t len;
    unsigned long long last_flush;   /* 上次刷盘的时刻（GetTickCount64），只由写线程访问 */
    volatile LONG64 bytes;   /* 已成功落盘 */
    volatile LONG64 failed;  /* 写不进去的字节（硬性要求下应为 0） */
    volatile LONG error;     /* 最近一次错误码 */
} rawlog;

/* 在 dir 下新建一份日志：`<tag>_YYYYMMDD_HHMMSS_<pid>.log`（不含槽位 `_p0` 后缀）。
 * 目录不存在会创建。失败返回 false，error 里有系统错误码。
 * 已经打开的先按 discard_empty=false 关掉，避免句柄泄漏。
 * 同名文件已存在（同一进程同一秒重开/另开一路同端口）时，把最后那个数字
 * （pid 部分）依次 +1（`_4404` → `_4405` → `_4406`…），绝不覆盖已有日志。 */
bool rawlog_open(rawlog *r, const wchar_t *dir, const char *tag);

/* 追加原始字节。可在收包循环里每块调用一次，内部按 64 KB 聚合。 */
void rawlog_write(rawlog *r, const void *data, size_t length);

/* 把缓冲写下去；写不进去的部分保留待重试。 */
void rawlog_flush(rawlog *r);

/* flush + 关句柄。discard_empty=true 且从未收到字节时删除空文件
 * （打开串口又马上关掉不该留下一堆 0 字节文件）。缓冲不释放，留给下次复用。 */
void rawlog_close(rawlog *r, bool discard_empty);

/* 释放缓冲。只在页面销毁时调一次，之后这个 rawlog 不能再 open。 */
void rawlog_free(rawlog *r);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_RAWLOG_H */
