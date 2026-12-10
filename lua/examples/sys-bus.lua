-- ============================================================================
--  sys-bus.lua —— 消息总线：发布 / 订阅 / 通配符
-- ----------------------------------------------------------------------------
--  演示的接口：
--    sys.subscribe(topic, func)   主题可用 +（一段）与 #（本段及其后全部）
--    sys.publish(topic, data)     发布，同时会把值缓存起来
--    sys.task(func) / sys.wait(ms) 定时发布
--
--  这个示例不碰串口数据，点 ▶ 运行后看日志就够了：
--    * sensors/room/temp 每 2 秒发一次温度；
--    * 一个订阅者只看温度（精确主题）；
--    * 一个订阅者用 sensors/+/temp 同时收所有房间的温度；
--    * 一个订阅者用 serial/# 旁观串口主题上的动作。
--
--  数据到订阅者手里永远是字符串（二进制安全），数字在发布时已经转成文本。
-- ============================================================================

-- 1) 精确订阅：只要 room 这一路
sys.subscribe("sensors/room/temp", function(topic, data)
    print("[精确] " .. topic .. " = " .. data)
end)

-- 2) 单段通配：sensors/<任意一段>/temp，都能收到
sys.subscribe("sensors/+/temp", function(topic, data)
    print("[通配] " .. topic .. " = " .. data)
end)

-- 3) 多层通配：# 匹配 serial 及其后所有段，serial/tx、serial/rts/get 都算
sys.subscribe("serial/#", function(topic, data)
    print("[串口主题] " .. topic .. " (" .. #data .. " 字节)")
end)

-- 4) 定时发布：每 2 秒发一次，温度在 20~30 之间来回
sys.task(function()
    local t = 20
    local up = true
    while true do
        sys.publish("sensors/room/temp", t)
        if up then t = t + 1 else t = t - 1 end
        if t >= 30 then up = false end
        if t <= 20 then up = true end
        sys.wait(2000)
    end
end)
