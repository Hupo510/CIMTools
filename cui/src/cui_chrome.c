/* 应用外壳：桌面风格窗口的菜单栏、工具栏、状态栏和文档标签页。
 * 菜单复用 cui_overlay.c 的下拉菜单机制（弹层、键盘高亮、菜单项）；
 * 标签页复用可重排列表的重排模式，
 * 只是把它横过来摆放。 */
#include "cui_internal.h"


/* 正在构建的菜单栏与工具栏（二者不嵌套） */
typedef struct cui__menubar_state cui__menubar_state;
typedef struct cui__toolbar_build cui__toolbar_build;
typedef struct { cui__menubar_state *bar; cui__toolbar_build *tb; } cui__chrome_slots;
static cui__chrome_slots *cui__slots(cui_ctx *ui) { return cui_state(ui, 0xC4203E5u, sizeof(cui__chrome_slots)); }

/* 沿着栏的一条边缘的细线 */
typedef struct { cui_color c; bool top; } cui__bar_edge_paint;
static void cui__paint_edge(cui_ctx *ui, cui_node *n, void *data) {
    cui__bar_edge_paint *p = data;
    cui_rect r = n->rect;
    cui_draw_rect(ui, (cui_rect){ r.x, p->top ? r.y : r.y + r.h - 1, r.w, 1 }, CUI_CORNERS(0), p->c);
}
static void cui__bar_edge(cui_ctx *ui, int node, bool top) {
    cui__bar_edge_paint *p = CUI_PAINT_DATA(ui, cui__bar_edge_paint);
    p->c = CUI_C(ui, BORDER);
    p->top = top;
    ui->nodes[node].paint = cui__paint_edge;
    ui->nodes[node].paint_data = p;
}

static int cui__bar_row(cui_ctx *ui, cui_id id, float pad_y, float pad_x, bool edge, bool top) {
    int row = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[row];
    n->dir = CUI_ROW;
    n->align = CUI_ALIGN_CENTER;
    n->gap = 2;
    n->pad[0] = n->pad[2] = pad_y;
    n->pad[1] = n->pad[3] = pad_x;
    n->w = CUI_FILL;
    n->self_align = CUI_ALIGN_STRETCH;
    n->flags |= CUI_NF_CLIP;
    if (edge) cui__bar_edge(ui, row, top);
    return row;
}

bool cui__keys_covered(cui_ctx *ui) {
    int my_z = 0;
    for (int i = 0; i < ui->popup_count; i++) if (ui->popups[i].id == ui->current_layer) my_z = ui->popups[i].z;
    for (int i = 0; i < ui->popup_count; i++) if (ui->popups[i].open && ui->popups[i].z > my_z) return true;
    return false;
}

static int cui__key_for_char(char c) {
    if (c >= 'a' && c <= 'z') return CUI_KEY_A + (c - 'a');
    if (c >= 'A' && c <= 'Z') return CUI_KEY_A + (c - 'A');
    if (c >= '0' && c <= '9') return CUI_KEY_0 + (c - '0');
    return 0;
}

/* ------------------------------------------------------------------------ */
/* 菜单栏                                                                   */
/* ------------------------------------------------------------------------ */

#define CUI__BAR_MAX 16

struct cui__menubar_state {
    bool init;
    int open;                  /* 打开中的菜单，-1 表示没有 */
    int hl;                    /* 栏有焦点时的键盘高亮项 */
    bool kbd;                  /* 栏持有键盘焦点（Alt、F10、助记符、从菜单按 Esc 回来） */
    bool alt_prev, alt_armed;  /* 单独按下再松开 Alt 会开关栏的键盘焦点 */
    bool esc;                  /* 本帧到达的 Esc，尚未被打开中的菜单吃掉 */
    bool alt_now;
    int count;                 /* 上一帧构建的菜单数 */
    cui_id trig[CUI__BAR_MAX], pid[CUI__BAR_MAX];
    char mn[CUI__BAR_MAX];
    bool dis[CUI__BAR_MAX];
    cui_id saved_focus;        /* 栏交还键盘焦点时恢复它 */
    /* 构建期间 */
    int build;
    int cur;
    bool cur_was_open;
};

typedef struct { float hover, focus; } cui__trigger_state;
typedef struct { int at, len; cui_color c; } cui__mnemonic_paint;

static void cui__paint_mnemonic(cui_ctx *ui, cui_node *n, void *data) {
    cui__mnemonic_paint *p = data;
    float x0 = n->rect.x + cui__text_width(ui, n->font, n->font_size, n->text, p->at, false);
    float w = cui__text_width(ui, n->font, n->font_size, n->text + p->at, p->len, false);
    float fh = cui__font_line_height(ui, n->font, n->font_size);
    float base = n->rect.y + (n->rect.h - fh) * 0.5f + cui__font_ascent(ui, n->font, n->font_size);
    cui_draw_rect(ui, (cui_rect){ x0, floorf(base + 2.0f), w, 1 }, CUI_CORNERS(0), p->c);
}

static int cui__bar_step(cui__menubar_state *st, int from, int dir) {
    int n = st->count < CUI__BAR_MAX ? st->count : CUI__BAR_MAX;
    if (n <= 0) return -1;
    int k = from;
    for (int i = 0; i < n; i++) {
        k = ((k + dir) % n + n) % n;
        if (!st->dis[k]) return k;
    }
    return from;
}

static void cui__bar_take_keys(cui_ctx *ui, cui__menubar_state *st) {
    if (st->kbd) return;
    st->kbd = true;
    st->saved_focus = ui->focus;
    ui->focus = 0;
}

static void cui__bar_release_keys(cui_ctx *ui, cui__menubar_state *st) {
    if (!st->kbd) return;
    st->kbd = false;
    if (!ui->focus) ui->focus = st->saved_focus;
    st->saved_focus = 0;
}

static void cui__bar_open(cui_ctx *ui, cui__menubar_state *st, int k, bool keys) {
    if (st->open >= 0 && st->open != k) cui__popup_set(ui, st->pid[st->open], false);
    st->open = k;
    if (k < 0) return;
    st->hl = k;
    cui__popup_set(ui, st->pid[k], true);
    cui_popup *p = cui__popup_get(ui, st->pid[k], false);
    if (p) p->at_mouse = false;
    if (keys) {   /* 从键盘打开：第一项已就绪，可直接回车 */
        cui__menu_nav *nav = cui_state(ui, st->pid[k] ^ 0x4E4156u, sizeof *nav);
        nav->highlight = 0;
        nav->keyboard = true;
    }
}

/* 打开中的菜单自己关掉了：按 Esc 退回栏上，其他原因
 * （选中某一项、点到别处）则交还键盘 */
static void cui__bar_menu_closed(cui_ctx *ui, cui__menubar_state *st, int k) {
    if (st->open != k) return;
    st->open = -1;
    if (st->esc) { cui__bar_take_keys(ui, st); st->hl = k; }
    else cui__bar_release_keys(ui, st);
}

