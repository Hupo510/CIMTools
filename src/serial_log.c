/* ============================================================================
 *  src/serial_log.c —— 串口原始日志目录、统计与清理（见 serial_log.h）
 * ==========================================================================*/
#include "serial_log.h"

#include "appconfig.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define SLD_PATH_CAP 1024

static bool sld_u8_to_w(const char *u8, wchar_t *out, int cap) {
    if (!out || cap <= 0) return false;
    out[0] = 0;
    if (!u8 || !u8[0]) return true;
    int n = MultiByteToWideChar(CP_UTF8, 0, u8, -1, out, cap);
    if (n <= 0) { out[0] = 0; return false; }
    out[cap - 1] = 0;
    return true;
}

static bool sld_w_to_u8(const wchar_t *w, char *out, int cap) {
    if (!out || cap <= 0) return false;
    out[0] = 0;
    if (!w || !w[0]) return true;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
    if (n <= 0) { out[0] = 0; return false; }
    out[cap - 1] = 0;
    return true;
}

/* 去掉末尾多余的 \ /；根目录 C:\ 保留长度 3 不动。 */
static void sld_strip_slash(wchar_t *s) {
    if (!s) return;
    size_t n = wcslen(s);
    while (n > 3 && (s[n - 1] == L'\\' || s[n - 1] == L'/')) {
        s[--n] = 0;
    }
}

static unsigned long long sld_ft_u64(FILETIME ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return u.QuadPart;
}

/* 拼接子路径：dir 已带结尾 \（如 C:\）时不再重复加分隔符。 */
static void sld_join(wchar_t *out, int cap, const wchar_t *dir, const wchar_t *name) {
    size_t n = dir ? wcslen(dir) : 0;
    bool sep = n > 0 && dir[n - 1] != L'\\' && dir[n - 1] != L'/';
    _snwprintf(out, cap, L"%ls%ls%ls", dir ? dir : L"", sep ? L"\\" : L"", name ? name : L"");
    out[cap - 1] = 0;
}

void serial_log_dir_default_w(wchar_t *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    const wchar_t *base = cim_config_dir_w();
    if (!base || !base[0]) return;
    wchar_t joined[SLD_PATH_CAP];
    sld_join(joined, SLD_PATH_CAP, base, L"logs");
    wchar_t full[SLD_PATH_CAP];
    DWORD n = GetFullPathNameW(joined, SLD_PATH_CAP, full, NULL);
    const wchar_t *use = (n > 0 && n < SLD_PATH_CAP) ? full : joined;
    wcsncpy(out, use, (size_t)cap - 1);
    out[cap - 1] = 0;
    sld_strip_slash(out);
}

void serial_log_dir_default(char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    wchar_t w[SLD_PATH_CAP];
    serial_log_dir_default_w(w, SLD_PATH_CAP);
    sld_w_to_u8(w, out, (int)cap);
}

void serial_log_dir_resolve_w(wchar_t *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    const char *cfg = cim_config_uart_log_dir();
    if (cfg && cfg[0]) {
        wchar_t w[SLD_PATH_CAP];
        if (sld_u8_to_w(cfg, w, SLD_PATH_CAP)) {
            wchar_t full[SLD_PATH_CAP];
            DWORD n = GetFullPathNameW(w, SLD_PATH_CAP, full, NULL);
            if (n > 0 && n < SLD_PATH_CAP) {
                wcsncpy(out, full, (size_t)cap - 1);
                out[cap - 1] = 0;
                sld_strip_slash(out);
                return;
            }
        }
    }
    serial_log_dir_default_w(out, cap);
}

void serial_log_dir_resolve(char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    wchar_t w[SLD_PATH_CAP];
    serial_log_dir_resolve_w(w, SLD_PATH_CAP);
    sld_w_to_u8(w, out, (int)cap);
}

