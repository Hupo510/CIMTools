/* 字体与文本：基于 stb_truetype 的 TrueType 栅格化，带亚像素定位的字形图集、
 * 字距调整、字体回退（图标位于独立字体中，可在任意字符串内使用），以及测量与折行。 */
#include "cui_internal.h"
#include <stdio.h>   /* 字体文件读取（fopen）与 CUI_TEXT_PROBE 下的度量转储 */
#ifdef CUI_WIN_TEXT
#include "cui_dw_bridge.h"
#include "cui/cui_wintext.h"
#define CUI_ATLAS_BPP 4
#define CUI_ATLAS_FORMAT CUI_TEXTURE_RGBA8
#else
#define CUI_ATLAS_BPP 1
#define CUI_ATLAS_FORMAT CUI_TEXTURE_R8
#endif

#ifndef CUI_WIN_TEXT
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wcast-qual"
#endif
#include "../third_party/stb_truetype.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#endif

#ifdef CUI_TEXT_SHAPING
#include "cui_shape.h"
#include "cui_bidi.h"
typedef struct { int font, id, start; float x, y; } cui_shaped_glyph;
typedef struct cui_shaped_line {
    struct cui_shaped_line *next;
    int start, end, font, count;
    float size, width;
    bool tabular;
    cui_shaped_glyph *glyphs;
} cui_shaped_line;
typedef struct cui_shaped_paragraph {
    struct cui_shaped_paragraph *next;
    char *text;
    int len, base, requested_base, count, line_count;
    int *offsets;
    cui_bidi_char *chars;
    cui_shaped_line *lines;
    cui_text_layout_line *wrap_lines;
    int wrap_count, wrap_font;
    float wrap_size, wrap_width;
    /* 跨帧固有宽度缓存（v1.6 5e29148）：按 font/size/tabular 命中即免重新 shaping */
    int metrics_font;
    float metrics_size, preferred, minimum;
    bool metrics_valid, metrics_tabular;
} cui_shaped_paragraph;

/**
 * @brief 释放段落缓存里已排版的整行链表，保留段落本身。
 *
 * 逐行归还 `glyphs` 与行节点；段落头、文本、偏移数组仍归调用方，
 * 因为它们被缓存键与后续行共享，不能在这里动。
 *
 * @param ui 上下文，提供分配器；不可为 NULL
 * @param p 要清空行缓存的段落；不可为 NULL，允许空链表
 * @note 结束后 `line_count` 归零，下次访问会按需重建行
 */
static void cui__shape_lines_free(cui_ctx *ui, cui_shaped_paragraph *p) {
    while (p->lines) {
        cui_shaped_line *l = p->lines; p->lines = l->next;
        cui__free(ui, l->glyphs); cui__free(ui, l);
    }
    p->line_count = 0;
}

/**
 * @brief 清空整个整形段落缓存，释放所有段落及附属内存。
 *
 * 字体角色、回退链或字体集变化后必须调用：缓存的字形簇按当时的
 * 字体映射解析，映射一变，位置与字形都可能失效。
 *
 * @param ui 上下文；不可为 NULL
 * @note 只清缓存，不碰 `ui->fonts`；计数归零后可继续使用
 */
static void cui__shape_cache_clear(cui_ctx *ui) {
    while (ui->shape_cache) {
        cui_shaped_paragraph *p = ui->shape_cache; ui->shape_cache = p->next;
        cui__shape_lines_free(ui, p);
        cui__free(ui, p->wrap_lines);
        cui__free(ui, p->text); cui__free(ui, p->offsets); cui__free(ui, p->chars); cui__free(ui, p);
    }
    ui->shape_cache_count = 0;
}

/**
 * @brief 按文本内容与基准方向取回段落缓存，缺失时新建并解析。
 *
 * 缓存键为字节内容、长度与请求的基准方向；命中即移到表头。
 * 最多保留 64 段，超出时淘汰表尾最久未用的那一段。
 *
 * @param ui 上下文；不可为 NULL
 * @param text UTF-8 文本，长度 `len`；`len` 为 0 时可为 NULL
 * @param len 字节数，不含结尾 NUL；须非负
 * @param base 请求的段落基准方向，-1 表示自动判定
 * @return 缓存段落指针；分配失败返回 NULL
 * @note 归属 `ui->shape_cache`，调用方不得释放，也不可跨清缓存保存
 */
static cui_shaped_paragraph *cui__paragraph(cui_ctx *ui, const char *text, int len, int base) {
    cui_shaped_paragraph **link = &ui->shape_cache;
    while (*link) {
        cui_shaped_paragraph *p = *link;
        if (p->len == len && p->requested_base == base && !memcmp(p->text, text, (size_t)len)) {
            *link = p->next; p->next = ui->shape_cache; ui->shape_cache = p; return p;
        }
        link = &p->next;
    }
    /* 限制保留文本的数量；淘汰最久未使用的段落。 */
    if (ui->shape_cache_count == 64) {
        link = &ui->shape_cache;
        while ((*link)->next) link = &(*link)->next;
        cui_shaped_paragraph *p = *link; *link = NULL;
        cui__free(ui, p->wrap_lines);
        cui__shape_lines_free(ui, p); cui__free(ui, p->text); cui__free(ui, p->offsets);
        cui__free(ui, p->chars); cui__free(ui, p); ui->shape_cache_count--;
    }
    cui_shaped_paragraph *p = cui__alloc(ui, sizeof *p);
    if (!p) return NULL;
    memset(p, 0, sizeof *p);
    p->text = cui__alloc(ui, (size_t)len + 1);
    p->offsets = cui__alloc(ui, ((size_t)len + 1) * sizeof *p->offsets);
    p->chars = cui__alloc(ui, ((size_t)len + 1) * sizeof *p->chars);
    if (!p->text || !p->offsets || !p->chars) {
        cui__free(ui, p->text); cui__free(ui, p->offsets); cui__free(ui, p->chars); cui__free(ui, p); return NULL;
    }
    memcpy(p->text, text, (size_t)len); p->text[len] = 0;
    for (int at = 0; at < len;) {
        p->offsets[p->count] = at;
        at += cui__utf8_decode(text + at, len - at, &p->chars[p->count++].cp);
    }
    p->offsets[p->count] = len; p->len = len; p->requested_base = base;
    p->base = cui__bidi_paragraph(p->chars, p->count, base);
    p->next = ui->shape_cache; ui->shape_cache = p; ui->shape_cache_count++;
    return p;
}
#endif

#ifndef CUI_NO_DEFAULT_FONTS
#define CUI__EMBEDDED(n) extern const unsigned char n[]; extern const unsigned int n##_size, n##_packed;
CUI__EMBEDDED(cui_font_inter_regular)
CUI__EMBEDDED(cui_font_inter_medium)
CUI__EMBEDDED(cui_font_geist_medium)
CUI__EMBEDDED(cui_font_geist_mono)
CUI__EMBEDDED(cui_font_lucide)
CUI__EMBEDDED(cui_font_codicon)
#endif

struct cui_font_data {
#ifndef CUI_WIN_TEXT
    stbtt_fontinfo info;
#endif
#ifdef CUI_WIN_TEXT
    cui_dw_font *dw;             /* 系统字体句柄，不复制整个 TTC。 */
    bool mono;                  /* 一格 ASCII / 两格 CJK 的等宽网格。 */
#endif
    /* 字形设计框中心的直接映射缓存：glyph 对 128 取模做下标，靠 glyph 字段
     * 区分同一个槽位里的不同字形。图标定位需要"墨迹中心相对基线的高度"，
     * 这个值只由字体设计决定，与字号、栅格化、hinting 都无关，所以存 em
     * 单位、按字形复用，热路径一次比较即可。 */
    struct { int glyph; float center; bool valid; } center_cache[128];
    unsigned char *data;
    bool owned;
#ifdef CUI_TEXT_SHAPING
    size_t data_size;
    cui_shape_font shaped;
#endif
    float upem;
    float ascent, descent, line_gap;   /* em 单位（字号的分数） */
    float cap_height;
    float x_height;                    /* 基线→小写 x 顶，正；0 表示字体未提供 */
    float ink_top, ink_bottom, line_ascent, line_descent; /* 原始墨迹范围与回退字体合并行框，单位em。 */
    /* ASCII 可见字符（32..126）的墨迹上下界，单位 em，都是正数。
     * 「整字体极限盒」由 Ǻ、| 这类装饰/极值字形决定，比正文实际占位高
     * 30% 左右；编辑器行框改用这一组，行高才紧凑且视觉居中。
     * 加载字体时算一次，热路径只做乘法。 */
    float ascii_top, ascii_bottom;
    /* 表意字（CJK）的墨迹上下界，单位 em，都是正数。
     * 这组数据描述"汉字在这个字体里占多高"：SimSun / NSimSun 的汉字字身框
     * 几乎顶满 [0, 0.867em]（基线到基线之上），Consolas 的拉丁字母却占
     * [−0.205, 0.8em]。二者共用同一条基线是**正确排版**，不再互相补偿；
     * 这组数用于：整行按表意式基线居中、判断字体栈是否含汉字。
     * 同样只在加载期算一次。 */
    float cjk_top, cjk_bottom;
    int metrics_fonts; /* 字体/回退变化才失效，热路径O(1)。 */
    bool is_icon;
    bool editor_metrics; /* 编辑器行框：用可打印 ASCII 墨迹范围，不用整字体极限盒。 */
    int fallbacks[4];
    int fallback_count;
    /* 系统字体的身份，用于去重：家族名 + 字重 + 等宽标志相同的两次
     * cui_font_load_system() 必须落到同一个槽位。空家族名表示该槽位不是
     * 按家族名加载的（内嵌 TTF、内存字体），不参与去重。 */
    char family[32];
    int weight;
    int gi_ascii[128];
    float adv_ascii[128];              /* em 单位 */
    float tab_adv;                     /* 最宽数字，em 单位 */
    float *kern_ascii;                 /* 95*95，em 单位，惰性构建 */
};

/* Windows 的 RGBA 图集使用较小初始尺寸及硬上限，控制常驻内存。 */
#ifdef CUI_WIN_TEXT
#define CUI_ATLAS_MIN 512
#define CUI_ATLAS_MAX 2048
#else
#define CUI_ATLAS_MIN 1024
#define CUI_ATLAS_MAX 4096
#endif

/**
 * @brief 按内部字体索引取字体槽，越界时返回 NULL。
 *
 * 这里用的是 `ui->fonts` 的下标，不是公开的 `cui_font`；
 * 公开 ID 必须先经 `cui__resolve_font` 转换。
 *
 * @param ui 上下文；不可为 NULL
 * @param f 内部字体索引，合法范围 0..`font_count`-1
 * @return 指向字体槽的指针；越界返回 NULL
 * @note `ui->fonts` 增长后指针失效，不可跨帧或跨加载保存
 */
static cui_font_data *cui__fd(cui_ctx *ui, cui_font f) {
    if (f < 0 || f >= ui->font_count) return NULL;
    return &ui->fonts[f];
}

/* 公开字体 ID：0..4 为各角色（body、medium、display、mono、icons），加载的字体
 * 为 16 + 索引。内部字体只是普通索引。 */
#define CUI__USER_FONT_BASE 16

/**
 * @brief 把公开 `cui_font` 映射为 `ui->fonts` 的内部下标。
 *
 * 0..4 取角色槽；`CUI__USER_FONT_BASE` 及以上减去基址；
 * 其余（含负数）视为非法。解析失败退化为 0 号字体。
 *
 * @param ui 上下文；不可为 NULL
 * @param f 公开字体 ID，可为角色、用户字体或非法值
 * @return 内部下标；一个字体都没有时返回 -1
 * @note 结果随角色切换变化，同一帧内可安全缓存
 */
cui_font cui__resolve_font(cui_ctx *ui, cui_font f) {
    if (f >= 0 && f < 5) f = ui->roles[f];
    else if (f >= CUI__USER_FONT_BASE) f -= CUI__USER_FONT_BASE;
    else f = -1;
    if (f < 0 || f >= ui->font_count) f = ui->font_count > 0 ? 0 : -1;
    return f;
}

/**
 * @brief 量出表意字（CJK）的墨迹上下界，填 `cjk_top` / `cjk_bottom`。
 *
 * 为什么需要单独量：行框、基线的计算只关心"这一行最高/最低的墨迹"。拉丁
 * 字母的墨迹由 ascii_top/ascii_bottom 描述，汉字却完全不同——SimSun 的
 * 汉字几乎顶满整个字身框，且**下沿正好落在基线上**（没有降部），于是汉字
 * 的墨迹中心比拉丁字母高约 0.13em。这个差值现在是**已知且不再补偿**的：
 * 混排按同一条基线落字，汉字底边与西文基线齐平，与浏览器、DirectWrite 的
 * 默认行为一致。这组数只用于两件事：单行整体的表意式居中，以及判断字体
 * 栈是否包含汉字。
 *
 * 取样四个结构上铺满字身框的常用字（国永中高）：一个字的包围盒可能缺角
 * （例如"一"只有一条横），四个取并集就足够逼近字身框。只查设计边界，
 * 不栅格化，加载期一次。
 *
 * @param fd 已初始化后端的字体槽；不可为 NULL
 */
static void cui__font_scan_cjk(cui_font_data *fd) {
    /* 国 U+56FD、永 U+6C38、中 U+4E2D、高 U+9AD8 */
    static const uint32_t sample[] = {0x56FD, 0x6C38, 0x4E2D, 0x9AD8};
    fd->cjk_top = fd->cjk_bottom = 0;
    for (unsigned i = 0; i < sizeof sample / sizeof *sample; i++) {
        float top = 0, bottom = 0;
#ifdef CUI_WIN_TEXT
        if (!fd->dw) return;
        int gi = cui_dw_index(fd->dw, sample[i]);
        if (!gi || !cui_dw_ink_bounds(fd->dw, gi, &top, &bottom)) continue;
        top = -top;                       /* 桥接层给的 top 是负值（基线之上） */
#else
        int gi = stbtt_FindGlyphIndex(&fd->info, (int)sample[i]);
        int x0, y0, x1, y1;
        if (!gi || !stbtt_GetGlyphBox(&fd->info, gi, &x0, &y0, &x1, &y1)) continue;
        top = (float)y1 / fd->upem;
        bottom = (float)-y0 / fd->upem;
#endif
        if (top > fd->cjk_top) fd->cjk_top = top;
        if (bottom > fd->cjk_bottom) fd->cjk_bottom = bottom;
    }
}

/**
 * @brief 取字形墨迹中心相对基线的高度，单位 em，向上为正。
 *
 * 图标定位的唯一数据来源。为什么不用栅格化后的位图盒（`cui_glyph.y0/h`）：
 * 位图盒受字号取整、hinting、亚像素相位影响，同一个图标在 12px 与 13px 下
 * 算出的中心会差零点几像素，图标与文字就会时高时低；轮廓几何只由字体决定，
 * 与渲染无关，因此可以被缓存、可以跨字号复用，也才能和文字用同一套度量
 * 对齐。这正是"把对齐交给 DirectWrite"的落点：字体说字形在哪，就按它摆。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 内部字体索引（不是公开 `cui_font`）
 * @param glyph 字形 ID；0 或越界返回 0
 * @return 墨迹中心高度，em，向上为正；取不到边界返回 0
 * @note 结果按 `glyph % 128` 缓存，命中时只有一次整数比较
 */
static float cui__glyph_center_above(cui_ctx *ui, int font, int glyph) {
    cui_font_data *fd = cui__fd(ui, font);
    if (!fd || glyph <= 0) return 0;
    unsigned slot = (unsigned)glyph & 127u;
    if (fd->center_cache[slot].valid && fd->center_cache[slot].glyph == glyph)
        return fd->center_cache[slot].center;
    float top = 0, bottom = 0, center = 0;
#ifdef CUI_WIN_TEXT
    if (fd->dw && cui_dw_ink_bounds(fd->dw, glyph, &top, &bottom))
        center = -(top + bottom) * 0.5f;   /* 桥接层：上负下正，取反成向上为正 */
#else
    int x0, y0, x1, y1;
    if (stbtt_GetGlyphBox(&fd->info, glyph, &x0, &y0, &x1, &y1) && fd->upem > 0)
        center = ((float)y1 + (float)y0) * 0.5f / fd->upem;
#endif
    fd->center_cache[slot].glyph = glyph;
    fd->center_cache[slot].center = center;
    fd->center_cache[slot].valid = true;
    return center;
}

/**
 * @brief 回退字形相对正文基线需要下沉多少（em，向下为正）。
 *
 * @deprecated 已不参与绘制。历史实现按"两种文字墨迹中心对齐"给汉字加
 * 0.13em 下沉量；那是把回退字体当成外来物做的补偿。现在的约定是回退字体
 * 与主字体同处一条基线：基线由 DirectWrite 给出，所有字形都按自己的设计
 * 度量落在基线上，横向混排不再做任何逐字偏移。保留此说明是为了让后来者
 * 不要再把"汉字看起来偏上"当成 bug 去加偏移——那正是让行内文字随内容
 * 上下浮动的原因。
 */

#ifndef CUI_WIN_TEXT

/**
 * @brief 读取 TrueType 垂直度量与 ASCII 快查表，填满字体槽。
 *
 * 优先用 OS/2 的 typo 度量，行高更稳定；同时算出 `cap_height`、
 * 墨迹上下界与最宽数字步进，全部归一化为 em 分数。
 *
 * @param fd 已初始化 `info` 的字体槽；不可为 NULL
 * @note 只在加载时调用一次；之后热路径只读这些字段，不再查表
 */
