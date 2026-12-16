/* ============================================================================
 *  uv_lua.c —— Lua 脚本页
 * ----------------------------------------------------------------------------
 *  功能面板第四个页签：脚本文件选择器、代码编辑与保存；以及脚本宿主的五个
 *  能力（serial/tx 写口、RTS / DTR 读写、print 进日志视图）。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

/* ------------------------------------------------------------------------ */
/* 脚本宿主的五个能力（lua_ext_host）                                         */
/* ------------------------------------------------------------------------ */
/* 脚本里的 serial/tx、serial/rts/*、print 最终都落到这里。全在界面线程执行：
 * 收包线程只往环形缓冲写，本文件下面的 drain 再把字节投给虚拟机。 */

int uv_lua_host_write(void *user, const char *data, size_t len) {
    uv_port *a = (uv_port *)user;
    DWORD n = (DWORD)len;
    if (!a->serial) return -1;
    if (!win_serial_write(a->serial, (LPVOID)data, &n)) return -1;
    a->tx_total += n;          /* 状态栏的 Tx 读数：脚本发的也算 */
    return (int)n;
}

int uv_lua_host_rts_get(void *user) {
    uv_port *a = (uv_port *)user;
    if (!a->serial) return -1;
    return win_serial_read_rts(a->serial) ? 1 : 0;
}

int uv_lua_host_rts_set(void *user, int on) {
    uv_port *a = (uv_port *)user;
    if (!a->serial) return -1;
    return win_serial_write_rts(a->serial, on ? TRUE : FALSE) ? 0 : -1;
}

int uv_lua_host_dtr_get(void *user) {
    uv_port *a = (uv_port *)user;
    if (!a->serial) return -1;
    return win_serial_read_dtr(a->serial) ? 1 : 0;
}

int uv_lua_host_dtr_set(void *user, int on) {
    uv_port *a = (uv_port *)user;
    if (!a->serial) return -1;
    return win_serial_write_dtr(a->serial, on ? TRUE : FALSE) ? 0 : -1;
}

/* 当前这一路的串口句柄。**每次现取，不缓存**：临时关闭再打开、拔线重连都会
 * 换一个新对象，脚本侧要是存着旧指针就是野指针。没开时返回 NULL，脚本里的
 * serial.* 会统一报"串口未打开"。 */
void *uv_lua_host_port(void *user) {
    uv_port *a = (uv_port *)user;
    return a->serial;
}

/* 脚本用 serial.baud(9600) 这类调用改线路参数：win_serial 已经把新值写进 DCB，
 * 这里把界面上的那份状态一起对齐。不同步的话，状态栏与参数面板会一直显示旧值，
 * 更糟的是用户下一次从下拉里改参数时，会拿旧值把脚本刚改的覆盖回去。 */
void uv_lua_host_cfg_sync(void *user) {
    uv_port *a = (uv_port *)user;
    if (!a->serial) return;

    int rate = (int)a->serial->baud_rate;
    if (rate > 0) {
        a->baud.rate = rate;
        snprintf(a->baud.text, sizeof a->baud.text, "%d", rate);
        a->applied_baud = a->baud;
        /* 自定义速率也进候选表：与用户在界面上改参数时一样，下次展开下拉
         * 就能直接选回这一档，而不是停在"自定义"里还要再输一遍。 */
        if (!uv_baud_is_builtin(rate)) cim_config_baud_add(rate);
        uv_baud_intern(rate);
    }
    /* 数据位 5..8 正好是 k_data_bits 的下标 + 5；停止位与校验按枚举顺序对齐
     * k_stop_bits / k_parities（见 uv_params.c，两边顺序必须一致）。 */
    int db = (int)a->serial->byte_size;
    if (db >= 5 && db <= 8) {
        a->data_bits_index = db - 5;
        a->applied_data_bits = a->data_bits_index;
    }
    switch (a->serial->stop_bits) {
        case WIN_SERIAL_ONE_STOP_BIT:             a->stop_bits_index = 0; break;
        case WIN_SERIAL_ONE_POINT_FIVE_STOP_BITS: a->stop_bits_index = 1; break;
        case WIN_SERIAL_TWO_STOP_BITS:            a->stop_bits_index = 2; break;
        default: break;
    }
    a->applied_stop_bits = a->stop_bits_index;
    switch (a->serial->parity) {
        case WIN_SERIAL_NO_PARITY:    a->parity_index = 0; break;
        case WIN_SERIAL_ODD_PARITY:   a->parity_index = 1; break;
        case WIN_SERIAL_EVEN_PARITY:  a->parity_index = 2; break;
        case WIN_SERIAL_MARK_PARITY:  a->parity_index = 3; break;
        case WIN_SERIAL_SPACE_PARITY: a->parity_index = 4; break;
        default: break;
    }
    a->applied_parity = a->parity_index;

    /* 脚本也可能刚动过 RTS/DTR（serial.rts(true)）：界面上的勾选框读的是
     * 这两个缓存，不同步就会"电平变了、勾还在原处"。 */
    a->rts = win_serial_read_rts(a->serial) ? true : false;
    a->dtr = win_serial_read_dtr(a->serial) ? true : false;

    /* 留一条事件：脚本改参数和用户自己改参数一样，都该在流水里可查，
     * 否则复盘时"参数什么时候变成 9600 的"找不到出处。 */
    char line[64];
    uv_format_line(&a->baud, a->data_bits_index, a->stop_bits_index, a->parity_index,
                   line, sizeof line);
    uv_evt(a, UV_LVL_INFO, UV_CAT_CFG, "脚本把线路参数改为 %s", line);
}

/* 脚本的 HTTP 请求有结果了（**后台线程**调用）：把帧循环敲一下。
 *
 * 走的是收包线程那条现成的通路（uv_page::wake → cui_app_wake → PostMessage）：
 * PostMessage 是少数几个允许跨线程调的 API，醒来之后帧首的 uartview_page_tick
 * 会调 lua_ext_pump，结果才搬得进协程。不敲这一下的话，界面闲着时帧循环睡在
 * 消息循环里，脚本的 http.get 要等到用户动一下鼠标才返回。
 *
 * 这里只碰 a->owner 与 page->wake 两个指针，不碰 Lua、不碰日志视图——后台线程
 * 能安全做的就这么多。 */
void uv_lua_host_wake(void *user) {
    uv_port *a = (uv_port *)user;
    uv_page *p = a ? a->owner : NULL;
    if (p && p->wake) p->wake(p->wake_user);
}

/* 脚本的 print / 运行时错误：按"接收数据"排版（ASCII 视图原样，开了"显示时间"
 * 就在行首补时间戳），所以脚本输出和串口数据看起来是一路的。 */
void uv_lua_host_print(void *user, const char *text, size_t len) {
    uv_port *a = (uv_port *)user;
    if (!len) return;
    if (!a->view) return;      /* 视图没建起来（内存不足）时静默丢弃，脚本不受影响 */
    uv_rx_format(a, (const unsigned char *)text, len);
    uv_flush_log(a);
}

/* 脚本生命周期的几条消息（启动 / 停止 / 随程序退出）也走接收日志，和 print 同一
 * 条排版路径：时间戳、ASCII 视图、自动换行都一致。这样"脚本什么时候没的"在日志
 * 里有一行可查，而不是只闪一下顶栏提示。 */