void cui_menu_bar_begin(cui_ctx *ui, const char *id_str, const cui_menu_bar_opts *o) {
    cui_menu_bar_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_str);
    cui__menubar_state *st = cui_state(ui, id, sizeof *st);
    if (!st->init) { st->open = -1; st->init = true; }
    int n = st->count < CUI__BAR_MAX ? st->count : CUI__BAR_MAX;
    if (st->open >= n) st->open = -1;
    if (st->hl >= n) st->hl = 0;
    st->esc = cui_key_pressed(ui, CUI_KEY_ESCAPE);
    /* 栏接管键盘时清空了焦点；之后又有东西获得焦点
     * （Tab、点击）说明键盘已经转移到别处 */
    if (st->kbd && ui->focus) { st->kbd = false; st->saved_focus = 0; }
    /* 被我们没看到的事件关掉（别的弹层、右键菜单） */
    if (st->open >= 0) {
        cui_popup *p = cui__popup_get(ui, st->pid[st->open], false);
        if (!p || !p->open) { st->open = -1; cui__bar_release_keys(ui, st); }
    }
    bool covered_by_other = false;   /* 有个不属于我们的弹层压在上面 */
    if (st->open >= 0) {
        cui_popup *mine = cui__popup_get(ui, st->pid[st->open], false);
        for (int i = 0; i < ui->popup_count; i++) {
            cui_popup *p = &ui->popups[i];
            if (mine && p != mine && p->open && p->z > mine->z) covered_by_other = true;
        }
    } else {
        covered_by_other = cui__keys_covered(ui);
    }

    /* 单独按 Alt（按下到松开之间没有别的操作）或 F10 */
    int mods = ui->mods;
    bool alt = (mods & CUI_MOD_ALT) != 0;
    bool other = ui->mpressed[0] || ui->mpressed[1] || ui->mpressed[2];
    for (int k = 1; k < CUI_KEY_COUNT && !other; k++) if (ui->kpressed[k]) other = true;
    if (alt && !st->alt_prev) st->alt_armed = true;
    if (other || !ui->window_focused) st->alt_armed = false;   /* Alt+Tab 切走不算轻点 Alt */
    bool toggle = cui_key_pressed(ui, CUI_KEY_F10) && !(mods & (CUI_MOD_CTRL | CUI_MOD_ALT | CUI_MOD_SUPER | CUI_MOD_SHIFT));
    if (!alt && st->alt_prev && st->alt_armed) toggle = true;
    if (!alt) st->alt_armed = false;
    st->alt_prev = alt;
    st->alt_now = alt;
    if (toggle && n > 0 && !covered_by_other) {
        ui->kpressed[CUI_KEY_F10] = 0;
        if (st->open >= 0 || st->kbd) { cui__bar_open(ui, st, -1, false); cui__bar_release_keys(ui, st); }
        else { cui__bar_take_keys(ui, st); st->hl = st->dis[0] ? cui__bar_step(st, 0, 1) : 0; }
    }

    /* 助记符：任何位置 Alt+字母；栏有焦点时直接按字母 */
    if (n > 0 && !covered_by_other) {
        bool alt_only = alt && !(mods & (CUI_MOD_CTRL | CUI_MOD_SUPER));
        bool bare = st->kbd && st->open < 0 && !(mods & (CUI_MOD_CTRL | CUI_MOD_ALT | CUI_MOD_SUPER));
        if (alt_only || bare) {
            for (int k = 0; k < n; k++) {
                int key = cui__key_for_char(st->mn[k]);
                if (st->dis[k] || !key || !cui_key_pressed(ui, (cui_key)key)) continue;
                ui->kpressed[key] = 0;
                st->alt_armed = false;
                cui__bar_take_keys(ui, st);
                cui__bar_open(ui, st, k, true);
                break;
            }
        }
    }

    /* 栏有焦点且没有菜单打开时的按键 */
    if (st->kbd && st->open < 0 && n > 0 && !covered_by_other) {
        if (cui_key_pressed(ui, CUI_KEY_LEFT)) { st->hl = cui__bar_step(st, st->hl, -1); ui->kpressed[CUI_KEY_LEFT] = 0; }
        if (cui_key_pressed(ui, CUI_KEY_RIGHT)) { st->hl = cui__bar_step(st, st->hl, 1); ui->kpressed[CUI_KEY_RIGHT] = 0; }
        if (cui_key_pressed(ui, CUI_KEY_HOME)) { st->hl = cui__bar_step(st, n - 1, 1); ui->kpressed[CUI_KEY_HOME] = 0; }
        if (cui_key_pressed(ui, CUI_KEY_END)) { st->hl = cui__bar_step(st, 0, -1); ui->kpressed[CUI_KEY_END] = 0; }
        if (cui_key_pressed(ui, CUI_KEY_ENTER) || cui_key_pressed(ui, CUI_KEY_SPACE) ||
            cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_UP)) {
            ui->kpressed[CUI_KEY_ENTER] = ui->kpressed[CUI_KEY_SPACE] = ui->kpressed[CUI_KEY_DOWN] = ui->kpressed[CUI_KEY_UP] = 0;
            if (st->hl >= 0 && !st->dis[st->hl]) cui__bar_open(ui, st, st->hl, true);
        }
        if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) { ui->kpressed[CUI_KEY_ESCAPE] = 0; cui__bar_release_keys(ui, st); }
        if (cui_key_pressed(ui, CUI_KEY_TAB)) cui__bar_release_keys(ui, st);
    }

    /* 菜单打开时，左右方向键切换到相邻菜单 */
    if (st->open >= 0 && n > 1 && !covered_by_other) {
        int dir = cui_key_pressed(ui, CUI_KEY_LEFT) ? -1 : cui_key_pressed(ui, CUI_KEY_RIGHT) ? 1 : 0;
        if (dir) {
            ui->kpressed[CUI_KEY_LEFT] = ui->kpressed[CUI_KEY_RIGHT] = 0;
            cui__bar_open(ui, st, cui__bar_step(st, st->open, dir), true);
        }
    }

    /* 指针：按下打开或关闭；已有菜单打开时悬停即切换 */
    int hov = -1;
    for (int k = 0; k < n; k++) if (st->trig[k] && ui->hot == st->trig[k]) hov = k;
    if (ui->mpressed[CUI_MOUSE_LEFT]) {
        if (hov >= 0 && !st->dis[hov]) {
            bool close = st->open == hov;
            cui__bar_release_keys(ui, st);
            cui__bar_open(ui, st, close ? -1 : hov, false);
        } else if (hov < 0 && st->kbd && st->open < 0) {
            cui__bar_release_keys(ui, st);
        }
    } else if (st->open >= 0 && hov >= 0 && hov != st->open && !st->dis[hov] && (ui->mx != ui->pmx || ui->my != ui->pmy)) {
        cui__bar_open(ui, st, hov, false);
    }

    int row = cui__bar_row(ui, id, 3, 6, !o->no_border, false);
    cui__open(ui, row);
    cui_push_id(ui, id_str);
    st->build = 0;
    cui__slots(ui)->bar = st;
}

void cui_menu_bar_end(cui_ctx *ui) {
    cui__chrome_slots *s = cui__slots(ui);
    cui__menubar_state *st = s->bar;
    if (!st) return;
    st->count = st->build < CUI__BAR_MAX ? st->build : CUI__BAR_MAX;
    for (int k = st->count; k < CUI__BAR_MAX; k++) st->trig[k] = 0;
    cui_pop_id(ui);
    cui__close(ui);
    s->bar = NULL;
}

bool cui_menu_bar_menu_begin(cui_ctx *ui, const char *label, const cui_menu_bar_menu_opts *o) {
    cui_menu_bar_menu_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui__menubar_state *st = cui__slots(ui)->bar;
    if (!st || !label) return false;
    int k = st->build++;
    if (k >= CUI__BAR_MAX) return false;
    cui_id tid = cui_make_id(ui, label);
    cui_id pid = tid ^ 0x3E40B4u;
    bool disabled = o->disabled || cui_is_disabled(ui);
    int len = cui__display_len(label);
    char mn = o->mnemonic;
    if (!mn) for (int i = 0; i < len && !mn; i++) if (cui__key_for_char(label[i])) mn = label[i];
    st->trig[k] = tid; st->pid[k] = pid; st->mn[k] = mn; st->dis[k] = disabled;

    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, tid, CUI_IF_KEEP_FOCUS);
    cui_pop_disabled(ui);
    bool open = st->open == k;
    bool hl = st->kbd && st->open < 0 && st->hl == k;
    cui__trigger_state *ts = cui_state(ui, tid, sizeof *ts);
    cui__tween(ui, &ts->hover, (r.hovered && st->open < 0) || hl ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &ts->focus, hl ? 1.0f : 0.0f, CUI__T_FOCUS);

    float h = ui->theme.control_sm;
    int i = cui__node_new(ui, tid);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER;
    n->h = CUI_PX(h);
    n->pad[1] = n->pad[3] = 10;
    n->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
    /* 作为菜单锚点的触发器用颜色回应，不用缩放 */
    n->bg = open ? CUI_C(ui, ACTIVE) : cui_alpha(CUI_C(ui, HOVER), ts->hover);
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    n->self_align = CUI__ALIGN_NOSTRETCH;
    cui__mark_interactive(ui, i, 0);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    int t = cui__text_node(ui, label, len, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), CUI_C(ui, FOREGROUND), false);
    ui->nodes[t].line_height = 1.3f;
    if (mn && (st->kbd || st->alt_now) && !disabled) {
        int at = -1;
        for (int c = 0; c < len && at < 0; c++) if (cui__ascii_lower(label[c]) == cui__ascii_lower(mn)) at = c;
        if (at >= 0) {
            cui__mnemonic_paint *mp = CUI_PAINT_DATA(ui, cui__mnemonic_paint);
            mp->at = at; mp->len = 1; mp->c = CUI_C(ui, FOREGROUND);
            ui->nodes[t].paint = cui__paint_mnemonic;
            ui->nodes[t].paint_data = mp;
            ui->nodes[t].flags |= CUI_NF_PAINT_AFTER;
        }
    }
    cui__close(ui);
    cui__focus_ring(ui, i, ts->focus);
    ui->last_id = tid;
    ui->last_node = i;

    cui_popup *p = cui__popup_get(ui, pid, false);
    if (p && p->open != open) cui__popup_set(ui, pid, open);
    bool was_open = p && p->open;
    bool shown = cui__popup_begin(ui, pid, tid, CUI_PLACE_BOTTOM_START, o->width, 6, 0, true);
    if (was_open && !p->open) cui__bar_menu_closed(ui, st, k);   /* Esc 或点到了别处 */
    st->cur = k;
    st->cur_was_open = p && p->open;
    ui->last_id = tid;
    return shown;
}

void cui_menu_bar_menu_end(cui_ctx *ui) {
    cui__popup_end(ui);
    cui__menubar_state *st = cui__slots(ui)->bar;
    if (!st || !st->cur_was_open || st->cur < 0 || st->cur >= CUI__BAR_MAX) return;
    cui_popup *p = cui__popup_get(ui, st->pid[st->cur], false);
    if (!p || !p->open) cui__bar_menu_closed(ui, st, st->cur);   /* 选中了某一项 */
}

/* ------------------------------------------------------------------------ */
/* 工具栏                                                                   */
/* ------------------------------------------------------------------------ */

#define CUI__TOOL_GAP 2.0f
#define CUI__TOOL_OVERFLOW_MAX 64
#define CUI__TOOL_PILL_PAD 5.0f     /* 分组与浮动样式：胶囊边缘到其条目之间 */
#define CUI__TOOL_WELL_PAD 3.0f     /* 分组样式：凸起分组底框的内边距 */
#define CUI__TOOL_WELL_GAP 6.0f     /* 分组样式：分组之间以及与主操作之间 */
#define CUI__TOOL_GROUPED_W 40.0f   /* 分组样式：图标按钮略宽于高 */

typedef struct { float total; int fire; float avail; } cui__toolbar_state;
typedef struct { float hover, focus; } cui__cycle_state;
typedef struct { const char *label, *icon; bool disabled, checked, sep; int index; } cui__tool_entry;

struct cui__toolbar_build {
    cui_id id;
    cui__toolbar_state *st;
    float x, budget, h;
    bool hiding, any;
    int index;
    cui__tool_entry over[CUI__TOOL_OVERFLOW_MAX];
    int over_count;
    cui_toolbar_style style;
    float item_w;              /* 图标按钮的宽度 */
    bool in_group;             /* 处于 cui_toolbar_group_begin 与 _end 之间 */
    bool group_open;           /* ……且它的底框已构建（没有被收进溢出菜单） */
};

/* 下一个条目之前的间距：分组样式里分组之间比条目之间更疏 */
static float cui__tool_gap(cui__toolbar_build *b) {
    return b->style == CUI_TOOLBAR_GROUPED && !b->in_group ? CUI__TOOL_WELL_GAP : CUI__TOOL_GAP;
}

/* 还放得下宽 w 的一个条目吗？每帧都用同样的方式量条目，
 * 无论可见与否，所以总宽（以及溢出判断）是稳定的。 */
static bool cui__tool_place(cui__toolbar_build *b, float w) {
    b->x += (b->any ? cui__tool_gap(b) : 0) + w;
    b->any = true;
    if (!b->hiding && b->x > b->budget) b->hiding = true;
    return !b->hiding;
}

/* 工具栏文字按钮的宽度，按按钮自己排布的方式量 */
static float cui__tool_text_w(cui_ctx *ui, cui__toolbar_build *b, const char *label, bool icon) {
    bool roomy = b && b->style != CUI_TOOLBAR_PLAIN;
    float pad = roomy ? 14.0f : 11.0f, fs = roomy ? ui->theme.text_body : ui->theme.text_sm;
    float w = 2 * pad + cui__text_width(ui, CUI_FONT_MEDIUM, cui__fs(ui, fs), label, cui__display_len(label), false);
    if (icon) w += (roomy ? 16.0f : 14.0f) + 6.0f;
    return w;
}

