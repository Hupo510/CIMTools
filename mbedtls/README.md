# mbedtls/ —— 裁剪过的 mbedtls 密码学实现

本目录是 **mbedtls-4.3.0** 的一份**最小拷贝**：只留 `crypto` 扩展（`lua/ext/lua_crypto.c`）
用得到的几个算法，其余（TLS、X.509、RSA、ECC、PSA 密钥管理…）一个都不带。
原始包：`D:\Hupo\CUI-Serial\mbedtls-4.3.0.tar.bz2`。

## 版本与来源

| 项 | 值 |
| --- | --- |
| 上游版本 | **Mbed TLS 4.3.0**（`MBEDTLS_VERSION_STRING "4.3.0"`，`0x04030000`） |
| 密码学实现来自 | 同包内的 **TF-PSA-Crypto 1.3.0** 子模块（`0x01030000`） |
| 为什么分两处 | 从 Mbed TLS 4.0 起，算法实现全部搬进 `tf-psa-crypto/`，Mbed TLS 本体的 `library/` 只剩 TLS / X.509 |
| 许可 | Apache-2.0 OR GPL-2.0-or-later（见 `Licenses.txt`） |

## 拷了什么（8 个 .c + 依赖头）

| 本项目路径 | 上游路径 | 作用 |
| --- | --- | --- |
| `src/md5.c` | `tf-psa-crypto/drivers/builtin/src/md5.c` | MD5 |
| `src/sha1.c` | `.../drivers/builtin/src/sha1.c` | SHA-1 |
| `src/sha256.c` | `.../drivers/builtin/src/sha256.c` | SHA-256 |
| `src/sha512.c` | `.../drivers/builtin/src/sha512.c` | SHA-512 |
| `src/aes.c` | `.../drivers/builtin/src/aes.c` | AES-128/192/256 与 ECB/CBC/CTR/CFB/OFB |
| `src/base64.c` | `tf-psa-crypto/utilities/base64.c` | Base64 编解码 |
| `src/constant_time.c` | `tf-psa-crypto/utilities/constant_time.c` | base64.c 依赖的常量时间比较原语 |
| `src/platform_util.c` | `tf-psa-crypto/platform/platform_util.c` | `mbedtls_platform_zeroize`（清理密钥缓冲） |

头文件按上游的相对路径原样保留（`include/mbedtls/`、`include/psa/`、`include/tf-psa-crypto/`、
`src/` 下几个内部头），一个都没改内容——**只有 `include/psa/crypto_config.h` 是被裁过的**（见下）。
用 `gcc -MM` 对比过：这 8 个文件实际引用到的头就是目录里这些，多一个都没有。

**没拷的东西**（按"会不会进 exe"判断）：

* `aesni.c` / `aesce.c`（x86 / ARM 的 AES 硬件加速）、`aria.c`、`camellia.c`、`chacha20*.c` 等算法；
* 非对称全套（`bignum*.c`、`rsa.c`、`ecp*.c`、`ecdsa.c`、`ecjpake.c`）与 `psa_crypto*.c`（密钥对象管理、ITS 存储）；
* TLS / X.509 / `ssl_*.c` / `x509*.c` / `net_sockets.c` / `debug.c`；
* 构建系统（CMake / Makefile / scripts / tests / programs / docs / doxygen）与 3rdparty。

## 配置

`include/psa/crypto_config.h` 是**本工程自己裁的**，替换上游那份"116 个选项全开"的配置：
只留 `MBEDTLS_MD5_C`、`MBEDTLS_SHA1_C`、`MBEDTLS_SHA256_C`、`MBEDTLS_SHA512_C`、
`MBEDTLS_AES_C`、`MBEDTLS_BASE64_C`、四个 `MBEDTLS_CIPHER_MODE_*`。
上游 `build_info.h` 在没定义 `TF_PSA_CRYPTO_CONFIG_FILE` 时就是 `#include "psa/crypto_config.h"`，
而我们的 `include/` 排在搜索路径最前，于是**不用加任何宏**就吃到这份裁剪配置。

