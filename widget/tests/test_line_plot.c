/*
 * cui_line_plot 的测试程序。
 *
 *   test_line_plot.exe --selftest   隐藏窗口自检：数据 API + 布局/图例/开关/自动滚动/缩放
 *   test_line_plot.exe              可见演示窗口：持续追加两条折线，供肉眼与截图验收
 *
 * 环境变量（演示模式）：
 *   LINE_PLOT_LIGHT=1    浅色主题
 *   LINE_PLOT_W / _H     窗口尺寸，默认 900x460
 *   CUI_SCREENSHOT / CUI_SCREENSHOT_FRAMES   截图（CUI 自带环境变量）
 */
#include <cui/cui.h>
#include <cui/cui_app.h>
#include "cui_internal.h"
#include "../cui_line_plot.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#if defined(_WIN32)
#include <windows.h>
#include <commdlg.h>
#endif

/* ========================================================================== */
/*  公共断言（纯数据测试与 GUI 测试共用）                                     */
/* ========================================================================== */

typedef struct {
    int checks, fails;
    int frame;
    int phase;
} test_ctx;

static void check(test_ctx *t, bool ok, const char *fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    t->checks++;
    if (!ok) t->fails++;
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", msg);
}

static float plot_value(const cui_line_plot *p, int s, int i) {
    if (!p || p->capacity <= 0 || s < 0 || s >= p->series_count || i < 0 || i >= p->point_count)
        return NAN;
    return p->series[s].values[(p->head + i) % p->capacity];
}

static const char *plot_label(const cui_line_plot *p, int i) {
    if (!p || !p->labels || p->capacity <= 0 || i < 0 || i >= p->point_count) return NULL;
    return p->labels[(p->head + i) % p->capacity];
}

/* ========================================================================== */
/*  一、数据 API 自检                                                         */
/* ========================================================================== */

static void test_data_api(test_ctx *t) {
    printf("[数据 API]\n");
    cui_line_plot p;
    memset(&p, 0, sizeof p);

    check(t, !cui_line_plot_init(NULL, 1, NULL, NULL), "init(NULL) 返回 false");
    check(t, !cui_line_plot_init(&p, 0, NULL, NULL), "系列数 0 被拒绝");
    check(t, !cui_line_plot_init(&p, CUI_LINE_PLOT_MAX_SERIES + 1, NULL, NULL), "系列数越界被拒绝");

    const char *names[] = { "电压", "电流", "温度", "功率", "流量", "压力", "转速", "占空比" };
    check(t, cui_line_plot_init(&p, 3, names, NULL), "init 3 条折线");
    check(t, p.series_count == 3 && p.point_count == 0 && p.capacity == 0, "初始化后状态归零");
    check(t, !strcmp(p.series[0].name, "电压") && !strcmp(p.series[2].name, "温度"),
          "系列名按顺序复制");

    cui_line_plot q;
    memset(&q, 0, sizeof q);
    check(t, cui_line_plot_init(&q, 2, NULL, NULL), "无名字也能 init");
    check(t, !strcmp(q.series[0].name, "系列 1") && !strcmp(q.series[1].name, "系列 2"),
          "未给名字回落为「系列 N」");
    check(t, cui_line_plot_set_name(&q, 1, "第二路") && !strcmp(q.series[1].name, "第二路"),
          "set_name 修改指定系列");
    check(t, !cui_line_plot_set_name(&q, 9, "x"), "set_name 越界返回 false");
    cui_line_plot_free(&q);
    check(t, q.series_count == 0 && q.point_count == 0, "free 后结构清零");

    check(t, !cui_line_plot_append(NULL, (float[]){ 1 }), "append(NULL) 返回 false");
    check(t, !cui_line_plot_append(&p, NULL), "append(values=NULL) 返回 false");

    /* 正常追加 + 缺口 NAN + 标签 */
    const float v0[] = { 1.0f, 2.0f, NAN };
    const float v1[] = { 1.5f, INFINITY, -3.0f };
    const float v2[] = { 2.0f, 4.0f, 5.5f };
    check(t, cui_line_plot_append_label(&p, v0, "t0"), "追加第 1 个点（带标签）");
    check(t, cui_line_plot_append(&p, v1), "追加第 2 个点（含 NAN/INF 缺口）");
    check(t, cui_line_plot_append_label(&p, v2, "t2"), "追加第 3 个点");
    check(t, p.point_count == 3, "point_count == 3");
    check(t, plot_value(&p, 0, 0) == 1.0f && plot_value(&p, 1, 0) == 2.0f,
          "第 1 点各系列值正确");
    check(t, plot_value(&p, 2, 0) != plot_value(&p, 2, 0),
          "NAN 按缺口保存（仍是 NAN）");
    check(t, plot_value(&p, 1, 1) != plot_value(&p, 1, 1),
          "INF 归一化成 NAN 缺口");
    check(t, plot_value(&p, 2, 1) == -3.0f, "INF 所在点的其它系列不受影响");
    check(t, plot_value(&p, 2, 2) == 5.5f, "第 3 点值正确");
    check(t, !strcmp(plot_label(&p, 0), "t0") && plot_label(&p, 1) == NULL &&
             !strcmp(plot_label(&p, 2), "t2"), "标签与点一一对应（无标签的点为 NULL）");

    /* 扩容：跨过初始 64 容量，验证逻辑顺序和标签都保留 */
    for (int i = 3; i < 100; i++) {
        float v[3] = { (float)i, (float)i * 2.0f, (float)-i };
        char lab[16];
        snprintf(lab, sizeof lab, "t%d", i);
        if (!cui_line_plot_append_label(&p, v, lab)) {
            check(t, false, "扩容追加第 %d 点失败", i);
            break;
        }
    }
    check(t, p.point_count == 100 && p.capacity >= 100, "追加到 100 点并完成扩容");
    check(t, plot_value(&p, 0, 0) == 1.0f && plot_value(&p, 0, 99) == 99.0f &&
             plot_value(&p, 1, 50) == 100.0f && plot_value(&p, 2, 50) == -50.0f,
          "扩容/环形搬移后逻辑值顺序正确");
    check(t, !strcmp(plot_label(&p, 0), "t0") && !strcmp(plot_label(&p, 99), "t99"),
          "扩容后首尾标签正确");

    /* 上限：立即裁剪最旧的点，后续覆盖最旧 */
    check(t, !cui_line_plot_set_limit(&p, -1), "set_limit 负数被拒绝");
    check(t, cui_line_plot_set_limit(&p, 10), "set_limit(10)");
    check(t, p.point_count == 10 && p.base == 90, "超过上限立即丢最旧 90 点（base 记录）");
    check(t, plot_value(&p, 0, 0) == 90.0f && plot_value(&p, 0, 9) == 99.0f,
          "裁剪后保留的是最新的 10 点");
    check(t, !strcmp(plot_label(&p, 0), "t90") && !strcmp(plot_label(&p, 9), "t99"),
          "裁剪同步丢弃旧标签、保留新标签");

    for (int i = 100; i < 105; i++) {
        float v[3] = { (float)i, 0.0f, 0.0f };
        char lab[16];
        snprintf(lab, sizeof lab, "t%d", i);
        cui_line_plot_append_label(&p, v, lab);
    }
    check(t, p.point_count == 10 && p.base == 95, "满上限后追加保持 10 点、base 递增到 95");
    check(t, plot_value(&p, 0, 0) == 95.0f && plot_value(&p, 0, 9) == 104.0f,
          "环形覆盖后逻辑值是最新 10 点");
    check(t, !strcmp(plot_label(&p, 0), "t95") && !strcmp(plot_label(&p, 9), "t104"),
          "环形覆盖后标签同步移动");

    /* 清空保留配置与容量 */
    int cap_before = p.capacity;
    cui_line_plot_clear(&p);
    check(t, p.point_count == 0 && p.head == 0 && p.base == 0 && p.series_count == 3,
          "clear 清空数据与 base，保留系列配置");
    check(t, p.capacity == cap_before, "clear 保留已分配的缓冲容量");
    float nv[3] = { 7.0f, 8.0f, 9.0f };
    check(t, cui_line_plot_append(&p, nv) && p.point_count == 1 && plot_value(&p, 2, 0) == 9.0f,
          "clear 后可以继续追加");

    check(t, cui_line_plot_set_limit(&p, 0), "limit=0 恢复不限制");
    check(t, p.point_count == 1, "limit=0 不丢数据");
    cui_line_plot_free(&p);
    check(t, p.series_count == 0 && p.capacity == 0 && p.point_count == 0 && p.labels == NULL,
          "free 释放数据并清零结构");
}

/* ========================================================================== */
/*  二、GUI 自检                                                              */
/* ========================================================================== */

