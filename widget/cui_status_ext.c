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
 * 记账一律走 cui__status_fits_node：这里算得出节点的最终宽度，不能交给
 * cui__status_fits——那条路会把宽度当成"文字宽"，再补一遍条目内边距（12 点），
 * 于是一个控件白占 12 点的空账，几个控件下来栏就提前开始省条目了。
 *
 * 与 CUI 原组件一致的细节
 * -----------------------
 *   · 悬停底用 HOVER、按下用 ACTIVE，与 cui_status_bar_item 完全同色；
 *   · 勾选/开启用与 cui_controls 相同的弹簧参数（0.26 s，选中略带回弹、取消不回弹）；
 *   · 键盘焦点环画在整行上（18 点高的圆角），而不是 12 点的控件上——小控件上套环会
 *     显得比控件本身还重；
 *   · 禁用统一 CUI__DISABLED，并吞掉点击。
 *
 * 面板里的那个紧凑下拉（cui_compact_select）
 * ------------------------------------------
 * 它不服务状态栏，而是给"一排小控件"这种行用的：底色 SURFACE、1 点边框、5 点
 * 圆角、text_sm 的字，只是高度压到 26。触发器是另画的（栏里那格是内联文字 +
 * 悬停底，这里是一个独立的框），但**弹出列表**与状态栏那份是同一个实现
 * （cui__select_menu）：定宽、24 点行高、对勾、键盘上下 + 回车，一处改两边都改。
 */
#include "cui_status_ext.h"
#include "cui_internal.h"

/* 一行的高度：状态栏条目 22，上下各留 2 点。 */
#define CUI__SBC_ROW_H 18.0f
/* 复选框与单选按钮的方框边长。 */
#define CUI__SBC_BOX 14.0f
/* 开关轨道。 */
#define CUI__SBC_SWITCH_W 22.0f
#define CUI__SBC_SWITCH_H 14.0f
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
/* 行距（浮层给列表的 gap，滚动框里沿用同一个值）。 */
#define CUI__SBC_MENU_GAP 2.0f
/* 列表最多露多高：超出的部分进滚动框。浮层只把面板夹到 420 点、不裁剪子节点，
 * 项数一多（波特率 21 档 + 自定义…）多出来的行就直接画到状态栏上，所以这里
 * 必须自己截一刀——顺便也就有滚动条了。取整行数（12 行 = 12×24 + 11×2 = 310），
 * 免得底边挂半行。 */
#define CUI__SBC_MENU_MAX_H (CUI__SBC_MENU_H * 12.0f + CUI__SBC_MENU_GAP * 11.0f)
#define CUI__SBC_R 4.0f
/* 分段开关组：整组一个底框，里面每段 14 点高。 */
#define CUI__SBC_SEG_H 14.0f
#define CUI__SBC_SEG_PAD 7.0f
#define CUI__SBC_SEG_INSET 2.0f
#define CUI__SBC_SEG_R 4.0f
#define CUI__SBC_GROUP_R 5.0f

/* ------------------------------------------------------------------------ */
/* 复选框 / 开关 / 单选按钮                                                  */
/* ------------------------------------------------------------------------ */

typedef struct {
    float hover, focus;
    cui_spring on;      /* 0..1 选中程度 */
    cui_spring press;   /* 0..1 按下程度，只有开关用得到 */
    cui_spring pend;    /* 0..1 等待态程度，只有三态电源开关用得到 */
    bool init;
} cui__sbc_toggle_state;