void uv_lua_log(uv_port *a, const char *fmt, ...) {
    char buf[384];
    va_list ap;
    int n;

    if (!a || !a->view) return;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t len = (size_t)n;
    if (len > sizeof buf - 2) len = sizeof buf - 2;
    buf[len++] = '\n';         /* 一条一行：接收视图按 '\n' 断行、按行补时间戳 */
    uv_rx_format(a, (const unsigned char *)buf, len);
    uv_flush_log(a);
}

/* ------------------------------------------------------------------------ */
/* Lua 脚本页                                                                */
/* ------------------------------------------------------------------------
 *      ┌ 📄 protocols\modbus.lua ⌄ ┐ ⟳ 📂 第 3 行, 第 5 列 · 12 行 … [保存] [▶]
 *      ├─────────────────────────────────────────────────────────────────┤
 *      │  1  local t = {}                                                │
 *      │  2  function t.f()                                              │  ← cui_code_editor
 *      │  3    return 1                                                  │     .lang = "lua"
 *      └─────────────────────────────────────────────────────────────────┘
 *
 *  顶栏中间那一格是这一页唯一的提示区：光标行列/行数/字节/存没存（每帧由编辑器
 *  回报，存进 info 供下一帧顶栏用），以及刚做完某个动作的那句 note。编辑框下面
 *  不再挂一行灰字——那条会挤掉正文一行、还要和滚动条抢视线。
 *
 *  文件来自 %LOCALAPPDATA%\CIMTools\script\**\*.lua（和 config.json 同一个目录，
 *  安装到 Program Files 时也可写）。扫描只在首帧与点刷新时做一次：脚本是用户
 *  拿外部编辑器改的，程序没必要每帧去问文件系统。
 *
 *  写盘时机：**只由用户显式触发**——顶栏的保存按钮，或焦点在页内时按 Ctrl+S。
 *  编辑器每敲一个字符都会 changed，这里只标脏，绝不自己 CreateFile：脚本是用户
 *  的源码，什么时候落盘应该由他说了算（改了又想撤回、拿外部编辑器对着改，都
 *  不该被后台的自动保存抢先写掉）。
 *  代价是"脏着切文件/关窗口"要有个说法，见 uv_lua_open 与 uartview_page_destroy。
 * ==========================================================================*/

/* 脚本目录（宽字符，不含结尾反斜杠）。取不到 LOCALAPPDATA 时返回 false。 */
bool uv_lua_dir(wchar_t *out, size_t cap) {
    const wchar_t *base = cim_config_dir_w();
    if (!base || !base[0]) { out[0] = 0; return false; }
    if (_snwprintf(out, cap, L"%ls\\script", base) < 0) { out[0] = 0; return false; }
    return true;
}

/* 给终端脚本的 package.path 补上 script\ 与 script\plugins\：
 * 脚本里可以直接 require("hexbase") / require("datapoint") 等同目录模块。 */
static void uv_lua_add_require_paths(lua_ext_vm *vm) {
    wchar_t dir[MAX_PATH];
    if (!vm || !uv_lua_dir(dir, MAX_PATH)) return;
    wchar_t spec[MAX_PATH * 4];
    if (_snwprintf(spec, MAX_PATH * 4,
                   L"%ls\\?.lua;%ls\\?\\init.lua;%ls\\plugins\\?.lua;%ls\\plugins\\?\\init.lua",
                   dir, dir, dir, dir) < 0) return;
    spec[MAX_PATH * 4 - 1] = 0;
    char u8[4096];
    if (!WideCharToMultiByte(CP_UTF8, 0, spec, -1, u8, (int)sizeof u8, NULL, NULL)) return;
    lua_ext_add_package_path(vm, u8);
}

void uv_lua_note(uv_lua_state *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->note, sizeof s->note, fmt, ap);
    va_end(ap);
    s->note_until = GetTickCount64() + 2000;   /* 顶栏只有一格：别让 note 占着行列不还 */
}

/* sys.exit 的收尾（串口页）。脚本自己决定退出时，虚拟机不该继续留着：协程与
 * 订阅都收掉，然后关掉——效果和用户点 ❚❚ 一致。
 *
 * vm 由调用方传进来而不是读 a->lua_vm：启动阶段就 sys.exit 的脚本，虚拟机还
 * 没挂到 a 上（a->lua_vm 是在 run 成功之后才赋值的）。
 *
 * 返回 true 表示确实处理了一次退出（调用方不用再报"启动失败"）。 */
bool uv_lua_exit_cleanup(uv_page *p, uv_port *a, lua_ext_vm *vm) {
    if (!vm || !lua_ext_exit_pending(vm)) return false;
    int code = lua_ext_exit_code(vm);
    const char *msg = lua_ext_exit_message(vm);
    char name[128];
    snprintf(name, sizeof name, "%s", a->lua_script[0] ? a->lua_script : "(脚本)");
    lua_ext_stop_all(vm);
    if (msg && msg[0]) uv_lua_log(a, "脚本 %s 退出：%s", name, msg);
    else if (code) uv_lua_log(a, "脚本 %s 退出，代码 %d", name, code);
    else uv_lua_log(a, "脚本 %s 已退出", name);
    bool attached = a->lua_vm == vm;
    if (attached) { a->lua_vm = NULL; a->lua_script[0] = 0; }
    lua_ext_close(vm);
    uv_lua_note(&p->lua, attached ? "已停止 %s 上的脚本" : "脚本已退出", a->name);
    return true;
}

/* 脚本自己跑完了：顶层代码返回、没有没跑完的协程、没有订阅、没有在途请求。
 *
 * 这时虚拟机留着没有任何用处，却会让界面一直停在"运行中"：选择器与新建/重扫
 * 禁用、编辑器只读、串口收到的数据也不再刷到日志视图上。用户只能自己去点 ❚❚
 * ——而那个按钮此时其实没有东西可停。`sys.publish("serial/tx", "AT")` 这种
 * 一次性脚本最常见，不自动收掉的话，它的"运行中"永远不会结束。
 *
 * 判定用 alive + subscribed 两条：订阅是"留了个耳朵"，脚本本身已经结束，但虚拟
 * 机必须留着，串口来数据时回调还要跑；只有两者都为空才算真的没用了。
 * 与 uv_lua_exit_cleanup 的区别只在"为什么停"和措辞：那个是脚本自己要求退出。 */
bool uv_lua_finish(uv_page *p, uv_port *a, lua_ext_vm *vm) {
    if (!vm || a->lua_vm != vm) return false;
    if (lua_ext_alive(vm) || lua_ext_subscribed(vm)) return false;

    uv_lua_log(a, "脚本 %s 已结束（没有协程或订阅在跑）",
               a->lua_script[0] ? a->lua_script : "(脚本)");
    a->lua_vm = NULL;
    a->lua_script[0] = 0;
    lua_ext_close(vm);
    uv_lua_note(&p->lua, "脚本已结束，串口数据恢复直接显示");
    return true;
}

/* 一个目录下的条目，先收集再排序：目录在前、名字不区分大小写，和资源管理器
 * 一个顺序。收集时就要定下来，否则一边 FindNextFile 一边插节点，兄弟链的顺序
 * 就跟着文件系统返回顺序走了。 */
typedef struct uv_lua_ename {
    wchar_t name[UV_LUA_NAME_CAP];
    ULONGLONG size;
    FILETIME mtime;
    bool folder;
} uv_lua_ename;

int uv_lua_ename_cmp(const void *a, const void *b) {
    const uv_lua_ename *x = a, *y = b;
    if (x->folder != y->folder) return x->folder ? -1 : 1;
    return _wcsicmp(x->name, y->name);
}

