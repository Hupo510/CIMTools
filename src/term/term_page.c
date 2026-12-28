/* ============================================================================
 *  term_page.c —— "Lua 终端"页面
 * ----------------------------------------------------------------------------
 *  一、这个页面由什么组成
 * ----------------------------------------------------------------------------
 *  外壳照日志查看器（src/logview.c）那一套：cui_doc_tabs 的标签条 + 内容 +
 *  状态栏。内容换成一个 cui_terminal，每条标签一个。
 *
 *      标签（term_tab）          说明
 *      ────────────────────────  ──────────────────────────────────────────
 *      title                     "终端 N##seq"，## 后面是身份，见下
 *      cwd                       这条终端的**虚拟工作目录**（不改进程 cwd）
 *      text / lines / term       cui_terminal 的缓冲（堆上，每条 256 KB）
 *      vm                        Lua 执行线程，第一次要跑脚本时才建
 *
 *  二、标签的身份
 * ----------------------------------------------------------------------------
 *  cui_doc_tabs 用标题当身份（同名标签必须带 "##" 键），而 cui_terminal 的输入
 *  行、历史、滚动位置也都挂在自己的 id 上。所以两者的 id 都由**自增序号**
 *  派生：标题写 "终端 2##7"，终端 id 写 "term/7"。序号跟着标签走，拖动重排、
 *  关掉别的标签都不会让谁的输入行串到别人身上。
 *
 *  三、命令与"只改虚拟机环境"
 * ----------------------------------------------------------------------------
 *  cd 改的是 term_tab.cwd 这个字符串，文件命令都经 term_fs_resolve 拼成绝对
 *  路径再交给 Win32——**从不调用 _chdir / SetCurrentDirectory**。所以：
 *
 *      · 在终端里 cd 到别处，日志查看器的相对路径、脚本目录解析都不受影响；
 *      · 两条标签可以停在两个不同的目录里，互不干扰。
 *
 *  四、脚本怎么跑
 * ----------------------------------------------------------------------------
 *  裸输入一个 .lua 文件名（或 `run x.lua`、`lua x.lua`）就把文件读出来交给
 *  term_vm，**在自己的线程里跑**：界面不卡，Ctrl+C 能掐断死循环。详见
 *  term_vm.h。`lua <代码>` 则是把这段代码直接当 chunk 跑。
 *
 *  五、Ctrl+C 的三种含义（顺序不能反）
 * ----------------------------------------------------------------------------
 *      终端里有选区       → 复制（cui_terminal 自己处理，不到这里）
 *      没有选区、有脚本在跑 → 中断脚本（term_vm_interrupt）
 *      没有选区、没有脚本   → 清掉输入行（cui_terminal 自己处理）
 *
 *  "有脚本在跑"用的是 term_vm_alive 而不是 busy：脚本顶层返回之后，sys.task
 *  建出来的任务还在定时跑，这时按 Ctrl+C 也应该能停它。停止位由守卫钩子消费，
 *  一次中断只掐断撞上的那一段（详见 term_vm.h）。
 *
 *  组件已经把前两种的"复制"和"清行"做掉了，它只把"没有选区时的 Ctrl+C"
 *  通过 tr.interrupt 报上来，这里再按"有没有脚本在跑"决定要不要中断。
 * ==========================================================================*/

#include "term_page.h"

#include "term_fs.h"
#include "term_vm.h"

#include <cui/cui_icons.h>

#include "appconfig.h"
#include "python_env.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 标签上限。再多多半是误触 ＋；这个数也是 cui_doc_tabs 一次能画的条数。 */
#define TERM_MAX_TABS 8

/* 每条标签的终端缓冲：256 KB 文本 + 4096 行记录。按 13 px 等宽字算，
 * 一屏约 30 行，4096 行够往上翻一百多屏；再多用户也不会滚。 */
#define TERM_TEXT_CAP (256u * 1024u)
#define TERM_LINE_CAP 4096

/* 脚本文件上限。与串口页的编辑器一致（1 MB）：终端不执行被截断的脚本。 */
#define TERM_SRC_CAP (1024u * 1024u)

/* ============================================================================
 *  一、状态
 * ==========================================================================*/

typedef struct term_tab {
    char title[64];                    /* 给 cui_doc_tabs 的标题，含 "##" 键 */
    char cwd[TERM_PATH_CAP];           /* 虚拟工作目录（UTF-8，反斜杠） */
    char *text;                        /* cui_terminal 的文本缓冲 */
    cui_terminal_line *lines;
    cui_terminal_buffer term;
    term_vm *vm;                       /* 懒建：只敲 ls 的标签不起 Lua 线程 */
    /* 正在跑的那条命令（用户敲的原样）。脚本跑着的时候输入行用它当灰字提示，
     * 让用户一眼看到"卡在哪条命令上"——空输入框只会让人以为终端挂了。 */
    char running[TERM_PATH_CAP];
    /* 等脚本跑完再补空行。同步命令当场就补，脚本是异步的：提交那一刻它还没
     * 结束，输出也还没出来，只能先记一笔，等 alive 变 false 再补。 */
    bool gap_pending;
    int seq;                           /* 身份序号，用来派生 id */
} term_tab;

struct term_page {
    term_tab tabs[TERM_MAX_TABS];
    int count;
    int selected;
    int seq;                           /* 下一条标签的序号 */
    /* "有新东西可画了"的回调（宿主的 cui_app_wake）。见 term_page_set_waker。 */
    void (*wake)(void *user);
    void *wake_user;
};

/* 命令表。help 直接打这张表，补全也用它——一处定义，两处使用。 */
typedef struct term_cmd {
    const char *name;
    const char *args;
    const char *help;
} term_cmd;

static const term_cmd k_cmds[] = {
    { "ls",    "[路径]",        "列出目录内容（目录在前，文件带大小）" },
    { "cd",    "[路径]",        "切换工作目录；只影响这条终端，不带参数回脚本目录" },
    { "pwd",   "",              "显示当前工作目录" },
    { "cat",   "<文件>",        "把文件内容打到终端" },
    { "mkdir", "<目录>",        "新建目录" },
    { "rm",    "[-r] <路径>...",  "删除文件或目录；-r 递归删目录" },
    { "mv",    "<源> <目标>",   "移动或改名（跨盘也行）" },
    { "cp",    "<源> <目标>",   "复制文件" },
    { "echo",  "<文本>",        "原样输出后面的文字" },
    { "lua",   "<代码|文件> [参数...]", "执行一段 Lua 代码；参数是文件时执行该文件并传参" },
    { "run",   "<文件.lua> [参数...]",  "执行 Lua 脚本（等价于直接输入文件名）" },
    { "python", "<脚本.py>|-m <模块>|-c <代码>", "用虚拟环境执行 Python（-m / -c / -V 等原版选项透传）" },
    { "clear", "",              "清屏（Ctrl+L 也行）" },
    { "help",  "",              "这份说明" },
};
#define TERM_CMD_COUNT ((int)(sizeof k_cmds / sizeof k_cmds[0]))

