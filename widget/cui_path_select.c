/*
 * cui_path_select 的实现：一张"当前文件"的胶囊 + 一张脚本列表。
 *
 * 皮照 cui_path_bar 抄
 * -------------------
 * 胶囊的构成是 path_bar 的当前段：SURFACE 底、1 点边（悬停略深、展开转强调色）、
 * 圆角取 CUI__R_CONTROL、内边距 9/6、图标 15 点、名字中字重、右端箭头随展开翻转
 * 180°。这几项数值不是随手写的——它们决定这一条能不能和紧邻的按钮、输入框站成一
 * 排，改一处就得连累顶栏的对齐，所以原样沿用。
 *
 * 列表用 tree_table 而不是自己画行
 * -----------------------------
 * 自己的行列表要重新实现：滚动、键盘上下、Home/End、按首字母跳转、选中态、行截断
 * 与气泡。cui_tree_table 全都给了（它建在 data_grid 上），代价只是必须提供一棵
 * 单层树、一个列定义。单层树的连接方式很固定：parent = -1、first_child = -1、
 * next_sibling = 下一项。
 *
 * 选中即收起
 * ----------
 * 列表是"选择器"不是"浏览器"：单击一行就定下来并关掉，不需要双击。tree_table 的
 * 单击只改选择、双击/Enter 才 activate，所以两条路都接：
 *   · ev.activated      — 双击或 Enter
 *   · ev.selection_changed — 单击换了行
 * 只点当前那一行不会产生 selection_changed（它本来就选中着），这一格留给"再点一次
 * 触发器收起"，不额外造一个"点了同一项"的事件。
 *
 * 键盘
 * ----
 * 打开的那一帧把焦点交给表格（ttid），上下键、Home/End、首字母都直接用 table 自己
 * 的实现；收起后把焦点还给触发器，Tab 序列不会断在一个已经消失的节点上。Esc 与
 * "点外面"由浮层负责（cui__popup_begin 里统一处理），这里不重复判定。
 */
#include "cui_path_select.h"
#include "cui_internal.h"

/* 触发器：路径栏当前段的同一组数值。 */
#define CUI__PS_PAD_L    9.0f
#define CUI__PS_PAD_R    6.0f
#define CUI__PS_GAP      6.0f
#define CUI__PS_ICON     15.0f
#define CUI__PS_CHEV     10.0f

/* 列表：4 点内边距与 6 点间距跟菜单浮层一致；宽度给一个下限，否则短文件名会让
 * 列表窄到贴住文字；上限防止某个超长名字把浮层撑到窗口外。 */
#define CUI__PS_PAD       4.0f
#define CUI__PS_GAP_POP   6.0f
#define CUI__PS_ROW_H    28.0f
#define CUI__PS_LIST_MAX 320.0f
#define CUI__PS_LIST_MIN_H 120.0f   /* data_grid 的最小声（同 cui_grid.c 的 on->min_h） */
#define CUI__PS_LIST_MIN_W 220.0f
#define CUI__PS_LIST_MAX_W 560.0f

/* data_grid 的表头固定 40 点（cui_grid.c 的 CUI__GRID_HEAD），列表高度要把它算进
 * 去，否则最后一行会被裁掉半截。这个常量没有对外暴露，改动 grid 时这里要跟着改。 */
#define CUI__PS_HEAD     40.0f

typedef struct {
    float hover, focus, open;
    int cursor;          /* tree_table 的键盘游标（传入传出） */
    bool want_focus;     /* 刚展开：这一帧把键盘交给列表 */
    uint64_t last_frame; /* 上一帧画过（判"是否还在视图里"，见下） */
} cui__ps_state;

