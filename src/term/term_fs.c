/* ============================================================================
 *  term_fs.c —— 终端的虚拟工作目录与文件操作
 * ----------------------------------------------------------------------------
 *  设计上的两条铁律写在 term_fs.h 里（不改进程 cwd、路径 UTF-8 进出），这里
 *  只补充实现上的取舍：
 *
 *  一、为什么全是宽字符 API
 *      文件名的编码在 NTFS 上是 UTF-16，用 ANSI 版本（FindFirstFileA 之类）
 *      会按当前代码页做一次有损转换：中文、日文、emoji 的文件名要么打不开，
 *      要么显示成问号。程序里所有文本都是 UTF-8，所以进出各转一次，中间
 *      全程 UTF-16。
 *
 *  二、归一化为什么自己写
 *      PathCchCanonicalize 要求先拼好绝对路径且路径必须存在；GetFullPathName
 *      会去问文件系统。终端要的是"纯字符串归一化"：`cd ..\..\nope` 这种
 *      不存在的路径也要能算出来（然后由 cd 自己报"目录不存在"），所以这里
 *      按段扫描，遇到 ".." 就弹一层，纯字符串处理，不碰磁盘。
 *
 *  三、删除的护栏
 *      `rm -r` 是终端里最容易手滑的命令。这里只拦两种"删了就回不来"的情况：
 *      盘符根（`C:\`）和只剩一段的路径（`C:\Windows`）。再往下的路径照删——
 *      那正是用户要的。
 * ==========================================================================*/

#include "term_fs.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 *  一、编码转换与错误信息
 * ==========================================================================*/

static bool fs_to_wide(const char *u8, wchar_t *w, size_t wcap) {
    if (!u8 || !w || wcap == 0) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, (int)wcap);
    return n > 0;
}

static bool fs_to_utf8(const wchar_t *w, char *u8, size_t cap) {
    if (!w || !u8 || cap == 0) return false;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, u8, (int)cap, NULL, NULL);
    return n > 0;
}

/* Win32 错误号 → 一句中文。只覆盖终端里真会碰到的几种，其余带上编号，
 * 用户搜得到，比"操作失败"有用。 */
static void fs_err_win(DWORD e, const char *what, char *err, size_t errcap) {
    if (!err || !errcap) return;
    const char *why;
    switch (e) {
    case ERROR_FILE_NOT_FOUND:      why = "找不到文件"; break;
    case ERROR_PATH_NOT_FOUND:      why = "找不到路径"; break;
    case ERROR_ACCESS_DENIED:       why = "拒绝访问（只读或被占用）"; break;
    case ERROR_SHARING_VIOLATION:   why = "文件被别的程序占用"; break;
    case ERROR_ALREADY_EXISTS:      why = "已经存在"; break;
    case ERROR_FILE_EXISTS:         why = "文件已经存在"; break;
    case ERROR_DIR_NOT_EMPTY:       why = "目录不是空的（要递归删除用 -r）"; break;
    case ERROR_DIRECTORY:           why = "不是目录"; break;
    case ERROR_DISK_FULL:           why = "磁盘空间不足"; break;
    case ERROR_FILENAME_EXCED_RANGE:why = "路径太长"; break;
    case ERROR_INVALID_NAME:        why = "文件名不合法"; break;
    default:                        why = "系统错误"; break;
    }
    snprintf(err, errcap, "%s：%s（%lu）", what, why, (unsigned long)e);
}

static void fs_err(const char *what, char *err, size_t errcap) {
    fs_err_win(GetLastError(), what, err, errcap);
}

/* ============================================================================
 *  二、路径归一化
 * ==========================================================================*/

static bool fs_sep(char c) { return c == '\\' || c == '/'; }

