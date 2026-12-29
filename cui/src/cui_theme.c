/* 设计变量、明暗主题、强调色与 OKLab 色彩运算。
 *
 * 这些取值遵循一套平静、以中性色为主的调色板：一个强调色谨慎使用，状态色仅用于
 * 状态，细线边框，柔和的分层阴影仅用于浮动图层。 */
#include "cui_internal.h"

/* ---- 色彩运算 ---- */

/**
 * @brief 把 sRGB 非线性编码分量转换为线性光分量。
 *
 * 按 IEC 61966-2-1 的分段曲线去伽马，是 OKLab 运算前的必要步骤。
 * 输入不做钳制，超出 0..1 时幂运算结果可能大于 1，由调用方保证范围。
 *
 * @param c sRGB 分量 0..1，通常为 `uint8_t` 通道除以 255，可为 0 与 1
 * @return 线性光分量 0..1，输入越界时可能略超 1
 */
static float cui__srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }

/**
 * @brief 把线性光分量编码回 sRGB，并钳制到 0..1。
 *
 * 与正向转换互为逆运算；先钳制是关键，OKLab 逆变换常产出负值或
 * 大于 1 的线性光，不钳制会在转 `uint8_t` 时回绕成刺眼色块。
 *
 * @param c 线性光分量，进入时先由 `cui__clampf` 收敛到 0..1
 * @return sRGB 编码值 0..1，可直接乘 255 加 0.5 取整
 */
static float cui__linear_to_srgb(float c) {
    c = cui__clampf(c, 0, 1);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
}

typedef struct { float L, a, b; } cui__lab;

/**
 * @brief 把 8 位 sRGB 颜色转到 OKLab 直角坐标。
 *
 * 先经 `cui__srgb_to_linear` 去伽马，再用 Ottosson 的 LMS 矩阵与
 * 立方根得到感知均匀的 L/a/b；alpha 通道完全不参与运算。
 *
 * @param c 输入颜色，r/g/b 按 8 位 sRGB 解释，a 被忽略
 * @return `cui__lab`，L 为 0..1 感知亮度，a/b 为红绿与黄蓝对立轴
 * @note 纯函数无副作用；往返 `cui__from_oklab` 后误差仅来自 8 位量化
 */
static cui__lab cui__to_oklab(cui_color c) {
    float r = cui__srgb_to_linear(c.r / 255.0f), g = cui__srgb_to_linear(c.g / 255.0f), b = cui__srgb_to_linear(c.b / 255.0f);
    float l = 0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b;
    float m = 0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b;
    float s = 0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b;
    l = cbrtf(l); m = cbrtf(m); s = cbrtf(s);
    cui__lab o = {
        0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
        1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
        0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s,
    };
    return o;
}

/**
 * @brief 把 OKLab 坐标转回 8 位 sRGB，并写入指定不透明度。
 *
 * 逆矩阵加三次方还原线性光，各通道映射超出 sRGB 色域时由
 * `cui__linear_to_srgb` 钳制，表现为静默降彩度而非颜色反转。
 *
 * @param o OKLab 坐标，L 通常 0..1，a/b 约 -0.4..0.4，超出色域由钳制处理
 * @param alpha 不透明度 0..1，先钳制再四舍五入到 0..255
 * @return 8 位 sRGB 颜色，四个通道均保证落在合法区间
 */
static cui_color cui__from_oklab(cui__lab o, float alpha) {
    float l = o.L + 0.3963377774f * o.a + 0.2158037573f * o.b;
    float m = o.L - 0.1055613458f * o.a - 0.0638541728f * o.b;
    float s = o.L - 0.0894841775f * o.a - 1.2914855480f * o.b;
    l = l * l * l; m = m * m * m; s = s * s * s;
    float r = 4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s;
    float g = -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s;
    float b = -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s;
    cui_color c = {
        (uint8_t)(cui__linear_to_srgb(r) * 255.0f + 0.5f),
        (uint8_t)(cui__linear_to_srgb(g) * 255.0f + 0.5f),
        (uint8_t)(cui__linear_to_srgb(b) * 255.0f + 0.5f),
        (uint8_t)(cui__clampf(alpha, 0, 1) * 255.0f + 0.5f),
    };
    return c;
}

/**
 * @brief 用 OKLCH 极坐标直接构造颜色。
 *
 * 把色相角换算成直角坐标后交给 `cui__from_oklab`。构建调色板时应
 * 优先用它而非十六进制常量：固定 L 与 C 只改 h，明度才会真的对齐。
 *
 * @param l 感知亮度 0..1，0 为黑、1 为白
 * @param c 彩度 0..0.37 左右，0 得中性灰，0.1..0.2 是本库的克制区间
 * @param h 色相角，单位为度，0 偏红、约 250 偏蓝，任意实数均可，自动回绕
 * @param alpha 不透明度 0..1
 * @return 8 位 sRGB 颜色；超出色域的部分被钳制，色相可能轻微偏移
 */
