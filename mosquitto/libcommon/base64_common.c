/*
Copyright (c) 2026 CIMTools contributors

基于 mbedtls 的 Base64 编解码（供 mosquitto 内置 WebSocket 握手计算
Sec-WebSocket-Accept / Sec-WebSocket-Key 使用）。原版的 OpenSSL BIO 实现
随 TLS 适配一并替换。
*/
#include "config.h"

#include <stdlib.h>
#include <string.h>

#include <mbedtls/base64.h>

#include "mosquitto.h"

/* 返回 0 成功，1 失败；*encoded 由 mosquitto_malloc 分配，调用方用 mosquitto_free 释放。 */
int mosquitto_base64_encode(const unsigned char *in, size_t in_len, char **encoded)
{
    size_t out_cap, olen = 0;
    char *out;
    int rc;

    if(!encoded) return 1;
    *encoded = NULL;
    if(in_len > 0 && !in) return 1;
    out_cap = ((in_len + 2) / 3) * 4 + 1;
    out = (char *)mosquitto_malloc(out_cap);
    if(!out) return 1;
    rc = mbedtls_base64_encode((unsigned char *)out, out_cap, &olen, in, in_len);
    if(rc != 0){
        mosquitto_free(out);
        return 1;
    }
    out[olen] = '\0';
    *encoded = out;
    return 0;
}

int mosquitto_base64_decode(const char *in, unsigned char **decoded, unsigned int *decoded_len)
{
    size_t slen, olen = 0;
    unsigned char *out;
    int rc;

    if(decoded) *decoded = NULL;
    if(decoded_len) *decoded_len = 0;
    if(!in || !decoded || !decoded_len) return 1;
    slen = strlen(in);
    out = (unsigned char *)mosquitto_malloc(slen + 1);
    if(!out) return 1;
    rc = mbedtls_base64_decode(out, slen + 1, &olen,
                               (const unsigned char *)in, slen);
    if(rc != 0){
        mosquitto_free(out);
        return 1;
    }
    *decoded = out;
    *decoded_len = (unsigned int)olen;
    return 0;
}
