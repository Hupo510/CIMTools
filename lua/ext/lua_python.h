/* ============================================================================
 *  lua/ext/lua_python.h —— Lua 调用 Python 的桥
 * ----------------------------------------------------------------------------
 *  从 D:\Hupo\NoteSerial\luaiup\luapython.c 移植并按 CIMTools 的多虚拟机 /
 *  多线程环境重写。原来那份把 Python 解释器、lua 回调模块和单个 lua_State
 *  绑成全局唯一一份，适合 IUP 单状态机；这里每个 Lua 虚拟机都会挂一个
 *  `python` 模块，共享同一个 CPython 解释器，但 Python 侧 `import lua` 的
 *  回调通过线程局部的"当前 Lua 状态"路由到调用方，支持嵌套与多 VM 并发。
 *
 *  使用方式（Lua 侧）：
 *      local os = python.import("os")
 *      local path = os.path.join("a", "b")
 *      python.execute("x = 1 + 2")
 *      local v = python.eval("x * 10")
 *      local arr = python.asindx(python.eval("[10, 20, 30]"))
 *      local f = python.asfunc(python.eval("lambda a, b: a + b"))
 *      local d = python.import("math").sqrt(2)
 *  Python 侧：
 *      import lua
 *      lua.execute("...")
 *      lua.eval("...")
 *
 *  运行环境由 src/python_env.c 管理：选中 Python DLL 后按版本在
 *  %LOCALAPPDATA%\CIMTools\script\.venv\<版本>\ 建 venv；首次初始化时自动把
 *  venv 的 site-packages 与脚本根目录加入 sys.path，并设置 sys.prefix /
 *  VIRTUAL_ENV / PATH，使内嵌解释器"进入"该虚拟环境。
 * ==========================================================================*/
#ifndef LUA_PYTHON_H
#define LUA_PYTHON_H

#include "lua_ext.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 在 lua_ext_open 里给每个虚拟机注册 `python` 模块（不加载 Python DLL，首次调用
 * 时才懒初始化；可在主线程通过 lex_python_prewarm 提前完成初始化）。 */
void lex_python_register(lua_ext_vm *vm);

/* 提前初始化 Python 运行时（界面线程调用，保证初始化与最终化在同一线程）。
 * 成功返回 true；未配置 DLL / DLL 加载失败 / 初始化失败返回 false 并写 err。
 * 已初始化时立即返回 true。配置切换 DLL 后需重启进程才切换已加载的运行时。 */
bool lex_python_prewarm(char *err, size_t errcap);

/* 虚拟环境创建/补齐后刷新 sys.path（执行 site.addsitedir 处理 .pth）。 */
void lex_python_refresh_paths(void);

/* 所有 Lua 虚拟机销毁之后调用：释放 Python 解释器与 DLL。 */
void lex_python_shutdown(void);

bool lex_python_initialized(void);
const char *lex_python_runtime_version(void); /* 如 "3.14.0 ..."，未加载返回 "" */
const char *lex_python_runtime_dll(void);     /* 已加载 DLL 路径，未加载返回 "" */

#ifdef __cplusplus
}
#endif

#endif /* LUA_PYTHON_H */
