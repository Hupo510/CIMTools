/* 上下文、内存、标识、状态、输入与帧循环。 */
#include "cui_internal.h"

#include <time.h>

/* ------------------------------------------------------------------------ */
/* 内存 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 默认分配器，直接转发 `malloc`。
 *
 * 宿主未在 `cui_ctx_desc.allocator` 中给出 `alloc` 时，
 * 由 `cui_create` 填入，使库不依赖外部分配器也能跑。
 * 失败返回 NULL，交由 `cui__alloc` 统一处理。
 *
 * @param size 请求字节数，可为 0
 * @param user 分配器上下文，此处未使用
 * @return 新块指针，失败为 NULL
 */
static void *cui__default_alloc(size_t size, void *user) { (void)user; return malloc(size); }

/**
 * @brief 默认重分配器，直接转发 `realloc`。
 *
 * 与 `cui__default_alloc` 配套，只在宿主未提供分配器
 * 时使用；`p` 为 NULL 时等价于一次新分配。
 *
 * @param p 原内存块，可为 NULL
 * @param size 新字节数，可为 0
 * @param user 分配器上下文，此处未使用
 * @return 新块指针；失败为 NULL 且原块仍有效
 */
static void *cui__default_realloc(void *p, size_t size, void *user) { (void)user; return realloc(p, size); }

/**
 * @brief 默认释放器，直接转发 `free`。
 *
 * 与上面两个默认函数构成完整的一套，允许 NULL，语义
 * 与 `free` 一致。
 *
 * @param p 待释放块，可为 NULL
 * @param user 分配器上下文，此处未使用
 *
 * @note 库内调用都先经 `cui__free` 判空，这里保留对
 * NULL 的容忍是为了匹配 `free` 的契约。
 */
static void cui__default_free(void *p, void *user) { (void)user; free(p); }

/**
 * @brief 经宿主分配器取内存，失败即终止进程。
 *
 * 节点数组、状态表、字体位图等长期对象都走这里。
 * 失败不返回 NULL，而是打印到 stderr 后 `abort`，
 * 上层因此不必逐处判空。
 *
 * @param ui 上下文，使用其 `alloc` 回调与 `user`
 * @param size 字节数；为 0 时可能返回 NULL
 * @return 已分配块；非 0 请求失败时不返回
 */
void *cui__alloc(cui_ctx *ui, size_t size) {
    void *p = ui->alloc.alloc(size, ui->alloc.user);
    if (!p && size) { fprintf(stderr, "cui: out of memory\n"); abort(); }
    return p;
}

/**
 * @brief 经宿主分配器调整块大小，失败即终止。
 *
 * 与 `cui__alloc` 采用相同的失败即终止策略。扩容后
 * 新增部分不会被清零，调用方需自行初始化。
 *
 * @param ui 上下文
 * @param p 原块，可为 NULL，此时等同新分配
 * @param size 新字节数
 * @return 调整后的块；非 0 请求失败时不返回
 */
void *cui__realloc(cui_ctx *ui, void *p, size_t size) {
    void *np = ui->alloc.realloc(p, size, ui->alloc.user);
    if (!np && size) { fprintf(stderr, "cui: out of memory\n"); abort(); }
    return np;
}

/**
 * @brief 经宿主分配器释放，NULL 直接跳过。
 *
 * 统一释放出口，避免把空指针交给自定义分配器。
 *
 * @param ui 上下文
 * @param p 待释放块，可为 NULL
 *
 * @note 不改变 `ui` 的任何状态，可在任意时机调用。
 */
void cui__free(cui_ctx *ui, void *p) { if (p) ui->alloc.free(p, ui->alloc.user); }

/**
 * @brief 从帧内存池切出一块清零内存。
 *
 * 先把长度按 16 字节向上取整；主块够用时顺序切分，
 * 不够则另开溢出块挂到 `ui->arena_overflow`，下一帧
 * 统一回收。主块只跨帧增长，所以本帧发出的指针在帧
 * 内始终有效，可被多个控件交叉引用。
 *
 * @param ui 上下文
 * @param size 请求字节数
 * @return 对齐并清零的块；长度溢出 `SIZE_MAX` 或
 *  分配失败时为 NULL
 *
 * @note 只在 `cui_begin_frame` 与 `cui_end_frame`
 * 之间可用。
 */
void *cui__frame_alloc(cui_ctx *ui, size_t size) {
    if (size > SIZE_MAX - 15) return NULL;
    size = (size + 15) & ~(size_t)15;
    if (size > SIZE_MAX - ui->arena_used) return NULL;
    size_t demand = ui->arena_used + size;
    if (demand <= ui->arena_cap) {
        void *p = ui->arena + ui->arena_used;
        ui->arena_used = demand;
        memset(p, 0, size);
        return p;
    }
    /* 溢出块，下一帧释放；帧内存池为下一帧增长 */
    if (size > SIZE_MAX - 32) return NULL;
    struct cui_arena_block *b = cui__alloc(ui, 32 + size);
    b->next = ui->arena_overflow;
    ui->arena_overflow = b;
    ui->arena_used = demand;  /* 记录需求量，以便帧内存池增长 */
    void *p = (void *)(((uintptr_t)b + sizeof(*b) + 15) & ~(uintptr_t)15);
    memset(p, 0, size);
    return p;
}

/* 每帧缓冲区按最大的帧增长。一个需要大量内存的页面（长表格、大图表）在其离开后
 * 本会一直保持这种规模：每 600 帧，若某缓冲区超过这些帧中任一帧用量的四倍，则缩
 * 减到该用量的两倍。在帧开始时执行，此时上一帧的绘制数据已渲染完毕，没有指针指
 * 向这些缓冲区。 */
#define CUI__TRIM_FRAMES 600

/**
 * @brief 把超额缓冲区收缩到近期峰值的两倍。
 *
 * 只有容量超过目标两倍且大于 64 KiB 时才真正重分配，
 * 避免逐帧抖动；目标下限为 `16384/elem` 个元素，让
 * 小界面不必反复扩容。
 *
 * @param ui 上下文
 * @param p 现有缓冲区，可为 NULL
 * @param cap 现有容量（元素数），收缩时就地改写
 * @param peak 近期峰值用量（元素数）
 * @param elem 单个元素的字节数
 * @return 收缩后的缓冲区；未触发时原样返回 `p`
 */
static void *cui__trim(cui_ctx *ui, void *p, int *cap, int peak, size_t elem) {
    int want = CUI_MAX(peak * 2, (int)(16384 / elem));
    if (*cap <= want * 2 || (size_t)*cap * elem < 65536) return p;
    void *np = cui__realloc(ui, p, (size_t)want * elem);
    *cap = want;
    return np;
}

/**
 * @brief 每 600 帧按峰值收缩绘制与节点缓冲。
 *
 * 先累计顶点、索引、命令、节点与帧内存池的峰值；满
 * 600 帧后逐个收缩。帧内存池若峰值不足容量的四分之
 * 一且没有溢出块，则按 2 的幂容量重新分配。收完清空
 * 峰值并把 `peak_since` 置为当前帧。
 *
 * @param ui 上下文
 *
 * @note 在 `cui_begin_frame` 开头调用，此时上一帧的
 * 绘制数据已被宿主消费，缓冲里没有存活指针。
 */
static void cui__trim_buffers(cui_ctx *ui) {
    ui->peak_vtx = CUI_MAX(ui->peak_vtx, ui->dl.vtx_count);
    ui->peak_idx = CUI_MAX(ui->peak_idx, ui->dl.idx_count);
    ui->peak_cmd = CUI_MAX(ui->peak_cmd, ui->dl.cmd_count);
    ui->peak_nodes = CUI_MAX(ui->peak_nodes, ui->node_count);
    ui->peak_arena = CUI_MAX(ui->peak_arena, ui->arena_used);
    if (ui->frame - ui->peak_since < CUI__TRIM_FRAMES) return;
    ui->dl.vtx = cui__trim(ui, ui->dl.vtx, &ui->dl.vtx_cap, ui->peak_vtx, sizeof *ui->dl.vtx);
    ui->dl.idx = cui__trim(ui, ui->dl.idx, &ui->dl.idx_cap, ui->peak_idx, sizeof *ui->dl.idx);
    ui->dl.cmd = cui__trim(ui, ui->dl.cmd, &ui->dl.cmd_cap, ui->peak_cmd, sizeof *ui->dl.cmd);
    ui->nodes = cui__trim(ui, ui->nodes, &ui->node_cap, ui->peak_nodes, sizeof *ui->nodes);
    if (ui->arena_cap > 65536 && ui->peak_arena <= (ui->arena_cap - 1) / 4 && !ui->arena_overflow) {
        size_t cap = 1 << 16;
        while (cap < ui->peak_arena * 2) cap *= 2;
        cui__free(ui, ui->arena);
        ui->arena = cui__alloc(ui, cap);
        ui->arena_cap = cap;
    }
    ui->peak_vtx = ui->peak_idx = ui->peak_cmd = ui->peak_nodes = 0;
    ui->peak_arena = 0;
    ui->peak_since = ui->frame;
}

/**
 * @brief 回收溢出块并把帧内存池复位。
 *
 * 按上一帧记录的 `arena_used` 判断主块是否扩容，容量
 * 取 2 的幂，放不下时退回精确需求；随后把 `arena_used`
 * 归零。调用后上一帧由帧内存池发出的指针全部失效。
 *
 * @param ui 上下文
 *
 * @note 每帧开头调用一次，必须早于本帧的任何分配。
 */
static void cui__frame_arena_reset(cui_ctx *ui) {
    size_t demand = ui->arena_used;
    while (ui->arena_overflow) {
        struct cui_arena_block *n = ui->arena_overflow->next;
        cui__free(ui, ui->arena_overflow);
        ui->arena_overflow = n;
    }
    if (demand > ui->arena_cap) {
        size_t cap = ui->arena_cap ? ui->arena_cap : 1 << 16;
        while (cap < demand && cap <= SIZE_MAX / 2) cap *= 2;
        if (cap < demand) cap = demand;  /* 下一个 2 的幂已无法容纳 */
        cui__free(ui, ui->arena);
        ui->arena = cui__alloc(ui, cap);
        ui->arena_cap = cap;
    }
    ui->arena_used = 0;
}

/**
 * @brief 把字符串复制进帧内存池。
 *
 * `len` 小于 0 时按 `strlen` 计算，否则按给定字节数
 * 复制并补 0；结果只活到本帧结束。
 *
 * @param ui 上下文
 * @param s 源字符串，为 NULL 时直接返回 NULL
 * @param len 复制字节数，-1 表示以 0 结尾为准
 * @return 帧内副本；`s` 为空或分配失败时为 NULL
 */
char *cui__frame_strdup(cui_ctx *ui, const char *s, int len) {
    if (!s) return NULL;
    size_t n = len < 0 ? strlen(s) : (size_t)len;
    char *d = cui__frame_alloc(ui, n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

/**
 * @brief 公开的帧内存池分配，先做参数校验。
 *
 * 对外薄封装：`ui` 为空或 `size` 为 0 时返回 NULL，
 * 其余情况转交 `cui__frame_alloc`。
 *
 * @param ui 上下文，可为 NULL
 * @param size 字节数
 * @return 对齐且清零的帧内块；参数非法或耗尽时
 *  为 NULL
 *
 * @note 返回的指针在本帧结束后不应再使用。
 */
void *cui_frame_alloc(cui_ctx *ui, size_t size) {
    if (!ui || size == 0) return NULL;
    return cui__frame_alloc(ui, size);
}

/**
 * @brief 公开的帧内字符串复制。
 *
 * 长度按 0 结尾计算，因此不适合带内嵌 0 的二进制
 * 数据。
 *
 * @param ui 上下文，可为 NULL
 * @param s 源字符串，可为 NULL
 * @return 帧内副本；任一参数为空或分配失败时为 NULL
 */
char *cui_frame_strdup(cui_ctx *ui, const char *s) {
    if (!ui || !s) return NULL;
    return cui__frame_strdup(ui, s, -1);
}

/**
 * @brief 用 `va_list` 格式化输出到帧内存池。
 *
 * 先以 `vsnprintf` 量出长度再一次性分配，避免截断。
 * `ap` 会被复制一份用于量长，剩下一份供真正写入消
 * 费，调用方不必重复 `va_start`。
 *
 * @param ui 上下文
 * @param fmt printf 风格格式串，不能为 NULL
 * @param ap 已初始化的参数列表
 * @return 帧内新字符串；格式化失败时为空串而非 NULL
 */
char *cui__frame_vprintf(cui_ctx *ui, const char *fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    if (n < 0) n = 0;
    char *d = cui__frame_alloc(ui, (size_t)n + 1);
    vsnprintf(d, (size_t)n + 1, fmt, ap);
    return d;
}

/**
 * @brief 变参版本，格式化输出到帧内存池。
 *
 * 负责 `va_start` / `va_end`，实际工作在
 * `cui__frame_vprintf` 中完成。
 *
 * @param ui 上下文
 * @param fmt printf 风格格式串，不能为 NULL
 * @param ... 与 `fmt` 对应的参数
 * @return 帧内新字符串，随帧失效
 */
char *cui__frame_printf(cui_ctx *ui, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *s = cui__frame_vprintf(ui, fmt, ap);
    va_end(ap);
    return s;
}

/* ------------------------------------------------------------------------ */
/* UTF-8 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 解码一个 UTF-8 码点。
 *
 * 只接受 `len` 字节内完整的序列；多字节前导后若缺少
 * 续字节即视为非法，写入 `U+FFFD` 并只前进 1 字节，
 * 保证调用方总能推进而不会死循环。
 *
 * @param s 序列起点，不能为 NULL
 * @param len 可用字节数，小于等于 0 视为空串
 * @param cp 输出码点，不能为 NULL；失败写 `0xFFFD`
 * @return 消耗的字节数，取值 1..4
 */
int cui__utf8_decode(const char *s, int len, uint32_t *cp) {
    const unsigned char *u = (const unsigned char *)s;
    if (len <= 0) { *cp = 0; return 1; }
    if (u[0] < 0x80) { *cp = u[0]; return 1; }
    if ((u[0] & 0xE0) == 0xC0 && len >= 2 && (u[1] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(u[0] & 0x1F) << 6) | (u[1] & 0x3F);
        return 2;
    }
    if ((u[0] & 0xF0) == 0xE0 && len >= 3 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(u[0] & 0x0F) << 12) | ((uint32_t)(u[1] & 0x3F) << 6) | (u[2] & 0x3F);
        return 3;
    }
    if ((u[0] & 0xF8) == 0xF0 && len >= 4 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80 && (u[3] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(u[0] & 0x07) << 18) | ((uint32_t)(u[1] & 0x3F) << 12) |
              ((uint32_t)(u[2] & 0x3F) << 6) | (u[3] & 0x3F);
        return 4;
    }
    *cp = 0xFFFD;
    return 1;
}

/**
 * @brief 把码点编码成 UTF-8。
 *
 * 不做合法性校验：代理区与超过 `U+10FFFF` 的值按四
 * 字节形式照写，调用方需自备至少 4 字节缓冲。
 *
 * @param cp Unicode 码点
 * @param out 输出缓冲，至少 4 字节，不能为 NULL
 * @return 写入的字节数，取值 1..4，不写结尾 0
 */
int cui__utf8_encode(uint32_t cp, char *out) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F)); return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/**
 * @brief 回退到上一个字符的起始偏移。
 *
 * 从 `pos-1` 起向前跳过续字节（`10xxxxxx`），供光标
 * 左移与退格使用。
 *
 * @param s 字符串，不能为 NULL
 * @param pos 当前字节偏移，可为 0
 * @return 上一字符的起始偏移；`pos<=0` 时为 0
 */
