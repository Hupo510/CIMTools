---@meta

---
---可写字节缓冲 + 二进制打包 / 解包 + hex / base64。
---
---串口脚本里最常干的两件事是"把几个数拼成一帧发出去"和"把收到的一帧拆成几个数"。
---Lua 自带的 `string.pack` / `string.unpack` 只能对**不可变字符串**操作，每拼一次就
---复制一次；`bytes` 给的是**一只可增长的缓冲**：`write` / `pack` 往里追加，`unpack`
---直接在字节上读，中间不产生临时字符串。
---
---## 两个入口
---
---```lua
---local b = bytes.new()          -- 可变缓冲，适合反复拼接、解帧
---b:pack(">H", 0xAA55)           -- 追加，返回自己，可以链式写
---b:write(0x01, "AT\r\n", {0, 2})
---sys.publish("serial/tx", b:str())
---
---local s = bytes.pack(">HHI", 0xAA55, 2, 100)   -- 一次性组帧，直接得字符串
---```
---
---## 什么时候用它、什么时候用 string.pack
---
---Lua 5.3+ 自带的 `string.pack` / `string.unpack` 已经能做定长打包，两者分工如下
---（数字是本机实测，300k 次取平均）：
---
---| 场景 | 用哪个 | 实测 |
---| --- | --- | --- |
---| 格式固定、一次拼好就发 | 都行 | `bytes.pack` 0.083 µs，`string.pack` 0.110 µs |
---| 往一帧里逐段追加 | **bytes** | 拼 8 KB：153 µs 对 929 µs（字符串每步全量复制） |
---| 流式解帧（数据不够先别报错） | **bytes** | `partial` + `pos` + `drop`，`string.unpack` 只能抛错 |
---| 单独解一次字符串 | string.unpack 略快 | 0.085 对 0.153 µs/帧 |
---| hex / base64 | **bytes** | 标准库没有；16 字节：0.41 µs 对手写 4.6 µs |
---
---一句话：**只在"要一只能改的缓冲"时才需要 bytes**。一次性的打包两种都行，
---别为了统一把简单的事绕远。
---
---## 一条重要约定：数字是"重复次数"
---
---除 `A` 之外，格式码后面跟的数字表示**重复几遍**，不是 `string.pack` 里的"字节数"：
---
---```lua
---bytes.pack(">I3", 1, 2, 3)     -- 3 个 uint32 = 12 字节（不是 3 字节的整数）
---bytes.pack(">IIII", 1, 2, 3, 4) -- 同上
---bytes.pack(">A10", "abc")     -- 这个 10 才是字节数：定长 10，补 0
---```
---
---固定宽度靠字母本身：`b`/`c`=1、`h`/`H`=2、`i`/`I`=4、`j`/`J`=8、`f`=4、`d`=8。
---
---## 内存与线程
---
---* 缓冲内的内存块**只增不减**：`clear()` / `drop()` 只改长度，容量留给下一帧。
---  真的有内存压力时把对象丢掉让 GC 回收即可（`__gc` 会还回去）。
---* 分配走 Lua 自己的分配器，所以算在虚拟机的内存账上；`b:reserve(n)` 可以先把
---  容量要够，之后连续 `write` 不再触发重新分配。
---* 和 `sys` / `serial` 一样是**每个串口一个虚拟机**、只在界面线程执行，不需要加锁。
---
---@class bytes
bytes = {}

-- ===========================================================================
--  模块函数
-- ===========================================================================

---
---造一只新的缓冲。
---
---`init` 的三种含义：
---  * `nil` / 省略 —— 空的，**不分配内存**（第一次 write 才分配 64 字节起）；
---  * 数字 —— 预留这么多字节的容量（长度为 0）；
---  * 字符串 —— 用它初始化内容；
---  * 另一只 bytes —— 复制一份内容。
---
---@param init? integer|string|bytes
---@return bytes
---@overload fun(): bytes
function bytes.new(init) end

---
---把十六进制文本解成 bytes。
---
---宽松但**不猜**：分隔符随便用（空格、逗号、冒号、`-`、`_`、换行都行），可以写
---`0x` 前缀，大小写混写也行。出现非法字符或**奇数个十六进制位**会报错并指出位置
---——不会像老实现那样静默丢掉解析不了的部分。
---
---```lua
---bytes.fromhex("AA 55 01").hex()      --> "aa5501"
---bytes.fromhex("0xAA,0x55").hex()    --> "aa55"
---```
---
---@param s string
---@return bytes
function bytes.fromhex(s) end

---
---把 base64 文本解成 bytes。标准字母表与 URL-safe 字母表都认（`+/` 与 `-_`），
---空白（含换行，比如 PEM 那种折行）跳过，结尾的 `=` 可以有也可以没有。
---
---@param s string
---@return bytes
function bytes.frombase64(s) end

---
---按格式把参数打包成**字符串**（不需要缓冲对象时用它，等价于
---`bytes.new():pack(...):str()`，但少一次中间对象）。
---
---@param fmt string 格式串，见文件头的格式码表
---@param ... integer|number|string 按格式逐个对应
---@return string
function bytes.pack(fmt, ...) end

