-- ============================================================================
--  rts-dtr.lua —— 控制 RTS / DTR 两根握手线
-- ----------------------------------------------------------------------------
--  演示的接口：
--    sys.publish("serial/rts/set", 1)   置位 RTS（0 清零；也认 true / "on"）
--    sys.request("serial/rts/get")      读回当前 RTS，返回数字 0 / 1
--    sys.publish("serial/dtr/set", 1)   置位 DTR
--    sys.request("serial/dtr/get")      读回当前 DTR
--    sys.wait(ms)                       两次动作之间留时间，方便用万用表/示波器看
--
--  运行效果：RTS、DTR 各翻转一次，每步之间隔 1 秒，日志里打印每一步的读数。
--  需要串口已经打开（在串口页上点"打开串口"之后再运行脚本）。
--  注意：写失败（串口没开）只在日志里说一句，不会让脚本崩掉。
-- ============================================================================

local function show(tag)
    print(string.format("%s: RTS = %d, DTR = %d",
        tag,
        sys.request("serial/rts/get"),
        sys.request("serial/dtr/get")))
end

sys.task(function()
    show("初始")

    sys.publish("serial/rts/set", 1)
    sys.publish("serial/dtr/set", 1)
    sys.wait(1000)
    show("置位后")

    sys.publish("serial/rts/set", 0)
    sys.publish("serial/dtr/set", 0)
    sys.wait(1000)
    show("清零后")

    sys.publish("serial/rts/set", 1)
    sys.wait(500)
    sys.publish("serial/rts/set", 0)
    print("RTS 打了个 500ms 的脉冲")
end)