int cui__utf8_prev(const char *s, int pos) {
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

/**
 * @brief 前进到下一个字符的起始偏移。
 *
 * 从 `pos` 起向后跳过续字节，并保证不越过 `len`。
 *
 * @param s 字符串，不能为 NULL
 * @param len 字符串字节长度
 * @param pos 当前字节偏移
 * @return 下一字符的起始偏移；已在末尾时返回 `len`
 */
int cui__utf8_next(const char *s, int len, int pos) {
    if (pos >= len) return len;
    pos++;
    while (pos < len && ((unsigned char)s[pos] & 0xC0) == 0x80) pos++;
    return pos;
}

/**
 * @brief 求标签中 `##` 之前可见部分的长度。
 *
 * CUI 标签约定 `##` 之后是只参与标识、不参与显示的
 * 后缀，布局与截断都要按可见字节数计算。
 *
 * @param label 标签字符串，可为 NULL
 * @return 可见部分的字节数；`label` 为 NULL 时为 0
 */
int cui__display_len(const char *label) {
    if (!label) return 0;
    const char *p = strstr(label, "##");
    return p ? (int)(p - label) : (int)strlen(label);
}

/**
 * @brief ASCII 大小写不敏感的包含判断。
 *
 * 逐位置朴素匹配；非 ASCII 字节按原值比较，所以汉字
 * 段只能精确匹配。用于过滤框这类短文本场景，不追求
 * 复杂度。
 *
 * @param hay 被搜索串，不能为 NULL，须以 0 结尾
 * @param needle 子串，可为 NULL 或空串
 * @return 含子串为真；`needle` 为空时恒为真
 */
bool cui__contains_ci(const char *hay, const char *needle) {
    if (!needle || !*needle) return true;
    size_t nl = strlen(needle);
    for (; *hay; hay++) {
        size_t k = 0;
        while (k < nl && hay[k] && cui__ascii_lower((unsigned char)hay[k]) == cui__ascii_lower((unsigned char)needle[k])) k++;
        if (k == nl) return true;
    }
    return false;
}

/* ------------------------------------------------------------------------ */
/* 哈希（FNV-1a 加末次雪崩混合） */
/* ------------------------------------------------------------------------ */

/**
 * @brief FNV-1a 加末次雪崩的 32 位哈希。
 *
 * 结果用作 `cui_id` 与状态表键。0 在表里代表空槽，故
 * 全零散列被改写为 1；不同输入不保证唯一，但碰撞概
 * 率极低。
 *
 * @param data 数据起点，`len` 为 0 时可为 NULL
 * @param len 字节数
 * @param seed 初始异或的种子，用于分隔命名空间
 * @return 非 0 的 32 位散列值
 */
uint32_t cui__hash(const void *data, size_t len, uint32_t seed) {
    const unsigned char *p = data;
    uint32_t h = 2166136261u ^ seed;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 16777619u; }
    h ^= h >> 16; h *= 0x7feb352d; h ^= h >> 15; h *= 0x846ca68b; h ^= h >> 16;
    return h ? h : 1;
}

/**
 * @brief 对 0 结尾字符串求哈希。
 *
 * `cui__hash` 的便捷包装；字符串为空或 NULL 时按 0
 * 字节处理，结果仍为非 0。
 *
 * @param s 字符串，可为 NULL
 * @param seed 种子，含义同 `cui__hash`
 * @return 非 0 的 32 位散列值
 */
uint32_t cui__hash_str(const char *s, uint32_t seed) {
    return cui__hash(s, s ? strlen(s) : 0, seed);
}

/* ------------------------------------------------------------------------ */
/* 上下文 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 创建并初始化一个 CUI 上下文。
 *
 * 复制 `desc` 后补齐默认分配器、800x600 视口、缩放
 * 1 与 1024 桶状态表，再初始化主题和内嵌字体；`desc`
 * 为 NULL 时全部取默认值。
 *
 * @param desc 初始化参数，可为 NULL 表示全默认
 * @return 新上下文；上下文自身分配失败时为 NULL
 *
 * @note 建好后仍需 `cui_set_viewport` 同步真实尺寸。
 */
cui_ctx *cui_create(const cui_ctx_desc *desc) {
    cui_ctx_desc d;
    memset(&d, 0, sizeof d);
    if (desc) d = *desc;
    cui_allocator a = d.allocator;
    if (!a.alloc) { a.alloc = cui__default_alloc; a.realloc = cui__default_realloc; a.free = cui__default_free; a.user = NULL; }
    cui_ctx *ui = a.alloc(sizeof(cui_ctx), a.user);
    if (!ui) return NULL;
    memset(ui, 0, sizeof *ui);
    ui->alloc = a;
    ui->renderer = d.renderer;
    ui->direction = d.direction;
    ui->vw = 800; ui->vh = 600; ui->scale = 1;
    ui->bucket_count = 1024;
    ui->state_buckets = cui__alloc(ui, sizeof(int) * (size_t)ui->bucket_count);
    for (int i = 0; i < ui->bucket_count; i++) ui->state_buckets[i] = -1;
    ui->state_free = -1;
    ui->window_focused = true;
    ui->wakeup = -1;
    ui->settle_frames = 2;
    ui->toast_next_handle = 1;
    cui__theme_init(ui, d.theme, d.accent);
    cui__fonts_init(ui, !d.no_default_fonts);
    return ui;
}

/**
 * @brief 释放上下文持有的全部资源。
 *
 * 依次通知表情钩子、关闭字体、为每个状态调用析构并
 * 释放数据，再释放各数组、绘制缓冲与帧内存池，最后
 * 用保存的分配器释放上下文自身。
 *
 * @param ui 上下文，可为 NULL
 *
 * @note 调用后 `ui` 即失效。字体图集纹理不在此销毁，
 * 宿主须提前处理，或先 `cui_set_renderer(ui, NULL)`。
 */
void cui_destroy(cui_ctx *ui) {
    if (!ui) return;
    if (ui->emoji_hook) ui->emoji_hook(ui, 2);
    cui__fonts_shutdown(ui);
    for (int i = 0; i < ui->state_count; i++) {
        if (ui->states[i].dtor && ui->states[i].data) ui->states[i].dtor(ui, ui->states[i].data);
        cui__free(ui, ui->states[i].data);
    }
    cui__free(ui, ui->states);
    cui__free(ui, ui->drop_buf);
    cui__free(ui, ui->state_buckets);
    cui__free(ui, ui->nodes);
    cui__free(ui, ui->float_roots);
    cui__free(ui, ui->hits);
    cui__free(ui, ui->prev_hits);
    cui__free(ui, ui->focus_order);
    cui__free(ui, ui->prev_focus_order);
    cui__free(ui, ui->focus_scope_stack);
    cui__free(ui, ui->dl.vtx);
    cui__free(ui, ui->dl.idx);
    cui__free(ui, ui->dl.cmd);
    ui->arena_used = 0;
    cui__frame_arena_reset(ui);
    cui__free(ui, ui->arena);
    cui_allocator a = ui->alloc;
    a.free(ui, a.user);
}

/**
 * @brief 更换渲染器并作废字体图集纹理。
 *
 * 先让表情钩子释放旧渲染器生成的纹理，再销毁图集纹
 * 理并把整张图集标脏，使下一帧全量上传。`r` 为 NULL
 * 时清空接口表。
 *
 * @param ui 上下文
 * @param r 新渲染器接口，按值复制；NULL 表示清空
 *
 * @note 宜在帧外调用，避免同一帧的绘制数据被新旧接
 * 口混用。
 */
void cui_set_renderer(cui_ctx *ui, const cui_renderer_iface *r) {
    if (ui->emoji_hook) ui->emoji_hook(ui, 1);   /* 其纹理由旧渲染器生成 */
    if (ui->atlas_tex && ui->renderer.texture_destroy) ui->renderer.texture_destroy(ui->renderer.user, ui->atlas_tex);
    ui->atlas_tex = 0;
    if (r) ui->renderer = *r; else memset(&ui->renderer, 0, sizeof ui->renderer);
    ui->atlas_dirty = true;
    ui->dirty_x0 = 0; ui->dirty_y0 = 0; ui->dirty_x1 = ui->atlas_w; ui->dirty_y1 = ui->atlas_h;
}

/**
 * @brief 设置或清空平台回调表。
 *
 * 按值复制；`p` 为 NULL 时清零，此后剪贴板、光标等
 * 请求都会静默失败，不会报错。
 *
 * @param ui 上下文
 * @param p 平台接口，可为 NULL 表示清空
 */
void cui_set_platform(cui_ctx *ui, const cui_platform_iface *p) {
    if (p) ui->platform = *p; else memset(&ui->platform, 0, sizeof ui->platform);
}

/**
 * @brief 把文本写入系统剪贴板。
 *
 * 仅在平台提供 `set_clipboard` 时转发；未设置平台时
 * 静默忽略，不算错误。
 *
 * @param ui 上下文
 * @param text 以 0 结尾的 UTF-8 文本；NULL 时不做
 *  任何事
 *
 * @note 文本仍归调用方所有，平台有责任自行复制。
 */
void cui_set_clipboard_text(cui_ctx *ui, const char *text) {
    if (text && ui->platform.set_clipboard) ui->platform.set_clipboard(ui->platform.user, text);
}

/**
 * @brief 读取系统剪贴板文本。
 *
 * 无平台或无 `get_clipboard` 时返回空串而非 NULL，调
 * 用方无需判空。返回指针由平台持有，下次剪贴板操作
 * 前有效。
 *
 * @param ui 上下文
 * @return 以 0 结尾的 UTF-8 文本，永不为 NULL
 */
const char *cui_get_clipboard_text(cui_ctx *ui) {
    const char *s = ui->platform.get_clipboard ? ui->platform.get_clipboard(ui->platform.user) : NULL;
    return s ? s : "";
}

/**
 * @brief 设置逻辑视口尺寸与 DPI 缩放。
 *
 * 尺寸或缩放变化时把 `settle_frames` 至少抬到 2，使随
 * 后的布局与命中在切换后两帧内保持重绘；缩放小于等
 * 于 0 时回落为 1。新尺寸在下一帧的根节点上生效。
 *
 * @param ui 上下文
 * @param w 逻辑宽度，单位点
 * @param h 逻辑高度，单位点
 * @param scale 逻辑点到像素的比值，通常 1.0 或 2.0
 */
void cui_set_viewport(cui_ctx *ui, float w, float h, float scale) {
    if (scale <= 0) scale = 1;
    if (w != ui->vw || h != ui->vh || scale != ui->scale) ui->settle_frames = CUI_MAX(ui->settle_frames, 2);
    ui->vw = w; ui->vh = h; ui->scale = scale;
}

/**
 * @brief 取当前逻辑视口尺寸。
 *
 * 返回最近一次 `cui_set_viewport` 写入的值；从未设置
 * 过时为 800x600。
 *
 * @param ui 上下文
 * @return 宽高，单位逻辑点
 */
cui_vec2 cui_viewport_size(cui_ctx *ui) { cui_vec2 v = { ui->vw, ui->vh }; return v; }

/**
 * @brief 取当前 DPI 缩放比。
 *
 * 与 `cui_set_viewport` 写入的 `scale` 一致，供绘制代
 * 码把逻辑点换算成像素。
 *
 * @param ui 上下文
 * @return 逻辑点到像素的比例，默认 1.0
 */
float cui_dpi_scale(cui_ctx *ui) { return ui->scale; }

/**
 * @brief 返回自上下文创建以来累计的时钟秒数。
 *
 * 时间由 `cui_begin_frame` 按宿主传入的 `dt` 累加，
 * 单帧上限一小时，单调递增但不与墙上时钟对齐。
 *
 * @param ui 上下文，不可为 NULL
 * @return 累计秒数，`double`，创建后为 0
 * @note 帧内取值不变，整帧可以放心缓存。
 */
double cui_time(cui_ctx *ui) { return ui->time; }

/**
 * @brief 返回上一帧到本帧的时长，单位秒。
 *
 * 取自 `cui_begin_frame` 收到的 `dt`，并截断到 0.25 秒内，
 * 避免长停顿后动画瞬移。它与内部步长 `step` 不同：
 * 空闲后的 `step` 会被压到 1/60 秒。
 *
 * @param ui 上下文，不可为 NULL
 * @return 0..0.25 的秒数；首帧即宿主请求的 `dt`
 */
float cui_delta_time(cui_ctx *ui) { return ui->dt; }

/**
 * @brief 返回已开始帧的序号，从 1 开始。
 *
 * 每次 `cui_begin_frame` 自增 1，休眠或暂停都不会复位，
 * 因此可做低频节流，例如 `frame % 60` 每秒清理一次。
 *
 * @param ui 上下文，不可为 NULL
 * @return 当前帧号，首帧为 1
 */
uint64_t cui_frame_count(cui_ctx *ui) { return ui->frame; }

/**
 * @brief 请求再绘制一帧，不立即生效。
 *
 * 只置位 `animating`，由 `cui_end_frame` 折算进 `wanted_frame`，
 * 宿主经 `cui_needs_redraw` 观察。用于无输入、无动画时
 * 主动要求重绘。
 *
 * @param ui 上下文，不可为 NULL
 * @note 帧内帧外均可调用，但不会打断正在进行的帧。
 */
void cui_request_redraw(cui_ctx *ui) { ui->animating = true; }

/**
 * @brief 判断是否还需要继续出帧。
 *
 * 为真表示有动画在推进，或输入尚未稳定
 * （`settle_frames > 0`）。为假时事件驱动的宿主可以睡到
 * 下一个输入或 `cui_next_wakeup` 指定的时刻。
 *
 * @param ui 上下文，不可为 NULL
 * @return 需要下一帧时为 true
 */
bool cui_needs_redraw(cui_ctx *ui) { return ui->animating || ui->settle_frames > 0; }