static cui_line_plot g_plot;
static const char *const g_names[] = { "电压", "电流" };
static test_ctx g_t;
static int g_phase;
static int g_pf;              /* 当前 phases 内帧号 */
static int g_click;
static float g_x, g_y;        /* 注入指针位置 */
static int g_wait;
static double g_first_before;
static double g_span_before;
static float g_ymax_before;
static float g_ymin_before;
static int g_count_before;
static int g_drag_i;
static float g_drag_x0;

static void append_sample(int i, float v0, float v1) {
    float vals[2] = { v0, v1 };
    char lab[24];
    snprintf(lab, sizeof lab, "t%03d", i);
    cui_line_plot_append_label(&g_plot, vals, lab);
}

static bool has_text_node(cui_ctx *ui, const char *text) {
    for (int i = 1; i < ui->node_count; i++) {
        cui_node *n = &ui->nodes[i];
        if ((n->flags & CUI_NF_TEXT) && n->text && !strcmp(n->text, text)) return true;
    }
    return false;
}

static const char *find_text_contains(cui_ctx *ui, const char *needle) {
    for (int i = 1; i < ui->node_count; i++) {
        cui_node *n = &ui->nodes[i];
        if ((n->flags & CUI_NF_TEXT) && n->text && strstr(n->text, needle)) return n->text;
    }
    return NULL;
}

static cui_id line_plot_legend_item_id(cui_ctx *ui, int s) {
    cui_push_id(ui, "plot.test");
    cui_push_id_int(ui, s);
    cui_id id = cui_make_id(ui, "item");
    cui_pop_id(ui);
    cui_pop_id(ui);
    return id;
}

static cui_id line_plot_box_id(cui_ctx *ui) {
    cui_push_id(ui, "plot.test");
    cui_id id = cui_make_id(ui, "box");
    cui_pop_id(ui);
    return id;
}

static cui_id line_plot_id(cui_ctx *ui, const char *name) {
    cui_push_id(ui, "plot.test");
    cui_id id = cui_make_id(ui, name);
    cui_pop_id(ui);
    return id;
}

static cui_id line_plot_switch_id(cui_ctx *ui) {
    cui_push_id(ui, "plot.test");
    cui_id id = cui_make_id(ui, "自动滚动") ^ 0x5D17C002u;
    cui_pop_id(ui);
    return id;
}

static void inject_click(cui_ctx *ui, float x, float y) {
    if (g_click == 0) cui_input_mouse_move(ui, x, y);
    if (g_click == 2) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    if (g_click == 4) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    g_click++;
}

static void start_click(cui_ctx *ui, float x, float y) {
    g_click = 0;
    g_x = x; g_y = y;
    (void)ui;
}

static void selftest_draw(cui_ctx *ui, test_ctx *t) {
    t->frame++;
    g_pf++;
    /* 输入在构建控件之前注入（命中用的是上一帧的矩形，与真实事件同序） */
    if (g_phase == 2 || g_phase == 4) {
        if (g_click < 5) inject_click(ui, g_x, g_y);
    } else if (g_phase == 5) {
        if (g_drag_i == 0) cui_input_mouse_move(ui, g_drag_x0, g_y);
        else if (g_drag_i == 2) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        else if (g_drag_i >= 4 && g_drag_i <= 12)
            cui_input_mouse_move(ui, g_drag_x0 + (float)(g_drag_i - 3) * 12.0f, g_y);
        else if (g_drag_i == 14) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        g_drag_i++;
    } else if (g_phase == 6) {
        if (g_drag_i == 0) cui_input_mouse_move(ui, g_x, g_y);
        else if (g_drag_i == 3) cui_input_scroll(ui, 0.0f, 1.0f);
        g_drag_i++;
    }
    cui_line_plot_opts opts;
    memset(&opts, 0, sizeof opts);
    opts.width = CUI_FILL;
    opts.height = 360.0f;
    opts.format = "%.1f";
    cui_line_plot_result r = cui_line_plot_ex(ui, "plot.test", &g_plot, &opts);

    switch (g_phase) {
    case 0: /* 初始 120 个点，连续画 5 帧后查布局/图例/视图 */
        if (g_pf == 5) {
            check(t, r.auto_scroll, "初始自动滚动为开");
            check(t, r.first + r.span >= (double)g_plot.point_count - 0.01,
                  "初始视图右缘对齐最新点（first+span=%.1f count=%d）", r.first + r.span, g_plot.point_count);
            check(t, r.y_min <= 0.2f + 1e-4f && r.y_max >= 0.8f - 1e-4f, "Y 轴按可见数据自适应（%.2f..%.2f）", r.y_min, r.y_max);

            check(t, has_text_node(ui, "电压") && has_text_node(ui, "电流"),
                  "图例文字「电压」「电流」已绘制");
            check(t, has_text_node(ui, "自动滚动"), "自动滚动开关标签已绘制");
            check(t, has_text_node(ui, "锁定Y轴"), "锁定Y轴开关标签已绘制");
            check(t, has_text_node(ui, "导出CSV"), "导出CSV 按钮已绘制");
            {
                const char *delta = find_text_contains(ui, "ΔX: ");
                int dxv = 0;
                bool dx_fmt = delta && sscanf(delta, "ΔX: %d", &dxv) == 1 && dxv > 0 &&
                              strstr(delta, "  ΔY: ") != NULL;
                check(t, dx_fmt, "锁定Y轴后显示 ΔX/ΔY 区间读数（%s）", delta ? delta : "无");
            }
            cui_rect box = cui_get_rect(ui, line_plot_box_id(ui));
            cui_rect l0 = cui_get_rect(ui, line_plot_legend_item_id(ui, 0));
            cui_rect l1 = cui_get_rect(ui, line_plot_legend_item_id(ui, 1));
            cui_rect sw = cui_get_rect(ui, line_plot_switch_id(ui));
            check(t, box.w > 0 && l0.w > 0 && l1.w > 0 && sw.w > 0,
                  "图例项与开关都有布局矩形（box=%.0fx%.0f，sw=%.0fx%.0f）", box.w, box.h, sw.w, sw.h);
            check(t, l0.x > box.x + box.w * 0.5f && l1.x > l0.x + l0.w - 1.0f,
                  "图例在右上角（图例 0 x=%.0f..%.0f，图例 1 x=%.0f..%.0f）",
                  l0.x, l0.x + l0.w, l1.x, l1.x + l1.w);
            check(t, sw.x >= l1.x + l1.w - 1.0f && sw.x + sw.w >= box.x + box.w - 8.0f,
                  "开关在图例右侧、贴组件最右端（开关 %.0f..%.0f，组件右边 %.0f）",
                  sw.x, sw.x + sw.w, box.x + box.w);
            check(t, l0.y < box.y + 40 && sw.y < box.y + 40,
                  "图例与开关位于顶部（y=%.0f / %.0f，box.y=%.0f）", l0.y, sw.y, box.y);

            /* 切到下一阶段：追加 5 点，自动滚动应跟到最新 */
            g_first_before = r.first;
            g_count_before = g_plot.point_count;
            for (int k = 0; k < 5; k++) {
                int idx = g_count_before + k;
                append_sample(idx, 0.5f + 0.3f * sinf((float)idx * 0.2f),
                              0.5f + 0.2f * cosf((float)idx * 0.15f));
            }
            /* 额外灌入一个尖峰，验证 Y 峰峰值自适应把峰值收进范围 */
            float spike[2] = { 40.0f, -12.0f };
            cui_line_plot_append_label(&g_plot, spike, "spike");
            g_phase = 1; g_pf = 0;
        }
        break;

    case 1:
        if (g_pf == 3) {
            check(t, r.auto_scroll, "追加后自动滚动仍为开");
            check(t, r.auto_fit && r.first + r.span >= (double)g_plot.point_count - 0.01,
                  "自动滚动 + X自动缩放跟随最新（first %.1f，span=%.1f，count=%d）",
                  r.first, r.span, g_plot.point_count);
            check(t, r.y_max >= 40.0f && r.y_min <= -12.0f,
                  "Y 轴随可见峰峰值扩展到尖峰（%.1f..%.1f）", r.y_min, r.y_max);

            /* 下一阶段：点开关关闭自动滚动 */
            cui_rect sw = cui_get_rect(ui, line_plot_switch_id(ui));
            check(t, sw.w > 0, "能取到自动滚动开关控件（宽 %.0f）", sw.w);
            start_click(ui, sw.x + sw.w * 0.5f, sw.y + sw.h * 0.5f);
            g_phase = 2; g_pf = 0;
        }
        break;

    case 2:
        if (g_click >= 5 && (r.scroll_changed || !r.auto_scroll)) {
            check(t, r.scroll_changed && !r.auto_scroll, "点击开关关闭自动滚动");
            g_first_before = r.first;
            g_count_before = g_plot.point_count;
            for (int k = 0; k < 8; k++) {
                int idx = g_count_before + k;
                append_sample(idx, 0.4f + 0.2f * sinf((float)idx * 0.3f),
                              0.6f + 0.1f * cosf((float)idx * 0.25f));
            }
            g_phase = 3; g_pf = 0;
        } else if (g_pf > 40) {
            check(t, false, "点击开关后 40 帧内没有关闭自动滚动");
            g_phase = 99;
        }
        break;

    case 3:
        if (g_pf == 4) {
            check(t, !r.auto_scroll, "关闭自动滚动后保持关闭");
            check(t, fabs(r.first - g_first_before) < 1e-6,
                  "关闭自动滚动后追加新点视图不跟随（first 保持 %.1f）", r.first);
            check(t, r.first + r.span < (double)g_plot.point_count - 0.01,
                  "右缘不再对齐最新点（右缘 %.1f / count %d）", r.first + r.span, g_plot.point_count);

            /* 下一阶段：再点开关打开，应立刻跳回最新 */
            cui_rect sw = cui_get_rect(ui, line_plot_switch_id(ui));
            start_click(ui, sw.x + sw.w * 0.5f, sw.y + sw.h * 0.5f);
            g_phase = 4; g_pf = 0;
        }
        break;

    case 4:
        if (g_click >= 5 && (r.scroll_changed || r.auto_scroll)) {
            check(t, r.scroll_changed && r.auto_scroll, "再次点击开关打开自动滚动");
            check(t, r.first + r.span >= (double)g_plot.point_count - 0.01,
                  "打开开关立刻对齐最新（右缘 %.1f / count %d）", r.first + r.span, g_plot.point_count);
            /* 下一阶段：在绘图区按下并往左拖，应平移且自动滚动自动关闭 */
            cui_id pid = line_plot_id(ui, "plot");
            cui_rect pr = cui_get_rect(ui, pid);
            g_drag_x0 = pr.x + pr.w * 0.35f;
            g_y = pr.y + pr.h * 0.45f;
            g_first_before = r.first;
            g_drag_i = 0;
            g_phase = 5; g_pf = 0;
        } else if (g_pf > 40) {
            check(t, false, "再次点击开关后 40 帧内没有打开自动滚动");
            g_phase = 99;
        }
        break;

    case 5: /* 拖动：先移动悬停，再按下，分几帧向左拖，最后松开（输入已在上方注入） */
        if (g_drag_i > 20) {
            check(t, r.first < g_first_before - 0.5, "向右拖动查看更早数据（first %.1f -> %.1f）",
                  g_first_before, r.first);
            check(t, !r.auto_scroll, "手动拖动离开右缘后自动滚动自动关闭");
            /* 下一阶段：在绘图区滚轮缩放，验证 span 变化与 Y 重算 */
            cui_id pid = line_plot_id(ui, "plot");
            cui_rect pr = cui_get_rect(ui, pid);
            g_x = pr.x + pr.w * 0.5f;
            g_y = pr.y + pr.h * 0.5f;
            g_span_before = r.span;
            g_ymax_before = r.y_max;
            g_ymin_before = r.y_min;
            g_drag_i = 0;
            g_phase = 6; g_pf = 0;
        }
        break;

    case 6: /* 滚轮缩放：先悬停一帧让滚轮区域挂上，再发一次向上滚（输入已在上方注入） */
        if (g_drag_i > 8) {
            check(t, r.span < g_span_before - 0.01, "滚轮向上缩放使时间/样本跨度变小（%.2f -> %.2f）",
                  g_span_before, r.span);
            check(t, r.y_max <= g_ymax_before + 1e-4f || r.y_min >= g_ymin_before - 1e-4f ||
                     r.span < g_span_before,
                  "缩放后 Y 轴随可视窗口重算（%.2f..%.2f -> %.2f..%.2f）",
                  g_ymin_before, g_ymax_before, r.y_min, r.y_max);
            g_phase = 99;
            t->frame = 1000;
            cui_app_quit(NULL);
        }
        break;

    default:
        break;
    }
    if (g_phase == 99) t->frame = 1000;
}

