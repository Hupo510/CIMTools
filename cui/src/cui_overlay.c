/* 浮动层：气泡浮层、下拉菜单与右键菜单、选择框与组合框、对话框、抽屉面板、临时
 * 通知、提示气泡、日历与日期选择器、颜色选择器以及命令面板。 */
#include "cui_internal.h"

int cui__text_field(cui_ctx *ui, cui_id id, char *buf, size_t cap, const cui_input_opts *o, bool multiline, int style, const char *search_icon);
void cui__paint_focus_ring_node(cui_ctx *ui, cui_node *n, void *data);

/* ------------------------------------------------------------------------ */
/* 弹层记录管理 */
/* ------------------------------------------------------------------------ */



cui_popup *cui__popup_get(cui_ctx *ui, cui_id id, bool create) {
    for (int i = 0; i < ui->popup_count; i++) if (ui->popups[i].id == id) return &ui->popups[i];
    if (!create) return NULL;
    /* 复用一个已关闭且动画结束的槽位 */
    for (int i = 0; i < ui->popup_count; i++) {
        cui_popup *p = &ui->popups[i];
        if (!p->open && p->s.x <= 0.001f && ui->frame - p->last_frame > 2) { memset(p, 0, sizeof *p); p->id = id; return p; }
    }
    if (ui->popup_count >= 32) return NULL;
    cui_popup *p = &ui->popups[ui->popup_count++];
    memset(p, 0, sizeof *p);
    p->id = id;
    return p;
}

/* 收起一个弹出层，连同它上面挂的嵌套层（子菜单、菜单里弹出来的气泡）。
 * 嵌套层只在父层的构建过程里被绘制，父层一收就没人再调用它们的 begin，
 * 留着 open 会在下次打开父层时"诈尸"——所以这里跟着一起关。 */
static void cui__popup_shut(cui_ctx *ui, cui_popup *p) {
    p->open = false;
    for (int i = 0; i < ui->popup_count; i++) {
        cui_popup *c = &ui->popups[i];
        if (c != p && c->open && c->parent_layer == p->id) cui__popup_shut(ui, c);
    }
}

void cui__popup_set(cui_ctx *ui, cui_id id, bool open) {
    cui_popup *p = cui__popup_get(ui, id, true);
    if (!p) return;
    if (open && !p->open) {
        p->opened_frame = ui->frame;
        p->z = CUI__Z_LAYER + ++ui->layer_seq;
        cui__menu_nav *nav = cui_state(ui, id ^ 0x4E4156u, sizeof *nav);
        nav->highlight = -1;
        nav->keyboard = false;
        p->open = true;
    } else if (!open) {
        cui__popup_shut(ui, p);
    }
}

void cui__close_all_popups(cui_ctx *ui) {
    for (int i = 0; i < ui->popup_count; i++) ui->popups[i].open = false;
}

static bool cui__popup_is_topmost(cui_ctx *ui, cui_popup *me) {
    for (int i = 0; i < ui->popup_count; i++) {
        cui_popup *p = &ui->popups[i];
        if (p != me && p->open && p->opened_frame > me->opened_frame) return false;
    }
    return ui->dialog_depth == 0 || true;
}

static bool cui__layer_is_open_popup_after(cui_ctx *ui, cui_id layer, cui_popup *me) {
    for (int i = 0; i < ui->popup_count; i++) {
        cui_popup *p = &ui->popups[i];
        if (p->id == layer && p->open && p->opened_frame >= me->opened_frame) return true;
    }
    return false;
}

void cui_popover_open(cui_ctx *ui, const char *id) { cui__popup_set(ui, cui_make_id(ui, id), true); }
void cui_popover_close(cui_ctx *ui, const char *id) { cui__popup_set(ui, cui_make_id(ui, id), false); }
void cui_popover_toggle(cui_ctx *ui, const char *id) {
    cui_id pid = cui_make_id(ui, id);
    cui_popup *p = cui__popup_get(ui, pid, true);
    if (p) cui__popup_set(ui, pid, !p->open);
}
bool cui_popover_is_open(cui_ctx *ui, const char *id) {
    cui_popup *p = cui__popup_get(ui, cui_make_id(ui, id), false);
    return p && p->open;
}

static void cui__panel_style(cui_ctx *ui, cui_node *n, float pad) {
    n->bg = CUI_C(ui, SURFACE_RAISED);
    n->border = 1;
    n->border_color = ui->mode == CUI_THEME_DARK ? CUI_C(ui, BORDER) : cui_alpha(cui__rgba(0, 0, 0, 255), 0.07f);
    n->radius = CUI_CORNERS(ui->theme.radius_panel);
    n->elevation = CUI_ELEVATION_FLOATING;
    n->elevation_alpha = 1;
    n->pad[0] = n->pad[1] = n->pad[2] = n->pad[3] = pad;
}

bool cui__popup_begin(cui_ctx *ui, cui_id id, cui_id anchor, int placement, float width, float pad, float gap, bool menu) {
    return cui__popup_begin_ex(ui, id, anchor, placement, width, pad, gap, menu, false);
}

/* 与 cui__popup_begin_ex 相同，但贴着锚点的间距自己给：子菜单的锚点是一行，
 * 而它该对齐的是父菜单面板的右缘（行的右缘还缩在面板内边距里）。 */
static bool cui__popup_begin_gap(cui_ctx *ui, cui_id id, cui_id anchor, int placement, float width,
                                 float pad, float gap, bool menu, bool plain, float offset) {
    cui_popup *p = cui__popup_get(ui, id, false);
    if (!p) return false;
    p->last_frame = ui->frame;
    p->parent_layer = ui->current_layer;
    if (p->open) {
        bool top = cui__popup_is_topmost(ui, p);
        if (top && cui_key_pressed(ui, CUI_KEY_ESCAPE)) { cui__popup_shut(ui, p); ui->kpressed[CUI_KEY_ESCAPE] = 0; }
        if (ui->mpressed[0] || ui->mpressed[1]) {
            bool inside = ui->hot_layer == id || cui__layer_is_open_popup_after(ui, ui->hot_layer, p);
            bool on_anchor = anchor && ui->hot == anchor;
            if (!inside && !on_anchor && ui->frame > p->opened_frame) cui__popup_shut(ui, p);
        }
    }
    float target = p->open ? 1.0f : 0.0f;
    if (p->open) cui__spring(ui, &p->s, target, CUI__SPRING_ENTER);
    else cui__spring(ui, &p->s, target, CUI__SPRING_EXIT);
    if (!p->open && p->s.x <= 0.01f) { p->s.x = 0; p->s.v = 0; return false; }
    float t = cui__clampf(p->s.x, 0, 1);
    p->anchor = anchor;
    int z = p->z ? p->z : CUI__Z_LAYER + ++ui->layer_seq;
    p->z = z;
    int root;
    if (p->at_mouse) {
        root = cui__float_begin(ui, id, z, 0, CUI__PLACE_POINT, 0);
        ui->nodes[root].fx = p->mouse.x;
        ui->nodes[root].fy = p->mouse.y;
    } else {
        root = cui__float_begin(ui, id, z, anchor, placement, offset);
    }
    cui_node *n = &ui->nodes[root];
    /* plain：内容自带边框（例如一个 cui_scrub）。再画面板就是两层框套在一起，
     * 而且面板的圆角半径比控件的大，视觉上会露出"多出来的一圈"。 */
    if (plain) {
        n->pad[0] = n->pad[1] = n->pad[2] = n->pad[3] = 0;
        n->radius = CUI_CORNERS(0);
    } else {
        cui__panel_style(ui, n, pad);
    }
    n->gap = gap;
    n->flags |= CUI_NF_HIT_OPAQUE;
    if (width > 0) n->w = CUI_PX(width);
    else if (anchor && cui__has_prev_rect(ui, anchor)) n->min_w = cui__prev_rect(ui, anchor).w;
    n->min_w = CUI_MAX(n->min_w, menu ? 180.0f : 0.0f);
    n->max_h = 420;
    n->opacity = t;
    n->scale = CUI__ENTER_SCALE + (1.0f - CUI__ENTER_SCALE) * t;
    bool up = placement >= CUI_PLACE_TOP_START && placement <= CUI_PLACE_TOP_END;
    n->ty = (1.0f - t) * (up ? 6.0f : -6.0f);
    cui__popup_build *b = &ui->pb_stack[ui->pb_depth < 16 ? ui->pb_depth : 15];
    if (ui->pb_depth < 16) ui->pb_depth++;
    b->id = id;
    b->menu = menu;
    b->item_index = 0;
    b->disabled_pushed = !p->open;
    if (!p->open) cui_push_disabled(ui, true);
    cui_push_id_int(ui, (int)id);
    if (menu) {
        cui__menu_nav *nav = cui_state(ui, id ^ 0x4E4156u, sizeof *nav);
        nav->prev_item_count = nav->item_count;
        nav->item_count = 0;
        if (p->open && cui__popup_is_topmost(ui, p) && nav->prev_item_count > 0) {
            if (cui_key_pressed(ui, CUI_KEY_DOWN)) { nav->highlight = (nav->highlight + 1) % nav->prev_item_count; nav->keyboard = true; }
            if (cui_key_pressed(ui, CUI_KEY_UP)) { nav->highlight = nav->highlight <= 0 ? nav->prev_item_count - 1 : nav->highlight - 1; nav->keyboard = true; }
        }
    }
    return true;
}

bool cui__popup_begin_ex(cui_ctx *ui, cui_id id, cui_id anchor, int placement, float width, float pad, float gap, bool menu, bool plain) {
    return cui__popup_begin_gap(ui, id, anchor, placement, width, pad, gap, menu, plain, 6.0f);
}

void cui__popup_end(cui_ctx *ui) {
    if (ui->pb_depth <= 0) return;
    cui__popup_build *b = &ui->pb_stack[--ui->pb_depth];
    cui_pop_id(ui);
    if (b->disabled_pushed) cui_pop_disabled(ui);
    cui__float_end(ui);
}

bool cui_popover_begin(cui_ctx *ui, const char *id, const cui_popover_opts *o) {
    cui_popover_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id pid = cui_make_id(ui, id);
    if (!cui__popup_get(ui, pid, false)) return false;
    cui_popup *p = cui__popup_get(ui, pid, false);
    cui_id anchor = p->anchor ? p->anchor : ui->last_id;
    if (p->open && p->opened_frame == ui->frame) anchor = ui->last_id;
    if (!p->anchor || p->opened_frame + 1 >= ui->frame) p->anchor = ui->last_id;
    anchor = p->anchor;
    float pad = o->plain ? 0.0f : (o->pad > 0 ? o->pad : 16);
    /* 菜单的行间距由行自己的高度和分隔线决定，默认再叠 10 点会显得散 */
    float gap = o->gap > 0 ? o->gap : (o->menu ? 0.0f : 10.0f);
    bool shown = cui__popup_begin_ex(ui, pid, anchor, o->placement, o->width, pad, gap, o->menu, o->plain);
    /* 自适应宽度（width = 0）时给一个下限：根节点刚建出来，还没参与布局，
     * 这里改 min_w 本帧就生效。 */
    if (shown && o->min_width > 0 && ui->last_node >= 0 && ui->nodes[ui->last_node].min_w < o->min_width)
        ui->nodes[ui->last_node].min_w = o->min_width;
    return shown;
}

void cui_popover_end(cui_ctx *ui) { cui__popup_end(ui); }

/* ------------------------------------------------------------------------ */
/* 菜单 */
/* ------------------------------------------------------------------------ */

bool cui_menu_begin(cui_ctx *ui, const char *label, const cui_menu_opts *o) {
    cui_menu_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id pid = cui_make_id(ui, label) ^ 0x3E40u;
    cui_popup *p = cui__popup_get(ui, pid, true);
    bool open = p && p->open;
    cui_button_opts bo;
    memset(&bo, 0, sizeof bo);
    bo.variant = o->variant;
    bo.icon = o->icon;
    bo.selected = open;
    bool clicked;
    if (o->icon_only) {
        bo.tooltip = label;
        clicked = cui_icon_button_ex(ui, o->icon ? o->icon : CUI_ICON_ELLIPSIS, &bo);
    } else {
        bo.icon_right = CUI_ICON_CHEVRON_DOWN;
        clicked = cui_button_ex(ui, label, &bo);
    }
    /* 菜单触发器以颜色而非缩放回应按下：菜单以它们为锚点 */
    ui->nodes[ui->last_node].scale = 1.0f;
    cui_id anchor = ui->last_id;
    bool key_activate = ui->focus == anchor && ui->focus_visible && (cui_key_pressed(ui, CUI_KEY_ENTER) || cui_key_pressed(ui, CUI_KEY_SPACE));
    if (clicked && p && !(p->open && key_activate)) {   /* 在已打开的菜单上按 Enter 选择该项 */
        cui__popup_set(ui, pid, !p->open);
        p->at_mouse = false;
    }
    if (p && !p->open && ui->focus == anchor && ui->focus_visible && cui_key_pressed(ui, CUI_KEY_DOWN)) cui__popup_set(ui, pid, true);
    return cui__popup_begin(ui, pid, anchor, o->placement, o->width, 6, 0, true);
}

void cui_menu_end(cui_ctx *ui) { cui__popup_end(ui); }

bool cui_context_menu_begin(cui_ctx *ui, const char *id) {
    cui_id pid = cui_make_id(ui, id) ^ 0xC7Cu;
    cui_id anchor = ui->last_id;
    if (anchor && ui->hot == anchor && ui->mpressed[CUI_MOUSE_RIGHT]) {
        cui__close_all_popups(ui);
        cui__popup_set(ui, pid, true);
        cui_popup *p = cui__popup_get(ui, pid, false);
        if (p) { p->at_mouse = true; p->mouse.x = ui->mx; p->mouse.y = ui->my; }
    }
    if (!cui__popup_get(ui, pid, false)) return false;
    return cui__popup_begin(ui, pid, anchor, CUI_PLACE_BOTTOM_START, 0, 6, 0, true);
}

void cui_context_menu_end(cui_ctx *ui) { cui__popup_end(ui); }

/* 自绘控件：在窗口坐标处打开右键菜单。x/y 与 cui_mouse_pos 同一坐标系。
 * 已打开时只更新位置——重复打开会刷新 opened_frame，导致"点外面关不掉"。
 * 但"菜单开着时又在别处右键"这一次按下必须按重新打开处理：popup_begin 的
 * 点外关闭判定只豁免 opened_frame 当帧，不刷新的话旧菜单会被同一次按下
 * 关掉，在新位置闪一帧后消失。 */
void cui_context_menu_open_at(cui_ctx *ui, const char *id, float x, float y) {
    cui_id pid = cui_make_id(ui, id) ^ 0xC7Cu;
    cui_popup *p = cui__popup_get(ui, pid, true);
    if (!p) return;
    if (!p->open || ui->mpressed[CUI_MOUSE_RIGHT]) {
        cui__close_all_popups(ui);   /* 与内置右键菜单一致：打开新的先收掉旧的 */
        cui__popup_set(ui, pid, true);
        p->at_mouse = true;
    }
    p->mouse.x = x;
    p->mouse.y = y;
}

bool cui_context_menu_begin_at(cui_ctx *ui, const char *id) {
    cui_id pid = cui_make_id(ui, id) ^ 0xC7Cu;
    if (!cui__popup_get(ui, pid, false)) return false;
    return cui__popup_begin(ui, pid, 0, CUI_PLACE_BOTTOM_START, 0, 6, 0, true);
}

typedef struct {
    float hover;
    double leave_t;        /* 指针离开这行的时刻；给"跨过行与子菜单之间的间隙"留宽限 */
    bool dismissed;        /* Esc 收过子菜单：指针离开这行之前不再自动弹 */
    bool keyboard_hold;    /* 子菜单是键盘展开的：鼠标一动之前不吃"指针离开就收" */
} cui__item_state;

