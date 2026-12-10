-- ============================================================================
--  request-timeout.lua —— sys.request 的三种结局
-- ----------------------------------------------------------------------------
--  演示的接口：
--    sys.request(topic)          永久等，直到有人发布
--    sys.request(topic, 300)     最多等 300 ms，等不到返回 nil
--    sys.request(topic, 0)       不等：有缓存就取，没有就当场 nil
--    sys.publish(topic, data)    发布并缓存
--    sys.task / sys.wait         安排时间线
--
--  不需要串口数据。点 ▶ 运行，日志里会依次出现四行结果：
--    A 超时 -> nil            等了 300 ms，没人发 demo/never
--    B 收到 -> hello          等到了 100 ms 时发布的值
--    C 零超时 -> nil          timeout=0，不挂起，当场给 nil
--    D 已缓存 -> hello        再请求同一个主题，缓存直接命中
--
--  关键点：sys.request 要"等"就必须在协程里（sys.task 的任务或订阅回调）；
--  在脚本顶层调用时没有"下一次"可等，第 3 种情况直接返回 nil。
-- ============================================================================

print("=== sys.request 超时测试 ===")

-- A：等一个永远没人发布的主题，300 ms 后拿到 nil
sys.task(function()
    local v = sys.request("demo/never", 300)
    print("A 超时 ->", v == nil and "nil" or tostring(v))
end)

-- B：等 1 秒，100 ms 时有人发布，应当在超时前拿到 "hello"
sys.task(function()
    print("B 开始等待")
    local v = sys.request("demo/x", 1000)
    print("B 收到 ->", v)
end)

-- C：timeout = 0，此刻还没有缓存，当场 nil，不挂起
sys.task(function()
    local v = sys.request("demo/x", 0)
    print("C 零超时 ->", v == nil and "nil" or tostring(v))
end)

-- D：100 ms 后发布 B 等的那个主题；发布过的值会被缓存
sys.task(function()
    sys.wait(100)
    sys.publish("demo/x", "hello")

    sys.wait(50)
    local v = sys.request("demo/x", 0)      -- 这次是缓存命中，同理不用挂起
    print("D 已缓存 ->", v)
end)
