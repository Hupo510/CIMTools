/*
 * cui_image_card —— 左侧 PNG 图标 + 右侧两行文本的卡片
 *
 * 外形
 * ----
 * 圆角卡片（主题 SURFACE 底、细边框、悬停浮起并加阴影），左侧固定正方形
 * 图片图标（cui_texture，通常由 PNG 解码得到），右侧两行文本：
 *   上：大字标题（CUI_FONT_MEDIUM）
 *   下：小字说明（次要文字色，单行省略）
 *
 * 交互
 * ----
 * 悬停高亮边框并显示手形光标；点击（或聚焦后按 Enter / Space）返回 true。
 * 由调用方决定点击动作（例如打开对应工具页）。禁用时不响应。
 *
 * 用法
 * ----
 *     if (cui_image_card(ui, tex, "ASCII表", "ASCII编码对照表",
 *                        .id = "tools.card.ascii", .width = CUI_FILL,
 *                        .height = CUI_PX(78))) open_ascii();
 *
 * 图标纹理（cui_texture）归调用方所有，组件只负责绘制，不创建也不销毁。
 */
#ifndef CUI_IMAGE_CARD_H
#define CUI_IMAGE_CARD_H

#include <cui/cui.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cui_image_card_opts {
    int _;
    const char *id;              /* 控件标识（悬停/点击状态）；同一页多个实例必须不同 */
    cui_size width;              /* 默认 CUI_FILL */
    cui_size height;             /* 默认 CUI_FIT（按内容高度） */
    float radius;                /* 外框圆角，默认 12 */
    float pad_x;                 /* 左右内边距，默认 14；0 表示默认值 */
    float pad_y;                 /* 上下内边距，默认 10；0 表示默认值 */
    float gap;                   /* 图标与文字间距，默认 12；0 表示默认值 */
    float icon_size;             /* 图标绘制边长，默认 48；0 表示默认值 */
    float title_size;            /* 标题字号，默认 15；0 表示默认值 */
    float desc_size;             /* 说明字号，默认 12；0 表示默认值 */
    bool selected;               /* 选中态强调色边框 */
    bool disabled;               /* 禁用：不响应点击与悬停 */
} cui_image_card_opts;

/* 绘制卡片；被点击时返回 true。icon 为 0 时显示灰色图片占位块。 */
CUI_API bool cui_image_card_ex(cui_ctx *ui, cui_texture icon, const char *title, const char *desc,
                               const cui_image_card_opts *opts);

#define cui_image_card(ui, icon, title, desc, ...) \
    cui_image_card_ex((ui), (icon), (title), (desc), CUI__OPTS(cui_image_card_opts, __VA_ARGS__))

#ifdef __cplusplus
}
#endif

#endif /* CUI_IMAGE_CARD_H */