static cui_control_size cui__tool_size(cui__toolbar_build *b) {
    return b && b->style != CUI_TOOLBAR_PLAIN ? CUI_SIZE_MD : CUI_SIZE_SM;
}

/* 宽度由条目撑出的胶囊，无法从自身宽度看出空间已经不够，
 * 所以它记下父级给出的空间（只有布局知道），供下一帧使用。 */
static void cui__paint_tool_measure(cui_ctx *ui, cui_node *n, void *data) {
    cui__toolbar_state *st = data;
    if (n->parent < 0) return;
    const cui_node *p = &ui->nodes[n->parent];
    float avail = p->rect.w - p->pad[1] - p->pad[3];
    float need = st->total + 2 * (CUI__TOOL_PILL_PAD + 1);
    if (fabsf(avail - st->avail) > 0.5f && (need > avail || need > st->avail)) ui->animating = true;
    st->avail = avail;
}

void cui_toolbar_begin(cui_ctx *ui, const char *id_str, const cui_toolbar_opts *o) {
    cui_toolbar_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui__toolbar_build *b = cui__frame_alloc(ui, sizeof *b);
    memset(b, 0, sizeof *b);
    b->id = cui_make_id(ui, id_str);
    b->st = cui_state(ui, b->id, sizeof(cui__toolbar_state));
    b->style = o->style;
    b->h = b->style == CUI_TOOLBAR_PLAIN ? ui->theme.control_sm : ui->theme.control_md;
    b->item_w = b->style == CUI_TOOLBAR_GROUPED ? CUI__TOOL_GROUPED_W : b->h;
    float pad_x = 6;
    b->budget = 1e9f;
    int row;
    if (b->style == CUI_TOOLBAR_PLAIN) {
        if (cui__has_prev_rect(ui, b->id)) {
            float avail = cui__prev_rect(ui, b->id).w - 2 * pad_x;
            if (b->st->total > avail + 0.5f) b->budget = avail - (b->h + CUI__TOOL_GAP);   /* 给“更多”留出位置 */
        }
        row = cui__bar_row(ui, b->id, 3, pad_x, !o->no_border, false);
    } else {
        float avail = b->st->avail - 2 * (CUI__TOOL_PILL_PAD + 1);
        if (b->st->avail > 0 && b->st->total > avail + 0.5f) b->budget = avail - (b->item_w + CUI__TOOL_WELL_GAP);
        bool grouped = b->style == CUI_TOOLBAR_GROUPED;
        row = cui__node_new(ui, b->id);
        cui_node *n = &ui->nodes[row];
        n->dir = CUI_ROW;
        n->align = CUI_ALIGN_CENTER;
        n->gap = grouped ? CUI__TOOL_WELL_GAP : CUI__TOOL_GAP;
        n->pad[0] = n->pad[1] = n->pad[2] = n->pad[3] = CUI__TOOL_PILL_PAD;
        n->self_align = CUI__ALIGN_NOSTRETCH;
        n->radius = CUI_CORNERS(grouped ? ui->theme.radius_surface : ui->theme.radius_panel);
        n->bg = grouped ? CUI_C(ui, SURFACE_MUTED) : CUI_C(ui, SURFACE);
        n->border = 1;
        n->border_color = CUI_C(ui, BORDER);
        n->paint = cui__paint_tool_measure;
        n->paint_data = b->st;
    }
    cui__open(ui, row);
    cui_push_id(ui, id_str);
    cui__slots(ui)->tb = b;
}

static void cui__tool_overflow(cui_ctx *ui, cui__toolbar_build *b, const char *label, const char *icon, bool disabled, bool checked, bool sep, int index) {
    if (b->over_count >= CUI__TOOL_OVERFLOW_MAX) return;
    cui__tool_entry *e = &b->over[b->over_count++];
    e->label = label ? cui__frame_strdup(ui, label, -1) : NULL;   /* 调用方的缓冲区可能在菜单构建前就被复用 */
    e->icon = icon; e->disabled = disabled; e->checked = checked; e->sep = sep; e->index = index;
}

/* 下一个条目的下标，以及它上一帧是否从溢出菜单里被选中 */
static int cui__tool_index(cui__toolbar_build *b, bool *fired) {
    int index = b ? b->index++ : 0;
    *fired = b && b->st->fire == index + 1;
    if (*fired) b->st->fire = 0;
    return index;
}

bool cui_toolbar_button_ex(cui_ctx *ui, const char *icon, const cui_tool_opts *o) {
    cui_tool_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui__toolbar_build *b = cui__slots(ui)->tb;
    bool fired;
    int index = cui__tool_index(b, &fired);
    bool has_label = o->label && cui__display_len(o->label) > 0;
    float w = b ? b->item_w : ui->theme.control_sm;
    if (has_label) w = cui__tool_text_w(ui, b, o->label, icon != NULL);
    bool on = o->toggle && *o->toggle;
    bool disabled = o->disabled || cui_is_disabled(ui);
    bool clicked = false;
    if (!b || cui__tool_place(b, w)) {
        cui_button_opts bo;
        memset(&bo, 0, sizeof bo);
        bo.variant = CUI_BUTTON_GHOST;
        bo.size = cui__tool_size(b);
        bo.disabled = o->disabled;
        bo.selected = on;
        bo.tooltip = o->tooltip;
        bo.shortcut = o->shortcut;
        if (o->tone == CUI_TONE_ACCENT && (!o->toggle || on)) bo.color = cui__emphasis(ui);
        else if (o->tone != CUI_TONE_NEUTRAL && (!o->toggle || on)) bo.color = cui__tone_color(ui, o->tone);
        if (has_label) {
            bo.icon = icon;
            clicked = cui_button_ex(ui, o->label, &bo);
        } else {
            if (!bo.tooltip) bo.tooltip = o->label;
            if (b && b->item_w != b->h) bo.width = CUI_PX(b->item_w);
            clicked = cui_icon_button_ex(ui, icon ? icon : CUI_ICON_CIRCLE, &bo);
        }
        if (o->flyout) cui_flyout_mark(ui);
    } else {
        const char *name = has_label ? o->label : o->tooltip ? o->tooltip : "";
        cui__tool_overflow(ui, b, name, icon, disabled, on, false, index);
    }
    if (fired && !disabled) clicked = true;
    if (clicked && o->toggle) *o->toggle = !*o->toggle;
    return clicked;
}

/* 浮动样式的分隔线贯穿栏的整高，从一边到另一边 */
static void cui__paint_tool_divider(cui_ctx *ui, cui_node *n, void *data) {
    cui_color c = *(cui_color *)data;
    float top = n->rect.y, bottom = n->rect.y + n->rect.h;
    for (int p = n->parent; p >= 0; p = ui->nodes[p].parent) {
        if (ui->nodes[p].paint != cui__paint_tool_measure) continue;
        top = ui->nodes[p].rect.y + 1;
        bottom = ui->nodes[p].rect.y + ui->nodes[p].rect.h - 1;
        break;
    }
    cui_draw_rect(ui, (cui_rect){ n->rect.x, top, 1, bottom - top }, CUI_CORNERS(0), c);
}

void cui_toolbar_separator(cui_ctx *ui) {
    cui__toolbar_build *b = cui__slots(ui)->tb;
    float h = b ? b->h : ui->theme.control_sm;
    if (b && !cui__tool_place(b, 1 + 2 * 5)) { cui__tool_overflow(ui, b, NULL, NULL, false, false, true, -1); return; }
    int box = cui__node_new(ui, 0);
    ui->nodes[box].pad[1] = ui->nodes[box].pad[3] = 5;
    ui->nodes[box].self_align = CUI_ALIGN_CENTER;
    cui__open(ui, box);
    if (b && b->style == CUI_TOOLBAR_FLOATING && !b->in_group) {
        int l = cui__leaf(ui, 0, CUI_PX(1), CUI_PX(h));
        cui_color *c = CUI_PAINT_DATA(ui, cui_color);
        *c = CUI_C(ui, BORDER);
        ui->nodes[l].paint = cui__paint_tool_divider;
        ui->nodes[l].paint_data = c;
    } else {
        int l = cui__leaf(ui, 0, CUI_PX(1), CUI_PX(roundf(h * 0.55f)));
        ui->nodes[l].bg = CUI_C(ui, BORDER);
    }
    cui__close(ui);
}

void cui_toolbar_spacer(cui_ctx *ui) {
    cui__toolbar_build *b = cui__slots(ui)->tb;
    if (b && b->hiding) return;
    cui_spacer(ui);
}

void cui_toolbar_group_begin(cui_ctx *ui) {
    cui__toolbar_build *b = cui__slots(ui)->tb;
    if (!b || b->in_group) return;
    if (b->style != CUI_TOOLBAR_GROUPED) {
        if (b->any) cui_toolbar_separator(ui);
        b->in_group = true;
        return;
    }
    /* 底框的内边距和边线也像条目一样计入宽度 */
    b->x += (b->any ? CUI__TOOL_WELL_GAP : 0) + 2 * (CUI__TOOL_WELL_PAD + 1);
    if (!b->hiding && b->x > b->budget) b->hiding = true;
    b->any = false;
    b->in_group = true;
    if (b->hiding) { cui__tool_overflow(ui, b, NULL, NULL, false, false, true, -1); return; }
    int g = cui__node_new(ui, 0);
    cui_node *n = &ui->nodes[g];
    n->dir = CUI_ROW;
    n->align = CUI_ALIGN_CENTER;
    n->gap = CUI__TOOL_GAP;
    n->pad[0] = n->pad[1] = n->pad[2] = n->pad[3] = CUI__TOOL_WELL_PAD;
    n->radius = CUI_CORNERS(ui->theme.radius_surface - CUI__TOOL_PILL_PAD);
    n->bg = CUI_C(ui, SURFACE);
    n->border = 1;
    n->border_color = ui->mode == CUI_THEME_DARK ? CUI_C(ui, BORDER_SUBTLE) : CUI_C(ui, BORDER);
    cui__open(ui, g);
    b->group_open = true;
}

void cui_toolbar_group_end(cui_ctx *ui) {
    cui__toolbar_build *b = cui__slots(ui)->tb;
    if (!b || !b->in_group) return;
    if (b->group_open) cui__close(ui);
    b->group_open = false;
    b->in_group = false;
    b->any = true;
}