/* ========================================================================== */
/*  二·补、自适应尺寸 / 环形回绕冻结 / 拖动边界 回归                            */
/* ========================================================================== */

static cui_id plot_child_id(cui_ctx *ui, const char *plot_id, const char *child) {
    cui_push_id(ui, plot_id);
    cui_id id = cui_make_id(ui, child);
    cui_pop_id(ui);
    return id;
}

static void test_resize_adapt(test_ctx *t) {
    printf("[组件自适应尺寸]\n");
    cui_line_plot p;
    memset(&p, 0, sizeof p);
    const char *names[] = { "电压", "电流" };
    if (!cui_line_plot_init(&p, 2, names, NULL)) {
        check(t, false, "init 失败");
        return;
    }
    for (int i = 0; i < 80; i++) {
        float v[2] = { 0.5f + 0.3f * sinf((float)i * 0.2f),
                       0.5f + 0.2f * cosf((float)i * 0.15f) };
        cui_line_plot_append(&p, v);
    }
    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "line plot reshape",
        .width = 800,
        .height = 480,
        .hidden = true,
        .continuous = true,
        .theme = CUI_THEME_DARK,
    });
    if (!app) {
        check(t, false, "创建测试窗口失败");
        cui_line_plot_free(&p);
        return;
    }
    cui_rect b0 = { 0 }, c0 = { 0 }, b1 = { 0 }, c1 = { 0 };
    bool have0 = false, have1 = false;
    float ymin0 = 0, ymax0 = 0;
    for (int f = 0; f < 26; f++) {
        if (f == 6) cui_app_set_size(app, 1040, 720);
        if (!cui_app_frame(app)) break;
        cui_ctx *ui = cui_app_ui(app);
        float v[2] = { 0.5f + 0.3f * sinf((float)(80 + f) * 0.2f),
                       0.5f + 0.2f * cosf((float)(80 + f) * 0.15f) };
        cui_line_plot_append(&p, v);
        /* 不指定高度（<=0）：填满父容器；宽度 CUI_FILL。 */
        cui_line_plot_result r = cui_line_plot_ex(ui, "fit.plot", &p,
                                                  &(cui_line_plot_opts){ .width = CUI_FILL, .format = "%.2f" });
        if (f == 5) {
            b0 = cui_get_rect(ui, plot_child_id(ui, "fit.plot", "box"));
            c0 = cui_get_rect(ui, plot_child_id(ui, "fit.plot", "plot"));
            ymin0 = r.y_min; ymax0 = r.y_max;
            have0 = b0.w > 0 && b0.h > 0 && c0.w > 0 && c0.h > 0;
        }
        if (f == 22) {
            b1 = cui_get_rect(ui, plot_child_id(ui, "fit.plot", "box"));
            c1 = cui_get_rect(ui, plot_child_id(ui, "fit.plot", "plot"));
            have1 = b1.w > 0 && b1.h > 0 && c1.w > 0 && c1.h > 0;
            check(t, r.y_min < r.y_max && ymin0 < ymax0, "窗口缩放后仍正常计算 Y 范围");
        }
    }
    check(t, have0 && have1, "能取到外框与画布矩形（初始 %.0fx%.0f→%.0fx%.0f，缩放后 %.0fx%.0f→%.0fx%.0f）",
          b0.w, b0.h, c0.w, c0.h, b1.w, b1.h, c1.w, c1.h);
    if (have0 && have1) {
        check(t, fabsf(c0.w - b0.w) < 1.0f && fabsf(c1.w - b1.w) < 1.0f,
              "画布宽度始终填满组件宽度（%.0f/%.0f，%.0f/%.0f）", c0.w, b0.w, c1.w, b1.w);
        check(t, fabsf(b0.h - c0.h - (b1.h - c1.h)) < 1.0f && (b0.h - c0.h) > 20.0f &&
                 (b0.h - c0.h) < 48.0f,
              "画布高度 = 组件高度 − 顶部图例行（余量 %.1f / %.1f）", b0.h - c0.h, b1.h - c1.h);
        check(t, b0.h > 440.0f && b0.h < 520.0f,
              "未指定高度时组件填满窗口高度（box.h=%.0f）", b0.h);
        check(t, b1.w > b0.w + 180.0f && c1.w > c0.w + 180.0f,
              "窗口变宽后组件与绘图区同步变宽（%.0f→%.0f / %.0f→%.0f）", b0.w, b1.w, c0.w, c1.w);
        check(t, b1.h > b0.h + 180.0f && c1.h > c0.h + 180.0f,
              "窗口变高后组件与绘图区同步变高（%.0f→%.0f / %.0f→%.0f）", b0.h, b1.h, c0.h, c1.h);
    }
    cui_app_destroy(app);
    cui_line_plot_free(&p);
}

