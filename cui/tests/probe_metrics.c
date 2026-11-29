/* 度量探针：加载 CUI 的系统字体后，把原始与派生度量全部打印出来。
 * 只在开发期使用，用来解释"文本为什么偏"，不参与正式构建。
 *
 * 依赖库里的 cui__font_metrics_dump，它在未定义 CUI_TEXT_PROBE 时根本不编译，
 * 所以编译这个探针必须显式打开该宏（库源码与探针要同时生效）：
 *
 *   bash .agent/skills/cui-component-dev/scripts/build_msvc.sh \
 *        -o build/probe_metrics.exe -s "cui/tests/probe_metrics.c" \
 *        --objdir build/obj_metrics -D "/DCUI_TEXT_PROBE=1"
 */
#if !defined(CUI_TEXT_PROBE) || !CUI_TEXT_PROBE
#error "本探针需要 cui__font_metrics_dump，请在编译命令中加 /DCUI_TEXT_PROBE=1"
#endif

#include <cui/cui.h>
#include <cui/cui_app.h>
#include "cui_internal.h"
#include <stdio.h>

int main(void) {
    cui_app_desc d = {0};
    d.title = "probe";
    d.width = 320;
    d.height = 200;
    d.hidden = true;          /* 无窗口，便于在脚本里跑 */
    cui_app *app = cui_app_create(&d);
    if (!app) { fprintf(stderr, "cui_app_create 失败\n"); return 1; }
    cui_app_frame(app);       /* 跑一帧，确保字体槽与角色都已就位 */
    cui__font_metrics_dump(cui_app_ui(app));
    cui_app_destroy(app);
    return 0;
}
