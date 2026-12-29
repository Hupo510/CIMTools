/*
 * cui_line_plot 实现：可追加的多系列折线图。
 *
 * 结构参考 cui/src/cui_viz.c 的 candlestick：
 *   · 视图状态（first/span、轴宽、十字准线、自动滚动开关）存 cui_state；
 *   · 数据与系列配置归 cui_line_plot 自己所有，默认不丢历史、按需扩容；
 *   · 视图用绝对 X 坐标（index=样本序号 / time=时间戳秒）定位，自动滚动关闭后
 *     追加新点不移动视图，X 轴刻度与波形保持冻结；
 *   · 绘制阶段把本帧可见的数值、X 坐标、刻度标签、提示行整理成 lp_paint 快照，
 *     再由画布节点的 paint 回调一次画出，不在回调里回头翻环形缓冲。
 */
#include "cui_line_plot.h"
#include "cui_internal.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* ========================================================================== */
/*  一、数据与追加（不依赖 ui）                                               */
/* ========================================================================== */

static float lp_norm(float v) { return (v == v && v <= FLT_MAX && v >= -FLT_MAX) ? v : NAN; }

static double lp_now_seconds(void) {
#ifdef _WIN32
    return (double)GetTickCount64() / 1000.0;
#else
    return (double)clock() / (double)CLOCKS_PER_SEC;
#endif
}

static void lp_free_labels(cui_line_plot *plot) {
    if (!plot || !plot->labels) return;
    if (plot->capacity > 0)
        for (int i = 0; i < plot->capacity; i++) {
            free(plot->labels[i]);
            plot->labels[i] = NULL;
        }
    free(plot->labels);
    plot->labels = NULL;
}

/* 把容量扩到至少 need 个槽：按逻辑顺序搬到新数组头部，head 归零。 */
static bool lp_reserve(cui_line_plot *plot, int need) {
    int cap = plot->capacity > 0 ? plot->capacity : 64;
    while (cap < need) {
        if (cap > INT_MAX / 2) { cap = need; break; }
        cap *= 2;
    }
    if (plot->max_points > 0 && cap > plot->max_points) cap = plot->max_points;
    if (cap < need) cap = need;

    float *nv[CUI_LINE_PLOT_MAX_SERIES];
    char **nl = NULL;
    double *nx = (double *)malloc(sizeof(double) * (size_t)cap);
    memset(nv, 0, sizeof nv);
    if (!nx) goto fail;
    for (int s = 0; s < plot->series_count; s++) {
        nv[s] = (float *)malloc(sizeof(float) * (size_t)cap);
        if (!nv[s]) goto fail;
    }
    if (plot->labels) {
        nl = (char **)calloc((size_t)cap, sizeof(char *));
        if (!nl) goto fail;
    }
    if (plot->capacity > 0 && plot->point_count > 0) {
        int oldcap = plot->capacity;
        for (int s = 0; s < plot->series_count; s++)
            for (int i = 0; i < plot->point_count; i++)
                nv[s][i] = plot->series[s].values[(plot->head + i) % oldcap];
        for (int i = 0; i < plot->point_count; i++)
            nx[i] = plot->xs[(plot->head + i) % oldcap];
        if (nl && plot->labels)
            for (int i = 0; i < plot->point_count; i++)
                nl[i] = plot->labels[(plot->head + i) % oldcap];
    }
    for (int s = 0; s < plot->series_count; s++) {
        free(plot->series[s].values);
        plot->series[s].values = nv[s];
    }
    free(plot->xs);
    plot->xs = nx;
    if (plot->labels) {
        free(plot->labels);
        plot->labels = nl;
    }
    plot->capacity = cap;
    plot->head = 0;
    return true;

fail:
    for (int s = 0; s < plot->series_count; s++) free(nv[s]);
    free(nl);
    free(nx);
    return false;
}

static bool lp_append_core(cui_line_plot *plot, const float *values, const char *label,
                           bool use_ts, double ts) {
    if (!plot || plot->series_count <= 0 || plot->series_count > CUI_LINE_PLOT_MAX_SERIES || !values)
        return false;
    if (use_ts && plot->x_mode != CUI_LINE_PLOT_X_TIME) return false;

    bool drop_old = plot->max_points > 0 && plot->point_count >= plot->max_points;
    if (drop_old) {
        if (plot->capacity <= 0) return false;
    } else if (plot->point_count + 1 > plot->capacity) {
        if (!lp_reserve(plot, plot->point_count + 1)) return false;
    }

    char *copy = NULL;
    if (label) {
        size_t n = strlen(label);
        copy = (char *)malloc(n + 1);
        if (!copy) return false;
        memcpy(copy, label, n + 1);
    }
    if (label && !plot->labels) {
        plot->labels = (char **)calloc((size_t)plot->capacity, sizeof(char *));
        if (!plot->labels) { free(copy); return false; }
    }

    if (drop_old) {
        int old = plot->head;
        if (plot->labels) {
            free(plot->labels[old]);
            plot->labels[old] = NULL;
        }
        plot->head = (plot->head + 1) % plot->capacity;
        plot->point_count--;
        plot->base++;
    }
    int phys = (plot->head + plot->point_count) % plot->capacity;
    for (int s = 0; s < plot->series_count; s++)
        plot->series[s].values[phys] = lp_norm(values[s]);

    double x;
    if (plot->x_mode == CUI_LINE_PLOT_X_TIME) {
        if (use_ts) x = ts;
        else {
            double now = lp_now_seconds();
            if (plot->point_count == 0) plot->time_origin = now;
            x = now - plot->time_origin;
        }
        if (plot->point_count > 0) {
            double last = plot->xs[(plot->head + plot->point_count - 1) % plot->capacity];
            if (x < last) x = last;   /* 单调不减，允许不等间隔 */
        }
    } else {
        x = (double)plot->total;
    }
    plot->xs[phys] = x;
    plot->total++;

    if (plot->labels) {
        free(plot->labels[phys]);
        plot->labels[phys] = copy;
    } else {
        free(copy);
    }
    plot->point_count++;
    return true;
}

static bool lp_init(cui_line_plot *plot, int series_count, const char *const *names,
                    const cui_color *colors, int x_mode) {
    if (!plot) return false;
    if (series_count < 1 || series_count > CUI_LINE_PLOT_MAX_SERIES) return false;
    cui_line_plot_free(plot);
    memset(plot, 0, sizeof *plot);
    plot->series_count = series_count;
    plot->x_mode = x_mode;
    for (int s = 0; s < series_count; s++) {
        if (names && names[s] && names[s][0])
            snprintf(plot->series[s].name, sizeof plot->series[s].name, "%s", names[s]);
        else
            snprintf(plot->series[s].name, sizeof plot->series[s].name, "系列 %d", s + 1);
        if (colors) plot->series[s].color = colors[s];
    }
    return true;
}

bool cui_line_plot_init(cui_line_plot *plot, int series_count,
                        const char *const *names, const cui_color *colors) {
    return lp_init(plot, series_count, names, colors, CUI_LINE_PLOT_X_INDEX);
}

bool cui_line_plot_init_ex(cui_line_plot *plot, int series_count,
                           const char *const *names, const cui_color *colors,
                           cui_line_plot_x_mode x_mode) {
    return lp_init(plot, series_count, names, colors, (int)x_mode);
}

void cui_line_plot_free(cui_line_plot *plot) {
    if (!plot) return;
    int n = plot->series_count;
    if (n < 0 || n > CUI_LINE_PLOT_MAX_SERIES) n = 0;
    for (int s = 0; s < n; s++) {
        free(plot->series[s].values);
        plot->series[s].values = NULL;
    }
    lp_free_labels(plot);
    free(plot->xs);
    memset(plot, 0, sizeof *plot);
}

void cui_line_plot_clear(cui_line_plot *plot) {
    if (!plot) return;
    if (plot->labels && plot->capacity > 0)
        for (int i = 0; i < plot->capacity; i++) {
            free(plot->labels[i]);
            plot->labels[i] = NULL;
        }
    plot->point_count = 0;
    plot->head = 0;
    plot->base = 0;
    plot->total = 0;
    plot->time_origin = 0;
}

bool cui_line_plot_set_limit(cui_line_plot *plot, int max_points) {
    if (!plot || max_points < 0) return false;
    plot->max_points = max_points;
    if (max_points > 0 && plot->point_count > max_points && plot->capacity > 0) {
        int drop = plot->point_count - max_points;
        for (int i = 0; i < drop; i++) {
            int phys = (plot->head + i) % plot->capacity;
            if (plot->labels) {
                free(plot->labels[phys]);
                plot->labels[phys] = NULL;
            }
        }
        plot->head = (plot->head + drop) % plot->capacity;
        plot->point_count -= drop;
        plot->base += (unsigned long long)drop;
    }
    return true;
}

bool cui_line_plot_set_name(cui_line_plot *plot, int series, const char *name) {
    if (!plot || series < 0 || series >= plot->series_count) return false;
    snprintf(plot->series[series].name, sizeof plot->series[series].name, "%s",
             name && name[0] ? name : "");
    if (!plot->series[series].name[0])
        snprintf(plot->series[series].name, sizeof plot->series[series].name, "系列 %d", series + 1);
    return true;
}

bool cui_line_plot_set_color(cui_line_plot *plot, int series, cui_color color) {
    if (!plot || series < 0 || series >= plot->series_count) return false;
    plot->series[series].color = color;
    return true;
}

bool cui_line_plot_append(cui_line_plot *plot, const float *values) {
    return lp_append_core(plot, values, NULL, false, 0);
}

bool cui_line_plot_append_label(cui_line_plot *plot, const float *values, const char *label) {
    return lp_append_core(plot, values, label && label[0] ? label : NULL, false, 0);
}

bool cui_line_plot_append_ts(cui_line_plot *plot, const float *values, double ts) {
    return lp_append_core(plot, values, NULL, true, ts);
}

bool cui_line_plot_append_ts_label(cui_line_plot *plot, const float *values, double ts,
                                   const char *label) {
    return lp_append_core(plot, values, label && label[0] ? label : NULL, true, ts);
}

