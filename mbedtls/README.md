# mbedtls/ —— Mbed TLS 4.3.0（密码学 + TLS 客户端）

本目录是 **Mbed TLS 4.3.0** 的源码拷贝，算法实现来自同包的
**TF-PSA-Crypto 1.3.0** 子模块。最初只给 `lua/ext/lua_crypto.c` 拷了 8 个算法
文件；加入 MQTT over TLS 后从 `D:\Hupo\CUI-Serial\mbedtls-4.3.0` 补齐了
TLS / X.509 / RSA / ECC / PSA 全套源文件与头文件，现在可以完整编译 TLS 客户端。

## 版本与来源

| 项 | 值 |
| --- | --- |
| 上游版本 | **Mbed TLS 4.3.0**（`MBEDTLS_VERSION_STRING "4.3.0"`，`0x04030000`） |
| 密码学实现来自 | 同包内的 **TF-PSA-Crypto 1.3.0** 子模块（`0x01030000`） |
| 原始包 | `D:\Hupo\CUI-Serial\mbedtls-4.3.0`（上游发布包） |
| 许可 | Apache-2.0 OR GPL-2.0-or-later（见本目录 `LICENSE`、仓库根 `Licenses.txt`） |

## 当前目录内容

| 路径 | 内容 |
| --- | --- |
| `src/` | 109 个 `.c` + 内部头：TLS（`ssl_*.c`）、X.509（`x509*.c`）、PK/PEM/ASN.1、bignum/RSA/ECC、PSA 密钥管理与驱动封装、哈希 / 对称加密 / AEAD / 密钥派生算法等 |
| `include/mbedtls/` | 公开头（`ssl.h`、`x509_crt.h`、`pk.h`、`md.h`、`aes.h` 私有访问头等）+ `mbedtls_config.h` 等配置头 |
| `include/psa/` | PSA Crypto 公开头；`crypto_config.h` 使用上游完整默认配置（116 项全开，TLS 所需算法均可用） |
| `include/tf-psa-crypto/` | TF-PSA-Crypto 的构建/配置推导头 |

**没有拷的**：`tests/`、`programs/`、`docs/`、`3rdparty/`、顶层 CMake/Makefile
等构建脚本（本工程用 MSVC 直编 `src/*.c`，见下）。

## 本工程怎么用它

1. **`lua/ext/lua_crypto.c`（`crypto` 模块）**：MD5 / SHA-1 / SHA-256 / SHA-512 /
   Base64 / AES-ECB·CBC·CTR·CFB·OFB + PKCS7。它直接调 `drivers/builtin` 的底层
   实现，头文件用 `mbedtls/private/*.h`（上游内部也在用），所以在 include 前手动
   `#define MBEDTLS_ALLOW_PRIVATE_ACCESS`。Lua 侧接口与行为没变，仍见
   `lua/api/crypto.lua` 与 `lua/ext/README.md`。开发小工具里的 AES 加解密工具
   （`src/toolview/tv_aes.c`）用同一套 `mbedtls/private/aes.h` 底层 API。
2. **`mosquitto/lib/net_mosq.c`（MQTT over TLS）**：由 OpenSSL 适配为 mbedTLS：
   - `mbedtls_ssl_config_defaults(CLIENT, STREAM, PRESET_DEFAULT)`，版本默认允许
     TLS 1.2 / 1.3，可用 `tls_version` 限定；
   - CA 来自 `ca_file`（`mbedtls_x509_crt_parse_file`）、`ca_path`
     （`mbedtls_x509_crt_parse_path`）或 Windows 系统证书库
     （`CertOpenSystemStoreW(ROOT/CA)` + 逐张 `mbedtls_x509_crt_parse_der`）；
   - `verify` → `mbedtls_ssl_conf_authmode(VERIFY_REQUIRED / VERIFY_NONE)`；
     `insecure` 时调用 `mbedtls_ssl_set_hostname(ssl, NULL)` 跳过主机名匹配但
     仍校验证书链（4.x 在 `VERIFY_REQUIRED` 下若完全不调 `set_hostname` 会直接
     报 `MBEDTLS_ERR_SSL_CERTIFICATE_VERIFICATION_WITHOUT_HOSTNAME`）；
   - 非阻塞 socket 经 `mbedtls_ssl_set_bio` 的 send/recv 回调接入，握手在首次
     `mbedtls_ssl_write/read` 时自动推进；`WANT_READ/WANT_WRITE` 映射回 `EAGAIN`
     并设置 `tls_want_read` 让 uv_poll 知道该等哪一边；
     `MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET` 重试忽略；
   - 启动时 `psa_crypto_init()`（TLS 4.x 依赖 PSA 密钥/随机数/哈希接口），
     `psa_crypto_free()` 在 `mosquitto_lib_cleanup()` 清理。