/* 菜单行的公共外观：左图标 + 标签 + 右侧附加物（对勾 / 快捷键 / 子菜单箭头）。
 * 交互判定留给调用方——它必须在建行之前就拿到 hover，才能决定子菜单开还是关。 */
static void cui__menu_row(cui_ctx *ui, cui_id id, const char *label,
                          const char *icon, cui_font font, float text_size,
                          bool danger, bool disabled, bool checked,
                          const char *shortcut, const char *trailing_icon,
                          bool highlight, bool hovered) {
    cui__item_state *st = cui_state(ui, id, sizeof *st);
    cui__tween(ui, &st->hover, highlight ? 1.0f : 0.0f, CUI__T_HIGHLIGHT);
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 10;
    n->h = CUI_PX(32);
    n->pad[1] = 10; n->pad[3] = 10;
    n->w = CUI_FILL;
    n->self_align = CUI_ALIGN_STRETCH;
    n->radius = CUI_CORNERS(CUI_MAX(6.0f, ui->theme.radius_panel - 6.0f));
    cui_color hover_bg = danger ? cui_alpha(CUI_C(ui, DANGER), 0.1f) : CUI_C(ui, ACTIVE);
    n->bg = cui_alpha(hover_bg, st->hover);
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, i, 0);
    if (hovered && !disabled) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    cui_color fg = danger ? CUI_C(ui, DANGER) : CUI_C(ui, FOREGROUND);
    if (icon) cui__icon_node(ui, icon, 16, danger ? fg : CUI_C(ui, TEXT_SECONDARY));
    float ts = text_size > 0 ? text_size : ui->theme.text_body;
    if (text_size > 0) ui->nodes[i].h = CUI_PX(CUI_MAX(32.0f, roundf(cui__fs(ui, ts)) + 20));
    int t = cui__text_node(ui, label, cui__display_len(label), font, cui__fs(ui, ts), fg, false);
    ui->nodes[t].line_height = 1.3f;
    ui->nodes[t].w = CUI_FILL;
    if (shortcut) {
        int s = cui__text_node(ui, shortcut, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), CUI_C(ui, TEXT_MUTED), false);
        ui->nodes[s].line_height = 1.3f;
    }
    if (checked) cui__icon_node(ui, CUI_ICON_CHECK, 16, CUI_C(ui, FOREGROUND));
    if (trailing_icon) cui__icon_node(ui, trailing_icon, 14, CUI_C(ui, TEXT_MUTED));
    cui__close(ui);
}

bool cui_menu_item_ex(cui_ctx *ui, const char *label, const cui_menu_item_opts *o) {
    cui_menu_item_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui__popup_build *b = ui->pb_depth > 0 ? &ui->pb_stack[ui->pb_depth - 1] : NULL;
    int index = b ? b->item_index++ : 0;
    cui__menu_nav *nav = b ? cui_state(ui, b->id ^ 0x4E4156u, sizeof *nav) : NULL;
    if (nav) nav->item_count++;
    cui_id id = cui_make_id(ui, label);
    bool disabled = o->disabled || cui_is_disabled(ui);
    cui_push_disabled(ui, o->disabled);
    cui_interact r = cui__interact(ui, id, 0);
    cui_pop_disabled(ui);
    if (r.hovered && nav && (ui->mx != ui->pmx || ui->my != ui->pmy || !nav->keyboard)) { nav->highlight = index; nav->keyboard = false; }
    bool hl = nav && nav->highlight == index && !disabled;
    cui__menu_row(ui, id, label, o->icon, o->font, o->text_size, o->danger, disabled,
                  o->checked, o->shortcut, NULL, hl, r.hovered);
    bool chosen = !disabled && (r.clicked || (hl && cui_key_pressed(ui, CUI_KEY_ENTER)));
    if (chosen) {
        cui__close_all_popups(ui);
        ui->kpressed[CUI_KEY_ENTER] = 0;
    }
    return chosen;
}

/* 子菜单的 id 派生盐：和同名的父项错开（父项 id 已经是 label 的哈希）。 */
#define CUI__SUBMENU_SALT 0x5355424Du

bool cui_menu_submenu_begin(cui_ctx *ui, const char *label, const cui_menu_submenu_opts *o) {
    cui_menu_submenu_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui__popup_build *b = ui->pb_depth > 0 ? &ui->pb_stack[ui->pb_depth - 1] : NULL;
    int index = b ? b->item_index++ : 0;
    cui__menu_nav *nav = b ? cui_state(ui, b->id ^ 0x4E4156u, sizeof *nav) : NULL;
    if (nav) nav->item_count++;
    cui_id id = cui_make_id(ui, label);
    cui_id cid = id ^ CUI__SUBMENU_SALT;
    bool disabled = cui_is_disabled(ui);
    cui_interact r = cui__interact(ui, id, 0);
    if (r.hovered && nav && (ui->mx != ui->pmx || ui->my != ui->pmy || !nav->keyboard)) { nav->highlight = index; nav->keyboard = false; }
    bool hl = nav && nav->highlight == index && !disabled;
    cui__item_state *st = cui_state(ui, id, sizeof *st);
    cui_popup *sub = cui__popup_get(ui, cid, true);

    /* 键盘：右方向键展开（和主流菜单一致），Enter 只在还没展开时负责展开，
     * 展开后 Enter 属于子菜单里的项。键盘展开的子菜单不吃"指针离开就收"那条
     * 规则——指针本来就不在菜单上；等鼠标一动再交回给指针规则。 */
    bool key_open = !disabled && !sub->open && hl &&
                    (cui_key_pressed(ui, CUI_KEY_RIGHT) || cui_key_pressed(ui, CUI_KEY_ENTER));
    if (key_open) {
        st->keyboard_hold = true;
        st->dismissed = false;
        ui->kpressed[CUI_KEY_RIGHT] = 0;
        ui->kpressed[CUI_KEY_ENTER] = 0;
    }
    /* Esc 只收子菜单：父菜单此时不是最上层，它那一层的 Esc 处理会让开。
     * 记下"用户主动收过"，否则指针还停在这行上，下一帧就又弹出来了。 */
    if (sub->open && cui_key_pressed(ui, CUI_KEY_ESCAPE)) st->dismissed = true;

    bool on_row = r.hovered && !disabled;
    bool inside = sub->open && cui__layer_is_open_popup_after(ui, ui->hot_layer, sub);
    if (ui->mx != ui->pmx || ui->my != ui->pmy) st->keyboard_hold = false;
    if (nav && nav->highlight != index) st->keyboard_hold = false;
    if (st->dismissed) st->keyboard_hold = false;
    if (on_row || inside) st->leave_t = 0;
    else if (st->leave_t == 0) st->leave_t = ui->time;
    if (!on_row) st->dismissed = false;   /* 指针离开过，Esc 的失效期结束 */

    bool want = !disabled && !st->dismissed && (on_row || r.clicked ||
                key_open || st->keyboard_hold);
    if (want) {
        cui__popup_set(ui, cid, true);
    } else if (sub->open) {
        /* 指针从这行挪到子菜单要穿过 6px 的间隙，那一两帧两头都不算"在里面"。
         * 给一小段宽限：跨过去就继续开着，去了别处才收。 */
        double gone = st->leave_t > 0 ? ui->time - st->leave_t : 0;
        if (st->dismissed || gone > 0.15) cui__popup_set(ui, cid, false);
        else if (!inside) cui__wakeup_after(ui, (float)(0.15 - gone) + 0.01f);
    }
    /* 子菜单开着时这行保持高亮，指针挪进子菜单后也能看出"它属于哪一项" */
    cui__menu_row(ui, id, label, o->icon, CUI_FONT_BODY, 0, false, disabled,
                  false, NULL, CUI_ICON_CHEVRON_RIGHT, hl || sub->open, r.hovered);
    /* 锚点是这一行，但它该贴的是父菜单面板的外缘：行的右缘还缩在面板的内边距
     * 里，直接用 6 点间距会让子面板压住父面板的边框。 */
    float off = 6.0f;
    cui_rect rr = cui__prev_rect(ui, id);
    cui_rect pr = b ? cui__prev_rect(ui, b->id) : (cui_rect){ 0, 0, 0, 0 };
    if (rr.w > 0 && pr.w > 0) off = CUI_MAX(6.0f, pr.x + pr.w + 6.0f - (rr.x + rr.w));
    return cui__popup_begin_gap(ui, cid, id, CUI_PLACE_RIGHT_START, o->width, 6, 0, true, false, off);
}

void cui_menu_submenu_end(cui_ctx *ui) { cui__popup_end(ui); }

void cui_menu_separator(cui_ctx *ui) {
    int box = cui__node_new(ui, 0);
    ui->nodes[box].pad[0] = ui->nodes[box].pad[2] = 4;
    ui->nodes[box].pad[1] = ui->nodes[box].pad[3] = 4;
    cui__open(ui, box);
    int l = cui__leaf(ui, 0, CUI_FILL, CUI_PX(1));
    ui->nodes[l].bg = CUI_C(ui, BORDER);
    cui__close(ui);
}

void cui_menu_label(cui_ctx *ui, const char *text) {
    int box = cui__node_new(ui, 0);
    ui->nodes[box].pad[0] = 8; ui->nodes[box].pad[2] = 4; ui->nodes[box].pad[3] = 10;
    cui__open(ui, box);
    int t = cui__text_node(ui, text, -1, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_sm), CUI_C(ui, TEXT_MUTED), false);
    ui->nodes[t].line_height = 1.3f;
    cui__close(ui);
}

/* ------------------------------------------------------------------------ */
/* 选择框 / 组合框 */
/* ------------------------------------------------------------------------ */

typedef struct {
    float hover, focus;
    char query[96];
    /* 自定义输入的编辑态：draft 是正在编辑的草稿，backup / backup_index 是进入
     * 编辑前的那份值，校验失败或取消时原样还回去。 */
    char draft[64];
    char backup[64];
    int backup_index;
    bool editing;
    bool want_edit;   /* 下一帧再进编辑：避开"关列表"同帧清焦点 */
} cui__select_state;

/* 去掉首尾空白，返回指向缓冲内部的起点。 */
static char *cui__select_trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
    return s;
}

/* 列表关闭后，搜索框将键盘交还给触发器。 */
static void cui__select_refocus(cui_ctx *ui, cui_id trigger, cui_id search, bool search_open, bool disabled) {
    if (ui->focus != search || search_open) return;
    ui->focus = disabled ? 0 : trigger;
    ui->edit = NULL;
}

