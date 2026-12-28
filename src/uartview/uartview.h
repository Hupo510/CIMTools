/* ============================================================================
 *  uartview.h —— 串口调试器页面
 * ----------------------------------------------------------------------------
 *  页面是「文档标签页 + 状态栏」两层：标签条上有一页主页（选设备与参数、
 *  打开串口），每打开一路串口就多一个标签，正文是该串口的接收日志。
 *  标签上的 x 关掉对应的串口；主页永远在，也永远关不掉（标签上就没有 x），
 *  所以任何时候都有地方去"再打开一路串口"。标签条与日志页是同一个组件
 *  （cui_doc_tabs）：点击切换、拖动重排、Ctrl+Tab / Ctrl+W 都一样。
 *  打不开串口时会弹一个轻提示（cui_toast），说明是哪一路、什么参数、系统
 *  错误是什么。
 *
 *  串口枚举、打开与读写沿用 serial/win_* 的现成实现；每一路串口的接收都在
 *  自己的后台线程里完成，UI 线程只负责把数据提交给它的 cui_logview。
 *
 *  接收数据的显示格式（ASCII / HEX、行首要不要时间戳）是每一路自己的，
 *  在状态栏上切换，做法取自 NoteSerial 的 notelog.c；默认 ASCII + 带时间戳。
 *  状态栏 HEX/ASCII 右侧的「清理」图标清空这一路日志，并让收包线程换一份新的
 *  原始日志从 0 开始记录（旧文件保留，收到的字节一个不丢、也不重复）。
 *
 *  主页的设备卡片下面还有一层**收藏**：星标把当前这组参数存成一张卡片（描述
 *  在轻量气泡里填），卡片吃满窗口剩下的高度、放不下就自己滚；点卡片把参数载回
 *  四个字段，打开串口成功后这张卡被提到最前。存的内容与顺序都在 appconfig 的
 *  uart.favorites 里，界面只读。
 *
 *  每一路日志正文都带日志查看器同款的右键菜单（复制 / 查找 / 滚动到顶部 /
 *  滚动到底部），逻辑照搬 src/logview.c 的 lv_context_menu。
 * ==========================================================================*/
#ifndef CIMTOOLS_UARTVIEW_H
#define CIMTOOLS_UARTVIEW_H

#include <cui/cui.h>
#include <cui/cui_app.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct uv_page uv_page;

/* ui 用于初始化日志视图的字体与工作线程；light 决定日志视图主题。
 * 返回 NULL 表示内存不足。 */
uv_page *uartview_page_create(cui_ctx *ui, bool light);

/* 注册"有数据到达就叫醒界面"的回调（可在收包线程里被调用，必须线程安全）。
 * 典型实现是 `cui_app_wake(app)`：没有它，界面静止时帧循环会一直睡，泵不跑，
 * 1 MB 接收缓冲迟早溢出丢数据。销毁前会自己摘掉，不必手动置空。 */
void uartview_page_set_waker(uv_page *page, void (*wake)(void *user), void *user);

/* 开始 / 停止监听系统串口插拔（Windows）。watch 之后设备列表不再定时重枚举：
 * 插拔通知按设备实例 ID 只增删受影响的那一项，睡眠唤醒后补一次整表重查。
 * 必须在窗口还活着时调用；unwatch 负责注销设备通知句柄，销毁页面之前必须调
 * （否则句柄会挂在已销毁的窗口上）。可以重复调用，watch 幂等。 */
void uartview_page_watch_devices(uv_page *page, cui_app *app);
void uartview_page_unwatch_devices(uv_page *page, cui_app *app);

/* 设备的到达 / 移除。device_id 是设备实例标识（与 win_serial_device_id_from_notify
 * 的返回一致）。宿主一般不用直接调：watch 之后由窗口消息回调转进来。 */
void uartview_page_device_changed(uv_page *page, bool arrived, const char *device_id);

/* 每帧数据泵：把接收缓冲搬进日志。与"这一页是否可见"
 * 无关，宿主每帧都要调（放在帧首、draw_page 之前）。接收环形缓冲只有 1 MB，
 * 停泵就会静默丢数据。 */
void uartview_page_tick(cui_ctx *ui, uv_page *page);

/* 每帧绘制一次。必须在 uartview_page_create 和 destroy 之间调用。 */
void uartview_page_draw(cui_ctx *ui, uv_page *page);
/* 只画文档标签条（供主标题栏嵌入调用）。 */
void uartview_page_draw_tabs(cui_ctx *ui, uv_page *page);

/* 与主窗口主题联动（所有已打开面板的日志视图一起换配色）。 */
void uartview_page_set_light(uv_page *page, bool light);

/* 停掉所有接收线程、销毁日志视图并清理临时日志文件。
 * 必须在主循环结束、cui_app_destroy 之前调用。 */
void uartview_page_destroy(uv_page *page);

/* 词法规则变了（别的实例或用户手工改了 config.json）：给每个已打开的面板重新
 * 编译一份并换上。做法与 logview_page_reload_rules 一致：先接新表、后放旧表。 */
void uartview_page_reload_rules(cui_ctx *ui, uv_page *page);

/* 自定义波特率表变了（新增或删除）：按「内置表 + 配置自定义表」重建候选池。
 * 主循环在 cim_config_tick() 报 bauds 变化时调一次；设置抽屉里增删后也直接调。
 * 主页预填的那个波特率不用管：它每帧和配置里的"上次用过的速率"对齐
 * （见 uv_draw_setup 开头的 uv_setup_baud_sync）。
 *
 * 注意这里**只**有波特率表：它在 config.json（共享设置）。分栏比例、默认波特率、
 * 最近串口在 state.json 里，别的实例改了不会推过来，所以没有对应的"同步"入口——
 * 以前那个 uartview_page_apply_fn_split 就是为此删掉的。 */
void uartview_page_sync_bauds(void);

/* 速率是否属于 11 档内置波特率（供设置抽屉判断内置/自定义）。 */
bool uartview_baud_is_builtin(int rate);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_UARTVIEW_H */
