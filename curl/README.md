# curl/ —— 异步 HTTP 客户端（libuv 事件循环 + libcurl multi）

这个目录把 **libcurl 的 multi 接口**挂到 **libuv 事件循环**上，给 CIMTools 提供一个
"发请求不占主线程"的 HTTP 能力。核心结论先放这儿：

> **所有 libcurl 调用都只发生在 libuv 那条线程上，用户回调只发生在创建线程上。**
> 主线程一辈子只做两件事：提交请求、每帧调一次 `httpx_client_pump()`。

---

## 一、目录结构

```
curl/
    include/curl/      libcurl 公开头（原封不动）
    lib/               libcurl 本体源码 + 手工维护的 curl_config.h
    src/               curl 命令行工具的源码（**不参与编译**，只是随源码带过来的）
    ext/               ★ 本工程封装的异步 HTTP 客户端
        httpx.h            公开 API（外部只 include 这一个）
        httpx_internal.h   内部结构体与三个 .c 之间的接口
        httpx_client.c     线程、作业队列、完成队列、客户端生命周期
        httpx_multi.c      socket / timer 回调、uv_poll 生命周期、完成收割
        httpx_request.c    请求构造、setopt、收数据、结果翻译
    examples/          能独立跑的例子
        get.c              最小 GET
        post-json.c        POST JSON + 自定义头 + 超时 + 取消
    tests/
        http_test.c        自测：自带本地 HTTP 服务，42 项断言，不联外网
    README.md          本文件
```

`libuv/` 在仓库根目录（同样只放 Windows 需要的 `.c`，`src/unix/` 是随源码带来的，
不参与编译）。

---

## 二、编译条件（最容易翻车的地方）

### 2.1 为什么不能用 `lib/config-win32.h`

curl 自带的那个手写配置头开头就写着：

```c
#if !defined(_MSC_VER) || _MSC_VER > 1800
#error This manual configuration requires MSVC 2010-2013 (IDE Project builds)
#endif
```

我们是 VS2022（`_MSC_VER` 1944），直接被它 `#error`。所以必须自己给一份
`curl_config.h`，并定义 `HAVE_CONFIG_H` 让它被 `curl_setup.h` 收进去。

### 2.2 `lib/curl_config.h` 是怎么来的

**不是手猜的**，是用 curl 自己的 CMake 在 MSVC 工具链下跑出来的。手猜 `HAVE_*`
几乎必错（MSVC 没有 `unistd.h`、没有 `strtok_r`、但有 `snprintf`/`_strtoi64`，
和 MinGW 差得很远）。

复现命令（在 curl 8.24.0 源码根目录）：

```bash
cmake -S . -B build-curlcfg -G Ninja -DCMAKE_C_COMPILER=cl -DCMAKE_BUILD_TYPE=Release \
  -DCURL_USE_SCHANNEL=ON -DCURL_ENABLE_SSL=ON \
  -DUSE_NGHTTP2=OFF -DUSE_NGHTTP3=OFF -DUSE_QUICHE=OFF -DUSE_MSH3=OFF \
  -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF \
  -DCURL_ZLIB=OFF -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF \
  -DCURL_DISABLE_LDAP=ON -DCURL_DISABLE_LDAPS=ON -DCURL_DISABLE_FTP=ON \
  -DCURL_DISABLE_DICT=ON -DCURL_DISABLE_GOPHER=ON -DCURL_DISABLE_TELNET=ON \
  -DCURL_DISABLE_TFTP=ON -DCURL_DISABLE_IMAP=ON -DCURL_DISABLE_SMTP=ON \
  -DCURL_DISABLE_POP3=ON -DCURL_DISABLE_RTSP=ON -DCURL_DISABLE_MQTT=ON \
  -DCURL_DISABLE_FILE=ON -DCURL_DISABLE_IPFS=ON \
  -DCURL_DISABLE_SMB=ON -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF
```

配置阶段结束时会打印一行，**这几个词就是这份配置的全部意图**：

```
-- Protocols: http https
-- Features: alt-svc AsynchDNS HSTS HTTPS-proxy IPv6 Kerberos Largefile SPNEGO SSL SSPI threadsafe UnixSockets WebSockets
-- Enabled SSL backends: Schannel
```

然后把 `build-curlcfg/lib/curl_config.h` 拷到 `curl/lib/curl_config.h` 提交进仓库。
**构建本身不需要 CMake**——配置头已经在仓库里了，只有升级 curl 版本或改功能裁剪
时才需要重跑上面那条命令。

