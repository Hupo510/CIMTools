# lua/ext —— 脚本里的 `sys`、`serial`、`http`、`mqtt`、`crypto` 与数据格式

这一层把「串口页 · Lua 脚本」接上真正的执行能力：消息总线（照 MQTT 的主题订阅/发布）、
一个把 `serial/win_serial.h` 包了一圈的 `serial` 模块、一个基于 curl/ext/httpx 的
`http` 模块、一个基于 mosquitto/ext/mqttx 的 `mqtt` 模块、以及 bytes / json / regex
三个数据格式模块。**每个串口各有一个独立的 Lua 虚拟机**：COM3 上跑的脚本收不到 COM5 的字节，两路的主题、协程、订阅互不相干。

```
lua/ext/
    lua_ext.h            宿主接口（uv_lua.c 只看这一个头）
    lua_ext_internal.h   虚拟机结构、总线内部接口
    lua_sys.c            sys 模块 + 消息总线 + 协程调度
    lua_serial.c         serial 模块：线路参数 / 状态线 / 收发 / 端口枚举 + 主题通道
    lua_bytes.c          bytes 模块：可写字节缓冲 + 二进制打包/解包 + hex / base64
    lua_json.c           json 模块：jansson 包装（编码 / 解码 / 校验）
    lua_regex.c          regex 模块：pcre2 包装（编译一次、反复匹配）
    lua_http.c           http 模块：curl/ext/httpx 包装（同步风格请求 + 持久 WebSocket）
    lua_mqtt.c           mqtt 模块：mosquitto/ext/mqttx 包装（协程同步写法的 MQTT 客户端）
```

脚本文件在 `%LOCALAPPDATA%\CIMTools\script\`（含子目录）。在串口页的「Lua脚本」
页签里选中、点顶栏的 ▶ 就在**当前这一路串口**上运行；再点一次（图标变 ❚❚）停止。

`lua/` 下的另外四个目录各管一件事：

```
lua/api/        接口说明（LuaLS 的 ---@meta 存根，给编辑器补全/跳定义）
lua/examples/   入门示例脚本（echo / 总线 / 超时 / RTS-DTR / 发帧 / JSON / 正则 / HTTP / WebSocket / MQTT）
lua/tests/      自测脚本（bytes / json / regex / sys / serial / http / ws / mqtt，跑完打 ALL OK）
lua/resource/   内嵌资源包：make_pack.py 打成 assets/lua.pak，lua_pack.c 启动时
                用 FindResource 取出、按文件增量更新
```

`api/`、`examples/` 与 `plugins/` 会以压缩形式编进 exe（资源名 `LUA_PACK`，
`assets/app.rc` 里那条 RCDATA），启动时同步到 `script\api\`、`script\examples\`、
`script\plugins\`：按文件比对，只写新增或变过的，用户改过的保留。`tests/` **不**
打包——它是给维护者的回归用例，留在仓库里，需要时手动拷过去跑（也可以直接在
编辑器里打开、点 ▶）。改了这三个目录不用手动打包：`make all` 与
`tools/build_app.sh` 都会跑 `make_pack.py`，它比摘要（`lua/resource/.lua_pack.digest`，
不入库）发现没变就直接退出。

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
| `sys.publish(topic, data)` | 发布。返回 `true`；不带 `data`（或 `data` 为空）返回 `false` 且不发。有处理者的主题（`serial/tx` 等）会当场执行动作；同时派发给所有匹配的订阅者。 |
| `sys.subscribe(topic, func)` | 订阅，回调写成 `func(topic, data)`。返回 `true`。每次匹配的发布都会**新开一个协程**跑回调，所以回调里可以 `sys.wait`。 |
| `sys.request(topic[, timeout])` | 取这个主题当前的值，**直接返回**；没有值可给时挂起当前协程，等下一次发布或超时。`timeout` 单位毫秒，省略 = 永久等。 |
| `sys.task(func, ...)` | 建一个协程并**立即启动**，`...` 原样传给 `func`。 |
| `sys.wait(ms)` | 在协程里等 `ms` 毫秒；只能在 `sys.task` 的任务或订阅回调里调用。`ms = 0` 是"让出到下一帧"。 |
| `sys.exit([code])` | 结束脚本。`code` 省略/`nil` = 0；数字当退出码；**字符串当错误信息**报（退出码 1）。从协程里调用也能掐断整个脚本。 |
| `sys.write(...)` | 原样输出：参数 `tostring` 后直接连接，**不补空格、不补换行**。画原地刷新的进度条用它（`print` 每条都补 `\n`）。单次最多 2 KB。 |
| `print(...)` | 输出到串口页的日志视图（不是 stdout）。参数用空格分隔，末尾自动换行。 |

`sys.argv` 是**运行时**的脚本参数表（每次执行前由宿主重设）：

* `sys.argv[1]` 是脚本名（用户输入的那一段，不是展开后的绝对路径）；
* `sys.argv[2]` 起是参数；
* 没有参数时是空表（不是 `nil`），`#sys.argv` 直接可用。

顺序与 Python 的 `sys.argv` 一致，只是下标从 1 开始（Lua 表的惯例）。
终端里 `foo.lua a b` 与 `lua foo.lua a b` 都会得到 `{ "foo.lua", "a", "b" }`；
`lua <代码>` 的内联模式没有脚本名，`sys.argv` 是空表。


三个入口（`publish` / `subscribe` / `request`）对主题做**同一套检查**：不能为空、
不超过 191 字节，否则当场报错。少检查一处就是静默故障——主题被截断后就再也匹配
不上，用户只看到"订阅了收不到"。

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

`wait(0)` 的实现给了 1 ms 的下限（`due = now + 1`），所以它**不会**在同一帧里立刻
被重新挑中。写成 `due = now` 的话，`while true do … sys.wait(0) end` 会在同一帧里把
64 次 resume 预算全吃光，同一帧后建的任务只能干等——调度会退化成"后建的任务饿死"。

**只能在协程里调用**（`sys.task` 创建的任务、订阅回调）；在脚本顶层调用会报错，
因为顶层没有"暂停"这回事。

### `sys.exit([code])`

