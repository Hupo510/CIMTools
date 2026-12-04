/*
 * cui_sidenav 的实现：一块可以「折叠 / 展开」的侧边栏导航。
 *
 * 组件本身是即时模式的一段函数：每帧重建节点树，几何由当前面板宽度推出来，
 * 所以拖拽时不需要保存任何布局快照，宽度一动、下一帧整列就重排好了。
 *
 * 为什么用 CUI 内部接口（cui_internal.h）
 * --------------------------------------
 * 公开 API 里能做自绘的只有 cui_canvas，而它整块画布只有一个命中矩形，做
 * 不出「一行一个可 Tab、可各自悬停」的入口；cui_nav 自己也是这么实现的。
 * 因此这里与 cui_nav 用同一套原语：
 *
 *   cui__node_new / cui__open / cui__close   建节点树
 *   cui__interact / cui__mark_interactive    悬停、按下、焦点、拖拽
 *   cui__spring / cui__tween                 宽度弹簧与悬停淡入
 *   cui__draw_focus_ring                     键盘焦点环
 *   cui_draw_rect / cui_draw_icon / cui_draw_text
 *
 * 与 cui_nav 唯一的结构差异：cui_nav 每帧重建「滑动高亮」节点，而这里条目
 * 位置在两种形态间跨度很大（图标从左侧滑到顶部），滑动高亮会显得吵，所以
 * 选中态用每项自己的圆角底，跨形态也稳。
 *
 * 文本为什么要用 cui__font_line_height + cui__text_center_offset
 * --------------------------------------------------------------
 * cui_draw_text 的 pos 是「行顶」而不是「文字中心」：它内部把基线算在
 * `行顶 + 字体 ascent` 上，而 ascent 来自字体的 line metrics（含上下行间
 * 距），并不等于字形墨迹的顶。用「行框高度一半」把行顶摆到中线，得到的只
 * 是**行框**居中，不是**字**居中——墨迹在行框里天生不对称（汉字上留白多、
 * 下留白少，数字更明显），结果就是整行字看起来往下掉 1 点左右。
 *
 * 开了 CUI_WIN_TEXT 之后，CUI 提供 `cui__text_center_offset()`：它用
 * DirectWrite 逐个字形取 ink bounds（墨迹上下界），求出这批字真实的视觉中
 * 心与行框中心的差，作为一次性加在行顶上的修正量（cui_internal.h 里有声
 * 明，CUI 自己的 draw_text_at / 文本节点绘制都走这条公式）。本文件所有画
 * 文字的地方都按 `cy - fh/2 + offset` 定位，因此两态、两种字号、图标与文
 * 字、徽标与数字的视觉中线都落在同一条水平线上。
 */
#include "cui_sidenav.h"
#include "cui_internal.h"

/* ------------------------------------------------------------------------ */
/* 尺寸常量                                                                  */
/* ------------------------------------------------------------------------ */

#define SN_PAD_X        6.0f    /* 面板左右内边距：瓦片 56 = 68 - 2×6 */
#define SN_PAD_Y        8.0f    /* 面板上下内边距 */
#define SN_ITEM_PAD_X   8.0f    /* 条目内左右留白（展开态图标左边距） */
#define SN_ICON_GAP     8.0f    /* 展开态：图标与文本的水平间距 */
#define SN_ICON_TOP     9.0f    /* 折叠态：图标顶边到瓦片顶边的距离 */
#define SN_SHORT_BASE   14.0f   /* 折叠态：短文本基线区中心到瓦片底边 */
#define SN_BADGE_GAP    5.0f    /* 展开态：徽标与右缘、与文本之间的距离 */
/*
 * 右缘拖拽条宽度（命中区）。它**压在面板自己的右侧留白里**，不额外占宽度：
 * 面板内边距 SN_PAD_X = 6，条目净宽是 w - 12，所以最后 6 点是空的，拖拽条
 * 取其中 5 点（留 1 点缓冲，免得与条目右缘争命中）。这样侧边栏的总宽就是
 * 面板宽 w，右边的控件可以严丝合缝地贴在分隔线上。
 */
#define SN_HANDLE_W     5.0f
#define SN_COMPACT_W    68.0f   /* 默认折叠宽度 */
#define SN_EXPANDED_W   216.0f  /* 默认展开宽度 */
#define SN_HYSTERESIS   0.08f   /* 形态切换的滞回带宽（占两极差值） */
/*
 * 底部固定组与滚动列表之间的距离。分隔线本身 1 点，加上组内的首行间距与
 * 条目间距，视觉上空出 10 点上下，够把「固定区」和「列表」分开，又不会让
 * 折叠栏（高 58 的瓦片）看起来被顶上去。
 */
#define SN_BOTTOM_GAP   8.0f

/* 拖拽条上的竖条宽度 */
#define SN_BAR_W        3.0f

/* ------------------------------------------------------------------------ */
/* 状态                                                                      */
/* ------------------------------------------------------------------------ */

/*
 * 面板级状态，挂在实例 id 上。宽度用弹簧而不是直接赋值，这样
 * 「点按钮折叠」「双击拖拽条」这类跳变也会以动画过去。
 */
typedef struct sn_state {
    cui_spring width;       /* 面板宽度（逻辑点），弹簧驱动 */
    int mode;               /* 当前形态 CUI_SIDENAV_* */
    int selected;           /* 内部选中项；宿主给了 selected 指针时仅作镜像 */
    bool inited;            /* 首次使用：把宽度直接对到目标，避免从 0 弹开 */
    bool dragging;          /* 正在拖右缘 */
    float drag_w;           /* 拖拽中由指针换算出的原始宽度 */
    float handle;           /* 拖拽条高亮 0..1 */
    /*
     * 浮层锚点：最近一次被激活的操作型条目。存下来而不是"本帧点了谁"，是
     * 因为 cui_popover 在打开的那一帧和下一帧都要重新取一次锚点，若第二帧
     * 取到的是别的条目，浮层会当场跳一下。
     */
    cui_id act_id;          /* 该条目的节点 id；0 表示还没激活过 */
    int act_index;          /* 它的下标，条目表变短时用来丢弃过期的锚点 */
} sn_state;

/* 条目级状态：每个条目一份，按条目 id 存放 */
typedef struct sn_item_state {
    float hover;            /* 悬停淡入 0..1 */
    float focus;            /* 焦点环透明度 0..1 */
    cui_spring press;       /* 按下时的缩放（1 = 原尺寸） */
} sn_item_state;