bool cui_toolbar_radio_ex(cui_ctx *ui, const char *id_str, const char *const *icons, int count, int *index, const cui_toolbar_radio_opts *o) {
    cui_toolbar_radio_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (count <= 0 || !index) return false;
    if (count > 32) count = 32;
    cui__toolbar_build *b = cui__slots(ui)->tb;
    int base = b ? b->index : 0, old = *index;
    if (b) {
        b->index += count;
        if (b->st->fire > base && b->st->fire <= base + count) { *index = b->st->fire - base - 1; b->st->fire = 0; }
    }
    cui_control_size size = cui__tool_size(b);
    float h = cui__control_height(ui, size);
    if (!b || cui__tool_place(b, count * (h - 6) + 6)) {   /* 分段控件的方形分段，位于它 3 点的内缩之内 */
        const char **none = cui__frame_alloc(ui, sizeof(const char *) * (size_t)count);
        memset((void*)none, 0, sizeof(const char *) * (size_t)count);
        cui_segmented_opts so;
        memset(&so, 0, sizeof so);
        so.size = size;
        so.icons = icons;
        cui_segmented_ex(ui, id_str, none, count, index, &so);
    } else {
        bool disabled = cui_is_disabled(ui);
        for (int k = 0; k < count; k++)
            cui__tool_overflow(ui, b, o->labels ? o->labels[k] : "", icons ? icons[k] : NULL, disabled, k == *index, false, base + k);
    }
    return *index != old;
}

bool cui_toolbar_primary_ex(cui_ctx *ui, const char *icon, const cui_tool_opts *o) {
    cui_tool_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui__toolbar_build *b = cui__slots(ui)->tb;
    bool fired;
    int index = cui__tool_index(b, &fired);
    bool grouped = b && b->style == CUI_TOOLBAR_GROUPED;
    cui_control_size size = grouped ? CUI_SIZE_LG : cui__tool_size(b);
    bool has_label = o->label && cui__display_len(o->label) > 0;
    float w = has_label ? cui__tool_text_w(ui, b, o->label, icon != NULL) + (grouped ? 8 : 0) : cui__control_height(ui, size);
    bool disabled = o->disabled || cui_is_disabled(ui);
    bool clicked = false;
    if (!b || cui__tool_place(b, w)) {
        cui_button_opts bo;
        memset(&bo, 0, sizeof bo);
        bo.variant = CUI_BUTTON_PRIMARY;
        bo.size = size;
        bo.disabled = o->disabled;
        bo.tooltip = o->tooltip ? o->tooltip : has_label ? NULL : o->label;
        bo.shortcut = o->shortcut;
        bo.color = CUI_C(ui, BACKGROUND);
        if (has_label) { bo.icon = icon; clicked = cui_button_ex(ui, o->label, &bo); }
        else clicked = cui_icon_button_ex(ui, icon ? icon : CUI_ICON_SPARKLES, &bo);
        /* 用文字色而不是强调色填充：栏上唯一一块实心色块 */
        cui_node *n = &ui->nodes[ui->last_node];
        cui_color fg = CUI_C(ui, FOREGROUND), bg = CUI_C(ui, BACKGROUND);
        n->bg = ui->active == ui->last_id ? cui_mix(fg, bg, 0.06f) : ui->hot == ui->last_id ? cui_mix(fg, bg, 0.14f) : fg;
        if (grouped) n->radius = CUI_CORNERS(ui->theme.radius_surface - CUI__TOOL_PILL_PAD);
        if (o->flyout) cui_flyout_mark(ui);
    } else {
        cui__tool_overflow(ui, b, has_label ? o->label : o->tooltip ? o->tooltip : "", icon, disabled, false, false, index);
    }
    return (clicked || fired) && !disabled;
}

bool cui_toolbar_cycle_ex(cui_ctx *ui, const char *id_str, const char *const *items, int count, int *index, const cui_tool_opts *o) {
    cui_tool_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (count <= 0 || !items || !index) return false;
    cui__toolbar_build *b = cui__slots(ui)->tb;
    bool fired;
    int idx = cui__tool_index(b, &fired);
    if (*index < 0 || *index >= count) *index = 0;
    const char *cur = items[*index] ? items[*index] : "";
    bool disabled = o->disabled || cui_is_disabled(ui);
    bool clicked = false;
    /* 比文字按钮更紧凑：一个值加一个小箭头，一排选择器才不会太长 */
    float h = b ? b->h : ui->theme.control_sm, fs = cui__fs(ui, b && b->style != CUI_TOOLBAR_PLAIN ? ui->theme.text_body : ui->theme.text_sm);
    float w = 10 + ceilf(cui__text_width(ui, CUI_FONT_MEDIUM, fs, cur, -1, false)) + 4 + 14 + 6;
    if (!b || cui__tool_place(b, w)) {
        cui_id cid = cui_make_id(ui, id_str);   /* 标签变化时 id 不变，焦点才会留在它上面 */
        cui_push_disabled(ui, disabled);
        cui_interact r = cui__interact(ui, cid, CUI_IF_FOCUSABLE);
        cui_pop_disabled(ui);
        cui__cycle_state *cs = cui_state(ui, cid, sizeof *cs);
        cui__tween(ui, &cs->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
        cui__tween(ui, &cs->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
        int i = cui__node_new(ui, cid);
        cui_node *n = &ui->nodes[i];
        n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 4;
        n->h = CUI_PX(h); n->w = CUI_PX(w);
        n->pad[3] = 10; n->pad[1] = 6;
        n->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
        n->bg = r.pressed ? CUI_C(ui, ACTIVE) : cui_alpha(CUI_C(ui, HOVER), cs->hover);
        n->opacity = disabled ? CUI__DISABLED : 1.0f;
        n->self_align = CUI_ALIGN_CENTER;
        cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
        if (r.hovered) cui__set_cursor(ui, disabled ? CUI_CURSOR_NOT_ALLOWED : CUI_CURSOR_HAND);
        cui__focus_ring(ui, i, cs->focus);
        cui__open(ui, i);
        cui_color fg = o->tone != CUI_TONE_NEUTRAL ? cui__tone_color(ui, o->tone) : cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), cs->hover);
        int t = cui__text_node(ui, cur, -1, CUI_FONT_MEDIUM, fs, fg, false);
        ui->nodes[t].flags |= CUI_NF_TABULAR;
        ui->nodes[t].line_height = 1.3f;
        cui__icon_node(ui, CUI_ICON_CHEVRON_DOWN, 14, CUI_C(ui, TEXT_MUTED));
        cui__close(ui);
        ui->last_id = cid;
        ui->last_node = i;
        if (o->tooltip) cui_tooltip(ui, o->shortcut ? cui__frame_printf(ui, "%s  \xc2\xb7  %s", o->tooltip, o->shortcut) : o->tooltip);
        clicked = r.clicked;
        if (o->flyout) cui_flyout_mark(ui);
    } else {
        const char *name = o->tooltip ? cui__frame_printf(ui, "%s: %s", o->tooltip, cur) : cur;
        cui__tool_overflow(ui, b, name, NULL, disabled, false, false, idx);
    }
    if ((clicked || fired) && !disabled) { *index = (*index + 1) % count; return true; }
    return false;
}

bool cui__toolbar_reserve(cui_ctx *ui, float w) {
    cui__toolbar_build *b = cui__slots(ui)->tb;
    return !b || cui__tool_place(b, w);
}

/* 塞在按钮末端下角的小三角 */
typedef struct { int anchor; cui_color c; } cui__flyout_paint;
static void cui__paint_flyout_mark(cui_ctx *ui, cui_node *n, void *data) {
    (void)n;
    cui__flyout_paint *p = data;
    const cui_node *a = &ui->nodes[p->anchor];
    float s = 5, in = 5;
    float x = a->rtl ? a->rect.x + in : a->rect.x + a->rect.w - in, y = a->rect.y + a->rect.h - in;
    float dx = a->rtl ? s : -s;
    cui_vec2 pts[3] = { { x, y }, { x + dx, y }, { x, y - s } };
    cui_color c = p->c;
    c.a = (uint8_t)(c.a * (a->opacity > 0 ? a->opacity : 1));
    cui_draw_polygon(ui, pts, 3, c);
}

void cui_flyout_mark(cui_ctx *ui) {
    int a = ui->last_node;
    if (a < 0 || a >= ui->node_count) return;
    int m = cui__absolute(ui, 0, 0, 0, 0, 0);
    ui->nodes[m].abs_anchor = a;
    ui->nodes[m].flags |= CUI_NF_OVERLAY;   /* 盖在按钮的悬停底色之上 */
    cui__flyout_paint *p = CUI_PAINT_DATA(ui, cui__flyout_paint);
    p->anchor = a;
    p->c = cui_alpha(CUI_C(ui, TEXT_MUTED), 0.9f);
    ui->nodes[m].paint = cui__paint_flyout_mark;
    ui->nodes[m].paint_data = p;
    ui->last_node = a;   /* 标记属于组件本身：上一个节点保持不变 */
}

void cui_toolbar_end(cui_ctx *ui) {
    cui__chrome_slots *s = cui__slots(ui);
    cui__toolbar_build *b = s->tb;
    if (!b) return;
    if (b->in_group) cui_toolbar_group_end(ui);
    b->st->total = b->x;
    if (b->over_count > 0) {
        cui_id pid = b->id ^ 0x0F10Fu;
        cui_popup *p = cui__popup_get(ui, pid, true);
        bool open = p && p->open;
        cui_button_opts bo;
        memset(&bo, 0, sizeof bo);
        bo.variant = CUI_BUTTON_GHOST;
        bo.size = cui__tool_size(b);
        bo.selected = open;
        bo.tooltip = "More tools";
        if (b->item_w != b->h) bo.width = CUI_PX(b->item_w);
        bool clicked = cui_icon_button_ex(ui, CUI_ICON_ELLIPSIS, &bo);
        ui->nodes[ui->last_node].scale = 1.0f;   /* 菜单触发器用颜色回应 */
        cui_id anchor = ui->last_id;
        bool key_activate = ui->focus == anchor && ui->focus_visible && (cui_key_pressed(ui, CUI_KEY_ENTER) || cui_key_pressed(ui, CUI_KEY_SPACE));
        if (clicked && p && !(p->open && key_activate)) cui__popup_set(ui, pid, !p->open);
        if (p && !p->open && ui->focus == anchor && ui->focus_visible && cui_key_pressed(ui, CUI_KEY_DOWN)) cui__popup_set(ui, pid, true);
        if (cui__popup_begin(ui, pid, anchor, CUI_PLACE_BOTTOM_END, 0, 6, 0, true)) {
            bool pending_sep = false, any = false;
            for (int k = 0; k < b->over_count; k++) {
                cui__tool_entry *e = &b->over[k];
                if (e->sep) { pending_sep = any; continue; }
                if (pending_sep) { cui_menu_separator(ui); pending_sep = false; }
                cui_menu_item_opts mo;
                memset(&mo, 0, sizeof mo);
                mo.icon = e->icon;
                mo.disabled = e->disabled;
                mo.checked = e->checked;
                cui_push_id_int(ui, e->index);
                if (cui_menu_item_ex(ui, e->label && e->label[0] ? e->label : "Tool", &mo)) b->st->fire = e->index + 1;
                cui_pop_id(ui);
                any = true;
            }
            cui__popup_end(ui);
        }
    }
    cui_pop_id(ui);
    cui__close(ui);
    s->tb = NULL;
}

