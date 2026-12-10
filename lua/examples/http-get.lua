-- ============================================================================
--  http-get.lua —— 定时拉一个网页（http.get 的最小用法）
-- ----------------------------------------------------------------------------
--  演示的接口：
--    http.get(url [, opts])     在任务里"同步"拿结果，等网络时自动让出协程
--    http.pending()             还有几个请求没回来
--
--  点 ▶ 运行后，日志里每 30 秒出现一行：
--    [HTTP] 200 ok=true 528 字节  内容长度 528
--  断网时是：
--    [HTTP] 失败：连接失败：Could not resolve host: example.com
--
--  要点：**必须在 sys.task 里调**。等响应期间这个协程是挂起的，别的协程照常跑，
--  界面也不卡。把 URL 换成你自己的接口即可；返回的 res.body 是原始字符串，
--  JSON 接口就再套一层 json.decode（见 examples/http-post-json.lua）。
-- ============================================================================

local url = "https://example.com/"

sys.task(function()
    while true do
        -- timeout 是总超时（毫秒）：DNS、连接、TLS、等响应全算在里面
        local res, err = http.get(url, { timeout = 8000 })

        if res then
            print(string.format("[HTTP] %d ok=%s %d 字节",
                  res.status, tostring(res.ok), #res.body))
            -- 只打第一行，免得把整个页面刷进日志
            print(res.body:match("^[^\r\n]*") or "")
        else
            -- 拿不到响应才会走这里；404 之类是 res.ok=false，不是失败
            print("[HTTP] 失败：" .. err)
        end

        sys.wait(30000)
    end
end)

-- 顶层能立刻做的事照常做：这里只建了任务，脚本本身已经跑完了
print("http-get：每 30 秒拉一次 " .. url)
