/* ============================================================================
 *  src/python_env.c —— Python 运行环境管理（虚拟环境创建 / 库列表 / DLL 扫描）
 * ----------------------------------------------------------------------------
 *  实现说明：
 *    · 目录布局：%LOCALAPPDATA%\CIMTools\script\.venv\<版本>\，每个版本一个
 *      独立 venv，由对应版本的 python.exe 执行 `-m venv` 创建；pip 通过
 *      venv 自带的 ensurepip 装入（不联网）。
 *    · 全部耗时动作（建 venv、查 pip、`pip list --format=json`）在后台线程
 *      用子进程完成；界面只读受锁保护的状态快照。
 *    · 输出统一按 UTF-8 读取（子进程参数加 `-X utf8`），JSON 用 jansson 解析。
 *    · 路径全程用宽字符处理，避免中文用户名/目录被 ANSI 代码页弄坏。
 * ==========================================================================*/
#include "python_env.h"

#include "appconfig.h"

#include <jansson.h>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define PY_ENV_PATHW (PY_ENV_PATH_CAP)
#define PY_ENV_MAX_OUT (4u * 1024u * 1024u)

/* ============================================================================
 *  一、宽字符 / UTF-8 小工具
 * ==========================================================================*/
static bool u8_to_w(const char *s, wchar_t *out, int cap) {
    if (!out || cap <= 0) return false;
    out[0] = 0;
    if (!s || !s[0]) return true;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
    if (n <= 0) { out[0] = 0; return false; }
    out[cap - 1] = 0;
    return true;
}

static bool w_to_u8(const wchar_t *s, char *out, int cap) {
    if (!out || cap <= 0) return false;
    out[0] = 0;
    if (!s || !s[0]) return true;
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, out, cap, NULL, NULL);
    if (n <= 0) { out[0] = 0; return false; }
    out[cap - 1] = 0;
    return true;
}

static bool file_exists_w(const wchar_t *path) {
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool dir_exists_w(const wchar_t *path) {
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static void path_dirname_w(const wchar_t *path, wchar_t *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!path) return;
    const wchar_t *slash = wcsrchr(path, L'\\');
    const wchar_t *slash2 = wcsrchr(path, L'/');
    if (slash2 > slash) slash = slash2;
    if (!slash) return;
    size_t n = (size_t)(slash - path);
    if (n >= cap) n = cap - 1;
    wmemcpy(out, path, n);
    out[n] = 0;
}

static void path_basename_w(const wchar_t *path, wchar_t *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!path) return;
    const wchar_t *slash = wcsrchr(path, L'\\');
    const wchar_t *slash2 = wcsrchr(path, L'/');
    if (slash2 > slash) slash = slash2;
    const wchar_t *base = slash ? slash + 1 : path;
    wcsncpy(out, base, cap - 1);
    out[cap - 1] = 0;
}

/* 逐级建目录（已存在不算错）。 */
static bool ensure_dir_w(const wchar_t *dir) {
    if (!dir || !dir[0]) return false;
    if (dir_exists_w(dir)) return true;
    wchar_t tmp[PY_ENV_PATHW];
    wcsncpy(tmp, dir, PY_ENV_PATHW - 1);
    tmp[PY_ENV_PATHW - 1] = 0;
    size_t len = wcslen(tmp);
    while (len > 3 && (tmp[len - 1] == L'\\' || tmp[len - 1] == L'/')) tmp[--len] = 0;
    for (size_t i = 3; i <= len; i++) {
        if (tmp[i] == L'\\' || tmp[i] == L'/' || tmp[i] == 0) {
            wchar_t save = tmp[i];
            tmp[i] = 0;
            if (tmp[0] && !dir_exists_w(tmp)) CreateDirectoryW(tmp, NULL);
            tmp[i] = save;
            if (save == 0) break;
        }
    }
    return dir_exists_w(dir);
}

/* 从 python3XX.dll 的文件名推版本号：python314.dll → 3.14，python38.dll → 3.8。
 * python3.dll（稳定 ABI 转发 DLL）没有次版本号，不接受。 */
static bool parse_dll_version(const wchar_t *dll_w, char *version, size_t cap) {
    if (version && cap) version[0] = 0;
    if (!dll_w || !version || !cap) return false;
    wchar_t base[256];
    path_basename_w(dll_w, base, sizeof base / sizeof base[0]);
    wchar_t lower[256];
    wcsncpy(lower, base, 255);
    lower[255] = 0;
    CharLowerW(lower);
    const wchar_t *p = lower;
    if (wcsncmp(p, L"python3", 7) != 0) return false;
    p += 7;
    if (*p < L'0' || *p > L'9') return false;
    int minor = 0, digits = 0;
    while (*p >= L'0' && *p <= L'9' && digits < 2) {
        minor = minor * 10 + (*p - L'0');
        p++;
        digits++;
    }
    if (_wcsicmp(p, L".dll") != 0) return false;
    snprintf(version, cap, "3.%d", minor);
    return true;
}

/* ============================================================================
 *  二、子进程执行（捕获 stdout+stderr，UTF-8）
 * ==========================================================================*/
static volatile LONG g_abort = 0;   /* shutdown 时置 1：终止在途子进程并尽快退出 */
typedef struct wbuf {
    wchar_t *p;
    size_t len, cap;
    bool overflow;
} wbuf;

static void wb_init(wbuf *b, wchar_t *storage, size_t cap) {
    b->p = storage; b->len = 0; b->cap = cap; b->overflow = false;
    if (cap) storage[0] = 0;
}

static void wb_putc(wbuf *b, wchar_t c) {
    if (!b || !b->p || !b->cap) return;
    if (b->len + 1 >= b->cap) { b->overflow = true; return; }
    b->p[b->len++] = c;
    b->p[b->len] = 0;
}

