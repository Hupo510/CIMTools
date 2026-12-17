-- ============================================================================
--  mqtt-basic.lua —— MQTT 明文收发最小示例
-- ----------------------------------------------------------------------------
--  演示的接口：
--    mqtt.connect(opts) -> conn         建立连接（等 CONNACK）
--    conn:subscribe(topic[, qos|opts])   订阅（等 SUBACK），返回授权 QoS
--    conn:publish(topic, payload, opts)  发布（QoS1 等 PUBACK）
--    conn:recv([timeout_ms])             收一条：{topic,payload,qos,retain,mid}
--    conn:unsubscribe(topic) / conn:disconnect() / conn:state()
--
--  改下面的 host/port/topic 为你的 broker；本地可先起测试服务：
--    python build/verify/mqtt_server.py 18883
--  环境变量 LUA_MQTT_HOST / LUA_MQTT_PORT / LUA_MQTT_TOPIC 可覆盖默认值。
-- ============================================================================

local host = os.getenv("LUA_MQTT_HOST") or "127.0.0.1"
local port = tonumber(os.getenv("LUA_MQTT_PORT") or "18883")
local topic = os.getenv("LUA_MQTT_TOPIC") or "demo/echo"

sys.task(function()
  local conn, err = mqtt.connect({
    host = host, port = port,
    client_id = "cimtools-demo",
    keepalive = 30,
    timeout = 5000,
  })
  if not conn then
    print("[MQTT] 连接失败：" .. tostring(err))
    return
  end
  print("[MQTT] 已连接 " .. tostring(conn) .. "（" .. conn:state() .. "）")

  local granted, serr = conn:subscribe(topic, 1)
  if not granted then
    print("[MQTT] 订阅失败：" .. tostring(serr))
    conn:disconnect()
    return
  end
  print("[MQTT] 已订阅 " .. topic .. "（授权 QoS " .. granted .. "）")

  for i = 1, 3 do
    local text = string.format("hello mqtt #%d", i)
    local ok, perr = conn:publish(topic, text, { qos = 1, timeout = 5000 })
    if not ok then
      print("[MQTT] 发布失败：" .. tostring(perr))
      break
    end
    print("[MQTT] → 发布：" .. text)

    local msg, merr = conn:recv(3000)
    if not msg then
      print("[MQTT] 接收结束：" .. tostring(merr))
      break
    end
    print(string.format("[MQTT] ← 收到 %s（QoS %d%s）：%s",
        msg.topic, msg.qos, msg.retain and "，retained" or "", msg.payload))
    sys.wait(200)
  end

  conn:unsubscribe(topic)
  conn:disconnect()
  local _, cerr = conn:recv(2000)
  print("[MQTT] 已断开：" .. tostring(cerr) .. "（" .. conn:state() .. "）")
end)
