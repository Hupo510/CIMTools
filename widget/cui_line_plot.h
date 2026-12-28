/*
 * cui_line_plot —— 可追加数据的多条折线图组件
 *
 * 由来
 * ----
 * 视图、坐标轴、滚轮缩放/拖动平移、十字准线与自适应 Y 轴沿用
 * `cui_candlestick_ex` 那一套（cui/src/cui_viz.c）；去掉 K 线与下方成交柱，只保留
 * 折线绘制，并在其上加了流式追加：
 *   · 多系列：一次追加一个点，`values[0..series_count)` 依次是各系列在该点的值；
 *     非有限值（NAN/INF）存成 NAN，折线在这里断开（缺测/丢帧）。
 *   · 追加与容量：`cui_line_plot_append()` / `_append_label()` 按需扩容；可用
 *     `cui_line_plot_set_limit()` 设上限，满后按环形丢弃最旧点（`base` 记录已丢点数），
 *     长期采集内存有界、追加复杂度均摊 O(1)。
 *   · 图例：组件右上角列出各系列（短色条 + 名字）；系列名不设时显示「系列 N」。
 *   · 自动滚动：**最右上角**是「自动滚动」开关。打开时新追加的点把视图推到最新
 *     （右缘对齐末尾）；关闭后新点不改变视图。手动向左拖/滚轮缩小到看不见末尾时
 *     开关会自己关掉，重新拨开立刻跳回最新。右缘停在末尾时视图跨度为默认窗口
 *     （`plot 宽 / 9`，与 K 线一致）；数据还不够一屏时先铺满整个窗口、满了再滚。
 *   · 其余交互与 candlestick 相同：滚轮以指针为中心缩放、拖动（或 Shift+滚轮）平移、
 *     聚焦后 Left/Right/Home/End 移动十字准线，+/- 缩放，0 显示全部。
 *   · Y 轴按当前可视窗口内全部系列的最小/最大值峰峰值自适应（7% 余量），
 *     平线时上下各扩 0.5 再留余量；标签格式由 `opts.format` 指定。
 *
 * 用法
 * ----
 *     static cui_line_plot plot;              // 栈上或堆上均可，初次使用前 init
 *     const char *names[] = { "电压", "电流" };
 *     cui_line_plot_init(&plot, 2, names, NULL);
 *     const float v[] = { 3.30f, 0.12f };
 *     cui_line_plot_append(&plot, v);
 *     ...
 *     cui_line_plot_result r = cui_line_plot(ui, "uart.plot", &plot);
 *     (void)r;                                // 需要时看 r.hover / r.auto_scroll / r.y_min/y_max
 *     ...
 *     cui_line_plot_free(&plot);              // 释放内部数据数组（不会自动调用）
 *
 * 多条曲线共享同一条样本下标轴（与 candlestick 的蜡烛序一致）；每个样本可带一个
 * 标签（`append_label`），有标签时用于 X 轴刻度与悬停标题，没有标签时 X 轴只画刻度线。
 *
 * 身份与状态：视图（缩放位置、十字准线、自动滚动开关）按 `ui` + `id` 存在 CUI
 * 的组件状态里，同一帧两个实例必须给不同 id；数据归 `cui_line_plot` 自己所有，
 * 不随组件状态过期而丢失。`init`/`append`/`clear` 不依赖 ui，可以在任意线程调用
 * （但绘制期间不要从别的线程改同一个 `plot`）。
 */
#ifndef CUI_LINE_PLOT_H
#define CUI_LINE_PLOT_H

#include <cui/cui.h>

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CUI_LINE_PLOT_MAX_SERIES 8
#define CUI_LINE_PLOT_NAME_CAP   64

/* 一条折线的固定配置与数据缓冲（由组件维护，调用方不要直接改）。 */
typedef struct cui_line_plot_series {
    char name[CUI_LINE_PLOT_NAME_CAP]; /* 图例/悬停里显示的名字 */
    cui_color color;                   /* 未设置时用主题系列色（按系列下标轮换） */
    float *values;                     /* capacity 个环形槽；逻辑第 i 点在 (head + i) % capacity */
} cui_line_plot_series;