/* ------------------------------------------------------------------------ */
/* 状态栏                                                                   */
/* ------------------------------------------------------------------------ */

#define CUI__STATUS_ITEM_H 22.0f
/* 条目之间（与分隔线之间）的间距，栏的 row 也用这个值，两边必须是同一个数，
   否则预算与真实排布会差出几点，状态栏就会在"明明还放得下"的时候省条目。 */
#define CUI__STATUS_GAP 4.0f
/* 标准条目的左右内边距之和（cui__status_row 的 pad[1] / pad[3] = 6）。 */
#define CUI__STATUS_PAD 12.0f

/* 比条目还窄的状态栏（手机、窄窗口）先只显示图标、不显示
   文字，再从末尾开始省掉条目，像编辑器那样；任何东西都不会被挤成“Sa…”。
   预算取上一帧的宽度；`need` 是每个条目要求的宽度，也来自上一帧。 */
typedef struct { float need; } cui__status_bar_state;
struct cui_status_build { float avail, used, need; bool compact; int row; cui__status_bar_state *st; struct cui_status_build *prev; };

void cui_status_bar_begin(cui_ctx *ui, const char *id_str, const cui_status_bar_opts *o) {
    cui_status_bar_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_str);
    struct cui_status_build *b = cui__frame_alloc(ui, sizeof *b);
    memset(b, 0, sizeof *b);
    b->st = cui_state(ui, id ^ 0x5BA8u, sizeof *b->st);
    cui_rect pr = cui__prev_rect(ui, id);
    b->avail = pr.w > 0 ? pr.w - 12 : 1e9f;
    b->compact = b->avail + 0.5f < b->st->need;
    b->prev = (struct cui_status_build *)ui->building.status_bar;
    ui->building.status_bar = b;
    int row = cui__bar_row(ui, id, 3, 6, !o->no_border, true);
    b->row = row;
    ui->nodes[row].gap = CUI__STATUS_GAP;
    cui__open(ui, row);
    cui_push_id(ui, id_str);
}

void cui_status_bar_end(cui_ctx *ui) {
    struct cui_status_build *b = (struct cui_status_build *)ui->building.status_bar;
    if (b) { b->st->need = b->need; ui->building.status_bar = b->prev; }
    cui_pop_id(ui);
    cui__close(ui);
}

/* 记一笔：node_w 是这个条目**最终的节点宽度**（含它自己的内边距，但不含它与前一项
 * 之间的间距）。返回 false 表示栏里已经放不下，调用方应整条略过。
 *
 * 两个计数各管各的，别混：
 *   need  所有条目（不管放没放下）的宽度之和 → 判断"整栏是不是已经装不下了"，
 *          也就是要不要从末尾开始省条目；
 *   used  真正放下的那些 → 判断下一个还装不装得下。
 * 间距在这里一起算：真实排布是 row 的 gap，预算漏掉它的话，条目数一多就会少算
 * 好几个 4 点，而这笔账恰恰是在"差几点"的时候起作用的。 */
static bool cui__status_take(cui_ctx *ui, float node_w) {
    struct cui_status_build *b = (struct cui_status_build *)ui->building.status_bar;
    if (!b) return true;
    b->need += node_w + (b->need > 0 ? CUI__STATUS_GAP : 0);
    float lead = b->used > 0 ? CUI__STATUS_GAP : 0;
    if (b->compact && b->used + lead + node_w > b->avail + 0.5f) return false;
    b->used += lead + node_w;
    return true;
}

/* 已经知道条目最终宽度时用这个（状态栏扩展组件都是这种：它们自己算得出整块）。
 * 比 cui__status_fits 少一层"我来猜你的内边距"，也就不会有 12 点的重复记账。 */
bool cui__status_fits_node(cui_ctx *ui, float node_w) { return cui__status_take(ui, node_w); }

/* 只有文字（和一个可选图标）的条目：宽度由这个函数拼出来。
 * *icon_only 表示去掉它的文字；返回 false 表示略过该条目。 */
bool cui__status_fits(cui_ctx *ui, float label_w, bool has_icon, float extra, bool *icon_only) {
    struct cui_status_build *b = (struct cui_status_build *)ui->building.status_bar;
    *icon_only = false;
    if (!b) return true;
    float node_w = CUI__STATUS_PAD + (has_icon ? 18 : 0) + label_w + extra;
    /* 先在完整宽度上记 need：compact 的判断依据必须是"满排版放得下吗" */
    b->need += node_w + (b->need > 0 ? CUI__STATUS_GAP : 0);
    if (b->compact && has_icon && label_w > 0) {
        /* 窄栏退成图标：只剩图标本身的宽度 */
        float lead = b->used > 0 ? CUI__STATUS_GAP : 0;
        float iw = CUI__STATUS_PAD + 12 + extra;
        if (b->used + lead + iw <= b->avail + 0.5f) {
            *icon_only = true;
            b->used += lead + iw;
            return true;
        }
    }
    float lead = b->used > 0 ? CUI__STATUS_GAP : 0;
    if (b->compact && b->used + lead + node_w > b->avail + 0.5f) return false;
    b->used += lead + node_w;
    return true;
}

/* 状态栏里的分隔线也占宽度（1 点线 + 两边各一个间距）。只认栏那一行的直接子节点：
 * 设置条浮层里也有分隔线，那是弹层自己的排版，不该记到栏的账上。 */
bool cui__status_fits_sep(cui_ctx *ui, int node) {
    struct cui_status_build *b = (struct cui_status_build *)ui->building.status_bar;
    if (!b || node != b->row) return true;
    return cui__status_take(ui, 1);
}

void cui_status_bar_spacer(cui_ctx *ui) { cui_spacer(ui); }

static int cui__status_row(cui_ctx *ui, cui_id id) {
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 6;
    n->h = CUI_PX(CUI__STATUS_ITEM_H);
    n->pad[1] = n->pad[3] = 6;
    n->radius = CUI_CORNERS(CUI__R_SMALL);
    n->self_align = CUI__ALIGN_NOSTRETCH;
    return i;
}

static void cui__status_label(cui_ctx *ui, const char *text, int len, cui_color c) {
    int t = cui__text_node(ui, text, len, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), c, false);
    ui->nodes[t].line_height = 1.3f;
    ui->nodes[t].flags |= CUI_NF_TABULAR;   /* “Ln 12, Col 4” 在数字变化时保持宽度 */
}

/* 条目的图标边长与左右内边距：0 表示"没传，用标准值"。 */
static void cui__status_metrics(const cui_status_item_opts *o, float *isz, float *pad) {
    *isz = o->icon_size > 0 ? o->icon_size : 12.0f;
    *pad = o->pad > 0 ? o->pad : 6.0f;
}

/* 按条目自己报的尺寸记账。两项都没传时仍走 cui__status_fits 那条老路径，预算
 * 一个点都不动；显式传了才按真实排版算——大图标 + 小 pad 的组合用老公式会多算
 * 8 点，窄窗口里就会把"明明还放得下"的条目提前省掉。 */
static bool cui__status_fits_item(cui_ctx *ui, float label_w, const cui_status_item_opts *o,
                                  float isz, float pad, bool *icon_only) {
    *icon_only = false;
    if (o->icon_size > 0 || o->pad > 0) {
        float nw = pad * 2 + (o->icon ? isz : 0) + (o->icon && label_w > 0 ? CUI__STATUS_GAP : 0) + label_w;
        return cui__status_fits_node(ui, nw);
    }
    return cui__status_fits(ui, label_w, o->icon != NULL, 0, icon_only);
}

void cui_status_bar_text_ex(cui_ctx *ui, const char *text, const cui_status_item_opts *o) {
    cui_status_item_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    bool icon_only;
    float isz, pad;
    cui__status_metrics(o, &isz, &pad);
    float tw = text ? cui__text_width(ui, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), text, cui__display_len(text), true) : 0;
    if (!cui__status_fits_item(ui, tw, o, isz, pad, &icon_only)) return;
    int i = cui__status_row(ui, 0);
    if (pad != 6.0f) ui->nodes[i].pad[1] = ui->nodes[i].pad[3] = pad;
    cui__open(ui, i);
    if (o->icon) cui__icon_node(ui, o->icon, isz, o->tone ? cui__tone_color(ui, o->tone) : CUI_C(ui, TEXT_SECONDARY));
    if (text && !icon_only) cui__status_label(ui, text, cui__display_len(text), CUI_C(ui, TEXT_SECONDARY));
    cui__close(ui);
}

typedef struct { float hover, focus; } cui__status_item_state;

