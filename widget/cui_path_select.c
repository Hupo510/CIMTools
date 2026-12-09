/*
 * cui_path_select 的实现：一张"当前文件"的胶囊 + 一张列表。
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
 * 与气泡。cui_tree_table 全都给了（它建在 data_grid 上），代价只是必须提供一棵树
 * 和一个列定义。平铺版在这里现场连一棵单层树（parent = -1、first_child = -1、
 * next_sibling = 下一项），树版直接用调用方那棵。
 *
 * 只有一层圆角框
 * --------------
 * data_grid 自己带一层边框与圆角（cui_grid.c 里 frame 的 radius/border/bg）。浮层
 * 若按普通面板画，就会是"面板一层框 + 表格一层框"——两层圆角套在一起。所以这里用
 * 浮层的 plain 模式（不画面板底与边、内边距 0），把阴影单独补到浮层根上：根只画
 * 阴影不画底，圆角取表格那一层，于是看上去就是"一张带阴影的圆角列表"。
 *
 * 选中即收起（只对文件）
 * --------------------
 * 列表是"选择器"不是"浏览器"：单击一个**文件**就定下来并关掉。树版里**目录**是例外
 * ——选中目录不关列表（还得往里走），单击折/展。tree_table 的单击只改选择、双击/
 * Enter 才 activate，所以两条路都接：
 *   · ev.activated          — 双击或 Enter（目录：只保证展开）
 *   · ev.selection_changed  — 单击换了行（目录：折/展；文件：选中并收起）
 * 只点当前那一行不会产生 selection_changed（它本来就选中着），那一格留给"再点一次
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

/* 列表：宽度给一个下限，否则短文件名会让列表窄到贴住文字；上限防止某个超长名字
 * 把浮层撑到窗口外。 */
#define CUI__PS_GAP_POP   6.0f
#define CUI__PS_ROW_H    28.0f
#define CUI__PS_LIST_MAX 320.0f
#define CUI__PS_LIST_MIN_H 120.0f   /* data_grid 的最小声（同 cui_grid.c 的 on->min_h） */
#define CUI__PS_LIST_MIN_W 220.0f
#define CUI__PS_LIST_MAX_W 760.0f
/* 带详情（大小/修改时间/类型）时的列表下限：比触发器宽，才好放下三列 */
#define CUI__PS_DETAIL_W 560.0f
#define CUI__PS_COL_SIZE 88.0f
#define CUI__PS_COL_TIME 132.0f
#define CUI__PS_COL_KIND 96.0f

/* 表头高：cui_grid.c 的 CUI__GRID_HEAD（本工程收到 30，比上游紧凑），列表高度
 * 要把这笔算进去，否则最后一行会被裁掉半截。改动 grid 时这里要跟着改。 */
#define CUI__PS_HEAD     28.0f

#define CUI__PS_TREE_MAX 32   /* 数可见行时的深度上限：坏链也只走这么多层 */

typedef struct {
    float hover, focus, open;
    int cursor;          /* tree_table 的键盘游标（节点下标，传入传出） */
    bool want_focus;     /* 刚展开：这一帧把键盘交给列表 */
    uint64_t last_frame; /* 上一帧画过（判"是否还在视图里"，见下） */
} cui__ps_state;

/* 可见行数：树里每个展开节点的子节点都要算一行（被折起来的子树不算）。树版用它
 * 算列表高度——不然展开一个目录，列表高度不会跟着长，最后几行被裁掉。 */
static void cui__ps_count_rows(const cui_tree_node *n, int count, int i, int depth, int *rows) {
    for (int guard = 0; i >= 0 && i < count && guard <= count; guard++) {
        (*rows)++;
        int c = n[i].first_child;
        if ((n[i].flags & CUI_TREE_OPEN) && c >= 0 && depth < CUI__PS_TREE_MAX)
            cui__ps_count_rows(n, count, c, depth + 1, rows);
        i = n[i].next_sibling;
    }
}

/* 首字母跳转要读节点名：cui_tree_table 的 label 回调只认 void *。 */
static const char *cui__ps_label(void *user, int node) {
    const cui_path_select_item *items = user;
    return items && items[node].name ? items[node].name : "";
}

static bool cui__ps_folder(const cui_path_select_item *items, int i) { return items[i].folder; }

/* 平铺版与树版共用的主体。owns 表示 nodes/items 是这里临时铺的（平铺版），
 * 用于把"选中项"的语义统一成节点下标。 */
