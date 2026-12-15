/* ============================================================================
 *  cui_logview_internal.h  —  CUI 日志查看器组件内部接口
 * ----------------------------------------------------------------------------
 *  只给组件自身的 6 个 .c 与单元测试包含；宿主一律只包含 cui_logview.h。
 *  这里放"不能出现在公开头文件里"的东西：
 *    · 线程适配层（windows.h / pthread.h 只在这里出现）
 *    · 排版快照、显示行、字符簇等私有数据模型
 *    · 搜索栏与结果面板的 UI 状态、外观层缓存
 *    · struct cui_logview_view 的完整布局
 *    · 跨文件调用的内部原型（lv_* 与少量工具函数）
 *
 *  模块划分：
 *    I.1  线程适配       Win32 / pthread 的最小封装
 *    I.2  排版数据模型   字符簇、显示行、快照、排版任务
 *    I.3  搜索栏状态     lv_find_rule / lv_find
 *    I.4  外观层         lv_appearance
 *    I.5  视图主体       struct cui_logview_view
 *    I.6  跨文件原型     按功能模块分组
 * ==========================================================================*/
#ifndef CUI_LOGVIEW_INTERNAL_H
#define CUI_LOGVIEW_INTERNAL_H

#include "cui_logview.h"

#if !defined(_WIN32)
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

/* 可选：滚动条左侧的"扫描进度"细条。默认关闭——串口工具里它意义不大，
 * 而且会占用 2 个物理像素。这是组件自身的编译选项，不属于公开配置。 */
#ifndef CUI_LOGVIEW_SCROLL_PROGRESS
#define CUI_LOGVIEW_SCROLL_PROGRESS 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * §I.1  线程适配（仅 Win32 / pthread 两种，不做抽象层）
 * ----------------------------------------------------------------------------
 * 为什么不用 C11 threads：MSVC 直到 VS2022 仍不完整支持 <threads.h>，
 * 而 pthread 侧又需要 POSIX 2008。这里用 40 行内联函数覆盖全部需求：
 * 互斥锁、条件变量、线程创建/join。
 * ==========================================================================*/