bool cui_status_bar_item_ex(cui_ctx *ui, const char *label, const cui_status_item_opts *o) {
    cui_status_item_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!label) label = "";
    bool icon_only;
    float isz, pad;
    cui__status_metrics(o, &isz, &pad);
    float lw = label[0] ? cui__text_width(ui, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), label, cui__display_len(label), true) : 0;
    if (!cui__status_fits_item(ui, lw, o, isz, pad, &icon_only)) return false;
    cui_id id = cui_make_id(ui, label[0] ? label : (o->tooltip ? o->tooltip : "#status-item"));
    bool disabled = o->disabled || cui_is_disabled(ui);
    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    cui_pop_disabled(ui);
    cui__status_item_state *st = cui_state(ui, id, sizeof *st);
    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &st->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
    int i = cui__status_row(ui, id);
    cui_node *n = &ui->nodes[i];
    if (pad != 6.0f) n->pad[1] = n->pad[3] = pad;
    n->bg = r.pressed ? CUI_C(ui, ACTIVE) : cui_alpha(CUI_C(ui, HOVER), st->hover);
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    cui_color fg = cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), st->hover);
    if (o->icon) cui__icon_node(ui, o->icon, isz, o->tone ? cui__tone_color(ui, o->tone) : fg);
    if (label[0] && cui__display_len(label) > 0 && !icon_only) cui__status_label(ui, label, cui__display_len(label), fg);
    cui__close(ui);
    cui__focus_ring(ui, i, st->focus);
    ui->last_id = id;
    ui->last_node = i;
    if (o->tooltip) cui_tooltip(ui, o->tooltip);
    else if (icon_only) cui_tooltip(ui, label);   /* 它已不再显示的那段文字 */
    return r.clicked && !disabled;
}

typedef struct { float value; bool indeterminate; double time; float motion; cui_color track, fill; } cui__status_progress_paint;

static void cui__paint_status_progress(cui_ctx *ui, cui_node *n, void *data) {
    cui__status_progress_paint *p = data;
    cui_rect r = n->rect;
    float rad = r.h * 0.5f;
    cui_draw_rect(ui, r, CUI_CORNERS(rad), p->track);
    if (p->indeterminate) {
        float w = r.w * 0.4f;
        float x = r.x + (r.w - w) * 0.5f;   /* 减弱动效时：停在中间的一段 */
        if (p->motion > 0) {
            float t = (float)fmod(p->time * 0.75 / p->motion, 1.0);
            x = r.x - w + (r.w + w) * (t * t * (3 - 2 * t));
            ui->animating = true;
        }
        cui_push_clip(ui, r);
        cui_draw_rect(ui, (cui_rect){ x, r.y, w, r.h }, CUI_CORNERS(rad), p->fill);
        cui_pop_clip(ui);
    } else if (p->value > 0) {
        cui_draw_rect(ui, (cui_rect){ r.x, r.y, CUI_MAX(r.h, r.w * p->value), r.h }, CUI_CORNERS(rad), p->fill);
    }
}

void cui_status_bar_progress_ex(cui_ctx *ui, float value, const cui_status_progress_opts *o) {
    cui_status_progress_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    bool icon_only;
    float lw = o->label ? cui__text_width(ui, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), o->label, cui__display_len(o->label), true) + 8 : 0;
    if (!cui__status_fits(ui, lw, false, o->width > 0 ? o->width : 64, &icon_only)) return;
    int i = cui__status_row(ui, 0);
    ui->nodes[i].gap = 8;
    cui__open(ui, i);
    if (o->label) cui__status_label(ui, o->label, cui__display_len(o->label), CUI_C(ui, TEXT_SECONDARY));
    int bar = cui__leaf(ui, 0, CUI_PX(o->width > 0 ? o->width : 64), CUI_PX(4));
    ui->nodes[bar].self_align = CUI_ALIGN_CENTER;
    cui_id aid = cui__position_id(ui, 0x57A7u);
    cui__status_progress_paint *p = CUI_PAINT_DATA(ui, cui__status_progress_paint);
    p->value = cui_animate(ui, aid, cui__clampf(value, 0, 1));
    p->indeterminate = o->indeterminate;
    p->time = ui->time;
    p->motion = ui->theme.motion;
    p->track = CUI_C(ui, CONTROL_TRACK);
    p->fill = CUI_C(ui, CONTROL_ON);
    ui->nodes[bar].paint = cui__paint_status_progress;
    ui->nodes[bar].paint_data = p;
    cui__close(ui);
}

/* ------------------------------------------------------------------------ */
/* 文档标签页                                                               */
/* ------------------------------------------------------------------------ */

#define CUI__DTAB_H 32.0f
#define CUI__DTAB_GAP 2.0f
/* 标签行的上内边距：标签高 CUI__DTAB_H、对齐到行的底部，
 * 所以它的内容中心比条带中心低这么多。末尾的 + 用它
 * 来对齐标签里的关闭叉号（见下文）。 */
#define CUI__DTAB_TOPPAD 4.0f

typedef struct {
    bool init;
    int from, to;              /* 被拖动的标签及其落点，空闲时为 -1 */
    float grab, press_x;
    bool pending;
    int press_pos;
    cui_spring lift;
    int last_sel;              /* 上次选中的下标 + 1，用来把新选中项滚进视野 */
    uint32_t seq;              /* 每次落子递增，让每个标签重排一次 */
    uint64_t seq_frame;
    cui_id dropped;
    float drop_off;
} cui__dtabs_state;

typedef struct { float hover, slot_hover, xshow, focus; cui_spring x; uint32_t seq; } cui__dtab_state;

typedef struct { cui_color bg, border; float r; bool full; } cui__folder_paint;

/* 选中的标签：一张向下方正文敞开的凸起纸片，所以不画下边缘，
 * 用填充盖住条带的基线 */
static void cui__paint_folder(cui_ctx *ui, cui_node *n, void *data) {
    cui__folder_paint *p = data;
    cui_rect r = n->rect;
    cui_corners c = { p->r, p->r, p->full ? p->r : 0, p->full ? p->r : 0 };
    if (p->full) { cui_draw_rect_border(ui, r, c, p->bg, p->border, 1); return; }
    cui_push_clip(ui, r);
    cui_draw_rect_border(ui, (cui_rect){ r.x, r.y, r.w, r.h + 4 }, c, p->bg, p->border, 1);
    cui_pop_clip(ui);
}

typedef struct { cui_color c; float alpha; } cui__dirty_dot_paint;
static void cui__paint_dirty_dot(cui_ctx *ui, cui_node *n, void *data) {
    cui__dirty_dot_paint *p = data;
    if (p->alpha <= 0.01f) return;
    cui_vec2 ctr = { n->rect.x + n->rect.w * 0.5f, n->rect.y + n->rect.h * 0.5f };
    cui_draw_circle(ui, ctr, 4.0f, cui_alpha(p->c, p->alpha));
}

/* 标签条的一帧：各阶段共享的东西 */
typedef struct {
    cui_ctx *ui;
    const cui_doc_tabs_opts *o;
    cui_doc_tabs_result *res;
    cui_id id, sid;                     /* 条带本身及其滚动区 */
    cui__dtabs_state *st;
    const cui_doc_tab *tabs; int count;
    int *selected;                      /* 应用给出的选中项，本帧就按它绘制 */
    int sel;                            /* 处理完本帧输入后的选中项 */
    cui_id *tid;                        /* 每个标签的 id */
    float *left, *wid;                  /* 每个标签的 x 和宽度（上一帧） */
    bool have;                          /* 每个标签都有上一帧的几何 */
    int pose_from, pose_to;             /* 正在拖动：拖的是哪个标签、会落在哪里 */
    float pose_x;                       /* 以及被拖动标签的 x */
} cui__dtf;

/* 身份与上一帧的几何 */
static void cui__dtf_geometry(cui__dtf *f) {
    cui_ctx *ui = f->ui;
    int count = f->count;
    size_t nn = (size_t)(count > 0 ? count : 1);
    f->tid = cui__frame_alloc(ui, sizeof(cui_id) * nn);
    f->left = cui__frame_alloc(ui, sizeof(float) * nn); f->wid = cui__frame_alloc(ui, sizeof(float) * nn);
    f->have = count > 0;
    for (int k = 0; k < count; k++) {
        const char *t = f->tabs[k].title;
        f->tid[k] = t && t[0] ? cui_make_id(ui, t) : cui__hash(&k, sizeof k, f->id ^ 0xD7Bu);
        if (!cui__has_prev_rect(ui, f->tid[k])) { f->have = false; f->left[k] = f->wid[k] = 0; continue; }
        cui_rect r = cui__prev_rect(ui, f->tid[k]);
        f->left[k] = r.x; f->wid[k] = r.w;
    }
}

/* 窗口级快捷键（需显式开启）：Ctrl+Tab 与 Ctrl+PageDown、Ctrl+Shift+Tab 与
 * Ctrl+PageUp；Ctrl+W 关闭 */
static void cui__dtf_shortcuts(cui__dtf *f) {
    cui_ctx *ui = f->ui;
    int count = f->count, cur = *f->selected;
    bool valid = cur >= 0 && cur < count;
    if (cui_shortcut(ui, CUI_MOD_CTRL, CUI_KEY_TAB) || cui_shortcut(ui, CUI_MOD_CTRL, CUI_KEY_PAGE_DOWN)) {
        f->sel = valid ? (f->sel + 1) % count : 0;
        ui->kpressed[CUI_KEY_TAB] = ui->kpressed[CUI_KEY_PAGE_DOWN] = 0;
    }
    if (cui_shortcut(ui, CUI_MOD_CTRL | CUI_MOD_SHIFT, CUI_KEY_TAB) || cui_shortcut(ui, CUI_MOD_CTRL, CUI_KEY_PAGE_UP)) {
        f->sel = valid ? (f->sel + count - 1) % count : count - 1;
        ui->kpressed[CUI_KEY_TAB] = ui->kpressed[CUI_KEY_PAGE_UP] = 0;
    }
    if (!f->o->no_close && valid && !f->tabs[cur].no_close &&
        cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_W)) { f->res->close = cur; ui->kpressed[CUI_KEY_W] = 0; }
    if (f->o->new_tab && cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_T)) { f->res->new_tab = true; ui->kpressed[CUI_KEY_T] = 0; }
    if (f->sel != cur && valid && ui->focus == f->tid[cur]) ui->focus = f->tid[f->sel];   /* 焦点原本在条带上时跟随移动 */
}

/* 落子或移动之后：被移动的标签从原处滑过去，起点为 `from_x` */
static void cui__dtf_glide_moved(cui__dtf *f, int from, int to, float from_x) {
    float new_x = to > from ? f->left[to] + f->wid[to] - f->wid[from] : f->left[to];
    f->st->dropped = f->tid[from];
    f->st->drop_off = from_x - new_x;
    f->st->seq++;
    f->st->seq_frame = f->ui->frame + 1;
}

/* 焦点标签上的按键（只有选中的标签在 Tab 序列里）：方向键、Home 和 End
 * 用于选择，Shift+方向键移动标签，Delete 关闭它 */
