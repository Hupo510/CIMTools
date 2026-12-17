-- ============================================================================
--  mqtt_test.lua —— `mqtt` 模块自测
-- ----------------------------------------------------------------------------
--  需要本地 MQTT 测试 broker（build/verify/mqtt_server.py）：
--    python build/verify/mqtt_server.py 18883
--    python build/verify/mqtt_server.py 18884 --tls \
--        --cert build/verify/mqtt_cert.pem --key build/verify/mqtt_key.pem
--  然后运行：
--    ./build/tests/lua_http_host.exe lua/tests/mqtt_test.lua
--
--  可用环境变量改端口 / 证书路径：
--    LUA_MQTT_PORT      明文端口（默认 18883）
--    LUA_MQTT_TLS_PORT  TLS 端口（默认 18884）
--    LUA_MQTT_CA        TLS 自签证书（默认 build/verify/mqtt_cert.pem）
--
--  覆盖：顶层拦截、参数校验、QoS 0/1/2、通配符、退订、二进制与 64 KiB 大
--  负载、retain 投递与清除、断开后各接口、MQTT 5 / 3.1、TLS 证书校验 /
--  insecure / verify=false / TLS 1.2 / 1.3、连接超时、协程挂起时其它任务照跑。
--
--  全部通过时最后一行是 "ALL OK (n)"；有失败逐条打 "FAIL 说明" 并给出失败数。
-- ============================================================================

local fails = 0
local total = 0

local function chk(cond, name)
  total = total + 1
  if cond then print("ok   " .. name)
  else fails = fails + 1; print("FAIL " .. name) end
end

local function fail_of(fn, name)
  total = total + 1
  local ok, err = pcall(fn)
  if ok then fails = fails + 1; print("FAIL " .. name .. "：本应报错却成功了")
  else print("ok   " .. name .. "\n     -> " .. tostring(err)) end
end

local port = tonumber(os.getenv("LUA_MQTT_PORT") or "18883")
local tls_port = tonumber(os.getenv("LUA_MQTT_TLS_PORT") or "18884")
local ca = os.getenv("LUA_MQTT_CA") or "build/verify/mqtt_cert.pem"

local function opts(extra)
  local t = { host = "127.0.0.1", port = port }
  for k, v in pairs(extra or {}) do t[k] = v end
  return t
end

-- ---- 0. 顶层与参数校验 ------------------------------------------------------
fail_of(function() mqtt.connect(opts{ client_id = "top" }) end,
        "顶层调用 mqtt.connect 报错")
fail_of(function() mqtt.connect("notatable") end, "非表参数报错")

chk(mqtt.version == "1.0", "mqtt.version == 1.0")