/**
 * @brief 返回 CUI 请求的下次唤醒延时，单位秒。
 *
 * 光标闪烁、工具提示、轻提示等经 `cui__wake_in` 登记，
 * 这里取所有请求中的最小值；`cui_begin_frame` 开头清回 -1。
 *
 * @param ui 上下文，不可为 NULL
 * @return 秒数；负值表示无定时需求，只在有输入时唤醒
 */
float cui_next_wakeup(cui_ctx *ui) { return ui->wakeup; }

/**
 * @brief 返回本帧请求的鼠标指针形状。
 *
 * 控件在构建时经 `cui_set_cursor` 写入，
 * `cui_begin_frame` 复位为 `CUI_CURSOR_ARROW`，
 * `cui_end_frame` 再交给平台层应用。
 *
 * @param ui 上下文，不可为 NULL
 * @return `cui_cursor` 枚举值，默认 `CUI_CURSOR_ARROW`
 */
cui_cursor cui_get_cursor(cui_ctx *ui) { return ui->cursor; }

/**
 * @brief 登记一个不晚于 `seconds` 秒后的唤醒请求。
 *
 * 与已有请求取最小值，多个来源因此互不推迟；负数按 0 处理，
 * 表示下一帧就要出帧。
 *
 * @param ui 上下文，不可为 NULL
 * @param seconds 秒；小于 0 时按 0 处理
 * @note 该值在 `cui_begin_frame` 重置，须每帧重新提出。
 */
static void cui__wake_in(cui_ctx *ui, float seconds) {
    if (seconds < 0) seconds = 0;
    if (ui->wakeup < 0 || seconds < ui->wakeup) ui->wakeup = seconds;
}

/* ------------------------------------------------------------------------ */
/* 状态存储 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 以新的桶数重建状态哈希索引。
 *
 * 只重建 `state_buckets` 链，`states` 数组不动，
 * 已交给组件的 `data` 指针因此保持有效。
 * 桶数必须是 2 的幂，索引直接用 `id & (nb-1)`。
 *
 * @param ui 上下文，不可为 NULL
 * @param nb 新桶数，2 的幂且不小于 `state_count`
 * @note 不复制数据、不触发 dtor，只由插入与压缩路径调用。
 */
static void cui__state_rehash(cui_ctx *ui, int nb) {
    cui__free(ui, ui->state_buckets);
    ui->bucket_count = nb;
    ui->state_buckets = cui__alloc(ui, sizeof(int) * (size_t)nb);
    for (int i = 0; i < nb; i++) ui->state_buckets[i] = -1;
    for (int i = 0; i < ui->state_count; i++) {
        cui_state_entry *e = &ui->states[i];
        if (!e->id) continue;
        int b = (int)(e->id & (uint32_t)(nb - 1));
        e->next = ui->state_buckets[b];
        ui->state_buckets[b] = i;
    }
}

/**
 * @brief 在状态表中查找 id 对应条目，不创建。
 *
 * 不刷新 `last_frame`，所以纯查询不会延长条目寿命，
 * GC 仍可在其过期后回收。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 组件 id；0 会落在桶 0 上，正常不会插入
 * @return 条目指针，插入后可能失效；未找到为 NULL
 */
static cui_state_entry *cui__state_find(cui_ctx *ui, cui_id id) {
    int b = (int)(id & (uint32_t)(ui->bucket_count - 1));
    for (int i = ui->state_buckets[b]; i >= 0; i = ui->states[i].next)
        if (ui->states[i].id == id) return &ui->states[i];
    return NULL;
}

/**
 * @brief 取得 id 的状态条目，缺失时新建。
 *
 * 新建条目已填好 `id` 与 `last_frame`，`data` 为空、
 * `size` 为 0，由 `cui_state` 在其上分配。无空闲槽时增长
 * 数组，条目数超过桶数即翻倍 rehash；每次访问都刷新
 * `last_frame`，GC 据此算保留期。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 组件 id，非 0；0 是保留值
 * @return 有效条目指针，不会为 NULL；数组增长后旧指针失效
 */
cui_state_entry *cui__state_entry(cui_ctx *ui, cui_id id) {
    cui_state_entry *e = cui__state_find(ui, id);
    if (e) { e->last_frame = ui->frame; return e; }
    int idx;
    if (ui->state_free >= 0) {
        idx = ui->state_free;
        ui->state_free = ui->states[idx].next;
    } else {
        CUI__GROW(ui, ui->states, ui->state_count, ui->state_cap, 1);
        idx = ui->state_count++;
        memset(&ui->states[idx], 0, sizeof ui->states[idx]);   /* 下面的 rehash 会读取到 count 为止的每个槽位 */
        if (ui->state_count > ui->bucket_count) cui__state_rehash(ui, ui->bucket_count * 2);
    }
    e = &ui->states[idx];
    memset(e, 0, sizeof *e);
    e->id = id;
    e->last_frame = ui->frame;
    int b = (int)(id & (uint32_t)(ui->bucket_count - 1));
    e->next = ui->state_buckets[b];
    ui->state_buckets[b] = idx;
    return e;
}

/**
 * @brief 按需取状态，未触及且不需要时返回 NULL。
 *
 * 供长列表中大多数行仍为静止值的控件使用：仅当已有条目的
 * data 足够大，或 `want` 为真时才真正分配，滚过而未交互的
 * 行因此不产生内存。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 组件 id，非 0
 * @param size 期望字节数；现有条目更小视为未触及
 * @param want 为真时无条件建立状态
 * @return 已清零的 `size` 字节内存，或 NULL
 */
void *cui__state_lazy(cui_ctx *ui, cui_id id, size_t size, bool want) {
    cui_state_entry *e = cui__state_find(ui, id);
    if (!want && (!e || !e->data || e->size < size)) return NULL;
    return cui_state(ui, id, size);
}

/**
 * @brief 返回朝向开启的 0..1 悬停渐显量。
 *
 * 关闭且残值已归零时直接返回 0 而不建状态，只是滚过的行
 * 不留痕迹。否则用 `cui__tween` 在 `duration` 秒内逼近 1 或 0，
 * 并置 `animating` 请求下一帧。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 组件 id，非 0
 * @param on 当前是否悬停
 * @param duration 过渡时长，秒；已按主题运动系数缩放
 * @return 0..1 的当前值；关闭且无残值时恒为 0
 */
float cui__hover_fade(cui_ctx *ui, cui_id id, bool on, float duration) {
    cui_state_entry *e = cui__state_find(ui, id);
    if (!on && (!e || !e->data || e->size < sizeof(float) || *(float *)e->data <= 0.0f)) return 0.0f;
    float *v = cui_state(ui, id, sizeof(float));
    cui__tween(ui, v, on ? 1.0f : 0.0f, duration);
    return *v;
}

/**
 * @brief 取得 id 的持久状态块，首次使用时清零。
 *
 * 块按 `size` 增长，新增尾部清零、已有内容保留，
 * 因此可以逐步扩大结构体。约 300 帧未访问的条目会被 GC，
 * 状态须能从其他数据重建，不能当作唯一真相。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 组件 id，非 0
 * @param size 字节数，应大于 0
 * @return 至少 `size` 字节、初次清零的内存，由上下文持有
 */
void *cui_state(cui_ctx *ui, cui_id id, size_t size) {
    cui_state_entry *e = cui__state_entry(ui, id);
    if (e->size < size) {
        e->data = cui__realloc(ui, e->data, size);
        memset((char *)e->data + e->size, 0, size - e->size);
        e->size = size;
    }
    return e->data;
}

/**
 * @brief 为 id 的状态注册析构回调。
 *
 * 回调在状态被 GC 或 `cui_destroy` 时以 `(ui, data)` 调用，
 * 用于释放状态持有的纹理等资源。只保存函数指针。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 组件 id，非 0
 * @param dtor 回调，可为 NULL 表示清除既有回调
 * @note 注册即为该 id 建立条目，即使从未调用 `cui_state`。
 */
void cui__state_set_dtor(cui_ctx *ui, cui_id id, void (*dtor)(cui_ctx *ui, void *data)) {
    cui__state_entry(ui, id)->dtor = dtor;
}

/**
 * @brief 公开的状态析构注册入口。
 *
 * 与 `cui__state_set_dtor` 等价，只多一层 `ui` 判空，
 * 供应用侧调用；注册可能让本可回收的状态转为保留。
 *
 * @param ui 上下文，可为 NULL（此时无操作）
 * @param id 组件 id，非 0
 * @param fn 回调，签名 `(cui_ctx *, void *)`；可为 NULL
 */
void cui_state_on_free(cui_ctx *ui, cui_id id, void (*fn)(cui_ctx *ui, void *data)) { if (ui) cui__state_set_dtor(ui, id, fn); }

/**
 * @brief 读取 id 最近一次布局记录的矩形。
 *
 * 矩形在布局阶段由 `cui__record_rect` 写入，构建期间取到的
 * 是上一帧结果，这正是命中测试、滚动定位与锚定浮层慢一帧
 * 的原因。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 组件 id，非 0
 * @return 逻辑点、屏幕坐标的矩形；无记录时为全零
 */
cui_rect cui__prev_rect(cui_ctx *ui, cui_id id) {
    cui_state_entry *e = cui__state_find(ui, id);
    if (e && e->has_rect) return e->rect;
    cui_rect r = { 0, 0, 0, 0 };
    return r;
}

/**
 * @brief 判断 id 是否已有布局矩形。
 *
 * 用来区分矩形为零与从未布局：首帧或刚出现的组件应据此
 * 跳过依赖位置的逻辑，而不是把全零矩形当成真实位置。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 组件 id，非 0
 * @return 条目存在且 `has_rect` 为真时返回 true
 */
bool cui__has_prev_rect(cui_ctx *ui, cui_id id) {
    cui_state_entry *e = cui__state_find(ui, id);
    return e && e->has_rect;
}

/**
 * @brief 定期回收久未访问的状态条目。
 *
 * 每 60 帧执行一次：带 data 或 dtor 的条目保留约 300 帧，
 * 只有矩形的保留 30 帧，让首帧动画仍能取到位置。之后若
 * 存活率不足四分之一且表超过 2048 槽，就压缩数组并重建
 * 索引，`data` 指针不移动。
 *
 * @param ui 上下文，不可为 NULL
 * @note 只在 `cui_end_frame` 调用，此时本帧不再取状态指针。
 */
static void cui__state_gc(cui_ctx *ui) {
    /* 丢弃一段时间未被触碰的状态（60 fps 下约 5 秒） */
    if (ui->frame % 60) return;
    for (int i = 0; i < ui->state_count; i++) {
        cui_state_entry *e = &ui->states[i];
        /* 只带上一帧矩形的条目需要保留一两帧；有人保留的状态（data）在未使用情
         * 况下保留约五秒；此后一律回收，状态表里没有"常驻"这一档 */
        uint64_t keep = (e->data || e->dtor) ? 300 : 30;
        if (!e->id || ui->frame - e->last_frame < keep) continue;
        int b = (int)(e->id & (uint32_t)(ui->bucket_count - 1));
        int *link = &ui->state_buckets[b];
        while (*link >= 0 && *link != i) link = &ui->states[*link].next;
        if (*link == i) *link = e->next;
        if (e->dtor && e->data) e->dtor(ui, e->data);
        cui__free(ui, e->data);
        memset(e, 0, sizeof *e);
        e->next = ui->state_free;
        ui->state_free = i;
    }
    /* 突发之后（滚动过一个长列表）多数槽位空闲：压缩存活的槽位使表缩回；它们的
     * 数据不移动 */
    int live = 0;
    for (int i = 0; i < ui->state_count; i++) live += ui->states[i].id != 0;
    if (ui->state_count > 2048 && live * 4 < ui->state_count) {
        int cap = CUI_MAX(live * 2, 256);
        cui_state_entry *ns = cui__alloc(ui, sizeof *ns * (size_t)cap);
        int n = 0;
        for (int i = 0; i < ui->state_count; i++) if (ui->states[i].id) ns[n++] = ui->states[i];
        cui__free(ui, ui->states);
        ui->states = ns; ui->state_count = n; ui->state_cap = cap; ui->state_free = -1;
        int nb = 1024;
        while (nb < n) nb *= 2;
        cui__state_rehash(ui, nb);
    }
}

/* ------------------------------------------------------------------------ */
/* 标识 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 返回当前 id 栈顶，作为哈希种子。
 *
 * 同一字符串因此在不同嵌套作用域里得到不同 id；栈空时用
 * 固定常量 `0x9E3779B9`，使顶层 id 跨进程、跨运行稳定。
 *
 * @param ui 上下文，不可为 NULL
 * @return 种子值，非 0
 */
static cui_id cui__seed(cui_ctx *ui) { return ui->id_depth ? ui->id_stack[ui->id_depth - 1] : 0x9E3779B9u; }

/**
 * @brief 由字符串与当前 id 作用域算出稳定 id。
 *
 * 同一作用域下同一字符串必得同一 id。`###` 之后才是身份，
 * 之前只是可见标签，改文案不会丢状态；`##` 只影响显示，
 * 仍参与哈希。
 *
 * @param ui 上下文，不可为 NULL
 * @param str 标识串，可为 NULL（按空串计算）
 * @return 非 0 的 32 位 id
 */
cui_id cui_make_id(cui_ctx *ui, const char *str) {
    const char *keep = str ? strstr(str, "###") : NULL;   /* "Label###id"：id 忽略可见部分 */
    return cui__hash_str(keep ? keep : str, cui__seed(ui));
}

/**
 * @brief 压入一个字符串 id 作用域。
 *
 * 之后的 `cui_make_id` 与无名控件都以此为种子；同层自动
 * 计数器同时清零，使连续创建的无名控件拿到递增 id 而不冲突。
 *
 * @param ui 上下文，不可为 NULL
 * @param str 作用域名，可为 NULL（等价空串）
 * @note 须与 `cui_pop_id` 成对；深度达 `CUI_ID_STACK`
 * （64）时静默丢弃，不改变深度。
 */
/* 超过栈容量后 push 只计数：id 保持最深种子直到其 pop（v1.6 f0c11d9，防 pop 误弹父作用域）。 */
static void cui__push_id_value(cui_ctx *ui, cui_id id) {
    if (ui->id_depth < CUI_ID_STACK) { ui->auto_counter[ui->id_depth] = 0; ui->id_stack[ui->id_depth++] = id; }
    else ui->id_overflow++;
}

void cui_push_id(cui_ctx *ui, const char *str) { cui__push_id_value(ui, cui_make_id(ui, str)); }

/**
 * @brief 以整数键压入一个 id 作用域。
 *
 * 对 `v` 的原始字节做哈希而非转成字符串，适合列表下标、
 * 句柄这类数值键；计数器清零与深度上限同 `cui_push_id`。
 *
 * @param ui 上下文，不可为 NULL
 * @param v 作用域键，任意 `int`，含负数
 */