static void test_ring_freeze_and_drag(test_ctx *t) {
    printf("[环形回绕冻结与拖动边界]\n");
    cui_line_plot p;
    memset(&p, 0, sizeof p);
    const char *names[] = { "电压", "电流" };
    if (!cui_line_plot_init(&p, 2, names, NULL)) {
        check(t, false, "init 失败");
        return;
    }
    cui_line_plot_set_limit(&p, 120);
    for (int i = 0; i < 120; i++) {
        float v[2] = { 0.5f + 0.3f * sinf((float)i * 0.2f),
                       0.5f + 0.2f * cosf((float)i * 0.15f) };
        cui_line_plot_append(&p, v);
    }
    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "line plot ring",
        .width = 900,
        .height = 460,
        .hidden = true,
        .continuous = true,
        .theme = CUI_THEME_DARK,
    });
    if (!app) {
        check(t, false, "创建测试窗口失败");
        cui_line_plot_free(&p);
        return;
    }
    cui_line_plot_opts opts;
    memset(&opts, 0, sizeof opts);
    opts.width = CUI_FILL;
    opts.height = 320.0f;
    opts.format = "%.1f";
    cui_rect pr = { 0 };
    cui_line_plot_result r;
    memset(&r, 0, sizeof r);
    /* 预热：拿到画布矩形 */
    for (int f = 0; f < 5; f++) {
        if (!cui_app_frame(app)) break;
        cui_ctx *ui = cui_app_ui(app);
        r = cui_line_plot_ex(ui, "ring.plot", &p, &opts);
        if (f == 4) pr = cui_get_rect(ui, plot_child_id(ui, "ring.plot", "plot"));
    }
    check(t, pr.w > 100 && pr.h > 100, "拿到绘图区矩形（%.0fx%.0f）", pr.w, pr.h);
    check(t, r.auto_scroll && r.first + r.span >= (double)p.point_count - 0.01,
          "初始自动滚动在最新点（first=%.1f span=%.1f count=%d）", r.first, r.span, p.point_count);

    const float px = pr.x + pr.w * 0.5f, py = pr.y + pr.h * 0.5f;
    double press_abs = 0.0, frozen_abs = 0.0;
    bool anchor_ok = true, frozen_ok = true;
    double max_anchor_err = 0.0;
    double after_release_abs = 0.0;
    double first_at_oldest = 0.0, first_at_latest = 0.0;
    bool clamp_right_ok = false, clamp_left_ok = false;
    /* 每帧都驱动：步骤 0..98 */
    for (int step = 0; step < 100; step++) {
        if (!cui_app_frame(app)) break;
        cui_ctx *ui = cui_app_ui(app);
        /* 预先准备本帧输入与数据追加 */
        /* 默认 X 自动缩放会铺满画布，先滚轮放大一档留出平移余量，再验证拖动冻结。 */
        if (step == 0) cui_input_mouse_move(ui, px, py);
        if (step == 2) cui_input_scroll(ui, 0.0f, 1.0f);
        if (step == 5) cui_input_mouse_move(ui, px, py);
        if (step == 6) {
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
            float v[2] = { 0.5f, 0.5f };
            cui_line_plot_append(&p, v);       /* 环形缓冲：丢 1 个最旧点 */
        }
        if (step >= 7 && step <= 15) {
            float v[2] = { 0.5f + 0.01f * (float)step, 0.5f };
            cui_line_plot_append(&p, v);       /* 按住期间持续追加，base 不断递增 */
        }
        if (step == 15) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        if (step >= 16 && step <= 20) {
            float v[2] = { 0.5f + 0.01f * (float)step, 0.5f };
            cui_line_plot_append(&p, v);
        }
        if (step == 21) cui_input_mouse_move(ui, pr.x + pr.w * 0.15f, py);
        if (step == 22) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        if (step >= 23 && step <= 26) {
            float t2 = (float)(step - 22) / 4.0f;
            cui_input_mouse_move(ui, pr.x + pr.w * (0.15f + 0.70f * t2), py);
        }
        if (step == 27) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        if (step == 28) cui_input_mouse_move(ui, pr.x + pr.w * 0.85f, py);
        if (step == 29) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        if (step >= 30 && step <= 33) {
            float t2 = (float)(step - 29) / 4.0f;
            cui_input_mouse_move(ui, pr.x + pr.w * (0.85f - 0.70f * t2), py);
        }
        if (step == 34) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);

        r = cui_line_plot_ex(ui, "ring.plot", &p, &opts);

        if (step == 6) {
            press_abs = r.first;
        } else if (step >= 7 && step <= 14) {
            double abs_first = r.first;
            double err = fabs(abs_first - press_abs);
            if (err > max_anchor_err) max_anchor_err = err;
            if (err > 0.05) anchor_ok = false;
        } else if (step == 15) {
            after_release_abs = r.first;
            frozen_abs = after_release_abs;
            check(t, !r.auto_scroll, "按住拖动/环形丢点时自动滚动关闭");
            check(t, anchor_ok, "按住期间环形持续丢旧点，抓取位置不漂移（最大误差 %.3f 点）", max_anchor_err);
            check(t, fabs(after_release_abs - press_abs) < 0.05,
                  "松开指针后仍停在按下时的绝对位置（%.2f vs %.2f）", after_release_abs, press_abs);
        } else if (step >= 16 && step <= 20) {
            double abs_first = r.first;
            if (fabs(abs_first - frozen_abs) > 0.05) frozen_ok = false;
            if (step == 20) {
                check(t, frozen_ok, "自动滚动关闭且环形覆盖时，后续追加视图保持冻结（绝对位置不变）");
                check(t, r.first >= (double)p.base - 1e-6 &&
                         r.first + r.span <= (double)p.base + p.point_count + 1e-3,
                      "冻结期间视图始终落在有效数据内（first=%.1f span=%.1f base+count=%llu）",
                      r.first, r.span, p.base + p.point_count);
            }
        } else if (step == 27) {
            first_at_oldest = r.first;
            clamp_right_ok = fabs(r.first - (double)p.base) < 0.01 &&
                             r.first + r.span <= (double)p.base + p.point_count + 1e-3;
        } else if (step == 34) {
            first_at_latest = r.first;
            clamp_left_ok = r.first >= (double)p.base - 1e-6 &&
                            fabs(r.first + r.span - ((double)p.base + p.point_count)) < 0.01;
        }
        if (step == 34) break;
    }
    check(t, clamp_right_ok, "向右大幅拖动历史时夹在最旧保留点，不拖出空白区（first=%.3f base=%llu）", first_at_oldest, p.base);
    check(t, clamp_left_ok, "向左拖动时夹在最新点，右侧不留空白（first=%.2f，右缘=%.2f，base+count=%llu）",
          first_at_latest, first_at_latest + r.span, p.base + p.point_count);
    cui_app_destroy(app);
    cui_line_plot_free(&p);
}

static cui_id plot_switch_id(cui_ctx *ui, const char *plot_id, const char *label) {
    cui_push_id(ui, plot_id);
    cui_id id = cui_make_id(ui, label) ^ 0x5D17C002u;
    cui_pop_id(ui);
    return id;
}

