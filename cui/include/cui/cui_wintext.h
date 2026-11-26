/* Windows 系统字体接口：与 CUI 相同，只能在所属 UI 线程调用。 */
#pragma once
#include "cui.h"
#include "cui_render.h"
/* 数值宏：仅影响 CUI_WIN_TEXT 构建；0 灰度，1 尝试双源 LCD，默认 1。 */
#ifndef CUI_WIN_TEXT_GL_LCD
#define CUI_WIN_TEXT_GL_LCD 1
#endif
/* 自动对齐数值开关：仅 DW 生效；0 保留原始度量/组件布局，默认 1。 */
#if defined(CUI_WIN_TEXT) && !defined(CUI_WIN_TEXT_AUTO_CENTER)
#define CUI_WIN_TEXT_AUTO_CENTER 1
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* 按系统字体族名称加载；失败返回 -1，不静默替换字体。weight 为 100..900。
 * mono=true 时关闭字距调整，ASCII 使用一格、CJK 使用两格；组合字符不额外占格。
 * 返回字体使用原有 cui_font_set_role / cui_font_add_fallback 管理。 */
CUI_API cui_font cui_font_load_system(cui_ctx *ui, const char *family_utf8, int weight, bool mono);
/* 编译开关和驱动共同决定能力；透明目标或变换文本仍会逐次退回灰度。 */
CUI_API bool cui_gl_has_wintext_lcd(const cui_gl_renderer *renderer);
#ifdef __cplusplus
}
#endif