/* ---- CSV 导出 ---- */

static FILE *lp_fopen_utf8(const char *path, const char *mode) {
#ifdef _WIN32
    int wn = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wn <= 0) return NULL;
    wchar_t *wp = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wn);
    if (!wp) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, wn);
    wchar_t wm[8];
    int mn = MultiByteToWideChar(CP_UTF8, 0, mode, -1, NULL, 0);
    if (mn <= 0 || mn > 8) { free(wp); return NULL; }
    MultiByteToWideChar(CP_UTF8, 0, mode, -1, wm, mn);
    FILE *f = _wfopen(wp, wm);
    free(wp);
    return f;
#else
    return fopen(path, mode);
#endif
}

static void lp_csv_field(FILE *f, const char *s) {
    if (!s) return;
    bool quote = strpbrk(s, ",\"\n\r") != NULL;
    if (!quote) { fputs(s, f); return; }
    fputc('"', f);
    for (const char *p = s; *p; p++) {
        if (*p == '"') fputc('"', f);
        fputc(*p, f);
    }
    fputc('"', f);
}

bool cui_line_plot_export_csv(const cui_line_plot *plot, const char *path) {
    if (!plot || !path || !path[0] || plot->series_count <= 0 ||
        plot->series_count > CUI_LINE_PLOT_MAX_SERIES)
        return false;
    FILE *f = lp_fopen_utf8(path, "wb");
    if (!f) return false;
    fputs("\xEF\xBB\xBF", f);   /* BOM：Excel 直接识别 UTF-8 中文表头 */
    fputs(plot->x_mode == CUI_LINE_PLOT_X_TIME ? "time_s" : "index", f);
    if (plot->labels) fputs(",label", f);
    for (int s = 0; s < plot->series_count; s++) {
        fputc(',', f);
        lp_csv_field(f, plot->series[s].name);
    }
    fputc('\n', f);
    for (int i = 0; i < plot->point_count; i++) {
        int phys = (plot->head + i) % plot->capacity;
        if (plot->x_mode == CUI_LINE_PLOT_X_TIME)
            fprintf(f, "%.3f", plot->xs[phys]);
        else
            fprintf(f, "%llu", (unsigned long long)(plot->base + (unsigned long long)i));
        if (plot->labels) {
            fputc(',', f);
            lp_csv_field(f, plot->labels[phys]);
        }
        for (int s = 0; s < plot->series_count; s++) {
            float v = plot->series[s].values[phys];
            fputc(',', f);
            if (v == v) fprintf(f, "%.6g", (double)v);
        }
        fputc('\n', f);
    }
    fclose(f);
    return true;
}

/* ========================================================================== */
/*  二、视图状态与绘制数据（绝对 X 坐标）                                      */
/* ========================================================================== */

#define LP_HEADER_H 30.0f
#define LP_AXIS_H   22.0f
#define LP_AXIS_GAP 8.0f   /* 绘图区右缘到右侧 Y 刻度文字的间隔 */
#define LP_MAX_LABELS 48
#define LP_LINE_W   1.f   /* 折线线宽（点）：原 1.5，应用户要求减半 */

/* 样本点圆圈半径（逻辑点）：X 轴放大到点间距 >=8px 才出现，随点间距增大到
 * 上限；圆圈描边粗细与折线一致（都用 LP_LINE_W），不会显得圈线比线粗。 */
static float lp_marker_radius(float cw) {
    if (!(cw >= 8.0f)) return 0.0f;
    return CUI_CLAMP(cw * 0.16f, 2.2f, 5.0f);
}

typedef struct {
    bool init, sized, auto_fit, auto_scroll, keys, y_lock, snap;
    double first, span;
    float ylo, yhi, axis_w;
    float press_x;
    double press_first;
    int cursor;
    int hover, shown;
    int hover_s;                /* 十字线吸附到的系列（-1 = 未吸附） */
    float hover_t;
} lp_view;

typedef struct {
    float alpha;
    float x, y;
    cui_rect bounds;
    const char *title;
    int n;
    const char *label[CUI_LINE_PLOT_MAX_SERIES], *value[CUI_LINE_PLOT_MAX_SERIES];
    cui_color sw[CUI_LINE_PLOT_MAX_SERIES];
} lp_tip;

typedef struct { float x; const char *s; } lp_label;

typedef struct {
    int series_count;
    float *vals;              /* series_count * npts；合并模式存每列最小值 */
    float *vmaxs;             /* 合并模式存每列最大值（min/max 包络，保持连续） */
    double *xs;               /* npts 个绝对 X 坐标（非合并模式） */
    int npts, i0;
    bool merged;              /* 点太密（>1 点/像素）：每像素列 min/max 包络 */
    double first, span;
    float ylo, yhi, axis_w;
    lp_label lab[LP_MAX_LABELS];
    int nlab;
    int hover;
    int hover_s;                /* 吸附高亮的系列下标；-1 = 无（圆圈保持空心） */
    float hover_x, hover_y;
    bool hy;
    lp_tip tip;
    const char *format;
    cui_color col[CUI_LINE_PLOT_MAX_SERIES];
    cui_id wheel;
    bool wheel_on;
} lp_paint;

typedef struct { cui_rect plot; float cw; } lp_geo;

/* 右侧 Y 轴刻度文字的最大宽度：按实际会画的 nice 刻度值测量。
 * 不要拿 ylo/yhi 的格式串去量：它们带 7% 余量且小数位长，比取整后的刻度宽很多，
 * 轴宽会虚胖出一大块右侧空白（用户报的"刻度右边还有很大空白"根因）。 */
static float lp_axis_tick_width(cui_ctx *ui, float ylo, float yhi, const char *fmt, float plot_h) {
    float fs = cui__fs(ui, ui->theme.text_xs);
    float glo, ghi, gstep;
    cui__nice_range(ylo, yhi, CUI_MAX(2, (int)(plot_h / 40.0f)), &glo, &ghi, &gstep);
    float maxw = 0.0f;
    if (gstep > 0.0f) {
        for (float v = glo; v <= yhi + gstep * 0.01f; v += gstep) {
            if (v < ylo - gstep * 0.01f) continue;
            float w = cui__text_width(ui, CUI_FONT_BODY, fs, cui__fmt_value(ui, fmt, v), -1, true);
            if (w > maxw) maxw = w;
        }
    }
    if (maxw <= 0.0f) {
        maxw = CUI_MAX(cui__text_width(ui, CUI_FONT_BODY, fs, cui__fmt_value(ui, fmt, yhi), -1, true),
                       cui__text_width(ui, CUI_FONT_BODY, fs, cui__fmt_value(ui, fmt, ylo), -1, true));
    }
    return maxw;
}

static lp_geo lp_geo_layout(cui_rect r, float axis_w, double span) {
    lp_geo g;
    g.plot = (cui_rect){ r.x, r.y + 4.0f,
                         CUI_MAX(10.0f, r.w - axis_w),
                         CUI_MAX(10.0f, r.h - 4.0f - LP_AXIS_H) };
    g.cw = (float)(g.plot.w / (span > 0 ? span : 1.0));
    return g;
}

static float lp_y_of(const lp_paint *p, const lp_geo *g, float v) {
    return g->plot.y + g->plot.h - (v - p->ylo) / (p->yhi - p->ylo) * g->plot.h;
}

static cui_color lp_color(cui_ctx *ui, cui_color c, int k) {
    if (cui__color_set(c)) return cui_color_of(ui, c);
    return ui->theme.colors[CUI_TOKEN_SERIES_1 + (k % 6)];
}

static float lp_value_at(const cui_line_plot *plot, int series, int i) {
    if (!plot || plot->capacity <= 0 || plot->series_count <= series) return NAN;
    if (series < 0 || i < 0 || i >= plot->point_count) return NAN;
    return plot->series[series].values[(plot->head + i) % plot->capacity];
}

static double lp_x_at(const cui_line_plot *plot, int i) {
    if (!plot || plot->capacity <= 0 || i < 0 || i >= plot->point_count) return 0;
    return plot->xs[(plot->head + i) % plot->capacity];
}

static const char *lp_label_at(const cui_line_plot *plot, int i) {
    if (!plot || !plot->labels || plot->capacity <= 0) return NULL;
    if (i < 0 || i >= plot->point_count) return NULL;
    return plot->labels[(plot->head + i) % plot->capacity];
}

static double lp_right_pad(const cui_line_plot *plot) {
    return plot->x_mode == CUI_LINE_PLOT_X_INDEX ? 1.0 : 0.0;
}
static double lp_x_lo(const cui_line_plot *plot) {
    return plot->point_count > 0 ? lp_x_at(plot, 0) : 0.0;
}
static double lp_x_hi(const cui_line_plot *plot) {
    return plot->point_count > 0 ? lp_x_at(plot, plot->point_count - 1) + lp_right_pad(plot) : 0.0;
}

/* 第一个 xs >= x 的逻辑下标 */
static int lp_lower_bound(const cui_line_plot *p, double x) {
    int lo = 0, hi = p->point_count;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (lp_x_at(p, mid) < x) lo = mid + 1; else hi = mid;
    }
    return lo;
}
/* 第一个 xs > x 的逻辑下标 */
static int lp_upper_bound(const cui_line_plot *p, double x) {
    int lo = 0, hi = p->point_count;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (lp_x_at(p, mid) <= x) lo = mid + 1; else hi = mid;
    }
    return lo;
}

/* 视图严格夹在现有数据范围内：不越最旧、不越最新，拖动/缩放不出现空白区。 */
static void lp_clamp_first(lp_view *st, const cui_line_plot *plot) {
    if (plot->point_count <= 0) { st->first = 0; return; }
    double lo = lp_x_lo(plot);
    double hi = lp_x_hi(plot) - st->span;
    if (hi < lo) hi = lo;
    st->first = CUI_CLAMP(st->first, lo, hi);
}