/* 条目绘制参数。构建期填好，绘制期只读，避免在绘制回调里再算布局。 */
typedef struct sn_item_paint {
    float t;                /* 0 折叠 .. 1 展开，已平滑 */
    float icon_size;        /* 图标边长 */
    float wide_text;        /* 展开态字号（已乘用户文本缩放） */
    float short_text;       /* 折叠态字号（已乘用户文本缩放） */
    float radius;           /* 圆角 */
    float badge_h;          /* 徽标高度 */
    float hover;            /* 悬停强度 0..1 */
    float focus;            /* 焦点环透明度 0..1 */
    cui_color sel_bg;       /* 选中底色（强调色 + 明暗两档透明度） */
    bool selected;          /* 是否为当前选中项 */
    const char *icon;       /* 图标串 */
    const char *label;      /* 展开态文本（已去掉 "##" 之后的部分） */
    int label_len;
    const char *short_label;/* 折叠态短文本 */
    int short_len;
    const char *badge;      /* 已格式化好的徽标文本，NULL 表示不显示 */
} sn_item_paint;

/* 分组标题的绘制参数 */
typedef struct sn_section_paint {
    const char *title;      /* 标题文字，可为 NULL */
    int len;
    float t;                /* 0 折叠 .. 1 展开：标题淡入、分隔线淡出 */
} sn_section_paint;

/*
 * 面板本体的绘制参数。面板自己画一条「贴右边分割线」的细滚动条——不用
 * CUI 内置那根，因为内置滚动条固定画在滚动区右缘内侧 3~9 点，在 68 点宽
 * 的折叠栏里会直接压在图标和徽标上；这里把滚动区做宽（见主入口里的说明）
 * 让内置那根整个落在裁剪区外面，再在面板右侧留白里自己画。
 */
typedef struct sn_panel_paint {
    cui_id scroll_id;       /* 滚动区的 id：绘制期用它取滚动状态（偏移、内容高） */
} sn_panel_paint;

/* ------------------------------------------------------------------------ */
/* 纯函数：几何与文本                                                        */
/* ------------------------------------------------------------------------ */

/**
 * @brief 由面板宽度推出条目度量。
 *
 * 先把宽度线性映射到 0..1，再做 smoothstep（3t²-2t³）平滑：两端斜率
 * 为 0，所以拖到两极附近时图标与文字不会还在动，手感更「咬合」。
 * 之后所有度量都是这个平滑值的线性插值。
 *
 * @param width 面板宽度，逻辑点
 * @param compact_width 折叠宽度，<= 0 或非法时按 68
 * @param expanded_width 展开宽度，不大于折叠宽度时按折叠宽度 + 148
 * @return 度量；`t` 已夹在 0..1
 */
cui_sidenav_metrics cui_sidenav_measure(float width, float compact_width,
                                        float expanded_width) {
    cui_sidenav_metrics m;
    memset(&m, 0, sizeof m);
    float lo = compact_width > 0 ? compact_width : SN_COMPACT_W;
    float hi = expanded_width > lo ? expanded_width : lo + 148.0f;
    float raw = cui__clampf((width - lo) / (hi - lo), 0.0f, 1.0f);
    float t = raw * raw * (3.0f - 2.0f * raw);
    m.t = t;
    m.item_h = cui__lerp(58.0f, 34.0f, t);          /* 瓦片 58 → 行 34 */
    m.icon_size = cui__lerp(22.0f, 16.0f, t);       /* 图标 22 → 16 */
    m.wide_text = 13.0f;                            /* 展开态用主题正文尺寸 */
    m.short_text = 10.5f;                           /* 折叠态只有瓦片一半宽 */
    m.item_gap = cui__lerp(6.0f, 2.0f, t);          /* 瓦片之间松、行之间紧 */
    m.section_h = cui__lerp(18.0f, 34.0f, t);       /* 折叠时只留分隔线的高度 */
    m.radius = cui__lerp(12.0f, 8.0f, t);           /* 瓦片更圆，行更方 */
    m.badge_h = cui__lerp(15.0f, 16.0f, t);
    return m;
}

/**
 * @brief 把连续宽度量化成形态，带滞回。
 *
 * 判定点在两极中点，滞回带把「展开」与「折叠」两个阈值拉开 8% 的差值：
 * 指针停在阈值上轻微抖动时不会来回切形态。
 *
 * @param width 当前面板宽度，逻辑点
 * @param compact_width 折叠宽度
 * @param expanded_width 展开宽度
 * @param current_mode 当前形态；非法值按折叠处理
 * @return 应该采用的形态
 * @note 三个宽度参数非法时返回 `current_mode`，不做任何切换
 */
int cui_sidenav_mode_for_width(float width, float compact_width,
                               float expanded_width, int current_mode) {
    float lo = compact_width > 0 ? compact_width : SN_COMPACT_W;
    float hi = expanded_width > lo ? expanded_width : lo + 148.0f;
    if (hi - lo < 1.0f) return current_mode;
    float mid = lo + (hi - lo) * 0.5f;
    float half = (hi - lo) * SN_HYSTERESIS * 0.5f;
    if (half < 1.0f) half = 1.0f;
    if (current_mode == CUI_SIDENAV_EXPANDED)
        return width < mid - half ? CUI_SIDENAV_COMPACT : CUI_SIDENAV_EXPANDED;
    return width > mid + half ? CUI_SIDENAV_EXPANDED : CUI_SIDENAV_COMPACT;
}

/**
 * @brief 把计数写成徽标文本。
 *
 * @param buf 输出缓冲，可为 NULL
 * @param cap 缓冲容量（含结尾 0）
 * @param badge 计数；<= 0 表示没有徽标
 * @return 写入的字节数（不含结尾 0）
 * @note 超过 99 一律写 "99+"，保持徽标宽度稳定，不会把行尾挤变形
 */
int cui_sidenav_badge_text(char *buf, size_t cap, int badge) {
    if (!buf || cap == 0) return 0;
    if (badge <= 0) { buf[0] = '\0'; return 0; }
    int n = badge > 99 ? snprintf(buf, cap, "99+") : snprintf(buf, cap, "%d", badge);
    if (n < 0) { buf[0] = '\0'; return 0; }
    return n < (int)cap ? n : (int)cap - 1;
}

/**
 * @brief 读当前面板宽度。
 *
 * 只读不建：用 cui__state_lazy(..., false) 探测状态是否已经存在，避免
 * 「查询宽度」这个动作本身给一个还没画过的实例建立状态。
 *
 * @param ui 上下文，可为 NULL（返回 0）
 * @param id 实例 id，NULL 表示默认实例
 * @return 面板宽度（逻辑点）；实例未画过、或状态尺寸不匹配时返回 0
 */
float cui_sidenav_width(cui_ctx *ui, const char *id) {
    if (!ui) return 0.0f;
    const char *idstr = (id && *id) ? id : "#cui_sidenav";
    sn_state *st = cui__state_lazy(ui, cui_make_id(ui, idstr), sizeof(sn_state), false);
    return st ? st->width.x : 0.0f;
}

