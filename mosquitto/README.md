# mosquitto/ —— 从 Mosquitto 2.1.4 移植的 MQTT 客户端（mbedTLS + libuv）

本目录是上游 **Eclipse Mosquitto 2.1.4** 客户端库的一份裁剪移植，接入本工程
自带的 `mbedtls/`（替代 OpenSSL）与 `libuv/`（异步事件循环），再经
`mosquitto/ext/mqttx` 供界面线程使用（`src/mqttview/` MQTT 客户端工作台）与
`lua/ext/lua_mqtt.c` 暴露给 Lua 脚本。**不是 broker 源码**。

## 来源与许可

| 项 | 值 |
| --- | --- |
| 上游 | Eclipse Mosquitto **2.1.4**（原始源码 `D:\Hupo\CUI-Serial\mosquitto`） |
| 许可 | EPL-2.0 OR EDL-1.0，见本目录 `LICENSE.txt`、`epl-v20`、`edl-v10`；仓库根 `Licenses.txt` 已登记 |
| 依赖 | `mbedtls/`（TLS 1.2 / 1.3 + X.509 + PSA）、`libuv/`（线程 / 事件循环 / uv_poll / uv_timer）；系统库 `ws2_32` `bcrypt` `crypt32` `advapi32` |

## 目录结构

```
mosquitto/
  config.h              本工程构建时用的配置头（WITH_TLS=1、OPENSSL_NO_ENGINE、strcasecmp 兼容…）
  include/
    mosquitto.h         对外头（客户端 API）
    mosquitto/*.h       内部公共头（defs/types/properties…）
  lib/                  客户端库主体（上游 lib/ 拷贝后裁剪）
    net_ws.c / http_client.c / picohttpparser.c/.h
                        内置 WebSocket 传输（ws:// / wss://；含握手用的 picohttpparser）
  libcommon/            客户端用到的公共工具（memory/strings/file/time/topic/utf8/random/mqtt/property + base64）
  ext/
    mqttx.h / mqttx.c   本工程写的 libuv 后台线程封装（类比 curl/ext/httpx）
  LICENSE.txt / epl-v20 / edl-v10
```

### 从上游拷了什么、删了什么

**保留**：客户端 `lib/` 全部核心文件（connect / loop / packet / send_* / handle_* /
actions_* / callbacks / messages / options / net_mosq / logging / util_mosq /
property_mosq / alias_mosq / libmosquitto 等）、`libcommon/` 里客户端需要的文件、
公开头与必要内部头、许可文件。

**删除/未移植**（不进 exe）：

* `src/`、`plugins/`、`common/`：broker、桥接、动态插件、持久化等；
* SOCKS5、SRV 记录（`srv_mosq.c` 保留空壳/未启用）；
* `password_common.c` / `cjson_common.c`：旧版口令 / cJSON 依赖，客户端用不到；
* `base64_common.c` 以 mbedTLS 重写（`mbedtls_base64_encode/decode`），供 WebSocket 握手使用；
* `net_mosq_ocsp.c`、`tls_mosq.c`（OpenSSL 实现）与所有 OpenSSL include。

**WebSocket（后续补齐）**：为对齐 MQTTX 的 `ws:// / wss://`，从上游拷回了
`lib/net_ws.c`、`lib/http_client.c`、`lib/picohttpparser.c/.h`，`config.h` 定义
`WITH_WEBSOCKETS WS_IS_BUILTIN`；`net_ws.c` 的 `ws__create_accept_key` 改用
`psa_hash_compute(PSA_ALG_SHA_1)` + `mosquitto_base64_encode`（`libcommon/base64_common.c`），
不再依赖 OpenSSL BIO。wss 的 TLS 仍由 `net_mosq.c` 的 mbedTLS 层承载。

## 相对上游的关键修改