---
---按格式把字符串拆开。
---
---返回 `值…, 下一个位置`（和 Lua 5.3+ 的 `string.unpack` 一致）。`pos` 是 1 基的
---起始位置，默认 1，负数表示从尾部算。
---
---数据不够时**抛错**；想让"还没收全"这种情况安静地返回，用第 4 个参数 `partial`：
---此时返回 `nil, 这一项缺多少字节`，不抛错。
---
---```lua
---local a, b, pos = bytes.unpack("\0\x01\x02\x03", ">HH")
---local v, need = bytes.unpack("\xAA", ">HH", 1, true)   --> nil, 4
---```
---
---@param s string
---@param fmt string
---@param pos? integer 1 基起点，默认 1；负数从尾部算
---@param partial? boolean `true` = 数据不够时返回 `nil, 缺的字节数`，不抛错
---@return any ... 解出来的值，最后一个是下一个位置
function bytes.unpack(s, fmt, pos, partial) end

---
---判断一个值是不是 bytes 对象。
---
---@param v any
---@return boolean
function bytes.is(v) end

-- ===========================================================================
--  对象方法
-- ===========================================================================

---
---追加内容，返回自己（可以链式写）。
---
---每一段可以是：
---  * **整数** 0..255 —— 追加一个字节；
---  * **字符串** —— 原样按字节追加，二进制安全（可以含 `\0`）；
---  * **另一只 bytes** —— 追加它的内容（`b:write(b)` 自己追加自己也是对的）；
---  * **表** —— 当字节数组，按 `1..n` 顺序追加，元素同样允许是上面这几种，
---    最多嵌套 8 层。
---
---```lua
---b:write("AT\r\n"):write(0x1A):write{0xAA, 0x55, "end"}
---```
---
---@param ... integer|string|bytes|table
---@return bytes self
function bytes:write(...) end

---
---编码成十六进制字符串。
---
---`opt` 的三种写法：
---  * 省略 —— 小写、无分隔：`"aa55"`
---  * `true` / `false` —— 是否大写
---  * 字符串 —— 用这个字符串当分隔符：`b:hex(" ")` → `"aa 55"`
---  * 表 —— `{upper = boolean, sep = string, width = integer}`，`width` 是每行
---    多少个字节，到点换行（换行优先于分隔符），适合"每行 16 字节"那种排版
---
---@param opt? boolean|string|{upper:boolean?, sep:string?, width:integer?}
---@return string
function bytes:hex(opt) end

---
---编码成 base64 字符串。
---
---`urlsafe` 为真时用 URL 安全字母表（`-_`）并且**不加 `=` 补位**。
---
---@param urlsafe? boolean
---@return string
function bytes:base64(urlsafe) end

---
---取内容，返回标准 Lua 字符串（二进制安全）。这是把 bytes 交给
---`sys.publish("serial/tx", …)` 的标准做法。
---
---@return string
function bytes:str() end

---
---当前长度（字节数）。也可以直接写 `#b`。
---
---@return integer
function bytes:len() end

---
---当前申请到的容量。正常脚本用不到，调试扩容行为时才看它。
---
---@return integer
function bytes:cap() end

---
---先把容量要到 `n` 字节。之后连续 `write` 到 `n` 之前都不会再重新分配。
---
---@param n integer
---@return bytes self
function bytes:reserve(n) end

---
---长度清零，**容量留着**（下一帧接着用，不还给系统）。
---
---@return bytes self
function bytes:clear() end

---
---丢掉开头的 `n` 个字节，剩下往前挪。
---
---流式解帧的标准动作：`unpack` 出一帧之后把已经消费掉的前缀丢掉。比
---`buf = bytes.new(buf:slice(pos))` 少一次分配。`n` 超过长度时就清空。
---
---@param n integer
---@return bytes self
function bytes:drop(n) end

---
---取一段，返回**字符串**（不是 bytes），位置规则同 `string.sub`：
---1 基、负数从尾部算、`j` 可以省略、`i > j` 返回空串。
---
---```lua
---local b = bytes.new("hello")
---b:slice(2, 4)   --> "ell"
---b:slice(-3)     --> "llo"
---```
---
---@param i? integer 默认 1
---@param j? integer 默认 -1（到结尾）
---@return string
function bytes:slice(i, j) end

---
---取字节值（0..255），行为同 `string.byte`；也可以直接写 `b[i]`。
---
---@param i? integer 默认 1
---@param j? integer 默认等于 `i`
---@return integer ...
function bytes:byte(i, j) end

---
---写一个字节，等价于 `b[i] = v`。`i` 必须在 `1..#b` 之内（不能在末尾自动扩展）。
---
---@param i integer
---@param v integer 0..255
---@return bytes self
function bytes:set(i, v) end

---
---把十六进制文本解出来**追加**到自己身上（已有内容不清空）。
---
---@param s string
---@return bytes self
function bytes:fromhex(s) end

---
---把 base64 文本解出来**追加**到自己身上。
---
---@param s string
---@return bytes self
function bytes:frombase64(s) end