/** 搜索编辑器关闭时，将焦点交还给触发器。 */
bool cui_select_ex(cui_ctx *ui, const char *id_str, const char *const *items, int count, int *index, const cui_select_opts *o) {
    cui_select_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_str);
    cui_id pid = id ^ 0x5E1Eu;
    /* 内联编辑器的 id：与触发器同一个作用域，避免和外层同名的输入框共用状态 */
    cui_push_id_int(ui, (int)id);
    cui_id eid = cui_make_id(ui, "#custom");
    cui_pop_id(ui);
    cui__select_state *st = cui_state(ui, id, sizeof *st);
    cui_popup *p = cui__popup_get(ui, pid, true);
    bool disabled = o->disabled || cui_is_disabled(ui);
    /* 没有缓冲就谈不上自定义：退回普通下拉，列表里也不出现那一项 */
    bool editable = o->editable && o->custom_value && o->custom_value_cap > 0;
    if (st->editing && (!editable || disabled)) st->editing = false;
    /* 进入编辑晚一帧：双击或点「自定义…」的那一帧正在收列表，弹层的收尾逻辑会
     * 把焦点清掉；等它收干净，下一帧再把焦点交给输入框。 */
    if (st->want_edit) {
        st->want_edit = false;
        if (editable && !disabled) {
            st->editing = true;
            ui->focus = eid;
            ui->edit = NULL;
            ui->tf_select_all = eid;
            ui->focus_visible = false;
            /* 列表的收场弹簧就地归零：编辑期间不调 popup_begin，弹簧会冻在
             * 半路，等编辑结束再继续衰减——那时会冒出一段没头没尾的残影。 */
            cui_popup *lp = cui__popup_get(ui, pid, false);
            if (lp) { lp->open = false; lp->s.x = 0; lp->s.v = 0; }
        }
    }

    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    cui_pop_disabled(ui);

    int old = *index;
    bool has = *index >= 0 && *index < count;
    bool is_custom = editable && *index == count;
    const char *shown = has ? items[*index]
                            : (is_custom && o->custom_value[0]
                                   ? o->custom_value
                                   : (o->placeholder ? o->placeholder : "Select"));
    bool changed = false;

    /* 双击触发器直接进入编辑：比"点开列表、移到末尾、再点一下"快 */
    if (editable && !disabled && r.double_clicked && !st->editing) {
        if (p && p->open) cui__popup_set(ui, pid, false);
        st->backup_index = *index;
        snprintf(st->backup, sizeof st->backup, "%s", o->custom_value);
        snprintf(st->draft, sizeof st->draft, "%s", has ? items[*index] : o->custom_value);
        st->want_edit = true;
    }

    bool open = p && p->open;
    if (!st->editing && r.clicked && p && !(open && r.keyboard_activate)) {   /* 在已打开的列表上按 Enter 选择该项 */
        cui__popup_set(ui, pid, !open);
        p->at_mouse = false;
        st->query[0] = 0;
        if (!open) {
            cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
            nav->highlight = *index;
            if (r.keyboard_activate) ui->kpressed[CUI_KEY_ENTER] = 0;   /* 用于打开列表的 Enter 不会再同时选择 */
        }
    }
    if (!st->editing && p && !p->open && r.focus_visible &&
        (cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_UP))) {
        cui__popup_set(ui, pid, true);
        cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
        nav->highlight = *index;
        ui->kpressed[CUI_KEY_DOWN] = ui->kpressed[CUI_KEY_UP] = 0;   /* 该按键用于打开列表，不会再同时移动高亮 */
    }
    open = p && p->open;
    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &st->focus, (r.focus_visible || open) ? 1.0f : 0.0f, CUI__T_FOCUS);
    int col = -1;
    if (o->label) {
        col = cui__node_new(ui, 0);
        ui->nodes[col].gap = 6;
        ui->nodes[col].w = o->width.kind ? o->width : CUI_FILL;
        cui__open(ui, col);
        cui__field_label(ui, o->label);
    }
    float h = cui__control_height(ui, CUI_SIZE_MD);
    /* 编辑态沿用上一帧的触发器宽度：跟着草稿长度走会让输入框每帧抖一下 */
    float prev_w = cui__prev_rect(ui, id).w;
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 8;
    n->h = CUI_PX(h);
    if (col >= 0) n->w = CUI_FILL; else cui__soft_width(n, o->width, 220);
    if (st->editing && prev_w > 0) n->w = CUI_PX(prev_w);
    n->pad[1] = st->editing ? 6.0f : CUI__FIELD_PAD_ICON;
    n->pad[3] = st->editing ? 6.0f : CUI__FIELD_PAD;
    n->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
    n->bg = CUI_C(ui, SURFACE);
    n->border = 1;
    cui_color border = cui__control_edge(ui, st->hover);
    n->border_color = cui_mix(border, cui__edge_on(ui), (open || st->editing) ? 1.0f : 0.0f);
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered && !disabled) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    if (st->editing) {
        /* 触发器原地变成输入框：外观仍是同一块，只是内容换成了可编辑的文本 */
        cui_input_opts io;
        memset(&io, 0, sizeof io);
        io.size = CUI_SIZE_MD;
        io.width = CUI_FILL;
        io.height = CUI_MAX(14.0f, h - 2);
        int ef = cui__text_field(ui, eid, st->draft, sizeof st->draft, &io, false, CUI__FIELD_BARE, NULL);
        if (ef & CUI_SUBMITTED) {
            char *text = cui__select_trim(st->draft);
            bool committed = text[0] != 0 &&
                             (!o->custom_check || o->custom_check(text, o->custom_user));
            if (committed) {
                snprintf(o->custom_value, o->custom_value_cap, "%s", text);
                *index = count;
                changed = true;
            } else {
                cui_toast(ui, "输入无效",
                          .description = o->custom_error && *o->custom_error
                                             ? o->custom_error : "请检查输入格式后重试。",
                          .tone = CUI_TONE_DANGER, .duration = 4);
                /* 报错即回退：把进入编辑前的那一份值原样还回去 */
                snprintf(o->custom_value, o->custom_value_cap, "%s", st->backup);
                *index = st->backup_index;
            }
            st->editing = false;
            ui->edit = NULL;
            ui->focus = id;
        } else if (ef & CUI_BLURRED) {
            /* 失焦 = 提交，Esc = 取消。
             *
             * "点了别处"才是最常见的一次输入收尾：用户填完速率，直接去点旁边的
             * "打开串口"，没人会先按一次回车。如果这里一律按取消处理，刚打的值
             * 会被悄悄还原，接下来打开的是**上一个**速率，而且这一档永远不会进
             * 候选表（下拉里也就找不到它）。所以按浏览器输入框的语义办：合法就
             * 收下、不合法才还原；真想放弃的人按 Esc —— 这一帧的 kpressed 里
             * Esc 还在（cui__edit_logic 判定失焦时没有吃掉它）。 */
            char *text = cui__select_trim(st->draft);
            bool esc = cui_key_pressed(ui, CUI_KEY_ESCAPE);
            bool committed = !esc && text[0] != 0 &&
                             (!o->custom_check || o->custom_check(text, o->custom_user));
            if (committed) {
                snprintf(o->custom_value, o->custom_value_cap, "%s", text);
                *index = count;
                changed = true;
            } else {
                snprintf(o->custom_value, o->custom_value_cap, "%s", st->backup);
                *index = st->backup_index;
            }
            st->editing = false;
            ui->edit = NULL;
            ui->focus = id;
        }
    } else {
        if (has && o->icons && o->icons[*index]) cui__icon_node(ui, o->icons[*index], 16, CUI_C(ui, TEXT_SECONDARY));
        int t = cui__text_node(ui, shown, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), has ? CUI_C(ui, FOREGROUND) : CUI_C(ui, TEXT_MUTED), false);
        ui->nodes[t].line_height = 1.3f;
        ui->nodes[t].w = CUI_FILL;
        cui__icon_node(ui, CUI_ICON_CHEVRONS_UP_DOWN, 16, CUI_C(ui, TEXT_MUTED));
    }
    cui__close(ui);
    if (r.focus_visible && !st->editing) {
        float *fa = cui__frame_alloc(ui, sizeof(float));
        *fa = 1;
        ui->nodes[i].paint_data = fa;
        ui->nodes[i].paint = cui__paint_focus_ring_node;
        ui->nodes[i].flags |= CUI_NF_PAINT_AFTER;
    }
    if (col >= 0) cui__close(ui);
    ui->last_id = id;

    cui_push_id_int(ui, (int)pid);
    cui_id sid = cui_make_id(ui, "#q");
    cui_pop_id(ui);
    /* 编辑态不碰弹层：它已经被收起，重建会把列表又画出来 */
    bool building = !st->editing && cui__popup_begin(ui, pid, id, CUI_PLACE_BOTTOM_START, 0, 6, 0, true);
    /* Esc 或外部点击刚刚将其关闭：在构建输入框之前先恢复焦点，因为列表动画退出
     * 期间输入框处于禁用状态并会丢失焦点 */
    cui__select_refocus(ui, id, sid, p && p->open && o->searchable, disabled);
    if (building) {
        if (o->searchable) {
            cui_input_opts io;
            memset(&io, 0, sizeof io);
            io.placeholder = "Search";
            io.size = CUI_SIZE_SM;
            io.autofocus = p->open;
            if (p->open && p->opened_frame == ui->frame - 1) ui->focus = sid;
            int box = cui__node_new(ui, 0);
            ui->nodes[box].pad[0] = 2; ui->nodes[box].pad[2] = 4;
            cui__open(ui, box);
            cui__text_field(ui, sid, st->query, sizeof st->query, &io, false, 0, CUI_ICON_SEARCH);
            cui__close(ui);
        }
        cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
        int shown_count = 0;
        cui_box sb;
        memset(&sb, 0, sizeof sb);
        sb.height = CUI_FIT;
        sb.max_height = 300;
        cui_id scid = cui_make_id(ui, "#list");
        cui__scroll_begin_ex(ui, scid, &sb, false);
        ui->nodes[cui__current(ui)].h = CUI_FIT;
        ui->nodes[cui__current(ui)].min_h = 0;
        /* 列表末尾多一项「自定义…」：选它不直接改变下标，而是原地进入编辑，
         * 只有回车校验通过后才把 *index 写成 count */
        int list_count = count + (editable ? 1 : 0);
        for (int k = 0; k < list_count; k++) {
            const char *label = k < count
                                    ? items[k]
                                    : (o->custom_label && *o->custom_label ? o->custom_label : "自定义…");
            if (o->searchable && !cui__contains_ci(label, st->query)) continue;
            cui_menu_item_opts mo;
            memset(&mo, 0, sizeof mo);
            mo.checked = k == *index;
            mo.icon = k < count && o->icons ? o->icons[k] : NULL;
            cui_push_id_int(ui, k);
            bool picked = cui_menu_item_ex(ui, label, &mo);
            cui_pop_id(ui);
            if (picked) {
                if (k < count) {
                    *index = k;
                } else {
                    st->backup_index = *index;
                    snprintf(st->backup, sizeof st->backup, "%s", o->custom_value);
                    snprintf(st->draft, sizeof st->draft, "%s",
                             (*index >= 0 && *index < count) ? items[*index] : o->custom_value);
                    st->want_edit = true;
                }
            }
            shown_count++;
        }
        if (shown_count == 0) {
            int e = cui__node_new(ui, 0);
            ui->nodes[e].pad[0] = ui->nodes[e].pad[2] = 10; ui->nodes[e].pad[3] = 10;
            cui__open(ui, e);
            cui__text_node(ui, "No results", -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), CUI_C(ui, TEXT_MUTED), false);
            cui__close(ui);
        }
        (void)nav;
        cui__scroll_end_ex(ui);
        cui__popup_end(ui);
    }
    cui__select_refocus(ui, id, sid, p && p->open && o->searchable, disabled);   /* 已选中某项 */
    return changed || *index != old;
}

/* ------------------------------------------------------------------------ */
/* 提示气泡 */
/* ------------------------------------------------------------------------ */

typedef struct { char text[256]; cui_id anchor, shown, block; cui_spring t, ox, oy; double last_shown; bool visible, passive; } cui__tooltip_state;
static cui__tooltip_state *cui__tooltip_get(cui_ctx *ui) { return cui_state(ui, 0x7001717u, sizeof(cui__tooltip_state)); }

/** 提示气泡真正出现之前，悬停处于冷启动状态。 */
void cui_tooltip(cui_ctx *ui, const char *text) {
    cui_id anchor = ui->last_id;
    if (!anchor || !text) return;
    cui__tooltip_state *tt = cui__tooltip_get(ui);
    /* 已经被点过的控件，在指针离开之前不再弹提示：按下的那一刻气泡就收了，
     * 松开时指针还停在原处，暖态延迟是 0，气泡会立刻又冒出来，来回闪。
     * 解除条件只有一个——指针移出这个控件。 */
    if (tt->block == anchor) {
        if (ui->hot != anchor) tt->block = 0;
        else {
            if (ui->tooltip_id == anchor) ui->tooltip_id = 0;
            return;
        }
    }
    bool hovered = ui->hot == anchor && ui->active == 0 && !ui->mdown[0];
    if (ui->hot == anchor && (ui->active == anchor || ui->mdown[0])) {
        /* 按住期间就记账，而不是等"点击"事件：气泡在按下时已经消失，
         * 松开那一帧来不及阻止它重新出现。 */
        tt->block = anchor;
        if (ui->tooltip_id == anchor) ui->tooltip_id = 0;
        return;
    }
    if (hovered) {
        if (ui->tooltip_id != anchor) {
            ui->tooltip_id = anchor;
            ui->hover_start = ui->time;
        }
        bool warm = tt->last_shown > 0 && ui->time - tt->last_shown < 0.4;
        float delay = warm ? 0.0f : 0.55f;
        if (ui->time - ui->hover_start >= delay) {
            snprintf(tt->text, sizeof tt->text, "%s", text);
            tt->anchor = anchor;
            tt->visible = true;
            tt->passive = false;
        } else {
            cui__wakeup_after(ui, (float)(delay - (ui->time - ui->hover_start)) + 0.01f);
        }
    } else if (ui->tooltip_id == anchor) {
        ui->tooltip_id = 0;
    }
}

/** 类似 `cui_tooltip`，用于非交互的矩形（被截断的标签）。若同一帧内两者都请求，
 * 组件自身的提示气泡优先。 */
void cui__tooltip_passive(cui_ctx *ui, cui_id anchor, const char *text) {
    cui__tooltip_state *tt = cui__tooltip_get(ui);
    if (tt->visible && !tt->passive) return;
    if (ui->active != 0) return;
    /* 调用方以纯矩形检测指针；该矩形之上打开的菜单、气泡浮层或对话框拥有指针，
     * 因此其标签保持静默 */
    if (ui->hot_layer != ui->current_layer) return;
    if (ui->tooltip_id != anchor) { ui->tooltip_id = anchor; ui->hover_start = ui->time; }
    bool warm = tt->last_shown > 0 && ui->time - tt->last_shown < 0.4;
    float delay = warm ? 0.0f : 0.7f;
    if (ui->time - ui->hover_start >= delay) {
        snprintf(tt->text, sizeof tt->text, "%s", text);
        tt->anchor = anchor;
        tt->visible = true;
        tt->passive = true;
    } else {
        cui__wakeup_after(ui, (float)(delay - (ui->time - ui->hover_start)) + 0.01f);
    }
}

static void cui__tooltip_render(cui_ctx *ui) {
    cui__tooltip_state *tt = cui__tooltip_get(ui);
    /* 屏蔽只对"指针还停在原控件上"有效；指针离开后再回来，提示照常触发。
     * 归零放在渲染里而不是 cui_tooltip 里：指针移走后控件不再调用提示接口。 */
    if (tt->block && ui->hot != tt->block) tt->block = 0;
    bool show = tt->visible && (tt->passive || ui->hot == tt->anchor);
    cui__spring(ui, &tt->t, show ? 1.0f : 0.0f, show ? 0.2f : 0.12f, 0.0f);
    if (show) tt->last_shown = ui->time;
    tt->visible = false;
    if (!show) tt->passive = false;
    if (tt->t.x <= 0.01f || !tt->anchor) { tt->shown = 0; tt->ox.x = tt->oy.x = 0; return; }
    /* 处于热态时移到相邻元素，提示气泡从原位置移动过去，而不是再次弹出 */
    if (tt->anchor != tt->shown) {
        if (tt->shown && tt->t.x > 0.3f && cui__has_prev_rect(ui, tt->shown) && cui__has_prev_rect(ui, tt->anchor)) {
            cui_rect a = cui__prev_rect(ui, tt->shown), b = cui__prev_rect(ui, tt->anchor);
            tt->ox.x += (a.x + a.w * 0.5f) - (b.x + b.w * 0.5f);
            tt->oy.x += a.y - b.y;
        }
        tt->shown = tt->anchor;
    }
    cui__spring(ui, &tt->ox, 0, 0.32f, 0.08f);
    cui__spring(ui, &tt->oy, 0, 0.32f, 0.08f);
    float t = cui__clampf(tt->t.x, 0, 1);
    int root = cui__float_begin(ui, 0x7001718u, 0x7FFFFFF0, tt->anchor, CUI_PLACE_TOP, 6);
    cui_node *n = &ui->nodes[root];
    n->bg = ui->mode == CUI_THEME_DARK ? cui_oklch(0.93f, 0, 0, 1) : cui_oklch(0.20f, 0, 0, 1);
    n->radius = CUI_CORNERS(CUI__R_ITEM(ui));
    n->pad[0] = n->pad[2] = 5; n->pad[1] = n->pad[3] = 9;
    n->opacity = t;
    n->scale = CUI__ENTER_SCALE + (1.0f - CUI__ENTER_SCALE) * t;
    n->tx = tt->ox.x;
    n->ty = (1 - t) * 3 + tt->oy.x;
    n->max_w = 280;
    n->elevation = CUI_ELEVATION_RAISED;
    bool dark = ui->mode == CUI_THEME_DARK;
    cui_color fg = dark ? cui_oklch(0.18f, 0, 0, 1) : cui_oklch(0.98f, 0, 0, 1);
    /* "Label  ·  Ctrl B"：快捷键以低调键帽的形式位于标签旁 */
    const char *sep = strstr(tt->text, "  \xc2\xb7  ");
    if (sep) {
        n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 8;
        /* 键帽到右边缘的距离与到上下边缘的距离相同 */
        n->pad[1] = 5; n->pad[3] = 8;
        int tx = cui__text_node(ui, tt->text, (int)(sep - tt->text), CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_sm), fg, false);
        ui->nodes[tx].line_height = 1.35f;
        const char *keys = sep + 6;
        int row = cui__node_new(ui, 0);
        ui->nodes[row].dir = CUI_ROW; ui->nodes[row].gap = 3;
        cui__open(ui, row);
        while (*keys) {
            const char *e = strchr(keys, ' ');
            int len = e ? (int)(e - keys) : (int)strlen(keys);
            if (len > 0) {
                int k = cui__node_new(ui, 0);
                cui_node *kn = &ui->nodes[k];
                kn->pad[1] = kn->pad[3] = 5; kn->pad[0] = kn->pad[2] = 1;
                kn->radius = CUI_CORNERS(4);
                kn->bg = cui_alpha(fg, 0.14f);
                kn->min_w = 18;
                kn->dir = CUI_ROW; kn->justify = CUI_JUSTIFY_CENTER;
                cui__open(ui, k);
                int kt = cui__text_node(ui, keys, len, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_xs), cui_alpha(fg, 0.75f), false);
                ui->nodes[kt].line_height = 1.4f;
                cui__close(ui);
            }
            if (!e) break;
            keys = e + 1;
        }
        cui__close(ui);
    } else {
        int tx = cui__text_node(ui, tt->text, -1, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_sm), fg, true);
        ui->nodes[tx].line_height = 1.35f;
    }
    cui__float_end(ui);
}

/* ------------------------------------------------------------------------ */
/* 对话框与抽屉面板 */
/* ------------------------------------------------------------------------ */

/* 用户可移动和缩放的对话框在此保存其相对中心的偏移与尺寸；grab 是指针正抓住的部
 * 位（`CUI__GRAB_*`），rest 是抓取开始时的状态。opener 是模态打开时持有焦点的控件，
 * 关闭时把焦点还给它（v1.6 052629d）。 */
typedef struct {
    cui_spring t; uint64_t opened; bool was_open; int z;
    cui_id opener;
    float dx, dy, w, h;
    int grab;
    float gx, gy, x0, y0, w0, h0;
} cui__modal_state;

enum { CUI__GRAB_LEFT = 1, CUI__GRAB_RIGHT = 2, CUI__GRAB_TOP = 4, CUI__GRAB_BOTTOM = 8, CUI__GRAB_MOVE = 16 };
enum { CUI__GRIP_DRAG = 1, CUI__GRIP_RESIZE = 2 };

#define CUI__DIALOG_MIN_W 240.0f
#define CUI__DIALOG_MIN_H 120.0f
#define CUI__DIALOG_EDGE_IN 6.0f     /* 边框内侧的抓取区域 */
#define CUI__DIALOG_EDGE_OUT 3.0f    /* 以及边框外侧 */

