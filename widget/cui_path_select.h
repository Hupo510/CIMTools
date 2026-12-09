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
 * 两种列表
 * --------
 *   · cui_path_select     — 一层平铺的字符串数组，项少的时候（协议、波特率）够用。
 *   · cui_path_select_tree — 调用方自己持有 cui_tree_node 数组的树，目录能折能展，
 *     缩进与引导线由 cui_tree_table 画。多级目录、文件浏览器用它。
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
 * 用法（平铺）
 * ------------
 *     static const char *items[] = { "a.lua", "b.lua" };
 *     int index = 0;
 *     cui_path_select_result r =
 *         cui_path_select(ui, "pick", items, 2, &index, .width = CUI_PX(260),
 *                         .icon = CUI_CODICON_FILE_CODE, .placeholder = "选择脚本");
 *     if (r.picked >= 0) open_file(r.picked);
 *
 * 用法（树）
 * ---------
 *     / * nodes 归调用方持有：CUI_TREE_OPEN 记在 flags 里，展开状态跨帧保留 * /
 *     static cui_tree_node nodes[N];
 *     static cui_path_select_item items[N];   / * 名字、图标、是不是目录 * /
 *     int sel = -1;                          / * 选中项的**节点下标**，不是行号 * /
 *     cui_path_select_result r =
 *         cui_path_select_tree(ui, "pick", nodes, n, root, items, &sel, .width = CUI_PX(260));
 *     if (r.picked >= 0) open_file(items[r.picked].path ? items[r.picked].path : items[r.picked].name);
 *
 * 树的交互约定：**文件夹**单击折/展（双击只保证展开，要收起用左边的折角箭头），
 * 选中文件夹**不会**关掉列表——还得往里走；**文件**单击即定下来并收起列表。
 * 因此 *index 永远指向一个文件节点，触发器上显示的也不会是目录。
 *
 * 列表项的名字归调用方所有，控件不复制、不扫描目录：文件名怎么来（扫盘、来自
 * zip、来自远端）由宿主决定，和 cui_tree_table 的约定一致。`item.path` 是给触发
 * 器用的显示名（多级目录时给相对路径），为空则用 `name`。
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

/* 树/列表里的一项。控件只读它，名字的存储归调用方。 */
typedef struct cui_path_select_item {
    const char *name;          /* 列表里显示的名字（不带路径） */
    const char *path;          /* 触发器上显示的名字，NULL 用 name；多级目录时给相对路径 */
    const char *icon;          /* 这一项的图标，NULL 用 opts.icon（目录没给时用文件夹图标） */
    /* 下面三列只在 opts.details 时画，字符串由调用方格式化好（"1.4 KB"、
     * "2026-12-09 17:02"、"Lua 脚本"）；给 NULL 就当空。控件不做单位换算——
     * 大小与时间怎么取、什么时区，只有宿主知道。 */
    const char *size;
    const char *modified;
    const char *kind;
    bool folder;               /* true：可折可展，选中不关闭列表 */
} cui_path_select_item;

typedef struct cui_path_select_opts {
    int _;
    const char *icon;          /* 触发器左侧的图标，默认 CUI_CODICON_FILE_CODE */
    const char *const *icons;  /* 平铺版：每项自己的图标，可为 NULL（回落到 icon） */
    const char *placeholder;   /* 未选中时的文字，默认 "选择文件" */
    const char *title;         /* 列表表头的文字，默认 "名称" */
    cui_control_size size;     /* 触发器高，默认 CUI_SIZE_MD */
    cui_size width;            /* 触发器宽，默认 CUI_FILL（按内容则为 CUI_FIT） */
    float list_width;          /* 列表宽；0 表示按需自定——平铺跟触发器同宽，
                                * 带详情（details）时自带一个更宽的下限，见下 */
    float list_height;         /* 列表最大高，默认 320 */
    float row_height;          /* 行高，默认 28 */
    bool details;              /* 多加三列：大小 / 修改时间 / 类型（宽表格） */
    bool guides;               /* 画缩进引导线（树版默认开） */
    bool disabled;
} cui_path_select_opts;

typedef struct cui_path_select_result {
    int picked;                /* 本帧选中的项（平铺：项下标；树：节点下标），否则 -1 */
    bool toggled;              /* 本帧展开或收起了列表 */
    bool open;                 /* 列表正在展开（含收起动画） */
} cui_path_select_result;

/* 平铺：items 是字符串数组，*index 是项下标。 */
CUI_API cui_path_select_result cui_path_select_ex(cui_ctx *ui, const char *id,
                                                  const char *const *items, int count,
                                                  int *index, const cui_path_select_opts *opts);

/* 树：nodes/items 长度都是 count，root 是第一个顶层节点（空树为 -1）。
 * *selected 是节点下标，只会落在非目录的节点上。 */
CUI_API cui_path_select_result cui_path_select_tree_ex(cui_ctx *ui, const char *id,
                                                       cui_tree_node *nodes, int count, int root,
                                                       const cui_path_select_item *items,
                                                       int *selected,
                                                       const cui_path_select_opts *opts);

#define cui_path_select(ui, id, items, n, idx, ...) \
    cui_path_select_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_path_select_opts, __VA_ARGS__))

#define cui_path_select_tree(ui, id, nodes, n, root, items, idx, ...) \
    cui_path_select_tree_ex((ui), (id), (nodes), (n), (root), (items), (idx), \
                            CUI__OPTS(cui_path_select_opts, __VA_ARGS__))

#ifdef __cplusplus
}
#endif

#endif /* CUI_PATH_SELECT_H */