---
---按格式打包并**追加**到自己身上，返回自己。组帧的主路径就是它。
---
---```lua
---local frame = bytes.new():pack(">HH", 0xAA55, #payload):write(payload)
---```
---
---@param fmt string
---@param ... integer|number|string
---@return bytes self
function bytes:pack(fmt, ...) end

---
---按格式解包。返回 `值…, 下一个位置`。
---
---`pos` 是 1 基起点（默认 1，负数从尾部算）；`partial` 为真时数据不够返回
---`nil, 缺的字节数` 而不抛错——流式解帧时用它判断"这帧还没收全"。
---
---```lua
---local magic, len, nextpos = rx:unpack(">HH", 1, true)
---if magic == nil then return end            -- 还没收全
---local body = rx:unpack(">A" .. len, 5)
---rx:drop(nextpos)
---```
---
---@param fmt string
---@param pos? integer
---@param partial? boolean
---@return any ... 值…，最后一个是下一个位置
function bytes:unpack(fmt, pos, partial) end

-- ===========================================================================
--  运算符
-- ===========================================================================
--
--  #b           —— 长度（同 b:len()）
--  b[i]         —— 第 i 个字节的值；b.方法名 取方法
--  b[i] = v     —— 写字节
--  a .. c       —— 拼接，两侧都可以是 bytes / 字符串 / 数字，结果是一只新 bytes
--  a == c       —— 按内容比较（长度相同且每个字节相同）
--  tostring(b)  —— 同 b:str()，直接当字符串用（二进制内容会原样输出）
--
-- ===========================================================================
--  格式码
-- ===========================================================================
--
--  字节序（切换之后一直有效，直到下一个）
--    <    小端
--    >    大端
--    !    同 >（网络序）
--    =    本机序（默认）
--
--  整数（数字 = 重复次数，如 >I3 == >III）
--    b    无符号 8 位            1 字节     0..255
--    c    有符号 8 位            1 字节     -128..127
--    h    有符号 16 位           2
--    H    无符号 16 位           2
--    i    有符号 32 位           4
--    I    无符号 32 位           4
--    l / L  同 i / I             4          为读旧数据保留（Windows 的 long 就是 4 字节）
--    j    有符号 64 位           8          lua_Integer
--    J    无符号 64 位           8
--
--  浮点
--    f    单精度                 4
--    d    双精度                 8
--    n    lua_Number             8          跟着编译配置走（本构建 = double）
--
--  字符串（数字 = **字节数**，不是重复次数）
--    A     不带数字：原样整段（pack 写完整内容，unpack 取剩下全部）
--    A10   定长 10 字节：pack 短了补 0、长了报错；unpack 正好取 10 字节
--    z     以 \0 结尾的字符串（unpack 读到 \0 为止）
--    p     1 字节长度前缀 + 内容（内容 ≤ 255 字节）
--    P     2 字节长度前缀 + 内容（≤ 65535）
--    a     4 字节长度前缀 + 内容（≤ 4 GB）
--
--  其它
--    x     填充字节，pack 写 0，unpack 跳过；`x4` = 4 个
--    空格 / 逗号 / 换行   忽略，只用来把格式串断开好看
--
-- ===========================================================================
--  与 string.pack / lpack 的差异（迁移时看这里）
-- ===========================================================================
--
--  1. 数字是**重复次数**，不是 string.pack 的字节数。`i4` 在这里是"4 个 int32"，
--     在 string.pack 里是"4 字节的整数"。两者没法共存，这里选了能兼容旧 lpack
--     脚本的那一种；固定宽度请直接换字母（`>i` / `>j`）。
--  2. `unpack` 返回 `值…, 下一个位置`，与 `string.unpack` 一致。老 lpack 返回的是
--     `已消费字节数, 值…`（长度在最前面）——迁移时把第一返回值当位置用即可，
--     两者数值上恰好都是"下一个位置"（老实现返回的是 i，即 0 基的下一位置）。
--  3. `A` 不带数字时是"整段 / 剩下全部"；老 lpack 的 `A` 不带数字读的是 2 字节。
--  4. `A10` 在 pack 时短了补 0、长了报错（老实现只按实际长度写，会让后面的字段
--     错位）。
--  5. `a` 的长度前缀固定 4 字节（老实现是 `size_t`，x64 上是 8 字节）——跨平台
--     一致，代价是读不了老数据；要读老数据用 `J` 或 `a` 换成 `P`/`p` 重写格式。
--  6. `l` / `L` 固定 4 字节（Windows 的 `long` 就是 4 字节），不要拿它当 64 位。
--  7. `b` 是**无符号**、`c` 是**有符号**（string.pack 里恰好相反：`b` 有符号、`B`
--     无符号）。`bytes.pack(">b", 200)` 是对的，`string.pack(">b", 200)` 会报溢出。
--  8. 数据不够时 `unpack` **抛错**（或 `partial` 模式下返回 `nil, 缺多少`），
--     不会像老实现那样悄悄只返回解出来的那几个值。

return bytes
