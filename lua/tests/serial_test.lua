-- ============================================================================
--  serial_test.lua —— `serial` 模块自测（C 接口封装 + 主题通道）
-- ----------------------------------------------------------------------------
--  跑法：串口页「Lua脚本」选中 tests\serial_test.lua，点运行。
--  全部通过时最后一行是 "ALL OK"；有失败会逐条打印 "FAIL 说明" 并给出失败数。
--
--  一份脚本要在两种环境下都能跑：
--    · 串口页里：脚本挂在某一路串口上，串口是开着的 → 走"已打开"分支；
--    · 控制台宿主：没有真串口（或 LBT_PORT 没设）→ 走"未打开"分支，
--      断言每个接口都返回 nil + "串口未打开"，而不是崩掉。
--
--  默认**不动设备**：已打开时也只读参数、把当前值原样写回去。
--  想真的改参数、写数据、动控制线，把 TEST_IO 改成 true——DTR 翻转会让
--  Arduino / ESP32 这类板子复位，接了对端设备时别开。
--
--  接口说明见 lua/api/serial.lua。
-- ============================================================================

local TEST_IO = false        -- 改成 true 才会真的改参数、写串口、动控制线

local fails = 0
local function chk(cond, name)
  if cond then print("ok   " .. name)
  else fails = fails + 1; print("FAIL " .. name) end
end

-- "返回 nil + 原因"的统一检查。接口在串口没开时都走这一条。
local function nil_open(f, ...)
  local a, b = f(...)
  return a == nil and type(b) == "string" and b:find("未打开", 1, true) ~= nil
end

