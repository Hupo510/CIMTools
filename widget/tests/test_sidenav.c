/*
 * cui_sidenav 的测试程序。
 *
 * 一个可执行文件，四种用法：
 *
 *   1) test_sidenav.exe --selftest
 *      纯逻辑自检：不建窗口，只验几何/阈值/徽标文本这些不依赖图形上下文的
 *      部分，逐项打印 [PASS]/[FAIL]，有失败时退出码为 1。适合挂到 CI 或
 *      构建脚本里。
 *
 *   1b) test_sidenav.exe --dragtest
 *      拖拽集成测试：隐藏窗口 + 合成鼠标输入，把「抓住右缘拖宽 → 松手吸附
 *      到 216 → 再拖窄 → 松手吸附到 68」整条路径跑一遍，断言宽度与形态。
 *
 *   1c) test_sidenav.exe --bottomtest
 *      底部固定区 + 操作型条目的集成测试：断言标了 .bottom 的条目贴在面板底
 *      边、普通条目仍在顶部，以及点击"设置"这类 ACTION 条目不会改 selected
 *      而是从 opts.activated 回报下标。
 *
 *   1d) test_sidenav.exe --metrics
 *      字体度量探针：打印「行框高 / 字体行高 / 行顶到基线 / 光学居中修正
 *      量」以及两种垂直居中写法的差值。它不画任何东西，专门用来解释「为
 *      什么文字看起来偏下」——开了 CUI_WIN_TEXT 之后只有加上
 *      cui__text_center_offset 才是真正的视觉居中，纯几何居中会稳定偏
 *      0.8~1.2 点（字号越大偏得越多）。
 *
 *   2) test_sidenav.exe
 *      打开一个窗口，左边是被测的侧边栏，右边是把它当前状态摊开给人看的
 *      面板：形态、实时宽度、选中项、最近事件。用它手工验证以下行为：
 *        · 拖右侧边缘变宽 / 变窄，跨过中间阈值时自动切换两态；
 *        · 双击右缘在两种形态间切换；
 *        · 折叠态是方形瓦片（上图标、下短文本、徽标压在图标右上角）；
 *        · 展开态是行（左图标、右长文本、行尾徽标）；
 *        · 点条目切换选中，键盘 Tab + Enter 也能切换；
 *        · 徽标计数实时改动（右侧按钮 +1）。
 *
 * 环境变量（都为可选，方便批量截图）：
 *   SIDENAV_MODE=compact|expanded   启动形态，默认 expanded
 *   SIDENAV_SEL=<n>                 启动时的选中下标，默认 0
 *   SIDENAV_DARK=1                  以深色主题启动
 *   SIDENAV_BADGE=<n>               「消息」的初始徽标计数，默认 1
 *   SIDENAV_FULL=1                  所有条目初始各带一个徽标（压测徽标几何）
 *   SIDENAV_SWITCH=<n>              第 n 帧脚本化切换形态，用来截过渡帧
 *   SIDENAV_SCROLL=<n>              启动后把侧栏滚到 n 点（截首屏之外的内容）
 *   SIDENAV_WHEEL=<n>               第 n 帧合成一次滚轮（让滚动条从淡出态显现）
 *   SIDENAV_HOVER=<x>               把指针钉在 x 上（截拖拽条的悬停高亮）
 *   SIDENAV_WINW/WINH=<n>           窗口尺寸，默认 1040x820（压短窗口下的布局）
 *   另有 CUI 自带的 CUI_SCREENSHOT=<png> + CUI_SCREENSHOT_FRAMES=<n>
 *   可以在无人值守的情况下存一张图。
 */
#include <cui/cui.h>
#include <cui/cui_app.h>
#include "cui_internal.h"   /* --metrics 要读字体行高与光学居中修正量 */
#include "../cui_sidenav.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>   /* log_push 用 va_list 拼可变参数 */

/* ------------------------------------------------------------------------ */
/* 被测数据                                                                  */
/* ------------------------------------------------------------------------ */

/*
 * 条目表。前 13 条对应企业微信的主入口，第 14 条是分组标题，后面是分组内
 * 的筛选入口。注意 label 与 compact_label 的差别——折叠态宽度只有 56 点，
 * 只能放 2~3 个汉字。
 *
 * 这张表不是 const：测试里要改 badge 来验证徽标随数据实时变化。
 */
static cui_sidenav_entry g_entries[] = {
    { .icon = CUI_ICON_MESSAGE_SQUARE, .label = "消息",       .compact_label = "消息",  .badge = 1 },
    { .icon = CUI_ICON_CIRCLE,         .label = "智能助理",   .compact_label = "助理" },
    { .icon = CUI_ICON_HASH,           .label = "频道",       .compact_label = "频道" },
    { .icon = CUI_ICON_MAIL,           .label = "邮件",       .compact_label = "邮件" },
    { .icon = CUI_ICON_FILE_TEXT,      .label = "文档",       .compact_label = "文档" },
    { .icon = CUI_ICON_CALENDAR,       .label = "日程",       .compact_label = "日程" },
    { .icon = CUI_ICON_SQUARE_CHECK,   .label = "待办",       .compact_label = "待办" },
    { .icon = CUI_ICON_VIDEO,          .label = "会议",       .compact_label = "会议" },
    { .icon = CUI_ICON_ROCKET,         .label = "智能机器人", .compact_label = "机器人" },
    { .icon = CUI_ICON_GRID_3X3,       .label = "工作台",     .compact_label = "工作台" },
    { .icon = CUI_ICON_USERS,          .label = "通讯录",     .compact_label = "通讯录" },
    { .icon = CUI_ICON_BOX,            .label = "微盘",       .compact_label = "微盘" },
    { .icon = CUI_ICON_CHEVRON_DOWN,   .label = "高级功能",   .compact_label = "高级" },
    { .kind = CUI_SIDENAV_SECTION, .label = "分组" },
    { .icon = CUI_ICON_INBOX,          .label = "未读",       .compact_label = "未读",  .badge = 1 },
    { .icon = CUI_ICON_AT_SIGN,        .label = "@我",        .compact_label = "@我",   .badge = 1 },
    { .icon = CUI_ICON_USER,           .label = "单聊",       .compact_label = "单聊",  .badge = 1 },
    { .icon = CUI_ICON_USERS,          .label = "群聊",       .compact_label = "群聊" },
    { .icon = CUI_ICON_MESSAGE_SQUARE, .label = "内部聊天",   .compact_label = "内部",  .badge = 1 },
    { .icon = CUI_ICON_GLOBE,          .label = "外部聊天",   .compact_label = "外部" },
    { .icon = CUI_ICON_STAR,           .label = "标记",       .compact_label = "标记" },
    { .icon = CUI_ICON_ELLIPSIS,       .label = "更多",       .compact_label = "更多" },
    /* 底部固定区 + 操作型条目：拖宽拖窄、滚列表时它都应该一直贴着面板底边，
     * 而且点它不会抢走选中项（"设置"是动作，不是页面）。 */
    { .kind = CUI_SIDENAV_ACTION, .bottom = true, .icon = CUI_ICON_SETTINGS,
      .label = "设置", .compact_label = "设置" },
};
#define ENTRY_COUNT ((int)(sizeof g_entries / sizeof g_entries[0]))

