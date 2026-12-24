/* ============================================================================
 *  serial_log.h —— 串口原始日志目录解析、大小统计与旧日志清理
 * ----------------------------------------------------------------------------
 *  串口收包线程通过 rawlog 把原始字节写入：
 *      <自定义 uart.log_dir>（为空时默认 <配置目录>\logs）
 *  本模块给设置抽屉和 uv_port.c 提供统一的路径解析/检查、统计与安全清理：
 *    · 统计与清理只针对**目标目录直属的 *.log 普通文件**；不递归子目录、
 *      不跟随符号链接/重解析点、不碰非 .log 文件；
 *    · 清理按文件**最后修改时间**判断新旧；正在被本程序或其它实例写入的文件
 *      由 Windows 共享模式（rawlog 只给 FILE_SHARE_READ）保证 DeleteFile 失败，
 *      统一计入 skipped，绝不会删掉正在接收的数据；
 *    · 目录准备（serial_log_dir_prepare）会做绝对路径规范化、递归建目录与
 *      写入测试，保证配置落盘后真正可用。
 * ==========================================================================*/
#ifndef CIMTOOLS_SERIAL_LOG_H
#define CIMTOOLS_SERIAL_LOG_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct serial_log_stats {
    unsigned long long file_count;       /* .log 文件总数 */
    unsigned long long total_bytes;      /* 所有 .log 累计字节 */
    unsigned long long busy_count;       /* 当前正在写入（占用）的文件数 */
    unsigned long long busy_bytes;       /* 正在写入文件的总字节 */
    unsigned long long old7_count;       /* 最后修改超过 7 天且未占用的文件数 */
    unsigned long long old7_bytes;       /* 对应字节数（清理 7 天前预计释放量） */
    unsigned long long old30_count;      /* 最后修改超过 30 天且未占用的文件数 */
    unsigned long long old30_bytes;      /* 对应字节数 */
    unsigned long long oldest_mtime;     /* FILETIME 原值（没有文件时为 0） */
    unsigned long long newest_mtime;     /* FILETIME 原值（没有文件时为 0） */
    bool exists;                         /* 目录是否存在 */
} serial_log_stats;

typedef struct serial_log_clean_result {
    unsigned long long deleted_count;
    unsigned long long deleted_bytes;
    unsigned long long skipped_count;    /* 符合天数但删不掉（正在写入/权限等） */
    unsigned long error_code;            /* 最近一次删除失败的系统错误码 */
} serial_log_clean_result;

/* 默认目录：<配置目录>\logs（UTF-8 或宽字符）。 */
void serial_log_dir_default(char *out, size_t cap);
void serial_log_dir_default_w(wchar_t *out, int cap);

/* 当前生效的写入目录：配置 uart.log_dir 非空时用它（规范化绝对路径），否则默认目录。 */
void serial_log_dir_resolve(char *out, size_t cap);
void serial_log_dir_resolve_w(wchar_t *out, int cap);

/* 递归确保目录存在（不做写入测试；供打开串口/打开资源管理器前调用）。 */
bool serial_log_dir_ensure_w(const wchar_t *dir_w);

/* 把用户输入的路径规范化为绝对路径、去掉末尾反斜杠、递归建目录并做写入测试。
 * 成功时把规范化后的 UTF-8 路径写进 out；失败返回 false 并把原因写入 err。 */
bool serial_log_dir_prepare(const char *input, char *out, size_t out_cap,
                            char *err, size_t err_cap);

/* 扫描 dir_w 下的 *.log 统计；目录不存在时 out->exists=false、其余为 0。 */
void serial_log_stats_scan(const wchar_t *dir_w, serial_log_stats *out);

/* 清理 dir_w 直属的旧 .log：
 *   days > 0：只删最后修改时间早于 days 天的日志；
 *   days <= 0：删全部未在写入的日志。
 * 正在写入/无权限的文件计入 skipped_count。返回 false 仅表示目录本身不可用。 */
bool serial_log_clean(const wchar_t *dir_w, int days, serial_log_clean_result *out);

/* 人性化字节数（B/KB/MB/GB/TB，1024 进制）与 FILETIME 格式化（YYYY-MM-DD HH:MM）。 */
void serial_log_format_size(unsigned long long bytes, char *out, size_t cap);
void serial_log_format_time(unsigned long long filetime, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_SERIAL_LOG_H */