/* 图表数据。零值（memset 0）后可直接 init，或先 init 再使用。 */
typedef struct cui_line_plot {
    int series_count;                  /* 1..CUI_LINE_PLOT_MAX_SERIES */
    int point_count;                   /* 当前保留的点数（含全 NAN 的缺口点） */
    int head;                          /* 逻辑第 0 点所在的物理槽 */
    int capacity;                      /* 每条折线已分配的槽数，0 = 还没分配 */
    int max_points;                    /* 0 = 不限制；>0 = 满后覆盖最旧 */
    unsigned long long base;           /* 已经因上限丢掉的最旧点数（用于视图补偿） */
    cui_line_plot_series series[CUI_LINE_PLOT_MAX_SERIES];
    char **labels;                     /* capacity 个标签指针（可为 NULL）；随点一起移动 */
} cui_line_plot;

typedef struct cui_line_plot_opts {
    int _;
    cui_size width;          /* 默认 CUI_FILL */
    float height;            /* 组件总高（含顶部图例/开关行）；<= 0（默认）填满父容器高度 */
    const char *format;      /* Y 轴与悬停数值的 printf 格式，默认 "%.2f" */
    bool no_legend;          /* 不画右上角图例 */
    bool no_switch;          /* 不画最右上角的「自动滚动」开关（仍保留自动滚动状态） */
} cui_line_plot_opts;

/* 一帧的结果。不需要的字段可以直接忽略。 */
typedef struct cui_line_plot_result {
    int hover;               /* 十字准线当前指着的样本下标（0 起，逻辑下标），-1 = 无 */
    bool auto_scroll;        /* 本帧结束后的自动滚动开关状态 */
    bool scroll_changed;     /* 本帧用户拨动了自动滚动开关 */
    double first, span;      /* 视图范围 [first, first + span)，以样本下标为单位 */
    float y_min, y_max;      /* 本帧 Y 轴范围 */
} cui_line_plot_result;

/* 初始化：series_count 个系列，names/colors 可为 NULL（名字回落「系列 N」，颜色用主题系列色）。
 * 对已 init 过的 plot 再 init 会先释放旧数据。越界（<=0 或 > CUI_LINE_PLOT_MAX_SERIES）返回 false。 */
CUI_API bool cui_line_plot_init(cui_line_plot *plot, int series_count,
                                const char *const *names, const cui_color *colors);
/* 释放全部数据；之后可再次 init。传 NULL 安全。 */
CUI_API void cui_line_plot_free(cui_line_plot *plot);
/* 清空所有点与标签，保留系列配置与已分配的缓冲容量。 */
CUI_API void cui_line_plot_clear(cui_line_plot *plot);
/* 设最多保留 max_points 个点（0 = 不限制）。设小了会立即丢掉最旧的点；失败（NULL）返回 false。 */
CUI_API bool cui_line_plot_set_limit(cui_line_plot *plot, int max_points);
/* 单独改某个系列的名字 / 颜色（绘制时生效；未设置的颜色仍走主题系列色）。 */
CUI_API bool cui_line_plot_set_name(cui_line_plot *plot, int series, const char *name);
CUI_API bool cui_line_plot_set_color(cui_line_plot *plot, int series, cui_color color);

/* 追加一个样本：values 长度必须是 series_count（非有限值按缺口 NAN 存）。
 * 满 max_points 时覆盖最旧点；分配失败返回 false 且不改变已有数据。 */
CUI_API bool cui_line_plot_append(cui_line_plot *plot, const float *values);
/* 同上，并给这个样本带一个 X 轴/悬停用的标签（NULL 等价于 append）。标签会被复制。 */
CUI_API bool cui_line_plot_append_label(cui_line_plot *plot, const float *values, const char *label);

/* 绘制折线图。返回本帧结果（见上）。 */
CUI_API cui_line_plot_result cui_line_plot_ex(cui_ctx *ui, const char *id,
                                              cui_line_plot *plot,
                                              const cui_line_plot_opts *opts);

#define cui_line_plot(ui, id, plot, ...) \
    cui_line_plot_ex((ui), (id), (plot), CUI__OPTS(cui_line_plot_opts, __VA_ARGS__))

#ifdef __cplusplus
}
#endif

#endif /* CUI_LINE_PLOT_H */