```lua
if not config then sys.exit("配置项缺失：serial.port") end   -- 当错误报，退出码 1
sys.exit(0)                                                  -- 正常结束
sys.exit(3)                                                  -- 退出码 3
```

* 省略参数或 `nil` → 退出码 0，输出"已退出"；
* 数字 → 退出码（截断成整数），非 0 时输出"退出，代码 N"；
* 字符串 → 当错误信息打印（红色"错误：…"），退出码 1；
* 其它类型走 `tostring`，同字符串。

它**强行结束整个脚本**：从 `sys.task` 或订阅回调里调用，顶层的其它协程、订阅、
定时任务都会一起被收掉，不只是当前这一段。

实现上 Lua 侧只做一件事——抛一个错误把当前这一段掐断；收尾（停协程、报告、
清状态）在宿主线程里做，因为从订阅回调里 exit 时正处在嵌套 resume 中，
这时候释放任务表就是 use-after-free。

---

## 三、`serial` 模块

一个串口页 = 一路串口 = 一个虚拟机，所以 `serial` 操作的就是**当前这一路**，不用
传口名。它把 `serial/win_serial.h` 与 `serial/win_listports.h` 的接口包了一圈，
同一件事也可以用主题写（`sys.publish("serial/tx", …)`）——两条路落到同一个宿主写口，
状态栏的 Tx 读数不会算两遍。

脚本运行期间串口由宿主打开着；状态栏临时关闭、拔线重连时，下面这些函数统一返回
`nil, "串口未打开"`，**不抛错**：脚本完全可能在串口关着的时候跑心跳、跑状态机。

### 线路参数（读 + 写合一）

不传参数 = 读，传了 = 写。写成功返回**写入后的当前值**（自定义波特率被驱动拒绝的
情况很常见，返回的是驱动真接受的数，不是你请求的数）；失败返回 `nil, 原因`。

| 函数 | 说明 |
| --- | --- |
| `serial.is_open()` | 是否打开着 |
| `serial.info()` | 一份快照：`name/open/baud/data_bits/parity/stop_bits/flow/timeout/rts/dtr/last_error`，可直接 `json.encode` |
| `serial.baud([rate])` | 50..4000000 |
| `serial.data_bits([n])` | 5 / 6 / 7 / 8 |
| `serial.parity([p])` | `none` / `odd` / `even` / `mark` / `space`，也认首字母与数字 0..4；读侧永远返回单词 |
| `serial.stop_bits([n])` | 1 / 1.5 / 2 |
| `serial.timeout([t])` | `{read=…, write=…, inter=…}`；`serial.timeout(100)` 是"只改读超时"的简写 |
| `serial.flow([t])` | `{rs485=, rts_cts=, dsr_dtr=, xon_xoff=}`；只改表里给出的项 |
| `serial.buffer(rx, tx)` | `SetupComm` 的建议值（驱动可以不理） |
| `serial.xon(on)` | 手动发一个 XON / XOFF 字符 |

### 队列与状态线

| 函数 | 说明 |
| --- | --- |
| `serial.in_waiting()` | 驱动输入队列里**宿主还没读走**的字节数（已经在环形缓冲里的不算，那些在 `serial/rx`） |
| `serial.out_waiting()` | 还没发完的字节数 |
| `serial.cts()` / `dsr()` / `ri()` / `cd()` | 四条输入状态线。没打开返回 `nil`——"读不到"和"读到低电平"不是一回事 |
| `serial.rts([on])` / `dtr([on])` | 读写合一。写完**回读**再返回，所以拿到的是线上真实状态（流控接管时可能与你设的不同） |
| `serial.error()` | 最近一次错误的 Windows 错误码，**读一次就清**；不想清就读 `serial.info().last_error` |

### 动作

| 函数 | 说明 |
| --- | --- |
| `serial.write(data)` | 字符串（可含 `\0`）、数字、布尔、字节数组。返回写出的字节数；只写进去一部分返回 `nil, "只写进去 n/m 字节"` |
| `serial.clear([what])` | `"in"` / `"out"` / `"both"`（省略即 both）。清接收是**主动丢数据**，分帧中途别清 |
| `serial.brk([on])` | 置 / 清 BREAK。名字只能缩写成 `brk`——`break` 是 Lua 关键字 |

### 端口枚举（win_listports）

| 函数 | 说明 |
| --- | --- |
| `serial.ports([sort])` | 数组，每项 `{name=, description=, id=, time=}`。默认按接入时间降序（刚插上的排最前），传 `false` 保持系统顺序 |

`time` 给的是**转换过的 Unix 秒**（0 = 系统没给），不是 FILETIME 的 100ns 计数：
后者现在约 1.3e17，超过 double 能精确表示的 2^53，脚本里比大小会莫名其妙地相等。

```lua
for _, p in ipairs(serial.ports()) do
    print(p.name, p.description, p.time)
end
```

### 主题通道

| 主题 | 方向 | 数据 | 说明 |
| --- | --- | --- | --- |
| `serial/tx` | 只写（发布） | 字符串 / 字节数组 | 与 `serial.write()` 同一个实现。串口没开或写失败时在日志里说一句，脚本不崩。 |
| `serial/rx` | 只读（订阅） | 字符串 | 串口收到的原始字节。**脚本运行期间**这些字节只进这里，不再刷到日志视图。 |
| `serial/rts/set` | 只写（发布） | `1` / `0`（也认 `true` `"on"`） | 置位/清零 RTS。 |
| `serial/rts/get` | 只读（请求） | 数字 `0` / `1` | `sys.request` 当场取值。 |
| `serial/dtr/set` | 只写（发布） | 同上 | 置位/清零 DTR。 |
| `serial/dtr/get` | 只读（请求） | 数字 `0` / `1` | 同上。 |

什么时候用哪边：**事件式**（收到什么就回什么、定时发心跳）用主题读起来顺；
**流程式**（先改参数、再问状态线、按返回值分支）用函数。两者混用没有问题。

### 没封装的接口（刻意，不是漏）