| 文件 | 修改 |
| --- | --- |
| `config.h` | `#define WITH_TLS 1`、`OPENSSL_NO_ENGINE`、`WITH_WEBSOCKETS WS_IS_BUILTIN`；补齐 Windows/MSVC 缺的 `strcasecmp` 等兼容宏、`BROKER_EXPORT`、`SSL_VERIFY_NONE/PEER` |
| `lib/net_mosq.c` | **TLS 从 OpenSSL 改为 mbedTLS**：`net__init_tls` 调 `psa_crypto_init`；`mbedtls_ssl_config_defaults(CLIENT)` + 版本/校验模式/CA 链/客户端证书配置；CA 来自 `ca_file` / `ca_path` / Windows 系统证书库（`CertOpenSystemStoreW(ROOT/CA)` 逐张 DER 解析）；BIO 回调用非阻塞 `send/recv` 接入，握手由首次 `mbedtls_ssl_write/read` 自动推进，`WANT_READ/WANT_WRITE` 映射 `EAGAIN` 并维护 `want_write` / `tls_want_read`；`MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET` 重试忽略；`insecure` 时 `mbedtls_ssl_set_hostname(ssl, NULL)`（mbedtls 4.x 在 `VERIFY_REQUIRED` 下完全不调用 set_hostname 会报 `CERTIFICATE_VERIFICATION_WITHOUT_HOSTNAME`，所以始终调用，只把主机名传 NULL）；**ALPN**：`tls_alpn` 逗号拆分后 `mbedtls_ssl_conf_alpn_protocols`，释放时回收缓冲（`tls_alpn_buf/list`）；另外修复了原 `net__try_connect_tcp` 对多地址（如 `localhost` 先解析出 `::1` 但服务只监听 IPv4）的顺序连接问题——非阻塞模式改为并发发起并监听多个地址，先成功者胜出（失败立即关闭重试，100 ms 内未出结果则保留首个挂起地址） |
| `lib/mosquitto_internal.h` / `tls_mosq.h` / `net_mosq.h` | SSL 字段与原型换成 mbedTLS 类型（`mbedtls_ssl_context`、`mbedtls_ssl_config`、`mbedtls_x509_crt`、`mbedtls_pk_context`），`tls_want_read` 标记；`SSL_DATA_PENDING` 用 `mbedtls_ssl_get_bytes_avail`；删除 `net__tls_verify_hostname` 等 OpenSSL 专用接口 |
| `lib/options.c` | 去掉 OpenSSL include/engine 处理；`mosquitto_tls_set` 允许在 `tls_use_os_certs` 下 `cafile/capath` 均空；`mosquitto_tls_opts_set` 版本为空时保持默认；`MOSQ_OPT_SSL_CTX` 返回 `MOSQ_ERR_NOT_SUPPORTED` |
| `lib/loop.c` | 握手完成判断 `mbedtls_ssl_is_handshake_over`；未握手前不因普通待发包挂可写 |
| `lib/libmosquitto.c` | `mosquitto__destroy` 调 `net__tls_free`；`mosquitto_socket` 返回 `intptr_t`（64 位 SOCKET 句柄，避免截断）；`mosquitto_want_write` 在 `tls_want_read` 时返回 false；初始化 `tls_want_read=false`、默认 `tls_cert_reqs = SSL_VERIFY_PEER`（1） |
| `lib/connect.c` / `include/mosquitto/libmosquitto_connect.h` | 新增 `mosquitto_connect_bind_async_v5(mosq, host, port, keepalive, bind_address, properties)`：异步连接并携带 MQTT 5 CONNECT 属性（`connect_properties` 深拷贝、`client_generated=true`，由 `send__connect` 编进 CONNECT 报文） |
| `lib/http_client.c` | WebSocket 握手完成后 `send__connect` 传入 `connect_properties`（`client_generated` 时直接传，否则复制首节点并置 `client_generated=true`），使 ws/wss 同样支持 MQTT 5 属性；`http_client.h` 保留作为上游接口声明 |
| `lib/net_ws.c` | `ws__create_accept_key` 用 `psa_hash_compute(PSA_ALG_SHA_1)` + `mosquitto_base64_encode` 计算 `Sec-WebSocket-Accept`（去掉 OpenSSL BIO/base64） |
| `libcommon/base64_common.c` | 重写为 mbedTLS `mbedtls_base64_encode/decode` 实现，分配走 `mosquitto_malloc/free` |
| `libcommon/file_common.c` | MSVC 下用 `_unlink`（上游 `unlink`） |
| `lib/util_mosq.c` | 去掉 BIGNUM；`mosquitto__hex2bin` 手写解析（支持奇数位补 0），`sha1` 输出 20 字节 |
| `libcommon/random_common.c` | 用 Windows `BCryptGenRandom` 实现 `mosquitto__rand_bytes` |
| `include/mosquitto.h` / `libmosquitto_loop.h` | `mosquitto_socket()` 返回类型改 `intptr_t`（`libmosquitto.c` 同步） |
| `libcommon/*` | 删除 `password_common.c` / `base64_common.c` / `cjson_common.c`；其余按需保留 |

