/*
 * cui_status_ext —— 状态栏里的紧凑控件
 *
 * cui_status_bar 的条目只有 22 点高、文字用 text_sm，而 cui_checkbox / cui_switch /
 * cui_radio / cui_select 是按正文表单设计的（控件 18 点以上、间距 10～12 点、选择框高 36
 * 点），直接塞进状态栏会把整条栏撑高、或让文字与控件挤成两行。这里给出一组只服务
 * 于状态栏的同族控件：外观、配色、动效与 CUI 原组件一致（同一套主题 token、
 * CUI__T_HOVER / CUI__T_FOCUS 的补间与同一组弹簧参数），但尺寸是对着 22 点高的
 * 条目重新定的。
 *
 *   控件        原有                   紧凑
 *   复选框      18×18，间距 10，行高约 22   12×12，间距 5，行高 18
 *   开关        36×20，间距 12          22×12，间距 6
 *   单选按钮    18×18                  12×12
 *   单选组      竖排一列，项间距 10       横排一行，项间距 2（含各自 3 点内边距）
 *   选择框      高 36，内边距 12/10       高 18，内边距 6/5，列表项 24
 *
 * 五个函数都必须在 cui_status_bar(...) { ... } 的作用域内调用：它们会通过
 * cui__status_fits 把自己占的宽度记进状态栏的宽度预算，栏太窄时按状态栏的规矩整体
 * 省掉该项（而不是把文字截成“UTF-…”）。在状态栏之外调用也能正常工作，只是没有预算
 * 可言，永远按完整尺寸绘制。
 *
 *     cui_status_bar(ui, "app/status") {
 *         bool wrap = false;
 *         if (cui_status_bar_checkbox(ui, "wrap", "自动换行", &wrap)) apply(wrap);
 *         int enc = 0;
 *         static const char *const encs[] = { "UTF-8", "GB18030", "UTF-16 LE" };
 *         if (cui_status_bar_select(ui, "enc", encs, 3, &enc)) reopen(enc);
 *     }
 *
 * 身份：每个函数都要一个 id 字符串（标签文本常常重复，不能像 cui_checkbox 那样拿标签
 * 当 id）。状态按 id 存放，所以同一个 id 的位置、标签变了也不会丢动画。
 */
#ifndef CUI_STATUS_EXT_H
#define CUI_STATUS_EXT_H

#include <cui/cui.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 复选框、开关、单选按钮、单选组共用。 */
typedef struct cui_status_check_opts {
    int _;
    const char *tooltip;
    bool disabled;
} cui_status_check_opts;

/* 状态栏上的复选框：12×12 的方框 + text_sm 标签。值变化时返回 true。 */
CUI_API bool cui_status_bar_checkbox_ex(cui_ctx *ui, const char *id, const char *label, bool *value, const cui_status_check_opts *opts);
/* 状态栏上的开关：22×12 的轨道，滑块直径 8。值变化时返回 true。 */
CUI_API bool cui_status_bar_switch_ex(cui_ctx *ui, const char *id, const char *label, bool *value, const cui_status_check_opts *opts);
/* 状态栏上的单选按钮：12×12 圆点，*value == option 时为选中。
 * 选中项变化时返回 true。 */
CUI_API bool cui_status_bar_radio_ex(cui_ctx *ui, const char *id, const char *label, int *value, int option, const cui_status_check_opts *opts);
/* 一组横排的单选按钮，一项一个圆点加文字。*index 变化时返回 true。
 * 整组共用一个宽度预算：放不下就整组不画，不会只留下前半个选项。 */
CUI_API bool cui_status_bar_radio_group_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_status_check_opts *opts);

/* 下拉选择。列表朝上打开（状态栏在窗口底部），项高 24。 */
typedef struct cui_status_select_opts {
    int _;
    const char *tooltip;
    bool disabled;
    const char *const *icons;   /* 每项的可选图标，可为 NULL */
    const char *placeholder;    /* 未选中时显示的文字，默认 "—" */
    float width;                /* 触发器的最小宽度（点）；0 表示按内容 */
} cui_status_select_opts;

/* *index 变化时返回 true。 */
CUI_API bool cui_status_bar_select_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_status_select_opts *opts);

#define cui_status_bar_checkbox(ui, id, label, v, ...) \
    cui_status_bar_checkbox_ex((ui), (id), (label), (v), CUI__OPTS(cui_status_check_opts, __VA_ARGS__))
#define cui_status_bar_switch(ui, id, label, v, ...) \
    cui_status_bar_switch_ex((ui), (id), (label), (v), CUI__OPTS(cui_status_check_opts, __VA_ARGS__))
#define cui_status_bar_radio(ui, id, label, v, opt, ...) \
    cui_status_bar_radio_ex((ui), (id), (label), (v), (opt), CUI__OPTS(cui_status_check_opts, __VA_ARGS__))
#define cui_status_bar_radio_group(ui, id, items, n, idx, ...) \
    cui_status_bar_radio_group_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_status_check_opts, __VA_ARGS__))
#define cui_status_bar_select(ui, id, items, n, idx, ...) \
    cui_status_bar_select_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_status_select_opts, __VA_ARGS__))

#ifdef __cplusplus
}
#endif

#endif /* CUI_STATUS_EXT_H */
