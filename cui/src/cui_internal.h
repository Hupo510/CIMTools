/* CUI 各实现文件共享的内部声明。
 *
 * 用的则留在该文件内保持 static。各节按顺序排列（实现每一节的源文件写在其标题中）：
 * 用的则留在该文件内保持 static。各节按顺序排列（实现每一节的源文件写在其标题中）
 *
 *   小型数学与颜色辅助函数        内联，本文件
 *   内存                          cui_core.c（分配器、帧内存池、CUI__GROW）
 *   PNG 与字形轮廓                cui_image.c、cui_text.c（供彩色 emoji 使用）
 *   utf8 与字符串                 cui_core.c
 *   哈希                          cui_core.c
 *   动画                          cui_core.c（弹簧、补间）以及运动 token
 *   字体与文本                    cui_text.c、cui_draw.c
 *   绘制列表                      cui_draw.c（以及有序抖动原语）
 *   软件截图                      render/cui_render_sw.c
 *   布局树                        cui_layout.c（cui_node，树的构建与布局）
 *   按 id 的状态                  cui_core.c（cui_state，垃圾回收）
 *   交互                          cui_core.c（命中测试、焦点、cui__interact）
 *   弹出层与提示条                cui_overlay.c
 *   上下文                        struct cui_ctx：一个上下文拥有的全部内容
 *   主题                          cui_theme.c，以及 cui__fs 与 cui__emphasis
 *   面向用户的文本                cui_strings.c（月份与星期名，供翻译使用）
 *   共享组件片段                  cui_widgets.c、cui_controls.c、cui_overlay.c……
 *   文本编辑原语                  cui_textedit.c（与代码编辑器共用）
 *   语法高亮                      cui_code.c（代码块、代码编辑器、diff 查看器）
 *
 * 命名：cui__ 用于内部函数，CUI__ 用于内部常量与宏，cui_ 用于 include/cui/ 中的
 * 公共 API。 */
#ifndef CUI_INTERNAL_H
#define CUI_INTERNAL_H

#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#ifndef CUI_BUILDING
#define CUI_BUILDING
#endif

#include "cui/cui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CUI_PI 3.14159265358979323846f

#define CUI_MIN(a, b) ((a) < (b) ? (a) : (b))
#define CUI_MAX(a, b) ((a) > (b) ? (a) : (b))
#define CUI_CLAMP(x, lo, hi) CUI_MIN(CUI_MAX((x), (lo)), (hi))
#define CUI_COUNTOF(a) ((int)(sizeof(a) / sizeof((a)[0])))

static inline float cui__clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
static inline float cui__lerp(float a, float b, float t) { return a + (b - a) * t; }
static inline bool cui__rect_contains(cui_rect r, float x, float y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}
static inline cui_rect cui__rect_intersect(cui_rect a, cui_rect b) {
    float x0 = CUI_MAX(a.x, b.x), y0 = CUI_MAX(a.y, b.y);
    float x1 = CUI_MIN(a.x + a.w, b.x + b.w), y1 = CUI_MIN(a.y + a.h, b.y + b.h);
    cui_rect r = { x0, y0, CUI_MAX(0, x1 - x0), CUI_MAX(0, y1 - y0) };
    return r;
}
static inline cui_rect cui__rect_inset(cui_rect r, float d) {
    cui_rect o = { r.x + d, r.y + d, CUI_MAX(0, r.w - 2 * d), CUI_MAX(0, r.h - 2 * d) };
    return o;
}
static inline cui_color cui__rgba(int r, int g, int b, int a) {
    cui_color c = { (uint8_t)r, (uint8_t)g, (uint8_t)b, (uint8_t)a };
    return c;
}
static inline bool cui__is_token(cui_color c) { return c.a == 0 && c.g == 0xC5 && c.b == 0x1D && c.r != 0; }
static inline bool cui__color_set(cui_color c) { return c.a != 0 || cui__is_token(c); }

/* ---- 内存 ---- */
void *cui__alloc(cui_ctx *ui, size_t size);
size_t cui__inflate(const void *src, size_t src_len, void *dst, size_t dst_cap);  /* 原始 DEFLATE */
void *cui__realloc(cui_ctx *ui, void *p, size_t size);
void cui__free(cui_ctx *ui, void *p);
void *cui__frame_alloc(cui_ctx *ui, size_t size);       /* 在帧开始时释放 */
char *cui__frame_strdup(cui_ctx *ui, const char *s, int len);
char *cui__frame_printf(cui_ctx *ui, const char *fmt, ...) CUI_PRINTF(2, 3);
char *cui__frame_vprintf(cui_ctx *ui, const char *fmt, va_list ap);

#define CUI__GROW(ui, arr, count, cap, need) do {                                 \
    if ((count) + (need) > (cap)) {                                               \
        int ncap__ = (cap) ? (cap) * 2 : 64;                                      \
        while (ncap__ < (count) + (need)) ncap__ *= 2;                            \
        (arr) = cui__realloc((ui), (arr), sizeof(*(arr)) * (size_t)ncap__);        \
        (cap) = ncap__;                                                           \
    }                                                                             \
} while (0)

/* ---- PNG 与字形轮廓，用于彩色 emoji（cui_emoji.c）---- */
unsigned char *cui__png_decode(const unsigned char *data, int len, int *w, int *h);   /* cui_image.c */
void cui__png_free(unsigned char *px);
typedef struct cui__tt cui__tt;                                                        /* cui_text.c */
cui__tt *cui__tt_open(cui_ctx *ui, const unsigned char *data, size_t size, int offset);
void cui__tt_close(cui_ctx *ui, cui__tt *t);
void cui__tt_vmetrics(cui__tt *t, int *ascent, int *descent);
bool cui__tt_box(cui__tt *t, int gid, float scale, int *x0, int *y0, int *x1, int *y1);
void cui__tt_render(cui__tt *t, int gid, float scale, unsigned char *out, int w, int h, int stride);

/* ---- utf8 ---- */
int cui__utf8_decode(const char *s, int len, uint32_t *cp);   /* 返回消耗的字节数（>=1） */
int cui__utf8_encode(uint32_t cp, char *out);
int cui__utf8_prev(const char *s, int pos);
int cui__utf8_next(const char *s, int len, int pos);
int cui__display_len(const char *label);                      /* "##" 之前的长度 */
/* 码点在等宽网格上占几格：汉字/假名/全角/扩展区占 2 格，其余 1 格。绘制
 * （cui_text.c 的 cell 推进）与编辑器的列模型必须用同一套判定，否则中英混排
 * 的光标会一格一格地漂。 */
int cui__text_cells(uint32_t cp);
static inline int cui__ascii_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
bool cui__contains_ci(const char *hay, const char *needle);   /* ASCII 大小写不敏感的子串查找；空 needle 也匹配 */

/* ---- 哈希 ---- */
uint32_t cui__hash(const void *data, size_t len, uint32_t seed);
uint32_t cui__hash_str(const char *s, uint32_t seed);

/* ---- 动画 ---- */
typedef struct cui_spring { float x, v; } cui_spring;
float cui__spring(cui_ctx *ui, cui_spring *s, float target, float duration, float bounce);
float cui__tween(cui_ctx *ui, float *x, float target, float duration);   /* 指数逼近 */
#define CUI_SPRING_SMOOTH 0.40f, 0.0f
#define CUI_SPRING_SNAPPY 0.26f, 0.12f
#define CUI_SPRING_MORPH  0.42f, 0.16f

/* 运动与状态 token。每种职责一个值，使每个组件以相同的时间和相同的方式响应。
 * 补间时长即稳定所需的时间。 */
