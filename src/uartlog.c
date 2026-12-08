/* ============================================================================
 *  uartlog.c —— 一路串口的"输出日志"（事件流水）
 * ----------------------------------------------------------------------------
 *  实现只有三件事：拼路径、按行写、每次写完刷盘。
 *
 *  为什么用 FILE* 而不是 rawlog 那套 64 KB 缓冲：事件是"一下一下"来的，一天
 *  也就几千行；缓冲的意义是吞吐，而这里要的是"崩了也别丢最后一行"。所以每条
 *  都 fflush，代价是一次 write(2)，在毫秒级操作面前可以忽略。
 * ==========================================================================*/
#include "uartlog.h"

#include "appconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

struct uartlog {
    FILE *fp;
    char path[1024];       /* UTF-8，给日志视图用 */
    wchar_t path_w[1024];  /* 真正传给 _wfopen 的 */
};

/* 前缀列宽固定：级别 5（ERROR 正好 5，其余补空格）、类别 4。两个空格隔开，
 * 于是正文从同一列开始——日志视图里竖着扫一眼就能分出是哪一类。 */
static const char *const k_levels[] = { "INFO", "WARN", "ERROR" };
static const char *const k_cats[] = { "PORT", "CFG", "SEND", "FIND", "APP" };

/* 端口名进文件名：只留字母数字与 -_，其余换成 _。COM 名本来就只有这些，
 * 这一步是给"用户自定义标签"兜底——文件名里出现冒号/斜杠会直接打不开。 */
static void uartlog_tag(const char *port, char *out, size_t cap) {
    size_t k = 0;
    for (const char *s = (port && port[0]) ? port : "port"; *s && k + 1 < cap; s++) {
        char c = *s;
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_';
        out[k++] = ok ? c : '_';
    }
    out[k] = 0;
}

uartlog *uartlog_open(const char *port, int slot) {
    uartlog *log = (uartlog *)calloc(1, sizeof *log);
    if (!log) return NULL;

    /* 与原始日志同一个目录（<配置目录>\logs）：用户排查时两个文件挨着，
     * 不用在两个地方找。目录不存在就建一个，权限不够则静默降级。 */
    const wchar_t *base = cim_config_dir_w();
    if (!base || !base[0]) return log;
    wchar_t dir[1024];
    if (_snwprintf(dir, sizeof dir / sizeof dir[0], L"%ls\\logs", base) < 0) return log;
    CreateDirectoryW(dir, NULL);   /* 已存在会返回失败，正是我们要的结果 */

    char tag[64];
    uartlog_tag(port, tag, sizeof tag);
    if (_snwprintf(log->path_w, sizeof log->path_w / sizeof log->path_w[0],
                   L"%ls\\events-%hs-%d.log", dir, tag, slot) < 0)
        return log;
    WideCharToMultiByte(CP_UTF8, 0, log->path_w, -1, log->path, sizeof log->path, NULL, NULL);

    /* "wb"：每次槽位分配都从空开始。事件日志说的是"这一路现在"的事，上一次
     * 用同一个槽位的那台设备不该混进来。 */
    log->fp = _wfopen(log->path_w, L"wb");
    return log;
}

void uartlog_close(uartlog *log) {
    if (!log) return;
    if (log->fp) fclose(log->fp);
    free(log);
}

bool uartlog_ready(const uartlog *log) { return log && log->fp != NULL; }

const char *uartlog_path(const uartlog *log) { return log ? log->path : ""; }

void uartlog_write(uartlog *log, uartlog_level level, uartlog_cat cat, const char *fmt, ...) {
    if (!log || !log->fp || !fmt) return;
    if ((unsigned)level > (unsigned)UARTLOG_ERROR) level = UARTLOG_INFO;
    if ((unsigned)cat > (unsigned)UARTLOG_APP) cat = UARTLOG_APP;

    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    /* 一条事件一行：消息里带进来的换行（设备描述、系统错误文本）压成空格，
     * 否则"一行一件事"的节奏就断了，日志视图的行号与搜索也跟着失真。 */
    for (char *p = msg; *p; p++)
        if (*p == '\r' || *p == '\n' || *p == '\t') *p = ' ';

    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(log->fp, "%04u-%02u-%02u %02u:%02u:%02u.%03u  %-5s  %-4s  %s\n",
            (unsigned)t.wYear, (unsigned)t.wMonth, (unsigned)t.wDay,
            (unsigned)t.wHour, (unsigned)t.wMinute, (unsigned)t.wSecond, (unsigned)t.wMilliseconds,
            k_levels[level], k_cats[cat], msg);
    fflush(log->fp);   /* 见文件头：事件量小，宁可每条都落盘 */
}