/* 主入口的数量（含分组标题之后的部分），日志里区分「主区」与「分组区」 */
#define ENTRY_MAIN 13

/* ------------------------------------------------------------------------ */
/* 逻辑自检                                                                  */
/* ------------------------------------------------------------------------ */

static int g_fails;

/* 打印一项检查结果。desc 用 ASCII：控制台代码页不一定是 UTF-8。 */
static void check(bool ok, const char *desc) {
    printf("  %-6s %s\n", ok ? "[PASS]" : "[FAIL]", desc);
    if (!ok) g_fails++;
}

/* 浮点近似相等：阈值判断里到处是插值与夹取，不能直接用 == */
static bool near(float a, float b, float eps) {
    float d = a - b;
    return d < 0 ? -d <= eps : d <= eps;
}

/* 三个度量参数的一组「常规两极」，避免每处都写魔法数字 */
#define CLO 68.0f
#define CHI 216.0f

/**
 * @brief 跑全部纯逻辑检查。
 *
 * 覆盖三类不变量：
 *   1. 度量在两极必须精确落在设计值上（t=0/1 时不能被插值污染）；
 *   2. 度量随宽度单调，且始终夹在 0..1；
 *   3. 形态阈值带滞回：同一宽度在两种当前形态下可以得出不同结论。
 *
 * @return 失败项数；调用方用它作为进程退出码
 */
static int run_selftest(void) {
    g_fails = 0;
    printf("cui_sidenav selftest\n");

    /* ---- 1. 两极度量 ---- */
    printf("[geometry]\n");
    cui_sidenav_metrics a = cui_sidenav_measure(CLO, CLO, CHI);
    check(near(a.t, 0.0f, 0.001f), "t = 0 at compact width");
    check(near(a.item_h, 58.0f, 0.01f), "item height 58 when collapsed");
    check(near(a.icon_size, 22.0f, 0.01f), "icon 22 when collapsed");
    check(near(a.radius, 12.0f, 0.01f), "radius 12 when collapsed");
    check(near(a.item_gap, 6.0f, 0.01f), "gap 6 when collapsed");

    cui_sidenav_metrics b = cui_sidenav_measure(CHI, CLO, CHI);
    check(near(b.t, 1.0f, 0.001f), "t = 1 at expanded width");
    check(near(b.item_h, 34.0f, 0.01f), "item height 34 when expanded");
    check(near(b.icon_size, 16.0f, 0.01f), "icon 16 when expanded");
    check(near(b.radius, 8.0f, 0.01f), "radius 8 when expanded");
    check(near(b.item_gap, 2.0f, 0.01f), "gap 2 when expanded");

    /* 越界必须被夹住，不能出现负数高度 */
    check(near(cui_sidenav_measure(-500, CLO, CHI).t, 0.0f, 0.001f), "t clamped below 0");
    check(near(cui_sidenav_measure(5000, CLO, CHI).t, 1.0f, 0.001f), "t clamped above 1");
    /* 参数非法时退回到默认两极（68 / 216） */
    check(near(cui_sidenav_measure(CHI, 0, 0).t, 1.0f, 0.001f), "bad widths fall back to defaults");

    /* ---- 2. 单调性 ---- */
    printf("[monotonic]\n");
    bool h_ok = true, i_ok = true, t_ok = true;
    float prev_h = 1e9f, prev_i = 1e9f, prev_t = -1.0f;
    for (int k = 0; k <= 20; k++) {
        float w = CLO + (CHI - CLO) * (float)k / 20.0f;
        cui_sidenav_metrics m = cui_sidenav_measure(w, CLO, CHI);
        if (m.item_h > prev_h + 0.001f) h_ok = false;
        if (m.icon_size > prev_i + 0.001f) i_ok = false;
        if (m.t < prev_t - 0.001f || m.t < 0 || m.t > 1.001f) t_ok = false;
        prev_h = m.item_h; prev_i = m.icon_size; prev_t = m.t;
    }
    check(h_ok, "item height never grows with width");
    check(i_ok, "icon never grows with width");
    check(t_ok, "t monotonic inside 0..1");

    /* ---- 3. 形态阈值与滞回 ---- */
    printf("[mode]\n");
    check(cui_sidenav_mode_for_width(CLO, CLO, CHI, CUI_SIDENAV_COMPACT) == CUI_SIDENAV_COMPACT,
          "compact width keeps compact");
    check(cui_sidenav_mode_for_width(CHI, CLO, CHI, CUI_SIDENAV_EXPANDED) == CUI_SIDENAV_EXPANDED,
          "expanded width keeps expanded");
    /* 中点 142，滞回半带 5.92：折叠态要 > 147.9 才展开 */
    check(cui_sidenav_mode_for_width(145, CLO, CHI, CUI_SIDENAV_COMPACT) == CUI_SIDENAV_COMPACT,
          "145 from compact stays compact (hysteresis)");
    check(cui_sidenav_mode_for_width(150, CLO, CHI, CUI_SIDENAV_COMPACT) == CUI_SIDENAV_EXPANDED,
          "150 from compact expands");
    /* 展开态要 < 136.1 才折叠 */
    check(cui_sidenav_mode_for_width(145, CLO, CHI, CUI_SIDENAV_EXPANDED) == CUI_SIDENAV_EXPANDED,
          "145 from expanded stays expanded (hysteresis)");
    check(cui_sidenav_mode_for_width(130, CLO, CHI, CUI_SIDENAV_EXPANDED) == CUI_SIDENAV_COMPACT,
          "130 from expanded collapses");
    check(cui_sidenav_mode_for_width(142, CLO, CHI, CUI_SIDENAV_COMPACT) == CUI_SIDENAV_COMPACT &&
          cui_sidenav_mode_for_width(142, CLO, CHI, CUI_SIDENAV_EXPANDED) == CUI_SIDENAV_EXPANDED,
          "midpoint is stable in both directions");

    /* ---- 4. 徽标文本 ---- */
    printf("[badge]\n");
    char buf[16];
    int n;
    n = cui_sidenav_badge_text(buf, sizeof buf, 0);
    check(n == 0 && buf[0] == '\0', "0 badge is empty");
    n = cui_sidenav_badge_text(buf, sizeof buf, -7);
    check(n == 0 && buf[0] == '\0', "negative badge is empty");
    n = cui_sidenav_badge_text(buf, sizeof buf, 1);
    check(n == 1 && !strcmp(buf, "1"), "1 -> \"1\"");
    n = cui_sidenav_badge_text(buf, sizeof buf, 99);
    check(n == 2 && !strcmp(buf, "99"), "99 -> \"99\"");
    n = cui_sidenav_badge_text(buf, sizeof buf, 100);
    check(!strcmp(buf, "99+"), "100 -> \"99+\"");
    n = cui_sidenav_badge_text(buf, sizeof buf, 123456);
    check(!strcmp(buf, "99+"), "big count -> \"99+\"");

    printf("%s: %d failure(s)\n", g_fails ? "FAILED" : "OK", g_fails);
    return g_fails;
}