static cui_path_select_result cui__ps_core(cui_ctx *ui, const char *id_str,
                                           cui_tree_node *nodes, int count, int root,
                                           const cui_path_select_item *items,
                                           bool tree, int *index,
                                           const cui_path_select_opts *o) {
    cui_path_select_result res;
    memset(&res, 0, sizeof res);
    res.picked = -1;
    if (!nodes || !items || count < 0) count = 0;
    if (count == 0) root = -1;

    cui_id id = cui_make_id(ui, id_str);
    /* 与 cui_select / path_bar 用不同的常量，避免同一个调用点里两种控件的浮层撞 id */
    cui_id pid = id ^ 0x5E1Au;
    cui__ps_state *st = cui_state(ui, id, sizeof *st);
    bool disabled = o->disabled || cui_is_disabled(ui);
    bool has = count > 0 && *index >= 0 && *index < count && !cui__ps_folder(items, *index);
    const char *shown = has ? (items[*index].path && items[*index].path[0] ? items[*index].path
                                                                         : items[*index].name)
                            : (o->placeholder && *o->placeholder ? o->placeholder : "选择文件");
    const char *icon = has && items[*index].icon ? items[*index].icon : o->icon;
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

    /* ── 列表：一张 tree_table（平铺版是一棵单层树） ── */
    float row_h = o->row_height > 0 ? o->row_height : CUI__PS_ROW_H;
    float max_h = o->list_height > 0 ? o->list_height : CUI__PS_LIST_MAX;
    int rows = 0;
    cui__ps_count_rows(nodes, count, root, 0, &rows);
    if (rows < 1) rows = 1;
    /* data_grid 自身有 120 点最小高（cui_grid.c 的 on->min_h）：两项以内算出来 96 点，
     * 实际还是画 120 —— 这里先把这笔账算平，免得下次又为"算 96 画出 128"查一遍。
     * 表头 40 + 可见行数 × 行高，再夹到 [120, max_h]。 */
    float list_h = CUI_MIN(CUI_MAX(CUI__PS_HEAD + (float)rows * row_h, CUI__PS_LIST_MIN_H), max_h);
    float list_w;
    if (o->list_width > 0) {
        list_w = o->list_width;
    } else {
        float prev_w = cui__has_prev_rect(ui, id) ? cui__prev_rect(ui, id).w : 0;
        if (o->details) {
            /* 带详情时不跟触发器同宽：大小/时间/类型三列要地方。触发器再窄，列表
             * 也自己撑到 CUI__PS_DETAIL_W；也不跟着触发器无限长。 */
            list_w = CUI_MAX(prev_w, CUI__PS_DETAIL_W);
        } else {
            list_w = prev_w > 0 ? prev_w : CUI__PS_LIST_MIN_W;
        }
    }
    list_w = cui__clampf(list_w, o->details ? CUI__PS_DETAIL_W : CUI__PS_LIST_MIN_W,
                         CUI__PS_LIST_MAX_W);

    /* 表格的 id 在浮层的 id 作用域里算，这里先算出来，收起时好把焦点还回去 */
    cui_push_id_int(ui, (int)pid);
    cui_id ttid = cui_make_id(ui, "list");
    cui_pop_id(ui);

    /* plain：浮层只当"定位 + 收起 + 阴影"的壳，面板底与边都不画——列表自己的边框
     * 就是唯一那层圆角矩形。 */
    if (cui__popup_begin_ex(ui, pid, id, CUI_PLACE_BOTTOM_START, list_w, 0.0f,
                            CUI__PS_GAP_POP, false, true)) {
        /* 阴影补在浮层根上：圆角取表格那一层，根自己不带底与边，于是看上去就是
         * "一张带阴影的圆角列表"而不是两层框。 */
        int fr = cui__current(ui);
        if (fr >= 0) {
            ui->nodes[fr].radius = CUI_CORNERS(ui->theme.radius_control);
            ui->nodes[fr].elevation = CUI_ELEVATION_FLOATING;
            ui->nodes[fr].elevation_alpha = 1.0f;
        }
        /* 展开的那一帧把键盘交给列表：上下键、Home/End、首字母跳转都归 tree_table。
         * 游标从当前项起步，方向键才算"从哪儿接着走"。 */
        if (st->want_focus) {
            st->want_focus = false;
            st->cursor = has ? *index : (root >= 0 ? root : 0);
            ui->focus = ttid;
        }
        if (st->cursor < -1 || st->cursor >= count) st->cursor = *index;

        /* 列：一列名字（树在它里面缩进、画折角与引导线），带详情时再加三列。
         * 名字列吃满剩下的宽度：文件名长了自己截断并在悬停时给完整气泡。 */
        cui_grid_column cols[4];
        memset(cols, 0, sizeof cols);
        int ncols = 1;
        cols[0].title = o->title && o->title[0] ? o->title : "名称";
        cols[0].align = CUI_TEXT_LEFT;
        cols[0].width = list_w - 2;
        if (o->details) {
            float fixed = CUI__PS_COL_SIZE + CUI__PS_COL_TIME + CUI__PS_COL_KIND;
            cols[0].width = CUI_MAX(120.0f, list_w - fixed - 2);
            ncols = 4;
            cols[1] = (cui_grid_column){ "大小", CUI__PS_COL_SIZE, CUI_TEXT_RIGHT, false, true, 0 };
            cols[2] = (cui_grid_column){ "修改时间", CUI__PS_COL_TIME, CUI_TEXT_LEFT, false, true, 0 };
            cols[3] = (cui_grid_column){ "类型", CUI__PS_COL_KIND, CUI_TEXT_LEFT, false, true, 0 };
        }

        cui_tree_table_begin(ui, "list", cols, ncols, nodes, count,
                             .height = CUI_PX(list_h), .row_height = row_h,
                             .root = root, .cursor = &st->cursor,
                             .guides = tree || o->guides,
                             .label = cui__ps_label,
                             .user = (void *)items);
        int n;
        while ((n = cui_tree_table_row(ui)) >= 0) {
            const char *it = items[n].icon;
            if (!it) it = items[n].folder ? CUI_CODICON_FOLDER : icon;
            cui_tree_table_name(ui, items[n].name ? items[n].name : "", it);
            if (ncols > 1) {
                cui_data_grid_cell_text(ui, items[n].size ? items[n].size : "");
                cui_data_grid_cell_text(ui, items[n].modified ? items[n].modified : "");
                cui_data_grid_cell_text(ui, items[n].kind ? items[n].kind : "");
            }
        }
        cui_tree_table_events ev = cui_tree_table_end(ui);
        /* 子节点是扫盘时就连好的，永远不会有"待加载"：清掉标记免得表格一直画转圈 */
        for (int k = 0; k < ev.load_count; k++)
            nodes[ev.load[k]].flags &= ~(uint32_t)CUI_TREE_LOADING;

        /* 只有**鼠标点**出来的选择才算"选了它"：上下键移动光标也会写 SELECTED，
         * 那种情况下顺着目录树走过一个目录就折/展一次、走过一个文件就打开并收起，
         * 键盘就没法用来浏览了。键盘要打开用 Enter（走 activated）。
         * 按下与松开都算：格的 click 是松开那帧给的，那一刻 mdown 已经放了。 */
        bool by_mouse = ui->mpressed[0] || ui->mreleased[0];
        int cand = -1;
        if (ev.activated >= 0) {
            cand = ev.activated;
        } else if (ev.selection_changed && by_mouse) {
            for (int i = 0; i < count; i++)
                if (nodes[i].flags & CUI_TREE_SELECTED) { cand = i; break; }
        }
        if (cand >= 0 && cand < count) {
            if (cui__ps_folder(items, cand)) {
                /* 目录不收起列表：还要往里点。双击（activated）只保证展开——第一下
                 * 单击已经折/展过一次，这里再翻一次就会变成"双击没反应"。
                 * 折/展完把选中位清掉：高亮表示"当前打开的文件"，而目录不是；顺带
                 * 让"再点同一行"仍然能翻（不清的话第二次点击没有 selection_changed）。 */
                if (ev.activated >= 0) {
                    nodes[cand].flags |= CUI_TREE_OPEN;
                } else {
                    nodes[cand].flags ^= CUI_TREE_OPEN;
                    nodes[cand].flags &= ~(uint32_t)CUI_TREE_SELECTED;
                }
            } else {
                *index = cand;
                res.picked = cand;
                cui__popup_set(ui, pid, false);
                ui->focus = id;   /* 收起后键盘回到触发器，下一帧的 Tab 才不会断 */
            }
        }
        cui__popup_end(ui);
    }
    /* Esc 或点外面让列表收起（浮层自己处理的）：焦点还挂在已经画不出来的表格上，
     * 这里收回来。 */
    if (!p->open && ui->focus == ttid) ui->focus = disabled ? 0 : id;
    res.open = p->open;
    return res;
}

