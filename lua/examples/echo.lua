-- ============================================================================
--  echo.lua —— 串口回显（最常用的入门示例）
-- ----------------------------------------------------------------------------
--  演示的接口：
--    sys.subscribe(topic, func)   订阅主题，回调是 func(topic, data)
--    sys.publish(topic, data)     发布，这里往 serial/tx 写串口
--    sys.request(topic)           当场取一个值（这里取 RTS / DTR）
--    sys.task(func) / sys.wait(ms) 开一个协程，定时做心跳
--    print(...)                   输出到串口页的日志视图
--    serial.name                  当前这一路串口的口名
--
--  运行效果：
--    1. 点 ▶ 运行后，日志里先出现"已在 COMx 上启动"和 RTS/DTR 读数；
--    2. 串口每收到一段数据，日志打印一行 [rx] N 字节，并把原字节发回串口；
--    3. 每 5 秒打印一次心跳，用来确认脚本还活着。
--
--  注意：脚本运行期间，串口收到的数据不再刷到日志视图上——它们只走 serial/rx，
--  屏幕上是脚本自己 print 的内容（状态栏的「显示时间」对它们同样有效）。
--  停止脚本（再点一次 ❚❚）后，串口数据恢复直接显示。
-- ============================================================================

-- 把不可见字符转成可读的转义，日志里一行放得下
local function visible(s)
    s = s:gsub("\r", "\\r")
    s = s:gsub("\n", "\\n")
    s = s:gsub("%z", "\\0")
    return s
end

-- serial/rx 的回调：收到什么就发回什么
-- 回调由总线新开一个协程执行，所以这里可以放心用 sys.wait
local function on_rx(topic, data)
    print(string.format("[rx] %d 字节: %s", #data, visible(data)))
    sys.publish("serial/tx", data)          -- 原样发回去
end

sys.subscribe("serial/rx", on_rx)

-- 启动任务：打印基本信息，发一句 ready，然后每 5 秒心跳一次
local function boot()
    print("echo 已在", serial.name, "上启动")

    -- serial/rts/get、serial/dtr/get 是"当场取值"的主题，不用等发布
    local rts = sys.request("serial/rts/get")
    local dtr = sys.request("serial/dtr/get")
    print("RTS =", rts, "DTR =", dtr)

    sys.publish("serial/tx", "echo ready\r\n")

    local n = 0
    while true do
        sys.wait(5000)                      -- 让出 5 秒，期间串口照常收数据
        n = n + 1
        print("心跳 #" .. n)
    end
end

sys.task(boot)
