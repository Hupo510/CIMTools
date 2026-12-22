/*
 * cui_image_card 的实现：薄封装 cui_card（悬停/点击/焦点与主题配色都复用它），
 * 内部按「图标 + 两行文字」排成一行。卡片宽度由调用方决定，默认填满可用宽度。
 */
#include "cui_image_card.h"

#include <cui/cui_icons.h>
#include <string.h>

bool cui_image_card_ex(cui_ctx *ui, cui_texture icon, const char *title, const char *desc,
                       const cui_image_card_opts *opts) {
    if (!ui) return false;
    cui_image_card_opts d;
    memset(&d, 0, sizeof d);
    if (!opts) opts = &d;

    float pad_x = opts->pad_x > 0.0f ? opts->pad_x : 14.0f;
    float pad_y = opts->pad_y > 0.0f ? opts->pad_y : 10.0f;
    float gap = opts->gap > 0.0f ? opts->gap : 12.0f;
    float isz = opts->icon_size > 0.0f ? opts->icon_size : 48.0f;
    float tsz = opts->title_size > 0.0f ? opts->title_size : 15.0f;
    float dsz = opts->desc_size > 0.0f ? opts->desc_size : 12.0f;

    cui_card_opts co;
    memset(&co, 0, sizeof co);
    co.id = opts->id;
    co.width = opts->width.kind ? opts->width : CUI_FILL;
    co.height = opts->height.kind ? opts->height : CUI_FIT;
    co.dir = CUI_ROW;
    co.align = CUI_ALIGN_CENTER;
    co.gap = gap;
    co.pad_x = pad_x;
    co.pad_y = pad_y;
    co.radius = opts->radius > 0.0f ? opts->radius : 12.0f;
    co.hoverable = !opts->disabled;
    co.selected = opts->selected;

    if (opts->disabled) cui_push_disabled(ui, true);
    bool clicked = cui_card_begin(ui, &co);

    if (icon) {
        cui_image(ui, icon, .width = CUI_PX(isz), .height = CUI_PX(isz));
    } else {
        cui_box(ui, .width = CUI_PX(isz), .height = CUI_PX(isz), .radius = 8.0f,
                .bg = CUI_COLOR_SURFACE_MUTED) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_FILL,
                    .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                cui_icon(ui, CUI_ICON_IMAGE, 20.0f, CUI_COLOR_TEXT_MUTED);
            }
        }
    }

    cui_column(ui, .width = CUI_GROW(1), .height = CUI_FIT, .gap = 2.0f) {
        cui_text(ui, title ? title : "", .font = CUI_FONT_MEDIUM, .size = tsz,
                 .color = CUI_COLOR_FOREGROUND, .nowrap = true, .width = CUI_FILL,
                 .line_height = 1.25f);
        if (desc && desc[0]) {
            cui_text(ui, desc, .size = dsz, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true,
                     .width = CUI_FILL, .line_height = 1.25f);
        }
    }

    cui_card_end(ui);
    if (opts->disabled) cui_pop_disabled(ui);
    return clicked && !opts->disabled;
}