#define CUI__T_HIGHLIGHT 0.10f   /* 跟随指针或按键的列表与菜单行 */
#define CUI__T_HOVER     0.14f   /* 悬停颜色、边框、图标颜色 */
#define CUI__T_FOCUS     0.14f   /* 焦点环与聚焦边框 */
#define CUI__T_STATE     0.18f   /* 勾选、选中、开启：用于汇报状态的填充 */
#define CUI__SPRING_EXPAND 0.32f, 0.0f   /* 展开器、树、手风琴的展开与收起 */
#define CUI__SPRING_ENTER  0.28f, 0.0f   /* 浮层、菜单、工具提示、悬停卡片 */
#define CUI__SPRING_DIALOG 0.34f, 0.0f   /* 对话框 */
#define CUI__SPRING_EXIT   0.16f, 0.0f   /* 每个浮动层的退场都快于其入场 */
#define CUI__ENTER_SCALE 0.96f   /* 浮动层由此生长 */
#define CUI__PRESS       0.97f   /* 按钮、标签片、磁贴 */
#define CUI__PRESS_WIDE  0.98f   /* 行与卡片：相同比例下，宽目标移动得更远 */
#define CUI__DISABLED    0.45f   /* 任何禁用项的不透明度 */
/* 圆角档位由主题推导，因此自定义比例能贯穿各处 */
#define CUI__R_ITEM(ui)    CUI_MAX(6.0f, (ui)->theme.radius_panel - 6.0f)   /* 面板内的行 */
#define CUI__R_CONTROL(ui, h) CUI_MIN((ui)->theme.radius_control, (h) * 0.5f)
#define CUI__FIELD_PAD 12.0f      /* 输入框：文本一侧 */
#define CUI__FIELD_PAD_ICON 10.0f /* 输入框：带图标的一侧 */
#define CUI__R_SMALL 6.0f   /* 行内的标记：附件标签片、进度条、事件 */

/* ---- 层序分带 ----
 * z 不只决定"画在谁上面"，也决定"点击落到谁身上"：cui__paint 先按 z 稳定排序再
 * 逐个建命中表，绘制顺序与命中优先级是同一份顺序。所以分带是硬约定：
 *   [0, CUI__Z_LAYER)   页面级浮动：盖住页面内容，但必须留在弹出层与抽屉之下；
 *   [CUI__Z_LAYER, ...) 弹出层与模态框：CUI__Z_LAYER + ++layer_seq，后开的在上。
 * 页面里随手写的 1250 / 1500 一旦越过 CUI__Z_LAYER，抽屉就再也盖不住它——被抢走
 * 的不只是外观：抽屉打开时，点在浮动控件那块的鼠标也不会落到遮罩上，"点外面关闭"
 * 跟着一起失效。新增页面级浮动请从这条带里取数，别再写裸数字。 */
#define CUI__Z_CONTENT 900   /* 页面级浮动里最低的档：选区工具条 */
#define CUI__Z_PEEK    910   /* 页面内的整屏浮层：查找结果 Peek 面板 */
#define CUI__Z_HOVER   920   /* 悬停提示 */
#define CUI__Z_TIP     950   /* 挂在控件上的即时提示条 */
#define CUI__Z_FIND    960   /* 查找栏：盖住页面、仍在抽屉与对话框之下 */
#define CUI__Z_LAYER   1000  /* 弹出层/模态框起点，按打开顺序递增 */

/* ---- 字体 ---- */
typedef struct cui_glyph {
    uint32_t key_cp;
    uint16_t font;
    uint16_t size_q;     /* 像素尺寸 * 4 */
    uint8_t subpx;
    uint8_t pad_;
    uint32_t stamp;      /* 它最后一次被绘制所在的帧，使已满的图集可以丢弃旧的字号 */
    int16_t x0, y0;      /* 位图相对笔位置的偏移（像素） */
    uint16_t w, h;
    uint16_t ax, ay;     /* 图集位置 */
    int next;            /* 哈希链 */
} cui_glyph;

typedef struct cui_font_data cui_font_data;

typedef struct cui_text_layout_line { int start, end; float width; } cui_text_layout_line;

#ifdef CUI_TEXT_SHAPING
bool cui__text_needs_shaping(cui_ctx *ui, const char *text, int len);
void cui__text_intrinsics(cui_ctx *ui, cui_font font, float size, const char *text, int len,
                           bool tabular, float *preferred, float *minimum);
#endif
/* 用于布局的字形度量，单位为点。 */
/* 垂直对齐用的基线类型。两套基线对应两种文字的不同视觉重心，
 * 不是"两种实现"，调用方按内容语义二选一，或交给 AUTO 判定。
 *
 * 为什么必须分开：西文大写字母的视觉范围是基线以上的 capHeight，
 * 汉字墨迹却几乎顶满字身框、下沿正好落在基线上（无降部）。用 cap 居中
 * 会让汉字整体偏上约 0.07em（13 号字下约 0.9 点），这正是"中英混排
 * 看着不对"的根源。 */
typedef enum cui_baseline {
    CUI_BASELINE_ALPHABETIC   = 0,  /* 西文与数字：锚在 capHeight 的一半 */
    CUI_BASELINE_IDEOGRAPHIC  = 1,  /* 中日韩：锚在汉字字身框的一半 */
    CUI_BASELINE_AUTO         = 2   /* 按首个非 ASCII 码点自动判定 */
} cui_baseline;
float cui__font_line_height(cui_ctx *ui, cui_font font, float size);
/* 单行控件的光学居中偏移，正文/多行基线不受影响。 */
float cui__text_center_offset(cui_ctx *ui, cui_font font, float size, const char *text, int len);
/* 指定基线类型求居中偏移。与上一函数的区别只在基线选择：
 * 自动判定适合普通标签，显式指定适合"同一排控件必须共用一条基线"的场合
 * （表格行、工具栏、图标按钮组），此时传入 CUI_BASELINE_ALPHABETIC
 * 可保证整排一致，不受各自文案影响。 */
float cui__text_center_offset_ex(cui_ctx *ui, cui_font font, float size,
                                 const char *text, int len, cui_baseline baseline);
float cui__font_ascent(cui_ctx *ui, cui_font font, float size);
/* 大写字母高度，用于控制字符反显框，不改变正文基线。 */
float cui__font_cap_height(cui_ctx *ui, cui_font font, float size);
/* 公开字体 ID 是否解析到图标字体。图标不参加文字的光学居中，改由字形
 * 设计框中心对齐（见 cui__draw_run），调用方据此跳过居中修正。 */
bool cui__font_is_icon(cui_ctx *ui, cui_font font);
/* 小写 x 高度（基线上方，正）；字体缺该度量时按 cap 的 0.72 估算。
 * 用于正文密集排布与图标基线校正，不参与行框计算。 */
float cui__font_x_height(cui_ctx *ui, cui_font font, float size);
/* 表意字（CJK）的视觉高度（基线上方，正）；取不到汉字墨迹时退化为 cap。
 * 汉字下沿落在基线上，用 cap 居中会偏高，故单独提供这组度量。 */
float cui__font_ideo_height(cui_ctx *ui, cui_font font, float size);
/* ---- 开发期探针（默认不编译） --------------------------------------------
 * 只在定义了 CUI_TEXT_PROBE 时存在，用于把字体度量/字形边界打成可对比的
 * 数字，不参与排版与绘制。正式构建不带这个宏，函数体与声明都不存在。
 * 打开方式：编译时加 /DCUI_TEXT_PROBE=1，且必须对库源码同时生效。 */
#if defined(CUI_TEXT_PROBE) && CUI_TEXT_PROBE
/* 把所有字体槽的原始度量与派生值打印到 stdout，一行一字体。
 *
 * 用于判断"为什么这一行看起来偏了"：直接看 ascent/ink/line/cap 的实际
 * 数值，而不是靠目测调偏移。不建节点树、不渲染，可在无窗口环境调用。
 *
 * @param ui 上下文；为 NULL 时不做任何事
 * @note 会先刷新行框缓存；输出格式稳定，可被脚本解析
 */
void cui__font_metrics_dump(cui_ctx *ui);
/* 单个字形的设计边界与位图盒对照，开发期核对图标/文字对齐用。
 * @param font 字体的内部索引（不是公开 cui_font）
 * @param cp   Unicode 码点
 * @note 会创建并立即释放位图，不可放在每帧路径 */
void cui__font_glyph_dump(cui_ctx *ui, int font, uint32_t cp);
#endif /* CUI_TEXT_PROBE */
/* 把字体切到"编辑器行框"：ascent/descent 改用可打印 ASCII 的真实墨迹
 * 上下界（而不是整字体极限盒），并在换算成像素时上下各留 1 逻辑点。
 * 用于日志/代码正文这类需要紧凑、视觉居中且字形可预期的场景。
 * 只影响被标记的字体实例，宿主其它控件不受影响；须在首次排版/绘制前设置。 */
