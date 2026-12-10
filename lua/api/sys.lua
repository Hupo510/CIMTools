---@meta

---
---串口脚本的系统模块：消息总线 + 协程任务。
---
---每路串口各有一个独立的 Lua 虚拟机，`sys` 表与它里面的订阅、缓存、协程也只属于
---那一路：COM3 上跑的脚本收不到 COM5 的字节。
---
---## 主题
---
---主题是 `/` 分隔的多段字符串，例如 `serial/rx`、`sensors/imu/acc`。
---订阅与 `sys.request` 的等待条件里可以用两条 MQTT 通配规则：
---
---| 写法 | 含义 | 例子 |
---| --- | --- | --- |
---| `+` | 恰好匹配一段 | `sensors/+/acc` 匹配 `sensors/imu/acc`，不匹配 `a/b/acc` |
---| `#` | 本段及其后所有段，必须放最后 | `serial/#` 匹配 `serial/tx`、`serial/rts/get` |
---
---发布不认通配符：`sys.publish("a/#", …)` 只是往这个字面主题上发，没人会收到。
---
---@class sys
sys = {}

---
---发布一条消息到主题。
---
---`data` 的转换规则：
---  * `string` —— 原样按字节发，可以含 `\0`（串口二进制就用它）；
---  * `table` —— 当字节数组，每个元素取低 8 位，如 `{0xAA, 0x55, 13, 10}`；
---  * `number` / `boolean` / `nil` —— 转成 `tostring()` 的文本。
---
---发布同时做三件事：执行该主题的处理者（`serial/tx` 等）、派发给所有匹配的
---订阅者、把值缓存起来供后面的 `sys.request` 直接取（相当于 MQTT 的 retained）。
---有处理者的主题（`serial/tx`、`serial/rts/set`…）不缓存：它们的"值"是一次动作。
---
---@param topic string 主题，不能为空
---@param data any 要发布的数据，见上面的转换规则
---@return boolean ok 转换成功为 `true`；值为无法转成字节串的类型时为 `false`，且什么都没发
function sys.publish(topic, data) end

---
---订阅一个主题（可带 `+` / `#` 通配符）。
---
---每次有匹配的发布，都会**新开一个协程**跑 `func`，所以回调里可以 `sys.wait`；
---回调是异步的，`sys.publish` 返回时它可能还没跑完。
---
---目前没有取消订阅的接口：停止脚本（或关闭串口）时统一清掉。
---
---@param topic string 主题；为空、长度 ≥ 192 字节、或订阅数已满 32 条会报错
---@param func fun(topic: string, data: string) 回调，两个参数都是字符串；`data` 二进制安全
---@return boolean ok 订阅成功为 `true`
function sys.subscribe(topic, func) end

---
---取一个主题当前的值，**直接返回**；没有值可给时挂起当前协程，等下一次发布。
---
---取值顺序：
---  1. 主题挂着自己的取值函数（`serial/rts/get`、`serial/dtr/get`）→ 当场读，返回数字；
---  2. 之前有人发布过这个主题 → 返回缓存的那份数据（字符串）；
---  3. 两者都没有 → 挂起当前协程，直到有人发布匹配的主题（或超时）。
---
---`timeout` 只影响第 3 种情况：
---
---| 写法 | 行为 |
---| --- | --- |
---| `sys.request("t")` | 永久等，直到有人发布 |
---| `sys.request("t", 500)` | 最多等 500 ms，没等到返回 `nil` |
---| `sys.request("t", 0)` | 不等，没有值就当场 `nil` |
---| `sys.request("t", -1)` | 同省略，永久等 |
---
---超时返回 `nil`，不抛错，也没有第二个"超时"返回值。
---在脚本顶层（不在 `sys.task` 里）调用第 3 种情况没有"下一次"可等，直接返回 `nil`；
---要等就把代码放进 `sys.task`。
---
---@param topic string 主题；可用 `+` / `#` 匹配缓存
---@param timeout? integer 超时毫秒数，省略 = 永久
---@return string|integer|nil value 缓存/等到的数据，或处理者当场读出的数字；超时/无值时为 `nil`
function sys.request(topic, timeout) end

---
---创建一个协程并**立即启动**，`...` 原样传给 `func`。
---
---创建后会马上跑到第一次 `sys.wait` / `sys.request` 挂起为止；之后由宿主每帧推进。
---`func` 里抛错会让这个协程结束，错误打到日志视图，其它协程继续跑。
---一个虚拟机最多同时挂 64 个协程（含订阅回调），超出时新任务被丢弃并报错。
---
---@param func fun(...) 任务函数
---@param ... any 传给 `func` 的参数
function sys.task(func, ...) end

---
---在协程里等待 `ms` 毫秒。
---
---精度按帧走（约 16 ms 一帧）；`sys.wait(0)` 表示"下一帧就回来"，可以用来让出。
---**只能在 `sys.task` 创建的任务或订阅回调里调用**：脚本顶层没有"暂停"这回事，
---在那里调用会报错。
---
---@param ms? integer 等待毫秒数，默认 0
function sys.wait(ms) end

return sys
