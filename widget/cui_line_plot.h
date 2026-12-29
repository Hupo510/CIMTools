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
 *   · 历史不丢：默认**不限制**点数，缓冲按需扩容，全部历史保留；只有显式调用
 *     `cui_line_plot_set_limit()` 才会启用环形上限（满后丢最旧，`base` 记录已丢点数），
 *     属于可选的内存封顶手段。长期采集建议配合 CSV 导出归档。
 *   · 两种 X 轴：`CUI_LINE_PLOT_X_INDEX`（默认）一条数据一个 t 步；
 *     `CUI_LINE_PLOT_X_TIME` 按数据输入时间戳（秒）规划 X 轴，**允许不等间隔**。
 *     时间模式下 `append()` 自动盖上当前单调时钟（相对首点秒数），`append_ts()`
 *     用调用方给的绝对时间戳（epoch 秒会显示成 HH:MM:SS 时钟刻度）。
 *   · 视图用**绝对 X 坐标**定位：自动滚动关闭后追加新点不会移动视图，X 轴刻度
 *     文字与波形都保持冻结；拖动以按下时的绝对坐标为锚点，越界自动夹在数据范围
 *     内，不会拖出无波形的空白区。
 *   · 图例：组件右上角列出各系列（短色条 + 名字）；系列名不设时显示「系列 N」。
 *   · 自动滚动与 X 自动缩放：**最右上角**是「自动滚动」开关，默认开启。未进行
 *     手动 X 缩放时默认同时开启 X 自动缩放：把所有样本铺满画布（随新数据自动扩展
 *     span，右缘跟随最新）；点数超过 `CUI_LINE_PLOT_AUTO_FIT_MAX`（或
 *     `opts.auto_fit_limit`）后自动缩放不再开启，退回默认窗口（index 模式
 *     `plot 宽 / 9`，time 模式 10 秒）自动滚动，避免渲染过多数据。手动滚轮/键盘
 *     放大后自动缩放关闭；缩放到最小时（视图跨度为全部数据范围）若「自动滚动」仍
 *     开启且点数未超上限，会重新开启 X 自动缩放，把所有波形呈现在画布中。关闭
 *     「自动滚动」后视图冻结、自动缩放一并关闭；拖离右缘时自动滚动自动关掉。
 *   · 导出：头部「导出CSV」按钮（可用 `no_export` 隐藏）点击后 `result.export_clicked`
 *     置位，由调用方决定保存路径；`cui_line_plot_export_csv()` 把**全部保留数据**
 *     写成 UTF-8（带 BOM，Excel 可直接打开）表格：X 列 + 可选 label 列 + 各系列列。
 *   · 其余交互与 candlestick 相同：滚轮以指针为中心缩放、拖动（或 Shift+滚轮）平移、
 *     聚焦后 Left/Right/Home/End 移动十字准线，+/- 缩放，0 显示全部。
 *   · 样本点圆圈与吸附：X 轴放大到点间距 ≥8px 时在真实样本点画空心圆（半径随点间距
 *     增大并封顶，圈线粗细与折线一致）；指针移到某个圆圈附近（二维距离 ≤ 圆半径+5px）
 *     时十字准线自动吸附到该点——竖/横准线与右侧 Y 读数都对齐圆心，对应圆点变为实心，
 *     气泡跟随该点；不在圆圈附近时仍按 X 方向最近的样本定位准线。
 *   · Y 轴按当前可视窗口内全部系列的最小/最大值峰峰值自适应（7% 余量），
 *     平线时上下各扩 0.5 再留余量；标签格式由 `opts.format` 指定。
 *   · 锁定 Y 轴：**左上角**是「锁定Y轴」开关。打开时冻结当前的 Y 轴范围
 *     （开启瞬间显示的那一档刻度），此后追加数据、平移或缩放视图都不再自动
 *     缩放 Y 轴；关闭后立即按当前可视窗口重新自适应。
 *   · 绘制降采样：稀疏（≤1 点/像素）直接连接真实样本点保证曲线连续；密集
 *     （>1 点/像素）按像素列取 min/max 包络并跨列连接，滚轮缩放到任意倍率都
 *     不会把曲线退化成散点/短竖线。
 *   · 尺寸：`opts.height <= 0`（默认）填满父容器高度，宽度默认 CUI_FILL，
 *     窗口/容器缩放时绘图区跟随自适应。
 *
 * 用法
 * ----
 *     static cui_line_plot plot;              // 栈上或堆上均可，初次使用前 init
 *     const char *names[] = { "电压", "电流" };
 *     cui_line_plot_init(&plot, 2, names, NULL);          // index 模式
 *     // 或时间戳模式：cui_line_plot_init_ex(&plot, 2, names, NULL, CUI_LINE_PLOT_X_TIME);
 *     const float v[] = { 3.30f, 0.12f };
 *     cui_line_plot_append(&plot, v);
 *     ...
 *     cui_line_plot_result r = cui_line_plot(ui, "uart.plot", &plot);
 *     if (r.export_clicked) cui_line_plot_export_csv(&plot, "plot.csv");
 *     ...
 *     cui_line_plot_free(&plot);              // 释放内部数据数组（不会自动调用）
 *
 * 身份与状态：视图（缩放位置、十字准线、自动滚动开关、Y 轴锁定开关）按 `ui` + `id` 存在 CUI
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
#define CUI_LINE_PLOT_MAX_ACTIONS 4   /* 头部自定义操作按钮上限 */
#define CUI_LINE_PLOT_AUTO_FIT_MAX 10000 /* X 自动缩放（全部波形铺满画布）的最大点数 */

