---@meta

---串口：当前这一路的线路参数、状态线、收发，以及端口枚举。
---
---一个串口页 = 一路串口 = 一个虚拟机，所以 `serial` 操作的就是**这一路**，不需要
---传口名。脚本运行期间串口由宿主打开着；状态栏临时关闭、拔线重连时这些接口会
---返回 `nil, "串口未打开"`（不抛错——脚本可能在串口关着的时候跑心跳）。
---
---## 两种写法，同一份实现
---
---```lua
---serial.write("AT\r\n")                 -- 函数
---sys.publish("serial/tx", "AT\r\n")    -- 主题（发布即动作）
---```
---
---`serial/tx` 的处理者与 `serial.write()` 落到同一个宿主写口，状态栏的 Tx 读数
---也只算一次。RTS / DTR 同理。
---
---## 没封装的接口（刻意，不是漏）
---
---| C 接口 | 为什么不在脚本里 |
---| --- | --- |
---| `win_serial_open` / `close` / `destroy` | 串口生命周期归宿主：状态栏的电源开关、拔线重连都在管它。脚本关掉会让收包线程、原始日志、界面状态一起乱 |
---| `win_serial_configure` / `configure_timeouts` | `set_*` 的内部步骤，单独调没有意义 |
---| `win_serial_wait_rx` / `cancel_*` | 收包线程的睡眠与取消原语，脚本在界面线程，定时用 `sys.wait` |
---| `win_serial_read` | 收包线程独占驱动缓冲，脚本再读会抢走半包。收数据请订阅 `serial/rx` |
---| `win_serial_flush` | 内部是 `while (out_waiting) Sleep(50)`，会卡住界面。用 `while serial.out_waiting() > 0 do sys.wait(5) end` |
---
---## 主题一览
---
---| 主题 | 方向 | 数据 | 说明 |
---| --- | --- | --- | --- |
---| `serial/tx` | 只写 | 字符串 / 字节数组 | 往串口写。串口没开或写失败时日志里说一句，脚本不崩 |
---| `serial/rx` | 只读 | 字符串 | 串口收到的原始字节；脚本运行期间只进这里，不刷日志视图 |
---| `serial/rts/set` | 只写 | `1` / `0`（也认 `true` `"on"`） | 置位 / 清零 RTS |
---| `serial/rts/get` | 只读 | 数字 `0` / `1` | `sys.request` 当场取值 |
---| `serial/dtr/set` | 只写 | 同上 | 置位 / 清零 DTR |
---| `serial/dtr/get` | 只读 | 数字 `0` / `1` | 同上 |
---
---@class serial
serial = {}

---
---当前这一路串口的口名，例如 `"COM3"`。只读。
---@type string
serial.name = ""

---
---模块版本号，目前是 `"1.1"`。只读。
---@type string
serial.version = ""

---串口是否打开着（状态栏的电源开关临时关掉时为 `false`）。
---@return boolean
function serial.is_open() end

---
---当前配置的一份快照。字段与下面那些读写接口一一对应，可以直接 `json.encode`。
---
---串口没打开时只有 `name` 与 `open = false` 两个字段，其余为 `nil`。
---
---`last_error` 读的是库内记下的最近一次错误，**不清除**；要"读了就清"用
---`serial.error()`。
---
---@class serial_info
---@field name string               当前口名
---@field open boolean               是否打开
---@field baud integer|nil           波特率
---@field data_bits integer|nil      数据位 5..8
---@field parity string|nil          `"none"` / `"odd"` / `"even"` / `"mark"` / `"space"`
---@field stop_bits number|nil       1 / 1.5 / 2
---@field flow serial_flow|nil       流控开关
---@field timeout serial_timeouts|nil 三个超时（毫秒）
---@field rts boolean|nil            RTS 当前电平（读驱动，不是缓存）
---@field dtr boolean|nil            DTR 当前电平
---@field last_error integer|nil     最近一次错误的 Windows 错误码，不清除
---@return serial_info
function serial.info() end

-- ---------------------------------------------------------------------------
-- 线路参数：不传参数 = 读，传了 = 写。写成功返回**写入后的当前值**；失败返回
-- nil + 原因（例如驱动不接受这个速率）。
-- ---------------------------------------------------------------------------

---
---波特率。可写范围 50..4000000。
---@param rate integer|nil
---@return integer|nil, string|nil
function serial.baud(rate) end

---
---数据位，只能是 5 / 6 / 7 / 8。
---@param n integer|nil
---@return integer|nil, string|nil
function serial.data_bits(n) end

---
---校验方式：`"none"` / `"odd"` / `"even"` / `"mark"` / `"space"`（也认首字母与
---数字 0..4）。读侧永远返回单词。
---@param p string|integer|nil
---@return string|nil, string|nil
function serial.parity(p) end

---
---停止位：1 / 1.5 / 2（也认字符串 `"1.5"`）。
---@param n number|string|nil
---@return number|nil, string|nil
function serial.stop_bits(n) end

---
---三个超时，单位毫秒。`-1` = 驱动默认，`0` = 读立即返回 / 写不限时。
---
---```lua
---local t = serial.timeout()        -- {read=…, write=…, inter=…}
---serial.timeout{ read = 100 }      -- 只改读超时，其余不动
---serial.timeout(100)               -- 简写：只改读超时
---```
---
---@class serial_timeouts
---@field read integer    读总超时
---@field write integer   写总超时
---@field inter integer   字节间隔超时（仅当读超时 > 0 时生效）

