-- ============================================================================
--  serial_test.lua —— `serial` 主题通道自测
-- ----------------------------------------------------------------------------
--  跑法：串口页「Lua脚本」选中 tests\serial_test.lua，点运行。
--  全部通过时最后一行是 "ALL OK"；有失败会逐条打印 "FAIL 说明" 并给出失败数。
--
--  默认**不动串口**：只验"主题挂上了没有、取值类型对不对、动作主题会不会被缓存"。
--  想验真实的写/控制线，把下面的 TEST_IO 改成 true——它会往当前串口写两帧数据
--  （一帧 ASCII、一帧含 \0 的二进制），并翻转 RTS / DTR。注意 DTR 翻转会让
--  Arduino / ESP32 这类板子复位，接了对端设备时别开。
--
--  接口说明见 lua/api/serial.lua。
-- ============================================================================

local TEST_IO = false        -- 改成 true 才会真的写串口、动控制线

local fails = 0
local function chk(cond, name)
  if cond then print("ok   " .. name)
  else fails = fails + 1; print("FAIL " .. name) end
end

-- ---- 1. serial 表只有只读信息 ---------------------------------------------
chk(type(serial) == "table", "serial 表存在")
chk(type(serial.name) == "string" and #serial.name > 0, "serial.name = " .. tostring(serial.name))
chk(serial.version ~= nil, "serial.version = " .. tostring(serial.version))
chk(serial.write == nil and serial.set_rts == nil,
    "动作只走主题，没有 serial.write / serial.set_rts 这类第二入口")

-- ---- 2. get 主题：request 当场拿到值 --------------------------------------
-- 取不到时实现给 0（不是 nil），脚本里不用判空就能直接当布尔用。
local rts = sys.request("serial/rts/get", 0)
chk(type(rts) == "number" and (rts == 0 or rts == 1), "serial/rts/get 返回 0/1：" .. tostring(rts))
local dtr = sys.request("serial/dtr/get", 0)
chk(type(dtr) == "number" and (dtr == 0 or dtr == 1), "serial/dtr/get 返回 0/1：" .. tostring(dtr))

-- 没有硬件也成立：同一个 get 主题连着取两次，值一样（读的是当前状态，不是缓存）
chk(sys.request("serial/rts/get", 0) == sys.request("serial/rts/get", 0),
    "serial/rts/get 连续取值一致")

-- ---- 3. 动作主题不进缓存 -------------------------------------------------
-- 有处理者的主题发布后不留 retained 值。留了的话 sys.request("serial/tx") 会
-- 返回上一次发出去的数据，读起来像"串口给了回话"，是最容易骗人的那种假象。
chk(sys.request("serial/tx", 0) == nil, "serial/tx 不留缓存")
chk(sys.request("serial/rx", 0) == nil, "serial/rx 不留缓存（收包是流，不存最后一帧）")

-- ---- 4. 主题层级与通配 ---------------------------------------------------
-- 订阅"动作主题"本身是合法的（用于旁路观察），发布没有处理者的主题也不能崩。
local hits = {}
sys.subscribe("serial/+/get", function(t) hits[#hits + 1] = t end)
sys.request("serial/rts/get", 0)
sys.request("serial/dtr/get", 0)
chk(#hits == 0, "request 不算发布，不触发订阅回调")
chk(sys.publish("nobody/cares", "x") == true, "没有订阅者的主题发布成功（发完就忘）")
chk(#hits == 0, "发布与 serial 无关的主题不影响 serial 订阅")

-- ---- 5. 真实写串口 / 动控制线（默认关闭） --------------------------------
if TEST_IO then
  local echo
  sys.subscribe("serial/tx", function(t, d) echo = {t, d} end)
  chk(sys.publish("serial/tx", "LUA SELFTEST\r\n") == true, "publish 一帧 ASCII")
  chk(echo and echo[1] == "serial/tx" and echo[2] == "LUA SELFTEST\r\n",
      "订阅 serial/tx 能看到自己发的那一帧")
  chk(sys.publish("serial/tx", {0xAA, 0x55, 0x00}) == true, "publish 一帧二进制（含 \\0）")

  -- set 主题的三种写法：数字、字符串口语、布尔。不带参数时 publish 返回 false。
  chk(sys.publish("serial/rts/set", 1) == true, "serial/rts/set 1")
  chk(sys.publish("serial/rts/set", "on") == true, "serial/rts/set \"on\" 也认")
  chk(sys.publish("serial/dtr/set", true) == true, "serial/dtr/set true")
  chk(sys.publish("serial/dtr/set", false) == true, "serial/dtr/set false")
  chk(sys.publish("serial/rts/set") == false, "set 主题不带参数 → 返回 false")
end

print(fails == 0 and "ALL OK" or ("FAILS " .. fails))
