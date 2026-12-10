# lua/ext —— 脚本里的 `sys` 与串口主题

这一层把「串口页 · Lua 脚本」接上真正的执行能力：脚本里有一个消息总线（照 MQTT
的主题订阅/发布），以及一组把串口包成主题的通道。**每个串口各有一个独立的 Lua
虚拟机**：COM3 上跑的脚本收不到 COM5 的字节，两路的主题、协程、订阅互不相干。

```
lua/ext/
    lua_ext.h            宿主接口（uartview.c 只看这一个头）
    lua_ext_internal.h   虚拟机结构、总线内部接口
    lua_sys.c            sys 模块 + 消息总线 + 协程调度
    lua_serial.c         serial 主题通道（tx / rx / rts / dtr）
    lua_bytes.c          bytes 模块：可写字节缓冲 + 二进制打包/解包 + hex / base64
```

脚本文件在 `%LOCALAPPDATA%\CIMTools\script\`（含子目录）。在串口页的「Lua脚本」
页签里选中、点顶栏的 ▶ 就在**当前这一路串口**上运行；再点一次（图标变 ❚❚）停止。

`lua/` 下的另外三个目录各管一件事：

```
lua/api/        接口说明（LuaLS 的 ---@meta 存根，给编辑器补全/跳定义）
lua/examples/   入门示例脚本（echo / 总线 / 超时 / RTS-DTR / 发帧）
lua/resource/   内嵌资源包：make_pack.py 打包，lua_pack.c 在启动时按文件更新
```

`api/` 与 `examples/` 会以压缩形式编进 exe，启动时同步到 `script\api\`、
`script\examples\`：按文件比对，只写新增或变过的，用户改过的保留。改了源码目录
之后跑一次 `python lua/resource/make_pack.py`（正式构建也会自动重打）。

---

## 一、主题

主题是 `/` 分隔的多段字符串，例如 `serial/rx`、`sensors/imu/acc`。

订阅时可以用两条 MQTT 通配规则：

| 写法 | 含义 | 例子 |
| --- | --- | --- |
| `+` | 匹配**恰好一段** | `sensors/+/acc` 匹配 `sensors/imu/acc`，不匹配 `sensors/imu/x/acc` |
| `#` | 匹配**本段及其后的所有段**，必须放在最后一段 | `serial/#` 匹配 `serial/tx`、`serial/rts/get`、`serial`… |

`a/#` 也匹配 `a` 本身（零段），这是 MQTT 的约定。

发布不认通配符：`sys.publish("serial/#", …)` 只是往这个字面主题上发，没人会收到
——通配符只用在订阅和 `sys.request` 的等待条件里。

---

## 二、`sys` 模块

| 接口 | 说明 |
| --- | --- |
| `sys.publish(topic, data)` | 发布。返回 `true`。有处理者的主题（`serial/tx` 等）会当场执行动作；同时派发给所有匹配的订阅者。 |
| `sys.subscribe(topic, func)` | 订阅，回调写成 `func(topic, data)`。返回 `true`。每次匹配的发布都会**新开一个协程**跑回调，所以回调里可以 `sys.wait`。 |
| `sys.request(topic[, timeout])` | 取这个主题当前的值，**直接返回**；没有值可给时挂起当前协程，等下一次发布或超时。`timeout` 单位毫秒，省略 = 永久等。 |
| `sys.task(func, ...)` | 建一个协程并**立即启动**，`...` 原样传给 `func`。 |
| `sys.wait(ms)` | 在协程里等 `ms` 毫秒；只能在 `sys.task` 的任务或订阅回调里调用。 |
| `print(...)` | 输出到串口页的日志视图（不是 stdout）。参数用空格分隔，末尾自动换行。 |

### `sys.publish(topic, data)`

`data` 支持三种形式：

* **字符串**：原样按字节发布，可以含 `\0`（串口二进制就用它）；
* **table**：当字节数组，每个元素取低 8 位（`{0xAA, 0x55, 13, 10}`）；
* **其他**（number / boolean / nil）：转成文本（`tostring` 的结果）。

```lua
sys.publish("serial/tx", "AT\r\n")
sys.publish("sensors/imu", "roll=1.2")
sys.publish("serial/tx", {0xAA, 0x55, 0x01})
```

订阅者拿到的 `data` 永远是字符串（二进制安全）。发布的值同时会成为该主题的
缓存，供后面的 `sys.request` 直接取——相当于 MQTT 的 retained message。

**注意**：`serial/tx`、`serial/rts/set` 这些主题自己有处理者，发布它们不会写缓存
（它们的"值"就是一次动作）。

