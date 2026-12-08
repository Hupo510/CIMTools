/* ============================================================================
 *  uartlog.h —— 一路串口的"输出日志"（事件流水）
 * ----------------------------------------------------------------------------
 *  接收日志记的是**数据**（对面发来的字节），这里记的是**操作**：谁在什么时候
 *  打开了哪个口、改了哪个参数、发了什么、查找了什么、为什么失败。排查"它怎么
 *  突然不说话了"时，数据日志只告诉你"没有新字节"，事件日志才告诉你"因为你刚
 *  把校验位改成了偶校验"。
 *
 *  它是一份**纯文本文件**，由本模块自己写；界面那边用 cui_logview 只读地打开
 *  同一个文件（视图会自己发现外部追加）。这样做的好处：
 *    · 事件先落盘，视图晚建、被销毁、甚至没建过，都不丢事件；
 *    · 关掉串口面板之后，文件还在，事后能用日志查看器打开复盘；
 *    · 写路径上不依赖 UI 线程，定时/循环发送也不会因为面板没画就漏记。
 *
 *  每路一个文件：`<配置目录>\logs\events-<端口>-<槽位>.log`，槽位被新串口
 *  复用时截断重来（事件日志说的是"这一路现在"的事）。
 *
 *  线程约定：只由 UI 线程调用（打开、写、关闭都在帧里发生）。串口接收线程
 *  不碰它——数据走 rawlog 那条通路。
 * ==========================================================================*/
#ifndef CIMTOOLS_UARTLOG_H
#define CIMTOOLS_UARTLOG_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 级别只影响前缀，不参与筛选：文件是给人看的，颜色交给日志视图的搜索。 */
typedef enum {
    UARTLOG_INFO,
    UARTLOG_WARN,
    UARTLOG_ERROR
} uartlog_level;

/* 类别是给"一眼扫过去"用的：同一列对齐，扫一眼就知道这次是设备的事、参数的事
 * 还是发送的事。四个字母，不缩写（缩写比全拼更难认）。 */
typedef enum {
    UARTLOG_PORT,   /* 打开、关闭、拔插、等待重连 */
    UARTLOG_CFG,    /* 波特率、数据位、校验、编码、显示格式、电平 */
    UARTLOG_SEND,   /* 发送、定时、循环、指令表增删 */
    UARTLOG_FIND,   /* 查找栏与查询条件 */
    UARTLOG_APP     /* 日志文件、视图、配置这类"程序自己"的事 */
} uartlog_cat;

typedef struct uartlog uartlog;

/* 在 <配置目录>\logs 下建立（截断）这一路的事件文件。
 * 失败也返回对象，用 uartlog_ready() 判断——调用方不必到处写空指针判断，
 * 写不进去的事件静默丢弃（事件日志不是关键路径，不该因此挡住串口）。 */
uartlog *uartlog_open(const char *port, int slot);

/* 关文件。**不删**：串口面板关掉之后，用户还可能在日志页里打开它复盘。 */
void uartlog_close(uartlog *log);

/* 文件是否可用（目录/权限问题时为 false）。 */
bool uartlog_ready(const uartlog *log);

/* UTF-8 路径，给日志视图用；不可用时是空串（不是 NULL，调用方少一层判断）。 */
const char *uartlog_path(const uartlog *log);

/* 追加一行：`2026-12-08 17:02:11.384  INFO   SEND  发送 7 B · ASCII+CRLF · AT+GMR`。
 * 消息里的换行会被压成空格——一条事件就是一行，多行会把"一行一件事"的节奏打乱，
 * 也让日志视图的行号/搜索失去意义。 */
void uartlog_write(uartlog *log, uartlog_level level, uartlog_cat cat, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_UARTLOG_H */