---@param opt serial_timeouts|integer|nil
---@return serial_timeouts|nil, string|nil
function serial.timeout(opt) end

---
---流控开关。读写合一；写的时候只改表里给出的那几项。
---
---```lua
---serial.flow{ rts_cts = true }             -- 开硬件流控
---serial.flow{ rts_cts = false, xon_xoff = true }
---```
---
---`rs485` 开着时 `win_serial` 会把 RTS 交给 TOGGLE 并关掉 CTS 流控，这两个同时
---开没有意义——要什么组合由调用方决定，模块不替你做减法。
---
---@class serial_flow
---@field rs485 boolean    RS485 模式
---@field rts_cts boolean  RTS/CTS 硬件流控
---@field dsr_dtr boolean  DSR/DTR 硬件流控
---@field xon_xoff boolean XON/XOFF 软件流控

---@param opt serial_flow|nil
---@return serial_flow|nil, string|nil
function serial.flow(opt) end

---
---驱动缓冲区大小（`SetupComm` 的建议值，驱动可以不理）。必须在串口打开后调用。
---@param receive_size integer
---@param transmit_size integer
---@return boolean|nil, string|nil
function serial.buffer(receive_size, transmit_size) end

---
---手动发一个 XON（`true`）或 XOFF（`false`）字符，配合软件流控用。
---@param on boolean|integer|string
---@return boolean|nil, string|nil
function serial.xon(on) end

-- ---------------------------------------------------------------------------
-- 队列与状态线
-- ---------------------------------------------------------------------------

---
---驱动输入队列里还有多少字节**没被宿主读走**。宿主已经读到环形缓冲的那部分
---不算在这里（那些已经在 `serial/rx` 里了）。
---@return integer|nil, string|nil
function serial.in_waiting() end

---
---驱动输出队列里还有多少字节没发完。
---@return integer|nil, string|nil
function serial.out_waiting() end

---CTS（清除发送）电平。没打开返回 `nil`——"读不到"和"读到低电平"不是一回事。
---@return boolean|nil, string|nil
function serial.cts() end

---DSR（数据装置就绪）电平。
---@return boolean|nil, string|nil
function serial.dsr() end

---RI（振铃指示）电平。
---@return boolean|nil, string|nil
function serial.ri() end

---CD（载波检测）电平。
---@return boolean|nil, string|nil
function serial.cd() end

---
---RTS：不传参数 = 读，传了 = 写。写完**回读**再返回，所以拿到的是线上的实际
---状态（流控接管时可能与你设的不同）。
---@param on boolean|integer|string|nil
---@return boolean|nil, string|nil
function serial.rts(on) end

---
---DTR：同上。注意 DTR 翻转会让 Arduino / ESP32 这类板子复位。
---@param on boolean|integer|string|nil
---@return boolean|nil, string|nil
function serial.dtr(on) end

---
---最近一次错误的 Windows 错误码，**读一次就清**。不想清就用 `serial.info().last_error`。
---@return integer|nil, string|nil
function serial.error() end

-- ---------------------------------------------------------------------------
-- 动作
-- ---------------------------------------------------------------------------

---
---往串口写。接受字符串（可以含 `\0`）、数字、布尔、字节数组：
---
---```lua
---serial.write("AT\r\n")
---serial.write({ 0xAA, 0x55, 0x01 })
---serial.write(bytes.new{ 0xAA, 0x55 })
---```
---
---返回写出的字节数。串口没开返回 `nil, "串口未打开"`；只写进去一部分返回
---`nil, "只写进去 n/m 字节"`（对端满 / 流控卡住时会发生）。
---@param data string|number|boolean|table
---@return integer|nil, string|nil
function serial.write(data) end

---
---清缓冲。`"in"` = 接收（连同宿主还没读走的那一批一起丢），`"out"` = 发送
---（中止正在发的，对端会收到半帧），省略或 `"both"` = 两个都清。
---
---清接收是**主动丢数据**：正在分帧的脚本别在中途清。
---@param what string|nil
---@return boolean|nil, string|nil
function serial.clear(what) end

---
---置 / 清 BREAK（拉低 TXD）。名字只能缩写成 `brk`——`break` 是 Lua 关键字。
---@param on boolean|integer|string|nil
---@return boolean|nil, string|nil
function serial.brk(on) end

-- ---------------------------------------------------------------------------
-- 端口枚举
-- ---------------------------------------------------------------------------

---
---一个枚举出来的串口。
---@class serial_port
---@field name string         口名，例如 `"COM3"`
---@field description string  设备描述，例如 `"USB-SERIAL CH340"`
---@field id string           设备实例 ID
---@field time integer        最近接入的 Unix 秒（0 = 系统没给）

---
---枚举本机的串口（走 SetupAPI）。默认按接入时间降序——刚插上的排最前；传
---`false` 保持系统返回的顺序。
---
---`time` 是**转换过的 Unix 秒**，不是 FILETIME 的 100ns 计数：后者现在约 1.3e17，
---超过 double 能精确表示的 2^53，脚本里比大小会莫名其妙地相等。
---
---```lua
---for _, p in ipairs(serial.ports()) do
---    print(p.name, p.description, p.time)
---end
---```
---
---@param sort boolean|nil
---@return serial_port[]
function serial.ports(sort) end

return serial
