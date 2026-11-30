/*
 * cui_status_ext 的实现：状态栏里的紧凑复选框、开关、单选按钮、单选组与下拉选择。
 *
 * 为什么另起一套而不是给原组件加 .compact
 * --------------------------------------
 * 原组件的尺寸不是随手写的常量，而是和「表单行」这个上下文绑在一起的：复选框 18 点
 * 是为了与正文 13 点相称，选择框取 CUI_SIZE_MD 的 36 点是为了让点击目标够大。状态栏
 * 是另一套上下文：条目 22 点高、文字 text_sm、左右各 6 点内边距，所有东西都必须比
 * 正文小一号才不把栏撑开。如果把「小」做成原组件的分支，分支会渗进绘制、测量、命中
 * 三层；而且同一帧里表单和状态栏可能同时存在，分支还要记住“我正在谁里面”。所以这
 * 里用同一套内部原语重写一遍，只共享主题与动效常量。
 *
 * 尺寸（点）
 * ----------
 *   行高 18          状态栏条目 22，上下各留 2 点，悬停底不会顶到栏的上下边缘
 *   复选框 12        原 18；圆角 3.5，勾线 1.6
 *   开关 22×12       原 36×20；滑块 8，内边距 2
 *   单选 12          原 18；圆点 5.6
 *   控件与文字 5     原 10 / 12
 *   选择框高 18      原 36（CUI_SIZE_MD）；列表项 24（原 32）
 *
 * 宽度预算
 * --------
 * 状态栏在窗口变窄时会「先只留图标、再从末尾省掉条目」（cui_chrome.c 的
 * cui__status_fits）。扩展控件同样要参与这笔账，否则栏以为还装得下、实际却被裁掉半
 * 个。因此每个函数在动手建节点之前先把自己整块宽度记进预算，放不下就整块不画——单
 * 选组尤其要整组一起走，只留前半个选项会让人以为后面的选项被删了。
 *
 * 与 CUI 原组件一致的细节
 * -----------------------
 *   · 悬停底用 HOVER、按下用 ACTIVE，与 cui_status_bar_item 完全同色；
 *   · 勾选/开启用与 cui_controls 相同的弹簧参数（0.26 s，选中略带回弹、取消不回弹）；
 *   · 键盘焦点环画在整行上（18 点高的圆角），而不是 12 点的控件上——小控件上套环会
 *     显得比控件本身还重；
 *   · 禁用统一 CUI__DISABLED，并吞掉点击。
 */
#include "cui_status_ext.h"
#include "cui_internal.h"

/* 一行的高度：状态栏条目 22，上下各留 2 点。 */
#define CUI__SBC_ROW_H 18.0f
/* 复选框与单选按钮的方框边长。 */
#define CUI__SBC_BOX 12.0f
/* 开关轨道。 */
#define CUI__SBC_SWITCH_W 22.0f
#define CUI__SBC_SWITCH_H 12.0f
/* 控件与文字之间。 */
#define CUI__SBC_GAP 5.0f
#define CUI__SBC_SWITCH_GAP 6.0f
/* 悬停底的内边距，也是行与行之间的呼吸。 */
#define CUI__SBC_PAD 3.0f
/* 单选组里两项之间（不含各自 3 点内边距）。 */
#define CUI__SBC_GROUP_GAP 2.0f
/* 下拉触发器与列表项。 */
#define CUI__SBC_SELECT_H 18.0f
#define CUI__SBC_MENU_H 24.0f
#define CUI__SBC_MENU_PAD 8.0f
#define CUI__SBC_R 4.0f

/* ------------------------------------------------------------------------ */
/* 复选框 / 开关 / 单选按钮                                                  */
/* ------------------------------------------------------------------------ */

typedef struct {
    float hover, focus;
    cui_spring on;      /* 0..1 选中程度 */
    cui_spring press;   /* 0..1 按下程度，只有开关用得到 */
    bool init;
} cui__sbc_toggle_state;