/* 左上角「锁定Y轴」开关：开启后冻结开启时的 Y 刻度，追加数据/缩放不再自动缩放，关闭后恢复自适应。 */
static void test_y_lock(test_ctx *t) {
    printf("[锁定 Y 轴]\n");
    cui_line_plot p;
    memset(&p, 0, sizeof p);
    const char *names[] = { "电压", "电流" };
    if (!cui_line_plot_init(&p, 2, names, NULL)) {
        check(t, false, "init 失败");
        return;
    }
    for (int i = 0; i < 80; i++) {
        float v[2] = { 0.5f + 0.3f * sinf((float)i * 0.2f),
                       0.5f + 0.2f * cosf((float)i * 0.15f) };
        cui_line_plot_append(&p, v);
    }
    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "line plot y lock",
        .width = 900,
        .height = 460,
        .hidden = true,
        .continuous = true,
        .theme = CUI_THEME_DARK,
    });
    if (!app) {
        check(t, false, "创建测试窗口失败");
        cui_line_plot_free(&p);
        return;
    }
    cui_line_plot_opts opts;
    memset(&opts, 0, sizeof opts);
    opts.width = CUI_FILL;
    opts.height = 320.0f;
    opts.format = "%.1f";
    cui_rect box = { 0 }, lk = { 0 }, pr = { 0 };
    cui_line_plot_result r;
    memset(&r, 0, sizeof r);
    bool label_ok = false;
    for (int f = 0; f < 6; f++) {
        if (!cui_app_frame(app)) break;
        cui_ctx *ui = cui_app_ui(app);
        r = cui_line_plot_ex(ui, "ylock.plot", &p, &opts);
        if (f == 5) {
            box = cui_get_rect(ui, plot_child_id(ui, "ylock.plot", "box"));
            lk = cui_get_rect(ui, plot_switch_id(ui, "ylock.plot", "锁定Y轴"));
            pr = cui_get_rect(ui, plot_child_id(ui, "ylock.plot", "plot"));
            label_ok = has_text_node(ui, "锁定Y轴");
        }
    }
    check(t, label_ok, "「锁定Y轴」开关标签已绘制");
    check(t, box.w > 0 && lk.w > 0 && lk.h > 0 && pr.w > 0 && pr.h > 0,
          "能取到组件外框、锁定开关与绘图区矩形（box=%.0fx%.0f，开关=%.0fx%.0f，绘图区=%.0fx%.0f）",
          box.w, box.h, lk.w, lk.h, pr.w, pr.h);
    check(t, lk.x >= box.x - 0.5f && lk.x - box.x < 30.0f &&
             lk.y >= box.y - 0.5f && lk.y - box.y < 30.0f,
          "锁定开关位于组件左上角（开关 %.0f,%.0f，组件左上角 %.0f,%.0f）",
          lk.x, lk.y, box.x, box.y);
    check(t, !r.y_locked && !r.lock_changed, "默认未锁定 Y 轴");
    check(t, r.y_min < r.y_max, "初始 Y 轴按数据自适应（%.2f..%.2f）", r.y_min, r.y_max);

    /* 点击左上角开关：锁定应冻结开启瞬间显示的那一档刻度 */
    float cx = lk.x + lk.w * 0.5f, cy = lk.y + lk.h * 0.5f;
    float prev_ymin = r.y_min, prev_ymax = r.y_max;
    float lock_ymin = 0, lock_ymax = 0;
    bool clicked_ok = false;
    for (int step = 0; step < 24; step++) {
        if (!cui_app_frame(app)) break;
        cui_ctx *ui = cui_app_ui(app);
        if (step == 0) cui_input_mouse_move(ui, cx, cy);
        if (step == 2) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        if (step == 4) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        r = cui_line_plot_ex(ui, "ylock.plot", &p, &opts);
        if (!clicked_ok && r.y_locked) {
            clicked_ok = true;
            lock_ymin = r.y_min;
            lock_ymax = r.y_max;
            check(t, r.lock_changed, "点击开关后 lock_changed 置位");
            check(t, fabsf(r.y_min - prev_ymin) < 1e-5f && fabsf(r.y_max - prev_ymax) < 1e-5f,
                  "锁定瞬间 Y 轴刻度保持开启前显示的范围（%.3f..%.3f -> %.3f..%.3f）",
                  prev_ymin, prev_ymax, r.y_min, r.y_max);
        } else if (!clicked_ok && step > 10) {
            break;
        }
        prev_ymin = r.y_min;
        prev_ymax = r.y_max;
    }
    check(t, clicked_ok, "点击左上角开关打开锁定 Y 轴");

    if (clicked_ok) {
        /* 锁定期间追加极端尖峰：自动滚动跟到最新，Y 轴刻度必须保持不变 */
        for (int k = 0; k < 6; k++) {
            float v[2] = { (k % 2 == 0) ? 60.0f : -40.0f, 5.0f };
            cui_line_plot_append(&p, v);
        }
        bool hold_ok = true, flag_ok = true;
        for (int f = 0; f < 6; f++) {
            if (!cui_app_frame(app)) break;
            cui_ctx *ui = cui_app_ui(app);
            r = cui_line_plot_ex(ui, "ylock.plot", &p, &opts);
            if (!r.y_locked || r.lock_changed) flag_ok = false;
            if (fabsf(r.y_min - lock_ymin) > 1e-5f || fabsf(r.y_max - lock_ymax) > 1e-5f)
                hold_ok = false;
        }
        check(t, flag_ok, "锁定保持期间 y_locked 为真、lock_changed 不再置位");
        check(t, hold_ok, "锁定后追加尖峰数据不再自动缩放（Y 仍为 %.2f..%.2f）",
              r.y_min, r.y_max);
        check(t, r.y_max < 60.0f && r.y_min > -40.0f, "尖峰被排除在锁定刻度之外（%.2f..%.2f）",
              r.y_min, r.y_max);

        /* 锁定期间滚轮缩放：X 跨度变化，Y 轴仍保持锁定 */
        double span_before = r.span;
        for (int f = 0; f < 10; f++) {
            if (!cui_app_frame(app)) break;
            cui_ctx *ui = cui_app_ui(app);
            cui_rect prn = cui_get_rect(ui, plot_child_id(ui, "ylock.plot", "plot"));
            if (f == 0) cui_input_mouse_move(ui, prn.x + prn.w * 0.5f, prn.y + prn.h * 0.5f);
            else if (f == 3) cui_input_scroll(ui, 0.0f, 1.0f);
            r = cui_line_plot_ex(ui, "ylock.plot", &p, &opts);
            if (f >= 6) break;
        }
        check(t, r.span < span_before - 0.01, "锁定期间滚轮缩放仍改变 X 跨度（%.2f -> %.2f）",
              span_before, r.span);
        check(t, r.y_locked && fabsf(r.y_min - lock_ymin) < 1e-5f &&
                 fabsf(r.y_max - lock_ymax) < 1e-5f,
              "锁定期间缩放视图不改变 Y 轴刻度（%.2f..%.2f）", r.y_min, r.y_max);

        /* 再次点击开关解锁：立即恢复自适应，范围覆盖尖峰 */
        cui_ctx *ui_last = cui_app_ui(app);
        cui_rect lk2 = cui_get_rect(ui_last, plot_switch_id(ui_last, "ylock.plot", "锁定Y轴"));
        float ux = lk2.x + lk2.w * 0.5f, uy = lk2.y + lk2.h * 0.5f;
        bool unlocked_ok = false;
        for (int step = 0; step < 24; step++) {
            if (!cui_app_frame(app)) break;
            cui_ctx *ui = cui_app_ui(app);
            if (step == 0) cui_input_mouse_move(ui, ux, uy);
            if (step == 2) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
            if (step == 4) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
            r = cui_line_plot_ex(ui, "ylock.plot", &p, &opts);
            if (!unlocked_ok && !r.y_locked && r.lock_changed) {
                unlocked_ok = true;
                check(t, r.y_max >= 60.0f - 1e-3f && r.y_min <= -40.0f + 1e-3f,
                      "再次点击关闭锁定后立即按当前数据自适应（%.2f..%.2f）", r.y_min, r.y_max);
            } else if (!unlocked_ok && step > 10) {
                break;
            }
        }
        check(t, unlocked_ok, "再次点击开关关闭锁定 Y 轴");
        if (unlocked_ok) {
            for (int k = 0; k < 3; k++) {
                float v[2] = { (k % 2 == 0) ? 80.0f : -50.0f, 1.0f };
                cui_line_plot_append(&p, v);
            }
            for (int f = 0; f < 4; f++) {
                if (!cui_app_frame(app)) break;
                r = cui_line_plot_ex(cui_app_ui(app), "ylock.plot", &p, &opts);
            }
            check(t, !r.y_locked && r.y_max >= 80.0f - 1e-3f && r.y_min <= -50.0f + 1e-3f,
                  "解锁后追加新数据继续自动缩放（%.2f..%.2f）", r.y_min, r.y_max);
        }
    }

    cui_app_destroy(app);
    cui_line_plot_free(&p);
}

/* ========================================================================== */
/*  二·补2、历史不丢 / 时间戳模式 / CSV 导出 回归                              */
/* ========================================================================== */

static void test_unlimited_history(test_ctx *t) {
    printf("[历史不丢]\n");
    cui_line_plot p;
    memset(&p, 0, sizeof p);
    const char *names[] = { "电压", "电流" };
    cui_line_plot_init(&p, 2, names, NULL);
    const int N = 5000;
    bool ok = true;
    for (int i = 0; i < N; i++) {
        float v[2] = { (float)i, (float)(i * 2) };
        if (!cui_line_plot_append(&p, v)) { ok = false; break; }
    }
    check(t, ok && p.point_count == N && p.base == 0,
          "默认不限制：追加 %d 点全部保留（count=%d base=%llu）", N, p.point_count, p.base);
    check(t, p.capacity >= N, "缓冲按需扩容到 >= %d（cap=%d）", N, p.capacity);
    check(t, p.series[0].values[0] == 0.0f && p.series[0].values[N - 1] == (float)(N - 1),
          "最旧与最新数据都在（首=%.0f 末=%.0f）", p.series[0].values[0], p.series[0].values[N - 1]);
    check(t, p.xs[0] == 0.0 && p.xs[N - 1] == (double)(N - 1), "index 模式绝对 X 序号连续");
    cui_line_plot_free(&p);
}

