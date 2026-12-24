/* ============================================================================
 *  term_vm.c —— 终端的 Lua 线程
 * ----------------------------------------------------------------------------
 *  三条不变量，改这个文件时别破坏：
 *
 *  ① **只有线程自己碰 lua_State**。界面线程能做的只有：塞任务、置停止位、
 *     取输出、看状态。所有 lua_* 调用都在 term_vm_proc 里。
 *
 *  ② **输出缓冲只有一把锁**。print 在终端线程里追加，drain 在界面线程里取走，
 *     两者都用 vm->lock。持锁期间不调 Lua、不做 I/O，所以不会和别的锁交叉。
 *
 *  ③ **销毁顺序是"先停、再 join、最后 free"**。停止位让守卫把 chunk 打断；
 *     join 保证线程不再碰 vm；free 才不会踩到还在跑的代码。反了就是
 *     use-after-free，而且只在"关标签时脚本正在跑"这种边角里才炸。
 * ==========================================================================*/

#include "term_vm.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "lua_ext.h"
#include "python_env.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* 输出缓冲上限。终端里 `for i=1,1e6 do print(i) end` 一次能刷出几十 MB，
 * 而屏幕上只有几十行——留 1 MB 足够覆盖"往上翻一屏"，再多就是白占内存。
 * 超了就丢掉最旧的一半（保留最近的输出，用户看的就是最近的那些）。 */
#define TERM_VM_OUT_CAP (1024u * 1024u)

/* 排队上限。终端一次只该有一条命令在跑，多出来的只可能是"用户手快"，
 * 4 条足够，再多就是脚本自己往队列里灌（它没有这个接口）。 */
#define TERM_VM_JOB_MAX 4

typedef struct term_vm_job {
    char *name;
    char *src;
    /* Lua：sys.argv（argv[0] 是脚本名）；Python：name=解释器路径、src=工作目录、
     * argv=传给解释器的实参。深拷贝：界面线程提交完就回去画界面了。 */
    int argc;
    char **argv;
    bool is_python;
} term_vm_job;

struct term_vm {
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE cv;
    HANDLE thread;
    DWORD thread_id;
    bool quit;

    /* 停止位：守卫钩子读它。用 Interlocked 访问，因为写的一方是界面线程、
     * 读的一方是终端线程，普通 bool 在优化后可能被缓存进寄存器。 */
    volatile LONG stop;
    volatile LONG hit;             /* 守卫确实掐断过一段代码（一次中断消费掉就置 1） */
    bool busy;                     /* 有 chunk 在跑（受 lock 保护） */
    /* 还有没跑完的协程。由终端线程在每轮结束时刷新，界面线程只读——
     * lua_ext_alive 要碰 lua_State 旁边的任务表，不能跨线程调，所以缓存一份。 */
    bool live;
    /* 有挂着的订阅（脚本已经结束）。和 live 分开：订阅不该让终端一直以为
     * 命令没跑完，但状态栏需要知道"还有耳朵在听"。 */
    bool watching;

    term_vm_job jobs[TERM_VM_JOB_MAX];
    int job_head, job_count;

    /* 输出。out 是环形增长缓冲，out_len 是当前有效长度。 */
    char *out;
    size_t out_len, out_cap;
    bool out_dropped;

    /* 叫醒帧循环用的回调。wake_posted 是"已经投过一条唤醒、界面还没来取"的
     * 标志：脚本 `for i=1,1e6 do print(i) end` 每次都投一条消息会把消息队列灌满，
     * 而界面一帧就能把缓冲搬空，多投的那些全是白费。 */
    term_vm_wake_fn wake;
    void *wake_user;
    volatile LONG wake_posted;

    lua_ext_vm *lua;               /* 只在终端线程里用 */
};

/* ============================================================================
 *  一、输出
 * ==========================================================================*/

/* 追加输出。调用方：终端线程（持锁调用）。 */
static void term_vm_out_locked(term_vm *vm, const char *data, size_t len) {
    if (!len) return;
    if (vm->out_len + len > TERM_VM_OUT_CAP) {
        /* 丢掉最旧的一半，给新数据腾地方。切点可能落在转义序列或半个汉字上，
         * 后果只是某一行颜色不对——比"输出全丢"或"内存涨到几百 MB"都好。 */
        size_t keep = TERM_VM_OUT_CAP / 2;
        if (vm->out_len > keep) {
            memmove(vm->out, vm->out + (vm->out_len - keep), keep);
            vm->out_len = keep;
        }
        vm->out_dropped = true;
        if (vm->out_len + len > TERM_VM_OUT_CAP) {
            if (len > TERM_VM_OUT_CAP) { data += len - TERM_VM_OUT_CAP; len = TERM_VM_OUT_CAP; }
            vm->out_len = 0;
        }
    }
    if (vm->out_len + len + 1 > vm->out_cap) {
        size_t cap = vm->out_cap ? vm->out_cap : 8192;
        while (cap < vm->out_len + len + 1) cap *= 2;
        char *grown = (char *)realloc(vm->out, cap);
        if (!grown) return;               /* 内存不够：静默丢这一段，不能把线程搞崩 */
        vm->out = grown;
        vm->out_cap = cap;
    }
    memcpy(vm->out + vm->out_len, data, len);
    vm->out_len += len;
    vm->out[vm->out_len] = 0;
}

