---@meta

---
---Lua 调用内嵌 Python（CPython 稳定 ABI，动态加载所选 Python DLL）。
---
---在「设置 → Python 运行环境…」选择 `python3XX.dll` 后，程序会在
---`%LOCALAPPDATA%\CIMTools\script\.venv\<版本>\` 创建并准备该版本的虚拟环境
---（`python -m venv`，自动安装 pip）；首次初始化 Python 时自动进入该环境：
---`sys.prefix` / `sys.executable` 指向虚拟环境，`site-packages` 与脚本根目录
---`%LOCALAPPDATA%\CIMTools\script` 都会加入 `sys.path`。Python 的
---stdout/stderr 会路由到当前 Lua 宿主的 print 通道。
---
---```lua
---local os = python.import("os")
---print(os.path.join("a", "b"))            -- a\b
---python.execute("x = 6 * 7")
---print(python.eval("x"))                  -- 42
---local arr = python.asindx(python.eval("[10, 20, 30]"))
---print(arr[2])                            -- 20
---local add = python.asfunc(python.eval("lambda a, b: a + b"))
---print(add(3, 4))                         -- 7
---```
---
---Python 侧可以 `import lua` 回调当前正在调用它的 Lua 虚拟机：
---```python
---import lua
---print(lua.eval("1 + 2"))
---lua.execute("print('from python')")
---```
---
---注意：同一进程内第一次使用 Python 时初始化解释器；初始化后再在设置里切换
---Python DLL 需重启程序才生效（终端里的 `python` 命令直接启动虚拟环境解释器，
---即时跟随新选择）。
---

---执行一段 Python 语句；失败时抛 Lua 错误（错误文本包含 Python traceback）。
---@param code string
function python.execute(code) end

---求值一个 Python 表达式并转换为 Lua 值（None→nil、bool/number/string 直接转换，
---list/dict/tuple/其他对象返回可索引/可调用的 Python 对象包装）。
---@param expr string
---@return any
function python.eval(expr) end

---导入 Python 模块；返回模块对象包装（按 Lua 虚拟机缓存，重复导入复用同一对象）。
---@param name string
---@return table
function python.import(name) end

---返回带索引访问语义的 Python 对象副本：`obj[k]` 走 `__getitem__`，也支持 `obj[k] = v`。
---@param obj any
---@return any
function python.asindx(obj) end

---返回按属性访问语义的 Python 对象副本（默认对非容器对象即为属性语义）。
---@param obj any
---@return any
function python.asattr(obj) end

---把可调用 Python 对象转换为 Lua 函数闭包（避免每次调用重复属性查找）。
---@param obj any
---@return fun(...): any
function python.asfunc(obj) end

---返回当前 Python 局部变量字典包装。
---@return table
function python.locals() end

---返回当前 Python 全局变量字典包装。
---@return table
function python.globals() end

---返回 Python 内建名字字典包装。
---@return table
function python.builtins() end