### `sys.subscribe(topic, func)`

```lua
sys.subscribe("serial/rx", function(topic, data)
    print("[rx]", #data, "字节")
end)
```

* 回调签名固定为 `func(topic, data)`；
* 每次发布**新开一个协程**执行回调，回调里能等：`sys.wait(100)`；
* 回调是异步的：`sys.publish` 返回时回调可能还没跑完；
* 目前没有取消订阅的接口，停止脚本（或关闭串口）时统一清掉。

### `sys.request(topic[, timeout])`

"直接返回"的语义分三种情况：

1. 主题挂着自己的取值函数（`serial/rts/get`、`serial/dtr/get`）→ 当场读，返回数字；
2. 之前有人发布过这个主题 → 返回缓存的那份数据（字符串）；
3. 两者都没有 → **阻塞**当前协程，直到有人发布匹配的主题，返回值就是那次发布的数据。

`timeout`（毫秒）只影响第 3 种情况：

| 写法 | 行为 |
| --- | --- |
| `sys.request("t")` | 永久等，直到有人发布（老行为） |
| `sys.request("t", 500)` | 最多等 500 ms；没等到返回 `nil` |
| `sys.request("t", 0)` | 不等，没有值就当场 `nil` |
| `sys.request("t", -1)` | 同省略，永久等 |

```lua
local rts = sys.request("serial/rts/get")          -- 立刻返回 0/1
local imu = sys.request("sensors/imu", 200)        -- 最多等 200 ms
if imu == nil then print("200 ms 内没有 IMU 数据") end
```

超时返回 `nil`，**不会**抛错，也不会有"超时"的第二个返回值——判断 `nil` 就够了。
拿到值时返回的永远是字符串（二进制也照原样，长度用 `#` 取）。

在顶层代码（不在 `sys.task` 里）调用第 3 种情况时没有"下一次"可等，直接返回
`nil`；要等就把代码放进 `sys.task`。

### `sys.task(func, ...)`

```lua
sys.task(function(a, b)
    print("启动", a, b)
    while true do
        sys.wait(1000)
        print("tick")
    end
end, "x", 2)
```

* 创建后**立即**跑到第一次 `sys.wait` / `sys.request` 挂起为止；
* 一个虚拟机最多 64 个协程（含订阅回调）；
* `func` 里抛错会让这个协程结束，错误打到日志视图，其它协程继续跑。

### `sys.wait(ms)`

```lua
while true do
    sys.wait(500)
    sys.publish("serial/tx", "PING\r\n")
end
```

精度按帧走（约 16 ms 一帧），`sys.wait(0)` 表示"下一帧就回来"，可以用来让出。

**只能在协程里调用**（`sys.task` 创建的任务、订阅回调）；在脚本顶层调用会报错，
因为顶层没有"暂停"这回事。

---

## 三、串口主题通道

| 主题 | 方向 | 数据 | 说明 |
| --- | --- | --- | --- |
| `serial/tx` | 只写（发布） | 字符串 / 字节数组 | 往串口写。串口没开或写失败时在日志里说一句，脚本不崩。 |
| `serial/rx` | 只读（订阅） | 字符串 | 串口收到的原始字节。**脚本运行期间**这些字节只进这里，不再刷到日志视图。 |
| `serial/rts/set` | 只写（发布） | `1` / `0`（也认 `true` `"on"`） | 置位/清零 RTS。 |
| `serial/rts/get` | 只读（请求） | 数字 `0` / `1` | `sys.request` 当场取值。 |
| `serial/dtr/set` | 只写（发布） | 同上 | 置位/清零 DTR。 |
| `serial/dtr/get` | 只读（请求） | 数字 `0` / `1` | 同上。 |

另外脚本里有一个只读的 `serial` 表：

```lua
print(serial.name)     -- "COM3"，当前这一路的口名
```

写串口只走 `serial/tx` 一条路，没有再提供 `serial.write()`——同一件事不留两个入口。

### 回显示例

`%LOCALAPPDATA%\CIMTools\script\examples\echo.lua`（源码在仓库 `lua/examples/`）：

```lua
local function on_rx(topic, data)
    print(string.format("[rx] %d 字节", #data))
    sys.publish("serial/tx", data)      -- 原样发回去
end

sys.subscribe("serial/rx", on_rx)

local function boot()
    print("echo 已在", serial.name, "上启动")
    print("RTS =", sys.request("serial/rts/get"))
    sys.publish("serial/tx", "echo ready\r\n")

    while true do
        sys.wait(5000)
        print("心跳")
    end
end

sys.task(boot)
```

