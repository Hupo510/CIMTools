/* 内部使用、不分配内存的单段落 Unicode 双向文字实现。 */
#ifndef CUI_BIDI_H
#define CUI_BIDI_H
#include <stdint.h>

typedef struct {
    uint32_t cp;
    int pair;
    uint8_t original, type, level;
} cui_bidi_char;

/* 调用前先设置 cp。base：-1 = 首个强字符（默认 LTR），否则为 0/1。
 * 返回段落级别。显式嵌入/覆盖/隔离按 BN 处理。
 * shortcut：不支持显式方向格式；需要时再补 X 规则。 */
int cui__bidi_paragraph(cui_bidi_char *chars, int count, int base);
/* 用于布局的首个强字符分类：-1 中性，0 LTR，1 RTL。 */
int cui__bidi_strong_direction(uint32_t cp);
/* 对 [start, start+count) 执行 L1/L2，保持段落级别。调用方按顺序提供
 * count 个条目及其级别。order 中存放的是段落内的绝对索引，
 * 包含 BN（连接符必须保留到整形之后）；做一致性校验时忽略 BN。 */
void cui__bidi_line(const cui_bidi_char *chars, int start, int count, int base,
                    int *order, uint8_t *levels);
/* L4 字符替换；如果整形器本身能感知 RTL，也可以改为镜像字形。 */
uint32_t cui__bidi_mirror(uint32_t cp, int level);
#endif