/* 字节数 → "812 B" / "1.4 KB" / "12.3 MB"。 */
void uv_lua_fmt_size(ULONGLONG n, char *out, size_t cap) {
    if (n < 1024) snprintf(out, cap, "%llu B", (unsigned long long)n);
    else if (n < 1024ull * 1024) snprintf(out, cap, "%.1f KB", (double)n / 1024.0);
    else snprintf(out, cap, "%.1f MB", (double)n / (1024.0 * 1024.0));
}

/* FILETIME → 本地 "YYYY-MM-DD HH:MM"。时区交给系统：用户看到的是自己钟上的时间。 */
void uv_lua_fmt_time(const FILETIME *ft, char *out, size_t cap) {
    FILETIME loc;
    SYSTEMTIME st;
    out[0] = 0;
    if (!FileTimeToLocalFileTime(ft, &loc) || !FileTimeToSystemTime(&loc, &st)) return;
    snprintf(out, cap, "%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
}

/* 追加一个节点（不带链接）。满了返回 -1，调用方据此停下。
 * parent 必须填对：tree_table 展开完子节点是靠 parent 回到上一层的，留 -1 会让
 * 一个目录的第一个子节点之后整棵树"到此为止"。 */
int uv_lua_add(uv_lua_state *s, const char *name, const char *rel, int parent, bool folder) {
    if (s->count >= UV_LUA_NODES_MAX) return -1;
    int i = s->count++;
    snprintf(s->nodes[i].name, sizeof s->nodes[i].name, "%s", name);
    snprintf(s->nodes[i].rel, sizeof s->nodes[i].rel, "%s", rel);
    s->nodes[i].size[0] = s->nodes[i].when[0] = s->nodes[i].kind[0] = 0;
    s->nodes[i].folder = folder;
    s->tree[i].parent = parent;
    s->tree[i].first_child = -1;
    s->tree[i].next_sibling = -1;
    /* 目录先按"有子节点"标上：没有 .lua 的子树稍后整段撤销，留下的目录一定有子 */
    s->tree[i].flags = folder ? CUI_TREE_OPEN | CUI_TREE_HAS_CHILDREN : 0;
    return i;
}

/* 列一个目录并递归。full 是宽字符全路径；rel 是相对脚本根的 UTF-8 路径（顶层
 * 空串）；parent 是这些节点的父下标（顶层 -1）；first/last 是该父下兄弟链的头尾。
 * 返回这个目录（含其子目录）里有没有 .lua —— 没有的目录整个不要。 */
bool uv_lua_walk(uv_lua_state *s, const wchar_t *full, const char *rel,
                        int parent, int *first, int *last, int depth) {
    wchar_t pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    uv_lua_ename *ents = NULL;
    int n = 0, cap = 0;
    bool added_file = false;

    if (depth > UV_LUA_DEPTH_MAX) return false;
    if (_snwprintf(pat, MAX_PATH, L"%ls\\*", full) < 0) return false;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (fd.cFileName[0] == L'.') continue;                      /* . / .. / .git */
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   /* 链接、挂载点：不钻 */
        bool dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!dir) {
            size_t len = wcslen(fd.cFileName);
            if (len < 4 || _wcsicmp(fd.cFileName + len - 4, L".lua")) continue;
        }
        if (n == cap) {
            int nc = cap ? cap * 2 : 32;
            if (nc > UV_LUA_DIR_MAX) nc = UV_LUA_DIR_MAX;
            if (nc <= cap) break;                                   /* 一个目录项太多，其余不要了 */
            uv_lua_ename *np = realloc(ents, sizeof *np * (size_t)nc);
            if (!np) break;
            ents = np;
            cap = nc;
        }
        wcsncpy(ents[n].name, fd.cFileName, UV_LUA_NAME_CAP - 1);
        ents[n].name[UV_LUA_NAME_CAP - 1] = 0;
        ents[n].size = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        ents[n].mtime = fd.ftLastWriteTime;
        ents[n].folder = dir;
        n++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (n > 1) qsort(ents, (size_t)n, sizeof *ents, uv_lua_ename_cmp);

    for (int k = 0; k < n; k++) {
        char name[UV_LUA_NAME_CAP * 3], crel[UV_LUA_REL_CAP];
        if (!WideCharToMultiByte(CP_UTF8, 0, ents[k].name, -1, name, sizeof name, NULL, NULL)) continue;
        if (rel[0]) snprintf(crel, sizeof crel, "%s\\%s", rel, name);
        else snprintf(crel, sizeof crel, "%s", name);

        int idx = uv_lua_add(s, name, crel, parent, ents[k].folder);
        if (idx < 0) break;                                         /* 节点满了 */

        /* 列表里那三列：目录空着大小与时间（和资源管理器一样），类型写字不给数字 */
        if (ents[k].folder) {
            snprintf(s->nodes[idx].kind, sizeof s->nodes[idx].kind, "文件夹");
        } else {
            uv_lua_fmt_size(ents[k].size, s->nodes[idx].size, sizeof s->nodes[idx].size);
            uv_lua_fmt_time(&ents[k].mtime, s->nodes[idx].when, sizeof s->nodes[idx].when);
            snprintf(s->nodes[idx].kind, sizeof s->nodes[idx].kind, "Lua 脚本");
        }

        if (ents[k].folder) {
            wchar_t sub[MAX_PATH];
            int cfirst = -1, clast = -1;
            if (_snwprintf(sub, MAX_PATH, L"%ls\\%ls", full, ents[k].name) >= 0 &&
                uv_lua_walk(s, sub, crel, idx, &cfirst, &clast, depth + 1) && cfirst >= 0) {
                s->tree[idx].first_child = cfirst;
            } else {
                s->count = idx;                                     /* 空目录：连同子孙一起撤掉 */
                continue;
            }
        } else {
            added_file = true;
        }

        if (*last >= 0) s->tree[*last].next_sibling = idx;
        else *first = idx;
        *last = idx;
    }
    free(ents);
    return added_file;
}

/* 第一个文件节点（前序第一个非目录），没有返回 -1。首屏自动打开它。 */
int uv_lua_first_file(const uv_lua_state *s) {
    if (s->root < 0) return -1;
    for (int i = 0; i < s->count; i++)
        if (!s->nodes[i].folder) return i;
    return -1;
}

/* 重扫目录，并决定"扫完该选中谁"。三条线索，优先级从高到低：
 *
 *   ① 原来选中的那个（按相对路径找回）——刷新不该把正在编辑的文件切走；
 *   ② 上次退出前打开的那个（config.json 里的 uart.lua_script）——程序重启后
 *      接着编上次的脚本，不用每次从列表里翻；
 *   ③ 第一个文件（前序第一个非目录）——第一次用、或记录的那个已经不在。
 *
 * ②③ 只在**没有未保存改动**时才走：它们都意味着"换一个文件的内容进缓冲"，
 * 脏着换等于把草稿悄悄丢掉，这正是 uv_lua_open 拒绝切换的那件事。选中不等于
 * 读盘，读由调用方 uv_lua_open 做（首帧、点刷新各一次）。
 *
 * 目录默认全展开——选择器是用来挑文件的，一进来就能看到全部脚本比逐个点开省事；
 * 折起来的状态用户自己点，重扫会重置。 */
