/**
 * \file crypto_config.h
 * \brief 本工程裁剪过的 TF-PSA-Crypto 配置（只留 crypto 扩展用得到的算法）。
 *
 * 这份文件替换上游 mbedtls-4.3.0/tf-psa-crypto/include/psa/crypto_config.h。
 * 上游那份把 116 个选项全打开（TLS、X.509、RSA、ECC、DH、ChaCha20、GCM…），
 * 我们只用 md5 / sha-1 / sha-256 / sha-512 / aes / base64，其余一个都不要，
 * 于是把配置削到只剩这几个。**开关与上游同名**，加算法时照着上游那把注释
 * 抄回来即可（同时要在 vcxproj 里加对应的 .c）。
 *
 * 上游配置里另一半是 PSA_WANT_* 系列（PSA 接口的算法选择）。本工程不编
 * psa_crypto.c，走的是 drivers/builtin 里的底层实现（mbedtls_md5_* /
 * mbedtls_aes_* 这些），所以 PSA 那半边一个都不开——开了只会让
 * crypto_adjust_config_* 去推导一堆用不到的模块。
 */
#ifndef PSA_CRYPTO_CONFIG_H
#define PSA_CRYPTO_CONFIG_H

/* 摘要：MD5（爱词霸签名要用）、SHA-1 / SHA-256 / SHA-512 */
#define MBEDTLS_MD5_C
#define MBEDTLS_SHA1_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA512_C

/* 分组密码：AES-128/192/256，四种分组模式。ECB / CBC 是 crypto.aes_* 的默认
 * 用法；CTR / CFB / OFB 是流式用法（不补填充），各占 aes.c 里几十行，一起开着
 * 省得将来加一个模式还要改配置。 */
#define MBEDTLS_AES_C
#define MBEDTLS_CIPHER_MODE_CBC
#define MBEDTLS_CIPHER_MODE_CTR
#define MBEDTLS_CIPHER_MODE_CFB
#define MBEDTLS_CIPHER_MODE_OFB

/* Base64（crypto.base64_* 用；bytes 模块另有一套自己的实现） */
#define MBEDTLS_BASE64_C

/* AES 用软件路径（T 表在 ROM 里，不再花 1KB 建表）。x64 上没开 AES-NI：
 * 那是给整盘加密这类吞吐场景的，串口工具里一次签几十字节，不值得多链
 * 一份 aesni.c（约 8KB 机器码 + 运行期 CPUID 探测）。
 *
 * #define MBEDTLS_AESNI_C */

#endif /* PSA_CRYPTO_CONFIG_H */