typedef struct {
    float t, v, hover, press;
    int kind;           /* 0 复选框，1 开关，2 单选按钮 */
} cui__sbc_toggle_paint;

static void cui__sbc_paint_toggle(cui_ctx *ui, cui_node *n, void *data) {
    cui__sbc_toggle_paint *p = data;
    cui_rect r = n->rect;
    cui_color on = CUI_C(ui, CONTROL_ON);
    cui_color glyph = CUI_C(ui, CONTROL_GLYPH);
    float t = cui__clampf(p->t, 0, 1);
    if (p->kind == 0) {
        /* 方框：和原复选框同构，只是边长与圆角、勾线按 12 点重定 */
        cui_corners rad = CUI_CORNERS(3.5f);
        cui_color border = cui__control_edge(ui, p->hover);
        cui_draw_rect_border(ui, r, rad, cui_mix(CUI_C(ui, SURFACE), on, t), cui_mix(border, on, t), 1);
        cui__draw_check(ui, r, t, 1.6f, glyph);
    } else if (p->kind == 1) {
        /* 轨道与滑块：滑块按下时向行进方向伸长、变细，松手回圆 */
        float h = r.h;
        cui_color track = cui_mix(CUI_C(ui, CONTROL_TRACK), CUI_C(ui, CONTROL_TRACK_HOVER), p->hover);
        cui_draw_rect(ui, r, CUI_CORNERS(h * 0.5f), cui_mix(track, on, t));
        float pad = 2.0f, d = CUI_MAX(4.0f, h - pad * 2.0f);
        float stretch = p->press * 2.0f;
        float tw = d + stretch;
        float travel = CUI_MAX(0.0f, r.w - pad * 2.0f - tw);
        float x = r.x + pad + travel * t;
        /* 移动中按速度轻微拉伸，落定时恢复圆润；锚在出发端，绝不探出轨道 */
        float speed = fabsf(p->v) * CUI_MAX(travel, 1.0f);
        float sx = 1.0f + CUI_MIN(0.22f, speed / 1200.0f), sy = 1.0f / sx;
        float thw = tw * sx, thh = d * sy;
        x = cui__clampf(x - (thw - tw) * t, r.x + pad, r.x + r.w - pad - thw);
        if (n->rtl) x = r.x + r.w - (x - r.x) - thw;
        /* 8 点的滑块上只留一圈贴着边缘的影：原来给 20 点滑块的两层柔和阴影在这个
         * 尺寸会糊成一团灰晕，把滑块本身吃掉 */
        cui_rect th = { x, r.y + (r.h - thh) * 0.5f, thw, thh };
        cui_vec2 o1 = { 0, 1 };
        cui_draw_shadow(ui, th, CUI_CORNERS(d * 0.5f), 1.0f, 0, o1, cui__rgba(0, 0, 0, ui->mode == CUI_THEME_DARK ? 70 : 28));
        cui_color thumb = cui_mix(CUI_C(ui, CONTROL_THUMB), CUI_C(ui, CONTROL_THUMB_ON), t);
        cui_draw_rect_border(ui, th, CUI_CORNERS(thh * 0.5f), thumb, cui__rgba(0, 0, 0, 18), 0.5f);
    } else {
        /* 单选：圆框 + 圆点，圆点略微弹出后回落 */
        float rr = r.w * 0.5f;
        cui_color border = cui__control_edge(ui, p->hover);
        cui_draw_rect_border(ui, r, CUI_CORNERS(rr), cui_mix(CUI_C(ui, SURFACE), on, t), cui_mix(border, on, t), 1);
        float dot = 5.6f * CUI_MAX(0.0f, p->t);
        if (dot > 0.2f) {
            cui_vec2 c = { r.x + rr, r.y + rr };
            cui_draw_circle(ui, c, dot * 0.5f, glyph);
        }
    }
}