/* ------------------------------------------------------------------------ */
/* 交互式测试界面                                                            */
/* ------------------------------------------------------------------------ */

/* 事件日志：固定 7 行，新的从上往下滚，新的在最上面 */
#define LOG_LINES 7
#define LOG_LEN   128

/* 脚本化切形态的帧号；0 表示不启用（见 frame()） */
static int g_switch_at;

/* 脚本化滚动侧栏的偏移（点）；0 表示不滚动。用来截「分组分隔线」这类
 * 在首屏之外的内容 */
static float g_scroll_y;

/* 脚本化「滚一下」的帧号；0 表示不启用。用来让滚动条从淡出态显现出来，
 * 好截图核对它的位置与宽度 */
static int g_wheel_at;

/* 脚本化「把指针停在某个 x 上」；0 表示不启用。用来截拖拽条的悬停高亮 */
static float g_hover_x;

typedef struct test_app {
    int mode;                        /* 侧栏形态，传给 widget 的双向指针 */
    int sel;                         /* 选中下标 */
    bool dark;                       /* 当前主题 */
    int last_mode;                   /* 上一帧形态，用来检测「形态变化」事件 */
    int last_sel;                    /* 上一帧选中下标 */
    float last_w;                    /* 上一帧宽度，用来检测「拖动结束」 */
    char log[LOG_LINES][LOG_LEN];    /* 事件日志 */
    int log_n;                       /* 有效行数 */
} test_app;

/**
 * @brief 往日志里压一条事件（最新的在最上面）。
 *
 * @param t 测试状态
 * @param fmt printf 格式
 */
static void log_push(test_app *t, const char *fmt, ...) {
    if (t->log_n < LOG_LINES) t->log_n++;
    /* 整体下移一行，第 0 行留给新事件 */
    for (int k = t->log_n - 1; k > 0; k--) memcpy(t->log[k], t->log[k - 1], LOG_LEN);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t->log[0], LOG_LEN, fmt, ap);
    va_end(ap);
}

/**
 * @brief 取一个条目的显示文本（展开态）。
 *
 * @param idx entries 下标
 * @return 标签；越界返回空串
 */
static const char *entry_label(int idx) {
    if (idx < 0 || idx >= ENTRY_COUNT) return "";
    const char *s = g_entries[idx].label;
    return s ? s : "";
}

/**
 * @brief 取一个条目的折叠态短文本。
 *
 * @param idx entries 下标
 * @return 短文本；没写就退回长文本
 */
static const char *entry_short(int idx) {
    if (idx < 0 || idx >= ENTRY_COUNT) return "";
    const char *s = g_entries[idx].compact_label;
    return s ? s : entry_label(idx);
}

/**
 * @brief 右栏的实际内容：把侧栏的当前状态摊开显示。
 *
 * 面板本身没有业务含义，纯粹是「让测试结果看得见」：形态、实时宽度、
 * 选中项、以及最近发生的交互事件。
 *
 * @param ui 上下文
 * @param t 测试状态
 * @param w 侧栏本帧的实际宽度（逻辑点）
 */
