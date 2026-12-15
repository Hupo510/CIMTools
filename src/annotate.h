/* ============================================================================
 *  annotate.h —— 标注菜单与标注插件（串口页 / 日志页共用的宿主侧会话）
 * ----------------------------------------------------------------------------
 *  组件（cui_logview）只负责"备注树 + 卡片自绘 + 悬停/拖动/复制"这些通用能力，
 *  "怎么打开标注、标注内容从哪来"属于宿主：两个页面都要在右键菜单的"查找"下面
 *  放一个"标注 Ctrl+Shift+A"，并且允许用 Lua 写的插件来生成标注内容。
 *  这份文件把那段宿主逻辑抽出来，两个页面各放一份 annot_session 即可。
 *
 *  流程：
 *      右键菜单"标注" / Ctrl+Shift+A（组件经 annotation_handler 回调）
 *          → annot_session_begin()      打开标注插件菜单（cui_context_menu）
 *          → 点插件（"手写标注"）       打开内容输入对话框（cui_dialog + textarea）
 *          → 确定                       调 Lua 插件 run（可选）→
 *                                       cui_logview_view_annotation_set_card()
 *
 *  Lua 插件：
 *      %LOCALAPPDATA%\\CIMTools\\script\\plugins\\annotate\\*.lua
 *      （由 lua/resource/make_pack.py 从 lua/plugins/annotate 打包部署）
 *      每个脚本顶层调用：
 *          annot.register{ id=..., title=..., kind="text",
 *                          label=..., placeholder=..., run=function(ctx) ... end }
 *      kind="text" 的插件由宿主弹出文本输入框；run 可省略；提供了 run 时在写回
 *      卡片前调用，ctx = { content, start, end, length }，返回非空字符串则替换
 *      用户输入的内容。插件目录为空/读取失败时退回内置的"手写标注"。
 *
 *  线程约定：与 cui_logview 相同，只在 UI 线程调用。
 * ==========================================================================*/
#ifndef CIMTOOLS_ANNOTATE_H
#define CIMTOOLS_ANNOTATE_H

#include <cui/cui.h>

#include "cui_logview.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ANNOT_PLUGIN_MAX    16
#define ANNOT_CONTENT_CAP   4096     /* 与备注层单条正文上限（LN_TEXT）一致 */
#define ANNOT_ID_CAP        32
#define ANNOT_TITLE_CAP     64
#define ANNOT_LABEL_CAP     64
#define ANNOT_HINT_CAP      128
#define ANNOT_ERROR_CAP     192

/* 一个已注册的标注插件。 */
typedef struct {
    char id[ANNOT_ID_CAP];
    char title[ANNOT_TITLE_CAP];
    int kind;                        /* 0 = 文本输入对话框（当前只实现这一种） */
    char label[ANNOT_LABEL_CAP];     /* 输入框标签 */
    char placeholder[ANNOT_HINT_CAP];
    int run_ref;                     /* Lua registry 里的 run 函数引用；-1 = 没有 */
} annot_plugin;

/* 页面的插件表：Lua 状态在首次访问插件列表时加载（页面创建时调一次
 * annot_plugin_count 预热，之后菜单绘制路径不再建 Lua 状态/扫磁盘）。 */
typedef struct {
    void *L;                         /* lua_State*（annotate.c 内部使用） */
    annot_plugin items[ANNOT_PLUGIN_MAX];
    int count;
    bool loaded;
    char error[ANNOT_ERROR_CAP];     /* 最近一次加载错误（诊断用，不打断使用） */
} annot_plugins;

/* 页面上的标注会话（每页一个，按值内嵌在 uv_page / lv_page 里）。 */
typedef struct {
    annot_plugins *plugins;
    cui_logview_view *view;          /* 目标视图；视图销毁前宿主必须 detach */
    const char *menu_id;             /* 右键菜单的静态 id 字符串 */
    bool open;                       /* 插件菜单展开中 */
    bool dialog_open;                /* 内容输入对话框展开中 */
    bool just_opened;                /* 本帧刚打开菜单，需要定位 */
    float menu_x, menu_y;
    uint64_t request;                /* annotation_handler 回调带来的请求号；0 = 右键入口 */
    uint64_t start, end;             /* 原文选区 [start, end) */
    int plugin;                      /* 当前对话框对应的插件下标 */
    char content[ANNOT_CONTENT_CAP];
    char error[ANNOT_ERROR_CAP];
    uint64_t next_id;                /* 卡片备注 id 生成器（每页单调递增） */
} annot_session;

void annot_plugins_init(annot_plugins *p);
void annot_plugins_free(annot_plugins *p);
int annot_plugin_count(annot_plugins *p);
const annot_plugin *annot_plugin_at(annot_plugins *p, int index);

void annot_session_init(annot_session *s, annot_plugins *plugins, const char *menu_id);
bool annot_session_active(const annot_session *s);
/* 打开插件菜单。start/end 是已归一化的选区，x/y 是菜单弹出位置（窗口坐标）。 */
void annot_session_begin(annot_session *s, annot_plugins *plugins, cui_logview_view *view,
                         uint64_t request, uint64_t start, uint64_t end, float x, float y);
/* 取消未完成的请求并关闭菜单/对话框。 */
void annot_session_cancel(annot_session *s);
/* 视图即将销毁：只清指针与状态，不再访问 view（不调取消接口）。 */
void annot_session_detach(annot_session *s);
/* 每帧在页面 draw 末尾调用（菜单/对话框都是 CUI 浮层）。 */
void annot_session_draw(cui_ctx *ui, annot_session *s);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_ANNOTATE_H */