static void cui__font_prepare(cui_font_data *fd) {
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&fd->info, &asc, &desc, &gap);
    int ta, td, tg;
    if (stbtt_GetFontVMetricsOS2(&fd->info, &ta, &td, &tg)) { asc = ta; desc = td; gap = tg; }
    float em = 1.0f / stbtt_ScaleForMappingEmToPixels(&fd->info, 1.0f);
    fd->upem = em;
    fd->ascent = asc / em;
    fd->descent = desc / em;
    fd->line_gap = gap / em;
    int x0, y0, x1, y1;
    int gH = stbtt_FindGlyphIndex(&fd->info, 'H');
    if (gH && stbtt_GetGlyphBox(&fd->info, gH, &x0, &y0, &x1, &y1)) fd->cap_height = y1 / em;
    else fd->cap_height = fd->ascent * 0.72f;
    stbtt_GetFontBoundingBox(&fd->info, &x0, &y0, &x1, &y1);
    fd->ink_top = y1 / em; fd->ink_bottom = -y0 / em;
    fd->tab_adv = 0;
    fd->ascii_top = fd->ascii_bottom = 0;
    for (int c = 0; c < 128; c++) {
        int gi = stbtt_FindGlyphIndex(&fd->info, c);
        fd->gi_ascii[c] = gi;
        /* 顺带量出可打印 ASCII 的墨迹上下界（编辑器紧凑行框用）。 */
        if (c >= 32 && c < 127 && gi) {
            int gx0, gy0, gx1, gy1;
            if (stbtt_GetGlyphBox(&fd->info, gi, &gx0, &gy0, &gx1, &gy1)) {
                if ((float)gy1 / em > fd->ascii_top) fd->ascii_top = (float)gy1 / em;
                if ((float)-gy0 / em > fd->ascii_bottom) fd->ascii_bottom = (float)-gy0 / em;
            }
        }
        int adv, lsb;
        stbtt_GetGlyphHMetrics(&fd->info, gi, &adv, &lsb);
        fd->adv_ascii[c] = gi ? adv / em : 0;
        if (c >= '0' && c <= '9' && fd->adv_ascii[c] > fd->tab_adv) fd->tab_adv = fd->adv_ascii[c];
    }
    /* 表意字墨迹盒：中英混排对齐要用，字体里没有汉字时保持 0（不生效）。 */
    cui__font_scan_cjk(fd);
}

#endif

#ifdef CUI_WIN_TEXT

/**
 * @brief 把一个 DirectWrite 字体句柄登记成新的字体槽。
 *
 * 度量由桥接层给出，均为 em 单位；ASCII 快查表在此预填。
 * 字体 ID 采用 `CUI__USER_FONT_BASE` 加索引。
 *
 * @param ui 上下文；不可为 NULL
 * @param dw DirectWrite 字体句柄，成功后所有权归 CUI；可为 NULL
 * @param m 桥接层量好的度量；不可为 NULL
 * @param mono 是否等宽网格字体（ASCII 一格、CJK 两格）
 * @return 新的公开字体 ID；`dw` 为 NULL 时返回 -1
 * @note 句柄为空时不写槽位，调用方仍持有原引用，需自行关闭
 */
static cui_font cui__dw_register(cui_ctx *ui, cui_dw_font *dw, const cui_dw_metrics *m, bool mono) {
    if (!dw) return -1;
    CUI__GROW(ui, ui->fonts, ui->font_count, ui->font_cap, 1);
    cui_font_data *fd = &ui->fonts[ui->font_count];
    memset(fd, 0, sizeof *fd);
    fd->dw = dw; fd->mono = mono;
    fd->upem=m->upem; fd->ascent=m->ascent; fd->descent=m->descent;
    fd->line_gap=m->gap; fd->cap_height=m->cap; fd->x_height=m->x_height;
    /* 光学居中不能修改字体ascent/descent；普通正文保留原始公共基线。 */
    fd->ink_top=m->top; fd->ink_bottom=m->bottom;
    fd->ascii_top=fd->ascii_bottom=0;
    for (int c=0;c<128;++c) {
        fd->gi_ascii[c]=cui_dw_index(dw,(uint32_t)c);
        fd->adv_ascii[c]=cui_dw_advance(dw,fd->gi_ascii[c]);
        if (c>='0' && c<='9') fd->tab_adv=CUI_MAX(fd->tab_adv,fd->adv_ascii[c]);
        /* 编辑器紧凑行框只统计会真正印出来的可打印 ASCII：
         * 逐字形查设计边界（加载期一次，约 95 次，不栅格化）。 */
        if (c>=32 && c<127 && fd->gi_ascii[c]) {
            float top=0, bottom=0;
            if (cui_dw_ink_bounds(dw,fd->gi_ascii[c],&top,&bottom)) {
                if (-top>fd->ascii_top) fd->ascii_top=-top;
                if (bottom>fd->ascii_bottom) fd->ascii_bottom=bottom;
            }
        }
    }
    /* 表意字墨迹盒：中英混排对齐要用，字体里没有汉字时保持 0（不生效）。 */
    cui__font_scan_cjk(fd);
    return CUI__USER_FONT_BASE + ui->font_count++;
}

/**
 * @brief 按家族名与字重加载系统字体，走 DirectWrite。
 *
 * 只保留 DW 引用，不复制字体文件；失败返回 -1，由调用方
 * 决定降级到哪个家族（例如 Arial、SimSun）。
 *
 * @param ui 上下文；为 NULL 时返回 -1
 * @param family UTF-8 家族名，如 `Segoe UI`；可为 NULL 取默认
 * @param weight 字重，100..900，常规 400、半粗 600
 * @param mono 是否按等宽网格排版
 * @return 公开字体 ID；同一上下文里已经加载过同家族/字重/等宽标志时返回原 ID；
 *         系统无此字体或分配失败返回 -1
 * @note 字体度量在加载后不再改变，所以"同参数"就是"同一个对象"。去重不只是
 *       省内存：调用方常在每帧的绘制/布局路径上取字体，没有去重时每帧都会
 *       让 DirectWrite 新建一份（约 7 KB 一份，且旧的一份再也不会被引用），
 *       长时间运行会把私有内存推到 GB 级。内嵌 TTF 与内存/文件字体走各自
 *       的加载入口，不受这里影响。
 */
cui_font cui_font_load_system(cui_ctx *ui,const char *family,int weight,bool mono) {
    if (!ui) return -1;
    if (!family) family = "";
    for (int i = 0; i < ui->font_count; i++) {
        const cui_font_data *fd = &ui->fonts[i];
        if (fd->family[0] && fd->weight == weight && fd->mono == mono &&
            strcmp(fd->family, family) == 0)
            return CUI__USER_FONT_BASE + i;
    }
    cui_dw_metrics m;
    cui_dw_font *dw=cui_dw_open(family,weight,&m);
    cui_font id = cui__dw_register(ui,dw,&m,mono);
    if (id >= 0) {
        cui_font_data *fd = cui__fd(ui, cui__resolve_font(ui, id));
        if (fd) {
            snprintf(fd->family, sizeof fd->family, "%s", family);
            fd->weight = weight;
        }
    }
    return id;
}

/**
 * @brief 判断码点是否属于 CJK 族（汉字、假名、全角、扩展区）。
 *
 * 命中时优先交给显式指定的第一中文回退字体，避免拉丁主字体
 * 逐字走完整条回退链再全表扫描。
 *
 * @param cp Unicode 码点
 * @return 落在 CJK 范围返回 true，否则 false
 */
static bool cui__dw_cjk(uint32_t cp) {
    return cui__text_cells(cp) == 2;
}
#endif

/**
 * @brief 码点在等宽网格上占几格。
 *
 * 与绘制侧的统一网格（`cui__iter_next` 里 `cell * (CJK ? 2 : 1)`）用同一张
 * 范围表：汉字、假名、部首、兼容表意、全角标点与扩展 B–H 都占两格。
 * 编辑器的列模型（光标、选区、命中、横向滚动）必须调这里，不能按"一个
 * 码点一格"数——否则每遇到一个汉字就比画出来的文本少一格，中英混排越往后
 * 偏得越多。
 *
 * @param cp Unicode 码点
 * @return 2（宽字）或 1（其余；组合符与零宽字符在统一网格里也占一格）
 */
int cui__text_cells(uint32_t cp) {
    return ((cp >= 0x2e80 && cp <= 0x9fff) || (cp >= 0xf900 && cp <= 0xfaff) ||
            (cp >= 0xff01 && cp <= 0xff60) || (cp >= 0x20000 && cp <= 0x323af)) ? 2 : 1;
}

#ifdef CUI_WIN_TEXT

/**
 * @brief 从内存字节加载字体，经 DirectWrite 建立句柄。
 *
 * `copy` 为 true 时 CUI 复制并持有字节，关闭时释放；为 false 时
 * 沿用借用约定，调用方须保证字节活得比字体久。
 *
 * @param ui 上下文；为 NULL 时返回 -1
 * @param data 字体文件字节，至少 12 字节；不可为 NULL
 * @param size 字节数，须覆盖完整字体
 * @param copy 是否让 CUI 复制一份数据并接管所有权
 * @return 新的公开字体 ID；解析或分配失败返回 -1
 * @note 失败时若已复制，会立刻释放副本，不留悬挂指针
 */
cui_font cui_font_load_memory(cui_ctx *ui,const void *data,size_t size,bool copy) {
    if (!ui || !data || size<12) return -1;
    unsigned char *bytes=(unsigned char *)data;
    if (copy) { bytes=cui__alloc(ui,size); if (!bytes) return -1; memcpy(bytes,data,size); }
    cui_dw_metrics m;
    cui_dw_font *dw=cui_dw_open_memory(bytes,size,&m);
    if (!dw) { if (copy) cui__free(ui,bytes); return -1; }
    cui_font font=cui__dw_register(ui,dw,&m,false);
    cui_font_data *fd=&ui->fonts[font-CUI__USER_FONT_BASE];
    fd->data=bytes; fd->owned=copy;
    return font;
}

/**
 * @brief 按路径加载字体文件，由 DirectWrite 映射到文件。
 *
 * 路径按 UTF-8 处理，可含中文；不整块读入 TTC，
 * 大字体集合的常驻内存因此很小。
 *
 * @param ui 上下文；为 NULL 时返回 -1
 * @param path UTF-8 文件路径；不可为 NULL
 * @return 新的公开字体 ID；文件不可读或登记失败返回 -1
 */
cui_font cui_font_load_file(cui_ctx *ui,const char *path) {
    if (!ui) return -1;
    cui_dw_metrics m;
    cui_dw_font *dw=cui_dw_open_file(path,&m);
    return cui__dw_register(ui,dw,&m,false);
}
#else

/**
 * @brief 用 stb_truetype 初始化内存字体并登记为字体槽。
 *
 * `copy` 语义与桥接版本一致；成功后清空整形缓存，因为旧缓存
 * 里的字形簇依赖旧的字体映射。只取索引 0 的 face。
 *
 * @param ui 上下文；不可为 NULL（`copy` 为 true 时用于分配）
 * @param data 字体字节，至少 12 字节；不可为 NULL
 * @param size 字节数，须覆盖 TTC 头与第一张 face
 * @param copy 是否让 CUI 复制并持有这堆字节
 * @return 新的公开字体 ID；偏移非法或初始化失败返回 -1
 */
cui_font cui_font_load_memory(cui_ctx *ui, const void *data, size_t size, bool copy) {
    if (!data || size < 12) return -1;
    unsigned char *bytes = (unsigned char *)data;
    if (copy) {
        bytes = cui__alloc(ui, size);
        memcpy(bytes, data, size);
    }
    stbtt_fontinfo info;
    int off = stbtt_GetFontOffsetForIndex(bytes, 0);
    if (off < 0 || !stbtt_InitFont(&info, bytes, off)) {
        if (copy) cui__free(ui, bytes);
        return -1;
    }
#ifdef CUI_TEXT_SHAPING
    cui__shape_cache_clear(ui);
#endif
    CUI__GROW(ui, ui->fonts, ui->font_count, ui->font_cap, 1);
    cui_font_data *fd = &ui->fonts[ui->font_count];
    memset(fd, 0, sizeof *fd);
    fd->info = info;
    fd->data = bytes;
#ifdef CUI_TEXT_SHAPING
    fd->data_size = size;
    cui__shape_font_init(&fd->shaped, bytes, size, off);
#endif
    fd->owned = copy;
    cui__font_prepare(fd);
    return CUI__USER_FONT_BASE + ui->font_count++;
}

/**
 * @brief 把整个字体文件读进内存，再交给内存加载路径。
 *
 * 缓冲区成功时由字体槽持有，关闭时随字体一起释放；
 * 读取长度与文件长度不一致即视为失败。
 *
 * @param ui 上下文；不可为 NULL
 * @param path 本地文件路径；不可为 NULL
 * @return 新的公开字体 ID；打开、读取或解析失败返回 -1
 * @note 每条失败路径都会归还已分配的缓冲区，不会泄漏
 */
cui_font cui_font_load_file(cui_ctx *ui, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return -1; }
    unsigned char *buf = cui__alloc(ui, (size_t)n);
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) { cui__free(ui, buf); return -1; }
    cui_font id = cui_font_load_memory(ui, buf, (size_t)n, false);
    if (id < 0) { cui__free(ui, buf); return -1; }
    ui->fonts[id - CUI__USER_FONT_BASE].owned = true;
    return id;
}

#endif

/**
 * @brief 让某个角色槽（正文、中等、标题、等宽、图标）指向字体。
 *
 * 角色切换会改变所有未显式指定字体的控件，所以必须清空整形
 * 缓存；同时维护目标字体的 `is_icon` 标记。
 *
 * @param ui 上下文；不可为 NULL
 * @param role 角色 ID，范围 0..4，`CUI_FONT_ICONS` 为 4
 * @param font 公开字体 ID，可为角色或用户字体
 * @note 角色越界或字体无法解析时静默返回，不报错、不改状态
 */
void cui_font_set_role(cui_ctx *ui, cui_font role, cui_font font) {
    if (role < 0 || role >= 5) return;
    int real = cui__resolve_font(ui, font);
    if (real < 0) return;
#ifdef CUI_TEXT_SHAPING
    if (ui->roles[role] != real) cui__shape_cache_clear(ui);
#endif
    ui->roles[role] = real;
    ui->fonts[real].is_icon = role == CUI_FONT_ICONS;
}

/**
 * @brief 给字体追加一个回退字体，供缺字时按顺序替换。
 *
 * 回退表最多 4 项，先加的先试。新回退会让所有字体的合并行框
 * 失效，下一帧首次测量时重算一次。
 *
 * @param ui 上下文；不可为 NULL
 * @param font 目标字体（公开 ID），解析失败即忽略
 * @param fallback 回退字体（公开 ID），可为角色槽
 * @note 表满或任一参数无法解析时静默丢弃；顺序即优先级
 */
void cui_font_add_fallback(cui_ctx *ui, cui_font font, cui_font fallback) {
    cui_font_data *fd = cui__fd(ui, cui__resolve_font(ui, font));
    int fb = cui__resolve_font(ui, fallback);
    if (!fd || fd->fallback_count >= 4 || fb < 0) return;
    for (int i = 0; i < fd->fallback_count; i++) if (fd->fallbacks[i] == fb) return;
#ifdef CUI_TEXT_SHAPING
    cui__shape_cache_clear(ui);
#endif
    fd->fallbacks[fd->fallback_count++] = fb;
    for (int i=0; i<ui->font_count; ++i) ui->fonts[i].metrics_fonts = 0;
}

#ifndef CUI_NO_DEFAULT_FONTS
/**
 * @brief 解压一个内嵌字体并登记进字体表。
 *
 * 解压缓冲区交给字体表持有，失败路径上释放；成功时置 `owned`，
 * 让上下文销毁时随字体一起回收。
 *
 * @param ui 上下文；不可为 NULL
 * @param packed 原始 DEFLATE 流
 * @param packed_len 压缩数据长度
 * @param size 解压后的 TTF 字节数
 * @return 公开字体 ID；分配或解压失败时返回 -1
 */
static cui_font cui__load_embedded(cui_ctx *ui, const void *packed, size_t packed_len, size_t size) {
    unsigned char *buf=cui__alloc(ui,size);
    if (!buf) return -1;
    cui_font f=-1;
    if (cui__inflate(packed,packed_len,buf,size)==size) f=cui_font_load_memory(ui,buf,size,false);
    if (f>=0) ui->fonts[f-CUI__USER_FONT_BASE].owned=true;
    else cui__free(ui,buf);
    return f;
}
#endif

/**
 * @brief 初始化字形缓存、图集与字体表，可选加载默认字体。
 *
 * 把 4096 个哈希桶置空，按平台分配最小图集，角色槽预置 -1；
 * `defaults` 为 true 时装入内嵌或系统字体并配好回退。
 *
 * @param ui 上下文；不可为 NULL，字体表应已清零
 * @param defaults 是否加载默认字体族；false 时只建空骨架
 * @note 必须在任何测量或绘制之前调用，且整个生命周期只调一次
 */
