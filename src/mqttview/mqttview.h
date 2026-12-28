/* ============================================================================
 *  mqttview.h —— MQTT 客户端调试工作台页面
 * ----------------------------------------------------------------------------
 *  导航栏「MQTT客户端」页面：外壳照 HTTP 接口调试页，用 cui_doc_tabs 管多页，
 *  第一页是固定首页（列出收藏/保存的会话，双击打开会话页），标签条右侧 + 新建
 *  一个空白会话页。
 *
 *  会话页上下结构：
 *    · 上：常驻连接行（mqtt:// / mqtts:// / ws:// / wss:// 选择、服务器地址
 *      host[:port][/path]、连接/断开按钮、收藏按钮）+ 可展开收起的
 *      cui_expandable_card（基础 / 高级 / 用户属性 / 遗嘱消息四个参数页签，
 *      cui_tabs 内容高度不超过窗口一半，内部滚动）；连接成功后自动收起。
 *    · 下：左右结构。左为订阅主题列表（添加订阅按钮、主题标签：主题文本、
 *      QoS、右上角悬浮显示红色圆底叉可取消订阅，否则显示该订阅收到消息数）；
 *      右为上下结构：上为收发消息（cui_chat_message 气泡，含主题/QoS/时间/内容），
 *      下为发送窗口（主题、QoS、Retain、消息内容、发送）。
 *
 *  底层走 mosquitto/ext/mqttx（libuv 后台线程 + libmosquitto + mbedTLS），
 *  支持 MQTT 3.1/3.1.1/5.0、TLS（ALPN/证书校验/客户端证书/证书类型）、
 *  MQTT over WebSocket（ws/wss）与 MQTT 5 CONNECT 属性/用户属性。会话收藏
 *  保存到 %LOCALAPPDATA%\CIMTools\mqtt_sessions.json。
 * ==========================================================================*/
#ifndef CIMTOOLS_MQTTVIEW_H
#define CIMTOOLS_MQTTVIEW_H

#include <cui/cui.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mqtt_page mqtt_page;

/* 建页面：读 mqtt_sessions.json（缺失/损坏都按空列表继续），后台 mqttx 客户端懒建。 */
mqtt_page *mqttview_page_create(cui_ctx *ui);

/* 注册“后台事件到达就叫醒界面”的回调（典型实现 cui_app_wake(app)），线程安全。 */
void mqttview_page_set_waker(mqtt_page *p, void (*wake)(void *user), void *user);

/* 每帧推进：泵出 mqttx 事件、处理自动重连计时、预约重绘。宿主每帧都要调。 */
void mqttview_page_tick(cui_ctx *ui, mqtt_page *p);

/* 每帧绘制一次，宽高吃满页面区。 */
void mqttview_page_draw(cui_ctx *ui, mqtt_page *p);
/* 只画文档标签条（供主标题栏嵌入调用）。 */
void mqttview_page_draw_tabs(cui_ctx *ui, mqtt_page *p);

/* 主题切换（页面内均为 CUI 原生控件）。 */
void mqttview_page_set_light(mqtt_page *p, bool light);

/* 断开全部会话、销毁 mqttx 客户端、刷新 mqtt_sessions.json 并释放页面。
 * 必须在 cui_app_destroy 之前调用。 */
void mqttview_page_destroy(mqtt_page *p);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_MQTTVIEW_H */