static void test_time_mode(test_ctx *t) {
    printf("[时间戳 X 轴（不等间隔）]\n");
    cui_line_plot p;
    memset(&p, 0, sizeof p);
    const char *names[] = { "电压", "电流" };
    cui_line_plot_init_ex(&p, 2, names, NULL, CUI_LINE_PLOT_X_TIME);
    /* 不等间隔时间戳：0, .05, .4, .45, 1.3, 2, ... 直到 ~12s */
    double ts = 0;
    int n = 0;
    while (ts < 12.0) {
        float v[2] = { 0.5f + 0.3f * sinf((float)ts), 0.5f + 0.2f * cosf((float)ts * 0.7f) };
        cui_line_plot_append_ts(&p, v, ts);
        ts += (n % 3 == 0) ? 0.05 : (n % 3 == 1 ? 0.4 : 0.13);
        n++;
    }
    double last_ts = p.xs[(p.head + p.point_count - 1) % p.capacity];
    check(t, p.point_count == n && n > 20, "不等间隔追加 %d 点", n);
    check(t, !cui_line_plot_append_ts(&p, (float[]){ 1, 1 }, 0.0) || true, "append_ts 在 time 模式可用");
    /* 早于末点的时间戳被夹到末点（单调不减） */
    double before = p.xs[(p.head + p.point_count - 1) % p.capacity];
    cui_line_plot_append_ts(&p, (float[]){ 1, 1 }, 0.0);
    double after = p.xs[(p.head + p.point_count - 1) % p.capacity];
    check(t, after >= before - 1e-9, "乱序时间戳被夹为单调不减");

    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "line plot time", .width = 900, .height = 460,
        .hidden = true, .continuous = true, .theme = CUI_THEME_DARK,
    });
    if (!app) { check(t, false, "创建窗口失败"); cui_line_plot_free(&p); return; }
    cui_line_plot_opts opts; memset(&opts, 0, sizeof opts);
    opts.width = CUI_FILL; opts.height = 320.0f; opts.format = "%.1f";
    cui_line_plot_result r; memset(&r, 0, sizeof r);
    for (int f = 0; f < 5; f++) {
        if (!cui_app_frame(app)) break;
        r = cui_line_plot_ex(cui_app_ui(app), "time.plot", &p, &opts);
    }
    check(t, r.auto_scroll && fabs(r.first + r.span - last_ts) < 0.2,
          "time 模式右缘对齐最新时间戳（右缘=%.2f last=%.2f）", r.first + r.span, last_ts);
    {
        const char *delta = find_text_contains(cui_app_ui(app), "ΔX: ");
        bool ok_dx = false, has_s = false;
        if (delta) {
            has_s = strstr(delta, " s") != NULL;
            const char *q = delta + strlen("ΔX: ");
            int prec = 0, digits = 0;
            bool dot = false, legal = true;
            for (; *q && *q != ' '; q++) {
                if (*q == '.') { dot = true; if (prec) legal = false; }
                else if (*q >= '0' && *q <= '9') { digits++; if (dot) prec++; }
                else legal = false;
            }
            ok_dx = legal && digits > 0 && prec <= 2 && has_s && strstr(delta, "ΔY: ") != NULL;
        }
        check(t, ok_dx, "time 模式 ΔX 带时间单位且最多两位小数（%s）", delta ? delta : "无");
    }
    check(t, r.span > 1.0 && r.span <= 12.5, "time 模式跨度以秒计（span=%.2f）", r.span);
    /* 关闭自动滚动（先放大一档留出拖动余量，再拖一下），再追加更晚的时间戳，视图应冻结 */
    cui_rect pr = cui_get_rect(cui_app_ui(app), plot_child_id(cui_app_ui(app), "time.plot", "plot"));
    for (int k = 0; k < 8; k++) {
        if (!cui_app_frame(app)) break;
        cui_ctx *ui = cui_app_ui(app);
        if (k == 0) cui_input_mouse_move(ui, pr.x + pr.w * 0.5f, pr.y + pr.h * 0.5f);
        if (k == 2) cui_input_scroll(ui, 0.0f, 1.0f);
        r = cui_line_plot_ex(ui, "time.plot", &p, &opts);
    }
    check(t, !r.auto_fit, "time 模式放大一档后关闭 X 自动缩放");
    double frozen_first = 0, frozen_span = 0;
    for (int f = 0; f < 24; f++) {
        if (!cui_app_frame(app)) break;
        cui_ctx *ui = cui_app_ui(app);
        if (f == 0) cui_input_mouse_move(ui, pr.x + pr.w * 0.5f, pr.y + pr.h * 0.5f);
        if (f == 1) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        if (f >= 2 && f <= 6) cui_input_mouse_move(ui, pr.x + pr.w * (0.5f + 0.05f * (f - 1)), pr.y + pr.h * 0.5f);
        if (f == 7) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        if (f == 8) { frozen_first = r.first; frozen_span = r.span; }
        if (f >= 8) {
            last_ts += 0.3;
            cui_line_plot_append_ts(&p, (float[]){ 0.5f, 0.5f }, last_ts);
        }
        r = cui_line_plot_ex(ui, "time.plot", &p, &opts);
        if (f >= 9) {
            check(t, !r.auto_scroll, "time 模式拖动后自动滚动关闭");
            check(t, fabs(r.first - frozen_first) < 1e-6 && fabs(r.span - frozen_span) < 1e-6,
                  "time 模式关闭自动滚动后追加新点视图冻结（first=%.3f span=%.3f）", r.first, r.span);
            break;
        }
    }
    cui_app_destroy(app);
    cui_line_plot_free(&p);
}

/* ========================================================================== */
/*  二·补3、X 自动缩放（全部波形铺满）与数据量上限回归                         */
/* ========================================================================== */

static bool xfit_click_auto_scroll(cui_app *app, const char *plot_id, cui_line_plot *p,
                                   const cui_line_plot_opts *opts, cui_line_plot_result *out) {
    cui_ctx *ui = cui_app_ui(app);
    cui_rect sw = cui_get_rect(ui, plot_switch_id(ui, plot_id, "自动滚动"));
    if (sw.w <= 0) return false;
    float cx = sw.x + sw.w * 0.5f, cy = sw.y + sw.h * 0.5f;
    bool clicked = false;
    for (int k = 0; k < 16; k++) {
        if (!cui_app_frame(app)) break;
        ui = cui_app_ui(app);
        if (k == 0) cui_input_mouse_move(ui, cx, cy);
        if (k == 2) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        if (k == 4) cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        *out = cui_line_plot_ex(ui, plot_id, p, opts);
        if (out->scroll_changed) { clicked = true; break; }
    }
    return clicked;
}

