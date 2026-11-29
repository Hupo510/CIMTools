/* 状态栏对齐验收台：把"文字 / 图标 / 中英混排"几种组合摆成几条状态栏，
 * 用 measure_png.py 量墨迹带，核对基线是否共用一条。
 *
 * 为什么单独做一个：状态栏是"行 → 条目行 → 图标 / 文本"三层结构，最容易出现
 * "图标比文字高 2 像素""相邻条目基线差 1 像素"这类问题；用整份应用去验收，
 * 干扰元素太多，量出来的墨迹带里混着别的东西。
 *
 * 用法：
 *   build_msvc.sh -o build/probe_statusbar.exe -s "cui/tests/probe_statusbar.c"
 *   CUI_SCREENSHOT=shot.png CUI_SCREENSHOT_FRAMES=3 ./probe_statusbar.exe
 *   CUI_DEMO_ZH=1（可选）把正文换成微软雅黑，验证含汉字度量的字体下的基线
 *
 * 验收标准：
 *   1. 同一行里图标墨迹的下沿 == 文字基线；
 *   2. 同一行里各条目的基线相同（含降部的字形除外，降部会伸到基线以下）；
 *   3. 纯西文行与含汉字行各自成组，组内一致即可，不跨组比较。
 */
#include <cui/cui_app.h>
#include <stdlib.h>

static void frame(cui_ctx *ui, void *user) {
    (void)user;
    static int once = 0;
    if (!once) {
        once = 1;
        if (getenv("CUI_DEMO_ZH")) {
            cui_font zh = cui_font_load_system(ui, "Microsoft YaHei UI", 400, false);
            if (zh >= 0) cui_font_set_role(ui, CUI_FONT_BODY, zh);
        }
    }
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 26, .pad = 10,
               .bg = CUI_COLOR_BACKGROUND) {
        /* 图标 + 中文：最常出问题的一对 */
        cui_status_bar(ui, "probe/zh") {
            cui_status_bar_text(ui, "就绪", .icon = CUI_CODICON_INFO);
        }
        /* 图标 + 西文：同上，但走字母式基线 */
        cui_status_bar(ui, "probe/en") {
            cui_status_bar_text(ui, "Ready", .icon = CUI_CODICON_INFO);
        }
        /* 图标 + 中英混排 */
        cui_status_bar(ui, "probe/mix") {
            cui_status_bar_text(ui, "已打开: sample.log", .icon = CUI_CODICON_INFO);
        }
        /* 一排条目：汉字 / 汉字混数字 / 纯西文，基线必须一致 */
        cui_status_bar(ui, "probe/items") {
            cui_status_bar_item(ui, "行1, 列1");
            cui_status_bar_item(ui, "字节 37.7 KB");
            cui_status_bar_item(ui, "407 行");
            cui_status_bar_item(ui, "13 px");
        }
        /* 纯西文一排：作为对照组 */
        cui_status_bar(ui, "probe/latin") {
            cui_status_bar_text(ui, "ABC");
            cui_status_bar_item(ui, "abc");
            cui_status_bar_item(ui, "123");
        }
    }
}

int main(void) {
    return cui_app_run(&(cui_app_desc){ .title = "statusbar probe", .width = 900, .height = 260 },
                       frame, NULL);
}