bool term_fs_resolve(const char *cwd, const char *in, char *out, size_t cap) {
    char buf[TERM_PATH_CAP * 2];
    const char *src = in ? in : "";
    size_t n = 0, sl = strlen(src);

    if (!out || cap < 4) return false;
    /* 绝对路径：以分隔符开头（根相对）或 "X:" 开头。其余一律接在 cwd 后面。 */
    bool absolute = sl > 0 && (fs_sep(src[0]) || (sl >= 2 && src[1] == ':'));
    if (!absolute) {
        if (!cwd || !cwd[0]) return false;
        n = strlen(cwd);
        if (n >= sizeof buf) return false;
        memcpy(buf, cwd, n);
    }
    if (n + sl + 2 >= sizeof buf) return false;
    if (n > 0 && !fs_sep(buf[n - 1])) buf[n++] = '\\';
    memcpy(buf + n, src, sl);
    n += sl;
    buf[n] = 0;

    /* 逐段归一化。".." 弹一层，"." 与空段（重复分隔符）跳过。 */
    size_t o = 0;
    size_t seg[128];
    int depth = 0;
    const char *p = buf;
    if (p[0] && p[1] == ':') {                 /* 盘符原样保留，不算一层 */
        if (cap < 3) return false;
        out[o++] = (char)toupper((unsigned char)p[0]);   /* d: 与 D: 是同一个盘 */
        out[o++] = ':';
        p += 2;
    } else if (fs_sep(p[0]) && fs_sep(p[1])) {  /* UNC：\\server\share */
        if (cap < 3) return false;
        out[o++] = '\\';
        out[o++] = '\\';
        p += 2;
    }
    while (*p) {
        while (fs_sep(*p)) p++;
        if (!*p) break;
        const char *q = p;
        while (*p && !fs_sep(*p)) p++;
        size_t len = (size_t)(p - q);
        if (len == 1 && q[0] == '.') continue;
        if (len == 2 && q[0] == '.' && q[1] == '.') {
            if (depth > 0) o = seg[--depth];
            continue;
        }
        if (o + len + 2 >= cap || depth >= (int)(sizeof seg / sizeof seg[0])) return false;
        size_t start = o;
        /* 上一段末尾不是分隔符就补一个。盘符 "C:" 也要补——"C:a\b" 是
         * "C 盘当前目录下的 a\b"，与 "C:\a\b" 不是一回事，Windows 却都接受，
         * 所以这里写错了不会当场报错，只会在换了进程 cwd 之后才露馅。 */
        if (o > 0 && !fs_sep(out[o - 1])) out[o++] = '\\';
        memcpy(out + o, q, len);
        o += len;
        seg[depth++] = start;
    }
    /* 根：盘符根补一个反斜杠（"C:" → "C:\"），根相对的留一个分隔符 */
    if (o == 0 || out[o - 1] == ':') {
        if (o + 2 >= cap) return false;
        out[o++] = '\\';
    }
    out[o] = 0;
    return true;
}

const char *term_fs_leaf(const char *path) {
    if (!path) return "";
    const char *leaf = path;
    for (const char *p = path; *p; p++)
        if (fs_sep(*p) && p[1]) leaf = p + 1;
    return leaf;
}

/* ============================================================================
 *  三、查询
 * ==========================================================================*/

static bool fs_attrs(const char *path, DWORD *attr, WIN32_FILE_ATTRIBUTE_DATA *fad) {
    wchar_t w[TERM_PATH_CAP];
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!fs_to_wide(path, w, TERM_PATH_CAP)) return false;
    if (!GetFileAttributesExW(w, GetFileExInfoStandard, &d)) return false;
    if (attr) *attr = d.dwFileAttributes;
    if (fad) *fad = d;
    return true;
}

bool term_fs_exists(const char *path) { return fs_attrs(path, NULL, NULL); }

