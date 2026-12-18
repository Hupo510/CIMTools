/* mosquitto/config.h —— 本工程移植的 mosquitto 客户端编译配置。
 *
 * 来源：D:/Hupo/CUI-Serial/mosquitto（Eclipse Mosquitto 2.1.4 开发版）的 lib/ 客户端。
 * 只保留客户端需要的功能：MQTT 3.1.1 / 5.0、TLS（mbedtls 实现）、libcommon 公共辅助；
 * 不编 broker / websockets / socks5 / SRV / 线程接口（由 mosquitto/ext/mqttx 用 libuv 驱动）。
 *
 * 定义 WITH_TLS 开启 TLS 代码路径，但 OpenSSL 相关调用已换成 mbedtls（见 net_mosq.c）。
 * 本文件必须放在包含路径中，mosquitto 各 .c 开头的 #include "config.h" 会先找到这里。
 */
#ifndef MOSQUITTO_CONFIG_H
#define MOSQUITTO_CONFIG_H

/* TLS 支持：密钥交换、证书解析、加解密都由 mbedtls/ 提供。 */
#define WITH_TLS 1
/* OpenSSL 的 verify 常量名在 mosquitto 公共头/接口里仍被沿用（数值语义与 mbedtls 对齐：
 * 0 = 不校验证书，非 0 = 校验证书）。 */
#define SSL_VERIFY_NONE 0
#define SSL_VERIFY_PEER 1
/* PSK 需要额外的 OpenSSL 风格回调，本工程不启用。 */
/* #define WITH_TLS_PSK 1 */

/* 不启用 OpenSSL engine 相关分支（OpenSSL 都没链，当然没有 engine）。 */
#define OPENSSL_NO_ENGINE 1

#if defined(_MSC_VER)
#  include <basetsd.h>
typedef SSIZE_T ssize_t;
#endif

#ifdef WIN32
#  define strcasecmp _stricmp
#  define strncasecmp _strnicmp
#  define strtok_r strtok_s
#  define strerror_r(e, b, l) strerror_s(b, l, e)
#endif

#define uthash_malloc(sz) mosquitto_malloc(sz)
#define uthash_free(ptr, sz) mosquitto_free(ptr)

#define UNUSED(A) (void)(A)

#define WS_IS_LWS 1
#define WS_IS_BUILTIN 2

/* 启用内置 WebSocket 传输（ws:// / wss://，Mbed TLS 承载 wss）。 */
#define WITH_WEBSOCKETS WS_IS_BUILTIN

#ifdef WITH_BROKER
#  ifdef __GNUC__
#    define BROKER_EXPORT __attribute__((__used__))
#  else
#    define BROKER_EXPORT
#  endif
#else
#  define BROKER_EXPORT
#endif

#define TOPIC_HIERARCHY_LIMIT 200

#endif /* MOSQUITTO_CONFIG_H */