加算法时：在 `crypto_config.h` 里打开对应 `MBEDTLS_xxx_C`，把上游的 `.c` 拷到 `src/`，
并把 `vcxproj` / `tools/build_app.sh` 里的批次带上（`vcxproj` 用 `..\mbedtls\src\*.c` 通配，
所以只加配置、拷文件就能编进）。

## 为什么用 `mbedtls/private/` 的头

Mbed TLS 4.x 删掉了 `mbedtls/aes.h`、`mbedtls/md5.h` 这些**公开的低层 API**，只留 PSA
（`psa_crypto_*`）。走 PSA 得把 `psa_crypto.c`、密钥槽管理、ITS 存储一起链进来，为几个
"字节进、字节出"的哈希多几万行不划算。

所以 `lua_crypto.c` 直接用 `drivers/builtin` 的实现，头是 `mbedtls/private/*.h`（上游自己
编 PSA 后端也用它们）。这需要打开上游的内部开关 `MBEDTLS_ALLOW_PRIVATE_ACCESS`——它只决定
结构体成员叫 `total` 还是 `private_total`，**不影响算法与结果**。mbedtls 的 .c 自己经
`tf_psa_crypto_common.h` 打开它，`lua_crypto.c` 在 include 前手动 `#define` 一次。

> 代价：升级到 5.x 时如果私有头再变，`lua_crypto.c` 得跟着改（见"升级"）。

## 编译