/* python 命令行按更大的上限拆分：`python -m pip install ...` 常常不止 8 个词。
 * 只在界面线程的 term_exec 里使用，静态存放避免每次调用占 32 KB 栈。 */
#define TERM_PY_MAX_ARGS 32
static char s_py_argv[TERM_PY_MAX_ARGS][TERM_PATH_CAP];

/* ============================================================================
 *  二、小工具
 * ==========================================================================*/

/* 脚本目录（%LOCALAPPDATA%\CIMTools\script），终端启动时落在这里。
 * 取不到就退回盘符根——总得有个能站的地方。 */
static void term_home(char *out, size_t cap) {
    const wchar_t *base = cim_config_dir_w();
    wchar_t w[TERM_PATH_CAP];
    out[0] = 0;
    if (base && base[0] && _snwprintf(w, TERM_PATH_CAP, L"%ls\\script", base) > 0) {
        wchar_t full[TERM_PATH_CAP];
        DWORD n = GetFullPathNameW(w, TERM_PATH_CAP, full, NULL);
        WideCharToMultiByte(CP_UTF8, 0, (n > 0 && n < TERM_PATH_CAP) ? full : w,
                            -1, out, (int)cap, NULL, NULL);
    }
    if (!out[0]) snprintf(out, cap, "C:\\");
}

/* "812 B" / "1.4 KB" / "12.3 MB" */
static void term_fmt_size(uint64_t n, char *out, size_t cap) {
    if (n < 1024) snprintf(out, cap, "%llu B", (unsigned long long)n);
    else if (n < 1024ull * 1024) snprintf(out, cap, "%.1f KB", (double)n / 1024.0);
    else if (n < 1024ull * 1024 * 1024) snprintf(out, cap, "%.1f MB", (double)n / (1024.0 * 1024.0));
    else snprintf(out, cap, "%.1f GB", (double)n / (1024.0 * 1024.0 * 1024.0));
}

/* 显示宽度：CJK / 全角 / emoji 算 2 格，其余 1 格。终端里的对齐必须按格算——
 * 按字节数算的话，"路径"两个字（6 字节）会被当成 6 格，表格就歪了。 */