typedef struct {
    float t, v, hover, press;
    float pend, pend_v;  /* 0..1 等待态程度及其速度 */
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
        /* 轨道与滑块：滑块按下时向行进方向伸长、变细，松手回圆。
         * 等待态（pend）不换一套画法，而是同一条路走到一半：轨道按"开"上色，滑块
         * 从端点滑到轨道正中，同时圆点淡出、换成三个小点——三态之间的过渡因此是
         * 连续的，拔掉设备那一瞬间看到的是"滑到中间停住"，而不是换了个控件。 */
        float h = r.h;
        float pend = cui__clampf(p->pend, 0, 1);
        float fill = CUI_MAX(t, pend);       /* 等待态的轨道就是"开"的颜色 */
        cui_color track = cui_mix(CUI_C(ui, CONTROL_TRACK), CUI_C(ui, CONTROL_TRACK_HOVER), p->hover);
        cui_draw_rect(ui, r, CUI_CORNERS(h * 0.5f), cui_mix(track, on, fill));
        float pad = 2.0f, d = CUI_MAX(4.0f, h - pad * 2.0f);
        float stretch = p->press * 2.0f * (1.0f - pend);   /* 小点不该被拉长 */
        float tw = d + stretch;
        float travel = CUI_MAX(0.0f, r.w - pad * 2.0f - tw);
        float pos = cui__lerp(t, 0.5f, pend);
        float x = r.x + pad + travel * pos;
        /* 移动中按速度轻微拉伸，落定时恢复圆润；锚在出发端，绝不探出轨道 */
        float speed = (fabsf(p->v) + fabsf(p->pend_v) * 0.6f) * CUI_MAX(travel, 1.0f);
        float sx = 1.0f + CUI_MIN(0.22f, speed / 1200.0f), sy = 1.0f / sx;
        float thw = tw * sx, thh = d * sy;
        x = cui__clampf(x - (thw - tw) * pos, r.x + pad, r.x + r.w - pad - thw);
        if (n->rtl) x = r.x + r.w - (x - r.x) - thw;
        cui_rect th = { x, r.y + (r.h - thh) * 0.5f, thw, thh };
        float fa = 1.0f - pend;              /* 滑块的剩余量 */
        if (fa > 0.01f) {
            /* 收缩着淡出，而不是原地淡出：等待态只剩中间三个点，背后不能留一个大圈
             * 的影子。收缩锚在滑块中心，所以拔掉设备时看到的是"圆点缩成一个小点、
             * 随后裂成三个点"，插回来时反过来长回去，两个方向都连续。 */
            float kw = thw * fa, kh = thh * fa;
            cui_rect sq = { th.x + (thw - kw) * 0.5f, th.y + (thh - kh) * 0.5f, kw, kh };
            /* 8 点的滑块上只留一圈贴着边缘的影：原来给 20 点滑块的两层柔和阴影在这个
             * 尺寸会糊成一团灰晕，把滑块本身吃掉 */
            cui_vec2 o1 = { 0, 1 };
            cui_draw_shadow(ui, sq, CUI_CORNERS(kh * 0.5f), 1.0f, 0, o1,
                            cui_alpha(cui__rgba(0, 0, 0, ui->mode == CUI_THEME_DARK ? 70 : 28), fa));
            cui_color thumb = cui_mix(CUI_C(ui, CONTROL_THUMB), CUI_C(ui, CONTROL_THUMB_ON), t);
            cui_draw_rect_border(ui, sq, CUI_CORNERS(kh * 0.5f), cui_alpha(thumb, fa),
                                 cui_alpha(cui__rgba(0, 0, 0, 18), fa), 0.5f);
        }
        if (pend > 0.01f) {
            /* 三个小点：静止的"…"。不跑循环动画——状态栏一秒钟重画几十次只为让点
             * 眨一下不值得；靠三点的透明度递减（实 / 半 / 淡）已经足够读成"还在等"。
             * 点跟着滑块中心走，滑块停到正中时它们正好落在轨道中央。 */
            float rr = CUI_MAX(1.0f, d * 0.13f);
            /* 点与点之间留出比点本身更宽的缝：12 点高的轨道上，挨得太近的三个圆
             * 会糊成一条胶囊，看上去只是"滑块变宽了"，读不出三个点。 */
            float step = rr * 2.0f + d * 0.26f;
            float cx = x + thw * 0.5f, cy = r.y + r.h * 0.5f;
            cui_color dot = cui_mix(CUI_C(ui, CONTROL_THUMB), CUI_C(ui, CONTROL_THUMB_ON), t);
            static const float k[3] = { 1.0f, 0.66f, 0.40f };
            for (int i = 0; i < 3; i++) {
                cui_vec2 c = { cx + ((float)i - 1.0f) * step, cy };
                cui_draw_circle(ui, c, rr, cui_alpha(dot, pend * k[i]));
            }
        }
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

/* 建一行 [控件][标签]。reserve 为 false 时不动状态栏的预算（单选组已经整组预留过）。
 * pending 只对开关有意义：三态电源开关的"等待"态。 */
static bool cui__sbc_toggle_row(cui_ctx *ui, cui_id id, int kind, const char *label, bool checked,
                                bool pending, const cui_status_check_opts *o, bool reserve) {
    bool disabled = o->disabled || cui_is_disabled(ui);
    float lw = cui__sbc_text_w(ui, label);
    if (reserve) {
        /* cui__sbc_toggle_w 算出来的就是这一行的最终宽度（含它自己的 3 点内边距），
         * 交给 cui__status_fits_node 直接记账——不能再走 cui__status_fits，那条路
         * 会把这个宽度当"文字宽"、再加一遍条目内边距，每个控件白算 12 点。 */
        if (!cui__status_fits_node(ui, cui__sbc_toggle_w(ui, kind, label))) return false;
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
    /* 等待态用和开关本身一样的 0.26 s：0.40 s 的慢弹簧会让"缩成点"拖得像卡住 */
    cui__spring(ui, &st->pend, pending ? 1.0f : 0.0f, CUI_SPRING_SNAPPY);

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
    p->pend = st->pend.x; p->pend_v = st->pend.v;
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
    if (cui__sbc_toggle_row(ui, id, 0, label, *value, false, o, true)) { *value = !*value; return true; }
    return false;
}

bool cui_status_bar_switch_ex(cui_ctx *ui, const char *id_str, const char *label, bool *value, const cui_status_check_opts *o) {
    cui_status_check_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!label) label = "";
    cui_id id = cui_make_id(ui, id_str) ^ 0x5CB00002u;
    if (cui__sbc_toggle_row(ui, id, 1, label, *value, false, o, true)) { *value = !*value; return true; }
    return false;
}

/* 三态电源开关：关 / 开 / 等设备回来。等待态的画法见 cui__sbc_paint_toggle。 */
bool cui_status_bar_power_ex(cui_ctx *ui, const char *id_str, const char *label,
                             cui_status_power_state *state, const cui_status_check_opts *o) {
    cui_status_check_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!label) label = "";
    if (!state) return false;
    /* 等待态在语义上是"开着，但设备不在了"：轨道、文字都按开处理，只有滑块居中
     * 并变成三个点。所以点击它落到关闭，而不是"再打开一次"。 */
    bool on = *state != CUI_STATUS_POWER_OFF;
    bool pend = *state == CUI_STATUS_POWER_WAIT;
    cui_id id = cui_make_id(ui, id_str) ^ 0x5CB00005u;
    if (!cui__sbc_toggle_row(ui, id, 1, label, on, pend, o, true)) return false;
    *state = on ? CUI_STATUS_POWER_OFF : CUI_STATUS_POWER_ON;
    return true;
}