static void wb_puts(wbuf *b, const wchar_t *s) {
    if (!s) return;
    while (*s) wb_putc(b, *s++);
}

/* 按 Windows 命令行规则给一个参数加引号（反斜杠与引号转义）。 */
static void wb_quoted_arg(wbuf *b, const wchar_t *arg) {
    wb_putc(b, L'"');
    if (arg) {
        const wchar_t *p = arg;
        size_t backslashes = 0;
        while (*p) {
            if (*p == L'\\') {
                backslashes++;
            } else if (*p == L'"') {
                for (size_t i = 0; i < backslashes * 2 + 1; i++) wb_putc(b, L'\\');
                wb_putc(b, L'"');
                backslashes = 0;
            } else {
                for (size_t i = 0; i < backslashes; i++) wb_putc(b, L'\\');
                wb_putc(b, *p);
                backslashes = 0;
            }
            p++;
        }
        /* 结尾反斜杠要加倍，否则会把收尾的引号转义掉。 */
        for (size_t i = 0; i < backslashes * 2; i++) wb_putc(b, L'\\');
    }
    wb_putc(b, L'"');
}

/* 运行子进程并捕获输出。cmdline 为完整命令行（可空，空时用 exe 名）。 */
static bool run_capture_w(const wchar_t *exe, const wchar_t *cmdline, const wchar_t *cwd,
                          char **out_u8, DWORD *exit_code, char *err, size_t err_cap) {
    if (out_u8) *out_u8 = NULL;
    if (exit_code) *exit_code = (DWORD)-1;
    if (err && err_cap) err[0] = 0;

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;

    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        if (err && err_cap) snprintf(err, err_cap, "CreatePipe 失败（%lu）", GetLastError());
        return false;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &sa, OPEN_EXISTING, 0, NULL);

    SIZE_T cmd_wchars = wcslen(cmdline ? cmdline : L"") + wcslen(exe ? exe : L"") + 16;
    SIZE_T cmd_cap = cmd_wchars * sizeof(wchar_t);
    wchar_t *cmd = (wchar_t *)malloc(cmd_cap);
    if (!cmd) {
        CloseHandle(hRead); CloseHandle(hWrite);
        if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
        if (err && err_cap) snprintf(err, err_cap, "内存不足");
        return false;
    }
    if (cmdline && cmdline[0])
        swprintf(cmd, cmd_wchars, L"\"%ls\" %ls", exe ? exe : L"", cmdline);
    else
        swprintf(cmd, cmd_wchars, L"\"%ls\"", exe ? exe : L"");

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdInput = hNul;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL,
                             (cwd && cwd[0]) ? cwd : NULL, &si, &pi);
    DWORD create_err = GetLastError();
    free(cmd);
    CloseHandle(hWrite);
    if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
    if (!ok) {
        CloseHandle(hRead);
        if (err && err_cap) snprintf(err, err_cap, "启动进程失败（%lu）", create_err);
        return false;
    }

    char *buf = NULL;
    size_t len = 0, cap = 0;
    bool read_ok = true;
    bool aborted = false;
    /* 用轮询而不是阻塞 ReadFile：即使子进程又派生了继承管道的孙进程，也能在
     * 主进程退出/程序关闭时停下来，不会把后台线程永远挂住。 */
    for (;;) {
        if (InterlockedCompareExchange(&g_abort, 0, 0)) {
            TerminateProcess(pi.hProcess, 1);
            aborted = true;
            break;
        }
        DWORD avail = 0;
        if (!PeekNamedPipe(hRead, NULL, 0, NULL, &avail, NULL)) break;
        if (avail > 0) {
            char chunk[4096];
            DWORD want = avail > sizeof chunk ? (DWORD)sizeof chunk : avail;
            DWORD got = 0;
            if (!ReadFile(hRead, chunk, want, &got, NULL) || got == 0) break;
            if (len + got <= PY_ENV_MAX_OUT) {
                if (len + got + 1 > cap) {
                    size_t ncap = cap ? cap : 8192;
                    while (ncap < len + got + 1) ncap *= 2;
                    char *grown = (char *)realloc(buf, ncap);
                    if (!grown) { read_ok = false; break; }
                    buf = grown;
                    cap = ncap;
                }
                memcpy(buf + len, chunk, got);
                len += got;
            }
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            /* 主进程已退出：把管道里剩余数据读干净后结束（不等待孙进程）。 */
            for (;;) {
                DWORD av2 = 0;
                if (!PeekNamedPipe(hRead, NULL, 0, NULL, &av2, NULL) || av2 == 0) break;
                char chunk[4096];
                DWORD want = av2 > sizeof chunk ? (DWORD)sizeof chunk : av2;
                DWORD got = 0;
                if (!ReadFile(hRead, chunk, want, &got, NULL) || got == 0) break;
                if (len + got <= PY_ENV_MAX_OUT) {
                    if (len + got + 1 > cap) {
                        size_t ncap = cap ? cap : 8192;
                        while (ncap < len + got + 1) ncap *= 2;
                        char *grown = (char *)realloc(buf, ncap);
                        if (!grown) { read_ok = false; break; }
                        buf = grown;
                        cap = ncap;
                    }
                    memcpy(buf + len, chunk, got);
                    len += got;
                }
            }
            break;
        }
        Sleep(10);
    }
    CloseHandle(hRead);
    WaitForSingleObject(pi.hProcess, 5000);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (!buf) buf = (char *)calloc(1, 1);
    else buf[len] = 0;
    if (!read_ok) {
        free(buf);
        if (err && err_cap) snprintf(err, err_cap, "读取子进程输出失败");
        return false;
    }
    if (aborted) {
        free(buf);
        if (err && err_cap) snprintf(err, err_cap, "操作已取消");
        return false;
    }
    if (out_u8) *out_u8 = buf;
    else free(buf);
    if (exit_code) *exit_code = code;
    return true;
}