void uv_lua_scan(uv_lua_state *s) {
    wchar_t dir[MAX_PATH];
    char keep[UV_LUA_REL_CAP];
    int first = -1, last = -1;

    keep[0] = 0;
    if (s->sel >= 0 && s->sel < s->count) snprintf(keep, sizeof keep, "%s", s->nodes[s->sel].rel);

    s->scanned = true;
    s->count = 0;
    s->root = -1;
    s->sel = -1;

    if (!uv_lua_dir(dir, MAX_PATH)) {
        uv_lua_note(s, "取不到 LOCALAPPDATA，脚本目录不可用");
        return;
    }
    CreateDirectoryW(dir, NULL);   /* 已存在返回 ERROR_ALREADY_EXISTS，不算错 */

    uv_lua_walk(s, dir, "", -1, &first, &last, 0);
    s->root = first;

    /* 选择器要的几样：名字（树里的）、相对路径（胶囊上显示的）、是不是目录，
     * 以及列表右侧那三列（大小 / 修改时间 / 类型） */
    for (int i = 0; i < s->count; i++) {
        s->items[i].name = s->nodes[i].name;
        s->items[i].path = s->nodes[i].rel;
        s->items[i].icon = NULL;
        s->items[i].size = s->nodes[i].size;
        s->items[i].modified = s->nodes[i].when;
        s->items[i].kind = s->nodes[i].kind;
        s->items[i].folder = s->nodes[i].folder;
    }

    if (keep[0])
        for (int i = 0; i < s->count; i++)
            if (!s->nodes[i].folder && !strcmp(s->nodes[i].rel, keep)) { s->sel = i; break; }

    if (s->sel < 0 && !s->dirty) {
        const char *last_used = cim_config_lua_script();
        if (last_used && last_used[0])
            for (int i = 0; i < s->count; i++)
                if (!s->nodes[i].folder && !strcmp(s->nodes[i].rel, last_used)) { s->sel = i; break; }
        if (s->sel < 0) s->sel = uv_lua_first_file(s);
    }

    if (s->count == 0) uv_lua_note(s, "目录里还没有 .lua 文件（%s\\script）", cim_config_dir());
    /* 重扫把 sel 清了、又没按路径找回来：说明正在编的文件被外部删/改名了。
     * 改动还在内存里，但已经没有了写盘的目标，只能如实说一句。 */
    else if (s->dirty && s->sel < 0)
        uv_lua_note(s, "有未保存的改动，但对应文件已不在目录里（改动只留在内存）");
}

/* 只读文件的大小与写入时间。不读内容——判断"外部改过没有"用不着读盘。
 * 取不到（文件被删/改名）返回 false，调用方保持原状。 */
bool uv_lua_stat(const char *rel, ULONGLONG *size, FILETIME *mtime) {
    wchar_t dir[MAX_PATH], wrel[UV_LUA_REL_CAP], path[MAX_PATH + UV_LUA_REL_CAP];
    WIN32_FILE_ATTRIBUTE_DATA fd;

    if (!uv_lua_dir(dir, MAX_PATH)) return false;
    if (!MultiByteToWideChar(CP_UTF8, 0, rel, -1, wrel, UV_LUA_REL_CAP)) return false;
    if (_snwprintf(path, sizeof path / sizeof path[0], L"%ls\\%ls", dir, wrel) < 0) return false;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fd)) return false;
    *size = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    *mtime = fd.ftLastWriteTime;
    return true;
}

/* 读一个脚本进缓冲。rel 是相对脚本根的路径。返回 false 表示这次打开失败
 * （note 里已有原因）。
 *
 * 超过 UV_LUA_SRC_CAP-1 时**不截断后继续编辑**：只读前 1 MB 作预览，置
 * oversize。上级据此把编辑器设为只读、拒绝保存——截断载入 + 允许编辑的组合，
 * 用户按一次 Ctrl+S 就会把原文件的后半截抹掉，"能看不能改"才安全。
 * 磁盘上的真实大小与写入时间一并记下来：前者给状态行显示，后者给外部改动检测。 */
bool uv_lua_read(uv_lua_state *s, const char *rel) {
    wchar_t dir[MAX_PATH], wrel[UV_LUA_REL_CAP], path[MAX_PATH + UV_LUA_REL_CAP];
    HANDLE h;
    LARGE_INTEGER sz;
    DWORD got = 0;
    size_t n;
    bool oversize = false;

    s->src[0] = 0;
    s->oversize = false;
    s->disk_size = 0;
    memset(&s->disk_mtime, 0, sizeof s->disk_mtime);
    if (!uv_lua_dir(dir, MAX_PATH)) return false;
    if (!MultiByteToWideChar(CP_UTF8, 0, rel, -1, wrel, UV_LUA_REL_CAP)) return false;
    if (_snwprintf(path, sizeof path / sizeof path[0], L"%ls\\%ls", dir, wrel) < 0) return false;

    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        uv_lua_note(s, "打不开 %s（系统错误 %lu）", rel, (unsigned long)GetLastError());
        return false;
    }
    if (!GetFileSizeEx(h, &sz)) { CloseHandle(h); uv_lua_note(s, "读不到 %s 的大小", rel); return false; }
    GetFileTime(h, NULL, NULL, &s->disk_mtime);   /* 取不到就留 0：下次一定会重读一次 */
    s->disk_size = (ULONGLONG)sz.QuadPart;
    n = (size_t)sz.QuadPart;
    if (n > UV_LUA_SRC_CAP - 1) { n = UV_LUA_SRC_CAP - 1; oversize = true; }
    if (n && !ReadFile(h, s->src, (DWORD)n, &got, NULL)) {
        CloseHandle(h);
        uv_lua_note(s, "读 %s 失败（系统错误 %lu）", rel, (unsigned long)GetLastError());
        return false;
    }
    CloseHandle(h);
    s->src[got] = 0;

    /* 去 UTF-8 BOM：编辑器里看到 BOM 会当成正文的第一个字符，光标停位就错了 */
    if (got >= 3 && (unsigned char)s->src[0] == 0xEF && (unsigned char)s->src[1] == 0xBB &&
        (unsigned char)s->src[2] == 0xBF) {
        memmove(s->src, s->src + 3, got - 3 + 1);
        got -= 3;
    }
    s->oversize = oversize;
    if (oversize) {
        char human[24];
        uv_lua_fmt_size(s->disk_size, human, sizeof human);
        uv_lua_note(s, "%s 有 %s，超过 %d KB 上限：只读预览，请在外部编辑器修改（存盘后自动刷新）",
                    rel, human, UV_LUA_SRC_CAP / 1024);
    }
    return true;
}

/* 外部改动的同步。脚本本来就是"用户拿外部编辑器写的"，程序这边只负责看盘：
 * 每 400ms 比一次大小与写入时间（每帧 stat 也行，但界面静止时纯属白问）。
 *
 *   · 没变：什么都不做；
 *   · 变了、脚本正在跑：**先不动**。缓冲里那份正是虚拟机编译过的代码，这时候
 *     换掉，屏幕上的和跑着的就分家了；等停止后（running 为 false）再载入；
 *   · 变了、本地还有未保存的改动：不覆盖草稿，只提示一次。每 400ms 刷同一句
 *     提示会把顶栏变成复读机，也没多给出任何信息；
 *   · 变了、闲着、没草稿：重新读盘 —— 外部编辑器一存盘，这里就跟着更新。
 *
 * oversize 也走这条路：文件在外部缩到上限以内，重新载入后 oversize 清掉，
 * 编辑器自然恢复可编辑。 */