static void term_vm_out(term_vm *vm, const char *data, size_t len) {
    bool wake = false;
    EnterCriticalSection(&vm->lock);
    term_vm_out_locked(vm, data, len);
    /* 合并投递：只有"上次投的那条还没被界面消费掉"时才跳过。锁内只置位，
     * 真正的投递放到锁外——回调是宿主的代码，不该在持锁时被调。 */
    if (vm->wake && InterlockedCompareExchange(&vm->wake_posted, 1, 0) == 0) wake = true;
    LeaveCriticalSection(&vm->lock);
    if (wake) vm->wake(vm->wake_user);
}

static void term_vm_puts(term_vm *vm, const char *s) { term_vm_out(vm, s, strlen(s)); }

/* 状态变了（作业结束、协程推进、中断收尾）就叫醒界面重画一次。
 * 和输出共用同一个合并标志：界面一帧里本来就既搬输出又读状态，多投一条消息
 * 只是白跑一趟。只在终端线程里调。 */
static void term_vm_poke(term_vm *vm) {
    if (vm->wake && InterlockedCompareExchange(&vm->wake_posted, 1, 0) == 0)
        vm->wake(vm->wake_user);
}

/* 宿主回调：Lua 的 print 与脚本错误都走这里。**在终端线程里被调用**。 */
static void term_vm_print(void *user, const char *text, size_t len) {
    term_vm_out((term_vm *)user, text, len);
}

/* 守卫：每 2000 条指令被问一次"还继续吗"。只在终端线程里跑。
 *
 * 读到停止位就**消费掉**它（清位 + 记 hit）再返回 false。谁来清这个位决定了
 * "按一次 Ctrl+C 到底掐断多少东西"：
 *   · 钩子清 → 一次 Ctrl+C 只掐断它撞上的那一段代码。后台还有别的协程在跑，
 *     它们下一轮照样继续（用户按 Ctrl+C 是停"刚才那个脚本"，不是停全部）；
 *   · 若改成循环里无条件清 → 停在"没有作业、协程都在睡"的时候会被悄悄丢掉；
 *   · 若根本不清 → 之后每个协程一启动就被杀，脚本再也跑不起来。
 * hit 是给 run_job 看的：它决定报"^C 已中断"还是报真正的脚本错误。 */
static bool term_vm_guard(void *user) {
    term_vm *vm = (term_vm *)user;
    if (InterlockedCompareExchange(&vm->stop, 0, 0) == 0) return true;
    InterlockedExchange(&vm->stop, 0);
    InterlockedExchange(&vm->hit, 1);
    return false;
}

/* ============================================================================
 *  二、线程
 * ==========================================================================*/

/* 从队列取一条任务（持锁调用）。返回 false 表示队列空。 */
static bool term_vm_take_locked(term_vm *vm, term_vm_job *out) {
    if (vm->job_count == 0) return false;
    *out = vm->jobs[vm->job_head];
    vm->jobs[vm->job_head] = (term_vm_job){ NULL, NULL, 0, NULL, false };
    vm->job_head = (vm->job_head + 1) % TERM_VM_JOB_MAX;
    vm->job_count--;
    return true;
}

/* 释放一条作业持有的字符串。argv 是二级堆：先放每个元素再放数组本身。 */
static void term_vm_job_clear(term_vm_job *job) {
    free(job->name);
    free(job->src);
    for (int i = 0; i < job->argc; i++) free(job->argv[i]);
    free(job->argv);
    job->name = job->src = NULL;
    job->argv = NULL;
    job->argc = 0;
    job->is_python = false;
}

/* ---- Python 子进程作业：构建命令行、流式转发输出、Ctrl+C 终止 ---- */
typedef struct tv_wb {
    wchar_t *p;
    size_t len, cap;
    bool overflow;
} tv_wb;

static void tv_wb_init(tv_wb *b, wchar_t *buf, size_t cap) {
    b->p = buf; b->len = 0; b->cap = cap; b->overflow = false;
    if (cap) buf[0] = 0;
}

static void tv_wb_putc(tv_wb *b, wchar_t c) {
    if (!b || !b->p || !b->cap) return;
    if (b->len + 1 >= b->cap) { b->overflow = true; return; }
    b->p[b->len++] = c;
    b->p[b->len] = 0;
}

static void tv_wb_puts(tv_wb *b, const wchar_t *s) {
    while (s && *s) tv_wb_putc(b, *s++);
}

/* Windows 命令行参数引号规则（反斜杠在引号前成对转义）。 */
static void tv_wb_quoted(tv_wb *b, const wchar_t *arg) {
    tv_wb_putc(b, L'"');
    if (arg) {
        size_t bs = 0;
        for (const wchar_t *p = arg; *p; p++) {
            if (*p == L'\\') {
                bs++;
            } else if (*p == L'"') {
                for (size_t i = 0; i < bs * 2 + 1; i++) tv_wb_putc(b, L'\\');
                tv_wb_putc(b, L'"');
                bs = 0;
            } else {
                for (size_t i = 0; i < bs; i++) tv_wb_putc(b, L'\\');
                tv_wb_putc(b, *p);
                bs = 0;
            }
        }
        for (size_t i = 0; i < bs * 2; i++) tv_wb_putc(b, L'\\');
    }
    tv_wb_putc(b, L'"');
}

