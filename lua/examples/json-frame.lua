-- ============================================================================
--  json-frame.lua —— 用 JSON 收发一帧"参数下发 / 回读"
-- ----------------------------------------------------------------------------
--  演示的接口：
--    json.decode(s [, opts])     文本 → Lua 表（opts 里 any / eof / allow_nul）
--    json.encode(v [, opts])     表 → 文本（opts 里 indent / sort / precision）
--    json.array(t) / json.object(t)   空表到底是 [] 还是 {}，用它标
--    json.null / json.isnull(v)  JSON 的 null 不是 nil
--
--  点 ▶ 运行后看日志即可（不往串口发东西）：
--    * 一段设备上报的 JSON 被解成表，逐字段读出来；
--    * 改两个字段再编回去，带缩进打印出来看格式；
--    * 空表、null、非法 UTF-8 这三处最容易踩的地方各演示一次。
--
--  接真实设备时把第 2 段的"回读"改成 sys.publish("serial/tx", json.encode(cfg))，
--  再在 serial/rx 上收应答解包就行——encode/decode 这两步是一模一样的。
-- ============================================================================

-- 1) 解码：设备上报的一帧
local rx = '{"dev":"sensor-1","temp":23.5,"ok":true,"tags":["a","b"],"cal":null}'
local cfg = json.decode(rx)

print("设备名：" .. cfg.dev)                 -- 字符串直接取
print("温度：" .. cfg.temp)                 -- 实数保持实数（23.5 出去还是 23.5）
print("标签数：" .. #cfg.tags)              -- JSON 数组 → 连续键的表
print("校准值缺席？" .. tostring(cfg.cal == json.null))   -- null 是哨兵，不是 nil

-- 2) 改字段再编码：缩进 2 格、键排序，输出稳定便于比对
cfg.temp = 24.0
cfg.tags[3] = "c"
local out = json.encode(cfg, {indent = 2, sort = true})
print("回读报文：\n" .. out)

-- 3) 三个容易踩的坑
--    a. 空表默认是对象 {}；要空数组得标记
print("空数组：" .. json.encode(json.array({})))     --> []
print("空对象：" .. json.encode({}))                 --> {}

--    b. 顶层是标量时要 any = true，否则按"必须是对象/数组"报错
local n = json.decode("42", {any = true})
print("标量：" .. n)

--    c. 字符串必须是合法 UTF-8；二进制（比如 hex 收到的帧）要先转 hex / base64
local ok, err = pcall(json.encode, {raw = "\xFF\xFE"})
print("塞二进制进去：" .. (ok and "居然通过了" or "报错了 → " .. err))
print("正确做法：" .. json.encode({raw = bytes.new("\xFF\xFE"):base64()}))

-- 4) 校验：只想确认"是不是合法 JSON"，用 valid 比 pcall(decode) 便宜
print("合法？" .. tostring(json.valid(rx)))
print("带尾随垃圾？" .. tostring(json.valid(rx .. " oops")))
