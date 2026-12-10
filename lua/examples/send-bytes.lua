-- ============================================================================
--  send-bytes.lua —— 定时往串口发一帧二进制数据
-- ----------------------------------------------------------------------------
--  演示的接口：
--    sys.publish("serial/tx", { ... })   table 按字节数组发：每个元素取低 8 位
--    sys.publish("serial/tx", "...")     字符串按原字节发，可以含 \0 与 \r\n
--    sys.wait(ms)                        控制发送周期
--
--  发的帧是常见的"帧头 + 长度 + 负载 + 校验"：
--      AA 55 | LEN | 3 字节负载 | SUM（前面所有字节之和的低 8 位）
--  运行后每秒发一帧，负载是一个 1→255 循环的计数器，串口助手/从机那边能直接
--  看到规律的字节流。
--
--  想验证"字符串也能带 \0"：下面 AT 指令那行把 '\0' 换成了显式转义写法，
--  Lua 的字符串本来就是二进制安全的。
-- ============================================================================

local counter = 0

local function build_frame(n)
    local payload = { n, (n + 1) & 0xFF, (n + 2) & 0xFF }   -- & 0xFF 保证落在 0..255
    local sum = 0xAA + 0x55 + #payload
    for i = 1, #payload do sum = sum + payload[i] end

    local frame = { 0xAA, 0x55, #payload }
    for i = 1, #payload do frame[#frame + 1] = payload[i] end
    frame[#frame + 1] = sum & 0xFF
    return frame
end

sys.task(function()
    print("send-bytes 已在", serial.name, "上启动：每秒一帧")

    -- 字符串形式：原样按字节发；\0 用 "\0" 写（Lua 支持十进制转义）
    sys.publish("serial/tx", "AT\0\r\n")

    while true do
        counter = (counter + 1) & 0xFF
        local frame = build_frame(counter)

        -- table 形式：每个元素取低 8 位，适合"按字节拼帧"的场合
        sys.publish("serial/tx", frame)

        print(string.format("已发送：counter=%d，共 %d 字节", counter, #frame))
        sys.wait(1000)
    end
end)