void cui__fonts_init(cui_ctx *ui, bool defaults) {
    for (int i = 0; i < 4096; i++) ui->glyph_buckets[i] = -1;
    ui->atlas_w = ui->atlas_h = CUI_ATLAS_MIN;
    ui->atlas = cui__alloc(ui, (size_t)ui->atlas_w * (size_t)ui->atlas_h * CUI_ATLAS_BPP);
    memset(ui->atlas, 0, (size_t)ui->atlas_w * (size_t)ui->atlas_h * CUI_ATLAS_BPP);
    ui->pack_x = 1; ui->pack_y = 1; ui->pack_row_h = 0;
    for (int i = 0; i < 5; i++) ui->roles[i] = -1;
#ifdef CUI_WIN_TEXT
    if (defaults) {
        /* 正文和等宽角色缺省可用；系统删掉常用字体时依次降级。 */
        cui_font body=cui_font_load_system(ui,"Segoe UI",400,false);
        if (body<0) body=cui_font_load_system(ui,"Arial",400,false);
        cui_font medium=cui_font_load_system(ui,"Segoe UI",600,false);
        if (medium<0) medium=body;
        cui_font zh=cui_font_load_system(ui,"Microsoft YaHei UI",400,false);
        if (zh<0) zh=cui_font_load_system(ui,"SimSun",400,false);
        cui_font mono=cui_font_load_system(ui,"Consolas",400,true);
        if (mono<0) mono=cui_font_load_system(ui,"Courier New",400,true);
        if (mono<0) mono=body;
        cui_font mono_zh=cui_font_load_system(ui,"NSimSun",400,false);
        if (mono_zh<0) mono_zh=zh;
        cui_font_add_fallback(ui,body,zh);
        if (medium!=body) cui_font_add_fallback(ui,medium,zh);
        if (mono!=body) cui_font_add_fallback(ui,mono,mono_zh);
        cui_font_set_role(ui,CUI_FONT_BODY,body);
        cui_font_set_role(ui,CUI_FONT_MEDIUM,medium);
        cui_font_set_role(ui,CUI_FONT_DISPLAY,medium);
        cui_font_set_role(ui,CUI_FONT_MONO,mono);
#ifndef CUI_NO_DEFAULT_FONTS
        /* 图标字体：Lucide 与 Codicon 共存。两者的私用区码点不重叠
         * （Lucide U+E038-E596、Codicon U+EA60-EC33），因此只要都登记成
         * 图标字体，查字形时按码点就能落到正确的一套。
         * Lucide 占住图标角色（既有 CUI_ICON_* 全来自它），Codicon 仅用
         * cui__font_icon 打标记：若这里也调一次 set_role，角色会被改指
         * Codicon，Lucide 的码点就再也查不到了。 */
        cui_font lucide=cui__load_embedded(ui,cui_font_lucide,cui_font_lucide_packed,cui_font_lucide_size);
        cui_font codicon=cui__load_embedded(ui,cui_font_codicon,cui_font_codicon_packed,cui_font_codicon_size);
        if (lucide>=0) cui_font_set_role(ui,CUI_FONT_ICONS,lucide);
        else if (codicon>=0) cui_font_set_role(ui,CUI_FONT_ICONS,codicon);
        if (lucide>=0 && codicon>=0) cui__font_icon(ui,codicon);
#endif
    }
#else
#ifndef CUI_NO_DEFAULT_FONTS
    if (defaults) {
        const unsigned char *data[6] = { cui_font_inter_regular, cui_font_inter_medium, cui_font_geist_medium,
                                         cui_font_geist_mono, cui_font_lucide, cui_font_codicon };
        unsigned int size[6] = { cui_font_inter_regular_size, cui_font_inter_medium_size, cui_font_geist_medium_size,
                                 cui_font_geist_mono_size, cui_font_lucide_size, cui_font_codicon_size };
        unsigned int packed[6] = { cui_font_inter_regular_packed, cui_font_inter_medium_packed, cui_font_geist_medium_packed,
                                   cui_font_geist_mono_packed, cui_font_lucide_packed, cui_font_codicon_packed };
        for (int i = 0; i < 6; i++) {
            /* 内嵌字体是压缩的；前 5 个各占一个角色槽，第 6 个是与 Lucide
             * 共存的 Codicon——只打图标标记，不占角色（roles 只有 5 个槽）。 */
            cui_font f = cui__load_embedded(ui, data[i], packed[i], size[i]);
            if (i < 5) ui->roles[i] = f >= 0 ? f - CUI__USER_FONT_BASE : -1;
            else if (f >= 0) ui->fonts[f - CUI__USER_FONT_BASE].is_icon = true;
        }
        if (ui->roles[4] >= 0) ui->fonts[ui->roles[4]].is_icon = true;
        /* Geist 与 Geist Mono 缺少的字符回退到 Inter */
        cui_font_add_fallback(ui, CUI_FONT_DISPLAY, CUI_FONT_MEDIUM);
        cui_font_add_fallback(ui, CUI_FONT_MONO, CUI_FONT_BODY);
    }
#else
    (void)defaults;
#endif
#endif
}

/**
 * @brief 释放字体表、字形缓存、图集与图集纹理。
 *
 * 先清整形缓存（它引用字体与文本），再按平台关闭 DW 句柄或
 * 归还字体字节，最后释放字形数组、图集和图集纹理。
 *
 * @param ui 上下文；不可为 NULL，允许部分字段为空
 * @note 结束后 `atlas_tex` 置 0，该上下文不可再用于文本绘制
 */
void cui__fonts_shutdown(cui_ctx *ui) {
#ifdef CUI_TEXT_SHAPING
    cui__shape_cache_clear(ui);
#endif
    for (int i = 0; i < ui->font_count; i++) {
#ifdef CUI_WIN_TEXT
        cui_dw_close(ui->fonts[i].dw);
#endif
        if (ui->fonts[i].owned) cui__free(ui, ui->fonts[i].data);
        cui__free(ui, ui->fonts[i].kern_ascii);
    }
    cui__free(ui, ui->fonts);
    cui__free(ui, ui->glyphs);
    cui__free(ui, ui->atlas);
    if (ui->atlas_tex && ui->renderer.texture_destroy) ui->renderer.texture_destroy(ui->renderer.user, ui->atlas_tex);
    ui->atlas_tex = 0;
}

/* ---- 彩色图层 emoji 字体的轮廓（cui_emoji.c）---- */

#ifdef CUI_WIN_TEXT
/* emoji 继续使用上游 COLR/CPAL 合成；每层覆盖率由 DW 提供，缓存最近一层。 */
struct cui__tt { cui_dw_font *dw; cui_dw_metrics m; unsigned char *mask; int glyph,x,y,w,h; float size; };

/**
 * @brief 为 emoji 彩色图层打开一个只读字体视图（Windows 版）。
 *
 * 桥接层按内存字体建 DW 句柄，度量随视图保存；
 * `offset` 被忽略，固定取 TTC 第一张 face 与内存入口保持一致。
 *
 * @param ui 上下文，用于分配视图结构；不可为 NULL
 * @param data 字体字节；不可为 NULL
 * @param size 字节数
 * @param offset TTC 内偏移，未使用
 * @return 新视图；分配或建句柄失败返回 NULL
 * @note 视图只借用 `data`，源字节的生命周期由 emoji 读取器负责
 */
cui__tt *cui__tt_open(cui_ctx *ui,const unsigned char *data,size_t size,int offset) {
    (void)offset;
    cui__tt *t=cui__alloc(ui,sizeof *t);
    if (!t) return NULL;
    memset(t,0,sizeof *t); t->glyph=-1;
    t->dw=cui_dw_open_memory(data,size,&t->m);
    if (!t->dw) { cui__free(ui,t); return NULL; }
    return t;
}

/**
 * @brief 关闭 emoji 字体视图：先放位图与句柄，再归还结构。
 *
 * 位图与 DW 句柄都归视图所有，源字节仍由 emoji 读取器持有，
 * 因此这里不能碰 `data`。
 *
 * @param ui 上下文；不可为 NULL
 * @param t 要关闭的视图；为 NULL 时直接返回
 */
void cui__tt_close(cui_ctx *ui,cui__tt *t) {
    if (!t) return;
    cui_dw_free_bitmap(t->mask); cui_dw_close(t->dw); cui__free(ui,t);
}

/**
 * @brief 取字体垂直度量并换算回设计单位。
 *
 * 桥接层的度量是 em 分数，乘以 `upem` 后四舍五入成整数，
 * 好让上游 emoji 的缩放算法保持原样。
 *
 * @param t 字体视图；不可为 NULL
 * @param ascent 输出上伸部（设计单位，通常为正）；不可为 NULL
 * @param descent 输出下伸部（设计单位，通常为负）；不可为 NULL
 */
void cui__tt_vmetrics(cui__tt *t,int *ascent,int *descent) {
    *ascent=(int)lroundf(t->m.ascent*t->m.upem); *descent=(int)lroundf(t->m.descent*t->m.upem);
}

/**
 * @brief 给出字形位图相对笔位的包围盒，必要时重新栅格化。
 *
 * 只缓存当前一层：字形与字号都匹配就复用，否则丢弃旧掩码
 * 重建；彩色层逐层请求同一个字形，缓存更多纯属浪费。
 *
 * @param t 字体视图；不可为 NULL
 * @param gid 字形索引
 * @param scale 缩放系数，乘以 `upem` 得到像素字号
 * @param x0 输出左边界（像素，相对笔位）；不可为 NULL
 * @param y0 输出上边界（像素）；不可为 NULL
 * @param x1 输出右边界（像素）；不可为 NULL
 * @param y1 输出下边界（像素）；不可为 NULL
 * @return 掩码有效且宽高为正返回 true，否则 false
 */
bool cui__tt_box(cui__tt *t,int gid,float scale,int *x0,int *y0,int *x1,int *y1) {
    float size=scale*t->m.upem;
    if (t->glyph!=gid || t->size!=size) {
        cui_dw_free_bitmap(t->mask); t->glyph=gid; t->size=size;
        t->mask=cui_dw_bitmap(t->dw,gid,size,0,&t->x,&t->y,&t->w,&t->h);
    }
    *x0=t->x; *y0=t->y; *x1=t->x+t->w; *y1=t->y+t->h;
    return t->mask && t->w>0 && t->h>0;
}

/**
 * @brief 把彩色层压成 8 位 alpha 写入目标缓冲。
 *
 * RGB 是三个独立的覆盖率通道，取平均后交给原有的单色颜色
 * 合成；目标缓冲按 `stride` 行跨距逐行写出。
 *
 * @param t 字体视图；不可为 NULL
 * @param gid 字形索引
 * @param scale 缩放系数（em 到像素）
 * @param out 目标缓冲，至少 `h*stride` 字节；不可为 NULL
 * @param w 写入宽度（像素）
 * @param h 写入高度（像素）
 * @param stride 行跨距（字节），不小于 `w`
 * @note 位图之外的像素写 0，避免残留上一层的覆盖率
 */
void cui__tt_render(cui__tt *t,int gid,float scale,unsigned char *out,int w,int h,int stride) {
    int x0,y0,x1,y1;
    bool ok=cui__tt_box(t,gid,scale,&x0,&y0,&x1,&y1);
    for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
        unsigned a=0;
        if (ok && y<t->h && x<t->w) { const unsigned char *p=t->mask+((size_t)y*t->w+x)*3; a=((unsigned)p[0]+p[1]+p[2])/3; }
        out[(size_t)y*stride+x]=(unsigned char)a;
    }
}
#else
struct cui__tt { stbtt_fontinfo info; };

/**
 * @brief 用 stb_truetype 初始化一个只读字体视图（非 Windows 版）。
 *
 * `size` 不参与校验；偏移由调用方给出，通常来自 TTC 解析结果。
 *
 * @param ui 上下文，用于分配视图；不可为 NULL
 * @param data 字体字节；不可为 NULL
 * @param size 字节数，未使用
 * @param offset 字体在 `data` 内的起始偏移
 * @return 新视图；初始化失败返回 NULL，并已归还结构
 */
cui__tt *cui__tt_open(cui_ctx *ui, const unsigned char *data, size_t size, int offset) {
    (void)size;
    cui__tt *t = cui__alloc(ui, sizeof *t);
    if (!t) return NULL;
    if (!stbtt_InitFont(&t->info, data, offset)) { cui__free(ui, t); return NULL; }
    return t;
}

/**
 * @brief 直接透出 stb 的垂直度量，单位为设计单位。
 *
 * 行距被丢弃：emoji 层只用上下伸部做基线定位，
 * 多一个输出会让调用方误以为行框也参与计算。
 *
 * @param t 字体视图；不可为 NULL
 * @param ascent 输出上伸部（设计单位）；不可为 NULL
 * @param descent 输出下伸部（设计单位）；不可为 NULL
 */
void cui__tt_vmetrics(cui__tt *t, int *ascent, int *descent) { int gap; stbtt_GetFontVMetrics(&t->info, ascent, descent, &gap); }

/**
 * @brief 计算字形位图的包围盒（笔位坐标，像素）。
 *
 * x、y 用同一 scale，因此不受亚像素平移影响；空白字形会得到
 * 零尺寸盒，调用方据此跳过栅格化。
 *
 * @param t 字体视图；不可为 NULL
 * @param gid 字形索引
 * @param scale 缩放系数（em 到像素）
 * @param x0 输出左边界；不可为 NULL
 * @param y0 输出上边界；不可为 NULL
 * @param x1 输出右边界；不可为 NULL
 * @param y1 输出下边界；不可为 NULL
 * @return 盒宽高均为正返回 true，否则 false
 */
bool cui__tt_box(cui__tt *t, int gid, float scale, int *x0, int *y0, int *x1, int *y1) {
    stbtt_GetGlyphBitmapBox(&t->info, gid, scale, scale, x0, y0, x1, y1);
    return *x1 > *x0 && *y1 > *y0;
}

/**
 * @brief 用 stb 把单色字形栅格化进目标缓冲。
 *
 * 缓冲按 `stride` 行跨距写入，宽高须与 `cui__tt_box` 给出的盒
 * 一致，否则像素会错行。
 *
 * @param t 字体视图；不可为 NULL
 * @param gid 字形索引
 * @param scale 缩放系数（em 到像素）
 * @param out 目标缓冲，至少 `h*stride` 字节；不可为 NULL
 * @param w 写入宽度（像素）
 * @param h 写入高度（像素）
 * @param stride 行跨距（字节），不小于 `w`
 */
void cui__tt_render(cui__tt *t, int gid, float scale, unsigned char *out, int w, int h, int stride) {
    stbtt_MakeGlyphBitmap(&t->info, out, w, h, stride, scale, scale, gid);
}

/**
 * @brief 归还 stb 字体视图，不触碰它借用的源字节。
 *
 * 视图只是 `stbtt_fontinfo` 的壳，`data` 由 emoji 读取器持有，
 * 因此这里只释放结构本身。
 *
 * @param ui 上下文；不可为 NULL
 * @param t 要释放的视图；可为 NULL
 */
void cui__tt_close(cui_ctx *ui,cui__tt *t) { cui__free(ui,t); }
#endif

/* ---- 带回退的字形查找 ---- */

/**
 * @brief 查码点在指定字体里的字形索引，未覆盖时返回 0。
 *
 * ASCII 读加载时预填的快查表，其余交给后端；这里不做回退，
 * 回退与跨字体替换统一由 `cui__find_glyph` 负责。
 *
 * @param fd 字体槽；不可为 NULL
 * @param cp Unicode 码点
 * @return 字形索引；0 表示该字体没有此字符
 * @note 纯查询，无缓存副作用，可在热路径反复调用
 */
static int cui__glyph_index(cui_font_data *fd, uint32_t cp) {
    if (cp < 128) return fd->gi_ascii[cp];
#ifdef CUI_WIN_TEXT
    return cui_dw_index(fd->dw, cp);
#else
    return stbtt_FindGlyphIndex(&fd->info, (int)cp);
#endif
}

/**
 * @brief 在字体及其回退链中查字形，解析出真正提供字形的字体。
 *
 * 顺序：CJK 先试第一中文回退，再主字体，再按回退表顺序，
 * 最后是图标字体（仅私用区，可多套共存）与全表扫描。
 *
 * @param ui 上下文；不可为 NULL
 * @param font 请求的字体（内部索引）
 * @param cp Unicode 码点
 * @param out_font 输出实际字体索引；不可为 NULL，失败写 -1
 * @param out_gi 输出字形索引；不可为 NULL，失败写 0
 * @note 空格即使索引为 0 也算命中，以免无谓地触发回退扫描
 */
static void cui__find_glyph(cui_ctx *ui, cui_font font, uint32_t cp, cui_font *out_font, int *out_gi) {
    cui_font_data *fd = cui__fd(ui, font);
    if (!fd) { *out_font = -1; *out_gi = 0; return; }
#ifdef CUI_WIN_TEXT
    if (fd->dw && fd->fallback_count && cui__dw_cjk(cp)) {
        cui_font preferred = fd->fallbacks[0];
        int id = cui__glyph_index(&ui->fonts[preferred], cp);
        if (id) { *out_font = preferred; *out_gi = id; return; }
    }
#endif
    int gi = cui__glyph_index(fd, cp);
    if (gi || cp == ' ') { *out_font = font; *out_gi = gi; return; }
    for (int i = 0; i < fd->fallback_count; i++) {
        cui_font_data *f2 = cui__fd(ui, fd->fallbacks[i]);
        int g2 = f2 ? cui__glyph_index(f2, cp) : 0;
        if (g2) { *out_font = fd->fallbacks[i]; *out_gi = g2; return; }
    }
    /* 私用区里可能同时住着多套图标字体（Lucide U+E038-E596、Codicon
     * U+EA60-EC33，两者不重叠）：先试图标角色，再按加载顺序试其余被标记
     * 为图标的字体，这样两套图标可以写在同一个字符串里混用。 */
    if (cp >= 0xE000 && cp <= 0xF8FF) {
        cui_font icons = ui->roles[CUI_FONT_ICONS];
        if (icons >= 0 && icons != font) {
            int g2 = cui__glyph_index(&ui->fonts[icons], cp);
            if (g2) { *out_font = icons; *out_gi = g2; return; }
        }
        for (int i = 0; i < ui->font_count; i++) {
            if (i == font || i == icons || !ui->fonts[i].is_icon) continue;
            int g2 = cui__glyph_index(&ui->fonts[i], cp);
            if (g2) { *out_font = i; *out_gi = g2; return; }
        }
    }
    for (int i = 0; i < ui->font_count; i++) {
        if (i == font || ui->fonts[i].is_icon) continue;
        int g2 = cui__glyph_index(&ui->fonts[i], cp);
        if (g2) { *out_font = i; *out_gi = g2; return; }
    }
    *out_font = font;
    *out_gi = 0;
}

/**
 * @brief 计算字形真正用于栅格化的 em 尺寸。
 *
 * 行内图标放大到 1.15 倍，弥补图标设计框比文字 em 略小；
 * 其余情况直接沿用请求字号。
 *
 * @param ui 上下文；不可为 NULL，`gf` 须为内部索引
 * @param f 请求的字体（内部索引）
 * @param gf 实际提供字形的字体（内部索引）
 * @param size 请求字号（逻辑点）
 * @return 栅格化尺寸（逻辑点）
 */