bool cui_status_bar_radio_ex(cui_ctx *ui, const char *id_str, const char *label, int *value, int option, const cui_status_check_opts *o) {
    cui_status_check_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!label) label = "";
    cui_id id = cui__hash(&option, sizeof option, cui_make_id(ui, id_str) ^ 0x5CB00003u);
    if (cui__sbc_toggle_row(ui, id, 2, label, *value == option, false, o, true)) {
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
    /* 组本身没有内边距，total 就是它的最终宽度 */
    if (!cui__status_fits_node(ui, total)) return false;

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
        if (cui__sbc_toggle_row(ui, id, 2, items[k], *index == k, false, &gi, false)) changed = k + 1;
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
/* 分段开关组                                                               */
/* ------------------------------------------------------------------------ */

/* 与单选组同一件事（一组里只有一个值），但表现成「一体式分段控件」：整组一个
 * 灰底，选中段是一块浮起来的白色小胶囊，切换时胶囊从旧位置滑过去。状态栏里
 * 两三个短选项用它比一排圆点更省地方，也更好扫。 */
typedef struct {
    cui_spring l, r;      /* 选中胶囊的左右边，各自一条弹簧：前进的一边先走，后退的稍慢 */
    float hover[16];
    float focus;
    bool init;
} cui__sbc_seg_state;

typedef struct { cui_color bg, ring; float radius; } cui__sbc_seg_paint;

static void cui__sbc_paint_seg(cui_ctx *ui, cui_node *n, void *data) {
    cui__sbc_seg_paint *p = data;
    cui_corners rad = CUI_CORNERS(p->radius);
    cui_vec2 o = { 0, 1 };
    /* 一像素的下投影：胶囊要看起来浮在轨道的灰底上，而不是贴在它里面 */
    cui_draw_shadow(ui, n->rect, rad, 2, 0, o, cui__rgba(0, 0, 0, ui->mode == CUI_THEME_DARK ? 90 : 24));
    cui_draw_rect_border(ui, n->rect, rad, p->bg, p->ring, 0.5f);
}

bool cui_status_bar_toggle_group_ex(cui_ctx *ui, const char *id_str, const char *const *items, int count,
                                    int *index, const cui_status_check_opts *o) {
    cui_status_check_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!items || count <= 0 || !index) return false;
    if (count > 16) count = 16;
    if (*index < 0) *index = 0;
    if (*index >= count) *index = count - 1;

    /* 整组一笔账：分段控件的一半在小屏上比不上一整个选项有意义 */
    float total = CUI__SBC_SEG_INSET * 2;
    for (int k = 0; k < count; k++)
        total += CUI__SBC_SEG_PAD * 2 + cui__sbc_text_w(ui, items[k]);
    if (!cui__status_fits_node(ui, total)) return false;

    cui_id gid = cui_make_id(ui, id_str) ^ 0x5CB00005u;
    cui__sbc_seg_state *st = cui_state(ui, gid, sizeof *st);
    bool disabled = o->disabled || cui_is_disabled(ui);
    int old = *index;
    cui_id item_id[16];
    cui_interact ir[16];
    bool any_focus = false;
    cui_push_disabled(ui, disabled);
    for (int k = 0; k < count; k++) {
        item_id[k] = cui__hash(&k, sizeof k, gid);
        ir[k] = cui__interact(ui, item_id[k], CUI_IF_FOCUSABLE);
        any_focus |= ir[k].focus_visible;
        cui__tween(ui, &st->hover[k], ir[k].hovered ? 1.0f : 0.0f, CUI__T_HOVER);
        if (ir[k].clicked && !disabled) *index = k;
    }
    /* 键盘：左右键在段之间移动，焦点跟着走（与 cui_segmented 一致） */
    if (!disabled) {
        int focused = -1;
        for (int k = 0; k < count; k++) if (ui->focus == item_id[k]) focused = k;
        if (focused >= 0 && ui->focus_visible) {
            if (cui_key_pressed(ui, CUI_KEY_RIGHT) && focused < count - 1) {
                ui->focus = item_id[focused + 1];
                *index = focused + 1;
            }
            if (cui_key_pressed(ui, CUI_KEY_LEFT) && focused > 0) {
                ui->focus = item_id[focused - 1];
                *index = focused - 1;
            }
        }
    }
    cui_pop_disabled(ui);

    /* 胶囊的位置取上一帧的几何：先让每段按自然宽度排好，下一帧就知道该滑到哪里 */
    cui_rect cr = cui__prev_rect(ui, gid);
    cui_rect sr = cui__prev_rect(ui, item_id[*index]);
    bool have = cr.w > 0 && sr.w > 0;
    if (have) {
        float tx = sr.x - cr.x, tw = sr.w;
        if (!st->init) { st->l.x = tx; st->r.x = tx + tw; st->init = true; }
        bool right = tx + tw > st->r.x + 0.5f, left = tx < st->l.x - 0.5f;
        cui__spring(ui, &st->l, tx, left ? 0.26f : 0.42f, left ? 0.0f : 0.14f);
        cui__spring(ui, &st->r, tx + tw, right ? 0.26f : 0.42f, right ? 0.0f : 0.14f);
        if (st->r.x - st->l.x < 4) st->r.x = st->l.x + 4;
    }
    cui__tween(ui, &st->focus, any_focus ? 1.0f : 0.0f, CUI__T_FOCUS);

    int row = cui__node_new(ui, gid);
    cui_node *rn = &ui->nodes[row];
    rn->dir = CUI_ROW;
    rn->align = CUI_ALIGN_CENTER;
    rn->gap = 0;
    rn->h = CUI_PX(CUI__SBC_ROW_H);
    rn->pad[0] = rn->pad[1] = rn->pad[2] = rn->pad[3] = CUI__SBC_SEG_INSET;
    rn->radius = CUI_CORNERS(CUI__SBC_GROUP_R);
    rn->self_align = CUI__ALIGN_NOSTRETCH;
    /* 与 cui_segmented 的轨道同色：前景色 6% 的灰度，深浅主题各自动算 */
    rn->bg = cui_alpha(CUI_C(ui, FOREGROUND), 0.06f);
    rn->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, row, CUI_IF_FOCUSABLE);
    if (!disabled)
        for (int k = 0; k < count; k++) if (ir[k].hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, row);
    if (have) {
        int hl = cui__absolute(ui, 0, st->l.x, CUI__SBC_SEG_INSET,
                               CUI_MAX(4.0f, st->r.x - st->l.x), CUI__SBC_SEG_H);
        cui__sbc_seg_paint *pp = CUI_PAINT_DATA(ui, cui__sbc_seg_paint);
        pp->bg = ui->mode == CUI_THEME_DARK ? cui_mix(CUI_C(ui, SURFACE_RAISED), CUI_C(ui, FOREGROUND), 0.17f)
                                            : CUI_C(ui, SURFACE_RAISED);
        pp->ring = ui->mode == CUI_THEME_DARK ? cui__rgba(255, 255, 255, 22) : cui__rgba(0, 0, 0, 16);
        pp->radius = CUI__SBC_SEG_R;
        ui->nodes[hl].paint = cui__sbc_paint_seg;
        ui->nodes[hl].paint_data = pp;
    }
    for (int k = 0; k < count; k++) {
        bool sel = k == *index;
        int i = cui__node_new(ui, item_id[k]);
        cui_node *n = &ui->nodes[i];
        n->dir = CUI_ROW;
        n->align = CUI_ALIGN_CENTER;
        n->justify = CUI_JUSTIFY_CENTER;
        n->h = CUI_PX(CUI__SBC_SEG_H);
        n->pad[1] = n->pad[3] = CUI__SBC_SEG_PAD;
        n->radius = CUI_CORNERS(CUI__SBC_SEG_R);
        n->self_align = CUI__ALIGN_NOSTRETCH;
        /* 选中段自己不画底：胶囊在它下面，跟着它一起动 */
        if (!sel) n->bg = cui_alpha(CUI_C(ui, HOVER), st->hover[k]);
        cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
        cui__open(ui, i);
        /* 选中段直接站到前景色；未选中的段在悬停时由二级色向中间靠一点 */
        float kk = sel ? 1.0f : cui__clampf(st->hover[k], 0, 1) * 0.45f;
        int t = cui__text_node(ui, items[k], cui__display_len(items[k]), CUI_FONT_BODY,
                               cui__fs(ui, ui->theme.text_sm),
                               cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), kk), false);
        ui->nodes[t].line_height = 1.25f;
        cui__close(ui);
    }
    cui__close(ui);
    cui__focus_ring(ui, row, st->focus);
    ui->last_id = gid;
    if (o->tooltip) cui_tooltip(ui, o->tooltip);
    return *index != old;
}

