-- ============================================================================
--  python-call.lua —— Lua 调用 Python（python 模块用法示例）
-- ----------------------------------------------------------------------------
--  演示的接口：
--    python.import(mod)      导入 Python 模块（同一 Lua 虚拟机里缓存复用）
--    python.execute(code)    执行代码；变量留在 Python 的 __main__ 里
--    python.eval(expr)       求值表达式：None→nil，bool/number/string 直接转，
--                            list/dict/tuple/其他对象返回可操作的 Python 对象
--    python.asindx(obj)      obj[key] / obj[key] = v（下标语义）
--    python.asattr(obj)      obj.attr（属性语义）
--    python.asfunc(fn)       把可调用对象包成 Lua 函数，循环里调用更快
--    python.globals() / python.builtins()   字典视图
--
--  前置：先在「设置 → Python 运行环境…」选好 Python DLL，等虚拟环境就绪。
--  用法（在「终端」页输入，提示符后面）：
--      lua examples\python-call.lua
--      lua examples\python-call.lua CIMTools
--
--  注意：
--    * Python 的 print 会经 Lua 的 print 直接显示在终端里；
--    * Python 里 `import lua` 可反向调用当前 Lua 虚拟机（lua.eval / lua.execute）；
--    * 唯一参数是 Lua 表时表示关键字调用：数字键当位置参数、字符串键当关键字，
--      如 `fn{3, b=10}` 等价于 Python 的 `fn(3, b=10)`。
-- ============================================================================

local who = sys.argv[2] or "CIMTools"
print("参数：" .. table.concat(sys.argv, " | "))

print("\n== 1. 运行环境（已自动进入虚拟环境）==")
print("Python 版本：" .. python.eval("__import__('sys').version.split()[0]"))
print("sys.prefix  ：" .. python.eval("__import__('sys').prefix"))
print("sys.executable：" .. python.eval("__import__('sys').executable"))
print("script 目录在 sys.path：" ..
      tostring(python.eval("any(p.endswith('script') for p in __import__('sys').path)")))

print("\n== 2. import 模块与调用 ==")
local math = python.import("math")
print("math.sqrt(2)  = " .. math.sqrt(2))
print("math.floor(3.7) = " .. math.floor(3.7))
print("不存在的属性返回 nil：" .. tostring(math.no_such_attr == nil))

local textwrap = python.import("textwrap")
local wrapped = textwrap.fill("CIMTools 的 Lua 虚拟机可以直接调用 Python 标准库", 18)
print("textwrap.fill：\n" .. wrapped)

print("\n== 3. execute / eval 与 __main__ 全局变量 ==")
local g = python.globals()
g["name"] = who                               -- Lua 值写进 Python 全局变量
python.execute([=[
greeting = "hello " + name
counter = 0
def bump(n=1):
    global counter
    counter += n
    return counter
]=])
print("greeting = " .. python.eval("greeting"))
print("bump()   = " .. python.eval("bump()"))  -- 每次调用从 / 向 Lua 转换
local bump = python.asfunc(python.eval("bump"))
print("bump(5)  = " .. bump(5))                 -- asfunc 闭包直连，适合循环调用
print("counter  = " .. g["counter"])           -- 1 + 5 = 6

print("\n== 4. 列表 / 字典：下标访问与修改 ==")
python.execute("cfg = {'name': 'dev-1', 'ports': [1883, 8883, 9001]}")
local cfg = python.eval("cfg")
print("cfg['name']     = " .. cfg["name"])
print("cfg['ports'][2] = " .. cfg["ports"][2])     -- Python 列表第 2 项（Lua 下标从 1 起）
cfg["ports"][2] = 8884                            -- 直接改 Python 对象
cfg["tls"] = true
print("改完后的 cfg    = " .. tostring(cfg))

local builtins = python.import("builtins")
print("len(cfg['ports']) = " .. builtins.len(cfg["ports"]))

print("\n== 5. 函数包装、关键字参数与运算符 ==")
local add = python.asfunc(python.eval("lambda a, b=1: a + b"))
print("add(3, 4)       = " .. add(3, 4))
print("add{3, b=10}    = " .. add{3, b=10})      -- 表参数：数字键位置、字符串键关键字
print("100 ** 2        = " .. (python.eval("100") ^ 2))

print("\n== 6. Python 的 print 输出到终端 ==")
python.execute("print('来自 Python 的 print：', greeting, '| 1 + 1 =', 1 + 1)")

print("\n== 7. Python 里 import lua 回调当前 Lua 虚拟机 ==")
python.execute([=[
import lua
print("在 Python 里求值 Lua 表达式 6 * 7 =", lua.eval("6 * 7"))
lua.execute("print('这句话由 Python 触发 Lua 打印')")
]=])

print("\n== 8. Python 异常转成 Lua 错误（pcall 捕获）==")
local ok, err = pcall(function() return python.eval("1 / 0") end)
print("成功？" .. tostring(ok))
if not ok then
    print("错误末行：" .. (tostring(err):match("([^\n]+)%s*$") or tostring(err)))
end

print("\n示例结束。")
