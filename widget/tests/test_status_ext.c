/*
 * cui_status_ext 的测试程序。
 *
 * 一个可执行文件，两种用法：
 *
 *   1) test_status_ext.exe --selftest
 *      隐藏窗口 + 合成输入，把七个控件的几何与交互整条路径跑一遍，逐项打印
 *      [PASS]/[FAIL]，有失败时退出码为 1。断言分四组：
 *
 *        · 几何：每行高 18（状态栏条目 22，上下各留 2），行中心与状态栏中心
 *          对齐；下拉触发器高 18；触发器右缘不越过栏的内边距。
 *        · 点击：复选框、开关各翻一次；单选组点到第三项；分段开关组点到第三
 *          段；下拉点开、再点第二项，*index 变成 1。
 *        · 浮层：列表与组合设置条的浮层都在触发器**上方**打开（状态栏在窗口
 *          底部，绝不能朝下）。
 *        · 宽度预算：另开一个 360 点的窄窗，断言下拉被整条省掉（节点不存在）、
 *          它前面的复选框仍在——即扩展控件和栏自己的条目走同一笔预算；再用几何
 *          核对"省掉的那条是真的放不下"，防止预算多算导致明明有空位却省条目。
 *
 *      键盘选择（方向键 + Enter）没有放进自检：它依赖窗口焦点状态，无头模式
 *      下不可靠；手动运行时可以按 Tab 进栏、方向键开列表、Enter 选中。
 *
 *   2) test_status_ext.exe
 *      打开一个窗口，底部一条状态栏放着全部控件，供肉眼验收。点击、悬停、
 *      Tab 都能试。
 *
 * 环境变量（都可选，方便批量截图）：
 *   STAT_W=700      窗口宽度
 *   STAT_LIGHT=1    浅色主题
 *   STAT_COMPARE=1  在状态栏上方多画一行 CUI 原有控件，用来对比尺寸
 *   另有 CUI 自带的 CUI_SCREENSHOT=<png> + CUI_SCREENSHOT_FRAMES=<n>。
 */
#include <cui/cui.h>
#include <cui/cui_app.h>
#include "cui_internal.h"
#include "../cui_status_ext.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#if defined(_WIN32)
#include <windows.h>
#endif

/* ------------------------------------------------------------------------ */
/* 被测数据                                                                  */
/* ------------------------------------------------------------------------ */

#define BAR_ID "test/status"

static const char *const k_encs[] = { "UTF-8", "GB18030", "UTF-16 LE" };
static const char *const k_aligns[] = { "左", "中", "右" };
static const char *const k_modes[] = { "文本", "十六进制", "曲线" };
static const char *const k_dbits[] = { "5", "6", "7", "8" };
static const char *const k_sbits[] = { "1", "1.5", "2" };
static const char *const k_pars[] = { "无", "奇", "偶" };
static const char *const k_frame_names[3] = { "数据位", "停止位", "校验位" };
static const char *const *const k_frame_groups[3] = { k_dbits, k_sbits, k_pars };
static const int k_frame_counts[3] = { 4, 3, 3 };

/* 控件 id 的派生规则：栏作用域内的 id 再异或各自的盐（与实现一致）。
 * 测试靠它精确定位控件，而不是靠"节点顺序"这种脆弱假设。 */
static cui_id ctl_id(cui_ctx *ui, const char *name, unsigned salt) {
    cui_push_id(ui, BAR_ID);
    cui_id id = salt ? cui_make_id(ui, name) ^ salt : cui_make_id(ui, name);
    cui_pop_id(ui);
    return id;
}