cui_path_select_result cui_path_select_ex(cui_ctx *ui, const char *id_str,
                                          const char *const *items, int count,
                                          int *index, const cui_path_select_opts *o) {
    cui_path_select_result res;
    memset(&res, 0, sizeof res);
    res.picked = -1;
    cui_path_select_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!items || count < 0) count = 0;

    cui_id id = cui_make_id(ui, id_str);
    /* 与 cui_select / path_bar 用不同的常量，避免同一个调用点里两种控件的浮层撞 id */
    cui_id pid = id ^ 0x5E1Au;
    cui__ps_state *st = cui_state(ui, id, sizeof *st);
    bool disabled = o->disabled || cui_is_disabled(ui);
    bool has = count > 0 && *index >= 0 && *index < count;
    const char *shown = has ? items[*index]
                            : (o->placeholder && *o->placeholder ? o->placeholder : "选择文件");
    const char *icon = has && o->icons ? o->icons[*index] : o->icon;
    if (!icon) icon = CUI_CODICON_FILE_CODE;

    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    cui_pop_disabled(ui);

    cui_popup *p = cui__popup_get(ui, pid, true);
    /* 不画的那一帧就没人调 popup_begin，浮层的"点外面 / Esc"收尾也就不会跑：切走
     * 页签、把面板收起来，再回来时列表会"凭记忆"仍然开着。按帧号判一次——中间断过
     * 帧就说明它刚才不在视图里，收掉。 */
    if (st->last_frame && ui->frame > st->last_frame + 1 && p->open) cui__popup_set(ui, pid, false);
    st->last_frame = ui->frame;
    bool open = p && p->open;
    /* 在已展开的列表上按 Enter 是给列表的：这里不再收一次 */
    if (!disabled && count > 0 && r.clicked && p && !(open && r.keyboard_activate)) {
        cui__popup_set(ui, pid, !open);
        p->at_mouse = false;
        res.toggled = true;
        if (!open) st->want_focus = true;
        open = !open;
    }
    /* 焦点在触发器上按上下键直接展开，和 select 一致 */
    if (!disabled && count > 0 && p && !p->open && r.focus_visible &&
        (cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_UP))) {
        cui__popup_set(ui, pid, true);
        st->want_focus = true;
        open = true;
        ui->kpressed[CUI_KEY_DOWN] = ui->kpressed[CUI_KEY_UP] = 0;   /* 该键用于展开，不再移动 */
    }

    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &st->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
    cui__tween(ui, &st->open, p && p->open ? 1.0f : 0.0f, CUI__T_HOVER);

    /* ── 触发器：path_bar 的当前段 ── */
    float h = cui__control_height(ui, o->size);
    int bar = cui__node_new(ui, id);
    cui_node *bn = &ui->nodes[bar];
    bn->dir = CUI_ROW;
    bn->align = CUI_ALIGN_CENTER;
    bn->gap = CUI__PS_GAP;
    bn->h = CUI_PX(h);
    bn->w = o->width.kind ? o->width : CUI_FILL;
    bn->min_w = 0;
    bn->pad[3] = CUI__PS_PAD_L;
    bn->pad[1] = CUI__PS_PAD_R;
    bn->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
    bn->bg = CUI_C(ui, SURFACE);
    bn->border = 1;
    bn->border_color = cui_mix(cui__quiet_edge(ui, st->hover), cui__edge_on(ui), st->open);
    bn->opacity = disabled ? CUI__DISABLED : 1.0f;
    bn->flags |= CUI_NF_CLIP;
    cui__mark_interactive(ui, bar, CUI_IF_FOCUSABLE);
    if (r.hovered && !disabled) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, bar);
    cui__icon_node(ui, icon, CUI__PS_ICON, CUI_C(ui, TEXT_SECONDARY));
    int tn = cui__text_node(ui, shown, cui__display_len(shown),
                            has ? CUI_FONT_MEDIUM : CUI_FONT_BODY,
                            cui__fs(ui, ui->theme.text_body),
                            has ? CUI_C(ui, FOREGROUND) : CUI_C(ui, TEXT_MUTED), false);
    ui->nodes[tn].line_height = 1.25f;
    ui->nodes[tn].w = CUI_FILL;            /* 名字长了在胶囊里截断，不撑开顶栏 */
    cui__chevron_node(ui, st->open * CUI_PI, CUI__PS_CHEV, CUI_C(ui, TEXT_MUTED));
    cui__close(ui);
    cui__focus_ring(ui, bar, st->focus);
    ui->last_id = id;

    res.open = p && p->open;
    if (count == 0) return res;

    /* ── 列表：一张单层的 tree_table ── */
    float row_h = o->row_height > 0 ? o->row_height : CUI__PS_ROW_H;
    float max_h = o->list_height > 0 ? o->list_height : CUI__PS_LIST_MAX;
    /* data_grid 自身有 120 点最小高（cui_grid.c 的 on->min_h）：两项以内算出来 96 点，
     * 实际还是画 120 —— 这里先把这笔账算平，免得下次又为"算 96 画出 128"查一遍。
     * 表头 40 + 行数 × 行高，再夹到 [120, max_h]。 */
    float list_h = CUI_MIN(CUI_MAX(CUI__PS_HEAD + (float)count * row_h, CUI__PS_LIST_MIN_H), max_h);
    float list_w;
    if (o->list_width > 0) {
        list_w = o->list_width;
    } else {
        float prev_w = cui__has_prev_rect(ui, id) ? cui__prev_rect(ui, id).w : 0;
        list_w = prev_w > 0 ? prev_w : CUI__PS_LIST_MIN_W;
    }
    list_w = cui__clampf(list_w, CUI__PS_LIST_MIN_W, CUI__PS_LIST_MAX_W);

    /* 表格的 id 在浮层的 id 作用域里算，这里先算出来，收起时好把焦点还回去 */
    cui_push_id_int(ui, (int)pid);
    cui_id ttid = cui_make_id(ui, "list");
    cui_pop_id(ui);

    if (cui__popup_begin(ui, pid, id, CUI_PLACE_BOTTOM_START, list_w,
                         CUI__PS_PAD, CUI__PS_GAP_POP, false)) {
        /* 展开的那一帧把键盘交给列表：上下键、Home/End、首字母跳转都归 tree_table。
         * 游标从当前项起步，方向键才算"从哪儿接着走"。 */
        if (st->want_focus) {
            st->want_focus = false;
            st->cursor = has ? *index : 0;
            ui->focus = ttid;
        }
        if (st->cursor < -1 || st->cursor >= count) st->cursor = *index;

        /* 单层树：一项一个节点，兄弟链按顺序连起来。flags 每帧按 *index 重铺，
         * 表格会在 end 时把它自己的选择写回这份数组。 */
        cui_tree_node *nodes = cui__frame_alloc(ui, sizeof(cui_tree_node) * (size_t)count);
        for (int i = 0; i < count; i++) {
            nodes[i].parent = -1;
            nodes[i].first_child = -1;
            nodes[i].next_sibling = i + 1 < count ? i + 1 : -1;
            nodes[i].flags = (i == *index) ? CUI_TREE_SELECTED : 0;
        }
        /* 列头的 40 点在这里不是浪费：它说明"下面这一列是脚本文件"，顺带把浮层的
         * 顶边与胶囊的圆角分开一格，视觉上像一张真正的列表而不是一叠文字。 */
        static const cui_grid_column cols[] = {
            { "脚本文件", 200, CUI_TEXT_LEFT, false, false, 0 },
        };
        cui_tree_table_begin(ui, "list", cols, 1, nodes, count,
                             .height = CUI_PX(list_h), .row_height = row_h,
                             .cursor = &st->cursor);
        int n;
        while ((n = cui_tree_table_row(ui)) >= 0)
            cui_tree_table_name(ui, items[n], o->icons ? o->icons[n] : icon);
        cui_tree_table_events ev = cui_tree_table_end(ui);

        int chosen = -1;
        if (ev.activated >= 0) {
            chosen = ev.activated;
        } else if (ev.selection_changed) {
            for (int i = 0; i < count; i++) {
                if (nodes[i].flags & CUI_TREE_SELECTED) { chosen = i; break; }
            }
        }
        if (chosen >= 0 && chosen < count) {
            *index = chosen;
            res.picked = chosen;
            cui__popup_set(ui, pid, false);
            ui->focus = id;   /* 收起后键盘回到触发器，下一帧的 Tab 才不会断 */
        }
        cui__popup_end(ui);
    }
    /* Esc 或点外面让列表收起（浮层自己处理的）：焦点还挂在已经画不出来的表格上，
     * 这里收回来。 */
    if (!p->open && ui->focus == ttid) ui->focus = disabled ? 0 : id;
    res.open = p->open;
    return res;
}
