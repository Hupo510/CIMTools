/* ============================================================================
 *  term_page.h —— "Lua 终端"页面
 * ----------------------------------------------------------------------------
 *  和日志查看器同一套外壳：顶部是 cui_doc_tabs 的标签条（末尾带 ＋ 新建），
 *  标签下面是内容区，底部一条状态栏。区别只在内容：
 *
 *      ┌──────────────────────────────────────────────────────────────┐
 *      │ ╭ 终端 1 ×╮ ╭ 终端 2 ×╮ ＋                                    │
 *      ├──────────────────────────────────────────────────────────────┤
 *      │  Lua 终端 —— 输入 help 看命令                                 │
 *      │  script> ls                                                  │
 *      │  api\  examples\  tests\                                     │
 *      │  script> _                                                   │
 *      ├──────────────────────────────────────────────────────────────┤
 *      │ 📁 C:\...\CIMTools\script            就绪                     │
 *      └──────────────────────────────────────────────────────────────┘
 *
 *  每条标签是一个**独立的执行环境**：自己的 Lua 虚拟机、自己的工作目录、
 *  自己的输出缓冲。A 标签里 cd 到别处、跑死循环，B 标签照样用。
 *
 *  对外只有四个函数，宿主（src/main.c）只当它是个页面。
 * ==========================================================================*/
#ifndef CIMTOOLS_TERM_PAGE_H
#define CIMTOOLS_TERM_PAGE_H

#include <stdbool.h>

#include <cui/cui.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 页面的私有状态，定义在 term_page.c 里；宿主只拿指针。 */
typedef struct term_page term_page;

/* 建页面：起一个标签，工作目录落在脚本目录（%LOCALAPPDATA%\CIMTools\script），
 * 用户在终端里 `ls` 就能看到 examples / api 这些现成的脚本。 */
term_page *term_page_create(void);

/* 注册"有东西可画了就叫醒界面"的回调（典型实现是 `cui_app_wake(app)`）。
 *
 * 必须在**第一帧之前**设：脚本在终端线程里跑，它的输出、进度、结束状态都不
 * 会让帧循环自己醒来——界面静止时帧循环睡在消息循环里，只被鼠标/键盘/光标
 * 闪烁这些事件叫醒。不设的话 `progress.lua` 这类原地刷新的进度条就成了
 * "一秒跳一下"（正好落在光标闪烁的 0.53 秒唤醒上）。
 *
 * 可以在任意线程里被调用，实现必须线程安全（投一条空消息即可）。 */
void term_page_set_waker(term_page *p, void (*wake)(void *user), void *user);

/* 每帧调用一次，宽高都吃满父容器。
 * 内部顺序：搬输出 → 标签条（含 ＋）→ 正文 → 状态栏。 */
void term_page_draw(cui_ctx *ui, term_page *p);
/* 只画文档标签条（供主标题栏嵌入调用）；page_draw 不再画它。 */
void term_page_draw_tabs(cui_ctx *ui, term_page *p);

/* 释放。所有标签的虚拟机线程在这里 join——先置停止位再等，不会挂住。 */
void term_page_destroy(term_page *p);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_TERM_PAGE_H */
