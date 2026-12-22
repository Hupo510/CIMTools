/* ============================================================================
 *  tv_home.c —— 开发小工具首页：标题 + 全部工具卡片网格
 * ----------------------------------------------------------------------------
 *  卡片组件为 widget/cui_image_card：左 PNG 图标、右两行（大字标题 + 小字说明）。
 *  点击卡片调用 tv_open_tool 打开/切换到对应工具页签。
 * ==========================================================================*/
#include "toolview_internal.h"

#include "cui_image_card.h"

#include <stdio.h>

void tv_draw_home(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    int open_tool = -1;
    cui_scroll(ui, .id = "tv.home.scroll", .width = CUI_FILL, .height = CUI_FILL) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .pad = 16, .gap = 10) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                    .align = CUI_ALIGN_CENTER) {
                cui_text(ui, "开发小工具", .font = CUI_FONT_MEDIUM, .size = 18.0f);
                char cnt[48];
                snprintf(cnt, sizeof cnt, "%d 个工具", TV_TOOL_COUNT);
                cui_badge(ui, cnt, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM, .dot = true);
            }
            cui_text(ui, "从 tktools 项目移植的常用开发小工具；点击卡片打开对应工具页签。",
                     .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY);
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID, .columns = 3,
                    .min_column_width = 240.0f, .gap = 14.0f, .align = CUI_ALIGN_STRETCH) {
                for (int i = 0; i < TV_TOOL_COUNT; i++) {
                    char cid[48];
                    snprintf(cid, sizeof cid, "tv.home.card.%d", i);
                    if (cui_image_card(ui, p->icons[i], tv_tools[i].name, tv_tools[i].desc,
                                       .id = cid, .width = CUI_FILL, .height = CUI_PX(78))) {
                        open_tool = i;
                    }
                }
            }
        }
    }
    if (open_tool >= 0) tv_open_tool(p, open_tool);
}