cui_color cui_oklch(float l, float c, float h, float alpha) {
    float hr = h * CUI_PI / 180.0f;
    cui__lab o = { l, c * cosf(hr), c * sinf(hr) };
    return cui__from_oklab(o, alpha);
}

/**
 * @brief 在 OKLab 中按预乘 alpha 插值两种颜色。
 *
 * t 先钳制到 0..1，取端点时原样返回以避免往返量化误差；中间值按
 * 预乘权重混合，语义接近 CSS 的 `color-mix`，半透明色不会朝透明黑
 * 塌陷。两侧全透明时直接返回全透明黑，避免除零。
 *
 * @param a 起点颜色，t 为 0 时原样返回（含其 alpha）
 * @param b 终点颜色，t 为 1 时原样返回
 * @param t 混合比例 0..1，越界被钳制
 * @return 混合结果，alpha 亦按 t 线性插值
 */
cui_color cui_mix(cui_color a, cui_color b, float t) {
    t = cui__clampf(t, 0, 1);
    if (t <= 0) return a;
    if (t >= 1) return b;
    float aa = a.a / 255.0f, ba = b.a / 255.0f;
    cui__lab la = cui__to_oklab(a), lb = cui__to_oklab(b);
    float alpha = aa + (ba - aa) * t;
    cui__lab o;
    if (alpha <= 0.0001f) return cui__rgba(0, 0, 0, 0);
    /* 预乘插值，类似 CSS 的 color-mix */
    o.L = (la.L * aa * (1 - t) + lb.L * ba * t) / alpha;
    o.a = (la.a * aa * (1 - t) + lb.a * ba * t) / alpha;
    o.b = (la.b * aa * (1 - t) + lb.b * ba * t) / alpha;
    return cui__from_oklab(o, alpha);
}

/**
 * @brief 按 WCAG 2.x 计算相对亮度。
 *
 * 各通道先去伽马，再以 0.2126/0.7152/0.0722 加权。alpha 不参与，
 * 因此背景必须不透明，否则据此算出的对比度没有意义。
 *
 * @param c 输入颜色，仅用 r/g/b，按 8 位 sRGB 解释
 * @return 相对亮度 0..1，可代入 (亮+0.05)/(暗+0.05) 得到对比度
 */
static float cui__rel_lum(cui_color c) {
    return 0.2126f * cui__srgb_to_linear(c.r / 255.0f) + 0.7152f * cui__srgb_to_linear(c.g / 255.0f) + 0.0722f * cui__srgb_to_linear(c.b / 255.0f);
}

/**
 * @brief 沿 OKLab 亮度推前景色，直到满足指定对比度。
 *
 * 以 bg 相对亮度 0.18 为界决定变暗还是变亮：每轮推进 0.025 L 并把
 * 彩度乘 0.97，最多 24 轮。彩度同步收缩是为了深色底上不出现刺眼的
 * 高饱和文本，色相基本保持。极端底色下可能达不到 ratio，此时返回
 * 尽力而为的结果，调用方不应假设契约必然成立。
 *
 * @param fg 期望的前景色，色相被保留，alpha 随每次重建原样带回
 * @param bg 背景色，须不透明，其亮度决定调整方向
 * @param ratio 目标 WCAG 对比度，正文常用 4.5，大字或图标用 3.0
 * @return 调整后的前景色，永远不会返回失败值
 * @note 纯函数，结果不回写调用方；只在主题构建期用，不进每帧热路径
 */
cui_color cui__legible(cui_color fg, cui_color bg, float ratio) {
    float lb = cui__rel_lum(bg);
    bool darken = lb > 0.18f;
    cui__lab o = cui__to_oklab(fg);
    for (int k = 0; k < 24; k++) {
        float lf = cui__rel_lum(fg);
        float cr = (CUI_MAX(lf, lb) + 0.05f) / (CUI_MIN(lf, lb) + 0.05f);
        if (cr >= ratio) break;
        o.L = cui__clampf(o.L + (darken ? -0.025f : 0.025f), 0, 1);
        o.a *= 0.97f; o.b *= 0.97f;
        fg = cui__from_oklab(o, fg.a / 255.0f);
    }
    return fg;
}