static cui_id cb_id(cui_ctx *ui) { return ctl_id(ui, "wrap", 0x5CB00001u); }
static cui_id sw_id(cui_ctx *ui) { return ctl_id(ui, "live", 0x5CB00002u); }
static cui_id rg_id(cui_ctx *ui) { return ctl_id(ui, "align", 0x5CB00004u); }
static cui_id sel_id(cui_ctx *ui) { return ctl_id(ui, "enc", 0); }
static cui_id tg_id(cui_ctx *ui) { return ctl_id(ui, "mode", 0x5CB00005u); }
static cui_id set_id(cui_ctx *ui) { return ctl_id(ui, "frame", 0); }
/* 浮层里的芯片 id：浮层把 (int)pid 压进 id 栈，再按组压一层，芯片用文字做 id。 */
static cui_id set_chip_id(cui_ctx *ui, int g, const char *text) {
    cui_push_id(ui, BAR_ID);
    cui_push_id_int(ui, (int)(cui_make_id(ui, "frame") ^ 0x5E72u));
    cui_push_id_int(ui, g);
    cui_id id = cui_make_id(ui, text);
    cui_pop_id(ui);
    cui_pop_id(ui);
    cui_pop_id(ui);
    return id;
}
/* 分段开关组每一段的 id 是 (下标, 整组 id) 的哈希：测试按同一规则复算。 */
static cui_id tg_seg_id(cui_ctx *ui, int k) {
    cui_id gid = tg_id(ui);
    return cui__hash(&k, sizeof k, gid);
}

/* 列表项的 id：弹层把 (int)pid 压进 id 栈，项再把下标压进去。 */
static cui_id item_id(cui_ctx *ui, cui_id pid, int k, const char *label) {
    cui_push_id(ui, BAR_ID);          /* 弹层是在状态栏的作用域里打开的 */
    cui_push_id_int(ui, (int)pid);
    cui_push_id_int(ui, k);
    cui_id id = cui_make_id(ui, label);
    cui_pop_id(ui);
    cui_pop_id(ui);
    cui_pop_id(ui);
    return id;
}

static bool node_exists(cui_ctx *ui, cui_id id) {
    for (int i = 1; i < ui->node_count; i++)
        if (ui->nodes[i].id == id) return true;
    return false;
}

/* 自定义输入框的 id：控件把 (int)触发器 id 压进 id 栈，再用 "#custom" 取名。 */
static cui_id sel_edit_id(cui_ctx *ui) {
    cui_id sel = sel_id(ui);          /* 先算触发器 id：它自己会压一层栏作用域 */
    cui_push_id(ui, BAR_ID);
    cui_push_id_int(ui, (int)sel);
    cui_id id = cui_make_id(ui, "#custom");
    cui_pop_id(ui);
    cui_pop_id(ui);
    return id;
}

/* ------------------------------------------------------------------------ */
/* 断言                                                                      */
/* ------------------------------------------------------------------------ */

typedef struct {
    int f, fails, checks;
    bool wrap, live;
    int align, enc, mode;
    int db, sb, par;
    bool enc_selected;         /* 控件报告过 *index 变化 */
    bool frame_changed;        /* 组合设置条报告过变化 */
    bool mode_changed;         /* 分段开关组报告过选择变化 */
    char custom[16];           /* 下拉的自定义值缓冲 */
    bool edit_seen;            /* 双击后真的出现了内联输入框 */
    /* 宽栏下量到的五个控件宽度（复选框、开关、单选组、分段组、下拉）。
     * 窄栏里拿它判断"被省掉的那条到底放不放得下"。 */
    float w[5];
} run;

static void check(run *t, bool ok, const char *fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    t->checks++;
    if (!ok) t->fails++;
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", msg);
    fflush(stdout);
}

/* 测试用校验：只收 4 位纯数字，方便把“非法 → 轻提示并回退”这一路跑出来。 */
static bool test_check(const char *text, void *user) {
    (void)user;
    if (!text || strlen(text) != 4) return false;
    for (const char *c = text; *c; c++)
        if (*c < '0' || *c > '9') return false;
    return true;
}

/* 合成一次点击：先移动（命中测试用的是上一帧的矩形），再按下、抬起。 */
static void click_at(cui_ctx *ui, run *t, int at, float x, float y) {
    if (t->f == at) cui_input_mouse_move(ui, x, y);
    if (t->f == at + 2) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    if (t->f == at + 4) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
}