#ifdef _WIN32
#include <windows.h>
typedef CRITICAL_SECTION cui__lv_mutex;
typedef CONDITION_VARIABLE cui__lv_cond;
typedef HANDLE cui__lv_thread;
#define CUI__LV_THREAD_RETURN DWORD WINAPI
/* 初始化互斥锁；失败时由调用方回收其它资源。 */
static inline int cui__lv_mutex_init(cui__lv_mutex *m) { return InitializeCriticalSectionEx(m, 0, 0) ? 0 : -1; }
static inline void cui__lv_mutex_destroy(cui__lv_mutex *m) { DeleteCriticalSection(m); }
/* 只保护任务/快照元数据，绝不跨文件 I/O 持锁。 */
static inline void cui__lv_lock(cui__lv_mutex *m) { EnterCriticalSection(m); }
static inline void cui__lv_unlock(cui__lv_mutex *m) { LeaveCriticalSection(m); }
static inline int cui__lv_cond_init(cui__lv_cond *c) { InitializeConditionVariable(c); return 0; }
static inline void cui__lv_cond_destroy(cui__lv_cond *c) { (void)c; }
/* 等待新工作或退出请求，等待期间原子释放并重取互斥锁。 */
static inline void cui__lv_wait(cui__lv_cond *c, cui__lv_mutex *m) { SleepConditionVariableCS(c, m, INFINITE); }
static inline void cui__lv_signal(cui__lv_cond *c) { WakeAllConditionVariable(c); }
static inline int cui__lv_thread_start(cui__lv_thread *t, DWORD (WINAPI *fn)(void *), void *p) {
    *t = CreateThread(NULL, 0, fn, p, 0, NULL); return *t ? 0 : -1;
}
/* 等线程退出并回收原生句柄。 */
static inline void cui__lv_join(cui__lv_thread t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
#else
#include <pthread.h>
typedef pthread_mutex_t cui__lv_mutex;
typedef pthread_cond_t cui__lv_cond;
typedef pthread_t cui__lv_thread;
#define CUI__LV_THREAD_RETURN void *
static inline int cui__lv_mutex_init(cui__lv_mutex *m) { return pthread_mutex_init(m, NULL); }
static inline void cui__lv_mutex_destroy(cui__lv_mutex *m) { pthread_mutex_destroy(m); }
static inline void cui__lv_lock(cui__lv_mutex *m) { pthread_mutex_lock(m); }
static inline void cui__lv_unlock(cui__lv_mutex *m) { pthread_mutex_unlock(m); }
static inline int cui__lv_cond_init(cui__lv_cond *c) { return pthread_cond_init(c, NULL); }
static inline void cui__lv_cond_destroy(cui__lv_cond *c) { pthread_cond_destroy(c); }
static inline void cui__lv_wait(cui__lv_cond *c, cui__lv_mutex *m) { pthread_cond_wait(c, m); }
static inline void cui__lv_signal(cui__lv_cond *c) { pthread_cond_broadcast(c); }
static inline int cui__lv_thread_start(cui__lv_thread *t, void *(*fn)(void *), void *p) {
    return pthread_create(t, NULL, fn, p);
}
static inline void cui__lv_join(cui__lv_thread t) { pthread_join(t, NULL); }
#endif

/* ============================================================================
 * §I.2  排版数据模型
 * ----------------------------------------------------------------------------
 *  LV_ROWS  一个快照最多缓存的显示行数（前后各留几屏，滚动时命中率最高）
 *  LV_CELLS 一个快照最多缓存的字素总数（防止超长行把内存吃光）
 *  LV_CHUNK 后台单次读取的字节数（同时是"后退找行首"的步长）
 * ==========================================================================*/
#define LV_ROWS 1024
#define LV_CELLS 131072
#define LV_CHUNK 65536

/* 滚轮区域的 id 必须与画布 id **不同**：cui_wheel_region 用这个 id 记住
 * "上一帧这块矩形接管滚轮"，而画布 id 另外还承载焦点与命中语义。
 * 用一个固定常量异或派生，保证同一个 view 的不同实例互不干扰。 */
#define LV_WHEEL_ID(id) ((cui_id)((id) ^ 0x4C565748u))

/* 一个字素（grapheme cluster）。
 * start/end 是原文字节范围；x/width 是被排版出来的几何（DIP）；
 * text 存原始 UTF-8 字节（≤ 64 字节，超长组合序列直接报 LIMIT）；
 * control=true 表示这是一个控制字符标签（"ESC"/"NUL"/"LS"…），
 * 此时 text[0..] 是要显示的助记符，text[60..] 备份原始字节供复制使用。 */
typedef struct {
    uint64_t start, end;
    float x, width;
    unsigned length;
    bool control;
    char text[64];
} lv_cell;

/* 一个"显示行"（软换行后的一行）。
 * next 指向下一显示行的起点（可能等于 end，表示软换行继续同一逻辑行）；
 * logical_start 是该显示行所属**逻辑行**的起点；
 * number 是逻辑行号（number_known=false 时说明尚未索引，界面显示 "..."）；
 * result_index / visual_index 只在搜索结果面板里使用。 */
typedef struct {
    uint64_t start, end, next, logical_start, number;
    uint64_t result_index, visual_index;
    bool number_known;
    lv_cell *cells;
    cui_logview_style_snapshot *styles;
    unsigned count, capacity;
} lv_row;

/* 搜索结果面板里"一段连续显示行对应哪几个命中"的区间记录。 */
typedef struct {
    uint64_t first, next, start, end, rows;
    bool complete;
} lv_result_extent;

/* 一份完整的排版快照。UI 与排版线程之间**只**通过它交换数据：
 * 生成 → 整体发布 → UI 接管 → 绘制 → 释放。中途没有任何共享可变字段。 */
typedef struct {
    uint64_t generation, size, anchor;
    float font_size, width, height, line_height;
    float baseline, control_size, control_ascent, control_descent, control_capital;
    lv_row rows[LV_ROWS];
    unsigned count, top, cells;
    uint64_t visual_count;
    lv_result_extent extents[LV_ROWS];
    unsigned extent_count;
    bool eof, tail, prefetch;
} lv_snapshot;

/* 排版任务描述（UI 写入 → 排版线程读取）。 */
typedef struct {
    uint64_t generation, anchor, size;
    float font_size, width, height;
    bool tail, center, visual_seek;
    uint64_t visual_row, seed_visual;
    bool prefetch, seeded, number_known;
    uint64_t start, logical, number;
    int shift;
} lv_job;

/* ============================================================================
 * §I.3  搜索栏与结果面板的 UI 状态
 * ==========================================================================*/

/* 搜索栏里的一条条件（UI 侧镜像，真正索引在搜索器里）。 */
typedef struct {
    uint32_t id;
    char text[CUI_LOGVIEW_SEARCH_QUERY];
    bool sensitive, whole, regex, enabled;
    uint64_t chosen_order;
} lv_find_rule;

/* 搜索栏 + 结果面板的全部 UI 状态。
 * 注意：这是组件里最大的一块状态，约 3 KiB，全部放在 view 里而不是 cui_state，
 * 因为 cui_state 有约 300 帧未访问就被 GC 的行为，不适合跨帧持有的交互状态。 */
typedef struct {
    cui_logview_search *engine;
    double snapshot_at, progress_since;
    /* 浮层拖动偏移（相对正文保存，窗口缩放时重新约束）。 */
    float panel_x, panel_y, grab_x, grab_y;
    bool panel_moved, panel_drag;
    uint64_t counts[CUI_LOGVIEW_SEARCH_RULES];
    cui_logview_search_snapshot *snapshot, *peek_snapshot;
    cui_logview_search_state state;
    uint64_t error_generation;
    uint32_t error_rule;
    char error_text[192];
    uint64_t snapshot_generation, snapshot_revision, peek_generation, query_id, near_byte;
    lv_find_rule rules[CUI_LOGVIEW_SEARCH_RULES];
    /* MRU 历史：文本 + 三个匹配选项共同构成历史身份。
     * 表本身放在共享对象里（历史可以跨视图共用），这里只借用指针；
     * hist_owned 表示这份是视图自己建的，销毁时要一起收掉。 */
    cui_logview_history *hist;
    bool hist_owned;
    unsigned history_cursor;
    bool history_suppress, pending_history, history_reveal;
    bool history_sort_pending;
    uint64_t history_choice_clock;
    uint32_t tags_reveal_id;
    uint64_t preview_errors;

    int history_last;
    double history_click_at;
    unsigned active, selected_row, selected_byte, end_row, end_byte;
    uint32_t next_id, filter;
    bool open, peek, focus, edited, dragging, selection, rebuild;
    double changed_at, last_click;
    uint64_t last_line;
    uint64_t nav_index, nav_generation, nav_start, nav_end;
    uint32_t nav_filter;
    bool nav_valid;
    bool pending_nav, pending_backwards;
    uint32_t query_rule;

    lv_snapshot *result_page;
    lv_snapshot *result_staged;
    cui_logview_search_snapshot *result_staged_source;
    cui_logview_search_snapshot *result_page_source;
    cui_logview_search_hit hover_hit;
    cui_rect hover_rect, result_rect;
    uint64_t hover_index, hover_total;
    double hover_since;
    bool hovered, result_center, result_bar_drag, result_focus;
    float result_width, result_height, result_font, zone_y, zone_arrow, zone_height;
    uint64_t zone_anchor;
    int result_shift;
    int result_scroll_pending;
    int result_direction;
    bool result_prefetch;
    lv_result_extent *result_extents;
    unsigned result_extent_count, result_extent_capacity;
    uint64_t result_extent_revision, result_visual_row, result_caret;
    bool result_visual_seek, result_tail, zone_resizing;
    /* 上沿拖拽：拖上沿时**下沿钉住**，改的是 panel 的 top 与高度。
     * zone_user_offset 是 panel top 相对 zone_y（锚点行下沿）的偏移，默认 0
     * （面板贴在锚点行下面）；向上拖成负值，面板就盖住锚点行及其上方。 */
    bool zone_resize_top;
    float zone_user_height, zone_user_offset, zone_top, zone_gap;
    float zone_resize_grab, zone_resize_bottom, result_bar_grab, result_thumb;
} lv_find;

/* ============================================================================
 * §I.4  外观层
 * ----------------------------------------------------------------------------
 * 主题 + 64 个样式的"已解析颜色"缓存 + 当前词法快照。
 * foregrounds[普通/当前行][无覆盖/搜索/当前搜索/选区/同词][style]
 * 这张 2×5×64 的表在主题变化时重算一次，绘制时直接查表，零颜色运算。
 * ==========================================================================*/
typedef struct lv_annotations lv_annotations;

typedef struct {
    cui_logview_lexer *lexer;
    cui_logview_lexer_desc desc; bool sgr_enabled;
    struct { uint32_t foreground, background; cui_color result; bool valid; } sgr_contrast[128];
    cui_logview_style_snapshot *snapshot;
    cui_logview_lexer_state state;
    cui_logview_theme theme;
    cui_logview_text_style styles[CUI_LOGVIEW_STYLE_COUNT];
    cui_color foregrounds[2][5][CUI_LOGVIEW_STYLE_COUNT];
    unsigned char *paint_overlays; size_t paint_capacity; /* 复用的"本行覆盖标记"缓冲 */
    cui_logview_text_style resolved_styles[CUI_LOGVIEW_STYLE_COUNT];
    bool explicit_style[CUI_LOGVIEW_STYLE_COUNT];
    cui_logview_text_painter painter; void *painter_user;
    uint64_t viewport_start, snapshot_revision;
    int direction;
} lv_appearance;

/* ============================================================================
 * §I.5  视图主体
 * ----------------------------------------------------------------------------
 * 字段按"谁在用"分组，每组前面有注释。阅读顺序建议：
 *   overview → occurrence → appearance → annotations → find → word
 *   → io/thread/job（后台） → 布局参数 → 交互状态 → 结果状态
 * ==========================================================================*/
struct cui_logview_view {
    /* 滚动条标记（概览）：搜索/同词/备注三种来源 + 业务标记 */
    struct lv_overview {
        cui_logview_overview_options options;
        cui_logview_marker marks[CUI_LOGVIEW_OVERVIEW_MARKS];
        bool search[CUI_LOGVIEW_OVERVIEW_BINS], marked[CUI_LOGVIEW_OVERVIEW_BINS], notes[CUI_LOGVIEW_OVERVIEW_BINS], dirty;
        cui_color colors[CUI_LOGVIEW_OVERVIEW_BINS];
        cui_logview_marker_summary aggregated, external;
        bool has_external;
        double rebuilt_at;
        unsigned count, primitives;
        uint64_t size, generation, committed, hits, rebuilds, marker_revision;
    } overview;
    /* 双击同词高亮的独立搜索器（不占用搜索栏规则） */
    struct {
        cui_logview_search *engine;
        cui_logview_search_snapshot *snapshot;
        cui_logview_search_state state;
        uint64_t read_id, start, end, generation, revision, committed, size;
        double due, bins_at, marks_at;
        bool pending, error_shown, bins[CUI_LOGVIEW_OVERVIEW_BINS];
        char query[CUI_LOGVIEW_SEARCH_QUERY];
    } occurrence;
    lv_appearance appearance;
    lv_annotations *annotations;
    /* 标注卡片（note.c 里的卡片备注）的临时显示状态，全部只在 UI 线程读写。
     *   active  当前因悬停/刚创建而显示的卡片 id（0 = 无）
     *   sticky  刚创建：保持显示，直到指针进入卡片后又离开（或点了别处）
     *   inside  上一帧指针是否压在卡片/标注文本上（用于判断"离开"） */
    struct {
        uint64_t active;
        bool sticky, inside;
        double hide_at;      /* 悬停离开后的隐藏时刻（cui_time；0 = 未在倒计时） */
        double hover_since;  /* 指针停在标注文本上的起算时刻（0 = 未计时） */
        float hover_x, hover_y; /* 计时起点的指针位置，用于判断是否移动 */
    } card;
    lv_find find;
    /* 双击选词：以小片 READ 异步向前/向后扩展，最多持有一个任务，不保存整个单词 */
    struct {
        unsigned char chars[128];
        bool configured, active;
        unsigned phase;
        uint64_t id, generation, size, start, end, read_at, expected_anchor, expected_caret;
    } word;

    /* --- 后台：文件所有者 + 排版线程 --- */
    cui_logview_worker *io;
    cui__lv_thread thread;
    cui__lv_mutex lock;
    cui__lv_cond wake;
    bool closing, pending, busy;
    lv_job job;
    lv_snapshot *ready, *shown;   /* ready=后台刚交出的；shown=UI 正在用的 */
    lv_job result_job;            /* 搜索结果面板的独立排版任务 */
    cui_logview_search_snapshot *result_source;
    lv_snapshot *result_ready;
    bool result_pending, result_busy;
    cui_logview_status result_error;
    uint64_t layout_completed, layout_total;
    cui_logview_status layout_error;

    /* --- 字体 --- */
    size_t copy_limit;
    cui_font draw_font;      /* 正文（等宽 + 中文回退 + 编辑器行框） */
    cui_font control_font;   /* 控制字符标签（自然推进，不套网格） */
    char control_family[128];
    cui_logview_control_style control_style;

    /* --- 文件任务 ID 与刷新节奏 --- */
    uint64_t open_id, index_id, copy_id, range_id, writes[32];
    /* 选区范围异步读取（宿主插件输入用）：worker 结果由 lv_poll 收进 range_data，
     * take_range 把所有权交出去。只在 UI 线程读写。 */
    char *range_data;
    size_t range_len;
    bool range_ready;
    cui_logview_status range_status;
    lv_snapshot *staged;         /* UI 持有、等待补色的正文快照 */
    double staged_since;         /* staged 开始等补色的时刻；0 = 没在等 */
    uint64_t refresh_id;
    double refresh_at;
    bool refresh_stale;
    bool no_probe;               /* 文件由本进程独占写入：不排"外部追加"探测 */
    cui_logview_file_info info;
    cui_logview_progress index_progress;

    /* --- 布局/交互参数 --- */
    uint64_t generation, anchor, caret, selection, caret_line;
    /* 上次真正算出过的行列（含滚动前的值）：光标离屏时状态栏要靠它继续显示，
     * 否则"滚远了想点回光标"那一刻，那一格正好消失。 */
    uint64_t caret_hint_line, caret_hint_column;
    bool caret_hint_known;
    float size, width, height, pref_x, gutter, dpi;
    cui_key pending_key;
    bool pending_extend, center_match;
    bool following, dragging, bar_drag, opened, dirty, number_refresh;
    uint64_t bar_offset, bar_extent;
    float bar_grab, bar_thumb;
    bool bar_tail, bar_pending;
    double bar_dispatched;
    bool prefetch;
    int shift, scroll_pending;
    cui_logview_status status, copy_status, append_status;
    cui_rect rect;
};
typedef struct lv_overview lv_overview;

/* ============================================================================
 * §I.6  跨文件内部原型（按功能模块分组）
 * ==========================================================================*/

/* 概览（view.c）：只消费已发布的快照，不读文件。 */
unsigned lv_overview_bin(uint64_t size, uint64_t offset);
void lv_overview_paint(cui_ctx *ui, cui_logview_view *v, cui_rect rect);
void lv_scrollbar_geometry(cui_logview_view *v, float height, bool *scrollable,
                           float *top, float *thumb);
void lv_annotations_overview(cui_logview_view *v, bool *bins);

/* 排版（layout.c） */
void lv_snapshot_free(lv_snapshot *s);
CUI__LV_THREAD_RETURN lv_layout_main(void *arg);
void lv_request(cui_logview_view *v);   /* 请求最新布局，合并过期请求；仅 UI 线程 */
void lv_poll(cui_ctx *ui, cui_logview_view *v); /* UI 帧内收取文件/排版结果 */

/* 选词（view.c） */
size_t lv_word_decode(const unsigned char *s, size_t length, uint32_t *cp);
bool lv_word_separator_class(char *out, size_t capacity);
bool lv_word_char(cui_logview_view *v, uint32_t cp);
void lv_word_cancel(cui_logview_view *v);
void lv_word_poll(cui_ctx *ui, cui_logview_view *v);
void lv_word_click(cui_logview_view *v, float x, float y);
void lv_reveal_match(cui_logview_view *v, uint64_t offset);

/* 同词高亮（view.c） */
void lv_occurrence_clear(cui_logview_view *v);
void lv_occurrence_request(cui_logview_view *v, uint64_t start, uint64_t end);
void lv_occurrence_poll(cui_ctx *ui, cui_logview_view *v);
void lv_occurrence_destroy(cui_logview_view *v);

/* 正文交互（view.c） */
uint64_t lv_hit(cui_logview_view *v, float x, float y, uint64_t *logical);
void lv_move(cui_logview_view *v, cui_key key, bool extend, bool control);
void lv_rows_paint(cui_ctx *ui, cui_logview_view *v, lv_snapshot *s, cui_rect rect, cui_id id);

/* 外观（view.c） */
cui_logview_status lv_appearance_init(cui_logview_view *v);
void lv_appearance_poll(cui_ctx *ui, cui_logview_view *v);
void lv_appearance_destroy(cui_logview_view *v);
cui_color lv_occurrence_color(const cui_logview_theme *theme);
bool lv_body_styles_prepare(cui_ctx *ui, cui_logview_view *v, lv_snapshot *page);
bool lv_result_styles_prepare(cui_ctx *ui, cui_logview_view *v, lv_snapshot *page, bool prefetch);
cui_logview_text_style lv_text_style(cui_logview_view *v, uint64_t offset);
cui_logview_text_style lv_text_style_paint(cui_logview_view *v, uint64_t offset, bool active, unsigned overlay);
cui_logview_text_style lv_sgr_resolve(cui_logview_view *v, uint64_t offset, cui_logview_text_style base, bool active, unsigned overlay);

/* 搜索栏与结果面板（find.c） */
void lv_find_poll(cui_ctx *ui, cui_logview_view *v);
void lv_find_draw(cui_ctx *ui, cui_logview_view *v, cui_id canvas_id);
void lv_find_open_selection(cui_logview_view *v);
void lv_find_highlights(cui_ctx *ui, cui_logview_view *v, const lv_row *row, float x, float y, float h);
void lv_find_selection_marks(cui_ctx *ui, cui_logview_view *v, const lv_row *row, float x, float y, float h,
                             uint64_t sa, uint64_t sb);
bool lv_find_hover(cui_ctx *ui, cui_logview_view *v, cui_canvas_result hit, bool result);
void lv_result_draw(cui_ctx *ui, cui_logview_view *v, cui_id canvas_id);
void lv_find_destroy(cui_logview_view *v);

/* 备注（note.c） */
cui_logview_status lv_annotations_init(cui_logview_view *v);
void lv_annotations_destroy(cui_logview_view *v);
void lv_annotations_hover(cui_logview_view *v, bool valid, uint64_t offset, double now);
const char *lv_annotations_tooltip(cui_logview_view *v);
bool lv_annotations_contains(cui_logview_view *v, uint64_t offset);
/* 覆盖 offset 的备注类型掩码：bit0 = 普通备注（直线下划线），
 * bit1 = 卡片标注（波浪下划线）。逐字素热路径，不分配内存。 */
unsigned lv_annotations_marks(cui_logview_view *v, uint64_t offset);
/* 覆盖 offset 的卡片标注 id（优先返回当前 active 卡片），没有返回 0。 */
uint64_t lv_annotations_card_at(cui_logview_view *v, uint64_t offset);
void lv_annotations_clear_hover(cui_logview_view *v);

/* 卡片备注（note.c 内部查询/修改，只给 view.c 的绘制与交互用）。
 * card_ref 是备注树节点在某一帧的快照：text 指向节点内部存储，仅在本帧
 * 不增删备注期间有效。collect 返回 [lo, hi) 区间内（按 start 落在区间内）
 * 的卡片标注，最多写 capacity 条，返回值是真实命中数（可能大于 capacity）。 */
typedef struct {
    uint64_t id, start, end;
    const char *text;
    bool pinned;
    float dx, dy;
    const cui_logview_annotation_range *ranges;
    size_t range_count;
} lv_annotation_card_ref;
size_t lv_annotations_cards(cui_logview_view *v, uint64_t lo, uint64_t hi,
                            lv_annotation_card_ref *out, size_t capacity);
bool lv_annotations_card(cui_logview_view *v, uint64_t id, lv_annotation_card_ref *out);
cui_logview_status lv_annotations_card_write(cui_logview_view *v, uint64_t id,
                                             bool pinned, float dx, float dy);

/* 字体（view.c）：UI 线程与排版线程各建一份，参数必须完全一致，否则
 * 两侧度量不同会导致光标/命中错位。 */
cui_font lv_font_load(cui_ctx *ui, cui_logview_view *v);
cui_font lv_control_load(cui_ctx *ui, cui_logview_view *v);

/* 文件线程等待（store.c）：只给后台线程用，UI 线程不得调用。 */
void lv_worker_wait(cui_logview_worker *worker, uint64_t id);
void lv_worker_wait_capacity(cui_logview_worker *worker, size_t length);

/* 摘要树内部重建（store.c） */
void lv_summary_rebuild(cui_logview_summary *s);

#ifdef __cplusplus
}
#endif

#endif /* CUI_LOGVIEW_INTERNAL_H */