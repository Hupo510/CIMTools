/* ============================================================================
 *  uartview.h —— 串口调试器页面
 * ----------------------------------------------------------------------------
 *  页面由三个可停靠面板组成：串口设备、接收日志、发送。串口枚举、打开和
 *  读写使用 serial/win_* 的现有实现；接收在后台线程完成，UI 线程只负责把
 *  数据提交给 cui_logview，避免串口等待卡住主循环。
 * ==========================================================================*/
#ifndef CIMTOOLS_UARTVIEW_H
#define CIMTOOLS_UARTVIEW_H

#include <cui/cui.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct uv_page uv_page;

/* ui 用于初始化 cui_logview 的字体与工作线程；light 决定日志视图主题。
 * 返回 NULL 表示内存、临时日志文件或日志视图初始化失败。 */
uv_page *uartview_page_create(cui_ctx *ui, bool light);

/* 每帧绘制一次。必须在 uartview_page_create 和 destroy 之间调用。 */
void uartview_page_draw(cui_ctx *ui, uv_page *page);

/* 与主窗口主题联动。 */
void uartview_page_set_light(uv_page *page, bool light);

/* 停止接收线程、销毁日志视图并清理临时日志文件。
 * 必须在主循环结束、cui_app_destroy 之前调用。 */
void uartview_page_destroy(uv_page *page);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_UARTVIEW_H */
