---@meta

---
---正则匹配（底层是 [PCRE2](https://github.com/PCRE2Project/pcre2)）。
---
---脚本要处理的往往是设备日志、协议应答、AT 命令回显这类文本，Lua 自带的模式
---（`string.find` / `match` / `gmatch` / `gsub`）只有 `%d`、`%a`、`-` 这点家当：
---没有 `\d`、没有 `(?<name>…)`、没有环视、没有 `\p{Han}`，写个"抓 `key=value`
---里 value 且跳过注释行"就得绕半天。`regex` 把这些补齐，其余习惯尽量贴着标准库。
---
---```lua
---local re = regex.new("(?<k>\\w+)=(?<v>\\d+)")   -- 编译一次
---local k, v = re:match("temp=25 humi=60")       --> "temp", "25"
---print(re:test("temp=25"))                      --> true
---sys.publish("serial/tx", re:gsub("temp=25", "${k}: ${v}"))
---```
---
---## 两种用法
---
---* **反复用同一条模式** → `regex.new(pat, opts)` 得到对象，之后 `re:find(s)`。
---  编译（解析 + 生成字节码）比一次匹配贵一个数量级，日志里逐行匹配必须走这条。
---* **只用一次** → `regex.find(s, pat, opts)` 这类模块函数，内部照样编译，但对象
---  挂在 Lua 栈上等 GC 回收，用完就扔，不用自己管。
---
---## 返回值（与 Lua 标准库对齐）
---
---| 方法 | 返回 |
---| --- | --- |
---| `find` | `起, 止, 捕获…`，**字节**偏移、1 起、含两端；没匹配 `nil` |
---| `match` | `捕获…`；没有捕获组时返回整个匹配；没匹配 `nil` |
---| `test` | `true` / `false` |
---| `gmatch` | 迭代器，每次 `捕获…`（无捕获时是整个匹配） |
---| `findall` | 表：无捕获 = 一维字符串表，有捕获 = 二维表（每行一组） |
---| `gsub` | `新串, 替换次数` |
---| `split` | 表（**空匹配不切**，不会在每两个字符之间插空串） |
---
---没参与匹配的捕获组返回 **nil**（不是空串）：`(a)|(b)` 里没走到的那个分支就该
---是 nil，跟 `string.match` 一致。
---
---## 选项
---
---第二个参数可以是**简写串**（一个字母一个开关）或**表**：
---
---| 简写 | 表 | 含义 |
---| --- | --- | --- |
---| `i` | `caseless` | 忽略大小写 |
---| `m` | `multiline` | `^` `$` 按行首行尾算 |
---| `s` | `dotall` | `.` 也匹配换行 |
---| `x` | `extended` | 忽略模式里的空白与 `#` 注释（模式可以排版） |
---| `U` | `ungreedy` | `*` `+` 默认非贪婪 |
---| `A` | `anchored` | 只在起点匹配 |
---| `L` | `literal` | 模式按字面量处理，不做正则解释（`literal` 只与 `i`/`A` 共存） |
---| `b` | `utf = false` | **按字节**匹配，关掉 UTF 模式（二进制协议、GBK 日志） |
---
---还有三个上限，默认值适合界面线程，一般不用动：
---
---| 键 | 默认 | 范围 | 说明 |
---| --- | --- | --- | --- |
---| `match_limit` | 1000000 | 1000..1e8 | 一次匹配最多走多少步 |
---| `depth_limit` | 500 | 10..1e5 | 回溯深度 |
---| `heap_limit` | 4096 | 64..1048576 | 回溯栈上限（KiB） |
---
---超限报"匹配超过上限（模式可能有灾难性回溯）"，而不是让界面假死几十秒。
---`(a+)+$` 这种写坏的模式就该被挡住。
---
---其余可用的表开关：`dupnames`、`dollar_endonly`、`no_auto_capture`。
---
---## 三个必须知道的细节
---
---1. **默认是 UTF-8 模式**。这时偏移按**字节**给（和 Lua 标准库一致），但绝不
---   落在多字节字符中间；主题里混着坏字节也不报错——坏字节被当成边界，两侧
---   各自匹配（`PCRE2_MATCH_INVALID_UTF`）。要纯按字节处理就 `utf = false`。
---2. **`\C` 被禁掉**。它能匹配"半个字符"，会让偏移落在 UTF-8 字符中间，后面
---   切片全错。
---3. **别在 gsub 的回调里用同一只对象做匹配**。对象内部复用 ovector，嵌套使用
---   会覆盖外层的捕获。真要这么干，在回调里另外 `regex.new` 一只。

---@class regex
local regex = {}

---
---编译一条模式，返回可复用的对象。
---
---`regex.compile` 是它的别名。
---
---```lua
---local re = regex.new("\\d+")           -- 默认 UTF-8
---local re2 = regex.new("^AT", "i")      -- 简写选项
---local re3 = regex.new("[\\x80-\\xFF]+", {utf = false})   -- 按字节
---```
---
---@param pat string 模式，最长 8192 字节；空串、括号嵌套超过 64 层会报错
---@param opts? string|regex.opts 简写串（`imsxUALb`）或表
---@return regex
function regex.new(pat, opts) end

---@class regex.opts
---@field caseless? boolean 忽略大小写
---@field multiline? boolean `^` `$` 按行算
---@field dotall? boolean `.` 匹配换行
---@field extended? boolean 忽略模式里的空白与 `#` 注释
---@field ungreedy? boolean `*` `+` 默认非贪婪
---@field anchored? boolean 只从起点匹配
---@field literal? boolean 按字面量处理（只与 caseless / anchored 共存）
---@field dupnames? boolean 允许重名捕获组
---@field dollar_endonly? boolean `$` 只匹配串尾（不匹配末尾换行前）
---@field no_auto_capture? boolean `(...)` 不再自动捕获
---@field utf? boolean 默认 true；false = 按字节匹配
---@field match_limit? integer 1000..1e8，默认 1e6
---@field depth_limit? integer 10..1e5，默认 500
---@field heap_limit? integer 64..1048576（KiB），默认 4096

---
---判断一个值是不是 `regex` 对象。
---
---@param v any
---@return boolean
function regex.is(v) end

-- ===========================================================================
--  一次性用法（内部编译，用完交给 GC）
-- ===========================================================================

---
---查找匹配位置，返回 `起, 止, 捕获…`（字节偏移，1 起、含两端）。
---
---第三个参数是 `init`（数字，1 基，负数从尾部算）或 `opts`（表/简写串）——
---按类型区分，所以两种都能省。
---
---```lua
---regex.find("v=1.2.3", "(\\d+)\\.(\\d+)")   --> 3, 5, "1", "2"
---regex.find("v=1.2.3", "\\d+", 4)           --> 5, 5, "2"（从第 4 字节起找）
---```
---
---@param s string
---@param pat string
---@param init_or_opts? integer|string|regex.opts
---@return integer? start
---@return integer? stop
---@return any ... 捕获
function regex.find(s, pat, init_or_opts) end

---
---取值，返回 `捕获…`；没有捕获组时返回整个匹配。没匹配返回 `nil`。
---
---@param s string
---@param pat string
---@param init_or_opts? integer|string|regex.opts
---@return any ...
function regex.match(s, pat, init_or_opts) end

---
---只判断能不能匹配上。比 `find` 少一次压返回值，循环里筛行用它。
---
---@param s string
---@param pat string
---@param init_or_opts? integer|string|regex.opts
---@return boolean
function regex.test(s, pat, init_or_opts) end

---
---迭代所有匹配，用法同 `string.gmatch`。
---
---```lua
---for k, v in regex.gmatch(line, "(\\w+)=(\\d+)") do print(k, v) end
---```
---
---@param s string
---@param pat string
---@param init_or_opts? integer|string|regex.opts
---@return fun(): any ...
function regex.gmatch(s, pat, init_or_opts) end

---
---替换，返回 `新串, 替换次数`。
---
---`repl` 可以是：
---
---* **字符串** —— `$0` 整个匹配、`$1`..`$99` 捕获、`${name}` 命名捕获、`$$` 一个 `$`。
---  **不解释 `\n` 这类 C 转义**（那是 Lua 字符串自己的事，先写好再传进来）。
---* **函数** —— 参数是捕获（无捕获时是整个匹配），返回替换文本；返回 `nil` / `false`
---  表示保留原文。
---* **表** —— 用**第一个捕获**（无捕获时是整个匹配）当键查表，查不到保留原文。
---
---第 4 个参数 `n` 限制最多替换几次（默认全部）。
---
---```lua
---regex.gsub("a1 b2", "(\\w)(\\d)", "$2$1")        --> "1a 2b", 2
---regex.gsub("a1 b2", "\\d", function(d) return "<"..d..">" end)
---regex.gsub("a1 b2", "\\w+", {a1 = "X"})           -- 按整段查表
---```
---
---@param s string
---@param pat string
---@param repl string|fun(...):string?|table
---@param n_or_opts? integer|string|regex.opts 最多替换几次；也可以直接给 opts
---@param opts? string|regex.opts
---@return string
---@return integer count
function regex.gsub(s, pat, repl, n_or_opts, opts) end

---
---按匹配切段，返回表（最后一段总是"剩下的全部"，可能是空串）。
---
---**空匹配不切**：否则 `split("abc", "")` 会切出 `a,b,c` 甚至每两个字符之间一个
---空串，谁都不想要那个结果。
---
---```lua
---regex.split("a, b ,c", "\\s*,\\s*")   --> {"a","b","c"}
---```
---
---@param s string
---@param pat string
---@param init_or_opts? integer|string|regex.opts
---@return string[]
function regex.split(s, pat, init_or_opts) end

---
---把一段普通文本转成"只匹配它自己"的模式：非字母数字的字节前加反斜杠
---（含空格和 `#`，所以放进 `extended` 模式里也安全）。
---
---```lua
---regex.test("a.b", regex.escape("a.b"))   --> true
---regex.test("axb", regex.escape("a.b"))   --> false
---```
---
---@param s string
---@return string
function regex.escape(s) end

-- ===========================================================================
--  对象方法
-- ===========================================================================

---
---查找匹配位置，返回 `起, 止, 捕获…`。没匹配返回 `nil`。
---
---`init` 是 1 基字节偏移，负数从尾部算；省略 = 从开头。
---
---@param s string
---@param init? integer
---@return integer? start
---@return integer? stop
---@return any ... 捕获
function regex:find(s, init) end

---
---取值，返回 `捕获…`；没有捕获组时返回整个匹配。没匹配返回 `nil`。
---
---@param s string
---@param init? integer
---@return any ...
function regex:match(s, init) end

---
---只判断能不能匹配上。
---
---@param s string
---@param init? integer
---@return boolean
function regex:test(s, init) end

---
---迭代所有匹配（`for ... in re:gmatch(s) do`），每次返回 `捕获…`。
---
---@param s string
---@param init? integer
---@return fun(): any ...
function regex:gmatch(s, init) end

---
---一次拿全所有匹配：无捕获组时是一维字符串表，有捕获组时是二维表（每行一组，
---顺序与 `$1` 一致）。
---
---```lua
---local rows = regex.new("(\\w+)=(\\d+)"):findall("a=1 b=2")
----- > {{"a","1"}, {"b","2"}}
---```
---
---@param s string
---@param init? integer
---@return table
function regex:findall(s, init) end

---
---替换，返回 `新串, 替换次数`。`repl` 的语法见 `regex.gsub`。
---
---@param s string
---@param repl string|fun(...):string?|table
---@param n? integer 最多替换几次，默认全部
---@return string
---@return integer count
function regex:gsub(s, repl, n) end

---
---按匹配切段，返回表。空匹配不切。
---
---@param s string
---@param init? integer
---@return string[]
function regex:split(s, init) end

---
---命名分组表：名字 → 组号（1 起，和 `$1` 的下标一致）。
---
---```lua
---local g = regex.new("(?<year>\\d{4})-(?<mon>\\d{2})"):groups()
----- > {year = 1, mon = 2}
---```
---
---@return table<string, integer>
function regex:groups() end

---
---捕获组个数（不含整个匹配）。
---
---@return integer
function regex:groupcount() end

---
---当初编译用的模式原文。
---
---@return string
function regex:source() end

return regex