void uv_lua_sync(uv_lua_state *s, bool running) {
    ULONGLONG size, now = GetTickCount64();
    FILETIME mt;

    if (!s->loaded || s->sel < 0 || s->sel >= s->count) return;
    if (now < s->next_probe) return;
    s->next_probe = now + 400;
    if (!uv_lua_stat(s->nodes[s->sel].rel, &size, &mt)) return;
    if (size == s->disk_size && !memcmp(&mt, &s->disk_mtime, sizeof mt)) return;
    if (running) return;
    if (s->dirty) {
        if (!s->ext_notice) {
            uv_lua_note(s, "%s 已在外部被修改：本地有未保存的改动，没有覆盖",
                        s->nodes[s->sel].rel);
            s->ext_notice = true;
        }
        return;
    }
    if (uv_lua_read(s, s->nodes[s->sel].rel)) {
        s->dirty = false;
        s->ext_notice = false;
        if (!s->oversize) {
            uv_lua_note(s, "检测到 %s 有外部改动，已重新载入", s->nodes[s->sel].rel);
        }
    }
}

bool uv_lua_write(uv_lua_state *s, const char *rel) {
    wchar_t dir[MAX_PATH], wrel[UV_LUA_REL_CAP], path[MAX_PATH + UV_LUA_REL_CAP];
    HANDLE h;
    DWORD put = 0;
    size_t len = strlen(s->src);

    if (!uv_lua_dir(dir, MAX_PATH)) return false;
    if (!MultiByteToWideChar(CP_UTF8, 0, rel, -1, wrel, UV_LUA_REL_CAP)) return false;
    if (_snwprintf(path, sizeof path / sizeof path[0], L"%ls\\%ls", dir, wrel) < 0) return false;

    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        uv_lua_note(s, "保存 %s 失败（系统错误 %lu）", rel, (unsigned long)GetLastError());
        return false;
    }
    if (len && !WriteFile(h, s->src, (DWORD)len, &put, NULL)) {
        CloseHandle(h);
        uv_lua_note(s, "写 %s 失败（系统错误 %lu）", rel, (unsigned long)GetLastError());
        return false;
    }
    CloseHandle(h);
    return true;
}

/* 存盘。返回是否已经落盘（没脏也算成功）。这是**唯一**的写盘出口，只由保存
 * 按钮与 Ctrl+S 调用；失败时脏位留着，等用户再按一次——不排定时重试，否则就
 * 又变回了用户没要求的自动保存。
 *
 * oversize 的文件一律拒绝：缓冲里只有前 1 MB，写回去等于把后半截删掉。 */
bool uv_lua_save(uv_lua_state *s) {
    if (s->sel < 0 || s->sel >= s->count) { s->dirty = false; return true; }
    if (s->oversize) {
        uv_lua_note(s, "%s 超过 %d KB 编辑上限：这里只读，请在外部编辑器中修改",
                    s->nodes[s->sel].rel, UV_LUA_SRC_CAP / 1024);
        return false;
    }
    if (uv_lua_write(s, s->nodes[s->sel].rel)) {
        s->dirty = false;
        s->ext_notice = false;
        /* 自己刚写过盘：把基准更新掉。不更新的话下一轮 sync 会把这次保存当成
         * "外部改动"再读一遍，还多一句莫名其妙的提示。 */
        uv_lua_stat(s->nodes[s->sel].rel, &s->disk_size, &s->disk_mtime);
        uv_lua_note(s, "已保存 %s", s->nodes[s->sel].rel);
        return true;
    }
    s->dirty = true;
    return false;
}

/* 在资源管理器中定位当前脚本。**不顺手存盘**：定位是查看动作，不是提交动作，
 * 拿它当保存的副作用会让人以为"只要没跳资源管理器，改动就还在草稿里"。脏着
 * 的时候在提示里说清楚：那边看到的是磁盘上的旧版本。存失败也照样跳，点了没
 * 反应是最糟的反馈；没选文件就打开脚本根目录。 */
void uv_lua_reveal(uv_lua_state *s) {
    wchar_t dir[MAX_PATH], wrel[UV_LUA_REL_CAP], path[MAX_PATH + UV_LUA_REL_CAP];

    if (!uv_lua_dir(dir, MAX_PATH)) { uv_lua_note(s, "取不到脚本目录，无法定位文件"); return; }
    CreateDirectoryW(dir, NULL);   /* 第一次点的时候目录可能还没建 */

    if (s->sel < 0 || s->sel >= s->count || s->nodes[s->sel].folder) {
        uv_reveal_path(dir);
        uv_lua_note(s, "已打开脚本目录");
        return;
    }
    if (!MultiByteToWideChar(CP_UTF8, 0, s->nodes[s->sel].rel, -1, wrel, UV_LUA_REL_CAP)) {
        uv_reveal_path(dir);
        return;
    }
    if (_snwprintf(path, sizeof path / sizeof path[0], L"%ls\\%ls", dir, wrel) < 0) {
        uv_reveal_path(dir);
        return;
    }
    uv_reveal_path(path);
    if (s->dirty)
        uv_lua_note(s, "已定位 %s（有未保存的改动，磁盘上还是旧版本）", s->nodes[s->sel].rel);
    else
        uv_lua_note(s, "已在资源管理器中定位 %s", s->nodes[s->sel].rel);
}

/* 新建脚本的落地目录：script\user。和随程序发布的 api\、examples\ 分开——
 * 那两份由打包清单管着（升级会覆盖、手改过的按 k 保留），用户自己的脚本混在
 * 里面，哪天清单规则一调整就容易误伤。单独一个 user\ 也让列表里一眼分得出
 * "哪些是我写的"。 */
bool uv_lua_user_dir(wchar_t *out, size_t cap) {
    wchar_t dir[MAX_PATH];
    if (!uv_lua_dir(dir, MAX_PATH)) { out[0] = 0; return false; }
    if (_snwprintf(out, cap, L"%ls\\user", dir) < 0) { out[0] = 0; return false; }
    return true;
}

/* 校验用户敲进来的文件名，out 里给出**最终要用**的名字（补好 .lua）。失败时
 * err 是可以直接摆到输入框下方的一句话，返回 false。
 *
 * 只收文件名、不收路径：对话框的位置就是 script\user，想放进别的子目录用资源
 * 管理器——在输入框里解析相对路径只会多出一堆"..\ 算不算越界"的规则。 */
bool uv_lua_name_check(const char *in, char *out, size_t cap, char *err, size_t errcap) {
    static const char *const k_bad = "\\/:*?\"<>|";
    char tmp[UV_LUA_NAME_CAP];
    size_t len;

    out[0] = 0;
    err[0] = 0;
    /* 两头空白去掉：文本框里留个尾随空格，建出来的名字和看到的不一样，而资源
     * 管理器不显示那个空格——用户会以为文件"建到别处去了"。 */
    while (*in == ' ' || *in == '\t') in++;
    len = strlen(in);
    while (len && (in[len - 1] == ' ' || in[len - 1] == '\t')) len--;
    if (!len) { snprintf(err, errcap, "文件名不能为空"); return false; }
    if (len >= sizeof tmp) {
        snprintf(err, errcap, "名字太长（最多 %d 字节）", (int)(sizeof tmp - 5));
        return false;
    }
    memcpy(tmp, in, len);
    tmp[len] = 0;

    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)tmp[i];
        if (c < 0x20 || strchr(k_bad, (int)c)) {
            snprintf(err, errcap, "名字里不能有 \\ / : * ? \" < > | 和控制字符");
            return false;
        }
    }
    if (!strcmp(tmp, ".") || !strcmp(tmp, "..")) { snprintf(err, errcap, "这个名字不能用"); return false; }
    /* 以句点结尾的名字 Windows 会悄悄去掉那个点，建出来的文件名和输入的不一致 */
    if (tmp[len - 1] == '.') { snprintf(err, errcap, "名字不能以句点结尾"); return false; }

    /* 没写 .lua 就补上：脚本页只列 .lua 文件，不补的话建完从列表里看不见，
     * 看起来就像"新建失败了"。 */
    if (len < 4 || _stricmp(tmp + len - 4, ".lua")) {
        if (len + 4 >= cap) { snprintf(err, errcap, "名字太长"); return false; }
        memcpy(tmp + len, ".lua", 5);
        len += 4;
    }
    if (len == 4) { snprintf(err, errcap, "文件名不能为空"); return false; }   /* 只写了 ".lua" */

    snprintf(out, cap, "%s", tmp);
    return true;
}