### 2.3 功能裁剪的理由

| 关掉的 | 为什么 |
| --- | --- |
| FTP / DICT / GOPHER / TELNET / TFTP / IMAP / SMTP / POP3 / RTSP / MQTT / LDAP / FILE | 这是个串口调试工具的 HTTP 客户端，用不到；留着只是白编一堆文件 |
| HTTP/2、HTTP/3、QUIC | 需要 nghttp2 / quiche / msquic，多三个依赖；HTTP/1.1 够用 |
| zlib / brotli / zstd | 同上。代价是服务端不会给我们压缩体，带 `Accept-Encoding` 也就没意义 |
| libpsl | 少一个依赖。影响：cookie 的"公共后缀"判断退化成简单规则，我们本来也不用 cookie |
| libssh2 | 不支持 scp/sftp |
| IPFS 网关 | 不是这个组件的目标 |

**刻意保留的**：

* `Schannel` —— Windows 原生 TLS，直接用系统证书库，不用随包带 CA 文件；
* `AsynchDNS`（threaded resolver）—— 名字解析在 curl 自己起的线程里做，**不阻塞
  uv 事件循环**。这是异步链路上最容易漏的一环：同步解析会让一次 DNS 查询把整条
  循环卡住几百毫秒；
* `Kerberos / SPNEGO / SSPI` —— Windows 上这几个是系统 API，不额外引依赖，留着。
* `WebSockets` —— HTTP 调试页的 WebSocket 模式（`ws://` / `wss://`）需要 libcurl 的 `curl_ws_send/recv` 与 `CURLOPT_CONNECT_ONLY=2`，因此配置中保留（`#undef CURL_DISABLE_WEBSOCKETS`）。

### 2.4 编译宏

| 宏 | 给谁 | 为什么 |
| --- | --- | --- |
| `HAVE_CONFIG_H` | curl/lib | 让它 include 我们的 `curl_config.h` 而不是 `config-win32.h` |
| `CURL_STATICLIB` | 所有 include `curl/curl.h` 的地方（含 `curl/ext`） | 否则头文件把函数声明成 `__declspec(dllimport)`，链接时全找不到 |
| `_WIN32_WINNT=0x0A00` | curl/lib、libuv | curl 要求 >= 0x0600；Schannel / SSPI 路径按 Win10 编 |
| `WIN32_LEAN_AND_MEAN` | curl/lib、libuv | `curl_setup.h` 与 `uv/win.h` 都假定它已定义 |
| `_CRT_NONSTDC_NO_DEPRECATE` | curl/lib、libuv | 两边都用了一些 POSIX 名字，不压会有一堆 C4996 |
| `PCRE2_*` 等 | 与本组件无关，全工程通用 | 见 `tools/build_app.sh` 的 `DEFS` |

后三个**只加在第三方那一批**（`tools/build_app.sh` 的 `VDEFS`），不污染自有代码：
全局开 `_CRT_NONSTDC_NO_DEPRECATE` 之类，容易把自有代码里真正该改的调用也一起
压掉。

### 2.5 必需的链接库

```
ws2_32.lib iphlpapi.lib userenv.lib psapi.lib dbghelp.lib
bcrypt.lib crypt32.lib secur32.lib synchronization.lib
advapi32.lib ole32.lib shell32.lib user32.lib
```

前半是 libuv 要的（`psapi`/`userenv`/`iphlpapi`/`dbghelp`/`synchronization`），
`bcrypt`/`crypt32` 是 curl 的 Win32 加密后端，`secur32` 是 SSPI，
`ws2_32` 两边都要。

### 2.6 为什么每个库编进自己的 `.obj` 子目录

