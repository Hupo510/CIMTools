-- ============================================================================
--  mqtt-tls.lua —— MQTT over TLS（mbedTLS）最小示例
-- ----------------------------------------------------------------------------
--  演示的接口：
--    mqtt.connect{ tls=true, ca_file=..., cert_file/key_file=..., verify=...,
--                  insecure=..., tls_version="tlsv1.2"|"tlsv1.3",
--                  will={ topic=, payload=, qos=, retain= } }
--
--  TLS 说明：
--    · ca_file 留空 / 不写：使用 Windows 系统证书库校验 broker 证书；
--    · ca_file 指定 PEM：用这份 CA 校验证书链与主机名（自签调试用）；
--    · insecure = true：仍校验证书链，但跳过主机名匹配；
--    · verify = false：跳过全部证书校验（仅调试，不要用于生产）；
--    · 客户端双向认证：cert_file 与 key_file 必须成对提供（暂不支持私钥口令）。
--
--  本地调试可先起带自签证书的测试 broker（证书 SAN 含 localhost / 127.0.0.1）：
--    python build/verify/mqtt_server.py 18884 --tls \
--        --cert build/verify/mqtt_cert.pem --key build/verify/mqtt_key.pem
--  环境变量 LUA_MQTT_TLS_HOST / LUA_MQTT_TLS_PORT / LUA_MQTT_CA 可覆盖默认值。
-- ============================================================================

local host = os.getenv("LUA_MQTT_TLS_HOST") or "localhost"
local port = tonumber(os.getenv("LUA_MQTT_TLS_PORT") or "18884")
local ca = os.getenv("LUA_MQTT_CA")
if not ca then ca = "build/verify/mqtt_cert.pem" end   -- 自签测试证书；生产请删掉这行用系统库

sys.task(function()
  local conn, err = mqtt.connect({
    host = host, port = port,
    client_id = "cimtools-tls-demo",
    keepalive = 30,
    protocol = "3.1.1",
    tls = true,
    ca_file = ca,              -- 用系统证书库时改传 nil（并删掉默认值）
    verify = true,
    tls_version = nil,         -- nil = 允许 1.2 / 1.3；也可写 "tlsv1.2" / "tlsv1.3"
    will = {
      topic = "demo/tls/status",
      payload = "offline",
      qos = 1, retain = true,
    },
    timeout = 8000,
  })
  if not conn then
    print("[MQTT-TLS] 连接失败：" .. tostring(err))
    return
  end
  print("[MQTT-TLS] 已连接 " .. tostring(conn) .. "（" .. conn:state() .. "）")

  local granted, serr = conn:subscribe("demo/tls/#", 1)
  if not granted then
    print("[MQTT-TLS] 订阅失败：" .. tostring(serr))
    conn:disconnect()
    return
  end

  local payload = "secure\0binary\255ok"
  local ok, perr = conn:publish("demo/tls/echo", payload, { qos = 1, timeout = 5000 })
  if not ok then
    print("[MQTT-TLS] 发布失败：" .. tostring(perr))
  else
    local msg, merr = conn:recv(5000)
    if msg then
      print(string.format("[MQTT-TLS] ← %s：%d 字节（内容一致：%s）",
          msg.topic, #msg.payload, tostring(msg.payload == payload)))
    else
      print("[MQTT-TLS] 接收失败：" .. tostring(merr))
    end
  end

  conn:disconnect()
  conn:recv(2000)
  print("[MQTT-TLS] 已断开（" .. conn:state() .. "）")
end)