* `win32/CIMTools.vcxproj`：`..\mbedtls\src\*.c` 一条通配，obj 落 `$(IntDir)mbedtls\`，
  `/W0`（厂商代码，不跟自有代码抢告警）。include 路径 `..\mbedtls\include;..\mbedtls\src`。
* `tools/build_app.sh`：`1f/4 C(mbedtls)` 单独一批，同样 `/W0`、obj 子目录 `build/obj/app/_mbedtls/`。

体积（Release x64，`build_app.sh` 实测）：加上这 8 个文件 + `lua_crypto.c`，
exe 从 2,307,584 → 2,345,472 字节，**+37,888 字节（+1.6%）**。

## 升级

1. 解包新版，按上表路径覆盖 `src/` 与 `include/`（`include/psa/crypto_config.h` **不要**覆盖，
   它属于本工程）；
2. 重新核对依赖头（这是"最小拷贝"的验收手段）：

   ```sh
   M=<新 mbedtls 根>/tf-psa-crypto
   gcc -MM src/md5.c src/aes.c src/base64.c ... \
       -I include -I src -I $M/include -I $M/core \
       -I $M/drivers/builtin/include -I $M/utilities
   ```

   出现的 `tf-psa-crypto/...` 路径就要从新版对应位置再拷一份过来；
3. 编一遍，跑 `lua/tests/crypto_test.lua`（官方向量，见文件头）：
   `./build/tests/lua_http_host.exe lua/tests/crypto_test.lua` → `ALL OK`；
4. 如果新版把私有头又改了（函数改名、结构体换名），只改 `lua_crypto.c` 的 include 与调用处。

## 还没移植的算法（按常用度排）

同级评级：★★★ = 串口/物联网脚本里真会用到；★★ = 特定协议才用；★ = 很少见。
"体积"是同机 gcc -O2 编出来的 `.text` 字节数（MSVC 大致同量级），只算算法文件本身。

| 算法 | 上游文件 | 常用度 | 体积 | 依赖 | 什么时候需要 |
| --- | --- | --- | --- | --- | --- |
| **AES-GCM** | `builtin/src/gcm.c` | ★★★ | ~9 KB | aes.c（已有） | TLS 1.2/1.3、MQTT over TLS、HTTP/2、JWT 的 `A256GCM`；物联网云端下行报文常见 |
| **HMAC-SHA256** | 无独立文件（`psa_crypto_mac.c` 里，走 PSA） | ★★★ | 3~5 KB 胶水 | 现有 sha256 | 阿里云/腾讯云/AWS 的 API 签名（`Signature=V2`、`HMAC-SHA256`）、JWT `HS256`、OTA 包校验。**目前只能自己用 sha256 手写 HMAC（十几行 Lua 也够）** |
| **AES-CCM** | `builtin/src/ccm.c` | ★★★ | ~5.6 KB | aes.c | BLE / 802.15.4 / Thread / CoAP+DTLS 的标准 AEAD，很多模组 AT 指令里的加密就是 CCM |
| **AES-CMAC** | `builtin/src/cmac.c` | ★★ | ~4.3 KB | aes.c + cipher.c | NB-IoT / LTE 空口、部分车规 ECU 的 UDS 安全访问 |
| **ChaCha20-Poly1305** | `chachapoly.c` + `chacha20.c` + `poly1305.c` | ★★ | ~8 KB | 无（自带） | TLS 1.3 的另一套套件；无 AES 硬件时软件更快 |
| **随机数（CTR_DRBG + entropy）** | `ctr_drbg.c`、`entropy.c`、`entropy_poll.c` | ★★ | ~8 KB | platform_util.c（已有，Windows 走 BCryptGenRandom） | 想生成 IV / 临时密钥而不是写死；`crypto.random(n)` 之类 |
| **Cipher 框架（PKCS5 补填充、模式包装）** | `cipher.c`、`cipher_wrap.c`、`pkcs5` | ★★ | ~10 KB | 现有算法 | 想要 `AES-CBC + PKCS5`、按名字选算法（"aes-128-cbc"）这类通用接口时；现在 `crypto.aes_*` 已覆盖常用组合，可缓 |
| **SHA-3 / SHAKE** | `sha3.c` | ★ | ~7 KB | 无 | 少数新规范、部分区块链/钱包协议 |
| **RIPEMD-160** | `ripemd160.c` | ★ | ~12 KB | 无 | 比特币地址、个别老设备的固件校验 |
| **ARIA** | `aria.c` | ★ | ~5.7 KB | 无 | 韩国 KS 标准，国内极少见 |
| **Camellia** | `camellia.c` | ★ | ~8 KB | 无 | 日系设备、部分日本云服务 |
| **AES 硬件加速（AES-NI）** | `aesni.c` | ★★（只影响速度） | ~8 KB | 无 | 大块数据（MB 级）加解密时才值得；串口一帧几十字节看不出差别 |
| **RSA / ECC（签名验签、密钥交换）** | `rsa.c`、`bignum*.c`、`ecp*.c`、`ecdsa.c`… | ★ | **150 KB+** | 一整套 bignum | JWT `RS256` 验签、TLS 客户端证书。真要做得走 PSA，工程量大，不建议塞进这个 exe |
| **DES / 3DES** | — | ★ | — | — | **上游 4.x 已删除**（3.x 的 `des.c` 没有了）。老设备还在用 3DES 的话只能从 3.x 拷 `des.c`（约 8 KB），或自己写 |
| **CRC16 / CRC32** | — | — | — | — | **mbedtls 不含 CRC**（属校验和，不是密码学）。需要就在脚本侧按位算，或另引一份实现 |

优先级建议（按"串口工具实际会碰到"排序）：**HMAC-SHA256 → AES-GCM → AES-CCM →
随机数 → AES-CMAC**。前三个加起来约 18 KB 机器码，都是"对端协议已经定了、不做就没法通信"
的那一类。

## 许可

`src/`、`include/` 下的文件均为上游原样拷贝，版权归 The Mbed TLS Contributors，
许可 Apache-2.0 OR GPL-2.0-or-later；全文见本目录 `LICENSE`（上游原样），
来源清单见仓库根 `Licenses.txt`。