/* 取输出末尾若干字节作为错误摘要（去掉首尾空白）。 */
static void tail_text(const char *s, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    const char *start = s;
    size_t keep = cap - 1;
    if (n > keep) start = s + (n - keep);
    /* 尽量从一行的开头开始，避免截断半个 UTF-8 字符 */
    while ((unsigned char)*start >= 0x80 && ((unsigned char)*start & 0xC0) == 0x80 && start < s + n) start++;
    snprintf(out, cap, "%s", start);
    for (size_t i = 0; out[i]; i++) if (out[i] == '\r' || out[i] == '\n') out[i] = ' ';
}

/* ============================================================================
 *  三、受锁保护的共享状态
 * ==========================================================================*/
static CRITICAL_SECTION g_lock;
static CONDITION_VARIABLE g_cv;
static bool g_lock_ok = false;
static bool g_inited = false;
static bool g_quit = false;
static HANDLE g_thread = NULL;

static py_env_wake_fn g_wake = NULL;
static void *g_wake_user = NULL;

static unsigned g_req_seq = 0, g_done_seq = 0;
static char g_selected[PY_ENV_PATH_CAP];
static wchar_t g_script_w[PY_ENV_PATHW];

static py_env_snapshot g_snap;
static py_env_pkg g_pkgs[PY_ENV_PKG_MAX];
static int g_pkg_count = 0;

static py_env_candidate g_cands[PY_ENV_MAX_CANDIDATES];
static int g_cand_count = 0;

static void wake_ui(void) {
    py_env_wake_fn fn;
    void *u;
    EnterCriticalSection(&g_lock);
    fn = g_wake; u = g_wake_user;
    LeaveCriticalSection(&g_lock);
    if (fn) fn(u);
}

/* 检查是否已有更新请求（避免旧任务建完环境后还要继续读库）。 */
static bool request_superseded(unsigned seq) {
    bool s;
    EnterCriticalSection(&g_lock);
    s = g_quit || seq != g_req_seq;
    LeaveCriticalSection(&g_lock);
    return s;
}

static void set_progress(unsigned seq, const char *msg) {
    bool changed = false;
    EnterCriticalSection(&g_lock);
    if (seq == g_req_seq && !g_quit) {
        g_snap.state = PY_ENV_WORKING;
        snprintf(g_snap.message, sizeof g_snap.message, "%s", msg ? msg : "");
        g_snap.revision++;
        changed = true;
    }
    LeaveCriticalSection(&g_lock);
    if (changed) wake_ui();
}

/* ============================================================================
 *  四、后台准备任务
 * ==========================================================================*/
typedef struct env_job {
    py_env_state state;
    char msg[512];
    char dll[PY_ENV_PATH_CAP];
    char version[16];
    char venv_dir[PY_ENV_PATH_CAP];
    char venv_python[PY_ENV_PATH_CAP];
    char base_python[PY_ENV_PATH_CAP];
    py_env_pkg *pkgs;
    int pkg_count;
} env_job;

static void job_set_error(env_job *j, const char *fmt, ...) {
    j->state = PY_ENV_ERROR;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(j->msg, sizeof j->msg, fmt, ap);
    va_end(ap);
}

static bool job_paths(env_job *j, const char *dll_u8) {
    wchar_t dll_w[PY_ENV_PATHW];
    if (!u8_to_w(dll_u8, dll_w, PY_ENV_PATHW) || !dll_w[0]) {
        job_set_error(j, "未选择 Python DLL");
        return false;
    }
    {
        wchar_t full[PY_ENV_PATHW];
        DWORD n = GetFullPathNameW(dll_w, PY_ENV_PATHW, full, NULL);
        if (n > 0 && n < PY_ENV_PATHW) {
            wcsncpy(dll_w, full, PY_ENV_PATHW - 1);
            dll_w[PY_ENV_PATHW - 1] = 0;
        }
    }
    if (!file_exists_w(dll_w)) {
        job_set_error(j, "找不到 Python DLL：%s", dll_u8);
        return false;
    }
    char ver[16];
    if (!parse_dll_version(dll_w, ver, sizeof ver)) {
        job_set_error(j, "不是有效的 Python 3 DLL（文件名应为 python3XX.dll）：%s", dll_u8);
        return false;
    }
    wchar_t dir[PY_ENV_PATHW];
    path_dirname_w(dll_w, dir, PY_ENV_PATHW);
    wchar_t base_py[PY_ENV_PATHW];
    if (_snwprintf(base_py, PY_ENV_PATHW, L"%ls\\python.exe", dir) < 0) base_py[PY_ENV_PATHW - 1] = 0;
    if (!file_exists_w(base_py)) {
        job_set_error(j, "Python 目录下找不到 python.exe：%ls", dir);
        return false;
    }
    if (!g_script_w[0]) {
        job_set_error(j, "取不到配置目录，无法创建虚拟环境");
        return false;
    }
    wchar_t venv[PY_ENV_PATHW];
    if (_snwprintf(venv, PY_ENV_PATHW, L"%ls\\.venv\\%hs", g_script_w, ver) < 0) {
        job_set_error(j, "虚拟环境路径过长");
        return false;
    }
    wchar_t venv_py[PY_ENV_PATHW];
    if (_snwprintf(venv_py, PY_ENV_PATHW, L"%ls\\Scripts\\python.exe", venv) < 0) {
        job_set_error(j, "虚拟环境路径过长");
        return false;
    }
    w_to_u8(dll_w, j->dll, (int)sizeof j->dll);
    snprintf(j->version, sizeof j->version, "%s", ver);
    w_to_u8(venv, j->venv_dir, sizeof j->venv_dir);
    w_to_u8(venv_py, j->venv_python, sizeof j->venv_python);
    w_to_u8(base_py, j->base_python, sizeof j->base_python);
    return true;
}