/* 标签的文字宽度（与状态栏条目同一字体、同一字号） */
static float cui__sbc_text_w(cui_ctx *ui, const char *label) {
    if (!label || !label[0]) return 0;
    return cui__text_width(ui, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), label, cui__display_len(label), true);
}

/* 一个控件的宽度：左右内边距 + 控件 + 间距 + 文字 */
static float cui__sbc_toggle_w(cui_ctx *ui, int kind, const char *label) {
    float cw = kind == 1 ? CUI__SBC_SWITCH_W : CUI__SBC_BOX;
    float lw = cui__sbc_text_w(ui, label);
    float gap = lw > 0 ? (kind == 1 ? CUI__SBC_SWITCH_GAP : CUI__SBC_GAP) : 0;
    return CUI__SBC_PAD * 2 + cw + gap + lw;
}

/* 建一行 [控件][标签]。reserve 为 false 时不动状态栏的预算（单选组已经整组预留过）。 */
static bool cui__sbc_toggle_row(cui_ctx *ui, cui_id id, int kind, const char *label, bool checked,
                                const cui_status_check_opts *o, bool reserve) {
    bool disabled = o->disabled || cui_is_disabled(ui);
    float lw = cui__sbc_text_w(ui, label);
    if (reserve) {
        bool icon_only = false;
        if (!cui__status_fits(ui, cui__sbc_toggle_w(ui, kind, label), false, 0, &icon_only)) return false;
    }

    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    cui_pop_disabled(ui);

    cui__sbc_toggle_state *st = cui_state(ui, id, sizeof *st);
    float target = checked ? 1.0f : 0.0f;
    if (!st->init) { st->on.x = target; st->init = true; }
    if (r.clicked) target = 1.0f - target;
    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &st->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
    if (kind == 1) cui__spring(ui, &st->on, target, CUI_SPRING_SMOOTH);
    else if (r.keyboard_activate) cui__spring(ui, &st->on, target, 0.2f, 0.0f);   /* 按键直接切换 */
    else cui__spring(ui, &st->on, target, 0.26f, target > 0.5f ? 0.22f : 0.0f);   /* 勾选时略有回弹；取消勾选时没有 */
    if (kind == 1) cui__spring(ui, &st->press, r.pressed ? 1.0f : 0.0f, CUI_SPRING_SNAPPY);

    float cw = kind == 1 ? CUI__SBC_SWITCH_W : CUI__SBC_BOX;
    float ch = kind == 1 ? CUI__SBC_SWITCH_H : CUI__SBC_BOX;
    float gap = lw > 0 ? (kind == 1 ? CUI__SBC_SWITCH_GAP : CUI__SBC_GAP) : 0;

    int row = cui__node_new(ui, id);
    cui_node *rn = &ui->nodes[row];
    rn->dir = CUI_ROW;
    rn->align = CUI_ALIGN_CENTER;
    rn->gap = gap;
    rn->h = CUI_PX(CUI__SBC_ROW_H);
    rn->pad[1] = rn->pad[3] = CUI__SBC_PAD;
    rn->radius = CUI_CORNERS(CUI__SBC_R);
    rn->self_align = CUI__ALIGN_NOSTRETCH;
    rn->bg = r.pressed ? CUI_C(ui, ACTIVE) : cui_alpha(CUI_C(ui, HOVER), st->hover);
    rn->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, row, CUI_IF_FOCUSABLE);
    if (r.hovered && !disabled) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, row);
    int ctl = cui__leaf(ui, 0, CUI_PX(cw), CUI_PX(ch));
    ui->nodes[ctl].self_align = CUI_ALIGN_CENTER;
    cui__sbc_toggle_paint *p = CUI_PAINT_DATA(ui, cui__sbc_toggle_paint);
    p->t = st->on.x; p->v = st->on.v; p->hover = st->hover; p->press = st->press.x;
    p->kind = kind;
    ui->nodes[ctl].paint = cui__sbc_paint_toggle;
    ui->nodes[ctl].paint_data = p;
    if (lw > 0) {
        /* 只有单选按钮用“选中”提亮标签：一组里哪个是当前值，靠文字色比靠 12 点的
         * 小圆点更容易扫到。复选框与开关的状态由控件本身说明，标签保持二级色，
         * 否则一条状态栏里会同时有好几处抢眼的前景色。 */
        float k = cui__clampf(st->hover, 0, 1);
        if (kind == 2) k = CUI_MAX(k, cui__clampf(st->on.x, 0, 1));
        int t = cui__text_node(ui, label, cui__display_len(label), CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm),
                               cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), k), false);
        ui->nodes[t].line_height = 1.25f;
    }
    cui__close(ui);
    cui__focus_ring(ui, row, st->focus);
    ui->last_id = id;
    if (o->tooltip) cui_tooltip(ui, o->tooltip);
    return r.clicked && !disabled;
}