static bool tv_to_w(const char *s, wchar_t *out, int cap) {
    if (!out || cap <= 0) return false;
    out[0] = 0;
    if (!s || !s[0]) return true;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
    if (n <= 0) { out[0] = 0; return false; }
    out[cap - 1] = 0;
    return true;
}

/* ---- 子进程环境：虚拟环境与脚本根目录 ------------------------------------
 * 终端的 python 命令直接启动 venv 的 python.exe，venv 自己能从 pyvenv.cfg
 * 识别环境；但脚本里起的子进程、以及 `cd` 到别处后的 `python -m 模块` 还需要
 * 环境变量配合：VIRTUAL_ENV 指向当前 venv、PATH 前面加 venv\Scripts、
 * PYTHONPATH 前面加脚本根目录（与嵌入的 python 模块一致）、PYTHONUTF8=1
 * 让子进程也保持 UTF-8。只构造子进程环境块，不改本进程的环境变量。 */
typedef struct tv_ws {
    wchar_t *p;
    size_t len, cap;
    bool oom;
} tv_ws;

static void tv_ws_free(tv_ws *s) {
    free(s->p);
    s->p = NULL;
    s->len = s->cap = 0;
}

static bool tv_ws_reserve(tv_ws *s, size_t extra) {
    if (s->oom) return false;
    if (s->len + extra + 1 <= s->cap) return true;
    size_t ncap = s->cap ? s->cap : 256;
    while (ncap < s->len + extra + 1) ncap *= 2;
    wchar_t *np = (wchar_t *)realloc(s->p, ncap * sizeof(wchar_t));
    if (!np) { s->oom = true; return false; }
    s->p = np;
    s->cap = ncap;
    return true;
}

static void tv_ws_addn(tv_ws *s, const wchar_t *text, size_t n) {
    if (!tv_ws_reserve(s, n)) return;
    if (n) memcpy(s->p + s->len, text, n * sizeof(wchar_t));
    s->len += n;
    s->p[s->len] = 0;
}

static void tv_ws_adds(tv_ws *s, const wchar_t *text) {
    if (text) tv_ws_addn(s, text, wcslen(text));
}

static void tv_ws_addc(tv_ws *s, wchar_t c) { tv_ws_addn(s, &c, 1); }

static wchar_t *tv_dup_wide(const wchar_t *s) {
    if (!s) return NULL;
    size_t n = wcslen(s);
    wchar_t *r = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
    if (!r) return NULL;
    memcpy(r, s, (n + 1) * sizeof(wchar_t));
    return r;
}

/* prefix 拼到 old_val 前面（分号分隔）；old_val 为空就只放 prefix。 */
static wchar_t *tv_path_prepend(const wchar_t *prefix, const wchar_t *old_val) {
    if (!prefix || !prefix[0]) return NULL;
    size_t n1 = wcslen(prefix);
    size_t n2 = (old_val && old_val[0]) ? wcslen(old_val) : 0;
    size_t total = n1 + (n2 ? 1 + n2 : 0);
    wchar_t *r = (wchar_t *)malloc((total + 1) * sizeof(wchar_t));
    if (!r) return NULL;
    memcpy(r, prefix, n1 * sizeof(wchar_t));
    if (n2) {
        r[n1] = L';';
        memcpy(r + n1 + 1, old_val, n2 * sizeof(wchar_t));
    }
    r[total] = 0;
    return r;
}