bool serial_log_dir_ensure_w(const wchar_t *dir_w) {
    if (!dir_w || !dir_w[0]) return false;
    if (wcslen(dir_w) >= SLD_PATH_CAP) return false;
    if (wcschr(dir_w, L'*') || wcschr(dir_w, L'?')) return false;

    wchar_t w[SLD_PATH_CAP];
    wcsncpy(w, dir_w, SLD_PATH_CAP - 1);
    w[SLD_PATH_CAP - 1] = 0;
    sld_strip_slash(w);

    /* 逐级建目录：盘符根跳过索引 3；UNC 要跳过 \\server\share 前缀，
     * 避免对 \\server 调 CreateDirectoryW。 */
    size_t start = 3;
    if (w[0] == L'\\' && w[1] == L'\\') {
        size_t k = 2;
        while (w[k] && w[k] != L'\\') k++;   /* server 末尾 */
        if (w[k] == L'\\') {
            k++;
            while (w[k] && w[k] != L'\\') k++;   /* share 末尾 */
        }
        start = w[k] == L'\\' ? k + 1 : k;
    }
    for (size_t i = start; w[i]; i++) {
        if (w[i] == L'\\' || w[i] == L'/') {
            wchar_t saved = w[i];
            w[i] = 0;
            if (w[0] && !CreateDirectoryW(w, NULL) &&
                GetLastError() != ERROR_ALREADY_EXISTS) {
                w[i] = saved;
                return false;
            }
            w[i] = saved;
        }
    }
    if (!CreateDirectoryW(w, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;

    DWORD a = GetFileAttributesW(w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

/* 写入测试：创建一个临时文件再删掉，确认目录真正可写（ACL/只读属性）。 */
static bool sld_test_writable_w(const wchar_t *dir_w) {
    wchar_t tmp[SLD_PATH_CAP];
    for (unsigned i = 0; i < 8; i++) {
        wchar_t name[96];
        _snwprintf(name, 96, L".cim_dir_check_%lu_%u.tmp",
                   (unsigned long)GetCurrentProcessId(), i);
        name[95] = 0;
        sld_join(tmp, SLD_PATH_CAP, dir_w, name);
        HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                               FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);   /* DELETE_ON_CLOSE：关句柄即删除，不留文件 */
            return true;
        }
        if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS)
            return false;
    }
    return false;
}

bool serial_log_dir_prepare(const char *input, char *out, size_t out_cap,
                            char *err, size_t err_cap) {
    if (out && out_cap) out[0] = 0;
    if (err && err_cap) err[0] = 0;
    if (!input) input = "";

    /* 去首尾空白 */
    char trimmed[SLD_PATH_CAP];
    while (*input == ' ' || *input == '\t' || *input == '\r' || *input == '\n') input++;
    size_t n = strlen(input);
    while (n > 0 && (input[n - 1] == ' ' || input[n - 1] == '\t' ||
                     input[n - 1] == '\r' || input[n - 1] == '\n')) n--;
    if (n >= sizeof trimmed) {
        if (err && err_cap) snprintf(err, err_cap, "路径太长（最多 %d 字符）", SLD_PATH_CAP - 8);
        return false;
    }
    memcpy(trimmed, input, n);
    trimmed[n] = 0;
    if (!n) {
        if (err && err_cap) snprintf(err, err_cap, "请输入日志目录的绝对路径");
        return false;
    }

    wchar_t w[SLD_PATH_CAP];
    if (!sld_u8_to_w(trimmed, w, SLD_PATH_CAP) || !w[0]) {
        if (err && err_cap) snprintf(err, err_cap, "路径包含无效字符");
        return false;
    }
    /* 只接受盘符绝对路径（C:\...）或 UNC（\\server\share\...），不做当前目录相对解析 */
    bool abs_path = (w[0] && w[1] == L':') || (w[0] == L'\\' && w[1] == L'\\');
    if (!abs_path) {
        if (err && err_cap) snprintf(err, err_cap, "请输入绝对路径，例如 D:\\serial-logs");
        return false;
    }

    wchar_t full[SLD_PATH_CAP];
    DWORD flen = GetFullPathNameW(w, SLD_PATH_CAP, full, NULL);
    if (flen == 0 || flen >= SLD_PATH_CAP) {
        if (err && err_cap) snprintf(err, err_cap, "路径太长或无法规范化");
        return false;
    }
    sld_strip_slash(full);

    DWORD attr = GetFileAttributesW(full);
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        if (err && err_cap) snprintf(err, err_cap, "这个路径已存在且是一个文件，请选择目录");
        return false;
    }
    if (!serial_log_dir_ensure_w(full)) {
        unsigned long e = GetLastError();
        if (err && err_cap)
            snprintf(err, err_cap, "无法创建目录（系统错误 %lu），请检查路径权限", e);
        return false;
    }
    if (!sld_test_writable_w(full)) {
        unsigned long e = GetLastError();
        if (err && err_cap)
            snprintf(err, err_cap, "目录不可写（系统错误 %lu），串口日志可能写不进去", e);
        return false;
    }

    if (!sld_w_to_u8(full, out, (int)out_cap)) {
        if (err && err_cap) snprintf(err, err_cap, "路径编码转换失败");
        return false;
    }
    return true;
}