/**
 * @brief 固定 OKLab 亮度并缩放彩度，得到同色相的深浅色。
 *
 * 亮度是被直接覆盖而非偏移，所以由同一强调色派生的一族颜色明度
 * 完全可控；常用于 hover/pressed 层或淡化的背景块。
 *
 * @param c 基准颜色，色相由 a/b 方向隐式保留，alpha 沿用原值
 * @param L 目标感知亮度 0..1，直接替换原亮度
 * @param chroma_mul 彩度倍数，1 保持、0.5 变柔和、0 得纯灰
 * @return 新的 8 位 sRGB 颜色，alpha 与原色一致
 */
cui_color cui__shade(cui_color c, float L, float chroma_mul) {
    cui__lab o = cui__to_oklab(c);
    o.L = L; o.a *= chroma_mul; o.b *= chroma_mul;
    return cui__from_oklab(o, c.a / 255.0f);
}

/**
 * @brief 按倍数缩放颜色自身的不透明度。
 *
 * 在原 alpha 上做乘法并四舍五入，用于由前景色派生出 hover 或
 * active 叠加层；r/g/b 不动，因此色相与感知亮度都不变。
 *
 * @param c 输入颜色，读取其 a 作为基数
 * @param m 缩放倍数，通常 0..1；大于 1 时因 255 上限而截断
 * @return 仅 a 被修改的副本，输入按值传入不被影响
 */
cui_color cui_alpha(cui_color c, float m) {
    c.a = (uint8_t)cui__clampf(c.a * m + 0.5f, 0, 255);
    return c;
}

/**
 * @brief 由 0xRRGGBB 整数与 alpha 组装颜色。
 *
 * 用于把强调色表里的紧凑常量展开成 `cui_color`，表里省掉 alpha
 * 是因为它常随模式变化，由调用方单独给出。
 *
 * @param rgb 24 位整数，按 `0xRRGGBB` 解释，高于 24 位的部分被丢弃
 * @param a 不透明度 0..255，是 8 位值而非 0..1
 * @return 组装好的 `cui_color`
 */
