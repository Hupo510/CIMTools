-- ============================================================================
--  sys_test.lua —— `sys` 模块自测（消息总线 + 协程）
-- ----------------------------------------------------------------------------
--  跑法：串口页「Lua脚本」选中 tests\sys_test.lua，点运行。
--  全部通过时最后一行是 "ALL OK"；有失败会逐条打印 "FAIL 说明" 并给出失败数。
--
--  为什么要整个塞进 sys.task：sys.wait / sys.request 只能在任务或订阅回调里
--  调用（脚本顶层没有"暂停"这回事）。放进任务后，检查项可以按时间顺序排，
--  中间用 wait 让出，订阅回调才有机会跑。
--
--  不碰串口、不发数据、不改配置。主题名统一用 test/ 开头，不会撞上 serial/*。
--  接口说明见 lua/api/sys.lua。
-- ============================================================================

local fails = 0
local function chk(cond, name)
  if cond then print("ok   " .. name)
  else fails = fails + 1; print("FAIL " .. name) end
end
local function fail_of(fn, name)
  local ok, err = pcall(fn)
  if ok then fails = fails + 1; print("FAIL " .. name .. "：本应报错却成功了")
  else print("ok   " .. name .. "\n     -> " .. tostring(err)) end
end

sys.task(function()
  -- ---- 1. 精确主题 --------------------------------------------------------
  local got_topic, got_data
  sys.subscribe("test/exact", function(t, d) got_topic, got_data = t, d end)
  chk(sys.publish("test/exact", "hello") == true, "publish 返回 true")
  sys.wait(0)                                  -- 让出一帧，回调才会跑
  chk(got_topic == "test/exact" and got_data == "hello", "精确主题：回调收到主题与数据")

  -- ---- 2. 通配符 ---------------------------------------------------------
  local plus = 0
  sys.subscribe("test/+/acc", function() plus = plus + 1 end)
  sys.publish("test/x/acc", "1")
  sys.publish("test/x/y/acc", "2")             -- 多一段，不该命中
  sys.wait(0)
  chk(plus == 1, "通配 + 只匹配一段")

  local hash = 0
  sys.subscribe("test2/#", function() hash = hash + 1 end)
  sys.publish("test2/a", "1")
  sys.publish("test2/a/b/c", "2")
  sys.wait(0)
  chk(hash == 2, "通配 # 匹配本段及其后所有段")

  -- ---- 3. 数据转换（表 → 字节串，其余走 tostring） ----------------------
  local seen
  sys.subscribe("test/bin", function(_, d) seen = d end)
  sys.publish("test/bin", {0x41, 0x00, 0x42})
  chk(seen == "A\0B", "字节表按低 8 位拼串（二进制安全）")

  sys.publish("test/num", 42)                  -- 先发一次，request 才有缓存
  chk(sys.request("test/num", 0) == "42", "数字 → tostring 文本")
  sys.publish("test/bool", true)
  chk(sys.request("test/bool", 0) == "true", "布尔 → tostring 文本")
  chk(sys.publish("test/nodata") == false, "不带数据 → 返回 false 且不发")

  -- ---- 4. request 的三种取值 ---------------------------------------------
  sys.publish("test/cfg", "v1")
  chk(sys.request("test/cfg", 0) == "v1", "request 直接取缓存")
  chk(sys.request("test/none", 0) == nil, "没有缓存且不等 → nil")

  local t0 = os.clock()
  chk(sys.request("test/none2", 30) == nil, "超时 → nil")
  chk(os.clock() - t0 < 1, "超时没有把 CPU 拖住")

  -- 挂在 request 上，等别的任务发布
  sys.task(function()
    sys.wait(20)
    sys.publish("test/evt", "ping")
  end)
  chk(sys.request("test/evt", 500) == "ping", "request 等到发布")

  -- ---- 5. 协程调度 -------------------------------------------------------
  local order = {}
  sys.task(function()
    order[#order + 1] = "A"
    sys.wait(0)
    order[#order + 1] = "B"
  end)
  order[#order + 1] = "main"
  sys.wait(0)
  sys.wait(0)
  chk(#order == 3 and order[1] == "A" and order[3] == "B",
      "sys.wait(0) 让出后按序继续（" .. table.concat(order, ",") .. "）")

  -- 订阅回调里也能 wait（每次发布新开一个协程）
  local nested
  sys.subscribe("test/nested", function(_, d)
    sys.wait(5)
    nested = d .. "!"
  end)
  sys.publish("test/nested", "x")
  sys.wait(30)
  chk(nested == "x!", "订阅回调里可以 sys.wait")

  -- ---- 6. 参数校验（三个入口共用一套主题检查） --------------------------
  fail_of(function() sys.publish("", "x") end, "publish 空主题报错")
  fail_of(function() sys.subscribe("", print) end, "subscribe 空主题报错")
  fail_of(function() sys.publish(string.rep("a", 200), "x") end, "publish 超长主题报错")
  fail_of(function() sys.request(string.rep("a", 200), 0) end, "request 超长主题报错")

  print(fails == 0 and "ALL OK" or ("FAILS " .. fails))
end)