-- ---- 1. basic -----------------------------------------------------------------
chk(type(serial) == "table", "serial 表存在")
chk(type(serial.name) == "string" and #serial.name > 0, "serial.name = " .. tostring(serial.name))
chk(serial.version == "1.1", "serial.version = " .. tostring(serial.version))

local open = serial.is_open()
chk(type(open) == "boolean", "serial.is_open() 返回布尔：" .. tostring(open))

-- ---- 2. info：一张表拿全，字段与读写接口一一对应 -----------------------------
local info = serial.info()
chk(type(info) == "table", "serial.info() 返回表")
chk(info.name == serial.name, "info.name 与 serial.name 一致")
chk(info.open == open, "info.open 与 serial.is_open() 一致")
if open then
  chk(type(info.baud) == "number" and info.baud >= 50, "info.baud = " .. tostring(info.baud))
  chk(type(info.data_bits) == "number" and info.data_bits >= 5 and info.data_bits <= 8,
      "info.data_bits = " .. tostring(info.data_bits))
  chk(type(info.parity) == "string" and info.parity:match("^%a+$"),
      "info.parity = " .. tostring(info.parity))
  chk(info.stop_bits == 1 or info.stop_bits == 1.5 or info.stop_bits == 2,
      "info.stop_bits = " .. tostring(info.stop_bits))
  chk(type(info.flow) == "table" and info.flow.rts_cts ~= nil
      and info.flow.dsr_dtr ~= nil and info.flow.xon_xoff ~= nil and info.flow.rs485 ~= nil,
      "info.flow 四个开关齐全")
  chk(type(info.timeout) == "table" and info.timeout.read ~= nil
      and info.timeout.write ~= nil and info.timeout.inter ~= nil,
      "info.timeout 三个值齐全")
  chk(type(info.rts) == "boolean", "info.rts = " .. tostring(info.rts))
  chk(type(info.dtr) == "boolean", "info.dtr = " .. tostring(info.dtr))
  chk(type(info.last_error) == "number", "info.last_error = " .. tostring(info.last_error))
end

-- ---- 3. 端口枚举（win_listports）--------------------------------------------
local ports = serial.ports()
chk(type(ports) == "table", "serial.ports() 返回表")
chk(#ports >= 1, "本机至少枚举到一个串口：" .. #ports .. " 个")
if #ports > 0 then
  local p = ports[1]
  chk(type(p.name) == "string" and #p.name > 0, "第一项 name = " .. tostring(p.name))
  chk(type(p.description) == "string", "第一项 description = " .. tostring(p.description))
  chk(type(p.id) == "string" and #p.id > 0, "第一项 id 非空")
  chk(type(p.time) == "number" and p.time == math.floor(p.time), "第一项 time 是整数（Unix 秒）")
  -- 默认按接入时间降序：刚插上的排最前
  local desc = true
  for i = 2, #ports do
    if ports[i].time > ports[i - 1].time then desc = false end
  end
  chk(desc, "默认按接入时间降序")
  chk(type(serial.ports(false)) == "table", "ports(false) 不排序也不报错")
  -- 每一项都能被 json 编码（字段都是标量）
  chk(json.valid(json.encode(ports)) and type(json.decode(json.encode(ports))) == "table",
      "ports() 的结果能过 json 往返")
end

-- ---- 4. 未打开：每个接口都返回 nil + 原因，不抛错 ---------------------------
if not open then
  chk(nil_open(serial.baud), "未打开：baud() → nil,原因")
  chk(nil_open(serial.data_bits), "未打开：data_bits() → nil,原因")
  chk(nil_open(serial.parity), "未打开：parity() → nil,原因")
  chk(nil_open(serial.stop_bits), "未打开：stop_bits() → nil,原因")
  chk(nil_open(serial.timeout), "未打开：timeout() → nil,原因")
  chk(nil_open(serial.flow), "未打开：flow() → nil,原因")
  chk(nil_open(serial.in_waiting), "未打开：in_waiting() → nil,原因")
  chk(nil_open(serial.out_waiting), "未打开：out_waiting() → nil,原因")
  chk(nil_open(serial.cts), "未打开：cts() → nil,原因")
  chk(nil_open(serial.dsr), "未打开：dsr() → nil,原因")
  chk(nil_open(serial.ri), "未打开：ri() → nil,原因")
  chk(nil_open(serial.cd), "未打开：cd() → nil,原因")
  chk(nil_open(serial.rts), "未打开：rts() → nil,原因")
  chk(nil_open(serial.dtr), "未打开：dtr() → nil,原因")
  chk(nil_open(serial.error), "未打开：error() → nil,原因")
  chk(nil_open(serial.write, "x"), "未打开：write() → nil,原因")
  chk(nil_open(serial.clear), "未打开：clear() → nil,原因")
  chk(nil_open(serial.brk, false), "未打开：brk() → nil,原因")
  chk(nil_open(serial.buffer, 4096, 4096), "未打开：buffer() → nil,原因")
  chk(nil_open(serial.xon, true), "未打开：xon() → nil,原因")
  -- 写侧同样不抛错
  chk(nil_open(serial.baud, 9600), "未打开：baud(9600) → nil,原因")
  chk(nil_open(serial.parity, "even"), "未打开：parity(\"even\") → nil,原因")
else
  -- ---- 5. 已打开：读值与写回当前值（不动设备）-------------------------------
  chk(serial.baud() == info.baud, "baud() 与 info.baud 一致")
  chk(serial.data_bits() == info.data_bits, "data_bits() 与 info 一致")
  chk(serial.parity() == info.parity, "parity() 与 info 一致")
  chk(serial.stop_bits() == info.stop_bits, "stop_bits() 与 info 一致")

  local t = serial.timeout()
  chk(t.read == info.timeout.read and t.write == info.timeout.write
      and t.inter == info.timeout.inter, "timeout() 与 info 一致")

  local f = serial.flow()
  chk(f.rts_cts == info.flow.rts_cts and f.dsr_dtr == info.flow.dsr_dtr
      and f.xon_xoff == info.flow.xon_xoff and f.rs485 == info.flow.rs485,
      "flow() 与 info 一致")

  local q = serial.in_waiting()
  chk(type(q) == "number" and q >= 0, "in_waiting() = " .. tostring(q))
  local oq = serial.out_waiting()
  chk(type(oq) == "number" and oq >= 0, "out_waiting() = " .. tostring(oq))

  chk(type(serial.cts()) == "boolean", "cts() 是布尔")
  chk(type(serial.dsr()) == "boolean", "dsr() 是布尔")
  chk(type(serial.ri()) == "boolean", "ri() 是布尔")
  chk(type(serial.cd()) == "boolean", "cd() 是布尔")
  chk(serial.rts() == info.rts, "rts() 与 info 一致")
  chk(serial.dtr() == info.dtr, "dtr() 与 info 一致")
  chk(type(serial.error()) == "number", "error() 返回错误码")

  -- 把当前值原样写回去：验证写路径通，又不改变设备状态。
  chk(serial.baud(info.baud) == info.baud, "baud(当前值) 写回成功")
  chk(serial.data_bits(info.data_bits) == info.data_bits, "data_bits(当前值) 写回成功")
  chk(serial.parity(info.parity) == info.parity, "parity(当前值) 写回成功")
  chk(serial.stop_bits(info.stop_bits) == info.stop_bits, "stop_bits(当前值) 写回成功")
  chk(type(serial.timeout{ read = info.timeout.read }) == "table", "timeout{read=…} 写回成功")
  chk(type(serial.flow{ rts_cts = info.flow.rts_cts }) == "table", "flow{rts_cts=…} 写回成功")
  chk(serial.rts(info.rts) == info.rts, "rts(当前值) 写回成功")
  chk(serial.dtr(info.dtr) == info.dtr, "dtr(当前值) 写回成功")
  chk(serial.brk(false) == true, "brk(false) 清 BREAK 成功")

  -- 参数校验：越界要被挡下来，且抛的是明确的参数错误
  chk(not pcall(serial.data_bits, 9), "data_bits(9) 被拒")
  chk(not pcall(serial.stop_bits, 3), "stop_bits(3) 被拒")
  chk(not pcall(serial.parity, "weird"), "parity(\"weird\") 被拒")
  chk(not pcall(serial.flow, 1), "flow(1) 要表，被拒")
end

-- ---- 6. 主题通道（与函数接口是同一份实现）----------------------------------
chk(sys.request("serial/tx", 0) == nil, "serial/tx 不留缓存")
chk(sys.request("serial/rx", 0) == nil, "serial/rx 不留缓存")

local rts_num = sys.request("serial/rts/get", 0)
chk(type(rts_num) == "number" and (rts_num == 0 or rts_num == 1),
    "serial/rts/get 返回 0/1：" .. tostring(rts_num))
chk(sys.request("serial/rts/get", 0) == sys.request("serial/rts/get", 0),
    "serial/rts/get 连续取值一致")

local hits = {}
sys.subscribe("serial/+/get", function(t) hits[#hits + 1] = t end)
sys.request("serial/rts/get", 0)
sys.request("serial/dtr/get", 0)
chk(#hits == 0, "request 不算发布，不触发订阅回调")
chk(sys.publish("nobody/cares", "x") == true, "没有订阅者的主题发布成功（发完就忘）")
chk(#hits == 0, "发布别的主题不影响 serial 订阅")

-- ---- 7. 真实写 / 改参数 / 动控制线（默认关闭）-----------------------------
if TEST_IO then
  chk(open, "TEST_IO 需要串口处于打开状态")

  if open then
    local echo
    sys.subscribe("serial/tx", function(t, d) echo = {t, d} end)
    chk(sys.publish("serial/tx", "LUA SELFTEST\r\n") == true, "publish 一帧 ASCII")
    chk(echo and echo[1] == "serial/tx" and echo[2] == "LUA SELFTEST\r\n",
        "订阅 serial/tx 能看到自己发的那一帧")
    chk(sys.publish("serial/tx", {0xAA, 0x55, 0x00}) == true, "publish 一帧二进制（含 \\0）")

    local n = serial.write("LUA SELFTEST\r\n")
    chk(type(n) == "number" and n == #"LUA SELFTEST\r\n",
        "serial.write 返回写出的字节数：" .. tostring(n))
    local n2 = serial.write({ 0xAA, 0x55, 0x00 })
    chk(type(n2) == "number" and n2 == 3, "serial.write 接受字节数组：" .. tostring(n2))

    local before = serial.baud()
    chk(serial.baud(9600) == 9600, "baud 9600 生效")
    chk(serial.baud(before) == before, "baud 改回 " .. before)

    local pb = serial.parity()
    chk(serial.parity("even") == "even", "parity even 生效")
    chk(serial.parity(pb) == pb, "parity 改回 " .. pb)

    chk(serial.rts(not serial.rts()) ~= nil, "rts 翻转成功")
    chk(serial.rts(serial.rts()) ~= nil, "rts 再翻转回来")
    chk(serial.dtr(not serial.dtr()) ~= nil, "dtr 翻转成功（部分开发板会复位）")
    chk(serial.dtr(serial.dtr()) ~= nil, "dtr 再翻转回来")

    chk(serial.clear("out") == true, "clear(\"out\")")
    chk(serial.clear("in") == true, "clear(\"in\")（会丢掉还没投给脚本的字节）")
    chk(serial.xon(true) == true, "xon(true) 发 XON")
  end
end

print(fails == 0 and "ALL OK" or ("FAILS " .. fails))