bool cui_status_bar_checkbox_ex(cui_ctx *ui, const char *id_str, const char *label, bool *value, const cui_status_check_opts *o) {
    cui_status_check_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!label) label = "";
    cui_id id = cui_make_id(ui, id_str) ^ 0x5CB00001u;
    if (cui__sbc_toggle_row(ui, id, 0, label, *value, o, true)) { *value = !*value; return true; }
    return false;
}

bool cui_status_bar_switch_ex(cui_ctx *ui, const char *id_str, const char *label, bool *value, const cui_status_check_opts *o) {
    cui_status_check_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!label) label = "";
    cui_id id = cui_make_id(ui, id_str) ^ 0x5CB00002u;
    if (cui__sbc_toggle_row(ui, id, 1, label, *value, o, true)) { *value = !*value; return true; }
    return false;
}

bool cui_status_bar_radio_ex(cui_ctx *ui, const char *id_str, const char *label, int *value, int option, const cui_status_check_opts *o) {
    cui_status_check_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!label) label = "";
    cui_id id = cui__hash(&option, sizeof option, cui_make_id(ui, id_str) ^ 0x5CB00003u);
    if (cui__sbc_toggle_row(ui, id, 2, label, *value == option, o, true)) {
        if (*value == option) return false;
        *value = option;
        return true;
    }
    return false;
}