| C 接口 | 为什么不在脚本里 |
| --- | --- |
| `win_serial_open` / `close` / `destroy` | 串口生命周期归宿主：状态栏的电源开关、拔线重连、临时关闭都在管它。脚本关掉会让收包线程、原始日志、界面状态一起乱。要重开就让用户点一下状态栏，或者等拔插自动接回 |
| `win_serial_configure` / `configure_timeouts` | `set_*` 的内部步骤，单独调没有意义 |
| `win_serial_wait_rx` / `cancel_read` / `cancel_write` / `cancel_wait` | 收包线程的睡眠与取消原语。脚本在界面线程，没有"另开一个线程去等"的场景；要定时用 `sys.wait` |
| `win_serial_read` | 收包线程独占驱动缓冲（`WaitCommEvent` + 重叠读），脚本再读一次会跟它抢同一批字节：日志里少一段、两边各拿半包。收数据统一订阅 `serial/rx`，宿主每帧全量投递 |
| `win_serial_flush` | 内部是 `while (out_waiting) Sleep(50)`，在界面线程里调会整段卡住界面（对端不排空时就是永久卡住）。要等发完写 `while serial.out_waiting() > 0 do sys.wait(5) end`——语义一样，但这 5 毫秒是让出去的 |

### 改参数的连带影响

脚本改波特率 / 数据位 / 校验 / 停止位之后，宿主会把状态栏和参数面板一起对齐
（`lua_ext_host::cfg_sync`），不会出现"状态栏写着 115200、实际跑 9600"。改参数
在**输出日志**里也会留一条"脚本把线路参数改为 …"，和用户自己改参数一样可复盘。

示例：`examples/serial-config.lua`（枚举端口 → 打印 `serial.info()` 的 JSON 快照 →
每秒打一次队列长度与四条状态线；`CONFIGURE` 改成 `true` 会真的改一次波特率再改回来）。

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

## 五、`json` 模块

JSON 编解码，底层是工程里已有的 **jansson**（`appconfig` 用它读写配置文件），不再
维护第二套解析器。完整接口见 `script\api\json.lua`。

```lua
local cfg = json.decode(rx)                     -- 文本 → 表
cfg.temp = 24.0
sys.publish("serial/tx", json.encode(cfg, 2))   -- 表 → 文本，缩进 2 格
```

| 接口 | 说明 |
| --- | --- |
| `json.encode(v[, opts])` | 编码；`opts` 可以是数字（= 缩进格数）或表 |
| `json.decode(s[, opts])` | 解码；出错抛 Lua 错误，带行列号 |
| `json.valid(s[, opts])` | 只校验不建表，比 `pcall(json.decode)` 便宜 |
| `json.null` / `json.isnull(v)` | JSON 的 null（一只 lightuserdata 哨兵） |
| `json.array(t)` / `json.object(t)` | 标记空表是 `[]` 还是 `{}`，返回同一张表 |

类型对应：integer ↔ 整数、float ↔ 实数（`1.0` 不会变 `1`）、字符串 ↔ 字符串、
表（键 1..n 连续）↔ 数组、其它表 ↔ 对象（键按 `tostring`）、`json.null` ↔ `null`。

**六条必须知道的取舍**（不定死就是静默出错）：

1. **空表默认按对象编码**（`{}`）。要空数组用 `json.array({})` 标记——标记记在
   模块内部的弱键表里，**不改表的元表**，不会和用户自己的 `__index` 打架。
2. **null 不是 nil**。`t.a = nil` 在 Lua 里等于"没有这个键"，用 nil 当 null 会让
   `{"a":null}` 解码再编码变成 `{}`。所以 null 解码成 `json.null`。
3. **NaN / Inf 编码前直接报错**。它们不是合法 JSON，dump 出来是 `nan` / `inf`，
   对面按标准解析必炸——宁可在本端就报。
4. **字符串必须是合法 UTF-8**，编码前扫一遍，报出第一个坏字节的位置（1 起）并提示
   改用 `b:base64()`。串口收到的二进制不能直接塞进去。
5. **自引用的表**靠深度上限截住（默认 100 层，`depth` 可调），错误里会说"可能是
   表自己引用自己"。
6. **键必须是字符串或数字**。数字键按 `tostring` 转；`1` 和 `"1"` 同时存在（编码后
   撞成同一个键）时报错，不静默丢一个。

选项（`encode` / `decode` / `valid` 的第二个参数）：

| 键 | 用于 | 默认 | 含义 |
| --- | --- | --- | --- |
| `indent` | encode | 0 | 缩进格数 0..31；`true` 当 2 |
| `sort` | encode | false | 键排序，输出稳定 |
| `ascii` | encode | false | 非 ASCII 转 `\uXXXX` |
| `escape_slash` | encode | false | `/` 转 `\/` |
| `precision` | encode | 库默认 | 实数有效位数 1..31（默认 17 位能原样往返） |
| `depth` | 两者 | 100 | 嵌套上限 |
| `any` | decode | false | 允许顶层是标量 |
| `eof` | decode | **true** | 整段必须恰好是一个值 |
| `duplicates` | decode | **true** | 允许重复键（后值胜） |
| `allow_nul` | decode | false | 允许字符串里有 `\0` |

实现上当心两处：编码是**先建一棵 jansson 树再 dump**（表遍历反正躲不掉，换来转义
和浮点格式永远正确），dump 用 `json_dump_callback` 直接往 `luaL_Buffer` 里写；
递归入口必须 `luaL_checkstack(L, 4, …)`——每层要压"键的副本 + 值"，不预留栈位的话
Release 下会写到栈外，症状是"编码看着成功，退出时崩"。

---

## 六、`regex` 模块

PCRE2 包装。Lua 自带的模式只有 `%d` `%a` `-` 这点家当，处理设备日志和 AT 应答不够
用；`regex` 补上 `\d`、`(?<name>…)`、环视、`\p{Han}`。完整接口见
`script\api\regex.lua`。

```lua
local re = regex.new("(?<k>\\w+)=(?<v>\\d+)")   -- 编译一次
local k, v = re:match("temp=25")                -- "temp", "25"
sys.publish("serial/tx", re:gsub("temp=25", "${k}: ${v}"))
```