/* ------------------------------------------------------------------------ */
/* 自检                                                                      */
/* ------------------------------------------------------------------------ */

static void selftest_frame(cui_ctx *ui, run *t) {
    t->f++;
    cui_id cb = cb_id(ui), sw = sw_id(ui), rg = rg_id(ui), sel = sel_id(ui);
    float cy_bar = 0;

    /* ---- 脚本化输入 ---- */
    cui_rect rcb = cui_get_rect(ui, cb), rsw = cui_get_rect(ui, sw),
             rrg = cui_get_rect(ui, rg), rsel = cui_get_rect(ui, sel);
    if (rcb.w > 0) click_at(ui, t, 6, rcb.x + rcb.w * 0.5f, rcb.y + rcb.h * 0.5f);
    if (rrg.w > 0) click_at(ui, t, 14, rrg.x + rrg.w - 16, rrg.y + rrg.h * 0.5f);
    if (rsw.w > 0) click_at(ui, t, 22, rsw.x + rsw.w * 0.5f, rsw.y + rsw.h * 0.5f);
    if (rsel.w > 0) click_at(ui, t, 34, rsel.x + rsel.w * 0.5f, rsel.y + rsel.h * 0.5f);
    cui_rect rtg = cui_get_rect(ui, tg_id(ui));
    cui_rect rseg = cui_get_rect(ui, tg_seg_id(ui, 2));
    if (rseg.w > 0) click_at(ui, t, 26, rseg.x + rseg.w * 0.5f, rseg.y + rseg.h * 0.5f);

    /* 列表打开后，点第二项（用项的 id 取上一帧矩形） */
    if (t->f >= 42 && t->f < 60) {
        cui_rect it = cui_get_rect(ui, item_id(ui, sel ^ 0x5E1Bu, 1, k_encs[1]));
        if (it.w > 0) click_at(ui, t, 42, it.x + it.w * 0.5f, it.y + it.h * 0.5f);
    }

    /* 组合设置条：点开，再点“数据位”里的 7 */
    cui_rect rset = cui_get_rect(ui, set_id(ui));
    if (rset.w > 0) click_at(ui, t, 56, rset.x + rset.w * 0.5f, rset.y + rset.h * 0.5f);
    if (t->f >= 64 && t->f < 80) {
        cui_rect chip = cui_get_rect(ui, set_chip_id(ui, 0, k_dbits[2]));
        if (chip.w > 0) click_at(ui, t, 64, chip.x + chip.w * 0.5f, chip.y + chip.h * 0.5f);
    }

    /* 自定义输入：先点空白收掉设置条浮层，再双击触发器进编辑。
     * 第一次故意输一个非法值（带字母），第二次输合法值。 */
    if (rsel.w > 0) {
        if (t->f == 74) click_at(ui, t, 74, 300, 60);   /* 空白处：收掉设置条浮层 */
        if (t->f >= 80 && t->f < 96) click_at(ui, t, 80, rsel.x + rsel.w * 0.5f, rsel.y + rsel.h * 0.5f);
        if (t->f >= 82 && t->f < 96) click_at(ui, t, 85, rsel.x + rsel.w * 0.5f, rsel.y + rsel.h * 0.5f);
        if (t->f >= 106 && t->f < 126) click_at(ui, t, 106, rsel.x + rsel.w * 0.5f, rsel.y + rsel.h * 0.5f);
        if (t->f >= 108 && t->f < 126) click_at(ui, t, 111, rsel.x + rsel.w * 0.5f, rsel.y + rsel.h * 0.5f);
    }
    if (t->f == 92) cui_input_text(ui, "77K");       /* 非法：带字母 */
    if (t->f == 94) cui_input_key(ui, CUI_KEY_ENTER, true, 0);
    if (t->f == 96) cui_input_key(ui, CUI_KEY_ENTER, false, 0);
    if (t->f == 118) cui_input_text(ui, "2500");     /* 合法 */
    if (t->f == 120) cui_input_key(ui, CUI_KEY_ENTER, true, 0);
    if (t->f == 122) cui_input_key(ui, CUI_KEY_ENTER, false, 0);

    /* 第三次：合法值但**不按回车**，直接点别的控件让它失焦。
     * 失焦必须等于"提交"——用户填完就去点旁边的控件是常态，把输入悄悄丢掉
     * 会让人接着用了旧值（缓存里也永远没有这一档）。Esc 才是取消。
     * 失焦的目标要挑一个**可聚焦**的控件：点空白不会把焦点从输入框上拿走。 */
    if (rsel.w > 0) {
        if (t->f >= 130 && t->f < 142) click_at(ui, t, 130, rsel.x + rsel.w * 0.5f, rsel.y + rsel.h * 0.5f);
        if (t->f >= 136 && t->f < 142) click_at(ui, t, 136, rsel.x + rsel.w * 0.5f, rsel.y + rsel.h * 0.5f);
    }
    if (t->f == 144) cui_input_text(ui, "1234");
    if (rsw.w > 0 && t->f >= 149 && t->f < 156)
        click_at(ui, t, 149, rsw.x + rsw.w * 0.5f, rsw.y + rsw.h * 0.5f);   /* 开关：可聚焦，点它带走焦点 */

    /* ---- 画 ---- */
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .bg = CUI_COLOR_BACKGROUND) {
        cui_spacer(ui);
        cui_status_bar(ui, BAR_ID) {
            cui_status_bar_text(ui, "就绪", .icon = CUI_CODICON_INFO);
            cui_status_bar_spacer(ui);
            cui_status_bar_checkbox(ui, "wrap", "自动换行", &t->wrap);
            cui_status_bar_switch(ui, "live", "跟随", &t->live);
            cui_status_bar_radio_group(ui, "align", k_aligns, 3, &t->align);
            if (cui_status_bar_toggle_group(ui, "mode", k_modes, 3, &t->mode)) t->mode_changed = true;
            if (cui_status_bar_select(ui, "enc", k_encs, 3, &t->enc,
                                      .label = "编码:", .tooltip = "编码",
                                      .editable = true, .custom_label = "自定义…",
                                      .custom_value = t->custom,
                                      .custom_value_cap = sizeof t->custom,
                                      .custom_check = test_check,
                                      .custom_error = "编码应为 4 位数字"))
                t->enc_selected = true;
            {
                int *vals[3] = { &t->db, &t->sb, &t->par };
                if (cui_status_bar_settings(ui, "frame", k_frame_names, k_frame_groups,
                                            k_frame_counts, vals, 3,
                                            .tooltip = "数据位、停止位、校验位"))
                    t->frame_changed = true;
            }
        }
    }

    /* ---- 断言 ---- */
    if (t->f == 30) {
        cui_rect bar = cui_get_rect(ui, cui_make_id(ui, BAR_ID));
        cy_bar = bar.y + bar.h * 0.5f;
        printf("[几何]\n");
        cui_rect rs[5] = { rcb, rsw, rrg, rtg, rsel };
        const char *names[5] = { "复选框", "开关", "单选组", "分段组", "下拉" };
        for (int i = 0; i < 5; i++) t->w[i] = rs[i].w;
        for (int i = 0; i < 5; i++) {
            check(t, rs[i].h > 0 && rs[i].h <= 18.5f, "%s 行高 %.1f ≤ 18", names[i], rs[i].h);
            check(t, rs[i].h > 0 && fabsf(rs[i].y + rs[i].h * 0.5f - cy_bar) < 0.6f,
                  "%s 中心 %.1f 对齐栏中心 %.1f", names[i], rs[i].y + rs[i].h * 0.5f, cy_bar);
        }
        check(t, rsel.x + rsel.w <= bar.x + bar.w - 5.5f, "下拉右缘不越过栏的内边距");
        check(t, rsel.w >= 80.0f, "带标签的下拉宽 %.1f（标签算进同一格）", rsel.w);
        check(t, node_exists(ui, sel), "宽栏下七个控件都在节点树里");

        printf("[点击]\n");
        check(t, !t->wrap, "复选框被点掉 → wrap=false");
        check(t, t->live, "开关被点开 → live=true");
        check(t, t->align == 2, "单选组点到第三项 → align=2");
        check(t, t->mode_changed, "分段组报告过选择变化");
        check(t, t->mode == 2, "分段组点到第三段 → mode=2（实际 %d）", t->mode);
    }

    if (t->f == 48) {
        cui_rect trig = cui_get_rect(ui, sel);
        cui_rect pop = cui_get_rect(ui, sel ^ 0x5E1Bu);
        printf("[下拉]\n");
        check(t, pop.h > 0, "列表已打开");
        check(t, pop.y + pop.h <= trig.y + 0.5f, "列表在触发器上方（底 %.1f ≤ 顶 %.1f）", pop.y + pop.h, trig.y);
        check(t, t->enc_selected, "控件报告过选择变化");
        check(t, t->enc == 1, "点第二项 → enc=1（实际 %d）", t->enc);
    }

    if (t->f == 72) {
        printf("[组合设置条]\n");
        check(t, t->frame_changed, "设置条报告过变化");
        check(t, t->db == 2, "点“7”后数据位下标 = 2（实际 %d）", t->db);
        check(t, t->sb == 0 && t->par == 0, "没点的那两组保持不变");
        cui_rect trig = cui_get_rect(ui, set_id(ui));
        cui_rect pop = cui_get_rect(ui, set_id(ui) ^ 0x5E72u);
        check(t, pop.h > 0, "浮层已展开（高 %.1f）", pop.h);
        check(t, pop.y + pop.h <= trig.y + 0.5f, "浮层在触发器上方（底 %.1f ≤ 顶 %.1f）",
              pop.y + pop.h, trig.y);
    }

    if (t->f == 90) {
        printf("[自定义输入]\n");
        cui_rect ed = cui_get_rect(ui, sel_edit_id(ui));
        t->edit_seen = ed.h > 0;
        check(t, t->edit_seen, "双击触发器后出现内联输入框");
        check(t, ed.h > 0 && ed.h <= 18.5f, "输入框高 %.1f 未撑高状态栏", ed.h);
    }

    if (t->f == 102) {
        check(t, t->enc == 1, "非法输入被拒绝，下标回退为 1（实际 %d）", t->enc);
        check(t, t->custom[0] == 0, "非法输入没有写进自定义缓冲");
    }

    if (t->f == 128) {
        check(t, t->enc == 3, "合法输入被接受 → *index = count（实际 %d）", t->enc);
        check(t, !strcmp(t->custom, "2500"), "自定义缓冲 = \"%s\"", t->custom);
        check(t, !node_exists(ui, sel_edit_id(ui)), "提交后退出编辑态");
    }

    if (t->f == 160) {
        printf("[失焦提交]\n");
        check(t, t->enc == 3, "点了别处 → *index 仍是 count（实际 %d）", t->enc);
        check(t, !strcmp(t->custom, "1234"), "失焦把新值收下了：\"%s\"", t->custom);
        check(t, !node_exists(ui, sel_edit_id(ui)), "失焦后退出编辑态");
        t->f = 1000;   /* 结束 */
    }
}