/* ------------------------------------------------------------------------ */
/* 绘制辅助                                                                  */
/* ------------------------------------------------------------------------ */

/**
 * @brief 在 [a, b] 上把 x 映射成 0..1 的平滑闸门。
 *
 * 用来做两种文本的交叉淡入淡出：宽文本在 t 过了 0.55 才开始出现，短文本
 * 在 t 超过 0.45 之前就已消失，中间一小段两者都接近透明，避免两层文字
 * 叠在一起糊成一团。
 *
 * @param x 输入（本组件里是 t）
 * @param a 起点：x <= a 时返回 0
 * @param b 终点：x >= b 时返回 1
 * @return 0..1
 */
static float sn_gate(float x, float a, float b) {
    if (x <= a) return 0.0f;
    if (x >= b) return 1.0f;
    float u = (x - a) / (b - a);
    return u * u * (3.0f - 2.0f * u);
}

/**
 * @brief 「按可用宽度截断」的结果。
 *
 * 把「量宽度」和「画」拆开，是为了让调用方能在“先知道最终多宽”之后再决定
 * 横向位置——折叠态的短文本要水平居中，如果按 `max_w` 居中而实际被省略号
 * 截短了，看上去就会偏左。
 */
typedef struct sn_fit {
    int   cut;      /**< 实际绘制的前缀字节数；0 表示一个字都放不下 */
    float prefix;   /**< 前缀宽度（逻辑点） */
    float total;    /**< 前缀 + 省略号的宽度；未截断时等于整段宽度 */
    bool  ell;      /**< 是否补了省略号 */
} sn_fit;

/**
 * @brief 按可用宽度把一段 UTF-8 文本切成「放得下的前缀 + 省略号」。
 *
 * 逐码点累加宽度（不按字节切，避免把多字节字符切成乱码），给省略号预留
 * 位置后取最长前缀。
 *
 * @param ui 上下文
 * @param font 字体角色
 * @param size 字号，逻辑点
 * @param text UTF-8 文本
 * @param len 字节数
 * @param max_w 可用宽度，逻辑点
 * @return 截断结果；`text` 为空或 `len==0` 时各字段均为 0
 * @note `len` 为负按 `strlen` 处理，与 `cui_draw_text` 的约定保持一致
 */
static sn_fit sn_text_fit(cui_ctx *ui, cui_font font, float size, const char *text,
                          int len, float max_w) {
    sn_fit f;
    memset(&f, 0, sizeof f);
    if (!text) return f;
    if (len < 0) len = (int)strlen(text);
    if (len == 0) return f;
    cui_text_metrics m = cui_measure_text(ui, font, size, text, len);
    f.cut = len;
    f.prefix = m.width;
    f.total = m.width;
    if (m.width <= max_w) return f;

    float ell = cui_measure_text(ui, font, size, "…", -1).width;
    if (max_w <= ell) { f.cut = 0; f.prefix = 0; f.total = 0; return f; }
    int cut = 0;
    float acc = 0;
    while (cut < len) {
        uint32_t cp = 0;
        int step = cui__utf8_decode(text + cut, len - cut, &cp);
        if (step <= 0) step = 1;
        float cw = cui_measure_text(ui, font, size, text + cut, step).width;
        if (acc + cw + ell > max_w) break;
        acc += cw;
        cut += step;
    }
    f.cut = cut;
    f.prefix = acc;
    f.total = acc + ell;
    f.ell = true;
    return f;
}

/**
 * @brief 用已算好的截断结果，把一行文本画在指定基线（视觉中线）上。
 *
 * 垂直定位是这里的关键：`cui_draw_text` 的 y 是「行顶」，行顶到基线由字体
 * 的 line metrics 决定，而墨迹在行框里并不上下对称。所以先取字体行高
 * `fh`，把行顶摆到「中线 - fh/2」，再叠上 `cui__text_center_offset` 给出
 * 的逐字形墨迹修正——这正是 CUI 内部 `cui__draw_text_at` 用的同一个公式，
 * 也是 CUI_WIN_TEXT_AUTO_CENTER 唯一生效的地方（未开 DW 时它恒返回 0，
 * 公式退化成纯几何居中，行为不变）。
 *
 * 截断时用**前缀**的修正量，省略号跟着同一条基线画：否则两段文本各按自己
 * 的墨迹中心对齐，同一行里会出现高低差。
 *
 * @param ui 上下文
 * @param font 字体角色
 * @param size 字号，逻辑点
 * @param text UTF-8 文本
 * @param f 截断结果，来自 sn_text_fit（含实际要画的字节数）
 * @param x 前缀左边界，逻辑点（绝对坐标）
 * @param cy 文本视觉中线 y
 * @param color 颜色（含透明度）
 */
static void sn_text_paint(cui_ctx *ui, cui_font font, float size, const char *text,
                          const sn_fit *f, float x, float cy, cui_color color) {
    if (f->cut <= 0 && !f->ell) return;
    float fh = cui__font_line_height(ui, font, size);
    float y = cy - fh * 0.5f + cui__text_center_offset(ui, font, size, text, f->cut);
    if (f->cut > 0)
        cui_draw_text(ui, font, size, (cui_vec2){ x, y }, color, text, f->cut);
    if (f->ell)
        cui_draw_text(ui, font, size, (cui_vec2){ x + f->prefix, y }, color, "…", -1);
}

/**
 * @brief 画一行左对齐文本，垂直视觉居中于 cy，超宽截断补省略号。
 *
 * @param ui 上下文
 * @param font 字体角色
 * @param size 字号，逻辑点
 * @param text UTF-8 文本
 * @param len 字节数
 * @param x 左边界，逻辑点（绝对坐标）
 * @param cy 文本视觉中心 y
 * @param max_w 可用宽度；<= 1 时直接不画
 * @param color 颜色（含透明度）
 */
static void sn_text_line(cui_ctx *ui, cui_font font, float size, const char *text,
                         int len, float x, float cy, float max_w, cui_color color) {
    if (!text || len == 0 || max_w <= 1.0f || color.a == 0) return;
    sn_fit f = sn_text_fit(ui, font, size, text, len, max_w);
    sn_text_paint(ui, font, size, text, &f, x, cy, color);
}

/**
 * @brief 画一行水平居中于 cx、垂直视觉居中于 cy 的文本。
 *
 * 先量出「截断后的实际宽度」再回推左边界：直接按框宽居中，在被省略号截短
 * 时看上去会偏左。
 *
 * @param ui 上下文
 * @param font 字体角色
 * @param size 字号，逻辑点
 * @param text UTF-8 文本
 * @param len 字节数
 * @param cx 水平中心
 * @param cy 垂直视觉中心
 * @param max_w 可用宽度
 * @param color 颜色（含透明度）
 */
