/* ============================================================================
 *  uv_send_multi.c —— 多条发送
 * ----------------------------------------------------------------------------
 *  指令表（增删、勾选、拖动重排、整表落盘）、按周期轮流发送、设置栏与
 *  第二个页签的界面，以及「删除这一条？」的模态确认框。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

/* 多条发送的指令条从配置里铺回来。一条都没有时给一条空行：空列表加上一个
 * "追加条目"按钮，第一眼看不出这块是干什么的，也点不准。 */
void uv_multi_restore(uv_port *a) {
    const cim_send_multi *m = cim_config_send_multi();
    a->multi_count = 0;
    if (m) {
        int n = m->count;
        if (n < 0) n = 0;
        if (n > UV_MULTI_ITEM_MAX) n = UV_MULTI_ITEM_MAX;
        memcpy(a->multi_items, m->items, sizeof(cim_send_item) * (size_t)n);
        a->multi_count = n;
        if (m->period_ms >= UV_PERIOD_MIN && m->period_ms <= UV_PERIOD_MAX)
            snprintf(a->period, sizeof a->period, "%d", m->period_ms);
    }
    if (a->multi_count == 0) {
        memset(&a->multi_items[0], 0, sizeof a->multi_items[0]);
        a->multi_items[0].enc = UV_ENC_ASCII;
        a->multi_items[0].cr = UV_CR_CRLF;
        a->multi_items[0].on = true;
        a->multi_count = 1;
    }
    for (int i = 0; i < UV_MULTI_ITEM_MAX; i++) a->multi_order[i] = i;
    a->multi_next = 0;
}

/* ── 多条发送的指令表 ────────────────────────────────────────────────────
 * 一条指令 = 一行：文本 + 备注 + 编码 + 追加 + "参与循环"的勾选。表本身就是
 * 显示顺序（0 号在最上面），拖动重排之后整表推回配置。 */

/* 参与循环的条数：勾上了、而且真有内容。空条目勾着也不该占一个发送周期。 */
int uv_multi_checked_count(const uv_port *a) {
    int n = 0;
    for (int i = 0; i < a->multi_count; i++)
        if (a->multi_items[i].on && a->multi_items[i].text[0]) n++;
    return n;
}

/* 第 i 条在"参与循环的那几条"里排第几个（1 起）。不参与返回 0。 */
int uv_multi_ordinal(const uv_port *a, int index) {
    int n = 0;
    for (int i = 0; i <= index && i < a->multi_count; i++)
        if (a->multi_items[i].on && a->multi_items[i].text[0]) n++;
    return (index < a->multi_count && a->multi_items[index].on
            && a->multi_items[index].text[0]) ? n : 0;
}

/* 周期的毫秒数（实现在下面"功能区"那一节；这里先声明，是因为把整表推回配置时
 * 要顺带写周期）。 */
int uv_period_ms(const uv_port *a);

/* 整表推回配置。没变就是一次 memcmp（配置那边自己去抖）。 */
void uv_multi_persist(const uv_port *a) {
    cim_send_multi m;
    memset(&m, 0, sizeof m);
    m.period_ms = uv_period_ms(a);
    int n = a->multi_count;
    if (n < 0) n = 0;
    if (n > UV_MULTI_ITEM_MAX) n = UV_MULTI_ITEM_MAX;
    m.count = n;
    memcpy(m.items, a->multi_items, sizeof(cim_send_item) * (size_t)n);
    cim_config_set_send_multi(&m);
}

/* 拖动结束后把顺序落到条目上。cui_reorder 改的是 multi_order（显示顺序），
 * 搬完之后立刻恢复恒等置换——表的顺序就是显示顺序，只有一份真相，配置和
 * 发送都直接用它。 */
void uv_multi_apply_order(uv_port *a) {
    static cim_send_item tmp[UV_MULTI_ITEM_MAX];
    int n = a->multi_count;
    for (int i = 0; i < n; i++) tmp[i] = a->multi_items[a->multi_order[i]];
    memcpy(a->multi_items, tmp, sizeof(cim_send_item) * (size_t)n);
    for (int i = 0; i < UV_MULTI_ITEM_MAX; i++) a->multi_order[i] = i;
    a->multi_next = 0;                 /* 顺序变了，循环从头开始，别接着旧下标 */
    a->multi_edit = -1;
    a->multi_dirty = false;
}

