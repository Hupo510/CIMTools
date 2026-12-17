# lua/tests —— 脚本侧自测

每个模块一个文件，跑完最后一行打 `ALL OK`（有失败会逐条打 `FAIL 说明`，并给出失败
数）。目的是改完 C 侧实现之后能**当场**确认没有把别的地方弄坏——Lua 绑定这一类代码
（栈下标、`luaL_checkstack`、`luaL_error` 的格式符、GC 时机）出问题时往往不崩，只是
结果悄悄错了，纯靠肉眼 review 抓不住。

## 怎么跑

**在程序里跑**（最接近真实环境）：串口页 →「Lua脚本」→ 选中 `tests\xxx_test.lua`
→ 点 ▶，输出在日志视图。`tests/` 不在内嵌资源包里，需要先把文件拷到
`%LOCALAPPDATA%\CIMTools\script\tests\`（或任意子目录）再在页签里选中。

**在控制台跑**（改 C 代码时最方便，不用开图形界面）：自己拼一个几十行的控制台程序，
把 `lua/src`（排除 `lua.c` / `luac.c`）、`lua/ext`、`jansson/src`、`pcre2/src` 和下面
这段 `main` 一起编译链接即可（`-I` 要带上 `jansson/include`、`pcre2/include`、
`pcre2/src`，宏 `PCRE2_CODE_UNIT_WIDTH=8 PCRE2_STATIC HAVE_CONFIG_H`）：

```c
/* 跑完脚本后把协程推到空；时钟是虚拟的，sys.wait(5000) 不会真等 5 秒 */
int main(int argc, char **argv) {
    lua_ext_host host = {0};
    host.print = my_print;                 /* 把输出打到 stdout */
    host.port = my_port;                   /* 返回 win_serial_handle，没开就是 NULL */
    lua_ext_vm *vm = lua_ext_open(&host);
    char err[512];
    if (!lua_ext_run(vm, argv[1], src_of(argv[1]), 1000, err, sizeof err)) {
        printf("[ERR] %s\n", err); return 1;
    }
    uint64_t now = 1000;
    for (int i = 0; i < 100000; i++) {
        lua_ext_pump(vm, now);
        uint64_t due = lua_ext_next_due(vm);
        if (!due) break;                   /* 没有会自己醒的任务了 */
        now = due;
    }
    lua_ext_close(vm);
    return 0;
}
```

`lua_ext.h` 是唯一的宿主头（`uv_lua.c` 也只看它）。注意 `--harness` 构建**不是**
这个用途：那是 GUI + 点击注入器，用来做自动化界面测试。

`host.write` 留空（或返回 -1）时 `serial` 的写是"串口未打开"——`serial_test.lua`
就是靠这个跑未打开那一半。**要跑已打开那一半**（真实读写、改参数、问状态线）：
编译时加上 `serial/win_serial.c`、`serial/win_listports.c` 并链接
`setupapi.lib advapi32.lib`，`host.write` 里调 `win_serial_write`，`host.port`
返回 `win_serial_open("COMx", …)` 的句柄即可。

两边唯一的差别是宿主：控制台没有真串口，`serial` 的写和控制线是空操作；`sys` 的
等待要靠 `lua_ext_pump` 推进，把时钟按 `lua_ext_next_due` 往前跳就能瞬间跑完
`sys.wait(5000)`。

**跑 `http_test.lua` 要多链三个东西**：`curl/ext`、`curl/lib`、`libuv/src`（`lua_http.c`
include 的是 `httpx.h`）。宿主里 `host.wake` 留空也能跑——结果只是要等到下一次
`lua_ext_pump` 才送到脚本，所以控制台的推进循环要按**真实时间**转（`Sleep(1)` +
`GetTickCount64`），不能按虚拟时钟一口气跳完。本地测试服务器要有，`/hello` 那些
路径见 `http_test.lua` 头注释；没有就设 `LUA_HTTP_BASE` 指向别的服务，或者干脆
不设，让它跑公网降级版。

## 文件

| 文件 | 覆盖什么 | 断言数 |
| --- | --- | --- |
| `bytes_test.lua` | 缓冲读写、hex / base64、`pack`/`unpack` 全部格式码、整数与浮点、`partial` 与 `pos`、`slice`/`byte`/`set`、`drop`/`clear`/`reserve`、越界与错误 | 81 |
| `json_test.lua` | 类型映射、int64 两头、空表歧义与 `json.array`/`json.object` 标记、NaN/Inf/坏 UTF-8/bytes 对象/键撞车/表当键的拒绝、转义、全部选项、解码（尾随垃圾、重复键、`allow_nul`）、深度上限、往返、大输入 | 64 |
| `regex_test.lua` | `find`/`match`/`test`/`gmatch`/`findall`/`gsub`（模板、函数、表）/`split`、命名分组、选项（含 `literal`、`utf=false`）、`init` 偏移、**一次性接口的各种参数组合**、字节模式首字节、空匹配、UTF-8 与坏字节、`escape`、错误提示、回溯上限、2 万匹配、2000 对象回收 | 95 |
| `sys_test.lua` | 精确主题与 `+`/`#` 通配、数据转换（表 / 数字 / 布尔 / 不带数据）、`request` 的三种取值与超时、`sys.wait(0)` 的让出顺序、订阅回调里 `wait`、主题参数校验 | 19 |
| `serial_test.lua` | `serial.info()` 的字段与 `is_open`、`ports()` 枚举（排序、`time` 是整数、能过 JSON 往返）、每个函数在**串口未打开**时都返回 `nil,原因`、**已打开**时的读写往返（参数写回当前值、状态线类型、`error`）、参数越界被拒、主题通道与函数接口一致；真实写数据 / 改参数 / 翻控制线要手动把 `TEST_IO` 改 `true`（DTR 翻转会让部分开发板复位） | 45 / 60 |
| `crypto_test.lua` | MD5 / SHA-1 / SHA-256 / SHA-512 的官方向量（含 1e6 字节长输入）、Base64（标准 / URL-safe / 无补位 / 换行 / 脏字符 / 长度落单）、AES（FIPS-197 与 NIST SP 800-38A 已知答案、五种模式 × 三种密钥长度的往返、PKCS7 满块补齐、密钥长度 / IV / 对齐 / 错密钥的错误路径） | 119 |
| `http_test.lua` | 顶层调用被拦下、空 URL / 头超 32 条 / 参数类型写错的报错、200 与 404 的区别、二进制请求体回显、默认 `Content-Type`、头的数组与映射写法、跟随与不跟随 302、chunked、`PUT`、`max_body` 超限、超时、连不上、**慢请求挂起时其它协程照跑**、`pending()` 计数 | 28 |
| `mqtt_test.lua` | 顶层调用 / 非表参数被拦、`connect` 全参数校验（host/port/keepalive/protocol/clean_start/cert_file/tls_version/will）、明文连接与 `state`/`tostring`、订阅 QoS 0/1/2 返回值与参数校验、发布 QoS 0/1/2、二进制负载（含 NUL/0xFF）、通配符 `+` 单段匹配、退订、64 KiB 大负载、retain 投递与清除、`recv(0)`/超时、**`recv` 挂起时其它协程照跑**、断开后 publish/subscribe/unsubscribe/disconnect 全部被拒、MQTT 5（带 will/账号）与 MQTT 3.1、连接超时、TLS 证书链 + 主机名校验（`localhost`）、未提供 CA 拒绝、`verify=false`、`insecure`、TLS 1.2 / 1.3 | 81 |
| `ws_test.lua` | `http.websocket` 顶层被拦、URL 校验、握手 101 响应头、欢迎文本帧、Text 回显、Binary 回显（含 NUL）、JSON 文本帧、`recv` 超时 / 非阻塞、175 KB 文本帧与 100 KiB 二进制帧完整聚合、Ping / 负载上限、HTTP 403 握手失败、连不上、Close 后 `recv`/`send`/`state` | 32 |

