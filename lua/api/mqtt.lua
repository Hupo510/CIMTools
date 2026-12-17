---@meta

---
---MQTT 客户端：**在协程里同步地写，在后台异步地跑**。
---
---```lua
---sys.task(function()
---  local conn, err = mqtt.connect({ host = "127.0.0.1", port = 1883 })
---  if not conn then print("连接失败：" .. err); return end
---  conn:subscribe("dev/+/temp", 1)
---  conn:publish("dev/a/temp", "25.3", { qos = 1 })
---  local msg = conn:recv(3000)
---  if msg then print(msg.topic, msg.payload) end
---  conn:disconnect()
---end)
---```
---
---## 为什么必须写在任务里
---
---`mqtt.connect` 返回时握手已经完成，看上去是阻塞的；但等网络的这段时间里当前
---协程已经让出去了——同一帧里的其它协程、`sys.wait` 的定时任务、订阅回调照常
---跑，界面也不会卡。和 `http` 一样，这些接口只能在 `sys.task` 创建的任务或
---订阅回调里调用（顶层调用会报错）。
---
---## 线程与生命周期
---
---底层是 `mosquitto/ext/mqttx`（libuv 后台线程 + libmosquitto + mbedTLS）：
---所有 MQTT / TLS 调用都在后台线程执行，结果经事件队列回到界面线程再唤醒协程。
---连接从建立到断开期间由 registry 锚点保活；断开 / 连接失败 / 脚本停止 /
---虚拟机关闭时自动释放，连接会在后台线程收尾。
---
---**一个连接上 `publish` / `subscribe` / `unsubscribe` 同一时刻只能有一个在等
---确认**（再提交会返回 `nil, "连接上已有未完成的操作"`）；`recv` 不受此限制，
---只消费消息队列。每个连接自带一个接收队列（最多 512 条 / 32 MiB，超过丢最旧）。
---
---## 返回与错误
---
---成功返回对应结果，失败返回 `nil, err`（`err` 是中文说明，可直接打印或按前缀
---判断）。`recv` 的失败额外固定有 `"超时"`，连接关闭后返回关闭原因（通常为
---`"连接已关闭"`）。连接失败的错误以 `"连接失败："` 开头。
---
---@class mqtt
mqtt = {}

---
---模块版本号，目前是 `"1.0"`。只读。
---@type string
mqtt.version = ""

---
---连接参数。除 `host` 外全部可选。
---
---```lua
---local conn, err = mqtt.connect({
---  host = "broker.example.com", port = 8883,
---  client_id = "device-01", username = "dev", password = "secret",
---  keepalive = 60, clean_start = true, protocol = "3.1.1",
---  tls = true, ca_file = "C:\\certs\\ca.pem", verify = true,
---  will = { topic = "device/01/status", payload = "offline", qos = 1, retain = true },
---  timeout = 8000,
---})
---```
---
---@class mqtt.connect.opts
---@field host string 必填，broker 地址（域名或 IP）
---@field port? integer 端口 1..65535，默认 `1883`
---@field client_id? string 客户端 ID；`clean_start = false` 时必须给非空值，否则自动生成
---@field username? string 用户名
---@field password? string 密码
---@field keepalive? integer 心跳秒数 0..65535，默认 `60`；`0` 表示关闭心跳
---@field clean_start? boolean 是否清理旧会话，默认 `true`
---@field protocol? "3.1"|"3.1.1"|"5"|3|4|5 协议版本，默认 `"3.1.1"`（`4`）
---@field timeout? integer 连接 + TLS 握手 + 等 CONNACK 的总超时毫秒，默认 `10000`
---@field tls? boolean 是否启用 TLS（MQTT over TLS），默认 `false`
---@field ca_file? string CA 证书 PEM 文件；`tls = true` 时省略或传空串会用 Windows 系统证书库
---@field ca_path? string 额外 CA 证书目录
---@field cert_file? string 客户端证书 PEM（可选，必须与 `key_file` 成对）
---@field key_file? string 客户端私钥 PEM（可选，必须与 `cert_file` 成对）
---@field verify? boolean 是否校验证书链与主机名，默认 `true`；`false` 跳过全部证书校验
---@field insecure? boolean 仅跳过主机名匹配、仍校验证书链，默认 `false`
---@field tls_version? "tlsv1.2"|"tlsv1.3" 限定 TLS 版本；省略时允许 1.2 / 1.3
---@field will? mqtt.will 遗嘱消息（连接异常断开时由 broker 发布）

---
---遗嘱消息。`topic` 必填。
---@class mqtt.will
---@field topic string 遗嘱主题（非空）
---@field payload? string 负载，二进制安全，默认空串
---@field qos? 0|1|2 默认 `0`
---@field retain? boolean 默认 `false`