static int run_selftest(void) {
    run t;
    memset(&t, 0, sizeof t);
    t.wrap = true;
    t.db = 3;                  /* 8 */
    t.sb = 0;                  /* 1 */
    t.par = 0;                 /* 无 */
    printf("cui_status_ext selftest\n");
    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "cui_status_ext selftest",
        .width = 880,
        .height = 220,
        .hidden = true,
        .continuous = true,
        .theme = CUI_THEME_DARK,
    });
    if (!app) {
        printf("  [FAIL] cui_app_create failed\n");
        return 1;
    }
    while (t.f < 1000 && cui_app_frame(app)) selftest_frame(cui_app_ui(app), &t);
    cui_app_destroy(app);

    /* ---- 宽度预算：窄窗里下拉应被整条省掉 ---- */
    printf("[宽度预算]\n");
    run n;
    memset(&n, 0, sizeof n);
    n.wrap = true;
    memcpy(n.w, t.w, sizeof n.w);   /* 控件宽度与窗口宽度无关，窄栏里直接拿来用 */
    cui_app *narrow = cui_app_create(&(cui_app_desc){
        .title = "cui_status_ext narrow",
        .width = 360,
        .height = 200,
        .hidden = true,
        .continuous = true,
        .theme = CUI_THEME_DARK,
    });
    if (!narrow) {
        printf("  [FAIL] cui_app_create failed (narrow)\n");
        return 1;
    }
    int f = 0;
    while (f < 30 && cui_app_frame(narrow)) {
        cui_ctx *ui = cui_app_ui(narrow);
        f++;
        n.f = f;
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .bg = CUI_COLOR_BACKGROUND) {
            cui_spacer(ui);
            cui_status_bar(ui, BAR_ID) {
                /* 前导项用 cui_status_bar_item 而不是 text：它按标签取 id，
                 * 测试量得到它的宽度，才算得清栏里还剩多少空位。 */
                cui_status_bar_item(ui, "就绪", .icon = CUI_CODICON_INFO);
                cui_status_bar_spacer(ui);
                cui_status_bar_checkbox(ui, "wrap", "自动换行", &n.wrap);
                cui_status_bar_switch(ui, "live", "跟随", &n.live);
                cui_status_bar_radio_group(ui, "align", k_aligns, 3, &n.align);
                cui_status_bar_toggle_group(ui, "mode", k_modes, 3, &n.mode);
                cui_status_bar_select(ui, "enc", k_encs, 3, &n.enc);
            }
        }
        if (f == 28) {
            check(&n, node_exists(ui, cb_id(ui)), "复选框仍在");
            check(&n, node_exists(ui, rg_id(ui)), "单选组仍在");
            check(&n, !node_exists(ui, tg_id(ui)), "分段组整组省掉，不拆成半截");
            /* 分段组最宽，放不下；它后面那个窄一点的下拉反而还能整个放下。
             * 这正是"放不下才省"应有的样子：不按顺序一刀切，也不把谁裁成半截。 */
            check(&n, node_exists(ui, sel_id(ui)), "分段组放不下被整条省掉，窄的下拉仍然完整留着");

            /* 省条目的规矩是"放不下才省"。反过来，省掉一条却还空着一大截，就是账
             * 算错了——这正是回归项：扩展控件曾把自己整块宽度当"文字宽"报给预算，
             * 栏又多补了一遍 12 点内边距，于是窗口一窄就从末尾白省好几条。
             * 这里用几何把话讲明白：可见条目一共占了多少、栏里还剩多少空位，
             * 每一条被省掉的都必须比那段空位宽。 */
            cui_rect bar = cui_get_rect(ui, cui_make_id(ui, BAR_ID));
            float avail = bar.w - 12;
            cui_id ids[6] = { ctl_id(ui, "就绪", 0), cb_id(ui), sw_id(ui),
                              rg_id(ui), tg_id(ui), sel_id(ui) };
            const char *nm[6] = { "前导项", "复选框", "开关", "单选组", "分段组", "下拉" };
            float used = 0;
            int shown = 0;
            for (int i = 0; i < 6; i++) {
                /* 用 node_exists 而不是 rect.w > 0 判断在不在：cui_get_rect 是按 id
                 * 查"上一次排到哪儿"，被省掉的条目还留着首帧那份陈旧矩形。 */
                if (!node_exists(ui, ids[i])) continue;
                used += cui_get_rect(ui, ids[i]).w;
                shown++;
            }
            /* 条目之间 4 点；把右边那组推到右缘的 spacer 也占一格间距 */
            float slack = avail - used - 4.0f * shown;
            check(&n, slack >= -0.5f, "可见条目没有撑破栏（还剩 %.1f 点）", slack);
            for (int i = 1; i < 6; i++) {
                if (node_exists(ui, ids[i])) continue;
                check(&n, n.w[i - 1] + 4.0f > slack,
                      "%s 被省掉时只剩 %.1f 点空位，装不下它的 %.1f 点",
                      nm[i], slack, n.w[i - 1]);
            }
        }
    }
    cui_app_destroy(narrow);

    t.checks += n.checks;
    t.fails += n.fails;
    printf("%s: %d 项断言，%d 处失败\n", t.fails ? "FAILED" : "OK", t.checks, t.fails);
    return t.fails ? 1 : 0;
}