## `ext/mqttx`：libuv 后台线程封装

与 `curl/ext/httpx` 同一套路，供 C/Lua 在界面线程以"同步写法、异步执行"使用：

* **一个 `mqttx_client` 一个后台线程**：`uv_loop` + `uv_async`（前台作业队列）+
  多个 `mqttx_sess` 会话；`mqttx_client_new` 启动线程，`mqttx_client_free` 停线程回收。
* **前台到后台**：`mqttx_connect(publish/subscribe/unsubscribe/disconnect/conn_destroy)`
  把参数深拷贝成 `mqttx_job` 入队，`uv_async_send` 唤醒线程；`mqttx_conn` 只在前台
  线程创建/销毁，销毁后后台按 id 忽略残留作业。
* **后台会话**：每个会话一个 `struct mosquitto`，非阻塞 socket 用 `uv_poll` 监听
  可读（需要写 / TLS 握手需要写时再加可写），`uv_timer` 每 200 ms 调
  `mosquitto_loop_misc` / `loop_write` 并检查连接超时（默认 10 s）与断开宽限
  （1500 ms）。mosquitto 的同步回调（connect/disconnect/message/publish/subscribe/
  unsubscribe）在后台线程被调用后立刻转成 `mqttx_event` 拷贝进事件队列，再调用
  `host.wake` 叫醒前台。
* **后台到前台**：`mqttx_client_pump` 由前台帧循环调用，把事件逐条派发给
  `mqttx_event_fn`。**所有 mosquitto / mbedtls 调用只在后台线程；所有 Lua/UI
  回调只在前台线程**。事件中 `message` 的 topic/payload 都做了深拷贝，回调返回后
  即释放。
* 事件类型：`MQTX_EV_CONNECTED`（含 CONNACK 返回码）、`MQTX_EV_DISCONNECTED`、
  `MQTX_EV_MESSAGE`、`MQTX_EV_PUBLISHED`、`MQTX_EV_SUBSCRIBED`、`MQTX_EV_UNSUBSCRIBED`。
* **扩展选项**（`mqttx_opts`，全部在 `mx_copy_opts` 深拷贝进作业）：`ws` / `ws_path`
  （`MOSQ_OPT_TRANSPORT=2` 内置 WebSocket，默认路径 `/mqtt`）、`alpn`（`MOSQ_OPT_TLS_ALPN`）、
  MQTT 5 CONNECT 属性 `session_expiry_set/session_expiry_interval`、`receive_maximum`、
  `maximum_packet_size`、`topic_alias_maximum`、`request_response_information` /
  `request_problem_information`（`-1` = 不发送）、`user_props[32]`（User Property 键值对）。
  `protocol == 5` 时走 `mosquitto_connect_bind_async_v5`，否则 `mosquitto_connect_async`。
* **MQTT 5 发布属性**：`mqttx_publish_v5(conn, topic, payload, len, qos, retain, props)`
  接收 `mqttx_pub_props`（user_props、content_type、response_topic、correlation_data、
  payload_format_indicator、message_expiry_interval、topic_alias、subscription_identifier；
  0 / -1 表示不发送），后台 `MJ_PUBLISH` 深拷贝后在协议 5.0 下用
  `mosquitto_property_add_*` 组装 `mosquitto_property` 并调 `mosquitto_publish_v5`；
  非 5.0 携带属性时报错「发布属性需要 MQTT 5.0 协议」；`topic` 允许空串但必须给
  `topic_alias`（mosquitto 对空 topic + Topic Alias 合法）。原 `mqttx_publish` 保留为无属性
  版本；`MQTTX_EV_PUBLISHED` 仍回报成功/失败（失败带 `mx_strerror`）。
  mqttx 自己为每个订阅/退订保存 `mid → topic` 映射（各 16 条），`SUBSCRIBED` /
  `UNSUBSCRIBED` 事件带回主题，前端无需按顺序猜。

## Lua 封装

`lua/ext/lua_mqtt.c` 注册全局模块 `mqtt`（版本 `1.0`）：