void cui__font_editor_metrics(cui_ctx *ui, cui_font font);
void cui__font_icon(cui_ctx *ui, cui_font font);
float cui__text_width(cui_ctx *ui, cui_font font, float size, const char *text, int len, bool tabular);
/* 单行内最接近 x 的字节边界索引。 */
int cui__text_hit(cui_ctx *ui, cui_font font, float size, const char *text, int len, float x);
/* 按词折行。返回行数；最多写入 max 行。 */
int cui__text_wrap(cui_ctx *ui, cui_font font, float size, const char *text, int len, float width,
                   cui_text_layout_line *lines, int max_lines);
float cui__text_min_width(cui_ctx *ui, cui_font font, float size, const char *text, int len);
/* 绘制单行文本，左上角位于 pos（点）。 */
void cui__draw_text_line(cui_ctx *ui, cui_font font, float size, float x, float y, cui_color color,
                         const char *text, int len, bool tabular);
typedef enum { CUI__AT_LEFT, CUI__AT_CENTER, CUI__AT_RIGHT } cui__text_anchor;
/* 由点定位的一行文本：x 表示其左边缘、中心或右边缘，y 表示其垂直中线 */
void cui__draw_text_at(cui_ctx *ui, cui_font font, float size, float x, float y, cui__text_anchor anchor, cui_color color, const char *s, bool tab);
/* 绘制文本，超出 max_w 处截断并加省略号。 */
void cui__draw_text_ellipsis(cui_ctx *ui, cui_font font, float size, float x, float y, float max_w,
                             cui_color color, const char *text, int len, bool tabular);
void cui__fonts_init(cui_ctx *ui, bool load_defaults);
void cui__fonts_shutdown(cui_ctx *ui);
void cui__fonts_begin_frame(cui_ctx *ui);
void cui__fonts_upload(cui_ctx *ui);
cui_font cui__resolve_font(cui_ctx *ui, cui_font f);

/* ---- 绘制列表 ---- */
typedef struct cui_xform { float scale, ox, oy, alpha, tx, ty; } cui_xform;

enum { CUI__MAX_SCROLL_BLITS = 4 };   /* v1.6 */
#define CUI__SCROLLBAR_ZONE 12.0f

typedef struct cui_draw_list {
    cui_vertex *vtx; int vtx_count, vtx_cap;
    uint32_t *idx; int idx_count, idx_cap;
    cui_draw_cmd *cmd; int cmd_count, cmd_cap;
    cui_scroll_blit scroll_blits[CUI__MAX_SCROLL_BLITS]; int scroll_blit_count;   /* v1.6 */
    cui_rect clip_stack[64]; int clip_depth;
    int clip_overflow;   /* 超出栈容量的 push：其 pop 不得弹父裁剪 */
    cui_xform xform_stack[32]; int xform_depth;
    cui_texture cur_tex;
} cui_draw_list;

void cui__draw_reset(cui_ctx *ui);
void cui__push_xform(cui_ctx *ui, float scale, float ox, float oy, float alpha, float tx, float ty);
void cui__pop_xform(cui_ctx *ui);
void cui__draw_glyph_quad(cui_ctx *ui, float x0, float y0, float x1, float y1,
                          float u0, float v0, float u1, float v1, cui_color c);
void cui__draw_check(cui_ctx *ui, cui_rect r, float t, float thickness, cui_color c);
/* 文本插入光标：完成 DPI 和绘制变换后对齐，固定为一个物理像素宽。 */
void cui__draw_caret(cui_ctx *ui, float x, float y, float height, cui_color color);
void cui__draw_top_light(cui_ctx *ui, cui_rect r, cui_corners rad, float alpha);
void cui__draw_sheen(cui_ctx *ui, cui_rect r, cui_corners rad, float k);
void cui__draw_spinner(cui_ctx *ui, cui_vec2 center, float radius, float thickness, cui_color c);
void cui__draw_focus_ring(cui_ctx *ui, cui_rect r, cui_corners radius, float alpha);
void cui__draw_elevation(cui_ctx *ui, cui_rect r, cui_corners radius, cui_elevation e, float alpha);
/* 原始三角形，每个顶点带颜色（点）。 */
typedef struct cui_cvert { float x, y; cui_color c; } cui_cvert;
void cui__draw_triangles(cui_ctx *ui, const cui_cvert *v, int nv, const uint32_t *idx, int ni);
/* 有序抖动（CUI_SHADE_DITHER）：在一张方形单元格网格上打单一颜色的点，当 floor
 * <= 该格的 8x8 Bayer 阈值 < 该处密度时该格点亮。密度按顶点给出并在顶点之间线性
 * 变化，因此一条下降边缘、一段色带或一次淡出只需几个四边形，而不是每个矩形一个
 * 点。渲染器逐像素判断，所以点从不混合：要么是颜色，要么什么都没有，低密度始终
 * 是高密度的子集。 */
typedef struct cui__dither {
    cui_color color;           /* 点本身；主题 token 可用 */
    float cell;                /* 点的边长，单位为点，0 = 2（取整到整像素） */
    cui_vec2 origin;           /* 点：网格锚定于此，因此点随其形状移动 */
    cui_vec2 phase;            /* 整格：平移图案（漂移或移动中的噪声） */
    float floor;               /* 阈值低于此值的单元格保持熄灭：从 0 到 1 的溶解 */
    cui_rect shape;            /* 点被裁剪到此圆角矩形内；尺寸为零则不裁剪 */
    cui_corners radius;        /* `shape` 的圆角 */
} cui__dither;
typedef struct cui__dvert { float x, y, density; } cui__dvert;   /* 点；密度 0..1 */
void cui__draw_dither_mesh(cui_ctx *ui, const cui__dither *d, const cui__dvert *v, int nv, const uint32_t *idx, int ni);
/* 密度从 d0 到 d1 的矩形，自左向右，vertical 时自上而下 */
void cui__draw_dither_rect(cui_ctx *ui, const cui__dither *d, cui_rect r, float d0, float d1, bool vertical);
/* 每格各带一个密度，用于逐格计算的图案（扫描、噪声、拖尾）：从锚定于d->origin
 * 的网格上 (i0, j0) 起，cols x rows 个格子的密度，行优先。每个单元格在任何缩放
 * 下都是网格的精确正方形；一行中密度相同的连续格子合成一个四边形，密度为 0 的格
 * 子不绘制。 */
void cui__draw_dither_cells(cui_ctx *ui, const cui__dither *d, int i0, int j0, int cols, int rows, const float *density);

/* ---- 软件截图 ---- */
struct cui_sw_renderer;
void cui__sw_render_screenshot(struct cui_sw_renderer *r, const cui_draw_data *dd,
                               void *rgba, int stride);

/* ---- 布局树 ---- */
enum {
    CUI_NF_TEXT        = 1 << 0,
    CUI_NF_INTERACTIVE = 1 << 1,   /* 记录一个命中矩形 */
    CUI_NF_SCROLL_X    = 1 << 2,
    CUI_NF_SCROLL_Y    = 1 << 3,
    CUI_NF_CLIP        = 1 << 4,
    CUI_NF_FLOATING    = 1 << 5,
    CUI_NF_BLOCKER     = 1 << 6,   /* 阻断对下方一切的输入（模态遮罩） */
    CUI_NF_WRAP        = 1 << 7,
    CUI_NF_TABULAR     = 1 << 8,
    CUI_NF_FOCUSABLE   = 1 << 9,
    CUI_NF_SCROLLBAR   = 1 << 10,
    CUI_NF_HIT_OPAQUE  = 1 << 11,  /* 捕获点击（例如浮层背景） */
    CUI_NF_PAINT_AFTER = 1 << 12,  /* 绘制回调在子节点之后运行 */
    CUI_NF_ABSOLUTE    = 1 << 13,  /* 定位于父节点内的 (fx, fy)，脱离流 */
    CUI_NF_ON_TOP      = 1 << 14,  /* 在其兄弟节点之后绘制 */
    CUI_NF_ROW_WRAP    = 1 << 15,  /* 会把子节点折到新行的行 */
    CUI_NF_LINE_START  = 1 << 16,  /* 计算值：折行后的首个子节点 */
    CUI_NF_KEEP_W      = 1 << 17,  /* 永不收缩到其首选宽度以下（由兄弟节点让位） */
    CUI_NF_ADAPTIVE    = 1 << 18,  /* 变窄时自行重排：min_w 是它的下限，而非其内容 */
    CUI_NF_OVERLAY     = 1 << 19   /* 绝对定位：在流式子节点之后绘制并命中测试，覆盖在其上 */
    /* 第 20 位及以上是仅供命中使用的 CUI_HIT_* 标志：一次命中在同一个字中记录其
     * 节点的标志 */
};