/* 请求 GENERIC_WRITE 但不共享写来探测写占用：文件若正被以写入方式持有
 * （rawlog 的 FILE_APPEND_DATA 且只共享读），这里会返回 ERROR_SHARING_VIOLATION。
 * 注意 dwDesiredAccess=0 在 Windows 上只查元数据、不检查共享冲突，探测不出来。 */
static bool sld_file_busy_w(const wchar_t *path) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return false;
    }
    DWORD e = GetLastError();
    return e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION;
}

void serial_log_stats_scan(const wchar_t *dir_w, serial_log_stats *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!dir_w || !dir_w[0]) return;
    DWORD attr = GetFileAttributesW(dir_w);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return;
    out->exists = true;

    wchar_t pattern[SLD_PATH_CAP];
    sld_join(pattern, SLD_PATH_CAP, dir_w, L"*.log");
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) return;

    FILETIME now_ft;
    GetSystemTimeAsFileTime(&now_ft);
    unsigned long long now64 = sld_ft_u64(now_ft);
    const unsigned long long day64 = 86400ULL * 10000000ULL;

    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        unsigned long long size = ((unsigned long long)fd.nFileSizeHigh << 32) |
                                  (unsigned long long)fd.nFileSizeLow;
        unsigned long long mt = sld_ft_u64(fd.ftLastWriteTime);
        wchar_t full[SLD_PATH_CAP];
        sld_join(full, SLD_PATH_CAP, dir_w, fd.cFileName);
        bool busy = sld_file_busy_w(full);

        out->file_count++;
        out->total_bytes += size;
        if (mt) {
            if (!out->oldest_mtime || mt < out->oldest_mtime) out->oldest_mtime = mt;
            if (mt > out->newest_mtime) out->newest_mtime = mt;
        }
        if (busy) {
            out->busy_count++;
            out->busy_bytes += size;
            continue;
        }
        unsigned long long age = now64 > mt ? (now64 - mt) : 0;
        if (age > 7ULL * day64) {
            out->old7_count++;
            out->old7_bytes += size;
        }
        if (age > 30ULL * day64) {
            out->old30_count++;
            out->old30_bytes += size;
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
}

bool serial_log_clean(const wchar_t *dir_w, int days, serial_log_clean_result *out) {
    if (out) memset(out, 0, sizeof *out);
    if (!dir_w || !dir_w[0]) return false;
    DWORD attr = GetFileAttributesW(dir_w);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;

    unsigned long long cutoff = 0;
    if (days > 0) {
        FILETIME now_ft;
        GetSystemTimeAsFileTime(&now_ft);
        unsigned long long now64 = sld_ft_u64(now_ft);
        unsigned long long span = (unsigned long long)days * 86400ULL * 10000000ULL;
        cutoff = now64 > span ? now64 - span : 0;
    }

    wchar_t pattern[SLD_PATH_CAP];
    sld_join(pattern, SLD_PATH_CAP, dir_w, L"*.log");
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) return true;

    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        unsigned long long mt = sld_ft_u64(fd.ftLastWriteTime);
        if (days > 0 && !(mt < cutoff)) continue;

        wchar_t full[SLD_PATH_CAP];
        sld_join(full, SLD_PATH_CAP, dir_w, fd.cFileName);
        unsigned long long size = ((unsigned long long)fd.nFileSizeHigh << 32) |
                                  (unsigned long long)fd.nFileSizeLow;
        if (DeleteFileW(full)) {
            if (out) {
                out->deleted_count++;
                out->deleted_bytes += size;
            }
        } else if (out) {
            out->skipped_count++;
            if (!out->error_code) out->error_code = GetLastError();
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return true;
}

void serial_log_format_size(unsigned long long bytes, char *out, size_t cap) {
    if (!out || cap == 0) return;
    const double kb = 1024.0, mb = kb * 1024.0, gb = mb * 1024.0, tb = gb * 1024.0;
    double b = (double)bytes;
    if (bytes < 1024ULL) snprintf(out, cap, "%llu B", bytes);
    else if (b < mb) snprintf(out, cap, "%.1f KB", b / kb);
    else if (b < gb) snprintf(out, cap, "%.2f MB", b / mb);
    else if (b < tb) snprintf(out, cap, "%.2f GB", b / gb);
    else snprintf(out, cap, "%.2f TB", b / tb);
}

void serial_log_format_time(unsigned long long filetime, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!filetime) return;
    ULARGE_INTEGER u;
    u.QuadPart = filetime;
    FILETIME ft, local;
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    SYSTEMTIME st;
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return;
    snprintf(out, cap, "%04u-%02u-%02u %02u:%02u",
             (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
             (unsigned)st.wHour, (unsigned)st.wMinute);
}