static void content_pane_body(cui_ctx *ui, test_app *t, float w) {
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 28, .gap = 14) {
        cui_row(ui, .gap = 10, .align = CUI_ALIGN_CENTER) {
            cui_heading(ui, entry_label(t->sel), 3);
            if (t->mode == CUI_SIDENAV_COMPACT)
                cui_badge(ui, "折叠态", .tone = CUI_TONE_INFO);
            else
                cui_badge(ui, "展开态", .tone = CUI_TONE_SUCCESS);
            if (g_entries[t->sel].badge > 0) {
                /* cui_badge 只借用指针，字符串必须活到帧末 -> 放进帧内存池 */
                char tmp[32];
                snprintf(tmp, sizeof tmp, "%d 条未读", g_entries[t->sel].badge);
                cui_badge(ui, cui_frame_strdup(ui, tmp), .tone = CUI_TONE_DANGER);
            }
        }
        cui_secondary(ui, "拖动左侧栏的右边缘改变宽度：宽的是「图标 + 文字 + 行尾徽标」，"
                          "窄的是「方形瓦片：上图标、下短文字、徽标压在图标右上角」。"
                          "双击右边缘也能在两种形态间切换。");

        /* 状态表：标签左、值右，用两列行拼出来 */
        cui_column(ui, .width = CUI_FILL, .gap = 6, .pad = 14, .bg = CUI_COLOR_SURFACE_MUTED,
                   .radius = 10) {
            cui_row(ui, .width = CUI_FILL, .justify = CUI_JUSTIFY_BETWEEN) {
                cui_secondary(ui, "形态");
                cui_textf(ui, "%s", t->mode == CUI_SIDENAV_COMPACT ? "折叠（瓦片）" : "展开（行）");
            }
            cui_row(ui, .width = CUI_FILL, .justify = CUI_JUSTIFY_BETWEEN) {
                cui_secondary(ui, "面板宽度");
                cui_textf(ui, "%.1f 点（含拖拽条 %.0f 点）", w, 5.0);
            }
            cui_row(ui, .width = CUI_FILL, .justify = CUI_JUSTIFY_BETWEEN) {
                cui_secondary(ui, "条目高度 / 图标");
                cui_sidenav_metrics m = cui_sidenav_measure(w, 68, 216);
                cui_textf(ui, "%.1f / %.1f 点（t = %.2f）", m.item_h, m.icon_size, m.t);
            }
            cui_row(ui, .width = CUI_FILL, .justify = CUI_JUSTIFY_BETWEEN) {
                cui_secondary(ui, "选中项");
                cui_textf(ui, "#%d %s（窄态「%s」）", t->sel, entry_label(t->sel), entry_short(t->sel));
            }
        }

        /* 操作按钮：覆盖程序化切形态、改徽标、换主题 */
        cui_row(ui, .gap = 8, .wrap = true) {
            if (cui_button(ui, "折叠", .variant = CUI_BUTTON_SECONDARY)) {
                t->mode = CUI_SIDENAV_COMPACT;
                log_push(t, "按钮：切到折叠");
            }
            if (cui_button(ui, "展开", .variant = CUI_BUTTON_SECONDARY)) {
                t->mode = CUI_SIDENAV_EXPANDED;
                log_push(t, "按钮：切到展开");
            }
            if (cui_button(ui, "未读 +1")) {
                g_entries[0].badge++;
                log_push(t, "消息徽标 -> %d", g_entries[0].badge);
            }
            if (cui_button(ui, "清空未读")) {
                g_entries[0].badge = 0;
                log_push(t, "消息徽标已清零");
            }
            if (cui_button(ui, "换主题")) {
                t->dark = !t->dark;
                cui_set_theme(ui, t->dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
                log_push(t, "主题 -> %s", t->dark ? "深色" : "浅色");
            }
        }

        cui_separator(ui);
        cui_muted(ui, "最近事件");
        if (t->log_n == 0) cui_secondary(ui, "（还没有交互）");
        for (int k = 0; k < t->log_n; k++)
            cui_textf(ui, "· %s", t->log[k]);

        cui_spacer(ui);
        cui_muted(ui, "键盘：Tab 在条目间移动焦点，Enter / 空格 选中；"
                      "指针：滚轮滚动条目，拖右缘改宽度。");
    }
}

/**
 * @brief 右侧内容面板：把侧栏的当前状态摊开显示。
 *
 * 外面套一层滚动区不是「内容太长看不完」的权宜之计，而是布局上的必要：
 * 右栏内容的自然高度会成为「行的最小内容高度」，一旦它超过窗口，行就被
 * 撑高，侧栏跟着长高，超出窗口的那一截再也滚不到（窗口拉矮时立刻现形）。
 * CUI 的滚动区会把最小内容高度压到只剩内边距，行因此能老实等于窗口高。
 *
 * @param ui 上下文
 * @param t 测试状态
 * @param w 侧栏本帧的实际宽度（逻辑点）
 */
static void content_pane(cui_ctx *ui, test_app *t, float w) {
    cui_scroll(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 0) {
        content_pane_body(ui, t, w);
    }
}

/**
 * @brief 一帧。
 *
 * 先画侧栏（它会把宽度写回），再画右侧状态面板，这样面板显示的是本帧
 * 的真实宽度，而不是上一帧的。
 *
 * @param ui 上下文
 * @param user `test_app *`
 */
