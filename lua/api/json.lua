---@meta

---
---JSON 编码 / 解码 / 校验（底层是 [jansson](https://github.com/akheron/jansson)）。
---
---设备侧的协议里 JSON 很常见：一条 MQTT 风格的配置、一个 HTTP 接口的响应、
---写进 flash 的参数表。Lua 表说到底只是"哈希表"而已，JSON 有类型、有数组、有
---null，中间的对应关系必须**定死**，否则出错是静默的（多了个 `{}`、丢了 `null`，
---两边都以为自己是对的）。
---
---```lua
---local cfg = json.decode(rx)                    -- 字符串 → 表
---sys.publish("serial/tx", json.encode(cfg))     -- 表 → 字符串
---sys.publish("serial/tx", json.encode(cfg, 2))  -- 缩进 2 格，好读
---```
---
---## 类型怎么对
---
---| Lua | JSON | 说明 |
---| --- | --- | --- |
---| integer | 整数 | 64 位，两头到 `±2^63` |
---| float | 实数 | 与整数分开：`1.0` 编码成 `1.0`，不会变成 `1` |
---| string | 字符串 | **必须是合法 UTF-8**，编码前校验，坏字节报位置 |
---| boolean | true / false | |
---| `json.null` | null | 一只 lightuserdata 哨兵，见下 |
---| 表（键 1..n 连续） | 数组 | |
---| 表（其它） | 对象 | 键按 `tostring` 转成字符串 |
---| 空表 `{}` | **对象** | 要空数组用 `json.array({})` 标记 |
---
---## 六个必须知道的取舍
---
---1. **空表的歧义**。`{}` 既可能是空对象也可能是空数组，Lua 表本身没这个信息。
---   默认按对象编码（`{name=1}` 才是常见写法）；要空数组写 `json.array({})`，
---   要空对象写 `json.object({})`。标记打在表上，之后 `encode` 一直有效。
---2. **null 不是 nil**。`t.a = nil` 在 Lua 里等于"没有 a 这个键"，拿 nil 当 null
---   会让 `{"a":null}` 解码再编码变成 `{}`。所以 null 解码成 `json.null` 这个
---   哨兵值：`t.a == json.null`、`json.isnull(t.a)`。**不要**把它当普通值参与运算。
---3. **NaN / Inf 直接报错**。它们不是合法 JSON，dump 出来是 `nan` / `inf`，
---   对面按标准解析必炸。宁可在 encode 时就报错。
---4. **字符串必须是合法 UTF-8**。串口收到的二进制（hex 帧、GBK 日志）不能直接塞
---   进去，先 `b:base64()` 或 `b:hex()`。字符串里的 `\0` 是例外：编码成 `\u0000`，
---   解码时带 `allow_nul = true` 才收。
---5. **自引用的表**会一直递归，靠深度上限截住（默认 100 层，`depth` 可调），错误里
---   会说"可能是表自己引用自己"。
---6. **键必须是字符串或数字**。`{[1]=x}` 和 `{x}` 在 Lua 里是同一张表，所以数字键
---   按 `tostring` 转字符串；但 `1` 和 `"1"` 同时存在（编码后撞成同一个键）时报错，
---   不静默丢一个。
---
---## 选项
---
---`encode` / `decode` / `valid` 的第二个参数都可以是**表**；`encode` 还接受一个
---数字（= `indent`）：
---
---```lua
---json.encode(v, 2)                       -- 等价于 {indent = 2}
---json.encode(v, {indent = 2, sort = true})
---json.decode(s, {any = true})
---```
---
---| 键 | 用于 | 默认 | 含义 |
---| --- | --- | --- | --- |
---| `indent` | encode | 0 | 缩进格数（0..31，0 = 单行紧凑）；`true` 当 2 |
---| `sort` | encode | false | 对象键排字典序，输出稳定（写文件、算哈希时用） |
---| `ascii` | encode | false | 非 ASCII 转成 `\uXXXX`，给只吃 ASCII 的老设备 |
---| `escape_slash` | encode | false | `/` 也转成 `\/` |
---| `precision` | encode | 库默认 | 实数有效位数（1..31）。默认 17 位能原样往返 |
---| `depth` | 两者 | 100 | 嵌套上限 |
---| `any` | decode / valid | false | 允许顶层是标量（`42`、`"abc"`、`null`） |
---| `eof` | decode / valid | **true** | 整段必须恰好是一个值；`false` 时忽略尾随垃圾 |
---| `duplicates` | decode / valid | **true** | 允许重复键（后值胜）；`false` 时报错 |
---| `allow_nul` | decode / valid | false | 允许字符串里有 `\0`（`\u0000`） |
---
---## 失败长什么样
---
---编码错误会带上**出错位置**（`$.list[2].temp`）和原因；解码错误带**行号与列号**。
---两者都是 `error()`，用 `pcall` 接：
---
---```lua
---local ok, err = pcall(json.decode, rx)
---if not ok then print("JSON 坏了：" .. err) end
---```
---
---## 线程
---
---和别的模块一样只在界面线程跑，不用加锁；一次编解码的开销在几十微秒量级
---（几百字节的报文），放进 `sys.task` 里批量处理不会卡界面。
---
---@class json
json = {}

---
---JSON 的 `null`。
---
---一只 lightuserdata 哨兵：不是 nil（表里存不住），也不是表（会被编码成 `{}`）。
---判断用 `v == json.null` 或 `json.isnull(v)`。
---
---@type lightuserdata
json.null = nil

-- ===========================================================================
--  模块函数
-- ===========================================================================

---
---把 Lua 值编码成 JSON 文本。
---
---`opts` 可以是表，也可以直接给缩进格数：`json.encode(v, 2)`。
---顶层可以是任何值（包括标量），不受 `decode` 那边 `any` 的限制。
---
---```lua
---json.encode({name = "温度", v = 23.5})
----- > {"name":"温度","v":23.5}
---
---json.encode({1, 2, 3})
----- > [1,2,3]
---
---json.encode({}, {sort = true, indent = 2})
----- > {}
---```
---
---@param v any
---@param opts? integer|json.encode.opts
---@return string
---@overload fun(v: any, indent: integer): string
function json.encode(v, opts) end

---@class json.encode.opts
---@field indent? integer|boolean 缩进格数（0..31）；`true` 当 2
---@field sort? boolean 键排序
---@field ascii? boolean 非 ASCII 转 `\uXXXX`
---@field escape_slash? boolean `/` 转 `\/`
---@field precision? integer 实数有效位数 1..31
---@field depth? integer 嵌套上限，默认 100

---
---把 JSON 文本解成 Lua 值。
---
---顶层默认必须是对象或数组（`{"a":1}` / `[1,2]`）；要解 `42`、`"abc"`、`null`
---这类标量得给 `any = true`。整段必须恰好是一个值，尾随垃圾会报错——除非
---`eof = false`（读"一行一个 JSON"的日志时有用）。
---
---```lua
---local t = json.decode('{"a":1,"b":[2,3]}')
---local n = json.decode("42", {any = true})       --> 42
---local z = json.decode("null", {any = true})     --> json.null
---```
---
---@param s string
---@param opts? json.decode.opts
---@return any
function json.decode(s, opts) end

---@class json.decode.opts
---@field any? boolean 允许顶层是标量，默认 false
---@field eof? boolean 整段必须恰好是一个值，默认 true
---@field duplicates? boolean 允许重复键（后值胜），默认 true
---@field allow_nul? boolean 允许字符串里有 `\0`，默认 false
---@field depth? integer 嵌套上限，默认 100

---
---判断一段文本是不是合法 JSON。**不建表**，只解析一遍，所以比
---`pcall(json.decode, s)` 便宜，也不会因为解出来的表太大而占内存。
---
---选项与 `decode` 相同（`any` / `eof` / `duplicates` / `allow_nul`）。
---
---```lua
---json.valid('{"a":1}')            --> true
---json.valid('{"a":1} x')          --> false（尾随垃圾）
---json.valid('{"a":1} x', {eof = false}) --> true
---```
---
---@param s string
---@param opts? json.decode.opts
---@return boolean
function json.valid(s, opts) end

---
---判断一个值是不是 `json.null`。等价于 `v == json.null`，读起来清楚些。
---
---@param v any
---@return boolean
function json.isnull(v) end

---
---把表标记成"这是数组"，返回同一张表。
---
---只对**空表**和"键不是 1..n 连续"的表有意义：非空的连续整数键表本来就按数组
---编码。标记记在模块内部的弱键表里，**不改表的元表**，所以不会和用户自己的
---`__index` 打架；表被回收时标记一起消失。
---
---```lua
---json.encode(json.array({}))          --> []
---json.encode({})                      --> {}
---json.encode(json.array({[10] = 1}))  --> 报错：标记成数组但键不连续
---```
---
---@generic T: table
---@param t T
---@return T
function json.array(t) end

---
---把表标记成"这是对象"（空表的默认行为，一般不用显式调用，写出来是为了对称）。
---
---@generic T: table
---@param t T
---@return T
function json.object(t) end

return json
