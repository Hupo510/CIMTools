---@meta

---
---HTTP 客户端：**在协程里同步地写，在后台异步地跑**。
---
---```lua
---sys.task(function()
---  local res, err = http.get("https://example.com/api/ping")
---  if not res then print("失败：" .. err); return end
---  print(res.status, #res.body)
---end)
---```
---
---## 为什么必须写在任务里
---
---`http.get` 返回时结果已经在手上，看上去是阻塞的；但在等网络的那段时间里，当前
---协程已经让出去了——同一帧里的其它协程、`sys.wait` 的定时任务、订阅回调照常跑，
---界面也不会卡。这个"让出"就是 Lua 的 `coroutine.yield`，所以**只能在
---`sys.task` 创建的任务或订阅回调里调用**。脚本顶层没有可以暂停的地方，在那里
---调用会直接报错（和 `sys.wait` 一样）。
---
---要"发出去就不管"，包一个任务就行：
---
---```lua
---sys.task(function() http.post(webhook, json.encode(data)) end)
---```
---
---## 并发
---
---每个任务各等各的，互不影响：10 个任务同时 `http.get`，谁先回来谁先继续跑。
---调度依旧是每帧一次（`lua_ext_pump`），所以结果最多晚一帧落到脚本里。
---
---同时挂着的请求数没有单独上限，但一种虚拟机最多 64 个协程（见 `sys.task`），
---所以实际最多 64 个。
---
---## 返回的两张面孔
---
---| 情况 | 返回值 |
---| --- | --- |
---| 拿到了响应（含 4xx / 5xx） | `res` 表，见下 |
---| 传输层失败（连不上、超时、证书、响应过大…） | `nil, err` |
---
---HTTP 404 不算失败：它照样有响应头和响应体，`res.ok` 为 `false`、`res.status`
---为 404。真正的失败是"没拿到响应"，比如 DNS 解析不了、TLS 握手失败、超时。
---
---`err` 以"哪一类错"开头，要分支就比这个前缀（不要去认 curl 的英文原文）：
---
---| 前缀 | 含义 |
---| --- | --- |
---| `URL 不合法` | 不是 `http://` / `https://`，或者地址里有 curl 拒绝的字符 |
---| `连接失败` | DNS、拒绝连接、证书校验失败都在这一类 |
---| `超时` | 超过 `timeout`（总超时）或 `connect_timeout` |
---| `响应过大` | 响应体或响应头超过 `max_body` / 头部的默认上限 |
---| `请求失败` | 其它 |
---
---## TLS
---
---`https://` 走 Windows 自带的 Schannel，证书用系统证书库校验，不随程序带 CA 文件。
---所以系统时间不对、或者证书链本身有问题时会报"连接失败：…certificate…"。
---自签证书的调试服务器要显式传 `verify = false`（见 `http.request` 的选项表）。
---
---@class http
http = {}

---
---模块版本号，目前是 `"1.1"`。只读。
---@type string
http.version = ""

---
---响应。**只在本次调用返回的那一行有效**，要留着就自己把字段拷走。
---@class http.response
---@field status integer HTTP 状态码（200 / 404 …）。没拿到响应头时是 0
---@field body string 响应体，二进制安全（可能含 `\0`，不要当 C 字符串用）
---@field headers string 原始响应头（不含请求头），形如 `"HTTP/1.1 200 OK\r\nServer: …\r\n\r\n"`
---@field ok boolean `200 <= status < 300`

---
---一次请求的可选参数。**所有字段都可以不写**，不写就是下面"默认"那一列。
---
---```lua
---http.request({
---  url = "https://example.com/api/item",
---  method = "PUT",
---  body = json.encode({ name = "甲" }),
---  headers = { ["Content-Type"] = "application/json", ["X-Token"] = "abc" },
---  timeout = 5000,
---})
---```
---
---@class http.opts
---@field url? string 地址，`http.request` 必填；`get` / `post` 用第一参数，这里不用写
---@field method? string `GET` / `POST` / `PUT` / `DELETE` / `HEAD`…，默认 `GET`（给了 `body` 又没给 `method` 时按 `POST`）
---@field body? string 请求体，二进制安全
---@field headers? table 请求头，两种写法：数组 `{ "Accept: application/json" }`；或映射 `{ ["Accept"] = "application/json" }`。混写时只认数组那部分。最多 32 条
---@field timeout? integer 总超时毫秒（含连接、TLS、等响应），默认 30000
---@field connect_timeout? integer 连接阶段超时毫秒，默认 10000
---@field follow? boolean 是否跟随 3xx 跳转，默认 `true`
---@field max_redirects? integer 最多跟几次跳转，默认 5
---@field verify? boolean 是否校验证书与主机名，默认 `true`
---@field max_body? integer 响应体上限（字节），默认 8 MiB；超过按"响应过大"失败
---@field user_agent? string 默认 `"CIMTools/1.0"`

---
---发一个 `GET`。`opts` 里除了 `method` 都认（写着 get 就发 GET，不再让人疑惑）。
---
---```lua
---local res, err = http.get("https://example.com/")
---local res, err = http.get(url, { timeout = 2000, verify = false })
---```
---
---@param url string 完整地址，必须带 `http://` 或 `https://`
---@param opts? http.opts
---@return http.response|nil res 成功时的响应；失败时为 `nil`
---@return string|nil err 失败原因，见上表的前缀
function http.get(url, opts) end