static void frame(cui_ctx *ui, void *user) {
    test_app *t = user;

    /*
     * 脚本化「滚一下」：滚轮要先有热区（指针停在侧栏上）才会被侧栏内部的
     * 滚动区消费，而热区是每帧开始时用「上一帧的命中表」算的，所以移动指针
     * 的那一帧轮不到滚轮，得往后连推两帧才真正滚起来。这一步同时会把滚动条
     * 的可见度推起来——滚动条平时淡出，想看它的位置就得先制造一次滚动。
     */
    if (g_wheel_at > 0 && (int)cui_frame_count(ui) >= g_wheel_at &&
        (int)cui_frame_count(ui) <= g_wheel_at + 2) {
        cui_input_mouse_move(ui, 34.0f, 200.0f);
        cui_input_scroll(ui, 0, -2);
    }

    /* 脚本化悬停：把指针钉在某个 x 上（比如拖拽条），用来截悬停高亮 */
    if (g_hover_x > 0 && (int)cui_frame_count(ui) > 4) cui_input_mouse_move(ui, g_hover_x, 300.0f);

    /* 脚本化切形态：用来抓「两态之间」的过渡帧（宽度的弹簧约 0.42 秒走完，
     * 配合 CUI_SCREENSHOT_FRAMES 就能截到图标正从左侧往顶部滑的中间态） */
    if (g_switch_at > 0 && (int)cui_frame_count(ui) == g_switch_at) {
        t->mode = t->mode == CUI_SIDENAV_EXPANDED ? CUI_SIDENAV_COMPACT : CUI_SIDENAV_EXPANDED;
        log_push(t, "脚本：第 %d 帧切到%s", g_switch_at,
                 t->mode == CUI_SIDENAV_COMPACT ? "折叠" : "展开");
    }

    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL) {
        bool changed = cui_sidenav(ui, g_entries, ENTRY_COUNT,
                                   .id = "demo",
                                   .mode = &t->mode,
                                   .selected = &t->sel);
        float w = cui_sidenav_width(ui, "demo");
        /* 侧栏内部的滚动区域 id 是「实例 id/scroll」；这里用它把内容滚到
         * 指定位置，方便看首屏之外的分组与分隔线 */
        if (g_scroll_y > 0) cui_scroll_to(ui, "demo/scroll", g_scroll_y);
        if (changed) log_push(t, "选中 -> #%d %s", t->sel, entry_label(t->sel));
        if (t->mode != t->last_mode) {
            log_push(t, "形态 -> %s", t->mode == CUI_SIDENAV_COMPACT ? "折叠" : "展开");
            t->last_mode = t->mode;
        }
        if (t->sel != t->last_sel) t->last_sel = t->sel;
        t->last_w = w;
        content_pane(ui, t, w);
    }
}

/* ------------------------------------------------------------------------ */
/* 拖拽集成测试：用合成输入走一遍真实的「抓住右缘拖动」路径                    */
/* ------------------------------------------------------------------------ */

/*
 * 这一节不截图，只看数值：拖拽是纯交互逻辑，能不能跟手、松手后是否吸附到
 * 目标宽度、形态有没有跨过阈值，都能从 cui_sidenav_width() 与 *mode 读出来。
 *
 * 合成输入的时序有个坑：命中测试（ui->hot）是在每帧开始时用「当时的指针
 * 位置」算出来的，所以必须先移动指针、下一帧再按下，否则按下那一帧还认为
 * 指针在旧位置，拖拽根本不会开始。下面的帧号表就是按这个约束排的。
 */

#define DRAG_Y 300.0f      /* 抓取点高度：落在条目区，避开顶部内边距 */
#define DRAG_PANEL_LO 68.0f
#define DRAG_PANEL_HI 216.0f

typedef struct drag_run {
    test_app app;          /* 侧栏的形态/选中状态（拖拽只会动 mode） */
    int f;                 /* 帧号 */
    int fails;             /* 失败项数 */
    int mode_after_grow;   /* 拖宽松手后的形态 */
    int mode_after_shrink; /* 拖窄松手后的形态 */
    float w_dragging;      /* 拖拽进行中读到的宽度（验证「跟手」） */
    float w_grown;         /* 拖宽松手、弹簧稳定后的宽度 */
    float w_shrunk;        /* 拖窄松手、弹簧稳定后的宽度 */
    bool finished;
} drag_run;

/* 打印一项拖拽检查 */
static void drag_check(drag_run *d, bool ok, const char *desc) {
    printf("  %-6s %s\n", ok ? "[PASS]" : "[FAIL]", desc);
    if (!ok) d->fails++;
}

/* 合成一次指针状态：位置 + 左键是否按下 */
static void drag_input(cui_ctx *ui, float x, bool down) {
    cui_input_mouse_move(ui, x, DRAG_Y);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, down);
}

/**
 * @brief 拖拽测试的一帧：按帧号驱动指针，并在关键帧上取值。
 *
 * 时间表（帧号，整个窗口约 60 帧/秒）：
 *    0~2    指针移到折叠态的拖拽条上（先让命中生效）
 *    3      按下
 *    4~24   按住往右拖到 x = 200
 *    25     松手 -> 形态判为展开，弹簧吸附到 216
 *    60     取值：宽度应 ≈ 216、形态应为展开
 *    70~71  指针移到展开态的拖拽条上
 *    72     按下
 *    73~93  按住往左拖到 x = 60
 *    94     松手 -> 形态判为折叠，弹簧吸附到 68
 *    140    取值：宽度应 ≈ 68、形态应为折叠，然后结束
 *
 * @param ui 上下文
 * @param user `drag_run *`
 */