void cui_push_id_int(cui_ctx *ui, int v) { cui__push_id_value(ui, cui__hash(&v, sizeof v, cui__seed(ui))); }

/**
 * @brief 弹出最近压入的 id 作用域。
 *
 * 深度为 0 时什么都不做，多弹一次不会下溢；自动计数器
 * 不恢复，而是在下次压入时重新清零。
 *
 * @param ui 上下文，不可为 NULL
 */
void cui_pop_id(cui_ctx *ui) {
    if (ui->id_overflow > 0) ui->id_overflow--;
    else if (ui->id_depth > 0) ui->id_depth--;
}

/**
 * @brief 返回最近构建的控件 id。
 *
 * 各控件在构建末尾写入，`cui_begin_frame` 复位为 0。
 * 用于取 `cui_last_rect`、判断 `cui_last_hovered`，以及把
 * 提示或浮层锚定到刚建好的控件。
 *
 * @param ui 上下文，不可为 NULL
 * @return id；本帧尚未构建控件时为 0
 */
cui_id cui_last_id(cui_ctx *ui) { return ui->last_id; }

/**
 * @brief 返回 `cui_last_id` 所指控件的矩形。
 *
 * 转发到 `cui__prev_rect`，即最近一次布局的结果；本帧新出现
 * 的控件在下次布局之前拿不到矩形。
 *
 * @param ui 上下文，不可为 NULL
 * @return 逻辑点矩形；无记录时为全零
 */
cui_rect cui_last_rect(cui_ctx *ui) { return cui__prev_rect(ui, ui->last_id); }

/**
 * @brief 返回任意 id 的最近布局矩形。
 *
 * 与控件本帧是否构建无关，只要该 id 曾进入布局且未被 GC
 * 回收；在构建阶段调用得到的是上一帧位置。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 组件或盒子 id，非 0
 * @return 逻辑点矩形；未知 id 为全零矩形
 */
cui_rect cui_get_rect(cui_ctx *ui, cui_id id) { return cui__prev_rect(ui, id); }

/**
 * @brief 判断最近构建的控件是否被指针悬停。
 *
 * 比较本帧 `cui__compute_hot` 选出的 `hot` 与 `last_id`，
 * 只反映命中结果，不区分该控件是否处于禁用作用域。
 *
 * @param ui 上下文，不可为 NULL
 * @return 悬停为 true；`last_id` 为 0 时恒为 false
 */
bool cui_last_hovered(cui_ctx *ui) { return ui->last_id && ui->hot == ui->last_id; }

/**
 * @brief 判断当前是否处于禁用作用域内。
 *
 * 计数由 `cui_push_disabled(true)` 累加，任一层禁用即整体
 * 禁用。禁用控件不参与交互、不接收输入，也不进入 Tab 顺序。
 *
 * @param ui 上下文，不可为 NULL
 * @return 禁用深度大于 0 时为 true
 */
bool cui_is_disabled(cui_ctx *ui) { return ui->disabled_depth > 0; }

/**
 * @brief 进入一个可选禁用的作用域。
 *
 * 把标记压栈，`d` 为真时同时将禁用深度加一；`d` 为假也
 * 必须压栈，因为弹出要靠这份标记决定是否递减。
 *
 * @param ui 上下文，不可为 NULL
 * @param d 是否从此处开始禁用
 * @note 标记栈上限 32 层；超出时 push 只计数、保持外层状态，
 * 其 pop 先抵消计数而不弹父作用域（v1.6 26e5c79）。
 */
void cui_push_disabled(cui_ctx *ui, bool d) {
    if (ui->disabled_n < CUI_COUNTOF(ui->disabled_stack)) {
        ui->disabled_stack[ui->disabled_n++] = d;
        if (d) ui->disabled_depth++;
    } else ui->disabled_overflow++;   /* 外层作用域保持到匹配 pop */
}

/**
 * @brief 退出最近的禁用作用域。
 *
 * 仅当对应标记为真时才把深度减一，`false` 压入的层级
 * 因此不影响计数；栈空时安全无操作。
 *
 * @param ui 上下文，不可为 NULL
 */
void cui_pop_disabled(cui_ctx *ui) {
    if (ui->disabled_overflow > 0) ui->disabled_overflow--;
    else if (ui->disabled_n > 0 && ui->disabled_stack[--ui->disabled_n]) ui->disabled_depth--;
}
/* click-on-press：全局开关 + 作用域栈（v1.6 60f8253/1ebedae；标题栏窗口按钮用） */
void cui_set_click_on_press(cui_ctx *ui, bool enabled) { ui->click_on_press = enabled; }
bool cui_is_click_on_press(cui_ctx *ui) {
    return ui->click_on_press_n > 0 ? ui->click_on_press_stack[ui->click_on_press_n - 1] : ui->click_on_press;
}
void cui_push_click_on_press(cui_ctx *ui, bool enabled) {
    if (ui->click_on_press_n < CUI_COUNTOF(ui->click_on_press_stack)) ui->click_on_press_stack[ui->click_on_press_n++] = enabled;
    else ui->click_on_press_overflow++;
}
void cui_pop_click_on_press(cui_ctx *ui) {
    if (ui->click_on_press_overflow > 0) ui->click_on_press_overflow--;
    else if (ui->click_on_press_n > 0) ui->click_on_press_n--;
}

/* ------------------------------------------------------------------------ */
/* 输入 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 标记本帧有输入，并请求至少两帧重绘。
 *
 * 把 `settle_frames` 提到 2，使输入后的两帧都重绘（命中、
 * 悬停与焦点须在布局后才能确定），同时置 `input_this_frame`
 * 供宿主判断空闲。所有输入入口都调用它，重复调用无副作用。
 *
 * @param ui 上下文，不可为 NULL
 * @note 帧前调用同样有效：`settle_frames` 只在帧内递减。
 */
static void cui__poke(cui_ctx *ui) { ui->settle_frames = CUI_MAX(ui->settle_frames, 2); ui->input_this_frame = true; }

/**
 * @brief 安装或注销应用级输入捕获钩子。
 *
 * 钩子在旧式聚合之前逐个事件调用，返回 true 即消费，其余逻辑跳过。
 * 回调内不得构建 UI、注入输入或再次修改钩子；需要保留的文本要自行复制。
 *
 * @param ui 上下文，不可为 NULL
 * @param hook 捕获回调；传 NULL 表示注销
 * @param user 原样传给 hook 的不透明指针；hook 为 NULL 时清空
 */
void cui_set_input_hook(cui_ctx *ui, cui_input_hook_fn hook, void *user) {
    ui->component_input.capture = hook;
    ui->component_input.user = hook ? user : NULL;
}

/**
 * @brief 把事件交给捕获钩子并报告是否已被消费。
 *
 * 被消费时顺带把 settle_frames 抬到至少 2、置 input_this_frame，
 * 保证宿主再绘一帧以反映组件缓存被钩子改动后的状态。
 *
 * @param ui 上下文
 * @param event 借用的事件，仅回调期间有效
 * @return 钩子返回 true 时为 true；未装钩子或钩子拒绝时为 false
 * @note 各 cui_input_* 入口先调用它，返回 true 即提前退出。
 */
static bool cui__input_handled(cui_ctx *ui, const cui_input_event *event) {
    if (!ui->component_input.capture || !ui->component_input.capture(ui, event, ui->component_input.user)) return false;
    cui__poke(ui);
    return true;
}

/**
 * @brief 记录指针位置，必要时标记本帧有输入。
 *
 * 仅在坐标变化或指针刚从窗口外回来时置脏，因此机械重复的移动事件
 * 不会让宿主多绘一帧。坐标原点在窗口左上角。
 *
 * @param ui 上下文
 * @param x 指针横坐标，逻辑点
 * @param y 指针纵坐标，逻辑点
 * @note 被输入钩子消费时不会更新位置。
 */
void cui_input_mouse_move(cui_ctx *ui, float x, float y) {
    const cui_input_event event = { .kind = CUI_INPUT_MOUSE_MOVE, .position = {x, y} };
    if (cui__input_handled(ui, &event)) return;
    if (x != ui->mx || y != ui->my || !ui->mouse_inside) cui__poke(ui);
    ui->mx = x; ui->my = y; ui->mouse_inside = true;
}

/**
 * @brief 标记指针离开窗口，并把它移出所有命中区。
 *
 * 位置被设为 -1e6，因此下一帧的命中测试不会命中任何节点，悬停高亮与
 * 按下状态随之中断，无需组件自己感知指针离开。
 *
 * @param ui 上下文
 */
void cui_input_mouse_leave(cui_ctx *ui) {
    const cui_input_event event = { .kind = CUI_INPUT_MOUSE_LEAVE };
    if (cui__input_handled(ui, &event)) return;
    ui->mouse_inside = false;
    ui->mx = ui->my = -1e6f;
    cui__poke(ui);
}

/**
 * @brief 用帧时钟结算挂起的左键按压，得出连击数。
 *
 * 挂起按压在时钟推进之前收集：与上次点击间隔小于 0.4 秒、且落点相距
 * 不足 5 个逻辑点（平方距离 < 25）时累加，否则以本次计数重新开始。
 * 结算后写入 click_count 与上次点击的时间、位置，并清空挂起记录。
 *
 * @param ui 上下文
 * @note 帧内按下左键会立刻调用一次，避免 begin_frame 覆盖同帧的点击。
 */
static void cui__flush_clicks(cui_ctx *ui) {
    if (!ui->pending_clicks.count) return;
    float dx = ui->pending_clicks.first_x - ui->last_click_x;
    float dy = ui->pending_clicks.first_y - ui->last_click_y;
    if (!ui->pending_clicks.restarted && ui->time - ui->last_click_time < 0.4 && dx * dx + dy * dy < 25)
        ui->click_count += ui->pending_clicks.count;
    else ui->click_count = ui->pending_clicks.count;
    ui->last_click_time = ui->time;
    ui->last_click_x = ui->pending_clicks.last_x;
    ui->last_click_y = ui->pending_clicks.last_y;
    ui->pending_clicks.count = 0;
    ui->pending_clicks.restarted = false;
}

/**
 * @brief 更新鼠标按键状态并登记连击候选。
 *
 * 按下沿置 mpressed，左键额外记录按下位置与连击序列；抬起沿置
 * mreleased，左键记录抬起位置供释放时的命中判定使用。
 * 连击计数不在这里定论，统一由 cui__flush_clicks 结算。
 *
 * @param ui 上下文
 * @param b 按键，仅接受 0..2（左、右、中），越界直接忽略
 * @param down true 为按下，false 为抬起
 * @note 对已按住的键重复收到按下不会产生新的按下沿。
 */
void cui_input_mouse_button(cui_ctx *ui, cui_mouse_button b, bool down) {
    if ((int)b < 0 || (int)b > 2) return;
    const cui_input_event event = { .kind = CUI_INPUT_MOUSE_BUTTON, .button = b, .down = down };
    if (cui__input_handled(ui, &event)) return;
    cui__poke(ui);
    if (down && !ui->mdown[b]) {
        ui->mpressed[b] = true;
        if (b == CUI_MOUSE_LEFT) {
            ui->press_x = ui->mx; ui->press_y = ui->my;
            if (!ui->pending_clicks.count) {
                ui->pending_clicks.first_x = ui->mx;
                ui->pending_clicks.first_y = ui->my;
            } else {
                float dx = ui->mx - ui->pending_clicks.last_x, dy = ui->my - ui->pending_clicks.last_y;
                if (dx * dx + dy * dy >= 25) {
                    ui->pending_clicks.count = 0;
                    ui->pending_clicks.restarted = true;
                }
            }
            ui->pending_clicks.count++;
            ui->pending_clicks.last_x = ui->mx;
            ui->pending_clicks.last_y = ui->my;
            if (ui->in_frame) cui__flush_clicks(ui);
        }
    }
    if (!down && ui->mdown[b]) {
        ui->mreleased[b] = true;
        if (b == CUI_MOUSE_LEFT) { ui->release_x = ui->mx; ui->release_y = ui->my; }
    }
    ui->mdown[b] = down;
}

/**
 * @brief 累加滚轮增量，等待本帧的滚动区域消费。
 *
 * 增量以行为单位，正的 dy 表示向上滚动；同一帧的多次滚动累加。
 * 目标区域在 cui__compute_hot 中按上一帧的命中择优，随后由组件取走，
 * 帧末清零。因此累加值保留符号，方向判定延迟到命中选择阶段。
 *
 * @param ui 上下文
 * @param dx 水平增量，行为单位，正数向右
 * @param dy 垂直增量，行为单位，正数向上
 */
void cui_input_scroll(cui_ctx *ui, float dx, float dy) {
    const cui_input_event event = { .kind = CUI_INPUT_SCROLL, .delta = {dx, dy} };
    if (cui__input_handled(ui, &event)) return;
    ui->scroll_dx += dx;
    ui->scroll_dy += dy;
    cui__poke(ui);
}

/* ---- 多点触控 ---- */

/**
 * @brief 判断手指编号是否落在有效触点槽内。
 *
 * @param finger 平台上报的手指编号，有效范围 0..CUI_TOUCH_MAX-1
 * @return 编号有效时为 true；负数或超出上限为 false
 */
static bool cui__touch_slot(int finger) { return finger >= 0 && finger < CUI_TOUCH_MAX; }

/**
 * @brief 选出 -1 查询所代表的那个触点。
 *
 * 优先取最早落下且仍按住的手指；若都已抬起，则取本帧最早落下并抬起的
 * 手指，使最后一根手指抬起的帧仍能定位这次点按。
 *
 * @param ui 上下文
 * @return 触点槽索引；既无按住也无刚抬起的触点时为 -1
 * @note 落下顺序取自 tland 的单调序号，不受槽位编号影响。
 */
static int cui__touch_first(cui_ctx *ui) {
    int best = -1, lifted = -1;
    for (int i = 0; i < CUI_TOUCH_MAX; i++) {
        if (ui->tdown[i] && (best < 0 || ui->tland[i] < ui->tland[best])) best = i;
        if (ui->treleased[i] && (lifted < 0 || ui->tland[i] < ui->tland[lifted])) lifted = i;
    }
    return best >= 0 ? best : lifted;
}

/**
 * @brief 上报一根手指的按下或抬起。
 *
 * 按下沿置 tpressed 并记下落下序号，供挑选第一触点；抬起沿置
 * treleased。抬起帧仍写入最后位置，以便在落点处完成一次点按。
 *
 * @param ui 上下文
 * @param finger 手指编号，有效范围 0..CUI_TOUCH_MAX-1，越界忽略
 * @param down true 为按下，false 为抬起
 * @param x 落点横坐标，逻辑点
 * @param y 落点纵坐标，逻辑点
 * @note 对已按住的手指重复按下不会产生新的按下沿。
 */
