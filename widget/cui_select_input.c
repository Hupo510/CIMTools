/*
 * cui_select_input 的实现：一行输入框 + 右端内嵌箭头按钮 + 选项弹出列表。
 *
 * 外框为什么自己画
 * ----------------
 * CUI 的 cui_input 只画整块圆角框，不支持在框内尾部塞一个按钮；而 cui_select 的
 * 触发器虽有内嵌箭头却不能自由编辑文本。这里照输入框的尺寸与配色画一层外框，
 * 里面放 `borderless` 的 cui_input（只负责文本与光标）和幽灵图标按钮（只负责展开
 * 列表）。外框、内层输入框四周使用同一个 `pad` 内边距，内层圆角取 `radius - pad`，
 * 两层圆弧同心，无边框输入的底色不会盖住外框描边与圆角。
 *
 * ID 约定
 * -------
 * 输入框与弹出层的 id 串由调用方 id 派生（"<id>.in" / "<id>.list"）；箭头按钮
 * 用 cui_push_id(ui, id) 压一层作用域，这样同一页里多个实例的图标按钮不会因为
 * tooltip 相同而共用一个 ID。每项的按钮以 "###<id>.item.<i>" 区分身份，可见
 * 文本只显示截断后的选项串。
 */
#include "cui_select_input.h"
#include "cui_internal.h"   /* cui_edit_state：按光标/选区往输入框里插文本 */

#include <cui/cui_icons.h>

#include <stdio.h>
#include <string.h>

/* UTF-8 安全截断到 cap-1 字节，放不下时补省略号。 */
static void si_short(char *out, size_t cap, const char *src) {
    if (!out || cap == 0) return;
    if (!src) { out[0] = 0; return; }
    size_t n = strlen(src);
    if (n + 1 <= cap) {
        memcpy(out, src, n + 1);
        return;
    }
    size_t cut = cap > 4 ? cap - 4 : 0;
    while (cut > 0 && ((unsigned char)src[cut] & 0xC0) == 0x80) cut--;
    memcpy(out, src, cut);
    out[cut] = 0;
    if (cap >= cut + 4) {
        memcpy(out + cut, "…", 4);
    }
}