bool cui_status_bar_radio_group_ex(cui_ctx *ui, const char *id_str, const char *const *items, int count, int *index, const cui_status_check_opts *o) {
    cui_status_check_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!items || count <= 0) return false;
    /* 整组先记一笔账：放不下就整组不画，不能只留下前半个 */
    float total = 0;
    for (int k = 0; k < count; k++) {
        total += cui__sbc_toggle_w(ui, 2, items[k]);
        if (k > 0) total += CUI__SBC_GROUP_GAP;
    }
    bool icon_only = false;
    if (!cui__status_fits(ui, total, false, 0, &icon_only)) return false;

    cui_id gid = cui_make_id(ui, id_str) ^ 0x5CB00004u;
    /* 组的提示气泡只属于整组：逐项传下去会在每一项上都弹同一个气泡 */
    cui_status_check_opts gi = *o;
    gi.tooltip = NULL;
    int changed = 0;
    cui_push_id(ui, id_str);
    int row = cui__node_new(ui, gid);
    cui_node *rn = &ui->nodes[row];
    rn->dir = CUI_ROW;
    rn->align = CUI_ALIGN_CENTER;
    rn->gap = CUI__SBC_GROUP_GAP;
    rn->h = CUI_PX(CUI__SBC_ROW_H);
    rn->self_align = CUI__ALIGN_NOSTRETCH;
    cui__open(ui, row);
    for (int k = 0; k < count; k++) {
        cui_id id = cui__hash(&k, sizeof k, gid);
        if (cui__sbc_toggle_row(ui, id, 2, items[k], *index == k, &gi, false)) changed = k + 1;
    }
    cui__close(ui);
    cui_pop_id(ui);
    if (changed) {
        if (*index == changed - 1) return false;
        *index = changed - 1;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------ */
/* 下拉选择                                                                 */
/* ------------------------------------------------------------------------ */

typedef struct { float hover, focus; float open; } cui__sbc_select_state;

/* 列表里的一项：24 点高、text_sm、右缘一个对勾。走与 cui_menu_item 相同的键盘高亮
 * 机制（nav->highlight / Enter），只是尺寸更紧。 */
static bool cui__sbc_menu_item(cui_ctx *ui, const char *label, const char *icon, bool checked, int index, cui__menu_nav *nav) {
    cui__popup_build *b = ui->pb_depth > 0 ? &ui->pb_stack[ui->pb_depth - 1] : NULL;
    if (b) b->item_index++;
    if (nav) nav->item_count++;

    cui_id id = cui_make_id(ui, label ? label : "");
    bool disabled = cui_is_disabled(ui);
    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, id, 0);
    cui_pop_disabled(ui);
    if (r.hovered && nav && (ui->mx != ui->pmx || ui->my != ui->pmy || !nav->keyboard)) {
        nav->highlight = index;
        nav->keyboard = false;
    }
    bool hl = nav && nav->highlight == index && !disabled;
    float *hov = cui_state(ui, id ^ 0x48000001u, sizeof(float));
    cui__tween(ui, hov, hl ? 1.0f : 0.0f, CUI__T_HIGHLIGHT);

    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 6;
    n->h = CUI_PX(CUI__SBC_MENU_H);
    n->pad[1] = n->pad[3] = CUI__SBC_MENU_PAD;
    n->w = CUI_FILL;
    n->self_align = CUI_ALIGN_STRETCH;
    n->radius = CUI_CORNERS(5);
    n->bg = cui_alpha(CUI_C(ui, ACTIVE), *hov);
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, i, 0);
    if (r.hovered && !disabled) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    if (icon) cui__icon_node(ui, icon, 12, CUI_C(ui, TEXT_SECONDARY));
    int t = cui__text_node(ui, label, cui__display_len(label), CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm),
                           CUI_C(ui, FOREGROUND), false);
    ui->nodes[t].line_height = 1.25f;
    ui->nodes[t].w = CUI_FILL;
    if (checked) cui__icon_node(ui, CUI_ICON_CHECK, 12, CUI_C(ui, FOREGROUND));
    cui__close(ui);

    bool chosen = !disabled && (r.clicked || (hl && cui_key_pressed(ui, CUI_KEY_ENTER)));
    if (chosen) {
        cui__close_all_popups(ui);
        ui->kpressed[CUI_KEY_ENTER] = 0;
    }
    return chosen;
}