void cui_input_touch(cui_ctx *ui, int finger, bool down, float x, float y) {
    if (!cui__touch_slot(finger)) return;
    const cui_input_event event = { .kind = CUI_INPUT_TOUCH, .finger = finger, .position = {x, y}, .down = down };
    if (cui__input_handled(ui, &event)) return;
    cui__poke(ui);
    if (down && !ui->tdown[finger]) { ui->tpressed[finger] = true; ui->tland[finger] = ui->tland_seq++; }
    if (!down && ui->tdown[finger]) ui->treleased[finger] = true;
    if (down || ui->tdown[finger]) { ui->tx[finger] = x; ui->ty[finger] = y; }   /* 其抬起位置在本帧仍可读 */
    ui->tdown[finger] = down;
}

/**
 * @brief 更新一根已按住手指的位置。
 *
 * 只对当前按住的槽生效，未按下时静默丢弃；位置没有变化则不置脏，
 * 避免平台的高频采样白白触发重绘。
 *
 * @param ui 上下文
 * @param finger 手指编号，有效范围 0..CUI_TOUCH_MAX-1，越界忽略
 * @param x 新横坐标，逻辑点
 * @param y 新纵坐标，逻辑点
 */
void cui_input_touch_move(cui_ctx *ui, int finger, float x, float y) {
    if (!cui__touch_slot(finger)) return;
    const cui_input_event event = { .kind = CUI_INPUT_TOUCH_MOVE, .finger = finger, .position = {x, y}, .down = true };
    if (cui__input_handled(ui, &event)) return;
    if (!ui->tdown[finger]) return;
    if (x != ui->tx[finger] || y != ui->ty[finger]) cui__poke(ui);
    ui->tx[finger] = x; ui->ty[finger] = y;
}

/**
 * @brief 以抬起语义结束一根被系统手势夺走的手指。
 *
 * 复用 cui_input_touch 的抬起路径并保留原位置，因此仍会置抬起沿，
 * 让拖拽类组件能正常收尾，而不必区分手势夺走与主动抬手。
 *
 * @param ui 上下文
 * @param finger 手指编号，有效范围 0..CUI_TOUCH_MAX-1，越界忽略
 * @note 调用方应把这次收尾当作取消，而不是一次有效点按。
 */
void cui_input_touch_cancel(cui_ctx *ui, int finger) {
    if (!cui__touch_slot(finger)) return;
    cui_input_touch(ui, finger, false, ui->tx[finger], ui->ty[finger]);
}

/**
 * @brief 统计本帧按住的手指数量。
 *
 * @param ui 上下文
 * @return 0..CUI_TOUCH_MAX 之间的按住触点数
 */
int cui_touch_count(cui_ctx *ui) {
    int n = 0;
    for (int i = 0; i < CUI_TOUCH_MAX; i++) n += ui->tdown[i];
    return n;
}

/**
 * @brief 查询某根手指是否按住。
 *
 * @param ui 上下文
 * @param finger 手指编号；传 -1 表示取代表触点（见 cui__touch_first）
 * @return 按住为 true；编号无效或无活动触点时为 false
 */
bool cui_touch_down(cui_ctx *ui, int finger) {
    if (finger < 0) finger = cui__touch_first(ui);
    return cui__touch_slot(finger) && ui->tdown[finger];
}

/**
 * @brief 查询某根手指是否在本帧落下。
 *
 * @param ui 上下文
 * @param finger 手指编号；传 -1 表示取代表触点
 * @return 本帧落下为 true，该标志在 cui_end_frame 之后清除
 * @note 与按键一样是每帧标志，同一帧内可重复查询。
 */
bool cui_touch_pressed(cui_ctx *ui, int finger) {
    if (finger < 0) finger = cui__touch_first(ui);
    return cui__touch_slot(finger) && ui->tpressed[finger];
}

/**
 * @brief 查询某根手指是否在本帧抬起。
 *
 * @param ui 上下文
 * @param finger 手指编号；传 -1 表示取代表触点
 * @return 本帧抬起为 true，帧末清除
 */
bool cui_touch_released(cui_ctx *ui, int finger) {
    if (finger < 0) finger = cui__touch_first(ui);
    return cui__touch_slot(finger) && ui->treleased[finger];
}

/**
 * @brief 读取某根手指的最后位置。
 *
 * 按住或本帧刚抬起的手指返回其记录位置；其余情况返回 (-1e6, -1e6)，
 * 让直接拿坐标做命中测试的调用方自然落空。
 *
 * @param ui 上下文
 * @param finger 手指编号；传 -1 表示取代表触点
 * @return 逻辑点坐标；无有效触点时为 (-1e6, -1e6)
 */
cui_vec2 cui_touch_pos(cui_ctx *ui, int finger) {
    cui_vec2 v = { -1e6f, -1e6f };
    if (finger < 0) finger = cui__touch_first(ui);   /* 最先落下的触点 */
    if (cui__touch_slot(finger) && (ui->tdown[finger] || ui->treleased[finger])) { v.x = ui->tx[finger]; v.y = ui->ty[finger]; }
    return v;
}

/**
 * @brief 更新物理按键与修饰键状态，并报告是否重复按下。
 *
 * 先采样 mods 再改写 kdown；抬起时顺带清掉该键的默认动作屏蔽位。
 * 无论键值是否有效都会置脏，保证按键变化总能驱动一帧重绘。
 *
 * @param ui 上下文
 * @param event 借用的事件，key 与 mods 已填好
 * @return 按下发生在该键已按住时为 true（自动重复），否则 false
 * @note cui_input_key 会在抬起事件后恢复此前的 mods，此处只管采样。
 */
static bool cui__key_state(cui_ctx *ui, const cui_input_event *event) {
    bool valid = event->key > 0 && event->key < CUI_KEY_COUNT;
    bool repeat = valid && event->down && ui->kdown[event->key];
    ui->mods = event->mods;
    if (valid) {
        ui->kdown[event->key] = event->down;
        if (!event->down) ui->component_input.blocked_keys[event->key] = false;
    }
    cui__poke(ui);
    return repeat;
}

/**
 * @brief 记录本帧可参与默认动作的按键按下。
 *
 * kpressed 以 uint8_t 累加并封顶 255，使同一帧内的重复按下也能被
 * cui_key_pressed 观测到；键号非法或抬起事件直接忽略。
 *
 * @param ui 上下文
 * @param event 借用的事件
 * @note 与物理状态 kdown 分开维护，被屏蔽的键不会在此累加。
 */
static void cui__key_action(cui_ctx *ui, const cui_input_event *event) {
    if (event->key > 0 && event->key < CUI_KEY_COUNT && event->down && ui->kpressed[event->key] < 255)
        ui->kpressed[event->key]++;
}

/**
 * @brief 上报一次按键的按下或抬起。
 *
 * 按下时采样修饰键；抬起事件沿用事件之前的 mods，避免松开 Ctrl 的那
 * 次事件把组合键读成普通键。key 为 CUI_KEY_NONE 时只更新修饰键。
 *
 * @param ui 上下文
 * @param key 键值；CUI_KEY_NONE 表示仅修饰键变化
 * @param down true 为按下，false 为抬起
 * @param mods 修饰键位掩码，取值见 cui_mod
 * @note 需要屏蔽已处理按键的路径走 cui_dispatch_input，不经过这里。
 */
void cui_input_key(cui_ctx *ui, cui_key key, bool down, int mods) {
    const cui_input_event event = { .kind = CUI_INPUT_KEY, .key = key, .down = down, .mods = mods };
    if (cui__input_handled(ui, &event)) return;
    /* 在选择性启用的分发之外，保持旧有的修饰键采样不变。 */
    int previous_mods = ui->mods;
    cui__key_state(ui, &event);
    if (!down && key != CUI_KEY_NONE) ui->mods = previous_mods;
    cui__key_action(ui, &event);
}

/**
 * @brief 上报文件拖拽是否悬停在窗口上方。
 *
 * 悬停时同步指针位置并标记指针在窗口内，让拖放区按悬停坐标高亮；
 * 非悬停时只清标志，保留最后坐标供放下事件参考。
 *
 * @param ui 上下文
 * @param hovering true 表示文件正悬停
 * @param x 悬停点横坐标，逻辑点
 * @param y 悬停点纵坐标，逻辑点
 */
void cui_input_file_hover(cui_ctx *ui, bool hovering, float x, float y) {
    ui->drag_hover = hovering;
    ui->drag_x = x; ui->drag_y = y;
    if (hovering) { ui->mx = x; ui->my = y; ui->mouse_inside = true; }
    cui__poke(ui);
}

/**
 * @brief 登记本帧从系统放下的文件路径。
 *
 * 路径以 UTF-8 复制进 drop_buf，偏移记入 drop_off；单帧最多保留 64
 * 个条目，计数超出后静默截断，缓冲按需倍增。放下会清除悬停标志并
 * 复位 drop_claimed，让拖放区重新认领本帧的文件。
 *
 * @param ui 上下文
 * @param paths 路径数组，逐项借用并复制，元素可为 NULL
 * @param count 数组长度，超过剩余条目容量时被截断
 * @param x 放下的横坐标，逻辑点
 * @param y 放下的纵坐标，逻辑点
 */
void cui_input_file_drop(cui_ctx *ui, const char *const *paths, int count, float x, float y) {
    ui->drag_hover = false;
    for (int i = 0; i < count && ui->drop_count < 64; i++) {
        if (!paths[i]) continue;
        size_t n = strlen(paths[i]) + 1;
        if (ui->drop_used + n > ui->drop_cap) {
            size_t cap = ui->drop_cap ? ui->drop_cap * 2 : 1024;
            while (cap < ui->drop_used + n) cap *= 2;
            ui->drop_buf = cui__realloc(ui, ui->drop_buf, cap);
            ui->drop_cap = cap;
        }
        memcpy(ui->drop_buf + ui->drop_used, paths[i], n);
        ui->drop_off[ui->drop_count++] = (int)ui->drop_used;
        ui->drop_used += n;
    }
    ui->drop_x = x; ui->drop_y = y;
    ui->mx = x; ui->my = y;
    ui->drop_claimed = false;
    cui__poke(ui);
}

/**
 * @brief 返回本帧尚可读取的放下文件数。
 *
 * @param ui 上下文
 * @return 文件数；已被拖放区认领后为 0
 */
int cui_dropped_file_count(cui_ctx *ui) { return ui->drop_claimed ? 0 : ui->drop_count; }

/**
 * @brief 按序号取出本帧放下的文件路径。
 *
 * @param ui 上下文
 * @param index 序号，有效范围 0..cui_dropped_file_count-1
 * @return 借用且以 NUL 结尾的 UTF-8 路径，仅帧内有效；越界返回 NULL
 * @note 返回值指向 ui->drop_buf，下次放下或上下文销毁后失效。
 */
const char *cui_dropped_file(cui_ctx *ui, int index) {
    if (index < 0 || index >= ui->drop_count) return NULL;
    return ui->drop_buf + ui->drop_off[index];
}

/**
 * @brief 查询文件是否正被拖到窗口上方。
 *
 * @param ui 上下文
 * @return 最近一次 cui_input_file_hover 报告悬停时为 true
 */
bool cui_file_drag_active(cui_ctx *ui) { return ui->drag_hover; }

/**
 * @brief 把一段已提交的 UTF-8 文本追加到帧输入缓冲。
 *
 * 控制字符（小于 32 及 127）被丢弃，这些按键走按键路径。缓冲上限
 * 255 字节，放不下时整段丢弃而不是截断，以免留下半个码点。
 *
 * @param ui 上下文
 * @param utf8 以 NUL 结尾的 UTF-8 文本，借用；NULL 时忽略
 * @note 文本只在当前帧可读，cui_end_frame 会清空长度与首字节。
 */
void cui_input_text(cui_ctx *ui, const char *utf8) {
    if (!utf8) return;
    const cui_input_event event = { .kind = CUI_INPUT_TEXT, .text = utf8 };
    if (cui__input_handled(ui, &event)) return;
    int n = (int)strlen(utf8);
    if (ui->text_in_len + n >= (int)sizeof(ui->text_in)) return;
    /* 丢弃控制字符；按键会处理这些 */
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)utf8[i];
        if (c < 32 || c == 127) continue;
        ui->text_in[ui->text_in_len++] = (char)c;
    }
    ui->text_in[ui->text_in_len] = 0;
    cui__poke(ui);
}

/**
 * @brief 上报窗口焦点变化，并在失焦时复位输入状态。
 *
 * 失焦会清空 kdown 与按键屏蔽表，把按住的键与鼠标键视为抬起（左键在
 * 指针最后位置记录抬起坐标），并清掉 mods，防止窗口切走后交互卡住。
 *
 * @param ui 上下文
 * @param focused true 为获得焦点，false 为失去焦点
 * @note 事件仍先经过输入钩子，宿主可据此提前接管。
 */
void cui_input_focus(cui_ctx *ui, bool focused) {
    const cui_input_event event = { .kind = CUI_INPUT_FOCUS, .focused = focused };
    if (cui__input_handled(ui, &event)) return;
    ui->window_focused = focused;
    if (!focused) {
        memset(ui->kdown, 0, sizeof ui->kdown);
        memset(ui->component_input.blocked_keys, 0, sizeof ui->component_input.blocked_keys);
        /* 按住的左键视为在指针最后出现的位置释放 */
        if (ui->mdown[CUI_MOUSE_LEFT]) { ui->release_x = ui->mx; ui->release_y = ui->my; }
        for (int i = 0; i < 3; i++) { if (ui->mdown[i]) ui->mreleased[i] = true; ui->mdown[i] = false; }
        ui->mods = 0;
    }
    cui__poke(ui);
}

/**
 * @brief 查询某键是否在本帧按下（含自动重复）。
 *
 * @param ui 上下文
 * @param k 键值，有效范围 1..CUI_KEY_COUNT-1
 * @return 本帧按下为 true，帧末清零
 * @note 应用级快捷键应改用 cui_shortcut，它会一并校验修饰键。
 */
bool cui_key_pressed(cui_ctx *ui, cui_key k) { return k > 0 && k < CUI_KEY_COUNT && ui->kpressed[k] > 0; }

/**
 * @brief 查询某键的物理按住状态。
 *
 * @param ui 上下文
 * @param k 键值，有效范围 1..CUI_KEY_COUNT-1
 * @return 按住为 true；窗口失焦会把它清为 false
 * @note 这是物理状态，不反映该键是否已被组件消费。
 */
bool cui_key_down(cui_ctx *ui, cui_key k) { return k > 0 && k < CUI_KEY_COUNT && ui->kdown[k]; }

/**
 * @brief 返回最近一次按键事件采样到的修饰键。
 *
 * @param ui 上下文
 * @return cui_mod 位掩码；尚未收到按键事件时为 0
 */