static void cui__dtf_keys(cui__dtf *f) {
    cui_ctx *ui = f->ui;
    int sel = f->sel, count = f->count;
    int m = ui->mods & (CUI_MOD_CTRL | CUI_MOD_ALT | CUI_MOD_SUPER | CUI_MOD_SHIFT);
    int to = -1;
    bool move = false;
    if (cui_key_pressed(ui, CUI_KEY_LEFT) && sel > 0) { to = sel - 1; move = m == CUI_MOD_SHIFT; }
    if (cui_key_pressed(ui, CUI_KEY_RIGHT) && sel < count - 1) { to = sel + 1; move = m == CUI_MOD_SHIFT; }
    if (cui_key_pressed(ui, CUI_KEY_HOME) && !m) to = 0;
    if (cui_key_pressed(ui, CUI_KEY_END) && !m) to = count - 1;
    if (to >= 0 && (m == 0 || move) && to != sel) {
        if (move && !f->o->no_reorder) {
            /* 选中项在下面跟随；被移动的标签从原槽位滑过去 */
            f->res->move_from = sel; f->res->move_to = to;
            if (f->have) cui__dtf_glide_moved(f, sel, to, f->left[sel]);
        } else if (!move) {
            ui->focus = f->tid[to];
            f->sel = to;
        }
        ui->focus_visible = true;
    }
    if (cui_key_pressed(ui, CUI_KEY_DELETE) && !f->o->no_close && !m &&
        !(sel >= 0 && sel < count && f->tabs[sel].no_close)) { f->res->close = f->sel; ui->focus_visible = true; }
    ui->kpressed[CUI_KEY_LEFT] = ui->kpressed[CUI_KEY_RIGHT] = ui->kpressed[CUI_KEY_HOME] = ui->kpressed[CUI_KEY_END] = 0;
}

/* 拖动标签：可重排列表的模式，只是沿 x 轴 */
static void cui__dtf_drag(cui__dtf *f) {
    cui_ctx *ui = f->ui;
    cui__dtabs_state *st = f->st;
    int count = f->count;
    const float *left = f->left, *wid = f->wid;
    if (st->pending && ui->mdown[0] && fabsf(ui->mx - st->press_x) > 4 && f->have && st->press_pos < count) {
        st->pending = false;
        st->from = st->to = st->press_pos;
        st->grab = st->press_x - left[st->from];
    }
    if (!ui->mdown[0]) st->pending = false;
    if (st->from >= 0 && f->have) {
        int from = st->from;
        float lo = left[0], hi = left[count - 1] + wid[count - 1] - wid[from];
        float x0 = cui__clampf(ui->mx - st->grab, lo, CUI_MAX(lo, hi));
        /* 标签宽度不一致，所以由前缘决定：被拖标签的边缘越过
         * 某个标签的中线，就算越过了它 */
        int to = from;
        for (int k = from + 1; k < count; k++) if (x0 + wid[from] > left[k] + wid[k] * 0.5f) to = k;
        for (int k = from - 1; k >= 0; k--) if (x0 < left[k] + wid[k] * 0.5f) to = k;
        st->to = to;
        /* 靠近可滚动条带的边缘时，继续滚动 */
        cui_rect vr = cui__prev_rect(ui, f->sid);
        cui_scroll_state *ss = cui_state(ui, f->sid, sizeof *ss);
        if (vr.w > 0 && ss->content_w > ss->view_w + 0.5f) {
            float edge = 28, speed = 520 * ui->dt;
            if (ui->mx < vr.x + edge) { ss->tx -= speed; ui->animating = true; }
            if (ui->mx > vr.x + vr.w - edge) { ss->tx += speed; ui->animating = true; }
        }
        f->pose_from = from; f->pose_to = to; f->pose_x = x0;
        if (!ui->mdown[0]) {   /* 落子 */
            cui__dtab_state *ds = cui_state(ui, f->tid[from] ^ 0x1u, sizeof *ds);
            if (to != from) {
                f->res->move_from = from; f->res->move_to = to;
                cui__dtf_glide_moved(f, from, to, x0);
            } else {
                ds->x.x = x0 - left[from]; ds->x.v = 0;   /* 滑回自己的槽位 */
                f->pose_from = f->pose_to = -1;
            }
            st->from = -1;
        }
    }
    if (st->from >= 0 && !ui->mdown[0]) st->from = -1;
    if (st->from >= 0) ui->active = f->id;   /* 拖动期间保持指针 */
}

/* 条带横向滚动：新选中的标签滚进视野，普通滚轮直接滚 */
static void cui__dtf_scroll_strip(cui__dtf *f, cui_scroll_state *ss) {
    cui_ctx *ui = f->ui;
    cui__dtabs_state *st = f->st;
    int shown_sel = f->sel;
    if (shown_sel >= 0 && shown_sel < f->count && st->last_sel != shown_sel + 1 && ss->content_w > ss->view_w + 0.5f && f->have) {
        cui_rect vr = cui__prev_rect(ui, f->sid);
        if (vr.w > 0) {
            float margin = 24;
            if (f->left[shown_sel] < vr.x) ss->tx -= vr.x - f->left[shown_sel] + margin;
            else if (f->left[shown_sel] + f->wid[shown_sel] > vr.x + vr.w) ss->tx += f->left[shown_sel] + f->wid[shown_sel] - (vr.x + vr.w) + margin;
            /* 只在它真能兑现时才记住：新标签出现的那一帧，
             * content_w 描述的仍是上一条带 */
            st->last_sel = shown_sel + 1;
        }
    }
    if (ui->scroll_dy != 0 && ui->scroll_dx == 0 && ss->content_w > ss->view_w + 0.5f) {
        cui_rect vr = cui__prev_rect(ui, f->sid);
        if (vr.w > 0 && cui__rect_contains(vr, ui->mx, ui->my)) {
            ss->tx -= ui->scroll_dy * 44;
            ss->last_activity = ui->time;
            ui->scroll_dy = 0;
        }
    }
}

/* 标签 k 滑向哪里：落子后每个标签重排一次；拖动过程中，位于
 * 被拖标签槽位与落点之间的标签会让位 */
static void cui__dtf_tab_motion(cui__dtf *f, cui__dtab_state *ts, int k) {
    cui_ctx *ui = f->ui;
    cui__dtabs_state *st = f->st;
    if (ts->seq != st->seq && ui->frame >= st->seq_frame) {   /* 落子之后：每个标签已经在新槽位上 */
        ts->x.x = f->tid[k] == st->dropped ? st->drop_off : 0;
        ts->x.v = 0;
        ts->seq = st->seq;
    }
    bool dragged = f->pose_from == k;
    float target = 0;
    if (f->pose_from >= 0 && !dragged) {
        float shift = f->wid[f->pose_from] + CUI__DTAB_GAP;
        if (f->pose_from < f->pose_to && k > f->pose_from && k <= f->pose_to) target = -shift;
        if (f->pose_from > f->pose_to && k >= f->pose_to && k < f->pose_from) target = shift;
    }
    if (dragged) { ts->x.x = f->pose_x - f->left[k]; ts->x.v = 0; }
    else cui__spring(ui, &ts->x, target, CUI_SPRING_SMOOTH);
}

/* 关闭按钮的槽位：悬停、获得焦点或标签被选中时显示叉号；标签有
 * 未保存改动时，这个位置显示一个圆点 */
static void cui__dtf_build_close(cui_ctx *ui, const cui_doc_tab *tb, const cui__dtab_state *ts, cui_id cid, cui_interact sr) {
    int slot = cui__node_new(ui, cid);
    cui_node *s = &ui->nodes[slot];
    s->dir = CUI_STACK; s->align = CUI_ALIGN_CENTER; s->justify = CUI_JUSTIFY_CENTER;
    s->w = CUI_PX(20); s->h = CUI_PX(20);
    s->radius = CUI_CORNERS(CUI__R_SMALL);
    s->bg = sr.pressed ? CUI_C(ui, ACTIVE) : cui_alpha(CUI_C(ui, HOVER), ts->slot_hover * 1.6f);
    s->self_align = CUI_ALIGN_CENTER;
    cui__mark_interactive(ui, slot, 0);
    if (sr.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, slot);
    cui__icon_node(ui, CUI_ICON_X, 14, cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), ts->slot_hover));
    ui->nodes[ui->node_count - 1].opacity = CUI_MAX(0.001f, ts->xshow);
    int dot = cui__leaf(ui, 0, CUI_PX(20), CUI_PX(20));
    cui__dirty_dot_paint *dp = CUI_PAINT_DATA(ui, cui__dirty_dot_paint);
    dp->c = CUI_C(ui, TEXT_SECONDARY);
    dp->alpha = tb->dirty ? 1.0f - ts->xshow : 0.0f;
    ui->nodes[dot].paint = cui__paint_dirty_dot;
    ui->nodes[dot].paint_data = dp;
    cui__close(ui);
}