static float cui__glyph_size(cui_ctx *ui, cui_font f, cui_font gf, float size) {
    /* 只有"把图标字形混进正文"时才放大 1.15 倍：图标设计框比文字 em 略小，
     * 混排时补一点视觉重量。若调用方请求的本身就是图标字体（例如日志组件
     * 用 CUI_FONT_ICONS 画 codicon），字号就是最终尺寸，**绝不能**再放大：
     * 16px 的图标被放到 18.4px 后既超出 22px 按钮的视觉中心，又让同一排
     * 里不同墨迹高度的图标（Aa / ab / .*）各偏几个像素。 */
    if (gf != f && ui->fonts[gf].is_icon && !ui->fonts[f].is_icon) return size * 1.15f;
    return size;
}

/**
 * @brief 取字形的步进宽度，单位为 em。
 *
 * 码点走 ASCII 快照（且索引一致）时直接读表，省掉一次后端查询；
 * 否则按需问后端并把设计单位除以 `upem`。
 *
 * @param fd 字体槽；不可为 NULL
 * @param gi 字形索引
 * @param cp 该字形对应的码点，用于判定能否走快查表
 * @return 步进宽度（em，1.0 等于一个字号）
 */
static float cui__advance_em(cui_font_data *fd, int gi, uint32_t cp) {
    if (cp < 128 && fd->gi_ascii[cp] == gi) return fd->adv_ascii[cp];
#ifdef CUI_WIN_TEXT
    return cui_dw_advance(fd->dw, gi);
#else
    int adv, lsb;
    stbtt_GetGlyphHMetrics(&fd->info, gi, &adv, &lsb);
    return adv / fd->upem;
#endif
}

/**
 * @brief 取一对字形的字距调整量，单位为 em。
 *
 * ASCII 对走 95×95 惰性表，首次调用才分配；非 ASCII 逐对查询。
 * 图标与等宽字体固定为 0，否则等宽网格会被字距撑破。
 *
 * @param ui 上下文，仅用于分配字距表；不可为 NULL
 * @param fd 字体槽；不可为 NULL
 * @param a 前一个码点
 * @param b 当前码点
 * @param ga 前一个字形索引
 * @param gb 当前字形索引
 * @return 字距调整量（em，可为负）；无调整时为 0
 * @note 表建好即常驻，直到字体关闭才随槽位释放
 */
static float cui__kern_em(cui_ctx *ui, cui_font_data *fd, uint32_t a, uint32_t b, int ga, int gb) {
    if (fd->is_icon) return 0;
#ifdef CUI_WIN_TEXT
    return fd->mono ? 0 : cui_dw_kern(fd->dw, ga, gb);
#else
    if (a >= 32 && a < 127 && b >= 32 && b < 127) {
        if (!fd->kern_ascii) {
            fd->kern_ascii = cui__alloc(ui, sizeof(float) * 95 * 95);
            for (int i = 0; i < 95; i++)
                for (int j = 0; j < 95; j++) {
                    int g1 = fd->gi_ascii[i + 32], g2 = fd->gi_ascii[j + 32];
                    fd->kern_ascii[i * 95 + j] = (g1 && g2) ? stbtt_GetGlyphKernAdvance(&fd->info, g1, g2) / fd->upem : 0;
                }
        }
        return fd->kern_ascii[(a - 32) * 95 + (b - 32)];
    }
    return stbtt_GetGlyphKernAdvance(&fd->info, ga, gb) / fd->upem;
#endif
}

/* 遍历字形及其笔位（单位：点）。 */
typedef struct {
    cui_ctx *ui;
    cui_font font;
    float size;
    bool tabular;
    const char *s;
    int len, pos;
    float x;
    uint32_t prev_cp;
    int prev_gi;
    cui_font prev_font;
    /* 当前字形 */
    uint32_t cp;
    int gi;
    cui_font gfont;
    float gx;        /* 此字形的笔位 x（点） */
    float gsize;     /* 用于栅格化的 em 尺寸 */
    float adv;       /* 步进宽度（点） */
    float center_off;/* 等宽数字的居中偏移 */
    int start, end;  /* 字节范围 */
    float track;     /* 每个字形的额外步进（点） */
} cui__glyph_iter;

/**
 * @brief 初始化字形遍历器：字号、光学字距与起始笔位。
 *
 * 笔位从 0 开始，单位为逻辑点。`track` 按字号做光学补偿
 * （小字号略松、大字号略紧）；系统字体则置 0，改用自然度量。
 *
 * @param it 待初始化的遍历器；不可为 NULL，内容会被清零
 * @param ui 上下文；不可为 NULL
 * @param font 字体（内部索引）；负值视为无字体
 * @param size 字号（逻辑点）
 * @param s UTF-8 文本；仅在 `len` 为 0 时可为 NULL
 * @param len 字节数，不含结尾 NUL
 * @param tab 是否启用等宽数字（固定格宽，带居中偏移）
 * @note 不解析文本，只置状态；推进靠 `cui__iter_next`
 */
static void cui__iter_init(cui__glyph_iter *it, cui_ctx *ui, cui_font font, float size, const char *s, int len, bool tab) {
    memset(it, 0, sizeof *it);
    it->ui = ui; it->font = font; it->size = size; it->s = s; it->len = len; it->tabular = tab;
    it->prev_font = -1;
    it->track = size * (-0.0223f + 0.185f * expf(-0.1745f * size));
#ifdef CUI_WIN_TEXT
    /* 系统字体使用自然度量，关闭上游为 Inter 调整的光学字距。 */
    if (font >= 0 && ui->fonts[font].dw) it->track = 0;
#endif
}

/**
 * @brief 前进一个字形，更新笔位并输出当前字形的几何。
 *
 * 依次做回退查找、字距调整、等宽数字格宽与光学字距；
 * `gx` 是该字形笔位，`adv` 是它占的宽度，单位均为逻辑点。
 *
 * @param it 已初始化的遍历器；不可为 NULL
 * @return 还有字形返回 true；到末尾或字体失效返回 false
 * @note 必须先 `cui__iter_init`；返回 false 后不得继续推进
 */
static bool cui__iter_next(cui__glyph_iter *it) {
    if (it->pos >= it->len) return false;
    cui_ctx *ui = it->ui;
    uint32_t cp;
    int n = cui__utf8_decode(it->s + it->pos, it->len - it->pos, &cp);
    it->start = it->pos;
    it->end = it->pos + n;
    it->pos += n;
    cui_font gf; int gi;
    cui__find_glyph(ui, it->font, cp, &gf, &gi);
    if (gf < 0) return false;
    cui_font_data *fd = &ui->fonts[gf];
    float gs = cui__glyph_size(ui, it->font, gf, it->size);
    /* 等宽数字占据固定格宽：与数字之间不做字距调整，否则 "3:18" 与 "3:42" 的宽
     * 度会不同 */
#ifdef CUI_WIN_TEXT
    bool fixed = ui->fonts[it->font].dw && ui->fonts[it->font].mono;
    if (fixed) it->prev_gi = 0;
#endif
    bool tab_pair = it->tabular && ((cp >= '0' && cp <= '9') || (it->prev_cp >= '0' && it->prev_cp <= '9'));
    if (it->prev_font == gf && it->prev_gi && gi && !tab_pair) it->x += cui__kern_em(ui, fd, it->prev_cp, cp, it->prev_gi, gi) * gs;
    float adv = cui__advance_em(fd, gi, cp) * gs;
    it->center_off = 0;
    if (it->tabular && cp >= '0' && cp <= '9' && fd->tab_adv > 0) {
        float ta = fd->tab_adv * gs;
        it->center_off = (ta - adv) * 0.5f;
        adv = ta;
    }
#ifdef CUI_WIN_TEXT
    /* 统一中文与英文网格；保留零宽组合符，制表符为四格。 */
    if (fixed && adv > 0) {
        /* 固定整数逻辑像素列，避免连续汉字交替落在不同的小数相位。
         * 测量、命中、绘制共用此宽度；不依赖DPI，后台与UI保持一致。 */
        float cell = CUI_MAX(1.0f, roundf(ui->fonts[it->font].adv_ascii['0'] * it->size));
        float target = cell * (cp == '\t' ? 4 : cui__dw_cjk(cp) ? 2 : 1);
        it->center_off = (target - adv) * 0.5f;
        adv = target;
    }
#endif
    /* 光学字距：字号小时略松，字号增大时收紧 */
    if (!fd->is_icon) { adv += it->track; it->center_off += it->track * 0.5f; }
    it->cp = cp; it->gi = gi; it->gfont = gf; it->gsize = gs;
    it->gx = it->x;
    it->adv = adv;
    it->x += adv;
    it->prev_cp = cp; it->prev_gi = gi; it->prev_font = gf;
    return true;
}

#ifdef CUI_TEXT_SHAPING

/**
 * @brief 判断一段 UTF-8 文本是否需要整形与双向排版。
 *
 * 先看 `ui->text_unshaped` 与 `ui->text_paragraph` 两个开关；都不命中时
 * 再逐个码点扫描阿拉伯、希伯来、呈现形与双向控制符区间。
 *
 * @param ui 上下文，读取上述两个开关，不可为 NULL
 * @param text UTF-8 文本，只读借用，不可为 NULL
 * @param len text 的字节数；负数时循环不进入，结果等同空串
 * @return 需要整形返回 true；纯拉丁文本在默认配置下返回 false
 * @note 仅在 `CUI_TEXT_SHAPING` 构建中存在
 */
bool cui__text_needs_shaping(cui_ctx *ui, const char *text, int len) {
    if (ui->text_unshaped) return false;
    if (ui->text_paragraph) return true;
    for (int p = 0; p < len;) {
        uint32_t cp;
        p += cui__utf8_decode(text + p, len - p, &cp);
        if ((cp >= 0x590 && cp <= 0x8ff) || (cp >= 0xfb1d && cp <= 0xfdff) ||
            (cp >= 0xfe70 && cp <= 0xfeff) || (cp >= 0x200c && cp <= 0x200f) ||
            (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069)) return true;
    }
    return false;
}

static float cui__shape_run(cui_ctx *ui, cui_font font, float size, const char *text, int len,
                             bool tabular, bool draw, float x, float y, cui_color color, float max_x);
#endif

/**
 * @brief 按已解析的内部字体 ID 测量文本最宽行。
 *
 * `size` 与返回值都是逻辑点，均未乘 `ui->scale`。需要整形时按换行切段
 * 调用 `cui__shape_run` 取最大值；否则用字形迭代器累加笔位，遇换行
 * 重置笔位。
 *
 * @param ui 上下文，提供字体表与图集，不可为 NULL
 * @param font 内部索引，负数直接返回 0
 * @param size 字号，逻辑点，应大于 0
 * @param text UTF-8 文本，只读借用；NULL 时返回 0
 * @param len 字节数；负数表示按 `strlen` 计算
 * @param tabular 为 true 时数字按等宽格宽参与测量
 * @return 最宽一行的宽度，逻辑点；空文本为 0
 * @note 调用方需先自行解析字体角色
 */
static float cui__text_width_raw(cui_ctx *ui, cui_font font, float size, const char *text, int len, bool tabular) {
    if (font < 0 || !text) return 0;
    if (len < 0) len = (int)strlen(text);
#ifdef CUI_TEXT_SHAPING
    if (cui__text_needs_shaping(ui, text, len)) {
        float maxw = 0;
        for (int start = 0; start <= len;) {
            int end = start;
            while (end < len && text[end] != '\n') end++;
            float w = cui__shape_run(ui, font, size, text + start, end - start, tabular, false, 0, 0, (cui_color){0}, 1e30f);
            maxw = CUI_MAX(maxw, w);
            start = end + 1;
        }
        return maxw;
    }
#endif
    cui__glyph_iter it;
    cui__iter_init(&it, ui, font, size, text, len, tabular);
    float maxw = 0;
    while (cui__iter_next(&it)) {
        if (it.cp == '\n') { maxw = CUI_MAX(maxw, it.gx); it.x = 0; it.prev_gi = 0; }
    }
    return CUI_MAX(maxw, it.x);
}

/**
 * @brief 解析字体角色后测量文本宽度。
 *
 * 薄封装：先用 `cui__resolve_font` 把公开字体 ID 换成内部索引，再转
 * `cui__text_width_raw`。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID，可为角色常量或用户字体 ID
 * @param size 字号，逻辑点
 * @param text UTF-8 文本，可为 NULL（结果为 0）
 * @param len 字节数；负数按 `strlen`
 * @param tabular 数字是否等宽排版
 * @return 最宽行宽，逻辑点
 */
float cui__text_width(cui_ctx *ui, cui_font font, float size, const char *text, int len, bool tabular) {
    return cui__text_width_raw(ui, cui__resolve_font(ui, font), size, text, len, tabular);
}

/* 合并字体回退图的安全上下范围；单调迭代支持循环引用，不递归、不逐字扫描。
   保留原始度量，使用全字体墨迹包围盒保护重音/中文顶部，字号变化仅乘比例。 */

/**
 * @brief 让指定字体改用排版度量，不再用墨迹极值扩行。
 *
 * 置 `editor_metrics` 后行高与基线按 ascent/descent 取整，避免重音和
 * 罕见字形把行框撑高。同时清空全体字体的 `metrics_fonts`，迫使重算。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID，解析失败时直接返回
 * @note 只影响这一个字体实例，不动全局默认安全行框
 */
void cui__font_editor_metrics(cui_ctx *ui, cui_font font) {
    cui_font_data *fd=cui__fd(ui,cui__resolve_font(ui,font));
    if (!fd || fd->editor_metrics) return;
    fd->editor_metrics=true;
    for (int i=0;i<ui->font_count;i++) ui->fonts[i].metrics_fonts=0;
}

/**
 * @brief 把字体标记为图标字体，保留 em 设计框。
 *
 * 图标字体不参与光学字距与行内垂直居中微调，也不叠加文字 gamma 增强。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID，解析失败时什么也不做
 */
void cui__font_icon(cui_ctx *ui, cui_font font) {
    cui_font_data *fd=cui__fd(ui,cui__resolve_font(ui,font));
    if (fd) fd->is_icon=true;
}

/**
 * @brief 重算所有字体的安全行框，并入回退链的墨迹范围。
 *
 * 按 `editor_metrics` 选择原始 ascent 或墨迹包围盒，再沿 `fallbacks`
 * 单调迭代取上下界并集，直到不再变化，故循环回退也能收敛。
 *
 * @param ui 上下文，遍历 `ui->fonts` 全部条目
 * @note 结果写入 `line_ascent`/`line_descent`，并把 `metrics_fonts` 置为
 * `font_count` 当版本号，每帧至多触发一次
 */
static void cui__line_metrics(cui_ctx *ui) {
    for (int i=0; i<ui->font_count; ++i) {
        cui_font_data *f=&ui->fonts[i];
        if (f->editor_metrics && f->ascii_top>0 && f->ascii_bottom>0) {
            /* 编辑器行框 = 可打印 ASCII 的真实墨迹范围。
             * 为什么不用 ink_top/ink_bottom（整字体极限盒）：那由 Ǻ、| 之类
             * 装饰字形决定，Consolas 上高达 1.31em，正文只占 1.0em，
             * 多出来的部分全变成行底空白，文字看着就"偏上"。
             * 为什么不用 ascent/descent（排版度量）：Consolas 的 winAscent
             * 0.92em 里含 0.12em 的装饰余量，日志正文用不上。
             * 墨迹盒 + 上下各 1 逻辑点（见下面的转像素函数）= 紧凑且居中。 */
            f->line_ascent=f->ascii_top;
            f->line_descent=-f->ascii_bottom;
        } else {
            /* ink_top 是字体极限盒上沿（正），比 hhea ascent 更大，旧实现一直
             * 用它当行框顶；ink_bottom 是负深度，取反后与 descent 比较取更深者。
             * 这两个符号直接决定所有行高，改动会让整页重排，故保持原样。 */
            f->line_ascent  = f->editor_metrics ? f->ascent : CUI_MAX(f->ascent, f->ink_top);
            f->line_descent = f->editor_metrics ? f->descent : CUI_MIN(f->descent, -f->ink_bottom);
        }
    }
    for (int pass=0; pass<ui->font_count; ++pass) {
        bool changed=false;
        for (int i=0; i<ui->font_count; ++i) {
            cui_font_data *f=&ui->fonts[i];
            for (int k=0; k<f->fallback_count; ++k) {
                cui_font_data *b=&ui->fonts[f->fallbacks[k]];
                if (b->is_icon) continue;
                float a=CUI_MAX(f->line_ascent,b->line_ascent);
                float d=CUI_MIN(f->line_descent,b->line_descent);
                changed |= a!=f->line_ascent || d!=f->line_descent;
                f->line_ascent=a; f->line_descent=d;
            }
        }
        if (!changed) break;
    }
    for (int i=0; i<ui->font_count; ++i) ui->fonts[i].metrics_fonts=ui->font_count;
}

/**
 * @brief 取字体数据，必要时先刷新行框缓存。
 *
 * `metrics_fonts` 与 `font_count` 不等说明字体集或回退关系变过，此时先
 * 跑 `cui__line_metrics`；各绘制与测量入口都经由它拿到同一套基线。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 内部字体索引
 * @return 字体数据指针，借用；越界返回 NULL
 * @note 热路径只做一次整数比较，不分配内存
 */
static cui_font_data *cui__line_font(cui_ctx *ui, int font) {
    cui_font_data *fd=cui__fd(ui,font);
    if (fd && fd->metrics_fonts!=ui->font_count) cui__line_metrics(ui);
    return fd;
}

/**
 * @brief 返回一行文本占用的逻辑高度。
 *
 * 编辑器度量按 ASCII 墨迹上下界各自向上取整、上下各留 1 逻辑点相加；
 * 否则用排版行框再加 2 逻辑点，覆盖 hinting 与基线取整误差。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @return 行高，逻辑点；无效或图标字体退化为 size
 * @note 与 `cui__font_ascent` / `cui_measure_text` 严格同源，三者必须自洽
 */