/* 追加一条到最上面：刚加的这条通常就是要马上填的那条，放在顶端不用翻。
 * 勾选默认打开（用户点"追加条目"就是想发它），编码 ASCII、追加 CRLF 与单条
 * 面板的默认一致。 */
void uv_multi_add(uv_port *a) {
    if (a->multi_count >= UV_MULTI_ITEM_MAX) {
        uv_note(a, "最多 %d 条指令", UV_MULTI_ITEM_MAX);
        return;
    }
    memmove(&a->multi_items[1], &a->multi_items[0],
            sizeof(cim_send_item) * (size_t)a->multi_count);
    memset(&a->multi_items[0], 0, sizeof a->multi_items[0]);
    a->multi_items[0].enc = UV_ENC_ASCII;
    a->multi_items[0].cr = UV_CR_CRLF;
    a->multi_items[0].on = true;
    a->multi_count++;
    for (int i = 0; i < UV_MULTI_ITEM_MAX; i++) a->multi_order[i] = i;
    a->multi_next = 0;
    a->multi_edit = -1;
    a->multi_dirty = false;
    uv_multi_persist(a);
    uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "追加一条指令（共 %d 条）", a->multi_count);
}

void uv_multi_remove(uv_port *a, int index) {
    if (index < 0 || index >= a->multi_count) return;
    /* 删之前把被删的那条说清楚：只剩序号的话，事后根本不知道删掉的是哪条指令。 */
    char what[128], text[96];
    uv_evt_text(a->multi_items[index].text, text, sizeof text);
    if (a->multi_items[index].note[0])
        snprintf(what, sizeof what, "「%s」", a->multi_items[index].note);
    else
        snprintf(what, sizeof what, "「%s」", text[0] ? text : "空条目");
    memmove(&a->multi_items[index], &a->multi_items[index + 1],
            sizeof(cim_send_item) * (size_t)(a->multi_count - index - 1));
    a->multi_count--;
    memset(&a->multi_items[a->multi_count], 0, sizeof a->multi_items[0]);
    for (int i = 0; i < UV_MULTI_ITEM_MAX; i++) a->multi_order[i] = i;
    if (a->multi_next > index) a->multi_next--;
    if (a->multi_next >= a->multi_count) a->multi_next = 0;
    a->multi_edit = -1;
    a->multi_dirty = false;
    uv_multi_persist(a);
    uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "删除第 %d 条 %s（剩 %d 条）", index + 1, what,
           a->multi_count);
}

/* 发第 index 条。反馈里的注脚优先用备注（"已发送 7 B（复位）"比"第 3 条"
 * 好认），没写备注才退回序号。auto_tick 的含义见 uv_send_ex。 */
bool uv_send_multi_item(uv_page *p, uv_port *a, int index, bool auto_tick) {
    if (index < 0 || index >= a->multi_count) return false;
    const cim_send_item *it = &a->multi_items[index];
    char label[80];
    if (it->note[0]) snprintf(label, sizeof label, "%s", it->note);
    else             snprintf(label, sizeof label, "第 %d 条", index + 1);
    return uv_send_ex(p, a, it->text, it->enc, it->cr, label, auto_tick);
}

/* 多条发送 · 循环：每次只发下一条"勾着的、有内容的"，轮到谁由 multi_next
 * 记着。返回这一条是否真的写出去了——没写出去（编码错、空条目、写失败）就该
 * 把循环停掉。 */
bool uv_send_multi_next(uv_page *p, uv_port *a) {
    int total = a->multi_count;
    if (total <= 0) return false;
    if (a->multi_next < 0 || a->multi_next >= total) a->multi_next = 0;
    for (int step = 0; step < total; step++) {
        int i = (a->multi_next + step) % total;
        const cim_send_item *it = &a->multi_items[i];
        if (!it->on || !it->text[0]) continue;
        bool ok = uv_send_multi_item(p, a, i, true);
        a->multi_next = (i + 1) % total;
        return ok;
    }
    return false;
}

/* 指令条的尺寸。一行里塞了七个控件，任何一处留白都会被放大成"空"：行内间距 4、
 * 行间 3、上下 2、左右 6/4——比组件默认（10/6/10/14/8）紧一档。一行 30 点高
 * （24 点控件 + 上下各 2 点 + 边框），加上行间 3 点，四条才占 130 点。 */