static int pkg_cmp(const void *a, const void *b) {
    const py_env_pkg *pa = (const py_env_pkg *)a;
    const py_env_pkg *pb = (const py_env_pkg *)b;
    return _stricmp(pa->name, pb->name);
}

/* 从 pip list --format=json 的输出解析库列表。 */
static int parse_pip_json(const char *text, py_env_pkg *out, int max) {
    if (!text || !out || max <= 0) return 0;
    const char *lb = strchr(text, '[');
    const char *rb = text ? strrchr(text, ']') : NULL;
    if (!lb || !rb || rb < lb) return 0;
    json_error_t je;
    json_t *arr = json_loadb(lb, (size_t)(rb - lb + 1), 0, &je);
    if (!json_is_array(arr)) {
        if (arr) json_decref(arr);
        return 0;
    }
    int n = 0;
    size_t idx;
    json_t *it;
    json_array_foreach(arr, idx, it) {
        if (n >= max) break;
        if (!json_is_object(it)) continue;
        json_t *name = json_object_get(it, "name");
        json_t *ver = json_object_get(it, "version");
        if (!json_is_string(name)) continue;
        const char *ns = json_string_value(name);
        const char *vs = json_is_string(ver) ? json_string_value(ver) : "";
        if (!ns || !ns[0]) continue;
        snprintf(out[n].name, sizeof out[n].name, "%s", ns);
        snprintf(out[n].version, sizeof out[n].version, "%s", vs ? vs : "");
        n++;
    }
    json_decref(arr);
    if (n > 1) qsort(out, (size_t)n, sizeof out[0], pkg_cmp);
    return n;
}

static bool venv_looks_valid(const wchar_t *venv, const wchar_t *venv_py) {
    wchar_t cfg[PY_ENV_PATHW];
    if (_snwprintf(cfg, PY_ENV_PATHW, L"%ls\\pyvenv.cfg", venv) < 0) cfg[PY_ENV_PATHW - 1] = 0;
    return file_exists_w(cfg) && file_exists_w(venv_py);
}

/* 创建虚拟环境 / 确认 pip / 读取库列表。全部在 worker 线程里跑。 */
static void env_prepare(unsigned seq, const char *dll_u8, env_job *j) {
    memset(j, 0, sizeof *j);
    j->state = PY_ENV_WORKING;
    snprintf(j->msg, sizeof j->msg, "正在检查 Python 环境…");
    if (!job_paths(j, dll_u8)) return;
    if (request_superseded(seq)) return;

    wchar_t venv[PY_ENV_PATHW], venv_py[PY_ENV_PATHW], base_py[PY_ENV_PATHW];
    u8_to_w(j->venv_dir, venv, PY_ENV_PATHW);
    u8_to_w(j->venv_python, venv_py, PY_ENV_PATHW);
    u8_to_w(j->base_python, base_py, PY_ENV_PATHW);

    if (!ensure_dir_w(g_script_w)) {
        job_set_error(j, "无法创建脚本目录：%ls", g_script_w);
        return;
    }
    wchar_t venv_root[PY_ENV_PATHW];
    if (_snwprintf(venv_root, PY_ENV_PATHW, L"%ls\\.venv", g_script_w) < 0) {
        job_set_error(j, "虚拟环境根目录路径过长");
        return;
    }
    if (!ensure_dir_w(venv_root)) {
        job_set_error(j, "无法创建虚拟环境目录：%ls", venv_root);
        return;
    }

    char *out = NULL;
    DWORD code = 1;
    char err[256];

    if (!venv_looks_valid(venv, venv_py)) {
        char msg[256];
        snprintf(msg, sizeof msg, "正在创建 Python %s 虚拟环境…", j->version);
        set_progress(seq, msg);
        wchar_t wargs[PY_ENV_PATHW * 2];
        wbuf b;
        wb_init(&b, wargs, sizeof wargs / sizeof wargs[0]);
        wb_puts(&b, L"-m venv ");
        if (dir_exists_w(venv)) wb_puts(&b, L"--clear ");
        wb_quoted_arg(&b, venv);
        bool ok = run_capture_w(base_py, wargs, g_script_w, &out, &code, err, sizeof err);
        if (request_superseded(seq)) { free(out); return; }
        if (!ok || code != 0 || !venv_looks_valid(venv, venv_py)) {
            char tail[160];
            tail_text(out ? out : err, tail, sizeof tail);
            job_set_error(j, "创建虚拟环境失败（%s）%s%s", ok ? "python -m venv" : err,
                          tail[0] ? "：" : "", tail);
            free(out);
            return;
        }
        free(out);
        out = NULL;
    }

    /* 确认 pip 可用；不少精简版/旧环境默认没装，ensurepip 使用随 Python 分发的
     * 轮子离线安装，不访问网络。 */
    set_progress(seq, "正在检查/安装 pip…");
    if (!run_capture_w(venv_py, L"\"-X\" \"utf8\" \"-m\" \"pip\" \"--version\"", g_script_w,
                       &out, &code, err, sizeof err) ||
        code != 0) {
        free(out);
        out = NULL;
        if (request_superseded(seq)) return;
        if (!run_capture_w(venv_py, L"\"-X\" \"utf8\" \"-m\" \"ensurepip\" \"--upgrade\"",
                           g_script_w, &out, &code, err, sizeof err) ||
            code != 0) {
            char tail[160];
            tail_text(out ? out : err, tail, sizeof tail);
            job_set_error(j, "虚拟环境中安装 pip 失败%s%s", tail[0] ? "：" : "", tail);
            free(out);
            return;
        }
        free(out);
        out = NULL;
        if (request_superseded(seq)) return;
        if (!run_capture_w(venv_py, L"\"-X\" \"utf8\" \"-m\" \"pip\" \"--version\"",
                           g_script_w, &out, &code, err, sizeof err) || code != 0) {
            char tail[160];
            tail_text(out ? out : err, tail, sizeof tail);
            job_set_error(j, "pip 仍不可用%s%s", tail[0] ? "：" : "", tail);
            free(out);
            return;
        }
        free(out);
        out = NULL;
    } else {
        free(out);
        out = NULL;
    }
    if (request_superseded(seq)) return;

    set_progress(seq, "正在读取已安装的库…");
    bool listed = run_capture_w(venv_py,
                                L"\"-X\" \"utf8\" \"-m\" \"pip\" \"list\" \"--format=json\" "
                                L"\"--disable-pip-version-check\" \"--no-color\"",
                                g_script_w, &out, &code, err, sizeof err);
    if (request_superseded(seq)) { free(out); return; }
    if (listed && code == 0 && out) {
        j->pkgs = (py_env_pkg *)calloc(PY_ENV_PKG_MAX, sizeof *j->pkgs);
        if (j->pkgs) j->pkg_count = parse_pip_json(out, j->pkgs, PY_ENV_PKG_MAX);
        j->state = PY_ENV_READY;
        if (j->pkgs) snprintf(j->msg, sizeof j->msg, "虚拟环境已就绪");
        else snprintf(j->msg, sizeof j->msg, "虚拟环境已就绪（读取库列表失败：内存不足）");
    } else {
        char tail[160];
        tail_text(out ? out : err, tail, sizeof tail);
        j->state = PY_ENV_READY;
        snprintf(j->msg, sizeof j->msg, "虚拟环境已就绪，但读取库列表失败%s%s",
                 tail[0] ? "：" : "", tail);
    }
    free(out);
}