float cui__font_line_height(cui_ctx *ui, cui_font font, float size) {
    cui_font_data *fd=cui__line_font(ui,cui__resolve_font(ui,font));
    if (fd && !fd->is_icon && fd->editor_metrics)
        return ceilf(fd->line_ascent*size)+ceilf(-fd->line_descent*size)+2; /* 上下各1逻辑像素 */
    return !fd || fd->is_icon ? size : (fd->line_ascent-fd->line_descent)*size + 2; /* 上下各1逻辑像素，涵盖hinting及基线取整。 */
}

/**
 * @brief 返回从行顶到基线的逻辑距离。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @return 上升高度，逻辑点；无效或图标字体退化为 size
 * @note 与 `cui__font_line_height` 同源，须成对使用以免基线漂移
 */
float cui__font_ascent(cui_ctx *ui, cui_font font, float size) {
    cui_font_data *fd=cui__line_font(ui,cui__resolve_font(ui,font));
    /* 编辑器行框：墨迹上界取整后再留 1 逻辑点，文字才不会贴住行框顶。 */
    if (fd && !fd->is_icon && fd->editor_metrics) return ceilf(fd->line_ascent*size)+1;
    return !fd || fd->is_icon ? size : fd->line_ascent*size + 1;
}

/**
 * @brief 返回大写字母高度，供反显框与图标居中参考。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @return cap 高度，向上取整；缺 cap 度量时退化为 size
 */
float cui__font_cap_height(cui_ctx *ui, cui_font font, float size) {
    cui_font_data *fd=cui__fd(ui,cui__resolve_font(ui,font));
    return ceilf(fd && fd->cap_height>0 ? fd->cap_height*size : size);
}

/**
 * @brief 判断公开字体 ID 是否解析到图标字体。
 *
 * 图标字体的字形本身就是图形，不适用文字的光学居中（cap / 汉字字身框）；
 * 调用方据此跳过 `cui__text_center_offset`，让图标在自己的行框里居中，
 * 再由设计框中心与同行文字对齐。
 *
 * @param ui 上下文；不可为 NULL
 * @param font 公开字体 ID
 * @return 图标字体返回 true；无效字体返回 false
 */
bool cui__font_is_icon(cui_ctx *ui, cui_font font) {
    int real = cui__resolve_font(ui, font);
    return real >= 0 && ui->fonts[real].is_icon;
}

/**
 * @brief 返回小写 x 高度，供正文密集排布与图标基线校正参考。
 *
 * 字体表里缺 xHeight（少数符号字体）时按 cap 高度的 0.72 估算；该比例
 * 在 Segoe UI、微软雅黑、Consolas 上的实测误差都小于 3%。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @return x 高度，逻辑点；无效字体退化为 size
 */
float cui__font_x_height(cui_ctx *ui, cui_font font, float size) {
    cui_font_data *fd=cui__fd(ui,cui__resolve_font(ui,font));
    if (!fd) return size;
    float em = fd->x_height>0 ? fd->x_height : fd->cap_height*0.72f;
    return em>0 ? em*size : size;
}

/**
 * @brief 返回表意字（CJK）的视觉高度，供汉字单独居中。
 *
 * 汉字与拉丁字母的视觉重心不同：汉字墨迹几乎顶满字身框、下沿又正好
 * 落在基线上，用 cap 高度居中会让汉字整体偏上约 0.07em（13 号字下约
 * 0.9 点）。这里优先取加载期实测的 `cjk_top`，其次取字体 glyphBox 上沿，
 * 都没有时退回 cap 高度。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @return CJK 视觉高度，逻辑点；字体不含汉字时退化为 cap 高度
 */
float cui__font_ideo_height(cui_ctx *ui, cui_font font, float size) {
    cui_font_data *fd=cui__fd(ui,cui__resolve_font(ui,font));
    if (!fd) return size;
    if (fd->cjk_top>0) {
        float h = fd->cjk_top*size;
        return h>0 ? h : size;
    }
    /* 字体不含汉字时直接复用字母基线的度量：两套基线的差值必须恰好为 0，
     * 否则"CJK 字体缺失"会让同一段文字在两种基线间跳 0.45 点。 */
    return cui__font_cap_height(ui,font,size);
}

/* ---------------------------------------------------------------------------
 * 开发期探针：只在定义了 CUI_TEXT_PROBE 时编译。
 *
 * 这两个函数只是"把数值打出来"，不参与排版与绘制，但会拖进 stdio、创建位图、
 * 并进入字体的栅格化路径；正式构建不需要它们，因此整段用宏关掉（默认不开）。
 * 需要时在编译命令里加 /DCUI_TEXT_PROBE=1（build_msvc.sh 用 -D "/DCUI_TEXT_PROBE=1"），
 * 必须与库源码一起定义——只给探针源文件定义会因函数体被裁掉而链接失败。
 * 用法见 cui/README.md「度量探针」与
 * .agent/skills/cui-component-dev/references/text-rendering.md 第 8.1 节。
 * ------------------------------------------------------------------------- */
#if defined(CUI_TEXT_PROBE) && CUI_TEXT_PROBE

/**
 * @brief 把所有字体槽的原始度量与派生值打印到 stdout。
 *
 * 排查"文本为什么偏了"的第一步：把 ascent / descent / ink / line / cap
 * 的实际数值打出来，再对比公式，而不是靠目测去猜 -1 还是 -2 点。
 * 每个字体先打一行原始度量，再按 13.0 / 11.9 / 40.0 三个字号打派生值。
 *
 * @param ui 上下文；为 NULL 时不做任何事
 * @note 会先刷新行框缓存，因此输出与后续绘制使用同一套数值
 */
void cui__font_metrics_dump(cui_ctx *ui) {
    if (!ui) return;
    cui__line_metrics(ui);   /* 与绘制同源：先刷新 line_ascent/line_descent */
    for (int i=0; i<ui->font_count; ++i) {
        cui_font_data *f=&ui->fonts[i];
        printf("font[%d] upem=%.0f asc=%.4f desc=%.4f gap=%.4f ink_top=%.4f ink_bottom=%.4f "
               "line_asc=%.4f line_desc=%.4f cap=%.4f xh=%.4f cjk_top=%.4f editor=%d icon=%d\n",
               i, f->upem, f->ascent, f->descent, f->line_gap, f->ink_top, f->ink_bottom,
               f->line_ascent, f->line_descent, f->cap_height, f->x_height, f->cjk_top,
               (int)f->editor_metrics, (int)f->is_icon);
        static const float sizes[3] = {13.0f, 11.9f, 40.0f};
        for (int k=0; k<3; ++k) {
            float s = sizes[k];
            cui_font pub = CUI__USER_FONT_BASE + i;
            printf("    size=%.1f  lh=%.2f  ascent=%.2f  off_latin=%.2f  off_ideo=%.2f  cap=%.2f  ideo=%.2f\n",
                   s, cui__font_line_height(ui,pub,s), cui__font_ascent(ui,pub,s),
                   cui__text_center_offset_ex(ui,pub,s,"Ag",-1,CUI_BASELINE_ALPHABETIC),
                   cui__text_center_offset_ex(ui,pub,s,"中",-1,CUI_BASELINE_IDEOGRAPHIC),
                   cui__font_cap_height(ui,pub,s), cui__font_ideo_height(ui,pub,s));
        }
    }
}

/**
 * @brief 打印单个字形的设计边界与位图盒，用于核对图标/文字是否真的对齐。
 *
 * 两个量必须能互相印证：设计中心（`cui__glyph_center_above`）决定代码把
 * 基线放在哪，位图盒决定像素最后落在哪。两者差多少，就是图标"偏高几像素"
 * 的确切数值。开发期用 `cui/tests/probe_icon_ink.c` 调用。
 *
 * @param ui   上下文，不可为 NULL
 * @param real 字体的内部索引（不是公开 `cui_font`）
 * @param cp   Unicode 码点
 * @note 会创建并立即释放位图，不可放在每帧路径
 */
void cui__font_glyph_dump(cui_ctx *ui, int real, uint32_t cp) {
    if (!ui || real < 0 || real >= ui->font_count) return;
    cui_font_data *fd = &ui->fonts[real];
    int gi = cui__glyph_index(fd, cp);
    if (gi <= 0) { printf("  U+%04X 无字形（font=%d）\n", cp, real); return; }
    float above = cui__glyph_center_above(ui, real, gi);
    float top = 0, bottom = 0;
#ifdef CUI_WIN_TEXT
    int ok = fd->dw ? cui_dw_ink_bounds(fd->dw, gi, &top, &bottom) : 0;
#else
    int x0, y0, x1, y1, ok = 0;
    if (stbtt_GetGlyphBox(&fd->info, gi, &x0, &y0, &x1, &y1) && fd->upem > 0) {
        top = (float)y1 / fd->upem; bottom = (float)-y0 / fd->upem; ok = 1;
    }
#endif
    printf("  U+%04X gid=%d icon=%d 设计上=%.4f 设计下=%.4f 设计中心=%.4f%s\n",
           cp, gi, (int)fd->is_icon, top, bottom, above, ok ? "" : " (取不到设计边界)");
    static const float sizes[4] = {12.0f, 13.0f, 14.0f, 16.0f};
    for (int k = 0; k < 4; ++k) {
        float px = sizes[k] * ui->scale;
        int x0 = 0, y0 = 0, w = 0, h = 0;
        unsigned char *bits = NULL;
#ifdef CUI_WIN_TEXT
        if (fd->dw)
            bits = fd->is_icon ? cui_dw_icon_bitmap(fd->dw, gi, px, 0, &x0, &y0, &w, &h)
                               : cui_dw_bitmap(fd->dw, gi, px, 0, &x0, &y0, &w, &h);
#else
        (void)px; (void)x0; (void)y0; (void)w; (void)h;
#endif
        if (!bits) { printf("    %.0fpx: 无位图\n", sizes[k]); continue; }
        /* 按设计中心定位后，墨迹中心相对目标的偏差（像素）：正是肉眼看到的错位量。 */
        float target = 0.0f;                    /* 假设目标中心为 0，只看相对差 */
        float gy = target + above * px;
        float ink_center = gy + (float)y0 + (float)(h - 1) * 0.5f;
        printf("    %.0fpx: 位图盒 y0=%d h=%d  墨迹中心=%.2f  设计中心定位后=%.2f  偏差=%.2f px\n",
               sizes[k], y0, h, (float)y0 + (float)(h - 1) * 0.5f, ink_center, ink_center - target);
#ifdef CUI_WIN_TEXT
        cui_dw_free_bitmap(bits);
#endif
    }
}

#endif /* CUI_TEXT_PROBE */

#if defined(CUI_WIN_TEXT) && CUI_WIN_TEXT_AUTO_CENTER
/**
 * @brief 按内容判定该用哪套基线（字母式还是表意式）。
 *
 * 只扫前面最多 32 个非空白码点，遇到第一个 CJK 码点即认定。界面里的
 * 混排几乎都是"CJK 为主、西文点缀"，首个汉字通常就是第一个非 ASCII
 * 码点；按占比统计反而会把「OK 确定」这类标签判成西文。
 *
 * @param text UTF-8 文本，可为 NULL
 * @param len 字节数；负数按 `strlen`
 * @return CUI_BASELINE_IDEOGRAPHIC 或 CUI_BASELINE_ALPHABETIC，不会返回 AUTO
 */
static cui_baseline cui__text_baseline_auto(const char *text, int len) {
    if (!text) return CUI_BASELINE_ALPHABETIC;
    if (len < 0) len = (int)strlen(text);
    int seen = 0;
    for (int i=0; i<len && seen<32; ) {
        uint32_t cp = 0;
        int step = cui__utf8_decode(text + i, len - i, &cp);
        if (step <= 0) step = 1;
        /* 私用区是图标（Lucide / Codicon），不是表意文字。只看码点大小会把
         * 图标判成中文，图标随即按汉字字身框居中，比拉丁字母的 cap 中心高
         * 约 0.09em（13px 下 1.2 像素）——"图标总比文字高一点"的根源之一。 */
        if (cp >= 0xe000 && cp <= 0xf8ff) { i += step; continue; }
        /* 2E80 起依次是 CJK 部首、假名、汉字、全角标点与扩展区。 */
        if (cp >= 0x2e80) return CUI_BASELINE_IDEOGRAPHIC;
        if (cp != ' ' && cp != '\t') ++seen;
        i += step;
    }
    return CUI_BASELINE_ALPHABETIC;
}

/**
 * @brief 两套基线各自的「基线上方半高」。
 *
 * 这是「修正量与字符串无关」的关键：返回值只由 (字体, 字号, 基线类型)
 * 决定，因此可以跨调用点统一，也可以缓存。
 *
 * 为什么不用旧的字形墨迹并集：那是字符串的函数——同样 11.9 号，`1` 的
 * 偏移是 0.927、`3` 是 1.020、`99+` 是 1.023 点，每个调用点各算各的，
 * 相邻控件永远差零点几像素，且每换一段文案就要重新目测。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @param baseline 基线类型；传入 AUTO 时按字母式处理
 * @return 基线上方半高，逻辑点，正数
 */
static float cui__baseline_half(cui_ctx *ui, cui_font font, float size, cui_baseline baseline) {
    return (baseline == CUI_BASELINE_IDEOGRAPHIC
                ? cui__font_ideo_height(ui,font,size)
                : cui__font_cap_height(ui,font,size)) * 0.5f;
}
#endif

/**
 * @brief 计算单行文本的垂直居中修正量，可指定基线类型。
 *
 * 结果是「行框顶还要往下偏多少，才让视觉中心落在 cy」，直接加在行顶，
 * 不改字体度量，也不影响相邻行。
 *
 * 取值只用设计度量：capHeight（字母式）或汉字字身框高度（表意式）。两条
 * 路径都不再栅格化字形、也不再测量位图，因此同一 (字体, 字号, 基线) 的
 * 结果恒定，可以跨控件复用。只有单行才做居中——多行必须共用基线，逐行
 * 各自居中会让行距忽大忽小。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @param text UTF-8 单行文本，只读借用，可为 NULL
 * @param len 字节数；负数按 `strlen`
 * @param baseline 基线类型；AUTO 按字体栈判定（见 `cui__text_baseline_auto`）
 * @return 基线偏移，逻辑点；未开 `CUI_WIN_TEXT_AUTO_CENTER` 时恒为 0
 * @note 只有 DW 路径做实际计算，其他构建里参数全部未使用
 */
float cui__text_center_offset_ex(cui_ctx *ui, cui_font font, float size,
                                 const char *text, int len, cui_baseline baseline) {
#if defined(CUI_WIN_TEXT) && CUI_WIN_TEXT_AUTO_CENTER
    if (!ui || !text || !*text || size <= 0) return 0;
    if (len < 0) len = (int)strlen(text);
    if (len <= 0) return 0;
    for (int i=0; i<len; ++i) if (text[i]=='\n') return 0;   /* 多行交给排版，不做单行居中 */
    if (baseline == CUI_BASELINE_AUTO) baseline = cui__text_baseline_auto(text,len);
    float half = cui__baseline_half(ui,font,size,baseline);
    if (half <= 0) return 0;
    return cui__font_line_height(ui,font,size)*.5f - cui__font_ascent(ui,font,size) + half;
#else
    (void)ui;(void)font;(void)size;(void)text;(void)len;(void)baseline;
    return 0;
#endif
}

/**
 * @brief 自动判定基线的居中偏移，等价于传入 `CUI_BASELINE_AUTO`。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @param text UTF-8 单行文本，可为 NULL
 * @param len 字节数；负数按 `strlen`
 * @return 基线偏移，逻辑点
 */
float cui__text_center_offset(cui_ctx *ui, cui_font font, float size, const char *text, int len) {
    return cui__text_center_offset_ex(ui,font,size,text,len,CUI_BASELINE_AUTO);
}

/**
 * @brief 一次测出宽度、上下沿与多行总高。
 *
 * 各字段都是逻辑点，不含 `ui->scale`；多行时 `height` 为行高乘行数，
 * 行间不加额外间距。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID，内部解析
 * @param size 字号，逻辑点
 * @param text UTF-8 文本，可为 NULL
 * @param len 字节数；负数按 `strlen`
 * @return 度量结构；`descent` 为负，`line_height` 至少 1.45 倍字号
 * @note 会顺带刷新行框缓存
 */
cui_text_metrics cui_measure_text(cui_ctx *ui, cui_font font, float size, const char *text, int len) {
    cui_text_metrics m;
    font = cui__resolve_font(ui, font);
    cui_font_data *fd = cui__fd(ui, font);
    if (len < 0 && text) len = (int)strlen(text);
    m.width = cui__text_width_raw(ui, font, size, text, len, false);
    if (fd) cui__line_font(ui, font);
    m.ascent = fd ? fd->line_ascent * size + 1 : size;
    m.descent = fd ? fd->line_descent * size - 1 : 0;
    if (fd && fd->editor_metrics) {
        /* 与 cui__font_ascent / cui__font_line_height 严格同源：上下各留
         * 1 逻辑点，且 ascent+descent 必须等于 line_height，否则排版基线
         * 与绘制基线会差 1~2 像素（日志正文会整行偏上/偏下）。 */
        m.ascent=ceilf(fd->line_ascent*size)+1;
        m.descent=-(ceilf(-fd->line_descent*size)+1);
    }
    m.line_height = CUI_MAX(size * 1.45f, m.ascent - m.descent);
    int lines = 1;
    for (int i = 0; text && i < len; i++) if (text[i] == '\n') lines++;
    m.height = m.line_height * (float)lines;
    return m;
}

/**
 * @brief 命中测试：按横向偏移找出所在的字符边界。
 *
 * 以字形笔位加半个步进为分界；`x` 是相对文本起点的逻辑点偏移。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @param text UTF-8 文本，可为 NULL
 * @param len 字节数
 * @param x 相对文本左边界的偏移，逻辑点；`<= 0` 时返回 0
 * @return 命中字符的起始字节索引；越过末尾返回 len
 * @note 返回值必落在 UTF-8 字节边界，可直接用于切片
 */