struct cui_node;
typedef void (*cui__paint_fn)(cui_ctx *ui, struct cui_node *n, void *data);
/* 逐字形文本效果：接收节点文本中的字节偏移、字形的笔位 x 与该行顶部（点）；返回
 * 字形颜色，并可以移动它。 */
typedef cui_color (*cui__text_fx_fn)(cui_ctx *ui, void *data, int byte, float x, float line_y, float *dy, cui_color c);

typedef struct cui_node {
    cui_id id;
    int parent, first, last, next;
    int abs_first, abs_last;   /* 绝对定位的子节点 */
    int abs_anchor;            /* 绝对定位：相对于此节点的位置（-1 = 父节点） */
    int child_count;
    uint32_t flags;

    /* 布局输入 */
    uint8_t direction;
    bool rtl;
    uint8_t dir, align, justify, self_align;   /* self_align：0 = 继承 */
    cui_size w, h;
    float min_w, max_w, min_h, max_h;
    float pad[4];             /* 上、右、下、左 */
    float gap;
    int columns;
    float col_min;            /* 网格：最小列宽，0 = 固定列数 */
    float pref_hint;          /* 可收缩的 fit 节点的首选宽度（0 = 由内容决定） */

    /* 文本 */
    const char *text;
    int text_len;
    cui_font font;
    float font_size;
    float line_height;        /* 倍数 */
    uint8_t text_align;      /* 文本或行单元格内容的对齐 */
    uint8_t baseline;        /* 垂直锚定：0 = 自动；否则是 cui_baseline 的值。
                              * 由行容器在布局期写入，子文本读取，用来保证同一排
                              * 条目共用一条视觉基线（见 cui__row_baseline）。 */
    cui_color text_color;

    /* 样式 */
    cui_color bg, border_color;
    float border;
    cui_corners radius;
    cui_elevation elevation;
    float elevation_alpha;
    float opacity;
    float scale;              /* 围绕中心的变换，1 = 无 */
    float tx, ty;             /* 平移 */

    /* 自定义绘制 */
    cui__paint_fn paint;
    cui__text_fx_fn text_fx;
    void *text_fx_data;
    void *paint_data;

    /* 浮动 */
    int z;
    cui_id anchor;            /* 0 = 视口 */
    uint8_t placement;
    float offset;             /* 距锚点的距离 */
    float fx, fy;             /* anchor == 0 且设置了 fpos 时的显式位置 */
    bool fpos;
    int root_index;           /* 浮动根之间的顺序 */

    /* 滚动 */
    float scroll_x, scroll_y;

    /* 计算值 */
    float pref_w, pref_h, minc_w, minc_h;   /* 基于内容的尺寸 */
    float cmin_w;                           /* 仅内容的最小宽度，未计入 min_w */
    cui_rect rect;
    float content_w, content_h;
    int text_lines;
    cui_text_layout_line *lines;
    int grid_cols;            /* 网格：最近一次布局使用的列数 */
} cui_node;

/* 固有尺寸组件的 self_align 取值：从不拉伸，其余情况与兄弟节点一样对齐 */
#define CUI__ALIGN_NOSTRETCH 7

/* 浮动根超出 cui_placement 的定位取值 */
enum { CUI__PLACE_FULL = 100, CUI__PLACE_CENTER = 101, CUI__PLACE_POINT = 102 };

typedef struct cui_scroll_state {
    float x, y;                 /* 当前偏移 */
    float tx, ty;               /* 目标偏移 */
    float content_w, content_h; /* 来自上次布局 */
    float view_w, view_h;
    float bar_t;                /* 滚动条可见度 0..1 */
    double last_activity;
    bool drag_y, drag_x;
    float drag_grab;
    bool hover_bar;
    cui_color fade;             /* 边缘淡出颜色，alpha 为 0 表示无 */
    float fade_bottom;          /* 本地定制：横向淡出在底部预留的不淡出高度（保住底部分割线） */
    float laid_y;               /* 上次布局时的 y，上一帧的矩形所反映的就是它 */
} cui_scroll_state;

int cui__node_new(cui_ctx *ui, cui_id id);
/* 即使在从右到左的界面中，代码、数字、时间和按键组合仍从左到右阅读；网格由手工
 * 绘制、而表头由布局盒构成的组件（周历、甘特图）也是如此：只镜像其中之一而不镜
 * 像另一个，会把事件放到错误的日子下。组件的第一个节点（其根节点）保持 LTR，除
 * 非应用自己给了它方向。 */
#define cui__keep_ltr(ui, first) do { int f_ = (first); \
    if (f_ < (ui)->node_count && !(ui)->nodes[f_].direction) (ui)->nodes[f_].direction = CUI_DIRECTION_LTR; } while (0)
cui_node *cui__node(cui_ctx *ui, int index);
int cui__open(cui_ctx *ui, int node);            /* 将节点压入为当前父节点 */
void cui__close(cui_ctx *ui);
int cui__current(cui_ctx *ui);
void cui__apply_box(cui_ctx *ui, cui_node *n, const cui_box *b);
int cui__leaf(cui_ctx *ui, cui_id id, cui_size w, cui_size h);
/* 带默认尺寸的组件的宽度：调用方设置了 `requested` 时用它，否则在空间足够时用
 * `def`点，在更窄的容器中向内容最小值收缩（从不拉伸）。 */
void cui__soft_width(cui_node *n, cui_size requested, float def);
int cui__text_node(cui_ctx *ui, const char *text, int len, cui_font font, float size, cui_color color, bool wrap);
void cui__layout(cui_ctx *ui);
void cui__paint(cui_ctx *ui);
int cui__float_begin(cui_ctx *ui, cui_id id, int z, cui_id anchor, int placement, float offset);
void cui__float_end(cui_ctx *ui);
int cui__absolute(cui_ctx *ui, cui_id id, float x, float y, float w, float h);
cui_rect cui__xform_rect(cui_ctx *ui, cui_rect r);
void cui__paint_add_hit(cui_ctx *ui, cui_id id, cui_rect r, uint32_t flags);
/* 在绘制回调中：r 之上（当前裁剪范围内）的滚轮事件交给 id，优先于其下方的任何滚
 * 动区域。 */
void cui__paint_wheel_hit(cui_ctx *ui, cui_id id, cui_rect r);
/* 屏幕指针在滚轮区域 `id` 布局空间中的位置，使用其上次绘制的变换。 */
cui_vec2 cui__wheel_point(cui_ctx *ui, cui_id id);

/* ---- 按 id 的状态 ---- */
typedef struct cui_state_entry {
    cui_id id;
    uint64_t last_frame;
    cui_rect rect;             /* 上一帧的矩形 */
    bool has_rect;
    size_t size;
    void *data;
    void (*dtor)(cui_ctx *ui, void *data);   /* 释放 data 持有的内存 */
    int next;
} cui_state_entry;

cui_state_entry *cui__state_entry(cui_ctx *ui, cui_id id);
float cui__hover_fade(cui_ctx *ui, cui_id id, bool on, float duration);   /* 一个 0..1 的淡出量，仅在大于零时保留状态 */
void *cui__state_lazy(cui_ctx *ui, cui_id id, size_t size, bool want);   /* 仅在需要时才建立状态：未触及时为 NULL */
void cui__state_set_dtor(cui_ctx *ui, cui_id id, void (*dtor)(cui_ctx *ui, void *data));
cui_rect cui__prev_rect(cui_ctx *ui, cui_id id);
bool cui__has_prev_rect(cui_ctx *ui, cui_id id);