/* ------------------------------------------------------------------------ */
/* 下拉选择                                                                 */
/* ------------------------------------------------------------------------ */

typedef struct {
    float hover, focus;
    float open;
    /* 自定义输入的编辑态：draft 是草稿，backup / backup_index 是进入编辑前的
     * 值，校验失败或取消时原样还回去。 */
    char draft[64];
    char backup[64];
    int backup_index;
    bool editing;
    bool want_edit;   /* 下一帧再进编辑：避开"关列表"同帧清焦点 */
} cui__sbc_select_state;

/* 去掉首尾空白，返回缓冲内部的起点。 */
static char *cui__sbc_trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
    return s;
}

/* 列表里的一项：24 点高、text_sm、右缘一个对勾。走与 cui_menu_item 相同的键盘高亮
 * 机制（nav->highlight / Enter），只是尺寸更紧。
 *
 * list_id 是外层滚动框：列表被裁剪后，键盘选到框外那一行等于"看不见的选中"，
 * 所以按键那几帧要把它带进视野。 */
static bool cui__sbc_menu_item(cui_ctx *ui, const char *label, const char *icon, bool checked, int index,
                               cui__menu_nav *nav, cui_id list_id) {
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

    /* 键盘上下移动时把高亮行带进视野。只在按键的那一帧调整：鼠标滚轮引起的高亮
     * 跟随（指针没动、条目从底下滚过去）不该把列表又拽回来。 */
    if (hl && list_id && (cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_UP)) &&
        cui__has_prev_rect(ui, id)) {
        cui_scroll_state *ss = cui_state(ui, list_id, sizeof *ss);
        cui_rect rr = cui__prev_rect(ui, id), vr = cui__prev_rect(ui, list_id);
        if (rr.h > 0 && vr.h > 0) {
            if (rr.y + rr.h > vr.y + vr.h) ss->ty += rr.y + rr.h - (vr.y + vr.h) + 2;
            else if (rr.y < vr.y) ss->ty -= vr.y - rr.y + 2;
        }
    }

    bool chosen = !disabled && (r.clicked || (hl && cui_key_pressed(ui, CUI_KEY_ENTER)));
    if (chosen) {
        cui__close_all_popups(ui);
        ui->kpressed[CUI_KEY_ENTER] = 0;
    }
    return chosen;
}

/* 两套下拉共用的弹出列表：按最长项定宽、24 点一行、右缘一个对勾，键盘上下 +
 * 回车。触发器长什么样由调用方自己画，这里只管列表。
 *
 * 末尾那项「自定义…」（editable 时）不直接改下标：它只是把调用方推进编辑态，
 * 值要等回车校验通过才落下来，所以用 *custom 单独回一声。 */