int cui__text_hit(cui_ctx *ui, cui_font font, float size, const char *text, int len, float x) {
    font = cui__resolve_font(ui, font);
    if (font < 0 || x <= 0) return 0;
    cui__glyph_iter it;
    cui__iter_init(&it, ui, font, size, text, len, false);
    while (cui__iter_next(&it)) {
        if (x < it.gx + it.adv * 0.5f) return it.start;
    }
    return len;
}

/* ---- 折行 ---- */

/**
 * @brief 判断码点是否为可断行的空白。
 *
 * 只认空格与制表符，换行由调用方单独处理。
 *
 * @param c Unicode 码点
 * @return 是空格或制表符返回 true
 */
static bool cui__is_space(uint32_t c) { return c == ' ' || c == '\t'; }

/**
 * @brief 纯贪心折行，超宽时在最后一个空格或词内断开。
 *
 * 宽度比较放宽 `0.01f` 容差以吸收浮点误差。每行记录起止字节与宽度；
 * 超过 `max_lines` 后仍继续计数，只是不再写回数组。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID，内部解析；无效返回 0
 * @param size 字号，逻辑点
 * @param text UTF-8 文本，不可为 NULL
 * @param len 字节数
 * @param width 可用行宽，逻辑点，应大于 0
 * @param lines 输出数组，可为 NULL 表示只求行数
 * @param max_lines `lines` 容量，仅在其内写入
 * @return 总行数，可能大于 `max_lines`
 * @note 断点回退时会对子串重测宽度，复杂度随断点数上升
 */
static int cui__text_wrap_greedy(cui_ctx *ui, cui_font font, float size, const char *text, int len, float width,
                                 cui_text_layout_line *lines, int max_lines) {
    font = cui__resolve_font(ui, font);
    if (font < 0) return 0;
    int count = 0;
    int line_start = 0;
    float line_w = 0;
    int last_break = -1;        /* 行内最后一个空格处的字节索引 */
    float width_at_break = 0;
    cui__glyph_iter it;
    cui__iter_init(&it, ui, font, size, text, len, false);
    float base_x = 0;
#define CUI__EMIT(s, e, w) do { if (count < max_lines && lines) { lines[count].start = (s); lines[count].end = (e); lines[count].width = (w); } count++; } while (0)
    while (cui__iter_next(&it)) {
        if (it.cp == '\n') {
            CUI__EMIT(line_start, it.start, it.gx - base_x);
            line_start = it.end; base_x = it.x; last_break = -1; it.prev_gi = 0;
            continue;
        }
        float right = it.gx + it.adv - base_x;
        if (cui__is_space(it.cp)) {
            last_break = it.start;
            width_at_break = it.gx - base_x;
            continue;
        }
        if (right > width + 0.01f && it.start > line_start) {
            if (last_break > line_start) {
                CUI__EMIT(line_start, last_break, width_at_break);
                /* 在空格之后重新开始 */
                int p = last_break;
                while (p < len && (text[p] == ' ' || text[p] == '\t')) p++;
                line_start = p;
                /* 重新计算基准：从 line_start 测量到当前字形的起点 */
                base_x = it.gx - cui__text_width_raw(ui, font, size, text + line_start, it.start - line_start, false);
            } else {
                /* 在长单词内部断行 */
                CUI__EMIT(line_start, it.start, it.gx - base_x);
                line_start = it.start;
                base_x = it.gx;
            }
            last_break = -1;
        }
        line_w = it.x - base_x;
    }
    (void)line_w;
    /* 最后一行，已去除行尾空格 */
    int e = len;
    while (e > line_start && (text[e - 1] == ' ' || text[e - 1] == '\t')) e--;
    CUI__EMIT(line_start, e, cui__text_width_raw(ui, font, size, text + line_start, e - line_start, false));
#undef CUI__EMIT
    return count;
}

/**
 * @brief 判断字节区间内是否含空格或制表符。
 *
 * @param text 文本缓冲，只读借用，不可为 NULL
 * @param s 起始字节索引（含）
 * @param e 结束字节索引（不含）
 * @return 存在空格或制表符返回 true
 */
static bool cui__span_has_space(const char *text, int s, int e) {
    for (int i = s; i < e; i++) if (text[i] == ' ' || text[i] == '\t') return true;
    return false;
}

/**
 * @brief 统计字节区间内的空格数，用于估计残行词数。
 *
 * @param text 文本缓冲，只读借用，不可为 NULL
 * @param s 起始字节索引（含）
 * @param e 结束字节索引（不含）
 * @return 空格个数；制表符不计入
 */
static int cui__span_spaces(const char *text, int s, int e) {
    int n = 0;
    for (int i = s; i < e; i++) n += text[i] == ' ';
    return n;
}

/**
 * @brief 折行主入口：贪心打底再做残行与标题均衡优化。
 *
 * 先贪心求行数 n，再做两类美化：字号 `>= 20` 的标题在保持行数不变的
 * 前提下二分最窄宽度使各行均衡；末行只剩一词而上一行至少两个空格时，
 * 按 3% 递减收窄重排，把第二个词拉下来。整形模式改走 `cui__shape_run`
 * 并把断行结果缓存在段落上。
 *
 * @param ui 上下文，整形路径会临时改写 `text_paragraph`
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @param text UTF-8 文本，不可为 NULL
 * @param len 字节数
 * @param width 可用行宽，逻辑点
 * @param lines 输出行数组，可为 NULL
 * @param max_lines `lines` 容量
 * @return 实际行数；字体无效时为 0
 * @note 内部栈缓冲上限 96 行，超出时退化为直接贪心写入 `lines`
 */
int cui__text_wrap(cui_ctx *ui, cui_font font, float size, const char *text, int len, float width,
                   cui_text_layout_line *lines, int max_lines) {
#ifdef CUI_TEXT_SHAPING
    if (cui__text_needs_shaping(ui, text, len)) {
        font = cui__resolve_font(ui, font);
        if (font < 0) return 0;
        cui_direction direction = ui->text_direction ? ui->text_direction : ui->direction;
        int requested = direction == CUI_DIRECTION_RTL ? 1 : direction == CUI_DIRECTION_LTR ? 0 : -1;
        cui_shaped_paragraph *p = cui__paragraph(ui, text, len, requested);
        if (p && p->wrap_lines && p->wrap_font == font && p->wrap_size == size && p->wrap_width == width) {
            if (lines && max_lines > 0)
                memcpy(lines, p->wrap_lines, (size_t)CUI_MIN(max_lines, p->wrap_count) * sizeof *lines);
            return p->wrap_count;
        }
        const char *saved = ui->text_paragraph;
        int saved_len = ui->text_paragraph_len;
        ui->text_paragraph = text; ui->text_paragraph_len = len;
        int n = 0, start = 0;
        for (;;) {
            int end = start, best = start, next = start;
            float best_width = 0;
            while (end < len && text[end] != '\n') {
                while (end < len && text[end] != ' ' && text[end] != '\t' && text[end] != '\n') end++;
                float w = cui__shape_run(ui, font, size, text + start, end - start, false, false, 0, 0, (cui_color){0}, 1e30f);
                if (w > width + 0.01f && best > start) break;
                best = end; best_width = w;
                next = end;
                while (next < len && (text[next] == ' ' || text[next] == '\t')) next++;
                if (next == len || text[next] == '\n') break;
                end = next;
            }
            if (lines && n < max_lines) lines[n] = (cui_text_layout_line){start, best, best_width};
            n++;
            if (next == len) break;
            start = next;
            if (text[start] == '\n') start++;
        }
        ui->text_paragraph = saved; ui->text_paragraph_len = saved_len;
        /* 保留已完成的断行结果，下一帧无需重新测量折行候选。 */
        if (lines && n <= max_lines) {
            p = cui__paragraph(ui, text, len, requested);
            cui_text_layout_line *copy = p ? cui__alloc(ui, (size_t)n * sizeof *copy) : NULL;
            if (copy) {
                memcpy(copy, lines, (size_t)n * sizeof *copy);
                cui__free(ui, p->wrap_lines); p->wrap_lines = copy;
                p->wrap_count = n; p->wrap_font = font; p->wrap_size = size; p->wrap_width = width;
            }
        }
        return n;
    }
#endif
    enum { CAP = 96 };
    cui_text_layout_line tmp[CAP];
    int n = cui__text_wrap_greedy(ui, font, size, text, len, width, tmp, CAP);
    bool orphan = false;
    if (n >= 2 && n <= CAP) {
        const cui_text_layout_line *a = &tmp[n - 2], *b = &tmp[n - 1];
        bool same_paragraph = true;
        for (int i = a->end; i < b->start; i++) if (text[i] == '\n') { same_paragraph = false; break; }
        orphan = same_paragraph && b->end > b->start && !cui__span_has_space(text, b->start, b->end) && cui__span_spaces(text, a->start, a->end) >= 2;
    }
    /* 标题均衡各行：在保持行数不变的前提下取最窄宽度，使标题断成均匀的两半，而
     * 不是一整行加一个残行 */
    if (size >= 20 && n >= 2 && n <= 4) {
        bool para = true;
        for (int i = 0; i < len; i++) if (text[i] == '\n') { para = false; break; }
        if (para) {
            cui_text_layout_line alt[CAP];
            float lo = width * 0.5f, hi = width, best = width;
            for (int k = 0; k < 9; k++) {
                float mid = (lo + hi) * 0.5f;
                if (cui__text_wrap_greedy(ui, font, size, text, len, mid, alt, CAP) == n) { best = mid; hi = mid; }
                else lo = mid;
            }
            if (best < width) {
                int m = cui__text_wrap_greedy(ui, font, size, text, len, best + 0.5f, alt, CAP);
                if (m == n) {
                    if (lines) for (int i = 0; i < m && i < max_lines; i++) lines[i] = alt[i];
                    return m;
                }
            }
        }
    }
    if (orphan) {
        cui_text_layout_line alt[CAP];
        for (int k = 1; k <= 10; k++) {
            float w = width * (1.0f - 0.03f * (float)k);
            int m = cui__text_wrap_greedy(ui, font, size, text, len, w, alt, CAP);
            if (m != n) break;   /* 会多出一行：保留原值 */
            if (cui__span_has_space(text, alt[m - 1].start, alt[m - 1].end)) {
                if (lines) for (int i = 0; i < m && i < max_lines; i++) lines[i] = alt[i];
                return m;
            }
        }
    }
    if (lines) for (int i = 0; i < n && i < max_lines && i < CAP; i++) lines[i] = tmp[i];
    if (n > CAP && lines) return cui__text_wrap_greedy(ui, font, size, text, len, width, lines, max_lines);
    return n;
}

/**
 * @brief 求不折行时的最小宽度，即最宽不可断单元的宽度。
 *
 * 以空格、制表符、换行为分隔切词；CJK 等宽字符每个码点都是独立可断单元
 * （与折行算法在任意宽字符边界可断一致），否则一整句无空格的中文会被当成
 * 一个超长"单词"，把对话框等容器顶出边界、提示文本不折行。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @param text UTF-8 文本，可为 NULL
 * @param len 字节数
 * @return 最宽不可断单元宽度，逻辑点；全为空白时为 0
 */
float cui__text_min_width(cui_ctx *ui, cui_font font, float size, const char *text, int len) {
    font = cui__resolve_font(ui, font);
    if (!text || len <= 0) return 0;
    float best = 0;
    int chunk = 0;
    int i = 0;
    while (i < len) {
        uint32_t cp = 0;
        int step = cui__utf8_decode(text + i, len - i, &cp);
        if (step <= 0) step = 1;
        bool white = cp == ' ' || cp == '\n' || cp == '\t';
        bool wide = cui__text_cells(cp) > 1;
        if (white || wide) {
            if (i > chunk) {
                float w = cui__text_width_raw(ui, font, size, text + chunk, i - chunk, false);
                if (w > best) best = w;
            }
            if (wide) {
                float w = cui__text_width_raw(ui, font, size, text + i, step, false);
                if (w > best) best = w;
            }
            chunk = i + step;
        }
        i += step;
    }
    if (len > chunk) {
        float w = cui__text_width_raw(ui, font, size, text + chunk, len - chunk, false);
        if (w > best) best = w;
    }
    return best;
}

#ifdef CUI_TEXT_SHAPING
/* 跨帧保留 shaped 文本的固有宽度（preferred/minimum），键为段落内容+font+size+tabular。
 * 段落缓存随字体加载/角色/回退变化整体清空（cui__shape_cache_clear），故失效语义沿用现有机制。 */
void cui__text_intrinsics(cui_ctx *ui, cui_font font, float size, const char *text, int len,
                           bool tabular, float *preferred, float *minimum) {
    int resolved = cui__resolve_font(ui, font);
    cui_direction direction = ui->text_direction ? ui->text_direction : ui->direction;
    int requested = direction == CUI_DIRECTION_RTL ? 1 : direction == CUI_DIRECTION_LTR ? 0 : -1;
    cui_shaped_paragraph *p = cui__paragraph(ui, text, len, requested);
    if (p && p->metrics_valid && p->metrics_font == resolved && p->metrics_size == size && p->metrics_tabular == tabular) {
        *preferred = p->preferred; *minimum = p->minimum; return;
    }
    const char *saved = ui->text_paragraph;
    int saved_len = ui->text_paragraph_len;
    ui->text_paragraph = text; ui->text_paragraph_len = len;
    *preferred = cui__text_width_raw(ui, resolved, size, text, len, tabular);
    *minimum = cui__text_min_width(ui, font, size, text, len);
    ui->text_paragraph = saved; ui->text_paragraph_len = saved_len;
    p = cui__paragraph(ui, text, len, requested);
    if (p) {
        p->metrics_valid = true; p->metrics_font = resolved; p->metrics_size = size; p->metrics_tabular = tabular;
        p->preferred = *preferred; p->minimum = *minimum;
    }
}
#endif

/* ---- 图集 ---- */

static uint8_t cui__gamma_lut[256];
static bool cui__gamma_ready;

/**
 * @brief 图集长宽翻倍，并把旧内容按行拷到新缓冲左上角。
 *
 * 新区域清零、旧缓冲释放。UV 在绘制时按当前尺寸现算，已缓存字形无需
 * 改写坐标；整张新图集标脏，随后全量上传。
 *
 * @param ui 上下文，`atlas_w`/`atlas_h` 各乘 2，不可为 NULL
 * @note 不检查 `CUI_ATLAS_MAX`，上限判断在 `cui__atlas_pack` 内
 */
static void cui__atlas_grow(cui_ctx *ui) {
    int nw = ui->atlas_w * 2, nh = ui->atlas_h * 2;
    uint8_t *na = cui__alloc(ui, (size_t)nw * (size_t)nh * CUI_ATLAS_BPP);
    memset(na, 0, (size_t)nw * (size_t)nh * CUI_ATLAS_BPP);
    for (int y = 0; y < ui->atlas_h; y++) memcpy(na + (size_t)y * (size_t)nw * CUI_ATLAS_BPP, ui->atlas + (size_t)y * (size_t)ui->atlas_w * CUI_ATLAS_BPP, (size_t)ui->atlas_w * CUI_ATLAS_BPP);
    cui__free(ui, ui->atlas);
    ui->atlas = na;
    /* 字形 UV 在绘制时按图集尺寸计算，因此已缓存的字形始终有效 */
    ui->atlas_w = nw; ui->atlas_h = nh;
    ui->atlas_dirty = true;
    ui->dirty_x0 = 0; ui->dirty_y0 = 0; ui->dirty_x1 = nw; ui->dirty_y1 = nh;
}

/**
 * @brief 按层架法在字形图集里分配矩形并回填左上角。
 *
 * 矩形间留 1 像素间隔；本行放不下就换行，纵向放不下就扩容；两者都
 * 触到 `CUI_ATLAS_MAX` 时失败。
 *
 * @param ui 上下文，维护 `pack_x`/`pack_y`/`pack_row_h`
 * @param w 请求宽度，像素
 * @param h 请求高度，像素
 * @param ox 输出左上角 x，像素，不可为 NULL
 * @param oy 输出左上角 y，像素，不可为 NULL
 * @return 成功 true；单字形超过图集上限时 false 且不改动游标
 */
static bool cui__atlas_pack(cui_ctx *ui, int w, int h, int *ox, int *oy) {
    /* 超大单字形不能塞入有限图集，禁止写越界。 */
    if (w + 2 > CUI_ATLAS_MAX || h + 2 > CUI_ATLAS_MAX) return false;
    for (;;) {
        if (ui->pack_x + w + 1 > ui->atlas_w) { ui->pack_x = 1; ui->pack_y += ui->pack_row_h + 1; ui->pack_row_h = 0; }
        if (ui->pack_x + w + 1 > ui->atlas_w) {   /* 比整行还宽：扩容，否则会溢出到行末之外 */
            if (ui->atlas_w >= CUI_ATLAS_MAX) return false;
            cui__atlas_grow(ui);
            continue;
        }
        if (ui->pack_y + h + 1 <= ui->atlas_h) break;
        if (ui->atlas_w >= CUI_ATLAS_MAX) return false;
        cui__atlas_grow(ui);
    }
    *ox = ui->pack_x; *oy = ui->pack_y;
    ui->pack_x += w + 1;
    if (h > ui->pack_row_h) ui->pack_row_h = h;
    return true;
}

/**
 * @brief 取字形缓存，未命中就栅格化并写入图集。
 *
 * 键由字形 ID、字体、量化字号（像素乘 4）与亚像素相位组成，散列到
 * 4096 个桶；命中时刷新 `stamp` 供图集收缩判断存活。字号量化到 1/4
 * 像素，`subpx` 取 0..2 对应 1/3 像素的水平偏移。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 内部字体索引
 * @param gi 字体内的字形索引
 * @param px_size 栅格化像素尺寸，已含 `ui->scale`
 * @param subpx 亚像素相位，期望 0..2
 * @return 字形记录，借用；下次 `glyphs` 增长前有效；放不下返回 NULL
 * @note 分配失败时置 `atlas_reset_pending`，由帧首整表重建
 */