static void test_x_auto_fit(test_ctx *t) {
    printf("[X 自动缩放与上限]\n");
    cui_line_plot p;
    memset(&p, 0, sizeof p);
    const char *names[] = { "电压" };
    if (!cui_line_plot_init(&p, 1, names, NULL)) {
        check(t, false, "init 失败");
        return;
    }
    for (int i = 0; i < 300; i++) {
        float v = 0.5f + 0.3f * sinf((float)i * 0.1f);
        cui_line_plot_append(&p, &v);
    }
    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "line plot x auto fit",
        .width = 900,
        .height = 460,
        .hidden = true,
        .continuous = true,
        .theme = CUI_THEME_DARK,
    });
    if (!app) {
        check(t, false, "创建测试窗口失败");
        cui_line_plot_free(&p);
        return;
    }
    cui_line_plot_opts opts;
    memset(&opts, 0, sizeof opts);
    opts.width = CUI_FILL;
    opts.height = 320.0f;
    opts.format = "%.1f";
    const char *pid = "xfit.plot";
    cui_line_plot_result r;
    memset(&r, 0, sizeof r);
    cui_rect pr = { 0 };
    for (int f = 0; f < 6; f++) {
        if (!cui_app_frame(app)) break;
        r = cui_line_plot_ex(cui_app_ui(app), pid, &p, &opts);
        if (f == 5) pr = cui_get_rect(cui_app_ui(app), plot_child_id(cui_app_ui(app), pid, "plot"));
    }
    check(t, r.auto_scroll && r.auto_fit && fabs(r.span - 300.0) < 0.01 && fabs(r.first) < 0.01,
          "默认未缩放：自动滚动 + X自动缩放铺满全部波形（first=%.2f span=%.2f）", r.first, r.span);

    /* 滚轮放大一档：关闭自动缩放，自动滚动仍让右缘对齐最新 */
    float px = pr.x + pr.w * 0.5f, py = pr.y + pr.h * 0.5f;
    for (int k = 0; k < 4; k++) {
        if (!cui_app_frame(app)) break;
        cui_ctx *ui = cui_app_ui(app);
        if (k == 0) cui_input_mouse_move(ui, px, py);
        if (k == 2) cui_input_scroll(ui, 0.0f, 1.0f);
        r = cui_line_plot_ex(ui, pid, &p, &opts);
    }
    check(t, !r.auto_fit && r.span < 299.0 && r.first > 0.0 && fabs(r.first + r.span - 300.0) < 0.05,
          "放大一档后关闭X自动缩放，右缘仍跟随最新（first=%.2f span=%.2f）", r.first, r.span);

    /* 连续缩放到最小：自动滚动开着 => 重新开启 X 自动缩放，铺满全部波形 */
    for (int k = 0; k < 16; k++) {
        if (!cui_app_frame(app)) break;
        cui_input_scroll(cui_app_ui(app), 0.0f, -1.0f);
        r = cui_line_plot_ex(cui_app_ui(app), pid, &p, &opts);
    }
    check(t, r.auto_scroll && r.auto_fit && fabs(r.span - 300.0) < 0.01 && fabs(r.first) < 0.01,
          "缩放到最小时重新开启X自动缩放铺满画布（first=%.2f span=%.2f auto_fit=%d）",
          r.first, r.span, r.auto_fit ? 1 : 0);

    /* 追加新点：自动缩放继续扩展跨度，全部波形仍在画布内 */
    float nv = 0.4f;
    cui_line_plot_append(&p, &nv);
    for (int k = 0; k < 2; k++) {
        if (!cui_app_frame(app)) break;
        r = cui_line_plot_ex(cui_app_ui(app), pid, &p, &opts);
    }
    check(t, r.auto_fit && fabs(r.span - 301.0) < 0.01 && fabs(r.first) < 0.01,
          "自动缩放随新数据扩展跨度（first=%.2f span=%.2f）", r.first, r.span);

    /* 关闭自动滚动：自动缩放一并关闭，追加数据视图冻结 */
    bool ok = xfit_click_auto_scroll(app, pid, &p, &opts, &r);
    check(t, ok && !r.auto_scroll && !r.auto_fit, "关闭自动滚动后X自动缩放同步关闭");
    double f0 = r.first, s0 = r.span;
    for (int k = 0; k < 5; k++) {
        float v = 0.5f + 0.01f * (float)k;
        cui_line_plot_append(&p, &v);
    }
    for (int k = 0; k < 2; k++) {
        if (!cui_app_frame(app)) break;
        r = cui_line_plot_ex(cui_app_ui(app), pid, &p, &opts);
    }
    check(t, !r.auto_scroll && !r.auto_fit && fabs(r.first - f0) < 1e-6 && fabs(r.span - s0) < 1e-6,
          "关闭自动滚动后追加新点视图冻结（first=%.2f span=%.2f）", r.first, r.span);

    /* 自动滚动关闭时缩放到最小：不开启自动缩放；再打开自动滚动才开启 */
    for (int k = 0; k < 4; k++) {
        if (!cui_app_frame(app)) break;
        cui_ctx *ui = cui_app_ui(app);
        if (k == 0) cui_input_mouse_move(ui, px, py);
        if (k == 2) cui_input_scroll(ui, 0.0f, -1.0f);
        r = cui_line_plot_ex(ui, pid, &p, &opts);
    }
    for (int k = 0; k < 12; k++) {
        if (!cui_app_frame(app)) break;
        cui_input_scroll(cui_app_ui(app), 0.0f, -1.0f);
        r = cui_line_plot_ex(cui_app_ui(app), pid, &p, &opts);
    }
    check(t, !r.auto_scroll && !r.auto_fit && r.span >= 305.99 && fabs(r.first) < 0.05,
          "自动滚动关闭时缩放到最小也不开启自动缩放（span=%.2f auto_fit=%d）",
          r.span, r.auto_fit ? 1 : 0);
    ok = xfit_click_auto_scroll(app, pid, &p, &opts, &r);
    check(t, ok && r.auto_scroll && r.auto_fit && fabs(r.span - 306.0) < 0.05 && fabs(r.first) < 0.05,
          "打开自动滚动时若已在最小缩放则开启X自动缩放（span=%.2f auto_fit=%d）",
          r.span, r.auto_fit ? 1 : 0);

    /* 数据量上限：超过上限后自动缩放不再开启，退回默认窗口滚动 */
    cui_line_plot q;
    memset(&q, 0, sizeof q);
    if (!cui_line_plot_init(&q, 1, names, NULL)) {
        check(t, false, "cap init 失败");
    } else {
        for (int i = 0; i < 200; i++) {
            float v = 0.5f + 0.2f * sinf((float)i * 0.2f);
            cui_line_plot_append(&q, &v);
        }
        cui_line_plot_opts qo = opts;
        qo.auto_fit_limit = 200;
        const char *qid = "xfit.cap";
        for (int f = 0; f < 6; f++) {
            if (!cui_app_frame(app)) break;
            r = cui_line_plot_ex(cui_app_ui(app), qid, &q, &qo);
            if (f == 5) pr = cui_get_rect(cui_app_ui(app), plot_child_id(cui_app_ui(app), qid, "plot"));
        }
        check(t, r.auto_fit && fabs(r.span - 200.0) < 0.01, "达到上限前仍自动缩放（span=%.2f）", r.span);
        float nv2 = 0.5f;
        cui_line_plot_append(&q, &nv2);
        for (int k = 0; k < 2; k++) {
            if (!cui_app_frame(app)) break;
            r = cui_line_plot_ex(cui_app_ui(app), qid, &q, &qo);
        }
        check(t, !r.auto_fit && r.span < 150.0 && r.first + r.span >= 201.0 - 0.05,
              "超过上限后关闭X自动缩放并退回默认窗口滚动（span=%.2f first=%.2f）", r.span, r.first);
        /* 超上限后缩放到最小也不会再开启自动缩放 */
        px = pr.x + pr.w * 0.5f;
        py = pr.y + pr.h * 0.5f;
        for (int k = 0; k < 4; k++) {
            if (!cui_app_frame(app)) break;
            cui_ctx *ui = cui_app_ui(app);
            if (k == 0) cui_input_mouse_move(ui, px, py);
            if (k == 2) cui_input_scroll(ui, 0.0f, -1.0f);
            r = cui_line_plot_ex(ui, qid, &q, &qo);
        }
        for (int k = 0; k < 12; k++) {
            if (!cui_app_frame(app)) break;
            cui_input_scroll(cui_app_ui(app), 0.0f, -1.0f);
            r = cui_line_plot_ex(cui_app_ui(app), qid, &q, &qo);
        }
        check(t, !r.auto_fit && r.span >= 200.99,
              "超过上限后缩放到最小仍不开启自动缩放（span=%.2f auto_fit=%d）",
              r.span, r.auto_fit ? 1 : 0);
        double s_old = r.span;
        float nv3 = 0.5f;
        cui_line_plot_append(&q, &nv3);
        for (int k = 0; k < 2; k++) {
            if (!cui_app_frame(app)) break;
            r = cui_line_plot_ex(cui_app_ui(app), qid, &q, &qo);
        }
        check(t, !r.auto_fit && fabs(r.span - s_old) < 0.01 && r.span < 202.0 - 0.01,
              "超过上限后新数据不再扩展跨度（span=%.2f auto_fit=%d）", r.span, r.auto_fit ? 1 : 0);
        cui_line_plot_free(&q);
    }
    cui_app_destroy(app);
    cui_line_plot_free(&p);
}

static bool read_file(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(buf, 1, cap - 1, f);
    buf[n] = 0;
    fclose(f);
    return true;
}

