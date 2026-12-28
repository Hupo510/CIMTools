/* ============================================================================
 *  httpview.h —— HTTP 接口调试工作台页面
 * ----------------------------------------------------------------------------
 *  导航栏「HTTP接口调试」页面：外壳照串口页，用 cui_doc_tabs 管多页，第一页是
 *  永远存在的「首页」（API Explorer，列出 request.json 里收藏的接口），点收藏
 *  接口的 Try it 或标签条右侧的 + 新建一个 HTTP 请求页。
 *
 *  请求页：上（方法 / URL / Send + 收藏）→ 中（Params / Authorization /
 *  Headers / Body / Options / Content 页签）→ 下（响应 Body / Headers /
 *  Content 页签，右侧显示状态码、耗时与大小）。响应体按 Content-Type 与内容
 *  自动选择查看方式：JSON、Markdown、代码（cui_code_editor）、纯文本、
 *  二进制（cui_hex_view）与图片（PNG/JPEG，cui_image）。
 *
 *  WebSocket 模式：方法下拉选择 WEBSOCKET；Connect 握手成功后响应区增加
 *  Frame 页签，用 cui_chat_message 展示收发帧（左右气泡），点击某条消息可在
 *  Body 页签查看完整内容/方向/大小/时间（二进制用 cui_hex_view）。
 *
 *  底层请求走 curl/ext/httpx（libuv 事件循环 + libcurl multi），在后台线程
 *  传输，每帧由 httpview_page_tick 泵回 UI 线程。收藏与页面状态保存在
 *  %LOCALAPPDATA%\CIMTools\request.json。
 * ==========================================================================*/
#ifndef CIMTOOLS_HTTPVIEW_H
#define CIMTOOLS_HTTPVIEW_H

#include <cui/cui.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct http_page http_page;

/* 建页面：读 request.json（缺失/损坏都按空收藏继续），起 httpx 客户端后台线程。
 * 返回 NULL 表示内存不足。 */
http_page *httpview_page_create(cui_ctx *ui);

/* 注册"后台请求完成就叫醒界面"的回调（典型实现 `cui_app_wake(app)`），必须
 * 线程安全。销毁前会摘掉，不必手动清。 */
void httpview_page_set_waker(http_page *p, void (*wake)(void *user), void *user);

/* 每帧推进：从 httpx 取回完成的请求并同步结果、给在途请求预约重绘（spinner）。
 * 与当前页面是否可见无关，宿主每帧都要调（同 uartview_page_tick）。 */
void httpview_page_tick(cui_ctx *ui, http_page *p);

/* 每帧绘制一次，宽高吃满页面区。 */
void httpview_page_draw(cui_ctx *ui, http_page *p);
/* 只画文档标签条（供主标题栏嵌入调用）。 */
void httpview_page_draw_tabs(cui_ctx *ui, http_page *p);

/* 主题切换：页面内全是 CUI 原生控件，主题经 cui_set_theme 统一生效；保留入口
 * 供宿主与其它页面同一套调用。 */
void httpview_page_set_light(http_page *p, bool light);

/* 取消在途请求、停 httpx 线程、释放响应与图片纹理、刷新 request.json 并释放
 * 页面。必须在 cui_app_destroy 之前调用。 */
void httpview_page_destroy(http_page *p);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_HTTPVIEW_H */