---

## 四、`bytes` 模块

组帧和拆帧用的。`string.pack` 只能对不可变字符串操作，每拼一次复制一次；`bytes`
给的是一只**可增长缓冲**：`pack` / `write` 往里追加，`unpack` 直接在字节上读，
中间不产生临时字符串。完整的接口说明（含每个参数）见 `script\api\bytes.lua`。

和 `string.pack` 的分工（本机实测）：一次性组帧两者都快（`bytes.pack` 0.083 µs、
`string.pack` 0.110 µs）；**逐段追加**到一帧时 bytes 快 6 倍（拼 8 KB：153 对
929 µs，字符串每步全量复制）；流式解帧只有 bytes 能做（`partial` + `pos` +
`drop`）；hex / base64 标准库没有，16 字节快 11 倍。**只在需要"能改的缓冲"时才
用 bytes**，单次打包用哪个都行。

```lua
local b = bytes.new()                 -- 空缓冲（不分配内存）
b:pack(">HH", 0xAA55, 3):write("abc"):pack("b", 0x28)
sys.publish("serial/tx", b:str())     -- 追加、链式、最后转字符串发出去

local s = bytes.pack(">HHI", 0xAA55, 2, 100)   -- 一次性组帧，直接得字符串
```

| 写法 | 说明 |
| --- | --- |
| `bytes.new([init])` | `nil` 空、数字当预留容量、字符串当内容、bytes 当副本 |
| `bytes.fromhex(s)` / `bytes.frombase64(s)` | 解成新的 bytes |
| `bytes.pack(fmt, ...)` | 打包成**字符串** |
| `bytes.unpack(s, fmt[, pos[, partial]])` | 拆开，返回 `值…, 下一个位置` |
| `bytes.is(v)` | 是不是 bytes 对象 |
| `b:write(...)` | 追加：字节数 / 字符串 / bytes / 字节表（可嵌套），返回自己 |
| `b:pack(fmt, ...)` / `b:unpack(fmt[, pos[, partial]])` | 同模块函数，`pack` 追加到自身 |
| `b:hex([opt])` | `opt` = `true`（大写）/ `" "`（分隔符）/ `{upper=, sep=, width=}` |
| `b:base64([urlsafe])` | `urlsafe` = 用 `-_` 且不加 `=` |
| `b:str()` | 标准 Lua 字符串（二进制安全） |
| `b:len()` / `#b` / `b:cap()` | 长度 / 容量 |
| `b:slice([i[, j]])` / `b:byte([i[, j]])` | 取一段（字符串）/ 取字节值 |
| `b:set(i, v)` / `b[i]` / `b[i] = v` | 读写的另一种写法 |
| `b:drop(n)` / `b:clear()` / `b:reserve(n)` | 丢前缀 / 清空（留容量）/ 预留容量 |

**格式码**（`<` 小端、`>` 大端、`!` 网络序、`=` 本机序，切换后一直有效）：

| 码 | 含义 | 字节 |
| --- | --- | --- |
| `b` / `c` | 无符号 / 有符号 8 位 | 1 |
| `h` / `H` | int16 / uint16 | 2 |
| `i` / `I` | int32 / uint32（`l` / `L` 同义，Windows 的 long 就是 4 字节） | 4 |
| `j` / `J` | int64 / uint64 | 8 |
| `f` / `d` / `n` | float / double / lua_Number | 4 / 8 / 8 |
| `A` / `A10` | 字符串：不带数字 = 原样整段（unpack 取剩下全部）；带数字 = 定长 | — |
| `z` | 以 `\0` 结尾的字符串 | 变长 |
| `p` / `P` / `a` | 长度前缀 + 内容（前缀 1 / 2 / 4 字节） | 1/2/4 + n |
| `x` | 填充 0 字节（`x4` = 4 个） | n |

**数字是重复次数，不是字节数**——`>I3` 等于 `>III`（3 个 uint32）。这是和
`string.pack` 唯一没法兼容的地方（`i4` 在那边是"4 字节的整数"），因为旧脚本的
`>IIHA10` 里既有重复也有长度，两种含义没法共存。`A` 的数字是字节数，例外。

其它差异：`unpack` 返回 `值…, 下一个位置`（与 `string.unpack` 一致，老 lpack 是
"已消费字节数"在最前面）；数据不够时**报错**，传 `partial = true` 则返回
`nil, 缺多少字节`——流式解帧就用它判断"这帧还没收全"：