int cui_key_mods(cui_ctx *ui) { return ui->mods; }

/**
 * @brief 判断某个修饰键组合是否在本帧按下。
 *
 * 只比较 Shift、Ctrl、Alt、Super 四位，忽略 CapsLock 等无关位；多按了
 * 无关的修饰键会使匹配失败，因此 Ctrl+Shift+K 不会误判为 Ctrl+K。
 *
 * @param ui 上下文
 * @param mods 要求的修饰键掩码，如 CUI_MOD_PRIMARY 按位或
 * @param key 主键
 * @return 本帧按下且修饰键恰好匹配时为 true
 */
bool cui_shortcut(cui_ctx *ui, int mods, cui_key key) {
    int relevant = CUI_MOD_SHIFT | CUI_MOD_CTRL | CUI_MOD_ALT | CUI_MOD_SUPER;
    return cui_key_pressed(ui, key) && (ui->mods & relevant) == mods;
}

/**
 * @brief 返回指针在本帧的位置。
 *
 * @param ui 上下文
 * @return 逻辑点坐标；指针在窗口外时为 (-1e6, -1e6)
 */
cui_vec2 cui_mouse_pos(cui_ctx *ui) { cui_vec2 v = { ui->mx, ui->my }; return v; }

/**
 * @brief 查询某个鼠标键当前是否按住。
 *
 * 只看本帧输入的按住状态，不区分指针落在哪个控件上。
 * 键号越界时静默返回 false，以便调用方直接传入事件里的按键。
 *
 * @param ui 上下文，不可为 NULL
 * @param b 鼠标键，取值 0..2（左/右/中）
 * @return 该键按住为 true；越界或未按下为 false
 */
bool cui_mouse_down(cui_ctx *ui, cui_mouse_button b) { return (int)b >= 0 && (int)b < 3 && ui->mdown[b]; }

/**
 * @brief 查询某个鼠标键本帧是否刚按下。
 *
 * 只在按下的那一帧为真；`cui_end_frame` 会清零 `ui->mpressed`，
 * 所以必须在帧内查询，帧外永远读到 false。
 *
 * @param ui 上下文，不可为 NULL
 * @param b 鼠标键，取值 0..2（左/右/中）
 * @return 本帧刚按下为 true；越界或未按下为 false
 */
bool cui_mouse_clicked(cui_ctx *ui, cui_mouse_button b) { return (int)b >= 0 && (int)b < 3 && ui->mpressed[b]; }
bool cui_mouse_double_clicked(cui_ctx *ui, cui_mouse_button b) {
    return (int)b >= 0 && (int)b < 3 && ui->mpressed[b] && ui->click_count >= 2;
}

/**
 * @brief 取走路由到某画布的滚轮增量。
 *
 * 仅交付已由 `cui__compute_hot` 定向到 `id` 的滚轮，两个轴一起给出；
 * 取走后清零，避免同一增量被两个画布重复消费。禁用的画布不接收输入，
 * 包括它刚被禁用的那一帧（此时滚轮仍按上一帧的区域定位）。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 滚动画布的 id；0 表示无主，直接失败
 * @param delta 输出增量，单位逻辑点；可为 NULL，此时只吞掉增量
 * @return 交付了增量为 true；id 不匹配、被禁用或无增量为 false
 */
bool cui_wheel_take(cui_ctx *ui, cui_id id, cui_vec2 *delta) {
    /* 禁用的画布不接收任何输入，在它变为禁用的那一帧也一样，此时滚轮是依据上一
     * 帧的区域定位的 */
    if (!id || cui_is_disabled(ui) || ui->scroll_target != id || (ui->scroll_dx == 0 && ui->scroll_dy == 0)) return false;
    if (delta) { delta->x = ui->scroll_dx; delta->y = ui->scroll_dy; }
    ui->scroll_dx = ui->scroll_dy = 0;   /* 已消费 */
    return true;
}

/**
 * @brief 本帧是否有编辑框正在接收键盘输入。
 *
 * 以 `ui->edit` 非空为准，由文本控件在帧内设置；宿主可据此弹出软键盘。
 *
 * @param ui 上下文，不可为 NULL
 * @return 存在活动编辑框为 true
 */
bool cui_wants_keyboard(cui_ctx *ui) { return ui->edit != NULL; }

/**
 * @brief 本帧是否有控件需要鼠标悬停或按住状态。
 *
 * `ui->hot` 或 `ui->active` 非零即视为需要；宿主可据此保持指针采样。
 *
 * @param ui 上下文，不可为 NULL
 * @return 需要鼠标状态为 true；指针不在任何控件上为 false
 */
bool cui_wants_mouse(cui_ctx *ui) { return ui->hot != 0 || ui->active != 0; }

/**
 * @brief 无条件写入期望的光标形状。
 *
 * 内部入口，不做范围校验，供库内已确认合法的调用点使用；
 * 对外请用带校验的 `cui_set_cursor`。
 *
 * @param ui 上下文，不可为 NULL
 * @param c 光标枚举，调用方须保证取值合法
 */
void cui__set_cursor(cui_ctx *ui, cui_cursor c) { ui->cursor = c; }

/**
 * @brief 设置本帧期望的鼠标光标。
 *
 * 帧开始时已重置为箭头，故最后一次设置生效，由 `cui_end_frame` 一次性
 * 提交给平台，避免同一帧内多次切换造成抖动。
 *
 * @param ui 上下文，不可为 NULL
 * @param c 光标枚举，越界值被忽略
 * @note 需在帧内调用；帧外设置会在下一帧开头被清回箭头
 */
void cui_set_cursor(cui_ctx *ui, cui_cursor c) {
    if ((int)c >= 0 && c < CUI_CURSOR_COUNT) cui__set_cursor(ui, c);
}

/* ------------------------------------------------------------------------ */
/* 交互 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 消费路由到某控件的垂直滚轮量。
 *
 * 纵向与横向分量分开结算，页面内的横向条带（标签页、看板）因此只吃 X。
 * 若该控件已是 `ui->scroll_target` 就走主通道，否则读取
 * `cui__compute_hot` 预留在 `CUI__VERTICAL_WHEEL_STATE` 里的增量；
 * 两条路都只在本帧有效。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 目标控件 id，用于定位其状态槽
 * @return 垂直增量，单位逻辑点；本帧无预留时为 0
 */
float cui__take_vertical_wheel(cui_ctx *ui, cui_id id) {
    if (ui->scroll_target == id) {
        float delta = ui->scroll_dy;
        ui->scroll_dy = 0;
        return delta;
    }
    cui__vertical_wheel *vertical = cui__state_lazy(ui, id ^ CUI__VERTICAL_WHEEL_STATE, sizeof *vertical, false);
    if (!vertical || vertical->frame != ui->frame) return 0;
    float delta = vertical->delta;
    vertical->delta = 0;
    return delta;
}

/**
 * @brief 按上一帧命中表解析悬停与滚轮目标。
 *
 * 在构建任何控件之前调用，只读上一帧的 `prev_hits`，本帧布局尚未参与。
 * 自最内层向外遍历：最深的可交互命中成为 `ui->hot`；滚轮交给在该方向上
 * 还有余量的最内层滚动区，从而不让横向条带吞掉页面纵向滚动。
 * Shift 会把纵向滚轮改判为横向；遇到遮挡块即停止。
 *
 * @param ui 上下文，不可为 NULL
 * @note 首帧命中表为空，`ui->hot` 与 `ui->scroll_target` 必为 0
 * @note 可能把 `ui->scroll_dy` 清零并写入垂直滚轮预留状态
 */
static void cui__compute_hot(cui_ctx *ui) {
    ui->hot = 0; ui->hot_layer = 0; ui->scroll_target = 0;
    if (!ui->mouse_inside) return;
    bool found_hot = false, fits = false;
    /* 滚轮交给能朝该方向移动的最内层滚动区域，因此页面内的横向条带（标签页、看
     * 板）不会吞掉页面滚动 */
    bool shift = (ui->mods & CUI_MOD_SHIFT) != 0;
    bool want_x = ui->scroll_dx != 0 || (shift && ui->scroll_dy != 0);
    bool want_y = ui->scroll_dy != 0 && !want_x;
    uint32_t wheel = !shift && ui->scroll_dy != 0
        ? (ui->scroll_dy > 0 ? CUI_HIT_WHEEL_UP : CUI_HIT_WHEEL_DOWN) : 0;
    for (int i = ui->prev_hit_count - 1; i >= 0; i--) {
        cui_hit *h = &ui->prev_hits[i];
        if (!cui__rect_contains(h->rect, ui->mx, ui->my)) continue;
        if (!fits && (h->flags & wheel)) {
            if (want_x) {
                /* 外层滚动视图先构建，必须只看到 X。 */
                cui__vertical_wheel *vertical = cui_state(ui, h->id ^ CUI__VERTICAL_WHEEL_STATE, sizeof *vertical);
                *vertical = (cui__vertical_wheel){ ui->frame, ui->scroll_dy };
                ui->scroll_dy = 0;
                wheel = 0;
            } else {
                ui->scroll_target = h->id;
                fits = true;
            }
        }
        if ((h->flags & (CUI_NF_SCROLL_X | CUI_NF_SCROLL_Y)) && !fits) {
            cui_scroll_state *ss = cui_state(ui, h->id, sizeof *ss);
            bool can = (want_x && (h->flags & CUI_NF_SCROLL_X) && ss->content_w > ss->view_w + 0.5f) ||
                       (want_y && (h->flags & CUI_NF_SCROLL_Y) && ss->content_h > ss->view_h + 0.5f);
            if (!ui->scroll_target || can) ui->scroll_target = h->id;
            fits = can || (!want_x && !want_y);
        }
        if (!found_hot && (h->flags & (CUI_NF_INTERACTIVE | CUI_NF_BLOCKER | CUI_NF_HIT_OPAQUE))) {
            if (h->flags & CUI_NF_INTERACTIVE) ui->hot = h->id;
            ui->hot_layer = h->layer;
            found_hot = true;
        }
        if (h->flags & CUI_NF_BLOCKER) break;
        if (found_hot && fits) break;
    }
}

/**
 * @brief 判断某图层是否落在给定模态的 Tab 作用域内。
 *
 * 弹出层有自己的图层，但 Tab 焦点应留在其模态内，因此沿 `parent_layer`
 * 逐级上溯直到撞上模态层或断链。上溯深度以 `ui->popup_count` 封顶，
 * 避免父链成环时死循环。
 *
 * @param ui 上下文，不可为 NULL
 * @param layer 待检查的图层 id
 * @param modal 模态图层 id
 * @return 在同一作用域链上为 true；父链断裂或超深为 false
 */
/* 判断图层是否落在模态作用域链上（v1.6 052629d/194b7b3/c1993e9 焦点归还共用）。
 * closed_popups=true 时把本帧已关闭的弹出层也视为链上一环（关闭按钮同帧关掉弹层与模态）。 */
bool cui__layer_in_modal(cui_ctx *ui, cui_id layer, cui_id modal, bool closed_popups) {
    for (int depth = 0; depth <= ui->popup_count; depth++) {
        if (layer == modal) return true;
        cui_popup *popup = cui__popup_get(ui, layer, false);
        if (!popup || (!popup->open && !closed_popups)) return false;
        layer = popup->parent_layer;
    }
    return false;
}

static bool cui__tab_layer_in_modal(cui_ctx *ui, cui_id layer, cui_id modal) {
    return cui__layer_in_modal(ui, layer, modal, false);
}

/**
 * @brief 处理 Tab 与 Shift+Tab 的焦点切换。
 *
 * 候选取自上一帧的焦点顺序，并且只保留当前模态内、或当前活动作用域内
 * 的条目，所以焦点不会跳进已关闭或不活动的层。Ctrl+Tab 留给应用，
 * `tab_owner` 为本帧焦点时也不切换（代码编辑器要自己吞掉 Tab）。
 *
 * @param ui 上下文，不可为 NULL
 * @param tab_owner 本帧声明独占 Tab 的控件 id，可为 0
 * @note 须在 `cui_end_frame` 之前、上一帧焦点顺序仍完整时调用
 * @note 切换成功会清空 `ui->kpressed[CUI_KEY_TAB]`，防止同帧重复切换
 */
static void cui__keyboard_tab(cui_ctx *ui, cui_id tab_owner) {
    bool tab_kept = tab_owner && tab_owner == ui->focus;   /* 代码编辑器输入 Tab */
    if (cui_key_pressed(ui, CUI_KEY_TAB) && !(ui->mods & CUI_MOD_CTRL) && ui->prev_focus_count > 0 && !tab_kept) {
        int n = 0, cur = -1;
        int *cand = cui__frame_alloc(ui, sizeof *cand * (size_t)ui->prev_focus_count);
        for (int i = 0; i < ui->prev_focus_count; i++) {
            const cui__focus_entry *entry = &ui->prev_focus_order[i];
            if (ui->prev_modal.id) {
                if (!cui__tab_layer_in_modal(ui, entry->layer, ui->prev_modal.id)) continue;
            } else if (entry->scope.inactive || entry->scope.id != ui->prev_active_focus_scope) continue;
            if (entry->id == ui->focus) cur = n;
            cand[n++] = i;
        }
        if (n > 0) {
            int dir = (ui->mods & CUI_MOD_SHIFT) ? -1 : 1;
            int idx = cur < 0 ? (dir > 0 ? 0 : n - 1) : (cur + dir + n) % n;
            const cui__focus_entry *entry = &ui->prev_focus_order[cand[idx]];
            ui->focus = entry->id;
            ui->component_input.focus_owner = entry->component_input ? entry->id : 0;
            ui->focus_visible = true;
        }
        ui->kpressed[CUI_KEY_TAB] = 0;
    }
}

/**
 * @brief 请求把键盘焦点交给某个输入组件。
 *
 * 只记录请求，真正生效在 `cui_end_frame` 的统一提交阶段，因此帧内任意
 * 时刻都能提出，也可以在组件尚未构建时提出。请求针对完整提交而非
 * 半成品帧。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 目标组件 id；0 表示不请求
 * @note 同帧多次调用只有最后一次有效
 */
void cui_request_component_focus(cui_ctx *ui, cui_id id) { ui->component_input.focus_request = id; }

/**
 * @brief 查询该组件本帧是否独占键盘输入。
 *
 * 需同时满足：窗口有焦点、`ui->focus` 与焦点所有者都是它、且它所在图层
 * 没有被更高 z 的弹出层覆盖。帧内查询用上一帧的焦点表，帧外用本帧已提交
 * 的那一份，因为帧内序列表还在填充中。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 组件 id；0 直接返回 false
 * @return 独占键盘为 true；未聚焦、被覆盖或窗口失焦为 false
 */