bool term_fs_is_dir(const char *path) {
    DWORD a;
    return fs_attrs(path, &a, NULL) && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

/* ============================================================================
 *  四、列目录
 * ==========================================================================*/

static int fs_entry_cmp(const void *a, const void *b) {
    const term_fs_entry *x = a, *y = b;
    if (x->dir != y->dir) return x->dir ? -1 : 1;
    return _stricmp(x->name, y->name);
}

int term_fs_list(const char *path, term_fs_entry *ents, int cap, bool *truncated,
                 char *err, size_t errcap) {
    wchar_t w[TERM_PATH_CAP * 2];
    char pattern[TERM_PATH_CAP];
    if (truncated) *truncated = false;
    if (!ents || cap <= 0) return -1;
    if (snprintf(pattern, sizeof pattern, "%s\\*", path) >= (int)sizeof pattern) {
        if (err) snprintf(err, errcap, "路径太长");
        return -1;
    }
    if (!fs_to_wide(pattern, w, TERM_PATH_CAP * 2)) {
        if (err) snprintf(err, errcap, "路径编码无效");
        return -1;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(w, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        fs_err("打不开目录", err, errcap);
        return -1;
    }
    int n = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (n == cap) { if (truncated) *truncated = true; break; }
        char name[256];
        if (!fs_to_utf8(fd.cFileName, name, sizeof name)) continue;
        snprintf(ents[n].name, sizeof ents[n].name, "%s", name);
        ents[n].dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        ents[n].size = ents[n].dir ? 0
            : ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        n++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    qsort(ents, (size_t)n, sizeof *ents, fs_entry_cmp);
    return n;
}

/* ============================================================================
 *  五、读写
 * ==========================================================================*/

/* UTF-16LE → UTF-8（带 BOM 的文本文件）。失败返回 NULL。 */
static char *fs_utf16_to_utf8(const unsigned char *raw, size_t bytes, size_t *len) {
    size_t chars = (bytes - 2) / 2;
    wchar_t *w = (wchar_t *)malloc((chars + 1) * sizeof(wchar_t));
    if (!w) return NULL;
    memcpy(w, raw + 2, chars * 2);
    w[chars] = 0;
    int need = WideCharToMultiByte(CP_UTF8, 0, w, (int)chars, NULL, 0, NULL, NULL);
    char *out = need > 0 ? (char *)malloc((size_t)need + 1) : NULL;
    if (out) {
        WideCharToMultiByte(CP_UTF8, 0, w, (int)chars, out, need, NULL, NULL);
        out[need] = 0;
        if (len) *len = (size_t)need;
    }
    free(w);
    return out;
}

char *term_fs_read(const char *path, size_t cap, size_t *len, char *err, size_t errcap) {
    if (len) *len = 0;
    if (term_fs_is_dir(path)) {
        if (err) snprintf(err, errcap, "%s 是一个目录", term_fs_leaf(path));
        return NULL;
    }
    wchar_t w[TERM_PATH_CAP];
    if (!fs_to_wide(path, w, TERM_PATH_CAP)) {
        if (err) snprintf(err, errcap, "路径编码无效");
        return NULL;
    }
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { fs_err("打不开文件", err, errcap); return NULL; }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart > (LONGLONG)cap) {
        CloseHandle(h);
        if (err) snprintf(err, errcap, "文件超过 %u KB 上限（终端不执行半份代码）",
                          (unsigned)(cap / 1024));
        return NULL;
    }
    size_t bytes = (size_t)size.QuadPart;
    unsigned char *raw = (unsigned char *)malloc(bytes + 1);
    if (!raw) { CloseHandle(h); if (err) snprintf(err, errcap, "内存不足"); return NULL; }
    DWORD got = 0;
    BOOL ok = ReadFile(h, raw, (DWORD)bytes, &got, NULL);
    CloseHandle(h);
    if (!ok) {
        free(raw);
        fs_err("读文件失败", err, errcap);
        return NULL;
    }
    raw[got] = 0;

    /* 记事本存过的 UTF-16 脚本：转一下，别让用户看到"语法错误" */
    if (got >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        char *out = fs_utf16_to_utf8(raw, got, len);
        free(raw);
        if (!out && err) snprintf(err, errcap, "UTF-16 转码失败");
        return out;
    }
    /* UTF-8 BOM：Lua 认不出它，去掉 */
    size_t skip = (got >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) ? 3 : 0;
    size_t n = got - skip;
    char *out = (char *)malloc(n + 1);
    if (!out) { free(raw); if (err) snprintf(err, errcap, "内存不足"); return NULL; }
    memcpy(out, raw + skip, n);
    out[n] = 0;
    free(raw);
    if (len) *len = n;
    return out;
}

bool term_fs_write(const char *path, const char *data, size_t len, char *err, size_t errcap) {
    wchar_t w[TERM_PATH_CAP];
    if (!fs_to_wide(path, w, TERM_PATH_CAP)) {
        if (err) snprintf(err, errcap, "路径编码无效");
        return false;
    }
    HANDLE h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { fs_err("打不开文件", err, errcap); return false; }
    DWORD put = 0;
    BOOL ok = WriteFile(h, data, (DWORD)len, &put, NULL) && put == (DWORD)len;
    CloseHandle(h);
    if (!ok) { fs_err("写文件失败", err, errcap); return false; }
    return true;
}

/* ============================================================================
 *  六、修改
 * ==========================================================================*/

bool term_fs_mkdir(const char *path, char *err, size_t errcap) {
    wchar_t w[TERM_PATH_CAP];
    if (!fs_to_wide(path, w, TERM_PATH_CAP)) {
        if (err) snprintf(err, errcap, "路径编码无效");
        return false;
    }
    if (CreateDirectoryW(w, NULL)) return true;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (err) snprintf(err, errcap, "%s 已经存在", term_fs_leaf(path));
        return false;
    }
    fs_err("建目录失败", err, errcap);
    return false;
}