`mqtt_test.lua` 需要本地 MQTT 测试 broker（`build/verify/mqtt_server.py`，标准库实现的最小 MQTT 3.1.1 / 5.0 服务端，支持 QoS 0/1/2、retain、通配符、TLS）：

```sh
python build/verify/mqtt_server.py 18883
python build/verify/mqtt_server.py 18884 --tls \
    --cert build/verify/mqtt_cert.pem --key build/verify/mqtt_key.pem
./build/tests/lua_http_host.exe lua/tests/mqtt_test.lua
```

端口 / 证书可用 `LUA_MQTT_PORT` / `LUA_MQTT_TLS_PORT` / `LUA_MQTT_CA` 覆盖（默认
18883 / 18884 / `build/verify/mqtt_cert.pem`）。自签证书需 SAN 包含 `localhost` 与
`127.0.0.1`。控制台宿主链接 MQTT 测试还要带上 `mosquitto/lib + libcommon + ext`、
完整的 `mbedtls/src`、`libuv` 与 `ws2_32 bcrypt crypt32 secur32 advapi32`，并定义
`LIBMOSQUITTO_STATIC`（`build/verify/build_lua_http.sh` 就是按这个清单编的）。

`ws_test.lua` 需要一个 RFC6455 WebSocket 测试服务：`python build/verify/ws_server.py 18082`
（握手、欢迎帧、服务端 Ping、文本/二进制回显、`json`/`big`/`bigbin`/`huge` 指令、
`/reject` 回 403），设 `LUA_WS_URL` 或默认连 `ws://127.0.0.1:18082/echo` 后用同一个
`lua_http_host.exe` 运行。**注意** `build/obj/http/curl_lib` 缓存要包含启用 WebSockets
的 `curl_config.h`（改了配置删掉该组的 `.stamp` 重编一次）。

