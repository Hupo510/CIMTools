/* ============================================================================
 *  term_vm.h —— 一条终端的 Lua 执行环境（专用线程 + 输出队列）
 * ----------------------------------------------------------------------------
 *  为什么不直接在界面线程里跑脚本
 *  ------------------------------
 *  `lua_ext_run` 是同步的：脚本里一句 `while true do end` 会把调用它的线程
 *  一直占着。放在界面线程上，表现就是"整个窗口卡死，Ctrl+C 也按不进去"——
 *  按键要等脚本让出控制权才能被处理，而它永远不会让出。
 *
 *  所以每条终端标签配一个**自己的线程**跑虚拟机：
 *
 *      界面线程                          终端线程
 *      ─────────                        ─────────
 *      submit(chunk)  ──── 队列 ────▶    lua_ext_run(chunk)
 *      drain()        ◀─── 缓冲 ────     host.print → 输出缓冲
 *      interrupt()    ──── 停止位 ───▶   守卫钩子抛错，chunk 中断
 *      busy()         ◀─── 状态 ────     跑完置闲
 *
 *  中断靠的是 lua_ext_set_guard 装进去的指令计数钩子：它每 2000 条指令问一次
 *  "还继续吗"，读到停止位就抛 Lua 错误。这是唯一能掐断死循环的办法——脚本
 *  自己不会合作，只能从外面掀桌子。
 *
 *  为什么每条终端一个线程，而不是共用一个
 *  --------------------------------------
 *  ① 虚拟机本身不能跨线程：lua_ext_vm 的契约是"谁建谁用"，两个标签共用就要
 *     把每次调用都塞进同一个线程串行化，等于给自己造一个调度器；
 *  ② 隔离：A 标签里跑死循环，B 标签照样能用（各自的停止位互不影响）。
 *  代价是每个标签一个线程栈（默认 1 MB 虚拟地址，实际提交的只有几页）。
 *  标签数量是"人手开的几个"，不是"成千上万"，这个代价可以接受。
 *
 *  线程约定
 *  --------
 *  create / destroy / busy / submit / interrupt / drain / pending 都可以在任意
 *  线程调用（内部有临界区）；只有 vm 自己的线程碰 lua_State。
 * ==========================================================================*/
#ifndef CIMTOOLS_TERM_VM_H
#define CIMTOOLS_TERM_VM_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct term_vm term_vm;

/* "有新东西可画了，叫醒帧循环"的回调。可以在**终端线程**里被调用，必须线程安全
 * （典型实现是 cui_app_wake，它只是往窗口投一条空消息）。
 *
 * 为什么必须有：界面静止时帧循环睡在消息循环里，只有事件才出帧。终端线程往
 * 输出缓冲里写的东西没人知道，界面就不会重画——脚本里的进度条（sys.write +
 * '\r' 原地重画）于是只在光标闪烁、鼠标移动这些"顺带"的唤醒上跳一下，看着像
 * 一秒才刷新一次。 */
typedef void (*term_vm_wake_fn)(void *user);

/* 建一个执行环境。线程在这里就起好，Lua 状态机则懒建：用户只敲 `ls` 的话
 * 不该付出一个完整 Lua 状态机的内存。 */
term_vm *term_vm_create(void);

/* 注册唤醒回调（任意线程可调，但要在第一条作业之前设好）。
 * 触发时机：输出缓冲收到新字节、脚本推进了协程、作业结束、中断收尾。
 * 会做合并：界面上一次还没被叫醒时不会重复投递，脚本狂打印也不会把消息队列
 * 灌满。回调里不要再调 term_vm 的接口（它可能正持着缓冲锁）。 */
void term_vm_set_waker(term_vm *vm, term_vm_wake_fn fn, void *user);

/* 释放。先置停止位（正在跑的 chunk 会被守卫打断）再 join，所以不会挂住；
 * 在途的脚本不会跑完——终端都关了，它的输出也没地方去。 */
void term_vm_destroy(term_vm *vm);

/* 有脚本在跑（界面用它决定锁不锁输入行）。含排队的作业——submit 到线程取走
 * 之间有一小段窗口，只看"正在跑"会让那一帧误判成空闲。 */
bool term_vm_busy(term_vm *vm);

/* 脚本还没结束：正在跑的 chunk、排队的作业、没跑完的 sys.task。界面用它决定
 * "输入行锁不锁"——`sys.task(function() while true do sys.wait(2000) ... end end)`
 * 这种脚本顶层代码一眨眼就跑完了，busy 立刻变 false，但它显然还没停，这时
 * 再放行输入就是"同时跑两个命令"。
 *
 * 订阅不算（订阅是"留了个耳朵"，脚本本身已经结束），见 term_vm_watching。 */
bool term_vm_alive(term_vm *vm);

/* 有挂着的订阅（sys.subscribe）但脚本已经结束。状态栏用它显示"监听中"，
 * 而不是"就绪"（订阅还活着，串口来数据就会跑回调）。 */
bool term_vm_watching(term_vm *vm);

/* 排队执行一段代码。chunkname 只用于报错（一般是文件名或 "lua"）；argc/argv
 * 是这次运行的 sys.argv（argv[0] 是脚本名，与 Python 的顺序一致，Lua 表下标
 * 从 1 起）。argv 会被深拷贝，调用方不需要保持存活。
 * 队列满（4 条）时返回 false——正常用法里不会发生，它是"用户手比脚本快"的
 * 兜底。排队是 FIFO：终端里连着敲两条，按敲的顺序跑。 */
bool term_vm_submit(term_vm *vm, const char *chunkname, const char *src,
                    int argc, const char *const *argv);

/* 排队运行一条 Python 命令（终端里的 `python` 命令 / 直接输入 .py 文件）。
 * python_exe 是虚拟环境里的 python.exe；args 是传给 python.exe 的参数
 * （args[0] 通常是脚本绝对路径，或 "-m" / "-c"）。内部自动加 `-X utf8 -u`，
 * 并在子进程环境里设置 VIRTUAL_ENV、把 venv\Scripts 加到 PATH 前面、把脚本
 * 根目录加到 PYTHONPATH 前面（`python -m` / `-c` 在任何 cwd 都能导入 script 下
 * 的模块）、设 PYTHONUTF8=1（不改本进程环境）。stdout/stderr 实时流回终端，
 * Ctrl+C 通过 TerminateProcess 中断子进程。
 * 与 Lua 作业共享同一个 FIFO 队列：同一标签里的命令仍按顺序执行。 */
bool term_vm_submit_python(term_vm *vm, const char *python_exe, const char *cwd,
                           int argc, const char *const *args);

/* 请求中断正在跑的 chunk。任意线程可调；没有脚本在跑时是空操作。
 * 返回 true 表示确实有东西被要求停下。
 *
 * 语义是"掐断当下这一段"：正在执行的 chunk 立刻抛错退出；若此刻没有 chunk
 * 在跑，停止位会留给下一次 pump 撞上的后台协程（用户按 Ctrl+C 时脚本可能正
 * 睡在 sys.wait 里）。一次中断只消费一次，别的协程不受影响。 */
bool term_vm_interrupt(term_vm *vm);

/* 取走累积的输出（最多 cap 字节，UTF-8）。返回取走的字节数。
 * 界面线程每帧调一次，把结果喂给 cui_terminal_write。 */
size_t term_vm_drain(term_vm *vm, char *out, size_t cap);

/* 还有输出等着取吗（用来决定这一帧要不要再 drain 一次）。 */
bool term_vm_pending(term_vm *vm);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_TERM_VM_H */
