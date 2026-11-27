/*
 * 图标字体共存测试：Lucide + Codicon 同时可用。
 *
 * 断言用的期望值来自字体文件本身，与实现无关：
 *   - 两套图标字体的每个字形 advance 都是 1em（Lucide upem=1000 的 1000、
 *     Codicon upem=300 的 300），所以 16px 下量到 1em 宽的图标应当约 16px。
 *   - 只有"把图标字形混排进正文字体"时才做 1.15 倍光学放大
 *     （16 * 1.15 = 18.4px）；请求字体本身就是图标字体时字号即最终尺寸，
 *     不再放大——否则同一排 codicon 会被画成 18.4px，撑出按钮的视觉中心。
 *   - 字形缺失时落到 .notdef，advance 为 0，或落到正文字体的 .notdef
 *     （Segoe UI，宽度既不是 16 也不是 18.4），因此三个数可以互相区分。
 *
 * 覆盖的路径：
 *   正文字体里内联写图标码点 -> find_glyph 的图标字体扫描（本次改动的核心）
 *   CUI_FONT_ICONS 角色       -> cui_icon / 控件前置图标走的那条路
 *   两套字体都没有的码点      -> 反例，确认断言不是恒真
 *
 * 用法：
 *   tests\build_test.bat                 （Release + DirectWrite）
 *   tests\test_icons.exe                 无参数：隐藏窗口渲染一页并截图后退出
 *   tests\test_icons.exe --show          显示窗口，人工看图标拼版
 *   ！！！test_icons.log 里每行一条断言，退出码非 0 表示有断言失败。
 */
#include <cui/cui.h>
#include <cui/cui_app.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "icon_codepoints.h"

#define ICON_SIZE 16.0f     /* 断言用的字号 */
#define INK_ADV   18.4f     /* 1em * 1.15：行内图标（非角色字体）量到的宽度 */
#define ROLE_ADV  16.0f     /* 1em：图标角色字体自身，不放大 */
#define TOL       0.6f      /* 允许的取整误差 */

static int fails;
static FILE *g_log;

/* ------------------------------------------------------------------ 日志 -- */

static void logline(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (g_log) vfprintf(g_log, fmt, ap);
    va_end(ap);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    if (g_log) fflush(g_log);
}

/* ------------------------------------------------------------------ 工具 -- */

/* 码点转 UTF-8。8 个轮转缓冲区，方便在一个 snprintf 里连续用多次。 */
static const char *u8(unsigned int cp) {
    static char buf[8][5];
    static int next;
    char *o = buf[next = (next + 1) % 8];
    if (cp < 0x80) {
        o[0] = (char)cp;
        o[1] = 0;
    } else if (cp < 0x800) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        o[2] = 0;
    } else if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        o[3] = 0;
    } else {
        o[0] = (char)(0xF0 | (cp >> 18));
        o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[3] = (char)(0x80 | (cp & 0x3F));
        o[4] = 0;
    }
    return o;
}

static float measure(cui_ctx *ui, cui_font font, const char *text) {
    return cui_measure_text(ui, font, ICON_SIZE, text, -1).width;
}

static void check_near(const char *what, float got, float want) {
    bool ok = fabsf(got - want) <= TOL;
    if (!ok) fails++;
    logline("%s %-52s got %6.2f  want %6.2f\n", ok ? "[ OK ]" : "[FAIL]", what, got, want);
}

static void check_away(const char *what, float got, float want) {
    bool ok = fabsf(got - want) > TOL;
    if (!ok) fails++;
    logline("%s %-52s got %6.2f  must not be %6.2f\n", ok ? "[ OK ]" : "[FAIL]", what, got, want);
}

static void check_same(const char *what, float a, float b) {
    bool ok = fabsf(a - b) <= TOL;
    if (!ok) fails++;
    logline("%s %-52s a %6.2f  b %6.2f\n", ok ? "[ OK ]" : "[FAIL]", what, a, b);
}