static int term_cells(const char *s) {
    int cells = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        uint32_t cp;
        int len;
        if (*p < 0x80) { cp = *p; len = 1; }
        else if ((*p >> 5) == 6) { cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F); len = 2; }
        else if ((*p >> 4) == 14) {
            cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            len = 3;
        } else { cp = 0x10000; len = 4; }
        bool wide = (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
                    (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
                    (cp >= 0xFE30 && cp <= 0xFE6F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
                    (cp >= 0xFFE0 && cp <= 0xFFE6) || cp >= 0x1F300;
        cells += wide ? 2 : 1;
        p += len;
    }
    return cells;
}

static void tab_out(term_tab *t, const char *s) { cui_terminal_write(&t->term, s, -1); }

/* 命令结束补一个空行：连着敲两条命令时，上一条的输出和这一条的回显挤在一起，
 * 很难分清哪一行属于哪一次。规则是"至少隔一行"——
 *   末行已经有内容（输出没带换行就结束了）→ 补两个换行：一个收尾、一个留白；
 *   末行本来就是空的（大多数情况）→ 补一个换行，那一行就成了分隔用的空行。
 * 不判断"已经有几个空行"：命令结束只在每条的末尾调一次，多补也不会累积。 */
static void term_gap(term_tab *t) {
    cui_terminal_buffer *b = &t->term;
    if (!b->line_cap || b->count <= 0) return;
    const cui_terminal_line *last = &b->lines[(b->first + b->count - 1) % b->line_cap];
    if (last->len) tab_out(t, "\n\n");
    else tab_out(t, "\n");
}

/* 取（必要时建）这条标签的执行环境。建的时候顺手挂上"叫醒界面"的回调：
 * 脚本跑在终端线程里，它的输出和状态变化都不会让帧循环自己醒来（见
 * term_vm_set_waker 的说明）。 */
static term_vm *term_tab_vm(term_page *p, term_tab *t) {
    if (!t->vm) {
        t->vm = term_vm_create();
        if (t->vm && p->wake) term_vm_set_waker(t->vm, p->wake, p->wake_user);
    }
    return t->vm;
}

/* 格式化后写进终端。单行最长 2 KB——终端的输出都是"一行一条信息"，真要
 * 打整篇文件用 tab_out（cat 走的是那条路），所以这里截断是安全的。 */
static void tab_printf(term_tab *t, const char *fmt, ...) {
    char line[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    tab_out(t, line);
}

/* 错误统一成一行红字，并且以 "xx: " 开头——终端里的错误都长这样。 */
static void tab_error(term_tab *t, const char *fmt, ...) {
    char msg[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    tab_printf(t, "\x1b[31m%s\x1b[0m\n", msg);
}

/* 把一行拆成参数：空格分隔，双引号里的空格不算分隔。返回参数个数。
 * 不处理转义——终端里的路径用引号包起来就够了，Windows 路径里也没有需要
 * 转义的字符。
 *
 * 参数容器是**二维数组**，下游也一律按 `char argv[][TERM_PATH_CAP]` 收，
 * 不要图省事强转成 `char **`：`char[8][1024]` 的行距是 1024 字节，而
 * `char **` 的步长是 8 字节，`argv[1]` 会变成"把数组第 8 个字节的内容当指针
 * 解引用"——不崩，但读到的是野内存，症状是"命令的第二个参数偶尔变成乱码"，
 * 极难定位。 */
static int term_split(const char *line, char argv[][TERM_PATH_CAP], int max) {
    int n = 0;
    const char *p = line;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        bool quoted = false;
        size_t o = 0;
        if (*p == '"') { quoted = true; p++; }
        while (*p && (quoted ? *p != '"' : (*p != ' ' && *p != '\t'))) {
            if (o + 1 < TERM_PATH_CAP) argv[n][o++] = *p;
            p++;
        }
        argv[n][o] = 0;
        if (quoted && *p == '"') p++;
        if (o) n++;
    }
    return n;
}

/* 行里第一个命令之后的原始文本（保留空格与引号）：echo / lua 用它，
 * 因为它们要的是"原样的一段"，不是拆好的参数。 */
static const char *term_rest(const char *line) {
    const char *p = line;
    while (*p && *p != ' ' && *p != '\t') p++;
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static bool term_ends_with_lua(const char *s) {
    size_t n = strlen(s);
    return n > 4 && _stricmp(s + n - 4, ".lua") == 0;
}

static bool term_ends_with_py(const char *s) {
    size_t n = strlen(s);
    return n > 3 && _stricmp(s + n - 3, ".py") == 0;
}

/* ============================================================================
 *  三、跑脚本 / 跑代码
 * ==========================================================================*/

/* 记下"正在跑的命令"，供输入行显示灰字。锁输入只在 lua 作业运行期间，
 * 所以只有走 term_run_* 的路径要调它。 */
static void term_note_running(term_tab *t, const char *line) {
    snprintf(t->running, sizeof t->running, "%s", line);
}

/* argv 是这次运行的 sys.argv：argv[0] 是脚本名（用户输入的那一段），
 * 后面是参数。顺序与 Python 的 sys.argv 一致，Lua 表下标从 1 起。
 * 作业是异步的：排上队就返回，什么时候结束由 term_vm_alive 回答。 */
static void term_run_file(term_page *p, term_tab *t, const char *name, int argc,
                          char argv[][TERM_PATH_CAP]) {
    char abs[TERM_PATH_CAP], err[256];
    if (!term_fs_resolve(t->cwd, name, abs, sizeof abs)) {
        tab_error(t, "路径太长：%s", name);
        return;
    }
    if (!term_fs_exists(abs)) {
        tab_error(t, "找不到 %s（当前目录 %s）", name, t->cwd);
        return;
    }
    if (term_fs_is_dir(abs)) {
        tab_error(t, "%s 是目录", name);
        return;
    }
    size_t len = 0;
    char *src = term_fs_read(abs, TERM_SRC_CAP, &len, err, sizeof err);
    if (!src) { tab_error(t, "%s", err); return; }

    if (!term_tab_vm(p, t)) { free(src); tab_error(t, "创建执行环境失败（内存不足）"); return; }

    /* 二维数组转指针数组：submit 收的是 const char *const *，并会自己深拷贝，
     * 所以这个临时数组的生命周期到这里结束也没关系。 */
    const char *av[8];
    int n = argc < 8 ? argc : 8;
    for (int i = 0; i < n; i++) av[i] = argv[i];

    /* chunkname 用文件名：报错就是 "modbus.lua:12: ..."，和串口页一致 */
    bool ok = term_vm_submit(t->vm, term_fs_leaf(abs), src, n, av);
    free(src);
    if (!ok) tab_error(t, "执行队列已满（最多 4 条），等前面的跑完或按 Ctrl+C");
}

static void term_run_code(term_page *p, term_tab *t, const char *code) {
    if (!term_tab_vm(p, t)) { tab_error(t, "创建执行环境失败（内存不足）"); return; }
    /* 内联代码没有"脚本名"，sys.argv 是空表（跟 Python -c 不带参数一样）。 */
    if (!term_vm_submit(t->vm, "=lua", code, 0, NULL))
        tab_error(t, "执行队列已满（最多 4 条），等前面的跑完或按 Ctrl+C");
}

/* 取当前虚拟环境的 python.exe；环境未就绪或未配置时打印原因并返回 false。 */
static bool term_python_exe(term_tab *t, char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    if (!python_env_venv_usable()) {
        char sel[PY_ENV_PATH_CAP];
        python_env_selected_dll(sel, sizeof sel);
        if (!sel[0]) {
            tab_error(t, "未配置 Python：请到 设置 → Python 运行环境… 选择 Python DLL");
        } else {
            py_env_snapshot s;
            python_env_snapshot(&s);
            tab_error(t, "Python 环境尚未就绪：%s",
                      s.state == PY_ENV_WORKING ? "虚拟环境正在创建中，请稍候再试"
                                               : (s.message[0] ? s.message : "请稍候再试"));
        }
        return false;
    }
    python_env_venv_python(out, cap);
    if (!out || !out[0]) {
        tab_error(t, "找不到虚拟环境解释器，请检查 设置 → Python 运行环境…");
        return false;
    }
    return true;
}

/* 提交一条 Python 子进程作业。args 为传给 python.exe 的实参（不含 -X/-u，
 * 由 term_vm 自动补）；cwd 沿用终端的虚拟工作目录。 */
static bool term_submit_python(term_page *p, term_tab *t, const char *line,
                               const char *venv_py, const char *const *args, int nargs) {
    if (!term_tab_vm(p, t)) {
        tab_error(t, "创建执行环境失败（内存不足）");
        return false;
    }
    term_note_running(t, line);
    if (!term_vm_submit_python(t->vm, venv_py, t->cwd, nargs, args)) {
        tab_error(t, "执行队列已满（最多 4 条），等前面的跑完或按 Ctrl+C");
        return false;
    }
    return true;
}

/* `python <脚本.py> [参数...]` 与直接输入 `.py` 文件共用。argv[0] 是脚本名。 */
static void term_run_python_script(term_page *p, term_tab *t, const char *line,
                                   char argv[][TERM_PATH_CAP], int argc) {
    char venv_py[PY_ENV_PATH_CAP];
    if (!term_python_exe(t, venv_py, sizeof venv_py)) return;
    const char *name = argv[0];
    char abs[TERM_PATH_CAP];
    if (!term_fs_resolve(t->cwd, name, abs, sizeof abs)) {
        tab_error(t, "路径太长：%s", name);
        return;
    }
    if (!term_fs_exists(abs)) {
        tab_error(t, "找不到 %s（当前目录 %s）", name, t->cwd);
        return;
    }
    if (term_fs_is_dir(abs)) {
        tab_error(t, "%s 是目录", name);
        return;
    }
    if (argc > TERM_PY_MAX_ARGS) {
        tab_error(t, "参数过多（最多 %d 个）", TERM_PY_MAX_ARGS - 1);
        return;
    }
    const char *args[TERM_PY_MAX_ARGS];
    int n = 0;
    args[n++] = abs;
    for (int i = 1; i < argc && n < TERM_PY_MAX_ARGS; i++) args[n++] = argv[i];
    term_submit_python(p, t, line, venv_py, args, n);
}

/* ============================================================================
 *  四、命令
 * ==========================================================================*/

static void cmd_ls(term_tab *t, int argc, char argv[][TERM_PATH_CAP]) {
    char abs[TERM_PATH_CAP], err[256];
    const char *target = argc > 1 ? argv[1] : ".";
    if (!term_fs_resolve(t->cwd, target, abs, sizeof abs)) {
        tab_error(t, "路径太长");
        return;
    }
    if (!term_fs_exists(abs)) { tab_error(t, "找不到 %s", target); return; }
    if (!term_fs_is_dir(abs)) {                      /* ls 一个文件：直接报它 */
        tab_printf(t, "%s\n", term_fs_leaf(abs));
        return;
    }

    static term_fs_entry ents[512];
    bool trunc = false;
    int n = term_fs_list(abs, ents, (int)(sizeof ents / sizeof ents[0]), &trunc, err, sizeof err);
    if (n < 0) { tab_error(t, "%s", err); return; }
    if (n == 0) { tab_out(t, "\x1b[2m（空目录）\x1b[0m\n"); return; }

    /* 名字宽度对齐到 24 列，超过就换行放大小——终端里最常见的两种观感
     * 都要照顾到，不做表格线。 */
    int width = 0;
    for (int i = 0; i < n; i++) {
        int len = (int)strlen(ents[i].name) + (ents[i].dir ? 1 : 0);
        if (len > width) width = len;
    }
    if (width > 24) width = 24;
    for (int i = 0; i < n; i++) {
        char size[24] = "";
        if (!ents[i].dir) term_fmt_size(ents[i].size, size, sizeof size);
        if (ents[i].dir)
            tab_printf(t, "  \x1b[1;34m%s\\\x1b[0m\n", ents[i].name);
        else
            tab_printf(t, "  %-*s  \x1b[2m%s\x1b[0m\n", width + 1, ents[i].name, size);
    }
    if (trunc) tab_out(t, "\x1b[33m（条目太多，只列了前 512 个）\x1b[0m\n");
}

static void cmd_cd(term_tab *t, int argc, char argv[][TERM_PATH_CAP]) {
    char abs[TERM_PATH_CAP];
    if (argc < 2) {                                   /* cd：回脚本目录 */
        term_home(abs, sizeof abs);
        if (!term_fs_is_dir(abs)) { tab_error(t, "脚本目录不存在：%s", abs); return; }
        snprintf(t->cwd, sizeof t->cwd, "%s", abs);
        return;
    }
    if (!term_fs_resolve(t->cwd, argv[1], abs, sizeof abs)) {
        tab_error(t, "路径太长");
        return;
    }
    if (!term_fs_exists(abs)) { tab_error(t, "找不到目录 %s", argv[1]); return; }
    if (!term_fs_is_dir(abs)) { tab_error(t, "%s 不是目录", argv[1]); return; }
    snprintf(t->cwd, sizeof t->cwd, "%s", abs);
}

static void cmd_cat(term_tab *t, int argc, char argv[][TERM_PATH_CAP]) {
    char abs[TERM_PATH_CAP], err[256];
    if (argc < 2) { tab_error(t, "用法：cat <文件>"); return; }
    if (!term_fs_resolve(t->cwd, argv[1], abs, sizeof abs)) { tab_error(t, "路径太长"); return; }
    size_t len = 0;
    char *data = term_fs_read(abs, TERM_SRC_CAP, &len, err, sizeof err);
    if (!data) { tab_error(t, "%s", err); return; }
    tab_out(t, data);
    /* 文件末尾没换行时补一个，否则下一行提示符会粘在内容后面 */
    if (len && data[len - 1] != '\n') tab_out(t, "\n");
    free(data);
}

static void cmd_mkdir(term_tab *t, int argc, char argv[][TERM_PATH_CAP]) {
    char abs[TERM_PATH_CAP], err[256];
    if (argc < 2) { tab_error(t, "用法：mkdir <目录>"); return; }
    if (!term_fs_resolve(t->cwd, argv[1], abs, sizeof abs)) { tab_error(t, "路径太长"); return; }
    if (!term_fs_mkdir(abs, err, sizeof err)) tab_error(t, "%s", err);
}

static void cmd_rm(term_tab *t, int argc, char argv[][TERM_PATH_CAP]) {
    bool recursive = false;
    int first = 1;
    for (; first < argc; first++) {
        if (argv[first][0] != '-') break;
        if (!strcmp(argv[first], "-r") || !strcmp(argv[first], "-rf") ||
            !strcmp(argv[first], "-R")) recursive = true;
        else { tab_error(t, "不认识的选项 %s（只支持 -r）", argv[first]); return; }
    }
    if (first >= argc) { tab_error(t, "用法：rm [-r] <路径>…"); return; }
    for (int i = first; i < argc; i++) {
        char abs[TERM_PATH_CAP], err[256];
        if (!term_fs_resolve(t->cwd, argv[i], abs, sizeof abs)) { tab_error(t, "路径太长"); continue; }
        if (!term_fs_remove(abs, recursive, err, sizeof err)) tab_error(t, "%s", err);
    }
}

static void cmd_mv(term_tab *t, int argc, char argv[][TERM_PATH_CAP]) {
    char from[TERM_PATH_CAP], to[TERM_PATH_CAP], err[256];
    if (argc < 3) { tab_error(t, "用法：mv <源> <目标>"); return; }
    if (!term_fs_resolve(t->cwd, argv[1], from, sizeof from) ||
        !term_fs_resolve(t->cwd, argv[2], to, sizeof to)) { tab_error(t, "路径太长"); return; }
    /* 目标是已存在的目录：把源放进去，和 cmd / bash 一致 */
    if (term_fs_is_dir(to)) {
        char joined[TERM_PATH_CAP];
        snprintf(joined, sizeof joined, "%s\\%s", to, term_fs_leaf(from));
        snprintf(to, sizeof to, "%s", joined);
    }
    if (!term_fs_rename(from, to, err, sizeof err)) tab_error(t, "%s", err);
}

static void cmd_cp(term_tab *t, int argc, char argv[][TERM_PATH_CAP]) {
    char from[TERM_PATH_CAP], to[TERM_PATH_CAP], err[256];
    if (argc < 3) { tab_error(t, "用法：cp <源> <目标>"); return; }
    if (!term_fs_resolve(t->cwd, argv[1], from, sizeof from) ||
        !term_fs_resolve(t->cwd, argv[2], to, sizeof to)) { tab_error(t, "路径太长"); return; }
    if (term_fs_is_dir(to)) {
        char joined[TERM_PATH_CAP];
        snprintf(joined, sizeof joined, "%s\\%s", to, term_fs_leaf(from));
        snprintf(to, sizeof to, "%s", joined);
    }
    if (!term_fs_copy(from, to, err, sizeof err)) tab_error(t, "%s", err);
}

/* help 的一行：命令名、参数、说明三列按**显示格数**对齐。
 * 名字全是 ASCII，参数里有中文（"<路径>"），所以两列都要按格算。 */
static void help_row(term_tab *t, const char *name, const char *args, const char *help) {
    char line[512];
    size_t o = (size_t)snprintf(line, sizeof line, "  \x1b[36m%s\x1b[0m", name);
    for (int pad = 8 - (int)strlen(name); pad > 0 && o < sizeof line - 2; pad--) line[o++] = ' ';
    o += (size_t)snprintf(line + o, sizeof line - o, "\x1b[2m%s\x1b[0m", args);
    int pad = 18 - term_cells(args);
    if (pad < 2) pad = 2;
    for (; pad > 0 && o < sizeof line - 2; pad--) line[o++] = ' ';
    snprintf(line + o, sizeof line - o, "%s\n", help);
    tab_out(t, line);
}

static void cmd_help(term_tab *t) {
    tab_out(t, "\x1b[1m命令\x1b[0m\n");
    for (int i = 0; i < TERM_CMD_COUNT; i++)
        help_row(t, k_cmds[i].name, k_cmds[i].args, k_cmds[i].help);
    tab_out(t,
            "\n\x1b[1m脚本\x1b[0m\n"
            "  直接输入文件名执行，例如 \x1b[36mexamples\\sys-bus.lua\x1b[0m；"
            "\x1b[36mlua <代码>\x1b[0m 直接跑一段代码。\n"
            "  \x1b[36mpython <脚本.py> [参数...]\x1b[0m 在虚拟环境中运行 Python 脚本；\n"
            "  也支持 \x1b[36mpython -m <模块> [参数...]\x1b[0m（如 python -m pip install requests）、\n"
            "  \x1b[36mpython -c \"代码\"\x1b[0m、\x1b[36mpython -V\x1b[0m，以及 -B/-O/-X/-W/-I 等原版选项；\n"
            "  不支持交互式 -i 与从 stdin 读代码（终端子进程没有交互 stdin）。\n"
            "  参数走 \x1b[36msys.argv\x1b[0m：\x1b[36mfoo.lua a b\x1b[0m 里 "
            "[1] 是脚本名、[2] 起是参数（下标从 1 起，顺序同 Python）。\n"
            "  脚本用 \x1b[36msys.exit(code)\x1b[0m 结束：数字当退出码，字符串当错误报。\n"
            "  脚本在自己的线程里跑，界面不会卡；跑着的时候输入行是锁的，"
            "\x1b[1mCtrl+C\x1b[0m 中断，选中文本时 Ctrl+C 是复制。\n"
            "\n\x1b[1m提示\x1b[0m\n"
            "  Tab 补全文件名与命令；↑ ↓ 翻历史；Ctrl+L 清屏。\n"
            "  cd 只改这条终端的工作目录，不影响程序本身。\n");
}

/* 执行一条命令行。返回 true 表示这条命令结束后要补一个空行（下一条命令的回显
 * 就不会贴着它的输出）。只有 `clear` 例外：屏幕上就剩那一行空白，补了反而奇怪。
 * 脚本类命令也是 true——只是它要等脚本真跑完才补（见 term_page_tick）。 */
static bool term_exec(term_page *p, term_tab *t, const char *line) {
    char argv[8][TERM_PATH_CAP];
    int argc = term_split(line, argv, 8);
    if (argc == 0) return false;
    const char *cmd = argv[0];

    if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) cmd_help(t);
    else if (!strcmp(cmd, "clear") || !strcmp(cmd, "cls")) {
        cui_terminal_clear(&t->term);
        return false;                       /* 清屏后不再补空行：屏幕上就那一行空白 */
    }
    else if (!strcmp(cmd, "pwd")) { tab_out(t, t->cwd); tab_out(t, "\n"); }
    else if (!strcmp(cmd, "ls") || !strcmp(cmd, "dir")) cmd_ls(t, argc, argv);
    else if (!strcmp(cmd, "cd")) cmd_cd(t, argc, argv);
    else if (!strcmp(cmd, "cat") || !strcmp(cmd, "type")) cmd_cat(t, argc, argv);
    else if (!strcmp(cmd, "mkdir") || !strcmp(cmd, "md")) cmd_mkdir(t, argc, argv);
    else if (!strcmp(cmd, "rm") || !strcmp(cmd, "del")) cmd_rm(t, argc, argv);
    else if (!strcmp(cmd, "mv") || !strcmp(cmd, "move") || !strcmp(cmd, "ren")) cmd_mv(t, argc, argv);
    else if (!strcmp(cmd, "cp") || !strcmp(cmd, "copy")) cmd_cp(t, argc, argv);
    else if (!strcmp(cmd, "echo")) { tab_out(t, term_rest(line)); tab_out(t, "\n"); }
    else if (!strcmp(cmd, "run")) {
        if (argc < 2) tab_error(t, "用法：run <文件.lua> [参数...]");
        else {
            term_note_running(t, line);
            /* argv[1] 是脚本名，argv[2..] 是参数：整段当作 sys.argv。 */
            term_run_file(p, t, argv[1], argc - 1, argv + 1);
        }
    } else if (!strcmp(cmd, "lua")) {
        const char *rest = term_rest(line);
        if (!rest[0]) {
            tab_out(t, "Lua 5.4（终端环境：sys / json / regex / bytes / http，无串口）\n");
        } else {
            /* 第一个词可能是文件，其余是传给它的参数；不是文件就整段当代码。
             * 判断依据是"这个路径存在"，因为 `lua print(1)` 里的 print(1)
             * 不会是个文件。代码模式不拆参数——引号、逗号都得原样留着。 */
            char av[8][TERM_PATH_CAP];
            int an = term_split(rest, av, 8);
            char abs[TERM_PATH_CAP];
            bool is_file = an > 0 && term_fs_resolve(t->cwd, av[0], abs, sizeof abs) &&
                           term_fs_exists(abs) && !term_fs_is_dir(abs);
            if (is_file) { term_note_running(t, line); term_run_file(p, t, av[0], an, av); }
            else term_run_code(p, t, rest);
        }
    } else if (!strcmp(cmd, "python")) {
        int py_argc = term_split(line, s_py_argv, TERM_PY_MAX_ARGS);
        if (py_argc < 2) {
            char exe[PY_ENV_PATH_CAP];
            if (python_env_venv_ready()) {
                python_env_venv_python(exe, sizeof exe);
                tab_printf(t, "Python 虚拟环境：%s\n", exe);
            } else {
                tab_out(t, "未配置 Python 或虚拟环境尚未就绪（设置 → Python 运行环境…）\n");
            }
            tab_out(t, "用法：python <脚本.py> [参数...]\n"
                       "      python -m <模块> [参数...]　例如 python -m pip install requests\n"
                       "      python -c \"<代码>\"　/　python -V　/　其余 python.exe 选项原样透传\n");
        } else {
            char venv_py[PY_ENV_PATH_CAP];
            if (term_python_exe(t, venv_py, sizeof venv_py)) {
                if (s_py_argv[1][0] == '-') {
                    if (!strcmp(s_py_argv[1], "-m") && py_argc < 3) {
                        tab_error(t, "用法：python -m <模块> [参数...]");
                    } else if (!strcmp(s_py_argv[1], "-c") && py_argc < 3) {
                        tab_error(t, "用法：python -c \"<代码>\"");
                    } else if (!strcmp(s_py_argv[1], "-")) {
                        tab_error(t, "不支持从标准输入读取代码（终端子进程没有交互 stdin），"
                                     "请用 python -c 或脚本文件");
                    } else if (s_py_argv[1][1] == 'i' && s_py_argv[1][2] == 0) {
                        tab_error(t, "不支持交互式模式 -i（终端子进程没有交互 stdin）");
                    } else {
                        /* 其余选项（-m/-c/-V/-X/-W/-B/-O/-I/-s/-E/-P/-q/-h 等）原样
                         * 传给 python.exe，由解释器自己解析；-m 的模块查找路径由
                         * term_vm 注入的 PYTHONPATH（脚本根目录）保证。 */
                        const char *args[TERM_PY_MAX_ARGS];
                        int n = 0;
                        for (int i = 1; i < py_argc && n < TERM_PY_MAX_ARGS; i++)
                            args[n++] = s_py_argv[i];
                        term_submit_python(p, t, line, venv_py, args, n);
                    }
                } else {
                    term_run_python_script(p, t, line, s_py_argv + 1, py_argc - 1);
                }
            }
        }
    } else if (term_ends_with_py(cmd)) {
        /* 裸 .py 文件直接运行，与裸 .lua 文件一致。 */
        int py_argc = term_split(line, s_py_argv, TERM_PY_MAX_ARGS);
        term_run_python_script(p, t, line, s_py_argv, py_argc);
    } else if (term_ends_with_lua(cmd)) {
        term_note_running(t, line);
        /* 裸文件名直接执行，后面的词同样进 sys.argv。 */
        term_run_file(p, t, cmd, argc, argv);
    } else {
        tab_error(t, "%s: 没有这个命令（help 看全部）", cmd);
    }
    return true;
}

/* ============================================================================
 *  五、Tab 补全
 * ==========================================================================*/

/* 把候选列出来。补全没进展时调用——"按了 Tab 但什么也没发生"是最让人困惑的
 * 反馈，哪怕只列一行名字也比静默好。 */
static void term_show_matches(term_tab *t, const char *prefix, bool commands) {
    if (commands) {
        int hits = 0;
        for (int i = 0; i < TERM_CMD_COUNT; i++) {
            if (*prefix && _strnicmp(k_cmds[i].name, prefix, strlen(prefix)) != 0) continue;
            tab_printf(t, "\x1b[36m%s\x1b[0m  ", k_cmds[i].name);
            hits++;
        }
        if (hits) tab_out(t, "\n");
        return;
    }

    /* 路径：把目录部分原样带出来（用户敲的是 `src/te`，候选也得是 `src/...`） */
    char dirpart[TERM_PATH_CAP] = "";
    const char *slash = NULL;
    for (const char *p = prefix; *p; p++)
        if (*p == '\\' || *p == '/') slash = p;
    const char *name = prefix;
    if (slash) {
        size_t n = (size_t)(slash - prefix) + 1;
        memcpy(dirpart, prefix, n);
        dirpart[n] = 0;
        name = slash + 1;
    }
    char abs[TERM_PATH_CAP], err[128];
    if (!term_fs_resolve(t->cwd, dirpart[0] ? dirpart : ".", abs, sizeof abs)) return;
    static term_fs_entry ents[512];
    int n = term_fs_list(abs, ents, (int)(sizeof ents / sizeof ents[0]), NULL, err, sizeof err);
    if (n <= 0) return;
    size_t plen = strlen(name);
    int hits = 0;
    for (int i = 0; i < n; i++) {
        if (plen && _strnicmp(ents[i].name, name, plen) != 0) continue;
        tab_printf(t, "%s%s%s  ", dirpart, ents[i].name, ents[i].dir ? "\\" : "");
        if (++hits % 4 == 0) tab_out(t, "\n");
    }
    if (hits && hits % 4) tab_out(t, "\n");
}

typedef struct term_complete_ctx {
    term_tab *t;
} term_complete_ctx;

/* cui_terminal 的 Tab 回调：补全最后一个词，返回整行。 */
static bool term_complete(void *user, cui_terminal_buffer *buf, const char *line,
                          char *out, size_t cap) {
    (void)buf;
    term_complete_ctx *c = (term_complete_ctx *)user;
    term_tab *t = c->t;

    size_t n = strlen(line);
    size_t start = n;
    while (start > 0 && line[start - 1] != ' ' && line[start - 1] != '\t') start--;
    const char *token = line + start;

    bool first = true;
    for (size_t i = 0; i < start; i++)
        if (line[i] != ' ' && line[i] != '\t') { first = false; break; }

    char cand[TERM_PATH_CAP];
    int matches = 0;

    if (first) {
        /* 命令名：只有一个就补全，多个就补公共前缀 */
        char best[64] = "";
        size_t plen = strlen(token);
        for (int i = 0; i < TERM_CMD_COUNT; i++) {
            if (plen && _strnicmp(k_cmds[i].name, token, plen) != 0) continue;
            matches++;
            if (matches == 1) snprintf(best, sizeof best, "%s", k_cmds[i].name);
            else {
                size_t k = 0;
                while (best[k] && k_cmds[i].name[k] &&
                       tolower((unsigned char)best[k]) == tolower((unsigned char)k_cmds[i].name[k])) k++;
                best[k] = 0;
            }
        }
        if (matches) {
            snprintf(cand, sizeof cand, "%s", best);
            if (matches > 1 && !strcmp(cand, token)) { term_show_matches(t, token, true); return false; }
            if (matches == 1) snprintf(cand, sizeof cand, "%s ", best);   /* 命令后面跟空格，好接着敲参数 */
        } else {
            /* 不是命令名就当文件名补——`exam<Tab>` 应该补成 examples\，
             * 而不是因为"没有这个命令"就什么也不做（bash 也是这个行为）。 */
            first = false;
        }
    }
    if (!first) {
        if (!term_fs_complete(t->cwd, token, cand, sizeof cand, &matches)) return false;
        if (matches > 1 && !strcmp(cand, token)) { term_show_matches(t, token, false); return false; }
    }

    if (snprintf(out, cap, "%.*s%s", (int)start, line, cand) >= (int)cap) return false;
    return true;
}

/* ============================================================================
 *  六、标签
 * ==========================================================================*/

static void tab_release(term_tab *t) {
    if (t->vm) { term_vm_destroy(t->vm); t->vm = NULL; }
    free(t->text);
    free(t->lines);
    memset(t, 0, sizeof *t);
}

static int tab_add(term_page *p) {
    if (p->count >= TERM_MAX_TABS) return -1;
    term_tab *t = &p->tabs[p->count];
    memset(t, 0, sizeof *t);
    t->text = (char *)malloc(TERM_TEXT_CAP);
    t->lines = (cui_terminal_line *)malloc(sizeof(cui_terminal_line) * TERM_LINE_CAP);
    if (!t->text || !t->lines) { tab_release(t); return -1; }
    cui_terminal_init(&t->term, t->text, TERM_TEXT_CAP, t->lines, TERM_LINE_CAP);

    t->seq = ++p->seq;
    snprintf(t->title, sizeof t->title, "终端 %d##%d", p->seq, p->seq);
    term_home(t->cwd, sizeof t->cwd);

    tab_out(t, "\x1b[1mLua 终端\x1b[0m —— 输入 \x1b[36mhelp\x1b[0m 看命令；"
               "cd 只改这条终端的工作目录。\n");
    tab_printf(t, "\x1b[2m当前目录 %s\x1b[0m\n", t->cwd);

    p->count++;
    return p->count - 1;
}

static void tab_close(term_page *p, int idx) {
    if (idx < 0 || idx >= p->count) return;
    tab_release(&p->tabs[idx]);
    for (int i = idx; i < p->count - 1; i++) p->tabs[i] = p->tabs[i + 1];
    /* 搬完最后一个位置是重复的副本：清零，否则下次 tab_release 会二次释放 */
    memset(&p->tabs[p->count - 1], 0, sizeof p->tabs[0]);
    p->count--;
    if (p->selected >= p->count) p->selected = p->count - 1;
    if (p->selected < 0) p->selected = 0;
}

static void tab_move(term_page *p, int from, int to) {
    if (from < 0 || from >= p->count || to < 0 || to >= p->count || from == to) return;
    term_tab tmp = p->tabs[from];
    if (from < to) memmove(&p->tabs[from], &p->tabs[from + 1], sizeof(term_tab) * (size_t)(to - from));
    else memmove(&p->tabs[to + 1], &p->tabs[to], sizeof(term_tab) * (size_t)(from - to));
    p->tabs[to] = tmp;
    p->selected = to;
}

/* ============================================================================
 *  七、绘制
 * ==========================================================================*/

/* 把虚拟机线程攒下的输出搬进终端缓冲。每帧每标签最多 8 次 × 8 KB：
 * 一条 `for i=1,1e6 do print(i) end` 会刷很久，但不能让它把一帧拖到几百毫秒。 */
static void term_page_tick(term_page *p) {
    char buf[8192];
    for (int i = 0; i < p->count; i++) {
        term_tab *t = &p->tabs[i];
        if (t->vm) {
            for (int budget = 8; budget > 0; budget--) {
                size_t n = term_vm_drain(t->vm, buf, sizeof buf);
                if (!n) break;
                cui_terminal_write(&t->term, buf, (int)n);
            }
        }
        /* 命令收尾的空行。放在这里而不是 term_body 里：命令是在**绘制过程中**
         * 提交的，那一帧的终端节点已经按旧缓冲建好了，此时往缓冲里塞换行，
         * 视图的"总行数/滚动位置"要等下一帧才认。隔一帧补没有任何视觉差别
         * （16 ms），却省掉一类"空行偶尔不跟着滚动"的怪现象。
         *
         * 等两个条件：脚本结束（alive 假）且输出搬干净（!pending）。后者是必须
         * 的——"完成，用时 …"那句是终端线程在作业收尾时打的，比 alive 变 false
         * 只早一点点，空行插在它前面就变成了"输出还没说完就断了"。 */
        if (t->gap_pending &&
            (!t->vm || (!term_vm_alive(t->vm) && !term_vm_pending(t->vm)))) {
            t->gap_pending = false;
            term_gap(t);
        }
    }
}

void term_page_draw_tabs(cui_ctx *ui, term_page *p) {
    cui_doc_tab tabs[TERM_MAX_TABS];
    memset(tabs, 0, sizeof tabs);
    for (int i = 0; i < p->count; i++) {
        tabs[i].title = p->tabs[i].title;
        tabs[i].icon = CUI_CODICON_TERMINAL;
        tabs[i].tooltip = p->tabs[i].cwd;
        /* 有脚本在跑就点个"未保存"的圆点：终端里没有保存，但"这条正在干活"
         * 是需要一眼看出来的状态。用 alive 而不是 busy——后台任务还在定时
         * 打印的标签页也该带点，否则用户会把它当成闲置页关掉。 */
        tabs[i].dirty = p->tabs[i].vm && term_vm_alive(p->tabs[i].vm);
    }
    int sel = p->selected;
    cui_doc_tabs_result r = cui_doc_tabs(ui, "term/tabs", tabs, p->count, &sel,
                                         .shortcuts = true, .new_tab = true);
    p->selected = sel;
    if (p->selected < 0 && p->count > 0) p->selected = 0;

    /* 顺序：先移动（拖动重排），再关闭，最后新建——与 logview 同一套理由：
     * 关掉的是移动后的真实下标；关最后一个时会自动补一页，新建要落在它后面。 */
    if (r.move_from >= 0) tab_move(p, r.move_from, r.move_to);
    if (r.close >= 0) tab_close(p, r.close);
    if (r.new_tab) {
        int idx = tab_add(p);
        if (idx >= 0) p->selected = idx;
    }
    if (p->count == 0) {                       /* 关光了：补一个，页面不能是空的 */
        int idx = tab_add(p);
        p->selected = idx >= 0 ? idx : 0;
    }
}

static void term_body(cui_ctx *ui, term_page *p, term_tab *t) {
    /* 提示符取当前目录的最后一段：全路径太长，把输入行挤没了。根目录下
     * 没有"最后一段"，就用全路径。 */
    char prompt[TERM_PATH_CAP];
    const char *leaf = term_fs_leaf(t->cwd);
    if (leaf && leaf[0] && leaf != t->cwd) snprintf(prompt, sizeof prompt, "%s> ", leaf);
    else snprintf(prompt, sizeof prompt, "%s> ", t->cwd);

    term_complete_ctx ctx = { t };
    char id[32];
    snprintf(id, sizeof id, "term/%d", t->seq);
    /* "命令还没结束"就锁输入：正在跑的 chunk、排队的作业、没跑完的 sys.task
     * 都算。只有订阅不算——那是"留了个耳朵"，不是命令还在跑（见
     * term_vm_alive 的说明）。锁住时输入行显示正在跑的那条命令，用户能看出
     * 卡在哪一步，而不是面对一个空输入框。 */
    bool locked = t->vm && term_vm_alive(t->vm);
    cui_terminal_result tr = cui_terminal(ui, id, &t->term,
                                          .height = -1,          /* 吃满剩余高度 */
                                          .prompt = prompt,
                                          .complete = term_complete,
                                          .complete_user = &ctx,
                                          .input_locked = locked,
                                          .locked_text = t->running);
    if (tr.command && !locked) {
        /* 命令结束补一个空行（下一条命令的回显不会贴着这次的输出）。脚本是
         * 异步的，真正补的时机由 term_page_tick 看 alive 决定；这里只记一笔。 */
        if (term_exec(p, t, tr.command)) t->gap_pending = true;
    }
    if (tr.interrupt) {
        /* 走到这里说明"没有选区"（有选区的话组件自己复制了）。有脚本在跑就
         * 中断它；否则组件已经把输入行清掉，这里什么都不用做。
         *
         * 不额外打"正在中断…"：组件已经回显了一个 `^C`，而中断的结果
         * （`^C 已中断` / `^C 已停止后台任务`）由 term_vm 在终端线程里打，
         * 三句话叠在一起只会显得吵。 */
        if (t->vm) term_vm_interrupt(t->vm);
    }
}

static void term_status(cui_ctx *ui, term_page *p, term_tab *t) {
    cui_status_bar(ui, "term/status") {
        cui_status_bar_text(ui, t ? t->cwd : "—", .icon = CUI_CODICON_FOLDER,
                            .tooltip = "当前终端的工作目录（不影响程序本身）");
        cui_status_bar_spacer(ui);
        if (t && t->vm && term_vm_busy(t->vm))
            cui_status_bar_text(ui, "运行中 · Ctrl+C 中断", .icon = CUI_CODICON_PLAY,
                                .tone = CUI_TONE_WARNING);
        else if (t && t->vm && term_vm_alive(t->vm))
            /* 顶层代码跑完了，但脚本用 sys.task 留在后台——这时报"就绪"会让
             * 人以为脚本已经停了，输入行也还锁着。 */
            cui_status_bar_text(ui, "后台运行 · Ctrl+C 停止", .icon = CUI_CODICON_PLAY,
                                .tooltip = "顶层代码已返回，但还有任务在跑",
                                .tone = CUI_TONE_WARNING);
        else if (t && t->vm && term_vm_watching(t->vm))
            /* 脚本已经结束，只留下 sys.subscribe 的回调：输入行是解锁的，
             * 但"订阅还活着"要让人知道（串口来数据就会跑回调）。 */
            cui_status_bar_text(ui, "监听中 · Ctrl+C 停止订阅", .icon = CUI_CODICON_PLAY,
                                .tooltip = "脚本已结束，仍有订阅在响应主题",
                                .tone = CUI_TONE_WARNING);
        else
            cui_status_bar_text(ui, p->count > 1 ? "就绪 · 每页独立环境" : "就绪",
                                .icon = CUI_CODICON_INFO);
    }
}

void term_page_draw(cui_ctx *ui, term_page *p) {
    if (!p) return;
    term_page_tick(p);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* 标签条已并入主标题栏（term_page_draw_tabs 由 main 在标题栏内调用） */
        term_tab *t = (p->selected >= 0 && p->selected < p->count) ? &p->tabs[p->selected] : NULL;
        if (t) term_body(ui, p, t);
        else cui_spacer(ui);
        term_status(ui, p, t);
    }
}

/* ============================================================================
 *  八、生命周期
 * ==========================================================================*/

term_page *term_page_create(void) {
    term_page *p = (term_page *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->selected = 0;
    if (tab_add(p) < 0) { free(p); return NULL; }
    return p;
}

void term_page_set_waker(term_page *p, void (*wake)(void *user), void *user) {
    if (!p) return;
    p->wake = wake;
    p->wake_user = user;
    /* 已经建好的执行环境（之前跑过脚本的标签）也要换上，否则那个标签还是
     * "哑"的：设 waker 之后再跑脚本才有实时刷新。 */
    for (int i = 0; i < p->count; i++)
        if (p->tabs[i].vm) term_vm_set_waker(p->tabs[i].vm, wake, user);
}

void term_page_destroy(term_page *p) {
    if (!p) return;
    for (int i = 0; i < p->count; i++) tab_release(&p->tabs[i]);
    free(p);
}