static bool cui__select_menu(cui_ctx *ui, cui_id pid, cui_id trigger_id,
                             const char *const *items, const char *const *icons, int count,
                             int *index, bool editable, const char *custom_label,
                             float min_w, float max_w, bool *custom) {
    if (custom) *custom = false;
    if (count <= 0 && !editable) return false;
    /* 按最长的一项定宽：比菜单默认的 180 点窄，但仍以触发器的内容为下限 */
    float w = 0;
    for (int j = 0; j < count; j++) {
        float lw = cui__sbc_text_w(ui, items[j]);
        if (icons && icons[j]) lw += 16;
        w = CUI_MAX(w, lw + CUI__SBC_MENU_PAD * 2 + 6 + 12);
    }
    const char *clabel = custom_label && *custom_label ? custom_label : "自定义…";
    int list_count = count + (editable ? 1 : 0);
    if (editable) w = CUI_MAX(w, cui__sbc_text_w(ui, clabel) + CUI__SBC_MENU_PAD * 2 + 6 + 12);
    w = cui__clampf(CUI_MAX(w, min_w), 120.0f, max_w);

    bool picked = false;
    bool building = cui__popup_begin(ui, pid, trigger_id, CUI_PLACE_TOP_START, w, 4, CUI__SBC_MENU_GAP, true);
    if (building) {
        cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
        /* 列表套一层滚动框：浮层只把面板夹到 420 点，子节点不裁剪，项数一多就
         * 溢出到状态栏上。滚动框同时给出裁剪和右缘的滚动条。 */
        cui_box sb;
        memset(&sb, 0, sizeof sb);
        sb.height = CUI_FIT;
        sb.max_height = CUI__SBC_MENU_MAX_H;
        sb.gap = CUI__SBC_MENU_GAP;
        cui_id list_id = cui_make_id(ui, "#list");
        cui_scroll_state *ss = cui_state(ui, list_id, sizeof *ss);
        /* 打开后的第二帧才量得到可视高度：第一帧 content_h 还是 0，滚动框会把
         * 偏移夹回顶部，所以选中项的位置要等这一帧才带得进去。 */
        cui_popup *p = cui__popup_get(ui, pid, false);
        if (p && p->opened_frame + 1 == ui->frame) {
            /* 打开时先让滚动条淡入一次：滚动条只在"最近有活动"时露面，列表一展开
             * 就悄悄藏着，等于没告诉用户这里还能滚。 */
            ss->last_activity = ui->time;
            if (*index > 0) {
                float view = ss->view_h > 0 ? ss->view_h : CUI__SBC_MENU_MAX_H;
                float need = (float)*index * (CUI__SBC_MENU_H + CUI__SBC_MENU_GAP) + CUI__SBC_MENU_H;
                if (need > view) ss->ty = ss->y = need - view + 4;
            }
        }
        cui__scroll_begin_ex(ui, list_id, &sb, false);
        ui->nodes[cui__current(ui)].h = CUI_FIT;
        ui->nodes[cui__current(ui)].min_h = 0;
        for (int j = 0; j < list_count; j++) {
            bool is_custom = j >= count;
            const char *text = is_custom ? clabel : items[j];
            cui_push_id_int(ui, j);
            /* 末尾那一项只负责把控件推进编辑态（见上） */
            if (cui__sbc_menu_item(ui, text, is_custom ? NULL : (icons ? icons[j] : NULL),
                                   j == *index, j, nav, list_id)) {
                if (is_custom) { if (custom) *custom = true; }
                else { *index = j; picked = true; }
            }
            cui_pop_id(ui);
        }
        cui__scroll_end_ex(ui);
        /* 指针停在列表里时把滚动条钉住：它按"最近有活动"淡出，光标明明在列表上
         * 却看不到条，人就得靠试才知道还能滚。 */
        cui_rect vr = cui__prev_rect(ui, list_id);
        if (vr.h > 0 && ui->mx >= vr.x && ui->mx <= vr.x + vr.w &&
            ui->my >= vr.y && ui->my <= vr.y + vr.h)
            ss->last_activity = ui->time;
        cui__popup_end(ui);
    }
    return picked;
}