static wchar_t *tv_build_python_env(const wchar_t *venv_w, const char *script_u8) {
    wchar_t script_w[PY_ENV_PATH_CAP] = {0};
    if (script_u8 && script_u8[0])
        tv_to_w(script_u8, script_w, PY_ENV_PATH_CAP);
    wchar_t scripts_w[PY_ENV_PATH_CAP] = {0};
    if (venv_w && venv_w[0]) {
        _snwprintf(scripts_w, PY_ENV_PATH_CAP, L"%ls\\Scripts", venv_w);
        scripts_w[PY_ENV_PATH_CAP - 1] = 0;
    }

    LPWCH env = GetEnvironmentStringsW();
    const wchar_t *old_path = NULL, *old_pypath = NULL;
    if (env) {
        for (const wchar_t *p = env; *p; p += wcslen(p) + 1) {
            if (_wcsnicmp(p, L"PATH=", 5) == 0) old_path = p + 5;
            else if (_wcsnicmp(p, L"PYTHONPATH=", 11) == 0) old_pypath = p + 11;
        }
    }
    wchar_t *new_path = scripts_w[0] ? tv_path_prepend(scripts_w, old_path) : NULL;
    wchar_t *new_pypath = script_w[0] ? tv_path_prepend(script_w, old_pypath) : NULL;
    wchar_t *new_venv = (venv_w && venv_w[0]) ? tv_dup_wide(venv_w) : NULL;

    tv_ws out;
    memset(&out, 0, sizeof out);
    bool has_path = false, has_pypath = false, has_venv = false, has_utf8 = false;
    if (env) {
        for (const wchar_t *p = env; *p; p += wcslen(p) + 1) {
            size_t len = wcslen(p);
            if (new_path && _wcsnicmp(p, L"PATH=", 5) == 0) {
                tv_ws_adds(&out, L"PATH=");
                tv_ws_adds(&out, new_path);
                tv_ws_addc(&out, L'\0');
                has_path = true;
            } else if (new_pypath && _wcsnicmp(p, L"PYTHONPATH=", 11) == 0) {
                tv_ws_adds(&out, L"PYTHONPATH=");
                tv_ws_adds(&out, new_pypath);
                tv_ws_addc(&out, L'\0');
                has_pypath = true;
            } else if (new_venv && _wcsnicmp(p, L"VIRTUAL_ENV=", 12) == 0) {
                tv_ws_adds(&out, L"VIRTUAL_ENV=");
                tv_ws_adds(&out, new_venv);
                tv_ws_addc(&out, L'\0');
                has_venv = true;
            } else if (_wcsnicmp(p, L"PYTHONUTF8=", 11) == 0) {
                tv_ws_adds(&out, L"PYTHONUTF8=1");
                tv_ws_addc(&out, L'\0');
                has_utf8 = true;
            } else {
                tv_ws_addn(&out, p, len);
                tv_ws_addc(&out, L'\0');
            }
        }
        FreeEnvironmentStringsW(env);
    }
    if (new_path && !has_path) {
        tv_ws_adds(&out, L"PATH="); tv_ws_adds(&out, new_path); tv_ws_addc(&out, L'\0');
    }
    if (new_pypath && !has_pypath) {
        tv_ws_adds(&out, L"PYTHONPATH="); tv_ws_adds(&out, new_pypath); tv_ws_addc(&out, L'\0');
    }
    if (new_venv && !has_venv) {
        tv_ws_adds(&out, L"VIRTUAL_ENV="); tv_ws_adds(&out, new_venv); tv_ws_addc(&out, L'\0');
    }
    if (!has_utf8) {
        tv_ws_adds(&out, L"PYTHONUTF8=1"); tv_ws_addc(&out, L'\0');
    }
    tv_ws_addc(&out, L'\0');
    free(new_path);
    free(new_pypath);
    free(new_venv);
    /* Windows Unicode 环境块实测可远大于 32767 字符（WorkBuddy 父环境本身
     * 就接近 3.3 万字符），这里不做人为 32K 截断，只防异常失控分配。 */
    if (out.oom || out.len > 1048576) {
        tv_ws_free(&out);
        return NULL;
    }
    return out.p;
}

