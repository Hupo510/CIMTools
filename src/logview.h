/* ============================================================================
 *  logview.h —— "日志查看器"页面（多标签 + 空态引导 + 状态栏）
 * ----------------------------------------------------------------------------
 *  这是 src/main.c 之外的**唯一一个页面**：它把 widget/cui_logview* 的日志视图
 *  包进 cui_doc_tabs 的多标签里，标签下面放正文，页面底部用 cui_status_bar
 *  汇报运行状态。main.c 只负责窗口、主题、侧边栏导航，页面内部的一切都在
 *  logview.c。
 *
 *  对外只有七个函数，全部为"宿主视角"：
 *
 *      logview_page_create   建立页面（内部编译业务规则、建第一个空标签）
 *      logview_page_draw     每帧调用一次（内部完成建/销/绘制/状态栏）
 *      logview_page_open     请求打开一个文件（排队，下一帧生效）
 *      logview_page_destroy  释放（必须在主循环结束之后）
 *      logview_page_light    页面自己的浅色开关
 *      logview_page_set_light 宿主设置同一个开关（侧栏"设置 → 主题"）
 *      logview_page_tab_count 当前标签数（给宿主做提示/诊断用）
 *
 *  为什么打开要"排队"：`cui_logview_view_create` 会去 CUI 里登记字体、启动
 *  排版与文件线程；在本帧布局中途做这件事，会让本帧余下的绘制看到半初始化的
 *  字体状态。更糟的是关闭——组件契约要求在 `cui_end_frame` 之后才能销毁视图。
 *  所以页面的所有结构性改动（建视图、销视图、关标签）都攒到**下一帧开头**
 *  统一执行，见 logview.c 的 lv_apply()。
 * ==========================================================================*/
#ifndef CIMTOOLS_LOGVIEW_H
#define CIMTOOLS_LOGVIEW_H

#include <cui/cui.h>

#include <stdbool.h>

#include "cui_logview.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 页面的私有状态，定义在 logview.c 里；宿主只拿指针。 */
typedef struct lv_page lv_page;

/* 创建日志查看器与串口调试器共用的高亮词法规则。
 * 每次返回独立规则对象；调用方负责在绑定它的视图销毁后释放。 */
cui_logview_status logview_shared_rules_create(cui_logview_rules **rules,
                                               char *error, size_t error_cap);

/* 建立页面：内部编译 11 条高亮规则（随页面一起释放），并建好第一个空标签。
 * light 决定日志视图用深色还是浅色配色。返回 NULL 表示内存不足。 */
lv_page *logview_page_create(bool light);

/* 每帧调用一次，宽度/高度都吃满父容器。
 * 内部顺序：快捷键 → 执行上一帧排队的改动 → 处理拖入的文件 → 标签条（含 ＋）→
 * 正文（或空态引导）→ 状态栏。页面没有工具栏，标签条直接贴顶部。 */
void logview_page_draw(cui_ctx *ui, lv_page *page);
/* 只画文档标签条（供主标题栏嵌入调用）。 */
void logview_page_draw_tabs(cui_ctx *ui, lv_page *page);

/* 请求打开一个 UTF-8 路径：已经打开就切到那个标签，否则新开一个。
 * 只排队，真正建立视图在下一帧开头。 */
void logview_page_open(lv_page *page, const char *path);

/* 释放页面。**必须在本帧结束之后调用**（主循环退出后即可），
 * 因为它要销毁日志视图。 */
void logview_page_destroy(lv_page *page);

/* 页面当前的浅色开关。宿主每帧读一次，和自己保存的值比较，
 * 变了就切 CUI 自己的主题——两侧主题必须一起切，否则按钮和正文会一深一浅。 */
bool logview_page_light(const lv_page *page);

/* 由宿主设置浅色开关（侧栏的"设置 → 主题"走这条）。
 *
 * 只改意图，不动 CUI 主题：视图配色在下一帧帧首由 lv_apply 推下去，
 * 宿主在同一帧帧首切自己的主题，于是侧栏、页面、日志正文一起换色，不会
 * 出现半深半浅的一帧。与 logview_page_light 一起构成"单向写、单向读"的
 * 双向绑定——页面工具栏上的太阳/月亮按钮写的就是同一个字段。 */
void logview_page_set_light(lv_page *page, bool light);

/* 标签数。宿主用它决定窗口标题、或者做空态判断。 */
int logview_page_tab_count(const lv_page *page);

/* 词法规则变了（别的实例或用户手工改了 config.json）：按配置重新编译一份，
 * 换到所有活着的视图上，旧表再释放。
 *
 * 宿主在 cim_config_tick() 报 lexer 变化时调用一次即可。必须**先接新表、后放旧表**：
 * 视图里存的是规则对象的裸指针（painter/lexer 回调的 user），顺序反了就是
 * use-after-free。编译失败则继续用旧表并返回 false（正文照常显示，只是高亮是旧的）。 */
bool logview_page_reload_rules(cui_ctx *ui, lv_page *page);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_LOGVIEW_H */