static void dragtest_frame(cui_ctx *ui, void *user) {
    drag_run *d = user;
    int f = d->f++;
    float w = 0;
    float handle_lo = DRAG_PANEL_LO - 2.5f;   /* 折叠态：拖拽条 5 点宽，压在面板内部右缘 */
    float handle_hi = DRAG_PANEL_HI - 2.5f;   /* 展开态：同上，面板宽 216 → 命中点在 213.5 */

    /* 输入必须在建树之前注入：按键标志（mpressed）在下一帧开始时就被清掉，
     * 如果在建完 UI 之后再注入，本帧的 cui__interact 根本看不到这次按下。 */
    if (f <= 2) {
        drag_input(ui, handle_lo, false);
    } else if (f == 3) {
        drag_input(ui, handle_lo, true);
    } else if (f >= 4 && f <= 24) {
        float u = (float)(f - 4) / 20.0f;
        drag_input(ui, handle_lo + (200.0f - handle_lo) * u, true);
    } else if (f == 25) {
        drag_input(ui, 200.0f, false);
    } else if (f >= 70 && f <= 71) {
        drag_input(ui, handle_hi, false);
    } else if (f == 72) {
        drag_input(ui, handle_hi, true);
    } else if (f >= 73 && f <= 93) {
        float u = (float)(f - 73) / 20.0f;
        drag_input(ui, handle_hi - (handle_hi - 60.0f) * u, true);
    } else if (f == 94) {
        drag_input(ui, 60.0f, false);
    }

    /* 每帧都要画，否则没有节点也就没有命中 */
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_sidenav(ui, g_entries, ENTRY_COUNT, .id = "demo",
                    .mode = &d->app.mode, .selected = &d->app.sel);
        w = cui_sidenav_width(ui, "demo");
        /* 占位：让窗口右侧不是空白，同时压住布局宽度，保证侧栏左缘在 0 */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL);
    }

    /* 取值与输入分开写：同一帧既要「按下/拖动」又要「记录宽度」，
     * 放进同一个 else-if 链会互相挡掉 */
    if (f == 20) d->w_dragging = w;
    if (f == 60) { d->w_grown = w; d->mode_after_grow = d->app.mode; }
    if (f == 140) {
        d->w_shrunk = w;
        d->mode_after_shrink = d->app.mode;
        d->finished = true;
        cui_app_quit(NULL);
    }
}

/**
 * @brief 跑拖拽集成测试。
 *
 * 窗口隐藏、强制连续出帧：不靠显示器刷新，也不打扰桌面。
 *
 * @return 失败项数；0 表示拖拽路径完全正常
 */
static int run_dragtest(void) {
    drag_run d;
    memset(&d, 0, sizeof d);
    d.app.mode = CUI_SIDENAV_COMPACT;   /* 从折叠态开始，先往宽拖 */
    printf("cui_sidenav drag test\n");

    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "cui_sidenav drag test",
        .width = 640,
        .height = 480,
        .hidden = true,       /* 不显示窗口 */
        .continuous = true,   /* 不等事件，稳定出帧 */
        .accent = CUI_ACCENT_BLUE,
    });
    if (!app) {
        printf("  [FAIL] cui_app_create failed\n");
        return 1;
    }
    while (cui_app_frame(app)) {
        dragtest_frame(cui_app_ui(app), &d);
    }
    cui_app_destroy(app);

    if (!d.finished) {
        printf("  [FAIL] test did not reach the last checkpoint\n");
        d.fails++;
    }
    printf("[drag]\n");
    drag_check(&d, d.w_dragging > DRAG_PANEL_LO + 40.0f,
               "panel width follows the pointer while dragging");
    drag_check(&d, d.w_grown > DRAG_PANEL_HI - 1.0f && d.w_grown < DRAG_PANEL_HI + 1.0f,
               "width snaps to 216 after release");
    drag_check(&d, d.mode_after_grow == CUI_SIDENAV_EXPANDED, "mode is expanded after growing");
    drag_check(&d, d.w_shrunk > DRAG_PANEL_LO - 1.0f && d.w_shrunk < DRAG_PANEL_LO + 1.0f,
               "width snaps to 68 after shrinking");
    drag_check(&d, d.mode_after_shrink == CUI_SIDENAV_COMPACT, "mode is compact after shrinking");

    printf("%s: %d failure(s)\n", d.fails ? "FAILED" : "OK", d.fails);
    return d.fails;
}

/* ------------------------------------------------------------------------ */
/* 底部固定区 + 操作型条目的集成测试                                          */
/* ------------------------------------------------------------------------ */

/*
 * 断言三件事：
 *   1. 标了 .bottom 的"设置"贴在面板底部（面板下内边距 = 8 点），而不是跟在
 *      列表后面——中间那一大片空白就是"固定"的证据；
 *   2. 普通条目仍然从面板顶部开始，两者不在同一段流里；
 *   3. 点"设置"不改 selected，但 activated 会回报它的下标（它是动作不是页面）。
 *
 * 几何从组件自己吐出的锚点读：cui_sidenav 画完会把 ui->last_id 指到最后一条
 * 条目（也就是固定区里那条），下一帧用 cui__prev_rect 就能拿到它的真实矩形。
 * 第一条的 id 按组件的派生规则重建（实例 id → 条目下标 → label），这样测试
 * 不依赖"节点顺序"这种脆弱假设。
 */

static const cui_sidenav_entry k_bottom_entries[] = {
    { .icon = CUI_ICON_MESSAGE_SQUARE, .label = "消息", .compact_label = "消息" },
    { .kind = CUI_SIDENAV_ACTION, .bottom = true, .icon = CUI_ICON_SETTINGS,
      .label = "设置", .compact_label = "设置" },
};
#define BOTTOM_COUNT ((int)(sizeof k_bottom_entries / sizeof k_bottom_entries[0]))
#define BOTTOM_ACTION 1                 /* "设置"的下标 */
#define BOTTOM_ID "bt"

typedef struct bottom_run {
    int f;             /* 帧号 */
    int sel;           /* selected 双向 */
    int mode;          /* 形态双向 */
    int last_act;      /* 最近一帧 activated 的值 */
    int act_on_click;  /* 按下抬起那一帧的 activated */
    int sel_after;     /* 点完之后 selected 的值 */
    cui_id anchor;     /* 上一帧记下的锚点 id */
    float vh;          /* 视口高（建窗时还没算出来，只能在帧里取） */
    cui_rect r_first;  /* 第一条的矩形 */
    cui_rect r_last;   /* 最后一条（固定区）的矩形 */
    bool got_rects;
    bool finished;
    int fails;
} bottom_run;