static void sn_text_center(cui_ctx *ui, cui_font font, float size, const char *text,
                           int len, float cx, float cy, float max_w, cui_color color) {
    if (!text || len == 0 || max_w <= 1.0f || color.a == 0) return;
    sn_fit f = sn_text_fit(ui, font, size, text, len, max_w);
    if (f.total <= 0) return;
    sn_text_paint(ui, font, size, text, &f, cx - f.total * 0.5f, cy, color);
}

/**
 * @brief 量一个徽标的宽度：单字符是正圆，多字符是按内容伸缩的胶囊。
 *
 * @param ui 上下文
 * @param text 徽标文本（"3"、"99+" 之类）
 * @param h 徽标高度，逻辑点
 * @return 宽度；文本为空时返回 0
 */
static float sn_badge_w(cui_ctx *ui, const char *text, float h) {
    if (!text || !*text) return 0.0f;
    cui_text_metrics m = cui_measure_text(ui, CUI_FONT_MEDIUM, h * 0.68f, text, -1);
    float w = m.width + h * 0.42f;
    return w < h ? h : w;
}

/**
 * @brief 绘制一条导航项。
 *
 * 顺序：底（选中/悬停）→ 图标 → 长文本 → 短文本 → 徽标 → 焦点环。
 * 图标与徽标在折叠态会互相压角，顺序保证徽标永远在最上层。
 *
 * 所有位置都基于节点本帧的最终矩形算，因此拖拽中宽度每帧变化也不需要
 * 额外同步；唯一的「跨帧记忆」是 t、hover、focus 这些标量。
 *
 * @param ui 上下文
 * @param n 条目节点（矩形已是最终值）
 * @param data `sn_item_paint *`
 */
static void sn_paint_item(cui_ctx *ui, cui_node *n, void *data) {
    sn_item_paint *p = (sn_item_paint *)data;
    cui_rect r = n->rect;
    float t = p->t;
    if (r.w <= 0 || r.h <= 0) return;

    /* 前景色：选中用强调色；未选中在次要色与前景色之间随悬停提亮 */
    cui_color fg = p->selected
                 ? CUI_C(ui, ACCENT)
                 : cui_mix(CUI_C(ui, TEXT_SECONDARY), CUI_C(ui, FOREGROUND), p->hover * 0.75f);

    /* ---- 1. 底：选中优先，悬停叠加 ---- */
    if (p->selected || p->hover > 0.01f) {
        /* 选中底不用 ACCENT_SUBTLE：那个令牌的透明度是主题定的，深色下几乎
         * 看不见选中的是哪一格。这里直接用强调色 + 明暗两档透明度，保证两种
         * 主题下都「一眼看出选中」，同时仍然跟随强调色。 */
        cui_color bg = p->selected ? p->sel_bg : cui_alpha(CUI_C(ui, HOVER), p->hover);
        if (p->selected && p->hover > 0.01f)
            bg = cui_mix(bg, CUI_C(ui, HOVER), p->hover * 0.6f);
        cui_draw_rect(ui, r, CUI_CORNERS(p->radius), bg);
    }

    /* ---- 2. 图标：折叠态居中于瓦片顶部 ↔ 展开态靠左垂直居中 ---- */
    float icon = p->icon_size;
    float icon_cx = cui__lerp(r.w * 0.5f, SN_ITEM_PAD_X + icon * 0.5f, t);
    float icon_cy = cui__lerp(SN_ICON_TOP + icon * 0.5f, r.h * 0.5f, t);
    cui_rect ir = { r.x + icon_cx - icon * 0.5f, r.y + icon_cy - icon * 0.5f, icon, icon };
    cui_draw_icon(ui, p->icon, ir, icon, fg);

    /* ---- 3a. 展开态长文本：图标右侧、垂直居中，右侧给徽标让位 ---- */
    float a_wide = sn_gate(t, 0.55f, 0.88f);
    if (p->label && a_wide > 0.01f) {
        float x = r.x + SN_ITEM_PAD_X + icon + SN_ICON_GAP;
        float right = r.x + r.w - SN_ITEM_PAD_X;
        if (p->badge) right -= sn_badge_w(ui, p->badge, p->badge_h) + SN_BADGE_GAP;
        cui_font font = p->selected ? CUI_FONT_MEDIUM : CUI_FONT_BODY;
        sn_text_line(ui, font, p->wide_text, p->label, p->label_len, x,
                     r.y + r.h * 0.5f, right - x, cui_alpha(fg, a_wide));
    }

    /* ---- 3b. 折叠态短文本：图标下方、水平居中 ---- */
    float a_short = 1.0f - sn_gate(t, 0.12f, 0.45f);
    if (p->short_label && a_short > 0.01f) {
        /* 居中交给 sn_text_center：它按「截断后的实际宽度」回推左边界，
         * 且垂直方向带逐字形墨迹修正，和图标、徽标共用同一条视觉中线。 */
        sn_text_center(ui, CUI_FONT_BODY, p->short_text, p->short_label, p->short_len,
                       r.x + r.w * 0.5f, r.y + r.h - SN_SHORT_BASE,
                       r.w - 4.0f, cui_alpha(fg, a_short));
    }

    /* ---- 4. 徽标：折叠态压在图标右上角 ↔ 展开态贴条目右缘 ---- */
    if (p->badge && *p->badge) {
        float bh = p->badge_h;
        float bw = sn_badge_w(ui, p->badge, bh);
        /* 折叠：中心落在图标右上角内侧一点，看起来是「挂在角上」 */
        float cx_compact = icon_cx + icon * 0.5f - bh * 0.22f;
        float cy_compact = icon_cy - icon * 0.5f + bh * 0.22f;
        float cx_wide = r.w - SN_ITEM_PAD_X - bw * 0.5f;
        float cx = cui__lerp(cx_compact, cx_wide, t);
        float cy = cui__lerp(cy_compact, r.h * 0.5f, t);
        cui_rect br = { r.x + cx - bw * 0.5f, r.y + cy - bh * 0.5f, bw, bh };
        cui_draw_rect(ui, br, CUI_CORNERS(bh * 0.5f), CUI_C(ui, DANGER));
        /* 数字：白色，水平居中于胶囊、垂直用同一套墨迹修正。
         * 徽标只有 15 点高，1 点的基线下坠在视觉上占 7%，特别显眼——这里
         * 一旦漏掉 center_offset，「数字不居中」会比正文更先被看出来。 */
        float size = bh * 0.68f;
        sn_text_center(ui, CUI_FONT_MEDIUM, size, p->badge, -1,
                       br.x + br.w * 0.5f, br.y + br.h * 0.5f, br.w,
                       cui__rgba(255, 255, 255, 255));
    }

    /* ---- 5. 键盘焦点环：键盘操作时才显示，指针点击后隐藏 ---- */
    if (p->focus > 0.01f)
        cui__draw_focus_ring(ui, r, CUI_CORNERS(p->radius), p->focus);
}