/* 新建一个脚本：校验 → 在 script\user 下**独占创建**（CREATE_NEW）→ 重扫 →
 * 切到它。返回 false 时原因在 s->new_err 里，调用方把对话框留着让用户改。
 *
 * 同名文件**不覆盖**：用户很可能只是想打开那个文件，覆盖等于把他的代码清空；
 * 真要重建，自己改名或先删。
 * 建完主动重扫一次：新文件得能立刻出现在选择器里，不该还要用户再点一下重扫。 */
bool uv_lua_create(uv_lua_state *s, const char *name) {
    wchar_t root[MAX_PATH], user[MAX_PATH], wname[UV_LUA_NAME_CAP];
    wchar_t path[MAX_PATH + UV_LUA_NAME_CAP];
    char fixed[UV_LUA_NAME_CAP], rel[UV_LUA_REL_CAP], body[512];
    HANDLE h;
    DWORD put = 0;
    int n;

    s->new_err[0] = 0;
    if (!uv_lua_name_check(name, fixed, sizeof fixed, s->new_err, sizeof s->new_err))
        return false;
    if (!uv_lua_user_dir(user, MAX_PATH)) {
        snprintf(s->new_err, sizeof s->new_err, "取不到 LOCALAPPDATA，脚本目录不可用");
        return false;
    }
    /* 逐级建：script 本身可能还没有（用户第一次用、还没往目录里放过脚本），
     * 直接建 user 会失败。已存在的返回 ERROR_ALREADY_EXISTS，不算错。 */
    if (uv_lua_dir(root, MAX_PATH)) CreateDirectoryW(root, NULL);
    CreateDirectoryW(user, NULL);

    if (!MultiByteToWideChar(CP_UTF8, 0, fixed, -1, wname, UV_LUA_NAME_CAP)) {
        snprintf(s->new_err, sizeof s->new_err, "名字里有无法保存的字符");
        return false;
    }
    if (_snwprintf(path, sizeof path / sizeof path[0], L"%ls\\%ls", user, wname) < 0) {
        snprintf(s->new_err, sizeof s->new_err, "路径太长");
        return false;
    }
    h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_EXISTS || e == ERROR_ALREADY_EXISTS)
            snprintf(s->new_err, sizeof s->new_err, "user\\%s 已经存在，换一个名字", fixed);
        else
            snprintf(s->new_err, sizeof s->new_err, "创建失败（系统错误 %lu）", (unsigned long)e);
        return false;
    }
    /* 先写一段头注释：新建的文件至少有一行"这是干什么的"，打开时不是一张白纸。
     * 写失败（磁盘满）也不拦着——文件已经在那儿了，用户照样能编辑保存。 */
    n = snprintf(body, sizeof body,
                 "-- %s\n"
                 "--\n"
                 "-- 在这里写 Lua 脚本。print() 的输出直接进接收日志；\n"
                 "-- 串口收发与 RTS/DTR 的写法见 script\\api\\serial.lua 与 script\\examples。\n",
                 fixed);
    if (n > 0) WriteFile(h, body, (DWORD)n, &put, NULL);
    CloseHandle(h);

    snprintf(rel, sizeof rel, "user\\%s", fixed);
    uv_lua_scan(s);
    /* 有草稿就不切过去：和点列表换文件同一条规矩，不替用户丢掉改动。文件已经
     * 建好了，所以提示里得跟上"下一步干什么"，否则用户只会看到顶栏还写着旧文件名。 */
    if (s->dirty) {
        uv_lua_note(s, "已新建 %s；当前脚本有未保存的改动，存了再打开它", rel);
        return true;
    }
    uv_lua_note(s, "已新建 %s", rel);
    for (int i = 0; i < s->count; i++)
        if (!s->nodes[i].folder && !strcmp(s->nodes[i].rel, rel)) { uv_lua_open(s, i); break; }
    return true;
}

/* 「新建脚本」对话框。画在页这一层（和 uv_multi_delete_dialog 同一处调用），
 * 因为它是模态浮层，不该被功能区那个裁剪盒切掉。
 *
 * 只问名字、不问目录：位置固定是 script\user，多一步选目录就把"开个空文件试两
 * 行"变成了一次文件系统操作。回车等同于点「新建」。 */
void uv_lua_new_dialog(cui_ctx *ui, uv_page *p) {
    uv_lua_state *s = &p->lua;

    if (!s->new_open) return;
    cui_dialog(ui, "新建脚本", &s->new_open,
               .description = "创建在 %LOCALAPPDATA%\\CIMTools\\script\\user 下；"
                              "只写文件名，没写 .lua 会自动补上。",
               .width = 460) {
        int r = cui_input(ui, "uart.lua.new.name", s->new_name, sizeof s->new_name,
                          .label = "文件名", .placeholder = "my-script.lua",
                          .icon = CUI_CODICON_NEW_FILE,
                          .autofocus = true,
                          .error = s->new_err[0] ? s->new_err : NULL);
        /* 一改名字就把上一轮的红字清掉：那句"已经存在"说的是旧名字，留着只会
         * 让人以为新名字也不行。 */
        if (r & CUI_CHANGED) s->new_err[0] = 0;
        cui_dialog_footer(ui) {
            if (cui_button(ui, "取消")) s->new_open = false;
            bool go = (r & CUI_SUBMITTED) != 0;
            if (cui_button(ui, "新建", .variant = CUI_BUTTON_PRIMARY)) go = true;
            if (go && uv_lua_create(s, s->new_name)) s->new_open = false;
        }
    }
}

/* 打开第 idx 个**文件**节点。当前有未保存的改动就**拒绝切换**并说清楚原因：
 * 自动保存已经取消了，能选的只有"丢掉"或"不给换"，而把这个文件的改动悄悄
 * 丢掉、换成另一个文件的内容，是最不能接受的一种"成功"。
 *
 * 读盘成功就记一笔到 config.json（uart.lua_script）：下次启动由 uv_lua_scan
 * 按它把同一个文件选回来。只在**成功读到内容**时记——打不开的文件不值得
 * 成为"下次要恢复的那个"。记录本身有"没变就不写盘"，所以启动时那次自动打开
 * 不会产生任何磁盘动作。 */
