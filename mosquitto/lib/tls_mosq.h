/*
 * tls_mosq.h —— mosquitto 客户端的 TLS 辅助声明（本工程改用 mbedtls 实现）。
 * 上游版本依赖 OpenSSL 的 SSL/SSL_CTX；这里只保留 SSL_DATA_PENDING 宏，
 * 具体握手/缓冲/证书校验在 net_mosq.c 里直接用 mbedtls 完成。
 */
#ifndef TLS_MOSQ_H
#define TLS_MOSQ_H

#ifdef WITH_TLS
#  include "mbedtls/ssl.h"
#  define SSL_DATA_PENDING(A) ((A)->ssl && mbedtls_ssl_get_bytes_avail((A)->ssl) > 0)
#else
#  define SSL_DATA_PENDING(A) 0
#endif

#ifdef __cplusplus
extern "C" {
#endif
#ifdef __cplusplus
}
#endif

#endif /* TLS_MOSQ_H */
