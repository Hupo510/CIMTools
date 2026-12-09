/* ============================================================================
 *  uv_common.c —— 页面内的小工具
 * ----------------------------------------------------------------------------
 *  状态栏消息、发送反馈、字节数格式化、资源管理器定位、槽位查找这些
 *  零散但要处处可用的小函数。它们不拥有状态，只读写 uv_page / uv_port。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

/* 状态栏第一格的那句话。slot 记下它说的是哪一路串口：切到别的面板时
 * 这条消息就不该再显示，否则会看着像面板配错了设备。
 * msg_until 给出它的寿命：这类消息是"刚才那一下"的反馈，几秒后自己退场，
 * 状态栏不会永远停在上一句旧话上。 */
#define UV_MSG_MS 4000u
/* 发送反馈在 Tx 后面显示多久。比状态栏那句短一点：它是"刚发了一条"的确认，
 * 连着发时会被下一条盖掉，不需要留满 4 秒。 */
#define UV_NOTE_MS 3600u
void uv_msg_at(uv_page *p, int slot, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->message, sizeof p->message, fmt, ap);
    va_end(ap);
    p->msg_slot = slot;
    p->msg_until = GetTickCount64() + UV_MSG_MS;
}

void uv_msg(uv_page *p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->message, sizeof p->message, fmt, ap);
    va_end(ap);
    p->msg_slot = -1;
    p->msg_until = GetTickCount64() + UV_MSG_MS;
}

/* 这一路的发送反馈（成功、失败、内容为空、编码报错…）。显示在功能面板的 Tx
 * 后面，几秒后退场——见 uv_port::io_note。
 *
 * 为什么不上状态栏：状态栏说的是"设备/窗口怎么了"（打开、断开、切换参数），
 * 全窗口共用一条；发送是**这一路**的动作，一个窗口能同时开好几路，混进公共
 * 那条之后，切个页签就分不清是谁发的了。 */
void uv_note(uv_port *a, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->io_note, sizeof a->io_note, fmt, ap);
    va_end(ap);
    a->io_note_until = GetTickCount64() + UV_NOTE_MS;
}

/* 这条反馈还在不在保质期内。到期由 tick 清空并预约一次重绘（见 uartview_page_tick），
 * 所以绘制这一侧只读、不改状态。 */
bool uv_note_shown(const uv_port *a) {
    return a->io_note[0] && GetTickCount64() < a->io_note_until;
}

void uv_fmt_bytes(unsigned long long v, char *out, size_t cap) {
    if (v < 1024ull) snprintf(out, cap, "%llu B", v);
    else if (v < 1024ull * 1024ull) snprintf(out, cap, "%.1f KB", (double)v / 1024.0);
    else snprintf(out, cap, "%.1f MB", (double)v / (1024.0 * 1024.0));
}

void uv_fmt_count(unsigned long long v, char *out, size_t cap) {
    if (v < 1000ull) snprintf(out, cap, "%llu", v);
    else if (v < 1000000ull) snprintf(out, cap, "%.1f K", (double)v / 1000.0);
    else snprintf(out, cap, "%.1f M", (double)v / 1000000.0);
}

/* 两个字节数用**同一个单位**写出来（"1.2/45.6 MB"）。单位按较大的那个定：
 * 状态栏这一格的用途就是对比"落盘了多少 / 日志有多长"，左右不同单位就没法看。 */
void uv_fmt_bytes_pair(unsigned long long a, unsigned long long b, char *out, size_t cap) {
    static const char *const units[] = { "B", "KB", "MB", "GB", "TB" };
    unsigned long long big = a > b ? a : b;
    int u = 0;
    while (big >= 1024ull && u < (int)(sizeof units / sizeof units[0]) - 1) { big /= 1024ull; u++; }
    if (u == 0) {
        snprintf(out, cap, "%llu/%llu B", a, b);   /* 小到几百字节时小数点没有意义 */
    } else {
        double scale = (double)(1ull << (10 * u));
        snprintf(out, cap, "%.1f/%.1f %s", (double)a / scale, (double)b / scale, units[u]);
    }
}

/* 在资源管理器中定位一个文件：打开它所在目录并选中它。
 * 文件已经不在了（还没收到字节就被清掉、被移走）就退化成只打开目录——
 * 点了没反应是最糟的反馈，尤其在这种"数据到底存哪了"的场景里。 */
void uv_reveal_path(const wchar_t *path) {
    if (!path || !path[0]) return;
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
        wchar_t args[1200];
        args[0] = 0;
        args[sizeof args / sizeof args[0] - 1] = 0;
        if (_snwprintf(args, sizeof args / sizeof args[0], L"/select,\"%ls\"", path) > 0) {
            ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
            return;
        }
    }
    wchar_t dir[1024];
    size_t n = 0;
    while (path[n] && n + 1 < sizeof dir / sizeof dir[0]) { dir[n] = path[n]; n++; }
    dir[n] = 0;
    while (n && dir[n - 1] != L'\\') n--;
    if (n) dir[n - 1] = 0;
    ShellExecuteW(NULL, L"open", n ? dir : path, NULL, NULL, SW_SHOWNORMAL);
}

int uv_open_count(const uv_page *p) {
    int n = 0;
    for (int i = 0; i < UV_MAX_PORTS; i++) if (p->slots[i].used) n++;
    return n;
}

uv_port *uv_active_port(uv_page *p) {
    if (p->active_slot < 0 || p->active_slot >= UV_MAX_PORTS) return NULL;
    uv_port *a = &p->slots[p->active_slot];
    return a->used ? a : NULL;
}

int uv_find_slot(const uv_page *p, const char *name) {
    for (int i = 0; i < UV_MAX_PORTS; i++)
        if (p->slots[i].used && !strcmp(p->slots[i].name, name)) return i;
    return -1;
}

int uv_find_port_name(const uv_page *p, const char *name) {
    if (!p->ports || !name || !name[0]) return -1;
    for (size_t i = 0; i < p->ports->length; i++)
        if (p->ports->items[i] && p->ports->items[i]->port_name &&
            !strcmp(p->ports->items[i]->port_name, name))
            return (int)i;
    return -1;
}