bool cui_status_bar_select_ex(cui_ctx *ui, const char *id_str, const char *const *items, int count, int *index, const cui_status_select_opts *o) {
    cui_status_select_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!items) count = 0;
    cui_id id = cui_make_id(ui, id_str);
    cui_id pid = id ^ 0x5E1Bu;
    /* 内联编辑器的 id：与触发器同一个作用域，避免和外层同名的输入框共用状态 */
    cui_push_id_int(ui, (int)id);
    cui_id eid = cui_make_id(ui, "#custom");
    cui_pop_id(ui);
    cui__sbc_select_state *st = cui_state(ui, id, sizeof *st);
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

    bool has = count > 0 && *index >= 0 && *index < count;
    bool is_custom = editable && *index == count;
    const char *shown = has ? items[*index]
                            : (is_custom && o->custom_value[0]
                                   ? o->custom_value
                                   : (o->placeholder && o->placeholder[0] ? o->placeholder : "—"));
    const char *label = o->label ? o->label : "";
    float labw = cui__sbc_text_w(ui, label);
    /* 标签与触发器之间留 5 点：比控件内部间距略大，视觉上才是一句话 + 一个框 */
    float lead = labw > 0 ? labw + 5 : 0;
    float tw = cui__sbc_text_w(ui, shown);
    const char *icon = has && o->icons ? o->icons[*index] : NULL;

    /* 触发器宽度：内边距 6+5、图标、文字、间距 4、箭头 10；标签算在整格里面，
     * 这样悬停底把「串口:」和它的值圈成同一个控件，宽度预算也只记一笔。
     * 给了 .width 时节点宽度就是 lead + width（文字超出会被裁），预算按同一个数。 */
    float node_w = lead + 6 + 5 + (icon ? 12 + 4 : 0) + tw + 4 + 10;
    if (o->width > 0) node_w = lead + o->width;
    if (!cui__status_fits_node(ui, node_w)) {
        /* 栏太窄、该项被整条省掉时，顺手收起它的列表：否则窗口一缩，浮层还挂在
         * 一个已经不存在的位置上。编辑中被打断按取消处理，值回退。 */
        if (st->editing) {
            snprintf(o->custom_value, o->custom_value_cap, "%s", st->backup);
            *index = st->backup_index;
            st->editing = false;
            ui->edit = NULL;
        }
        cui_popup *pc = cui__popup_get(ui, pid, false);
        if (pc && pc->open) cui__popup_set(ui, pid, false);
        return false;
    }
    cui_popup *p = cui__popup_get(ui, pid, true);
    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    cui_pop_disabled(ui);

    int old = *index;
    bool changed = false;

    /* 双击触发器直接进入编辑：不必先点开列表、再移到末尾那一项 */
    if (editable && !disabled && r.double_clicked && !st->editing) {
        if (p && p->open) cui__popup_set(ui, pid, false);
        st->backup_index = *index;
        snprintf(st->backup, sizeof st->backup, "%s", o->custom_value);
        snprintf(st->draft, sizeof st->draft, "%s", has ? items[*index] : o->custom_value);
        st->want_edit = true;
    }

    bool open = p && p->open;
    /* 列表已打开且这次回车是给列表的（选中高亮项）：不在触发器上再收一次 */
    if (!st->editing && r.clicked && p && !(open && r.keyboard_activate)) {
        cui__popup_set(ui, pid, !open);
        p->at_mouse = false;
        if (!open) {
            cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
            nav->highlight = *index;
            nav->keyboard = false;
            if (r.keyboard_activate) ui->kpressed[CUI_KEY_ENTER] = 0;   /* 用于打开列表的 Enter 不会再同时选择 */
        }
    }
    if (!st->editing && p && !p->open && r.focus_visible && count > 0 && !disabled &&
        (cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_UP))) {
        cui__popup_set(ui, pid, true);
        cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
        nav->highlight = *index;
        ui->kpressed[CUI_KEY_DOWN] = ui->kpressed[CUI_KEY_UP] = 0;   /* 该按键用于打开列表，不再移动高亮 */
    }
    open = p && p->open;
    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    /* 焦点环只跟键盘走：列表打开时触发器已经有 ACTIVE 底 + 向上翻转的箭头，再套一圈
     * 强调色会让状态栏里多出一块比控件本身还重的蓝框 */
    cui__tween(ui, &st->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
    cui__tween(ui, &st->open, open ? 1.0f : 0.0f, CUI__T_HOVER);

    float k = cui__clampf(CUI_MAX(st->hover, st->open), 0, 1);
    /* 编辑态沿用上一帧的整格宽度：跟着草稿长度走会让状态栏每帧抖一下 */
    float prev_w = cui__prev_rect(ui, id).w;
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 4;
    n->h = CUI_PX(CUI__SBC_SELECT_H);
    n->pad[1] = 6; n->pad[3] = 5;
    n->radius = CUI_CORNERS(4.5f);
    n->self_align = CUI__ALIGN_NOSTRETCH;
    if (st->editing) {
        n->w = CUI_PX(prev_w > 0 ? prev_w : node_w);
        n->bg = CUI_C(ui, SURFACE);
        n->border = 1;
        n->border_color = cui__edge_on(ui);
    } else {
        if (o->width > 0) n->w = CUI_PX(o->width + lead); else n->w = CUI_FIT;
        n->bg = open ? cui_alpha(CUI_C(ui, ACTIVE), 0.85f) : cui_alpha(CUI_C(ui, HOVER), st->hover);
    }
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered && !disabled) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    if (labw > 0) {
        /* 标签比正文再淡一级：它是说明，值才是要读的东西 */
        int lt = cui__text_node(ui, label, cui__display_len(label), CUI_FONT_BODY,
                                cui__fs(ui, ui->theme.text_sm), CUI_C(ui, TEXT_MUTED), false);
        ui->nodes[lt].line_height = 1.25f;
    }
    if (st->editing) {
        /* 触发器原地变成输入框：高度按 18 点条目压住，不能按 control_sm 把栏撑高。
         * 触发器此刻有 1 点边框，内高是 18 - 2，多出来的那 2 点会让选区和光标顶
         * 到边框外面去。 */
        cui_input_opts io;
        memset(&io, 0, sizeof io);
        io.size = CUI_SIZE_SM;
        io.width = CUI_FILL;
        io.height = CUI_MAX(14.0f, CUI__SBC_SELECT_H - 2.0f);
        io.placeholder = o->placeholder ? o->placeholder : "";
        int ef = cui__text_field(ui, eid, st->draft, sizeof st->draft, &io, false, CUI__FIELD_BARE, NULL);
        if (ef & CUI_SUBMITTED) {
            char *text = cui__sbc_trim(st->draft);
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
            /* 失焦 = 提交，Esc = 取消（与 cui_select 的约定一致）。
             *
             * 串口页最常见的输入收尾就是"填完速率直接去点打开/别的控件"：按
             * 旧的"失焦即取消"处理，刚打的值会被悄悄还原，接着打开的是上一个
             * 速率，而且这一档永远不进候选表 —— 下拉里自然也没有它。 */
            char *text = cui__sbc_trim(st->draft);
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
        if (icon) cui__icon_node(ui, icon, 12, CUI_C(ui, TEXT_SECONDARY));
        int t = cui__text_node(ui, shown, cui__display_len(shown), CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm),
                               has || is_custom ? cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), k) : CUI_C(ui, TEXT_MUTED), false);
        ui->nodes[t].line_height = 1.25f;
        if (o->width > 0) ui->nodes[t].w = CUI_FILL;
        cui__chevron_node(ui, st->open * CUI_PI, 10, CUI_C(ui, TEXT_MUTED));
    }
    cui__close(ui);
    if (!st->editing) cui__focus_ring(ui, i, st->focus);
    ui->last_id = id;

    /* 列表展开时不再弹提示气泡：气泡从触发器下缘弹出，正好压在刚展开的列表上，
     * 把要选的那几项遮住。展开本身就是最清楚的提示。 */
    if (o->tooltip && !open && !st->editing) cui_tooltip(ui, o->tooltip);

    if (!st->editing && (count > 0 || editable)) {
        bool custom = false;
        cui__select_menu(ui, pid, id, items, o->icons, count, index, editable,
                         o->custom_label, node_w - 11, 320.0f, &custom);
        if (custom) {
            st->backup_index = *index;
            snprintf(st->backup, sizeof st->backup, "%s", o->custom_value);
            snprintf(st->draft, sizeof st->draft, "%s",
                     (*index >= 0 && *index < count) ? items[*index] : o->custom_value);
            st->want_edit = true;
        }
    }
    return changed || *index != old;
}

/* ------------------------------------------------------------------------ */
/* 紧凑下拉（普通控件风）                                                     */
/* ------------------------------------------------------------------------ */

/* 与状态栏那份的区别只在"皮"：这一格是面板里一排小控件中的一员，所以底色、
 * 边框、圆角、文字颜色都跟着普通控件走（SURFACE + 1 点边 + text_sm 的前景色），
 * 只是把高度压到 26、内边距压到 9/6。列表与状态栏共用 cui__select_menu。 */
typedef struct { float hover, focus, open; } cui__csel_state;