| 接口 | 说明 |
| --- | --- |
| `regex.new(pat[, opts])` / `regex.compile` | 编译，返回可复用对象 |
| `re:find(s[, init])` | `起, 止, 捕获…`（字节偏移、1 起、含两端），没匹配 `nil` |
| `re:match(s[, init])` | `捕获…`；无捕获时返回整个匹配 |
| `re:test(s[, init])` | 布尔，筛行用它比 `find` 省 |
| `re:gmatch(s[, init])` / `re:findall(s[, init])` | 迭代 / 一次拿全（有捕获时是二维表） |
| `re:gsub(s, repl[, n])` | `新串, 次数`；`repl` 可以是 `$1`/`${name}` 模板、函数或表 |
| `re:split(s[, init])` | 切段；**空匹配不切** |
| `re:groups()` / `re:groupcount()` / `re:source()` | 命名分组表 / 组数 / 模式原文 |
| `regex.find/match/test/gmatch/gsub/split(s, pat, …)` | 一次性用法（内部编译，交给 GC） |
| `regex.escape(s)` / `regex.is(v)` | 转成字面量模式 / 是否 regex 对象 |

选项可以写简写串 `imsxUALb`（`b` = 按字节），也可以写表：`caseless`、`multiline`、
`dotall`、`extended`、`ungreedy`、`anchored`、`literal`、`dupnames`、
`dollar_endonly`、`no_auto_capture`、`utf`，以及三个上限 `match_limit`（默认 1e6）、
`depth_limit`（500）、`heap_limit`（4096 KiB）。

设计上兜住的几个坑：

* **这是界面线程**。正则回溯是指数级的，`(a+)+$` 能把窗口卡死几十秒，所以每次匹配
  都带三个上限，超了报"匹配超过上限（模式可能有灾难性回溯）"。实测 `(a+)+$` 打 60 个
  `a` 在 `match_limit = 20000` 下 1 ms 内被挡住。
* **主题是二进制**。默认 UTF 模式编译时带 `PCRE2_MATCH_INVALID_UTF`：坏字节被当成
  边界，两侧各自匹配，既不报错也不切坏多字节字符。真要按字节处理就 `utf = false`
  ——注意 UTF 模式下 `\xAA` 是**码点 U+00AA**（UTF-8 是 `C2 AA`），匹配不到裸字节。
* **按字节模式不能做"起点挪到字符边界"**：那里 `0x80..0xBF` 是正常数据，挪一下就会
  把开头的 `0xAA` 跳过（症状是"第一个 `AA55` 帧头找不到，只找到第二个"）。
* **零长度匹配**要按**字符**前进一格（UTF 模式），否则 `gsub` / `split` 会把
  UTF-8 切开或直接死循环。
* **`PCRE2_LITERAL` 只肯跟极少数选项共存**，`{literal = true}` 会和 `UCP` /
  `EXTENDED` 撞"invalid option bits"，所以编译前统一把无关位削掉。
* **一次性接口的 `init` 必须在编译之前读**：`re_compile` 会把对象压到栈顶，正好占住
  第 3 个参数的位置，编译后再按参数位置读 `init` 就摸到那只 userdata（症状：
  `regex.find(s, pat)` 报 `number expected, got regex`）。
* gsub 的回调里**别用同一只对象**做匹配：对象内部复用 ovector，嵌套使用会覆盖外层
  的捕获。要这么干就在回调里另外 `regex.new` 一只。

---

## 七、`crypto` 模块

MD5 / SHA-1 / SHA-256 / SHA-512 / Base64 / AES，底层是仓库里裁剪过的 mbedtls-4.3.0
（只拷了 8 个 .c，见 `mbedtls/README.md`）。逐参数的完整说明在
`script\api\crypto.lua`，这里只说脚本侧最该记住的三件事。

```lua
local sign = crypto.md5("6key_web_new_fanyi" .. key .. text)   -- 32 位小写 hex
local ct   = crypto.aes_encrypt(head, "L4fBtD5fLC9FQw22")       -- AES-128-ECB + PKCS7
sys.publish("serial/tx", crypto.base64_encode(ct) .. "\r\n")
```

* **输入输出都是字节串**：`data` 可以是任意二进制（含 `\0`），不需要是 UTF-8；
  `bytes` 缓冲先 `b:str()` 再传。
* **两种错误分开报**：参数类型 / 算法名写错 → 抛 Lua 错误（脚本 bug，`pcall` 接住）；
  密钥长度不对、密文长度不对齐、PKCS7 填充坏、base64 有脏字符 → 返回
  `nil, "中文原因"`（对端返回脏数据是正常分支）。
* **AES 的默认值**：`mode = "ecb"`、`padding = "pkcs7"`、密钥 16/24/32 字节 =
  AES-128/192/256；`cbc` / `ctr` / `cfb` / `ofb` 要 16 字节 `iv`，流模式不补填充。

**没有 CRC**：mbedtls 只做密码学，不含 CRC。要校验和就在脚本里按位算（`bytes`
负责拼帧），这个模块不掺和。

## 八、`http` 模块

脚本里唯一一个"要等外面世界"的模块。写法是**同步的**，执行是**异步的**：

```lua
sys.task(function()
    local res, err = http.get("https://example.com/")
    if not res then print("失败：" .. err); return end
    print(res.status, #res.body)
end)
```

`http.get` 返回时结果已经在手上；但在等网络的这段时间里，当前协程已经让出去了——
同一帧里的其它协程、`sys.wait` 的定时任务、订阅回调照常跑，界面也不卡。**所以它
只能在 `sys.task` 创建的任务或订阅回调里调用**（脚本顶层没有"暂停"这回事，在那里
调用会报错，和 `sys.wait` 一样）。

实现是"一个出口、两条线程"：

```
脚本协程（界面线程）            httpx 客户端（后台线程）
  http.get(...)
    翻译参数 → curl/ext/httpx
    挂起（LEX_TASK_WAIT_HTTP）  ──> curl_multi + uv_poll 干活
    ……别的协程接着跑……              结果进完成队列，PostMessage 叫醒界面
    结果搬回协程（lua_ext_pump）<──
```

* 后台线程只跑 libcurl 与 libuv，一次都不碰 Lua；
* 完成回调在 `lua_ext_pump` 里执行，也就是**界面线程**，所以往栈上 push 值、拿
  registry 引用都是安全的；