static void term_vm_run_python(term_vm *vm, term_vm_job *job) {
    uint64_t started = GetTickCount64();
    InterlockedExchange(&vm->stop, 0);
    InterlockedExchange(&vm->hit, 0);

    wchar_t exe_w[1024], cwd_w[1024];
    if (!tv_to_w(job->name, exe_w, (int)(sizeof exe_w / sizeof exe_w[0])) || !exe_w[0]) {
        term_vm_puts(vm, "\x1b[31mPython 解释器路径无效\x1b[0m\n");
        return;
    }
    tv_to_w(job->src, cwd_w, (int)(sizeof cwd_w / sizeof cwd_w[0]));

    wchar_t cmd[16384];
    tv_wb wb;
    tv_wb_init(&wb, cmd, sizeof cmd / sizeof cmd[0]);
    tv_wb_quoted(&wb, exe_w);
    tv_wb_puts(&wb, L" -X utf8 -u");
    for (int i = 0; i < job->argc; i++) {
        wchar_t arg_w[2048];
        if (!tv_to_w(job->argv[i], arg_w, (int)(sizeof arg_w / sizeof arg_w[0]))) {
            term_vm_puts(vm, "\x1b[31mPython 参数编码无效\x1b[0m\n");
            return;
        }
        tv_wb_putc(&wb, L' ');
        tv_wb_quoted(&wb, arg_w);
    }
    if (wb.overflow) {
        term_vm_puts(vm, "\x1b[31mPython 命令行过长\x1b[0m\n");
        return;
    }

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        term_vm_puts(vm, "\x1b[31m创建输出管道失败\x1b[0m\n");
        return;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);
    HANDLE hNul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &sa, OPEN_EXISTING, 0, NULL);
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
    wchar_t *env_block = NULL;
    {
        char venv_u8[PY_ENV_PATH_CAP], script_u8[PY_ENV_PATH_CAP];
        wchar_t venv_w[PY_ENV_PATH_CAP] = {0};
        python_env_venv_dir(venv_u8, sizeof venv_u8);
        python_env_script_dir(script_u8, sizeof script_u8);
        if (venv_u8[0]) tv_to_w(venv_u8, venv_w, PY_ENV_PATH_CAP);
        env_block = tv_build_python_env(venv_w, script_u8);
    }
    DWORD flags = CREATE_NO_WINDOW | (env_block ? CREATE_UNICODE_ENVIRONMENT : 0);
    BOOL ok = CreateProcessW(exe_w, cmd, NULL, NULL, TRUE, flags, env_block,
                             cwd_w[0] ? cwd_w : NULL, &si, &pi);
    DWORD create_err = GetLastError();
    free(env_block);
    CloseHandle(hWrite);
    if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
    if (!ok) {
        CloseHandle(hRead);
        char line[160];
        snprintf(line, sizeof line, "\x1b[31m启动 Python 失败（错误 %lu）\x1b[0m\n", create_err);
        term_vm_puts(vm, line);
        return;
    }

    char buf[4096];
    bool stopped = false;
    for (;;) {
        if (InterlockedCompareExchange(&vm->stop, 0, 0) != 0) {
            InterlockedExchange(&vm->stop, 0);
            InterlockedExchange(&vm->hit, 1);
            stopped = true;
            TerminateProcess(pi.hProcess, 1);
            break;
        }
        DWORD avail = 0;
        if (PeekNamedPipe(hRead, NULL, 0, NULL, &avail, NULL)) {
            while (avail > 0) {
                DWORD want = avail > sizeof buf ? (DWORD)sizeof buf : avail;
                DWORD got = 0;
                if (!ReadFile(hRead, buf, want, &got, NULL) || got == 0) break;
                term_vm_out(vm, buf, got);
                avail -= got;
            }
        }
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) break;
        Sleep(10);
    }
    /* 子进程已退出：把管道里剩余的输出读干净。 */
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(hRead, NULL, 0, NULL, &avail, NULL) || avail == 0) break;
        DWORD want = avail > sizeof buf ? (DWORD)sizeof buf : avail;
        DWORD got = 0;
        if (!ReadFile(hRead, buf, want, &got, NULL) || got == 0) break;
        term_vm_out(vm, buf, got);
    }
    CloseHandle(hRead);
    WaitForSingleObject(pi.hProcess, 2000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (stopped) {
        term_vm_puts(vm, "\x1b[33m^C 已中断\x1b[0m\n");
    } else if (code != 0) {
        char line[128];
        snprintf(line, sizeof line, "\x1b[31m进程退出，代码 %lu\x1b[0m\n", (unsigned long)code);
        term_vm_puts(vm, line);
    } else if (GetTickCount64() - started > 200) {
        char line[96];
        snprintf(line, sizeof line, "\x1b[2m完成，用时 %llu ms\x1b[0m\n",
                 (unsigned long long)(GetTickCount64() - started));
        term_vm_puts(vm, line);
    }
    InterlockedExchange(&vm->stop, 0);
}

static void term_vm_run_job(term_vm *vm, term_vm_job *job) {
    if (job->is_python) {
        term_vm_run_python(vm, job);
        term_vm_job_clear(job);
        return;
    }

    char err[512] = "";
    uint64_t started = GetTickCount64();
    /* 新命令不该被上一轮遗留的中断杀掉（用户按完 Ctrl+C 紧接着敲下一条，
     * 停止位可能还挂着）。 */
    InterlockedExchange(&vm->stop, 0);
    InterlockedExchange(&vm->hit, 0);

    /* sys.argv 是"这一次运行"的：上一条命令的参数不能漏到下一条里，
     * 所以每条作业开跑前都重设（argc 为 0 就是清空）。 */
    lua_ext_set_argv(vm->lua, job->argc, (const char *const *)job->argv);
    bool ok = lua_ext_run(vm->lua, job->name, job->src, started, err, sizeof err);
    bool stopped = InterlockedCompareExchange(&vm->hit, 0, 0) != 0;
    /* sys.exit：码和信息都在 vm 上，退出报告由 proc 统一打（那里能安全地
     * stop_all，而这里刚从 lua_ext_run 回来，虽然也不在 resume 里，但把
     * "打印"和"收尾"放一处更好懂）。 */
    bool exited = lua_ext_exit_pending(vm->lua);

    if (!ok && !exited) {
        /* 被中断时 Lua 报的是"脚本已被中断"，那句话对用户没有信息量，
         * 换成终端里惯用的说法，并且不涂成错误色——是用户自己按的。 */
        if (stopped) term_vm_puts(vm, "\x1b[33m^C 已中断\x1b[0m\n");
        else {
            char line[640];
            snprintf(line, sizeof line, "\x1b[31m%s\x1b[0m\n", err[0] ? err : "运行失败");
            term_vm_puts(vm, line);
        }
    } else if (ok && !exited && GetTickCount64() - started > 200) {
        /* 跑得久的才报一声"完事了"：瞬时的命令（print(1)）多一行"完成"是噪音，
         * 而跑了两秒的脚本如果一声不响，用户不知道它到底结束了没有。 */
        char line[96];
        snprintf(line, sizeof line, "\x1b[2m完成，用时 %llu ms\x1b[0m\n",
                 (unsigned long long)(GetTickCount64() - started));
        term_vm_puts(vm, line);
    }
    term_vm_job_clear(job);

    /* 这一条作业已经结束，针对它的中断到此为止（钩子可能没赶上就返回了）。 */
    InterlockedExchange(&vm->stop, 0);
}