static cui_glyph *cui__glyph_get(cui_ctx *ui, cui_font font, int gi, float px_size, int subpx) {
    uint16_t sq = (uint16_t)CUI_MIN(65535.0f, px_size * 4.0f + 0.5f);
    uint32_t key[3] = { (uint32_t)gi, (uint32_t)font | ((uint32_t)sq << 16), (uint32_t)subpx };
    uint32_t h = cui__hash(key, sizeof key, 77) & 4095;
    for (int i = ui->glyph_buckets[h]; i >= 0; i = ui->glyphs[i].next) {
        cui_glyph *g = &ui->glyphs[i];
        if (g->key_cp == (uint32_t)gi && g->font == font && g->size_q == sq && g->subpx == subpx) { g->stamp = (uint32_t)ui->frame; return g; }
    }
    if (!cui__gamma_ready) {
        for (int i = 0; i < 256; i++) cui__gamma_lut[i] = (uint8_t)(powf(i / 255.0f, 0.82f) * 255.0f + 0.5f);
        cui__gamma_ready = true;
    }
    cui_font_data *fd = &ui->fonts[font];
    float shift = subpx / 3.0f;
#ifndef CUI_WIN_TEXT
    float scale = 0;
#endif
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    unsigned char *dw_bits = NULL;
#ifdef CUI_WIN_TEXT
    if (fd->dw) {
        int dw_w, dw_h;
        dw_bits = (fd->is_icon ? cui_dw_icon_bitmap : cui_dw_bitmap)(fd->dw, gi, sq / 4.0f, shift, &x0, &y0, &dw_w, &dw_h);
        x1 = x0 + dw_w; y1 = y0 + dw_h;
    }
#else
    {
        scale = stbtt_ScaleForMappingEmToPixels(&fd->info, sq / 4.0f);
        stbtt_GetGlyphBitmapBoxSubpixel(&fd->info, gi, scale, scale, shift, 0, &x0, &y0, &x1, &y1);
    }
#endif
    int w = x1 - x0, hgt = y1 - y0;
    if (w > CUI_ATLAS_MAX - 2 || hgt > CUI_ATLAS_MAX - 2) return NULL;   /* 永远放不下，因此也不重置图集 */
    int ax = 0, ay = 0;
    if (w > 0 && hgt > 0) {
        if (!cui__atlas_pack(ui, w, hgt, &ax, &ay)) {
#ifdef CUI_WIN_TEXT
            cui_dw_free_bitmap(dw_bits);
#endif
            ui->atlas_reset_pending = true; return NULL;
        }
        uint8_t *dst = ui->atlas + ((size_t)ay * (size_t)ui->atlas_w + (size_t)ax) * CUI_ATLAS_BPP;
#ifdef CUI_WIN_TEXT
        /* RGB 为独立覆盖率，A 存灰度后备；不是预乘颜色纹理。 */
        for (int y=0;y<hgt;++y) for (int x=0;x<w;++x) {
            size_t i=(size_t)y*w+x;
            uint8_t *out=dst+((size_t)y*ui->atlas_w+x)*4;
            out[0]=dw_bits[i*3]; out[1]=dw_bits[i*3+1]; out[2]=dw_bits[i*3+2];
            out[3]=(uint8_t)(((unsigned)out[0]+out[1]+out[2])/3);
            /* 图标是图形：使用相同灰度通道，避免给 Lucide 边缘染色。 */
            if (fd->is_icon) out[0]=out[1]=out[2]=out[3];
        }
        cui_dw_free_bitmap(dw_bits);
#else
        (void)dw_bits;
        stbtt_MakeGlyphBitmapSubpixel(&fd->info, dst, w, hgt, ui->atlas_w, scale, scale, shift, 0, gi);
        if (!fd->is_icon) for (int y = 0; y < hgt; ++y) for (int x = 0; x < w; ++x) {
            uint8_t *p = dst + (size_t)y * ui->atlas_w + x;
            *p = cui__gamma_lut[*p];
        }
#endif
        if (!ui->atlas_dirty) { ui->dirty_x0 = ax; ui->dirty_y0 = ay; ui->dirty_x1 = ax + w; ui->dirty_y1 = ay + hgt; }
        else {
            ui->dirty_x0 = CUI_MIN(ui->dirty_x0, ax); ui->dirty_y0 = CUI_MIN(ui->dirty_y0, ay);
            ui->dirty_x1 = CUI_MAX(ui->dirty_x1, ax + w); ui->dirty_y1 = CUI_MAX(ui->dirty_y1, ay + hgt);
        }
        ui->atlas_dirty = true;
    }
    CUI__GROW(ui, ui->glyphs, ui->glyph_count, ui->glyph_cap, 1);
    cui_glyph *g = &ui->glyphs[ui->glyph_count];
    g->key_cp = (uint32_t)gi; g->font = (uint16_t)font; g->size_q = sq; g->subpx = (uint8_t)subpx; g->stamp = (uint32_t)ui->frame;
    g->x0 = (int16_t)x0; g->y0 = (int16_t)y0; g->w = (uint16_t)CUI_MAX(w, 0); g->h = (uint16_t)CUI_MAX(hgt, 0);
    g->ax = (uint16_t)ax; g->ay = (uint16_t)ay;
    g->next = ui->glyph_buckets[h];
    ui->glyph_buckets[h] = ui->glyph_count;
    return &ui->glyphs[ui->glyph_count++];
}

/* 图集填满时会扩容，而那些不再显示的字号（缩放之后、显示比例改变之后、页面已关
 * 闭）的字形会让它一直保持很大。每隔几秒，在绘制任何内容之前，把最近五秒内绘制
 * 过的字形迁入它们填充不超过一半的最小图集，其余丢弃；若再出现则重新绘制。 */
#define CUI__ATLAS_KEEP 300   /* 帧 */
typedef struct { uint16_t h; int i; } cui__glyph_ord;

/**
 * @brief `qsort` 比较器：先按字形高度降序，再按原索引升序。
 *
 * 高度优先让层架浪费更少，索引作次级键保证结果可复现。
 *
 * @param a 指向 `cui__glyph_ord` 元素
 * @param b 指向 `cui__glyph_ord` 元素
 * @return 负数、零或正数，符合 `qsort` 约定
 */
static int cui__glyph_ord_cmp(const void *a, const void *b) {
    const cui__glyph_ord *x = a, *y = b;
    return x->h != y->h ? (int)y->h - (int)x->h : x->i - y->i;
}

/**
 * @brief 把活跃字形迁入刚好够用的最小图集并丢弃陈旧条目。
 *
 * 只保留最近 `CUI__ATLAS_KEEP` 帧出现过的字形；按面积推目标边长，且不
 * 小于最宽字形加 2。搬迁后重建哈希桶与层架游标，整图标脏；任一次分配
 * 失败就原样返回，不破坏旧图集。
 *
 * @param ui 上下文，不可为 NULL
 * @note 必须在帧首、尚未绘制任何字形时调用，否则坐标与旧图集错位
 */
static void cui__atlas_compact(cui_ctx *ui) {
    uint32_t now = (uint32_t)ui->frame;
    size_t area = 0;
    int live = 0, maxw = 0;
    for (int i = 0; i < ui->glyph_count; i++) {
        cui_glyph *g = &ui->glyphs[i];
        if (now - g->stamp > CUI__ATLAS_KEEP) continue;
        area += (size_t)(g->w + 1) * (size_t)(g->h + 1);
        if (g->w > maxw) maxw = g->w;
        live++;
    }
    int nw = ui->atlas_w;
    while (nw > CUI_ATLAS_MIN && area * 2 <= (size_t)(nw / 2) * (size_t)(nw / 2)) nw /= 2;
    while (nw < maxw + 2) nw *= 2;   /* 保留的最宽字形必须能放进一行 */
    if (nw >= ui->atlas_w) return;
    cui__glyph_ord *ord = cui__alloc(ui, sizeof *ord * (size_t)CUI_MAX(live, 1));
    cui_glyph *ng = cui__alloc(ui, sizeof *ng * (size_t)CUI_MAX(live, 1));
    uint8_t *na = cui__alloc(ui, (size_t)nw * (size_t)nw * CUI_ATLAS_BPP);
    if (!ord || !ng || !na) { cui__free(ui, ord); cui__free(ui, ng); cui__free(ui, na); return; }
    int n = 0;
    for (int i = 0; i < ui->glyph_count; i++)
        if (now - ui->glyphs[i].stamp <= CUI__ATLAS_KEEP) ord[n++] = (cui__glyph_ord){ ui->glyphs[i].h, i };
    qsort(ord, (size_t)n, sizeof *ord, cui__glyph_ord_cmp);   /* 先高后低：层架浪费更少 */
    memset(na, 0, (size_t)nw * (size_t)nw * CUI_ATLAS_BPP);
    int px = 1, py = 1, row = 0;
    for (int k = 0; k < n; k++) {
        cui_glyph g = ui->glyphs[ord[k].i];
        if (g.w > 0 && g.h > 0) {
            if (px + g.w + 1 > nw) { px = 1; py += row + 1; row = 0; }
            if (py + g.h + 1 > nw) { cui__free(ui, ord); cui__free(ui, ng); cui__free(ui, na); return; }   /* 最终还是放不下 */
            for (int y = 0; y < g.h; y++)
                memcpy(na + ((size_t)(py + y) * (size_t)nw + (size_t)px) * CUI_ATLAS_BPP, ui->atlas + ((size_t)(g.ay + y) * (size_t)ui->atlas_w + g.ax) * CUI_ATLAS_BPP, g.w * CUI_ATLAS_BPP);
            g.ax = (uint16_t)px; g.ay = (uint16_t)py;
            px += g.w + 1;
            if (g.h > row) row = g.h;
        }
        ng[k] = g;
    }
    cui__free(ui, ord);
    cui__free(ui, ui->glyphs);
    cui__free(ui, ui->atlas);
    ui->glyphs = ng; ui->glyph_count = n; ui->glyph_cap = CUI_MAX(n, 1);
    ui->atlas = na; ui->atlas_w = ui->atlas_h = nw;
    ui->pack_x = px; ui->pack_y = py; ui->pack_row_h = row;
    for (int i = 0; i < 4096; i++) ui->glyph_buckets[i] = -1;
    for (int i = 0; i < n; i++) {
        cui_glyph *g = &ui->glyphs[i];
        uint32_t key[3] = { g->key_cp, (uint32_t)g->font | ((uint32_t)g->size_q << 16), (uint32_t)g->subpx };
        uint32_t h = cui__hash(key, sizeof key, 77) & 4095;
        g->next = ui->glyph_buckets[h];
        ui->glyph_buckets[h] = i;
    }
    ui->atlas_dirty = true;
    ui->dirty_x0 = 0; ui->dirty_y0 = 0; ui->dirty_x1 = nw; ui->dirty_y1 = nw;
}

/**
 * @brief 帧首维护图集：按需收缩，或执行挂起的整表重建。
 *
 * 距上次检查超过 `CUI__ATLAS_KEEP` 帧、且图集已大于初始尺寸时才尝试
 * 收缩；若上一帧分配失败置了 `atlas_reset_pending`，则清空图集与字形
 * 表并重置层架游标。
 *
 * @param ui 上下文，不可为 NULL
 * @note 必须在本帧所有文本绘制之前调用，否则会抹掉刚写入的字形
 */
void cui__fonts_begin_frame(cui_ctx *ui) {
    if (!ui->atlas_reset_pending && ui->atlas_w > CUI_ATLAS_MIN && ui->frame - ui->atlas_check_frame >= CUI__ATLAS_KEEP) {
        ui->atlas_check_frame = ui->frame;
        cui__atlas_compact(ui);
    }
    if (!ui->atlas_reset_pending) return;
    ui->atlas_reset_pending = false;
    ui->glyph_count = 0;
    for (int i = 0; i < 4096; i++) ui->glyph_buckets[i] = -1;
    memset(ui->atlas, 0, (size_t)ui->atlas_w * (size_t)ui->atlas_h * CUI_ATLAS_BPP);
    ui->pack_x = 1; ui->pack_y = 1; ui->pack_row_h = 0;
    ui->atlas_dirty = true;
    ui->dirty_x0 = 0; ui->dirty_y0 = 0; ui->dirty_x1 = ui->atlas_w; ui->dirty_y1 = ui->atlas_h;
    ui->settle_frames = CUI_MAX(ui->settle_frames, 1);
}

/**
 * @brief 把图集脏区同步到 GPU 纹理。
 *
 * 尺寸变化时销毁旧纹理重建；首次创建即整表上传并清脏标记；此后只传
 * 脏矩形。渲染器未提供 `texture_create` 时直接返回。
 *
 * @param ui 上下文，不可为 NULL
 * @note 需在绘制批次提交前调用，同一帧内可能因扩容重建纹理
 */
void cui__fonts_upload(cui_ctx *ui) {
    cui_renderer_iface *r = &ui->renderer;
    if (!r->texture_create) return;
    if (ui->atlas_tex && (ui->atlas_tex_w != ui->atlas_w || ui->atlas_tex_h != ui->atlas_h)) {
        if (r->texture_destroy) r->texture_destroy(r->user, ui->atlas_tex);
        ui->atlas_tex = 0;
    }
    if (!ui->atlas_tex) {
        ui->atlas_tex = r->texture_create(r->user, ui->atlas_w, ui->atlas_h, CUI_ATLAS_FORMAT, ui->atlas);
        ui->atlas_tex_w = ui->atlas_w; ui->atlas_tex_h = ui->atlas_h;
        ui->atlas_dirty = false;
        return;
    }
    if (ui->atlas_dirty && r->texture_update) {
        int x0 = ui->dirty_x0, y0 = ui->dirty_y0;
        int w = ui->dirty_x1 - x0, h = ui->dirty_y1 - y0;
        if (w > 0 && h > 0)
            r->texture_update(r->user, ui->atlas_tex, x0, y0, w, h, ui->atlas + ((size_t)y0 * (size_t)ui->atlas_w + (size_t)x0) * CUI_ATLAS_BPP, ui->atlas_w * CUI_ATLAS_BPP);
    }
    ui->atlas_dirty = false;
}

#ifdef CUI_TEXT_SHAPING

/**
 * @brief 把码点映射为 OpenType 四字节文字标签。
 *
 * 返回阿拉伯、希伯来、拉丁之一的打包标签；无法识别时返回 0，表示沿用
 * 前一段的文字，避免把一个词切成多段整形。
 *
 * @param cp Unicode 码点
 * @return 打包的四字节标签，或 0
 * @note 仅 `CUI_TEXT_SHAPING` 构建存在；支持其他文字需扩展映射
 */
static uint32_t cui__shape_script(uint32_t cp) {
    if ((cp >= 0x600 && cp <= 0x8ff) || (cp >= 0xfb50 && cp <= 0xfdff) ||
        (cp >= 0xfe70 && cp <= 0xfeff)) return 0x61726162;
    if ((cp >= 0x590 && cp <= 0x5ff) || (cp >= 0xfb1d && cp <= 0xfb4f)) return 0x68656272;
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
        (cp >= 0xc0 && cp <= 0x2af)) return 0x6c61746e;
    return 0;
}

/**
 * @brief 整形并绘制（或仅测量）一段文本，结果按段落缓存。
 *
 * 把请求区间扩到其所在逻辑行，命中 `shape_cache` 的行缓存就直接绘制；
 * 否则按 UBA 重排并按文字分段送入 `cui__shape`，字形表挂到段落链，
 * 累计 128 行后整体失效。绘制按 `ui->scale` 换像素，做 1/3 像素定位。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 内部字体索引（已解析）
 * @param size 字号，逻辑点
 * @param text UTF-8 文本，可为段落内部的指针
 * @param len 字节数
 * @param tabular 数字是否按等宽格排版
 * @param draw true 则同时提交四边形，false 只测量
 * @param x 文本起点 x，逻辑点
 * @param y 行顶 y，逻辑点，基线由 ascent 推出
 * @param color 颜色；`a` 为 0 时跳过该字形
 * @param max_x 裁剪右界，逻辑点
 * @return 该行整形后的总宽度，逻辑点；分配失败为 0
 * @note 依赖 `ui->text_paragraph` 给出段落边界，调用方需设置后还原
 */