static DWORD WINAPI env_worker(void *arg) {
    (void)arg;
    for (;;) {
        EnterCriticalSection(&g_lock);
        while (!g_quit && g_req_seq == g_done_seq)
            SleepConditionVariableCS(&g_cv, &g_lock, INFINITE);
        if (g_quit) { LeaveCriticalSection(&g_lock); break; }
        unsigned seq = g_req_seq;
        char dll[PY_ENV_PATH_CAP];
        snprintf(dll, sizeof dll, "%s", g_selected);
        LeaveCriticalSection(&g_lock);

        env_job job;
        env_prepare(seq, dll, &job);

        bool changed = false;
        EnterCriticalSection(&g_lock);
        if (g_done_seq < seq) g_done_seq = seq;
        if (!g_quit && seq == g_req_seq && job.state != PY_ENV_WORKING) {
            g_snap.state = job.state;
            snprintf(g_snap.message, sizeof g_snap.message, "%s", job.msg);
            snprintf(g_snap.dll, sizeof g_snap.dll, "%s", job.dll);
            snprintf(g_snap.version, sizeof g_snap.version, "%s", job.version);
            snprintf(g_snap.venv_dir, sizeof g_snap.venv_dir, "%s", job.venv_dir);
            snprintf(g_snap.venv_python, sizeof g_snap.venv_python, "%s", job.venv_python);
            snprintf(g_snap.base_python, sizeof g_snap.base_python, "%s", job.base_python);
            g_pkg_count = job.pkg_count;
            if (job.pkg_count > 0 && job.pkgs)
                memcpy(g_pkgs, job.pkgs, sizeof g_pkgs[0] * (size_t)job.pkg_count);
            g_snap.package_count = g_pkg_count;
            g_snap.revision++;
            changed = true;
        }
        LeaveCriticalSection(&g_lock);
        free(job.pkgs);
        if (changed) wake_ui();
    }
    return 0;
}

/* ============================================================================
 *  五、初始化 / 生命周期 / 查询
 * ==========================================================================*/
void python_env_set_waker(py_env_wake_fn fn, void *user) {
    if (!g_lock_ok) { g_wake = fn; g_wake_user = user; return; }
    EnterCriticalSection(&g_lock);
    g_wake = fn;
    g_wake_user = user;
    LeaveCriticalSection(&g_lock);
}

void python_env_init(const char *selected_dll) {
    if (g_inited) {
        python_env_set_dll(selected_dll);
        return;
    }
    InitializeCriticalSection(&g_lock);
    InitializeConditionVariable(&g_cv);
    g_lock_ok = true;
    g_inited = true;
    g_quit = false;
    InterlockedExchange(&g_abort, 0);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.state = PY_ENV_IDLE;
    g_pkg_count = 0;
    g_script_w[0] = 0;
    const wchar_t *base = cim_config_dir_w();
    if (base && base[0]) {
        wchar_t rel[PY_ENV_PATHW];
        if (_snwprintf(rel, PY_ENV_PATHW, L"%ls\\script", base) >= 0) {
            wchar_t full[PY_ENV_PATHW];
            DWORD n = GetFullPathNameW(rel, PY_ENV_PATHW, full, NULL);
            if (n > 0 && n < PY_ENV_PATHW)
                wcsncpy(g_script_w, full, PY_ENV_PATHW - 1);
            else
                wcsncpy(g_script_w, rel, PY_ENV_PATHW - 1);
            g_script_w[PY_ENV_PATHW - 1] = 0;
        }
    }
    snprintf(g_selected, sizeof g_selected, "%s", selected_dll ? selected_dll : "");
    g_thread = CreateThread(NULL, 0, env_worker, NULL, 0, NULL);
    if (!g_thread) {
        snprintf(g_snap.message, sizeof g_snap.message, "无法创建 Python 环境工作线程");
        g_snap.state = PY_ENV_ERROR;
        return;
    }
    if (g_selected[0]) {
        EnterCriticalSection(&g_lock);
        g_req_seq++;
        g_snap.state = PY_ENV_WORKING;
        snprintf(g_snap.message, sizeof g_snap.message, "正在检查 Python 环境…");
        snprintf(g_snap.dll, sizeof g_snap.dll, "%s", g_selected);
        g_snap.revision++;
        WakeAllConditionVariable(&g_cv);
        LeaveCriticalSection(&g_lock);
    }
}

