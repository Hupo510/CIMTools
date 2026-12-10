-- sys.request 超时测试：不需要串口数据，只看日志里的四行
print("=== request 超时测试 ===")

-- A：等一个永远没人发布的主题，300 ms 后应当拿到 nil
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

-- C：timeout = 0，没有缓存就当场 nil，不挂起
sys.task(function()
    local v = sys.request("demo/x", 0)
    print("C 零超时 ->", v == nil and "nil" or tostring(v))
end)

-- D：100 ms 后发布 B 等的那条
sys.task(function()
    sys.wait(100)
    sys.publish("demo/x", "hello")
end)