bool cui_compact_select_ex(cui_ctx *ui, const char *id_str, const char *const *items, int count,
                           int *index, const cui_compact_select_opts *o) {
    cui_compact_select_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!items) count = 0;
    cui_id id = cui_make_id(ui, id_str);
    cui_id pid = id ^ 0x5E1Fu;
    cui__csel_state *st = cui_state(ui, id, sizeof *st);
    bool disabled = o->disabled || cui_is_disabled(ui);
    bool has = count > 0 && *index >= 0 && *index < count;
    const char *shown = has ? items[*index]
                            : (o->placeholder && *o->placeholder ? o->placeholder : "—");
    int old = *index;

    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    cui_pop_disabled(ui);

    cui_popup *p = cui__popup_get(ui, pid, true);
    bool open = p && p->open;
    if (r.clicked && p && !(open && r.keyboard_activate)) {
        cui__popup_set(ui, pid, !open);
        p->at_mouse = false;
        if (!open) {
            cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
            nav->highlight = *index;
            nav->keyboard = false;
            if (r.keyboard_activate) ui->kpressed[CUI_KEY_ENTER] = 0;   /* 打开列表的 Enter 不再顺手选中 */
        }
    }
    if (p && !p->open && r.focus_visible && count > 0 && !disabled &&
        (cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_UP))) {
        cui__popup_set(ui, pid, true);
        cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
        nav->highlight = *index;
        ui->kpressed[CUI_KEY_DOWN] = ui->kpressed[CUI_KEY_UP] = 0;
    }
    open = p && p->open;
    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &st->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
    cui__tween(ui, &st->open, open ? 1.0f : 0.0f, CUI__T_HOVER);

    float h = o->height > 0 ? o->height : 26.0f;
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW;
    n->align = CUI_ALIGN_CENTER;
    n->gap = 5;
    n->h = CUI_PX(h);
    n->w = o->width > 0 ? CUI_PX(o->width) : CUI_FIT;
    if (o->borderless) {
        /* 无框：值就是一段带箭头的文字。内边距收到 4——原来那 9 点是给边框留的
         * 呼吸，框没了以后字会飘在离左边老远的地方。展开时把浅底加满，触发器与
         * 下面的列表才连成一块。 */
        n->pad[1] = 4; n->pad[3] = 4;
        n->radius = CUI_CORNERS(CUI_MIN(6.0f, h * 0.5f));
        /* 只有展开时才有底：触发器要跟下面那张列表连成一块，不然箭头和菜单
         * 之间悬着。静息、hover 都是纯文字（主题的 HOVER 只有 5% 白，乘出来
         * 根本看不见，不如不给）。 */
        n->bg = cui_alpha(CUI_C(ui, FOREGROUND), 0.10f * st->open);
        n->border = 0;
    } else {
        n->pad[1] = 9; n->pad[3] = 6;
        n->radius = CUI_CORNERS(CUI_MIN(6.0f, h * 0.5f));
        n->bg = CUI_C(ui, SURFACE);
        n->border = 1;
        n->border_color = cui_mix(cui__control_edge(ui, st->hover), cui__edge_on(ui),
                                  open ? 1.0f : 0.0f);
    }
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered && !disabled) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    if (o->label && *o->label) {
        /* 标签是"这一格是什么"，比正文淡一级；值才是要读的东西 */
        int lt = cui__text_node(ui, o->label, cui__display_len(o->label), CUI_FONT_BODY,
                                cui__fs(ui, ui->theme.text_sm), CUI_C(ui, TEXT_MUTED), false);
        ui->nodes[lt].line_height = 1.25f;
    }
    if (has && o->icons && o->icons[*index])
        cui__icon_node(ui, o->icons[*index], 12, CUI_C(ui, TEXT_SECONDARY));
    int t = cui__text_node(ui, shown, cui__display_len(shown), CUI_FONT_BODY,
                           cui__fs(ui, ui->theme.text_sm),
                           has ? CUI_C(ui, FOREGROUND) : CUI_C(ui, TEXT_MUTED), false);
    ui->nodes[t].line_height = 1.25f;
    cui__chevron_node(ui, st->open * CUI_PI, 10, CUI_C(ui, TEXT_MUTED));
    cui__close(ui);
    cui__focus_ring(ui, i, st->focus);
    ui->last_id = id;
    /* 列表展开时别再弹气泡：气泡从触发器下缘出来，正好压住要选的那几项 */
    if (o->tooltip && !open) cui_tooltip(ui, o->tooltip);

    if (count > 0) {
        float prev_w = cui__prev_rect(ui, id).w;
        cui__select_menu(ui, pid, id, items, o->icons, count, index, false, NULL,
                         prev_w > 0 ? prev_w - 11 : 0, 320.0f, NULL);
    }
    return *index != old;
}

/* ------------------------------------------------------------------------ */
/* 组合设置条                                                                */
/* ------------------------------------------------------------------------ */

/* 一排键值（"8"、"1.5"、"无"）在浮层里排成一行，选中的那枚是浮起来的小胶囊。
 * 分组之间靠组名区分，所以每个芯片的 id 只在组内需要唯一——调用方按组
 * 压了一层 id 作用域。 */
#define CUI__SBS_CHIP_H 22.0f
#define CUI__SBS_CHIP_PAD 8.0f
#define CUI__SBS_CHIP_GAP 2.0f
#define CUI__SBS_NAME_GAP 10.0f

static bool cui__sbs_chip(cui_ctx *ui, const char *text, bool selected, float w, bool disabled) {
    cui_id id = cui_make_id(ui, text);
    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    cui_pop_disabled(ui);
    float *hov = cui_state(ui, id ^ 0x43485021u, sizeof(float));
    cui__tween(ui, hov, (r.hovered && !selected) ? 1.0f : 0.0f, CUI__T_HOVER);

    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->justify = CUI_JUSTIFY_CENTER;
    n->h = CUI_PX(CUI__SBS_CHIP_H);
    n->w = CUI_PX(w);
    n->radius = CUI_CORNERS(5);
    /* 选中：与分段开关组同一套「浮起的小胶囊」——表面色 + 一圈极淡的描边，
     * 在深色主题里比底轨亮一档，浅色主题里是白底压在灰底上；未选中：一层
     * 极淡的前景底，悬停时再提亮一点。 */
    n->bg = selected ? (ui->mode == CUI_THEME_DARK
                            ? cui_mix(CUI_C(ui, SURFACE_RAISED), CUI_C(ui, FOREGROUND), 0.18f)
                            : CUI_C(ui, SURFACE_RAISED))
                     : cui_alpha(CUI_C(ui, FOREGROUND), 0.06f + 0.05f * cui__clampf(*hov, 0, 1));
    if (selected) {
        n->border = 1;
        n->border_color = ui->mode == CUI_THEME_DARK ? cui__rgba(255, 255, 255, 22) : cui__rgba(0, 0, 0, 16);
    }
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered && !disabled) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    cui_color fg = selected ? CUI_C(ui, FOREGROUND)
                            : cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), *hov);
    int t = cui__text_node(ui, text, cui__display_len(text), CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), fg, false);
    ui->nodes[t].line_height = 1.25f;
    cui__close(ui);
    return r.clicked && !disabled;
}