```lua
sys.subscribe("serial/rx", function(_, data)
    rx:write(data)
    while true do
        local magic, len, nextpos = rx:unpack(">HH", 1, true)
        if magic == nil then return end          -- 帧头还没收全
        if magic ~= 0xAA55 then rx:drop(1)       -- 对不上，往后挪一字节再找
        else
            if #rx < nextpos + len then return end
            local body, sum = rx:unpack(">A" .. len .. "b", nextpos)
            -- … 校验、处理 …
            rx:drop(nextpos + len + 1)
        end
    end
end)
```

缓冲的内存**只增不减**：`clear()` / `drop()` 只改长度，容量留给下一帧（一只
长驻的 `rx` 缓冲跑一整天也只分配最初的几次）。内存走 Lua 的分配器，算在虚拟机的
账上；对象被回收时一起还回去。

`drop()` 每次都要把后面的字节往前搬。缓冲里只剩几帧时无所谓；**积压很多帧**
（比如一次收到 8 KB）时别每帧 drop——用 `pos` 一路往后解，全部解完再 `drop(pos-1)`
一次，省掉 O(n²) 的搬运。

---

## 五、脚本输出与日志视图

* 脚本运行期间，这一路串口收到的数据**不显示**在日志视图里（数据只走
  `serial/rx`）。屏幕上看到的只有脚本自己的 `print`；
* `print` 的输出走"接收数据"同一条排版路径：ASCII 视图原样、HEX 视图照样按字节
  显示，状态栏的「☑显示时间」开着时每行前面有时间戳；
* 停止脚本后，日志视图恢复显示串口原始数据；
* 脚本里的运行时错误（回调抛错、`sys.task` 里的错误）也走 `print` 的同一条路，
  以 `脚本错误：…` 开头；
* 脚本的 `print` 不计入"接收字节"读数，但 `serial/tx` 写出的字节计入 Tx。

---

## 六、生命周期与线程

* **每路串口一个虚拟机**：`uv_port::lua_vm`。切到别的串口页，这一路的脚本照常在
  跑（后台串口的数据仍然投给它的 `serial/rx`）。
* 点 ▶ 运行 / ❚❚ 停止；关闭这一路串口（标签上的 ×）时虚拟机会一起关掉，协程、
  订阅、缓存全部释放。
* 脚本的生命周期会往接收日志各追加一行：启动（`脚本 x 已在 COM3 上运行`）、
  启动失败（带 Lua 报错）、手动停止（`脚本 x 已退出`）、关标签（`串口已关闭，
  脚本 x 已退出`）、程序退出（`程序退出，脚本 x 已退出`）。这几行走的是接收数据
  那条排版路径，状态栏的"显示时间"对它们同样有效；启动行写在脚本执行之前，
  所以日志里是"先启动、后脚本输出"。
* 临时关闭（拔线等待重连、状态栏里关一下）**不关虚拟机**：脚本常驻，重连后继续。
* **全部在界面线程执行**。串口收包线程只往环形缓冲写，界面线程每帧搬进虚拟机，
  所以 Lua 侧不需要任何锁；脚本写死循环也只是每帧最多推进 64 次 resume，界面
  不会卡死（代价是脚本自身变慢）。
* 界面静止时帧循环会睡，`sys.wait` 的到期时刻会被排进唤醒时间，所以长时间等待
  也能按时回来。

---

## 七、上限与已知限制

| 项目 | 上限 | 超出时 |
| --- | --- | --- |
| 脚本大小 | 1 MB | 编辑器转只读预览，拒绝保存与运行；用外部编辑器改完存盘会自动刷新 |
| 主题长度 | 191 字节 | `sys.subscribe` 报错 |
| 协程数 | 64 / 虚拟机 | `sys.task` 与订阅回调被丢弃并报错 |
| 订阅数 | 32 / 虚拟机 | `sys.subscribe` 报错 |
| 缓存主题数 | 32 / 虚拟机 | 挤掉最早的一条 |
| 主题处理者 | 16 / 虚拟机 | 内部注册，正常不会到上限 |

其它已知限制：

* 没有取消订阅的接口（停止脚本即全部失效）；
* `sys.request` 的超时精度取决于帧循环：到期后要等下一帧 `pump` 才唤醒（界面静止
  时会用 `lua_ext_next_due` 排醒，所以也不会迟到很久），不是硬实时定时器；
* 标准库是 `luaL_openlibs` 全开（含 `io`、`os`），脚本是用户自己写的本地文件，
  没有做沙箱；不要运行来路不明的脚本；
* `print` 单行超过 2 KB 会截断；
* 同一主题的多次发布不会合并，收得慢的一方（回调里 `sys.wait` 很久）会按顺序
  逐条跑，没有丢弃策略。