sys.task(function()
  -- ---- 1. connect 参数校验（不发网络） -------------------------------------
  local c, e = mqtt.connect({})
  chk(c == nil and e == "host 不能为空", "缺 host 被拒")

  c, e = mqtt.connect({ host = "127.0.0.1", port = 0 })
  chk(c == nil and e ~= nil and e:find("port", 1, true) ~= nil, "port 越界被拒")

  c, e = mqtt.connect({ host = "127.0.0.1", keepalive = -1 })
  chk(c == nil and e ~= nil and e:find("keepalive", 1, true) ~= nil, "keepalive 越界被拒")

  c, e = mqtt.connect({ host = "127.0.0.1", protocol = "4.0" })
  chk(c == nil and e ~= nil and e:find("protocol", 1, true) ~= nil, "protocol 非法字符串被拒")

  c, e = mqtt.connect({ host = "127.0.0.1", protocol = 6 })
  chk(c == nil and e ~= nil and e:find("protocol", 1, true) ~= nil, "protocol 非法数字被拒")

  c, e = mqtt.connect({ host = "127.0.0.1", clean_start = false })
  chk(c == nil and e ~= nil and e:find("client_id", 1, true) ~= nil,
      "clean_start=false 缺 client_id 被拒")

  c, e = mqtt.connect({ host = "127.0.0.1", tls = true, cert_file = "a.pem" })
  chk(c == nil and e ~= nil and e:find("cert_file", 1, true) ~= nil,
      "TLS 只给 cert_file 被拒")

  c, e = mqtt.connect({ host = "127.0.0.1", tls = true, tls_version = "tlsv1.1" })
  chk(c == nil and e ~= nil and e:find("tls_version", 1, true) ~= nil,
      "tls_version 非法被拒")

  c, e = mqtt.connect({ host = "127.0.0.1", will = 123 })
  chk(c == nil and e ~= nil and e:find("will", 1, true) ~= nil, "will 非表被拒")

  c, e = mqtt.connect({ host = "127.0.0.1", will = { payload = "x" } })
  chk(c == nil and e ~= nil and e:find("will.topic", 1, true) ~= nil,
      "will 缺 topic 被拒")

  -- ---- 2. 明文连接与基础收发 ------------------------------------------------
  local a, err = mqtt.connect(opts{
    client_id = "lua_test_a", keepalive = 30, username = "user", password = "pass",
  })
  chk(a ~= nil and err == nil, "明文连接成功")
  if not a then
    print("FAILS " .. fails .. " / " .. total)
    return
  end
  chk(a:state() == "connected", "state == connected")
  chk(tostring(a):find("mqtt.conn(127.0.0.1:", 1, true) ~= nil, "tostring(conn)")

  -- 订阅：QoS 1 / 0 / 2 分别返回授权的 QoS
  local q, se = a:subscribe("test/q/#", 1)
  chk(q == 1 and se == nil, "subscribe QoS1 返回 1")
  q, se = a:subscribe("test/wild/+", 0)
  chk(q == 0 and se == nil, "subscribe QoS0 返回 0")
  q, se = a:subscribe("test/bin/#", 2)
  chk(q == 2 and se == nil, "subscribe QoS2 返回 2")

  c, e = a:subscribe("", 0)
  chk(c == nil and e ~= nil and e:find("topic", 1, true) ~= nil, "subscribe 空 topic 被拒")
  c, e = a:subscribe("test/x", 3)
  chk(c == nil and e ~= nil and e:find("qos", 1, true) ~= nil, "subscribe qos=3 被拒")
  fail_of(function() a:subscribe("test/x", "bad") end, "subscribe qos 类型错抛错")

  -- 发布参数校验
  c, e = a:publish("", "x", { qos = 0 })
  chk(c == nil and e ~= nil and e:find("topic", 1, true) ~= nil, "publish 空 topic 被拒")
  c, e = a:publish("test/q/x", "x", { qos = 3 })
  chk(c == nil and e ~= nil and e:find("qos", 1, true) ~= nil, "publish qos=3 被拒")
  c, e = a:publish("test/q/x", string.rep("x", 16 * 1024 * 1024 + 1))
  chk(c == nil and e ~= nil and e:find("消息过大", 1, true) ~= nil, "publish 超 16 MiB 被拒")

  -- QoS0 自发自收
  local ok, pe = a:publish("test/q/zero", "zero", { qos = 0 })
  chk(ok == true and pe == nil, "publish QoS0 返回 true")
  local m, me = a:recv(2000)
  chk(m ~= nil and me == nil, "recv 收到消息")
  chk(m ~= nil and m.topic == "test/q/zero" and m.payload == "zero"
      and m.qos == 0 and m.retain == false and type(m.mid) == "number",
      "QoS0 消息内容/字段正确")

  -- 二进制负载（含 NUL 与 0xFF）
  local bin = "\0\1\2\255end\0"
  ok, pe = a:publish("test/q/bin2", bin, { qos = 1 })
  chk(ok == true and pe == nil, "publish QoS1 二进制返回 true")
  m, me = a:recv(2000)
  chk(m ~= nil and m.payload == bin and #m.payload == #bin and m.qos == 1,
      "QoS1 二进制负载原样回显")

  -- QoS2 四步握手
  ok, pe = a:publish("test/bin/two", "two", { qos = 2 })
  chk(ok == true and pe == nil, "publish QoS2 返回 true")
  m, me = a:recv(3000)
  chk(m ~= nil and m.topic == "test/bin/two" and m.payload == "two" and m.qos == 2,
      "QoS2 消息送达")

  -- 通配符 +：只有单段匹配
  ok, pe = a:publish("test/wild/a", "wa", { qos = 0 })
  chk(ok == true, "publish 通配符命中主题")
  m, me = a:recv(2000)
  chk(m ~= nil and m.topic == "test/wild/a" and m.payload == "wa", "test/wild/+ 收到单段")
  ok, pe = a:publish("test/wild/a/b", "no", { qos = 0 })
  chk(ok == true, "publish 通配符多段主题")
  m, me = a:recv(150)
  chk(m == nil and me == "超时", "test/wild/+ 不匹配多段")

  -- recv(0) 非阻塞
  m, me = a:recv(0)
  chk(m == nil and me == "超时", "recv(0) 无消息立刻超时")

  -- 退订
  local uok, ue = a:unsubscribe("test/wild/+")
  chk(uok == true and ue == nil, "unsubscribe 返回 true")
  c, e = a:unsubscribe("")
  chk(c == nil and e ~= nil, "unsubscribe 空 topic 被拒")
  ok, pe = a:publish("test/wild/b", "wb", { qos = 0 })
  chk(ok == true, "退订后 publish 成功")
  m, me = a:recv(150)
  chk(m == nil and me == "超时", "退订后不再收到消息")

  -- 64 KiB 大负载
  local big = string.rep("0123456789abcdef", 4096)
  ok, pe = a:publish("test/q/big", big, { qos = 1, timeout = 8000 })
  chk(ok == true and pe == nil, "64 KiB 负载发布成功")
  m, me = a:recv(4000)
  chk(m ~= nil and #m.payload == #big and m.payload == big, "64 KiB 负载完整收到")

  -- ---- 3. retain 投递与清除 ------------------------------------------------
  ok, pe = a:publish("test/retain/k", "keepme", { qos = 1, retain = true })
  chk(ok == true and pe == nil, "发布 retained 消息")

  local b, be = mqtt.connect(opts{ client_id = "lua_test_b" })
  chk(b ~= nil and be == nil, "连接 B 成功")
  if b then
    q, se = b:subscribe("test/retain/#", 1)
    chk(q == 1 and se == nil, "B 订阅 retained 主题")
    m, me = b:recv(2000)
    chk(m ~= nil and m.topic == "test/retain/k" and m.payload == "keepme"
        and m.retain == true and m.qos == 1, "新订阅者立刻收到 retained 消息")

    -- 挂起 recv 等待时，同帧其它协程照常运行
    local order = {}
    sys.task(function()
      local mm, ee = b:recv(300)
      order[#order + 1] = "recv:" .. tostring(mm) .. ":" .. tostring(ee)
    end)
    sys.task(function()
      sys.wait(50)
      order[#order + 1] = "tick"
    end)
    sys.wait(450)
    chk(#order == 2 and order[1] == "tick" and order[2] == "recv:nil:超时",
        "recv 挂起时其它协程继续跑（顺序：" .. table.concat(order, ",") .. "）")

    uok, ue = b:unsubscribe("test/retain/#")
    chk(uok == true and ue == nil, "B 退订 retained 主题")

    -- 清空 retained（空负载 + retain=1）
    ok, pe = a:publish("test/retain/k", "", { qos = 1, retain = true })
    chk(ok == true and pe == nil, "清除 retained 消息")
    ok, pe = a:publish("test/retain/z", "nope", { qos = 1 })
    chk(ok == true, "B 退订后发布普通消息")
    m, me = b:recv(150)
    chk(m == nil and me == "超时", "B 退订后收不到")

    local c2, ce2 = mqtt.connect(opts{ client_id = "lua_test_c" })
    chk(c2 ~= nil and ce2 == nil, "连接 C 成功")
    if c2 then
      q, se = c2:subscribe("test/retain/#", 1)
      chk(q == 1 and se == nil, "C 订阅已清除的 retained 主题")
      m, me = c2:recv(200)
      chk(m == nil and me == "超时", "retained 已被清除不再投递")
      c2:disconnect()
      m, me = c2:recv(2000)
      chk(m == nil and me ~= nil, "C 断开后 recv 返回错误")
      chk(c2:state() == "disconnected", "C state == disconnected")
    end
  end

  -- ---- 4. 断开行为 ---------------------------------------------------------
  local dok, de = a:disconnect()
  chk(dok == true and de == nil, "disconnect 返回 true")
  m, me = a:recv(2000)
  chk(m == nil and me ~= nil, "断开后 recv 返回 nil, err")
  chk(a:state() == "disconnected", "state == disconnected")
  c, e = a:publish("test/q/x", "x", { qos = 0 })
  chk(c == nil and e ~= nil, "断开后 publish 被拒")
  c, e = a:subscribe("test/q/#", 0)
  chk(c == nil and e ~= nil, "断开后 subscribe 被拒")
  c, e = a:unsubscribe("test/q/#")
  chk(c == nil and e ~= nil, "断开后 unsubscribe 被拒")
  c, e = a:disconnect()
  chk(c == nil and e ~= nil, "重复 disconnect 被拒")

  if b then
    b:disconnect()
    b:recv(1500)
  end

  -- ---- 5. MQTT 5 / 3.1 与 will / 账号 --------------------------------------
  local v5, e5 = mqtt.connect(opts{
    client_id = "lua_test_v5", protocol = "5", username = "u5", password = "p5",
    will = { topic = "test/will/a", payload = "bye", qos = 1, retain = false },
  })
  chk(v5 ~= nil and e5 == nil, "MQTT 5 连接成功（带 will 与账号）")
  if v5 then
    q, se = v5:subscribe("test/v5/#", 1)
    chk(q == 1 and se == nil, "MQTT 5 subscribe 成功")
    ok, pe = v5:publish("test/v5/a", "five\0ok", { qos = 1 })
    chk(ok == true and pe == nil, "MQTT 5 publish 成功")
    m, me = v5:recv(2000)
    chk(m ~= nil and m.topic == "test/v5/a" and m.payload == "five\0ok" and m.qos == 1,
        "MQTT 5 消息送达")
    v5:disconnect()
    v5:recv(1500)
  end

  local v3, e3 = mqtt.connect(opts{ client_id = "lua_test_v3", protocol = "3.1" })
  chk(v3 ~= nil and e3 == nil, "MQTT 3.1 连接成功")
  if v3 then
    q, se = v3:subscribe("test/v3/#", 0)
    chk(q == 0 and se == nil, "MQTT 3.1 subscribe 成功")
    v3:disconnect()
    v3:recv(1500)
  end

  -- ---- 6. 连不上 / 超时 -----------------------------------------------------
  c, e = mqtt.connect(opts{ client_id = "lua_test_refused", port = 1, timeout = 300 })
  chk(c == nil and e ~= nil and (e:find("超时", 1, true) ~= nil or e:find("连接失败", 1, true) ~= nil),
      "连不上/超时返回 nil, err")

  -- ---- 7. TLS（证书校验 / 主机名 / insecure / 版本） -------------------------
  local t, te = mqtt.connect{
    host = "localhost", port = tls_port, client_id = "lua_test_tls",
    tls = true, ca_file = ca, verify = true, timeout = 5000,
  }
  chk(t ~= nil and te == nil, "TLS 校验 CA + 主机名连接成功（localhost）")
  if t then
    chk(t:state() == "connected", "TLS state == connected")
    q, se = t:subscribe("test/tls/#", 1)
    chk(q == 1 and se == nil, "TLS subscribe 成功")
    ok, pe = t:publish("test/tls/a", "tls\0ok", { qos = 1 })
    chk(ok == true and pe == nil, "TLS publish 成功")
    m, me = t:recv(3000)
    chk(m ~= nil and m.topic == "test/tls/a" and m.payload == "tls\0ok" and m.qos == 1,
        "TLS 消息送达")
    t:disconnect()
    t:recv(1500)
  end

  c, e = mqtt.connect{
    host = "localhost", port = tls_port, client_id = "lua_test_tls_noca",
    tls = true, verify = true, timeout = 5000,
  }
  chk(c == nil and e ~= nil and e:find("连接失败", 1, true) ~= nil,
      "自签证书未提供 CA 时校验失败")

  local nv, nve = mqtt.connect{
    host = "127.0.0.1", port = tls_port, client_id = "lua_test_tls_nv",
    tls = true, verify = false, timeout = 5000,
  }
  chk(nv ~= nil and nve == nil, "TLS verify=false 跳过证书校验可连接")
  if nv then nv:disconnect(); nv:recv(1500) end

  local ni, nie = mqtt.connect{
    host = "localhost", port = tls_port, client_id = "lua_test_tls_in",
    tls = true, ca_file = ca, insecure = true, timeout = 5000,
  }
  chk(ni ~= nil and nie == nil, "TLS insecure 仍校验链、跳过主机名可连接")
  if ni then ni:disconnect(); ni:recv(1500) end

  local t12, e12 = mqtt.connect{
    host = "localhost", port = tls_port, client_id = "lua_test_tls_12",
    tls = true, ca_file = ca, tls_version = "tlsv1.2", timeout = 5000,
  }
  chk(t12 ~= nil and e12 == nil, "TLS 1.2 限定连接成功")
  if t12 then t12:disconnect(); t12:recv(1500) end

  local t13, e13 = mqtt.connect{
    host = "localhost", port = tls_port, client_id = "lua_test_tls_13",
    tls = true, ca_file = ca, tls_version = "tlsv1.3", timeout = 5000,
  }
  chk(t13 ~= nil and e13 == nil, "TLS 1.3 限定连接成功")
  if t13 then t13:disconnect(); t13:recv(1500) end

  if fails == 0 then
    print("ALL OK (" .. total .. ")")
  else
    print("FAILS " .. fails .. " / " .. total)
  end
end)