static const char *cui__sbs_value(const char *const *items, int count, int index) {
    if (!items || count <= 0) return "—";
    if (index < 0) index = 0;
    if (index >= count) index = count - 1;
    return items[index] ? items[index] : "—";
}

bool cui_status_bar_settings_ex(cui_ctx *ui, const char *id_str,
                                const char *const *names,
                                const char *const *const *items,
                                const int *counts, int *const *values,
                                int groups,
                                const cui_status_settings_opts *o) {
    cui_status_settings_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!names || !items || !counts || !values || groups <= 0) return false;
    if (groups > 4) groups = 4;

    /* 触发器上的文字：把各组当前值拼成一行（"设置:8,1,无"）。拼不出完整一行时
     * 退回前缀，至少还能点开。 */
    const char *label = o->label ? o->label : "设置: ";
    char shown[192];
    size_t used = 0;
    int w = snprintf(shown, sizeof shown, "%s", label);
    used = w > 0 && (size_t)w < sizeof shown ? (size_t)w : 0;
    for (int g = 0; g < groups && used < sizeof shown; g++) {
        int k = values[g] ? *values[g] : 0;
        const char *val = cui__sbs_value(items[g], counts[g], k);
        w = snprintf(shown + used, sizeof shown - used, "%s%s", g ? "," : "", val);
        if (w <= 0 || (size_t)w >= sizeof shown - used) { used = sizeof shown - 1; break; }
        used += (size_t)w;
    }

    float tw = cui__sbc_text_w(ui, shown);
    /* 节点宽度：内边距 6+5、文字、间距 4、箭头 10；给了 .width 时节点宽度就是它
     * （见下面 n->w 的赋值），预算与之一致才不会多算一圈内边距。 */
    float node_w = 6 + 5 + tw + 4 + 10;
    if (o->width > 0) node_w = o->width;
    cui_id id = cui_make_id(ui, id_str);
    cui_id pid = id ^ 0x5E72u;
    if (!cui__status_fits_node(ui, node_w)) {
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
    if (r.clicked && p) {
        cui__popup_set(ui, pid, !open);
        p->at_mouse = false;
        if (!open && r.keyboard_activate) ui->kpressed[CUI_KEY_ENTER] = 0;
    }
    open = p && p->open;

    cui__sbc_select_state *st = cui_state(ui, id, sizeof *st);
    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &st->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
    cui__tween(ui, &st->open, open ? 1.0f : 0.0f, CUI__T_HOVER);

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
    int t = cui__text_node(ui, shown, cui__display_len(shown), CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm),
                           cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), k), false);
    ui->nodes[t].line_height = 1.25f;
    if (o->width > 0) ui->nodes[t].w = CUI_FILL;
    cui__chevron_node(ui, st->open * CUI_PI, 10, CUI_C(ui, TEXT_MUTED));
    cui__close(ui);
    cui__focus_ring(ui, i, st->focus);
    ui->last_id = id;

    /* 浮层展开时收起提示气泡：气泡正好弹在浮层上方，会盖住第一行选项 */
    if (o->tooltip && !open) cui_tooltip(ui, o->tooltip);

    /* 浮层尺寸：组名一列 + 最长的一组芯片。芯片数不同也按最宽的那组定，
     * 三行的选择区左缘才对得齐。 */
    float name_w = 0, chips_max = 0;
    for (int g = 0; g < groups; g++) {
        name_w = CUI_MAX(name_w, cui__sbc_text_w(ui, names[g]));
        float row = 0;
        for (int j = 0; j < counts[g]; j++) {
            float cw = cui__sbc_text_w(ui, cui__sbs_value(items[g], counts[g], j)) + CUI__SBS_CHIP_PAD * 2;
            row += CUI_MAX(cw, 30.0f);
            if (j) row += CUI__SBS_CHIP_GAP;
        }
        chips_max = CUI_MAX(chips_max, row);
    }
    float pw = 8 * 2 + name_w + CUI__SBS_NAME_GAP + chips_max;

    bool changed = false;
    if (cui__popup_begin(ui, pid, id, CUI_PLACE_TOP_START, pw, 8, 6, false)) {
        for (int g = 0; g < groups; g++) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_PX(CUI__SBS_CHIP_H), .gap = CUI__SBS_NAME_GAP,
                    .align = CUI_ALIGN_CENTER) {
                cui_text(ui, names[g], .width = CUI_PX(name_w), .size = 12, .nowrap = true,
                         .color = CUI_COLOR_TEXT_SECONDARY);
                cui_row(ui, .width = CUI_FIT, .height = CUI_PX(CUI__SBS_CHIP_H), .gap = CUI__SBS_CHIP_GAP,
                        .align = CUI_ALIGN_CENTER) {
                    cui_push_id_int(ui, g);
                    for (int j = 0; j < counts[g]; j++) {
                        const char *val = cui__sbs_value(items[g], counts[g], j);
                        float cw = CUI_MAX(cui__sbc_text_w(ui, val) + CUI__SBS_CHIP_PAD * 2, 30.0f);
                        bool sel = values[g] && *values[g] == j;
                        if (cui__sbs_chip(ui, val, sel, cw, disabled) && values[g] && *values[g] != j) {
                            *values[g] = j;
                            changed = true;
                        }
                    }
                    cui_pop_id(ui);
                }
            }
        }
        cui__popup_end(ui);
    }
    return changed;
}