---
---MQTT 连接对象。由 `mqtt.connect` 返回，方法见下。
---
---@class mqtt.conn
mqtt.conn = {}

---
---建立连接并等待握手 / CONNACK 完成。**只能在 `sys.task` 创建的任务或订阅回调里调用**。
---
---失败返回 `nil, err`（`err` 通常以 `"连接失败："` 开头，或为参数校验的中文说明）。
---
---@param opts mqtt.connect.opts
---@return mqtt.conn|nil conn
---@return string|nil err
function mqtt.connect(opts) end

---
---发布一条消息并等待发送完成（QoS 1 等 PUBACK，QoS 2 等 PUBCOMP）。
---
---`payload` 二进制安全（可含 `\0`），最大 16 MiB。`opts` 省略时 QoS 0、不保留，
---超时默认 30000 ms。
---
---```lua
---conn:publish("dev/a/cmd", "AT+RST\r\n", { qos = 1, retain = false, timeout = 5000 })
---```
---
---@param topic string 主题，非空
---@param payload string 负载，二进制安全
---@param opts? mqtt.publish.opts|0|1|2 选项表，或直接给 QoS 数字
---@return boolean|nil ok 成功为 `true`
---@return string|nil err 失败原因（连接已断开 / 超时 / 参数错误 / 已有未完成操作…）
function mqtt.conn:publish(topic, payload, opts) end

---
---@class mqtt.publish.opts
---@field qos? 0|1|2 服务质量，默认 `0`
---@field retain? boolean 是否保留，默认 `false`
---@field timeout? integer 等待确认超时毫秒，默认 `30000`

---
---订阅主题（支持 MQTT 通配符 `+` / `#`），等待 SUBACK。
---
---成功返回 broker 授权的 QoS（0/1/2）；被拒绝或超时返回 `nil, err`。
---`qos` 可以直接给数字，也可以给 `{ qos = 1, timeout = 5000 }`。
---
---@param topic string 主题过滤器，非空
---@param opts? mqtt.subscribe.opts|0|1|2
---@return integer|nil granted 授权的 QoS
---@return string|nil err
function mqtt.conn:subscribe(topic, opts) end

---
---@class mqtt.subscribe.opts
---@field qos? 0|1|2 请求的 QoS，默认 `0`
---@field timeout? integer 等待 SUBACK 超时毫秒，默认 `30000`

---
---取消订阅，等待 UNSUBACK。成功返回 `true`。
---
---@param topic string 主题过滤器，非空
---@param opts? mqtt.unsubscribe.opts
---@return boolean|nil ok
---@return string|nil err
function mqtt.conn:unsubscribe(topic, opts) end

---
---@class mqtt.unsubscribe.opts
---@field timeout? integer 等待 UNSUBACK 超时毫秒，默认 `30000`

---
---消息。`payload` 二进制安全。
---@class mqtt.message
---@field topic string 消息主题
---@field payload string 负载（二进制安全，可能含 `\0`）
---@field qos 0|1|2 实际投递 QoS
---@field retain boolean 是否为 retained 消息
---@field mid integer 消息 ID

---
---取出下一条消息；队列为空时挂起当前协程等待（只能在任务 / 订阅回调里调用）。
---
---返回值：
---| 情况 | 返回 |
---| --- | --- |
---| 收到消息 | `msg` 表（见 `mqtt.message`），`err = nil` |
---| 超时 | `nil, "超时"` |
---| 连接已断开且队列为空 | `nil, 关闭原因`（通常 `"连接已关闭"`） |
---
---`timeout_ms`：省略或负数 = 永久等；`0` = 不等待，有排队消息就取、否则立刻
---`nil, "超时"`；`> 0` = 最多等这么多毫秒。队列里已有消息时在顶层也能直接取。
---
---@param timeout_ms? integer
---@return mqtt.message|nil msg
---@return string|nil err
function mqtt.conn:recv(timeout_ms) end

---
---发送 DISCONNECT 并开始关闭连接（异步完成，立即返回 `true`）。
---
---关闭后 `recv` 先取出队列中已到达的消息，取空后返回关闭原因；`state()` 变为
---`"disconnected"` 后再调用 `publish` / `subscribe` / `unsubscribe` / `disconnect`
---会返回 `nil, err`。
---
---@return boolean|nil ok
---@return string|nil err
function mqtt.conn:disconnect() end

---
---当前连接状态：`"connecting"` / `"connected"` / `"disconnected"`。
---
---@return "connecting"|"connected"|"disconnected"
function mqtt.conn:state() end

return mqtt