/* 标签 k：输入（选中、起拖、用中键或叉号关闭）、动效、节点 */
static void cui__dtf_build_tab(cui__dtf *f, int k, int vis_sel, float rad, float fs) {
    cui_ctx *ui = f->ui;
    const cui_doc_tabs_opts *o = f->o;
    cui__dtabs_state *st = f->st;
    const cui_doc_tab *tb = &f->tabs[k];
    cui_id tid = f->tid[k];
    bool active = k == vis_sel;
    cui_id cid = tid ^ 0xC105Eu;
    /* 这一页到底关不关得掉：整条带子没有关闭按钮，或这一页自己声明常驻
     * （例如串口页的主页），都算没有 x。 */
    bool closed = !o->no_close && !tb->no_close;
    cui_interact sr;
    memset(&sr, 0, sizeof sr);
    if (closed) sr = cui__interact(ui, cid, CUI_IF_KEEP_FOCUS);
    cui_interact tr = cui__interact(ui, tid, active ? CUI_IF_FOCUSABLE : CUI_IF_KEEP_FOCUS);
    if (tr.hovered && ui->mpressed[CUI_MOUSE_LEFT]) {
        if (f->sel != k) { f->sel = k; ui->focus = tid; ui->focus_visible = false; }
        if (!o->no_reorder) { st->pending = true; st->press_x = ui->mx; st->press_pos = k; }
    }
    if (closed && (ui->hot == tid || ui->hot == cid) && ui->mpressed[CUI_MOUSE_MIDDLE] && st->from < 0) f->res->close = k;
    if (sr.clicked) f->res->close = k;

    cui__dtab_state *ts = cui_state(ui, tid ^ 0x1u, sizeof *ts);
    cui__dtf_tab_motion(f, ts, k);
    bool dragged = f->pose_from == k;
    bool hov = (tr.hovered || sr.hovered) && f->pose_from < 0;
    bool want_x = closed && (hov || tr.focus_visible || (active && !tb->dirty));
    cui__tween(ui, &ts->hover, hov ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &ts->slot_hover, sr.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &ts->xshow, want_x ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &ts->focus, tr.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);

    int i = cui__node_new(ui, tid);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 8;
    n->h = CUI_PX(CUI__DTAB_H);
    n->pad[3] = 12;
    n->pad[1] = closed ? 6.0f : 12.0f;
    n->radius.tl = n->radius.tr = rad;
    n->self_align = CUI_ALIGN_END;
    n->tx = ts->x.x;
    if (active || dragged) {
        cui__folder_paint *fp = CUI_PAINT_DATA(ui, cui__folder_paint);
        fp->bg = active ? CUI_C(ui, SURFACE) : CUI_C(ui, SURFACE_RAISED);
        fp->border = CUI_C(ui, BORDER);
        fp->r = rad;
        fp->full = dragged;
        n->paint = cui__paint_folder;
        n->paint_data = fp;
    } else {
        n->bg = cui_alpha(CUI_C(ui, HOVER), ts->hover);
    }
    if (dragged) {
        n->elevation = CUI_ELEVATION_FLOATING;
        n->elevation_alpha = st->lift.x;
        n->radius.br = n->radius.bl = rad;
        n->flags |= CUI_NF_ON_TOP;
    }
    cui__mark_interactive(ui, i, active ? CUI_IF_FOCUSABLE : 0);
    if (tr.hovered || dragged) cui__set_cursor(ui, dragged ? CUI_CURSOR_MOVE : CUI_CURSOR_HAND);
    cui__open(ui, i);
    cui_color fg = active ? CUI_C(ui, FOREGROUND) : cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), ts->hover * 0.7f);
    if (tb->icon) cui__icon_node(ui, tb->icon, 14, active ? CUI_C(ui, FOREGROUND) : CUI_C(ui, TEXT_SECONDARY));
    const char *title = tb->title ? tb->title : "";
    int t = cui__text_node(ui, title, cui__display_len(title), CUI_FONT_BODY, fs, fg, false);
    ui->nodes[t].line_height = 1.3f;
    ui->nodes[t].max_w = 200;
    if (closed) cui__dtf_build_close(ui, tb, ts, cid, sr);
    cui__close(ui);
    cui__focus_ring(ui, i, ts->focus);
    if (closed) {
        ui->last_id = cid;
        cui_tooltip(ui, o->shortcuts && active ? (CUI_MOD_PRIMARY == CUI_MOD_SUPER ? "关闭  \xc2\xb7  Cmd W" : "关闭  \xc2\xb7  Ctrl W") : "Close");
    }
    ui->last_id = tid;
    ui->last_node = i;
    if (tb->tooltip && st->from < 0) cui_tooltip(ui, tb->tooltip);
}

/* 末尾的 + 按钮：Chrome 把它摆在最后一个标签之后，条带溢出时也
 * 让它留在屏幕上（此时标签从它下面滚过） */
typedef struct { float hover; } cui__dtab_add_state;

static void cui__dtf_build_new_tab(cui__dtf *f, float side) {
    cui_ctx *ui = f->ui;
    cui_id pid = f->id ^ 0x9E7Bu;
    cui_interact r = cui__interact(ui, pid, CUI_IF_KEEP_FOCUS);
    cui__dtab_add_state *st = cui_state(ui, pid ^ 0x1u, sizeof *st);
    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    if (r.clicked) f->res->new_tab = true;

    /* 放在哪里：紧接最后一个标签的右边缘，但绝不超出条带 ——
     * 行给它留了自己的槽位，所以标签会在它之前停住，
     * 它也就总在屏幕上（见行右端的占位块） */
    cui_rect vr = cui__prev_rect(ui, f->sid);
    float x = 4.0f;
    if (f->count > 0 && f->have) x = f->left[f->count - 1] + f->wid[f->count - 1] - vr.x + 4;
    if (vr.w > 0) x = cui__clampf(x, 4.0f, CUI_MAX(4.0f, vr.w));

    /* 底框留在条带中线上，动的是字形本身：静息时一个光秃秃的 +
     * 没有框可对中，于是下沉一个行内边距，落在标签自己的中心上
     * （与它们的关闭叉号同高）；悬停或按下时圆角底框淡入，
     * + 升进框中 */
    float rest = (1.0f - st->hover) * CUI__DTAB_TOPPAD;

    int i = cui__absolute(ui, pid, x, (CUI__DTAB_H - side) * 0.5f, side, side);
    cui_node *n = &ui->nodes[i];
    n->flags |= CUI_NF_OVERLAY;   /* 盖在滚动区之上：标签不会渗到它下面 */
    n->dir = CUI_STACK; n->align = CUI_ALIGN_CENTER; n->justify = CUI_JUSTIFY_CENTER;
    n->radius = CUI_CORNERS(CUI__R_SMALL);
    n->bg = r.pressed ? CUI_C(ui, ACTIVE) : cui_alpha(CUI_C(ui, HOVER), st->hover * 1.6f);
    cui__mark_interactive(ui, i, 0);
    cui__open(ui, i);
    cui__icon_node(ui, CUI_CODICON_ADD, 14,
                   cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), st->hover));
    ui->nodes[ui->node_count - 1].ty = rest;   /* 在框内滑动，命中框始终不动 */
    cui__close(ui);
    ui->last_id = pid;
    if (r.hovered) cui_tooltip(ui, "新建标签页");
}

cui_doc_tabs_result cui_doc_tabs_ex(cui_ctx *ui, const char *id_str, const cui_doc_tab *tabs, int count, int *selected, const cui_doc_tabs_opts *o) {
    cui_doc_tabs_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_doc_tabs_result res;
    res.changed = false; res.close = -1; res.move_from = -1; res.move_to = -1;
    res.new_tab = false;
    int sel_local = 0;
    if (!selected) selected = &sel_local;
    if (!tabs || count < 0) count = 0;
    cui__dtf f;
    memset(&f, 0, sizeof f);
    f.ui = ui; f.o = o; f.res = &res; f.tabs = tabs; f.count = count; f.selected = selected;
    f.id = cui_make_id(ui, id_str);
    f.sid = f.id ^ 0xD0C7u;
    cui__dtabs_state *st = f.st = cui_state(ui, f.id, sizeof *st);
    if (!st->init) { st->from = -1; st->init = true; }
    if (st->from >= count) { st->from = -1; st->pending = false; }
    if (st->press_pos >= count) st->pending = false;
    cui_push_id(ui, id_str);
    cui__dtf_geometry(&f);
    f.sel = *selected;

    /* 输入 */
    if (o->shortcuts && (count > 0 || o->new_tab)) cui__dtf_shortcuts(&f);
    bool valid = *selected >= 0 && *selected < count;
    if (valid && f.sel == *selected && ui->focus == f.tid[f.sel] && !cui__keys_covered(ui)) cui__dtf_keys(&f);
    f.pose_from = f.pose_to = -1;
    if (!o->no_reorder) cui__dtf_drag(&f);
    cui__spring(ui, &st->lift, st->from >= 0 ? 1.0f : 0.0f, CUI_SPRING_SNAPPY);
    int vis_sel = *selected;   /* 本帧按应用给出的顺序绘制 */
    cui_scroll_state *ss = cui_state(ui, f.sid, sizeof *ss);
    cui__dtf_scroll_strip(&f, ss);

    /* 构建 */
    bool plus = o->new_tab;
    float side = plus ? (o->new_tab_width > 0 ? o->new_tab_width : 24.0f) : 0;
    cui_box sb;
    memset(&sb, 0, sizeof sb);
    sb.width = CUI_FILL;
    /* + 在滚动区之外，所以必须锚定在一个横跨整条带的东西上：
     * 一个普通行，让滚动区填满它 */
    if (plus) {
        cui_box wb;
        memset(&wb, 0, sizeof wb);
        wb.dir = CUI_ROW;
        wb.width = CUI_FILL;
        wb.height = CUI_PX(CUI__DTAB_H);
        wb.gap = 0;
        wb.align = CUI_ALIGN_END;
        cui_box_begin(ui, &wb);
        sb.height = CUI_FILL;
    }
    int col = cui__scroll_begin_ex(ui, f.sid, &sb, true);
    cui_node *cn = &ui->nodes[col];
    cn->flags &= ~(uint32_t)CUI_NF_SCROLL_Y;
    cn->self_align = CUI_ALIGN_STRETCH;
    cui__bar_edge(ui, col, false);
    ss->fade = cui__backdrop(ui);   /* 条带自身没有填充：淡入它所处的位置 */
    int row = cui__node_new(ui, f.id ^ 0x5707u);
    cui_node *rn = &ui->nodes[row];
    rn->dir = CUI_ROW; rn->align = CUI_ALIGN_END; rn->gap = CUI__DTAB_GAP;
    rn->pad[0] = CUI__DTAB_TOPPAD; rn->pad[1] = rn->pad[3] = 6;
    cui__open(ui, row);
    float rad = CUI__R_ITEM(ui);
    float fs = cui__fs(ui, ui->theme.text_body);
    for (int k = 0; k < count; k++) cui__dtf_build_tab(&f, k, vis_sel, rad, fs);
    cui__close(ui);
    cui__scroll_end_ex(ui);
    if (plus) {
        /* + 按钮自己的槽位：它从滚动区里拿走宽度，这样
         * 标签是在它前面滚动，而不是钻到它下面 */
        cui__leaf(ui, 0, CUI_PX(side + 4), CUI_FIT);
        cui__dtf_build_new_tab(&f, side);
        cui_box_end(ui);
    }
    cui_pop_id(ui);

    /* 选中项跟随移动，应用只需要挪自己的数组 */
    int sel = f.sel;
    if (res.move_from >= 0) {
        int mf = res.move_from, mt = res.move_to;
        if (sel == mf) sel = mt;
        else if (mf < mt && sel > mf && sel <= mt) sel--;
        else if (mf > mt && sel >= mt && sel < mf) sel++;
    }
    if (sel != *selected) { *selected = sel; res.changed = true; }
    ui->last_id = f.id;
    return res;
}
