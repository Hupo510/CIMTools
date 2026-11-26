/* C/C++ 边界：CUI 保持 C17，COM 接口只在一个 C++ 文件中使用。 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct cui_dw_font cui_dw_font;
/* 6 起连续可用：1.5.0 已把 5 分配给 CUI_SHADE_DITHER，不能再用 5。 */
#define CUI_SHADE_WIN_TEXT 6
/* 只有 CUI_WIN_TEXT 打开时 GL 实现才读取此开关；0 完全裁掉双源路径。 */
#ifndef CUI_WIN_TEXT_GL_LCD
#define CUI_WIN_TEXT_GL_LCD 1
#endif
/* 进程级只读 8×256 LUT：[文字通道值 >> 5][原始覆盖率]，只初始化一次。
 * gamma=0 表示 sRGB；参数只读采样，不修改系统设置。 */
const unsigned char *cui_dw_gamma_lut(float *gamma, float *contrast);
typedef struct cui_dw_metrics { float upem, ascent, descent, gap, cap, top, bottom; } cui_dw_metrics;
/* 打开系统字体并取得设计单位；所有 COM 对象随 close 释放。 */
cui_dw_font *cui_dw_open(const char *family, int weight, cui_dw_metrics *metrics);
/* 内存字体借用调用者缓冲区，必须保持到 close；文件字体由系统映射。 */
cui_dw_font *cui_dw_open_memory(const void *data, size_t size, cui_dw_metrics *metrics);
cui_dw_font *cui_dw_open_file(const char *path, cui_dw_metrics *metrics);
void cui_dw_close(cui_dw_font *font);
/* 只读字体元数据；不通过少量字符宽度猜测中英文字体是否等宽。 */
int cui_dw_is_monospace(cui_dw_font *font);
/* Unicode 标量到 glyph ID；0 交给 CUI 原有回退链处理。 */
int cui_dw_index(cui_dw_font *font, uint32_t codepoint);
float cui_dw_advance(cui_dw_font *font, int glyph);
/* 字形真实设计边界，相对基线；不栅格化、不创建位图。 */
int cui_dw_ink_bounds(cui_dw_font *font, int glyph, float *top, float *bottom);
float cui_dw_kern(cui_dw_font *font, int left, int right);
/* 临时 RGB 覆盖率位图。仅缓存未命中时创建；由 free_bitmap 释放。 */
unsigned char *cui_dw_bitmap(cui_dw_font *font, int glyph, float size, float shift,
                            int *x, int *y, int *w, int *h);
/* 图标专用原生灰度抗锯齿；返回布局与正文三通道接口一致。 */
unsigned char *cui_dw_icon_bitmap(cui_dw_font *f, int id, float size, float shift,
                                 int *x, int *y, int *w, int *h);
void cui_dw_free_bitmap(unsigned char *bitmap);
#ifdef __cplusplus
}
#endif