void uv_lua_open(uv_lua_state *s, int idx) {
    if (idx < 0 || idx >= s->count || s->nodes[idx].folder) return;
    if (idx == s->sel && s->loaded) return;
    if (s->dirty) {
        uv_lua_note(s, "%s 有未保存的改动：先按 Ctrl+S 或点保存按钮再换文件",
                    (s->sel >= 0 && s->sel < s->count) ? s->nodes[s->sel].rel : "当前脚本");
        return;
    }
    s->sel = idx;
    s->loaded = uv_lua_read(s, s->nodes[idx].rel);
    if (s->loaded) {
        s->dirty = false;
        s->ext_notice = false;
        s->next_probe = 0;      /* 刚换的文件：下一帧就核一次盘上状态 */
        cim_config_set_lua_script(s->nodes[idx].rel);
    }
}

/* 运行 / 停止这一路串口的脚本。
 *
 * 跑的是**编辑器缓冲里的内容**（不是磁盘上那份）：改了马上就能试，符合脚本页
 * 的用法；保存与否由 Ctrl+S 决定，与这里无关。
 * 虚拟机挂在串口上，所以"运行"永远是"在当前这一路串口上运行"——同样的脚本在
 * COM3 与 COM5 上各跑一份，串口主题、协程、订阅互不相干。 */
void uv_lua_run_toggle(uv_page *p, uv_port *a) {
    uv_lua_state *s = &p->lua;

    if (a->lua_vm) {
        uv_lua_log(a, "脚本 %s 已退出", a->lua_script[0] ? a->lua_script : "(已卸载)");
        lua_ext_close(a->lua_vm);
        a->lua_vm = NULL;
        a->lua_script[0] = 0;
        uv_lua_note(s, "已停止 %s 上的脚本", a->name);
        return;
    }
    if (s->sel < 0 || s->sel >= s->count) {
        uv_lua_note(s, "先选一个脚本再运行");
        return;
    }
    /* 超容量的文件只载入了前 1 MB，拿它去跑等于跑了个被截断的脚本——宁可
     * 什么都不跑，也不要在用户不知情时执行半份代码。 */
    if (s->oversize) {
        uv_lua_note(s, "%s 超过 %d KB 编辑上限：只读，不能运行（请在外部编辑器里精简）",
                    s->nodes[s->sel].rel, UV_LUA_SRC_CAP / 1024);
        return;
    }

    lua_ext_host h;
    memset(&h, 0, sizeof h);
    h.user = a;
    h.write = uv_lua_host_write;
    h.rts_get = uv_lua_host_rts_get;
    h.rts_set = uv_lua_host_rts_set;
    h.dtr_get = uv_lua_host_dtr_get;
    h.dtr_set = uv_lua_host_dtr_set;
    h.print = uv_lua_host_print;
    h.port_name = a->name;
    h.port = uv_lua_host_port;
    h.cfg_sync = uv_lua_host_cfg_sync;
    h.wake = uv_lua_host_wake;

    lua_ext_vm *vm = lua_ext_open(&h);
    if (!vm) {
        uv_lua_note(s, "创建 Lua 虚拟机失败（内存不足）");
        return;
    }
    uv_lua_add_require_paths(vm);
    /* 启动行要在 run 之前写：顶层代码里的 print 会立刻进日志，先写启动行才
     * 读得顺（"在 X 上运行脚本" → 脚本自己说的话）。跑失败时紧跟一行失败原因，
     * 日志里也是一对完整的开始/结束。 */
    snprintf(a->lua_script, sizeof a->lua_script, "%s", s->nodes[s->sel].rel);
    uv_lua_log(a, "脚本 %s 已在 %s 上运行", a->lua_script, a->name);

    /* run 会把宿主时钟一起带进去：顶层的 sys.task 一建好就跑到第一次挂起，
     * sys.wait / sys.request 的超时从那一刻起算。 */
    char err[512];
    if (!lua_ext_run(vm, s->nodes[s->sel].rel, s->src, GetTickCount64(),
                     err, sizeof err)) {
        /* sys.exit：脚本自己决定退出，不是"启动失败"。收尾（打日志、关虚拟机）
         * 走统一那条路，err 这时候是空串，不能拿它拼提示。 */
        if (uv_lua_exit_cleanup(p, a, vm)) return;
        uv_lua_log(a, "脚本 %s 启动失败：%s", a->lua_script, err);
        a->lua_script[0] = 0;
        lua_ext_close(vm);
        uv_lua_note(s, "脚本启动失败：%s", err);
        return;
    }
    a->lua_vm = vm;
    uv_lua_note(s, "已在 %s 上运行 %s（接收数据不再刷屏，只显示脚本输出）",
                a->name, s->nodes[s->sel].rel);
}

