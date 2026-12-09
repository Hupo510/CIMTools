/* ============================================================================
 *  uv_tabs.c —— 文档标签条
 * ----------------------------------------------------------------------------
 *  标签条的顺序（tab_order）、选中项与槽位的换算、拖动重排。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

/* ------------------------------------------------------------------------ */
/* 标签条：顺序与选中                                                        */
/* ------------------------------------------------------------------------ */

/* 标签条的顺序（tab_order）里存的是"标签的身份"：
 *      -1        主页（永远有，且只有一份）
 *      0..7      某一路串口的槽位号
 * 把主页也放进顺序表（而不是钉在第一个），是因为标签条允许拖动重排：用户把
 * COM5 拖到主页前面是完全合理的，顺序表不支持的话，控件那边挪了位置、我们这
 * 边没挪，下一帧就会弹回去，选中项还会跟着错一位。
 *
 * 对齐规则：
 *   ① 摘掉已经关掉的槽位（标签上的 x、拔线、换设备都走 uv_port_stop）；
 *   ② 主页缺失时补回第 0 位（首帧就是这个情况）；
 *   ③ 新开的槽位按槽位号顺序补在末尾（打开一路串口就多一个标签，排在最后）。
 * 重建而不只是改，是因为槽位号会被复用：关掉 COM3 再打开 COM5 可能拿到同一个
 * 槽位，老顺序里那个位置必须先被摘掉，否则新标签会"插队"到原来那一位。
 * 用户的拖动重排不动它：顺序在 uv_tab_move 里改，这里只做存在性对齐。 */
void uv_tab_sync(uv_page *p) {
    int n = 0;
    bool home = false;
    for (int i = 0; i < p->tab_count; i++) {
        int s = p->tab_order[i];
        if (s == -1) {
            if (home) continue;
            home = true;
            p->tab_order[n++] = -1;
        } else if (s >= 0 && s < UV_MAX_PORTS && p->slots[s].used) {
            p->tab_order[n++] = s;
        }
    }
    if (!home) {
        /* 首帧（或者主页被谁从表里弄丢了）：补回最前面 */
        for (int i = n; i > 0; i--) p->tab_order[i] = p->tab_order[i - 1];
        p->tab_order[0] = -1;
        n++;
    }
    p->tab_count = n;
    for (int s = 0; s < UV_MAX_PORTS; s++) {
        if (!p->slots[s].used) continue;
        bool have = false;
        for (int i = 0; i < p->tab_count; i++) if (p->tab_order[i] == s) { have = true; break; }
        if (!have && p->tab_count < UV_MAX_PORTS + 1) p->tab_order[p->tab_count++] = s;
    }
}

/* 槽位 / 主页（slot = -1）在标签条上的下标；不在条上返回 -1。 */
int uv_tab_index(const uv_page *p, int slot) {
    for (int i = 0; i < p->tab_count; i++) if (p->tab_order[i] == slot) return i;
    return -1;
}

/* 拖动重排：把 from 处的标签挪到 to 处。选中项不用管——cui_doc_tabs 已经
 * 把"选中项跟随移动"算好写回来了，这里只挪自己的顺序表。 */
void uv_tab_move(uv_page *p, int from, int to) {
    if (from < 0 || to < 0 || from >= p->tab_count || to >= p->tab_count || from == to) return;
    int tmp = p->tab_order[from];
    if (from < to) {
        for (int i = from; i < to; i++) p->tab_order[i] = p->tab_order[i + 1];
    } else {
        for (int i = from; i > to; i--) p->tab_order[i] = p->tab_order[i - 1];
    }
    p->tab_order[to] = tmp;
}