/* 点位于 r 的哪些边上（`CUI__GRAB_*` 位），不在边框附近时为 0。 */
static int cui__dialog_edges(cui_rect r, float x, float y) {
    if (x < r.x - CUI__DIALOG_EDGE_OUT || x > r.x + r.w + CUI__DIALOG_EDGE_OUT ||
        y < r.y - CUI__DIALOG_EDGE_OUT || y > r.y + r.h + CUI__DIALOG_EDGE_OUT) return 0;
    int e = 0;
    if (x < r.x + CUI__DIALOG_EDGE_IN) e |= CUI__GRAB_LEFT;
    else if (x > r.x + r.w - CUI__DIALOG_EDGE_IN) e |= CUI__GRAB_RIGHT;
    if (y < r.y + CUI__DIALOG_EDGE_IN) e |= CUI__GRAB_TOP;
    else if (y > r.y + r.h - CUI__DIALOG_EDGE_IN) e |= CUI__GRAB_BOTTOM;
    return e;
}

/* 抓取持续期间，将指针的移动转换为新的偏移与尺寸。 */
static void cui__dialog_follow(cui_ctx *ui, cui__modal_state *st) {
    float ddx = ui->mx - st->gx, ddy = ui->my - st->gy;
    if (st->grab & CUI__GRAB_MOVE) { st->dx = st->x0 + ddx; st->dy = st->y0 + ddy; return; }
    /* 面板居中，因此将一条边移动 d 会使中心移动 d / 2 */
    if (st->grab & (CUI__GRAB_LEFT | CUI__GRAB_RIGHT)) {
        float sign = (st->grab & CUI__GRAB_RIGHT) ? 1.0f : -1.0f;
        st->w = cui__clampf(st->w0 + sign * ddx, CUI_MIN(CUI__DIALOG_MIN_W, ui->vw - 32), ui->vw - 32);
        st->dx = st->x0 + sign * (st->w - st->w0) * 0.5f;
    }
    if (st->grab & (CUI__GRAB_TOP | CUI__GRAB_BOTTOM)) {
        float sign = (st->grab & CUI__GRAB_BOTTOM) ? 1.0f : -1.0f;
        st->h = cui__clampf(st->h0 + sign * ddy, CUI__DIALOG_MIN_H, CUI_MAX(CUI__DIALOG_MIN_H, ui->vh - 48));
        st->dy = st->y0 + sign * (st->h - st->h0) * 0.5f;
    }
}

/* 可移动或缩放对话框的输入，和其他控件一样按上一帧的矩形读取。它在遮罩读取指
 * 针之前运行：抓取会占用 `ui->active`，因此在面板外松手不会被当作对遮罩的点
 * 击。 */
static void cui__dialog_grip(cui_ctx *ui, cui__modal_state *st, cui_id id, cui_id scrim, int grip) {
    cui_id head = id ^ 0xD2A6u, edge = id ^ 0x6A1Fu;
    cui_rect pr = cui__prev_rect(ui, id ^ 0x9A4Eu);
    bool settled = st->t.x > 0.99f && pr.w > 0;
    int zone = 0;
    if ((grip & CUI__GRIP_RESIZE) && settled && (ui->active == 0 || ui->active == edge)) {
        cui_rect r = { pr.x + st->dx, pr.y + st->dy, pr.w, pr.h };
        zone = cui__dialog_edges(r, ui->mx, ui->my);
        /* 边框上的控件（关闭按钮）优先 */
        if (zone && ui->hot && ui->hot != scrim && ui->hot != head) zone = 0;
    }
    if (zone && ui->mpressed[CUI_MOUSE_LEFT] && ui->active == 0) {
        ui->active = edge;
        st->grab = zone;
        st->gx = ui->mx; st->gy = ui->my; st->x0 = st->dx; st->y0 = st->dy;
        st->w0 = st->w > 0 ? st->w : pr.w;
        st->h0 = st->h > 0 ? st->h : pr.h;
        if (!(st->w > 0)) st->w = st->w0;
        if (!(st->h > 0)) st->h = st->h0;
    }
    if (grip & CUI__GRIP_DRAG) {
        cui_interact hr = cui__interact(ui, head, CUI_IF_DRAG);
        if (hr.hovered || hr.active) cui__set_cursor(ui, CUI_CURSOR_MOVE);
        if (hr.active && hr.pressed && !st->grab) {
            st->grab = CUI__GRAB_MOVE;
            st->gx = ui->mx; st->gy = ui->my; st->x0 = st->dx; st->y0 = st->dy;
        }
    }
    bool held = (ui->active == edge || ui->active == head) && ui->mdown[CUI_MOUSE_LEFT];
    if (!held) {
        st->grab = 0;
        if (ui->active == edge) ui->active = 0;   /* 边缘 id 没有对应控件来清除 */
    }
    if (st->grab) cui__dialog_follow(ui, st);
    if (zone || (st->grab && !(st->grab & CUI__GRAB_MOVE))) {
        int g = st->grab ? st->grab : zone;
        cui__set_cursor(ui, (g & (CUI__GRAB_LEFT | CUI__GRAB_RIGHT)) ? CUI_CURSOR_RESIZE_EW : CUI_CURSOR_RESIZE_NS);
    }
    /* 将保存的宽度限制在窗口内，即使窗口缩小后也是如此 */
    if (st->w > 0) st->w = cui__clampf(st->w, CUI_MIN(CUI__DIALOG_MIN_W, ui->vw - 32), ui->vw - 32);
    /* 将面板限制在窗口内 */
    float sw = st->w > 0 ? st->w : pr.w, sh = st->h > 0 ? st->h : pr.h;
    float mx = CUI_MAX(0, (ui->vw - sw) * 0.5f), my = CUI_MAX(0, (ui->vh - sh) * 0.5f);
    st->dx = cui__clampf(st->dx, -mx, mx);
    st->dy = cui__clampf(st->dy, -my, my);
}


/* id 在某个焦点顺序（上一帧或本帧已构建部分）中的下标，未构建为 -1。 */
static int cui__focus_index(const cui__focus_entry *order, int count, cui_id id) {
    for (int i = 0; i < count; i++) if (order[i].id == id) return i;
    return -1;
}

/* 模态关闭的那一帧把焦点还给打开时持有它的控件（平台对话框行为）。
 * 焦点被应用/用户移出模态、或 opener 已不再构建时保持不动；本帧已不再构建的控件
 * （模态内被移除，如 Save 变 spinner）仍视为模态内。另一模态仍打开且 opener 在其后时
 * 也不归还（否则 Enter 会隔着 scrim 按下页面上的按钮）。v1.6 052629d/194b7b3/c1993e9。 */
static void cui__modal_return_focus(cui_ctx *ui, cui_id modal, cui_id opener) {
    if (ui->focus) {
        int i = cui__focus_index(ui->prev_focus_order, ui->prev_focus_count, ui->focus);
        if (i < 0 && cui__focus_index(ui->focus_order, ui->focus_count, ui->focus) >= 0) return;   /* 本帧新建、模态之前 */
        if (i >= 0 && !cui__layer_in_modal(ui, ui->prev_focus_order[i].layer, modal, true)) return;
    }
    int at = opener ? cui__focus_index(ui->prev_focus_order, ui->prev_focus_count, opener) : -1;
    if (at < 0) return;
    cui_id above = ui->modal.id ? ui->modal.id : (ui->prev_modal.id != modal ? ui->prev_modal.id : 0);
    if (above && !cui__layer_in_modal(ui, ui->prev_focus_order[at].layer, above, false)) return;
    /* opener 多半在本帧早前已构建、没画焦点环：再画一帧（减弱动效时退出动画不会请求该帧）。c90f976 */
    if (ui->focus != opener) cui_request_redraw(ui);
    ui->focus = opener;
}

static bool cui__modal_begin(cui_ctx *ui, cui_id id, const char *title, bool *open, const char *description, float width,
                             bool persistent, bool close_button, int kind, cui_side side, int grip) {
    cui__modal_state *st = cui_state(ui, id, sizeof *st);
    bool is_open = open && *open;
    if (is_open && !st->was_open) {
        st->opened = ui->frame; st->z = CUI__Z_LAYER + ++ui->layer_seq;
        st->dx = st->dy = st->w = st->h = 0; st->grab = 0;   /* 对话框以其自身尺寸居中打开 */
        st->opener = ui->focus;
    }
    if (!is_open && st->was_open) cui__modal_return_focus(ui, id, st->opener);
    st->was_open = is_open;
    float target = is_open ? 1.0f : 0.0f;
    if (is_open) {
        if (kind == 0) cui__spring(ui, &st->t, target, CUI__SPRING_DIALOG);
        else cui__spring(ui, &st->t, target, 0.42f, 0.0f);   /* 抽屉面板的位移为整个屏幕高度 */
    } else cui__spring(ui, &st->t, target, CUI__SPRING_EXIT);
    if (!is_open && st->t.x <= 0.01f) { st->t.x = 0; st->t.v = 0; return false; }
    float t = cui__clampf(st->t.x, 0, 1);
    cui_id scrim_id = id ^ 0x5C819u;
    int z = st->z ? st->z : CUI__Z_LAYER + ++ui->layer_seq;
    st->z = z;
    /* Esc 与外部点击：仅最顶层的模态响应，且仅当其内部没有已打开的弹层时 */
    bool topmost = ui->prev_modal.id == 0 || ui->prev_modal.id == id;
    for (int i = 0; i < ui->popup_count; i++) if (ui->popups[i].open) topmost = false;
    if (is_open && !persistent && topmost) {
        /* 文本框获得焦点时，第一次 Esc 离开该框 */
        if (cui_key_pressed(ui, CUI_KEY_ESCAPE) && !ui->edit_prev) { *open = false; ui->kpressed[CUI_KEY_ESCAPE] = 0; }
        if (ui->mreleased[0] && ui->hot == scrim_id && ui->active == scrim_id) *open = false;
    }
    if (is_open && (!ui->modal.id || z > ui->modal.z)) {
        ui->modal = (cui_modal_layer){ id, z };
        /* 对话框打开时将键盘焦点移入其中 */
        if (st->opened == ui->frame && ui->focus_visible) ui->focus = 0;
    }
    if (is_open && kind == 0 && grip) cui__dialog_grip(ui, st, id, scrim_id, grip);
    cui__interact(ui, scrim_id, 0);
    int root = cui__float_begin(ui, id, z, 0, CUI__PLACE_FULL, 0);
    cui_node *rn = &ui->nodes[root];
    rn->id = scrim_id;
    ui->current_layer = id;
    rn->bg = cui_alpha(CUI_C(ui, SCRIM), t);
    rn->flags |= CUI_NF_BLOCKER | CUI_NF_INTERACTIVE;
    rn->dir = CUI_STACK;
    if (kind == 0) { rn->align = CUI_ALIGN_CENTER; rn->justify = CUI_JUSTIFY_CENTER; }
    else {
        rn->pad[0] = rn->pad[1] = rn->pad[2] = rn->pad[3] = 8;
        rn->align = side == CUI_SIDE_LEFT ? CUI_ALIGN_START : CUI_ALIGN_END;
        rn->justify = side == CUI_SIDE_TOP ? CUI_JUSTIFY_START : (side == CUI_SIDE_BOTTOM ? CUI_JUSTIFY_END : CUI_JUSTIFY_START);
        if (side == CUI_SIDE_TOP || side == CUI_SIDE_BOTTOM) rn->align = CUI_ALIGN_START;
    }
    int panel = cui__node_new(ui, id ^ 0x9A4Eu);
    cui_node *pn = &ui->nodes[panel];
    pn->bg = CUI_C(ui, SURFACE_RAISED);
    pn->border = 1;
    pn->border_color = ui->mode == CUI_THEME_DARK ? CUI_C(ui, BORDER) : cui_alpha(cui__rgba(0, 0, 0, 255), 0.06f);
    pn->radius = CUI_CORNERS(ui->theme.radius_surface);
    pn->elevation = CUI_ELEVATION_FLOATING;
    pn->elevation_alpha = 1;
    pn->pad[0] = pn->pad[1] = pn->pad[2] = pn->pad[3] = 24;
    pn->gap = 16;
    pn->flags |= CUI_NF_HIT_OPAQUE;
    if (kind == 0) {
        pn->w = CUI_PX(st->w > 0 ? st->w : CUI_MIN(width, ui->vw - 32));
        pn->max_h = ui->vh - 48;
        if (st->h > 0) { pn->h = CUI_PX(st->h); pn->flags |= CUI_NF_CLIP; }
        pn->opacity = t;
        pn->scale = CUI__ENTER_SCALE + (1.0f - CUI__ENTER_SCALE) * t;
        pn->tx = st->dx;
        pn->ty = (1 - t) * 10 + st->dy;
    } else {
        bool horiz = side == CUI_SIDE_LEFT || side == CUI_SIDE_RIGHT;
        if (horiz) { pn->w = CUI_PX(CUI_MIN(width, ui->vw - 16)); pn->h = CUI_PX(ui->vh - 16); }
        else { pn->w = CUI_PX(ui->vw - 16); pn->h = CUI_PX(CUI_MIN(width, ui->vh - 16)); }
        float dist = (horiz ? width : width) + 24;
        float off = (1 - t) * dist;
        if (side == CUI_SIDE_RIGHT) pn->tx = off;
        else if (side == CUI_SIDE_LEFT) pn->tx = -off;
        else if (side == CUI_SIDE_BOTTOM) pn->ty = off;
        else pn->ty = -off;
    }
    cui__open(ui, panel);
    cui__modal_build *b = &ui->mb_stack[ui->mb_depth < 8 ? ui->mb_depth : 7];
    if (ui->mb_depth < 8) ui->mb_depth++;
    b->id = id;
    b->disabled_pushed = !is_open;
    if (!is_open) cui_push_disabled(ui, true);
    if (ui->dialog_depth < 8) ui->dialog_stack[ui->dialog_depth++] = id;
    cui_push_id_int(ui, (int)id);
    /* 头部 */
    int head = cui__node_new(ui, (kind == 0 && (grip & CUI__GRIP_DRAG)) ? id ^ 0xD2A6u : 0);
    if (kind == 0 && (grip & CUI__GRIP_DRAG)) cui__mark_interactive(ui, head, 0);
    ui->nodes[head].dir = CUI_ROW; ui->nodes[head].align = CUI_ALIGN_START; ui->nodes[head].gap = 12;
    cui__open(ui, head);
    int hc = cui__node_new(ui, 0);
    ui->nodes[hc].gap = 6; ui->nodes[hc].w = CUI_FILL;
    cui__open(ui, hc);
    int tt = cui__text_node(ui, title, cui__display_len(title), CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.heading[3]), CUI_C(ui, FOREGROUND), true);
    ui->nodes[tt].line_height = 1.3f;
    if (description) {
        int dt = cui__text_node(ui, description, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), CUI_C(ui, TEXT_SECONDARY), true);
        ui->nodes[dt].line_height = 1.5f;
    }
    cui__close(ui);
    if (close_button) {
        cui_button_opts bo;
        memset(&bo, 0, sizeof bo);
        bo.size = CUI_SIZE_SM;
        bo.tooltip = "Close";
        if (cui_icon_button_ex(ui, CUI_ICON_X, &bo) && open) *open = false;
        ui->nodes[ui->last_node].ty = -4;
        ui->nodes[ui->last_node].tx = 6;
    }
    cui__close(ui);
    if (kind == 1) {
        /* 抽屉面板内容可滚动 */
        cui_box sb;
        memset(&sb, 0, sizeof sb);
        sb.height = CUI_FILL;
        sb.gap = 16;
        cui__scroll_begin_ex(ui, cui_make_id(ui, "#sheet-body"), &sb, false);
    }
    return true;
}

static void cui__modal_end(cui_ctx *ui, int kind) {
    if (kind == 1) cui__scroll_end_ex(ui);
    cui_pop_id(ui);
    cui__close(ui);           /* 面板 */
    cui__float_end(ui);       /* 根节点 */
    if (ui->dialog_depth > 0) ui->dialog_depth--;
    if (ui->mb_depth > 0) {
        cui__modal_build *b = &ui->mb_stack[--ui->mb_depth];
        if (b->disabled_pushed) cui_pop_disabled(ui);
    }
}