/* 递归删除：先删子树再删自己。符号链接按文件删（不跟进去），避免死循环。 */
static bool fs_remove_tree(const wchar_t *wpath, char *err, size_t errcap) {
    DWORD attr = GetFileAttributesW(wpath);
    if (attr == INVALID_FILE_ATTRIBUTES) { fs_err("删除失败", err, errcap); return false; }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        if (attr & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(wpath, FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(wpath)) return true;
        fs_err("删除失败", err, errcap);
        return false;
    }
    wchar_t pat[TERM_PATH_CAP * 2];
    if (_snwprintf(pat, TERM_PATH_CAP * 2, L"%ls\\*", wpath) < 0) {
        if (err) snprintf(err, errcap, "路径太长");
        return false;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            wchar_t child[TERM_PATH_CAP * 2];
            if (_snwprintf(child, TERM_PATH_CAP * 2, L"%ls\\%ls", wpath, fd.cFileName) < 0) continue;
            if (!fs_remove_tree(child, err, errcap)) { FindClose(h); return false; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (RemoveDirectoryW(wpath)) return true;
    fs_err("删除目录失败", err, errcap);
    return false;
}

bool term_fs_remove(const char *path, bool recursive, char *err, size_t errcap) {
    /* 护栏：盘符根、以及只有一段的路径（C:\Windows 这种）不删。
     * 终端里手滑的代价太大，而这两种路径本来也不是"终端里清理临时文件"的对象。 */
    size_t segs = 0;
    bool drive = strlen(path) >= 2 && path[1] == ':';
    for (const char *p = path + (drive ? 2 : 0); *p; p++) {
        if (fs_sep(*p) && p[1]) segs++;
    }
    if (segs == 0) {
        if (err) snprintf(err, errcap, "拒绝删除 %s：根目录或盘符根", path);
        return false;
    }
    if (!term_fs_exists(path)) {
        if (err) snprintf(err, errcap, "%s 不存在", term_fs_leaf(path));
        return false;
    }
    wchar_t w[TERM_PATH_CAP];
    if (!fs_to_wide(path, w, TERM_PATH_CAP)) {
        if (err) snprintf(err, errcap, "路径编码无效");
        return false;
    }
    if (term_fs_is_dir(path)) {
        if (!recursive) {
            /* 空目录可以直接删；非空就按"要 -r"报错，与 cmd 的 rmdir 一致 */
            if (RemoveDirectoryW(w)) return true;
            DWORD e = GetLastError();
            if (e == ERROR_DIR_NOT_EMPTY) {
                if (err) snprintf(err, errcap, "%s 不是空目录（递归删除用 rm -r）",
                                  term_fs_leaf(path));
                return false;
            }
            fs_err_win(e, "删除目录失败", err, errcap);
            return false;
        }
        return fs_remove_tree(w, err, errcap);
    }
    DWORD attr = GetFileAttributesW(w);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY))
        SetFileAttributesW(w, FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(w)) return true;
    fs_err("删除失败", err, errcap);
    return false;
}

bool term_fs_rename(const char *from, const char *to, char *err, size_t errcap) {
    wchar_t wf[TERM_PATH_CAP], wt[TERM_PATH_CAP];
    if (!fs_to_wide(from, wf, TERM_PATH_CAP) || !fs_to_wide(to, wt, TERM_PATH_CAP)) {
        if (err) snprintf(err, errcap, "路径编码无效");
        return false;
    }
    /* MOVEFILE_COPY_ALLOWED：跨卷时退化成"复制 + 删除"，与 cmd 的 move 一致 */
    if (MoveFileExW(wf, wt, MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING)) return true;
    fs_err("移动失败", err, errcap);
    return false;
}