void uv_draw_lua(cui_ctx *ui, uv_page *p, uv_port *a) {
    uv_lua_state *s = &p->lua;
    bool running = a && a->lua_vm != NULL;

    if (!s->scanned) {
        uv_lua_scan(s);
        /* 扫描已经把"该选中谁"定下来了（上次那个 / 第一个，见 uv_lua_scan），
         * 这里把内容读进来。空着右边一片黑反而是更差的首屏。 */
        if (s->sel >= 0 && !s->loaded) uv_lua_open(s, s->sel);
    }
    /* 每帧都问一次 sync，真正的 stat 由它自己按 400ms 节流。放在顶栏之前：
     * 这一帧显示的状态行与只读标志都基于最新读到的内容。 */
    uv_lua_sync(s, running);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 4) {
        /* ── 顶栏：[选择器] [重扫] [定位] 提示… [保存] [运行] ── */
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6,
                .align = CUI_ALIGN_CENTER) {
            /* 传进去的是副本：保存失败时 uv_lua_open 会拒绝切换，而组件早已把选中项
             * 写进了下标——用副本，界面下一帧仍显示真正打开着的那个文件。
             *
             * 脚本跑起来之后选择器**禁用**：内容已经编译进虚拟机了，这时换文件
             * 只会让"顶栏写 b.lua、跑的却是 a.lua"。禁用比"点了再解释一句"好——
             * 不给按的按钮本身就是说明，提示位留给编辑器状态（只读）。 */
            int shown = s->sel;
            cui_path_select_result ps =
                cui_path_select_tree(ui, "uart.lua.pick", s->tree, s->count, s->root,
                                     s->items, &shown,
                                     .width = CUI_PX(268), .size = CUI_SIZE_SM,
                                     .icon = CUI_CODICON_FILE_CODE,
                                     .title = "脚本文件",
                                     .details = true,
                                     .disabled = running,
                                     .placeholder = s->count ? "选择脚本" : "没有 .lua 文件");
            if (ps.picked >= 0) uv_lua_open(s, ps.picked);

            /* 这一排图标按钮统一 16 点图标（codicon 的设计尺寸，比 sm 默认的 14
             * 更清楚），外框按 pad 收紧成 22 见方——30 的方框放在这一排小图标上
             * 太空，顶栏也被撑高。
             *
             * 圆角必须自己给：主题的 radius_control 是 10，放在 22 见方的框上已经
             * 等于半个边长，悬浮底色会变成一个**圆**；传 6 才是矩形圆角底。
             *
             * 重扫在运行期间也禁用：扫描会重建节点数组并重选文件，而"跑着的这一
             * 个"必须是列表里的那一个——落单了就变成"顶栏空着、虚拟机里还在跑"。 */
            if (cui_icon_button(ui, CUI_CODICON_SYNC, .size = CUI_SIZE_SM,
                                .icon_size = UV_LUA_ICON_PX, .pad = UV_LUA_ICON_PAD,
                                .radius = UV_LUA_ICON_RADIUS,
                                .disabled = running,
                                .tooltip = running ? "脚本运行中：先停止再重扫"
                                                   : "重新扫描 %LOCALAPPDATA%\\CIMTools\\script（含子目录）")) {
                uv_lua_scan(s);
                if (s->sel >= 0 && !s->loaded) uv_lua_open(s, s->sel);
            }
            if (cui_icon_button(ui, CUI_CODICON_FOLDER_OPENED, .size = CUI_SIZE_SM,
                                .icon_size = UV_LUA_ICON_PX, .pad = UV_LUA_ICON_PAD,
                                .radius = UV_LUA_ICON_RADIUS,
                                .tooltip = "在文件资源管理器中显示"))
                uv_lua_reveal(s);
            /* 新建：落 script\user\，只问名字。运行期间禁用——建完会切到新文件，
             * 而"跑着的那个"必须还是列表里选中的那个（见文件头第 7 条）。
             * 每次打开都把上次的名字清掉：这里要的是"新起一个"，不是"再建一个
             * 同名的"（那样只会撞上"已经存在"）。 */
            if (cui_icon_button(ui, CUI_CODICON_NEW_FILE, .size = CUI_SIZE_SM,
                                .icon_size = UV_LUA_ICON_PX, .pad = UV_LUA_ICON_PAD,
                                .radius = UV_LUA_ICON_RADIUS,
                                .disabled = running,
                                .tooltip = running ? "脚本运行中：先停止再新建"
                                                   : "新建脚本（%LOCALAPPDATA%\\CIMTools\\script\\user）")) {
                s->new_name[0] = 0;
                s->new_err[0] = 0;
                s->new_open = true;
            }

            /* 顶栏中间是这一页唯一的提示区：光标位置/行数/字节/存没存，以及刚
             * 做完某个动作的那句 note（保存成功、失败原因、定位结果…）。note 优先，
             * 到期后回落到状态行，两者不叠着显示，字都往同一处看。 */
            bool noting = s->note[0] && GetTickCount64() < s->note_until;
            cui_text(ui, noting ? s->note : s->info, .width = CUI_GROW(1), .size = 11,
                     .color = (!noting && s->dirty) ? CUI_COLOR_ACCENT
                                                    : CUI_COLOR_TEXT_SECONDARY);

            /* 右端两个动作按钮都用纯图标，和左边那排工具图标一致；保存要能一眼
             * 看出"还有没有没存的东西"，所以脏的时候用强调色，存完变回常态。 */
            if (cui_icon_button(ui, CUI_ICON_SAVE, .size = CUI_SIZE_SM,
                                .icon_size = UV_LUA_ICON_PX, .pad = UV_LUA_ICON_PAD,
                                .radius = UV_LUA_ICON_RADIUS,
                                .tooltip = s->oversize ? "文件超过编辑上限：只读，请用外部编辑器修改"
                                                       : "保存到磁盘（Ctrl+S）",
                                .disabled = (s->sel < 0 || !s->dirty || s->oversize),
                                .color = s->dirty ? CUI_COLOR_ACCENT : CUI_COLOR_FOREGROUND))
                uv_lua_save(s);

            /* 运行 / 停止是同一个按钮来回翻：没跑显示 Play，跑着显示 Pause。
             * 跑的是**当前这一路串口**上的虚拟机（见 uv_lua_run_toggle）。 */
            if (cui_icon_button(ui, running ? CUI_ICON_PAUSE : CUI_ICON_PLAY,
                                .size = CUI_SIZE_SM,
                                .icon_size = UV_LUA_ICON_PX, .pad = UV_LUA_ICON_PAD,
                                .radius = UV_LUA_ICON_RADIUS,
                                .tooltip = running ? "停止脚本" : "在串口上运行脚本",
                                .variant = running ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                                .disabled = (!running && s->sel < 0))) {
                uv_lua_run_toggle(p, a);
            }
        }

        if (s->sel < 0) {
            s->info[0] = 0;   /* 没有打开的文件就没有状态行，别让旧读数留在顶栏 */
            cui_text(ui, s->count ? "从左上角选一个脚本"
                                  : "点上方「新建」按钮建一个，或把 .lua 放进 %LOCALAPPDATA%\\CIMTools\\script 后点刷新",
                     .width = CUI_FILL, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        } else {
            /* id 带上相对路径：换文件就是换一套编辑器状态（撤销栈、滚动位置、
             * 光标），否则在 a.lua 里撤销两下会把 b.lua 的内容一起吃掉。子目录里
             * 的同名文件靠路径区分。 */
            char eid[UV_LUA_REL_CAP + 32];
            snprintf(eid, sizeof eid, "uart.lua.edit.%s", s->nodes[s->sel].rel);
            /* 跑起来之后编辑器只读：缓冲里那份就是虚拟机里正在跑的代码，让它接着
             * 改，"看到的"和"跑着的"就成了两个东西（Ctrl+S 还会把改动写盘，更像
             * 已经生效了）。只读开关就是本帧的 running——停止后下一次绘制自动恢复，
             * 不需要另存一份状态。只读模式仍保留选择、复制、查找。 */
            /* 只读的两种来源，任一个成立就不让改：
             *   · running —— 缓冲里那份正是虚拟机编译过的代码，改了就"看到的"
             *     和"跑着的"分家；停止后自动恢复；
             *   · oversize —— 缓冲里只有前 1 MB，这里改完存回去会把原文件截断。
             *     这个标志来自磁盘大小，与运行与否无关，所以**停止后仍然只读**，
             *     直到外部编辑器把文件缩回上限以内（sync 重新载入后清掉）。 */
            bool ro = running || s->oversize;
            cui_code_editor_result r =
                cui_code_editor(ui, eid, s->src, sizeof s->src,
                                .lang = "lua", .height = -1, .size = 12,
                                .tab_size = 4,
                                .read_only = ro,
                                .placeholder = "这个脚本是空的");
            if (r.changed) s->dirty = true;

            /* 快捷键放在编辑器之后：这一帧的输入已经进了缓冲，按 Ctrl+S 存下来
             * 的就是眼前看到的内容。编辑器不吞 Ctrl+S（它只管自己的编辑键），
             * 焦点在正文里也能收到。超容量的文件把这次保存明确拒掉，而不是让
             * 用户以为"按了没反应"。 */
            if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_S)) uv_lua_save(s);

            /* 状态行不画在编辑框下面，只把文本备好：下一帧由顶栏中间那一格显示。
             * 顶栏这一帧已经排过了，读数晚一帧（16 ms）比在正文下面再压一条
             * 灰字（挤高度、和滚动条抢视线）划算。
             *
             * "在跑"要写在读数这一行里：选择器禁用 + 编辑框不吃键，用户第一反应
             * 是"卡住了"，一行字说明白"因为脚本在跑，停了就能改"。
             *
             * 超容量时整行换成只读说明：这时行列读数对他没有意义（改不了），
             * 要说的是"为什么不能改、改完怎么回来"。 */
            if (s->oversize) {
                char human[24];
                uv_lua_fmt_size(s->disk_size, human, sizeof human);
                snprintf(s->info, sizeof s->info,
                         "只读 · 文件 %s 超过 %d KB 编辑上限 · 用外部编辑器修改，存盘后自动刷新",
                         human, UV_LUA_SRC_CAP / 1024);
            } else {
                snprintf(s->info, sizeof s->info, "第 %d 行, 第 %d 列 · %d 行 · %d 字节 · %s",
                         r.line, r.column, r.line_count, r.length,
                         running ? "运行中（只读，停止后可编辑）"
                                 : (s->dirty ? "有未保存的改动（Ctrl+S 保存）" : "已保存"));
            }
        }
    }
}