cui_select_input_result cui_select_input_ex(cui_ctx *ui, const char *id,
                                            const char *const *items, int item_count,
                                            char *buf, size_t cap,
                                            const cui_select_input_opts *opts) {
    cui_select_input_result res;
    memset(&res, 0, sizeof res);
    res.picked = -1;
    if (!ui || !id || !buf || cap == 0) return res;

    cui_select_input_opts d;
    memset(&d, 0, sizeof d);
    if (!opts) opts = &d;
    if (item_count < 0) item_count = 0;
    if (!items) item_count = 0;

    float bh = opts->height > 0.0f ? opts->height : 36.0f;
    if (bh < 24.0f) bh = 24.0f;
    float rad = opts->radius > 0.0f ? opts->radius : 10.0f;
    if (rad > bh * 0.5f) rad = bh * 0.5f;
    /* 四周统一内边距：左右与上下默认相同。内层输入框比外框小 2*pad，圆角取
     * rad - pad 与外框同心，边框和四角不会被输入框的矩形底色盖住。 */
    float pad = opts->pad > 0.0f ? opts->pad : 4.0f;
    float max_pad = (bh - 18.0f) * 0.5f;   /* 输入区至少留 18 点高 */
    if (max_pad < 0.0f) max_pad = 0.0f;
    if (pad > max_pad) pad = max_pad;
    float ih = bh - 2.0f * pad;
    float ir = rad - pad;
    if (ir < 0.0f) ir = 0.0f;
    float btn = bh - 8.0f;
    if (btn > ih) btn = ih;
    if (btn < 18.0f) btn = 18.0f;

    char in_id[192], pop_id[192];
    snprintf(in_id, sizeof in_id, "%s.in", id);
    snprintf(pop_id, sizeof pop_id, "%s.list", id);

    /* 边框：与普通输入框一致（默认 CONTROL_EDGE = BORDER_STRONG，聚焦转强调色） */
    cui_color border = cui_color_of(ui, CUI_COLOR_BORDER_STRONG);
    if (cui_focused_id(ui) == cui_make_id(ui, in_id)) {
        border = cui_color_of(ui, cui_get_accent(ui) == CUI_ACCENT_NEUTRAL
                                      ? CUI_COLOR_TEXT_SECONDARY
                                      : CUI_COLOR_ACCENT);
    }
    if (opts->disabled) border = cui_alpha(border, 0.6f);

    cui_size w = opts->width.kind ? opts->width : CUI_FILL;
    cui_box(ui, .width = w, .height = CUI_PX(bh), .bg = CUI_COLOR_SURFACE,
            .border = 1, .border_color = border, .radius = rad,
            .pad_left = pad, .pad_right = pad, .pad_top = pad, .pad_bottom = pad) {
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 0,
                .align = CUI_ALIGN_CENTER) {
            int ir_code = cui_input(ui, in_id, buf, cap,
                                    .placeholder = opts->placeholder,
                                    .disabled = opts->disabled,
                                    .clearable = opts->clearable,
                                    .width = CUI_GROW(1), .borderless = true,
                                    .radius = ir, .height = ih);
            if (ir_code & CUI_CHANGED) res.changed = true;
            if (ir_code & CUI_SUBMITTED) res.submitted = true;

            /* 箭头按钮：压 id 作用域避免多实例同 tooltip 撞 ID */
            cui_push_id(ui, id);
            bool toggle = cui_icon_button(ui, CUI_ICON_CHEVRON_DOWN,
                                          .tooltip = opts->button_tooltip ? opts->button_tooltip
                                                                          : "展开选项",
                                          .variant = CUI_BUTTON_GHOST,
                                          .size = CUI_SIZE_SM,
                                          .width = CUI_PX(btn), .height = btn,
                                          .icon_size = 14.0f,
                                          .disabled = opts->disabled);
            cui_pop_id(ui);
            if (toggle) cui_popover_toggle(ui, pop_id);

            cui_placement pl = opts->placement != 0 ? opts->placement : CUI_PLACE_TOP_END;
            float lw = opts->list_width > 0.0f ? opts->list_width : 380.0f;
            bool picked_now = false;
            cui_popover(ui, pop_id, .placement = pl, .width = lw, .pad = 8, .gap = 4) {
                cui_text(ui, opts->list_title ? opts->list_title : "选项",
                         .font = CUI_FONT_MEDIUM, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
                bool any = false;
                for (int i = 0; i < item_count; i++) {
                    if (!items[i] || !items[i][0]) continue;
                    any = true;
                    char vis[56], lbl[260];
                    si_short(vis, sizeof vis, items[i]);
                    snprintf(lbl, sizeof lbl, "%s###%s.item.%d", vis, id, i);
                    if (cui_button(ui, lbl, .size = CUI_SIZE_SM, .variant = CUI_BUTTON_GHOST,
                                   .full_width = true)) {
                        snprintf(buf, cap, "%s", items[i]);
                        res.changed = true;
                        res.picked = i;
                        picked_now = true;
                    }
                }
                if (!any) {
                    cui_text(ui, opts->empty_text ? opts->empty_text : "暂无可选项",
                             .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                }
            }
            /* 必须在 popover 作用域外关闭：popover_begin 压入了自己的 id 作用域，
             * 在内容里用同一字符串调 close 会算出不同的 pid，关不掉（原样保留说明）。 */
            if (picked_now) cui_popover_close(ui, pop_id);
        }
    }
    return res;
}

bool cui_select_input_insert(cui_ctx *ui, const char *id, char *buf, size_t cap,
                             const char *text) {
    if (!ui || !id || !buf || cap == 0 || !text || !text[0]) return false;
    char in_id[192];
    snprintf(in_id, sizeof in_id, "%s.in", id);
    cui_id fid = cui_make_id(ui, in_id);
    /* 输入框本帧通常已经画过（状态由 cui__text_field 初始化并挂好 dtor）。
     * 还没画过的极少见情况：按末尾插入，且不压撤销点——e->init 保持 false，
     * 等下一帧输入框自己初始化时再挂 dtor（同时保留我们设的 cursor/anchor）。 */
    cui_edit_state *e = cui_state(ui, fid, sizeof *e);
    bool was_init = e->init;
    int len = (int)strlen(buf);
    if (!was_init) e->cursor = e->anchor = len;
    if (e->cursor > len) e->cursor = len;
    if (e->anchor > len) e->anchor = len;
    if (e->cursor < 0) e->cursor = 0;
    if (e->anchor < 0) e->anchor = 0;
    int s0 = CUI_MIN(e->cursor, e->anchor);
    int s1 = CUI_MAX(e->cursor, e->anchor);
    int n = (int)strlen(text);
    /* 选区先删掉，再检查放不放得下（要留结尾 NUL）；放不下就什么都不改。 */
    if ((size_t)(len - (s1 - s0) + n) >= cap) return false;
    if (was_init) cui__edit_undo_push(ui, e, buf, 3);
    if (s1 > s0) {
        memmove(buf + s0, buf + s1, (size_t)(len - s1 + 1));
        len -= s1 - s0;
    }
    if (s0 < len) memmove(buf + s0 + n, buf + s0, (size_t)(len - s0 + 1));
    memcpy(buf + s0, text, (size_t)n);
    len += n;
    buf[len] = 0;
    e->cursor = e->anchor = s0 + n;
    e->selecting = false;
    e->preferred_x = -1;
    if (was_init) {
        ui->caret_time = ui->time;
        cui_focus_id(ui, fid);
        cui_request_redraw(ui);
    }
    return true;
}