/* ---- 交互 ---- */
typedef struct cui_hit {
    cui_id id;
    cui_rect rect;
    uint32_t flags;
    cui_id layer;
    int order;
} cui_hit;

/* 未激活的作用域在嵌套压入之后仍保持未激活。在任何作用域之外，两个字段都为零。 */
typedef struct { cui_id id; bool inactive; } cui__focus_scope;
/* 一帧的 cui_title_bar 分段与最大化按钮，供 cui_title_bar_hit_test */
typedef struct { cui_id bars[4]; int count; cui_id maximize; uint64_t frame; } cui__title_bar_list;
typedef struct { cui_id id, layer; cui__focus_scope scope; bool component_input; } cui__focus_entry;   /* component_input：自行路由按键的画布 */

/* 用于滚轮范围与布局滚动相分离的控件的命中专用标志。它们与 CUI_NF_* 节点标志共
 * 用cui_hit.flags，因此位于所有这些标志之上。 */
enum { CUI_HIT_WHEEL_UP = 1 << 20, CUI_HIT_WHEEL_DOWN = 1 << 21 };
typedef char cui__hit_flags_above_node_flags[(unsigned)CUI_HIT_WHEEL_UP > (unsigned)CUI_NF_OVERLAY ? 1 : -1];

/* 为某个命中预留的垂直增量，而 X 由常规路径处理。 */
enum { CUI__VERTICAL_WHEEL_STATE = 0x57484559u };
typedef struct { uint64_t frame; float delta; } cui__vertical_wheel;
float cui__take_vertical_wheel(cui_ctx *ui, cui_id id);

typedef struct cui_interact {
    bool hovered, pressed, clicked, right_clicked, double_clicked, focused, active, released, keyboard_activate;
    bool focus_visible;
    bool keyboard_focused;    /* 获得焦点且此层之上没有弹出层 */
} cui_interact;

enum { CUI_IF_FOCUSABLE = 1, CUI_IF_DRAG = 2, CUI_IF_KEEP_FOCUS = 4, CUI_IF_TEXT = 8, CUI_IF_COMPONENT_INPUT = 16 };
typedef struct cui_modal_layer {
    cui_id id;
    int z;
} cui_modal_layer;
cui_interact cui__interact(cui_ctx *ui, cui_id id, int flags);
void cui__mark_interactive(cui_ctx *ui, int node, int flags);
void cui__set_cursor(cui_ctx *ui, cui_cursor c);
void cui__wakeup_after(cui_ctx *ui, float seconds);
bool cui__is_layer_open(cui_ctx *ui, cui_id layer);

/* ---- 弹出层 ---- */
typedef struct cui_popup {
    cui_id id;
    cui_id parent_layer;       /* 提交该弹出层的层 */
    cui_id anchor;
    cui_rect anchor_rect;
    bool open;
    bool at_mouse;
    cui_vec2 mouse;
    uint64_t opened_frame;
    int z;                     /* 堆叠顺序：后打开的在上 */
    uint64_t last_frame;
    float t;                   /* 打开动画 0..1 */
    cui_spring s;
} cui_popup;

typedef struct cui_toast_item {
    double last_tick;
    int handle;
    char title[128];
    char desc[1024];
    char action[48];
    cui_tone tone;
    float duration, age;
    bool dismissed, action_clicked, hovered_pause, show_timer;
    cui_spring enter;          /* 0..1 出现 */
    cui_spring y;              /* 堆叠位置 */
    cui_spring sx;             /* 滑动偏移；右滑关闭 */
    float grab_x, vel;         /* 拖拽锚点与平滑后的速度（点/秒） */
    bool swiping;
    float height;
} cui_toast_item;

/* 构建单帧期间使用的作用域栈（按上下文保存）。 */
typedef struct cui__popup_build { cui_id id; bool disabled_pushed; bool menu; int item_index; } cui__popup_build;
typedef struct cui__modal_build { cui_id id; bool disabled_pushed; } cui__modal_build;
typedef struct cui__vlist_build { int count; float row_h; int first; } cui__vlist_build;

#define CUI_MAX_TOASTS 16
#define CUI_ID_STACK 64
#define CUI_PARENT_STACK 256

struct cui__emoji;
struct cui_ctx {
    struct cui__emoji *emoji;   /* 彩色 emoji：字体、缓存与数据（cui_emoji.c） */
    /* 首次使用 emoji 时由 cui_emoji.c 设置，使核心无需链接它：
     * 0 帧开始，1 渲染器变化，2 上下文销毁 */
    void (*emoji_hook)(cui_ctx *ui, int what);
    cui_allocator alloc;
    cui_renderer_iface renderer;
    cui_platform_iface platform;

    /* 视口 */
    float vw, vh, scale;
    cui_direction direction;

    /* 时间 */
    double time;
    float dt;
    float step;                /* 过渡的步长：dt，或静止之后至多一个 60 Hz 帧 */
    bool wanted_frame;         /* 上一帧请求了下一帧：此后经过的时间不算静止 */
    uint64_t frame;
    bool in_frame;
    bool animating;
    int settle_frames;
    float wakeup;              /* 秒，<0 表示无 */

    /* 帧内存池 */
    char *arena; size_t arena_used, arena_cap;
    /* 各每帧缓冲区近期所需的最大量：明显更大的会被收缩（cui__trim_buffers） */
    int peak_vtx, peak_idx, peak_cmd, peak_nodes; size_t peak_arena; uint64_t peak_since;
    struct cui_arena_block { struct cui_arena_block *next; } *arena_overflow;

    /* 节点 */
    cui_node *nodes; int node_count, node_cap;
    int parents[CUI_PARENT_STACK]; int parent_depth;
    int *float_roots; int float_count, float_cap;
    int last_node;
    cui_id last_id;

    /* id */
    cui_id id_stack[CUI_ID_STACK]; int id_depth;
    int id_overflow;   /* 超出栈的 push：其 pop 不得弹父作用域 */
    int auto_counter[CUI_ID_STACK];
    int disabled_depth;
    bool disabled_stack[32]; int disabled_n;
    int disabled_overflow;   /* 超出栈的 push：其 pop 不得弹父作用域 */
    bool click_on_press;
    bool click_on_press_stack[32]; int click_on_press_n;
    int click_on_press_overflow;   /* 跳过的作用域仍需匹配 pop */
    bool active_clicked;     /* 本次按下已按 click-on-press 触发过，松开不再重复 */

    /* 状态存储（在链式条目之上做开放寻址） */
    cui_state_entry *states; int state_count, state_cap;
    int *state_buckets; int bucket_count;
    int state_free;

    /* 命中测试 */
    cui_hit *hits; int hit_count, hit_cap;           /* 当前帧 */
    cui_hit *prev_hits; int prev_hit_count, prev_hit_cap;
    cui_id hot, hot_layer;          /* 鼠标下最顶层的可交互项 */
    cui_id scroll_target;           /* 鼠标下最顶层的滚动区域 */
    cui_id active;                  /* 正被按下/拖拽的项 */
    cui_id focus;                   /* 键盘焦点 */
    bool focus_visible;             /* 焦点来自键盘 */
    cui_id focus_next_request;
    int focus_move;                 /* 请求 +1/-1 的 Tab 导航 */
    cui__focus_entry *focus_order; int focus_count, focus_cap;
    cui__focus_entry *prev_focus_order; int prev_focus_count, prev_focus_cap;
    cui__focus_scope *focus_scope_stack; int focus_scope_depth, focus_scope_cap;
    cui_id active_focus_scope, prev_active_focus_scope;
    cui_modal_layer modal, prev_modal;                  /* 最顶层的已打开模态框 */
    bool edit_prev;                                     /* 上一帧有文本框持有焦点 */
    cui_id hover_id_for_tooltip;
    double hover_start;
    cui_id layer_stack[32]; int layer_depth;   /* 构建期间的当前浮动层 */
    cui_id current_layer;
    cui_cursor cursor;

