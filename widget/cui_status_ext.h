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
 *   三态开关    无（开关只有两态）       同开关；等待态滑块停在正中并画成三个点
 *   单选按钮    18×18                  12×12
 *   单选组      竖排一列，项间距 10       横排一行，项间距 2（含各自 3 点内边距）
 *   分段开关组  无（用单选组代替）        整组 18 高、单段 14 高，一体式底框
 *   选择框      高 36，内边距 12/10       高 18，内边距 6/5，列表项 24
 *   组合设置条  无                       一格条目，点击展开三行分段选项
 *   紧凑下拉    无（cui_select 高 36）     高 26，普通控件的配色，列表项 24
 *
 * 最后那个 cui_compact_select 是**面板里**用的（一排小控件中的一格，比如"追加
 * CRLF"），不是状态栏条目：它不参与状态栏的宽度预算，也不必在 cui_status_bar
 * 里调用。它和 cui_status_bar_select 共用同一个弹出列表实现（cui__select_menu），
 * 差别只在触发器那层皮——一个是栏里的内联条目，一个是带边框的独立小框。
 *
 * 其余七个函数都必须在 cui_status_bar(...) { ... } 的作用域内调用：它们会通过
 * cui__status_fits_node 把自己整块的宽度记进状态栏的宽度预算，栏太窄时按状态栏的
 * 规矩整体省掉该项（而不是把文字截成“UTF-…”）。在状态栏之外调用也能正常工作，只是
 * 没有预算可言，永远按完整尺寸绘制。
 *
 *     cui_status_bar(ui, "app/status") {
 *         bool wrap = false;
 *         if (cui_status_bar_checkbox(ui, "wrap", "自动换行", &wrap)) apply(wrap);
 *         int enc = 0;
 *         static const char *const encs[] = { "UTF-8", "GB18030", "UTF-16 LE" };
 *         if (cui_status_bar_select(ui, "enc", encs, 3, &enc, .label = "编码:")) reopen(enc);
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
/* 三态电源开关：关 / 开 / 等设备回来。
 *
 * 等待态画成和"开"完全一样（轨道同一个颜色），只是滑块停在轨道正中、不再是圆点
 * 而是三个小点——一眼看出它在等，而不是已经连上。三态之间都用弹簧过渡：轨道颜色
 * 跟着"开"量走，滑块同时从端点滑到中点并淡出成点。
 *
 * 点击：开 → 关、等 → 关（放弃等待）、关 → 开。每次点击都返回 true，*state 已经
 * 改成点击后的状态，调用方按它动作即可。 */
typedef enum cui_status_power_state {
    CUI_STATUS_POWER_OFF = 0,    /* 关 */
    CUI_STATUS_POWER_ON = 1,     /* 开 */
    CUI_STATUS_POWER_WAIT = 2,   /* 开着但设备没了：等同一台设备插回来 */
} cui_status_power_state;

CUI_API bool cui_status_bar_power_ex(cui_ctx *ui, const char *id, const char *label,
                                     cui_status_power_state *state, const cui_status_check_opts *opts);
/* 状态栏上的单选按钮：12×12 圆点，*value == option 时为选中。
 * 选中项变化时返回 true。 */
CUI_API bool cui_status_bar_radio_ex(cui_ctx *ui, const char *id, const char *label, int *value, int option, const cui_status_check_opts *opts);
/* 一组横排的单选按钮，一项一个圆点加文字。*index 变化时返回 true。
 * 整组共用一个宽度预算：放不下就整组不画，不会只留下前半个选项。 */
CUI_API bool cui_status_bar_radio_group_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_status_check_opts *opts);
/* 分段开关组：一组选项拼成一条一体式底框，选中的那一段是浮起来的小胶囊，
 * 切换时胶囊滑过去。语义与单选组相同（整组只有一个值），*index 变化时返回
 * true。两三个短选项（"左/中/右"、"8N1/8E1"）用它比一排圆点更紧凑。
 * 键盘：聚焦后左右键在段之间移动。 */
CUI_API bool cui_status_bar_toggle_group_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_status_check_opts *opts);

/* 下拉选择。列表朝上打开（状态栏在窗口底部），项高 24。
 * `label` 画在触发器左边，说明这一格是什么（"串口:"、"波特率:"）：
 * 状态栏空间紧，用标签代替悬停提示，不必先悬停才知道看的是哪个值。
 *
 * 自定义输入（editable）：列表末尾多一项「自定义…」，双击触发器也能直接进入；
 * 触发器原地换成 18 点高的输入框，回车提交、Esc 或失焦取消。提交时先过
 * custom_check，不通过就弹一条轻提示并把下标与文本回退到进入编辑前的内容。
 * 提交成功后 *index 写回 count（即越界下标）表示“当前是自定义值”，文本在
 * custom_value 里；调用方按 *index == count 读取它即可。 */
