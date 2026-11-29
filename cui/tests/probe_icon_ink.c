/* 图标墨迹探针：核对「设计边界中心」与「实际栅格化位图盒」是否一致。
 *
 * 只做诊断，不参与正式构建。图标"偏高/偏低"到底来自度量算错，还是来自
 * 定位公式算错，跑一次就能看出来：偏差一栏就是肉眼看到的错位量。
 *
 * 构建示例（必须打开 CUI_TEXT_PROBE，否则库里的转储函数不编译）：
 *   bash .agent/skills/cui-component-dev/scripts/build_msvc.sh \
 *        -o build/probe_icon_ink.exe -s "cui/tests/probe_icon_ink.c" \
 *        --objdir build/obj_icon_ink -D "/DCUI_TEXT_PROBE=1"
 */
#if !defined(CUI_TEXT_PROBE) || !CUI_TEXT_PROBE
#error "本探针需要 cui__font_glyph_dump，请在编译命令中加 /DCUI_TEXT_PROBE=1"
#endif

#include <cui/cui.h>
#include <cui/cui_app.h>
#include "cui_internal.h"
#include <stdio.h>

/* 常用图标码点，与 cui_icons.h 对应；后一组是正文里的代表字形。 */
static const unsigned icon_cps[] = { 0xE1B2, 0xE0F9, 0xE0D6, 0xE0C8, 0xE045, 0xE0B6 };
static const unsigned text_cps[] = { 'H', 'x', 'g', '-', 0x4E2D };

static void dump(cui_ctx *ui, int font, const unsigned *cps, int n) {
    if (font < 0 || font >= ui->font_count) return;
    for (int i = 0; i < n; ++i) cui__font_glyph_dump(ui, font, cps[i]);
}

int main(void) {
    cui_app_desc d = {0};
    d.title = "probe-icon-ink";
    d.width = 320;
    d.height = 200;
    d.hidden = true;
    cui_app *app = cui_app_create(&d);
    if (!app) { fprintf(stderr, "cui_app_create 失败\n"); return 1; }
    cui_app_frame(app);
    cui_ctx *ui = cui_app_ui(app);

    /* 不猜哪个槽是图标：两组码点都打到每个字体上，没有字形的会直接标出来。 */
    for (int i = 0; i < ui->font_count; ++i) {
        printf("\n===== font[%d] =====\n", i);
        printf("-- 图标码点 --\n");
        dump(ui, i, icon_cps, (int)(sizeof icon_cps / sizeof icon_cps[0]));
        printf("-- 正文字形 --\n");
        dump(ui, i, text_cps, (int)(sizeof text_cps / sizeof text_cps[0]));
    }

    cui_app_destroy(app);
    return 0;
}