static void bottom_check(bottom_run *b, bool ok, const char *desc) {
    printf("  %-6s %s\n", ok ? "[PASS]" : "[FAIL]", desc);
    if (!ok) b->fails++;
}

/* 按组件的派生规则重建 "实例 id → 条目下标 → label" 的节点 id */
static cui_id bottom_item_id(cui_ctx *ui, int index) {
    cui_push_id(ui, BOTTOM_ID);
    cui_push_id_int(ui, index);
    cui_id id = cui_make_id(ui, k_bottom_entries[index].label);
    cui_pop_id(ui);
    cui_pop_id(ui);
    return id;
}

static void bottom_frame(cui_ctx *ui, void *user) {
    bottom_run *b = user;
    int f = b->f++;
    b->vh = ui->vh;    /* 建窗那一刻 vh 还是 0，只能在帧里记 */

    /* ---- 输入必须在建树之前注入（命中用上一帧的矩形） ---- */
    if (f == 5) {
        /* 用上一帧记下的锚点矩形，换算成它的中心 */
        cui_rect r = cui__prev_rect(ui, b->anchor);
        b->r_last = r;
        b->r_first = cui__prev_rect(ui, bottom_item_id(ui, 0));
        b->got_rects = r.h > 0;
        cui_input_mouse_move(ui, r.x + r.w * 0.5f, r.y + r.h * 0.5f);
    } else if (f == 6) {
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    } else if (f == 7) {
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    }

    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL) {
        int act = -1;
        cui_sidenav(ui, k_bottom_entries, BOTTOM_COUNT, .id = BOTTOM_ID,
                    .mode = &b->mode, .selected = &b->sel, .activated = &act);
        b->last_act = act;
        if (f == 7) b->act_on_click = act;
        b->anchor = cui_last_id(ui);   /* 组件把"上一个组件"指到最后一条 */
        /* 占位：压住布局宽度，保证侧栏左缘在 0 */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL);
    }

    if (f == 12) {
        b->sel_after = b->sel;
        b->finished = true;
        cui_app_quit(NULL);
    }
}

static int run_bottomtest(void) {
    bottom_run b;
    memset(&b, 0, sizeof b);
    b.sel = 0;
    b.mode = CUI_SIDENAV_EXPANDED;
    b.last_act = -1;
    printf("cui_sidenav bottom-pinned action test\n");

    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "cui_sidenav bottom test",
        .width = 640, .height = 480,
        .hidden = true, .continuous = true,
        .accent = CUI_ACCENT_BLUE,
    });
    if (!app) {
        printf("  [FAIL] cui_app_create failed\n");
        return 1;
    }
    while (cui_app_frame(app)) bottom_frame(cui_app_ui(app), &b);
    cui_app_destroy(app);

    if (!b.finished) {
        printf("  [FAIL] test did not reach the last checkpoint\n");
        b.fails++;
    }
    printf("[bottom]\n");
    bottom_check(&b, b.got_rects, "anchor rect is readable from the last item");
    /* 面板下内边距 8：固定条目的底边应当就在视口底部往上 8 点 */
    bottom_check(&b, near(b.r_last.y + b.r_last.h, b.vh - 8.0f, 1.5f),
                 "bottom item sits on the panel bottom edge");
    /* 顶部内边距 8、条目高 34：第一条从 8 开始 */
    bottom_check(&b, near(b.r_first.y, 8.0f, 1.5f), "first item starts at the panel top");
    bottom_check(&b, near(b.r_first.h, 34.0f, 1.0f), "item height is 34 when expanded");
    /* 两条之间必须隔着一大片（480 高的窗口里远不止一行的距离） */
    bottom_check(&b, b.r_last.y - (b.r_first.y + b.r_first.h) > 100.0f,
                 "list and pinned group are separated");
    /* 动作型条目不抢选中 */
    bottom_check(&b, b.act_on_click == BOTTOM_ACTION, "click reports the action index");
    bottom_check(&b, b.sel_after == 0, "action click leaves selected untouched");

    printf("%s: %d failure(s)\n", b.fails ? "FAILED" : "OK", b.fails);
    return b.fails;
}

/* ------------------------------------------------------------------------ */
/* 度量探针                                                                  */
/* ------------------------------------------------------------------------ */

/*
 * 为什么「文字看起来没居中」——把四种量都打出来，差值一目了然。
 *
 * 记号（全部逻辑点，都以「中线 cy」为原点）：
 *   H    = cui_measure_text().height  行框高，= max(size*1.45, ascent-descent)
 *   fh   = cui__font_line_height()    字体行高，= (line_ascent-line_descent)*size + 2
 *   a    = cui__font_ascent()         行顶到基线
 *   off  = cui__text_center_offset()  光学居中修正（只有 DW + AUTO_CENTER 才非 0）
 *
 * 底层 cui__draw_run 把 y 当「行顶」，基线 = y + a，所以：
 *   写法 A（本项目原来的写法） y = cy - H/2       → 墨迹中心 = cy + (fh-H)/2 - off
 *   写法 B（CUI 内部 draw_text_at） y = cy - fh/2 + off → 墨迹中心 = cy
 * 两者之差即下面打印的「偏差」，正值表示 A 画得比 B 低。
 */
typedef struct probe_case {
    const char *role;   /* 打印用的角色名 */
    cui_font    font;   /* 字体角色 */
    float       size;   /* 字号 */
    const char *text;   /* 样本文本 */
} probe_case;