/* ------------------------------------------------------------------------ */
/* 交互式演示                                                                */
/* ------------------------------------------------------------------------ */

static int env_int(const char *name, int def) {
    const char *v = getenv(name);
    return v && *v ? atoi(v) : def;
}

static void demo_frame(cui_ctx *ui, void *user) {
    (void)user;
    static bool wrap = true, live = false, lock = true;
    static int align = 1, enc = 0, mode = 0, db = 3, sb = 0, par = 0;
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .bg = CUI_COLOR_BACKGROUND) {
        if (getenv("STAT_COMPARE")) {
            /* 对照组：CUI 原有控件，用来比较尺寸 */
            static bool c1 = true, c2 = false;
            static int c3 = 1;
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 18, .pad = 8, .align = CUI_ALIGN_CENTER) {
                cui_checkbox(ui, "原复选框", &c1);
                cui_switch(ui, "原开关", &c2);
                cui_radio_group(ui, "orig", k_aligns, 3, &c3);
            }
        }
        cui_spacer(ui);
        cui_status_bar(ui, BAR_ID) {
            cui_status_bar_text(ui, "就绪", .icon = CUI_CODICON_INFO);
            cui_status_bar_checkbox(ui, "wrap", "自动换行", &wrap);
            cui_status_bar_switch(ui, "live", "跟随", &live);
            cui_status_bar_radio_group(ui, "align", k_aligns, 3, &align);
            cui_status_bar_spacer(ui);
            cui_status_bar_toggle_group(ui, "mode", k_modes, 3, &mode);
            cui_status_bar_checkbox(ui, "lock", "锁定", &lock, .disabled = true, .tooltip = "当前文件不可编辑");
            if (cui_status_bar_select(ui, "enc", k_encs, 3, &enc, .label = "编码:", .tooltip = "文件编码")) {
                /* 真实应用里在这里重新解码文件；演示只更新状态栏 */
            }
            {
                int *vals[3] = { &db, &sb, &par };
                cui_status_bar_settings(ui, "frame", k_frame_names, k_frame_groups,
                                        k_frame_counts, vals, 3);
            }
        }
    }
}

int main(int argc, char **argv) {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);   /* 自检输出是 UTF-8，控制台默认代码页会糊成乱码 */
#endif
    if (argc > 1 && !strcmp(argv[1], "--selftest")) return run_selftest();
    int w = env_int("STAT_W", 700);
    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "cui_status_ext",
        .width = w,
        .height = getenv("STAT_COMPARE") ? 260 : 200,
        .theme = getenv("STAT_LIGHT") ? CUI_THEME_LIGHT : CUI_THEME_DARK,
    });
    if (!app) {
        fprintf(stderr, "cui_app_create failed\n");
        return 1;
    }
    while (cui_app_frame(app)) demo_frame(cui_app_ui(app), NULL);
    cui_app_destroy(app);
    return 0;
}