bool cui_status_bar_select_ex(cui_ctx *ui, const char *id_str, const char *const *items, int count, int *index, const cui_status_select_opts *o) {
    cui_status_select_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!items) count = 0;
    bool has = count > 0 && *index >= 0 && *index < count;
    const char *shown = has ? items[*index] : (o->placeholder && o->placeholder[0] ? o->placeholder : "—");
    float tw = cui__sbc_text_w(ui, shown);
    const char *icon = has && o->icons ? o->icons[*index] : NULL;

    /* 触发器宽度：内边距 6+5、图标、文字、间距 4、箭头 10 */
    float content = 6 + 5 + (icon ? 12 + 4 : 0) + tw + 4 + 10;
    if (o->width > 0) content = CUI_MAX(content, o->width);
    cui_id id = cui_make_id(ui, id_str);
    cui_id pid = id ^ 0x5E1Bu;
    bool icon_only = false;
    if (!cui__status_fits(ui, content, false, 0, &icon_only)) {
        /* 栏太窄、该项被整条省掉时，顺手收起它的列表：否则窗口一缩，浮层还挂在
         * 一个已经不存在的位置上 */
        cui_popup *pc = cui__popup_get(ui, pid, false);
        if (pc && pc->open) cui__popup_set(ui, pid, false);
        return false;
    }
    cui_popup *p = cui__popup_get(ui, pid, true);
    bool disabled = o->disabled || cui_is_disabled(ui);
    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    cui_pop_disabled(ui);

    bool open = p && p->open;
    /* 列表已打开且这次回车是给列表的（选中高亮项）：不在触发器上再收一次 */
    if (r.clicked && p && !(open && r.keyboard_activate)) {
        cui__popup_set(ui, pid, !open);
        p->at_mouse = false;
        if (!open) {
            cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
            nav->highlight = *index;
            nav->keyboard = false;
            if (r.keyboard_activate) ui->kpressed[CUI_KEY_ENTER] = 0;   /* 用于打开列表的 Enter 不会再同时选择 */
        }
    }
    if (p && !p->open && r.focus_visible && count > 0 && !disabled &&
        (cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_UP))) {
        cui__popup_set(ui, pid, true);
        cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
        nav->highlight = *index;
        ui->kpressed[CUI_KEY_DOWN] = ui->kpressed[CUI_KEY_UP] = 0;   /* 该按键用于打开列表，不再移动高亮 */
    }
    open = p && p->open;
    cui__sbc_select_state *st = cui_state(ui, id, sizeof *st);
    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    /* 焦点环只跟键盘走：列表打开时触发器已经有 ACTIVE 底 + 向上翻转的箭头，再套一圈
     * 强调色会让状态栏里多出一块比控件本身还重的蓝框 */
    cui__tween(ui, &st->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
    cui__tween(ui, &st->open, open ? 1.0f : 0.0f, CUI__T_HOVER);

    int old = *index;
    float k = cui__clampf(CUI_MAX(st->hover, st->open), 0, 1);
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 4;
    n->h = CUI_PX(CUI__SBC_SELECT_H);
    n->pad[1] = 6; n->pad[3] = 5;
    n->radius = CUI_CORNERS(4.5f);
    n->self_align = CUI__ALIGN_NOSTRETCH;
    if (o->width > 0) n->w = CUI_PX(o->width); else n->w = CUI_FIT;
    n->bg = open ? cui_alpha(CUI_C(ui, ACTIVE), 0.85f) : cui_alpha(CUI_C(ui, HOVER), st->hover);
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered && !disabled) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    if (icon) cui__icon_node(ui, icon, 12, CUI_C(ui, TEXT_SECONDARY));
    int t = cui__text_node(ui, shown, cui__display_len(shown), CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm),
                           has ? cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), k) : CUI_C(ui, TEXT_MUTED), false);
    ui->nodes[t].line_height = 1.25f;
    if (o->width > 0) ui->nodes[t].w = CUI_FILL;
    cui__chevron_node(ui, st->open * CUI_PI, 10, CUI_C(ui, TEXT_MUTED));
    cui__close(ui);
    cui__focus_ring(ui, i, st->focus);
    ui->last_id = id;

    if (o->tooltip) cui_tooltip(ui, o->tooltip);

    if (count > 0) {
        /* 列表按最长的一项定宽：比菜单默认的 180 点窄，但仍以触发器的内容为下限 */
        float w = 0;
        for (int j = 0; j < count; j++) {
            float lw = cui__sbc_text_w(ui, items[j]);
            if (o->icons && o->icons[j]) lw += 16;
            w = CUI_MAX(w, lw + CUI__SBC_MENU_PAD * 2 + 6 + 12);
        }
        w = cui__clampf(CUI_MAX(w, content - 11), 120.0f, 320.0f);
        bool building = cui__popup_begin(ui, pid, id, CUI_PLACE_TOP_START, w, 4, 2, true);
        if (building) {
            cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
            for (int j = 0; j < count; j++) {
                cui_push_id_int(ui, j);
                if (cui__sbc_menu_item(ui, items[j], o->icons ? o->icons[j] : NULL, j == *index, j, nav)) *index = j;
                cui_pop_id(ui);
            }
            cui__popup_end(ui);
        }
    }
    return *index != old;
}