/**
 * @brief 绘制分组标题。
 *
 * 展开态：显示标题（淡入），折叠态：收成一条居中的短分隔线（瓦片窄，
 * 标题放不下，但仍要看得出分组边界）。
 *
 * @param ui 上下文
 * @param n 分组节点
 * @param data `sn_section_paint *`
 */
static void sn_paint_section(cui_ctx *ui, cui_node *n, void *data) {
    sn_section_paint *p = (sn_section_paint *)data;
    cui_rect r = n->rect;
    if (r.w <= 0 || r.h <= 0) return;
    float cy = r.y + r.h * 0.5f;
    if (p->title && p->t > 0.01f) {
        float size = cui__fs(ui, ui->theme.text_sm);
        float a = sn_gate(p->t, 0.25f, 0.75f);
        float x = r.x + SN_ITEM_PAD_X + 2.0f;
        sn_text_line(ui, CUI_FONT_MEDIUM, size, p->title, p->len, x, cy,
                     r.x + r.w - x - SN_ITEM_PAD_X, cui_alpha(CUI_C(ui, TEXT_MUTED), a));
    } else if (p->t < 0.99f) {
        float lw = r.w * 0.5f;
        if (lw > 24.0f) lw = 24.0f;
        cui_rect line = { r.x + (r.w - lw) * 0.5f, cy - 0.5f, lw, 1.0f };
        cui_draw_rect(ui, line, CUI_CORNERS(0), cui_alpha(CUI_C(ui, BORDER_STRONG), 0.5f * (1.0f - p->t)));
    }
}

/**
 * @brief 绘制面板右侧那条贴边细滚动条。
 *
 * 之所以自己画而不用 CUI 内置滚动条：内置那根固定画在滚动区右缘内侧
 * 3~9 点处，而折叠态面板只有 68 点宽、瓦片 56 点宽居中，那根 6~8 点宽
 * 的条子正好压在图标和徽标上。这里改成 3 点宽、右侧与分割线严丝合缝，
 * 落在面板右侧 6 点留白里，谁都不碰。
 *
 * 可见度沿用 CUI 自己的 `bar_t`：滚轮一动它就淡入，0.9 秒无操作后淡出，
 * 于是「有内容可滚」这件事仍然只在需要时出现，静态截图里是干净的。
 *
 * @param ui 上下文
 * @param n 面板节点（用它的矩形定位）
 * @param data `sn_panel_paint *`
 * @note 只读滚动状态，不做命中登记：细条太窄，拖动体验不如滚轮，
 *       命中区留给内容本身（避免 6 点宽的抓取带抢走瓦片右缘的点击）
 */
static void sn_paint_panel(cui_ctx *ui, cui_node *n, void *data) {
    sn_panel_paint *p = (sn_panel_paint *)data;
    cui_rect r = n->rect;
    if (r.w <= 0 || r.h <= 0) return;

    /* 滚动状态是上一帧布局写的：内容高、视口高、当前偏移都在里面 */
    cui_scroll_state *ss = cui_state(ui, p->scroll_id, sizeof *ss);
    float view = ss->view_h, content = ss->content_h;
    if (view < 12.0f) return;                  /* 视口还没布局（首帧）或被压扁 */
    if (content <= view + 0.5f) return;        /* 装得下：不出现滚动条 */
    float alpha = 0.34f * ss->bar_t;
    if (alpha <= 0.01f) return;                /* 已淡出 */

    /* 滑块高度按「视口/内容」比例，最短 28 点保证还能看见 */
    float thumb = view * (view / content);
    if (thumb < 28.0f) thumb = 28.0f;
    if (thumb > view - 8.0f) thumb = view - 8.0f;
    float track = view - 8.0f - thumb;         /* 上下各留 4 点，滑块不出圆弧 */
    float max_y = content - view;
    float k = max_y > 0 ? cui__clampf(ss->y / max_y, 0.0f, 1.0f) : 0.0f;
    float y = r.y + SN_PAD_Y + 4.0f + k * track;

    /* 右缘紧贴面板边缘 = 紧贴那条分割线 */
    cui_rect bar = { r.x + r.w - SN_BAR_W, y, SN_BAR_W, thumb };
    cui_draw_rect(ui, bar, CUI_CORNERS(SN_BAR_W * 0.5f), cui_alpha(CUI_C(ui, FOREGROUND), alpha));
}

/**
 * @brief 绘制右缘拖拽条。
 *
 * 常驻一条 1 点的分隔线（画在面板的**最后一列像素**上，因此它既属于侧栏
 * 又是侧栏与右侧内容的分界）；悬停或拖拽时叠一根 3 点竖条，告诉用户「这里
 * 可以拖」。竖条与分隔线右对齐、铺满整个高度——上下留缺口会让人以为「只有
 * 中间一段能拖」，也让侧栏在短窗口下看起来被切了一截。
 *
 * 高亮色固定为 #1f6feb（GitHub 的强调蓝），**不跟主题令牌走**：侧栏的分隔
 * 线在深浅两套主题下都能看清，但「可拖」这个动作需要一个稳定的视觉签名，
 * 跟着强调色走会在换主题时变灰变淡，看不出是同一件事。
 *
 * @param ui 上下文
 * @param n 拖拽条节点
 * @param data `float *`，0..1 的高亮强度
 */
static void sn_paint_handle(cui_ctx *ui, cui_node *n, void *data) {
    float a = *(float *)data;
    cui_rect r = n->rect;
    if (r.w <= 0 || r.h <= 0) return;
    /* 常驻分隔线：贴在本节点右缘 = 面板右缘，右邻控件从这里开始 */
    cui_rect sep = { r.x + r.w - 1.0f, r.y, 1.0f, r.h };
    cui_draw_rect(ui, sep, CUI_CORNERS(0), CUI_C(ui, BORDER_SUBTLE));
    if (a <= 0.01f) return;
    /* 高亮条压在分隔线原位、向右对齐、铺满高度：视觉上就是「分割线亮起来」 */
    cui_rect bar = { r.x + r.w - SN_BAR_W, r.y, SN_BAR_W, r.h };
    cui_draw_rect(ui, bar, CUI_CORNERS(0), cui_alpha(cui__rgba(0x1f, 0x6f, 0xeb, 255), a));
}

/* ------------------------------------------------------------------------ */
/* 建节点：条目与分组标题                                                     */
/* ------------------------------------------------------------------------ */

