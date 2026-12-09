-- echo.lua —— 串口回显测试
--
-- 订阅 serial/rx，把收到的字节原样发回 serial/tx，并在日志视图里打印一行摘要。
-- 脚本运行期间串口收到的数据不再刷屏，屏幕上只有 print 的内容（带时间戳）。

local function esc(s)
    s = s:gsub("\r", "\\r")
    s = s:gsub("\n", "\\n")
    s = s:gsub("%z", "\\0")
    return s
end

-- sys.subscribe 的回调会为新任务运行，回调里可以放心 sys.wait
local function on_rx(topic, data)
    print(string.format("[rx] %d 字节: %s", #data, esc(data)))
    sys.publish("serial/tx", data)
end

sys.subscribe("serial/rx", on_rx)

local function boot()
    print("echo 已在", serial.name, "上启动")
    print("RTS =", sys.request("serial/rts/get"), "DTR =", sys.request("serial/dtr/get"))

    sys.publish("serial/tx", "echo ready\r\n")

    -- 演示"发布→订阅"与多层通配符：# 能收到所有 serial/ 开头的主题
    sys.subscribe("serial/#", function(t, d)
        if t ~= "serial/rx" then
            print("[bus] " .. t .. " (" .. #d .. " B)")
        end
    end)

    local n = 0
    while true do
        sys.wait(5000)
        n = n + 1
        print("心跳 #" .. n)
    end
end

sys.task(boot)