/* 头文件里的宏必须与官方 mapping.json 对齐：名字和码点错位会在这里暴露。 */
static const struct { const char *macro; unsigned int cp; const char *name; } KNOWN[] = {
    { CUI_CODICON_ADD,      0xEA60, "ADD" },
    { CUI_CODICON_SEARCH,   0xEA6D, "SEARCH" },
    { CUI_CODICON_CLOSE,    0xEA76, "CLOSE" },
    { CUI_CODICON_TERMINAL, 0xEA85, "TERMINAL" },
    { CUI_CODICON_CHECK,    0xEAB2, "CHECK" },
    { CUI_CODICON_GEAR,     0xEAF8, "GEAR" },
};

static void check_str(const char *what, const char *got, const char *want) {
    bool ok = strcmp(got, want) == 0;
    if (!ok) fails++;
    logline("%s %-52s %s\n", ok ? "[ OK ]" : "[FAIL]", what,
            ok ? "宏与码点一致" : "宏与码点不一致");
}

/* -------------------------------------------------------------- 断言集合 -- */

static void run_checks(cui_ctx *ui) {
    logline("---- 图标字体共存检查（字号 %.0fpx，1em 图标） ----\n", ICON_SIZE);

    /* 0. 头文件里的 CUI_CODICON_* 宏必须与官方 mapping 对齐 */
    for (int i = 0; i < (int)(sizeof KNOWN / sizeof KNOWN[0]); i++) {
        char what[64];
        snprintf(what, sizeof what, "CUI_CODICON_%s == U+%04X", KNOWN[i].name, KNOWN[i].cp);
        check_str(what, KNOWN[i].macro, u8(KNOWN[i].cp));
    }

    /* 1. 正文字体里内联写图标：两套字体都必须能查到 */
    check_near("正文内联 CUI_ICON_CHECK（Lucide）", measure(ui, CUI_FONT_BODY, CUI_ICON_CHECK), INK_ADV);
    check_near("正文内联 CUI_CODICON_ADD（Codicon）", measure(ui, CUI_FONT_BODY, CUI_CODICON_ADD), INK_ADV);
    check_near("正文内联 CUI_CODICON_SORT_PERCENTAGE（区段末端）", measure(ui, CUI_FONT_BODY, CUI_CODICON_SORT_PERCENTAGE), INK_ADV);

    /* 2. 图标角色：cui_icon 与控件前置图标走这条路。
     *    请求字体已经是图标字体，无论字形来自角色自身还是图标字体扫描，
     *    都不再放大，统一 16px（codicon 的设计网格）。 */
    check_near("图标角色 CUI_ICON_CHECK（角色字体，不放大）", measure(ui, CUI_FONT_ICONS, CUI_ICON_CHECK), ROLE_ADV);
    check_near("图标角色 CUI_CODICON_ADD（经图标字体扫描，同样不放大）", measure(ui, CUI_FONT_ICONS, CUI_CODICON_ADD), ROLE_ADV);

    /* 3. 反例：两套字体都没有 U+E000，宽度必须不是图标宽度，
     *    否则前两条断言可能只是恒真。 */
    check_away("缺失码点 U+E000 不应量成图标宽度", measure(ui, CUI_FONT_BODY, u8(0xE000)), INK_ADV);

    /* 4. 等宽角色：NSimSun 自带 GBK 私用区映射，会先于图标字体命中，
     *    Lucide 与 Codicon 现在都一样（既有行为，与本次改动无关）。这里只
     *    断言两套图标表现一致，即新增的 Codicon 没有引入不对称。 */
    {
        float cod = measure(ui, CUI_FONT_MONO, CUI_CODICON_ADD);
        float luc = measure(ui, CUI_FONT_MONO, CUI_ICON_CHECK);
        float miss = measure(ui, CUI_FONT_MONO, u8(0xE000));
        check_same("等宽角色里两套图标宽度一致", cod, luc);
        logline("       [info] 等宽缺失码点 U+E000 = %6.2f（与上一行相同即说明被中文字体抢先命中）\n", miss);
    }

    /* 5. 混排：图标 + 拉丁 + 中文在同一串里 */
    {
        char mixed[128];
        snprintf(mixed, sizeof mixed, "%s%s Go %s", CUI_ICON_CHECK, CUI_CODICON_ADD, CUI_ICON_SEARCH);
        float want = INK_ADV * 3.0f;   /* 三个图标各 1em*1.15，字距为 0 时下界 */
        float got = measure(ui, CUI_FONT_BODY, mixed);
        bool ok = got > want;
        if (!ok) fails++;
        logline("%s %-52s got %6.2f  want > %6.2f\n", ok ? "[ OK ]" : "[FAIL]", "混排串宽度（含 3 个图标）", got, want);
    }
}