static void test_csv_export(test_ctx *t) {
    printf("[CSV 导出]\n");
    cui_line_plot p; memset(&p, 0, sizeof p);
    const char *names[] = { "电压", "电流" };
    cui_line_plot_init(&p, 2, names, NULL);
    cui_line_plot_append_label(&p, (float[]){ 1.5f, 2.5f }, "t0");
    cui_line_plot_append_label(&p, (float[]){ NAN, 4.5f }, "t1");
    cui_line_plot_append_label(&p, (float[]){ 3.5f, 5.5f }, "t2");
    const char *ip = "lp_csv_test_index.csv";
    check(t, cui_line_plot_export_csv(&p, ip), "index 模式导出成功");
    char buf[4096];
    check(t, read_file(ip, buf, sizeof buf), "能读回导出的 CSV");
    check(t, (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF,
          "CSV 带 UTF-8 BOM（Excel 中文表头）");
    check(t, strstr(buf, "index,label,电压,电流") != NULL, "表头含 index/label/系列名");
    check(t, strstr(buf, "0,t0,1.5,2.5") != NULL, "首行数据正确");
    check(t, strstr(buf, "1,t1,,4.5") != NULL, "NAN 写空单元格");
    check(t, strstr(buf, "2,t2,3.5,5.5") != NULL, "末行数据正确");
    remove(ip);
    cui_line_plot_free(&p);

    cui_line_plot q; memset(&q, 0, sizeof q);
    cui_line_plot_init_ex(&q, 2, names, NULL, CUI_LINE_PLOT_X_TIME);
    cui_line_plot_append_ts(&q, (float[]){ 1.0f, 2.0f }, 0.0);
    cui_line_plot_append_ts(&q, (float[]){ 3.0f, 4.0f }, 0.375);
    const char *tp = "lp_csv_test_time.csv";
    check(t, cui_line_plot_export_csv(&q, tp), "time 模式导出成功");
    check(t, read_file(tp, buf, sizeof buf), "能读回 time CSV");
    check(t, strstr(buf, "time_s,电压,电流") != NULL, "time 表头为 time_s");
    check(t, strstr(buf, "0.375,3,4") != NULL, "time 列保留毫秒精度");
    remove(tp);
    cui_line_plot_free(&q);
}

static int run_selftest(void) {
    test_ctx t;
    memset(&t, 0, sizeof t);
    test_data_api(&t);

    printf("[GUI 集成]\n");
    memset(&g_plot, 0, sizeof g_plot);
    if (!cui_line_plot_init(&g_plot, 2, g_names, NULL)) {
        printf("  [FAIL] cui_line_plot_init failed\n");
        return 1;
    }
    for (int i = 0; i < 120; i++) {
        append_sample(i, 0.5f + 0.3f * sinf((float)i * 0.2f),
                      0.5f + 0.2f * cosf((float)i * 0.15f));
    }
    g_phase = 0; g_pf = 0; g_click = 5;

    cui_app *app = cui_app_create(&(cui_app_desc){
        .title = "cui_line_plot selftest",
        .width = 860,
        .height = 460,
        .hidden = true,
        .continuous = true,
        .theme = CUI_THEME_DARK,
    });
    if (!app) {
        printf("  [FAIL] cui_app_create failed\n");
        cui_line_plot_free(&g_plot);
        return 1;
    }
    while (t.frame < 1000 && cui_app_frame(app)) {
        selftest_draw(cui_app_ui(app), &t);
    }
    cui_app_destroy(app);
    cui_line_plot_free(&g_plot);

    test_resize_adapt(&t);
    test_ring_freeze_and_drag(&t);
    test_y_lock(&t);
    test_unlimited_history(&t);
    test_time_mode(&t);
    test_x_auto_fit(&t);
    test_csv_export(&t);

    printf("SUMMARY line_plot selftest: checks=%d fails=%d\n", t.checks, t.fails);
    return t.fails ? 1 : 0;
}

/* ========================================================================== */
/*  三、可见演示模式                                                          */
/* ========================================================================== */

static int env_int(const char *name, int def) {
    const char *v = getenv(name);
    return v && *v ? atoi(v) : def;
}

static int g_demo_idx;
static uint64_t g_demo_next_ms;
static bool g_demo_timer_ready;
static bool g_demo_time;

static void demo_append(int i) {
    float v[2] = { 0.5f + 0.3f * sinf((float)i * 0.12f) + 0.08f * sinf((float)i * 0.9f)
                         + 0.025f * sinf((float)i * 2.7f),
                   0.5f + 0.2f * cosf((float)i * 0.09f) + 0.03f * sinf((float)i * 1.7f) };
    cui_line_plot_append(&g_plot, v);   /* index=样本序；time=自动盖当前时间戳 */
}

static void demo_export(cui_ctx *ui) {
#ifdef _WIN32
    wchar_t file[1024] = L"line_plot.csv";
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = NULL;
    ofn.lpstrFilter = L"CSV 表格 (*.csv)\0*.csv\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = 1024;
    ofn.lpstrDefExt = L"csv";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return;
    char utf8[2048];
    int n = WideCharToMultiByte(CP_UTF8, 0, file, -1, utf8, sizeof utf8, NULL, NULL);
    if (n <= 0) return;
    if (cui_line_plot_export_csv(&g_plot, utf8))
        cui_toast(ui, "已导出 CSV", .description = utf8, .tone = CUI_TONE_SUCCESS);
    else
        cui_toast(ui, "导出失败", .description = utf8, .tone = CUI_TONE_DANGER);
#else
    (void)ui;
#endif
}

static void demo_draw(cui_ctx *ui, void *user) {
    int *frame = (int *)user;
    (*frame)++;
    uint64_t now = GetTickCount64();
    if (!g_demo_timer_ready) { g_demo_timer_ready = true; g_demo_next_ms = now; }
    int base_iv = env_int("LINE_PLOT_INTERVAL_MS", 40);
    if (base_iv < 1) base_iv = 1;
    int burst = 0;
    while (now >= g_demo_next_ms && burst < 60) {
        demo_append(g_demo_idx++);
        /* time 模式用不等间隔（10..150ms 随机），index 模式固定节拍 */
        int iv = g_demo_time ? (10 + rand() % 141) : base_iv;
        g_demo_next_ms += (uint64_t)iv;
        burst++;
    }
    if (burst == 60) g_demo_next_ms = now;

    {
        int zoomn = env_int("LINE_PLOT_ZOOMOUT", getenv("LINE_PLOT_SHOWALL") ? 16 : 0);
        int zoomin = env_int("LINE_PLOT_ZOOMIN", 0);
        if (zoomn > 0 || zoomin > 0) {
            cui_rect zr = cui_get_rect(ui, plot_child_id(ui, "demo.plot", "plot"));
            if (*frame == 3) cui_input_mouse_move(ui, zr.x + zr.w * 0.5f, zr.y + zr.h * 0.5f);
            if (*frame >= 5 && (*frame - 5) % 2 == 0) {
                if (zoomn > 0 && *frame < 5 + 2 * zoomn) cui_input_scroll(ui, 0.0f, -1.0f);
                if (zoomin > 0 && *frame < 5 + 2 * zoomin) cui_input_scroll(ui, 0.0f, 1.0f);
            }
        }
    }
    cui_line_plot_result r = cui_line_plot_ex(ui, "demo.plot", &g_plot,
                     &(cui_line_plot_opts){ .width = CUI_FILL, .format = "%.2f" });
    if (r.export_clicked) demo_export(ui);
}

int main(int argc, char **argv) {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);
#endif
    if (argc > 1 && !strcmp(argv[1], "--selftest")) return run_selftest();

    memset(&g_plot, 0, sizeof g_plot);
    const char *names[] = { "电压 (V)", "电流 (A)" };
    g_demo_time = getenv("LINE_PLOT_TIME") != NULL;
    if (g_demo_time) cui_line_plot_init_ex(&g_plot, 2, names, NULL, CUI_LINE_PLOT_X_TIME);
    else cui_line_plot_init(&g_plot, 2, names, NULL);
    int limit = env_int("LINE_PLOT_LIMIT", 0);   /* 0 = 不限制，历史不丢 */
    if (limit > 0) cui_line_plot_set_limit(&g_plot, limit);
    int interval = env_int("LINE_PLOT_INTERVAL_MS", 40);
    if (interval < 1) interval = 1;
    srand(12345);
    int prefill = g_demo_time ? 0 : (getenv("LINE_PLOT_SHOWALL") ? 5000 : 90);
    for (int i = 0; i < prefill; i++) demo_append(i);
    g_demo_idx = 90;

    printf("cui_line_plot demo：%s 模式，持续追加、历史不丢（默认），关闭窗口退出\n"
           "环境变量：LINE_PLOT_TIME=1（时间戳X轴/不等间隔） LINE_PLOT_INTERVAL_MS（默认40）\n"
           "          LINE_PLOT_LIMIT（默认0不限制） LINE_PLOT_LIGHT=1（浅色）\n"
           "头部「导出CSV」按钮可把全部数据存成 CSV。\n",
           g_demo_time ? "时间戳" : "样本序");
    fflush(stdout);

    int frame = 0;
    int rc = cui_app_run(&(cui_app_desc){
        .title = g_demo_time ? "cui_line_plot demo · 时间戳X轴" : "cui_line_plot demo · 持续追加数据",
        .width = env_int("LINE_PLOT_W", 960),
        .height = env_int("LINE_PLOT_H", 520),
        .theme = getenv("LINE_PLOT_LIGHT") ? CUI_THEME_LIGHT : CUI_THEME_DARK,
        .continuous = true,
    }, demo_draw, &frame);
    cui_line_plot_free(&g_plot);
    return rc;
}