void python_env_shutdown(void) {
    if (!g_inited) return;
    EnterCriticalSection(&g_lock);
    g_quit = true;
    InterlockedExchange(&g_abort, 1);
    WakeAllConditionVariable(&g_cv);
    LeaveCriticalSection(&g_lock);
    if (g_thread) {
        WaitForSingleObject(g_thread, INFINITE);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    g_inited = false;
    DeleteCriticalSection(&g_lock);
    g_lock_ok = false;
    g_wake = NULL;
    g_wake_user = NULL;
}

void python_env_set_dll(const char *dll) {
    if (!g_inited) {
        python_env_init(dll);
        return;
    }
    EnterCriticalSection(&g_lock);
    const char *in = dll ? dll : "";
    bool same = strcmp(g_selected, in) == 0;
    snprintf(g_selected, sizeof g_selected, "%s", in);
    if (!in[0]) {
        if (g_thread) {
            g_req_seq++;
            g_snap.state = PY_ENV_IDLE;
            snprintf(g_snap.message, sizeof g_snap.message, "未选择 Python DLL");
            g_snap.dll[0] = 0;
            g_snap.version[0] = 0;
            g_snap.venv_dir[0] = 0;
            g_snap.venv_python[0] = 0;
            g_snap.base_python[0] = 0;
            g_snap.package_count = 0;
            g_pkg_count = 0;
            g_snap.revision++;
        }
        WakeAllConditionVariable(&g_cv);
        LeaveCriticalSection(&g_lock);
        wake_ui();
        return;
    }
    if (!g_thread) {
        LeaveCriticalSection(&g_lock);
        return;
    }
    if (!same || g_snap.state == PY_ENV_IDLE || g_snap.state == PY_ENV_ERROR) {
        g_req_seq++;
        g_snap.state = PY_ENV_WORKING;
        snprintf(g_snap.message, sizeof g_snap.message, "正在检查 Python 环境…");
        snprintf(g_snap.dll, sizeof g_snap.dll, "%s", in);
        if (!same) {
            g_snap.version[0] = 0;
            g_snap.venv_dir[0] = 0;
            g_snap.venv_python[0] = 0;
            g_snap.base_python[0] = 0;
            g_snap.package_count = 0;
            g_pkg_count = 0;
        }
        g_snap.revision++;
        WakeAllConditionVariable(&g_cv);
        LeaveCriticalSection(&g_lock);
        wake_ui();
        return;
    }
    LeaveCriticalSection(&g_lock);
}

void python_env_refresh(void) {
    if (!g_inited || !g_thread) return;
    EnterCriticalSection(&g_lock);
    if (!g_selected[0]) { LeaveCriticalSection(&g_lock); return; }
    g_req_seq++;
    g_snap.state = PY_ENV_WORKING;
    snprintf(g_snap.message, sizeof g_snap.message, "正在刷新 Python 环境…");
    g_snap.revision++;
    WakeAllConditionVariable(&g_cv);
    LeaveCriticalSection(&g_lock);
    wake_ui();
}

void python_env_selected_dll(char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    if (!g_lock_ok) return;
    EnterCriticalSection(&g_lock);
    if (out && cap) snprintf(out, cap, "%s", g_selected);
    LeaveCriticalSection(&g_lock);
}

void python_env_script_dir(char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    if (g_script_w[0] && out && cap) w_to_u8(g_script_w, out, (int)cap);
}

void python_env_venv_dir(char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!g_lock_ok) return;
    EnterCriticalSection(&g_lock);
    if (g_snap.venv_dir[0]) {
        snprintf(out, cap, "%s", g_snap.venv_dir);
    } else if (g_selected[0] && g_script_w[0]) {
        /* 后台任务还没算出 venv 路径（或正在创建）时，按所选 DLL 文件名同步推导，
         * 保证首次初始化 Python 的引导脚本也能拿到正确的环境目录。 */
        wchar_t dll_w[PY_ENV_PATHW], venv_w[PY_ENV_PATHW];
        char ver[16];
        if (u8_to_w(g_selected, dll_w, PY_ENV_PATHW) &&
            parse_dll_version(dll_w, ver, sizeof ver) &&
            _snwprintf(venv_w, PY_ENV_PATHW, L"%ls\\.venv\\%hs", g_script_w, ver) >= 0) {
            w_to_u8(venv_w, out, (int)cap);
        }
    }
    LeaveCriticalSection(&g_lock);
}

void python_env_venv_python(char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!g_lock_ok) return;
    EnterCriticalSection(&g_lock);
    if (g_snap.venv_python[0]) {
        snprintf(out, cap, "%s", g_snap.venv_python);
    } else if (g_selected[0] && g_script_w[0]) {
        wchar_t dll_w[PY_ENV_PATHW], py_w[PY_ENV_PATHW];
        char ver[16];
        if (u8_to_w(g_selected, dll_w, PY_ENV_PATHW) &&
            parse_dll_version(dll_w, ver, sizeof ver) &&
            _snwprintf(py_w, PY_ENV_PATHW, L"%ls\\.venv\\%hs\\Scripts\\python.exe",
                       g_script_w, ver) >= 0)
            w_to_u8(py_w, out, (int)cap);
    }
    LeaveCriticalSection(&g_lock);
}

bool python_env_venv_ready(void) {
    if (!g_lock_ok) return false;
    EnterCriticalSection(&g_lock);
    bool ok = g_snap.state == PY_ENV_READY && g_snap.venv_python[0];
    if (ok) {
        wchar_t w[PY_ENV_PATHW];
        ok = u8_to_w(g_snap.venv_python, w, PY_ENV_PATHW) && file_exists_w(w);
    }
    LeaveCriticalSection(&g_lock);
    return ok;
}