---
---发一个 `POST`。`body` 可以是二进制；没给 `Content-Type` 时补
---`application/x-www-form-urlencoded`，发 JSON 请自己写头。
---
---```lua
---local res, err = http.post(url, "a=1&b=2")
---local res, err = http.post(url, json.encode{t = 1},
---                            { headers = { ["Content-Type"] = "application/json" } })
---```
---
---@param url string 完整地址
---@param body? string 请求体；`nil` = 空体
---@param opts? http.opts
---@return http.response|nil res
---@return string|nil err
function http.post(url, body, opts) end

---
---全字段可控的入口，用来发 `PUT` / `DELETE` / 自定义方法，或者把参数集中放在一张表里。
---
---`opts.url` 必填。其余字段见 `http.opts`。
---
---@param opts http.opts
---@return http.response|nil res
---@return string|nil err
function http.request(opts) end

---
---还没回来的请求数（含已提交、正在连的）。不含已建立的 WebSocket 连接。
---
---排查"脚本好像卡住了"时很有用：大于 0 说明在等网络，等于 0 说明别处堵了。
---注意它数的是**这个虚拟机**的请求，别的串口页上的脚本不算在内。
---
---@return integer
function http.pending() end

---
---WebSocket 握手参数。全部可选。
---@class http.ws.opts
---@field headers? table 握手附加请求头，写法同 `http.opts.headers`（数组或映射，最多 32 条）
---@field timeout? integer 握手总超时毫秒（DNS + 连接 + TLS + Upgrade），默认 30000
---@field connect_timeout? integer 连接阶段超时毫秒，默认 10000
---@field verify? boolean 是否校验 TLS 证书与主机名，默认 `true`
---@field user_agent? string 默认 `"CIMTools/1.0"`

---
---WebSocket 连接。方法见下；关闭后继续调用 `send` 会返回 `nil, "连接已关闭"`。
---
---```lua
---sys.task(function()
---  local ws, err = http.websocket("ws://127.0.0.1:18082/echo")
---  if not ws then print("连接失败：" .. err); return end
---  ws:send("hello")
---  local data, kind = ws:recv(3000)      -- kind = "text" | "binary" | "超时" | "已关闭…"
---  if data then print(kind, #data) end
---  ws:close()
---end)
---```
---
---@class http.ws
http.ws = {}

---
---发起 WebSocket 握手并等待完成（`ws://` 或 `wss://`）。
---
---**只能在 `sys.task` 创建的任务或订阅回调里调用**：握手中当前协程会挂起，
---同一帧里的其它协程、`sys.wait`、订阅回调照常跑。握手走后台 `httpx` 客户端，
---握手成功后返回连接对象，之后 `ws:recv` 持续收帧，直到关闭。
---
---失败返回 `nil, err`，前缀：
---  - `URL 不合法`（不是 `ws://` / `wss://`）
---  - `连接失败`（DNS、拒绝连接、TLS 失败）
---  - `超时`
---  - `握手失败：HTTP 403`（服务端拒绝 Upgrade）
---  - `请求失败`
---
---@param url string WebSocket 地址，必须以 `ws://` 或 `wss://` 开头
---@param opts? http.ws.opts
---@return http.ws|nil ws
---@return string|nil err
function http.websocket(url, opts) end

---
---发送一条 Text 帧（UTF-8 文本）。只入队，不等待对端确认；单条最多 16 MiB。
---
---@param text string
---@return boolean|nil ok 入队成功为 `true`
---@return string|nil err 连接已关闭 / 内存不足 / 消息过长
function http.ws:send(text) end

---
---发送一条 Binary 帧，`data` 二进制安全（可含 `\0`）；单条最多 16 MiB。
---
---@param data string
---@return boolean|nil ok
---@return string|nil err
function http.ws:send_binary(data) end

---
---发送 Ping 帧，负载最长 125 字节（可省略）。
---
---@param data? string
---@return boolean|nil ok
---@return string|nil err
function http.ws:ping(data) end

---
---等待下一条完整消息（分片按逻辑消息聚合，单条超过 16 MiB 会以 1009 关闭）。
---
---返回值：
---| 情况 | 返回 |
---| --- | --- |
---| 收到消息 | `data, "text"` 或 `data, "binary"`（`data` 二进制安全） |
---| 超时 | `nil, "超时"` |
---| 连接关闭 | `nil, "已关闭：…"`（含关闭码 / 原因或断线错误） |
---
---`timeout_ms`：省略或负数 = 永久等；`0` = 不等待，有排队消息就取，没有立刻
---返回 `nil, "超时"`；`> 0` = 最多等这么多毫秒。需要挂起等待时只能在
---`sys.task` 的任务或订阅回调里调用；`0` 与已有排队消息在顶层也能调。
---
---@param timeout_ms? integer
---@return string|nil data
---@return string kind 成功时为 `"text"` / `"binary"`，失败时为原因
function http.ws:recv(timeout_ms) end

---
---请求关闭连接（发送 Close 帧，异步完成）。再次 `recv` 会拿到 `nil, "已关闭：…"`。
---
---@param code? integer 关闭码，默认 1000（合法 1..65535）
---@param reason? string 关闭原因，最多 123 字节
---@return boolean|nil ok
---@return string|nil err
function http.ws:close(code, reason) end

---
---当前连接状态。
---
---@return "connecting"|"open"|"closing"|"closed"
function http.ws:state() end

---
---握手 101 响应头原文（与 `http.response.headers` 同样的原始文本）；还没握手成功时为 `nil`。
---
---@return string|nil
function http.ws:headers() end

return http
