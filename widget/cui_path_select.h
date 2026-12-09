/*
 * cui_path_select —— 以路径栏为皮的文件选择器
 *
 * 长什么样
 * --------
 * 触发器就是 cui_path_bar 里"当前段"那枚胶囊：SURFACE 底、1 点安静的边、圆角、
 * 左边一个图标、中字重的名字、右端一个会翻转的箭头。区别只有一处——**点下去不是
 * 把胶囊变成输入框**，而是在下方展开一张列表（和 cui_select 一样），点外面或按
 * Esc 收起。
 *
 * 为什么不是 cui_select
 * --------------------
 * cui_select 的列表是"一行一项、定宽、纯文本"，而这里要的是**带列头、能滚、能按
 * 文件名跳转**的树形表格（cui_tree_table）。外观上又要贴着路径栏——它本来就是
 * 编辑器顶栏的一部分，不是一张独立表单。所以触发器的皮照 path_bar 抄，列表用
 * tree_table 搭。
 *
 * 和 path_bar 的关系
 * ------------------
 * 只借"皮"，不借编辑。path_bar 点空白或 Ctrl+L 是编辑路径、Enter 提交；这里没有
 * 路径可编辑（脚本目录由宿主决定），所以省掉了输入框、`submitted`、分段折叠。
 * 剩下的正是 path_bar 最有用的部分：一眼看清"我现在开的是哪个文件"，点一下换。
 *
 * 用法
 * ----
 *     static const char *items[] = { "a.lua", "b.lua" };
 *     int index = 0;
 *     cui_path_select_result r =
 *         cui_path_select(ui, "pick", items, 2, &index, .width = CUI_PX(260),
 *                         .icon = CUI_CODICON_FILE_CODE, .placeholder = "选择脚本");
 *     if (r.picked >= 0) open_file(r.picked);
 *
 * 列表项是调用方持有的字符串数组，控件不复制、不扫描目录：文件名怎么来（扫盘、
 * 来自 zip、来自远端）由宿主决定，和 cui_tree_table 的约定一致。
 *
 * 身份：按 id 存状态（悬停、焦点、展开、表格游标），所以同一个 id 换了项也不会
 * 丢动画；同一帧里出现两个 selector 必须给不同的 id。
 */
#ifndef CUI_PATH_SELECT_H
#define CUI_PATH_SELECT_H

#include <cui/cui.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cui_path_select_opts {
    int _;
    const char *icon;          /* 触发器左侧的图标，默认 CUI_CODICON_FILE_CODE */
    const char *const *icons;  /* 每项自己的图标，可为 NULL（回落到 icon） */
    const char *placeholder;   /* 未选中时的文字，默认 "选择文件" */
    cui_control_size size;     /* 触发器高，默认 CUI_SIZE_MD */
    cui_size width;            /* 触发器宽，默认 CUI_FILL（按内容则为 CUI_FIT） */
    float list_width;          /* 列表宽；0 表示跟触发器同宽（下限 220） */
    float list_height;         /* 列表最大高，默认 320 */
    float row_height;          /* 行高，默认 28 */
    bool disabled;
} cui_path_select_opts;

typedef struct cui_path_select_result {
    int picked;                /* 本帧选中的项，否则 -1 */
    bool toggled;              /* 本帧展开或收起了列表 */
    bool open;                 /* 列表正在展开（含收起动画） */
} cui_path_select_result;

CUI_API cui_path_select_result cui_path_select_ex(cui_ctx *ui, const char *id,
                                                  const char *const *items, int count,
                                                  int *index, const cui_path_select_opts *opts);

#define cui_path_select(ui, id, items, n, idx, ...) \
    cui_path_select_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_path_select_opts, __VA_ARGS__))

#ifdef __cplusplus
}
#endif

#endif /* CUI_PATH_SELECT_H */