#define UV_MULTI_GAP      4.0f
#define UV_MULTI_ROW_GAP  3.0f
#define UV_MULTI_PAD_Y    2.0f
#define UV_MULTI_PAD_L    6.0f
#define UV_MULTI_PAD_R    4.0f
/* 备注列宽：**按文字量算**，不是固定值。空的时候只留"备注"两个字加内边距那么宽
 * （40 点）——它现在是一段灰字、没有底色，撑到 72 会在右边空出一大截，看着像
 * 和后面的下拉断开了。有字之后按文字自己长，上限 300 点：备注字段本身只有 64
 * 字节，21 个汉字约 280 点，到这儿都能整句显示；再长就省略号（那已经是段落了）。 */
#define UV_MULTI_NOTE_MIN_W  40.0f
#define UV_MULTI_NOTE_MAX_W  300.0f
/* 备注的字号与左右内边距。字号要和行内其它控件一致（12），内边距比输入框的 6
 * 略窄——它是一段说明文字，不该像字段那样缩进。 */
#define UV_MULTI_NOTE_SIZE   12.0f
#define UV_MULTI_NOTE_PAD    5.0f
/* 量出来的宽度多留 4 点：光标停在末尾时那一竖要有地方站，不然最后一笔会被框沿
 * 压住；字体 hinting 也可能让实测宽度比排版宽度差一点点。 */
#define UV_MULTI_NOTE_EXTRA  4.0f
/* 这一行控件的圆角：和同排的紧凑下拉（6）齐平。默认的 10 在 24 点高的控件上
 * 就是半个胶囊，一排里几个胶囊连着看很像一整条。 */
#define UV_MULTI_RADIUS      6.0f

const char *const k_enc_items[] = { "ASCII", "HEX", "ESC" };

/* 备注的宽度：静息态与编辑态用**同一个**公式算——文字宽 + 左右内边距 + 光标位，
 * 夹在 72..300 之间。两态宽度必须一样，否则点进编辑的那一帧整行都会挪一下
 * （备注变宽 → 撑开的指令输入框被压窄 → 后面的下拉全跟着动）。空的时候按占位
 * 文字"备注"量，保证还有一块能点的地方面。 */
float uv_multi_note_width(cui_ctx *ui, const char *note) {
    const char *t = (note && note[0]) ? note : "备注";
    cui_text_metrics m = cui_measure_text(ui, CUI_FONT_MEDIUM,
                                          UV_MULTI_NOTE_SIZE * cui_dpi_scale(ui), t, -1);
    float w = m.width + UV_MULTI_NOTE_PAD * 2.0f + UV_MULTI_NOTE_EXTRA;
    if (w < UV_MULTI_NOTE_MIN_W) w = UV_MULTI_NOTE_MIN_W;
    if (w > UV_MULTI_NOTE_MAX_W) w = UV_MULTI_NOTE_MAX_W;
    return w;
}

/* 一条指令条。pos 是**显示位置**，条目下标从 multi_order 里取——拖动过程中两者
 * 不同；按 pos 建行、按 order 取内容，cui_reorder 才认得出被拖的是哪一条。 */