bool term_fs_copy(const char *from, const char *to, char *err, size_t errcap) {
    wchar_t wf[TERM_PATH_CAP], wt[TERM_PATH_CAP];
    if (term_fs_is_dir(from)) {
        if (err) snprintf(err, errcap, "暂不支持复制目录（可以先 cd 进去，或用 mv）");
        return false;
    }
    if (!fs_to_wide(from, wf, TERM_PATH_CAP) || !fs_to_wide(to, wt, TERM_PATH_CAP)) {
        if (err) snprintf(err, errcap, "路径编码无效");
        return false;
    }
    if (CopyFileW(wf, wt, FALSE)) return true;
    fs_err("复制失败", err, errcap);
    return false;
}

/* ============================================================================
 *  七、补全
 * ==========================================================================*/

/* 把两个名字的公共前缀写进 out（按 UTF-8 字符对齐，不切半个汉字）。 */
static size_t fs_common_prefix(const char *a, const char *b, char *out, size_t cap) {
    size_t i = 0, last = 0;
    while (a[i] && b[i]) {
        unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (ca != cb) {
            /* 大小写不同但字母相同：公共前缀按第一个候选的写法走 */
            if (ca < 0x80 && cb < 0x80 && tolower(ca) == tolower(cb)) { i++; last = i; continue; }
            break;
        }
        i++;
        if ((ca & 0xC0) != 0x80) last = i;   /* 只在字符边界上记长度 */
    }
    if (last > cap - 1) last = cap - 1;
    memcpy(out, a, last);
    out[last] = 0;
    return last;
}

bool term_fs_complete(const char *cwd, const char *token, char *out, size_t cap, int *matches) {
    if (matches) *matches = 0;
    if (!token || !out || cap < 2) return false;

    /* 拆成"目录部分 + 名字前缀"。目录部分原样保留（用户敲的是 `src/te`，
     * 补完还得是 `src/test.lua`，不能换成绝对路径）。 */
    const char *slash = NULL;
    for (const char *p = token; *p; p++)
        if (fs_sep(*p)) slash = p;
    char dirpart[TERM_PATH_CAP] = "";
    const char *prefix = token;
    if (slash) {
        size_t n = (size_t)(slash - token) + 1;   /* 含分隔符 */
        if (n >= sizeof dirpart) return false;
        memcpy(dirpart, token, n);
        dirpart[n] = 0;
        prefix = slash + 1;
    }

    char abs[TERM_PATH_CAP];
    if (!term_fs_resolve(cwd, dirpart[0] ? dirpart : ".", abs, sizeof abs)) return false;

    static term_fs_entry ents[512];
    bool trunc = false;
    char err[128];
    int n = term_fs_list(abs, ents, (int)(sizeof ents / sizeof ents[0]), &trunc, err, sizeof err);
    if (n <= 0) return false;

    size_t plen = strlen(prefix);
    int hits = 0, only = -1;
    char best[256] = "";
    for (int i = 0; i < n; i++) {
        if (plen && _strnicmp(ents[i].name, prefix, plen) != 0) continue;
        hits++;
        only = i;
        if (hits == 1) snprintf(best, sizeof best, "%s", ents[i].name);
        else fs_common_prefix(best, ents[i].name, best, sizeof best);
    }
    if (hits == 0) return false;

    char tail[300];
    if (hits == 1) {
        /* 唯一候选：目录补上分隔符（接着往里敲），文件补全名字就停。
         * 注意取的是**命中的那一项**（only），不是列表第一项——按前缀匹配到的
         * 条目在哪一行都有可能。 */
        snprintf(tail, sizeof tail, "%s%s", ents[only].name, ents[only].dir ? "\\" : "");
    } else {
        /* 多个候选：只补到公共前缀。已经到公共前缀就原样返回，用户再按一次
         * Tab 也不会有变化——真正的下一步是把候选列出来，由调用方决定。 */
        snprintf(tail, sizeof tail, "%s", best);
    }

    if (snprintf(out, cap, "%s%s", dirpart, tail) >= (int)cap) return false;
    if (matches) *matches = hits;
    return true;
}