* 结果回来时 `host.wake` 把帧循环敲一下（`uv_lua_host_wake` → `PostMessage`）：
  不敲的话界面闲着时帧循环睡在消息循环里，`http.get` 要等到用户动鼠标才返回；
* 客户端**懒建**：脚本一次都不发请求就不起后台线程。关了脚本（或关串口页）时先
  free 客户端再删任务，在途请求按"静默丢弃、不回调"处理——这条顺序反了就是
  use-after-free。

### `http.get(url[, opts])` / `http.post(url, body[, opts])` / `http.request(opts)`

| 入口 | 方法与用途 |
| --- | --- |
| `http.get(url[, opts])` | 永远是 GET（`opts.method` 不看：写着 get 却发 POST 只会让读代码的人困惑） |
| `http.post(url, body[, opts])` | 永远是 POST；`body` 二进制安全；没写 `Content-Type` 时补 `application/x-www-form-urlencoded` |
| `http.request(opts)` | 全字段可控：`PUT` / `DELETE` / 自定义方法，或把参数集中放在一张表里 |

`opts` 全部可选（`http.request` 里 `url` 必填）：

| 字段 | 默认 | 说明 |
| --- | --- | --- |
| `method` | `GET` | 给了 `body` 又没给 `method` 时按 `POST`（仅 `http.request` / `http.post`） |
| `body` | 无 | 请求体，二进制安全 |
| `headers` | 无 | 数组 `{ "Accept: application/json" }` 或映射 `{ ["Accept"] = "…" }`；混写只认数组部分；最多 32 条 |
| `timeout` | 30000 | 总超时（毫秒），含连接、TLS、等响应 |
| `connect_timeout` | 10000 | 连接阶段超时（毫秒） |
| `follow` | `true` | 是否跟随 3xx |
| `max_redirects` | 5 | 最多跟几次 |
| `verify` | `true` | 校验证书与主机名 |
| `max_body` | 8 MiB | 响应体上限，超过按"响应过大"失败 |
| `user_agent` | `CIMTools/1.0` | |

### 返回值

成功（**含 4xx / 5xx**）：

```lua
res = {
  status  = 200,      -- HTTP 状态码；没拿到响应头时是 0
  body    = "…",      -- 二进制安全，可能含 \0
  headers = "HTTP/1.1 200 OK\r\nServer: …\r\n\r\n",   -- 原始响应头（最后一次响应的）
  ok      = true,     -- 200 <= status < 300
}
```

失败只有一类：**没拿到响应**（连不上、超时、证书、响应过大）。返回 `nil, err`，
`err` 以"哪一类错"开头，脚本里要分支就比这个前缀——别去认 curl 的英文原文
（Schannel 的报错文案会变）：

| 前缀 | 含义 |
| --- | --- |
| `URL 不合法` | 不是 `http://` / `https://`，或地址里有 curl 拒绝的字符 |
| `连接失败` | DNS、拒绝连接、证书校验失败 |
| `超时` | 超过 `timeout` / `connect_timeout` |
| `响应过大` | 超过 `max_body`（或响应头的内部上限） |
| `已取消` / `请求失败` | 关闭脚本时的中止，及其它 |

HTTP 404 **不是**失败：它照样有响应头和响应体，`res.ok = false`。判"业务成功"
用 `res.ok`，判"网络通不通"用 `res` 是否为 nil。

### 并发与让出

* 每个任务各等各的：10 个任务同时 `http.get`，谁先回来谁先继续跑；
* 请求数与协程数同阶（一个协程同时只能等一个请求），上限就是 `sys.task` 的 64；
* 结果最多晚一帧落到脚本里（帧循环 60 Hz 时约 16 ms）；
* `http.pending()` 是在途请求数——排查"脚本好像卡住了"很有用：大于 0 说明在等
  网络，等于 0 说明是别的地方堵了。

### `http.websocket(url[, opts])` —— 持久 WebSocket

```lua
sys.task(function()
    local ws, err = http.websocket("ws://127.0.0.1:18082/echo", {
        timeout = 8000,                              -- 握手总超时（默认 30000）
        headers = { ["X-Device"] = serial.name },    -- 握手附加头，写法同 http.opts
    })
    if not ws then print("连接失败：" .. err); return end
    print(ws:state(), ws:headers())                  -- "open" 与 101 响应头原文

    ws:send("hello")                                 -- Text 帧
    ws:send_binary("\0\1\2ABC")                    -- Binary 帧（二进制安全）
    local data, kind = ws:recv(3000)                 -- "text" / "binary"
    if data then print(kind, #data) else print(kind) end  -- kind 可能是 "超时" / "已关闭：…"

    ws:ping("ping")                                  -- 可选 Ping（负载 ≤ 125 字节）
    ws:close(1000, "bye")                            -- 发送 Close 帧
    data, kind = ws:recv(3000)                       -- 等 CLOSED：(nil, "已关闭：1000 …")
end)
```

* **入口规则与 `http.get` 相同**：`http.websocket` 握手要等网络，只能在 `sys.task`
  任务或订阅回调里调用；握手期间当前协程挂起、其它协程照跑，界面不卡。后台复用
  同一个 `httpx` 客户端线程（懒建），事件经 `lua_ext_pump` 的 `lex_http_pump`
  回到界面线程。
* `ws:recv([timeout_ms])`：省略 / 负数 = 永久等；`0` = 不等待（有排队消息就取，
  否则立刻 `nil, "超时"`，顶层也能调）；`> 0` = 超时毫秒（到期由
  `lua_ext_next_due` 排醒，返回 `nil, "超时"`）。等待中的协程挂
  `LEX_TASK_WAIT_WS`，收到完整消息（分片在 C 侧按 `message_start / message_done`
  聚合）或 CLOSED 时被唤醒；关闭后 `recv` 始终返回 `nil, "已关闭：…"`。
* `ws:send(text)` / `ws:send_binary(data)` / `ws:ping(data)` 只入队并立即返回
  `true`；连接已关闭/内存不足返回 `nil, err`；单条发送/接收上限 16 MiB；
  Ping 负载 ≤ 125 字节。接收队列最多缓存 256 条 / 16 MiB（超出丢最旧），
  单条接收消息超过 16 MiB 会以 Close 1009 关闭连接。