void uv_multi_row(cui_ctx *ui, uv_page *p, uv_port *a, int pos, bool live) {
    int idx = a->multi_order[pos];
    if (idx < 0 || idx >= a->multi_count) return;
    cim_send_item *it = &a->multi_items[idx];
    char id[64];

    cui_reorder_item(ui, pos) {
        /* ① 勾选：只画方框不写字——这一列回答的是"这条参不参与自动循环发送"，
         * 标题已经在下面的设置栏里说过了，行里再写一遍就是七列文字挤一行。 */
        bool on = it->on;
        if (cui_checkbox(ui, "", &on, .gap = 0)) {
            it->on = on;
            uv_multi_persist(a);
        }
        cui_tooltip(ui, "勾选：自动循环发送时发这一条");

        /* ② 指令文本。撑开吃剩下的宽度，等宽字体——十六进制串按列对齐才好核对。
         * quiet：静息态就是一行字，聚焦时才长出边框。一行里还有备注、两个下拉、
         * 两个按钮，每个都挂一块常亮的方框，整行会变成一张表格。 */
        snprintf(id, sizeof id, "uart.multi.text.%d.%d", a->slot, idx);
        cui_id fid = cui_make_id(ui, id);
        int r = cui_input(ui, id, it->text, sizeof it->text,
                          .size = CUI_SIZE_SM, .height = UV_ROW_CTRL_H,
                          .width = CUI_GROW(1), .font = CUI_FONT_MONO,
                          .pad_x = 6, .radius = UV_MULTI_RADIUS, .quiet = true,
                          .placeholder = "待发送的指令");
        bool focused = cui_focused_id(ui) == fid;
        if (r & CUI_SUBMITTED) {
            /* 回车 = 确认这一条：立刻落盘，光标留在原地可以接着改 */
            a->multi_dirty = false;
            a->multi_edit = idx;
            uv_multi_persist(a);
        } else if (r & CUI_CHANGED) {
            /* 边打边改的只是缓冲；落盘等回车或失焦（下一条分支） */
            a->multi_dirty = true;
            a->multi_edit = idx;
        }
        /* 焦点刚离开上一条、或者刚点到这一条：上一条还没落盘的改动趁现在写掉。
         * 缓冲就是表本身，所以整表写一次不会漏——但要**只在离开的那一刻**写，
         * 不然每敲一个字都落一次盘（见 appconfig 的去抖说明）。 */
        if (focused) {
            if (a->multi_edit != idx && a->multi_dirty) {
                uv_multi_persist(a);
                a->multi_dirty = false;
            }
            a->multi_edit = idx;
        } else if (a->multi_edit == idx && a->multi_dirty) {
            uv_multi_persist(a);
            a->multi_dirty = false;
        }
        /* ③ 备注：一个自绘的"文本 ↔ 输入框"。静息态就是一段灰字（没有底色、
         * 没有边框、没有铅笔图标），点一下才变成带边框的字段，回车或点别处保存。
         * 宽度按文字量算好、显式传给组件：进出编辑态都不变，整行不会因为"点进去
         * 了"而抖一下。boxed 让内边距画在框里，不与左右相邻的控件重叠。
         * 颜色用 TEXT_SECONDARY：它是"说明"，比指令正文轻一档，又比 placeholder
         * 重；传令牌而不是实色，换主题时自己会跟着变。 */

        /* 指令与备注之间一条竖虚线。两段都是没有框的字，中间不划线就是一句话
         * 读到底，看不出"发什么"到"为什么发"的分界。
         * 颜色跟指令条自己的边框一个色（CUI_COLOR_BORDER，`cui_reorder` 的行壳
         * 用的也是它）：这条线属于"这一行的结构"，不该比行框更显眼。
         * 3 实 3 虚、两端各内缩 4 点：24 点高的行缩完剩 16 点，正好 3 段；线宽在
         * 组件里按物理像素算（1 像素，不随 DPI 变粗），不会糊成两列。 */
        cui_separator_dashed(ui, CUI_COLOR_BORDER, 3.0f, 3.0f, 4.0f);
        snprintf(id, sizeof id, "uart.multi.note.%d.%d", a->slot, idx);
        if (cui_inline_edit(ui, id, it->note, sizeof it->note,
                            .size = UV_MULTI_NOTE_SIZE,
                            .width = CUI_PX(uv_multi_note_width(ui, it->note)),
                            .radius = UV_MULTI_RADIUS, .boxed = true, .plain = true,
                            .height = UV_ROW_CTRL_H, .color = CUI_COLOR_TEXT_SECONDARY,
                            .placeholder = "备注") & CUI_CHANGED)
            uv_multi_persist(a);

        /* ④ 编码格式。三条指令可以各用各的：一条 ASCII、一条 HEX、一条带转义，
         * 这正是这一页比单条发送强的地方。 */
        snprintf(id, sizeof id, "uart.multi.enc.%d.%d", a->slot, idx);
        int enc = it->enc;
        if (cui_compact_select(ui, id, k_enc_items, UV_ENC_COUNT, &enc,
                               .height = UV_ROW_CTRL_H, .borderless = true,
                               .tooltip = "这条指令的编码：ASCII 原样发、HEX 按十六进制字节、ESC 解转义")) {
            it->enc = enc;
            uv_multi_persist(a);
        }

        /* ⑤ 末尾追加的换行 */
        snprintf(id, sizeof id, "uart.multi.cr.%d.%d", a->slot, idx);
        int cr = it->cr;
        if (cui_compact_select(ui, id, k_cr_items, UV_CR_COUNT, &cr,
                               .height = UV_ROW_CTRL_H, .borderless = true,
                               .tooltip = "发送内容末尾追加的换行方式")) {
            it->cr = cr;
            uv_multi_persist(a);
        }

        /* ⑥ 单独发这一条 */
        if (cui_status_button(ui, "发送", CUI_STATUS_IDLE,
                              .icon = CUI_CODICON_SEND,
                              .variant = CUI_BUTTON_GHOST,
                              .size = CUI_SIZE_SM,
                              .height = UV_ROW_CTRL_H,
                              .busy_label = "发送",
                              .disabled = !live))
            uv_send_multi_item(p, a, idx, false);

        /* ⑦ 删除：弹确认框。真正的删除在页那一层做——模态浮层不该被功能区
         * 这个裁剪盒切掉（见 uv_multi_delete_dialog）。 */
        if (cui_icon_button(ui, CUI_ICON_TRASH_2,
                            .size = CUI_SIZE_SM,
                            .pad = 2,
                            .tooltip = "删除这条指令（会先问一次）")) {
            p->multi_del_open = true;
            p->multi_del_slot = a->slot;
            p->multi_del_at = idx;
        }
    }
}