static DWORD WINAPI term_vm_proc(void *arg) {
    term_vm *vm = (term_vm *)arg;

    /* 虚拟机在**自己的线程**里建：lua_ext_vm 的契约是"谁建谁用"，而 print
     * 回调也在这个线程里被调用，宿主不需要为跨线程访问做任何准备。 */
    lua_ext_host h;
    memset(&h, 0, sizeof h);
    h.user = vm;
    h.print = term_vm_print;      /* 其余（serial 的 write/port）留空：终端没有串口 */
    vm->lua = lua_ext_open(&h);
    if (!vm->lua) term_vm_puts(vm, "\x1b[31m创建 Lua 虚拟机失败（内存不足）\x1b[0m\n");
    else lua_ext_set_guard(vm->lua, term_vm_guard, vm, 2000);

    for (;;) {
        term_vm_job job = { NULL, NULL, 0, NULL, false };
        bool has = false;

        EnterCriticalSection(&vm->lock);
        if (!vm->quit && vm->job_count == 0 && vm->stop == 0) {
            /* 没有活干就睡，但**不能睡死**：脚本里的 sys.wait 要靠 pump 推进，
             * 到期时刻由 lua_ext_next_due 给出。上限 200 ms 是兜底——真出现
             * "算不出到期却有事要做"的情况，最坏晚 200 ms 被发现。 */
            DWORD wait = 200;
            uint64_t due = vm->lua ? lua_ext_next_due(vm->lua) : 0;
            if (due) {
                uint64_t now = GetTickCount64();
                wait = due > now ? (DWORD)(due - now) : 0;
                if (wait > 200) wait = 200;
            }
            if (!vm->quit && vm->job_count == 0)
                SleepConditionVariableCS(&vm->cv, &vm->lock, wait);
        }
        if (vm->quit) { LeaveCriticalSection(&vm->lock); break; }
        has = term_vm_take_locked(vm, &job);
        vm->busy = has;
        LeaveCriticalSection(&vm->lock);

        if (has) term_vm_run_job(vm, &job);
        else if (vm->lua && InterlockedCompareExchange(&vm->stop, 0, 0) != 0) {
            /* 没有作业在跑，中断针对的就是后台协程/订阅：直接收掉。
             * 不能指望守卫钩子——它按指令数触发，而这类脚本每次恢复只跑几十条
             * 指令就睡回去，要好几秒才轮到，用户会以为 Ctrl+C 失灵了。 */
            bool was = lua_ext_stop_all(vm->lua);
            InterlockedExchange(&vm->stop, 0);
            if (was) term_vm_puts(vm, "\x1b[33m^C 已停止后台任务\x1b[0m\n");
        }

        /* 推进协程。返回值是"这一轮真的 resume 了几个"：推进了就说明界面上的
         * 东西（输出、进度、状态）可能变了，得叫醒它重画——终端线程不叫，
         * 帧循环睡着的时候 sys.write 画的进度条只能等下一个偶然事件。 */
        if (vm->lua && lua_ext_pump(vm->lua, GetTickCount64()) > 0) term_vm_poke(vm);

        /* sys.exit 统一收尾。放在 pump 之后，不管它是从顶层 chunk、sys.task
         * 还是订阅回调里调用的，走到这里都已经脱离 resume，可以安全地
         * stop_all（清协程会 unref registry，不能和 resume 抢）。 */
        if (vm->lua && lua_ext_exit_pending(vm->lua)) {
            int code = lua_ext_exit_code(vm->lua);
            const char *msg = lua_ext_exit_message(vm->lua);
            lua_ext_stop_all(vm->lua);
            if (msg && msg[0]) {
                char line[720];
                snprintf(line, sizeof line, "\x1b[31m错误：%s\x1b[0m\n", msg);
                term_vm_puts(vm, line);
            } else if (code != 0) {
                char line[96];
                snprintf(line, sizeof line, "\x1b[33m退出，代码 %d\x1b[0m\n", code);
                term_vm_puts(vm, line);
            } else {
                term_vm_puts(vm, "\x1b[2m已退出\x1b[0m\n");
            }
            lua_ext_clear_exit(vm->lua);
        }

        /* 停止位**不在这里清**：有作业时由 run_job 收尾，没有作业时上面刚处理
         * 过（见 term_vm_guard 的注释）。 */

        EnterCriticalSection(&vm->lock);
        bool quit = vm->quit;
        vm->busy = false;
        /* 刷新"还有活的东西"。必须在锁内写：界面线程正在读。 */
        bool was_live = vm->live, was_watching = vm->watching;
        vm->live = vm->job_count > 0 || (vm->lua && lua_ext_alive(vm->lua));
        vm->watching = vm->lua && lua_ext_subscribed(vm->lua);
        bool changed = vm->live != was_live || vm->watching != was_watching;
        LeaveCriticalSection(&vm->lock);
        if (quit) break;
        /* 状态变了要叫醒界面：脚本结束时输入行要解锁、状态栏要从"运行中"变回
         * "就绪"，这些都不是输出，光靠上面的输出唤醒等不到（静默跑完的脚本
         * 一个字节都没写，输入框会一直灰着）。`has` 覆盖"作业跑完了"这一次
         * busy true→false 的翻转，它不一定伴随 live 变化。 */
        if (has || changed) term_vm_poke(vm);
    }

    if (vm->lua) { lua_ext_close(vm->lua); vm->lua = NULL; }
    return 0;
}

