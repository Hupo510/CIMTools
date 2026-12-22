/* ============================================================================
 *  tv_home.c —— 开发小工具首页：标题 + 全部工具卡片（定宽折行、整行居中）
 * ----------------------------------------------------------------------------
 *  卡片组件为 widget/cui_image_card：左 PNG 图标、右两行（大字标题 + 小字说明），
 *  首页上每张卡片固定宽度（TV_HOME_CARD_W）；用可折行 CUI_ROW 排布，窗口变宽时
 *  自动增加每行卡片数量，每行卡片整体居中。点击卡片调用 tv_open_tool 打开工具页签。
 * ==========================================================================*/
#include "toolview_internal.h"

#include "cui_image_card.h"

#include <stdio.h>

/* 首页卡片固定宽度（点）：在 1280 窗口约一行 4 张；窗口变宽自动增列、变窄自动减列。 */
#define TV_HOME_CARD_W  280.0f
#define TV_HOME_CARD_H  78.0f
#define TV_HOME_GAP     14.0f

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
            cui_text(ui, "常用开发小工具；点击卡片打开对应工具页签。",
                     .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY);
            /* 可折行行容器：子项定宽，放不下自动换行；justify=CENTER 让每行整体居中 */
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = TV_HOME_GAP,
                    .wrap = true, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                for (int i = 0; i < TV_TOOL_COUNT; i++) {
                    char cid[48];
                    snprintf(cid, sizeof cid, "tv.home.card.%d", i);
                    if (cui_image_card(ui, p->icons[i], tv_tools[i].name, tv_tools[i].desc,
                                       .id = cid, .width = CUI_PX(TV_HOME_CARD_W),
                                       .height = CUI_PX(TV_HOME_CARD_H))) {
                        open_tool = i;
                    }
                }
            }
        }
    }
    if (open_tool >= 0) tv_open_tool(p, open_tool);
}
