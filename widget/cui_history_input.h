/*
 * cui_history_input —— 可输入 + 历史下拉选择的单行输入框
 *
 * 长什么样
 * --------
 * 外形与 cui_select 的触发器一致：一个 36 点高、圆角 10 的单行输入框，右端内嵌
 * 一个向下箭头；点击箭头在输入框上方弹出历史记录列表，点其中一项把文本填回输入框
 * 并收起列表。左键仍可把输入框当普通文本框使用：直接键入、光标、选择、Enter 提交。
 *
 * 为什么封装成组件
 * ----------------
 * 组合"无边框 cui_input + 外框 box + 内嵌 cui_icon_button + cui_popover"时有三处
 * 容易写错，本组件一次处理掉：
 *   1. 外框四角圆弧：无边框输入框的底色是矩形，会盖住父级圆角描边；组件按圆角
 *      半径给外框留左右内边距，圆角永远完整。
 *   2. 边框配色与聚焦态：默认边框取输入框同款 CONTROL_EDGE（BORDER_STRONG），
 *      聚焦时换成强调色（中性强调色主题用次要文字色），和普通输入框的聚焦高亮
 *      一致。
 *   3. 控件 ID：箭头按钮的 ID 由 tooltip/图标推导，多个实例会相撞；组件用自身
 *      id 压一层作用域，每项历史用 "###" 隐藏标签区分，同一页可放多个实例。
 *
 * 用法
 * ----
 *     const char *items[] = { "demo/echo", "devices/a/status" };   / * 旧 → 新 * /
 *     cui_history_input_result r =
 *         cui_history_input(ui, "publish.topic", items, 2, topic, sizeof topic,
 *                           .width = CUI_GROW(1),
 *                           .placeholder = "发布主题，如 demo/echo",
 *                           .list_title = "发布主题历史",
 *                           .empty_text = "还没有历史主题");
 *     if (r.picked >= 0) ...   / * 选中了 items[r.picked] * /
 *     if (r.changed) ...       / * 文本被编辑或填入了历史项 * /
 *     if (r.submitted) ...     / * 输入框里按了 Enter * /
 *
 * 历史数据归调用方所有，组件只读不复制；列表按 `history_count-1 .. 0` 倒序显示，
 * 最新的在最上面。空串项会被跳过。箭头按钮禁用时只读不可展开。
 *
 * 身份：按 `id` 保存弹出层状态并派生内部控件 ID；同一帧里两个实例必须给不同的 id。
 */
#ifndef CUI_HISTORY_INPUT_H
#define CUI_HISTORY_INPUT_H

#include <cui/cui.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cui_history_input_opts {
    int _;
    const char *placeholder;
    bool disabled;               /* 输入框与历史箭头一起禁用 */
    bool clearable;              /* 输入框非空时显示清除按钮（默认不显示） */
    cui_size width;              /* 默认 CUI_FILL；放进横向布局一般传 CUI_GROW(1) */
    float height;                /* 外框高度，默认 36；输入框高 = 高度 - 2 */
    float radius;                /* 外框圆角，默认 10；左右内边距随圆角走 */
    const char *list_title;      /* 历史弹出层标题，默认「历史记录」 */
    const char *empty_text;      /* 没有历史项时的提示，默认「暂无历史记录」 */
    float list_width;            /* 历史弹出层宽度，默认 380 */
    cui_placement placement;     /* 弹出位置，默认 CUI_PLACE_TOP_END（向上弹出） */
    const char *button_tooltip;  /* 箭头按钮 tooltip，默认「历史记录」 */
} cui_history_input_opts;

typedef struct cui_history_input_result {
    bool changed;                /* 文本被编辑，或从历史中选了某一项 */
    bool submitted;              /* 输入框里按了 Enter */
    int picked;                  /* 选中的历史项下标；-1 表示本帧未选 */
} cui_history_input_result;

/* 绘制可输入 + 历史下拉输入框。history 为按时间顺序（旧→新）的字符串数组。 */
CUI_API cui_history_input_result cui_history_input_ex(cui_ctx *ui, const char *id,
                                                      const char *const *history, int history_count,
                                                      char *buf, size_t cap,
                                                      const cui_history_input_opts *opts);

#define cui_history_input(ui, id, history, count, buf, cap, ...) \
    cui_history_input_ex((ui), (id), (history), (count), (buf), (cap), \
                         CUI__OPTS(cui_history_input_opts, __VA_ARGS__))

#ifdef __cplusplus
}
#endif

#endif /* CUI_HISTORY_INPUT_H */
