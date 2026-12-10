-- ============================================================================
--  http-post-json.lua —— 把串口收到的帧 POST 给服务端（JSON + 自定义头）
-- ----------------------------------------------------------------------------
--  演示的接口：
--    http.post(url, body [, opts])   第二个参数是二进制安全的请求体
--    json.encode(v)                  组包（见 examples/json-frame.lua）
--
--  流程：订阅 serial/rx → 攒够一行（\n 结尾）→ 当成 UTF-8 文本塞进 JSON →
--  后台 POST 出去 → 打印状态码。串口没开也能跑：直接在脚本顶部调一次 send()
--  就能看到一次真实的请求往返（下面前两行）。
--
--  换成自己的地址：url / token 两行改掉即可。默认这个公网回显服务会把收到的
--  JSON 原样回给你，所以日志里能看到发出去的内容。
-- ============================================================================

local url   = "https://postman-echo.com/post"
local token = "demo-token"                     -- 换成真的鉴权值；没有就留着

-- 发一帧：body 用 json.encode 组，头里写清 Content-Type 与鉴权
local function send(text)
    local body = json.encode({
        device = serial.name or "unknown",
        at     = os.date("!%Y-%m-%dT%H:%M:%SZ"),
        line   = text,
    })
    local res, err = http.post(url, body, {
        timeout = 8000,
        headers = {
            ["Content-Type"] = "application/json",
            ["X-Token"]      = token,
        },
    })
    if not res then
        print("[POST] 失败：" .. err)
        return
    end
    -- 4xx/5xx 也是"拿到了响应"，服务器说了什么得自己看
    print(string.format("[POST] %d ok=%s %d 字节", res.status, tostring(res.ok), #res.body))
end

-- 1) 顶层不能直接 http.post（没有可暂停的地方），包一个任务发一次
sys.task(function() send("hello from CIMTools") end)

-- 2) 串口来一行就转发一行。serial/rx 给的是原始字节，自己按 \n 切
local buf = ""
sys.subscribe("serial/rx", function(_, data)
    buf = buf .. data
    local nl
    repeat
        nl = buf:find("\n", 1, true)
        if nl then
            local line = buf:sub(1, nl - 1):gsub("\r$", "")
            buf = buf:sub(nl + 1)
            if #line > 0 then send(line) end        -- 每行一个请求，互不阻塞
        end
    until not nl
end)

print("http-post-json：已就绪（串口每收到一行就 POST 一次）")