static cui_color cui__hexa(uint32_t rgb, uint8_t a) { cui_color c = { (uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, a }; return c; }

/**
 * @brief 生成指定 OKLab 亮度的中性灰。
 *
 * 彩度与色相都取 0，故同一 L 在浅色与深色下视觉等亮，这正是
 * 浅色 0.915 边框与深色 0.29 边框能对应起来的原因。
 *
 * @param l 感知亮度 0..1，0 为黑、1 为纯白
 * @return 不透明的 8 位 sRGB 灰，四个通道满足 r=g=b
 */
static cui_color cui__gray(float l) { return cui_oklch(l, 0, 0, 1); }

/* ---- 强调色 ---- */

typedef struct {
    const char *name;
    uint32_t accent, strong; uint8_t subtle_a; uint32_t fg;        /* 浅色 */
    uint32_t d_accent, d_strong; uint8_t d_subtle_a; uint32_t d_fg; /* 深色 */
    uint32_t control_on, control_glyph, d_control_on, d_control_glyph;
} cui__accent_def;

static const cui__accent_def cui__accents[CUI_ACCENT_COUNT] = {
    { "neutral", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { "violet", 0x7747ff, 0x5528ce, 0x21, 0xffffff, 0xa78bff, 0xc7b7ff, 0x38, 0x15102b, 0x7747ff, 0xffffff, 0x8a66ff, 0xffffff },
    { "blue",   0x0562ef, 0x074db7, 0x1f, 0xffffff, 0x6ba3ff, 0xa4c7ff, 0x38, 0x0b1526, 0x0562ef, 0xffffff, 0x3b82f6, 0xffffff },
    { "green",  0x00864b, 0x006c36, 0x21, 0xffffff, 0x53dca6, 0x93efd0, 0x33, 0x102016, 0x00864b, 0xffffff, 0x1fae78, 0xffffff },
    { "amber",  0xf3ad20, 0x9c6300, 0x29, 0x20190d, 0xffcb62, 0xffe0a1, 0x33, 0x20190d, 0xeda11a, 0x2a1c03, 0xe8a52a, 0x241803 },
    { "orange", 0xc25300, 0xa43d00, 0x21, 0xffffff, 0xffad5e, 0xffd0a0, 0x33, 0x17130f, 0xc25300, 0xffffff, 0xef873a, 0xffffff },
    { "coral",  0xd1403a, 0xb12926, 0x24, 0xffffff, 0xff9386, 0xffc1ba, 0x33, 0x21110f, 0xd1403a, 0xffffff, 0xec6a60, 0xffffff },
    { "rose",   0xd23286, 0xb2186e, 0x24, 0xffffff, 0xff8bc5, 0xffc0df, 0x33, 0x250f1b, 0xd23286, 0xffffff, 0xe457a0, 0xffffff },
};

/**
 * @brief 取强调色的英文标识名。
 *
 * 名字指向静态表里的字面量，生命周期同程序，可直接存指针或交给
 * UI 显示，无需复制。
 *
 * @param a 强调色枚举，越界值按 `CUI_ACCENT_NEUTRAL` 处理
 * @return 小写常量字符串，如 `violet`；非法输入返回 `neutral`
 */
const char *cui_accent_name(cui_accent a) { return (a >= 0 && a < CUI_ACCENT_COUNT) ? cui__accents[a].name : "neutral"; }

/**
 * @brief 按模式与强调色生成一整张令牌表。
 *
 * 先整体清零，再按浅色或深色分支填 `colors[]` 与七个 `tone_*`，
 * 再填与模式无关的圆角、字号与阴影；强调色越界时回退到中性。序列
 * 调色板按强调色色相轮转，使第一个序列最贴近强调色；危险色恒用
 * 独立红而非色相色调，以便一眼读作警告。
 *
 * @param t 输出主题，会被 memset 后整体覆盖，不可为 `NULL`
 * @param mode 明暗模式，仅 `CUI_THEME_DARK` 走深色分支
 * @param accent 强调色，越界值按 `CUI_ACCENT_NEUTRAL` 处理
 * @note 写出的即终态、不含动画；插值由 `cui__theme_update` 在帧间完成
 */
void cui__theme_build(cui_theme *t, cui_theme_mode mode, cui_accent accent) {
    memset(t, 0, sizeof *t);
    bool dark = mode == CUI_THEME_DARK;
    cui_color *c = t->colors;
    if ((int)accent < 0 || accent >= CUI_ACCENT_COUNT) accent = CUI_ACCENT_NEUTRAL;

    if (!dark) {
        c[CUI_TOKEN_BACKGROUND] = cui__gray(1.0f);
        c[CUI_TOKEN_SURFACE] = cui__gray(1.0f);
        c[CUI_TOKEN_SURFACE_RAISED] = cui__gray(1.0f);
        c[CUI_TOKEN_SURFACE_MUTED] = cui__gray(0.978f);
        c[CUI_TOKEN_CHROME] = cui__gray(244.0f / 255.0f);   /* #F4F4F4：标题栏/标签条比白背景暗一点 */
        c[CUI_TOKEN_FOREGROUND] = cui__gray(0.15f);
        c[CUI_TOKEN_TEXT_SECONDARY] = cui__gray(0.46f);
        c[CUI_TOKEN_TEXT_MUTED] = cui__gray(0.565f);
        c[CUI_TOKEN_BORDER] = cui__gray(0.915f);
        c[CUI_TOKEN_BORDER_SUBTLE] = cui__gray(0.955f);
        c[CUI_TOKEN_BORDER_STRONG] = cui__gray(0.665f);
        c[CUI_TOKEN_CONTROL_ON] = cui__gray(0.23f);
        c[CUI_TOKEN_CONTROL_GLYPH] = cui__gray(1.0f);
        c[CUI_TOKEN_CONTROL_TRACK] = cui__gray(0.895f);
        c[CUI_TOKEN_CONTROL_TRACK_HOVER] = cui__gray(0.86f);
        c[CUI_TOKEN_CONTROL_THUMB] = cui__gray(1.0f);
        c[CUI_TOKEN_CONTROL_THUMB_ON] = cui__gray(1.0f);
        t->tone_teal = cui_oklch(0.50f, 0.095f, 182, 1);
        t->tone_sky = cui_oklch(0.51f, 0.11f, 240, 1);
        t->tone_orchid = cui_oklch(0.52f, 0.17f, 322, 1);
        t->tone_violet = cui_oklch(0.51f, 0.16f, 290, 1);
        t->tone_rose = cui_oklch(0.53f, 0.18f, 10, 1);
        t->tone_amber = cui_oklch(0.55f, 0.12f, 68, 1);
        t->tone_green = cui_oklch(0.50f, 0.12f, 162, 1);
        c[CUI_TOKEN_SCRIM] = cui__rgba(10, 10, 12, 82);
    } else {
        c[CUI_TOKEN_BACKGROUND] = cui__gray(0.18f);
        c[CUI_TOKEN_SURFACE] = cui__gray(0.21f);
        c[CUI_TOKEN_SURFACE_RAISED] = cui__gray(0.24f);
        c[CUI_TOKEN_SURFACE_MUTED] = cui__gray(0.26f);
        c[CUI_TOKEN_CHROME] = cui__gray(0.18f);   /* 暗色与 BACKGROUND 同值，保持原有暗色观感 */
        c[CUI_TOKEN_FOREGROUND] = cui__gray(0.96f);
        c[CUI_TOKEN_TEXT_SECONDARY] = cui__gray(0.77f);
        c[CUI_TOKEN_TEXT_MUTED] = cui__gray(0.64f);
        c[CUI_TOKEN_BORDER] = cui__gray(0.29f);
        c[CUI_TOKEN_BORDER_SUBTLE] = cui__gray(0.25f);
        c[CUI_TOKEN_BORDER_STRONG] = cui__gray(0.515f);
        c[CUI_TOKEN_CONTROL_ON] = cui__gray(0.93f);
        c[CUI_TOKEN_CONTROL_GLYPH] = cui__gray(0.19f);
        c[CUI_TOKEN_CONTROL_TRACK] = cui__gray(0.33f);
        c[CUI_TOKEN_CONTROL_TRACK_HOVER] = cui__gray(0.37f);
        c[CUI_TOKEN_CONTROL_THUMB] = cui__gray(0.97f);
        c[CUI_TOKEN_CONTROL_THUMB_ON] = cui__gray(0.19f);
        t->tone_teal = cui_oklch(0.79f, 0.13f, 182, 1);
        t->tone_sky = cui_oklch(0.79f, 0.095f, 236, 1);
        t->tone_orchid = cui_oklch(0.76f, 0.15f, 322, 1);
        t->tone_violet = cui_oklch(0.74f, 0.125f, 290, 1);
        t->tone_rose = cui_oklch(0.71f, 0.155f, 8, 1);
        t->tone_amber = cui_oklch(0.83f, 0.12f, 78, 1);
        t->tone_green = cui_oklch(0.79f, 0.14f, 162, 1);
        c[CUI_TOKEN_SCRIM] = cui__rgba(0, 0, 0, 140);
    }
    c[CUI_TOKEN_SUCCESS] = t->tone_green;
    c[CUI_TOKEN_WARNING] = t->tone_amber;
    /* danger 有自己的一套红色，而非玫瑰色标签色调：它必须一眼就读作警告 */
    c[CUI_TOKEN_DANGER] = dark ? cui_oklch(0.70f, 0.16f, 24, 1) : cui_oklch(0.55f, 0.19f, 27, 1);
    c[CUI_TOKEN_INFO] = t->tone_sky;
    c[CUI_TOKEN_HOVER] = cui_alpha(c[CUI_TOKEN_FOREGROUND], 0.05f);
    c[CUI_TOKEN_ACTIVE] = cui_alpha(c[CUI_TOKEN_FOREGROUND], 0.075f);

    const cui__accent_def *a = &cui__accents[accent];
    float series_l = dark ? 0.73f : 0.58f;
    float series_h = 250;
    if (accent == CUI_ACCENT_NEUTRAL) {
        c[CUI_TOKEN_ACCENT] = cui__gray(dark ? 0.80f : 0.33f);
        c[CUI_TOKEN_ACCENT_STRONG] = cui__gray(dark ? 0.91f : 0.24f);
        c[CUI_TOKEN_ACCENT_SUBTLE] = cui_oklch(dark ? 0.80f : 0.33f, 0, 0, dark ? 0.13f : 0.10f);
        c[CUI_TOKEN_ACCENT_FOREGROUND] = c[CUI_TOKEN_BACKGROUND];
    } else {
        c[CUI_TOKEN_ACCENT] = cui__hexa(dark ? a->d_accent : a->accent, 255);
        c[CUI_TOKEN_ACCENT_STRONG] = cui__hexa(dark ? a->d_strong : a->strong, 255);
        c[CUI_TOKEN_ACCENT_SUBTLE] = cui__hexa(a->accent, dark ? a->d_subtle_a : a->subtle_a);
        c[CUI_TOKEN_ACCENT_FOREGROUND] = cui__hexa(dark ? a->d_fg : a->fg, 255);
        c[CUI_TOKEN_CONTROL_ON] = cui__hexa(dark ? a->d_control_on : a->control_on, 255);
        c[CUI_TOKEN_CONTROL_GLYPH] = cui__hexa(dark ? a->d_control_glyph : a->control_glyph, 255);
        c[CUI_TOKEN_CONTROL_THUMB_ON] = cui__hexa(0xffffff, 255);
        /* 序列从强调色色相开始 */
        cui__lab lab = cui__to_oklab(c[CUI_TOKEN_ACCENT]);
        series_h = atan2f(lab.b, lab.a) * 180.0f / CUI_PI;
    }
    c[CUI_TOKEN_FOCUS_RING] = cui_mix(c[CUI_TOKEN_ACCENT], c[CUI_TOKEN_BACKGROUND], dark ? 0.35f : 0.45f);
    if (accent == CUI_ACCENT_NEUTRAL) c[CUI_TOKEN_FOCUS_RING] = cui_oklch(series_l, 0.15f, 250, 0.9f);

    /* 序列调色板：蓝、橙、青、紫、黄、品红。该顺序使每个相邻色（首尾之间也是）
     * 在色盲条件下仍可区分，因此任何轮转都安全。它经过轮转，使第一个序列最接近
     * 强调色色相。同一模式下每种颜色共享一个亮度与大致一个彩度（浅色 OKLCH L
     * 0.56、C 0.14；深色 L 0.74、C 0.115），因此没有哪个序列会压过其他序列或界
     * 面其余部分；仅凭色相即可区分。浅色色阶在白底上保持 4.2:1 或更高。 */
    static const uint32_t sp[2][6] = { { 0x2a76c3, 0xb55422, 0x008d5f, 0x6e65c2, 0x9f6800, 0xaf4d80 },
                                       { 0x73aff1, 0xe7936c, 0x5ac299, 0xa3a0f1, 0xd1a24f, 0xe18cb5 } };
    static const float sh[6] = { 252, 45, 163, 285, 77, 350 };
    int first = 0;
    if (accent != CUI_ACCENT_NEUTRAL) {
        float best = 1e9f;
        for (int i = 0; i < 6; i++) {
            float d = fabsf(fmodf(sh[i] - series_h + 540.0f, 360.0f) - 180.0f);
            if (d < best) { best = d; first = i; }
        }
    }
    for (int i = 0; i < 6; i++) {
        uint32_t v = sp[dark][(first + i) % 6];
        c[CUI_TOKEN_SERIES_1 + i] = cui__rgba((uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v, 255);
    }

    /* 单一尺度，同心嵌套：菜单项（8）位于其面板（14）内侧 6；控件是柔和矩形，而
     * 非胶囊形 */
    t->radius_control = 10;
    t->radius_panel = 14;
    t->radius_surface = 18;
    t->control_sm = 30;
    t->control_md = 36;
    t->control_lg = 44;
    t->text_xs = 11;
    t->text_sm = 12;
    t->text_body = 13;
    t->text_lg = 15;
    t->heading[0] = 36; t->heading[1] = 28; t->heading[2] = 22; t->heading[3] = 17;

    if (!dark) {
        t->shadow_resting[0] = (cui_shadow){ 1, 2, 0, 0.035f };
        t->shadow_raised[0] = (cui_shadow){ 6, 18, 0, 0.065f };
        t->shadow_raised[1] = (cui_shadow){ 1, 3, 0, 0.035f };
        /* 紧凑清晰而非大片朦胧：一个贴合的接触阴影，加一个两侧收窄的短投影 */
        t->shadow_floating[0] = (cui_shadow){ 12, 32, -4, 0.12f };
        t->shadow_floating[1] = (cui_shadow){ 1, 3, 0, 0.06f };
    } else {
        t->shadow_resting[0] = (cui_shadow){ 1, 2, 0, 0.18f };
        t->shadow_raised[0] = (cui_shadow){ 8, 22, 0, 0.22f };
        t->shadow_floating[0] = (cui_shadow){ 14, 36, -4, 0.40f };
        t->shadow_floating[1] = (cui_shadow){ 1, 3, 0, 0.24f };
    }
    t->motion = 1;
    t->font_scale = 1;
}

/**
 * @brief 初始化上下文主题，并跳过首次过渡。
 *
 * 构建目标主题后同时写入 `theme` 与 `from_theme` 并把进度置 1，
 * 使启动首帧直接呈现终态，而不是从上一份调色板淡入。
 *
 * @param ui 上下文，其 `mode` 与 `accent` 字段会被覆盖
 * @param mode 初始明暗模式
 * @param accent 初始强调色
 * @note 仅在创建上下文时调用一次；此后改主题走 `cui__theme_retarget`
 */
void cui__theme_init(cui_ctx *ui, cui_theme_mode mode, cui_accent accent) {
    ui->mode = mode;
    ui->accent = accent;
    cui__theme_build(&ui->target_theme, mode, accent);
    ui->theme = ui->target_theme;
    ui->from_theme = ui->theme;
    ui->theme_t = 1;
}

/**
 * @brief 重建目标主题，并把过渡进度归零以启动动画。
 *
 * 先备份当前 `theme` 为 `from_theme` 充当插值起点，再按新参数重建
 * `target_theme`；随后从旧主题拷回 resting 阴影、三档圆角、motion
 * 与 `font_scale`——这些是用户自定义字段，换主题时不该被重置。
 *
 * @param ui 上下文，需已持有有效的 `mode` 与 `accent`
 * @note 结束时 `theme_t` 为 0；若动效被减弱，下一帧会直接跳到终态
 */
static void cui__theme_retarget(cui_ctx *ui) {
    cui_theme keep = ui->theme;
    ui->from_theme = ui->theme;
    cui__theme_build(&ui->target_theme, ui->mode, ui->accent);
    /* 保留用户对非颜色字段的自定义 */
    memcpy(ui->target_theme.shadow_resting, keep.shadow_resting, sizeof keep.shadow_resting);
    ui->target_theme.radius_control = keep.radius_control;
    ui->target_theme.radius_panel = keep.radius_panel;
    ui->target_theme.radius_surface = keep.radius_surface;
    ui->target_theme.motion = keep.motion;
    ui->target_theme.font_scale = keep.font_scale;
    ui->theme_t = 0;
}

/**
 * @brief 切换明暗模式，必要时启动平滑过渡。
 *
 * 与当前模式相同时直接返回，避免一次无意义的插值把 `theme_t`
 * 重置，导致正在进行的动画被打断。
 *
 * @param ui 上下文
 * @param mode 目标模式
 * @note 可在帧间任意时刻调用，实际重着色发生在下一帧的更新里
 */
void cui_set_theme(cui_ctx *ui, cui_theme_mode mode) {
    if (mode == ui->mode) return;
    ui->mode = mode;
    cui__theme_retarget(ui);
}

/**
 * @brief 读取当前请求的明暗模式。
 *
 * 返回的是目标模式而非插值中的模式，因此过渡期间调用也能立刻
 * 反映用户的意图。
 *
 * @param ui 上下文
 * @return 当前模式枚举
 */
cui_theme_mode cui_get_theme_mode(cui_ctx *ui) { return ui->mode; }

/**
 * @brief 切换强调色并触发过渡。
 *
 * 与当前值相同时不做事；切换只重建颜色，圆角、阴影等用户自定义
 * 字段由 `cui__theme_retarget` 保留。
 *
 * @param ui 上下文
 * @param accent 目标强调色，越界值在重建时回退为中性
 * @note 半透明强调色不会被接受，令牌表内统一置为不透明
 */
void cui_set_accent(cui_ctx *ui, cui_accent accent) {
    if (accent == ui->accent) return;
    ui->accent = accent;
    cui__theme_retarget(ui);
}

/**
 * @brief 读取当前强调色。
 *
 * @param ui 上下文
 * @return 强调色枚举，正常情况下落在 0..`CUI_ACCENT_COUNT`-1 之间
 */
cui_accent cui_get_accent(cui_ctx *ui) { return ui->accent; }

/**
 * @brief 取当前主题的可写指针，以便就地自定义。
 *
 * @param ui 上下文
 * @return 指向上下文内 `theme` 的指针，随上下文存活，不可 `free`
 * @note 只改非颜色字段（圆角、阴影、`font_scale`）才能跨重定向保留；
 *       改 `colors[]` 会在下次 `cui_set_theme`/`cui_set_accent` 时被覆盖
 */
cui_theme *cui_theme_get(cui_ctx *ui) { return &ui->theme; }

/**
 * @brief 开关减弱动效，并同步当前与目标主题的 motion。
 *
 * 同时改 `theme` 与 `target_theme`，否则切换瞬间正在进行的过渡会被
 * 拉长到新时长；过渡时长按 motion 缩放，置 0 即一帧内完成。
 *
 * @param ui 上下文
 * @param reduced 为真则 motion 取 0，为假恢复 1
 * @note 只影响主题过渡与按 motion 缩放的动画，不改变布局尺寸
 */
void cui_set_reduced_motion(cui_ctx *ui, bool reduced) {
    ui->reduced_motion = reduced;
    ui->theme.motion = reduced ? 0.0f : 1.0f;
    ui->target_theme.motion = ui->theme.motion;
}

/**
 * @brief 每帧推进主题过渡，混合令牌与色调颜色。
 *
 * 进度按 `step/dur` 累加，dur 为 0.32 秒乘 motion，再做三次缓出，
 * 最后逐项 `cui_mix`。阴影不做插值而直接取目标值：多层模糊插值既
 * 昂贵又没有可辨的视觉收益。进度未满时置 `animating` 让下一帧继续。
 *
 * @param ui 上下文，读 `step` 与 `motion`，就地写 `theme.colors[]`
 * @note 每帧调用一次且须早于渲染取色；已收敛时首行即返回，开销可忽略
 */
void cui__theme_update(cui_ctx *ui) {
    if (ui->theme_t >= 1) return;
    float dur = 0.32f * (ui->theme.motion > 0 ? ui->theme.motion : 0);
    ui->theme_t = dur > 0 ? CUI_MIN(1.0f, ui->theme_t + ui->step / dur) : 1.0f;
    float t = ui->theme_t;
    t = 1 - (1 - t) * (1 - t) * (1 - t);   /* 缓出 */
    for (int i = 0; i < CUI_TOKEN_COUNT; i++)
        ui->theme.colors[i] = cui_mix(ui->from_theme.colors[i], ui->target_theme.colors[i], t);
    cui_color *tf = &ui->from_theme.tone_sky, *tt = &ui->target_theme.tone_sky, *td = &ui->theme.tone_sky;
    for (int i = 0; i < 7; i++) td[i] = cui_mix(tf[i], tt[i], t);
    for (int i = 0; i < 2; i++) {
        ui->theme.shadow_resting[i] = ui->target_theme.shadow_resting[i];
        ui->theme.shadow_raised[i] = ui->target_theme.shadow_raised[i];
        ui->theme.shadow_floating[i] = ui->target_theme.shadow_floating[i];
    }
    if (ui->theme_t < 1) ui->animating = true;
}

/**
 * @brief 查表取得语义令牌对应的当前颜色。
 *
 * 返回的是过渡中的中间色，同一帧内多次调用结果一致，可直接用于
 * 绘制而不必缓存。
 *
 * @param ui 上下文
 * @param token 语义令牌，`CUI_TOKEN_NONE` 与越界值均视为无效
 * @return 对应颜色；令牌无效时返回全透明黑，使误用不可见而非崩溃
 */
cui_color cui_token_color(cui_ctx *ui, cui_token token) {
    if ((int)token <= 0 || token >= CUI_TOKEN_COUNT) return cui__rgba(0, 0, 0, 0);
    return ui->theme.colors[token];
}

/**
 * @brief 解析颜色：令牌编码则查表，否则原样返回。
 *
 * 令牌以 `a==0 && g==0xC5 && b==0x1D && r!=0` 编码，与真实颜色碰撞
 * 概率极低；因此所有接受 `cui_color` 的接口都能直接吃 `CUI_COLOR_*`
 * 宏，无需两套重载。
 *
 * @param ui 上下文，用于查表
 * @param c 原始颜色或令牌编码颜色
 * @return 解析后的实色；非令牌输入原样返回，保留其 alpha
 */
cui_color cui_color_of(cui_ctx *ui, cui_color c) {
    if (cui__is_token(c)) return cui_token_color(ui, (cui_token)c.r);
    return c;
}

/**
 * @brief 侧栏/底栏这类"框"的底色：背景向强调色偏 8%。
 *
 * 只此一处定义。`cui_sidenav` 的面板与宿主的底部状态栏都用它，两块在窗口左缘
 * 与下缘接起来就是同一个颜色；各写各的 8% 迟早会漂（改主题、改强调色时只改了
 * 一边），而它们本来就该是同一块底色。
 *
 * @param ui 上下文，用于取当前主题（含过渡中的中间色）
 * @return 该底的实色
 */
cui_color cui_surface_sidebar(cui_ctx *ui) {
    return cui_mix(CUI_C(ui, BACKGROUND), CUI_C(ui, ACCENT), 0.08f);
}

/**
 * @brief 把色调枚举映射为当前主题的具体颜色。
 *
 * 状态类色调走 `colors[]`（随明暗与强调色变化），标签类色调走
 * `tone_*`；`CUI_TONE_ROSE` 实际取 orchid 色调，因为纯玫瑰色在两种
 * 模式下对比度都不够稳。
 *
 * @param ui 上下文
 * @param tone 色调枚举，`CUI_TONE_NEUTRAL` 与未知值走默认分支
 * @return 具体颜色；默认返回 `CUI_TOKEN_TEXT_SECONDARY` 而非透明
 */
cui_color cui__tone_color(cui_ctx *ui, cui_tone tone) {
    cui_theme *t = &ui->theme;
    switch (tone) {
    case CUI_TONE_INFO: return t->tone_sky;
    case CUI_TONE_SUCCESS: return t->colors[CUI_TOKEN_SUCCESS];
    case CUI_TONE_WARNING: return t->colors[CUI_TOKEN_WARNING];
    case CUI_TONE_DANGER: return t->colors[CUI_TOKEN_DANGER];
    case CUI_TONE_VIOLET: return t->tone_violet;
    case CUI_TONE_TEAL: return t->tone_teal;
    case CUI_TONE_ROSE: return t->tone_orchid;
    case CUI_TONE_ACCENT: return t->colors[CUI_TOKEN_ACCENT];
    default: return t->colors[CUI_TOKEN_TEXT_SECONDARY];
    }
}
