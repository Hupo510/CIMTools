---@meta

---
---串口主题通道：把当前这一路串口包成几个 MQTT 主题。
---
---动作一律走主题（`sys.publish` / `sys.request`），`serial` 表里只放只读信息——
---同一件事不留两个入口，所以没有 `serial.write()` 这类函数。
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
---主题通道的版本号，目前是 `"1.0"`。只读。
---@type string
serial.version = ""

return serial
