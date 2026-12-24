/* ============================================================================
 *  rawlog.c —— 原始字节流落盘（见 rawlog.h 的线程与写盘约定）
 * ==========================================================================*/
#include "rawlog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 端口名转文件名：只留字母数字、下划线和短横，其余换成 '_'。
 * Windows 文件名里 <>:"/\|?* 都不合法，端口名虽然通常就是 COM3，但不能赌。 */
static void rawlog_safe_name(char *out, size_t cap, const char *tag) {
    size_t o = 0;
    for (const char *s = tag; s && *s && o + 1 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z') || c == '_' || c == '-';
        out[o++] = ok ? (char)c : '_';
    }
    out[o] = 0;
    if (!o) snprintf(out, cap, "port");
}

bool rawlog_open(rawlog *r, const wchar_t *dir, const char *tag) {
    if (!r) return false;
    if (r->file) rawlog_close(r, false);
    r->error = 0;
    r->bytes = 0;
    r->failed = 0;
    r->path[0] = 0;
    r->path_w[0] = 0;
    if (!dir || !dir[0]) {
        r->error = ERROR_PATH_NOT_FOUND;
        return false;
    }
    if (!r->buf) {
        r->buf = (unsigned char *)malloc(RAWLOG_BUF_SIZE);
        if (!r->buf) {
            r->error = ERROR_NOT_ENOUGH_MEMORY;
            return false;
        }
    }
    r->len = 0;
    r->last_flush = GetTickCount64();

    CreateDirectoryW(dir, NULL);   /* 已存在返回 ERROR_ALREADY_EXISTS，不算错 */

    char safe[64];
    rawlog_safe_name(safe, sizeof safe, tag && tag[0] ? tag : "port");
    SYSTEMTIME t;
    GetLocalTime(&t);
    /* 文件名：`COM3_20261224_172429_4404.log`（端口_日期_时间_PID，不带 _p0）。
     * 同一秒撞名（如清理/另存换文件极快，或两个标签同时写同一端口）时把最后
     * 一个数字（PID 段）加 1 规避：4404 → 4405 → 4406…。CREATE_ALWAYS 不能
     * 覆盖已有文件，100000 次都找不到空位才报错返回。 */
    char name[192];
    wchar_t wname[192];
    unsigned long long last_num = (unsigned long long)GetCurrentProcessId();
    bool found = false;
    for (unsigned attempt = 0; attempt < 100000u; attempt++, last_num++) {
        snprintf(name, sizeof name, "%s_%04d%02d%02d_%02d%02d%02d_%llu.log",
                 safe, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, last_num);
        if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, (int)(sizeof wname / sizeof wname[0]))) {
            r->error = GetLastError();
            return false;
        }
        if (_snwprintf(r->path_w, sizeof r->path_w / sizeof r->path_w[0],
                       L"%ls\\%ls", dir, wname) < 0) {
            r->path_w[0] = 0;
            r->error = ERROR_BUFFER_OVERFLOW;
            return false;
        }
        if (GetFileAttributesW(r->path_w) == INVALID_FILE_ATTRIBUTES) {
            found = true;
            break;
        }
    }
    if (!found) {
        r->path_w[0] = 0;
        r->error = ERROR_FILE_EXISTS;
        return false;
    }
    if (!WideCharToMultiByte(CP_UTF8, 0, r->path_w, -1, r->path,
                             (int)sizeof r->path, NULL, NULL))
        r->path[0] = 0;

    /* FILE_APPEND_DATA：每次写都落在文件末尾，不与任何"当前位置"纠缠。
     * 只共享读：两个实例不会同时往一份日志里追加。 */
    r->file = CreateFileW(r->path_w, FILE_APPEND_DATA,
                          FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);
    if (r->file == INVALID_HANDLE_VALUE) {
        r->file = NULL;
        r->error = GetLastError();
        return false;
    }
    return true;
}

void rawlog_flush(rawlog *r) {
    if (!r || !r->file || !r->len) return;
    size_t off = 0;
    while (off < r->len) {
        size_t left = r->len - off;
        DWORD chunk = (DWORD)(left > 0x10000000u ? 0x10000000u : left);
        DWORD wrote = 0;
        if (!WriteFile(r->file, r->buf + off, chunk, &wrote, NULL) || !wrote) {
            DWORD err = GetLastError();
            r->error = (LONG)(err ? err : ERROR_WRITE_FAULT);
            break;
        }
        off += wrote;
    }
    if (off) {
        InterlockedExchangeAdd64(&r->bytes, (LONG64)off);
        if (off < r->len) memmove(r->buf, r->buf + off, r->len - off);
        r->len -= off;
    }
    r->last_flush = GetTickCount64();
}

void rawlog_write(rawlog *r, const void *data, size_t length) {
    if (!r || !data || !length || !r->file || !r->buf) return;
    const unsigned char *p = (const unsigned char *)data;
    while (length) {
        size_t room = RAWLOG_BUF_SIZE - r->len;
        if (!room) {
            rawlog_flush(r);
            room = RAWLOG_BUF_SIZE - r->len;
            if (!room) {   /* 磁盘写不进去：这块只能记失败，不能假装写成功 */
                InterlockedExchangeAdd64(&r->failed, (LONG64)length);
                return;
            }
        }
        size_t take = length < room ? length : room;
        memcpy(r->buf + r->len, p, take);
        r->len += take;
        p += take;
        length -= take;
        if (r->len == RAWLOG_BUF_SIZE) rawlog_flush(r);
    }
    /* 时间兜底：低速率下 64 KB 要好几秒才填满，这段时间里字节只在内存里——
     * 状态栏会显示"落盘 0"，进程意外退出还会整段丢掉。最多攒 RAWLOG_FLUSH_MS。 */
    if (r->len && GetTickCount64() - r->last_flush >= RAWLOG_FLUSH_MS) rawlog_flush(r);
}

void rawlog_close(rawlog *r, bool discard_empty) {
    if (!r) return;
    if (r->file) {
        rawlog_flush(r);
        if (r->len) {
            InterlockedExchangeAdd64(&r->failed, (LONG64)r->len);
            r->len = 0;
        }
        CloseHandle(r->file);
        r->file = NULL;
        if (discard_empty && r->bytes == 0 && r->failed == 0 && r->path_w[0]) {
            DeleteFileW(r->path_w);
            r->path_w[0] = 0;
            r->path[0] = 0;
        }
    }
    r->len = 0;
}

void rawlog_free(rawlog *r) {
    if (!r) return;
    rawlog_close(r, false);
    free(r->buf);
    r->buf = NULL;
}