static int run_metrics(void) {
    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "cui_sidenav metrics",
        .width = 720, .height = 480,
        .theme = CUI_THEME_LIGHT, .accent = CUI_ACCENT_BLUE,
    });
    if (!app) { fprintf(stderr, "app create failed\n"); return 1; }
    cui_ctx *ui = cui_app_ui(app);
    if (!ui) { fprintf(stderr, "ctx null\n"); cui_app_destroy(app); return 1; }

    printf("scale=%.3f  viewport=%.0fx%.0f\n", (double)ui->scale, (double)ui->vw, (double)ui->vh);
    printf("CUI_WIN_TEXT=%d  AUTO_CENTER=%d  GL_LCD=%d\n",
#ifdef CUI_WIN_TEXT
           1,
#else
           0,
#endif
#if defined(CUI_WIN_TEXT) && CUI_WIN_TEXT_AUTO_CENTER
           1,
#else
           0,
#endif
#if defined(CUI_WIN_TEXT_GL_LCD) && CUI_WIN_TEXT_GL_LCD
           1);
#else
           0);
#endif
    printf("\n%-7s %5s %-6s %7s %7s %7s %7s %8s %8s\n",
           "role", "size", "text", "H", "fh", "ascent", "off", "err(A)", "A-B");
    printf("---------------------------------------------------------------------------\n");

    static const probe_case cases[] = {
        { "BODY",   CUI_FONT_BODY,   13.0f,  "消息" },
        { "MEDIUM", CUI_FONT_MEDIUM, 13.0f,  "消息" },
        { "BODY",   CUI_FONT_BODY,   10.5f,  "消息" },
        { "BODY",   CUI_FONT_BODY,   10.5f,  "助理" },
        { "MEDIUM", CUI_FONT_MEDIUM, 11.9f,  "1" },
        { "MEDIUM", CUI_FONT_MEDIUM, 11.9f,  "3" },
        { "MEDIUM", CUI_FONT_MEDIUM, 11.9f,  "99+" },
        { "MEDIUM", CUI_FONT_MEDIUM, 10.2f,  "1" },
    };
    for (int k = 0; k < (int)(sizeof cases / sizeof cases[0]); k++) {
        const probe_case *c = &cases[k];
        cui_text_metrics m = cui_measure_text(ui, c->font, c->size, c->text, -1);
        float fh  = cui__font_line_height(ui, c->font, c->size);
        float a   = cui__font_ascent(ui, c->font, c->size);
        float off = cui__text_center_offset(ui, c->font, c->size, c->text, -1);
        /* 写法 A 在 cy=0 时的行顶与基线 */
        float top_a = -m.height * 0.5f, base_a = top_a + a;
        /* 写法 B 在 cy=0 时的行顶与基线 */
        float top_b = -fh * 0.5f + off, base_b = top_b + a;
        printf("%-7s %5.1f %-6s %7.2f %7.2f %7.2f %7.3f %8.2f %8.2f\n",
               c->role, (double)c->size, c->text,
               (double)m.height, (double)fh, (double)a, (double)off,
               (double)(base_a - base_b), (double)(fh - m.height) * 0.5f);
    }
    cui_app_destroy(app);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* 启动                                                                      */
/* ------------------------------------------------------------------------ */

/**
 * @brief 读一个整型环境变量。
 *
 * @param name 变量名
 * @param def 未设置时的默认值
 * @return 解析出的值；为空或非法时返回默认值
 */
static int env_int(const char *name, int def) {
    const char *v = getenv(name);
    if (!v || !*v) return def;
    return atoi(v);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--selftest")) return run_selftest();
    if (argc > 1 && !strcmp(argv[1], "--dragtest")) return run_dragtest();
    if (argc > 1 && !strcmp(argv[1], "--bottomtest")) return run_bottomtest();
    if (argc > 1 && !strcmp(argv[1], "--metrics")) return run_metrics();

    /* ---- 启动参数 ---- */
    test_app t;
    memset(&t, 0, sizeof t);
    const char *mode = getenv("SIDENAV_MODE");
    t.mode = (mode && !strcmp(mode, "compact")) ? CUI_SIDENAV_COMPACT : CUI_SIDENAV_EXPANDED;
    t.last_mode = t.mode;
    t.sel = env_int("SIDENAV_SEL", 0);
    /* 分组标题与操作型条目都不是"页面"，不能当初始选中项 */
    if (t.sel < 0 || t.sel >= ENTRY_COUNT || g_entries[t.sel].kind != CUI_SIDENAV_ITEM)
        t.sel = 0;
    t.last_sel = t.sel;
    t.dark = env_int("SIDENAV_DARK", 0) != 0;
    g_switch_at = env_int("SIDENAV_SWITCH", 0);
    g_scroll_y = (float)env_int("SIDENAV_SCROLL", 0);
    g_wheel_at = env_int("SIDENAV_WHEEL", 0);
    g_hover_x = (float)env_int("SIDENAV_HOVER", 0);

    g_entries[0].badge = env_int("SIDENAV_BADGE", 1);
    if (env_int("SIDENAV_FULL", 0)) {
        /* 压测：每条都挂徽标，检查胶囊变宽时不会和文字打架 */
        for (int k = 0; k < ENTRY_COUNT; k++)
            if (g_entries[k].kind == CUI_SIDENAV_ITEM) g_entries[k].badge = 3 + k * 7;
    }
    log_push(&t, "启动：%s，选中 #%d",
             t.mode == CUI_SIDENAV_COMPACT ? "折叠" : "展开", t.sel);

    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "cui_sidenav 测试",
        .width = env_int("SIDENAV_WINW", 1040),
        .height = env_int("SIDENAV_WINH", 820),
        .min_width = 560,
        .min_height = 420,
        .theme = t.dark ? CUI_THEME_DARK : CUI_THEME_LIGHT,
        .accent = CUI_ACCENT_BLUE,
    });
    if (!app) {
        fprintf(stderr, "cui_app_create failed\n");
        return 1;
    }
    while (cui_app_frame(app)) {
        cui_ctx *ui = cui_app_ui(app);
        frame(ui, &t);
    }
    cui_app_destroy(app);
    return 0;
}
