-- ============================================================================
--  http-websocket.lua —— WebSocket 双向通信最小示例
-- ----------------------------------------------------------------------------
--  演示的接口：
--    http.websocket(url [, opts])       握手并返回连接（必须在 sys.task 里调）
--    ws:send(text) / ws:send_binary(b)  发 Text / Binary 帧（b 可含 \0）
--    ws:recv([timeout_ms])              收一条消息：data, "text"|"binary"；
--                                       超时返回 nil, "超时"；关闭返回 nil, "已关闭…"
--    ws:close([code[, reason]])         发送 Close 帧
--    ws:state() / ws:headers()          连接状态 / 101 响应头
--    ws:ping([data])                    发 Ping（负载 ≤ 125 字节）
--
--  改下面的 url 为你的设备 / 服务端（必须 ws:// 或 wss://）。本地验证可先起
--  build/verify/ws_server.py（监听 18082，原样回显文本与二进制）。
-- ============================================================================

local url = os.getenv("LUA_WS_URL") or "ws://127.0.0.1:18082/echo"

sys.task(function()
    -- 握手支持 headers / verify / timeout / connect_timeout / user_agent
    local ws, err = http.websocket(url, {
        timeout = 8000,
        headers = { ["X-Device"] = serial.name or "unknown" },
    })
    if not ws then
        print("[WS] 连接失败：" .. tostring(err))
        return
    end
    print("[WS] 已连接：" .. tostring(ws) .. "（" .. ws:state() .. "）")

    -- 先发一条文本，再根据收到的首条文本回一条二进制
    ws:send("hello websocket")

    local text_done, bin_done = false, false
    while not bin_done do
        local data, kind = ws:recv(5000)
        if not data then
            print("[WS] 接收结束：" .. tostring(kind))
            break
        end
        if kind == "text" then
            print("[WS] ← text：" .. data)
            if not text_done then
                text_done = true
                ws:send_binary("\0\1\2ABC")          -- 二进制帧，原样携带 \0
            end
        else
            print(string.format("[WS] ← binary：%d 字节", #data))
            bin_done = true
        end
    end

    -- 超时（没有消息时收不到，返回 nil, "超时"）
    local data, why = ws:recv(200)
    if not data then print("[WS] 200ms 无消息：" .. tostring(why)) end

    -- 主动关闭并等待确认
    ws:close(1000, "bye")
    data, why = ws:recv(3000)
    print("[WS] " .. tostring(why) .. "（" .. ws:state() .. "）")
end)

print("http-websocket：正在连接 " .. url)