/* 列表：可滚动 + 可拖动重排。行数超过面板高度时靠滚轮看下面的条目，拖拽只在
 * 可见范围内生效——和侧栏、设置页里的可重排列表是同一套手感。 */
void uv_multi_list(cui_ctx *ui, uv_page *p, uv_port *a, bool live) {
    char sid[48];
    snprintf(sid, sizeof sid, "uart.multi.list.%d", a->slot);
    char oid[48];
    snprintf(oid, sizeof oid, "uart.multi.order.%d", a->slot);
    cui_scroll(ui, .id = sid, .width = CUI_FILL, .height = CUI_GROW(1),
               .pad = 0, .gap = 0) {
        cui_reorder_opts ro;
        memset(&ro, 0, sizeof ro);
        ro.gap = UV_MULTI_GAP;
        ro.row_gap = UV_MULTI_ROW_GAP;
        ro.pad = UV_MULTI_PAD_Y;
        ro.pad_left = UV_MULTI_PAD_L;
        ro.pad_right = UV_MULTI_PAD_R;
        cui_reorder_begin_ex(ui, oid, a->multi_order, a->multi_count, &ro);
        for (int i = 0; i < a->multi_count; i++) uv_multi_row(ui, p, a, i, live);
        if (cui_reorder_end(ui)) {
            uv_multi_apply_order(a);
            uv_multi_persist(a);
            uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "拖动调整指令顺序（%d 条）", a->multi_count);
        }
    }
}

/* 设置栏：固定在列表下面（不跟着滚），说的都是"怎么循环发"。
 * 左边开关与周期、中间撑开的读数、右边追加条目——与单条发送那一行同一个排法。 */