typedef struct cui_status_select_opts {
    int _;
    const char *tooltip;
    bool disabled;
    const char *const *icons;   /* 每项的可选图标，可为 NULL */
    const char *placeholder;    /* 未选中时显示的文字，默认 "—" */
    float width;                /* 触发器的最小宽度（点）；0 表示按内容 */
    const char *label;          /* 触发器左边的描述文字，可为 NULL */
    bool editable;              /* 允许自定义输入 */
    const char *custom_label;   /* 自定义项的文字，默认「自定义…」 */
    char *custom_value;         /* 自定义值缓冲，editable 时必须给 */
    size_t custom_value_cap;
    cui_text_check_fn custom_check;   /* 回车校验；NULL 表示非空即可 */
    void *custom_user;
    const char *custom_error;   /* 校验失败时轻提示的描述 */
} cui_status_select_opts;

/* *index 变化（或自定义值被接受）时返回 true。 */
CUI_API bool cui_status_bar_select_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_status_select_opts *opts);

/* 紧凑下拉（普通控件风）。
 *
 * 与 cui_status_bar_select 的区别只在"皮"：这个不是状态栏条目，而是面板里一排
 * 小控件中的一格——底色 SURFACE、1 点边框（展开或聚焦转强调色）、5 点圆角、
 * text_sm 的字、左侧可带一个说明用的标签，整体 26 点高。列表仍是朝上翻开、
 * 24 点一行的那种，与状态栏那份共用同一个弹出列表实现。
 *
 * 用在表单行里又不想让 36 点的 cui_select 把行撑高的时候（"追加 CRLF"这种）。
 * 宽度默认按内容，传 width 可以定死。 */
typedef struct cui_compact_select_opts {
    int _;
    const char *tooltip;
    bool disabled;
    const char *const *icons;
    const char *placeholder;   /* 未选中时显示的文字，默认 "—" */
    float width;               /* 触发器宽度（点）；0 表示按内容 */
    float height;              /* 高度（点）；0 表示 26 */
    const char *label;         /* 触发器内部的说明文字（"追加"），可为 NULL */
    /* 去掉底色与边框：静息态就是"值 + 箭头"两个词，hover 时才浮起一层浅底，
     * 展开时才是完整的下拉触发器。一行里控件多、每个都带框时整行像表格，用它
     * 把"可点的值"和"要填的字段"区分开。 */
    bool borderless;
} cui_compact_select_opts;

CUI_API bool cui_compact_select_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_compact_select_opts *opts);
#define cui_compact_select(ui, id, items, n, idx, ...) \
    cui_compact_select_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_compact_select_opts, __VA_ARGS__))

/* 组合设置条：一格条目，文字是各组当前值的拼接（默认 "设置:8,1,无"）。
 * 点击后在上方展开一张小面板，每个分组一行（组名 + 一排分段选项）；点某个
 * 选项就地改值，面板不关闭，可以连着一项项调完，点面板外面或按 Esc 收起。
 *
 * names 每组的名字（"数据位"）；items[g] 是第 g 组的选项；counts[g] 是它的
 * 项数；values[g] 指向调用方持有的下标。最多 4 组（再多浮层会宽得离谱）。
 * 任意一组的下标变化时返回 true（调用方比较自己的副本即可知道是哪一组）。 */
typedef struct cui_status_settings_opts {
    int _;
    const char *tooltip;
    bool disabled;
    const char *label;          /* 触发器前缀，默认 "设置:" */
    float width;                /* 触发器的最小宽度（点）；0 表示按内容 */
} cui_status_settings_opts;

CUI_API bool cui_status_bar_settings_ex(cui_ctx *ui, const char *id,
                                        const char *const *names,
                                        const char *const *const *items,
                                        const int *counts, int *const *values,
                                        int groups,
                                        const cui_status_settings_opts *opts);

#define cui_status_bar_checkbox(ui, id, label, v, ...) \
    cui_status_bar_checkbox_ex((ui), (id), (label), (v), CUI__OPTS(cui_status_check_opts, __VA_ARGS__))
#define cui_status_bar_switch(ui, id, label, v, ...) \
    cui_status_bar_switch_ex((ui), (id), (label), (v), CUI__OPTS(cui_status_check_opts, __VA_ARGS__))
#define cui_status_bar_power(ui, id, label, st, ...) \
    cui_status_bar_power_ex((ui), (id), (label), (st), CUI__OPTS(cui_status_check_opts, __VA_ARGS__))
#define cui_status_bar_radio(ui, id, label, v, opt, ...) \
    cui_status_bar_radio_ex((ui), (id), (label), (v), (opt), CUI__OPTS(cui_status_check_opts, __VA_ARGS__))
#define cui_status_bar_radio_group(ui, id, items, n, idx, ...) \
    cui_status_bar_radio_group_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_status_check_opts, __VA_ARGS__))
#define cui_status_bar_toggle_group(ui, id, items, n, idx, ...) \
    cui_status_bar_toggle_group_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_status_check_opts, __VA_ARGS__))
#define cui_status_bar_select(ui, id, items, n, idx, ...) \
    cui_status_bar_select_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_status_select_opts, __VA_ARGS__))
#define cui_status_bar_settings(ui, id, names, items, counts, values, groups, ...) \
    cui_status_bar_settings_ex((ui), (id), (names), (items), (counts), (values), (groups), \
                               CUI__OPTS(cui_status_settings_opts, __VA_ARGS__))

#ifdef __cplusplus
}
#endif

#endif /* CUI_STATUS_EXT_H */
