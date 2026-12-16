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

/* 往 package.path 最前面插入一段搜索路径（分号分段的 `?.lua` / `?\init.lua` 模板，
 * 宿主负责拼成 UTF-8 文本）。插件 VM 用它把 require 指到部署出来的 plugins 目录；
 * 重复调用按宿主给出的顺序由新到旧排列。 */
void lua_ext_add_package_path(lua_ext_vm *vm, const char *entry);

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
 * 协程/回调。now_ms 是宿主时钟（GetTickCount64），要单调。
 *
 * 返回本轮实际 resume 的协程数。宿主在**自己的线程**里跑 pump（终端页就是终端
 * 线程），界面不会因为协程跑了几步而自动重画；拿着这个返回值就能判断"这一轮
 * 确实动了东西"，进而决定要不要叫醒帧循环。返回 0 表示没有任何协程推进。 */
int lua_ext_pump(lua_ext_vm *vm, uint64_t now_ms);

/* 下一次需要 pump 的时刻（最近的 sys.wait 到期；0 = 没有定时任务）。
 * 宿主拿它排醒：界面静止时帧循环会睡，不排醒 sys.wait 就不会按时回来。
 * 注意 HTTP 请求**不出现在这里**——它什么时候回来无法预约，靠 host.wake。 */
uint64_t lua_ext_next_due(const lua_ext_vm *vm);

/* 虚拟机里还有"活的东西"吗：没跑完的协程、在途请求。
 *
 * 用来回答界面上的"这个脚本到底停了没有"：`lua_ext_run` 返回只说明**顶层代码**
 * 跑完了，一个 `sys.task(function() while true do sys.wait(2000) ... end end)`
 * 的脚本会立刻返回，但之后每隔两秒还在打印。只看 run 的返回值的话，界面会
 * 显示"就绪"，用户以为脚本已经停了。
 *
 * **订阅不算**（这是与"后台还在跑"分开的一条语义）：`sys.subscribe` 只是挂一个
 * 回调，没有协程、没有正在执行的函数，脚本本身已经结束了；它更像"留了个耳朵"，
 * 不能因此让终端一直以为命令没跑完。串口页的状态行要区分"有订阅"时自己看
 * `lua_ext_subscribed`。
 *
 * **只能在虚拟机自己的线程里调**（它读的是 lua_State 旁边的任务表，没有加锁）。
 * 宿主若要从别的线程问，自己缓存一份（见 term_vm_alive）。 */
bool lua_ext_alive(const lua_ext_vm *vm);

/* 有没有挂着的订阅（`sys.subscribe`）。与 alive 分开：订阅是"常驻能力"，
 * 不是"脚本还在跑"，界面可以据此显示"监听中"而不是"运行中"。 */
bool lua_ext_subscribed(const lua_ext_vm *vm);

/* 一次收掉所有后台协程、订阅与定时任务（不清主题缓存、不拆 HTTP 客户端）。
 * 返回 true 表示确实收掉了东西（宿主据此决定要不要提示）。
 *
 * 给"停止脚本"用：守卫钩子按指令数触发，对"睡在 sys.wait 里、每次只跑几十条
 * 指令"的脚本要好几秒才响应；这种情况直接丢弃协程才是对的。
 *
 * **只能在虚拟机自己的线程里、且不在 resume 中的时刻调用。** */
bool lua_ext_stop_all(lua_ext_vm *vm);

/* ---- 命令行参数与退出 ---- */

/* 设置 sys.argv（跑脚本前调用）。Lua 下标从 1 起：
 *   sys.argv[1] = 脚本名（用户输入的那一段，不是展开后的绝对路径）
 *   sys.argv[2..] = 参数
 * 顺序与 Python 的 sys.argv 相同，只是下标从 1 开始（Lua 表的惯例）。
 * argc 为 0 时清成空表。只能在虚拟机自己的线程里调。 */
void lua_ext_set_argv(lua_ext_vm *vm, int argc, const char *const *argv);

/* `sys.exit` 的收尾。脚本调过 sys.exit 时 pending 为真——**不管它是从顶层
 * chunk、sys.task 还是订阅回调里调用的**，宿主都要在拿回控制权后处理：
 * 按 message/code 报告，然后 `lua_ext_stop_all` + `lua_ext_clear_exit`。
 *
 * 为什么要宿主收尾而不是在 sys.exit 里直接清干净：Lua 侧只能抛错终止当前
 * 这一段，而 `stop_all` 会释放 registry 引用与协程，**不能在 resume 进行中做**
 * （从订阅回调里 exit 时正处在嵌套 resume 里）。 */
bool lua_ext_exit_pending(const lua_ext_vm *vm);
int lua_ext_exit_code(const lua_ext_vm *vm);
/* sys.exit 传字符串时的错误文本（空串表示退出码模式）。 */
const char *lua_ext_exit_message(const lua_ext_vm *vm);
void lua_ext_clear_exit(lua_ext_vm *vm);

/* 串口收到的字节投给虚拟机：发布到 serial/rx。没有订阅者时数据就丢掉
 * （脚本运行时本来就不往日志视图里刷）。 */
void lua_ext_feed_rx(lua_ext_vm *vm, const char *data, size_t len);

/* 最近一次脚本错误（sys.task 回调、定时唤醒里的运行时错误）。空串表示没有。
 * 宿主可以在状态行里显示它，清掉用 lua_ext_clear_error。 */
const char *lua_ext_last_error(const lua_ext_vm *vm);
void lua_ext_clear_error(lua_ext_vm *vm);

/* 装一个"还能不能继续跑"的守卫：每 count 条 Lua 指令问一次 fn(user)，返回
 * false 就中止当前 chunk（抛 Lua 错误，run / 任务 / 回调都以失败收场）。
 *
 * 用途是**用户要求停下**（终端里的 Ctrl+C）：它不依赖脚本自己合作，死循环
 * `while true do end` 也能在几毫秒内断掉。和 sys.wait 的区别：那是脚本主动
 * 让出，这是外面强行掐断。
 *
 * 契约：
 *   · fn 在**跑脚本的那个线程**里被调用（就是调 run/pump 的线程），不是中断
 *     发起方——所以 fn 里通常只读一个 atomic 标志，不能碰 Lua 状态；
 *   · 同一虚拟机里之后新建的协程（sys.task、订阅回调）自动带上同一个守卫；
 *   · count <= 0 取默认 2000 条指令。装一次就够，重复调用只换回调；
 *   · fn 传 NULL 拆掉守卫（钩子留着，什么也不做）。
 *
 * 开销：每 count 条指令一次函数调用，2000 这个量级在解释器里测不出来。 */
void lua_ext_set_guard(lua_ext_vm *vm, bool (*fn)(void *user), void *user, int count);

#ifdef __cplusplus
}
#endif

#endif /* LUA_EXT_H */