void uv_multi_settings(cui_ctx *ui, uv_page *p, uv_port *a, bool live) {
    char pid[48], tx[64], pos[64];
    snprintf(pid, sizeof pid, "uart.send.period.%d", a->slot);

    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
            .align = CUI_ALIGN_CENTER) {
        /* 自动循环发送：每个周期发下一条勾选的指令，走到末尾绕回第一条。
         * 与单条那边的定时发送同一套规矩：周期越界就勾不上去，跑起来之后周期
         * 锁住。一条勾选的都没有也勾不上去——开了也只是每个周期报一次错。 */
        bool cyc = a->multi_cycle;
        if (cui_checkbox(ui, "自动循环发送", &cyc, .disabled = !live,
                         .gap = UV_CHECK_GAP, .description = NULL)) {
            int n = uv_multi_checked_count(a);
            if (cyc && n <= 0) {
                uv_note(a, "没有勾选可发的指令");
                cui_toast(ui, "没有勾选可发的指令",
                          .description = "先在左侧勾选要循环发送的条目",
                          .tone = CUI_TONE_DANGER, .duration = 3);
            } else if (cyc && !uv_period_accept(p, a)) {
                /* 周期不合法：保持停止 */
            } else {
                a->multi_cycle = cyc;
                a->next_multi_tick = cyc ? 1 : 0;
                if (cyc) a->multi_next = 0;
                uv_note(a, cyc ? "开始循环发送：%d ms（%d 条）" : "已停止循环发送",
                        uv_period_ms(a), n);
                if (cyc)
                    uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "开始循环发送：%d ms（%d 条参与）",
                           uv_period_ms(a), n);
                else
                    uv_evt(a, UV_LVL_INFO, UV_CAT_SEND, "停止循环发送");
            }
        }
        int pr = cui_input(ui, pid, a->period, sizeof a->period,
                           .suffix = "ms", .size = CUI_SIZE_SM, .width = CUI_PX(74),
                           .height = UV_ROW_CTRL_H, .digits_only = true, .pad_x = 6,
                           .read_only = a->multi_cycle);
        if ((pr & CUI_SUBMITTED) && !a->multi_cycle) uv_period_accept(p, a);
        cui_tooltip(ui, "自动循环发送的周期：10 – 600000 毫秒（只能是数字，循环中不可改）");
        /* 周期只有一个整数，逐帧写它不会带来文本那种"半个词"的问题 */
        cim_config_set_send_period(uv_period_ms(a));

        cui_separator(ui);

        /* Tx 与反馈：撑开并整组居中，两边的控件各靠各的边，读数落在中间那段空白里，
         * 不会因为左右长短不同而左右跳。循环跑着的时候前面多一格进度。 */
        cui_row(ui, .width = CUI_GROW(1), .height = CUI_FIT, .gap = 8,
                .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            int n = uv_multi_checked_count(a);
            if (a->multi_cycle && n > 0) {
                int at = (a->multi_next >= 0 && a->multi_next < a->multi_count)
                             ? a->multi_next : 0;
                int ord = uv_multi_ordinal(a, at);
                snprintf(pos, sizeof pos, "第 %d/%d 条", ord > 0 ? ord : 1, n);
                cui_text(ui, pos, .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "·", .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_MUTED);
            }
            snprintf(tx, sizeof tx, "Tx:%llu B", a->tx_total);
            cui_text(ui, tx, .size = 12, .nowrap = true, .tabular = true,
                     .color = CUI_COLOR_TEXT_SECONDARY);
            if (uv_note_shown(a)) {
                cui_text(ui, "·", .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_MUTED);
                cui_text(ui, a->io_note, .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_SECONDARY);
            }
        }

        /* 追加条目：加到最上面（刚加的这条通常就是要马上填的），见 uv_multi_add。
         * 高度压到 24，和单条发送那颗"发送"按钮一样高——同一块面板的两条设置栏，
         * 按钮不该一个 30 一个 24。 */
        if (cui_button(ui, "追加条目", .variant = CUI_BUTTON_SECONDARY,
                       .size = CUI_SIZE_SM, .icon = CUI_ICON_PLUS,
                       .height = UV_SEND_BTN_H,
                       .tooltip = "在最上面加一条指令"))
            uv_multi_add(a);
    }
}

/* 多条发送：上面是可重排的指令条，下面一行固定的设置栏。 */
void uv_draw_multi_send(cui_ctx *ui, uv_page *p, uv_port *a) {
    bool live = a->serial != NULL;
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 4) {
        uv_multi_list(ui, p, a, live);
        uv_multi_settings(ui, p, a, live);
    }
}

/* 多条发送的"删除这一条？"确认框。画在页这一层：它是模态浮层，不该被功能区那个
 * 裁剪盒切掉（列表在 cui_scroll 里，裁剪更狠），而且必须压在所有面板之上。
 * 删除是破坏性的、又没有撤销，所以一律先问一次——这是这一页唯一会丢数据的动作。 */
void uv_multi_delete_dialog(cui_ctx *ui, uv_page *p) {
    if (!p->multi_del_open) return;
    if (p->multi_del_slot < 0 || p->multi_del_slot >= UV_MAX_PORTS) {
        p->multi_del_open = false;
        return;
    }
    uv_port *a = &p->slots[p->multi_del_slot];
    /* 描述里带上那条指令本身：一屏七八条长得很像，只说"这条"没法确认删的是哪条。
     * 备注优先（用户写备注就是为了认它），没有就退回指令文本。 */
    const char *what = "这条指令";
    if (p->multi_del_at >= 0 && p->multi_del_at < a->multi_count) {
        const cim_send_item *it = &a->multi_items[p->multi_del_at];
        if (it->note[0]) what = it->note;
        else if (it->text[0]) what = it->text;
    }
    char desc[200];
    snprintf(desc, sizeof desc, "「%.70s」将从列表里移除，不能撤销。", what);
    uv_utf8_clip(desc);
    cui_dialog(ui, "删除这条指令？", &p->multi_del_open,
               .description = desc, .width = 400) {
        cui_dialog_footer(ui) {
            if (cui_button(ui, "取消")) p->multi_del_open = false;
            if (cui_button(ui, "删除", .variant = CUI_BUTTON_DANGER)) {
                uv_multi_remove(a, p->multi_del_at);
                p->multi_del_open = false;
                p->multi_del_at = -1;
            }
        }
    }
}