`http_test.lua` 的本地套件需要一个测试服务器：设 `LUA_HTTP_BASE`（例如
`http://127.0.0.1:18080`）后运行，它会打 `/hello`、`/404`、`/echo`、`/hdr`、
`/redir`、`/chunked`、`/big?n=`、`/slow?ms=`、`/dump` 这些路径；不设就走
`https://example.com/` 的公网降级版（只验能发、能收、TLS 通），没外网时打 SKIP。

数字是当前实测，改测试时一起改这一列。`serial_test` 给两个数：串口未打开 / 已打开
（同一份脚本，走到哪个分支取决于当前这一路有没有开着）。

## 写新测试的约定

```lua
local fails = 0
local function chk(cond, name)
  if cond then print("ok   " .. name)
  else fails = fails + 1; print("FAIL " .. name) end
end
local function eq(a, b, name) ... end          -- 期望值不等时把两边都打出来
local function fail_of(fn, name)               -- 断言"这里应该报错"
  local ok, err = pcall(fn)
  if ok then fails = fails + 1; print("FAIL " .. name .. "：本应报错却成功了")
  else print("ok   " .. name .. "\n     -> " .. tostring(err)) end
end

print(fails == 0 and "ALL OK" or ("FAILS " .. fails))
```

* **不依赖外部状态**：不碰真实串口（写了会把数据发到设备上）、不改配置、不读写
  文件。真需要硬件的放在开关后面（见 `serial_test.lua` 的 `TEST_IO`）。
* **不撞真实主题**：自定义主题一律用 `test/`、`test2/` 开头，避开 `serial/*`。
* **顺手盯这些坑**：`luaL_error` 只认 `%d %s %c %I %f %p %U`（写 `%zu` 会把后面的
  实参全打乱，症状是崩溃或乱码）；递归的 C 函数必须 `luaL_checkstack`；一次性接口
  的 `init` 要在编译/建对象**之前**读（对象压栈会占住参数位置）。
* **失败信息要能定位**：名字里带"期望什么"，`eq` 把 got / want 都打出来。