bool python_env_venv_usable(void) {
    char py[PY_ENV_PATH_CAP];
    python_env_venv_python(py, sizeof py);
    if (!py[0]) return false;
    wchar_t w[PY_ENV_PATHW];
    return u8_to_w(py, w, PY_ENV_PATHW) && file_exists_w(w);
}

void python_env_snapshot(py_env_snapshot *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!g_lock_ok) return;
    EnterCriticalSection(&g_lock);
    *out = g_snap;
    LeaveCriticalSection(&g_lock);
}

int python_env_copy_packages(py_env_pkg *out, int max) {
    if (!out || max <= 0 || !g_lock_ok) return 0;
    EnterCriticalSection(&g_lock);
    int n = g_pkg_count < max ? g_pkg_count : max;
    if (n > 0) memcpy(out, g_pkgs, sizeof out[0] * (size_t)n);
    LeaveCriticalSection(&g_lock);
    return n;
}

int python_env_copy_candidates(py_env_candidate *out, int max) {
    if (!out || max <= 0 || !g_lock_ok) return 0;
    EnterCriticalSection(&g_lock);
    int n = g_cand_count < max ? g_cand_count : max;
    if (n > 0) memcpy(out, g_cands, sizeof out[0] * (size_t)n);
    LeaveCriticalSection(&g_lock);
    return n;
}

/* ============================================================================
 *  六、Python DLL 候选扫描（注册表 / py 启动器 / 常见目录 / PATH）
 * ==========================================================================*/
static void cand_add(py_env_candidate *list, int *count, int max, const wchar_t *dll_w) {
    if (!list || !count || *count >= max || !dll_w || !dll_w[0]) return;
    if (!file_exists_w(dll_w)) return;
    char ver[16];
    if (!parse_dll_version(dll_w, ver, sizeof ver)) return;
    char u8[PY_ENV_PATH_CAP];
    if (!w_to_u8(dll_w, u8, sizeof u8) || !u8[0]) return;
    for (int i = 0; i < *count; i++)
        if (_stricmp(list[i].dll, u8) == 0) return;
    py_env_candidate *c = &list[(*count)++];
    memset(c, 0, sizeof *c);
    snprintf(c->dll, sizeof c->dll, "%s", u8);
    snprintf(c->version, sizeof c->version, "%s", ver);
    snprintf(c->label, sizeof c->label, "Python %s  ·  %s", ver, u8);
}

static void scan_dir_w(const wchar_t *dir, py_env_candidate *list, int *count, int max) {
    if (!dir || !dir[0] || *count >= max) return;
    wchar_t clean[PY_ENV_PATHW];
    wcsncpy(clean, dir, PY_ENV_PATHW - 1);
    clean[PY_ENV_PATHW - 1] = 0;
    size_t len = wcslen(clean);
    while (len > 0 && (clean[len - 1] == L'\\' || clean[len - 1] == L'/')) clean[--len] = 0;
    if (!len) return;
    wchar_t pattern[PY_ENV_PATHW];
    if (_snwprintf(pattern, PY_ENV_PATHW, L"%ls\\python3*.dll", clean) < 0) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            wchar_t full[PY_ENV_PATHW];
            if (_snwprintf(full, PY_ENV_PATHW, L"%ls\\%ls", clean, fd.cFileName) >= 0)
                cand_add(list, count, max, full);
        }
    } while (FindNextFileW(h, &fd) && *count < max);
    FindClose(h);
}

/* 枚举带通配符的目录模式（如 C:\Python3*）并逐个扫描。 */
static void scan_pattern_w(const wchar_t *pattern, py_env_candidate *list, int *count, int max) {
    if (!pattern || !pattern[0] || *count >= max) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    wchar_t prefix[PY_ENV_PATHW];
    wcsncpy(prefix, pattern, PY_ENV_PATHW - 1);
    prefix[PY_ENV_PATHW - 1] = 0;
    wchar_t *sep = wcsrchr(prefix, L'\\');
    if (sep) *sep = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
            wchar_t dir[PY_ENV_PATHW];
            if (_snwprintf(dir, PY_ENV_PATHW, L"%ls\\%ls", prefix, fd.cFileName) >= 0)
                scan_dir_w(dir, list, count, max);
        }
    } while (FindNextFileW(h, &fd) && *count < max);
    FindClose(h);
}

static void scan_conda_w(const wchar_t *base, py_env_candidate *list, int *count, int max) {
    scan_dir_w(base, list, count, max);
    wchar_t pattern[PY_ENV_PATHW];
    if (_snwprintf(pattern, PY_ENV_PATHW, L"%ls\\envs\\*", base) >= 0)
        scan_pattern_w(pattern, list, count, max);
}