* `ws:close([code[, reason]])`：默认 `1000`，原因 ≤ 123 字节；之后用 `recv` 等
  服务端 Close / 宽限结束拿 `nil, "已关闭：…"`；`ws:state()` 为
  `"connecting" / "open" / "closing" / "closed"`。
* 握手失败返回 `nil, err`：`URL 不合法`（非 `ws://` / `wss://`）、`连接失败`、
  `超时`、`握手失败：HTTP 403`（非 101）、`请求失败`。`wss://` 走 Schannel，
  `opts.verify = false` 可跳过自签证书校验。
* **生命周期**：连接从建立到 CLOSED 期间由 registry 锚点保活（回调的 user 指针
  指向用户数据）；CLOSED 后解锚点交给 `__gc`。`sys.exit` / 停止脚本 /
  `lua_ext_stop_all` 会调 `lex_http_stop_all`：取消在途 HTTP 请求、给所有 WS 发
  Close(1000) 并清空接收队列；关闭虚拟机时先 `httpx_client_free` 再摘掉所有 WS
  用户数据，回调不会在任务删除后触发。

### 没做的接口（刻意）

| 接口 | 为什么不做 |
| --- | --- |
| `http.get(url, on_done)` 回调式 | 能 yield 的协程已经把"异步"表达完了。要"发完就不管"，写 `sys.task(function() http.post(…) end)` 即可，语义一样清楚，还少一条要维护的路径 |
| `http.cancel()` | 取消的语义是"协程还要继续往下跑"，而脚本里没有"终止这个任务"的手段；关脚本时统一中止就够了 |
| 连接池 / keep-alive 旋钮 | curl multi 自己管连接复用；脚本要的是"发一个请求拿一个结果"，多一组旋钮只会让人调错 |
| 强制 HTTP/2 | 现在固定 HTTP/1.1（`CURLOPT_HTTP_VERSION`）：多数串口调试场景对面就是个小设备，1.1 足够，少一层排障变量 |

### 注意

* `https://` 走 Windows 自带的 Schannel，证书用**系统证书库**校验，不随程序带 CA。
  自签证书的调试服务要显式 `verify = false`；
* 响应头是原样字符串，没做解析：要取某个字段自己按 `\r\n` 切，头名大小写不敏感；
* 有跳转时 `body` / `headers` 是**最后一次**响应的；
* 请求头只发给本机之外的服务时要注意别把 `X-Token` 之类的凭据打进日志（`print`
  的就是日志）。

---

## 九、`mqtt` 模块

MQTT 3.1 / 3.1.1 / 5.0 客户端，底层是 `mosquitto/`（Mosquitto 2.1.4 客户端 + mbedTLS
TLS）与 `mosquitto/ext/mqttx`（libuv 后台线程封装）。写法和 `http` 一样：协程里同步写、
后台异步跑，等网络期间当前协程让出，界面和其它协程照跑。**只能在 `sys.task` 创建的任务
或订阅回调里调用**（顶层调用会报错）。

```lua
sys.task(function()
    local conn, err = mqtt.connect({ host = "127.0.0.1", port = 1883 })
    if not conn then print("连接失败：" .. err); return end
    conn:subscribe("dev/+/temp", 1)
    conn:publish("dev/a/temp", "25.3", { qos = 1 })
    local msg, merr = conn:recv(3000)     -- {topic=, payload=, qos=, retain=, mid=}
    if msg then print(msg.topic, msg.payload) end
    conn:disconnect()
end)
```

逐参数的完整说明见 `script\api\mqtt.lua`，示例 `examples/mqtt-basic.lua`、
`examples/mqtt-tls.lua`，自测 `tests/mqtt_test.lua`（本地 broker 用
`build/verify/mqtt_server.py`，说明见 `lua/tests/README.md`）。

### `mqtt.connect(opts)`

| 字段 | 默认 | 说明 |
| --- | --- | --- |
| `host` | **必填** | broker 域名或 IP |
| `port` | 1883 | 1..65535 |
| `client_id` | 自动生成 | `clean_start = false` 时必须给非空值 |
| `username` / `password` | 无 | 连接账号 |
| `keepalive` | 60 | 心跳秒数 0..65535；`0` 关闭心跳 |
| `clean_start` | `true` | 是否清理旧会话 |
| `protocol` | `"3.1.1"` | `"3.1"` / `"3.1.1"` / `"5"`，也认数字 `3` / `4` / `5` |
| `timeout` | 10000 | 连接 + TLS 握手 + 等 CONNACK 的总超时毫秒 |
| `tls` | `false` | 启用 MQTT over TLS（mbedTLS） |
| `ca_file` / `ca_path` | 无 | CA PEM 文件 / 目录；`tls=true` 且都为空时用 Windows 系统证书库 |
| `cert_file` / `key_file` | 无 | 客户端证书 / 私钥 PEM，必须成对给（私有才认） |
| `verify` | `true` | 校验证书链与主机名；`false` 跳过全部证书校验 |
| `insecure` | `false` | 只跳过主机名校验，仍校验证书链 |
| `tls_version` | 无 | `"tlsv1.2"` / `"tlsv1.3"`；省略允许 1.2 / 1.3 |
| `will` | 无 | 遗嘱消息 `{ topic=, payload=, qos=, retain= }`（`topic` 必填） |

成功返回 `conn`，失败返回 `nil, err`（网络 / TLS / CONNACK 失败以 `"连接失败："` 开头，
参数不对则直接是中文说明）。连接对象内嵌在 Lua userdata 里，`tostring(conn)` 为
`mqtt.conn(host:port)`；握手成功后以 registry 锚点保活，断开 / 失败 / 停止脚本时释放。

### `conn` 方法