/*
 * 建条目所需的上下文。打包成结构体而不是十几个参数，是因为滚动列表和底部
 * 固定区要跑**同一段**建节点代码——抄成两份，将来改徽标或改交互必然漏掉
 * 一边。
 */
typedef struct sn_build_ctx {
    const cui_sidenav_metrics *m;  /* 本帧度量 */
    float item_w;                  /* 条目净宽（面板宽 - 两侧内边距） */
    float wide_size;               /* 展开态字号（已乘文本缩放） */
    float short_size;              /* 折叠态字号（已乘文本缩放） */
    cui_color sel_bg;              /* 选中底色 */
    int sel;                       /* 当前选中下标，点击后在本函数内更新 */
    /* ---- 以下为出参，回给主入口 ---- */
    int act;                       /* 本帧被点中的操作型条目下标；-1 表示没有 */
    cui_id act_id;                 /* 它（或最后一条）的节点 id，用作浮层锚点 */
    cui_id last_item;              /* 最后建出来的条目节点 id */
    bool changed;                  /* 本帧是否有条目被选中/激活 */
} sn_build_ctx;

/**
 * @brief 建一"趟"条目：滚动列表里的，或者底部固定区里的。
 *
 * 只挑属于本趟的条目（`.bottom` 与 `bottom_pass` 一致），其余直接跳过，因此
 * 调用方可以用同一次遍历覆盖两组。下标 `k` 始终是 entries 里的原始下标，
 * 选中态与宿主的路由表都不必跟着分组变化。
 *
 * @param ui 上下文
 * @param entries 条目数组
 * @param count 条目数量
 * @param bottom_pass true 建底部固定组，false 建滚动列表
 * @param c 度量入参 + 交互出参，详见 sn_build_ctx
 */