/* ============================================================================
 *  三、对外接口
 * ==========================================================================*/

term_vm *term_vm_create(void) {
    term_vm *vm = (term_vm *)calloc(1, sizeof *vm);
    if (!vm) return NULL;
    InitializeCriticalSection(&vm->lock);
    InitializeConditionVariable(&vm->cv);
    vm->thread = CreateThread(NULL, 0, term_vm_proc, vm, 0, &vm->thread_id);
    if (!vm->thread) {
        DeleteCriticalSection(&vm->lock);
        free(vm);
        return NULL;
    }
    return vm;
}

void term_vm_set_waker(term_vm *vm, term_vm_wake_fn fn, void *user) {
    if (!vm) return;
    /* 只在建好之后、提交第一条作业之前设：线程已经在跑了，但它这会儿没有作业、
     * 也没有协程，不会有人读这两个字段（写指针是原子的，读的一方要么看到旧值
     * 要么看到新值，都不会读到半截）。 */
    vm->wake = fn;
    vm->wake_user = user;
}

void term_vm_destroy(term_vm *vm) {
    if (!vm) return;
    EnterCriticalSection(&vm->lock);
    vm->quit = true;
    InterlockedExchange(&vm->stop, 1);        /* 让正在跑的 chunk 尽快抛错退出 */
    for (int i = 0; i < TERM_VM_JOB_MAX; i++) term_vm_job_clear(&vm->jobs[i]);
    vm->job_count = 0;
    WakeAllConditionVariable(&vm->cv);
    LeaveCriticalSection(&vm->lock);

    /* join 不会无限期挂住：停止位已经置上，守卫每 2000 条指令就会看到它。
     * 唯一可能久等的是"脚本正卡在一个 C 函数里"（比如阻塞的 I/O）——那种
     * 情况本来也没法从外面打断，等它自己返回。 */
    WaitForSingleObject(vm->thread, INFINITE);
    CloseHandle(vm->thread);
    free(vm->out);
    DeleteCriticalSection(&vm->lock);
    free(vm);
}

bool term_vm_busy(term_vm *vm) {
    if (!vm) return false;
    EnterCriticalSection(&vm->lock);
    /* 排队也算"忙"：从 submit 到线程取走作业之间有一小段窗口，只看 vm->busy
     * 会读到 false，界面那一帧就允许再提交一条，等于"同时跑两个命令"。 */
    bool busy = vm->busy || vm->job_count > 0;
    LeaveCriticalSection(&vm->lock);
    return busy;
}

bool term_vm_alive(term_vm *vm) {
    if (!vm) return false;
    EnterCriticalSection(&vm->lock);
    /* 排队、正在跑、还有没跑完的协程，三者任一为真都算"没结束"。
     * 订阅不在这里（见 term_vm_watching）。 */
    bool live = vm->busy || vm->job_count > 0 || vm->live;
    LeaveCriticalSection(&vm->lock);
    return live;
}

bool term_vm_watching(term_vm *vm) {
    if (!vm) return false;
    EnterCriticalSection(&vm->lock);
    bool w = vm->watching;
    LeaveCriticalSection(&vm->lock);
    return w;
}

bool term_vm_submit(term_vm *vm, const char *chunkname, const char *src,
                    int argc, const char *const *argv) {
    if (!vm || !src) return false;
    char *copy = _strdup(src);
    char *name = _strdup(chunkname && chunkname[0] ? chunkname : "=lua");
    if (!copy || !name) { free(copy); free(name); return false; }

    /* sys.argv 也要拷一份：调用方的 argv 通常在界面线程的栈上（命令行的
     * 分词结果），submit 返回后就被下一行命令覆盖了。 */
    char **av = NULL;
    if (argc > 0) {
        av = (char **)calloc((size_t)argc, sizeof *av);
        if (!av) { free(copy); free(name); return false; }
        for (int i = 0; i < argc; i++) {
            av[i] = _strdup(argv && argv[i] ? argv[i] : "");
            if (!av[i]) {
                for (int j = 0; j < i; j++) free(av[j]);
                free(av); free(copy); free(name);
                return false;
            }
        }
    }

    EnterCriticalSection(&vm->lock);
    if (vm->quit || vm->job_count == TERM_VM_JOB_MAX) {
        LeaveCriticalSection(&vm->lock);
        for (int i = 0; i < argc; i++) free(av[i]);
        free(av); free(copy); free(name);
        return false;
    }
    int slot = (vm->job_head + vm->job_count) % TERM_VM_JOB_MAX;
    vm->jobs[slot].name = name;
    vm->jobs[slot].src = copy;
    vm->jobs[slot].argc = argc;
    vm->jobs[slot].argv = av;
    vm->job_count++;
    /* 排队就算"有活"：不然从 submit 到线程取走作业之间有一小段窗口，
     * 界面读到的还是上一轮的 live（false），状态栏会闪一下"就绪"。 */
    vm->live = true;
    WakeAllConditionVariable(&vm->cv);
    /* 顺手叫醒界面：输入行要在这一帧就锁上、显示灰色的命令行。不叫的话，
     * 静默脚本（`lua local x=1`）一个字节都不输出，界面可能迟迟不重画，
     * 用户会以为命令没被接受。 */
    bool wake = vm->wake && InterlockedCompareExchange(&vm->wake_posted, 1, 0) == 0;
    LeaveCriticalSection(&vm->lock);
    if (wake) vm->wake(vm->wake_user);
    return true;
}