3. **TLS 客户端证书**：`cert_file` + `key_file` 成对提供时用
   `mbedtls_x509_crt_parse_file` / `mbedtls_pk_parse_keyfile` 加载并
   `mbedtls_ssl_conf_own_cert`；私钥口令回调暂不支持（password 传 NULL）。

## 配置

* `include/mbedtls/mbedtls_config.h`：上游默认（TLS 1.2 + TLS 1.3、X.509、PSA
  crypto 等均开启）。
* `include/psa/crypto_config.h`：**已恢复为上游完整版本**（所有算法/机制默认
  开启）。之前裁剪成 6 项的版本只够 `crypto` 扩展用，TLS 需要 RSA/ECDHE/GCM/
  ChaCha20/CTR_DRBG 等，因此不再裁剪；若以后要减体积，再按实际 TLS 密码套件
  逐项关闭并重新验证握手。

## 编译

* `win32/CIMTools.vcxproj`：`..\mbedtls\src\*.c` 一条通配（109 个文件），
  `/W0`（厂商代码），obj 落 `$(IntDir)mbedtls\%(Filename).obj`，避免与其它库
  同名 `version.obj` 撞车；include 路径 `..\mbedtls\include;..\mbedtls\src`。
* `tools/build_app.sh`：`1f/4 C(mbedtls)` 单独一批、`/W0`、obj 子目录
  `build/obj/app/_mbedtls/`。
* 依赖的系统库：`bcrypt.lib`（`BCryptGenRandom` / 系统随机）、`crypt32.lib`
  （Windows 证书库）、`ws2_32.lib` 等（见 `tools/build_app.sh` 的 `LIBS`）。

## 升级

1. 解包新版 Mbed TLS，整目录覆盖 `mbedtls/src/` 与 `mbedtls/include/`
   （`crypto_config.h` 现在也是上游默认，可直接覆盖；若做过本地裁剪就保留自己的）；
2. 编译前先删 `build/obj/app/_mbedtls/`（避免已删除文件对应的旧 `.obj` 残留）；
3. 编一遍，跑两个回归：
   * `./build/tests/lua_http_host.exe lua/tests/crypto_test.lua` → `ALL OK`
   * `./build/tests/lua_http_host.exe lua/tests/mqtt_test.lua` → `ALL OK`
     （需先起 `mqtt_server.py` 明文与 TLS 两个实例，见 `lua/tests/README.md`）；
4. 若 mbedTLS 改了 mbedtls/ssl 结构名或错误码命名，改
   `mosquitto/lib/net_mosq.c` 的适配段与 `lua_crypto.c` 的 include/调用处即可。

## 备注

* `crypto` 扩展目前仍只暴露原来的 6 类算法；RSA/ECC/GCM/ChaCha20 等已随
  mbedtls 编进 exe，后续要给 Lua 增加 `crypto.gcm` / `crypto.hmac` 等接口，
  只需在 `lua_crypto.c` 写绑定并补 `lua/api/crypto.lua`，不必再拷源码。
* 体积：8 文件裁剪版 + `lua_crypto.c` 仅让 exe 涨约 38 KB；补齐全套 TLS/PSA
  并接入 mosquitto 后 exe 约 3.4 MB（含 libcurl / libuv / pcre2 / lua 等全部
  第三方代码），具体数值以 `bash tools/build_app.sh` 末尾输出为准。
* 许可：`src/`、`include/` 下文件均为上游原样拷贝，版权归 The Mbed TLS
  Contributors，许可 Apache-2.0 OR GPL-2.0-or-later；全文见本目录 `LICENSE`。