    /* 输入 */
    struct {
        cui_input_hook_fn capture;
        void *user;
        cui_id focus_request, focus_owner;
        cui_id previous_tab_owner;     /* 回放期间内置编辑器的 Tab 归属 */
        bool repeated;
        bool blocked_keys[CUI_KEY_COUNT];
    } component_input;
    float mx, my, pmx, pmy;
    bool mouse_inside;
    bool mdown[3], mpressed[3], mreleased[3];
    float press_x, press_y, release_x, release_y;   /* 左键最后一次按下与松开的位置 */
    int click_count;
    double last_click_time;
    float last_click_x, last_click_y;
    struct {
        int count;
        bool restarted;
        float first_x, first_y, last_x, last_y;
    } pending_clicks;               /* 在帧时钟推进之前收集的输入 */
    float scroll_dx, scroll_dy;
    /* 多点触控；手指按平台上报的顺序落入 0..CUI_TOUCH_MAX-1 槽位，每帧的按下/松
     * 开标志每帧复位 */
    bool tdown[CUI_TOUCH_MAX], tpressed[CUI_TOUCH_MAX], treleased[CUI_TOUCH_MAX];
    float tx[CUI_TOUCH_MAX], ty[CUI_TOUCH_MAX];
    uint32_t tland[CUI_TOUCH_MAX];  /* 各槽位落下的时刻；用于选取第一个活动触点 */
    uint32_t tland_seq;             /* tland 的落下顺序计数器 */
    bool kdown[CUI_KEY_COUNT];
    uint8_t kpressed[CUI_KEY_COUNT];
    int mods;
    char text_in[256]; int text_in_len;
    bool window_focused;
    bool input_this_frame;

    /* 主题 */
    cui_theme theme;
    cui_theme target_theme;
    cui_theme_mode mode;
    cui_accent accent;
    bool reduced_motion;
    float theme_t;              /* 主题过渡进度 */
    cui_theme from_theme;
    const cui_strings *strings; /* 应用提供的另一种语言的文本，或 NULL（cui_strings.c） */

    /* 字体 */
#ifdef CUI_TEXT_SHAPING
    struct cui_shaped_paragraph *shape_cache;
    int shape_cache_count;
    const char *text_paragraph;
    int text_paragraph_len;
    cui_direction text_direction;
#endif
    bool text_unshaped;             /* 编辑时保留逻辑字形位置 */
    cui_font_data *fonts; int font_count, font_cap;
    cui_font roles[5];
    cui_glyph *glyphs; int glyph_count, glyph_cap;
    int glyph_buckets[4096];
    uint64_t atlas_check_frame;   /* 图集最后一次检查收缩的时间 */
    uint8_t *atlas; int atlas_w, atlas_h;
    int pack_x, pack_y, pack_row_h;
    bool atlas_dirty; int dirty_x0, dirty_y0, dirty_x1, dirty_y1;
    bool atlas_reset_pending;
    cui_texture atlas_tex;
    int atlas_tex_w, atlas_tex_h;

    /* 绘制 */
    cui_draw_list dl;
    cui_draw_data draw_data;

    /* 组件 */
    cui_popup popups[32]; int popup_count;
    cui_id open_menu_stack[8]; int open_menu_depth;
    cui_toast_item toasts[CUI_MAX_TOASTS]; int toast_count;
    int toast_next_handle;
    cui_id dialog_stack[8]; int dialog_depth;
    cui_id nav_group_last[8];
    int tooltip_node;
    const char *tooltip_text;
    cui_id tooltip_id;
    cui_rect tooltip_rect;
    cui_id tree_last_clicked;
    bool tree_clicked;
    /* 文本编辑 */
    struct cui_edit_state *edit;   /* 聚焦文本框的编辑状态 */
    cui_id tab_owner;              /* 聚焦的控件把 Tab 当作输入而非移动焦点（代码编辑器）；每帧设置 */
    double caret_time;
    /* 作用域栈 */
    cui__popup_build pb_stack[16]; int pb_depth;
    cui__modal_build mb_stack[8]; int mb_depth;
    cui__vlist_build vl_stack[8]; int vl_depth;
    bool acc_dis[32]; int acc_depth;
    int tree_depth;
    int button_group_depth;
    int group_depth;           /* 在 cui_group 里：成员自己收紧尺寸、不画外壳 */
    int layer_seq;             /* 每当弹出层或模态框打开时递增 */
    /* 为下一个文本框一次性覆盖字体（内联编辑） */
    bool tf_override;
    cui_font tf_font;
    float tf_size;
    cui_id tf_select_all;      /* 此框在下次获得焦点时全选其文本 */
    /* 从操作系统拖入的文件，仅一帧有效 */
    char *drop_buf; size_t drop_used, drop_cap;
    int drop_off[64]; int drop_count;
    float drop_x, drop_y;
    bool drop_claimed;
    bool drag_hover; float drag_x, drag_y;
    bool slider_no_header;     /* 下一个范围滑块跳过其标签行 */
    /* 正在构建的容器。组件的 _begin 设置其指针（帧内存），begin 与 end 之间的条
     * 目读取它，_end 清除它。除非另有说明，它们不嵌套，因此新的 begin/end 组件
     * 只需在此处添加其指针，别处不必。 */
    struct {
        struct cui_table_build *table; int table_depth;   /* 表格可嵌套：由深度计数 */
        const cui_vec2 *screen_pointer; /* 节点内容重映射鼠标输入时最外层的保存指针 */
        struct cui_split_build *split;
        struct cui_reorder_build *reorder;
        struct cui_swipe_build *swipe;
        struct cui_grid_build *grid;
        void *carousel;
        void *status_bar;          /* 其宽度预算 */
        void *title_bar;           /* 窗口 frame 与是否带窗口按钮 */
        void *card_stack;
        void *kanban;
        void *dock;
        void *spot;                /* 聚光卡片 */
        void *reasoning;
        void *veil;                /* 帷幕可嵌套：每层保留其外层 */
        struct cui__skel_group *skeleton;   /* 骨架组可嵌套：每组保留其外层 */
    } building;
    /* cui_title_bar 本帧/上一帧构建的分段与最大化按钮：帧内 hit test 读 before（同读上一帧命中列表） */
    struct { cui__title_bar_list now, before; } title_bar;
    cui__text_fx_fn text_fx;       /* 带文本效果的节点绘制期间设置 */
    void *text_fx_data;
    int text_fx_base;              /* 正在绘制的那一行的字节偏移 */
    float text_fx_line_y;
    uint8_t text_baseline;         /* 当前文本节点的垂直锚定（cui_baseline），
                                    * 供同一串里的行内图标复用，0 = 自动 */
};

/* ---- 主题 ---- */
void cui__theme_init(cui_ctx *ui, cui_theme_mode mode, cui_accent accent);
void cui__theme_update(cui_ctx *ui);
void cui__theme_build(cui_theme *t, cui_theme_mode mode, cui_accent accent);
cui_color cui__tone_color(cui_ctx *ui, cui_tone tone);
#define CUI_C(ui, tok) ((ui)->theme.colors[CUI_TOKEN_##tok])
/* 以点计的字体大小，按主题的文本尺寸设置缩放 */
static inline float cui__fs(cui_ctx *ui, float size) { return size * ui->theme.font_scale; }
/* 标记选中或活动事物的颜色：强调色，或在中性强调下改用文本颜色（中性主题没有可
 * 用的强调色相） */
static inline cui_color cui__emphasis(cui_ctx *ui) {
    return ui->accent == CUI_ACCENT_NEUTRAL ? CUI_C(ui, FOREGROUND) : CUI_C(ui, ACCENT);
}

/* ---- 面向用户的文本（cui_strings.c）：应用的字符串表（cui_set_strings）或英文
 * ---- */
const char *cui__month_name(cui_ctx *ui, int m);      /* m 0..11，一月在前 */
const char *cui__month_short(cui_ctx *ui, int m);     /* "Jan" */
const char *cui__weekday_name(cui_ctx *ui, int d);    /* d 0..6，周一在前 */
const char *cui__weekday_short(cui_ctx *ui, int d);   /* "Mon" */
const char *cui__weekday_min(cui_ctx *ui, int d);     /* "Mo" */
const char *cui__today_text(cui_ctx *ui);
bool cui__day_first(cui_ctx *ui);                                      /* v1.6：cui_strings.day_first 置位时为 true */
const char *cui__date_md(cui_ctx *ui, int month0, int day);            /* "Nov 15" 或 "15 Nov" */
const char *cui__date_mdy(cui_ctx *ui, int month0, int day, int year); /* "Nov 15, 2025" 或 "15 Nov 2025" */
const char *cui__size_text(cui_ctx *ui, double bytes);   /* "4.2 KB" */
const char *cui__mmss(cui_ctx *ui, float seconds);        /* 播放时长，如 "3:07"；负数按 0 处理 */
int cui__utc_offset(int64_t t);                           /* t 时刻本地时区相对 UTC 以东的分钟数 */