/* ---------------------------------------------------------------- 拼版 -- */

static void icon_grid(cui_ctx *ui, const unsigned int *cps, int n, cui_color color) {
    const int per_row = 40;
    for (int i = 0; i < n; i += per_row) {
        cui_row(ui, .gap = 2) {
            for (int k = i; k < i + per_row && k < n; k++) cui_icon(ui, u8(cps[k]), ICON_SIZE, color);
        }
    }
}

static void frame(cui_ctx *ui, void *user) {
    static bool checked;
    (void)user;
    if (!checked) {
        checked = true;
        run_checks(ui);
    }

    char line[256];
    snprintf(line, sizeof line, "%s %s 同一个字符串里混排：Lucide、Codicon、拉丁、中文",
             CUI_ICON_CHECK, CUI_CODICON_ADD);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 24, .gap = 10) {
        cui_heading(ui, "图标字体共存：Lucide + Codicon", 3);
        cui_muted(ui, "断言结果写在 test_icons.log；这一页把两套字体的全部码点铺开，缺失的字形会显示成豆腐块。");
        cui_label(ui, line);
        cui_row(ui, .gap = 8) {
            snprintf(line, sizeof line, "%s New file", CUI_CODICON_ADD);
            cui_button(ui, line);
            snprintf(line, sizeof line, "%s New project", CUI_ICON_PLUS);
            cui_button(ui, line);
            cui_button(ui, "纯文字按钮");
        }

        snprintf(line, sizeof line, "Lucide 全部 %d 个码点（U+%04X..U+%04X）",
                 (int)(sizeof lucide_cps / sizeof lucide_cps[0]), lucide_cps[0],
                 lucide_cps[sizeof lucide_cps / sizeof lucide_cps[0] - 1]);
        cui_muted(ui, line);
        icon_grid(ui, lucide_cps, (int)(sizeof lucide_cps / sizeof lucide_cps[0]), CUI_COLOR_FOREGROUND);

        snprintf(line, sizeof line, "Codicon 全部 %d 个码点（U+%04X..U+%04X）",
                 (int)(sizeof codicon_cps / sizeof codicon_cps[0]), codicon_cps[0],
                 codicon_cps[sizeof codicon_cps / sizeof codicon_cps[0] - 1]);
        cui_muted(ui, line);
        icon_grid(ui, codicon_cps, (int)(sizeof codicon_cps / sizeof codicon_cps[0]), CUI_COLOR_ACCENT);
    }
}

int main(int argc, char **argv) {
    bool show = argc > 1 && strcmp(argv[1], "--show") == 0;
    g_log = fopen("test_icons.log", "w");

    /* 默认无窗口跑一帧后截图退出，方便命令行/CI 验证 */
    if (!show && !getenv("CUI_SCREENSHOT")) {
        _putenv_s("CUI_SCREENSHOT", "icon_sheet.png");
        _putenv_s("CUI_SCREENSHOT_FRAMES", "3");
    }

    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "CUI icon font test",
        .width = 1160,
        .height = 900,
        .hidden = !show,
        .renderer = CUI_RENDERER_SOFTWARE,
    });
    if (!app) {
        logline("[FAIL] 无法创建应用（渲染器不可用）\n");
        if (g_log) fclose(g_log);
        return 2;
    }
    cui_ctx *ui = cui_app_ui(app);
    while (cui_app_frame(app)) frame(ui, NULL);
    cui_app_destroy(app);

    logline("---- %s：%d 条断言失败 ----\n", fails ? "有失败" : "全部通过", fails);
    if (g_log) fclose(g_log);
    return fails ? 1 : 0;
}
