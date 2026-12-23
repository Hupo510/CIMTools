/* ============================================================================
 *  char_encoding.h —— 共享字符编码列表与字节/文本编解码工具
 * ----------------------------------------------------------------------------
 *  抽离自 toolview/tv_hex.c，供 HEX/ASCII、Base64 等多个 UI 页面共用：
 *    · 48 项编码选项（VSCode 编码列表截图去重后的名称 + libiconv 规范名）；
 *    · 下拉选择框封装 ce_encoding_select（默认 UTF-8）；
 *    · libiconv 1.19：字节按选定编码解码为 UTF-8、UTF-8 文本按编码转为字节；
 *    · HEX 文本解析/格式化、空白判断、可打印 ASCII 文本渲染（转义/·）。
 * ==========================================================================*/
#ifndef CIMTOOLS_CHAR_ENCODING_H
#define CIMTOOLS_CHAR_ENCODING_H

#include <cui/cui.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ce_encoding_entry {
    const char *label;       /* 下拉显示名（如 "Western (Windows 1252)"） */
    const char *iconv_name;  /* libiconv 规范编码名（如 "CP1252"） */
} ce_encoding_entry;

#define CE_ENCODING_COUNT 48
extern const ce_encoding_entry ce_encodings[CE_ENCODING_COUNT];

const char *ce_encoding_label(int index);
const char *ce_encoding_iconv_name(int index);

/* 编码下拉框：绑定 *index（非法值回退为 0 UTF-8）；切换时返回 true。 */
bool ce_encoding_select(cui_ctx *ui, const char *id, int *index, cui_size width);

/* 编解码结果码。 */
enum {
    CE_OK = 0,
    CE_ERR_ENCODING = -1,    /* 不支持的编码（iconv_open 失败） */
    CE_ERR_INVALID = -2,     /* 输入含无效/无法表示的字节序列或字符 */
    CE_ERR_OVERFLOW = -3,    /* 输出缓冲区不足 */
    CE_ERR_OTHER = -4
};

/* 字节按 encoding 解码为 UTF-8 文本；成功时 out 以 NUL 结尾，*outlen 不含 NUL。 */
int ce_decode_bytes(const uint8_t *bytes, size_t nbytes, int encoding,
                    char *out, size_t outcap, size_t *outlen);

/* UTF-8 文本按 encoding 编码为字节；成功时 *outbytes 为字节数。 */
int ce_encode_text(const char *utf8, size_t utf8_len, int encoding,
                   uint8_t *out, size_t outcap, size_t *outbytes);

/* 字符是否属于 HEX 解析会忽略的空白（空格、\t、\n、\r、\f、\v）。 */
bool ce_is_space(unsigned char c);
/* 字符串是否只含空白。 */
bool ce_is_blank(const char *s);
/* 去空白后非空、长度为偶数且全部为 0-9/a-f/A-F。 */
bool ce_looks_like_hex(const char *s);
/* 校验并解析 HEX 文本为字节：返回 0 成功、1 奇数长度、2 含非 HEX 字符/空。 */
int ce_hex_parse(const char *src, uint8_t *bytes, size_t byte_cap, size_t *nbytes);
/* 把字节格式化为 HEX 文本（upper/spaced 控制大小写与空格）；返回 false 表示截断。 */
bool ce_hex_format(const uint8_t *bytes, size_t nbytes, bool upper, bool spaced,
                   char *out, size_t outcap);

/* 去空白后是否像规范 Base64（有显式 = 时要求长度 4 的倍数；无 = 时要求长度 >= 8、4 的倍数且含数字或 + /）。 */
bool ce_looks_like_base64(const char *s);
/* Base64 解码（忽略空白，可省略末尾填充）：返回 0 成功、1 非法字符、2 长度/填充非法、3 输出溢出。 */
int ce_base64_decode(const char *src, uint8_t *out, size_t outcap, size_t *outlen);
/* Base64 编码（标准字母表、带 = 填充、无换行）；返回 false 表示输出缓冲区不足。 */
bool ce_base64_encode(const uint8_t *bytes, size_t nbytes, char *out, size_t outcap);

/* 渲染 iconv 解码出的 UTF-8 文本：控制字符可转义；tab/LF/CR 保留；可打印字符
 * 原样；其余不可打印字符显示「·」。*printable_out 为可打印计数，*unprintable_out
 * 标记是否出现不可打印字符。返回 false 表示输出截断。 */
bool ce_render_ascii(const char *decoded, size_t dlen, bool escape,
                     char *out, size_t outcap, int *printable_out, bool *unprintable_out);

#endif /* CIMTOOLS_CHAR_ENCODING_H */