bool cui_component_has_input(cui_ctx *ui, cui_id id) {
    if (!id || !ui->window_focused || ui->focus != id || ui->component_input.focus_owner != id) return false;
    int count = ui->in_frame ? ui->prev_focus_count : ui->focus_count;
    const cui__focus_entry *order = ui->in_frame ? ui->prev_focus_order : ui->focus_order;
    cui_modal_layer modal = ui->in_frame ? ui->prev_modal : ui->modal;
    for (int i = 0; i < count; i++) if (order[i].id == id && order[i].component_input) {
        cui_id layer = order[i].layer;
        if (modal.id && !cui__tab_layer_in_modal(ui, layer, modal.id)) return false;
        int z = layer == modal.id ? modal.z : 0;
        for (int p = 0; p < ui->popup_count; p++)
            if (ui->popups[p].id == layer) z = ui->popups[p].z;
        for (int p = 0; p < ui->popup_count; p++)
            if (ui->popups[p].open && ui->popups[p].z > z) return false;
        return true;
    }
    return false;
}

/**
 * @brief 本帧的按键是否是按住后的自动重复。
 *
 * 由 `cui_dispatch_input` 在调用路由之前算好，对应最近一条按键事件；
 * 路由函数据此区分首次按下与长按重复，避免重复触发开合类动作。
 *
 * @param ui 上下文，不可为 NULL
 * @return 重复触发为 true
 */
bool cui_input_repeated(cui_ctx *ui) { return ui->component_input.repeated; }

/**
 * @brief 窗口当前是否拥有系统焦点。
 *
 * 由 `cui_input_focus` 维护；失焦时按键与鼠标按住状态被清空，
 * 组件路由也会被跳过，以防止后台窗口误响应残留的按键。
 *
 * @param ui 上下文，不可为 NULL
 * @return 有焦点为 true
 */
bool cui_window_focused(cui_ctx *ui) { return ui->window_focused; }

/**
 * @brief 查询按键是否按住且未被组件吞掉。
 *
 * 与 `cui_key_down` 的差别在于尊重 `component_input.blocked_keys`：
 * 已被路由消费的键不再触发快捷键，该封锁在按键抬起时解除。
 *
 * @param ui 上下文，不可为 NULL
 * @param key 键值，须在 1..`CUI_KEY_COUNT`-1 之间
 * @return 按住且未被封锁为 true
 */
bool cui_key_action_down(cui_ctx *ui, cui_key key) {
    return cui_key_down(ui, key) && !ui->component_input.blocked_keys[key];
}

/**
 * @brief 返回本帧持有键盘焦点的控件。
 *
 * 帧内随交互实时变化，帧末还可能被焦点请求改写，因此不要在帧内长期缓存。
 *
 * @param ui 上下文，不可为 NULL
 * @return 焦点控件 id；无焦点为 0
 */
cui_id cui_focused_id(cui_ctx *ui) { return ui->focus; }
/* 请求任意可聚焦控件的键盘焦点（该控件下次构建时生效；传 0 清除焦点）。v1.6 e961d50。 */
void cui_focus_id(cui_ctx *ui, cui_id id) {
    if (!ui) return;
    if (!id) {
        if (ui->focus) cui_request_redraw(ui);
        ui->focus = 0;
        ui->focus_next_request = 0;
        return;
    }
    if (ui->focus != id) cui_request_redraw(ui);
    ui->focus_next_request = id;
}
/* 上一帧 cui_title_bar 在 (x,y) 处是什么：caption 移动窗口 / maximize 按钮 / 其余 NONE。 */
cui_title_bar_hit cui_title_bar_hit_test(cui_ctx *ui, float x, float y) {
    /* 帧间列表保存上一帧；帧内（阻塞文件对话框期间窗口消息仍到来）保存再上一帧 */
    const cui_hit *hits = ui->in_frame ? ui->prev_hits : ui->hits;
    int count = ui->in_frame ? ui->prev_hit_count : ui->hit_count;
    uint64_t last = ui->in_frame ? ui->frame - 1 : ui->frame;
    const cui__title_bar_list *bar = ui->title_bar.now.frame == last ? &ui->title_bar.now
                                   : ui->title_bar.before.frame == last ? &ui->title_bar.before : NULL;
    if (!bar || ui->active) return CUI_TITLE_BAR_NONE;
    bool on_bar = false;
    for (int i = 0; i < bar->count && !on_bar; i++)
        on_bar = cui__rect_contains(cui__prev_rect(ui, bar->bars[i]), x, y);
    if (!on_bar) return CUI_TITLE_BAR_NONE;
    for (int i = count - 1; i >= 0; i--) {
        const cui_hit *h = &hits[i];
        if (!(h->flags & (CUI_NF_INTERACTIVE | CUI_NF_BLOCKER | CUI_NF_HIT_OPAQUE)) || !cui__rect_contains(h->rect, x, y)) continue;
        return h->id && h->id == bar->maximize ? CUI_TITLE_BAR_MAXIMIZE : CUI_TITLE_BAR_NONE;
    }
    return CUI_TITLE_BAR_CAPTION;
}

/**
 * @brief 把一条原始输入事件分发给组件路由。
 *
 * 先更新内部按键/焦点状态，再交给 `route`：返回 true 表示已消费，该键
 * 随后记入 `blocked_keys`，不再触发快捷键与 Tab 导航。焦点事件只走生命
 * 周期通知，改动仍由库内部完成。窗口失焦期间按键只做封锁记号，不分发。
 *
 * @param ui 上下文，不可为 NULL
 * @param event 输入事件，不可为 NULL
 * @param route 组件路由回调；可为 NULL，此时只维护内部状态
 * @param user 原样转交给 `route` 的不透明指针，可为 NULL
 * @note 逐条调用，不要在路由回调内部递归派发事件
 */
void cui_dispatch_input(cui_ctx *ui, const cui_input_event *event, cui_input_route_fn route, void *user) {
    ui->component_input.repeated = false;
    if (event->kind == CUI_INPUT_FOCUS) {
        cui_input_focus(ui, event->focused);
        if (route) route(ui, user, event); /* 仅生命周期 */
        return;
    }
    if (event->kind == CUI_INPUT_KEY) ui->component_input.repeated = cui__key_state(ui, event);
    if (!ui->window_focused) {
        if (event->kind == CUI_INPUT_KEY && event->key > 0 && event->key < CUI_KEY_COUNT && event->down)
            ui->component_input.blocked_keys[event->key] = true;
        return;
    }
    bool handled = route && route(ui, user, event);
    if (event->kind == CUI_INPUT_KEY) {
        bool valid = event->key > 0 && event->key < CUI_KEY_COUNT;
        if (handled && valid && event->down) ui->component_input.blocked_keys[event->key] = true;
        if (!handled && (!valid || !ui->component_input.blocked_keys[event->key])) {
            cui__key_action(ui, event);
            /* 后续的修饰键变化不得把先前的 Ctrl+Tab 变成 Tab。 */
            if (event->key == CUI_KEY_TAB && event->down)
                cui__keyboard_tab(ui, ui->component_input.previous_tab_owner);
        }
    } else if (!handled && event->kind == CUI_INPUT_TEXT) cui_input_text(ui, event->text);
}

/**
 * @brief 按命中与焦点状态结算控件的交互结果。
 *
 * 所有交互控件的统一入口：由 `ui->hot`、`ui->active`、`ui->focus` 与本帧
 * 输入推出悬停、按下、点击、双击、右击与焦点标志，并按 `flags` 维护焦点
 * 顺序。鼠标点击获得焦点时不显示焦点环，之后按 Enter/空格等键才显示；
 * 被更高 z 的弹出层覆盖时不给出 `keyboard_focused`。控件被禁用时清掉它
 * 持有的焦点与按下状态，返回全零。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 控件 id，须在本帧内唯一
 * @param flags `CUI_IF_*` 位掩码：可聚焦、可拖拽、留焦点、文本
 * @return 交互结果；所有字段为 false 表示本帧无任何交互
 */
cui_interact cui__interact(cui_ctx *ui, cui_id id, int flags) {
    cui_interact r;
    memset(&r, 0, sizeof r);
    if (cui_is_disabled(ui)) {
        if (ui->focus == id) ui->focus = 0;
        if (ui->active == id) ui->active = 0;
        return r;
    }
    if (flags & CUI_IF_FOCUSABLE) {
        CUI__GROW(ui, ui->focus_order, ui->focus_count, ui->focus_cap, 1);
        cui__focus_scope scope = { 0 };
        if (ui->focus_scope_depth) scope = ui->focus_scope_stack[ui->focus_scope_depth - 1];
        ui->focus_order[ui->focus_count++] = (cui__focus_entry){
            .id = id, .layer = ui->current_layer, .scope = scope, .component_input = (flags & CUI_IF_COMPONENT_INPUT) != 0
        };
        if (ui->focus_next_request == id) { ui->focus = id; ui->focus_next_request = 0; }
    }
    bool hovered = ui->hot == id && (ui->active == 0 || ui->active == id);
    bool click_on_press = cui_is_click_on_press(ui) && !(flags & CUI_IF_DRAG);
    r.hovered = hovered;
    if (hovered && ui->mpressed[CUI_MOUSE_LEFT]) {
        ui->active = id;
        ui->active_clicked = false;
        if (flags & CUI_IF_FOCUSABLE) { ui->focus = id; ui->focus_visible = false; }
        else if (!(flags & CUI_IF_KEEP_FOCUS)) { ui->focus = 0; }
        if (ui->click_count >= 2) r.double_clicked = true;
        if (click_on_press) {
            r.clicked = true;
            ui->active_clicked = true;
        }
    }
    if (hovered && ui->mpressed[CUI_MOUSE_RIGHT]) r.right_clicked = true;
    r.active = ui->active == id;
    r.pressed = r.active && (ui->mdown[CUI_MOUSE_LEFT] || ui->mpressed[CUI_MOUSE_LEFT]) && (hovered || (flags & CUI_IF_DRAG));
    if (ui->active == id && ui->mreleased[CUI_MOUSE_LEFT]) {
        r.released = true;
        if (hovered && !ui->active_clicked) r.clicked = true;
    }
    r.focused = ui->focus == id;
    if (r.focused && (flags & CUI_IF_COMPONENT_INPUT)) ui->component_input.focus_owner = id;
    /* 点击获得焦点时不显示焦点环；随后使用键盘才显示焦点环，按键作用于该控件，
     * 如同浏览器。弹出层已打开的触发器把按键让给弹出层。 */
    int my_z = 0;
    for (int i = 0; i < ui->popup_count; i++) if (ui->popups[i].id == ui->current_layer) my_z = ui->popups[i].z;
    bool covered = false;   /* 此控件上方打开的弹出层接管键盘 */
    for (int i = 0; i < ui->popup_count; i++) if (ui->popups[i].open && ui->popups[i].z > my_z) { covered = true; break; }
    r.keyboard_focused = r.focused && !covered;
    if (r.keyboard_focused && !ui->focus_visible && !(flags & CUI_IF_TEXT) &&
        (cui_key_pressed(ui, CUI_KEY_ENTER) || cui_key_pressed(ui, CUI_KEY_SPACE) || cui_key_pressed(ui, CUI_KEY_LEFT) ||
         cui_key_pressed(ui, CUI_KEY_RIGHT) || cui_key_pressed(ui, CUI_KEY_UP) || cui_key_pressed(ui, CUI_KEY_DOWN) ||
         cui_key_pressed(ui, CUI_KEY_HOME) || cui_key_pressed(ui, CUI_KEY_END)))
        ui->focus_visible = true;
    r.focus_visible = r.focused && ui->focus_visible;
    if (r.focused && ui->focus_visible && !(flags & CUI_IF_TEXT)) {
        if (cui_key_pressed(ui, CUI_KEY_ENTER) || cui_key_pressed(ui, CUI_KEY_SPACE)) {
            r.clicked = true;
            r.keyboard_activate = true;
        }
    }
    if (hovered && ui->active == 0) ui->hover_id_for_tooltip = id;
    return r;
}

/**
 * @brief 给节点打上可交互标记。
 *
 * 只改节点标志，不产生交互结果；命中测试据此把该节点写进下一帧的
 * `prev_hits`。`CUI_IF_FOCUSABLE` 会同时置位可聚焦标志，供 Tab 收集。
 *
 * @param ui 上下文，不可为 NULL
 * @param node 节点下标，须为有效节点
 * @param flags `CUI_IF_*` 位掩码
 */
void cui__mark_interactive(cui_ctx *ui, int node, int flags) {
    cui_node *n = cui__node(ui, node);
    n->flags |= CUI_NF_INTERACTIVE;
    if (flags & CUI_IF_FOCUSABLE) n->flags |= CUI_NF_FOCUSABLE;
}

/* ------------------------------------------------------------------------ */
/* 动画 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 用阻尼弹簧把标量推向目标值。
 *
 * 以 `duration`（先乘 `ui->theme.motion`）换算刚度，`bounce` 0..1 控制
 * 阻尼。积分用 `ui->step` 并按 1/240 秒细分、步长上限 0.1 秒，掉帧时也
 * 不会发散。收敛后吸附到目标并清零速度，否则置 `ui->animating`
 * 请求下一帧。
 *
 * @param ui 上下文，不可为 NULL
 * @param s 弹簧状态（位置与速度），由调用方持有，不可为 NULL
 * @param target 目标值，与 `s->x` 同单位
 * @param duration 秒；动效关闭时立即到位
 * @param bounce 0..1，0 为临界阻尼、越大越弹
 * @return 本帧推进后的当前值；已收敛时等于 `target`
 * @note 需逐帧调用，漏帧会让速度失去时间参照而突变
 */
float cui__spring(cui_ctx *ui, cui_spring *s, float target, float duration, float bounce) {
    float motion = ui->theme.motion;
    if (motion <= 0.0f || ui->frame <= 1) { s->x = target; s->v = 0; return target; }
    duration *= motion;
    float w = 2.0f * CUI_PI / duration;
    float k = w * w;
    float c = 2.0f * (1.0f - bounce) * w;
    float dt = ui->step;
    if (dt > 0.1f) dt = 0.1f;
    int steps = (int)ceilf(dt / (1.0f / 240.0f));
    if (steps < 1) steps = 1;
    float h = dt / (float)steps;
    for (int i = 0; i < steps; i++) {
        float a = -k * (s->x - target) - c * s->v;
        s->v += a * h;
        s->x += s->v * h;
    }
    float eps = 0.002f + 0.0005f * fabsf(target);
    if (fabsf(s->x - target) < eps && fabsf(s->v) < eps * 10.0f) { s->x = target; s->v = 0; }
    else ui->animating = true;
    return s->x;
}