bool term_vm_submit_python(term_vm *vm, const char *python_exe, const char *cwd,
                           int argc, const char *const *args) {
    if (!vm || !python_exe || !python_exe[0]) return false;
    term_vm_job nb;
    memset(&nb, 0, sizeof nb);
    nb.is_python = true;
    nb.name = _strdup(python_exe);
    nb.src = _strdup(cwd && cwd[0] ? cwd : "");
    if (!nb.name || !nb.src) {
        term_vm_job_clear(&nb);
        return false;
    }
    if (argc > 0) {
        nb.argv = (char **)calloc((size_t)argc, sizeof *nb.argv);
        if (!nb.argv) { term_vm_job_clear(&nb); return false; }
        for (int i = 0; i < argc; i++) {
            nb.argv[i] = _strdup(args && args[i] ? args[i] : "");
            if (!nb.argv[i]) { nb.argc = i; term_vm_job_clear(&nb); return false; }
            nb.argc = i + 1;
        }
    }
    EnterCriticalSection(&vm->lock);
    if (vm->quit || vm->job_count == TERM_VM_JOB_MAX) {
        LeaveCriticalSection(&vm->lock);
        term_vm_job_clear(&nb);
        return false;
    }
    int slot = (vm->job_head + vm->job_count) % TERM_VM_JOB_MAX;
    vm->jobs[slot] = nb;
    vm->job_count++;
    vm->live = true;
    WakeAllConditionVariable(&vm->cv);
    bool wake = vm->wake && InterlockedCompareExchange(&vm->wake_posted, 1, 0) == 0;
    LeaveCriticalSection(&vm->lock);
    if (wake) vm->wake(vm->wake_user);
    return true;
}

bool term_vm_interrupt(term_vm *vm) {
    if (!vm) return false;
    InterlockedExchange(&vm->stop, 1);
    /* 叫醒线程：它可能正睡在 200 ms 的兜底等待里。不叫醒的话，后台协程
     * 的定时器还没到期时，这一下 Ctrl+C 要等到下一轮 pump 才可能生效。 */
    WakeAllConditionVariable(&vm->cv);
    EnterCriticalSection(&vm->lock);
    /* 只有订阅也算"有东西可停"：脚本已经结束，但订阅还挂着，用户按 Ctrl+C
     * 就是想收掉它（状态栏那时显示的是"监听中 · Ctrl+C 停止订阅"）。 */
    bool any = vm->busy || vm->job_count > 0 || vm->live || vm->watching;
    LeaveCriticalSection(&vm->lock);
    return any;
}

size_t term_vm_drain(term_vm *vm, char *out, size_t cap) {
    if (!vm || !out || cap < 2) return 0;
    bool wake = false;
    EnterCriticalSection(&vm->lock);
    size_t n = vm->out_len < cap - 1 ? vm->out_len : cap - 1;
    if (n) {
        memcpy(out, vm->out, n);
        memmove(vm->out, vm->out + n, vm->out_len - n);
        vm->out_len -= n;
    }
    out[n] = 0;
    if (vm->out_len == 0 && vm->out_dropped) {
        /* 丢弃过就补一句提示，否则用户会以为脚本只输出了这么点 */
        vm->out_dropped = false;
        const char *note = "\x1b[33m[输出过多，较早的部分已丢弃]\x1b[0m\n";
        size_t nl = strlen(note);
        if (nl < cap - n) { memcpy(out + n, note, nl); n += nl; out[n] = 0; }
        else term_vm_out_locked(vm, note, nl);   /* 这帧放不下，下帧再给 */
    }
    /* 唤醒标志的重置点在这里，而不是"投递时"：取空之前都不能重投，否则
     * `for i=1,1e6 do print(i) end` 会把消息队列灌满（界面一帧就能搬空缓冲，
     * 多投的全是白跑）。反过来，缓冲还有剩就再投一条，让界面下一帧接着搬——
     * 不然这一帧的 8×8 KB 预算用完就没人叫它了，剩下的输出要等下个偶然事件。 */
    if (vm->out_len == 0) InterlockedExchange(&vm->wake_posted, 0);
    else if (vm->wake && InterlockedCompareExchange(&vm->wake_posted, 1, 0) == 0) wake = true;
    LeaveCriticalSection(&vm->lock);
    if (wake) vm->wake(vm->wake_user);
    return n;
}

bool term_vm_pending(term_vm *vm) {
    if (!vm) return false;
    EnterCriticalSection(&vm->lock);
    bool p = vm->out_len > 0;
    LeaveCriticalSection(&vm->lock);
    return p;
}