bool cui_dialog_begin(cui_ctx *ui, const char *title, bool *open, const cui_dialog_opts *o) {
    cui_dialog_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, title) ^ 0xD1A106u;
    return cui__modal_begin(ui, id, title, open, o->description, o->width > 0 ? o->width : 440, o->persistent, !o->no_close_button, 0, CUI_SIDE_RIGHT,
                             (o->draggable ? CUI__GRIP_DRAG : 0) | (o->resizable ? CUI__GRIP_RESIZE : 0));
}

void cui_dialog_end(cui_ctx *ui) { cui__modal_end(ui, 0); }

void cui_dialog_footer_begin(cui_ctx *ui) {
    /* 高度被拉得超过内容的对话框会将页脚保持在底边 */
    if (ui->dialog_depth > 0) {
        cui__modal_state *st = cui_state(ui, ui->dialog_stack[ui->dialog_depth - 1], sizeof *st);
        if (st->h > 0) {
            int fill = cui__node_new(ui, 0);
            ui->nodes[fill].h = CUI_FILL;
        }
    }
    int row = cui__node_new(ui, 0);
    cui_node *n = &ui->nodes[row];
    n->dir = CUI_ROW; n->gap = 8; n->justify = CUI_JUSTIFY_END;
    n->pad[0] = 8;
    cui__open(ui, row);
}

void cui_dialog_footer_end(cui_ctx *ui) { cui__close(ui); }

bool cui_sheet_begin(cui_ctx *ui, const char *title, bool *open, const cui_sheet_opts *o) {
    cui_sheet_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, title) ^ 0x5EE7u;
    return cui__modal_begin(ui, id, title, open, o->description, o->size > 0 ? o->size : 400, false, true, 1, o->side, 0);
}

void cui_sheet_end(cui_ctx *ui) { cui__modal_end(ui, 1); }

/* ------------------------------------------------------------------------ */
/* 临时通知 */
/* ------------------------------------------------------------------------ */

/** 拷贝字符串到定长缓冲，截断时回退到完整 UTF-8 码点边界，避免末尾留下半个汉字。 */
static void cui__toast_copy_str(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    snprintf(dst, cap, "%s", src ? src : "");
    size_t n = strlen(dst);
    if (n == 0 || ((unsigned char)dst[n - 1] & 0x80) == 0) return;
    size_t pos = n;
    while (pos > 0 && ((unsigned char)dst[pos - 1] & 0xC0) == 0x80) pos--;
    if (pos == 0) { dst[0] = '\0'; return; }
    unsigned char lead = (unsigned char)dst[pos - 1];
    size_t need = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : (lead & 0xF8) == 0xF0 ? 4 : 1;
    if (n - (pos - 1) < need) dst[pos - 1] = '\0';
}

/** 创建时即启动计时，使空闲间隔不会让新的临时通知提前老化。 */
int cui_toast_ex(cui_ctx *ui, const char *title, const cui_toast_opts *o) {
    cui_toast_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (ui->toast_count >= CUI_MAX_TOASTS) {
        memmove(&ui->toasts[0], &ui->toasts[1], sizeof(cui_toast_item) * (CUI_MAX_TOASTS - 1));
        ui->toast_count--;
    }
    cui_toast_item *t = &ui->toasts[ui->toast_count++];
    memset(t, 0, sizeof *t);
    t->handle = ui->toast_next_handle++;
    t->last_tick = ui->time;
    cui__toast_copy_str(t->title, sizeof t->title, title);
    if (o->description) cui__toast_copy_str(t->desc, sizeof t->desc, o->description);
    if (o->action) cui__toast_copy_str(t->action, sizeof t->action, o->action);
    t->tone = o->tone;
    t->show_timer = o->show_timer;
    t->duration = o->duration != 0 ? o->duration : (o->show_timer ? 6.0f : 4.0f);
    t->height = 64;
    ui->animating = true;
    return t->handle;
}

bool cui_toast_action_clicked(cui_ctx *ui, int handle) {
    for (int i = 0; i < ui->toast_count; i++)
        if (ui->toasts[i].handle == handle && ui->toasts[i].action_clicked) { ui->toasts[i].action_clicked = false; return true; }
    return false;
}

void cui_toast_dismiss(cui_ctx *ui, int handle) {
    for (int i = 0; i < ui->toast_count; i++) if (ui->toasts[i].handle == handle) ui->toasts[i].dismissed = true;
}

typedef struct { float hover; bool paused; } cui__toasts_state;

typedef struct { float frac; cui_color c; } cui__toast_timer;
static void cui__paint_toast_timer(cui_ctx *ui, cui_node *n, void *data) {
    cui__toast_timer *p = data;
    cui_rect r = n->rect;
    float inset = n->radius.bl;
    float w = (r.w - inset * 2) * cui__clampf(p->frac, 0, 1);
    if (w > 0) cui_draw_rect(ui, (cui_rect){ r.x + inset, r.y + r.h - 3, w, 2 }, CUI_CORNERS(1), p->c);
}

/** 处理输入前先计入已流逝时间，悬停期间暂停计时。 */
static void cui__toasts_render(cui_ctx *ui) {
    if (ui->toast_count == 0) return;
    cui_id root_id = 0x70A57u;
    cui__toasts_state *ts = cui_state(ui, root_id, sizeof *ts);
    bool hovered = ui->hot_layer == root_id;
    /* 已流逝的时间间隔归属上一帧的悬停状态。 */
    bool was_paused = ts->paused;
    ts->paused = hovered;
    cui__tween(ui, &ts->hover, hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    float W = CUI_MIN(360.0f, ui->vw - 32);
    /* 老化、消失、移除 */
    for (int i = 0; i < ui->toast_count; i++) {
        cui_toast_item *t = &ui->toasts[i];
        if (t->duration > 0 && !t->dismissed) {
            if (!was_paused) t->age += (float)(ui->time - t->last_tick);
            t->last_tick = ui->time;
            if (t->age >= t->duration) t->dismissed = true;
            else if (!hovered) cui__wakeup_after(ui, t->duration - t->age + 0.01f);
        }
        cui__spring(ui, &t->enter, t->dismissed ? 0.0f : 1.0f, t->dismissed ? 0.22f : 0.38f, 0.0f);
    }
    for (int i = 0; i < ui->toast_count;) {
        cui_toast_item *rt = &ui->toasts[i];
        bool gone = rt->sx.x > 0.5f ? rt->sx.x >= W + 40 : rt->enter.x <= 0.01f;
        if (rt->dismissed && gone) {
            memmove(&ui->toasts[i], &ui->toasts[i + 1], sizeof(cui_toast_item) * (size_t)(ui->toast_count - i - 1));
            ui->toast_count--;
        } else i++;
    }
    if (ui->toast_count == 0) return;
    /* 布局：最新的在底部最前；折叠时较旧的从后露出边缘 */
    float gap = 8, peek = 10;
    bool expanded = ts->hover > 0.5f;
    float total = 0;
    int visible = 0;
    for (int i = ui->toast_count - 1; i >= 0; i--) {
        cui_toast_item *t = &ui->toasts[i];
        if (t->dismissed) continue;
        total += t->height + (visible ? gap : 0);
        visible++;
    }
    float front_h = ui->toasts[ui->toast_count - 1].height;
    float collapsed_h = front_h + peek * (float)CUI_MIN(visible - 1, 2);
    float H = expanded ? total : collapsed_h;
    if (H < 1) H = front_h;
    int root = cui__float_begin(ui, root_id, 0x7FFFFF00, 0, CUI__PLACE_POINT, 0);
    cui_node *rn = &ui->nodes[root];
    rn->fx = ui->vw - W - 16;
    rn->fy = ui->vh - 16 - H;
    rn->w = CUI_PX(W);
    rn->h = CUI_PX(H);
    rn->flags |= CUI_NF_HIT_OPAQUE;
    /* 第一遍：位置，从最新开始 */
    float ty[CUI_MAX_TOASTS], tsc[CUI_MAX_TOASTS], talpha[CUI_MAX_TOASTS];
    int tlevel[CUI_MAX_TOASTS];
    {
        float y_expanded = H;
        int depth = 0;
        for (int i = ui->toast_count - 1; i >= 0; i--) {
            cui_toast_item *t = &ui->toasts[i];
            int level = depth;
            float target_y_exp = y_expanded - t->height;
            float target_y_col = H - front_h - peek * (float)CUI_MIN(level, 3) + (front_h - t->height);
            if (level == 0) target_y_col = H - t->height;
            float target = cui__lerp(target_y_col, target_y_exp, ts->hover);
            if (t->y.x == 0 && t->y.v == 0) t->y.x = target;
            cui__spring(ui, &t->y, target, CUI_SPRING_SMOOTH);
            ty[i] = t->y.x;
            tsc[i] = cui__lerp(1.0f - 0.05f * (float)CUI_MIN(level, 3), 1.0f, ts->hover);
            talpha[i] = level >= 3 && !expanded ? 0.0f : 1.0f;
            tlevel[i] = level;
            if (!t->dismissed) { y_expanded -= t->height + gap; depth++; }
        }
    }
    /* 第二遍：从最旧开始构建，使最新的绘制在最上层 */
    for (int i = 0; i < ui->toast_count; i++) {
        cui_toast_item *t = &ui->toasts[i];
        float sc = tsc[i], alpha = talpha[i];
        float e = cui__clampf(t->enter.x, 0, 1);
        cui_id tid = cui__hash(&t->handle, sizeof t->handle, root_id);
        /* 右滑消失：临时通知跟随指针，向左时如橡皮筋般受阻，快速甩动或长距离拖
         * 动会带着速度将其移出屏幕 */
        if (!t->dismissed) {
            cui_interact sr = cui__interact(ui, tid, CUI_IF_DRAG);
            if (sr.pressed && !t->swiping && ui->mpressed[0]) { t->swiping = true; t->grab_x = ui->mx - t->sx.x; t->vel = 0; }
            if (t->swiping) {
                if (ui->mdown[0]) {
                    float raw = ui->mx - t->grab_x;
                    float dx = raw >= 0 ? raw : raw * W * 0.55f / (W + 0.55f * -raw) * 0.35f;
                    if (ui->dt > 0) t->vel = cui__lerp(t->vel, (dx - t->sx.x) / ui->dt, 0.5f);
                    t->sx.x = dx; t->sx.v = 0;
                    if (fabsf(raw) > 3) cui__set_cursor(ui, CUI_CURSOR_MOVE);
                    ui->animating = true;
                } else {
                    t->swiping = false;
                    if (t->sx.x > W * 0.35f || t->vel > 600) { t->dismissed = true; t->sx.v = CUI_MIN(CUI_MAX(t->vel, 900.0f), 2400.0f); }
                    else t->sx.v = CUI_CLAMP(t->vel, -1500.0f, 1500.0f);
                }
            }
        }
        if (!t->swiping) {
            bool flung = t->dismissed && t->sx.x > 0.5f;
            cui__spring(ui, &t->sx, flung ? W + 48 : 0.0f, flung ? 0.3f : 0.42f, flung ? 0.0f : 0.2f);
        }
        float swipe_fade = 1.0f - 0.7f * cui__clampf(t->sx.x / W, 0, 1);
        int tn = cui__absolute(ui, tid, t->sx.x, ty[i] + (t->sx.x > 0.5f ? 0 : (1 - e) * 24), W, t->height);
        cui__mark_interactive(ui, tn, 0);
        cui_node *n = &ui->nodes[tn];
        n->h = CUI_FIT;
        n->dir = CUI_ROW; n->gap = 12; n->align = CUI_ALIGN_START;
        n->pad[0] = n->pad[2] = 14; n->pad[1] = 12; n->pad[3] = 16;
        n->bg = CUI_C(ui, SURFACE_RAISED);
        n->border = 1;
        n->border_color = ui->mode == CUI_THEME_DARK ? CUI_C(ui, BORDER) : cui_alpha(cui__rgba(0, 0, 0, 255), 0.07f);
        n->radius = CUI_CORNERS(ui->theme.radius_control);
        n->elevation = CUI_ELEVATION_FLOATING;
        n->elevation_alpha = 0.8f;
        /* 裁剪子内容到卡片内沿；卡片自身的阴影、背景、描边与底部计时条不受裁剪影响 */
        n->flags |= CUI_NF_CLIP;
        n->opacity = (t->sx.x > 0.5f && t->dismissed ? 1.0f : e) * alpha * swipe_fade;
        n->scale = sc;
        if (t->show_timer && t->duration > 0) {
            /* 一条逐渐耗尽的线：表示该操作还能保持可用的时长 */
            cui__toast_timer *tp = cui__frame_alloc(ui, sizeof *tp);
            tp->frac = 1.0f - t->age / t->duration;
            tp->c = ui->accent == CUI_ACCENT_NEUTRAL ? CUI_C(ui, TEXT_MUTED) : CUI_C(ui, ACCENT);
            n->paint = cui__paint_toast_timer;
            n->paint_data = tp;
            n->flags |= CUI_NF_PAINT_AFTER;
            if (!hovered && !t->dismissed) ui->animating = true;
        }
        cui_push_id_int(ui, t->handle);
        cui__open(ui, tn);
        const char *icon = NULL;
        cui_color ic = CUI_C(ui, TEXT_SECONDARY);
        switch (t->tone) {
        case CUI_TONE_SUCCESS: icon = CUI_ICON_CIRCLE_CHECK; ic = CUI_C(ui, SUCCESS); break;
        case CUI_TONE_WARNING: icon = CUI_ICON_TRIANGLE_ALERT; ic = CUI_C(ui, WARNING); break;
        case CUI_TONE_DANGER: icon = CUI_ICON_CIRCLE_ALERT; ic = CUI_C(ui, DANGER); break;
        case CUI_TONE_INFO: icon = CUI_ICON_INFO; ic = ui->theme.tone_sky; break;
        default: break;
        }
        if (icon) {
            int ib = cui__node_new(ui, 0);
            ui->nodes[ib].pad[0] = 1;
            cui__open(ui, ib);
            cui__icon_node(ui, icon, 16, ic);
            cui__close(ui);
        }
        int col = cui__node_new(ui, 0);
        ui->nodes[col].gap = 2; ui->nodes[col].w = CUI_FILL;
        /* 文本列自身会折行，最小宽由卡片剩余空间决定（min_w = 0），而非最长不可断词宽：
         * 否则无空格的长路径 / URL / Base64 会把 CUI_FILL 冻结在 minc_w 上，把文字和按钮顶出卡片。 */
        ui->nodes[col].flags |= CUI_NF_ADAPTIVE;
        ui->nodes[col].min_w = 0;
        cui__open(ui, col);
        int tt = cui__text_node(ui, t->title, -1, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_body), CUI_C(ui, FOREGROUND), true);
        ui->nodes[tt].line_height = 1.4f;
        if (t->desc[0]) cui__text_node(ui, t->desc, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body - 0.5f), CUI_C(ui, TEXT_SECONDARY), true);
        cui__close(ui);
        if (t->action[0]) {
            cui_button_opts bo;
            memset(&bo, 0, sizeof bo);
            bo.size = CUI_SIZE_SM;
            bo.disabled = t->dismissed;
            if (cui_button_ex(ui, t->action, &bo)) { t->action_clicked = true; t->dismissed = true; }
        }
        cui_button_opts xo;
        memset(&xo, 0, sizeof xo);
        xo.size = CUI_SIZE_SM;
        xo.color = CUI_COLOR_TEXT_MUTED;
        xo.disabled = t->dismissed;
        if (cui_icon_button_ex(ui, CUI_ICON_X, &xo)) t->dismissed = true;
        ui->nodes[ui->last_node].w = CUI_PX(24); ui->nodes[ui->last_node].h = CUI_PX(24);
        ui->nodes[ui->last_node].opacity = 0.35f + 0.65f * ts->hover;
        cui__close(ui);
        cui_pop_id(ui);
        if (tlevel[i] > 0) {
            /* 堆叠在后面的卡片仅露出边缘 */
            for (int c = ui->nodes[tn].first; c >= 0; c = ui->nodes[c].next) ui->nodes[c].opacity = CUI_MAX(0.001f, ts->hover);
        }
        /* 记录实测高度供下一帧使用 */
        cui_rect pr = cui__prev_rect(ui, tid);
        if (pr.h > 0) t->height = pr.h;
    }
    cui__float_end(ui);
}

