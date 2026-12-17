-- ============================================================================
--  ws_test.lua —— http.websocket 自测
-- ----------------------------------------------------------------------------
--  需要一个本地 WebSocket 测试服务（RFC6455）：
--    python build/verify/ws_server.py 18082
--  然后设 LUA_WS_URL 或默认 ws://127.0.0.1:18082/echo 后运行：
--    ./build/tests/lua_http_host.exe lua/tests/ws_test.lua
--
--  服务端行为（build/verify/ws_server.py）：
--    · 握手成功先推一条欢迎文本「欢迎连接 CIMTools WS 测试服务」并发 Ping；
--    · 收到文本回 "echo: <文本>"；收到 JSON 指令：
--        "json"   -> 回 {"ok": true, ...}
--        "big"    -> 回 ~175 KB 文本帧
--        "bigbin" -> 回 100 KiB 二进制帧
--        "huge"   -> 回 300 KiB 文本帧
--    · 收到二进制帧回 00 01 + 原负载；
--    · 路径 /reject 直接回 HTTP 403（测握手失败）。
-- ============================================================================

local fails = 0
local total = 0

local function chk(cond, name)
  total = total + 1
  if cond then print("ok   " .. name)
  else fails = fails + 1; print("FAIL " .. name) end
end

local function fail_of(fn, name)
  total = total + 1
  local ok, err = pcall(fn)
  if ok then fails = fails + 1; print("FAIL " .. name .. "：本应报错却成功了")
  else print("ok   " .. name .. "\n     -> " .. tostring(err)) end
end

-- 顶层没有可暂停的协程
fail_of(function() http.websocket("ws://127.0.0.1:18082/echo") end,
        "顶层调用 http.websocket 报错")

chk(http.version == "1.1", "http.version == 1.1")

local url = os.getenv("LUA_WS_URL") or "ws://127.0.0.1:18082/echo"

sys.task(function()
  local ws, err = http.websocket("http://127.0.0.1:1/")
  chk(ws == nil and err ~= nil and err:find("URL 不合法", 1, true) ~= nil,
      "HTTP 地址被拒绝（URL 不合法）")
  ws, err = http.websocket("")
  chk(ws == nil and err == "URL 不能为空", "空 URL 立刻返回 nil, err")

  ws, err = http.websocket(url, { timeout = 5000, headers = { ["X-Demo"] = "lua" } })
  chk(ws ~= nil, "连接成功")
  chk(err == nil, "成功时 err 为 nil")
  if not ws then
    print("FAILS " .. fails .. " / " .. total)
    return
  end
  chk(tostring(ws):find("http.websocket", 1, true) ~= nil, "tostring(ws)")
  chk(ws:state() == "open", "state == open")
  local hs = ws:headers()
  chk(type(hs) == "string" and hs:find("101", 1, true) ~= nil, "headers 含 101 响应头")

  -- 欢迎帧
  local msg, kind = ws:recv(3000)
  chk(msg == "欢迎连接 CIMTools WS 测试服务" and kind == "text", "收到欢迎文本帧")

  -- 文本回显
  chk(ws:send("hello lua ws") == true, "send 文本返回 true")
  msg, kind = ws:recv(3000)
  chk(msg == "echo: hello lua ws" and kind == "text", "文本帧回显")

  -- 二进制回显（含 \0，验证二进制安全）
  local bin = "\0\1\65\66\255\0end"
  chk(ws:send_binary(bin) == true, "send_binary 返回 true")
  msg, kind = ws:recv(3000)
  chk(kind == "binary" and msg == "\0\1" .. bin, "二进制帧回显（含 NUL）")

  -- 文本 JSON 响应
  chk(ws:send("json") == true, "send json 指令")
  msg, kind = ws:recv(3000)
  chk(kind == "text" and msg ~= nil and msg:find('"ok": true', 1, true) ~= nil,
      "json 文本帧")

  -- 超时与非阻塞
  msg, err = ws:recv(150)
  chk(msg == nil and err == "超时", "recv 超时返回 nil, 超时")
  msg, err = ws:recv(0)
  chk(msg == nil and err == "超时", "recv(0) 非阻塞返回 nil, 超时")

  -- 大数据文本帧（分片聚合）
  chk(ws:send("big") == true, "send big")
  msg, kind = ws:recv(6000)
  chk(kind == "text" and msg ~= nil and #msg > 100000, "big 文本帧完整接收")
  chk(msg ~= nil and msg:sub(1, #"大数据量测试行") == "大数据量测试行"
      and msg:sub(-1) == "\n", "big 文本帧首尾完整")

  -- 大数据二进制帧
  chk(ws:send("bigbin") == true, "send bigbin")
  msg, kind = ws:recv(6000)
  chk(kind == "binary" and msg ~= nil and #msg == 102400, "bigbin 100 KiB 完整接收")
  chk(msg ~= nil and msg:byte(1) == 3 and msg:byte(2) == 10
      and msg:byte(3) == 17 and msg:byte(4) == 24 and msg:byte(-1) == 252,
      "bigbin 字节内容正确")

  -- Ping
  chk(ws:ping("lua-ping") == true, "ping 返回 true")
  msg, err = ws:ping(string.rep("x", 126))
  chk(msg == nil and err ~= nil and err:find("125", 1, true) ~= nil,
      "ping 负载超 125 字节被拒")

  -- 握手失败（HTTP 403）
  local ws403, err403 = http.websocket("ws://127.0.0.1:18082/reject", { timeout = 3000 })
  chk(ws403 == nil and err403 ~= nil and err403:find("握手失败", 1, true) ~= nil
      and err403:find("403", 1, true) ~= nil, "HTTP 403 握手失败")

  -- 连接被拒绝
  local wsbad, errbad = http.websocket("ws://127.0.0.1:1/", { timeout = 3000 })
  chk(wsbad == nil and errbad ~= nil and errbad:find("连接失败", 1, true) ~= nil,
      "连不上 → 连接失败")

  -- 关闭
  chk(ws:close(1000, "bye") == true, "close 返回 true")
  msg, err = ws:recv(3000)
  chk(msg == nil and err ~= nil and err:find("已关闭", 1, true) ~= nil,
      "关闭后 recv 返回 nil, 已关闭…")
  chk(ws:state() == "closed", "state == closed")
  local ok, serr = ws:send("closed")
  chk(ok == nil and serr == "连接已关闭", "关闭后 send 返回 nil, 连接已关闭")

  if fails == 0 then
    print("ALL OK (" .. total .. ")")
  else
    print("FAILS " .. fails .. " / " .. total)
  end
end)