cui_path_select_result cui_path_select_tree_ex(cui_ctx *ui, const char *id_str,
                                              cui_tree_node *nodes, int count, int root,
                                              const cui_path_select_item *items,
                                              int *selected,
                                              const cui_path_select_opts *o) {
    cui_path_select_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!selected) return (cui_path_select_result){ -1, false, false };
    return cui__ps_core(ui, id_str, nodes, count, root, items, true, selected, o);
}

cui_path_select_result cui_path_select_ex(cui_ctx *ui, const char *id_str,
                                          const char *const *items, int count,
                                          int *index, const cui_path_select_opts *o) {
    cui_path_select_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!index) return (cui_path_select_result){ -1, false, false };
    if (!items || count <= 0) {
        return cui__ps_core(ui, id_str, NULL, 0, -1, NULL, false, index, o);
    }
    /* 单层树：一项一个节点，兄弟链按顺序连起来。flags 每帧按 *index 重铺——平铺版
     * 没有"展开"这回事，表格每帧重填一遍反而省得跨帧留状态。 */
    cui_tree_node *nodes = cui__frame_alloc(ui, sizeof(cui_tree_node) * (size_t)count);
    cui_path_select_item *ents = cui__frame_alloc(ui, sizeof(cui_path_select_item) * (size_t)count);
    memset(ents, 0, sizeof(cui_path_select_item) * (size_t)count);
    for (int i = 0; i < count; i++) {
        nodes[i].parent = -1;
        nodes[i].first_child = -1;
        nodes[i].next_sibling = i + 1 < count ? i + 1 : -1;
        nodes[i].flags = (i == *index) ? CUI_TREE_SELECTED : 0;
        ents[i].name = items[i];
        ents[i].path = NULL;
        ents[i].icon = o->icons ? o->icons[i] : NULL;
        ents[i].folder = false;
    }
    return cui__ps_core(ui, id_str, nodes, count, 0, ents, false, index, o);
}
