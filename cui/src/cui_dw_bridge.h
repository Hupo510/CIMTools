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
/* 字体度量。除 upem 外全部是 em 单位（字号的分数）。
 *
 * 符号约定经实测确认，不要按 DirectWrite 文档推断：
 *   top     基线以上的高度，**正值**，如 Segoe UI 为 1.298（字体极限盒）；
 *   bottom  基线以下的深度，**负值**，如 -0.411，与 top 相反。
 * line box 的计算依赖这对相反符号求上下界（MAX/ MIN 各取一侧），
 * 改动它们会改变所有行高，进而让整页重排。 */
typedef struct cui_dw_metrics {
    float upem;      /* 每 em 的设计单位数，如 Segoe UI 为 2048 */
    float ascent;    /* 基线 → hhea 行顶，正；用于排版基线 */
    float descent;   /* 基线 → hhea 行底，负（已从 DWrite 的无符号值取反） */
    float gap;       /* 行间距，正 */
    float cap;       /* 基线 → 大写字母顶，正；垂直居中用它 */
    float top;       /* 字形框上沿到基线，正 */
    float bottom;    /* 字形框下沿到基线，负 */
    /* 以下为 2026-11-29 补充：补齐 xHeight、字形框水平界与 OS/2 两组行度量，
     * 目的是让垂直对齐能完全基于设计度量推导，不再依赖栅格化位图。 */
    float x_height;       /* 基线 → 小写 x 顶，正；字体未提供时为 0 */
    float glyph_left;     /* 字形框左界，em，正，相对基线原点 */
    float glyph_right;    /* 字形框右界，em，正 */
    float typo_ascent;    /* OS/2 sTypoAscender，设计者意图的行顶，正 */
    float typo_descent;   /* OS/2 sTypoDescender，取反后为正 */
    float typo_gap;       /* OS/2 sTypoLineGap，正 */
    float win_ascent;     /* OS/2 usWinAscent，Windows 裁剪上界，正 */
    float win_descent;    /* OS/2 usWinDescent，正 */
    unsigned has_typo;       /* 1 = typo 三个字段有效 */
    unsigned has_glyph_box;  /* 1 = glyphBox 四个字段有效，需 IDWriteFontFace1 */
} cui_dw_metrics;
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
/* 字形墨迹边界，相对基线，em 单位，**上负下正**（基线上方为负）。
 *
 * 走 `GetGlyphRunOutline` 的轮廓几何，不用 `DWRITE_GLYPH_METRICS`：后者的
 * `topSideBearing` / `verticalOriginY` / `advanceHeight` 是竖排语义，横排
 * 字形套用会得到"下沿恒等于基线"的退化结果，上沿则随字形乱偏——图标因此
 * 整体偏高 1.5–2 像素。轮廓与排版方向无关，是唯一可靠的来源。
 * 不栅格化、不创建位图；每个字形只算一次，调用方自行缓存。 */
int cui_dw_ink_bounds(cui_dw_font *font, int glyph, float *top, float *bottom);
/* 用 IDWriteTextLayout 排一行，取系统排版器自己算出的基线。
 *
 * 用途是**验收与诊断**：手推的 `ascent` 与这里给出的基线做差，可确认
 * hinting、行距调整是否让实际基线漂移。每次调用都会新建 layout 对象，
 * 不要放进每帧路径。
 *
 * @param font     已打开的系统字体；文件/内存字体没有族名，返回 0
 * @param utf16    UTF-16 文本，不可为 NULL
 * @param units    UTF-16 码元数
 * @param size     字号，逻辑点（DIP）
 * @param baseline 输出：行顶到基线的距离，单位与 size 相同，可为 NULL
 * @param height   输出：行高，可为 NULL
 * @return 成功返回 1，字体无族名或排版失败返回 0
 * @note DWRITE_LINE_METRICS 只提供 height 与 baseline；ascent 需由
 *       `baseline` 与手推值对照得出，不在此重复给出
 */
int cui_dw_line_metrics(cui_dw_font *font, const void *utf16, int units, float size,
                        float *baseline, float *height);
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