/* 时间戳刻度文字：epoch 秒显示时钟，否则相对秒。step<=0 表示全精度（悬停标题）。 */
static const char *lp_fmt_time(cui_ctx *ui, double x, double step) {
    char buf[48];
    if (x >= 1e9) {
        time_t sec = (time_t)x;
        struct tm tm;
#ifdef _WIN32
        localtime_s(&tm, &sec);
#else
        localtime_r(&sec, &tm);
#endif
        if (step < 1.0) {
            int ms = (int)((x - (double)sec) * 1000.0 + 0.5);
            if (ms > 999) ms = 999;
            snprintf(buf, sizeof buf, "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
        } else {
            snprintf(buf, sizeof buf, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
        }
    } else {
        if (step <= 0.0) snprintf(buf, sizeof buf, "%.3fs", x);
        else if (step >= 1.0) snprintf(buf, sizeof buf, "%.0fs", x);
        else if (step >= 0.1) snprintf(buf, sizeof buf, "%.1fs", x);
        else snprintf(buf, sizeof buf, "%.2fs", x);
    }
    return cui__frame_strdup(ui, buf, -1);
}

/* 给十字准线用的小提示面板：与 candlestick 的悬停气泡同一套样式。 */
static void lp_tip_row(lp_tip *t, const char *label, const char *value, cui_color sw) {
    if (!t || t->n >= CUI_LINE_PLOT_MAX_SERIES) return;
    t->label[t->n] = label;
    t->value[t->n] = value;
    t->sw[t->n] = sw;
    t->n++;
}

static void lp_tip_draw(cui_ctx *ui, const lp_tip *t) {
    if (!t || t->alpha <= 0.01f || !t->title) return;
    float fs = ui->theme.text_sm, pad = 10, lh = 18;
    float fh = cui__font_line_height(ui, CUI_FONT_MEDIUM, fs);
    float w = cui__text_width(ui, CUI_FONT_MEDIUM, fs, t->title, -1, false);
    for (int k = 0; k < t->n; k++) {
        float lw = t->label[k] ? cui__text_width(ui, CUI_FONT_BODY, fs, t->label[k], -1, false) : 0;
        float vw = t->value[k] ? cui__text_width(ui, CUI_FONT_MEDIUM, fs, t->value[k], -1, true) : 0;
        w = CUI_MAX(w, (t->sw[k].a ? 14 : 0) + lw + 18 + vw);
    }
    float W = w + pad * 2, H = pad * 2 + lh * (float)(1 + t->n) + (t->n ? 2 : 0);
    float x = t->x + 14, y = t->y - H - 10;
    if (x + W > t->bounds.x + t->bounds.w + 20) x = t->x - 14 - W;
    if (y < t->bounds.y - 30) y = t->y + 18;
    cui_rect r = { x, y, W, H };
    cui__push_xform(ui, 1, 0, 0, t->alpha, 0, 0);
    cui__draw_elevation(ui, r, CUI_CORNERS(12), CUI_ELEVATION_RAISED, 1);
    cui_draw_rect_border(ui, r, CUI_CORNERS(12), CUI_C(ui, SURFACE_RAISED),
                         ui->mode == CUI_THEME_DARK ? CUI_C(ui, BORDER) : cui__rgba(0, 0, 0, 18), 1);
    float ty = y + pad;
    cui__draw_text_line(ui, CUI_FONT_MEDIUM, fs, x + pad, ty + (lh - fh) * 0.5f,
                        CUI_C(ui, FOREGROUND), t->title, -1, false);
    ty += lh + 2;
    for (int k = 0; k < t->n; k++) {
        float lx = x + pad;
        if (t->sw[k].a) {
            cui_draw_rect(ui, (cui_rect){ lx, ty + lh * 0.5f - 4, 8, 8 }, CUI_CORNERS(2.5f), t->sw[k]);
            lx += 14;
        }
        if (t->label[k])
            cui__draw_text_line(ui, CUI_FONT_BODY, fs, lx, ty + (lh - fh) * 0.5f,
                                CUI_C(ui, TEXT_SECONDARY), t->label[k], -1, false);
        if (t->value[k]) {
            float vw = cui__text_width(ui, CUI_FONT_MEDIUM, fs, t->value[k], -1, true);
            cui__draw_text_line(ui, CUI_FONT_MEDIUM, fs, x + W - pad - vw, ty + (lh - fh) * 0.5f,
                                CUI_C(ui, FOREGROUND), t->value[k], -1, true);
        }
        ty += lh;
    }
    cui__pop_xform(ui);
}

/* 图例前的小色条。 */
static void lp_swatch_paint(cui_ctx *ui, cui_node *n, void *data) {
    cui_color c = *(const cui_color *)data;
    cui_rect r = n->rect;
    float h = CUI_MIN(2.0f, r.h);
    cui_draw_rect(ui, (cui_rect){ r.x, r.y + (r.h - h) * 0.5f, r.w, h }, CUI_CORNERS(h * 0.5f), c);
}

/* ========================================================================== */
/*  二点五、折线自绘光栅器（不经过 cui_draw_polyline）                          */
/* ========================================================================== */
/*
 * 为什么不用 cui_draw_polyline：
 *   它把折线展开成“每顶点法线均值”的一条三角带。尖峰/尖谷处相邻线段近乎
 *   反向，两条法线均值长度 |avg| 趋近 0，而它的斜接公式用的是 1/d2（d2 是
 *   均值长度的平方）：d2 很小时只把 1/d2 夹到 25、再乘一个本来就接近 0 的
 *   均值，得到的外扩量仍然接近 0 —— 拐点处截面被捏成零，陡峭线段就断成
 *   一节一节的虚线（用户截图的根因）。
 *
 * 这里改成像素级光栅化（与 widget/cui_logview_view.c 的标注虚线同一套思路）：
 *   · 每条线段视作“圆头胶囊笔刷”：到线段距离 <= 线宽/2 的点都在笔刷内；
 *   · 相邻线段共享端点，圆头在拐点处自然融合，180° 折返也不会出现缺口或
 *     斜接拉长；胶囊是平移不变的，线宽严格恒为 2*radius；
 *   · 线段中段（像素完整落在两端垂面之间）用解析覆盖率：把像素看成一个
 *     单位正方形，计算它与半宽 radius 的无限长条带的面积交集。相邻法线
 *     投影是两段均匀分布之和，其 CDF 是分段二次函数，覆盖率连续变化、
 *     与斜率无关——小角度斜线不会像固定 4×4 网格那样被量化成 0.25 级
 *     台阶（忽粗忽细/发糊）；弯折端帽处像素很少，用 8×8 子采样计算圆头
 *     胶囊覆盖率。两条路径都写进本折线的覆盖率缓冲并取并集（max），重叠
 *     线段不会重复叠加变深，最后按物理像素交给 cui_draw_pixel_samples
 *     （公开 API，主体像素实色、边缘按覆盖率线性过渡）。
 *   · 颜色走主题令牌/系列色原值，覆盖率只乘到 alpha 上，不改变线上颜色；
 *     像素坐标按当前 DPI 缩放换算成物理像素，与裁剪区一致。
 */

#define LP_CAP_SS 8

typedef struct lp_rast {
    uint8_t *cov;             /* w*h 个像素的覆盖率（0..255） */
    int w, h;                 /* 覆盖率缓冲尺寸（物理像素） */
    int ox, oy;               /* 缓冲左上角对应的物理像素坐标 */
    float scale;              /* 逻辑点 -> 物理像素 */
} lp_rast;

/* 一条线段的预计算几何：单位方向、单位法线、长度与端帽像素判定用的半宽。 */
typedef struct lp_seg_geom {
    float ax, ay, bx, by;
    float len, ux, uy, nx, ny;  /* 单位方向与单位法线 */
    float half;                 /* 像素投影到线段方向上的半宽（像素） */
    float radius;               /* 胶囊半径（像素） */
    float r2;
    float cdf_a, cdf_b;         /* 法线方向上单位像素投影的两个半宽（a >= b） */
} lp_seg_geom;

/* 点到线段距离的平方（退化线段按到端点距离算）。 */
static float lp_dist2_seg(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay;
    float l2 = vx * vx + vy * vy;
    float t = l2 > 1e-8f ? ((px - ax) * vx + (py - ay) * vy) / l2 : 0.0f;
    if (t < 0.0f) t = 0.0f;
    else if (t > 1.0f) t = 1.0f;
    float dx = px - (ax + vx * t), dy = py - (ay + vy * t);
    return dx * dx + dy * dy;
}

/* 分配/复用一个覆盖整个绘图区的覆盖率缓冲。分配失败返回 false（调用方跳过折线）。 */
static bool lp_rast_begin(cui_ctx *ui, cui_rect plot, lp_rast *r) {
    memset(r, 0, sizeof *r);
    float s = cui_dpi_scale(ui);
    if (s <= 0.0f) return false;
    int x0 = (int)floorf(plot.x * s);
    int y0 = (int)floorf(plot.y * s);
    int x1 = (int)ceilf((plot.x + plot.w) * s);
    int y1 = (int)ceilf((plot.y + plot.h) * s);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0) return false;
    /* 极端窗口尺寸下保护帧内存：超过约 8M 像素就不画折线（正常窗口远小于此） */
    if ((long long)w * (long long)h > 8LL * 1024 * 1024) return false;
    uint8_t *cov = (uint8_t *)cui__frame_alloc(ui, (size_t)w * (size_t)h);
    if (!cov) return false;
    r->cov = cov;
    r->w = w;
    r->h = h;
    r->ox = x0;
    r->oy = y0;
    r->scale = s;
    return true;
}

/* 两段均匀分布 U[-a,a] + U[-b,b]（a >= b >= 0）的累积分布函数。
 * 它正好是“单位像素在法线方向上的投影”分布：像素内的点对法线坐标的贡献
 * 就是两个独立均匀量之和，所以条带与像素的面积交集可直接用 CDF 相减。 */
static float lp_sum_cdf(float w, float a, float b) {
    if (a <= 1e-6f) return w < 0.0f ? 0.0f : 1.0f;
    if (b <= 1e-6f) {
        float t = (w + a) / (2.0f * a);
        return t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    }
    float s = a + b;
    if (w <= -s) return 0.0f;
    if (w >= s) return 1.0f;
    if (w <= b - a) {
        float t = w + s;
        return (t * t) / (8.0f * a * b);
    }
    if (w <= a - b) return (w + a) / (2.0f * a);
    float t = s - w;
    return 1.0f - (t * t) / (8.0f * a * b);
}

/* 像素（中心到线段有符号距离 d）被半宽 radius 无限长条带覆盖的面积比例。 */
static float lp_strip_coverage(const lp_seg_geom *g, float d) {
    float hi = lp_sum_cdf(g->radius - d, g->cdf_a, g->cdf_b);
    float lo = lp_sum_cdf(-g->radius - d, g->cdf_a, g->cdf_b);
    float c = hi - lo;
    if (c < 0.0f) c = 0.0f;
    else if (c > 1.0f) c = 1.0f;
    return c;
}

/* 单个物理像素对胶囊线段的覆盖率（0..255）。
 * 像素完全落在线段两端垂面之间时用解析条带覆盖率（连续、无采样台阶）；
 * 靠近端点/端帽的少量像素用 8×8 子采样求圆头胶囊的精确覆盖率。 */
static uint8_t lp_cover_pixel(const lp_seg_geom *g, float px0, float py0) {
    float cx = px0 + 0.5f, cy = py0 + 0.5f;
    if (g->len > 1e-4f) {
        float s = (cx - g->ax) * g->ux + (cy - g->ay) * g->uy;
        if (s - g->half >= 0.0f && s + g->half <= g->len) {
            float d = (cx - g->ax) * g->nx + (cy - g->ay) * g->ny;
            int v = (int)(lp_strip_coverage(g, d) * 255.0f + 0.5f);
            return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
    }
    int sum = 0;
    for (int sy = 0; sy < LP_CAP_SS; sy++) {
        float py = py0 + ((float)sy + 0.5f) * (1.0f / (float)LP_CAP_SS);
        for (int sx = 0; sx < LP_CAP_SS; sx++) {
            float px = px0 + ((float)sx + 0.5f) * (1.0f / (float)LP_CAP_SS);
            if (lp_dist2_seg(px, py, g->ax, g->ay, g->bx, g->by) <= g->r2) sum++;
        }
    }
    if (sum <= 0) return 0;
    return (uint8_t)((sum * 255 + 32) / (LP_CAP_SS * LP_CAP_SS));
}

/* 把一个胶囊线段（圆头、半径 radius，物理像素坐标）累加进覆盖率缓冲。
 * 沿主轴（水平/垂直）逐列/逐行扫，只检查线宽带内的候选像素；像素中心先做
 * 一次距离粗筛，真正落在带内/边界的像素再算精确覆盖率。 */
static void lp_rast_segment(lp_rast *r, float ax, float ay, float bx, float by, float radius) {
    uint8_t *cov = r->cov;
    const int bw = r->w, bh = r->h, ox = r->ox, oy = r->oy;
    const float reach = radius + 0.75f;
    const float reach2 = reach * reach;
    const float pad = radius + 1.0f;
    float dx = bx - ax, dy = by - ay;

    lp_seg_geom g;
    memset(&g, 0, sizeof g);
    g.ax = ax; g.ay = ay; g.bx = bx; g.by = by;
    g.radius = radius;
    g.r2 = radius * radius;
    g.len = sqrtf(dx * dx + dy * dy);
    if (g.len > 1e-4f) {
        g.ux = dx / g.len;
        g.uy = dy / g.len;
    } else {
        g.ux = 1.0f;
        g.uy = 0.0f;
        g.len = 0.0f;
    }
    g.nx = -g.uy;
    g.ny = g.ux;
    g.half = 0.5f * (fabsf(g.ux) + fabsf(g.uy));
    /* 像素在法线方向的投影：两段均匀分布半宽为 |nx|/2 与 |ny|/2。 */
    float na = fabsf(g.nx) * 0.5f, nb = fabsf(g.ny) * 0.5f;
    g.cdf_a = na > nb ? na : nb;
    g.cdf_b = na > nb ? nb : na;

    if (fabsf(dx) >= fabsf(dy)) {
        /* 横向为主：逐像素列扫，列内按 1px 宽的竖带取候选行 */
        float xmin = fminf(ax, bx) - pad, xmax = fmaxf(ax, bx) + pad;
        int lx0 = (int)floorf(xmin) - ox;
        int lx1 = (int)ceilf(xmax) - ox;
        if (lx0 < 0) lx0 = 0;
        if (lx1 > bw - 1) lx1 = bw - 1;
        for (int lx = lx0; lx <= lx1; lx++) {
            float px0 = (float)(ox + lx);
            float cx = px0 + 0.5f;
            float t = fabsf(dx) > 1e-6f ? (cx - ax) / dx : 0.0f;
            if (t < 0.0f) t = 0.0f;
            else if (t > 1.0f) t = 1.0f;
            float cy = ay + dy * t;
            int ly0 = (int)floorf(cy - pad) - oy;
            int ly1 = (int)ceilf(cy + pad) - oy;
            if (ly0 < 0) ly0 = 0;
            if (ly1 > bh - 1) ly1 = bh - 1;
            for (int ly = ly0; ly <= ly1; ly++) {
                float py0 = (float)(oy + ly);
                float ccy = py0 + 0.5f;
                if (lp_dist2_seg(cx, ccy, ax, ay, bx, by) > reach2) continue;
                uint8_t v = lp_cover_pixel(&g, px0, py0);
                if (v) {
                    int idx = ly * bw + lx;
                    if (v > cov[idx]) cov[idx] = v;
                }
            }
        }
    } else {
        /* 纵向为主：逐像素行扫，行内按 1px 宽的横带取候选列 */
        float ymin = fminf(ay, by) - pad, ymax = fmaxf(ay, by) + pad;
        int ly0 = (int)floorf(ymin) - oy;
        int ly1 = (int)ceilf(ymax) - oy;
        if (ly0 < 0) ly0 = 0;
        if (ly1 > bh - 1) ly1 = bh - 1;
        for (int ly = ly0; ly <= ly1; ly++) {
            float py0 = (float)(oy + ly);
            float cy = py0 + 0.5f;
            float t = fabsf(dy) > 1e-6f ? (cy - ay) / dy : 0.0f;
            if (t < 0.0f) t = 0.0f;
            else if (t > 1.0f) t = 1.0f;
            float cx = ax + dx * t;
            int lx0 = (int)floorf(cx - pad) - ox;
            int lx1 = (int)ceilf(cx + pad) - ox;
            if (lx0 < 0) lx0 = 0;
            if (lx1 > bw - 1) lx1 = bw - 1;
            for (int lx = lx0; lx <= lx1; lx++) {
                float px0 = (float)(ox + lx);
                float ccx = px0 + 0.5f;
                if (lp_dist2_seg(ccx, cy, ax, ay, bx, by) > reach2) continue;
                uint8_t v = lp_cover_pixel(&g, px0, py0);
                if (v) {
                    int idx = ly * bw + lx;
                    if (v > cov[idx]) cov[idx] = v;
                }
            }
        }
    }
}

/* 把覆盖率缓冲里的非零像素按块提交给 cui_draw_pixel_samples。调用方给出
 * 需要扫描的逻辑像素包围盒（已转成缓冲内局部下标），避免全图扫描。 */
static void lp_rast_emit(cui_ctx *ui, const lp_rast *r, cui_color col,
                         int lx0, int ly0, int lx1, int ly1) {
    if (lx0 < 0) lx0 = 0;
    if (ly0 < 0) ly0 = 0;
    if (lx1 > r->w - 1) lx1 = r->w - 1;
    if (ly1 > r->h - 1) ly1 = r->h - 1;
    if (lx0 > lx1 || ly0 > ly1) return;
    enum { LP_SAMPLE_CHUNK = 1024 };
    cui_pixel_sample buf[LP_SAMPLE_CHUNK];
    int n = 0;
    for (int ly = ly0; ly <= ly1; ly++) {
        const uint8_t *row = r->cov + (size_t)ly * (size_t)r->w;
        for (int lx = lx0; lx <= lx1; lx++) {
            uint8_t s = row[lx];
            if (!s) continue;
            buf[n].x = r->ox + lx;
            buf[n].y = r->oy + ly;
            buf[n].coverage = (float)s * (1.0f / 255.0f);
            if (++n == LP_SAMPLE_CHUNK) {
                cui_draw_pixel_samples(ui, buf, n, col);
                n = 0;
            }
        }
    }
    if (n > 0) cui_draw_pixel_samples(ui, buf, n, col);
}

/* 画一条折线（逻辑点坐标）：清覆盖率缓冲 -> 逐段胶囊光栅化 -> 整条一次提交。
 * 线宽换算成物理像素后交给半径，粗细在全线（含尖角、端点）严格一致。 */
static void lp_rast_polyline(cui_ctx *ui, lp_rast *r, const cui_vec2 *pts, int n,
                             float thick, cui_color col) {
    if (!r->cov || n < 2) return;
    float radius = thick * r->scale * 0.5f;
    if (radius <= 0.05f) return;
    float minx = pts[0].x, maxx = pts[0].x, miny = pts[0].y, maxy = pts[0].y;
    for (int i = 1; i < n; i++) {
        minx = CUI_MIN(minx, pts[i].x); maxx = CUI_MAX(maxx, pts[i].x);
        miny = CUI_MIN(miny, pts[i].y); maxy = CUI_MAX(maxy, pts[i].y);
    }
    /* 只需要清包围盒内的像素；先把包围盒换算成缓冲内下标并夹到边界 */
    float pad = radius + 1.0f;
    int lx0 = (int)floorf(minx * r->scale - pad) - r->ox;
    int ly0 = (int)floorf(miny * r->scale - pad) - r->oy;
    int lx1 = (int)ceilf(maxx * r->scale + pad) - r->ox;
    int ly1 = (int)ceilf(maxy * r->scale + pad) - r->oy;
    if (lx0 < 0) lx0 = 0;
    if (ly0 < 0) ly0 = 0;
    if (lx1 > r->w - 1) lx1 = r->w - 1;
    if (ly1 > r->h - 1) ly1 = r->h - 1;
    if (lx0 > lx1 || ly0 > ly1) return;
    for (int ly = ly0; ly <= ly1; ly++)
        memset(r->cov + (size_t)ly * (size_t)r->w + (size_t)lx0, 0,
               (size_t)(lx1 - lx0 + 1));

    for (int i = 0; i + 1 < n; i++) {
        float ax = pts[i].x * r->scale, ay = pts[i].y * r->scale;
        float bx = pts[i + 1].x * r->scale, by = pts[i + 1].y * r->scale;
        lp_rast_segment(r, ax, ay, bx, by, radius);
    }
    lp_rast_emit(ui, r, col, lx0, ly0, lx1, ly1);
}

/* 圆点标记的像素级抗锯齿圆盘：内部像素整覆盖、边界像素 4×4 子采样统计
 * 落在圆内的比例，按物理像素交给 cui_draw_pixel_samples。外圈实心圆与空心
 * 圆圈（实心圆盘 + 背景色内圆盘）共用这一条路径，边缘比圆角矩形更圆润，
 * 也与折线光栅器一样不受 DPI 缩放影响。 */
static void lp_draw_disc(cui_ctx *ui, float cx, float cy, float r, cui_color col) {
    float s = cui_dpi_scale(ui);
    if (s <= 0.0f) return;
    float pcx = cx * s, pcy = cy * s, pr = r * s;
    if (pr <= 0.04f) return;
    int x0 = (int)floorf(pcx - pr) - 1, x1 = (int)ceilf(pcx + pr) + 1;
    int y0 = (int)floorf(pcy - pr) - 1, y1 = (int)ceilf(pcy + pr) + 1;
    const float full_r = pr - 0.71f;
    const float none_r = pr + 0.71f;
    const float full2 = full_r > 0.0f ? full_r * full_r : -1.0f;
    const float none2 = none_r * none_r;
    const float r2 = pr * pr;
    enum { LP_DISC_CHUNK = 256 };
    cui_pixel_sample buf[LP_DISC_CHUNK];
    int n = 0;
    for (int py = y0; py <= y1; py++) {
        for (int px = x0; px <= x1; px++) {
            float dx = (float)px + 0.5f - pcx;
            float dy = (float)py + 0.5f - pcy;
            float d2 = dx * dx + dy * dy;
            float cov;
            if (d2 <= full2) {
                cov = 1.0f;
            } else if (d2 >= none2) {
                continue;
            } else {
                int hits = 0;
                for (int sy = 0; sy < 4; sy++) {
                    float syy = (float)py + ((float)sy + 0.5f) * 0.25f - pcy;
                    for (int sx = 0; sx < 4; sx++) {
                        float sxx = (float)px + ((float)sx + 0.5f) * 0.25f - pcx;
                        if (sxx * sxx + syy * syy <= r2) hits++;
                    }
                }
                if (!hits) continue;
                cov = (float)hits * (1.0f / 16.0f);
            }
            buf[n].x = px;
            buf[n].y = py;
            buf[n].coverage = cov;
            if (++n == LP_DISC_CHUNK) {
                cui_draw_pixel_samples(ui, buf, n, col);
                n = 0;
            }
        }
    }
    if (n > 0) cui_draw_pixel_samples(ui, buf, n, col);
}

/* ========================================================================== */
/*  三、画布绘制                                                              */
/* ========================================================================== */

static void lp_paint_fn(cui_ctx *ui, cui_node *n, void *data) {
    lp_paint *p = (lp_paint *)data;
    cui_rect r = n->rect;
    if (p->wheel_on) cui__paint_wheel_hit(ui, p->wheel, r);
    lp_geo g = lp_geo_layout(r, p->axis_w, p->span);
    if (g.plot.w <= 10.0f || g.plot.h <= 10.0f) return;
    float fs = cui__fs(ui, ui->theme.text_xs);
    cui_color muted = CUI_C(ui, TEXT_MUTED);

    if (p->npts <= 0 || !p->vals) {
        const char *empty = "暂无数据";
        float ew = cui__text_width(ui, CUI_FONT_BODY, fs, empty, -1, false);
        cui__draw_text_line(ui, CUI_FONT_BODY, fs, g.plot.x + (g.plot.w - ew) * 0.5f,
                            g.plot.y + (g.plot.h - cui__font_line_height(ui, CUI_FONT_BODY, fs)) * 0.5f,
                            muted, empty, -1, false);
        return;
    }

    /* ---- Y 轴网格与右侧刻度 ---- */
    float glo, ghi, gstep;
    cui__nice_range(p->ylo, p->yhi, CUI_MAX(2, (int)(g.plot.h / 40.0f)), &glo, &ghi, &gstep);
    if (gstep > 0)
        for (float v = glo; v <= p->yhi + gstep * 0.01f; v += gstep) {
            if (v < p->ylo - gstep * 0.01f) continue;
            float y = lp_y_of(p, &g, v);
            cui_draw_rect(ui, (cui_rect){ g.plot.x, y - 0.5f, g.plot.w, 1 }, CUI_CORNERS(0),
                          CUI_C(ui, BORDER_SUBTLE));
            /* 右对齐到组件右边界（与绘图区贴左边界等 pad，右侧不再留空） */
            cui__draw_text_at(ui, CUI_FONT_BODY, fs, r.x + r.w, y,
                              CUI__AT_RIGHT, muted, cui__fmt_value(ui, p->format, v), true);
        }

    /* ---- X 轴竖线与标签 ---- */
    for (int k = 0; k < p->nlab; k++) {
        float x = g.plot.x + p->lab[k].x;
        cui_draw_rect(ui, (cui_rect){ x - 0.5f, g.plot.y, 1, g.plot.h }, CUI_CORNERS(0),
                      cui_alpha(CUI_C(ui, BORDER_SUBTLE), 0.6f));
        cui__draw_text_at(ui, CUI_FONT_BODY, fs, x, g.plot.y + g.plot.h + LP_AXIS_H * 0.5f + 2,
                          CUI__AT_CENTER, muted, p->lab[k].s, false);
    }
    cui_draw_rect(ui, (cui_rect){ g.plot.x, g.plot.y + g.plot.h - 0.5f, g.plot.w, 1 }, CUI_CORNERS(0),
                  CUI_C(ui, BORDER));

    /* ---- 折线：稀疏连真实点；密集用每像素列 min/max 包络且跨列连续 ----
     * 用本地自绘光栅器（lp_rast_polyline）而不是 cui_draw_polyline：详见
     * 「二点五、折线自绘光栅器」的说明（尖角不再被斜接捏成虚线）。 */
    cui_push_clip(ui, g.plot);
    lp_rast rast;
    bool have_rast = lp_rast_begin(ui, g.plot, &rast);
    int cap = p->merged ? (2 * p->npts + 2) : CUI_MAX(1, p->npts + 1);
    cui_vec2 *pts = cui__frame_alloc(ui, sizeof(cui_vec2) * (size_t)cap);
    for (int s = 0; s < p->series_count; s++) {
        int m = 0;
        if (p->merged) {
            const float *vmin = p->vals + (size_t)s * (size_t)p->npts;
            const float *vmax = p->vmaxs + (size_t)s * (size_t)p->npts;
            float prevY = 0; bool have = false;
            for (int k = 0; k < p->npts; k++) {
                float a = vmin[k];
                if (a != a) continue;             /* 空列跳过，跨列仍连续 */
                float b = vmax[k];
                float ya = lp_y_of(p, &g, a), yb = lp_y_of(p, &g, b);
                float x = g.plot.x + (float)k + 0.5f;
                float first, second;
                if (!have) { first = ya; second = yb; }
                else if (fabsf(prevY - ya) <= fabsf(prevY - yb)) { first = ya; second = yb; }
                else { first = yb; second = ya; }
                pts[m++] = (cui_vec2){ x, first };
                if (second != first) pts[m++] = (cui_vec2){ x, second };
                prevY = second; have = true;
            }
            if (m >= 2) {
                if (have_rast) lp_rast_polyline(ui, &rast, pts, m, LP_LINE_W, p->col[s]);
            } else if (m == 1)
                cui_draw_rect(ui, (cui_rect){ pts[0].x - 1.0f, pts[0].y - 1.0f, 2.0f, 2.0f },
                              CUI_CORNERS(1.0f), p->col[s]);
        } else {
            const float *vals = p->vals + (size_t)s * (size_t)p->npts;
            for (int k = 0; k <= p->npts; k++) {
                float v = k < p->npts ? vals[k] : NAN;
                if (v == v) {
                    float x = g.plot.x + (float)(p->xs[k] - p->first) * g.cw;
                    pts[m++] = (cui_vec2){ x, lp_y_of(p, &g, v) };
                } else {
                    if (m >= 2) {
                        if (have_rast) lp_rast_polyline(ui, &rast, pts, m, LP_LINE_W, p->col[s]);
                    } else if (m == 1)
                        cui_draw_rect(ui, (cui_rect){ pts[0].x - 1.0f, pts[0].y - 1.0f, 2.0f, 2.0f },
                                      CUI_CORNERS(1.0f), p->col[s]);
                    m = 0;
                }
            }
        }
    }
    /* 空心圆点标记：外圈系列色 + 内圈背景色，盖在折线上，缩放越大圆越大（有上限）。
     * 鼠标吸附高亮的那一个点留到十字线之后画成实心，避免准线把圆心切暗。 */
    float marker_r = lp_marker_radius(g.cw);
    if (marker_r > 0) {
        cui_color bg = CUI_C(ui, BACKGROUND);
        float ir = marker_r - LP_LINE_W;   /* 圈线粗细与折线一致 */
        if (ir < 0.4f) ir = 0.4f;
        for (int s = 0; s < p->series_count; s++) {
            const float *vals = p->vals + (size_t)s * (size_t)p->npts;
            for (int k = 0; k < p->npts; k++) {
                float v = vals[k];
                if (v != v) continue;
                if (p->hover_s == s && p->hover == p->i0 + k) continue;
                float x = g.plot.x + (float)(p->xs[k] - p->first) * g.cw;
                float y = lp_y_of(p, &g, v);
                if (x < g.plot.x - marker_r || x > g.plot.x + g.plot.w + marker_r ||
                    y < g.plot.y - marker_r || y > g.plot.y + g.plot.h + marker_r)
                    continue;
                lp_draw_disc(ui, x, y, marker_r, p->col[s]);
                lp_draw_disc(ui, x, y, ir, bg);
            }
        }
    }
    cui_pop_clip(ui);

    /* ---- 十字准线、水平读数与提示气泡 ---- */
    if (p->hover >= 0 && p->tip.alpha > 0.01f) {
        cui_color hair = cui_alpha(CUI_C(ui, BORDER_STRONG), p->tip.alpha);
        float x = p->hover_x;
        if (x >= g.plot.x && x <= g.plot.x + g.plot.w)
            cui_draw_rect(ui, (cui_rect){ x - 0.5f, g.plot.y, 1, g.plot.h }, CUI_CORNERS(0), hair);
        if (p->hy && p->hover_y >= g.plot.y && p->hover_y <= g.plot.y + g.plot.h) {
            cui_draw_rect(ui, (cui_rect){ g.plot.x, p->hover_y - 0.5f, g.plot.w, 1 }, CUI_CORNERS(0), hair);
            float v = p->ylo + (g.plot.y + g.plot.h - p->hover_y) / g.plot.h * (p->yhi - p->ylo);
            const char *s = cui__fmt_value(ui, p->format, v);
            float tw = cui__text_width(ui, CUI_FONT_MEDIUM, fs, s, -1, true) + 10.0f;
            /* 读数标签右缘与刻度同齐：贴组件右边界，不越过边界（轴窄时向左压进绘图区一点） */
            cui_rect tag = { r.x + r.w - tw, p->hover_y - 9, tw, 18 };
            cui_draw_rect(ui, tag, CUI_CORNERS(4), cui_alpha(CUI_C(ui, FOREGROUND), p->tip.alpha));
            cui__draw_text_at(ui, CUI_FONT_MEDIUM, fs, tag.x + 5, p->hover_y, CUI__AT_LEFT,
                              cui_alpha(CUI_C(ui, BACKGROUND), p->tip.alpha), s, true);
        }
    }
    /* 吸附点的实心圆点：画在十字线之上，与参考波形一致（悬浮圆圈变实心）。 */
    if (marker_r > 0 && p->hover_s >= 0 && p->hover_s < p->series_count &&
        p->hover >= p->i0 && p->hover < p->i0 + p->npts) {
        int k = p->hover - p->i0;
        float v = p->vals[(size_t)p->hover_s * (size_t)p->npts + (size_t)k];
        if (v == v) {
            float x = g.plot.x + (float)(p->xs[k] - p->first) * g.cw;
            float y = lp_y_of(p, &g, v);
            cui_push_clip(ui, g.plot);
            lp_draw_disc(ui, x, y, marker_r, p->col[p->hover_s]);
            cui_pop_clip(ui);
        }
    }
    lp_tip_draw(ui, &p->tip);
}

/* ========================================================================== */
/*  四、构建一帧（布局 + 交互 + 快照）                                         */
/* ========================================================================== */

cui_line_plot_result cui_line_plot_ex(cui_ctx *ui, const char *id, cui_line_plot *plot,
                                      const cui_line_plot_opts *o) {
    cui_line_plot_result out;
    memset(&out, 0, sizeof out);
    out.hover = -1;
    if (!ui || !plot || plot->series_count <= 0 || plot->series_count > CUI_LINE_PLOT_MAX_SERIES)
        return out;

    cui_line_plot_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    const char *id_str = id && id[0] ? id : "line-plot";
    cui_push_id(ui, id_str);

    cui_id state_id = cui_make_id(ui, "state");
    lp_view *st = (lp_view *)cui_state(ui, state_id, sizeof *st);
    if (!st->init) {
        memset(st, 0, sizeof *st);
        st->init = true;
        st->auto_fit = true;
        st->auto_scroll = true;
        st->y_lock = false;
        st->ylo = 0.0f;
        st->yhi = 1.0f;
        st->axis_w = 56.0f;
        st->hover = st->shown = -1;
        st->span = 0;
        st->first = 0;
    }

    cui_id plot_id = cui_make_id(ui, "plot");
    cui_id wid = plot_id ^ 0x4C504C54u;
    cui_interact r = cui__interact(ui, plot_id, CUI_IF_FOCUSABLE | CUI_IF_DRAG);
    cui_rect pr = cui__prev_rect(ui, plot_id);

    float header_h = LP_HEADER_H;
    bool fixed_h = o->height > 0;
    float total_h = fixed_h ? o->height : 0.0f;
    if (fixed_h && total_h < header_h + 60.0f) total_h = header_h + 60.0f;
    float plot_h = fixed_h ? total_h - header_h : (pr.h > 0 ? pr.h : 260.0f);

    int count = plot->point_count;
    bool time_mode = plot->x_mode == CUI_LINE_PLOT_X_TIME;
    double x_lo = lp_x_lo(plot), x_hi = lp_x_hi(plot);
    double range = x_hi - x_lo;
    double axis_w_prev = st->axis_w > 0 ? (double)st->axis_w : 56.0;
    cui_rect rr = (pr.w > 0 && pr.h > 0) ? pr
                 : (cui_rect){ 0, 0, pr.w > 0 ? pr.w : 600, plot_h };
    lp_geo g = lp_geo_layout(rr, (float)axis_w_prev, st->span > 0 ? st->span : 1.0);
    double default_span = time_mode ? 10.0 : g.plot.w / 9.0;
    if (default_span < (time_mode ? 0.05 : 1.0)) default_span = time_mode ? 0.05 : 1.0;
    double min_span = time_mode ? 0.05 : CUI_MIN(8.0, (double)CUI_MAX(1, count));
    double max_span = CUI_MAX(min_span, range);
    int fit_limit = o->auto_fit_limit > 0 ? o->auto_fit_limit : CUI_LINE_PLOT_AUTO_FIT_MAX;
    bool fit_allowed = count > 0 && count <= fit_limit;
    double fit_eps = 1e-6 * CUI_MAX(1.0, range);

    bool first_layout = !st->sized && pr.w > 0;
    if (first_layout) st->sized = true;

    /* ---- 数据变化：清空 / X 自动缩放（全部波形铺满画布）/ 跟随最新 ----
     * auto_fit 仅在 auto_scroll 开启且点数未超上限时有效；点数超过上限时自动关闭，
     * 退回默认滚动窗口（index 为 plot 宽 / 9，time 为 10 秒），避免每帧渲染全部数据。
     * 关闭自动滚动后 first/span 冻结，新点不改变视图。 */
    if (count == 0) {
        st->first = 0;
        st->auto_fit = true;
        st->span = default_span;
    } else {
        if (st->auto_fit && (!fit_allowed || !st->auto_scroll)) {
            st->auto_fit = false;
            st->span = default_span;   /* 超上限或停自动滚动：回到默认窗口 */
        }
        if (st->auto_fit) {
            st->span = range > 0 ? range : default_span;
        } else if (st->span <= 0.0) {
            st->span = CUI_MIN(range > 0 ? range : default_span, default_span);
        }
        st->span = CUI_CLAMP(st->span, min_span, max_span);
        if (st->auto_scroll) st->first = x_hi - st->span;
    }
    if (st->span <= 0.0) st->span = default_span;
    g = lp_geo_layout(rr, (float)axis_w_prev, st->span);

    /* ---- 滚轮：以指针为中心缩放；Shift/横向滚轮平移 ---- */
    if (!cui_is_disabled(ui) && ui->scroll_target == wid &&
        (ui->scroll_dy != 0 || ui->scroll_dx != 0) && pr.w > 0) {
        float at = (float)CUI_CLAMP((double)((cui__wheel_point(ui, wid).x - g.plot.x) / g.plot.w), 0.0, 1.0);
        if (ui->scroll_dx != 0 || (ui->mods & CUI_MOD_SHIFT)) {
            double dx = (double)(ui->scroll_dx != 0 ? ui->scroll_dx : ui->scroll_dy) * st->span * 0.06;
            st->first -= dx;
            st->auto_fit = false;
        } else {
            double anchor = st->first + (double)at * st->span;
            st->span = CUI_CLAMP(st->span * pow(1.18, -(double)ui->scroll_dy), min_span, max_span);
            st->first = st->auto_scroll ? x_hi - st->span : anchor - (double)at * st->span;
            st->auto_fit = false;
            /* 缩放到最小（跨度到达全部数据范围）且自动滚动开着、点数未超上限：
             * 重新开启 X 自动缩放，把所有波形呈现在画布中并随新数据继续铺满。 */
            if (st->auto_scroll && fit_allowed && st->span >= max_span - fit_eps) {
                st->auto_fit = true;
                st->span = CUI_CLAMP(range > 0 ? range : default_span, min_span, max_span);
                st->first = x_hi - st->span;
            }
        }
        ui->scroll_dx = ui->scroll_dy = 0;
        g = lp_geo_layout(rr, (float)axis_w_prev, st->span);
    }

    /* ---- 拖动平移（绝对坐标抓取偏移，越界不积误差） ---- */
    if (r.active && ui->mdown[0] && pr.w > 0) {
        if (ui->mpressed[0]) {
            st->press_x = ui->mx;
            st->press_first = st->first;
        }
        st->first = st->press_first - (double)(ui->mx - st->press_x) / (g.cw > 0 ? g.cw : 1.0f);
        cui__set_cursor(ui, CUI_CURSOR_MOVE);
    }

    /* ---- 键盘：聚焦后的十字准线、缩放与回到两端 ---- */
    if (r.focused && count > 0) {
        int step = (ui->mods & CUI_MOD_SHIFT) ? 10 : 1;
        bool moved = false;
        int cur = st->keys ? st->cursor
                           : CUI_CLAMP(lp_upper_bound(plot, st->first + st->span) - 1, 0, count - 1);
        if (cui_key_pressed(ui, CUI_KEY_LEFT))  { cur -= step; moved = true; }
        if (cui_key_pressed(ui, CUI_KEY_RIGHT)) { cur += step; moved = true; }
        if (cui_key_pressed(ui, CUI_KEY_HOME))  { cur = 0; moved = true; }
        if (cui_key_pressed(ui, CUI_KEY_END))   { cur = count - 1; moved = true; }
        if (cui_key_pressed(ui, CUI_KEY_EQUAL)) {
            double anchor = st->first + 0.5 * st->span;
            st->span = CUI_CLAMP(st->span / 1.4, min_span, max_span);
            st->first = st->auto_scroll ? x_hi - st->span : anchor - 0.5 * st->span;
            st->auto_fit = false;
        }
        if (cui_key_pressed(ui, CUI_KEY_MINUS)) {
            double anchor = st->first + 0.5 * st->span;
            st->span = CUI_CLAMP(st->span * 1.4, min_span, max_span);
            st->first = st->auto_scroll ? x_hi - st->span : anchor - 0.5 * st->span;
            st->auto_fit = false;
            if (st->auto_scroll && fit_allowed && st->span >= max_span - fit_eps) {
                st->auto_fit = true;
                st->span = CUI_CLAMP(range > 0 ? range : default_span, min_span, max_span);
                st->first = x_hi - st->span;
            }
        }
        if (cui_key_pressed(ui, CUI_KEY_0)) {
            st->span = CUI_MAX(range, min_span);
            st->first = x_lo;
            st->auto_fit = false;
            if (st->auto_scroll && fit_allowed) {
                st->auto_fit = true;
                st->span = CUI_CLAMP(range > 0 ? range : default_span, min_span, max_span);
                st->first = x_hi - st->span;
            }
        }
        if (moved) {
            st->cursor = CUI_CLAMP(cur, 0, count - 1);
            st->keys = true;
            double cx = lp_x_at(plot, st->cursor);
            if (cx < st->first) st->first = cx;
            if (cx + lp_right_pad(plot) > st->first + st->span)
                st->first = cx + lp_right_pad(plot) - st->span;
        }
    }
    if (ui->mx != ui->pmx || ui->my != ui->pmy) st->keys = false;
    lp_clamp_first(st, plot);

    /* 手动把视图挪离右缘：自动滚动开关跟着关掉。 */
    double eps = 1e-6 * CUI_MAX(1.0, st->span);
    if (st->auto_scroll && count > 0 && (x_hi - (st->first + st->span)) > eps) {
        st->auto_scroll = false;
        st->auto_fit = false;
    }

    /* ---- 外框 + 顶部：导出按钮、右上角图例、最右上角自动滚动开关 ---- */
    const char *fmt = o->format ? cui__frame_strdup(ui, o->format, -1) : "%.2f";
    bool scroll_changed = false, lock_changed = false;
    lp_paint *p = cui__frame_alloc(ui, sizeof *p);
    memset(p, 0, sizeof *p);
    p->series_count = plot->series_count;
    for (int s = 0; s < plot->series_count; s++)
        p->col[s] = lp_color(ui, plot->series[s].color, s);

    cui_box box;
    memset(&box, 0, sizeof box);
    box.id = "box";
    box.dir = CUI_COLUMN;
    box.width = o->width.kind ? o->width : CUI_FILL;
    box.height = fixed_h ? CUI_PX(total_h) : CUI_FILL;
    box.gap = 0;
    box.pad = 0;
    cui_box_begin(ui, &box);

    cui_row(ui, .id = "header", .width = CUI_FILL, .height = CUI_PX(header_h),
            .gap = 10, .pad_left = 2, .pad_right = 2, .align = CUI_ALIGN_CENTER) {
        if (!o->no_lock) {
            if (cui_switch(ui, "锁定Y轴", &st->y_lock))
                lock_changed = true;
        }
        {
            /* 左上角区间读数（紧跟「锁定Y轴」）：ΔX 为画布当前可见 X 跨度，
             * Index 取整（%d），Time 为秒并带单位 s（最多两位小数、去掉尾随 0）；
             * ΔY 为当前 Y 轴显示范围，沿用数值格式 fmt。 */
            char delta[96], dx[40];
            if (time_mode) {
                char num[32];
                snprintf(num, sizeof num, "%.2f", st->span > 0 ? st->span : 0.0);
                char *dot = strchr(num, '.');
                if (dot) {
                    char *e = num + strlen(num) - 1;
                    while (e > dot && *e == '0') *e-- = 0;
                    if (e == dot) *dot = 0;
                }
                snprintf(dx, sizeof dx, u8"ΔX: %ss", num);
            } else {
                snprintf(dx, sizeof dx, u8"ΔX: %d", (int)(st->span + 0.5));
            }
            snprintf(delta, sizeof delta, u8"%s  ΔY: %s", dx,
                     cui__fmt_value(ui, fmt, st->yhi - st->ylo));
            cui_text(ui, delta, .size = 11, .color = CUI_C(ui, TEXT_SECONDARY), .nowrap = true);
        }
        cui_spacer(ui);
        if (!o->no_legend) {
            cui_row(ui, .id = "legend", .width = CUI_FIT, .height = CUI_FIT,
                    .gap = 10, .align = CUI_ALIGN_CENTER) {
                for (int s = 0; s < plot->series_count; s++) {
                    cui_push_id_int(ui, s);
                    cui_row(ui, .id = "item", .width = CUI_FIT, .height = CUI_FIT, .gap = 4,
                            .align = CUI_ALIGN_CENTER) {
                        cui_color *sw = cui__frame_alloc(ui, sizeof *sw);
                        *sw = p->col[s];
                        int sn = cui__node_new(ui, 0);
                        ui->nodes[sn].w = CUI_PX(12);
                        ui->nodes[sn].h = CUI_PX(12);
                        ui->nodes[sn].paint = lp_swatch_paint;
                        ui->nodes[sn].paint_data = sw;
                        cui_text(ui, plot->series[s].name, .size = 11,
                                 .color = CUI_C(ui, TEXT_SECONDARY), .nowrap = true);
                    }
                    cui_pop_id(ui);
                }
            }
        }
        if (!o->no_export) {
            if (cui_button(ui, "导出CSV", .size = CUI_SIZE_SM, .height = 22))
                out.export_clicked = true;
        }
        /* 自定义头部操作按钮：紧跟图例右侧、自动滚动开关左侧；按钮 id 按位区分。 */
        int nact = o->action_count;
        if (nact < 0) nact = 0;
        if (nact > CUI_LINE_PLOT_MAX_ACTIONS) nact = CUI_LINE_PLOT_MAX_ACTIONS;
        if (o->actions && nact > 0) {
            cui_push_id(ui, "actions");
            for (int i = 0; i < nact; i++) {
                const char *label = o->actions[i];
                if (!label || !label[0]) continue;
                cui_push_id_int(ui, i);
                if (cui_button(ui, label, .size = CUI_SIZE_SM, .height = 22,
                               .disabled = (o->action_disabled & (1u << i)) != 0))
                    out.action_clicked |= (1u << i);
                cui_pop_id(ui);
            }
            cui_pop_id(ui);
        }
        if (!o->no_switch) {
            if (cui_switch(ui, "自动滚动", &st->auto_scroll))
                scroll_changed = true;
        }
    }
    if (scroll_changed) {
        st->auto_fit = false;
        /* 重新打开自动滚动时，若当前已缩放到最小（跨度覆盖全部数据）且点数未超上限，
         * 重新开启 X 自动缩放，让全部波形铺满画布。 */
        if (st->auto_scroll && fit_allowed && st->span >= max_span - fit_eps) {
            st->auto_fit = true;
            st->span = CUI_CLAMP(range > 0 ? range : default_span, min_span, max_span);
        }
    }
    if (scroll_changed && st->auto_scroll) {
        if (count > 0) st->first = x_hi - st->span;
    }
    lp_clamp_first(st, plot);

    /* ---- 可见窗口的峰峰值自适应 Y 轴（锁定后冻结开启时的刻度，不再重算） ---- */
    int i0 = lp_lower_bound(plot, st->first);
    int i1 = lp_upper_bound(plot, st->first + st->span);
    if (!st->y_lock) {
        float lo = 1e30f, hi = -1e30f;
        for (int i = i0; i < i1; i++)
            for (int s = 0; s < plot->series_count; s++) {
                float v = lp_value_at(plot, s, i);
                if (v == v) {
                    lo = CUI_MIN(lo, v);
                    hi = CUI_MAX(hi, v);
                }
            }
        if (lo > hi) { lo = 0.0f; hi = 1.0f; }
        if (hi - lo < 1e-6f) { lo -= 0.5f; hi += 0.5f; }
        float pad = (hi - lo) * 0.07f;
        lo -= pad;
        hi += pad;
        st->ylo = lo;
        st->yhi = hi;
    } else if (!(st->yhi > st->ylo)) {
        st->ylo = 0.0f;
        st->yhi = 1.0f;
    }

    /* 右侧 Y 轴宽 = 实际最宽刻度文字 + 绘图区到刻度的间隔；刻度本身右对齐画到组件
     * 右边界，所以轴宽里不再额外留右 pad（与绘图区贴左边界的 pad=0 对称）。
     * 用最终生效的 Y 范围算，锁定 Y 期间宽度也保持稳定。 */
    float y_plot_h = CUI_MAX(10.0f, rr.h - 4.0f - LP_AXIS_H);
    st->axis_w = ceilf(lp_axis_tick_width(ui, st->ylo, st->yhi, fmt, y_plot_h)) + LP_AXIS_GAP;
    g = lp_geo_layout(rr, st->axis_w, st->span);

    /* ---- 十字准线与悬停气泡 ---- */
    float marker_r = lp_marker_radius(g.cw);
    int hover = -1;
    int snap_s = -1;
    bool snap = false;
    if (r.hovered && !r.active && pr.w > 0 && ui->mx >= g.plot.x && ui->mx < g.plot.x + g.plot.w &&
        ui->my >= g.plot.y && ui->my < g.plot.y + g.plot.h) {
        double xm = st->first + (double)(ui->mx - g.plot.x) / (g.cw > 0 ? g.cw : 1.0f);
        int idx = lp_upper_bound(plot, xm) - 1;
        /* 未吸附时取 X 方向更近的一侧样本，避免准线总是停在左侧点。 */
        if (idx + 1 < count && idx >= 0) {
            if (fabs(lp_x_at(plot, idx + 1) - xm) < fabs(xm - lp_x_at(plot, idx))) idx++;
        }
        if (idx >= 0 && idx < count && xm >= x_lo && xm <= x_hi) hover = idx;
        /* 指针靠近某个数据圆圈（2D 距离 <= 圆半径 + 5px）：十字准线吸附到该点，
         * 竖向/横向准线与右侧读数都对齐圆心，对应圆点由绘制阶段画成实心。 */
        if (marker_r > 0.0f && count > 0) {
            float hit = marker_r + 5.0f;
            float best2 = hit * hit;
            int a = CUI_MAX(0, i0 - 1);
            int b = CUI_MIN(count, i1 + 1);
            float yspan = st->yhi - st->ylo;
            if (yspan <= 0.0f) yspan = 1.0f;
            for (int i = a; i < b; i++) {
                float sx = g.plot.x + (float)(lp_x_at(plot, i) - st->first) * g.cw;
                if (sx < g.plot.x - marker_r || sx > g.plot.x + g.plot.w + marker_r) continue;
                for (int s = 0; s < plot->series_count; s++) {
                    float v = lp_value_at(plot, s, i);
                    if (v != v) continue;
                    float sy = g.plot.y + g.plot.h - (v - st->ylo) / yspan * g.plot.h;
                    if (sy < g.plot.y - marker_r || sy > g.plot.y + g.plot.h + marker_r) continue;
                    float dx = ui->mx - sx, dy = ui->my - sy;
                    float d2 = dx * dx + dy * dy;
                    if (d2 < best2) {
                        best2 = d2;
                        snap = true;
                        snap_s = s;
                        hover = i;
                    }
                }
            }
        }
    }
    if (st->keys && r.focused && count > 0) {
        hover = st->cursor;
        snap = false;
        snap_s = -1;
    }
    if (hover >= 0) {
        st->shown = hover;
        st->snap = snap;
        st->hover_s = snap ? snap_s : -1;
    }
    cui__tween(ui, &st->hover_t, hover >= 0 ? 1.0f : 0.0f, hover >= 0 ? 0.12f : 0.2f);
    int shown = st->hover_t > 0.01f && st->shown >= 0 && st->shown < count ? st->shown : -1;

    p->first = st->first;
    p->span = st->span;
    p->ylo = st->ylo;
    p->yhi = st->yhi;
    p->axis_w = st->axis_w;
    p->format = fmt;
    p->hover = shown;
    p->hover_y = ui->my;
    p->hover_s = -1;
    p->hy = hover >= 0 && !st->keys;
    p->wheel = wid;
    p->wheel_on = r.hovered || r.focused;

    if (shown >= 0) {
        const char *lab = lp_label_at(plot, shown);
        if (lab && lab[0]) p->tip.title = cui__frame_strdup(ui, lab, -1);
        else if (time_mode) p->tip.title = lp_fmt_time(ui, lp_x_at(plot, shown), 0);
        else p->tip.title = cui__frame_printf(ui, "#%llu",
                                              (unsigned long long)(plot->base + (unsigned long long)shown + 1));
        p->tip.alpha = st->hover_t;
        p->tip.bounds = rr;
        double hx = lp_x_at(plot, shown);
        p->hover_x = g.plot.x + (float)(hx - st->first) * g.cw;
        /* 吸附状态：十字线横线对齐圆心，气泡贴在吸附点上；淡出阶段沿用上次吸附信息。 */
        bool snap_on = st->snap && !st->keys && st->hover_s >= 0 && st->hover_s < plot->series_count;
        if (snap_on) {
            float v = lp_value_at(plot, st->hover_s, shown);
            if (v == v) {
                p->hover_y = lp_y_of(p, &g, v);
                p->hover_s = st->hover_s;
                p->hy = true;
            } else {
                snap_on = false;
            }
        }
        p->tip.x = snap_on ? p->hover_x : (st->keys ? p->hover_x : ui->mx);
        p->tip.y = snap_on ? p->hover_y : (st->keys ? g.plot.y + g.plot.h * 0.3f : ui->my);
        for (int s = 0; s < plot->series_count; s++) {
            float v = lp_value_at(plot, s, shown);
            lp_tip_row(&p->tip, plot->series[s].name,
                       v == v ? cui__fmt_value(ui, fmt, v) : "—", p->col[s]);
        }
    }

    /* ---- 可见数据快照：点很密时每像素列取该列最后一个点 ---- */
    p->i0 = i0;
    /* 只有真正密集（每像素多于 1 个点）才做包络降采样；稀疏时直接连真实点，
     * 避免把连续曲线画成散点。 */
    p->merged = g.cw < 1.0f;
    if (p->merged) {
        int cols = CUI_MAX(1, (int)g.plot.w);
        p->npts = cols;
        p->xs = NULL;
        p->vals = cui__frame_alloc(ui, sizeof(float) * (size_t)cols * (size_t)plot->series_count);
        p->vmaxs = cui__frame_alloc(ui, sizeof(float) * (size_t)cols * (size_t)plot->series_count);
        for (int k = 0; k < cols; k++) {
            double xa = st->first + (double)k / (g.cw > 0 ? g.cw : 1.0);
            double xb = st->first + (double)(k + 1) / (g.cw > 0 ? g.cw : 1.0);
            int ia = lp_lower_bound(plot, xa);
            int ib = lp_upper_bound(plot, xb) - 1;
            for (int s = 0; s < plot->series_count; s++) {
                size_t off = (size_t)s * (size_t)cols + (size_t)k;
                if (ib < ia) { p->vals[off] = NAN; p->vmaxs[off] = NAN; continue; }
                float mn = 1e30f, mx = -1e30f;
                for (int i = ia; i <= ib; i++) {
                    float v = lp_value_at(plot, s, i);
                    if (v == v) { mn = CUI_MIN(mn, v); mx = CUI_MAX(mx, v); }
                }
                if (mn > mx) { p->vals[off] = NAN; p->vmaxs[off] = NAN; }
                else { p->vals[off] = mn; p->vmaxs[off] = mx; }
            }
        }
    } else {
        p->vmaxs = NULL;
        int a = CUI_MAX(0, i0 - 1);
        int b = CUI_MIN(count, i1 + 1);
        int nb = CUI_MAX(0, b - a);
        p->i0 = a;
        p->npts = nb;
        p->vals = cui__frame_alloc(ui, sizeof(float) * (size_t)CUI_MAX(1, nb) * (size_t)plot->series_count);
        p->xs = cui__frame_alloc(ui, sizeof(double) * (size_t)CUI_MAX(1, nb));
        for (int k = 0; k < nb; k++) p->xs[k] = lp_x_at(plot, a + k);
        for (int s = 0; s < plot->series_count; s++)
            for (int k = 0; k < nb; k++)
                p->vals[(size_t)s * (size_t)nb + (size_t)k] = lp_value_at(plot, s, a + k);
    }

    /* ---- X 轴刻度（index 用样本序/标签，time 用时间戳；不等间隔也按真实坐标摆） ---- */
    if (count > 0) {
        if (!time_mode) {
            int step = CUI_MAX(1, (int)ceilf(90.0f / CUI_MAX(0.01f, g.cw)));
            static const int nice[] = { 1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000,
                                        2000, 5000, 10000, 20000, 50000, 100000 };
            for (int k = 0; k < (int)(sizeof nice / sizeof nice[0]); k++)
                if (nice[k] >= step) { step = nice[k]; break; }
            double a0 = ceil(st->first / step) * step;
            for (double a = a0; a < st->first + st->span && p->nlab < LP_MAX_LABELS; a += step) {
                long long li = (long long)a - (long long)plot->base;
                if (li < 0 || li >= count) continue;
                const char *lab = lp_label_at(plot, (int)li);
                char tmp[24];
                if (!lab || !lab[0]) {
                    snprintf(tmp, sizeof tmp, "t%llu", (unsigned long long)a);
                    lab = tmp;
                }
                float x = (float)(a - st->first) * g.cw;
                if (x < 20.0f || x > g.plot.w - 20.0f) continue;
                p->lab[p->nlab].x = x;
                p->lab[p->nlab].s = cui__frame_strdup(ui, lab, -1);
                p->nlab++;
            }
        } else {
            double need = 90.0 / CUI_MAX(0.01f, g.cw);
            static const double tsteps[] = { 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120,
                                             300, 600, 1800, 3600, 7200, 21600, 43200, 86400 };
            double step = tsteps[sizeof tsteps / sizeof tsteps[0] - 1];
            for (int k = 0; k < (int)(sizeof tsteps / sizeof tsteps[0]); k++)
                if (tsteps[k] >= need) { step = tsteps[k]; break; }
            double a0 = ceil(st->first / step) * step;
            for (double a = a0; a < st->first + st->span && p->nlab < LP_MAX_LABELS; a += step) {
                float x = (float)(a - st->first) * g.cw;
                if (x < 20.0f || x > g.plot.w - 20.0f) continue;
                p->lab[p->nlab].x = x;
                p->lab[p->nlab].s = lp_fmt_time(ui, a, step);
                p->nlab++;
            }
        }
    }

    /* ---- 画布节点（填满顶部行以下的剩余空间） ---- */
    int node = cui__node_new(ui, plot_id);
    ui->nodes[node].w = CUI_FILL;
    ui->nodes[node].h = CUI_FILL;
    ui->nodes[node].paint = lp_paint_fn;
    ui->nodes[node].paint_data = p;
    ui->nodes[node].flags |= CUI_NF_PAINT_AFTER;
    ui->last_id = plot_id;
    cui__mark_interactive(ui, node, CUI_IF_FOCUSABLE);

    cui_box_end(ui);
    cui_pop_id(ui);

    out.auto_scroll = st->auto_scroll;
    out.scroll_changed = scroll_changed;
    out.auto_fit = st->auto_fit;
    out.y_locked = st->y_lock;
    out.lock_changed = lock_changed;
    out.first = st->first;
    out.span = st->span;
    out.y_min = st->ylo;
    out.y_max = st->yhi;
    return out;
}