/* X 轴规划方式。 */
typedef enum cui_line_plot_x_mode {
    CUI_LINE_PLOT_X_INDEX = 0,   /* 一条数据一个 t 步（等间隔样本序） */
    CUI_LINE_PLOT_X_TIME = 1     /* 按输入时间戳（秒）规划，允许不等间隔 */
} cui_line_plot_x_mode;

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
    int max_points;                    /* 0 = 不限制（历史不丢）；>0 = 可选内存上限，满后覆盖最旧 */
    int x_mode;                        /* cui_line_plot_x_mode */
    unsigned long long base;           /* 已经因上限丢掉的最旧点数 */
    unsigned long long total;          /* 累计追加次数（index 模式的绝对样本序号） */
    double time_origin;                /* time 模式自动盖戳的起点（单调时钟秒） */
    double *xs;                        /* capacity 个绝对 X 坐标：index=绝对序号，time=时间戳秒 */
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
    bool no_lock;            /* 不画左上角的「锁定Y轴」开关（仍保留锁定状态） */
    bool no_export;          /* 不画「导出CSV」按钮（仍可用 export_csv API） */
    /* 自定义头部操作按钮：画在图例右侧、自动滚动开关左侧（最多 CUI_LINE_PLOT_MAX_ACTIONS 个）。
     * 点击后对应位（1u << i）写入 result.action_clicked；action_disabled 同位为 1 时禁用。 */
    const char *const *actions;
    int action_count;
    unsigned action_disabled;
    /* X 自动缩放允许的最大点数；<=0 用默认 CUI_LINE_PLOT_AUTO_FIT_MAX。
     * 点数超过上限时自动缩放不再开启，退回默认窗口自动滚动。 */
    int auto_fit_limit;
} cui_line_plot_opts;

/* 一帧的结果。不需要的字段可以直接忽略。 */
typedef struct cui_line_plot_result {
    int hover;               /* 十字准线当前指着的样本下标（0 起，逻辑下标），-1 = 无 */
    bool auto_scroll;        /* 本帧结束后的自动滚动开关状态 */
    bool scroll_changed;     /* 本帧用户拨动了自动滚动开关 */
    bool auto_fit;           /* 本帧结束后 X 自动缩放（全部波形铺满画布）是否开启 */
    bool y_locked;           /* 本帧结束后的 Y 轴锁定开关状态 */
    bool lock_changed;       /* 本帧用户拨动了「锁定Y轴」开关 */
    bool export_clicked;     /* 本帧用户点击了「导出CSV」按钮 */
    unsigned action_clicked; /* 本帧点击的自定义操作按钮位掩码（1u << i） */
    double first, span;      /* 视图范围 [first, first + span)，绝对 X 坐标（index=样本序号，time=秒） */
    float y_min, y_max;      /* 本帧 Y 轴范围 */
} cui_line_plot_result;

/* 初始化：series_count 个系列，names/colors 可为 NULL（名字回落「系列 N」，颜色用主题系列色）。
 * 对已 init 过的 plot 再 init 会先释放旧数据。越界（<=0 或 > CUI_LINE_PLOT_MAX_SERIES）返回 false。 */
CUI_API bool cui_line_plot_init(cui_line_plot *plot, int series_count,
                                const char *const *names, const cui_color *colors);
/* 同 init，但指定 X 轴模式。应在追加数据前选定模式。 */
CUI_API bool cui_line_plot_init_ex(cui_line_plot *plot, int series_count,
                                   const char *const *names, const cui_color *colors,
                                   cui_line_plot_x_mode x_mode);
/* 释放全部数据；之后可再次 init。传 NULL 安全。 */
CUI_API void cui_line_plot_free(cui_line_plot *plot);
/* 清空所有点与标签，保留系列配置与已分配的缓冲容量。 */
CUI_API void cui_line_plot_clear(cui_line_plot *plot);
/* 设最多保留 max_points 个点（0 = 不限制，历史不丢）。设小了会立即丢掉最旧的点；
 * 这是可选的内存封顶手段，默认不启用。失败（NULL）返回 false。 */
CUI_API bool cui_line_plot_set_limit(cui_line_plot *plot, int max_points);
/* 单独改某个系列的名字 / 颜色（绘制时生效；未设置的颜色仍走主题系列色）。 */
CUI_API bool cui_line_plot_set_name(cui_line_plot *plot, int series, const char *name);
CUI_API bool cui_line_plot_set_color(cui_line_plot *plot, int series, cui_color color);

/* 追加一个样本：values 长度必须是 series_count（非有限值按缺口 NAN 存）。
 * index 模式 X=累计样本序号；time 模式自动盖当前单调时钟（相对首点秒数）。
 * 满 max_points 时覆盖最旧点；分配失败返回 false 且不改变已有数据。 */
CUI_API bool cui_line_plot_append(cui_line_plot *plot, const float *values);
/* 同上，并给这个样本带一个 X 轴/悬停用的标签（NULL 等价于 append）。标签会被复制。 */
CUI_API bool cui_line_plot_append_label(cui_line_plot *plot, const float *values, const char *label);
/* time 模式：用调用方给的绝对时间戳（秒）追加，允许不等间隔；单调不减（早于末点会被夹到末点）。
 * index 模式调用返回 false。 */
CUI_API bool cui_line_plot_append_ts(cui_line_plot *plot, const float *values, double ts);
/* 同 append_ts，并带标签。 */
CUI_API bool cui_line_plot_append_ts_label(cui_line_plot *plot, const float *values, double ts,
                                           const char *label);

/* 把全部保留数据导出为 UTF-8（带 BOM）CSV：X 列（index 或 time_s）+ 可选 label 列 + 各系列列。
 * NAN 写空单元格。path 为 UTF-8 路径（Windows 内部转宽字符）。成功返回 true。 */
CUI_API bool cui_line_plot_export_csv(const cui_line_plot *plot, const char *path);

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