`cl /c a.c b.c /Fo<dir>\` 生成的 `.obj` 名字只取源文件的 **basename**。而这三个库
里重名的文件不少：

```
version.c   curl/lib/version.c   jansson/src/version.c   libuv/src/version.c
error.c     jansson/src/error.c  libuv/src/win/error.c
winapi.c    curl/lib/curlx/winapi.c  libuv/src/win/winapi.c
snprintf.c  curl/lib/curlx/snprintf.c  libuv/src/win/snprintf.c
```

全扔一个目录的话，后编的会把先编的覆盖掉。**症状特别有迷惑性**：源文件明明编过了，
`--check` 单文件也过，一到链接就是一片 `无法解析的外部符号 uv_translate_sys_error`
——因为 `error.obj` 里装的其实是 jansson 的。

所以 `build_app.sh` 把它们分成 `build/obj/app/{,_uv,_curl,_jsn,_lua}` 几个子目录，
链接时递归 `find` 一遍。新增第三方库时**记得照着分组**，别再退回单目录。

---

## 三、线程模型

```
     创建线程（GUI 主线程）                     后台线程（uv 事件循环）
     --------------------------                 ----------------------------
     httpx_client_new()  ──── 起线程 ────────►  curl_multi_init()
                                                装 SOCKETFUNCTION / TIMERFUNCTION
                                                uv_run(loop)  ← 空闲时阻塞在 IOCP
     httpx_request()  ──── 作业队列 ─────────►  curl_easy_init / add_handle
                                                curl_multi_socket_action()
     httpx_client_pump() ◄── 完成队列 ────────  curl_multi_info_read() → CURLMSG_DONE
       调用用户回调                              摘 easy / 清 easy / 关 uv_poll
```

几条**硬规则**：

1. `httpx_request` / `httpx_cancel` / `httpx_client_pump` / `httpx_client_free`
   **只能在创建线程上调**。要从别的线程发请求，先投递回创建线程。
2. 用户回调**永远在创建线程**（`httpx_client_pump` 的调用线程）上执行。所以回调里
   碰 UI、碰 Lua 虚拟机、碰任何非线程安全的全局状态都是安全的。自测里有一条断言
   专门盯这个（`uv_thread_equal` 比对线程句柄）。
3. `httpx_req` 由客户端持有，**回调返回后立刻失效**。要留什么东西自己在回调里拷走。
4. `httpx_client_free()` 会等后台线程退出。**还没回调的请求被静默丢弃**，不会回调
   ——想拿到通知就先 `httpx_cancel()` 再 `pump()` 一次。

---

## 四、集成机制逐条对照

需求里点名要的七件事，落在这些位置（都在 `curl/ext/`）：

| # | 要求 | 实现位置 |
| --- | --- | --- |
| 1 | `curl_multi_init()` 创建 multi handle | `httpx_multi.c: httpx_multi_setup()`，**在后台线程里调** |
| 2 | `curl_multi_setopt()` 设 `CURLMOPT_SOCKETFUNCTION` / `CURLMOPT_TIMERFUNCTION` | 同上，另设 `MAX_TOTAL_CONNECTIONS` / `MAX_HOST_CONNECTIONS` / `PIPELINING` |
| 3 | 用 `curl_multi_socket_action()` 驱动，不用 `curl_multi_perform()` | `httpx_multi.c: multi_action()` 是唯一驱动点；全仓库没有 `curl_multi_perform` |
| 4 | 用 `uv_poll_t` 监听 curl 给的 socket | `on_socket()` → `uv_poll_init_socket` / `uv_poll_start`；包装体用 `curl_multi_assign` 挂在 socket 上，回调里 O(1) 取回 |
| 5 | 用 `uv_timer_t` 处理定时器，到点调 `curl_multi_socket_action(..., CURL_SOCKET_TIMEOUT, 0)` | `on_timer()` → `uv_timer_start`；`on_timeout()` → `multi_action(c, CURL_SOCKET_TIMEOUT, 0)` |
| 6 | 正确处理 `CURL_POLL_IN` / `OUT` / `REMOVE` | `on_socket()` 三个分支；`REMOVE` 走 `poll_release()`（`uv_poll_stop` + `uv_close`） |
| 7 | 完成时 `curl_multi_info_read()` 取 `CURLMSG_DONE`，清理 easy 与 `uv_poll_t` | `check_done()` → `httpx_multi_remove()`（`curl_multi_remove_handle` 会触发 `POLL_REMOVE`，顺带关掉 poll）→ `httpx_push_done()` |

### 几个必须自己兜住的坑

* **`uv_poll_t` 的关闭是异步的**。`uv_close` 之后 close 回调真正跑起来之前，包装体
  还不能 free。所以包装体上有 `closed` 标记，**唯一的 free 点是
  `httpx_poll_close_cb`**。curl 在同一轮里对同一个 fd 又来一次回调时，会另开一个
  包装（旧的那个在 close 回调里释放）——Windows 上 `uv_poll_init_socket` 会复制
  SOCKET 句柄，两者互不影响。
* **`UV_DISCONNECT`**。Windows 上对端优雅关闭会以这个事件送到，此时可能既不可读也
  不可写。不把它翻成 `CURL_CSELECT_ERR` 的话，curl 会拿到"什么都没发生"，一直等到
  超时才报错。
* **`timeout_ms < 0`**。curl 用它表示"没有定时任务"，不能当成"立刻超时"去
  `uv_timer_start(…, 0, …)`，那样会变成 100% CPU 的死循环。
* **`CURLOPT_NOSIGNAL`** 必须开。multi + 多线程环境下 curl 不能碰 `SIGALRM`。
* **取消要快**。`httpx_cancel` 除了排一个 `REMOVE` 作业，还置 `cancelled` 标记，
  由 `CURLOPT_XFERINFOFUNCTION` 在每个传输步检查——否则一个正在以 1 KB/s 爬的下载
  要等下一轮 socket 事件才理你。

---

## 五、API 速查

```c
/* 客户端（一次性建好，内部已经起了后台线程） */
httpx_client *httpx_client_new(const httpx_host *host);   /* host 可为 NULL */
int           httpx_client_pump(httpx_client *c);         /* 每帧调，非阻塞 */
size_t        httpx_client_pending(httpx_client *c);
void          httpx_client_free(httpx_client *c);

