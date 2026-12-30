/*
 * cui_select_input —— 可输入 + 选项下拉选择的单行输入框
 *
 * 长什么样
 * --------
 * 外形与 cui_select 的触发器一致：一个 36 点高、圆角 10 的单行输入框，右端内嵌
 * 一个向下箭头；点击箭头在输入框旁弹出选项列表，点其中一项把文本填回输入框并
 * 收起列表。左键仍可把输入框当普通文本框使用：直接键入、光标、选择、Enter 提交。
 *
 * 为什么封装成组件
 * ----------------
 * 组合"无边框 cui_input + 外框 box + 内嵌 cui_icon_button + cui_popover"时有三处
 * 容易写错，本组件一次处理掉：
 *   1. 外框四角圆弧：无边框输入框的底色是矩形，会盖住父级圆角描边；组件让外框与
 *      内嵌输入框共用同一圆角圆心（内层半径 = 外框圆角 - 内边距，四周内边距相同），
 *      圆角与描边永远完整。
 *   2. 边框配色与聚焦态：默认边框取输入框同款 CONTROL_EDGE（BORDER_STRONG），
 *      聚焦时换成强调色（中性强调色主题用次要文字色），和普通输入框的聚焦高亮
 *      一致。
 *   3. 控件 ID：箭头按钮的 ID 由 tooltip/图标推导，多个实例会相撞；组件用自身
 *      id 压一层作用域，每个选项用 "###" 隐藏标签区分，同一页可放多个实例。
 *
 * 用法
 * ----
 *     const char *items[] = { "demo/echo", "devices/a/status" };
 *     cui_select_input_result r =
 *         cui_select_input(ui, "publish.topic", items, 2, topic, sizeof topic,
 *                          .width = CUI_GROW(1),
 *                          .placeholder = "输入名称或从列表选择",
 *                          .list_title = "最近使用",
 *                          .empty_text = "暂无可选项");
 *     if (r.picked >= 0) ...   / * 选中了 items[r.picked] * /
 *     if (r.changed) ...       / * 文本被编辑或填入了列表项 * /
 *     if (r.submitted) ...     / * 输入框里按了 Enter * /
 *
 * 选项数据归调用方所有，组件只读不复制；列表按 items 原顺序自上而下显示，空串项
 * 跳过。想展示"最近使用在前"，把数组按倒序传入即可。箭头按钮禁用时只读不可展开。
 * placeholder 等文案指针会被 CUI 留到帧末绘制，需指向字面量或长期有效的存储。
 *
 * 身份：按 `id` 保存弹出层状态并派生内部控件 ID；同一帧里两个实例必须给不同的 id。
 */
#ifndef CUI_SELECT_INPUT_H
#define CUI_SELECT_INPUT_H

#include <cui/cui.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cui_select_input_opts {
    int _;
    const char *placeholder;
    bool disabled;               /* 输入框与下拉箭头一起禁用 */
    bool clearable;              /* 输入框非空时显示清除按钮（默认不显示） */
    cui_size width;              /* 默认 CUI_FILL；放进横向布局一般传 CUI_GROW(1) */
    float height;                /* 外框高度，默认 36；输入框高 = 高度 - 2*pad */
    float radius;                /* 外框圆角，默认 10 */
    float pad;                   /* 四周内边距（左右与上下相同），默认 4；0 表示默认值 */
    const char *list_title;      /* 选项列表标题，默认「选项」 */
    const char *empty_text;      /* 没有可选项时的提示，默认「暂无可选项」 */
    float list_width;            /* 选项列表宽度，默认 380 */
    cui_placement placement;     /* 弹出位置，默认 CUI_PLACE_TOP_END（向上弹出） */
    const char *button_tooltip;  /* 箭头按钮 tooltip，默认「展开选项」 */
} cui_select_input_opts;

typedef struct cui_select_input_result {
    bool changed;                /* 文本被编辑，或从列表中选了某一项 */
    bool submitted;              /* 输入框里按了 Enter */
    int picked;                  /* 选中的选项下标；-1 表示本帧未选 */
} cui_select_input_result;

/* 绘制可输入 + 选项下拉输入框。items 为字符串数组，item_count 为项数。 */
CUI_API cui_select_input_result cui_select_input_ex(cui_ctx *ui, const char *id,
                                                    const char *const *items, int item_count,
                                                    char *buf, size_t cap,
                                                    const cui_select_input_opts *opts);

/* 在输入框当前光标处插入 text；若当前有选区（anchor != cursor）则替换选中文本。
 * 插入后光标落在新文本末尾、输入框获得焦点并请求重绘，可撤销。
 * 需与绘制用同一个 id、在同一个 id 作用域里调用（如按钮点击处理里），ui 需存活。
 * 缓冲区放不下时返回 false 且不改动 buf。 */
CUI_API bool cui_select_input_insert(cui_ctx *ui, const char *id, char *buf, size_t cap,
                                     const char *text);

#define cui_select_input(ui, id, items, count, buf, cap, ...) \
    cui_select_input_ex((ui), (id), (items), (count), (buf), (cap), \
                        CUI__OPTS(cui_select_input_opts, __VA_ARGS__))

#ifdef __cplusplus
}
#endif

#endif /* CUI_SELECT_INPUT_H */