| 方法 | 返回 | 说明 |
| --- | --- | --- |
| `conn:publish(topic, payload[, opts])` | `true` 或 `nil, err` | `opts = { qos=0, retain=false, timeout=30000 }`，也可直接写 QoS 数字作第 3 参数；`payload` 二进制安全，单条 ≤ 16 MiB；QoS1 等 PUBACK、QoS2 等 PUBCOMP、QoS0 等写出回调 |
| `conn:subscribe(topic[, qos\|opts])` | 授权 QoS 或 `nil, err` | `opts = { qos=0, timeout=30000 }`；支持 `+` / `#` 通配符；等 SUBACK，被拒返回 `nil, err` |
| `conn:unsubscribe(topic[, opts])` | `true` 或 `nil, err` | `opts = { timeout=30000 }`；等 UNSUBACK |
| `conn:recv([timeout_ms])` | `msg` 或 `nil, err` | `msg = { topic, payload, qos, retain, mid }`；省略/负数永久等，`0` 不等待（有排队消息就取，否则立刻 `nil, "超时"`），`>0` 最多等这么多毫秒；队列空且连接已断开时返回 `nil, 关闭原因`（通常 `"连接已关闭"`） |
| `conn:disconnect()` | `true` 或 `nil, err` | 发送 DISCONNECT 并异步关闭；立即返回 `true`，关闭完成前 `recv` 仍可取队列中已到达的消息 |
| `conn:state()` | 字符串 | `"connecting"` / `"connected"` / `"disconnected"` |

行为要点：

* **每个连接上 `publish` / `subscribe` / `unsubscribe` 同一时刻只能有一个在等确认**，
  再提交会返回 `nil, "连接上已有未完成的操作"`；`recv` 不受此限制，只消费消息队列；
* 每个连接一个接收队列，最多缓存 **512 条 / 32 MiB**，超出丢最旧；`recv` 的
  `payload` 二进制安全（可含 `\0`），`topic` 可能包含多段 `/`；
* `recv` 超时返回 `nil, "超时"`，连接关闭后队列取空返回关闭原因；`disconnect()` 之后
  再 `publish` / `subscribe` / `unsubscribe` / `disconnect` 返回 `nil, err`；
* **TLS 说明**：`ca_file` 省略时用 Windows 系统证书库；自签调试给 `ca_file`，且要求
  主机名与证书 SAN / CN 匹配（`localhost` / `127.0.0.1`）。`insecure = true` 仍校验证书链、
  只跳过主机名匹配（mbedTLS 里显式 `set_hostname(NULL)`）；`verify = false` 才完全跳过
  证书校验（仅调试用）。`tls_version` 只接受 `"tlsv1.2"` / `"tlsv1.3"`；
* **协议**：`protocol = "5"` 支持基本 CONNECT / SUBSCRIBE / PUBLISH / 断开；不暴露
  MQTT 5 property、共享订阅等高级参数。`protocol = "3.1"` / `"3.1.1"` 走标准 3.x 流程；
* **不自动重连**：断线后连接对象进入 `"disconnected"`，要重连就重新 `mqtt.connect`。

---

## 十、脚本输出与日志视图

* 脚本运行期间，这一路串口收到的数据**不显示**在日志视图里（数据只走
  `serial/rx`）。屏幕上看到的只有脚本自己的 `print`；
* `print` 的输出走"接收数据"同一条排版路径：ASCII 视图原样、HEX 视图照样按字节
  显示，状态栏的「☑显示时间」开着时每行前面有时间戳；
* 停止脚本后，日志视图恢复显示串口原始数据；
* 脚本里的运行时错误（回调抛错、`sys.task` 里的错误）也走 `print` 的同一条路，
  以 `脚本错误：…` 开头；
* 脚本的 `print` 不计入"接收字节"读数，但 `serial/tx` 写出的字节计入 Tx。

---

## 十一、生命周期与线程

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
* **HTTP 有一条例外线程**：`http` 客户端（libuv 事件循环 + curl multi）跑在自己的
  后台线程上，Lua 侧仍然只有界面线程一个执行者——结果经 `lua_ext_pump` 搬进协程。
  客户端是懒建的，脚本不发请求就不会有这条线程；关脚本时 join 之后再释放虚拟机，
  在途请求静默丢弃。**WebSocket 复用同一条线程**（`httpx_ws_*`）：握手、`curl_ws_send`
  与帧接收都在后台线程跑，事件经完成队列回到 `lex_http_pump`；`stop_all` 会发出
  Close 并清掉在途任务，虚拟机销毁时不会回调已释放的协程。
* **MQTT 同理有后台线程**：`mosquitto/ext/mqttx` 为一个 `mqttx_client` 启动一条 libuv
  线程（懒建，脚本不连 MQTT 就不起）。线程里跑 mosquitto 非阻塞 socket + mbedTLS 握手，
  事件回队后由 `lex_mqtt_pump` 在界面线程分发给 `LEX_TASK_WAIT_MQTT` 的协程；
  `lex_mqtt_stop_all` 销毁所有连接、`lex_mqtt_shutdown` 释放客户端线程，
  `lua_ext_alive` 把 `mq_busy`（已连接会话数）算作仍在运行。

### 宿主侧接口：中断、存活、停止

串口页的脚本是"用户点 ▶ 就跑、点 ❚❚ 就停"，跑起来之后用户只能等；lua 终端页
（`src/term/`）不一样，它得能在脚本跑到一半时把人叫停。为此有三个接口：

| 接口 | 作用 | 调用线程 |
| --- | --- | --- |
| `lua_ext_set_guard(vm, fn, user, count)` | 每 `count` 条指令问一次 `fn`，返回 false 就抛 Lua 错误把这段代码掐断 | 任意（内部只是记指针 + 装钩子） |
| `lua_ext_alive(vm)` | 脚本是不是**还没结束**：没跑完的协程、在途请求。订阅不算 | **虚拟机自己的线程** |
| `lua_ext_subscribed(vm)` | 有没有挂着的订阅（脚本可能已经结束，回调还在） | **虚拟机自己的线程** |
| `lua_ext_stop_all(vm)` | 一次收掉所有协程、订阅与定时表；返回是否真收到东西 | **虚拟机自己的线程**，且不在 resume 中 |
| `lua_ext_set_argv(vm, argc, argv)` | 设置这次的 `sys.argv`（跑脚本前调） | **虚拟机自己的线程** |
| `lua_ext_exit_pending` / `_code` / `_message` / `_clear_exit` | `sys.exit` 的收尾：报告 + `stop_all` + 清除 | 报告在虚拟机线程 |