static void sn_build_items(cui_ctx *ui, const cui_sidenav_entry *entries, int count,
                           bool bottom_pass, sn_build_ctx *c) {
    const cui_sidenav_metrics *m = c->m;
    for (int k = 0; k < count; k++) {
        const cui_sidenav_entry *e = &entries[k];
        if (!e) continue;

        /* 分组标题永远跟着列表滚：把一个标题钉在底部只会得到一条孤零零的
         * 分隔线，没有意义 */
        bool in_bottom = e->bottom && e->kind != CUI_SIDENAV_SECTION;
        if (in_bottom != bottom_pass) continue;

        /* ---- a. 分组标题 ---- */
        if (e->kind == CUI_SIDENAV_SECTION) {
            int si = cui__node_new(ui, 0);   /* 标题不需要交互，用匿名节点 */
            cui_node *sn = &ui->nodes[si];
            sn->w = CUI_PX(c->item_w);
            sn->h = CUI_PX(m->section_h);
            sn->self_align = CUI_ALIGN_START;
            sn_section_paint *sp = cui__frame_alloc(ui, sizeof *sp);
            sp->title = e->label;
            sp->len = e->label ? cui__display_len(e->label) : 0;
            sp->t = m->t;
            sn->paint = sn_paint_section;
            sn->paint_data = sp;
            continue;
        }

        /* ---- b. 普通条目 / 操作型条目 ---- */
        if (!e->label) continue;
        bool action = e->kind == CUI_SIDENAV_ACTION;

        cui_push_id_int(ui, k);
        cui_id iid = cui_make_id(ui, e->label);
        cui_pop_id(ui);

        /* 交互：上一帧的命中结果 -> 悬停/按下/点击/焦点 */
        cui_interact r = cui__interact(ui, iid, CUI_IF_FOCUSABLE);
        sn_item_state *is = cui_state(ui, iid, sizeof *is);
        if (is->press.x == 0 && is->press.v == 0) is->press.x = 1.0f;   /* 首次调用 */
        cui__tween(ui, &is->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
        cui__tween(ui, &is->focus, r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
        cui__spring(ui, &is->press, r.pressed ? CUI__PRESS_WIDE : 1.0f, CUI_SPRING_SNAPPY);
        if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
        if (r.clicked) {
            if (action) {
                /* 操作型条目不抢选中：否则"设置"会一直亮着，看上去像打开了
                 * 一个并不存在的设置页，而当前页反而没了高亮 */
                c->act = k;
                c->act_id = iid;
            } else {
                c->sel = k;
            }
            c->changed = true;
        }

        /* 节点：整行一个自绘节点。宽度显式给定（滚动区比面板宽，不能用
         * CUI_FILL），左对齐落在滚动区起点 = 面板左内边距上 */
        int it = cui__node_new(ui, iid);
        cui_node *n = &ui->nodes[it];
        n->w = CUI_PX(c->item_w);
        n->h = CUI_PX(m->item_h);
        n->self_align = CUI_ALIGN_START;
        n->scale = is->press.x;   /* 按下时 0.98，像被指尖压了一下 */
        cui__mark_interactive(ui, it, CUI_IF_FOCUSABLE);

        /* 绘制参数：构建期一次填好，绘制期只读 */
        sn_item_paint *ip = cui__frame_alloc(ui, sizeof *ip);
        memset(ip, 0, sizeof *ip);
        ip->t = m->t;
        ip->icon_size = m->icon_size;
        ip->wide_text = c->wide_size;
        ip->short_text = c->short_size;
        ip->radius = m->radius;
        ip->badge_h = m->badge_h;
        ip->hover = is->hover;
        ip->focus = is->focus;
        ip->selected = !action && (k == c->sel);
        ip->sel_bg = c->sel_bg;
        ip->icon = e->icon;
        ip->label = e->label;
        ip->label_len = cui__display_len(e->label);
        ip->short_label = e->compact_label ? e->compact_label : e->label;
        ip->short_len = ip->short_label ? cui__display_len(ip->short_label) : 0;
        char badge_buf[16];
        ip->badge = NULL;
        if (e->badge > 0 && cui_sidenav_badge_text(badge_buf, sizeof badge_buf, e->badge) > 0)
            ip->badge = cui__frame_strdup(ui, badge_buf, -1);   /* 徽标文本要活到帧末 */
        n->paint = sn_paint_item;
        n->paint_data = ip;

        c->last_item = iid;
    }
}

/* ------------------------------------------------------------------------ */
/* 主入口                                                                    */
/* ------------------------------------------------------------------------ */

/**
 * @brief 画一帧侧边栏导航。
 *
 * 帧内顺序（很重要）：
 *   1. 先处理拖拽条交互 —— 它用的是上一帧的命中矩形，因此必须在建节点
 *      之前算出来，面板本帧才能立刻采用新宽度，否则拖拽会滞后一帧；
 *   2. 由宽度算出形态与度量；
 *   3. 建「面板 + 拖拽条」的叠层：两者同宽同高、互相覆盖，总宽等于面板宽，
 *      拖拽条那一层不额外占横向空间（见 SN_HANDLE_W 的说明）；
 *   4. 面板里分两段建条目：滚动区里的列表条目，以及钉在底部的固定条目
 *      （后者建在一个自适应高度的 COLUMN 里，由滚动区的 FILL 把它压到底）；
 *   5. 补拖拽条节点（建在面板之后 → 绘制时压在面板之上）。
 *
 * @param ui 上下文，不可为 NULL
 * @param entries 条目数组，可为 NULL（count 为 0 时只画空面板）
 * @param count 条目数量
 * @param opts 选项，可为 NULL（全部取默认）
 * @return true 表示本帧发生了选中动作，新值已写进 *opts.selected
 */
bool cui_sidenav_ex(cui_ctx *ui, const cui_sidenav_entry *entries, int count,
                    const cui_sidenav_opts *o) {
    cui_sidenav_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (!entries) count = 0;
    if (count < 0) count = 0;

    const char *idstr = (o->id && *o->id) ? o->id : "#cui_sidenav";
    float lo = o->compact_width > 0 ? o->compact_width : SN_COMPACT_W;
    float hi = o->expanded_width > lo ? o->expanded_width : lo + (SN_EXPANDED_W - SN_COMPACT_W);
    bool resizable = !o->fixed_width;

    /* 三个子 id：面板节点、拖拽条节点、以及状态用的基 id（同时给外层行） */
    cui_id base = cui_make_id(ui, idstr);
    cui_id panel_id = base ^ 0x9E31u;
    cui_id handle_id = base ^ 0x5A17u;

    sn_state *st = cui_state(ui, base, sizeof *st);
    if (!st->inited) {
        /* 首帧：宽度直接到位，不要从 0 弹开 */
        st->inited = true;
        st->mode = (o->mode && *o->mode == CUI_SIDENAV_COMPACT) ? CUI_SIDENAV_COMPACT
                                                                : CUI_SIDENAV_EXPANDED;
        st->width.x = st->mode == CUI_SIDENAV_EXPANDED ? hi : lo;
        st->drag_w = st->width.x;   /* 拖拽起点，避免首帧拖拽得到 0 宽 */
        st->selected = o->selected ? *o->selected : -1;
        st->handle = 0;
    }

    /* ---- 1. 拖拽条：先读上一帧的命中结果 ---- */
    cui_interact hr;
    memset(&hr, 0, sizeof hr);
    if (resizable) {
        hr = cui__interact(ui, handle_id, CUI_IF_DRAG);
        /* 双击拖拽条 = 在两种形态间切换（等价于点标题栏的折叠按钮） */
        if (hr.double_clicked) {
            st->mode = st->mode == CUI_SIDENAV_EXPANDED ? CUI_SIDENAV_COMPACT
                                                        : CUI_SIDENAV_EXPANDED;
            st->dragging = false;   /* 双击后不要再被上一帧的拖拽状态拖住 */
            if (o->mode) *o->mode = st->mode;
        }
        if (hr.active && ui->mdown[CUI_MOUSE_LEFT]) {
            st->dragging = true;
            /* 面板左缘就是行的左缘；用上一帧的矩形换算成「面板该多宽」 */
            if (cui__has_prev_rect(ui, panel_id)) {
                float left = cui__prev_rect(ui, panel_id).x;
                st->drag_w = cui__clampf(ui->mx - left, lo, hi);
            }
        } else if (st->dragging) {
            st->dragging = false;   /* 抬起：交给下面的弹簧吸附到目标宽度 */
        }
    } else {
        st->dragging = false;
    }

    /* ---- 2. 形态与宽度 ---- */
    int mode;
    if (st->dragging) {
        /* 拖拽中：宽度完全跟手，不做弹簧插值；形态按滞回阈值实时换算 */
        mode = cui_sidenav_mode_for_width(st->drag_w, lo, hi, st->mode);
        st->width.x = st->drag_w;
        st->width.v = 0;
    } else {
        if (o->mode) mode = *o->mode == CUI_SIDENAV_COMPACT ? CUI_SIDENAV_COMPACT : CUI_SIDENAV_EXPANDED;
        else mode = st->mode;
        cui__spring(ui, &st->width, mode == CUI_SIDENAV_EXPANDED ? hi : lo, CUI_SPRING_MORPH);
    }
    st->mode = mode;
    if (o->mode) *o->mode = mode;

    float w = cui__clampf(st->width.x, lo, hi);
    cui_sidenav_metrics m = cui_sidenav_measure(w, lo, hi);
    float wide_size = cui__fs(ui, m.wide_text);    /* 文本随用户的文本缩放 */
    float short_size = cui__fs(ui, m.short_text);

    /* 选中项：越界按「无选中」处理，免得宿主传了脏值 */
    int sel = o->selected ? *o->selected : st->selected;
    if (sel < 0 || sel >= count) sel = -1;
    bool changed = false;

    /* 面板底色：背景向强调色偏 8%，做成「浅色侧栏」，随强调色与明暗主题走。
     * 底部状态栏用的是同一个函数，两块贴边的面必须一色（见 cui_surface_sidebar）。 */
    cui_color panel_bg = cui_surface_sidebar(ui);

    /* 选中底色：深色主题要更亮一点才看得出来（12% / 30%） */
    bool dark = cui_get_theme_mode(ui) == CUI_THEME_DARK;
    cui_color sel_bg = cui_alpha(CUI_C(ui, ACCENT), dark ? 0.30f : 0.12f);

    /* ---- 3. 外层：面板与拖拽条叠在一起，总宽就是面板宽 w ---- */
    int row = cui__node_new(ui, base);
    cui_node *rn = &ui->nodes[row];
    rn->dir = CUI_STACK;                  /* 叠放而不是并排：拖拽条不占流宽度 */
    rn->w = CUI_PX(w);
    rn->h = CUI_FILL;
    rn->self_align = CUI_ALIGN_STRETCH;
    /*
     * 高度上限钉在视口高。侧栏自己是 CUI_FILL，本该等于父节点的可用高度；
     * 但如果宿主把它放进一个「比窗口还高」的行里（兄弟节点内容溢出、把行
     * 撑高是最常见的成因），它会跟着长高，超出窗口的那一截永远滚不到——
     * 表现为「窗口一变矮，列表底部就被切了」。钉住上限后，超出的内容交给
     * 内部滚动区处理，这是唯一能自洽的行为。
     */
    if (ui->vh > 0 && rn->max_h > ui->vh) rn->max_h = ui->vh;
    cui__open(ui, row);

    /* 面板本体：竖向排列、内边距固定、裁剪到自身矩形。
     * 在 STACK 里它靠 self_align = START 落在左边，宽度就是全部 w。 */
    int pi = cui__node_new(ui, panel_id);
    cui_node *pn = &ui->nodes[pi];
    pn->dir = CUI_COLUMN;
    pn->w = CUI_PX(w);
    pn->h = CUI_FILL;
    pn->self_align = CUI_ALIGN_START;
    pn->pad[0] = SN_PAD_Y; pn->pad[2] = SN_PAD_Y;   /* 上、下 */
    pn->pad[1] = SN_PAD_X; pn->pad[3] = SN_PAD_X;   /* 右、左 */
    pn->bg = panel_bg;
    pn->flags |= CUI_NF_CLIP;
    /* 面板自己画贴边滚动条（见 sn_paint_panel） */
    char scroll_id[160];
    snprintf(scroll_id, sizeof scroll_id, "%s/scroll", idstr);
    sn_panel_paint *pp = cui__frame_alloc(ui, sizeof *pp);
    pp->scroll_id = cui_make_id(ui, scroll_id);
    pn->paint = sn_paint_panel;
    pn->paint_data = pp;
    pn->flags |= CUI_NF_PAINT_AFTER;   /* 画在子节点之上，永远不会被条目盖住 */
    cui__open(ui, pi);

    /*
     * ---- 4. 条目 ----
     *
     * 分两段：先列表（放进滚动区，条目多了能滚），再把标了 .bottom 的条目
     * 挂到面板底部。滚动区用 FILL 吃掉剩下的高度，所以固定区永远贴底边，
     * 不会被列表顶下去；两边跑的是同一段建节点代码（sn_build_items）。
     *
     * 滚动区的宽度是「面板宽 + 6」而不是填满内宽，这是个刻意的几何把戏：CUI
     * 内置滚动条固定画在滚动区右缘内侧 9~3 点处（见 cui__paint_scrollbars），
     * 把滚动区右边推出面板的裁剪框 6 点，那根条子就整个落在裁剪区外面、根本
     * 画不出来，右侧的滚动条交给 sn_paint_panel 自己画。条目宽度因此必须显式
     * 给定，不能再用 CUI_FILL 跟着滚动区宽走。
     */
    float item_w = w - SN_PAD_X * 2.0f;   /* 面板宽去掉左右内边距 */
    if (item_w < 0) item_w = 0;

    int bottom_n = 0;
    for (int k = 0; k < count; k++)
        if (entries[k].bottom && entries[k].kind != CUI_SIDENAV_SECTION) bottom_n++;

    sn_build_ctx bc;
    memset(&bc, 0, sizeof bc);
    bc.m = &m;
    bc.item_w = item_w;
    bc.wide_size = wide_size;
    bc.short_size = short_size;
    bc.sel_bg = sel_bg;
    bc.sel = sel;
    bc.act = -1;

    cui_push_id(ui, idstr);   /* 实例作用域：同名标签在别的实例里不撞 id */

    /* ---- 4a. 列表（滚动区里） ---- */
    cui_scroll_begin(ui, &(cui_scroll_opts){
        .id = scroll_id,
        .width = CUI_PX(w + 6.0f),
        .height = CUI_FILL,
        .gap = m.item_gap,
        .pad = 0,
    });
    sn_build_items(ui, entries, count, false, &bc);
    cui_scroll_end(ui);

    /* ---- 4b. 底部固定区：分隔线 + 固定条目 ---- */
    if (bottom_n > 0) {
        int gi = cui__node_new(ui, 0);   /* 匿名容器：只分组，不接交互 */
        cui_node *gn = &ui->nodes[gi];
        gn->dir = CUI_COLUMN;
        gn->w = CUI_PX(item_w);
        gn->gap = m.item_gap;
        gn->pad[0] = SN_BOTTOM_GAP;      /* 与上面滚动列表的距离 */
        gn->self_align = CUI_ALIGN_START;
        cui__open(ui, gi);
        /* 分隔线：1 点，横向拉满条目宽度。leaf + bg 就够了，不必再添一个
         * 绘制回调和一份帧内存。
         *
         * 颜色用「前景色 10%」而不是 BORDER_SUBTLE：后者在浅色主题里比侧栏底色
         * 还亮（是条高光线），看上去像没画；按前景色兑水则在深浅两套主题下都
         * 自动变成"比底色深一点/浅一点"的一根细线。 */
        int di = cui__leaf(ui, 0, CUI_FILL, CUI_PX(1));
        ui->nodes[di].self_align = CUI_ALIGN_STRETCH;
        ui->nodes[di].bg = cui_alpha(CUI_C(ui, FOREGROUND), 0.10f);
        sn_build_items(ui, entries, count, true, &bc);
        cui__close(ui);
    }

    cui_pop_id(ui);

    sel = bc.sel;
    changed = bc.changed;

    cui__close(ui);   /* 面板结束，回到外层行 */

    /* ---- 5. 拖拽条：叠在面板右缘上，靠 self_align = END 贴右 ---- */
    if (resizable) {
        cui__tween(ui, &st->handle, (hr.hovered || hr.active || st->dragging) ? 1.0f : 0.0f,
                   CUI__T_HOVER);
        int hi_node = cui__node_new(ui, handle_id);
        cui_node *hn = &ui->nodes[hi_node];
        hn->w = CUI_PX(SN_HANDLE_W);
        hn->h = CUI_FILL;
        hn->self_align = CUI_ALIGN_END;   /* 右对齐：命中区落在面板内部留白上 */
        float *a = cui__frame_alloc(ui, sizeof *a);
        *a = st->handle;
        hn->paint = sn_paint_handle;
        hn->paint_data = a;
        cui__mark_interactive(ui, hi_node, CUI_IF_DRAG);
        /* 横向缩放光标：这是唯一提示「可拖宽」的指针形状 */
        if (hr.hovered || hr.active || st->dragging) cui__set_cursor(ui, CUI_CURSOR_RESIZE_EW);
    }

    cui__close(ui);   /* 外层行结束 */

    st->selected = sel;
    if (o->selected) *o->selected = sel;
    if (o->activated) *o->activated = bc.act;

    /*
     * "上一个组件"指回条目，而不是最后建出来的那条 5 点宽拖拽条——只有这样
     * 宿主紧接着调用的 cui_popover / cui_tooltip 才会贴在侧栏的条目上。
     *
     * 优先用最近被激活的那条（存在状态里，所以打开浮层的下一帧仍取到同一个
     * 锚点，不会跳）；没有就退回最后一条（底部固定区天然是数组末尾的那条）。
     */
    if (st->act_id && (st->act_index < 0 || st->act_index >= count)) st->act_id = 0;
    if (bc.act >= 0) { st->act_id = bc.act_id; st->act_index = bc.act; }
    ui->last_id = st->act_id ? st->act_id : (bc.last_item ? bc.last_item : panel_id);

    return changed;
}