/* ---- 共享组件片段 ---- */
void cui__widgets_begin_frame(cui_ctx *ui);
void cui__widgets_end_frame(cui_ctx *ui);   /* 提示条、工具提示 */
void cui__tooltip_passive(cui_ctx *ui, cui_id anchor, const char *text);   /* 按矩形判断悬停，用于非交互对象 */
void cui__spinner_node(cui_ctx *ui, float size, cui_color c);   /* 弧形加载指示器（cui_widgets.c），也用于按钮 */
/* 组容器的外壳：SURFACE 底、1 点边框、四边 3 点内边距、成员间隔 2 点，与
 * cui_toggle_group 的外框同一套数字。cui_group 与 toggle group 都用它，避免两处
 * 手抄同一组常量后慢慢走样。返回行节点下标（已 cui__open 且入了组深度）；
 * 收尾用 cui__group_close。 */
#define CUI__GROUP_PAD 3.0f
int cui__group_open(cui_ctx *ui, cui_id gid, cui_control_size size);
void cui__group_close(cui_ctx *ui, int row);
void cui__overlay_end_frame(cui_ctx *ui);
float cui__control_height(cui_ctx *ui, cui_control_size s);
cui_popup *cui__popup_get(cui_ctx *ui, cui_id id, bool create);
bool cui__layer_in_modal(cui_ctx *ui, cui_id layer, cui_id modal, bool closed_popups);
bool cui__popup_begin(cui_ctx *ui, cui_id id, cui_id anchor, int placement, float width, float pad, float gap, bool menu);
/* plain=true：不画面板（背景/边框/圆角/阴影/内边距全交给内容自己），
 * 用于"内容本身就是一个带边框的控件"的浮层，否则会套两层框。 */
bool cui__popup_begin_ex(cui_ctx *ui, cui_id id, cui_id anchor, int placement, float width, float pad, float gap, bool menu, bool plain);
void cui__popup_end(cui_ctx *ui);
void cui__popup_set(cui_ctx *ui, cui_id id, bool open);
void cui__close_all_popups(cui_ctx *ui);
bool cui__keys_covered(cui_ctx *ui);   /* 打开的弹出层位于正在构建的层之上，因此按键归它所有（cui_chrome.c） */
void cui__color_picker_open(cui_ctx *ui, cui_id id, cui_color value);   /* 从代码打开 cui_color_picker 的浮层 */
/* 虚线圆角矩形，虚线段绕过圆角连续（cui_pickers.c：拖放区、甘特计划） */
void cui__draw_dashed_rrect(cui_ctx *ui, cui_rect r, float rad, cui_color c, float th, float dash, float gap);
typedef struct { int highlight; int item_count; int prev_item_count; bool keyboard; } cui__menu_nav;
typedef struct { cui_color bg, bg_hover, bg_press, fg, border, border_hover; } cui__btn_colors;
cui__btn_colors cui__button_colors(cui_ctx *ui, cui_button_variant v, bool selected);
bool cui__icon_button_id(cui_ctx *ui, cui_id id, const char *icon, const cui_button_opts *o);
/* 用于标签本身已能识别的控件的边框（描边按钮、标签片、分组）。输入框、复选框与
 * 单选按钮保留 BORDER_STRONG（3:1）：边框是唯一标记它们的东西。 */
cui_color cui__quiet_edge(cui_ctx *ui, float hover);
cui_color cui__control_edge(cui_ctx *ui, float hover);   /* 输入框、勾选框、单选按钮、拖放区的 3:1 边框 */
cui_color cui__edge_on(cui_ctx *ui);                     /* 聚焦或展开的输入框的边框 */
void cui__focus_ring(cui_ctx *ui, int node, float alpha);   /* 在节点之后绘制的键盘焦点环 */
void cui__icon_swap(cui_ctx *ui, cui_id state_id, const char *icon, float size, cui_color c);
cui_id cui__position_id(cui_ctx *ui, uint32_t salt);       /* 由父节点与子索引导出的稳定 id */
void cui__chevron_node(cui_ctx *ui, float angle, float size, cui_color color);   /* 0 表示向下 */
int cui__initials(const char *name, char *out);   /* 姓名最多两个首字母，用于头像；out 容纳 16 字节 */
/* 为正在构建的工具栏（cui_chrome.c）中宽度为 w 的自定义项预留空间；放不下时返回
 * false，调用方应省略该项。没有工具栏时总是有空间。 */
bool cui__toolbar_reserve(cui_ctx *ui, float w);
/* 状态栏宽度预算（cui_chrome.c 内部 static cui__status_fits）：对外暴露两个变体。
 * fits_node：宽度由调用方给准（节点最终宽度，含自身内边距），自己算得出整块的组件用它。 */
bool cui__status_fits_node(cui_ctx *ui, float node_w);
/* 状态栏这一行里的分隔线要不要画：node 是当前容器节点，只有它正是栏那一行时才
 * 参与宽度预算（浮层里的分隔线不归栏管）。返回 false 表示该线放不下、别画。 */
bool cui__status_fits_sep(cui_ctx *ui, int node);
/* 文本输入框的两种外观：带框（表单里的普通输入框）与裸编辑器（内联进别的
 * 控件，例如下拉触发器的自定义编辑态）。 */
enum { CUI__FIELD_BOXED = 0, CUI__FIELD_BARE = 1 };
int cui__text_field(cui_ctx *ui, cui_id id, char *buf, size_t cap, const cui_input_opts *o, bool multiline, int style, const char *trailing_icon_default);
int cui__edit_lines(cui_ctx *ui, cui_font f, float size, const char *buf, int len, float width, cui_text_layout_line **out);   /* 编辑缓冲区的折行 */
void cui__label_text(cui_ctx *ui, const char *label, cui_font font, float size, cui_color color);
void cui__icon_node(cui_ctx *ui, const char *icon, float size, cui_color color);
void cui__field_label(cui_ctx *ui, const char *label);
void cui__field_message(cui_ctx *ui, const char *hint, const char *error);
int cui__scroll_begin_ex(cui_ctx *ui, cui_id id, const cui_box *box, bool horizontal);
void cui__nice_range(float lo, float hi, int target_ticks, float *out_lo, float *out_hi, float *out_step);
float cui__least_span(float a, float b, float steps);   /* v1.6：量级过大时范围的最小可分辨跨度 */
const char *cui__fmt_value(cui_ctx *ui, const char *fmt, float v);
/* 滑块按键作用于 0..1 位置（cui_controls.c）：方向键按 step 移动（Shift：十步），
 * Home 和End 跳到两端；在从右到左的布局中，Left 向末端移动 */
float cui__slider_keys(cui_ctx *ui, float t, float step, bool rtl);
/* 渐变片段（cui_curves.c）：裁剪到圆角矩形内的棋盘格，以及按 cui_gradient_eval
 * 着色绘制的色标渐变，其两端按 rad 取圆角 */
void cui__draw_checker(cui_ctx *ui, cui_rect r, float rad, float cell, cui_color light, cui_color dark);
void cui__draw_gradient_ramp(cui_ctx *ui, cui_rect r, float rad, const cui_gradient_stop *stops, int n);
/* 虚线圆角矩形，虚线段绕过圆角连续（cui_pickers.c） */
void cui__draw_dashed_rrect(cui_ctx *ui, cui_rect r, float rad, cui_color c, float th, float dash, float gap);
/* 图表标注（cui_instrument.c）：由每个接受它们的图表绘制 */
void cui__paint_annotations(cui_ctx *ui, const cui_chart_annotation *a, int n, cui_rect plot, double x0, double x1,
                            double y0, double y1, float label_top, bool gutter);
