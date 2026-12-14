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

/* 每帧调用一次，宽高都吃满父容器。
 * 内部顺序：搬输出 → 标签条（含 ＋）→ 正文 → 状态栏。 */
void term_page_draw(cui_ctx *ui, term_page *p);

/* 释放。所有标签的虚拟机线程在这里 join——先置停止位再等，不会挂住。 */
void term_page_destroy(term_page *p);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_TERM_PAGE_H */