/* 请求 */
void      httpx_opts_default(httpx_opts *o);   /* 想要"不跟随/不校验"必须先调它 */
httpx_req *httpx_request(httpx_client *c, const httpx_opts *o,
                         httpx_done_fn done, void *user);
httpx_req *httpx_get(httpx_client *c, const char *url, httpx_done_fn, void *user);
httpx_req *httpx_post(httpx_client *c, const char *url,
                      const char *body, size_t len, const char *ctype,
                      httpx_done_fn, void *user);
void       httpx_cancel(httpx_req *req);
```

`httpx_opts` 里所有字段为 0 表示"用默认"（GET、30 秒超时、跟随 5 次跳转、校验证书）。
**`follow` / `verify` 的 0 有歧义**：想显式关掉，必须先 `httpx_opts_default()` 再改
字段，不能只写 `{0}`。

结果结构 `httpx_result`：

| 字段 | 说明 |
| --- | --- |
| `status` | `HTTPX_OK` / `HTTPX_ERR_*`。**HTTP 404 也是 `HTTPX_OK`**，看 `http_status` |
| `http_status` | 200 / 404 …；没拿到响应头时是 0 |
| `curl_rc` | `CURLE_*`，排查用 |
| `err[256]` | 人类可读的失败原因，成功时是空串。内嵌，不用释放 |
| `body` / `body_len` | 响应体，**二进制安全**，可能含 `\0`，别当 C 字符串 |
| `heads` / `heads_len` | 原始响应头（只留最后一段，跳转时是最终响应的），没解析 |

---

## 六、生命周期与清理顺序

顺序错了会崩在很莫名其妙的地方，所以固定成下面这样：

**建**（`httpx_client_new`）
1. `curl_global_init` —— 进程级一次，**必须在任何线程起来之前**
2. `uv_loop_init` → `uv_async_init` → `uv_timer_init`（都在创建线程上做，loop 还没跑）
3. `uv_thread_create`
4. 后台线程 `curl_multi_init` + 装回调 → 置 ready → `uv_run`
5. 创建线程等到 ready 才返回 —— 之后 `httpx_request` 随时可用

> `curl_multi_init` 特意放在后台线程而不是 `new()` 里：整个 multi 从生到死只被那
> 一条线程碰，"所有 libcurl 调用都在事件循环线程"才是真话。

**拆**（`httpx_client_free`）
1. 置 `want_stop`，排 `STOP` 作业，`uv_async_send` 叫醒阻塞在 IOCP 上的 `uv_run`
2. 后台线程：`uv_stop` → 摘光所有 easy（`curl_multi_remove_handle` + `curl_easy_cleanup`）
   → `curl_multi_cleanup` → 置 `stop_done`
3. `uv_thread_join`
4. 创建线程 `uv_walk` 关掉 loop 上所有 handle（含还没关完的 `uv_poll`）→
   `uv_run(UV_RUN_DEFAULT)` 让 close 回调全部落地 → `uv_loop_close`
5. 丢弃残留的作业与完成记录，释放 mutex / cond
6. `curl_global_cleanup`（引用计数归零时）—— **必须在所有 easy / multi 都销毁之后**

---

## 七、刻意没做的事

| 没做 | 原因 |
| --- | --- |
| `curl_easy_perform()` | 它会阻塞调用线程。这个组件存在的意义就是不阻塞 |
| `curl_multi_perform()` 轮询 | 忙等吃 CPU。全部走 `socket_action` |
| 任何 `sleep` / `usleep` 轮询 | 空闲时线程阻塞在 IOCP，靠 `uv_async` 唤醒 |
| 暴露 `curl_easy_setopt` | 一旦放开，调用方就能从别的线程乱设选项。需要新能力就在 `httpx_opts` 加字段 |
| 连接池 / 复用管理 | curl 的 multi 自己管连接复用，多此一举 |
| 流式回调（边收边给） | 目前全量缓存在内存（默认上限 8 MiB）。要下大文件再加 `on_body` 分片回调 |
| HTTP/2、压缩 | 见 2.3 |

---

## 八、构建与运行

### 8.1 只编 HTTP 组件（推荐，快）

```bash
bash tools/build_http.sh curl/tests/http_test.c --run
bash tools/build_http.sh curl/examples/get.c --run
bash tools/build_http.sh --clean            # 清掉 build/obj/http 与 build/http
```

产物在 `build/http/*.exe`，中间文件在 `build/obj/http/`。第三方库按目录分组缓存，
改测试只重编那一个文件再链接；改 `curl/lib` 或 `libuv` 才会重编那一组。

### 8.2 编进主程序

`curl/lib/*.c`、`curl/ext/*.c`、`libuv/src/*.c` 都在 `win32/CIMTools.vcxproj` 里
（用 `*` 通配符列的，新增文件不用改工程）。直接：

```bash
bash tools/build_app.sh            # 正式
bash tools/build_app.sh --harness  # 调试注入版
```

`build_app.sh` 会把它们分到 `/W0` 的几批里编（这两个库在 `/W4` 下自带几百条噪声），
并且**按库分子目录放 `.obj`**（见 2.6）。

> 改过 `.obj` 目录结构之后第一次构建请加 `--full`，否则老的单目录 `.obj` 会和新
> 子目录里的重名，报 `LNK2005 已经在 xxx.obj 中定义`。

### 8.3 自测覆盖了什么

`curl/tests/http_test.c` 自带一个跑在 libuv 上的最小 HTTP 服务（200 / 404 / 302 /
chunked / 大响应 / 慢响应 / 直接断连 全都能造），42 项断言，**不联外网**：

* 基本 GET、POST 回显、302 跟随、404 不算失败、chunked 拼接
* 100 KB 响应、`max_body` 超限、300 ms 超时
* 在途取消（`HTTPX_ERR_ABORTED`）、拒绝连接、对端直接断连
* 自定义请求头确实送到了服务端
* 8 个并发各自的结果按请求对得上
* **所有回调都发生在创建线程上**（`uv_thread_equal` 比对）
* **带着 4 个在途请求 `httpx_client_free` 不卡死**

---

## 九、接到 GUI 上还要做什么

组件本身不碰窗口，只留了一个钩子：

```c
static void on_wake(void *user) {
    /* 后台线程调过来。这里只做一件线程安全的事：叫醒主循环 */
    PostMessageW(g_hwnd, WM_NULL, 0, 0);      /* 或 cui_invalidate(...) */
}

httpx_host host = { .user = NULL, .wake = on_wake };
g_http = httpx_client_new(&host);
```

然后主循环每帧：

```c
httpx_client_pump(g_http);      /* 非阻塞，只搬已经完成的请求 */
```

不实现 `wake` 也能工作，只是结果要等下一次自然重绘才送到。

**别在回调里 `httpx_client_free`**——`pump` 正在遍历完成队列，这时候把客户端拆了
就是 use-after-free。要关就先记个标志，回到帧循环外层再关。

---

## 十、已知限制

* 响应体全量在内存，默认上限 8 MiB（`max_body`）；响应头 64 KiB（`max_head`）。
* 没有 HTTP/2，所有请求走 HTTP/1.1。
* 不支持压缩，服务端不会返回 gzip/br/zstd。
* 代理只支持标准 `http_proxy` / `https_proxy` 环境变量（curl 的默认行为），
  `httpx_opts` 里没有单独字段。
* `curl/src/`（命令行工具）不参与编译，留着只是因为它跟着源码一起过来，删了反而
  不好对照官方代码。