cui_chart_annotation *cui__copy_annotations(cui_ctx *ui, const cui_chart_annotation *a, int n);
/* 从 x0 到 x1、位于 y 的虚线细线：每隔 `period` 绘制 `dash` 点
 * （cui_instrument.c） */
void cui__draw_hdash(cui_ctx *ui, float x0, float x1, float y, float dash, float period, cui_color c);
/* 时间标尺（火焰图、追踪视图、瀑布图），由 cui_flame.c 中的三个视图共用并由测试
 * 校验：
 * cui__fl_step 给出至少覆盖 `raw` 秒的刻度步长，cui__fl_tick 给出相隔 `step` 的
 * 刻度标签（"4 min 50 s"），cui__fl_dur 以自身单位给出时长（"12.4 ms"、"1.50
 * min"），cui__fl_ruler_step 给出宽 `pw` 点的标尺在 t0..t1 上使用的步长，足以容
 * 纳视野内每个标签，cui__fl_tick_x 给出刻度 q 的绘制位置。 */
double cui__fl_step(double raw);
double cui__fl_ruler_step(cui_ctx *ui, float pw, double t0, double t1, double origin);
float cui__fl_tick_x(float px0, double k, double t0, double origin, double q, double step);
const char *cui__fl_tick(cui_ctx *ui, double t, double step);
const char *cui__fl_dur(cui_ctx *ui, double s);
void cui__scroll_end_ex(cui_ctx *ui);
/* 以最小幅度移动滚动区域 scroll_id 使 row_id 可见，两者均取自上一帧的布局；
 * 按 id 的 cui_scroll_reveal（cui_widgets.c） */
void cui__scroll_reveal(cui_ctx *ui, cui_id scroll_id, cui_id row_id);
/* 表/数据网格可排序表头 `column` 的一次点击（cui_data.c）：同列反转，
 * 异列在 `descending_first` 时从高到低、否则从低到高开始 */
void cui__sort_header_click(cui_table_sort *sort, int column, bool descending_first);
/* 数据网格的各行，供在其上拖拽的树形表格使用（cui_grid.c）：网格 `id` 上一帧把
 * 各行放在何处（吸顶表头下方的区域，以及随滚动移动的第 0 行顶部），首次布局之前
 * 为 false；对其滚动目标的微调；以及 cui_data_grid_row 刚开始的那一行本帧是否被
 * button 按下 */
bool cui__grid_rows_at(cui_ctx *ui, cui_id id, cui_rect *view, float *row0_top);
void cui__grid_scroll_by(cui_ctx *ui, cui_id id, float dy);
bool cui__grid_row_pressed(cui_ctx *ui, cui_mouse_button button);
/* 危险色填充上的文字/字形：白色，或深色主题较浅红上的近黑 */
static inline cui_color cui__on_danger(cui_ctx *ui) {
    return ui->mode == CUI_THEME_DARK ? cui__rgba(26, 10, 12, 255) : cui__rgba(255, 255, 255, 255);
}
cui_color cui__backdrop(cui_ctx *ui);
bool cui__keys_covered(cui_ctx *ui);   /* 打开的弹层位于正在构建的层之上，按键归它（cui_chrome.c） */

void cui__paint_scrollbars(cui_ctx *ui, cui_node *n, cui_rect clip);
void cui__paint_nav_highlight(cui_ctx *ui, cui_node *n, void *data);
void cui__paint_focus_ring_node(cui_ctx *ui, cui_node *n, void *data);
void cui__paint_sheen(cui_ctx *ui, cui_node *n, void *data);   /* 数据：float 强度或 NULL */

/* 绘制数据辅助函数 */
#define CUI_PAINT_DATA(ui, type) ((type *)cui__frame_alloc((ui), sizeof(type)))

cui_color cui__legible(cui_color fg, cui_color bg, float ratio);
cui_color cui__shade(cui_color c, float L, float chroma_mul);

/* ---- 文本编辑原语（cui_textedit.c），与代码编辑器共用 ---- */
#define CUI__UNDO_MAX 48
typedef struct cui_edit_state {
    int cursor, anchor;        /* 字节偏移 */
    float scroll_x, scroll_y;  /* 单行水平滚动 / 多行文本垂直滚动 */
    float preferred_x;         /* 用于多行文本中的上下移动 */
    bool selecting;
    float hover, focus;
    /* 多行文本的覆盖式滚动条：不占排版宽度、浮在文字上层，滚动后 0.9 秒自己隐去。
     * bar_hot 是这一帧指针是否落在右侧命中带里（只用来换光标与加粗），
     * bar_drag 是拇指被按住（1）；bar_t 是显隐补间。
     * bar_open 是"这次该不该在场"的开关：只有滚动/拖动才把它打开，指针挪上来
     * 打不开；开着的时候指针停在条上就不关，离开才关。它同时决定这一条带子
     * 要不要接管指针——不在场时右边缘那几点必须让给文字，否则末行的字选不中。 */
    bool bar_open;
    bool bar_hot;
    int bar_drag;
    float bar_grab, bar_t;
    float bar_total;           /* 内容总高（行数 × 行高），排版时更新 */
    double last_scroll;        /* 最近一次滚动的时刻，用来延时隐藏 */
    char *undo[CUI__UNDO_MAX];
    int undo_cursor[CUI__UNDO_MAX];
    int undo_count, undo_pos;
    double last_edit;
    int last_kind;
    int last_cursor;
    bool had_focus;
    bool init;
    bool show_password;
} cui_edit_state;
void cui__edit_attach(cui_ctx *ui, cui_id id, cui_edit_state *e);   /* 每个状态一次：历史记录随之释放 */
/* 编辑前的快照。kind：1 插入，2 删除，3 其他；一秒内在光标处的同类编辑合并为一
 * 步。 */
void cui__edit_undo_push(cui_ctx *ui, cui_edit_state *e, const char *buf, int kind);
bool cui__edit_undo_step(cui_ctx *ui, cui_edit_state *e, char *buf, size_t cap, bool redo);
int cui__edit_insert(char *buf, int *len, size_t cap, int pos, const char *s, int n);   /* 丢弃 '\r'；按能容纳的量截取，绝不截断半个码点 */
void cui__edit_delete(char *buf, int *len, int a, int b);
bool cui__edit_is_word(unsigned char c);
int cui__edit_word_left(const char *s, int pos);
int cui__edit_word_right(const char *s, int len, int pos);

/* ---- 语法高亮（cui_code.c）：代码块、代码编辑器与 diff 查看器 ---- */
typedef struct {
    const char *const *kw; const char *const *types; const char *line_comment, *line_comment2;
    bool block_comments, hash_preproc, backtick, no_caps_types, plain;
    bool fold_case;                    /* 关键字、类型与常量不区分大小写匹配（SQL） */
    const char *const *consts;         /* 更多按常量着色的词，或 NULL */
    /* Lua：块注释与长字符串都以双括号起、双括号收（--[[ ... ]]），与 C 的
     * 斜杠星号不同。这一位让 tokenize 与编辑器的块状态扫描改按 [[ ]] 找。 */
    bool lua_brackets;
} cui__lang;
typedef struct { int start, len; uint8_t kind; } cui__tok;
#define CUI__TK_COUNT 10   /* token 类型；颜色来自 cui__syntax_colors */
cui__lang cui__lang_for(const char *lang);
/* 对一行分词。*in_block 在行间传递未闭合的块注释。 */
int cui__tokenize(const cui__lang *L, bool json, const char *s, int n, bool *in_block, cui__tok *out, int cap);
/* 同上，但按代码块使用的语言名（"c"、"py"、"json"……）。 */
int cui__tokenize_lang(const char *lang, const char *s, int n, bool *in_block, cui__tok *out, int cap);
void cui__syntax_colors(cui_ctx *ui, cui_color *c);   /* 按 token 类型给出 CUI__TK_COUNT 种颜色 */
/* 以等宽字体在 (x, y) 绘制一行代码，设置了 lang 时高亮，超过 max_x 处停止；
 * *in_block 把块注释带到下一行。返回其后的 x。 */
float cui__draw_code_line(cui_ctx *ui, const char *lang, const char *s, int n, bool *in_block, float x, float y, float size, const cui_color *colors, float max_x);

#endif /* CUI_INTERNAL_H */