/**
 * @brief 以指数逼近把值移向目标，轨迹与帧率无关。
 *
 * 用 `expf` 把再次逼近比例折算到本帧步长，高低帧率下走过的曲线一致；
 * 时长受 `ui->theme.motion` 缩放，动效关闭时直接赋值。逼近到 0.002 以内
 * 即吸附到目标，避免无限逼近。
 *
 * @param ui 上下文，不可为 NULL
 * @param x 被读写的当前值，不可为 NULL
 * @param target 目标值，与 `*x` 同单位
 * @param duration 秒，决定逼近快慢；动效关闭时立即到位
 * @return 本帧之后的当前值，等于 `*x`
 * @note 不持有状态，值本身必须由调用方跨帧保存
 */
float cui__tween(cui_ctx *ui, float *x, float target, float duration) {
    float motion = ui->theme.motion;
    if (motion <= 0.0f || ui->frame <= 1) { *x = target; return target; }
    duration *= motion;
    float a = 1.0f - expf(-ui->step * 4.6f / duration);
    *x += (target - *x) * a;
    if (fabsf(*x - target) < 0.002f) *x = target;
    else ui->animating = true;
    return *x;
}

typedef struct { cui_spring s; bool init; } cui__anim_state;

/**
 * @brief 按 id 记住并推进一个动画值。
 *
 * 等价于 0.4 秒、无回弹的弹簧；首帧直接落在目标值，控件首次出现时不会
 * 从 0 弹入。状态存于 `id ^ 0xA11A11u` 对应的状态槽，
 * 随 `cui__state_gc` 一并回收。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 控件的稳定 id，决定动画状态的归属
 * @param target 目标值，单位由调用方约定
 * @return 本帧的动画值
 * @note 同一 id 跨帧换目标会平滑过渡；换 id 等于重启动画
 */
float cui_animate(cui_ctx *ui, cui_id id, float target) {
    return cui_animate_spring(ui, id, target, 0.4f, 0.0f);
}

/**
 * @brief 带时长与回弹参数的 id 化弹簧动画。
 *
 * 首次调用用 `target` 初始化位置，所以控件刚出现时不会从零弹跳；
 * 其余积分与收敛语义同 `cui__spring`。
 *
 * @param ui 上下文，不可为 NULL
 * @param id 控件的稳定 id，决定动画状态的归属
 * @param target 目标值，单位由调用方约定
 * @param duration 秒，受 `ui->theme.motion` 缩放
 * @param bounce 0..1 回弹强度，0 为临界阻尼
 * @return 本帧的动画值
 */
float cui_animate_spring(cui_ctx *ui, cui_id id, float target, float duration, float bounce) {
    cui__anim_state *st = cui_state(ui, id ^ 0xA11A11u, sizeof *st);
    if (!st->init) { st->s.x = target; st->init = true; }
    return cui__spring(ui, &st->s, target, duration, bounce);
}

/* ------------------------------------------------------------------------ */
/* 帧 */
/* ------------------------------------------------------------------------ */

/**
 * @brief 开始新一帧并重置帧内暂存状态。
 *
 * 上一帧若未结束会先补一次 `cui_end_frame`。`dt` 被钳到 0..3600 秒，
 * 防止宿主首次传入纪元秒把时钟推到无法区分帧的精度；`ui->dt` 再钳到
 * 0.25 秒供逻辑使用。但空闲之后（上一帧未请求重绘且 dt>0.05）`ui->step`
 * 改用 1/60 秒，让悬停淡化与弹簧自行走完，定时器仍按真实时间推进。
 * 随后交换命中与焦点双缓冲、解析 hot、处理 Tab、重置各类栈并建根节点。
 *
 * @param ui 上下文，不可为 NULL
 * @param dt 距上一帧的秒数；负数或非有限值按 0 处理
 * @note 必须在上一帧绘制数据渲染完毕之后调用，那些指针的寿命到此为止
 */
void cui_begin_frame(cui_ctx *ui, float dt) {
    if (ui->in_frame) cui_end_frame(ui);
    if (!isfinite(dt) || dt < 0) dt = 0;
    /* 每帧时钟最多推进一小时：否则首次 dt 为"自 1970 年起的秒数"（上次时间为 0）
     * 会把时钟推到 float 无法区分帧的位置，按 (float)ui->time 绘制的加载指示器
     * 就会停住。空闲一小时无论如何都会让所有定时器到期。 */
    if (dt > 3600.0f) dt = 3600.0f;
    ui->in_frame = true;
    ui->dt = CUI_MIN(dt, 0.25f);
    /* 在未请求其他唤醒的帧之后，宿主可以休眠到有输入到来，而长于 20 Hz 一帧的
     * dt 就是这段休息。此时开始的过渡（悬停淡化、弹簧）改为走一个 60 Hz 帧的步
     * 长并自行走完。以较低频率自行绘制的宿主保留自己的 dt，dt 与时钟为定时器和
     * cui_delta_time 保持真实时间。 */
    ui->step = !ui->wanted_frame && ui->dt > 0.05f ? 1.0f / 60.0f : ui->dt;
    ui->time += dt;
    cui__flush_clicks(ui);
    ui->frame++;
    ui->animating = false;
    ui->wakeup = -1;
    ui->cursor = CUI_CURSOR_ARROW;
    if (ui->settle_frames > 0) ui->settle_frames--;

    cui__trim_buffers(ui);   /* 在本帧的任何内容进入它们之前 */
    ui->building.screen_pointer = NULL;   /* 保存的位置属于上一帧 */
    cui__frame_arena_reset(ui);

    /* 交换命中列表与焦点顺序 */
    { cui_hit *t = ui->prev_hits; ui->prev_hits = ui->hits; ui->hits = t;
      int c = ui->prev_hit_cap; ui->prev_hit_cap = ui->hit_cap; ui->hit_cap = c;
      ui->prev_hit_count = ui->hit_count; ui->hit_count = 0; }
    { cui__focus_entry *t = ui->prev_focus_order; ui->prev_focus_order = ui->focus_order; ui->focus_order = t;
      int c = ui->prev_focus_cap; ui->prev_focus_cap = ui->focus_cap; ui->focus_cap = c;
      ui->prev_focus_count = ui->focus_count; ui->focus_count = 0; }
    ui->prev_modal = ui->modal;
    ui->modal = (cui_modal_layer){0};
    ui->prev_active_focus_scope = ui->active_focus_scope;
    ui->active_focus_scope = 0;
    ui->focus_scope_depth = 0;

    cui__compute_hot(ui);
    if (ui->active && !ui->mdown[0] && !ui->mreleased[0] && !ui->mpressed[0]) ui->active = 0;

    /* Tab 导航（使用上一帧的焦点顺序；停留在已打开的模态内）。Ctrl+Tab 留给应用：
     * 如浏览器中那样切换文档。 */
    ui->component_input.previous_tab_owner = ui->tab_owner;
    cui__keyboard_tab(ui, ui->tab_owner);
    ui->tab_owner = 0;
    if (ui->mpressed[0] && ui->hot == 0) { ui->focus = 0; }

    cui__theme_update(ui);
    cui__fonts_begin_frame(ui);
    if (ui->emoji_hook) ui->emoji_hook(ui, 0);
    cui__draw_reset(ui);

    ui->node_count = 0;
    ui->float_count = 0;
    ui->parent_depth = 0;
    ui->id_depth = 0;
    ui->id_overflow = 0;
    ui->auto_counter[0] = 0;
    ui->disabled_depth = 0;
    ui->disabled_n = 0;
    ui->disabled_overflow = 0;
    ui->click_on_press_n = 0;
    ui->click_on_press_overflow = 0;
    ui->active_clicked = false;
    ui->layer_depth = 0;
    ui->current_layer = 0;
    ui->last_node = -1;
    ui->last_id = 0;
    ui->hover_id_for_tooltip = 0;
    ui->edit = NULL;

    int root = cui__node_new(ui, cui__hash_str("#root", 0));
    cui_node *r = cui__node(ui, root);
    r->w = CUI_PX(ui->vw);
    r->h = CUI_PX(ui->vh);
    r->dir = CUI_COLUMN;
    r->direction = (uint8_t)ui->direction;
    r->flags |= CUI_NF_CLIP;
    cui__open(ui, root);

    cui__widgets_begin_frame(ui);
}

/**
 * @brief 收尾本帧：布局、绘制并提交绘制数据。
 *
 * 先闭合所有未关闭的容器，再跑布局与绘制。随后按光标闪烁周期登记唤醒，
 * 清空每帧输入（按下/抬起、滚轮、按键、文本、拖放列表），算出下一帧是否
 * 需要重绘；最后统一提交组件焦点请求，并清理已消失的焦点所有者。
 *
 * @param ui 上下文，不可为 NULL
 * @note 不在帧内时直接返回，重复调用无副作用
 * @note 平台光标回调在此发出，而非 `cui_set_cursor` 之时
 */
void cui_end_frame(cui_ctx *ui) {
    if (!ui->in_frame) return;
    cui__widgets_end_frame(ui);
    while (ui->parent_depth > 0) cui__close(ui);

    cui__layout(ui);
    cui__paint(ui);

    ui->edit_prev = ui->edit != NULL;
    /* 光标闪烁、工具提示与吐司通过 ui->wakeup 请求唤醒 */
    if (ui->edit) cui__wake_in(ui, 0.53f - (float)fmod(ui->time - ui->caret_time, 0.53));

    /* 清除每帧输入 */
    for (int i = 0; i < 3; i++) { ui->mpressed[i] = false; ui->mreleased[i] = false; }
    for (int i = 0; i < CUI_TOUCH_MAX; i++) { ui->tpressed[i] = false; ui->treleased[i] = false; }
    ui->scroll_dx = ui->scroll_dy = 0;
    memset(ui->kpressed, 0, sizeof ui->kpressed);
    ui->wanted_frame = cui_needs_redraw(ui);
    ui->text_in_len = 0;
    ui->text_in[0] = 0;
    ui->input_this_frame = false;
    ui->drop_count = 0;
    ui->drop_used = 0;
    ui->drop_claimed = false;

    if (ui->platform.set_cursor) ui->platform.set_cursor(ui->platform.user, ui->cursor);

    cui__state_gc(ui);
    cui__fonts_upload(ui);

    cui_draw_data *dd = &ui->draw_data;
    dd->vertices = ui->dl.vtx;
    dd->vertex_count = ui->dl.vtx_count;
    dd->indices = ui->dl.idx;
    dd->index_count = ui->dl.idx_count;
    dd->commands = ui->dl.cmd;
    dd->command_count = ui->dl.cmd_count;
    dd->width_px = (int)(ui->vw * ui->scale + 0.5f);
    dd->height_px = (int)(ui->vh * ui->scale + 0.5f);
    dd->clear_color = ui->theme.colors[CUI_TOKEN_BACKGROUND];
    dd->font_atlas = ui->atlas_tex;
    dd->scroll_blits = ui->dl.scroll_blits;
    dd->scroll_blit_count = ui->dl.scroll_blit_count;
    cui_id owner = ui->component_input.focus_owner;
    cui_id request = ui->component_input.focus_request;
    if (owner || request) {
        bool owner_present = false, request_present = false;
        for (int i = 0; i < ui->focus_count; i++) {
            const cui__focus_entry *entry = &ui->focus_order[i];
            if (!entry->component_input) continue;
            if (entry->id == owner) owner_present = true;
            if (entry->id == request) request_present = true;
        }
        if (!owner_present && ui->focus == owner) ui->focus = 0;
        if (request_present) {
            if (ui->focus != request) cui_request_redraw(ui);
            ui->focus = request;
            owner = request;
        }
        ui->component_input.focus_owner = ui->focus == owner ? owner : 0;
        ui->component_input.focus_request = 0;
    }
    ui->in_frame = false;
}

/**
 * @brief 取本帧的绘制数据。
 *
 * 指向上下文内部结构，内容在 `cui_end_frame` 之后到下一次
 * `cui_begin_frame` 之间有效。顶点、索引与命令缓冲会在后续帧被复用
 * 或缩容，不可长期持有。
 *
 * @param ui 上下文，不可为 NULL
 * @return 绘制数据指针，永不为 NULL
 * @note 应在 `cui_end_frame` 之后读取，帧内读到的是上一帧的结果
 */
const cui_draw_data *cui_get_draw_data(cui_ctx *ui) { return &ui->draw_data; }

/**
 * @brief 在若干秒后请求一次唤醒。
 *
 * 内部入口：与已有唤醒时刻取较早者，负数按 0 处理，因此多个定时器
 * 各自登记也不会互相推迟。工具提示与吐司等内部逻辑使用它。
 *
 * @param ui 上下文，不可为 NULL
 * @param seconds 相对当前时刻的秒数，负数按 0 处理
 */
void cui__wakeup_after(cui_ctx *ui, float seconds) { cui__wake_in(ui, seconds); }

/**
 * @brief 请求宿主在若干秒后再次驱动一帧。
 *
 * 与已有请求取较早者，宿主的空闲循环可据此睡眠；对外的对应读取接口是
 * `cui_next_wakeup`。
 *
 * @param ui 上下文；可为 NULL，此时什么都不做
 * @param seconds 秒，负数按 0 处理，0 表示尽快
 */
void cui_request_wakeup(cui_ctx *ui, float seconds) { if (ui) cui__wake_in(ui, seconds); }

/**
 * @brief 压入一个 Tab 焦点作用域。
 *
 * 作用域把 Tab 导航限制在当前对话框或面板内。`active` 为假时其内部控件
 * 全部视为不在作用域中，且一旦停用，嵌套压入也无法把它恢复。非停用的
 * 具名作用域会成为 `active_focus_scope`，供 Tab 判定候选是否有效。
 *
 * @param ui 上下文；可为 NULL，此时什么都不做
 * @param id 作用域标识；0 表示匿名，不改变活动作用域
 * @param active 是否参与 Tab 导航
 * @note 帧开始会把栈深清零，必须逐帧与 `cui_pop_focus_scope` 成对调用
 */
void cui_push_focus_scope(cui_ctx *ui, cui_id id, bool active) {
    if (!ui) return;
    int depth = ui->focus_scope_depth;
    bool inactive = !active || (depth && ui->focus_scope_stack[depth - 1].inactive);
    CUI__GROW(ui, ui->focus_scope_stack, depth, ui->focus_scope_cap, 1);
    ui->focus_scope_stack[ui->focus_scope_depth++] = (cui__focus_scope){ id, inactive };
    if (!inactive && id) ui->active_focus_scope = id;
}

/**
 * @brief 弹出最近压入的焦点作用域。
 *
 * 只递减栈深，不回退 `active_focus_scope`：弹出后该字段仍指向已结束的
 * 作用域，直到下一次压入覆盖它。因此不要把它当作栈顶的镜像。
 *
 * @param ui 上下文；可为 NULL，栈空时静默返回
 */
void cui_pop_focus_scope(cui_ctx *ui) {
    if (ui && ui->focus_scope_depth) ui->focus_scope_depth--;
}
