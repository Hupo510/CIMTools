/** @file lua_ext.h
 *  @brief 串口页里的 Lua 扩展：一个串口一个虚拟机（VM），由宿主挂进来跑脚本。
 *
 *  这一层只对外暴露"宿主怎么用"的接口。脚本看得见的 sys / serial 两个模块
 *  与主题总线都在 lua_sys.c / lua_serial.c 里，宿主不需要知道它们的内部结构。
 *
 *  线程约定：**全部函数都必须在同一个线程（界面线程）里调用**。串口收包线程
 *  不直接进 Lua——它只往环形缓冲里写，界面线程每帧搬进虚拟机（lua_ext_feed_rx）。
 *  这样虚拟机里永远只有一个执行者，协程调度、主题表都不用加锁。
 */
#ifndef LUA_EXT_H
#define LUA_EXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 宿主能力：脚本的"外面"就是这几个函数，全部由 src/uartview/uv_lua.c 实现。
 *
 *  write 返回真正写出的字节数，<0 表示失败（串口没开、写错误）。脚本侧的
 *  sys.publish("serial/tx", …) 与 serial.write() 最终都落到这里；失败时脚本不会崩，
 *  只是数据没发出去。
 *  print 是 Lua 的 print 与脚本内错误的去处：宿主把它按"接收数据"一样排版，
 *  于是状态栏的"显示时间"对脚本输出同样有效。
 *
 *  port 交出**当前**这一路的 win_serial_handle（类型 void *，免得这个头把 lua/ext
 *  绑到 Windows 上；lua_serial.c 那边自己转）。必须每次现取，不能缓存返回值：
 *  状态栏的电源开关、拔线重连都会换一个新句柄。串口没开时返回 NULL。
 *
 *  cfg_sync 在脚本改完线路参数（波特率 / 数据位 / 校验 / 停止位）后调用一次，
 *  宿主据此把界面上的下拉、状态栏、RTS/DTR 勾选与驱动里的真值对齐——否则会
 *  出现"状态栏写着 115200、实际跑 9600"。可以留 NULL（控制台宿主不需要）。
 *
 *  wake 是"脚本的 HTTP 请求有结果了，赶紧跑一帧"，**由后台线程调用**，所以必须
 *  线程安全（界面宿主里就是往窗口 PostMessage 一条空消息）。不实现也能跑，只是
 *  结果要等到下一次自然出帧才送到脚本——界面闲着时会拖到鼠标动为止。 */
typedef struct lua_ext_host {
    void *user;                                        /* 宿主自己的上下文（uv_port *） */
    int (*write)(void *user, const char *data, size_t len);
    int (*rts_get)(void *user);                        /* 1 = 置位，0 = 清零，<0 未知 */
    int (*rts_set)(void *user, int on);                /* 返回 0 成功，<0 失败 */
    int (*dtr_get)(void *user);
    int (*dtr_set)(void *user, int on);
    void (*print)(void *user, const char *text, size_t len);
    const char *port_name;                             /* "COM3"，暴露给脚本的 serial.name */
    void *(*port)(void *user);                         /* 当前 win_serial_handle，可为 NULL */
    void (*cfg_sync)(void *user);                      /* 线路参数被脚本改过 */
    void (*wake)(void *user);                          /* 后台线程：叫醒帧循环（可 NULL） */
} lua_ext_host;

typedef struct lua_ext_vm lua_ext_vm;

/* 建一个空虚拟机（标准库 + sys + serial）。host 会被复制一份，调用方不必保活
 * host 结构本身，但 host 里的字符串（port_name）要活到 close。 */
lua_ext_vm *lua_ext_open(const lua_ext_host *host);

/* 关掉虚拟机：所有协程、订阅、缓存随 lua_close 一起释放。可以传 NULL。 */
void lua_ext_close(lua_ext_vm *vm);

/* 编译并执行一段脚本（chunkname 只用于报错，可以是文件名）。
 * 成功返回 true；失败返回 false 并把带行号的消息写进 err。
 * 脚本里的顶层代码立即执行；sys.task 建出来的任务由 lua_ext_pump 推进。
 *
 * now_ms 是宿主此刻的时钟（与 lua_ext_pump 同一个，通常是 GetTickCount64）。
 * 必须传：顶层代码里 sys.task 一建好就跑到第一次挂起，那时算 sys.wait 与
 * sys.request 超时的起点只能是这个值——不传的话 vm 的钟还停在 0，第一次
 * pump 会以为所有超时都已经过期，全都当场醒。 */
bool lua_ext_run(lua_ext_vm *vm, const char *chunkname, const char *src,
                 uint64_t now_ms, char *err, size_t errcap);

/* 每帧调一次：把已经回来的 HTTP 结果搬给脚本、唤醒到期的 sys.wait、跑就绪的
 * 协程/回调。now_ms 是宿主时钟（GetTickCount64），要单调。 */
void lua_ext_pump(lua_ext_vm *vm, uint64_t now_ms);

/* 下一次需要 pump 的时刻（最近的 sys.wait 到期；0 = 没有定时任务）。
 * 宿主拿它排醒：界面静止时帧循环会睡，不排醒 sys.wait 就不会按时回来。
 * 注意 HTTP 请求**不出现在这里**——它什么时候回来无法预约，靠 host.wake。 */
uint64_t lua_ext_next_due(const lua_ext_vm *vm);

/* 串口收到的字节投给虚拟机：发布到 serial/rx。没有订阅者时数据就丢掉
 * （脚本运行时本来就不往日志视图里刷）。 */
void lua_ext_feed_rx(lua_ext_vm *vm, const char *data, size_t len);

/* 最近一次脚本错误（sys.task 回调、定时唤醒里的运行时错误）。空串表示没有。
 * 宿主可以在状态行里显示它，清掉用 lua_ext_clear_error。 */
const char *lua_ext_last_error(const lua_ext_vm *vm);
void lua_ext_clear_error(lua_ext_vm *vm);

#ifdef __cplusplus
}
#endif

#endif /* LUA_EXT_H */