`lua_ext_pump` 还会**返回本轮 resume 的协程数**。这不是装饰：终端页的虚拟机跑在
自己的线程里，协程往前走了几步界面是不知道的，帧循环睡着时 `sys.write` 画的进度条
就只能等下一个偶然事件（光标闪烁 0.53 秒）才被画出来——看着像"一秒刷新一次"。
宿主拿这个返回值判断"这一轮真动了东西"，再决定要不要叫醒帧循环（`cui_app_wake`）。

`alive` 与 `subscribed` 是**两条不同的信息**，别合并：`sys.subscribe` 之后脚本顶层
就返回了——没有协程、没有正在执行的函数，按"脚本是否结束"的标准它就是结束了；
但订阅还在，串口来数据仍会跑回调。终端页用 `alive` 决定"锁不锁输入行"（订阅
不该把输入锁死），用 `subscribed` 在状态栏显示"监听中"。

四点容易踩的：

* **守卫是按指令数触发的**，只对"正在算"的代码有效。`while true do end` 会在
  几毫秒内被掐断，但 `while true do sys.wait(2000) print('x') end` 每次恢复只跑
  几十条指令就睡回去，攒够 `count` 要好几秒——用户会觉得 Ctrl+C 失灵。这种
  "没有正在跑的一段、只有一堆挂着的协程"的情况，正确做法是 `lua_ext_stop_all`。
* **中断标志要"消费掉"**。宿主自己的 `stop` 位如果一直挂着，之后每个协程一启动
  就被杀，脚本再也跑不起来；如果在错误的时机清掉，又会把"停在 sys.wait 里"的
  那一次悄悄丢掉。约定是：钩子读到停止位就清位并返回 false，一次中断只掐断它
  撞上的那一段。
* **虚拟机不能跨线程**（"谁建谁用"）。终端页给每条标签配一个线程，界面线程只做
  submit / interrupt / drain / busy 查询，所以 `alive` 的结果由终端线程缓存一份，
  界面读缓存而不是直接问 `lua_ext_alive`。
* **`sys.exit` 的收尾必须由宿主做**。Lua 侧只能抛错掐断当前这一段，而
  `lua_ext_stop_all` 会 unref registry 引用与协程，**不能在 resume 进行中做**
  （从订阅回调里 exit 时正处在嵌套 resume 里）。约定：`sys.exit` 只置
  `exit_pending` + 抛错，宿主拿回控制权后读 pending → 报告 → `stop_all` →
  `clear_exit`。顺带一个细节：协程报错路径要先看 `exit_pending`，否则
  `sys.exit` 会先被打成"脚本错误"再被收尾，用户看到一条假报错。

---

## 十二、上限与已知限制

| 项目 | 上限 | 超出时 |
| --- | --- | --- |
| 脚本大小 | 1 MB | 编辑器转只读预览，拒绝保存与运行；用外部编辑器改完存盘会自动刷新 |
| 主题长度 | 191 字节 | `sys.publish` / `sys.subscribe` / `sys.request` 报错（三处同一套检查） |
| 协程数 | 64 / 虚拟机 | `sys.task` 与订阅回调被丢弃并报错 |
| 订阅数 | 32 / 虚拟机 | `sys.subscribe` 报错 |
| 缓存主题数 | 32 / 虚拟机 | 挤掉最早的一条 |
| 主题处理者 | 16 / 虚拟机 | 内部注册，正常不会到上限 |
| 正则模式长度 | 8192 字节 | `regex.new` 报错；括号嵌套上限 64 层 |
| JSON 嵌套深度 | 100 层 | 编码/解码报错（`depth` 可调） |
| 请求头条数 | 32 | `http.*` 报错（提交前，不会发半个请求出去） |
| 响应体 | 8 MiB（`max_body` 可调） | 按"响应过大"失败，半截数据不会当成功返回 |
| MQTT 单条负载 | 16 MiB | `publish` 返回 `nil, "消息过大（最大 16 MiB）"` |
| MQTT 接收队列 | 512 条 / 32 MiB（每连接） | 丢最旧的消息 |
| MQTT 在等确认的操作 | 每连接同时 1 个 `publish` / `subscribe` / `unsubscribe` | 再提交返回 `nil, "连接上已有未完成的操作"` |

其它已知限制：

* 没有取消订阅的接口（停止脚本即全部失效）；
* MQTT 不支持自动重连、离线消息存储、WebSocket / SOCKS5 / SRV 代理与 TLS 客户端私钥口令；
  单条发布/订阅失败不会自动重试，由脚本按 `nil, err` 自行处理。
* `sys.request` 的超时精度取决于帧循环：到期后要等下一帧 `pump` 才唤醒（界面静止
  时会用 `lua_ext_next_due` 排醒，所以也不会迟到很久），不是硬实时定时器；
* 标准库是 `luaL_openlibs` 全开（含 `io`、`os`），脚本是用户自己写的本地文件，
  没有做沙箱；不要运行来路不明的脚本；
* `print` 单行超过 2 KB 会截断；
* 同一主题的多次发布不会合并，收得慢的一方（回调里 `sys.wait` 很久）会按顺序
  逐条跑，没有丢弃策略；
* pcre2 的 **JIT 没启用**（`pcre2/src/config.h` 里 `#undef SUPPORT_JIT`），全是解释
  执行：脚本碰到的文本都是几十字节到几 KB，够用；真要做长日志批处理，先按
  `serial/rx` 分帧、别一次性丢几十 MB 给一条模式；
* `json.encode` 的实数按 jansson 的规则输出（默认 17 位有效数字，`0.1` 打出来是
  `0.10000000000000001`）。要和别的系统比对文本，用 `precision` 定死位数；
* `serial.ports()` 走 SetupAPI，在慢机器上要几十毫秒（界面线程）：进脚本启动时
  调一次没问题，别放在 `sys.wait` 循环里当心跳；
* 脚本改线路参数是**立刻写 DCB**：这一路正在收数据时改波特率，后续字节会变成
  乱码——设备端的速率也得跟着改，两边对不上时先用 `serial.clear("in")` 清掉
  半帧。脚本取不到 `win_serial_flush()`，要等发完就
  `while serial.out_waiting() > 0 do sys.wait(5) end`。
