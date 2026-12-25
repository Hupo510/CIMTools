/* ============================================================================
 *  annotate.h —— 标注菜单与标注会话（串口页 / 日志页共用的宿主侧会话）
 * ----------------------------------------------------------------------------
 *  组件（cui_logview）只负责"备注树 + 卡片自绘 + 悬停/拖动/复制"这些通用能力，
 *  "怎么打开标注、标注内容从哪来"属于宿主：两个页面都要在右键菜单的"标注
 *  Ctrl+Shift+A"下面按插件注册的菜单路径弹出多级菜单，并调用对应 Lua 插件。
 *
 *  插件本身由 lua_plugin.h 的框架统一扫描 / 执行：
 *      %LOCALAPPDATA%\\CIMTools\\script\\plugins\\**\\*.lua
 *      头部 `-- ==LuaPlugin== ... -- ==/LuaPlugin==`，@type 含 annotate
  *     时它的 @menu:annotate 条目会出现在标注菜单里（'/' 分隔层级）。
 *
 *  流程：
 *      右键菜单"标注" / Ctrl+Shift+A（组件经 annotation_handler 回调）
 *          → annot_session_begin()          打开标注菜单（cui_context_menu）
 *          → 点菜单项                       普通 @param 取"设置 → 插件参数…"里
 *                                           保存的值（没有就用默认值）；带 temp
 *                                           标记的临时参数在当前 Lua 虚拟机里没有
 *                                           记录时先弹框询问并记进 VM；都齐了直接调用
 *          → 异步读取选区原文（view read_range）
 *          → lua_plugin_call_async()        放入 sys.task 协程，每帧 tick 推进
 *          → 返回 nil / 字符串 / 字符串+区间
 *          → 写卡片（set_card / set_card_ranges）或显示失败提示
 *
 *  插件返回约定见 lua/Plugin.md。宿主内置"手写标注"（不依赖插件文件）。
 *  线程约定：与 cui_logview 相同，只在 UI 线程调用。
 * ==========================================================================*/
#ifndef CIMTOOLS_ANNOTATE_H
#define CIMTOOLS_ANNOTATE_H

#include <cui/cui.h>

#include "cui_logview.h"
#include "lua_plugin.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ANNOT_CONTENT_CAP       4096     /* 内置手写标注正文上限（与备注层一致） */
#define ANNOT_ERROR_CAP         256
#define ANNOT_MENU_NODES_MAX    160
#define ANNOT_MENU_CMDS_MAX     96
#define ANNOT_MENU_LABEL_CAP    64
#define ANNOT_PARAM_VALUE_CAP   LP_PARAM_VALUE_CAP
#define ANNOT_PARAM_ID_CAP      32

typedef struct {
    char label[ANNOT_MENU_LABEL_CAP];
    int first_child;                     /* 子节点下标，-1 = 无 */
    int next_sibling;                    /* 同级下一个节点，-1 = 无 */
    int cmd;                             /* >= 0 是菜单叶子的命令下标；-1 是目录 */
} annot_menu_node;

typedef struct {
    const lua_plugin *plugin;            /* NULL = 内置手写标注 */
    char action[LP_MENU_ACTION_CAP];     /* 调用的函数名（可含 '.' 层级） */
} annot_command;

typedef enum {
    ANNOT_STAGE_NONE = 0,
    ANNOT_STAGE_PREP,                    /* 已弹 loading，分帧初始化 VM / 加载插件脚本模块 */
    ANNOT_STAGE_READ,                    /* 正在异步读取选中原文 */
    ANNOT_STAGE_RUN                      /* 插件函数在跑（可能 yield 等 HTTP） */
} annot_stage;

/* 页面上的标注会话（每页一个，按值内嵌在 uv_page / lv_page 里）。 */
typedef struct {
    cui_logview_view *view;              /* 目标视图；视图销毁前宿主必须 detach */
    const char *menu_id;                 /* 右键菜单的静态 id 字符串 */

    bool open;                           /* 菜单展开中 */
    bool just_opened;                    /* 本帧刚打开菜单，需要定位 */
    bool dialog_open;                    /* 参数对话框 / 内置手写标注输入中 */
    bool error_open;                     /* 失败提示对话框展开中 */
    bool running;                        /* 正在读取选区或执行插件 */
    bool cancel_pending;                 /* 取消请求：选区读完就丢弃，不再调插件 */
    bool builtin;                        /* 当前 dialog 是内置手写标注 */
    bool temp_dialog;                    /* 当前参数对话框在询问缺失的临时参数 */
    bool menu_built;                     /* 菜单树是否已按最新注册表建好 */

    float menu_x, menu_y;
    uint64_t request;                    /* annotation_handler 回调带来的请求号；0 = 右键入口 */
    uint64_t start, end;                 /* 原文选区 [start, end) */

    const lua_plugin *plugin;            /* 当前调用的插件（NULL = 内置手写） */
    char action[LP_MENU_ACTION_CAP];
    char title[LP_NAME_CAP];
    char error[ANNOT_ERROR_CAP];
    char content[ANNOT_CONTENT_CAP];

    annot_menu_node nodes[ANNOT_MENU_NODES_MAX];
    int node_count;
    int root_first;
    annot_command cmds[ANNOT_MENU_CMDS_MAX];
    int cmd_count;

    char param_values[LP_PARAMS_MAX][ANNOT_PARAM_VALUE_CAP];
    double param_numbers[LP_PARAMS_MAX];
    bool param_bools[LP_PARAMS_MAX];
    int param_enums[LP_PARAMS_MAX];
    char param_ids[LP_PARAMS_MAX][ANNOT_PARAM_ID_CAP];
    bool param_ask[LP_PARAMS_MAX];       /* 参数对话框里展示/编辑哪些参数（缺失的临时参数） */

    annot_stage stage;
    int prep_step;                       /* PREP 子步：0 确保 VM/写临时参数，1 加载脚本模块 */
    int prep_frames;                     /* 当前子步已绘制 loading 框的帧数（上屏后才执行重活） */
    uint64_t next_id;                    /* 卡片备注 id 生成器（每页单调递增） */
} annot_session;

void annot_session_init(annot_session *s, const char *menu_id);
bool annot_session_active(const annot_session *s);
/* 打开标注菜单。start/end 是已归一化的选区，x/y 是菜单弹出位置（窗口坐标）。 */
void annot_session_begin(annot_session *s, cui_logview_view *view,
                         uint64_t request, uint64_t start, uint64_t end, float x, float y);
/* 取消未完成的请求并关闭菜单/对话框/等待状态（插件任务会被放弃）。 */
void annot_session_cancel(annot_session *s);
/* 视图即将销毁：只清指针与状态，不再访问 view（不调取消接口）。 */
void annot_session_detach(annot_session *s);
/* 每帧在页面 draw 末尾调用（菜单/对话框/等待提示都是 CUI 浮层）。 */
void annot_session_draw(cui_ctx *ui, annot_session *s);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_ANNOTATE_H */