/* ------------------------------------------------------------------------ */
/* 日历与日期选择器 */
/* ------------------------------------------------------------------------ */

#include <time.h>

cui_date cui_date_today(void) {
    time_t now = time(NULL);
    struct tm tmv;
#if defined(_WIN32)
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    cui_date d = { tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday };
    return d;
}

static int cui__days_in_month(int y, int m) {
    static const int dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return dm[(m - 1) % 12];
}

/* 0 = 星期一 */
static int cui__weekday(int y, int m, int d) {
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y -= 1;
    int w = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;  /* 0 = 星期日 */
    return (w + 6) % 7;
}

/* 日历显示的层级：先是日，点击标题进入当年的各月，再点击年份进入以十二年为一组
 * 的视图。 */
enum { CUI__CAL_DAYS, CUI__CAL_MONTHS, CUI__CAL_YEARS };
typedef struct { int view_y, view_m; bool init; int mode, year0; uint64_t built; } cui__cal_state;   /* built：它最后一次显示所在的帧 */

/* 日历各构建阶段共用的部分。 */
typedef struct {
    cui_id id;
    cui__cal_state *st;
    cui_date *value;
    cui_date today;
    float cs;                  /* 日期格尺寸 */
    bool changed;
} cui__calendar_build;

/** 标题是一个切换视图的按钮，其后带一个箭头。 */
static bool cui__calendar_title(cui_ctx *ui, cui__calendar_build *b, const char *text, const char *icon, const char *tip) {
    cui_id tid = cui__hash_str("#title", b->id);
    cui_interact r = cui__interact(ui, tid, CUI_IF_FOCUSABLE);
    float hv = cui__hover_fade(ui, tid, r.hovered, CUI__T_HOVER);
    float h = cui__control_height(ui, CUI_SIZE_SM);
    int n = cui__node_new(ui, tid);
    cui_node *tn = &ui->nodes[n];
    tn->dir = CUI_ROW; tn->align = CUI_ALIGN_CENTER; tn->gap = 4;
    tn->h = CUI_PX(h);
    tn->pad[1] = 4; tn->pad[3] = 6;
    tn->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
    tn->bg = cui_alpha(CUI_C(ui, HOVER), hv * 1.4f);
    cui__mark_interactive(ui, n, CUI_IF_FOCUSABLE);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, n);
    int ht = cui__text_node(ui, text, -1, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_body + 1), CUI_C(ui, FOREGROUND), false);
    ui->nodes[ht].line_height = 1.3f;
    ui->nodes[ht].flags |= CUI_NF_TABULAR;
    cui__icon_node(ui, icon, 14, CUI_C(ui, TEXT_MUTED));
    cui__close(ui);
    if (r.focus_visible) {
        float *fa = cui__frame_alloc(ui, sizeof(float));
        *fa = 1;
        ui->nodes[n].paint_data = fa;
        ui->nodes[n].paint = cui__paint_focus_ring_node;
        ui->nodes[n].flags |= CUI_NF_PAINT_AFTER;
    }
    ui->last_id = tid;
    cui_tooltip(ui, tip);
    return r.clicked;
}

/** 标题与翻页按钮：一月、一年或十二年。 */
static void cui__calendar_head(cui_ctx *ui, cui__calendar_build *b) {
    cui__cal_state *st = b->st;
    int head = cui__node_new(ui, 0);
    ui->nodes[head].dir = CUI_ROW; ui->nodes[head].gap = 2; ui->nodes[head].align = CUI_ALIGN_CENTER;
    cui__open(ui, head);
    const char *text, *icon = CUI_ICON_CHEVRON_DOWN, *tip, *prev, *next;
    int step;
    if (st->mode == CUI__CAL_YEARS) {
        text = cui__frame_printf(ui, "%d \xe2\x80\x93 %d", st->year0, st->year0 + 11);
        icon = CUI_ICON_CHEVRON_UP; tip = "Back to the days"; prev = "Earlier years"; next = "Later years"; step = 12;
    } else if (st->mode == CUI__CAL_MONTHS) {
        text = cui__frame_printf(ui, "%d", st->view_y);
        tip = "Choose a year"; prev = "Previous year"; next = "Next year"; step = 12;
    } else {
        text = cui__frame_printf(ui, "%s %d", cui__month_name(ui, st->view_m - 1), st->view_y);
        tip = "Choose a month and year"; prev = "Previous month"; next = "Next month"; step = 1;
    }
    if (cui__calendar_title(ui, b, text, icon, tip)) {
        if (st->mode == CUI__CAL_DAYS) st->mode = CUI__CAL_MONTHS;
        else if (st->mode == CUI__CAL_MONTHS) { st->mode = CUI__CAL_YEARS; st->year0 = st->view_y - ((st->view_y % 12) + 12) % 12; }
        else st->mode = CUI__CAL_DAYS;
    }
    int fill = cui__node_new(ui, 0);
    ui->nodes[fill].w = CUI_FILL;
    cui_button_opts bo;
    memset(&bo, 0, sizeof bo);
    bo.size = CUI_SIZE_SM;
    int turn = 0;   /* 各视图中箭头的 id 保持不变，因此焦点留在其上 */
    bo.tooltip = prev;
    if (cui__icon_button_id(ui, cui__hash_str("#prev", b->id), CUI_ICON_CHEVRON_LEFT, &bo)) turn = -1;
    bo.tooltip = next;
    if (cui__icon_button_id(ui, cui__hash_str("#next", b->id), CUI_ICON_CHEVRON_RIGHT, &bo)) turn = 1;
    if (turn && st->mode == CUI__CAL_YEARS) st->year0 += turn * step;
    else if (turn && st->mode == CUI__CAL_MONTHS) st->view_y += turn;
    else if (turn) {
        st->view_m += turn;
        if (st->view_m < 1) { st->view_m = 12; st->view_y--; }
        if (st->view_m > 12) { st->view_m = 1; st->view_y++; }
    }
    cui__close(ui);
}

/** 十二个月或十二年排成四行，高度与日期视图一致，使日历尺寸不变。 */
static void cui__calendar_picks(cui_ctx *ui, cui__calendar_build *b) {
    cui__cal_state *st = b->st;
    bool years = st->mode == CUI__CAL_YEARS;
    float days_h = cui__fs(ui, ui->theme.text_sm) * 2.0f + 6 * b->cs + 6 * 2;
    float gap = 4, slot_h = (days_h - 3 * gap) / 4, pill_h = CUI_MIN(36, slot_h);
    cui_box gb;
    memset(&gb, 0, sizeof gb);
    gb.dir = CUI_GRID; gb.columns = 3; gb.gap = gap;
    int grid = cui__node_new(ui, 0);
    cui__apply_box(ui, &ui->nodes[grid], &gb);
    cui__open(ui, grid);
    for (int k = 0; k < 12; k++) {
        int y = years ? st->year0 + k : st->view_y, m = years ? 0 : k + 1;
        int key = years ? -y : y * 100 + m;   /* 与日期视图的按键区分开 */
        cui_id pid = cui__hash(&key, sizeof key, b->id ^ 0x9E3779B9u);
        cui_interact r = cui__interact(ui, pid, CUI_IF_FOCUSABLE);
        float hv = cui__hover_fade(ui, pid, r.hovered, CUI__T_HOVER);
        bool sel = b->value && b->value->year == y && (years || b->value->month == m);
        bool now = b->today.year == y && (years || b->today.month == m);
        int slot = cui__node_new(ui, 0);
        ui->nodes[slot].h = CUI_PX(slot_h);
        ui->nodes[slot].justify = CUI_JUSTIFY_CENTER;
        cui__open(ui, slot);
        int c = cui__node_new(ui, pid);
        cui_node *cn = &ui->nodes[c];
        cn->h = CUI_PX(pill_h);
        cn->dir = CUI_ROW; cn->align = CUI_ALIGN_CENTER; cn->justify = CUI_JUSTIFY_CENTER;
        cn->radius = CUI_CORNERS(pill_h / 2);
        cn->bg = sel ? CUI_C(ui, CONTROL_ON) : cui_alpha(CUI_C(ui, HOVER), hv * 1.4f);
        if (now && !sel) { cn->border = 1; cn->border_color = CUI_C(ui, BORDER_STRONG); }
        cui__mark_interactive(ui, c, CUI_IF_FOCUSABLE);
        if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
        cui__open(ui, c);
        const char *label = years ? cui__frame_printf(ui, "%d", y) : cui__month_short(ui, k);
        int t = cui__text_node(ui, label, -1, (sel || now) ? CUI_FONT_MEDIUM : CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body),
                               sel ? CUI_C(ui, CONTROL_GLYPH) : CUI_C(ui, FOREGROUND), false);
        ui->nodes[t].line_height = 1.0f;
        ui->nodes[t].flags |= CUI_NF_TABULAR;
        cui__close(ui);
        if (r.focus_visible) {
            float *fa = cui__frame_alloc(ui, sizeof(float));
            *fa = 1;
            ui->nodes[c].paint_data = fa;
            ui->nodes[c].paint = cui__paint_focus_ring_node;
            ui->nodes[c].flags |= CUI_NF_PAINT_AFTER;
        }
        cui__close(ui);
        if (r.clicked) {
            if (years) { st->view_y = y; st->mode = CUI__CAL_MONTHS; }
            else { st->view_m = m; st->mode = CUI__CAL_DAYS; }
            if (r.keyboard_activate) ui->focus = cui__hash_str("#title", b->id);   /* 按键编号从标题之后继续 */
        }
    }
    cui__close(ui);
}

/** 星期名称与六周日期。 */
static void cui__calendar_days(cui_ctx *ui, cui__calendar_build *b) {
    cui__cal_state *st = b->st;
    cui_date *value = b->value, today = b->today;
    float cs = b->cs;
    cui_box gb;
    memset(&gb, 0, sizeof gb);
    gb.dir = CUI_GRID; gb.columns = 7; gb.gap = 2;
    int grid = cui__node_new(ui, 0);
    cui__apply_box(ui, &ui->nodes[grid], &gb);
    cui__open(ui, grid);
    for (int k = 0; k < 7; k++) {
        int t = cui__text_node(ui, cui__weekday_min(ui, k), -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), CUI_C(ui, TEXT_MUTED), false);
        ui->nodes[t].text_align = CUI_TEXT_CENTER;
        ui->nodes[t].line_height = 2.0f;
    }
    int first = cui__weekday(st->view_y, st->view_m, 1);
    int dim = cui__days_in_month(st->view_y, st->view_m);
    int pm = st->view_m == 1 ? 12 : st->view_m - 1, py = st->view_m == 1 ? st->view_y - 1 : st->view_y;
    int pdim = cui__days_in_month(py, pm);
    for (int cell = 0; cell < 42; cell++) {
        int day = cell - first + 1;
        int y = st->view_y, m = st->view_m;
        bool outside = false;
        if (day < 1) { day += pdim; m = pm; y = py; outside = true; }
        else if (day > dim) { day -= dim; m = st->view_m == 12 ? 1 : st->view_m + 1; y = st->view_m == 12 ? st->view_y + 1 : st->view_y; outside = true; }
        int key = y * 10000 + m * 100 + day;
        cui_id did = cui__hash(&key, sizeof key, b->id);
        cui_interact r = cui__interact(ui, did, CUI_IF_FOCUSABLE);
        float hv_v = cui__hover_fade(ui, did, r.hovered, CUI__T_HOVER), *hv = &hv_v;
        bool sel = value && value->year == y && value->month == m && value->day == day;
        bool is_today = today.year == y && today.month == m && today.day == day;
        int c = cui__node_new(ui, did);
        cui_node *cn = &ui->nodes[c];
        cn->h = CUI_PX(cs);
        cn->dir = CUI_ROW; cn->align = CUI_ALIGN_CENTER; cn->justify = CUI_JUSTIFY_CENTER;
        cn->radius = CUI_CORNERS(cs / 2);
        cn->bg = sel ? CUI_C(ui, CONTROL_ON) : cui_alpha(CUI_C(ui, HOVER), *hv * 1.4f);
        if (is_today && !sel) { cn->border = 1; cn->border_color = CUI_C(ui, BORDER_STRONG); }
        cui__mark_interactive(ui, c, CUI_IF_FOCUSABLE);
        if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
        cui__open(ui, c);
        char buf[4];
        snprintf(buf, sizeof buf, "%d", day);
        cui_color fg = sel ? CUI_C(ui, CONTROL_GLYPH) : outside ? CUI_C(ui, TEXT_MUTED) : CUI_C(ui, FOREGROUND);
        int t = cui__text_node(ui, buf, -1, (sel || is_today) ? CUI_FONT_MEDIUM : CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), fg, false);
        ui->nodes[t].line_height = 1.0f;
        ui->nodes[t].flags |= CUI_NF_TABULAR;
        cui__close(ui);
        if (r.focus_visible) {
            float *fa = cui__frame_alloc(ui, sizeof(float));
            *fa = 1;
            ui->nodes[c].paint_data = fa;
            ui->nodes[c].paint = cui__paint_focus_ring_node;
            ui->nodes[c].flags |= CUI_NF_PAINT_AFTER;
        }
        if (r.clicked && value) {
            value->year = y; value->month = m; value->day = day;
            if (outside) { st->view_y = y; st->view_m = m; }
            b->changed = true;
        }
    }
    cui__close(ui);
}

bool cui_calendar(cui_ctx *ui, const char *id_str, cui_date *value) {
    cui_id id = cui_make_id(ui, id_str);
    cui__cal_state *st = cui_state(ui, id, sizeof *st);
    cui__calendar_build b = { id, st, value, cui_date_today(), 34, false };
    if (!st->init) {
        cui_date base = (value && value->year) ? *value : b.today;
        st->view_y = base.year; st->view_m = base.month; st->init = true;
    }
    if (st->built + 1 != ui->frame) st->mode = CUI__CAL_DAYS;   /* 上一帧处于隐藏：再次打开时回到日期视图 */
    st->built = ui->frame;
    cui_push_id(ui, id_str);
    /* 日期格 34px，父级较窄时（手机）降至 28 */
    cui_rect cpr = cui__prev_rect(ui, id);
    float cs = cpr.w > 0 ? floorf((cpr.w - 12) / 7) : 34;
    b.cs = cs > 34 ? 34 : cs < 28 ? 28 : cs;
    int col = cui__node_new(ui, id);
    ui->nodes[col].gap = 8;
    cui__soft_width(&ui->nodes[col], CUI_FIT, 7 * 34 + 6 * 2);
    ui->nodes[col].min_w = 7 * 28 + 6 * 2;
    ui->nodes[col].flags |= CUI_NF_ADAPTIVE;
    cui__open(ui, col);
    cui__calendar_head(ui, &b);
    if (st->mode == CUI__CAL_DAYS) cui__calendar_days(ui, &b);
    else cui__calendar_picks(ui, &b);
    cui__close(ui);
    cui_pop_id(ui);
    return b.changed;
}