```lua
sys.task(function()
  local conn, err = mqtt.connect({ host = "127.0.0.1", port = 18883 })
  if not conn then print("连接失败：" .. err); return end
  conn:subscribe("demo/#", 1)
  conn:publish("demo/echo", "hello", { qos = 1 })
  local msg = conn:recv(3000)     -- {topic,payload,qos,retain,mid}
  conn:disconnect()
end)
```

* 连接、发布、订阅、退订、等消息都在协程里挂起，经 `LEX_TASK_WAIT_MQTT` 由
  `lua_ext_pump` 调 `lex_mqtt_pump` 唤醒；`lua_sys.c` 的 `lex_task_refresh` 把
  到期时间计入帧循环唤醒，`lua_ext_alive` 计入 `mq_busy`（有连接存活时脚本算
  "还在跑"），停止脚本/关虚拟机时 `lex_mqtt_stop_all` / `lex_mqtt_shutdown`
  先销毁所有连接再释放任务。
* 完整接口、参数、返回值和示例见 `lua/api/mqtt.lua`、`lua/ext/README.md` 的
  「mqtt 模块」一节与 `lua/examples/mqtt-basic.lua`、`lua/examples/mqtt-tls.lua`。

## 构建接入

* `win32/CIMTools.vcxproj`：include 路径**放在最前**（`..\mosquitto;..\mosquitto\include;
  ..\mosquitto\lib;..\mosquitto\libcommon;..\mosquitto\ext`），否则 `libcommon` 会
  先命中 `pcre2/src/config.h` 导致 `BROKER_EXPORT` 未定义；源文件用通配
  `..\mosquitto\lib\*.c`、`..\mosquitto\libcommon\*.c`、`..\mosquitto\ext\*.c`，
  前两组 obj 分别落 `$(IntDir)mosq\`、`$(IntDir)mosqcommon\`，预处理器加
  `LIBMOSQUITTO_STATIC`。
* `tools/build_app.sh`：同样加 include 路径与 `LIBMOSQUITTO_STATIC`；通配展开前
  `set -f`（避免 shell 在仓库根把 `../mosquitto/lib/*.c` 错展开到并排的上游目录）；
  新增编译批次 `_mosq` / `_mosqcommon`（`/W0`）；对象过多后用
  `build/obj/app/link.rsp` 响应文件交给 link（命令行超 Windows 32K 限制）。
* 与 `TLS` 相关的系统库 `bcrypt.lib crypt32.lib secur32.lib ws2_32.lib` 已在链接清单。

## 测试与验证

本地测试 broker 是 `build/verify/mqtt_server.py`（Python 标准库实现的最小
MQTT 3.1.1 / 5.0 服务端，支持 QoS 0/1/2、retain、通配符、TLS）：

```bash
python build/verify/mqtt_server.py 18883
python build/verify/mqtt_server.py 18884 --tls \
    --cert build/verify/mqtt_cert.pem --key build/verify/mqtt_key.pem
./build/tests/lua_http_host.exe lua/tests/mqtt_test.lua
```

`mqtt_test.lua` 覆盖 81 项断言（明文 QoS 0/1/2、通配符、退订、二进制 / 64 KiB
大负载、retain 投递与清除、断开后行为、MQTT 5 / 3.1、连接超时、TLS 证书校验 /
`insecure` / `verify=false` / TLS 1.2 / 1.3、协程让出等）。示例脚本
`lua/examples/mqtt-basic.lua`、`lua/examples/mqtt-tls.lua` 也跑通了同一套 broker。

## 已知限制（刻意未做）

* 只支持单连接内 `publish` / `subscribe` / `unsubscribe` 串行等待确认（`recv` 不受限）；
* 不做自动重连、离线队列持久化、QoS>0 消息磁盘存储；
* 不暴露 MQTT 5 的 properties / 订阅选项 / 共享订阅等高级 API（协议版本 5 的
  基本 CONNECT/SUBSCRIBE/PUBLISH 可用）；
* 不支持 WebSocket / SOCKS5 / SRV / 代理；
* TLS 客户端证书私钥口令回调未实现（`mbedtls_pk_parse_keyfile(... NULL)`）；
* 没有 `$SYS` 等 broker 管理接口（那是 broker 的功能）。