static float cui__shape_run(cui_ctx *ui, cui_font font, float size, const char *text, int len,
                             bool tabular, bool draw, float x, float y, cui_color color, float max_x) {
    cui_font_data *base = &ui->fonts[font];
    const char *paragraph = text;
    int plen = len, line_start = 0;
    if (ui->text_paragraph && (uintptr_t)text >= (uintptr_t)ui->text_paragraph &&
        (uintptr_t)text + len <= (uintptr_t)ui->text_paragraph + ui->text_paragraph_len) {
        paragraph = ui->text_paragraph; plen = ui->text_paragraph_len;
        line_start = (int)(text - paragraph);
        int ps = line_start, pe = line_start + len;
        while (ps > 0 && paragraph[ps - 1] != '\n') ps--;
        while (pe < plen && paragraph[pe] != '\n') pe++;
        paragraph += ps; plen = pe - ps; line_start -= ps;
    }
    cui_direction direction = ui->text_direction ? ui->text_direction : ui->direction;
    int requested = direction == CUI_DIRECTION_RTL ? 1 : direction == CUI_DIRECTION_LTR ? 0 : -1;
    cui_shaped_paragraph *p = cui__paragraph(ui, paragraph, plen, requested);
    if (!p) return 0;
    cui_shaped_line *cached = p->lines;
    while (cached && !(cached->start == line_start && cached->end == line_start + len &&
        cached->font == font && cached->size == size && cached->tabular == tabular)) cached = cached->next;
    if (cached) goto paint;
    if (p->line_count == 128) cui__shape_lines_free(ui, p);
    cached = cui__alloc(ui, sizeof *cached);
    if (!cached) return 0;
    *cached = (cui_shaped_line){0};
    cached->start = line_start; cached->end = line_start + len;
    cached->font = font; cached->size = size; cached->tabular = tabular;
    cui_bidi_char *chars = p->chars;
    int *offsets = p->offsets;
    int first_char = 0, count = 0;
    while (first_char < p->count && offsets[first_char] < line_start) first_char++;
    while (first_char + count < p->count && offsets[first_char + count] < line_start + len) count++;
    int *order = cui__alloc(ui, ((size_t)count + 1) * sizeof *order);
    uint8_t *levels = cui__alloc(ui, (size_t)count + 1);
    if (!order || !levels) { cui__free(ui, order); cui__free(ui, levels); cui__free(ui, cached); return 0; }
    cui__bidi_line(chars, first_char, count, p->base, order, levels);
    text = paragraph;
    typedef cui_shaped_glyph shaped_glyph;
    typedef struct { int first, count; float width; } shaped_span;
    shaped_glyph *glyphs = NULL;
    shaped_span *spans = NULL;
    int glyph_count = 0, glyph_cap = 0, span_count = 0, span_cap = 0;
    float pen = 0;
    int result_cap = 0;
    for (int b = 0; b < count;) {
        int first = order[b], last = first;
        bool rtl = (levels[first - first_char] & 1) != 0;
        int step = rtl ? -1 : 1;
        b++;
        while (b < count && levels[order[b] - first_char] == levels[first - first_char] && order[b] == last + step)
            last = order[b++];
        int run_first = CUI_MIN(first, last), run_last = CUI_MAX(first, last) + 1;
        glyph_count = span_count = 0;
        for (int si = run_first; si < run_last;) {
            uint32_t tag = 0;
            int se = si;
            for (; se < run_last; se++) {
                uint32_t next = cui__shape_script(chars[se].cp);
                if (tag && next && tag != next) break;
                if (next) tag = next;
            }
            if (!tag) tag = 0x6c61746e; /* latn */
            int start = offsets[si], end = offsets[se];
            si = se;
            while (start < end) {
                uint32_t cp;
                cui_font gf; int gi;
                cui__utf8_decode(text + start, end - start, &cp);
                cui__find_glyph(ui, font, cp, &gf, &gi);
                int cap = (end - start) * 4 + 16, input_count = 0, at = start;
                cui_shape_glyph *input = cui__alloc(ui, (size_t)cap * sizeof *input);
                if (!input) break;
                while (at < end) {
                    int bytes = cui__utf8_decode(text + at, end - at, &cp);
                    cui_font cf; int cg;
                    cui__find_glyph(ui, font, cp, &cf, &cg);
                    bool control = cp >= 0x200b && cp <= 0x200f;
                    if (input_count && !control && cf != gf) break;
                    uint32_t mirror = cui__bidi_mirror(cp, rtl);
                    input[input_count++] = (cui_shape_glyph){ mirror ? mirror : cp, 0, at, 0, 0, 0, 0, 0, 0 };
                    at += bytes;
                }
                input_count = cui__shape(&ui->fonts[gf].shaped, input, input_count, cap, tag, rtl, tabular);
                CUI__GROW(ui, spans, span_count, span_cap, 1);
                shaped_span *span = &spans[span_count++];
                *span = (shaped_span){ glyph_count, 0, 0 };
                float em = size / ui->fonts[gf].upem;
                for (int k = 0; k < input_count; k++) {
                    cui_shape_glyph *g = &input[k];
                    CUI__GROW(ui, glyphs, glyph_count, glyph_cap, 1);
                    glyphs[glyph_count++] = (shaped_glyph){ gf, g->id, g->cluster,
                        span->width + g->x * em, g->y * em };
                    span->width += g->advance * em;
                    span->count++;
                }
                cui__free(ui, input);
                start = at;
            }
        }
        /* 文字/字体区间是逻辑顺序；由 UBA 对方向文本段排序。 */
        for (int i = 0; i < span_count; i++) {
            shaped_span *span = &spans[rtl ? span_count - 1 - i : i];
            for (int j = 0; j < span->count; j++) {
                CUI__GROW(ui, cached->glyphs, cached->count, result_cap, 1);
                cui_shaped_glyph g = glyphs[span->first + j];
                g.x += pen; g.start -= line_start;
                cached->glyphs[cached->count++] = g;
            }
            pen += span->width;
        }
    }
    cui__free(ui, glyphs);
    cui__free(ui, spans);
    cui__free(ui, order); cui__free(ui, levels);
    cached->width = pen; cached->next = p->lines; p->lines = cached; p->line_count++;
paint:
    if (draw) {
        float scale = ui->scale;
        float baseline = roundf((y + cui__font_ascent(ui, font + CUI__USER_FONT_BASE, size)) * scale);
        for (int j = 0; j < cached->count; j++) {
            cui_shaped_glyph *sg = &cached->glyphs[j];
            float gx = sg->x;
            if (!sg->id || x + gx > max_x) continue;
            float px = (x + gx) * scale, fl = floorf(px);
            int subpx = CUI_MIN(2, (int)((px - fl) * 3));
            float gy = baseline - sg->y * scale;
            cui_color gc = color;
            if (ui->text_fx) {
                float dy = 0;
                gc = ui->text_fx(ui, ui->text_fx_data, ui->text_fx_base + sg->start,
                    x + gx, ui->text_fx_line_y, &dy, color);
                gy += roundf(dy * scale);
            }
            cui_glyph *g = cui__glyph_get(ui, sg->font, sg->id, size * scale, subpx);
            if (g && g->w && gc.a) {
                float iw = 1.0f / ui->atlas_w, ih = 1.0f / ui->atlas_h;
                float qx = fl + g->x0, qy = gy + g->y0;
                cui__draw_glyph_quad(ui, qx, qy, qx + g->w, qy + g->h,
                    g->ax * iw, g->ay * ih, (g->ax + g->w) * iw, (g->ay + g->h) * ih, gc);
            }
        }
    }
    return cached->width;
}
#endif

/* ---- 绘制 ---- */

/**
 * @brief 非整形路径的逐字形绘制，含亚像素定位与图标居中。
 *
 * 文字基线由 `cui__font_ascent` 推出后一次取整，所有字形共用同一整数基线，
 * 避免逐字抖动；回退字形（汉字、符号）与主字体落在**同一条基线**上，不做
 * 任何下沉补偿。水平按 1/3 像素量化相位取图集变体；图标一律按 DirectWrite
 * 的字形设计框中心定位：整段图标对自身行框中心，行内图标对同行文字的光学
 * 中心，因此图标与文字共享同一套度量，不随字号和文案漂移。DW 掩码标记为
 * `CUI_SHADE_WIN_TEXT` 以防重复 gamma。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID，内部解析
 * @param size 字号，逻辑点
 * @param x 文本起点 x，逻辑点
 * @param y 行顶 y，逻辑点
 * @param color 颜色，可为主题索引，先经 `cui_color_of`
 * @param text UTF-8 文本，NULL 或 `len <= 0` 时直接返回
 * @param len 字节数
 * @param tabular 数字是否等宽排版
 * @param max_x 裁剪右界，逻辑点
 * @note 需要整形时转交 `cui__shape_run`；空格、换行、制表不出字形
 */
static void cui__draw_run(cui_ctx *ui, cui_font font, float size, float x, float y, cui_color color,
                          const char *text, int len, bool tabular, float max_x) {
    font = cui__resolve_font(ui, font);
    if (font < 0 || !text || len <= 0) return;
    color = cui_color_of(ui, color);
    if (color.a == 0) return;
#ifdef CUI_TEXT_SHAPING
    if (cui__text_needs_shaping(ui, text, len)) {
        cui__shape_run(ui, font, size, text, len, tabular, true, x, y, color, max_x);
        return;
    }
#endif
    float s = ui->scale;
    cui_font_data *base = &ui->fonts[font];
    /* 基线：将字体框在行框内居中（此处行框 = size * 1.0；
     * 调用方传入字体框顶部） */
    float baseline = y + cui__font_ascent(ui, font + CUI__USER_FONT_BASE, size);
    if (base->is_icon) baseline = y + size;
    float by_px = roundf(baseline * s);
    float inv_w = 1.0f / (float)ui->atlas_w, inv_h = 1.0f / (float)ui->atlas_h;
    cui__glyph_iter it;
    cui__iter_init(&it, ui, font, size, text, len, tabular);
    while (cui__iter_next(&it)) {
        if (it.gx + x > max_x) break;
        if (it.cp == ' ' || it.cp == '\n' || it.cp == '\t' || !it.gi) continue;
        float gs_px = it.gsize * s;
        float pen = (x + it.gx + it.center_off) * s;
        float fl = floorf(pen);
        int subpx = (int)((pen - fl) * 3.0f);
        if (subpx > 2) subpx = 2;
        float gy = by_px;
        cui_font_data *gfd = &ui->fonts[it.gfont];
        /* 图标字体是按整数网格设计的（codicon 就是 16×16）：亚像素相位会把
         * 1 像素宽的笔画摊到相邻像素上，16px 的 "Aa" 于是发灰、发毛，看起来
         * "画得不对"。强制相位 0，笔画才落在整像素上，与原始 codicon 一致。 */
        if (gfd->is_icon) subpx = 0;
        /* 回退字形不再做任何下沉：与主字体共用 DirectWrite 给出的同一基线。
         * 横向混排的"汉字偏上"是字体的设计差异，不是错位；补偿它会让同一行
         * 的字随内容上下浮动，也会让回退字体表现得不像"内嵌"。 */
        if (gs_px < 1) continue;
        cui_color gc = color;
        float fx_dy = 0;
        if (ui->text_fx) {
            float dy = 0;
            gc = ui->text_fx(ui, ui->text_fx_data, ui->text_fx_base + it.start, x + it.gx, ui->text_fx_line_y, &dy, color);
            if (gc.a == 0) continue;
            fx_dy = roundf(dy * s);
        }
        cui_glyph *g = cui__glyph_get(ui, it.gfont, it.gi, gs_px, subpx);
        if (!g || !g->w || !g->h) continue;
        /* 图标与正文一样，只按 DirectWrite 的设计度量定位：中心取自字形
         * 设计框（`cui__glyph_center_above`），不再读栅格化后的位图盒
         * （`g->h` / `g->y0`）。位图盒随字号取整、hinting、亚像素相位变化，
         * 同一个图标在 12px 与 13px 下会差零点几像素，正是"图标时高时低、
         * 和文字对不齐"的来源；设计框只由字体决定，跨字号恒定。
         *
         * 目标中心分两种情况：
         *   整段图标 → 自身行框中心；
         *   行内图标 → 同行文字的光学中心（与文字共用同一套基线类型），
         *              这样图标与文字是"同一条线"，不是各自算各自的中心。 */
        if (gfd->is_icon) {
            float center;
            if (base->is_icon) {
                center = (y + size * 0.5f) * s;
            } else {
                float half;
#if defined(CUI_WIN_TEXT) && CUI_WIN_TEXT_AUTO_CENTER
                /* 与所在节点共用锚点：节点由行容器指定（同一排共用一条基线），
                 * 缺省时才按这一串文字自己判定。 */
                half = cui__baseline_half(ui, font + CUI__USER_FONT_BASE, size,
                                          ui->text_baseline ? (cui_baseline)(ui->text_baseline - 1)
                                                            : cui__text_baseline_auto(text, len));
#else
                half = cui__font_cap_height(ui, font + CUI__USER_FONT_BASE, size) * 0.5f;
#endif
                center = (baseline - half) * s;
            }
            /* 中心在基线上方 above 处（y 轴向下），所以墨迹顶 = 目标中心 + above。
             *
             * 两处细节都不能省：
             *   1. 用 `gs_px`（实际栅格化尺寸）而不是 `size * s`：正文里混入的
             *      图标会被放大 1.15 倍，用请求字号算设计中心会少算 15% 的高度，
             *      图标随之整体偏上。
             *   2. `+ 0.5f`：位图原点落在像素的**上边界**，而"中心"指像素中心，
             *      两者差半个像素。不加这一项，所有图标会统一偏高 0.5 像素——
             *      单个看不出来，与文字并排时就是"图标总是压着上沿"。 */
            gy = roundf(center + cui__glyph_center_above(ui, it.gfont, it.gi) * gs_px + 0.5f);
        }
        gy += fx_dy;   /* 文字效果（描边/阴影副本）的位移放在最后，不覆盖上面的居中 */
        float qx0 = fl + g->x0, qy0 = gy + g->y0;
#ifdef CUI_WIN_TEXT
        int first_vertex = ui->dl.vtx_count;
#endif
        cui__draw_glyph_quad(ui, qx0, qy0, qx0 + g->w, qy0 + g->h,
                             g->ax * inv_w, g->ay * inv_h, (g->ax + g->w) * inv_w, (g->ay + g->h) * inv_h, gc);
#ifdef CUI_WIN_TEXT
        /* 区分原始 DW 掩码与已经校正的 stb/图标，避免双重 gamma。
         * 被裁剪时没有新顶点，循环为空，不会误改前一个图元。 */
        if (gfd->dw && !gfd->is_icon) for (int v=first_vertex; v<ui->dl.vtx_count; ++v)
            ui->dl.vtx[v].mode = CUI_SHADE_WIN_TEXT;
#endif
    }
}

/**
 * @brief 绘制一整行文本，不做省略号截断。
 *
 * 裁剪右界设为无穷，等价于不裁剪。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @param x 起点 x，逻辑点
 * @param y 行顶 y，逻辑点
 * @param color 颜色
 * @param text UTF-8 文本，可为 NULL
 * @param len 字节数；负数按 `strlen`
 * @param tabular 数字是否等宽排版
 */
void cui__draw_text_line(cui_ctx *ui, cui_font font, float size, float x, float y, cui_color color,
                         const char *text, int len, bool tabular) {
    if (len < 0 && text) len = (int)strlen(text);
    cui__draw_run(ui, font, size, x, y, color, text, len, tabular, 1e30f);
}

/**
 * @brief 超宽时截断并补省略号，RTL 时省略号放左侧。
 *
 * 宽度按逻辑点比较并留 `0.5f` 容差。先量省略号宽度，再逐字找最长可放
 * 下的前缀并回退行尾空格；画省略号期间临时清空 `text_fx`，使它不带描
 * 边或阴影等文本效果。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID
 * @param size 字号，逻辑点
 * @param x 起点 x，逻辑点
 * @param y 行顶 y，逻辑点
 * @param max_w 可用宽度，逻辑点；连省略号都放不下时整段不画
 * @param color 颜色
 * @param text UTF-8 文本，可为 NULL
 * @param len 字节数；负数按 `strlen`
 * @param tabular 数字是否等宽排版
 */
void cui__draw_text_ellipsis(cui_ctx *ui, cui_font font, float size, float x, float y, float max_w,
                             cui_color color, const char *text, int len, bool tabular) {
    if (len < 0 && text) len = (int)strlen(text);
    float w = cui__text_width(ui, font, size, text, len, tabular);
    if (w <= max_w + 0.5f) { cui__draw_run(ui, font, size, x, y, color, text, len, tabular, 1e30f); return; }
    const char *ell = "\xe2\x80\xa6";
    float ew = cui__text_width(ui, font, size, ell, 3, false);
    float avail = max_w - ew;
    if (avail <= 0) return;
    /* 找出能放下的最长前缀 */
    cui_font rf = cui__resolve_font(ui, font);
    cui__glyph_iter it;
    cui__iter_init(&it, ui, rf, size, text, len, tabular);
    int cut = 0;
    float cut_w = 0;
    while (cui__iter_next(&it)) {
        if (it.x > avail) break;
        cut = it.end;
        cut_w = it.x;
    }
    while (cut > 0 && text[cut - 1] == ' ') { cut--; cut_w = cui__text_width(ui, font, size, text, cut, tabular); }
    /* 从右到左的文本在左侧结束，因此省略号放在那里 */
    bool rtl = false;
#ifdef CUI_TEXT_SHAPING
    for (int at = 0; at < len;) {
        uint32_t cp;
        at += cui__utf8_decode(text + at, len - at, &cp);
        int dir = cui__bidi_strong_direction(cp);
        if (dir >= 0) { rtl = dir == 1; break; }
    }
#endif
    cui__draw_run(ui, font, size, rtl ? x + ew : x, y, color, text, cut, tabular, 1e30f);
    cui__text_fx_fn fx = ui->text_fx;
    ui->text_fx = NULL;   /* 省略号不属于文本内容 */
    cui__draw_run(ui, font, size, rtl ? x : x + cut_w, y, color, ell, 3, false, 1e30f);
    ui->text_fx = fx;
}

/**
 * @brief 公开接口：在 `pos` 处绘制单行文本。
 *
 * @param ui 上下文，不可为 NULL
 * @param font 公开字体 ID，可为角色常量或用户字体
 * @param size 字号，逻辑点
 * @param pos 左上角，逻辑点；`y` 是行顶而非基线
 * @param color 颜色
 * @param text UTF-8 文本，可为 NULL
 * @param len 字节数；负数按 `strlen`
 */
void cui_draw_text(cui_ctx *ui, cui_font font, float size, cui_vec2 pos, cui_color color, const char *text, int len) {
    cui__draw_text_line(ui, font, size, pos.x, pos.y, color, text, len, false);
}

/**
 * @brief 在矩形内居中绘制一个图标字形。
 *
 * 按 `size` 求左上角，横纵各取剩余空间的一半作为偏移。
 *
 * @param ui 上下文，不可为 NULL
 * @param icon UTF-8 图标串（Lucide 私用区码点），NULL 直接返回
 * @param r 目标矩形，逻辑点
 * @param size 图标边长，逻辑点
 * @param color 颜色
 * @note 固定使用 `CUI_FONT_ICONS` 角色，与正文字体回退无关
 */
void cui_draw_icon(cui_ctx *ui, const char *icon, cui_rect r, float size, cui_color color) {
    if (!icon) return;
    float x = r.x + (r.w - size) * 0.5f, y = r.y + (r.h - size) * 0.5f;
    cui__draw_text_line(ui, CUI_FONT_ICONS, size, x, y, color, icon, (int)strlen(icon), false);
}