/** 通过键盘到达时，为日期触发器绘制焦点环。 */
bool cui_date_picker_ex(cui_ctx *ui, const char *id_str, cui_date *value, const cui_date_opts *o) {
    cui_date_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_str);
    cui_id pid = id ^ 0xDA7Eu;
    cui_popup *p = cui__popup_get(ui, pid, true);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    if (r.clicked && p) { cui__popup_set(ui, pid, !p->open); p->at_mouse = false; }
    float hv_v = cui__hover_fade(ui, id, r.hovered, CUI__T_HOVER), *hv = &hv_v;
    int col = -1;
    if (o->label) {
        col = cui__node_new(ui, 0);
        ui->nodes[col].gap = 6;
        ui->nodes[col].w = o->width.kind ? o->width : CUI_FILL;
        cui__open(ui, col);
        cui__field_label(ui, o->label);
    }
    float h = cui__control_height(ui, CUI_SIZE_MD);
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 8;
    n->h = CUI_PX(h);
    if (col >= 0) n->w = CUI_FILL; else cui__soft_width(n, o->width, 220);
    n->pad[1] = CUI__FIELD_PAD; n->pad[3] = CUI__FIELD_PAD_ICON;
    n->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
    n->bg = CUI_C(ui, SURFACE);
    n->border = 1;
    bool open = p && p->open;
    n->border_color = cui_mix(cui__control_edge(ui, *hv),
                              cui__edge_on(ui), open ? 1.0f : 0.0f);
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    cui__icon_node(ui, CUI_ICON_CALENDAR, 16, CUI_C(ui, TEXT_MUTED));
    bool has = value && value->year > 0;
    const char *txt = has ? cui__date_mdy(ui, value->month - 1, value->day, value->year)
                          : (o->placeholder ? o->placeholder : "Pick a date");
    int t = cui__text_node(ui, txt, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), has ? CUI_C(ui, FOREGROUND) : CUI_C(ui, TEXT_MUTED), false);
    ui->nodes[t].line_height = 1.3f;
    ui->nodes[t].w = CUI_FILL;
    cui__close(ui);
    if (col >= 0) cui__close(ui);
    cui__focus_ring(ui, i, r.focus_visible ? 1.0f : 0.0f);
    ui->last_id = id;
    bool changed = false;
    if (cui__popup_begin(ui, pid, id, CUI_PLACE_BOTTOM_START, 0, 12, 0, false)) {
        if (cui_calendar(ui, "#cal", value)) { changed = true; cui__popup_set(ui, pid, false); }
        cui__popup_end(ui);
    }
    return changed;
}

/* ------------------------------------------------------------------------ */
/* 颜色选择器 */
/* ------------------------------------------------------------------------ */

typedef struct { float h, s, v; bool init; cui_color last; char hex[16]; } cui__color_state;

static void cui__rgb_to_hsv(cui_color c, float *h, float *s, float *v) {
    float r = c.r / 255.0f, g = c.g / 255.0f, b = c.b / 255.0f;
    float mx = CUI_MAX(r, CUI_MAX(g, b)), mn = CUI_MIN(r, CUI_MIN(g, b)), d = mx - mn;
    *v = mx;
    *s = mx > 0 ? d / mx : 0;
    if (d <= 0) { *h = 0; return; }
    float hh;
    if (mx == r) hh = fmodf((g - b) / d, 6.0f);
    else if (mx == g) hh = (b - r) / d + 2;
    else hh = (r - g) / d + 4;
    hh *= 60;
    if (hh < 0) hh += 360;
    *h = hh;
}

static cui_color cui__hsv(float h, float s, float v) {
    float c = v * s, x = c * (1 - fabsf(fmodf(h / 60.0f, 2) - 1)), m = v - c;
    float r, g, b;
    if (h < 60) { r = c; g = x; b = 0; } else if (h < 120) { r = x; g = c; b = 0; }
    else if (h < 180) { r = 0; g = c; b = x; } else if (h < 240) { r = 0; g = x; b = c; }
    else if (h < 300) { r = x; g = 0; b = c; } else { r = c; g = 0; b = x; }
    return cui__rgba((int)((r + m) * 255 + 0.5f), (int)((g + m) * 255 + 0.5f), (int)((b + m) * 255 + 0.5f), 255);
}

typedef struct { float h, s, v; } cui__sv_paint;

static void cui__paint_sv(cui_ctx *ui, cui_node *n, void *data) {
    cui__sv_paint *p = data;
    cui_rect r = n->rect;
    cui_color hue = cui__hsv(p->h, 1, 1), white = cui__rgba(255, 255, 255, 255);
    cui_cvert v[4] = { { r.x, r.y, white }, { r.x + r.w, r.y, hue }, { r.x + r.w, r.y + r.h, hue }, { r.x, r.y + r.h, white } };
    uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    cui__draw_triangles(ui, v, 4, idx, 6);
    cui_color clear = cui__rgba(0, 0, 0, 0), black = cui__rgba(0, 0, 0, 255);
    cui_cvert v2[4] = { { r.x, r.y, clear }, { r.x + r.w, r.y, clear }, { r.x + r.w, r.y + r.h, black }, { r.x, r.y + r.h, black } };
    cui__draw_triangles(ui, v2, 4, idx, 6);
    cui_draw_rect_border(ui, r, CUI_CORNERS(0), cui__rgba(0, 0, 0, 0), cui__rgba(0, 0, 0, 30), 1);
    cui_vec2 c = { r.x + p->s * r.w, r.y + (1 - p->v) * r.h };
    cui_draw_circle(ui, c, 7, cui__rgba(255, 255, 255, 255));
    cui_draw_circle(ui, c, 5, cui__hsv(p->h, p->s, p->v));
}

static void cui__paint_hue(cui_ctx *ui, cui_node *n, void *data) {
    float h = *(float *)data;
    cui_rect r = n->rect;
    cui_cvert v[14];
    uint32_t idx[36];
    for (int k = 0; k <= 6; k++) {
        cui_color c = cui__hsv(fminf(k * 60.0f, 359.9f), 1, 1);
        v[k * 2].x = r.x + r.w * k / 6.0f; v[k * 2].y = r.y + 2; v[k * 2].c = c;
        v[k * 2 + 1].x = r.x + r.w * k / 6.0f; v[k * 2 + 1].y = r.y + r.h - 2; v[k * 2 + 1].c = c;
    }
    for (int k = 0; k < 6; k++) {
        uint32_t a = (uint32_t)k * 2;
        uint32_t q[6] = { a, a + 2, a + 3, a, a + 3, a + 1 };
        memcpy(idx + k * 6, q, sizeof q);
    }
    cui_push_clip(ui, r);
    cui__draw_triangles(ui, v, 14, idx, 36);
    cui_pop_clip(ui);
    cui_rect th = { r.x + r.w * h / 360.0f - 4, r.y, 8, r.h };
    cui_draw_rect_border(ui, th, CUI_CORNERS(4), cui__hsv(h, 1, 1), cui__rgba(255, 255, 255, 255), 2);
}

/* 从代码中以该 id 打开颜色选择器的气泡浮层（例如双击渐变色标），并与将要编辑的
 * 颜色保持同步。 */
void cui__color_picker_open(cui_ctx *ui, cui_id id, cui_color value) {
    cui__color_state *st = cui_state(ui, id, sizeof *st);
    cui__rgb_to_hsv(value, &st->h, &st->s, &st->v);
    st->init = true;
    st->last = value;
    cui__popup_set(ui, id ^ 0xC010Eu, true);
    cui_popup *p = cui__popup_get(ui, id ^ 0xC010Eu, false);
    if (p) p->at_mouse = false;
}

/* ---------------------------------------------------------------- 透明网格
 * 取色器里"纯透明"不是一个颜色，画成任何纯色都会被当成某种色号，所以用棋盘格
 * 表达"这里什么都没有"——触发器和预设项都用它。
 *
 * 组件没有圆角裁剪（只有矩形 cui_push_clip），所以圆形的棋盘格靠"整格都在圆内
 * 才画"来收边：底色铺满整圆，边缘缺掉的深色格由底色补上，看上去仍是圆的。 */
typedef struct { unsigned light, dark; } cui__checker;

static void cui__paint_checker(cui_ctx *ui, cui_node *n, void *data) {
    cui__checker *c = data;
    cui_rect r = n->rect;
    cui_draw_rect(ui, r, n->radius, CUI_RGB(c->light));
    float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
    float rad = CUI_MIN(r.w, r.h) * 0.5f;
    float cell = CUI_MAX(2.5f, r.h / 6.0f);      /* 6×6 格：小圆点上仍能看出棋盘 */
    float half = cell * 0.5f;
    float lim = rad - half * 1.05f;              /* 留一格半：格子角最多探出 0.7 点，被描边压掉 */
    if (lim <= 0) return;
    int rows = (int)ceilf(r.h / cell), cols = (int)ceilf(r.w / cell);
    cui_push_clip(ui, r);
    for (int gy = 0; gy < rows; gy++) {
        for (int gx = 0; gx < cols; gx++) {
            if (((gx + gy) & 1) == 0) continue;
            float x = r.x + (float)gx * cell, y = r.y + (float)gy * cell;
            float dx = x + half - cx, dy = y + half - cy;
            if (dx * dx + dy * dy > lim * lim) continue;
            cui_rect q = { x, y, cell, cell };
            cui_draw_rect(ui, q, CUI_CORNERS(0), CUI_RGB(c->dark));
        }
    }
    cui_pop_clip(ui);
    /* 边框要压在格子之上（组件的 border 在 paint 之前画，会被底色盖掉），
     * 顺便让"当前选中"的 2 点高亮环也能显示在棋盘格上。 */
    float bw = n->border > 0 ? (float)n->border : 1.0f;
    cui_color bc = n->border_color.a ? n->border_color : cui__rgba(0, 0, 0, 46);
    cui_draw_rect_border(ui, r, n->radius, cui__rgba(0, 0, 0, 0), bc, bw);
}

/* 棋盘两格的颜色：都从主题推导，深色主题下是两级灰，浅色主题下是两级浅灰，
 * 不会像纯白/纯黑那样在某一套主题里格格不入。 */
static void cui__checker_colors(cui_ctx *ui, cui__checker *c) {
    cui_color base = CUI_C(ui, SURFACE), ink = CUI_C(ui, FOREGROUND);
    cui_color a = cui_mix(base, ink, 0.20f);
    cui_color b = cui_mix(base, ink, 0.55f);
    c->light = ((unsigned)a.r << 16) | ((unsigned)a.g << 8) | (unsigned)a.b;
    c->dark = ((unsigned)b.r << 16) | ((unsigned)b.g << 8) | (unsigned)b.b;
}

/* 一个圆形透明色块节点（22 点或紧凑尺寸），返回节点下标。 */
static int cui__checker_node(cui_ctx *ui, cui_id id, float size) {
    int n = cui__leaf(ui, id, CUI_PX(size), CUI_PX(size));
    cui__checker *c = cui__frame_alloc(ui, sizeof *c);
    cui__checker_colors(ui, c);
    ui->nodes[n].radius = CUI_CORNERS(size * 0.5f);
    ui->nodes[n].paint = cui__paint_checker;
    ui->nodes[n].paint_data = c;
    ui->nodes[n].border = 1;
    ui->nodes[n].border_color = cui__rgba(0, 0, 0, 30);
    return n;
}

/** 绘制颜色触发器，并将其 HSV 控件与调用方提供的 RGB 对齐。
 *  size 决定高度（SM 用于紧凑的工具行）；compact 只画色块，hex 文本进提示气泡；
 *  allow_clear 在预设色板末尾多一个透明网格项，点它把 alpha 置 0（用于"无背景"）。
 *  值为纯透明时，触发器本身也画成透明网格，而不是"某种颜色"。
 *  在 cui_group 里时外壳交给组（底色、边框、内边距），触发器只留贴边的色块。 */