static void scan_registry_root_w(HKEY root, REGSAM view, py_env_candidate *list, int *count, int max) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, L"SOFTWARE\\Python\\PythonCore", 0, KEY_READ | view, &hk) != ERROR_SUCCESS)
        return;
    for (DWORD i = 0; *count < max; i++) {
        wchar_t name[256];
        DWORD nlen = (DWORD)(sizeof name / sizeof name[0]);
        if (RegEnumKeyExW(hk, i, name, &nlen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        wchar_t sub[320];
        if (_snwprintf(sub, 320, L"%ls\\InstallPath", name) < 0) continue;
        HKEY hi = NULL;
        if (RegOpenKeyExW(hk, sub, 0, KEY_READ | view, &hi) == ERROR_SUCCESS) {
            wchar_t dir[PY_ENV_PATHW];
            DWORD len = sizeof dir;
            if (RegQueryValueExW(hi, NULL, NULL, NULL, (LPBYTE)dir, &len) == ERROR_SUCCESS) {
                dir[(sizeof dir / sizeof dir[0]) - 1] = 0;
                scan_dir_w(dir, list, count, max);
            }
            RegCloseKey(hi);
        }
    }
    RegCloseKey(hk);
}

static void scan_app_paths_w(HKEY root, py_env_candidate *list, int *count, int max) {
    HKEY hk = NULL;
    if (RegOpenKeyExW(root, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\python.exe",
                      0, KEY_READ, &hk) != ERROR_SUCCESS)
        return;
    wchar_t exe[PY_ENV_PATHW];
    DWORD len = sizeof exe;
    if (RegQueryValueExW(hk, NULL, NULL, NULL, (LPBYTE)exe, &len) == ERROR_SUCCESS) {
        exe[(sizeof exe / sizeof exe[0]) - 1] = 0;
        wchar_t dir[PY_ENV_PATHW];
        path_dirname_w(exe, dir, PY_ENV_PATHW);
        scan_dir_w(dir, list, count, max);
    }
    RegCloseKey(hk);
}

static void scan_launcher_w(py_env_candidate *list, int *count, int max) {
    if (*count >= max) return;
    wchar_t windir[PY_ENV_PATHW];
    UINT n = GetWindowsDirectoryW(windir, PY_ENV_PATHW);
    if (n == 0 || n >= PY_ENV_PATHW) return;
    wchar_t pyexe[PY_ENV_PATHW];
    if (_snwprintf(pyexe, PY_ENV_PATHW, L"%ls\\py.exe", windir) < 0) return;
    if (!file_exists_w(pyexe)) return;
    char *out = NULL;
    DWORD code = 0;
    if (!run_capture_w(pyexe, L"\"-0p\"", NULL, &out, &code, NULL, 0) ||
        code != 0 || !out) {
        free(out);
        return;
    }
    /* 每行形如： -V:3.12 *        C:\Python312\python.exe */
    for (char *line = out; line && *line;) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = 0;
        char *p = line;
        while (*p && !((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'))) p++;
        if (p[0] && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) {
            char *end = p + strlen(p);
            while (end > p && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
            wchar_t exe_w[PY_ENV_PATHW];
            if (u8_to_w(p, exe_w, PY_ENV_PATHW)) {
                wchar_t dir[PY_ENV_PATHW];
                path_dirname_w(exe_w, dir, PY_ENV_PATHW);
                scan_dir_w(dir, list, count, max);
            }
        }
        if (!nl) break;
        line = nl + 1;
        while (*line == '\r' || *line == '\n') line++;
    }
    free(out);
}

static void scan_common_w(py_env_candidate *list, int *count, int max) {
    wchar_t buf[PY_ENV_PATHW];
    const wchar_t *local = _wgetenv(L"LOCALAPPDATA");
    if (local && local[0]) {
        if (_snwprintf(buf, PY_ENV_PATHW, L"%ls\\Programs\\Python\\Python3*", local) >= 0)
            scan_pattern_w(buf, list, count, max);
    }
    scan_pattern_w(L"C:\\Python3*", list, count, max);
    scan_pattern_w(L"C:\\Program Files\\Python3*", list, count, max);
    const wchar_t *profile = _wgetenv(L"USERPROFILE");
    if (profile && profile[0]) {
        if (_snwprintf(buf, PY_ENV_PATHW, L"%ls\\anaconda3", profile) >= 0)
            scan_conda_w(buf, list, count, max);
        if (_snwprintf(buf, PY_ENV_PATHW, L"%ls\\miniconda3", profile) >= 0)
            scan_conda_w(buf, list, count, max);
    }
    scan_conda_w(L"C:\\ProgramData\\anaconda3", list, count, max);
    scan_conda_w(L"C:\\ProgramData\\miniconda3", list, count, max);
}

static void scan_path_w(py_env_candidate *list, int *count, int max) {
    DWORD need = GetEnvironmentVariableW(L"PATH", NULL, 0);
    if (!need) return;
    wchar_t *path = (wchar_t *)malloc((size_t)need * sizeof(wchar_t) + sizeof(wchar_t));
    if (!path) return;
    DWORD got = GetEnvironmentVariableW(L"PATH", path, need);
    if (!got) { free(path); return; }
    wchar_t *ctx = NULL;
    for (wchar_t *tok = wcstok_s(path, L";", &ctx); tok && *count < max; tok = wcstok_s(NULL, L";", &ctx))
        scan_dir_w(tok, list, count, max);
    free(path);
}

void python_env_rescan_candidates(void) {
    if (!g_lock_ok) return;
    py_env_candidate local[PY_ENV_MAX_CANDIDATES];
    int n = 0;
    scan_registry_root_w(HKEY_CURRENT_USER, KEY_WOW64_64KEY, local, &n, PY_ENV_MAX_CANDIDATES);
    scan_registry_root_w(HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, local, &n, PY_ENV_MAX_CANDIDATES);
    scan_registry_root_w(HKEY_CURRENT_USER, KEY_WOW64_32KEY, local, &n, PY_ENV_MAX_CANDIDATES);
    scan_registry_root_w(HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, local, &n, PY_ENV_MAX_CANDIDATES);
    scan_app_paths_w(HKEY_CURRENT_USER, local, &n, PY_ENV_MAX_CANDIDATES);
    scan_app_paths_w(HKEY_LOCAL_MACHINE, local, &n, PY_ENV_MAX_CANDIDATES);
    scan_launcher_w(local, &n, PY_ENV_MAX_CANDIDATES);
    scan_common_w(local, &n, PY_ENV_MAX_CANDIDATES);
    scan_path_w(local, &n, PY_ENV_MAX_CANDIDATES);
    EnterCriticalSection(&g_lock);
    g_cand_count = n;
    if (n > 0) memcpy(g_cands, local, sizeof local[0] * (size_t)n);
    LeaveCriticalSection(&g_lock);
}