bool cui_color_picker_ex(cui_ctx *ui, const char *id_str, cui_color *value, const cui_color_picker_opts *o) {
    cui_color_picker_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_str);
    cui_id pid = id ^ 0xC010Eu;
    cui__color_state *st = cui_state(ui, id, sizeof *st);
    cui_color old = *value;
    if (!st->init || old.r != st->last.r || old.g != st->last.g || old.b != st->last.b) {
        cui__rgb_to_hsv(old, &st->h, &st->s, &st->v);
        st->init = true;
    }
    cui_popup *p = cui__popup_get(ui, pid, true);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    if (r.clicked && p) {
        cui__popup_set(ui, pid, !p->open);
        p->at_mouse = false;
        cui__rgb_to_hsv(*value, &st->h, &st->s, &st->v);
    }
    float *hv = cui_state(ui, id ^ 1u, sizeof(float));
    cui__tween(ui, hv, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    /* 在 cui_group 里：外壳由组画（SURFACE 底 + 边框 + 内边距），触发器只剩一枚
     * 贴边的色块，高度去掉组的上下内边距，悬停时按 HOVER 填底。和 button group
     * 里的按钮"组内自动换形态"是同一个约定。 */
    bool grouped = ui->group_depth > 0;
    float h = cui__control_height(ui, o->size);
    if (grouped) h -= 2 * CUI__GROUP_PAD;
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->justify = CUI_JUSTIFY_CENTER; n->gap = 8;
    n->h = CUI_PX(h);
    if (o->compact || grouped) { n->w = CUI_PX(h); n->pad[1] = n->pad[3] = 0; }
    else { n->pad[1] = CUI__FIELD_PAD; n->pad[3] = 6; }
    if (grouped) {
        n->radius = CUI_CORNERS(CUI_MIN(ui->theme.radius_control - 3, h * 0.5f));
        n->bg = cui_alpha(CUI_C(ui, HOVER), *hv);
    } else {
        n->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
        n->bg = CUI_C(ui, SURFACE);
        n->border = 1;
        n->border_color = cui__control_edge(ui, *hv);
    }
    n->self_align = CUI__ALIGN_NOSTRETCH;
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    float sw = grouped ? h - 4 : (o->compact ? h - 10 : h - 12);
    if (!value->a) {
        /* 纯透明：画透明网格。写"无"字在紧凑形态里挤不下，而网格本身就是通用
         * 语义（谁看到棋盘格都知道是"没有颜色"）。 */
        cui__checker_node(ui, 0, sw);
    } else {
        int swatch = cui__leaf(ui, 0, CUI_PX(sw), CUI_PX(sw));
        ui->nodes[swatch].bg = *value;
        ui->nodes[swatch].radius = CUI_CORNERS(sw * 0.5f);
        ui->nodes[swatch].border = 1;
        ui->nodes[swatch].border_color = cui__rgba(0, 0, 0, 30);
    }
    if (!o->compact) {
        int t = cui__text_node(ui, value->a ? cui__frame_printf(ui, "#%02X%02X%02X", value->r, value->g, value->b) : "透明",
                               -1, CUI_FONT_MONO, cui__fs(ui, ui->theme.text_body), CUI_C(ui, FOREGROUND), false);
        ui->nodes[t].line_height = 1.3f;
    }
    cui__close(ui);
    cui__focus_ring(ui, i, r.focus_visible ? 1.0f : 0.0f);
    ui->last_id = id;
    if (cui__popup_begin(ui, pid, id, CUI_PLACE_BOTTOM_START, 240, 12, 12, false)) {
        cui_id svid = cui_make_id(ui, "#sv"), hid = cui_make_id(ui, "#hue");
        cui_interact sr = cui__interact(ui, svid, CUI_IF_DRAG);
        cui_interact hr = cui__interact(ui, hid, CUI_IF_DRAG);
        cui_rect svr = cui__prev_rect(ui, svid), hrr = cui__prev_rect(ui, hid);
        if (sr.active && ui->mdown[0] && svr.w > 0) {
            st->s = cui__clampf((ui->mx - svr.x) / svr.w, 0, 1);
            st->v = 1 - cui__clampf((ui->my - svr.y) / svr.h, 0, 1);
        }
        if (hr.active && ui->mdown[0] && hrr.w > 0) st->h = cui__clampf((ui->mx - hrr.x) / hrr.w, 0, 0.9999f) * 360.0f;
        if ((sr.active || hr.active) && ui->mdown[0]) {
            *value = cui__hsv(st->h, st->s, st->v);
            /* 从"透明"里拖出一个颜色：alpha 必须同时变回不透明，
             * 否则改了 HSV 却依然看不见（"无背景"要按住色相环拖不动）。 */
            value->a = old.a ? old.a : 255;
        }
        int svn = cui__leaf(ui, svid, CUI_FILL, CUI_PX(150));
        cui__mark_interactive(ui, svn, 0);
        cui__sv_paint *sp = cui__frame_alloc(ui, sizeof *sp);
        sp->h = st->h; sp->s = st->s; sp->v = st->v;
        ui->nodes[svn].paint = cui__paint_sv;
        ui->nodes[svn].paint_data = sp;
        ui->nodes[svn].radius = CUI_CORNERS(10);
        int hn = cui__leaf(ui, hid, CUI_FILL, CUI_PX(14));
        cui__mark_interactive(ui, hn, 0);
        float *hp = cui__frame_alloc(ui, sizeof(float));
        *hp = st->h;
        ui->nodes[hn].paint = cui__paint_hue;
        ui->nodes[hn].paint_data = hp;
        static const uint32_t presets[8] = { 0x111111, 0x7747ff, 0x0562ef, 0x00864b, 0xf3ad20, 0xc25300, 0xd1403a, 0xd23286 };
        const int total = o->allow_clear ? 9 : 8;   /* 第 9 个是"纯透明"格 */
        int row = cui__node_new(ui, 0);
        ui->nodes[row].dir = CUI_ROW; ui->nodes[row].justify = CUI_JUSTIFY_BETWEEN;
        cui__open(ui, row);
        for (int k = 0; k < total; k++) {
            cui_id cid = cui__hash(&k, sizeof k, pid);
            cui_interact cr = cui__interact(ui, cid, 0);
            bool clear = (k == 8);
            int c;
            if (clear) {
                c = cui__checker_node(ui, cid, 22);
            } else {
                c = cui__leaf(ui, cid, CUI_PX(22), CUI_PX(22));
                ui->nodes[c].bg = CUI_RGB(presets[k]);
                ui->nodes[c].radius = CUI_CORNERS(11);
            }
            bool same = clear ? !value->a
                              : (value->a && presets[k] == (((unsigned)value->r << 16) |
                                                            ((unsigned)value->g << 8) | value->b));
            if (same) {
                ui->nodes[c].border = 2;
                ui->nodes[c].border_color = CUI_C(ui, SURFACE_RAISED);
                ui->nodes[c].elevation = CUI_ELEVATION_RESTING;
            }
            cui__mark_interactive(ui, c, 0);
            if (cr.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
            if (cr.clicked) {
                if (clear) {
                    /* 只清 alpha，保留 rgb：再点别的预设时回到它，比从白色重来顺手。 */
                    value->a = 0;
                } else {
                    cui_color pc = CUI_RGB(presets[k]);
                    pc.a = old.a ? old.a : 255;
                    *value = pc;
                    cui__rgb_to_hsv(pc, &st->h, &st->s, &st->v);
                }
            }
            if (clear) {
                ui->last_id = cid;                 /* tooltip 认 last_id，见 toggle_group */
                cui_tooltip(ui, "透明（无颜色）");
            }
        }
        cui__close(ui);
        cui__popup_end(ui);
        /* 弹层里给透明格挂过提示，last_id 被改成格子 id 了；恢复成触发器，
         * 否则调用方紧接着的 cui_tooltip 会认错锚点（气泡跑到格子上）。 */
        ui->last_id = id;
    }
    st->last = *value;
    return memcmp(&old, value, sizeof old) != 0;
}

/* 旧签名：中等尺寸、显示 hex、不提供"透明"。 */
bool cui_color_picker(cui_ctx *ui, const char *id_str, cui_color *value) {
    return cui_color_picker_ex(ui, id_str, value, NULL);
}

/* ------------------------------------------------------------------------ */
/* 命令面板 */
/* ------------------------------------------------------------------------ */

typedef struct { char query[128]; int highlight; bool was_open; cui_spring t; } cui__palette_state;

static int cui__fuzzy(const char *text, const char *q) {
    /* 子序列匹配；数值越高越好，-1 表示不匹配 */
    if (!q || !*q) return 1;
    int score = 0, run = 0;
    const char *t = text;
    for (const char *c = q; *c; c++) {
        char qc = (*c >= 'A' && *c <= 'Z') ? *c + 32 : *c;
        if (qc == ' ') continue;
        bool found = false;
        while (*t) {
            char tc = (*t >= 'A' && *t <= 'Z') ? *t + 32 : *t;
            bool word_start = t == text || t[-1] == ' ';
            t++;
            if (tc == qc) { found = true; run++; score += 1 + run + (word_start ? 3 : 0); break; }
            run = 0;
        }
        if (!found) return -1;
    }
    return score;
}

/** 保持退出过渡可见，但不在此期间接受命令。 */
int cui_command_palette(cui_ctx *ui, bool *open, const cui_command *cmds, int count) {
    cui_id id = cui_make_id(ui, "#command-palette");
    cui__palette_state *st = cui_state(ui, id, sizeof *st);
    bool is_open = open && *open;
    if (is_open && !st->was_open) { st->query[0] = 0; st->highlight = 0; }
    st->was_open = is_open;
    if (is_open) cui__spring(ui, &st->t, 1.0f, CUI__SPRING_ENTER);
    else cui__spring(ui, &st->t, 0.0f, CUI__SPRING_EXIT);
    if (!is_open && st->t.x <= 0.01f) { st->t.x = 0; st->t.v = 0; return -1; }
    float t = cui__clampf(st->t.x, 0, 1);
    int chosen = -1;
    cui_id scrim_id = id ^ 0x5C819u;
    if (is_open) {
        if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) { *open = false; ui->kpressed[CUI_KEY_ESCAPE] = 0; }
        if (ui->mreleased[0] && ui->hot == scrim_id && ui->active == scrim_id) *open = false;
    }
    is_open = open && *open && !cui_is_disabled(ui);
    cui__interact(ui, scrim_id, 0);
    if (is_open) ui->modal = (cui_modal_layer){ id, 0x7FFF0000 };
    int root = cui__float_begin(ui, id, 0x7FFF0000, 0, CUI__PLACE_FULL, 0);
    cui_node *rn = &ui->nodes[root];
    rn->id = scrim_id;
    rn->bg = cui_alpha(CUI_C(ui, SCRIM), t * 0.7f);
    rn->flags |= CUI_NF_BLOCKER | CUI_NF_INTERACTIVE;
    rn->dir = CUI_STACK; rn->align = CUI_ALIGN_CENTER; rn->justify = CUI_JUSTIFY_START;
    rn->pad[0] = CUI_MAX(24.0f, ui->vh * 0.14f);
    if (!is_open) cui_push_disabled(ui, true);
    cui_push_id(ui, "#palette");
    int panel = cui__node_new(ui, id ^ 0x9A4Eu);
    cui_node *pn = &ui->nodes[panel];
    pn->w = CUI_PX(CUI_MIN(580.0f, ui->vw - 32));
    pn->bg = CUI_C(ui, SURFACE_RAISED);
    pn->border = 1;
    pn->border_color = ui->mode == CUI_THEME_DARK ? CUI_C(ui, BORDER) : cui_alpha(cui__rgba(0, 0, 0, 255), 0.07f);
    pn->radius = CUI_CORNERS(ui->theme.radius_panel);
    pn->elevation = CUI_ELEVATION_FLOATING;
    pn->flags |= CUI_NF_HIT_OPAQUE | CUI_NF_CLIP;
    pn->opacity = t;
    pn->scale = CUI__ENTER_SCALE + (1.0f - CUI__ENTER_SCALE) * t;
    pn->ty = (1 - t) * -8;
    cui__open(ui, panel);
    /* 搜索 */
    int sr = cui__node_new(ui, 0);
    ui->nodes[sr].pad[0] = ui->nodes[sr].pad[2] = 8; ui->nodes[sr].pad[1] = ui->nodes[sr].pad[3] = 10;
    cui__open(ui, sr);
    cui_input_opts io;
    memset(&io, 0, sizeof io);
    io.placeholder = "Type a command or search";
    io.size = CUI_SIZE_LG;
    cui_id qid = cui_make_id(ui, "#query");
    if (is_open) ui->focus = qid;
    int f = cui__text_field(ui, qid, st->query, sizeof st->query, &io, false, 1, CUI_ICON_SEARCH);
    if (f & CUI_CHANGED) st->highlight = 0;
    cui__close(ui);
    int sep = cui__leaf(ui, 0, CUI_FILL, CUI_PX(1));
    ui->nodes[sep].bg = CUI_C(ui, BORDER);
    /* 过滤后的列表 */
    int *order = cui__frame_alloc(ui, sizeof(int) * (size_t)(count > 0 ? count : 1));
    int *scores = cui__frame_alloc(ui, sizeof(int) * (size_t)(count > 0 ? count : 1));
    int n = 0;
    for (int k = 0; k < count; k++) {
        int s = cui__fuzzy(cmds[k].title, st->query);
        if (s < 0) continue;
        order[n] = k; scores[n] = s; n++;
    }
    if (st->query[0]) {
        for (int a = 1; a < n; a++) {
            int o2 = order[a], s2 = scores[a], b = a - 1;
            while (b >= 0 && scores[b] < s2) { order[b + 1] = order[b]; scores[b + 1] = scores[b]; b--; }
            order[b + 1] = o2; scores[b + 1] = s2;
        }
    }
    if (is_open && n > 0) {
        if (cui_key_pressed(ui, CUI_KEY_DOWN)) st->highlight = (st->highlight + 1) % n;
        if (cui_key_pressed(ui, CUI_KEY_UP)) st->highlight = (st->highlight + n - 1) % n;
        if (st->highlight >= n) st->highlight = n - 1;
    }
    cui_box sb;
    memset(&sb, 0, sizeof sb);
    sb.max_height = 340;
    sb.pad = 6;
    cui_id list_id = cui_make_id(ui, "#list");
    cui__scroll_begin_ex(ui, list_id, &sb, false);
    ui->nodes[cui__current(ui)].h = CUI_FIT;
    const char *last_group = NULL;
    for (int j = 0; j < n; j++) {
        const cui_command *c = &cmds[order[j]];
        if (!st->query[0] && c->group && (!last_group || strcmp(last_group, c->group) != 0)) {
            int gl = cui__node_new(ui, 0);
            ui->nodes[gl].pad[0] = j == 0 ? 4.f : 10.f; ui->nodes[gl].pad[2] = 4; ui->nodes[gl].pad[3] = 10;
            cui__open(ui, gl);
            int gt = cui__text_node(ui, c->group, -1, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_sm), CUI_C(ui, TEXT_MUTED), false);
            ui->nodes[gt].line_height = 1.3f;
            cui__close(ui);
            last_group = c->group;
        }
        cui_id cid = cui__hash(&order[j], sizeof(int), id);
        cui_interact r = cui__interact(ui, cid, 0);
        if (r.hovered && (ui->mx != ui->pmx || ui->my != ui->pmy)) st->highlight = j;
        bool hl = st->highlight == j;
        int it = cui__node_new(ui, cid);
        cui_node *in = &ui->nodes[it];
        in->dir = CUI_ROW; in->align = CUI_ALIGN_CENTER; in->gap = 12;
        in->h = CUI_PX(40); in->pad[1] = 12; in->pad[3] = 12;
        in->radius = CUI_CORNERS(ui->theme.radius_panel - 6);
        in->bg = hl ? CUI_C(ui, ACTIVE) : cui__rgba(0, 0, 0, 0);
        cui__mark_interactive(ui, it, 0);
        if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
        cui__open(ui, it);
        if (c->icon) cui__icon_node(ui, c->icon, 16, hl ? CUI_C(ui, FOREGROUND) : CUI_C(ui, TEXT_SECONDARY));
        int tt = cui__text_node(ui, c->title, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body + 0.5f), CUI_C(ui, FOREGROUND), false);
        ui->nodes[tt].line_height = 1.3f;
        ui->nodes[tt].w = CUI_FILL;
        if (c->shortcut) cui_kbd(ui, c->shortcut);
        cui__close(ui);
        if (is_open && hl && cui__has_prev_rect(ui, cid)) {
            /* 保持高亮行可见 */
            cui_scroll_state *ss = cui_state(ui, list_id, sizeof *ss);
            cui_rect rr = cui__prev_rect(ui, cid), lr = cui__prev_rect(ui, list_id);
            if (cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_UP)) {
                if (rr.y + rr.h > lr.y + lr.h) ss->ty += rr.y + rr.h - (lr.y + lr.h) + 6;
                if (rr.y < lr.y) ss->ty -= lr.y - rr.y + 6;
            }
        }
        if (is_open && (r.clicked || (hl && cui_key_pressed(ui, CUI_KEY_ENTER)))) chosen = order[j];
    }
    if (n == 0) {
        int e = cui__node_new(ui, 0);
        ui->nodes[e].pad[0] = ui->nodes[e].pad[2] = 28;
        ui->nodes[e].align = CUI_ALIGN_CENTER;
        cui__open(ui, e);
        cui__text_node(ui, "No results found", -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), CUI_C(ui, TEXT_MUTED), false);
        cui__close(ui);
    }
    cui__scroll_end_ex(ui);
    /* 页脚提示 */
    int sep2 = cui__leaf(ui, 0, CUI_FILL, CUI_PX(1));
    ui->nodes[sep2].bg = CUI_C(ui, BORDER);
    int foot = cui__node_new(ui, 0);
    ui->nodes[foot].dir = CUI_ROW; ui->nodes[foot].gap = 16;
    ui->nodes[foot].flags |= CUI_NF_ROW_WRAP;   /* 手机：提示占两行，而不是被截成 "Na..." */
    ui->nodes[foot].pad[0] = ui->nodes[foot].pad[2] = 10; ui->nodes[foot].pad[3] = ui->nodes[foot].pad[1] = 14;
    ui->nodes[foot].bg = CUI_C(ui, SURFACE_MUTED);
    ui->nodes[foot].radius.bl = ui->nodes[foot].radius.br = ui->theme.radius_panel - 1;
    cui__open(ui, foot);
    const char *hints[3][2] = { { "\xe2\x86\x91 \xe2\x86\x93", "Navigate" }, { "\xe2\x86\xb5", "Select" }, { "Esc", "Close" } };
    for (int k = 0; k < 3; k++) {
        int hrow = cui__node_new(ui, 0);
        ui->nodes[hrow].dir = CUI_ROW; ui->nodes[hrow].gap = 6;
        cui__open(ui, hrow);
        cui_kbd(ui, hints[k][0]);
        int ht = cui__text_node(ui, hints[k][1], -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), CUI_C(ui, TEXT_SECONDARY), false);
        ui->nodes[ht].line_height = 1.3f;
        cui__close(ui);
    }
    cui__close(ui);
    cui__close(ui);  /* 面板 */
    cui_pop_id(ui);
    if (!is_open) cui_pop_disabled(ui);
    cui__float_end(ui);
    if (chosen >= 0 && open) { *open = false; ui->kpressed[CUI_KEY_ENTER] = 0; }
    return chosen;
}

/* ------------------------------------------------------------------------ */
/* 帧钩子 */
/* ------------------------------------------------------------------------ */

void cui__widgets_begin_frame(cui_ctx *ui) {
    ui->pb_depth = 0;
    ui->mb_depth = 0;
    ui->vl_depth = 0;
    ui->acc_depth = 0;
    ui->tree_depth = 0;
    ui->button_group_depth = 0;
    ui->group_depth = 0;
    ui->building.reorder = NULL;
    ui->dialog_depth = 0;
    ui->building.split = NULL;
    ui->building.table = NULL;
}

void cui__widgets_end_frame(cui_ctx *ui) {
    /* 关闭因提前返回而遗留的作用域 */
    while (ui->pb_depth > 0) cui__popup_end(ui);
    cui__toasts_render(ui);
    cui__tooltip_render(ui);
    ui->pmx = ui->mx;
    ui->pmy = ui->my;
}
