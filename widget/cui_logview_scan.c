/* ============================================================================
 *  cui_logview_scan.c  —  扫描层：搜索索引 + 词法引擎 + SGR + 主题色换算
 * ----------------------------------------------------------------------------
 *  一、这个文件解决什么问题
 * ----------------------------------------------------------------------------
 *  日志查看器里"看起来最慢"的三件事都在这里：
 *
 *    1) 搜索：在整个文件里找若干条规则的所有命中，还要能在扫描过程中
 *       实时显示"已经找到 213 个"和滚动条上的密度分布。
 *    2) 着色：把每一行切成若干"样式段"（INFO 绿、WARN 黄、ERROR 红…），
 *       而且滚动到哪里才算了哪里，不能全文预分析。
 *    3) 配色：把用户给的浅色系颜色，在深色主题下映射成"看着还是那个色相，
 *       但亮度适合深色背景"的颜色（OKLab 明度映射 + WCAG 对比度兜底）。
 *
 *  三件事的共同约束是：**全部在后台线程完成，UI 线程只读结果**。
 *
 *  二、搜索器（cui_logview_search）
 * ----------------------------------------------------------------------------
 *  数据流：
 *
 *    规则表(≤36 条)                     压缩分页索引（每规则一份）
 *    ┌───────────┐   一次顺序读取      ┌────┬────┬────┬───┐
 *    │ R1 ERROR  │◄──共用同一行缓冲──►│P0  │P1  │P2  │...│  每页 128 条命中
 *    │ R2 WARN   │                     └────┴────┴────┴───┘
 *    │ R3 0x[0-9]│                       ↑ 页内用变长整数压
 *    └───────────┘                       每条：start/end/行首/行尾 四个差值
 *
 *  为什么按"页"存：日志里 ERROR 可能有几十万条，一条 32 字节就是十几 MB。
 *  用 delta + 变长整数后，密集的短命中通常一条只占 4~6 字节。
 *  追加时只共享**已满的页**、重算最后一页，所以"边写边搜"不会 O(n²)。
 *
 *  匹配策略（这条决定了性能上限）：
 *    · 区分大小写 + 无全词 + 非正则  → KMP（自己实现，能流式取消，
 *      且没有正则引擎的启动开销）
 *    · 其余                          → PCRE2（UTF + UCP，全词用
 *      (?<![\p{L}\p{N}\p{M}\p{Pc}]) 断言，比 \b 更贴近中文/下划线场景）
 *  多规则时所有规则共用同一次读取和同一份行缓冲，磁盘只读一遍。
 *
 *  三、词法引擎（cui_logview_lexer）
 * ----------------------------------------------------------------------------
 *  它不自己读文件，而是向文件 worker 借 READ 任务；也不自己决定颜色，
 *  只回答"某个字节偏移是什么样式 ID"。
 *
 *  分块规则（很关键）：
 *    输入按 32 KiB 网格吸附到"下一个 LF 之后"作为块边界。
 *    这样同一个原文块不会因为视口第一行变化而改变边界，缓存才可能命中。
 *
 *  缓存：最多 16 块、2 MiB 总量。淘汰时优先淘汰**不可见**且最久未用的块；
 *  被 UI 快照引用（refs>1）的块不会被释放，所以绘制期间指针永远有效。
 *
 *  跨行状态：无状态回调（stateless=true，如正则规则）可以直接从可见行启动；
 *  有状态回调则从最近的 256 个检查点之一重放前缀，避免从文件头开始。
 *
 *  四、SGR（ANSI 转义）
 * ----------------------------------------------------------------------------
 *  串口日志里经常混进 "\x1b[31m" 这种颜色序列。默认**关闭**（多数场景是噪声），
 *  打开后由同一次后台读取顺带解析，结果按稀疏区间存进同一个样式块，
 *  不额外占样式 ID（颜色用 RGB/索引直接记）。
 *
 *  五、主题色换算
 * ----------------------------------------------------------------------------
 *  cui_logview_background_for_theme / foreground_for_theme 只在"主题或样式变化"
 *  时调用一次，把结果缓存在 view 的 2×5×64 表里，绘制热路径零计算。
 *  算法要点：sRGB → OKLab，保色相只调明度，越界彩度二分收敛回 sRGB 色域，
 *  再用 WCAG 对比度兜底（不足 4.5:1 就黑白二选一），保证深色下也能看清。
 * ==========================================================================*/
#include "cui_logview_internal.h"

#include <stdio.h>
#include <time.h>

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#ifdef CUI_WIN_TEXT
#include <cui/cui_wintext.h>
#endif

/* 搜索索引的分页参数：每页 128 条，每页数据最多 40 字节 × 128。 */
#define LS_PAGE 128
#define LS_BYTES (LS_PAGE * 40)

/* ============================================================================
 * 一、搜索器内部结构
 * ==========================================================================*/

/* 一个压缩页：refs 让多个不可变快照共享同一页（追加时不必复制旧结果）。
 * first/last 是页内首尾命中的 start，用于二分定位。 */
typedef struct {
    unsigned refs, count, bytes, capacity;
    uint64_t first, last, max_end;
    unsigned char *data;
} ls_page;

/* 一条规则的结果索引。complete 与 size 分开：LF 正好到 EOF 时，
 * 仍可能还没处理"EOF 处的零长匹配"。 */
typedef struct {
    uint32_t id;
    uint64_t revision, count, size, tail;
    ls_page **pages;
    size_t count_pages, capacity;
    cui_logview_status status;
    bool complete;
} ls_index;

/* 规则的工作副本（背景线程独占，UI 只通过 set/remove 改）。 */
typedef struct {
    uint32_t id;
    uint64_t revision;
    char text[CUI_LOGVIEW_SEARCH_QUERY];
    bool sensitive, whole, regex, enabled;
} ls_rule;

/* 不可变快照：UI 拿到后可以冻结（Peek 拖选时），refs 归零才真正释放。 */
struct cui_logview_search_snapshot {
    cui_logview_search *owner;
    unsigned refs;
    uint64_t generation, size;
    ls_index rules[CUI_LOGVIEW_SEARCH_RULES];
    cui_logview_search_marks marks;
};

struct cui_logview_search {
    cui_logview_worker *io;
    cui__lv_mutex lock;
    cui__lv_cond wake;
    cui__lv_thread thread;
    bool closing, pending;
    uint64_t generation, size, publication;
    ls_rule rules[CUI_LOGVIEW_SEARCH_RULES];
    cui_logview_search_opts opts;
    cui_logview_search_state state;
    cui_logview_search_snapshot *published;
    cui_logview_search_snapshot *resume; /* 取消时保留的稳定前沿，未发布 */
    size_t allocated;
    cui_logview_search_marks marks;
    uint64_t mark_rules[CUI_LOGVIEW_SEARCH_RULES];
};

/* 一次扫描运行的上下文（栈上对象，只在本轮有效）。 */
typedef struct {
    cui_logview_search *search;
    uint64_t generation;
    uint64_t calls;                    /* PCRE2 callout 计数，用于预算与取消 */
    cui_logview_status status;
    cui_logview_search_marks *marks;
    unsigned mark_slot;                /* 当前正在点亮哪条规则的位图 */
    uint64_t next_publish;
    bool incremental_published;
} ls_run;

/* 后台短暂让出 CPU（等文件任务时用）。UI 线程从不调用。 */
static void ls_pause(void) {
#ifdef _WIN32
    Sleep(1);
#else
    struct timespec t = {0, 1000000}; nanosleep(&t, NULL);
#endif
}

/* 世代变化/关闭检查：只在短临界区内持锁，绝不跨读取和匹配。
 * 这是"拖动滚动条时旧搜索立刻停下"的实现方式。 */
static bool ls_cancelled(ls_run *r) {
    cui_logview_search *s = r->search;
    cui__lv_lock(&s->lock);
    bool stop = s->closing || s->generation != r->generation;
    cui__lv_unlock(&s->lock);
    if (stop) r->status = CUI_LOGVIEW_CANCELLED;
    return stop;
}

/* PCRE2 自动 callout：既提供协作取消，也强制"整行匹配步数预算"。
 * 每 256 次 callout 才查一次世代，避免锁开销淹没匹配本身。 */
static int ls_callout(pcre2_callout_block *block, void *data) {
    ls_run *r = data; (void)block;
    if (++r->calls > (uint64_t)r->search->opts.match_limit * 16) {
        r->status = CUI_LOGVIEW_LIMIT;
        return PCRE2_ERROR_CALLOUT;
    }
    if (!(r->calls & 255) && ls_cancelled(r)) return PCRE2_ERROR_CALLOUT;
    return 0;
}

/* 有界 READ，走唯一的文件所有者。
 * 注意：即使已取消也要把结果 take 走，否则任务槽和字节预算会泄漏。 */
static bool ls_read(ls_run *run, uint64_t at, size_t n, cui_logview_result *out) {
    cui_logview_request q = {0};
    q.kind = CUI_LOGVIEW_TASK_READ;
    q.position = at;
    q.length = n;
    q.generation = run->generation;
    uint64_t id = 0;
    cui_logview_status status;
    do {
        if (ls_cancelled(run)) return false;
        status = cui_logview_worker_submit(run->search->io, &q, &id);
        if (status == CUI_LOGVIEW_WOULD_BLOCK) ls_pause();
    } while (status == CUI_LOGVIEW_WOULD_BLOCK);
    if (status != CUI_LOGVIEW_OK) { run->status = status; return false; }
    for (;;) {
        if (ls_cancelled(run)) cui_logview_worker_cancel(run->search->io, id);
        status = cui_logview_worker_take(run->search->io, id, out);
        if (status != CUI_LOGVIEW_PENDING) break;
        lv_worker_wait(run->search->io, id);
    }
    if (status == CUI_LOGVIEW_OK && run->status != CUI_LOGVIEW_CANCELLED) {
        run->status = out->progress.status;
        if (run->status == CUI_LOGVIEW_OK) return true;
    } else if (run->status != CUI_LOGVIEW_CANCELLED) run->status = status;
    cui_logview_result_dispose(out);
    return false;
}

/* 页内变长整数编码（LEB128 变体）：密集短命中通常只需一个字节。
 * 注意：这里只编码**差值**，所以数值天然很小。 */
static void ls_put(ls_page *p, uint64_t value) {
    while (value >= 128) { p->data[p->bytes++] = (unsigned char)((value & 127) | 128); value >>= 7; }
    p->data[p->bytes++] = (unsigned char)value;
}

/* 解码。只用于本组件自己生成且不可变的页，不做越界检查（调用方保证）。 */
static uint64_t ls_var(const ls_page *p, unsigned *at) {
    uint64_t value = 0; unsigned shift = 0; unsigned char b;
    do { b = p->data[(*at)++]; value |= (uint64_t)(b & 127) << shift; shift += 7; } while (b & 128);
    return value;
}

/* 取第 ordinal 条命中。页目录直接定位到页，页内最多解 128 条，
 * 所以单次取结果的最坏成本是常数。 */
static bool ls_get(const ls_index *idx, uint64_t ordinal, cui_logview_search_hit *h) {
    if (ordinal >= idx->count) return false;
    const ls_page *p = idx->pages[(size_t)(ordinal / LS_PAGE)];
    unsigned at = 0, stop = (unsigned)(ordinal % LS_PAGE);
    uint64_t start = p->first;
    for (unsigned i = 0; i <= stop; i++) {
        start += ls_var(p, &at); h->start = start; h->end = start + ls_var(p, &at);
        h->line_start = start - ls_var(p, &at); h->line_end = h->line_start + ls_var(p, &at);
    }
    h->rule_id = idx->id;
    return true;
}

/* 二分页的 last 字段，再在页内线性数——返回 start < position 的命中数。
 * 这是"下一个结果"和像素桶统计的基础操作，必须便宜。 */
static uint64_t ls_rank(const ls_index *idx, uint64_t position) {
    size_t lo = 0, hi = idx->count_pages;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (idx->pages[mid]->last < position) lo = mid + 1; else hi = mid;
    }
    if (lo == idx->count_pages) return idx->count;
    const ls_page *page = idx->pages[lo];
    unsigned at = 0; uint64_t start = page->first;
    for (unsigned i = 0; i < page->count; i++) {
        start += ls_var(page, &at);
        if (start >= position) return (uint64_t)lo * LS_PAGE + i;
        (void)ls_var(page, &at); (void)ls_var(page, &at); (void)ls_var(page, &at);
    }
    return (uint64_t)lo * LS_PAGE + page->count;
}

/* 释放索引；页按引用计数回收（被快照共享的页继续存活）。
 * 调用者必须持搜索锁。 */
static void ls_index_free(cui_logview_search *s, ls_index *idx) {
    for (size_t i = 0; i < idx->count_pages; i++) if (!--idx->pages[i]->refs) {
        s->allocated -= sizeof(ls_page) + idx->pages[i]->capacity;
        free(idx->pages[i]->data);
        free(idx->pages[i]);
    }
    free(idx->pages);
    memset(idx, 0, sizeof *idx);
}

/* 快照引用减一，归零时回收其中所有索引。调用者持锁。 */
static void ls_release(cui_logview_search_snapshot *snap) {
    if (!snap || --snap->refs) return;
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) ls_index_free(snap->owner, &snap->rules[i]);
    free(snap);
}

/* 字节偏移 → 1024 位置桶。普通文件用乘除；极大偏移退回有界二分防溢出。 */
static unsigned ls_mark_bin(uint64_t size, uint64_t offset) {
    if (!size) return 0;
    if (offset >= size) return CUI_LOGVIEW_SEARCH_MARK_BINS - 1;
    if (offset <= UINT64_MAX / CUI_LOGVIEW_SEARCH_MARK_BINS)
        return (unsigned)(offset * CUI_LOGVIEW_SEARCH_MARK_BINS / size);
    unsigned a = 0, b = CUI_LOGVIEW_SEARCH_MARK_BINS;
    while (a + 1 < b) {
        unsigned m = (a + b) / 2;
        uint64_t boundary = (size / 1024) * m + ((size % 1024) * m + 1023) / 1024;
        if (boundary <= offset) a = m; else b = m;
    }
    return a;
}

/* 追加一条命中到索引。内存预算把"正在显示的旧快照"也算进去——
 * 因此连续追加不会因为旧快照还没释放而 OOM，只会明确返回 LIMIT。 */
static bool ls_add(ls_run *run, ls_index *idx, const cui_logview_search_hit *h) {
    cui_logview_search *s = run->search;
    if (!(idx->count % LS_PAGE)) {
        if (idx->count_pages == idx->capacity) {
            size_t cap = idx->capacity ? idx->capacity * 2 : 8;
            if (cap < idx->capacity || cap > SIZE_MAX / sizeof(ls_page *)) { run->status = CUI_LOGVIEW_NOMEM; return false; }
            ls_page **pages = realloc(idx->pages, cap * sizeof *pages);
            if (!pages) { run->status = CUI_LOGVIEW_NOMEM; return false; }
            idx->pages = pages; idx->capacity = cap;
        }
        cui__lv_lock(&s->lock);
        bool fits = !s->opts.memory_limit ||
            (s->allocated <= s->opts.memory_limit && sizeof(ls_page) <= s->opts.memory_limit - s->allocated);
        if (fits) s->allocated += sizeof(ls_page);
        cui__lv_unlock(&s->lock);
        if (!fits) { run->status = CUI_LOGVIEW_LIMIT; return false; }
        ls_page *p = calloc(1, sizeof *p);
        if (!p) {
            cui__lv_lock(&s->lock); s->allocated -= sizeof(ls_page); cui__lv_unlock(&s->lock);
            run->status = CUI_LOGVIEW_NOMEM;
            return false;
        }
        p->refs = 1; p->first = p->last = h->start;
        idx->pages[idx->count_pages++] = p;
    }
    ls_page *p = idx->pages[idx->count_pages - 1];
    /* 按实际变长编码增长，不按"最坏 40 字节 × 128"永久预分配。 */
    if (p->bytes + 40 > p->capacity) {
        unsigned capacity = p->capacity ? p->capacity * 2 : 256;
        if (capacity > LS_BYTES) capacity = LS_BYTES;
        size_t extra = capacity - p->capacity;
        cui__lv_lock(&s->lock);
        bool fits = !s->opts.memory_limit ||
            (s->allocated <= s->opts.memory_limit && extra <= s->opts.memory_limit - s->allocated);
        if (fits) s->allocated += extra;
        cui__lv_unlock(&s->lock);
        if (!fits) { run->status = CUI_LOGVIEW_LIMIT; return false; }
        unsigned char *data = realloc(p->data, capacity);
        if (!data) {
            cui__lv_lock(&s->lock); s->allocated -= extra; cui__lv_unlock(&s->lock);
            run->status = CUI_LOGVIEW_NOMEM;
            return false;
        }
        p->data = data; p->capacity = capacity;
    }
    /* 四个差值：start 相对上一条的增量、长度、行首相对 start、行长。 */
    ls_put(p, h->start - p->last);
    ls_put(p, h->end - h->start);
    ls_put(p, h->start - h->line_start);
    ls_put(p, h->line_end - h->line_start);
    p->last = h->start;
    if (h->end > p->max_end) p->max_end = h->end;
    p->count++; idx->count++;
    /* 顺手点亮位置桶：O(1)，不用事后重扫。 */
    if (run->marks) {
        unsigned bin = ls_mark_bin(run->marks->size, h->start);
        run->marks->bits[run->mark_slot][bin / 64] |= UINT64_C(1) << (bin % 64);
    }
    return true;
}

/* 复制"稳定前缀"：整页共享（refs++），末页最多 127 条重新编码。
 * 这样"文件追加了 4 KiB"只需要复制一页，而不是几十万条结果。 */
static bool ls_prefix(ls_run *run, ls_index *dst, const ls_index *src, uint64_t count) {
    if (count / LS_PAGE >= SIZE_MAX / sizeof *dst->pages) { run->status = CUI_LOGVIEW_NOMEM; return false; }
    size_t pages = (size_t)(count / LS_PAGE);
    if (pages) {
        dst->pages = malloc((pages + 1) * sizeof *dst->pages);
        if (!dst->pages) { run->status = CUI_LOGVIEW_NOMEM; return false; }
        dst->capacity = pages + 1; dst->count_pages = pages; dst->count = (uint64_t)pages * LS_PAGE;
        cui__lv_lock(&run->search->lock);
        for (size_t i = 0; i < pages; i++) { dst->pages[i] = src->pages[i]; dst->pages[i]->refs++; }
        cui__lv_unlock(&run->search->lock);
    }
    for (uint64_t i = dst->count; i < count; i++) {
        cui_logview_search_hit h;
        ls_get(src, i, &h);
        if (!ls_add(run, dst, &h)) return false;
    }
    return true;
}

/* 单调时钟，用来把发布频率限制在 10 Hz（与 UI 帧率无关）。 */
static uint64_t ls_now_ms(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec time; clock_gettime(CLOCK_MONOTONIC, &time);
    return (uint64_t)time.tv_sec * 1000 + (uint64_t)time.tv_nsec / 1000000;
#endif
}

/* 流式发布：把当前工作索引里"已经稳定的部分"做成不可变快照交给 UI。
 * 失败就不发布（绝不发布半个快照），工作索引保持不变，下次再试。
 * 首次有结果时立刻发布（不节流），之后才按 10 Hz。 */
static void ls_stream_publish(ls_run *run, const cui_logview_search_snapshot *work, bool force) {
    bool first = !force && !run->incremental_published && cui_logview_search_count(work, 0) > 0;
    uint64_t now = ls_now_ms();
    if (!force && !first && now < run->next_publish) return;
    run->next_publish = now + 100;
    if (ls_cancelled(run)) return;
    cui_logview_search_snapshot *snap = calloc(1, sizeof *snap);
    if (!snap) { run->status = CUI_LOGVIEW_NOMEM; return; }
    snap->owner = run->search; snap->refs = 1;
    snap->generation = work->generation; snap->size = work->size;
    snap->marks = *run->marks;
    ls_run copy = *run; copy.marks = NULL; copy.status = CUI_LOGVIEW_OK;
    bool ok = true;
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
        ls_index *dst = &snap->rules[i];
        const ls_index *src = &work->rules[i];
        dst->id = src->id; dst->revision = src->revision; dst->size = src->size;
        dst->tail = src->tail; dst->complete = src->complete; dst->status = src->status;
        if (!ls_prefix(&copy, dst, src, src->count)) { ok = false; break; }
    }
    cui_logview_search *s = run->search;
    cui__lv_lock(&s->lock);
    if (ok && !s->closing && s->generation == run->generation) {
        snap->marks.revision = ++s->publication;
        s->marks = snap->marks;
        ls_release(s->published);
        s->published = snap; snap = NULL;
        s->state.published_generation = run->generation;
        s->state.published_revision = s->publication;
        if (!force && cui_logview_search_count(work, 0) > 0) run->incremental_published = true;
    }
    ls_release(snap);
    cui__lv_unlock(&s->lock);
    if (!ok && copy.status == CUI_LOGVIEW_NOMEM) run->status = CUI_LOGVIEW_NOMEM;
}

/* 编译一条规则。
 * 全词匹配用 Unicode 词字符类 L/N/M/Pc 的负向断言，而不是 \b：
 *   \b 在中文与 ASCII 交界处的行为不符合直觉，且下划线默认算"词内"。
 * PCRE2_NEVER_BACKSLASH_C：禁止 \C，否则可能把多字节字符切开、破坏偏移。
 * PCRE2_MATCH_INVALID_UTF：日志里出现坏字节时把坏字节当作不可跨越的边界，
 *   而不是整行放弃——串口日志里坏字节太常见了。
 * 先单独校验用户模式，再套全词包装：避免包装把"未闭合的字符类"意外补全。 */
static pcre2_code *ls_compile(const ls_rule *rule, char *error, size_t cap, cui_logview_status *status) {
    *status = CUI_LOGVIEW_INVALID;
    char pattern[CUI_LOGVIEW_SEARCH_QUERY * 2 + 128];
    size_t n = 0;
    /* 区分大小写 / 全词只对字面量有意义：正则模式下这两项在查找栏里显示为关
     * （互斥），模式原文自己决定大小写和边界。 */
    bool literal = !rule->regex;
    if (rule->whole && literal) {
        const char *prefix = "(?<![\\p{L}\\p{N}\\p{M}\\p{Pc}])(?:";
        n = strlen(prefix); memcpy(pattern, prefix, n);
    }
    for (const char *p = rule->text; *p; p++) {
        if (literal && strchr("\\.^$|?*+()[]{}", *p)) pattern[n++] = '\\';
        pattern[n++] = *p;
    }
    if (rule->whole && literal) {
        const char *suffix = ")(?![\\p{L}\\p{N}\\p{M}\\p{Pc}])";
        memcpy(pattern + n, suffix, strlen(suffix)); n += strlen(suffix);
    }
    uint32_t flags = PCRE2_UTF | PCRE2_UCP | PCRE2_NEVER_BACKSLASH_C | PCRE2_MATCH_INVALID_UTF;
    /* 只有任意正则需要逐步回调；字面量保留 PCRE2 的快速跳过优化。 */
    if (!literal) flags |= PCRE2_AUTO_CALLOUT;
    if (!rule->sensitive && literal) flags |= PCRE2_CASELESS;
    int err; PCRE2_SIZE at;
    pcre2_compile_context *context = pcre2_compile_context_create(NULL);
    if (!context) { *status = CUI_LOGVIEW_NOMEM; return NULL; }
    pcre2_set_parens_nest_limit(context, 64);
    pcre2_code *code = pcre2_compile((PCRE2_SPTR)pattern, n, flags, &err, &at, context);
    pcre2_compile_context_free(context);
    if (!code) {
        if (err == PCRE2_ERROR_HEAP_FAILED) *status = CUI_LOGVIEW_NOMEM;
        pcre2_get_error_message(err, (PCRE2_UCHAR *)error, cap);
    }
    return code;
}

/* KMP 字面量匹配：区分大小写、不要求词边界时用它。
 * 两个优化：
 *   · 失败链 failure[] 由调用方预先算好（每条规则一次）
 *   · 当前没有部分匹配时用 memchr 向量化跳过无关字节，
 *     在 64 MiB 日志里这比逐字节比较快一个数量级
 * 仍然每 4096 字节检查一次取消，保证滚动时能立刻停。 */
static bool ls_literal(ls_run *run, ls_index *idx, const ls_rule *rule, const unsigned char *line,
                       size_t n, uint64_t base, const size_t *failure) {
    size_t length = strlen(rule->text), matched = 0, next_check = 0;
    for (size_t i = 0; i < n; i++) {
        if (i >= next_check) {
            if (ls_cancelled(run)) return false;
            next_check = i + 4096;
        }
        if (!matched && line[i] != (unsigned char)rule->text[0]) {
            size_t span = n - i > 4096 ? 4096 : n - i;
            const unsigned char *candidate = memchr(line + i, (unsigned char)rule->text[0], span);
            if (!candidate) { i += span - 1; continue; }
            i = (size_t)(candidate - line);
        }
        while (matched && line[i] != (unsigned char)rule->text[matched]) matched = failure[matched - 1];
        if (line[i] == (unsigned char)rule->text[matched]) matched++;
        if (matched == length) {
            cui_logview_search_hit h = {base + i + 1 - length, base + i + 1, base, base + n, rule->id};
            if (!ls_add(run, idx, &h)) return false;
            matched = 0;
        }
    }
    return true;
}

/* 正则匹配：按单行执行。
 * 零长度匹配要手动推进一个 UTF-8 码点，否则会死循环；
 * EOF 处的零长匹配只枚举一次。
 * 校验 ov[0]/ov[1]：\K 之类的高级模式也可能产生"向后"或越界区间，明确拒绝。 */
static bool ls_regex(ls_run *run, ls_index *idx, const ls_rule *rule, pcre2_code *code,
                     pcre2_match_context *mc, pcre2_match_data *md, const unsigned char *line, size_t n, uint64_t base) {
    size_t at = 0;
    run->calls = 0;
    while (at <= n) {
        if (ls_cancelled(run)) return false;
        int rc = pcre2_match(code, line, n, at, at ? PCRE2_NO_UTF_CHECK : 0, md, mc);
        if (rc == PCRE2_ERROR_NOMATCH) return true;
        if (rc < 0) {
            if (run->status == CUI_LOGVIEW_OK)
                run->status = rc == PCRE2_ERROR_NOMEMORY ? CUI_LOGVIEW_NOMEM :
                    rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_DEPTHLIMIT || rc == PCRE2_ERROR_HEAPLIMIT ?
                    CUI_LOGVIEW_LIMIT : CUI_LOGVIEW_INVALID;
            return false;
        }
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
        if (ov[0] < at || ov[1] < ov[0] || ov[1] > n) { run->status = CUI_LOGVIEW_UNSUPPORTED; return false; }
        cui_logview_search_hit h = {base + ov[0], base + ov[1], base, base + n, rule->id};
        if (!ls_add(run, idx, &h)) return false;
        at = ov[1];
        if (ov[0] == ov[1]) {
            if (at == n) break;
            at++;
            while (at < n && (line[at] & 192) == 128) at++; /* 跳过 UTF-8 续字节 */
        }
    }
    return true;
}

/* 一条规则的执行计划：编译产物 + 起算前沿 + KMP 失败链。 */
typedef struct {
    bool active, literal;
    uint64_t from;
    pcre2_code *code;
    pcre2_match_data *md;
    pcre2_match_context *mc;
    size_t failure[CUI_LOGVIEW_SEARCH_QUERY];
} ls_plan;

/* 找同 ID + 同修订版本里"最靠后的完整缓存"，用于增量续算。
 * 用 ID/修订版本而不是槽位来识别规则，这样删除/新增规则不会误用旧索引。 */
static const ls_index *ls_previous(const ls_rule *rule, const cui_logview_search_snapshot *a, const cui_logview_search_snapshot *b) {
    const ls_index *best = NULL;
    const cui_logview_search_snapshot *sources[] = {a, b};
    for (unsigned k = 0; k < 2; k++) if (sources[k]) for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
        const ls_index *p = &sources[k]->rules[i];
        if (p->id == rule->id && p->revision == rule->revision && p->status == CUI_LOGVIEW_OK &&
            (!best || p->size > best->size || (p->size == best->size && p->complete))) best = p;
    }
    return best;
}

/* 处理一整条逻辑行：所有待算规则共用这行缓冲。
 * 单条规则失败（例如正则步数超限）只关掉它自己，不影响其它规则。
 * 行尾 CR 按行范围接口的约定去掉，但中间 CR 保留原始偏移。 */
static bool ls_line(ls_run *run, cui_logview_search_snapshot *next, const ls_rule *rules, ls_plan *plans,
                    const unsigned *slots, unsigned slot_count, const unsigned char *line, size_t length,
                    uint64_t base, uint64_t end, bool eof) {
    if (length && line[length - 1] == '\r') length--;
    for (unsigned slot = 0; slot < slot_count; slot++) {
        unsigned i = slots[slot];
        ls_plan *plan = &plans[i];
        ls_index *idx = &next->rules[i];
        if (!plan->active || base < plan->from) continue;
        run->mark_slot = i;
        run->status = CUI_LOGVIEW_OK;
        if (plan->literal) ls_literal(run, idx, &rules[i], line, length, base, plan->failure);
        else ls_regex(run, idx, &rules[i], plan->code, plan->mc, plan->md, line, length, base);
        if (run->status == CUI_LOGVIEW_CANCELLED) return false;
        idx->status = run->status;
        if (run->status == CUI_LOGVIEW_NOMEM) return false;
        if (idx->status != CUI_LOGVIEW_OK) plan->active = false;
        idx->size = end; idx->tail = eof ? base : end; idx->complete = eof;
    }
    if (ls_cancelled(run)) return false;
    run->status = CUI_LOGVIEW_OK; /* 单规则错误已存进 idx，不能误伤其它规则 */
    return true;
}

/* 顺序读取 + 批量切行。
 * 为什么这么做：逐字节 feof/fgets 会把 64 MiB 日志变成 64 M 次函数调用；
 * 这里一次 64 KiB，用 memchr 找 LF、memcpy 拼超长行，成本接近内存带宽。
 * 超长行（> line_limit）明确返回 LIMIT，而不是截断后给出错误结果。 */
static void ls_batch(ls_run *run, cui_logview_search_snapshot *next, const ls_rule *rules,
                     ls_plan *plans, uint64_t size, uint64_t from) {
    cui_logview_search *s = run->search;
    unsigned slots[CUI_LOGVIEW_SEARCH_RULES], slot_count = 0;
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) if (plans[i].active) slots[slot_count++] = i;
    size_t line_capacity = size - from < s->opts.line_limit ? (size_t)(size - from) : s->opts.line_limit;
    unsigned char *line = malloc(line_capacity + 1);
    if (!line) { run->status = CUI_LOGVIEW_NOMEM; goto failed; }
    size_t length = 0;
    uint64_t base = from, at = from;
    run->status = CUI_LOGVIEW_OK;
    while (at < size && !ls_cancelled(run)) {
        cui_logview_result data = {0};
        size_t want = size - at > 65536 ? 65536 : (size_t)(size - at);
        if (!ls_read(run, at, want, &data)) break;
        size_t used = 0;
        while (used < data.data_size && run->status != CUI_LOGVIEW_CANCELLED) {
            unsigned char *p = (unsigned char *)data.data + used;
            const unsigned char *lf = (const unsigned char *)memchr(p, '\n', data.data_size - used);
            size_t n = lf ? (size_t)(lf - p) : data.data_size - used;
            if (n > s->opts.line_limit - length) { run->status = CUI_LOGVIEW_LIMIT; break; }
            memcpy(line + length, p, n);
            length += n;
            used += n;
            if (lf) {
                used++;
                if (!ls_line(run, next, rules, plans, slots, slot_count, line, length, base, at + used, false)) break;
                base = at + used;
                length = 0;
            }
        }
        at += data.data_size;
        cui_logview_result_dispose(&data);
        if (at < size && run->status == CUI_LOGVIEW_OK) ls_stream_publish(run, next, false);
        /* 每片更新"已遍历字节"和各规则实时计数，供进度条显示。 */
        cui__lv_lock(&s->lock);
        if (run->generation == s->generation) {
            s->state.work_completed = at - from;
            for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
                s->state.live_counts[i] = next->rules[i].count;
                if (plans[i].active)
                    s->state.rule_scanned_bytes[i] = next->rules[i].size > plans[i].from ? next->rules[i].size - plans[i].from : 0;
            }
        }
        cui__lv_unlock(&s->lock);
        if (run->status == CUI_LOGVIEW_CANCELLED || run->status == CUI_LOGVIEW_LIMIT || run->status == CUI_LOGVIEW_NOMEM) break;
        run->status = CUI_LOGVIEW_OK;
        /* 全部规则都已结束就不用再读了。 */
        unsigned kept = 0;
        for (unsigned k = 0; k < slot_count; k++) if (plans[slots[k]].active) slots[kept++] = slots[k];
        slot_count = kept;
        if (!slot_count) break;
    }
    /* 收尾：处理最后一行（可能没有 LF），此时 eof=true。 */
    if (at == size && run->status == CUI_LOGVIEW_OK)
        ls_line(run, next, rules, plans, slots, slot_count, line, length, base, size, true);
    free(line);
failed:
    if (run->status != CUI_LOGVIEW_OK && run->status != CUI_LOGVIEW_CANCELLED)
        for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
            if (plans[i].active) next->rules[i].status = run->status;
    /* 取消发生在一行中间时，下一轮从 tail 重算该行，丢弃该行已有的半成品匹配。 */
}

/* 搜索线程主循环。
 * 只保留"最新一次请求"：generation 一变，正在跑的立即作废（在片边界检查），
 * 队列里排队的旧请求直接丢掉——用户连按几次 Alt+W 不会堆积任务。 */
static CUI__LV_THREAD_RETURN ls_main(void *arg) {
    cui_logview_search *s = arg;
    for (;;) {
        ls_rule rules[CUI_LOGVIEW_SEARCH_RULES];
        uint64_t size, generation;
        cui__lv_lock(&s->lock);
        while (!s->closing && !s->pending) cui__lv_wait(&s->wake, &s->lock);
        if (s->closing) { cui__lv_unlock(&s->lock); break; }
        s->pending = false;
        size = s->size; generation = s->generation;
        memcpy(rules, s->rules, sizeof rules);
        cui_logview_search_snapshot *old = s->published, *resume = s->resume;
        if (old) old->refs++;
        if (resume) resume->refs++;
        s->state.work_total = s->state.work_completed = 0;
        memset(s->state.rule_scanned_bytes, 0, sizeof s->state.rule_scanned_bytes);
        cui__lv_unlock(&s->lock);
        /* 用指定初始化器而不是位置初始化：结构体以后加字段时这里不会静默错位。 */
        ls_run run = {.search = s, .generation = generation, .status = CUI_LOGVIEW_OK};
        cui_logview_search_snapshot *next = calloc(1, sizeof *next);
        ls_plan *plans = calloc(CUI_LOGVIEW_SEARCH_RULES, sizeof *plans);
        if (!plans) { free(next); next = NULL; }
        cui_logview_status overall = CUI_LOGVIEW_OK;
        uint32_t error_id = 0;
        char error[192] = {0};
        uint64_t from = size;
        bool needed = false;
        if (!next || !plans) overall = CUI_LOGVIEW_NOMEM;
        else {
            next->owner = s; next->refs = 1; next->generation = generation; next->size = size;
            for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
                const ls_rule *rule = &rules[i];
                ls_index *idx = &next->rules[i];
                ls_plan *plan = &plans[i];
                idx->id = rule->id; idx->revision = rule->revision;
                if (!rule->id || !rule->enabled || !rule->text[0]) { idx->size = size; idx->complete = true; continue; }
                run.status = CUI_LOGVIEW_OK;
                /* 先尝试复用上一版索引：只算"变长的那一段"。 */
                const ls_index *prev = ls_previous(rule, old, resume);
                if (prev) {
                    bool complete = prev->complete && prev->size == size;
                    uint64_t count = complete ? prev->count : ls_rank(prev, prev->tail);
                    if (!ls_prefix(&run, idx, prev, count)) idx->status = run.status;
                    plan->from = complete ? size : prev->tail;
                    idx->size = plan->from; idx->tail = prev->tail;
                    if (complete && run.status == CUI_LOGVIEW_OK) { idx->complete = true; continue; }
                }
                /* 选匹配器：只有"区分大小写 + 无全词 + 非正则"才配走 KMP。 */
                plan->literal = rule->sensitive && !rule->whole && !rule->regex;
                if (plan->literal) {
                    /* 建 KMP 失败链（每条规则一次，之后复用）。 */
                    for (size_t k = 1, j = 0; rule->text[k]; k++) {
                        while (j && rule->text[k] != rule->text[j]) j = plan->failure[j - 1];
                        if (rule->text[k] == rule->text[j]) j++;
                        plan->failure[k] = j;
                    }
                } else {
                    char detail[192] = {0};
                    cui_logview_status compile_status;
                    plan->code = ls_compile(rule, detail, sizeof detail, &compile_status);
                    if (!plan->code) {
                        idx->status = compile_status;
                        if (!error[0]) snprintf(error, sizeof error, "%s", detail);
                    } else {
                        plan->md = pcre2_match_data_create_from_pattern(plan->code, NULL);
                        plan->mc = pcre2_match_context_create(NULL);
                        if (!plan->md || !plan->mc) idx->status = CUI_LOGVIEW_NOMEM;
                        else {
                            pcre2_set_match_limit(plan->mc, s->opts.match_limit);
                            pcre2_set_depth_limit(plan->mc, 256);
                            pcre2_set_heap_limit(plan->mc, 1024);
                            pcre2_set_callout(plan->mc, ls_callout, &run);
                        }
                    }
                }
                if (idx->status == CUI_LOGVIEW_OK) {
                    plan->active = true; needed = true;
                    if (plan->from < from) from = plan->from;
                }
                if (idx->status == CUI_LOGVIEW_NOMEM) { run.status = CUI_LOGVIEW_NOMEM; break; }
            }
            cui__lv_lock(&s->lock);
            if (generation == s->generation) {
                s->state.work_total = needed ? size - from : 0;
                for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) s->state.live_counts[i] = next->rules[i].count;
            }
            cui__lv_unlock(&s->lock);

            /* 位置桶：复用的历史规则只需固定桶的 rank 查询；新命中在 ls_add 里 O(1) 点亮。 */
            cui_logview_search_marks marks = {0};
            marks.generation = generation; marks.size = size;
            for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
                marks.ids[i] = rules[i].id;
                uint64_t previous = 0;
                if (!next->rules[i].count) continue;
                bool cached = false;
                /* 文件长度与规则都未变时，直接复用不可变快照的位置桶。 */
                if (old && old->size == size && next->rules[i].complete)
                    for (unsigned j = 0; j < CUI_LOGVIEW_SEARCH_RULES; j++)
                        if (old->rules[j].id == rules[i].id && old->rules[j].revision == rules[i].revision && old->rules[j].complete) {
                            memcpy(marks.bits[i], old->marks.bits[j], sizeof marks.bits[i]);
                            cached = true;
                            break;
                        }
                if (cached) continue;
                for (unsigned k = 0; k < CUI_LOGVIEW_SEARCH_MARK_BINS; k++) {
                    uint64_t boundary = (size / 1024) * (k + 1) + ((size % 1024) * (k + 1) + 1023) / 1024;
                    uint64_t rank = k == 1023 ? next->rules[i].count : ls_rank(&next->rules[i], boundary);
                    if (rank > previous) {
                        unsigned bin = size ? k : 0;
                        marks.bits[i][bin / 64] |= UINT64_C(1) << (bin % 64);
                    }
                    previous = rank;
                }
            }
            run.marks = &marks;
            if (run.status != CUI_LOGVIEW_NOMEM) ls_stream_publish(&run, next, true);
            if (needed && run.status != CUI_LOGVIEW_NOMEM) ls_batch(&run, next, rules, plans, size, from);
            if (run.status == CUI_LOGVIEW_NOMEM) overall = CUI_LOGVIEW_NOMEM;
            next->marks = marks;
            run.marks = NULL;
            for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
                if (next->rules[i].status != CUI_LOGVIEW_OK && overall == CUI_LOGVIEW_OK) {
                    overall = next->rules[i].status;
                    error_id = next->rules[i].id;
                    if (!error[0])
                        snprintf(error, sizeof error,
                            overall == CUI_LOGVIEW_LIMIT ? "Search resource limit exceeded" :
                            overall == CUI_LOGVIEW_NOMEM ? "Search allocation failed" :
                            "Search failed (see status code)");
                }
        }
        if (overall == CUI_LOGVIEW_NOMEM)
            snprintf(error, sizeof error, u8"搜索内存分配失败，已停止搜索；现有结果可能不完整。");
        if (plans) for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
            pcre2_match_data_free(plans[i].md);
            pcre2_match_context_free(plans[i].mc);
            pcre2_code_free(plans[i].code);
        }
        cui__lv_lock(&s->lock);
        if (generation == s->generation && !s->closing) {
            if (next) {
                for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
                    s->state.live_counts[i] = next->rules[i].count;
                    if (plans && plans[i].active)
                        s->state.rule_scanned_bytes[i] = next->rules[i].size - plans[i].from;
                }
                next->marks.revision = ++s->publication;
                s->marks = next->marks;
                s->state.published_revision = s->publication;
                ls_release(s->published);
                s->published = next; next = NULL;
            }
            ls_release(s->resume); s->resume = NULL;
            s->state.running = false;
            s->state.status = overall;
            s->state.error_rule = error_id;
            memcpy(s->state.error, error, sizeof error);
            s->state.published_generation = generation;
            if (overall == CUI_LOGVIEW_OK) s->state.scanned_end = size;
        } else if (next && !s->closing) {
            /* 被新一代顶掉：把成果留作 resume，下一轮从这里续算。 */
            ls_release(s->resume); s->resume = next; next = NULL;
        }
        ls_release(next); ls_release(old); ls_release(resume);
        cui__lv_unlock(&s->lock);
        free(plans);
    }
    return 0;
}

/* 建立搜索器自己的线程；后台 IO 仍由借用的文件 worker 串行负责。 */
cui_logview_status cui_logview_search_create(cui_logview_worker *io, const cui_logview_search_opts *opts, cui_logview_search **out) {
    if (out) *out = NULL;
    if (!io || !out) return CUI_LOGVIEW_INVALID;
    cui_logview_search *s = calloc(1, sizeof *s);
    if (!s) return CUI_LOGVIEW_NOMEM;
    s->io = io;
    if (opts) s->opts = *opts;
    if (!s->opts.line_limit) s->opts.line_limit = 8 * 1024 * 1024;
    if (!s->opts.match_limit) s->opts.match_limit = 100000;
    if (s->opts.line_limit > 64 * 1024 * 1024) { free(s); return CUI_LOGVIEW_LIMIT; }
    if (cui__lv_mutex_init(&s->lock)) { free(s); return CUI_LOGVIEW_IO; }
    if (cui__lv_cond_init(&s->wake)) { cui__lv_mutex_destroy(&s->lock); free(s); return CUI_LOGVIEW_IO; }
    if (cui__lv_thread_start(&s->thread, ls_main, s)) {
        cui__lv_cond_destroy(&s->wake); cui__lv_mutex_destroy(&s->lock); free(s);
        return CUI_LOGVIEW_IO;
    }
    *out = s;
    return CUI_LOGVIEW_OK;
}

/* 提交世代。队列只保留一个最新请求（背压 + 合并）。 */
static void ls_schedule(cui_logview_search *s) {
    s->generation++; s->pending = true;
    s->state.generation = s->generation;
    s->state.running = true; s->state.status = CUI_LOGVIEW_PENDING;
    /* 规则变动立即清掉旧规则的标记；同长度下没动过的规则保留，避免闪烁。 */
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
        if (s->marks.size != s->size || s->marks.ids[i] != s->rules[i].id || s->mark_rules[i] != s->rules[i].revision)
            memset(s->marks.bits[i], 0, sizeof s->marks.bits[i]);
        s->marks.ids[i] = s->rules[i].id;
        s->mark_rules[i] = s->rules[i].revision;
    }
    s->marks.size = s->size;
    s->marks.generation = s->generation;
    s->marks.revision = ++s->publication;
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
        const ls_index *previous = ls_previous(&s->rules[i], s->published, s->resume);
        s->state.live_counts[i] = previous ? previous->count : 0;
    }
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) s->state.live_rule_ids[i] = s->rules[i].id;
    s->state.committed_end = s->size;
    s->state.scanned_end = 0;
    s->state.error[0] = 0;
    cui__lv_signal(&s->wake);
}

/* 增改规则。内容完全相同时不触发重扫——用户在输入框里敲同一个字符不该重算全文。 */
cui_logview_status cui_logview_search_set(cui_logview_search *s, const cui_logview_search_rule *r) {
    if (!s || !r || !r->id || !r->text) return CUI_LOGVIEW_INVALID;
    if (strlen(r->text) >= CUI_LOGVIEW_SEARCH_QUERY) return CUI_LOGVIEW_LIMIT;
    cui__lv_lock(&s->lock);
    int slot = -1;
    for (int i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) if (s->rules[i].id == r->id) { slot = i; break; }
    if (slot < 0) for (int i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) if (!s->rules[i].id) { slot = i; break; }
    if (slot < 0) { cui__lv_unlock(&s->lock); return CUI_LOGVIEW_LIMIT; }
    ls_rule *dst = &s->rules[slot];
    if (dst->id != r->id || strcmp(dst->text, r->text) || dst->sensitive != r->case_sensitive ||
        dst->whole != r->whole_word || dst->regex != r->regex || dst->enabled != r->enabled) {
        dst->id = r->id;
        dst->revision++;             /* 修订号让旧索引失效 */
        memcpy(dst->text, r->text, strlen(r->text) + 1);
        dst->sensitive = r->case_sensitive;
        dst->whole = r->whole_word;
        dst->regex = r->regex;
        dst->enabled = r->enabled;
        ls_schedule(s);
    }
    cui__lv_unlock(&s->lock);
    return CUI_LOGVIEW_OK;
}

/* 删除规则：用稳定 ID，不靠槽位，避免"删了 R1 又加了新的 R1"时误认旧索引。 */
cui_logview_status cui_logview_search_remove(cui_logview_search *s, uint32_t id) {
    if (!s || !id) return CUI_LOGVIEW_INVALID;
    cui__lv_lock(&s->lock);
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) if (s->rules[i].id == id) {
        s->rules[i].id = 0; s->rules[i].revision++;
        ls_schedule(s);
        cui__lv_unlock(&s->lock);
        return CUI_LOGVIEW_OK;
    }
    cui__lv_unlock(&s->lock);
    return CUI_LOGVIEW_NOT_FOUND;
}

/* 追加通知：只更新长度，工作线程自己判断"稳定前沿"。
 * 反复调用同一长度是幂等的，所以视图可以每帧无脑调用。 */
cui_logview_status cui_logview_search_refresh(cui_logview_search *s, uint64_t size) {
    if (!s) return CUI_LOGVIEW_INVALID;
    cui__lv_lock(&s->lock);
    if (size < s->size) { cui__lv_unlock(&s->lock); return CUI_LOGVIEW_STALE; }
    if (size != s->size || s->state.status == CUI_LOGVIEW_CANCELLED || !s->generation) {
        s->size = size;
        ls_schedule(s);
    }
    cui__lv_unlock(&s->lock);
    return CUI_LOGVIEW_OK;
}

/* 显式取消：不销毁已发布的快照，调用方仍能看到旧结果（避免界面突然空白）。 */
void cui_logview_search_cancel(cui_logview_search *s) {
    if (!s) return;
    cui__lv_lock(&s->lock);
    s->generation++; s->pending = false;
    s->state.generation = s->generation;
    s->state.running = false;
    s->state.status = CUI_LOGVIEW_CANCELLED;
    cui__lv_unlock(&s->lock);
}

/* 取状态副本（不暴露线程拥有的可变数据）。count 是所有规则合并后的总数。 */
void cui_logview_search_get_state(cui_logview_search *s, cui_logview_search_state *out) {
    if (!s || !out) return;
    cui__lv_lock(&s->lock);
    *out = s->state;
    out->memory_bytes = s->allocated;
    out->count = cui_logview_search_count(s->published, 0);
    cui__lv_unlock(&s->lock);
}

/* 流式标记独立于最终快照：UI 每 100 ms 拷一份约 4.6 KiB 的位图即可展示扫描过程。 */
void cui_logview_search_markers(cui_logview_search *s, cui_logview_search_marks *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!s) return;
    cui__lv_lock(&s->lock);
    *out = s->marks;
    cui__lv_unlock(&s->lock);
}

/* 快照内位图与索引一起冻结：UI 不需要再从不同时间点取计数和标记。 */
void cui_logview_search_snapshot_markers(const cui_logview_search_snapshot *snap, cui_logview_search_marks *out) {
    if (!out) return;
    if (snap) *out = snap->marks; else memset(out, 0, sizeof *out);
}

/* 取快照引用（UI 帧边界用）。 */
cui_logview_search_snapshot *cui_logview_search_acquire(cui_logview_search *s) {
    if (!s) return NULL;
    cui__lv_lock(&s->lock);
    cui_logview_search_snapshot *snap = s->published;
    if (snap) snap->refs++;
    cui__lv_unlock(&s->lock);
    return snap;
}

/* 规则是否仍与当前查询一致。
 * 注意：任务世代随**追加**改变，规则修订只随**查询**改变——UI 不能用前者清空结果，
 * 否则日志每追加一行整个搜索结果就要重排，界面会一直闪。 */
bool cui_logview_search_snapshot_matches(cui_logview_search *s, const cui_logview_search_snapshot *snap) {
    if (!s || !snap) return false;
    bool matches = true;
    cui__lv_lock(&s->lock);
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
        if (s->rules[i].id != snap->rules[i].id || s->rules[i].revision != snap->rules[i].revision) { matches = false; break; }
    cui__lv_unlock(&s->lock);
    return matches;
}

/* 新快照是否覆盖了旧快照的已搜范围。
 * 追加时不能发布"撤掉了尾行结果、但还没重搜尾行"的过渡态，
 * 否则用户会看到结果数短暂变少又变回来。 */
bool cui_logview_search_snapshot_replaces(const cui_logview_search_snapshot *old, const cui_logview_search_snapshot *next) {
    if (!next) return false;
    if (!old) return true;
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
        const ls_index *a = &old->rules[i], *b = &next->rules[i];
        if (!a->id || a->id != b->id || a->revision != b->revision) continue;
        if (b->size < a->size || (a->complete && !b->complete && b->size == a->size)) return false;
    }
    return true;
}

/* 对已有快照加引用（Peek 拖选时冻结当前版本）。 */
cui_logview_search_snapshot *cui_logview_search_retain(cui_logview_search_snapshot *snap) {
    if (!snap) return NULL;
    cui__lv_lock(&snap->owner->lock);
    snap->refs++;
    cui__lv_unlock(&snap->owner->lock);
    return snap;
}

/* 释放引用；页回收与后台分配共享同一把内存计数锁。 */
void cui_logview_search_release(cui_logview_search_snapshot *snap) {
    if (!snap) return;
    cui_logview_search *s = snap->owner;
    cui__lv_lock(&s->lock);
    ls_release(snap);
    cui__lv_unlock(&s->lock);
}

/* 计数：不额外复制结果数组，直接把各规则 count 相加。 */
uint64_t cui_logview_search_count(const cui_logview_search_snapshot *snap, uint32_t id) {
    uint64_t count = 0;
    if (snap) for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
        if (!id || snap->rules[i].id == id) count += snap->rules[i].count;
    return count;
}

/* 合并 rank = 各规则 rank 之和；既是"第几个结果"的基础，也是像素桶密度统计的基础。 */
uint64_t cui_logview_search_rank(const cui_logview_search_snapshot *snap, uint32_t id, uint64_t position) {
    uint64_t count = 0;
    if (snap) for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
        if (!id || snap->rules[i].id == id) count += ls_rank(&snap->rules[i], position);
    return count;
}

/* 合并索引取第 K 条：
 *   先二分出"字节位置 lo"，再把所有规则在 lo 处的命中按 (end, rule_id) 排序，
 *   因为同一位置可能被多条规则命中（例如 ERROR 和 ERROR42）。
 *   这样不需要把所有规则的结果物理合并成一份（那会多占一倍内存）。 */
bool cui_logview_search_get(const cui_logview_search_snapshot *snap, uint32_t id, uint64_t ordinal, cui_logview_search_hit *out) {
    if (!snap || !out || ordinal >= cui_logview_search_count(snap, id)) return false;
    if (id) {
        for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
            if (snap->rules[i].id == id) return ls_get(&snap->rules[i], ordinal, out);
        return false;
    }
    uint64_t lo = 0, hi = snap->size;
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (cui_logview_search_rank(snap, 0, mid + 1) <= ordinal) lo = mid + 1; else hi = mid;
    }
    cui_logview_search_hit ties[CUI_LOGVIEW_SEARCH_RULES];
    unsigned count = 0;
    uint64_t before = cui_logview_search_rank(snap, 0, lo);
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
        cui_logview_search_hit h;
        const ls_index *idx = &snap->rules[i];
        if (ls_get(idx, ls_rank(idx, lo), &h) && h.start == lo) {
            unsigned j = count++;
            while (j && (ties[j - 1].end > h.end || (ties[j - 1].end == h.end && ties[j - 1].rule_id > h.rule_id))) {
                ties[j] = ties[j - 1]; j--;
            }
            ties[j] = h;
        }
    }
    if (ordinal - before >= count) return false;
    *out = ties[ordinal - before];
    return true;
}

/* 先取消并 join，保证搜索器还能把取消中的 READ 消费干净，之后才允许销毁文件 worker。 */
void cui_logview_search_destroy(cui_logview_search *s) {
    if (!s) return;
    cui__lv_lock(&s->lock);
    s->closing = true;
    s->generation++;
    cui__lv_signal(&s->wake);
    cui__lv_unlock(&s->lock);
    cui__lv_join(s->thread);
    ls_release(s->published);
    ls_release(s->resume);
    cui__lv_cond_destroy(&s->wake);
    cui__lv_mutex_destroy(&s->lock);
    free(s);
}

/* ============================================================================
 * 二、词法引擎（cui_logview_lexer）
 * ==========================================================================*/
#define LX_CHUNK 32768              /* 块边界网格：32 KiB */
#define LX_INPUT (1024 * 1024)      /* 单次输入上限：1 MiB */
/* 单次最多输出样式段。一个块是 32 KiB：日志行 70~90 字节，四十来行就要
 * 一万多段（每行十几段：时间戳、级别、数字、十六进制、字面量各算一段）。
 * 4096 段只够 30 KiB 出头的文件，再大就整块按 LIMIT 丢弃——表现是"前几行
 * 有颜色、之后整篇灰掉"，改规则也救不回来。留两倍余量。 */
#define LX_RUNS 16384               /* 单次最多输出样式段 */
#define LX_CACHE 16                 /* 缓存块数 */
#define LX_POINTS 256               /* 跨行状态检查点数 */
#define LX_BUDGET (2 * 1024 * 1024) /* 缓存字节预算 */

/* 一个缓存块：一段连续的原文范围及其样式段/SGR 段。 */
typedef struct {
    uint64_t start, end, stamp;     /* stamp 用于 LRU 淘汰 */
    size_t count, bytes; unsigned refs;
    cui_logview_style_run *runs;
    cui_logview_sgr_run *sgr; size_t sgr_count;
} lx_block;

/* 检查点：某个块边界处的跨行状态（64 字节），用于从中间开始分析。 */
typedef struct { uint64_t offset; unsigned char state[CUI_LOGVIEW_LEX_STATE]; } lx_point;

struct cui_logview_lexer {
    cui_logview_worker *io;
    cui__lv_mutex lock; cui__lv_cond wake; cui__lv_thread thread;
    bool closing, pending, busy;
    cui_logview_lexer_desc desc;
    uint64_t generation, size, start, end, stamp, pre_start, pre_end, request_revision;
    int direction;
    lx_block *blocks[LX_CACHE];
    lx_point points[LX_POINTS]; unsigned point_count, point_next;
    size_t allocated;
    cui_logview_lexer_state state;
};

/* 只读快照：固定持 16 个块引用，查询时不持锁、不访问文件。 */
struct cui_logview_style_snapshot { cui_logview_lexer *owner; lx_block *blocks[LX_CACHE]; };

typedef struct { cui_logview_lexer *lexer; uint64_t generation; cui_logview_status status; uint64_t size; } lx_run;

/* 取消判定：配置/视口更新不等待旧任务完成，旧任务在回调里自己看到并退出。 */
static bool lx_cancelled(void *context) {
    lx_run *run = context;
    cui_logview_lexer *l = run->lexer;
    cui__lv_lock(&l->lock);
    bool stop = l->closing || l->generation != run->generation;
    cui__lv_unlock(&l->lock);
    if (stop) run->status = CUI_LOGVIEW_CANCELLED;
    return stop;
}

/* 读一块字节到自己的缓冲。取消后也要取走结果，归还任务槽与预算。 */
static bool lx_read(lx_run *run, uint64_t at, size_t length, unsigned char *bytes) {
    cui_logview_request q = {0};
    q.kind = CUI_LOGVIEW_TASK_READ;
    q.position = at; q.length = length;
    uint64_t id = 0;
    cui_logview_status status;
    do {
        if (lx_cancelled(run)) return false;
        status = cui_logview_worker_submit(run->lexer->io, &q, &id);
        if (status == CUI_LOGVIEW_WOULD_BLOCK) lv_worker_wait_capacity(run->lexer->io, length);
    } while (status == CUI_LOGVIEW_WOULD_BLOCK);
    if (status != CUI_LOGVIEW_OK) { run->status = status; return false; }
    cui_logview_result result = {0};
    do {
        if (lx_cancelled(run)) cui_logview_worker_cancel(run->lexer->io, id);
        status = cui_logview_worker_take(run->lexer->io, id, &result);
        if (status == CUI_LOGVIEW_PENDING) lv_worker_wait(run->lexer->io, id);
    } while (status == CUI_LOGVIEW_PENDING);
    if (run->status != CUI_LOGVIEW_CANCELLED) {
        run->status = status == CUI_LOGVIEW_OK ? result.progress.status : status;
        if (run->status == CUI_LOGVIEW_OK && result.data_size != length) run->status = CUI_LOGVIEW_IO;
        if (run->status == CUI_LOGVIEW_OK && length) memcpy(bytes, result.data, length);
    }
    cui__lv_lock(&run->lexer->lock);
    run->lexer->state.read_bytes += result.data_size;
    cui__lv_unlock(&run->lexer->lock);
    cui_logview_result_dispose(&result);
    return run->status == CUI_LOGVIEW_OK;
}

/* 释放块引用；调用者持锁。被 UI 快照固顶的旧块不会在这里被回收。 */
static void lx_release(cui_logview_lexer *l, lx_block *block) {
    if (!block || --block->refs) return;
    l->allocated -= block->bytes;
    free(block->sgr); free(block->runs); free(block);
}

/* [start,end) 是否被缓存完整覆盖（不允许把未知空洞当成默认样式）。 */
static bool lx_covered(cui_logview_lexer *l, uint64_t start, uint64_t end) {
    while (start < end) {
        uint64_t next = start;
        for (unsigned i = 0; i < LX_CACHE; i++)
            if (l->blocks[i] && l->blocks[i]->start <= start && l->blocks[i]->end > next) next = l->blocks[i]->end;
        if (next == start) return false;
        start = next;
    }
    return true;
}

/* 向后找完整逻辑行起点（无状态回调需要"从行首开始"）。
 * 单次最多回溯 1 MiB，超过就报 LIMIT——超长行的词法本来也没有意义。 */
static uint64_t lx_line_start(lx_run *run, uint64_t at, uint64_t size, unsigned char *buffer) {
    (void)size;
    uint64_t original = at;
    while (at) {
        size_t n = at > LX_CHUNK ? LX_CHUNK : (size_t)at;
        if (!lx_read(run, at - n, n, buffer)) return 0;
        for (size_t i = n; i; i--) if (buffer[i - 1] == '\n') return at - n + i;
        at -= n;
        if (original - at >= LX_INPUT) { run->status = CUI_LOGVIEW_LIMIT; return 0; }
    }
    return 0;
}

/* 在固定字节边界之后找第一个完整行起点（把 32 KiB 网格吸附到行首）。 */
static uint64_t lx_line_after(lx_run *run, uint64_t boundary, unsigned char *buffer) {
    if (!boundary || boundary >= run->size) return boundary < run->size ? boundary : run->size;
    if (!lx_read(run, boundary - 1, 1, buffer)) return boundary;
    if (buffer[0] == '\n') return boundary;
    uint64_t at = boundary;
    while (at < run->size) {
        size_t n = run->size - at > LX_CHUNK ? LX_CHUNK : (size_t)(run->size - at);
        if (!lx_read(run, at, n, buffer)) return boundary;
        const unsigned char *lf = (const unsigned char *)memchr(buffer, '\n', n);
        if (lf) return at + (uint64_t)(lf - buffer) + 1;
        at += n;
        if (at - boundary >= LX_INPUT) { run->status = CUI_LOGVIEW_LIMIT; return boundary; }
    }
    return at;
}

/* 稳定分块：把起点吸附到"32 KiB 网格之后的第一行"。这样同一段原文
 * 不会因为视口第一行变了就换边界，缓存才有意义。 */
static size_t lx_input(lx_run *run, uint64_t at, uint64_t size, unsigned char *buffer) {
    uint64_t boundary = at - at % LX_CHUNK + LX_CHUNK;
    uint64_t end = lx_line_after(run, boundary < size ? boundary : size, buffer);
    if (run->status != CUI_LOGVIEW_OK) return 0;
    if (end <= at || end - at > LX_INPUT) { run->status = CUI_LOGVIEW_LIMIT; return 0; }
    size_t n = (size_t)(end - at);
    return lx_read(run, at, n, buffer) ? n : 0;
}

/* 按方向找第一个未被覆盖的缺口。reverse=true 表示从后往前找。 */
static bool lx_gap(cui_logview_lexer *l, uint64_t a, uint64_t b, bool reverse, uint64_t *target) {
    while (a < b) {
        uint64_t next = reverse ? b : a;
        for (unsigned i = 0; i < LX_CACHE; i++) {
            lx_block *p = l->blocks[i];
            if (!p) continue;
            if (!reverse && p->start <= a && p->end > next) next = p->end;
            if (reverse && p->start < b && p->end >= b && p->start < next) next = p->start;
        }
        if (next == (reverse ? b : a)) { *target = reverse ? b - 1 : a; return true; }
        if (reverse) b = next; else a = next;
    }
    return false;
}

/* 挑下一块要算的区间：可见缺口优先，然后按滚动方向预取，最后补反方向。
 * 每完成一块都重新调用一次，所以用户快速滚动时"当前屏"总是最先补上。 */
static bool lx_choose(cui_logview_lexer *l, uint64_t *target) {
    if (lx_gap(l, l->start, l->end, false, target)) return true;
    if (l->direction < 0) {
        if (lx_gap(l, l->pre_start, l->start, true, target)) return true;
        return lx_gap(l, l->end, l->pre_end, false, target);
    }
    if (lx_gap(l, l->end, l->pre_end, false, target)) return true;
    return lx_gap(l, l->pre_start, l->start, true, target);
}

/* 校验回调输出：必须有序、不重叠、在输入范围内、style < 64；
 * 然后合并相邻同样式段，并丢掉 style=0（默认样式不占缓存）。 */
static bool lx_normalize(lx_run *run, cui_logview_style_run *runs, size_t *count, size_t length) {
    if (*count > LX_RUNS) { run->status = CUI_LOGVIEW_LIMIT; return false; }
    size_t out = 0;
    uint64_t end = 0;
    for (size_t i = 0; i < *count; i++) {
        cui_logview_style_run r = runs[i];
        if (!r.length || r.start < end || (uint64_t)r.start + r.length > length || r.style >= CUI_LOGVIEW_STYLE_COUNT) {
            run->status = CUI_LOGVIEW_INVALID;
            return false;
        }
        end = (uint64_t)r.start + r.length;
        if (!r.style) continue;
        if (out && runs[out - 1].style == r.style && runs[out - 1].start + runs[out - 1].length == r.start)
            runs[out - 1].length += r.length;
        else runs[out++] = r;
    }
    *count = out;
    return true;
}

/* 发布一块：复制样式段，然后按"同范围替换 / 可见区外最旧淘汰"选槽。
 * 预算超限返回 LIMIT（宁可少算一块，也不能挤爆内存）。 */
static bool lx_publish(lx_run *run, uint64_t start, uint64_t end, const cui_logview_style_run *runs,
                       size_t count, const cui_logview_sgr_run *sgr, size_t sgr_count) {
    cui_logview_lexer *l = run->lexer;
    lx_block *block = calloc(1, sizeof *block);
    if (!block) { run->status = CUI_LOGVIEW_NOMEM; return false; }
    if (count) {
        block->runs = malloc(count * sizeof *runs);
        if (!block->runs) { free(block); run->status = CUI_LOGVIEW_NOMEM; return false; }
        memcpy(block->runs, runs, count * sizeof *runs);
    }
    if (sgr_count) {
        block->sgr = malloc(sgr_count * sizeof *sgr);
        if (!block->sgr) { free(block->runs); free(block); run->status = CUI_LOGVIEW_NOMEM; return false; }
        memcpy(block->sgr, sgr, sgr_count * sizeof *sgr);
    }
    block->sgr_count = sgr_count;
    block->refs = 1;
    block->start = start; block->end = end; block->count = count;
    block->bytes = sizeof *block + count * sizeof *runs + sgr_count * sizeof *sgr;
    cui__lv_lock(&l->lock);
    /* 追加只让"旧 EOF 块"失效；仍在计算的历史完整块可以安全发布。 */
    if (l->closing || l->generation != run->generation || (end == run->size && run->size != l->size)) {
        cui__lv_unlock(&l->lock);
        free(block->sgr); free(block->runs); free(block);
        run->status = CUI_LOGVIEW_CANCELLED;
        return false;
    }
    if (lx_covered(l, start, end)) {
        cui__lv_unlock(&l->lock);
        free(block->sgr); free(block->runs); free(block);
        return true;   /* 已有相同覆盖，丢弃新块（幂等） */
    }
    unsigned slot = LX_CACHE;
    uint64_t oldest = UINT64_MAX;
    for (unsigned i = 0; i < LX_CACHE; i++) {
        lx_block *p = l->blocks[i];
        if (!p) { slot = i; break; }
        if (p->start == start && p->end == end) { slot = i; break; }
        bool visible = p->start < l->end && p->end > l->start;
        if (!visible && p->stamp < oldest) { slot = i; oldest = p->stamp; }
    }
    if (slot == LX_CACHE) { run->status = CUI_LOGVIEW_LIMIT; goto failed; }
    size_t reclaim = l->blocks[slot] && l->blocks[slot]->refs == 1 ? l->blocks[slot]->bytes : 0;
    if (l->allocated - reclaim + block->bytes > LX_BUDGET) { run->status = CUI_LOGVIEW_LIMIT; goto failed; }
    lx_release(l, l->blocks[slot]);
    block->stamp = ++l->stamp;
    l->allocated += block->bytes;
    l->blocks[slot] = block;
    l->state.published_blocks++;
    l->state.revision++;
    cui__lv_unlock(&l->lock);
    return true;
failed:
    cui__lv_unlock(&l->lock);
    free(block->sgr); free(block->runs); free(block);
    return false;
}

/* 词法线程主循环：一次处理一个稳定块。
 * 滚动**不会**取消在途块（那会导致永远算不完），只在块之间重新排优先级。 */
static CUI__LV_THREAD_RETURN lx_main(void *user) {
    cui_logview_lexer *l = user;
    unsigned char *buffer = malloc(LX_INPUT);
    cui_logview_style_run *runs = malloc(LX_RUNS * sizeof *runs);
    cui_logview_sgr_run *sgr = NULL;
    for (;;) {
        cui__lv_lock(&l->lock);
        while (!l->pending && !l->closing) cui__lv_wait(&l->wake, &l->lock);
        if (l->closing) { cui__lv_unlock(&l->lock); break; }
        uint64_t target = 0;
        if ((!l->desc.lex && !l->desc.sgr) || !lx_choose(l, &target)) {
            /* 没有工作（或没配回调）：清状态后继续睡。 */
            l->pending = false;
            l->state.running = false;
            l->state.status = CUI_LOGVIEW_OK;
            cui__lv_unlock(&l->lock);
            continue;
        }
        l->pending = false; l->busy = true;
        uint64_t epoch = l->generation, size = l->size, request = l->request_revision, at = 0;
        cui_logview_lexer_desc desc = l->desc;
        if (!desc.lex) desc.stateless = true;
        /* 有状态回调：从 <= target 的最近检查点开始，重放前缀而不是重读全文。 */
        unsigned char entry[CUI_LOGVIEW_LEX_STATE] = {0};
        if (!desc.stateless) for (unsigned i = 0; i < l->point_count; i++)
            if (l->points[i].offset <= target && l->points[i].offset > at) {
                at = l->points[i].offset;
                memcpy(entry, l->points[i].state, sizeof entry);
            }
        cui__lv_unlock(&l->lock);
        lx_run run = {l, epoch, CUI_LOGVIEW_OK, size};
        if (desc.sgr && !sgr) sgr = malloc(LX_RUNS * sizeof *sgr);
        if (!buffer || !runs || (desc.sgr && !sgr)) run.status = CUI_LOGVIEW_NOMEM;
        if (desc.stateless && run.status == CUI_LOGVIEW_OK) {
            uint64_t line = lx_line_start(&run, target, size, buffer);
            if (run.status == CUI_LOGVIEW_OK) at = lx_line_after(&run, line - line % LX_CHUNK, buffer);
        }
        size_t n = run.status == CUI_LOGVIEW_OK ? lx_input(&run, at, size, buffer) : 0;
        unsigned char exit_state[CUI_LOGVIEW_LEX_STATE] = {0};
        if (n && !lx_cancelled(&run)) {
            cui_logview_lex_input input = {at, size, buffer, n, at + n == size, entry, lx_cancelled, &run};
            size_t count = 0, sgr_count = 0;
            cui__lv_lock(&l->lock); l->state.analyzed_bytes += n; cui__lv_unlock(&l->lock);
            if (desc.lex) run.status = desc.lex(desc.user, &input, runs, LX_RUNS, &count, exit_state);
            if (run.status == CUI_LOGVIEW_OK && desc.sgr) run.status = cui_logview_sgr_scan(&input, sgr, LX_RUNS, &sgr_count);
            if (run.status == CUI_LOGVIEW_PENDING) run.status = CUI_LOGVIEW_INVALID; /* 回调不应返回 PENDING */
            if (run.status == CUI_LOGVIEW_OK && !lx_cancelled(&run) && lx_normalize(&run, runs, &count, n)) {
                if (at + n > target) lx_publish(&run, at, at + n, runs, count, sgr, sgr_count);
                /* 记一个检查点，供后续从中间启动。 */
                cui__lv_lock(&l->lock);
                if (run.status == CUI_LOGVIEW_OK && epoch == l->generation && at + n < size) {
                    unsigned slot = l->point_next;
                    l->points[slot].offset = at + n;
                    memcpy(l->points[slot].state, exit_state, sizeof exit_state);
                    l->point_next = (slot + 1) % LX_POINTS;
                    if (l->point_count < LX_POINTS) l->point_count++;
                }
                cui__lv_unlock(&l->lock);
            }
        }
        cui__lv_lock(&l->lock);
        l->busy = false;
        if (run.status == CUI_LOGVIEW_CANCELLED) l->state.cancelled_tasks++;
        if (epoch == l->generation) {
            uint64_t next;
            bool more = lx_choose(l, &next);
            l->pending = more && (run.status == CUI_LOGVIEW_OK || run.status == CUI_LOGVIEW_CANCELLED ||
                                  request != l->request_revision);
            l->state.running = l->pending;
            l->state.total = l->end - l->start;
            l->state.completed = lx_covered(l, l->start, l->end) ? l->state.total : 0;
            l->state.status = l->pending ? CUI_LOGVIEW_PENDING : run.status;
        }
        cui__lv_unlock(&l->lock);
    }
    free(buffer); free(runs); free(sgr);
    return 0;
}

/* 创建词法引擎：只开线程，不读文件（文件归借用的 worker）。 */
cui_logview_status cui_logview_lexer_create(cui_logview_worker *io, cui_logview_lexer **out) {
    if (out) *out = NULL;
    if (!io || !out) return CUI_LOGVIEW_INVALID;
    cui_logview_lexer *l = calloc(1, sizeof *l);
    if (!l) return CUI_LOGVIEW_NOMEM;
    l->io = io;
    if (cui__lv_mutex_init(&l->lock)) { free(l); return CUI_LOGVIEW_IO; }
    if (cui__lv_cond_init(&l->wake)) { cui__lv_mutex_destroy(&l->lock); free(l); return CUI_LOGVIEW_IO; }
    if (cui__lv_thread_start(&l->thread, lx_main, l)) {
        cui__lv_cond_destroy(&l->wake); cui__lv_mutex_destroy(&l->lock); free(l);
        return CUI_LOGVIEW_IO;
    }
    *out = l;
    return CUI_LOGVIEW_OK;
}

/* 替换回调：世代 +1 让旧任务作废，缓存/检查点整体清零。
 * 正在执行旧回调的线程会把自己的输出丢掉（发布时校验世代）。 */
void cui_logview_lexer_set(cui_logview_lexer *l, const cui_logview_lexer_desc *desc) {
    if (!l) return;
    cui__lv_lock(&l->lock);
    l->generation++;
    l->pending = false;
    memset(&l->desc, 0, sizeof l->desc);
    if (desc) l->desc = *desc;
    l->point_count = l->point_next = 0;
    l->start = l->end = l->pre_start = l->pre_end = 0;
    for (unsigned i = 0; i < LX_CACHE; i++) { lx_release(l, l->blocks[i]); l->blocks[i] = NULL; }
    uint64_t revision = l->state.revision + 1;
    memset(&l->state, 0, sizeof l->state);
    l->state.generation = l->generation;
    l->state.revision = revision;
    cui__lv_unlock(&l->lock);
}

/* 更新可见窗口与滚动方向：只重排块级优先级，不取消同一回调下的在途块。 */
cui_logview_status cui_logview_lexer_request_window(cui_logview_lexer *l, uint64_t size, uint64_t start, uint64_t end,
    uint64_t pre_start, uint64_t pre_end, int direction) {
    if (!l || start > end || end > size || pre_start > start || pre_end < end || pre_end > size) return CUI_LOGVIEW_INVALID;
    /* 预取总窗口必须能驻留缓存（12 块 = 384 KiB），否则会"自己挤自己"无限重算。
     * 12 个网格里给行边界扩展留 4 槽。 */
    if (end - start > 12u * LX_CHUNK) return CUI_LOGVIEW_LIMIT;
    uint64_t room = 12u * LX_CHUNK - (end - start), before = start - pre_start, after = pre_end - end;
    if (before > 4u * LX_CHUNK) before = 4u * LX_CHUNK;
    if (after > 4u * LX_CHUNK) after = 4u * LX_CHUNK;
    if (direction < 0) {
        if (before > room) before = room;
        if (after > room - before) after = room - before;
    } else {
        if (after > room) after = room;
        if (before > room - after) before = room - after;
    }
    pre_start = start - before;
    pre_end = end + after;
    cui__lv_lock(&l->lock);
    if (size < l->size) { cui__lv_unlock(&l->lock); return CUI_LOGVIEW_STALE; }
    bool changed = size != l->size || start != l->start || end != l->end ||
        pre_start != l->pre_start || pre_end != l->pre_end || direction != l->direction;
    /* 文件变长：旧 EOF 块的"eof=true"不再成立，直接丢。 */
    if (size > l->size) for (unsigned i = 0; i < LX_CACHE; i++)
        if (l->blocks[i] && l->blocks[i]->end == l->size) {
            lx_release(l, l->blocks[i]);
            l->blocks[i] = NULL;
            l->state.revision++;
        }
    l->size = size;
    if ((!l->desc.lex && !l->desc.sgr) || !changed) { cui__lv_unlock(&l->lock); return CUI_LOGVIEW_OK; }
    l->state.requests++;
    l->request_revision++;
    l->start = start; l->end = end; l->pre_start = pre_start; l->pre_end = pre_end; l->direction = direction;
    /* 可见块打上最新时间戳，避免被淘汰。 */
    for (unsigned i = 0; i < LX_CACHE; i++)
        if (l->blocks[i] && l->blocks[i]->start < end && l->blocks[i]->end > start) l->blocks[i]->stamp = ++l->stamp;
    if (lx_covered(l, start, end)) l->state.cache_hits++;
    uint64_t target;
    l->pending = lx_choose(l, &target);
    l->state.running = l->pending || l->busy;
    l->state.status = l->state.running ? CUI_LOGVIEW_PENDING : CUI_LOGVIEW_OK;
    if (l->pending) cui__lv_signal(&l->wake);
    cui__lv_unlock(&l->lock);
    return CUI_LOGVIEW_OK;
}

/* 显式范围请求：不自动扩展预取，便于业务与测试严格控制后台范围。 */
cui_logview_status cui_logview_lexer_request(cui_logview_lexer *l, uint64_t size, uint64_t start, uint64_t end) {
    return cui_logview_lexer_request_window(l, size, start, end, start, end, 1);
}

/* 取快照（最多 16 块引用）；查询不持锁、不访问文件。 */
cui_logview_style_snapshot *cui_logview_lexer_acquire(cui_logview_lexer *l) {
    return cui_logview_lexer_acquire_range(l, 0, UINT64_MAX);
}

cui_logview_style_snapshot *cui_logview_lexer_acquire_range(cui_logview_lexer *l, uint64_t start, uint64_t end) {
    if (!l) return NULL;
    cui_logview_style_snapshot *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->owner = l;
    cui__lv_lock(&l->lock);
    for (unsigned i = 0; i < LX_CACHE; i++) {
        lx_block *b = l->blocks[i];
        if (b && b->start < end && b->end > start) { s->blocks[i] = b; b->refs++; }
    }
    cui__lv_unlock(&l->lock);
    return s;
}

/* UI 帧边界释放旧引用：后台淘汰不会让正在绘制的指针悬空。 */
void cui_logview_style_release(cui_logview_style_snapshot *s) {
    if (!s) return;
    cui_logview_lexer *l = s->owner;
    cui__lv_lock(&l->lock);
    for (unsigned i = 0; i < LX_CACHE; i++) lx_release(l, s->blocks[i]);
    cui__lv_unlock(&l->lock);
    free(s);
}

/* 块内二分稀疏段；缺省间隙确认为 style=0，未知块返回 false（绝不猜）。 */
bool cui_logview_style_at(const cui_logview_style_snapshot *s, uint64_t offset, uint16_t *style) {
    if (style) *style = 0;
    if (!s || !style) return false;
    for (unsigned i = 0; i < LX_CACHE; i++) {
        const lx_block *b = s->blocks[i];
        if (!b || offset < b->start || offset >= b->end) continue;
        uint64_t pos = offset - b->start;
        size_t lo = 0, hi = b->count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (b->runs[mid].start <= pos) lo = mid + 1; else hi = mid;
        }
        if (lo && pos < (uint64_t)b->runs[lo - 1].start + b->runs[lo - 1].length) *style = b->runs[lo - 1].style;
        return true;
    }
    return false;
}

/* SGR 查询与样式查询同构，只是用 sgr 数组。样式 ID 和 RGB 不做笛卡尔积展开。 */
bool cui_logview_sgr_at(const cui_logview_style_snapshot *s, uint64_t offset, cui_logview_sgr_style *style) {
    if (style) memset(style, 0, sizeof *style);
    if (!s || !style) return false;
    for (unsigned i = 0; i < LX_CACHE; i++) {
        const lx_block *b = s->blocks[i];
        if (!b || offset < b->start || offset >= b->end) continue;
        uint64_t pos = offset - b->start;
        size_t lo = 0, hi = b->sgr_count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (b->sgr[mid].start <= pos) lo = mid + 1; else hi = mid;
        }
        if (lo && pos < (uint64_t)b->sgr[lo - 1].start + b->sgr[lo - 1].length) *style = b->sgr[lo - 1].style;
        return true;
    }
    return false;
}

/* 状态副本：含缓存字节、块数、检查点数与最近一次可见区是否算完。 */
void cui_logview_lexer_get_state(cui_logview_lexer *l, cui_logview_lexer_state *out) {
    if (!l || !out) return;
    cui__lv_lock(&l->lock);
    *out = l->state;
    out->running = l->pending || l->busy;
    out->visible_complete = lx_covered(l, l->start, l->end);
    out->cache_bytes = l->allocated;
    out->checkpoints = l->point_count;
    out->blocks = 0;
    for (unsigned i = 0; i < LX_CACHE; i++) if (l->blocks[i]) out->blocks++;
    cui__lv_unlock(&l->lock);
}

/* 关闭：等合作式回调自己返回，不强杀用户线程，也不销毁借用的文件 worker。 */
void cui_logview_lexer_destroy(cui_logview_lexer *l) {
    if (!l) return;
    cui__lv_lock(&l->lock);
    l->closing = true;
    l->generation++;
    cui__lv_signal(&l->wake);
    cui__lv_unlock(&l->lock);
    cui__lv_join(l->thread);
    for (unsigned i = 0; i < LX_CACHE; i++) lx_release(l, l->blocks[i]);
    cui__lv_cond_destroy(&l->wake);
    cui__lv_mutex_destroy(&l->lock);
    free(l);
}

/* ============================================================================
 * 三、SGR（ANSI 转义序列）解析
 * ----------------------------------------------------------------------------
 *  只认 CSI ... m，其余（光标移动、清屏、OSC）一律当普通文本显示。
 *  状态机参数上限：256 字节、64 个主参数、每组 8 个子参数。
 *  任何语法错误都保留原状态、原文本，绝不发布"半解析"结果。
 * ==========================================================================*/
#define SG_PARAMS 64
#define SG_BYTES 256

typedef struct { unsigned value[8], count; bool empty[8]; } sg_param;

/* 属性开/关都要记 mask：这样 SGR 22 能覆盖词法规则给出的粗体。 */
static void sg_attribute(cui_logview_sgr_style *s, unsigned bits, bool enabled) {
    s->mask |= (uint16_t)bits;
    if (enabled) s->attributes |= (uint16_t)bits; else s->attributes &= (uint16_t)~bits;
}

/* RGB/索引色参数必须完整且在 0..255 内；错误不能"猜"成后续属性。 */
static bool sg_color(cui_logview_sgr_style *s, bool background, unsigned mode, const unsigned *p, unsigned n) {
    uint32_t color = 0;
    uint8_t kind = 0;
    if (mode == 5 && n == 1 && p[0] <= 255) { kind = 1; color = p[0]; }
    else if (mode == 2 && n == 3 && p[0] <= 255 && p[1] <= 255 && p[2] <= 255) {
        kind = 2; color = (p[0] << 16) | (p[1] << 8) | p[2];
    } else return false;
    if (background) { s->background = color; s->background_kind = kind; }
    else { s->foreground = color; s->foreground_kind = kind; }
    return true;
}

/* 原子应用一组参数：先算到临时状态，全部成功才提交。
 * 支持两种 38/48 写法：冒号式（38:2::r:g:b）与分号式（38;2;r;g;b）。 */
static bool sg_apply(cui_logview_sgr_style *s, const sg_param *p, unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        unsigned code = p[i].value[0];
        if (code == 38 || code == 48) {
            if (p[i].count > 1) {
                unsigned mode = p[i].value[1], at = 2, n = p[i].count;
                if (mode == 2 && n == 6) { if (!p[i].empty[2] && p[i].value[2] != 0) return false; at = 3; }
                if (p[i].empty[1]) return false;
                for (unsigned k = at; k < n; k++) if (p[i].empty[k]) return false;
                if (!sg_color(s, code == 48, mode, p[i].value + at, n - at)) return false;
            } else {
                if (i + 1 >= count || p[i + 1].count != 1) return false;
                unsigned mode = p[++i].value[0], n = mode == 5 ? 1 : mode == 2 ? 3 : 0, color[3] = {0};
                if (!n || i + n >= count) return false;
                for (unsigned k = 0; k < n; k++) {
                    i++;
                    if (p[i].count != 1 || p[i].empty[0]) return false;
                    color[k] = p[i].value[0];
                }
                if (!sg_color(s, code == 48, mode, color, n)) return false;
            }
            continue;
        }
        if (p[i].count > 1) {
            /* 4:2 表示双下划线；其它子参数形式的下划线当普通下划线处理。 */
            if (code == 4 && p[i].count == 2) {
                sg_attribute(s, CUI_LOGVIEW_UNDERLINE, p[i].value[1] != 0);
                sg_attribute(s, CUI_LOGVIEW_SGR_DOUBLE, p[i].value[1] == 2);
            }
            continue;
        }
        if (code == 0) memset(s, 0, sizeof *s);
        else if (code == 1) sg_attribute(s, CUI_LOGVIEW_BOLD, true);
        else if (code == 2) sg_attribute(s, CUI_LOGVIEW_SGR_FAINT, true);
        else if (code == 3) sg_attribute(s, CUI_LOGVIEW_ITALIC, true);
        else if (code == 4 || code == 21) {
            sg_attribute(s, CUI_LOGVIEW_UNDERLINE, true);
            sg_attribute(s, CUI_LOGVIEW_SGR_DOUBLE, code == 21);
        }
        else if (code == 7 || code == 27) sg_attribute(s, CUI_LOGVIEW_SGR_INVERSE, code == 7);
        else if (code == 8 || code == 28) sg_attribute(s, CUI_LOGVIEW_SGR_HIDDEN, code == 8);
        else if (code == 9 || code == 29) sg_attribute(s, CUI_LOGVIEW_STRIKE, code == 9);
        else if (code == 22) sg_attribute(s, (unsigned)CUI_LOGVIEW_BOLD | CUI_LOGVIEW_SGR_FAINT, false);
        else if (code == 23) sg_attribute(s, CUI_LOGVIEW_ITALIC, false);
        else if (code == 24) sg_attribute(s, (unsigned)CUI_LOGVIEW_UNDERLINE | CUI_LOGVIEW_SGR_DOUBLE, false);
        else if ((code >= 30 && code <= 37) || (code >= 90 && code <= 97)) {
            s->foreground_kind = 1;
            s->foreground = code < 90 ? code - 30 : code - 90 + 8;
        }
        else if ((code >= 40 && code <= 47) || (code >= 100 && code <= 107)) {
            s->background_kind = 1;
            s->background = code < 100 ? code - 40 : code - 100 + 8;
        }
        else if (code == 39) { s->foreground_kind = 3; s->foreground = 0; }
        else if (code == 49) { s->background_kind = 3; s->background = 0; }
        /* 闪烁 / 字体编号 / 终端专有属性不执行：静态日志不该引入周期重绘。 */
    }
    return true;
}

/* 解析一个完整的 ESC [ ... m。返回消耗的字节数，0 表示不是合法序列。
 * LF / CR / 越界数字 / 未知字符都让整个序列无效（原文保持原样）。 */
static size_t sg_parse(const unsigned char *text, size_t length, cui_logview_sgr_style *state) {
    if (length < 3 || text[0] != 27 || text[1] != '[') return 0;
    sg_param p[SG_PARAMS] = {0};
    unsigned group = 0, sub = 0;
    p[0].count = 1; p[0].empty[0] = true;
    for (size_t i = 2; i < length && i < SG_BYTES; i++) {
        unsigned c = text[i];
        if (c >= '0' && c <= '9') {
            unsigned *v = &p[group].value[sub];
            if (*v > 6553 || (*v == 6553 && c > '5')) return 0;  /* 上限 65535，防溢出 */
            *v = *v * 10 + c - '0';
            p[group].empty[sub] = false;
        } else if (c == ';') {
            if (++group == SG_PARAMS) return 0;
            sub = 0; p[group].count = 1; p[group].empty[0] = true;
        } else if (c == ':') {
            if (++sub == 8) return 0;
            p[group].count = sub + 1; p[group].empty[sub] = true;
        } else if (c == 'm') {
            cui_logview_sgr_style next = *state;
            if (!sg_apply(&next, p, group + 1)) return 0;
            *state = next;
            return i + 1;
        } else return 0;
    }
    return 0;
}

/* 只保存非默认区间；相邻同状态合并；预算不足返回 LIMIT（不静默丢）。 */
static bool sg_emit(cui_logview_sgr_run *runs, size_t capacity, size_t *count, size_t start, size_t end, cui_logview_sgr_style state) {
    if (end <= start || (!state.mask && !state.foreground_kind && !state.background_kind && !state.sequence)) return true;
    if (*count && runs[*count - 1].start + runs[*count - 1].length == start &&
        !memcmp(&runs[*count - 1].style, &state, sizeof state)) {
        runs[*count - 1].length += (uint32_t)(end - start);
        return true;
    }
    if (*count == capacity) return false;
    runs[(*count)++] = (cui_logview_sgr_run){(uint32_t)start, (uint32_t)(end - start), state};
    return true;
}

/* 线性扫描：LF 无条件结束 SGR 作用域；单独 CR 与自动折行都不改变逻辑行。 */
cui_logview_status cui_logview_sgr_scan(const cui_logview_lex_input *in, cui_logview_sgr_run *runs, size_t capacity, size_t *count) {
    if (!in || !count || (!runs && capacity) || (!in->text && in->length) || in->length > UINT32_MAX) return CUI_LOGVIEW_INVALID;
    *count = 0;
    /* 绝大多数串口日志没有 ESC：一次 memchr 就快速返回。 */
    if (!in->length || !memchr(in->text, 27, in->length)) return CUI_LOGVIEW_OK;
    cui_logview_sgr_style state = {0};
    size_t start = 0, check = 0;
    for (size_t i = 0; i < in->length;) {
        if (i >= check) {
            if (in->cancelled && in->cancelled(in->cancel_context)) return CUI_LOGVIEW_CANCELLED;
            check = i + 4096;
        }
        if (in->text[i] == '\n') {
            if (!sg_emit(runs, capacity, count, start, i, state)) return CUI_LOGVIEW_LIMIT;
            memset(&state, 0, sizeof state);
            start = ++i;
            continue;
        }
        if (in->text[i] == 27) {
            cui_logview_sgr_style next = state;
            size_t n = sg_parse(in->text + i, in->length - i, &next);
            if (n) {
                /* 序列本身用低位灰色显示（sequence=1），保留原文可见性。 */
                cui_logview_sgr_style command = {0};
                command.sequence = 1;
                if (!sg_emit(runs, capacity, count, start, i, state) ||
                    !sg_emit(runs, capacity, count, i, i + n, command)) return CUI_LOGVIEW_LIMIT;
                state = next;
                i += n;
                start = i;
                continue;
            }
        }
        i++;
    }
    return sg_emit(runs, capacity, count, start, in->length, state) ? CUI_LOGVIEW_OK : CUI_LOGVIEW_LIMIT;
}

/* ============================================================================
 * 四、通用规则词法（宿主给正则，组件给样式）
 * ==========================================================================*/
struct cui_logview_rules {
    size_t count;
    pcre2_code *codes[CUI_LOGVIEW_RULE_LIMIT];
    cui_logview_text_style styles[CUI_LOGVIEW_RULE_LIMIT];
    cui_font bold, italic, bold_italic;
    cui_ctx *owner;
    cui_font measured_font;
    float measured_size, ascent, bold_ascent, italic_ascent, bold_italic_ascent;
};

/* 释放已编译的部分（失败路径与正常退出共用）。 */
void cui_logview_rules_destroy(cui_logview_rules *lexer) {
    if (!lexer) return;
    for (unsigned i = 0; i < lexer->count; i++) pcre2_code_free(lexer->codes[i]);
    free(lexer);
}

/* 把字面量转义成"只匹配它自己"的正则片段。
 * 只转义 ASCII 的非字母数字：UTF-8 多字节首字节 >= 0x80，在它前面加反斜杠
 * 会被 PCRE2 当成非法转义（UTF 模式下"\\后跟非 ASCII"没有定义）。 */
static bool lv_escape_literal(char *dst, size_t cap, const char *src) {
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        bool word = (*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
                    (*p >= 'a' && *p <= 'z') || *p == '_' || *p >= 0x80;
        if (!word) { if (n + 2 > cap) return false; dst[n++] = '\\'; }
        if (n + 2 > cap) return false;
        dst[n++] = (char)*p;
    }
    dst[n] = 0;
    return true;
}

/* 组出真正交给 PCRE2 的模式：字面量先转义，需要整词时再包一层边界。
 * 只有字面量需要重组；正则直接用原文（大小写、边界都由模式自己表达）。
 * 返回 NULL 表示"不需要重组"（调用方走 PCRE2_LITERAL 快路径）或内存不足；
 * 用 *plain 区分这两种情况。 */
static char *lv_rule_pattern(const cui_logview_rule *rule, bool *plain) {
    *plain = false;
    if (rule->regex || !rule->whole_word) { *plain = true; return NULL; }
    size_t len = strlen(rule->pattern);
    char *body = malloc(len * 2 + 1);
    if (!body) return NULL;
    if (!lv_escape_literal(body, len * 2 + 1, rule->pattern)) { free(body); return NULL; }
    /* (?<!\w) / (?!\w) 而不是 \b：规则可能以标点开头或结尾（"[ERR]"，"-"），
     * 那时 \b 要么不匹配、要么把边界定在标点上。 */
    size_t need = strlen(body) + 24;
    char *out = malloc(need);
    if (!out) { free(body); return NULL; }
    snprintf(out, need, "(?<!\\w)(?:%s)(?!\\w)", body);
    free(body);
    return out;
}

/* 编译 1..CUI_LOGVIEW_RULE_LIMIT 条规则。PCRE2 代码不可变，编译一次后由后台
 * 回调反复使用。
 *
 * 语义：**区分大小写 / 全词匹配只作用于字面量**。正则模式下这两个选项不生效
 * （编辑器和查找栏里也显示为关），模式原文决定一切：PCRE 默认就是区分大小写，
 * 想不敏感就在模式里写 (?i)。这样打开"使用正则"不会悄悄改掉用户写的模式。 */
cui_logview_status cui_logview_rules_create(const cui_logview_rule *rules, size_t count, cui_logview_rules **out, char *error, size_t capacity) {
    if (!out) return CUI_LOGVIEW_INVALID;
    *out = NULL;
    if (!rules || !count || count > CUI_LOGVIEW_RULE_LIMIT) return CUI_LOGVIEW_INVALID;
    if (error && capacity) error[0] = 0;
    cui_logview_rules *lexer = calloc(1, sizeof *lexer);
    if (!lexer) return CUI_LOGVIEW_NOMEM;
    lexer->bold = lexer->italic = lexer->bold_italic = -1;
    lexer->count = count;
    for (unsigned i = 0; i < lexer->count; i++) {
        int code; PCRE2_SIZE offset;
        if (!rules[i].pattern) { cui_logview_rules_destroy(lexer); return CUI_LOGVIEW_INVALID; }
        uint32_t options;
        const char *source = rules[i].pattern;
        bool plain = false;
        char *composed = lv_rule_pattern(&rules[i], &plain);
        if (!plain && !composed) { cui_logview_rules_destroy(lexer); return CUI_LOGVIEW_NOMEM; }
        if (rules[i].regex) {
            /* 正则：原文编译，加 AUTO_CALLOUT 便于长行匹配时检查取消。 */
            options = PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF | PCRE2_AUTO_CALLOUT;
        } else if (plain) {
            /* 纯字面量：PCRE2_LITERAL 不做元字符解析，比编译成正则快得多。
             * 注意 LITERAL 与 UTF/UCP/MATCH_INVALID_UTF 互斥（PCRE2 会报
             * "invalid option bits"），所以这条路径要换成一组干净的标志。 */
            options = PCRE2_LITERAL;
            if (!rules[i].case_sensitive) options |= PCRE2_CASELESS;
        } else {
            /* 字面量 + 全词：已经被转义并包上边界，是一条普通正则。 */
            options = PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF | PCRE2_AUTO_CALLOUT;
            if (!rules[i].case_sensitive) options |= PCRE2_CASELESS;
        }
        if (composed) source = composed;
        lexer->codes[i] = pcre2_compile((PCRE2_SPTR)source, PCRE2_ZERO_TERMINATED, options, &code, &offset, NULL);
        free(composed);
        if (!lexer->codes[i]) {
            unsigned char detail[160];
            pcre2_get_error_message(code, detail, sizeof detail);
            if (error && capacity) snprintf(error, capacity, "Rule %u at %llu: %s", i + 1, (unsigned long long)offset, detail);
            cui_logview_rules_destroy(lexer);
            return CUI_LOGVIEW_INVALID;
        }
        lexer->styles[i].foreground = CUI_RGB(rules[i].foreground);
        if (rules[i].background || rules[i].background_set) lexer->styles[i].background = CUI_RGB(rules[i].background);
        lexer->styles[i].flags = (rules[i].underline ? CUI_LOGVIEW_UNDERLINE : 0) |
            (rules[i].bold ? CUI_LOGVIEW_BOLD : 0) | (rules[i].italic ? CUI_LOGVIEW_ITALIC : 0) |
            (rules[i].fixed_background ? 0 : CUI_LOGVIEW_ADAPT_BACKGROUND) | CUI_LOGVIEW_ADAPT_FOREGROUND;
    }
    *out = lexer;
    return CUI_LOGVIEW_OK;
}

/* 匹配回调里的取消检查：只借用本次输入，快速响应世代变化。 */
static int lv_rules_callout(pcre2_callout_block *block, void *user) {
    (void)block;
    const cui_logview_lex_input *in = user;
    return in->cancelled && in->cancelled(in->cancel_context) ? PCRE2_ERROR_CALLOUT : 0;
}

/* 把 [s,e) 以 style 覆盖到"按 start 排序、互不重叠"的 run 表上。
 *
 *  只有一条规则：**后画的覆盖先画的**。调用方按规则**倒序**喂匹配，所以新
 *  span 的优先级一定高于表里已有的——直接挖掉重叠部分、在缺口里插自己即可。
 *  被压住的那条如果只盖住一部分，左边/右边的残段原样保留（最多各一段），
 *  所以一次覆盖最多让 run 数 +2。
 *
 *  from 之前的 run 都在更早的行或更早的位置，与本次覆盖无关，跳过不看。
 *  返回 false 表示容量不足（上层报 LIMIT）。 */
static bool lv_rules_stamp(cui_logview_style_run *runs, size_t capacity, size_t *count,
                           size_t from, uint32_t s, uint32_t e, uint16_t style) {
    size_t n = *count;
    size_t i0 = from;
    while (i0 < n && (uint32_t)(runs[i0].start + runs[i0].length) <= s) i0++;
    size_t i1 = i0;
    while (i1 < n && runs[i1].start < e) i1++;
    bool left = i0 < i1 && runs[i0].start < s;
    bool right = i0 < i1 && (uint32_t)(runs[i1 - 1].start + runs[i1 - 1].length) > e;
    size_t added = 1 + (left ? 1u : 0u) + (right ? 1u : 0u);
    size_t removed = i1 - i0;
    if (n - removed + added > capacity) return false;
    cui_logview_style_run l = {0, 0, 0}, r = {0, 0, 0};
    if (left) { l = runs[i0]; l.length = s - l.start; }
    if (right) {
        const cui_logview_style_run *t = &runs[i1 - 1];
        r.start = e;
        r.length = (uint32_t)(t->start + t->length) - e;
        r.style = t->style;
    }
    if (added != removed) memmove(&runs[i0 + added], &runs[i1], (n - i1) * sizeof *runs);
    size_t w = i0;
    if (left) runs[w++] = l;
    runs[w].start = s;
    runs[w].length = e - s;
    runs[w].style = style;
    w++;
    if (right) runs[w++] = r;
    *count = n - removed + added;
    return true;
}

/* 相邻且同样式的 run 合并。覆盖之后同色段落可能被切成几截，合并能把数量
 * 压回去（容量是按 run 数算的）。from 之前是上一行的结果，不动。 */
static void lv_rules_stamp_merge(cui_logview_style_run *runs, size_t *count, size_t from) {
    size_t w = from;
    for (size_t i = from; i < *count; i++) {
        if (w > from && runs[w - 1].style == runs[i].style &&
            runs[w - 1].start + runs[w - 1].length == runs[i].start) {
            runs[w - 1].length += runs[i].length;
        } else {
            runs[w++] = runs[i];
        }
    }
    *count = w;
}

/* 规则扫描：逐行、**倒序应用**（数组里靠前的规则优先级更高）。
 * 每条规则独立找完本行的全部匹配并"盖章"，重叠处后盖的胜出；因为从最后一条
 * 往前遍历，最终效果就是"越靠前越优先，不会被靠后的规则覆盖"。
 * 成本约等于规则数 × 行数（每条规则在本行上各扫一遍），不建立逐字节样式数组
 * （那是 1 字节 = 1 次分配的灾难）。 */
cui_logview_status cui_logview_rules_scan(void *user, const cui_logview_lex_input *in,
    cui_logview_style_run *runs, size_t capacity, size_t *count, unsigned char state[CUI_LOGVIEW_LEX_STATE]) {
    cui_logview_rules *lexer = user;
    if (!lexer || !in || !count || !state || (!runs && capacity) || (!in->text && in->length) || in->length > UINT32_MAX)
        return CUI_LOGVIEW_INVALID;
    *count = 0;
    memset(state, 0, CUI_LOGVIEW_LEX_STATE);
    pcre2_match_data *md = pcre2_match_data_create(16, NULL);
    pcre2_match_context *context = pcre2_match_context_create(NULL);
    if (!md || !context) {
        pcre2_match_data_free(md); pcre2_match_context_free(context);
        return CUI_LOGVIEW_NOMEM;
    }
    pcre2_set_match_limit(context, 1000000);
    pcre2_set_depth_limit(context, 1000);
    pcre2_set_heap_limit(context, 4096);
    pcre2_set_callout(context, lv_rules_callout, (void *)in);
    cui_logview_status status = CUI_LOGVIEW_OK;
    for (size_t base = 0; base < in->length;) {
        const unsigned char *lf = (const unsigned char *)memchr(in->text + base, '\n', in->length - base);
        size_t length = lf ? (size_t)(lf - in->text) - base : in->length - base;
        const size_t line_from = *count;   /* 本行的 run 从这里开始；上一行的结果不动 */
        /* ---- 倒序应用规则：靠前的规则后画，所以永远不会被靠后的规则覆盖 ----
         * 每条规则在本行里找完全部匹配，逐个"盖章"。重叠时后盖章的胜出，
         * 而倒序遍历保证了"越靠前优先级越高"这条语义。 */
        for (int i = (int)lexer->count - 1; i >= 0 && status == CUI_LOGVIEW_OK; i--) {
            size_t at = 0;
            while (at <= length) {
                if (in->cancelled && in->cancelled(in->cancel_context)) { status = CUI_LOGVIEW_CANCELLED; goto done; }
                int rc = pcre2_match(lexer->codes[i], in->text + base, length, at, 0, md, context);
                if (rc == PCRE2_ERROR_NOMATCH) break;
                if (rc < 0) {
                    status = rc == PCRE2_ERROR_CALLOUT ? CUI_LOGVIEW_CANCELLED :
                        rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_DEPTHLIMIT || rc == PCRE2_ERROR_HEAPLIMIT ?
                        CUI_LOGVIEW_LIMIT : CUI_LOGVIEW_INVALID;
                    goto done;
                }
                PCRE2_SIZE *o = pcre2_get_ovector_pointer(md);
                size_t s = o[0], e = o[1];
                if (e > length) { status = CUI_LOGVIEW_INVALID; goto done; }
                if (e <= s) {
                    /* 空匹配（"a*" 这种）：跳到下一个字符再试，否则原地打转。
                     * 按 UTF-8 续字节跳，避免落在码点中间让 PCRE2 报 BADUTFOFFSET。 */
                    size_t next = s + 1;
                    while (next < length && ((unsigned char)in->text[base + next] & 0xC0) == 0x80) next++;
                    if (next > length) break;
                    at = next;
                    continue;
                }
                if (!lv_rules_stamp(runs, capacity, count, line_from,
                                    (uint32_t)(base + s), (uint32_t)(base + e), (uint16_t)(i + 1))) {
                    status = CUI_LOGVIEW_LIMIT;
                    goto done;
                }
                at = e;
            }
        }
        lv_rules_stamp_merge(runs, count, line_from);
        base += length + (lf ? 1 : 0);
    }
done:
    pcre2_match_context_free(context);
    pcre2_match_data_free(md);
    return status;
}

/* 前景绘制：粗体/斜体用**真正的字体变体**，不做多次重叠描边
 * （描边会让字宽变化，进而破坏排版与命中）。每一档字号只度量一次。 */
static void lv_rules_paint(cui_ctx *ui, cui_rect rect, cui_font font, float size, const char *text,
    size_t length, const cui_logview_text_style *style, void *user) {
    cui_logview_rules *lexer = user;
    cui_font face = font;
    if (lexer->measured_size != size || lexer->measured_font != font) {
        lexer->measured_font = font; lexer->measured_size = size;
        lexer->ascent = cui_measure_text(ui, font, size, "", 0).ascent;
        lexer->bold_ascent = cui_measure_text(ui, lexer->bold < 0 ? font : lexer->bold, size, "", 0).ascent;
        lexer->bold_italic_ascent = cui_measure_text(ui, lexer->bold_italic < 0 ? font : lexer->bold_italic, size, "", 0).ascent;
        lexer->italic_ascent = cui_measure_text(ui, lexer->italic < 0 ? font : lexer->italic, size, "", 0).ascent;
    }
    if ((style->flags & (CUI_LOGVIEW_BOLD | CUI_LOGVIEW_ITALIC)) == (CUI_LOGVIEW_BOLD | CUI_LOGVIEW_ITALIC)) face = lexer->bold_italic;
    else if (style->flags & CUI_LOGVIEW_BOLD) face = lexer->bold;
    else if (style->flags & CUI_LOGVIEW_ITALIC) face = lexer->italic;
    if (face < 0) face = font;
    /* 不同字体的 ascent 不同，用差量对齐基线，保证与正文同一行。 */
    float ascent = face == lexer->bold_italic ? lexer->bold_italic_ascent :
        face == lexer->bold ? lexer->bold_ascent :
        face == lexer->italic ? lexer->italic_ascent : lexer->ascent;
    cui_draw_text(ui, face, size, (cui_vec2){rect.x, rect.y + lexer->ascent - ascent}, style->foreground, text, (int)length);
}

/* UI 线程指定字体变体；负值回退正文，不模拟描边或倾斜。 */
cui_logview_status cui_logview_rules_set_fonts(cui_logview_rules *rules, cui_ctx *ui, cui_font bold, cui_font italic, cui_font bold_italic) {
    if (!rules || !ui || (rules->owner && rules->owner != ui)) return CUI_LOGVIEW_INVALID;
    rules->owner = ui;
    rules->bold = bold; rules->italic = italic; rules->bold_italic = bold_italic;
    rules->measured_size = 0;
    return CUI_LOGVIEW_OK;
}

/* 把规则注册到视图：样式 → painter → 词法回调。
 * 粗体/斜体优先用 CUI 的系统字体加载（宿主已经装了 Consolas 家族），
 * 不再自己读 consolab.ttf 之类的文件路径。 */
cui_logview_status cui_logview_rules_attach(cui_logview_rules *lexer, cui_ctx *ui, cui_logview_view *view) {
    if (!lexer || !ui || !view) return CUI_LOGVIEW_INVALID;
    if (lexer->owner && lexer->owner != ui) return CUI_LOGVIEW_INVALID;
    if (!lexer->owner) {
#ifdef CUI_WIN_TEXT
        lexer->bold = cui_font_load_system(ui, "Consolas", 700, true);
        lexer->italic = cui_font_load_system(ui, "Consolas", 400, true);
        lexer->bold_italic = lexer->bold;
        /* 斜体：CUI 的系统字体接口只按 weight 选面，这里把 italic 回退到正体，
         * 由绘制层用 underline 之外的视觉差异（颜色）承担区分，避免假倾斜。 */
        lexer->italic = -1;
#endif
        lexer->owner = ui;
    }
    for (unsigned i = 0; i < lexer->count; i++) {
        cui_logview_status status = cui_logview_view_set_style(view, (uint16_t)(i + 1), &lexer->styles[i]);
        if (status != CUI_LOGVIEW_OK) return status;
    }
    /* 规则扫描是逐行独立的（每行只看自己的字节），所以 stateless=true：
     * 词法引擎可以从可见行直接开始，不必重放前面的状态。
     * sgr 留给 cui_logview_view_set_sgr() 控制，这里不预设。 */
    cui_logview_lexer_desc config = {.lex = cui_logview_rules_scan, .user = lexer, .stateless = true};
    cui_logview_view_set_painter(view, lv_rules_paint, lexer);
    cui_logview_view_set_lexer(view, &config);
    return CUI_LOGVIEW_OK;
}

/* ============================================================================
 * 五、主题色换算（OKLab + WCAG）
 * ----------------------------------------------------------------------------
 *  为什么不用简单的"亮度取反"：日志着色是有语义的（红=错误），
 *  直接把 #d32f2f 变亮会变成粉色，用户看不出那是错误。
 *  OKLab 的做法是：保持 LCh 的色相 h 与彩度方向，只抬高/压低明度 L，
 *  超出 sRGB 色域时二分压缩彩度。这样"红还是红"，只是适合深色背景。
 * ==========================================================================*/
typedef struct { double l, a, b; } lv_lab;

/* sRGB 反传递曲线 → 线性光。 */
static double lv_linear(unsigned c) { double v = c / 255.0; return v <= .04045 ? v / 12.92 : pow((v + .055) / 1.055, 2.4); }

/* 线性 RGB → OKLab（Björn Ottosson 的系数）。 */
static lv_lab lv_to_lab(cui_color c) {
    double r = lv_linear(c.r), g = lv_linear(c.g), b = lv_linear(c.b);
    double l = cbrt(.4122214708 * r + .5363325363 * g + .0514459929 * b);
    double m = cbrt(.2119034982 * r + .6806995451 * g + .1073969566 * b);
    double s = cbrt(.0883024619 * r + .2817188376 * g + .6299787005 * b);
    return (lv_lab){.l = .2104542553 * l + .7936177850 * m - .0040720468 * s,
                    .a = 1.9779984951 * l - 2.4285922050 * m + .4505937099 * s,
                    .b = .0259040371 * l + .7827717662 * m - .8086757660 * s};
}

/* OKLab → 线性 RGB。返回 false 表示超出 sRGB 色域（调用方据此二分压彩度）。 */
static bool lv_from_lab(lv_lab c, double rgb[3]) {
    double l = c.l + .3963377774 * c.a + .2158037573 * c.b;
    double m = c.l - .1055613458 * c.a - .0638541728 * c.b;
    double s = c.l - .0894841775 * c.a - 1.2914855480 * c.b;
    l = l * l * l; m = m * m * m; s = s * s * s;
    rgb[0] = 4.0767416621 * l - 3.3077115913 * m + .2309699292 * s;
    rgb[1] = -1.2684380046 * l + 2.6097574011 * m - .3413193965 * s;
    rgb[2] = -.0041960863 * l - .7034186147 * m + 1.7076147010 * s;
    return rgb[0] >= 0 && rgb[0] <= 1 && rgb[1] >= 0 && rgb[1] <= 1 && rgb[2] >= 0 && rgb[2] <= 1;
}

/* 线性 → sRGB，四舍五入到 8 位。 */
static uint8_t lv_encode(double v) {
    if (v < 0) v = 0;
    if (v > 1) v = 1;
    v = v <= .0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - .055;
    return (uint8_t)(v * 255 + .5);
}

/* 固定明度/色相，把彩度压回色域（16 次二分足够 8 位精度）。 */
static cui_color lv_gamut(lv_lab c, uint8_t alpha) {
    double rgb[3];
    if (!lv_from_lab(c, rgb)) {
        double low = 0, high = 1;
        for (unsigned i = 0; i < 16; i++) {
            double mid = (low + high) * .5;
            lv_lab trial = {c.l, c.a * mid, c.b * mid};
            if (lv_from_lab(trial, rgb)) low = mid; else high = mid;
        }
        c.a *= low; c.b *= low;
        lv_from_lab(c, rgb);
    }
    return (cui_color){lv_encode(rgb[0]), lv_encode(rgb[1]), lv_encode(rgb[2]), alpha};
}

/* 背景色适配：浅色画布与透明色原样返回；深色画布把背景压到"柔和的暗色"。
 * 每次从**原始颜色**重算，所以反复切换主题不会累积误差。 */
cui_color cui_logview_background_for_theme(cui_color source, cui_color canvas) {
    if (!source.a) return source;
    lv_lab base = lv_to_lab(canvas), c = lv_to_lab(source);
    if (base.l >= .6) return source;
    /* 强调"相对白色的明度差"：越亮的原色在深色下要压得越狠，才不会刺眼。 */
    double light = base.l + .04 + .12 * (1 - c.l);
    c.l = light < .42 ? light : .42;
    return lv_gamut(c, source.a);
}

/* 与软件渲染一致的整数 alpha 合成（画布视为不透明底色）。 */
static cui_color lv_over(cui_color f, cui_color b) {
    unsigned a = f.a;
    return (cui_color){(uint8_t)((f.r * a + b.r * (255 - a) + 127) / 255),
                       (uint8_t)((f.g * a + b.g * (255 - a) + 127) / 255),
                       (uint8_t)((f.b * a + b.b * (255 - a) + 127) / 255), 255};
}

/* WCAG 相对亮度与对比度。检查的是**量化后**的颜色，而不是浮点候选值。 */
static double lv_luminance(cui_color c) { return .2126 * lv_linear(c.r) + .7152 * lv_linear(c.g) + .0722 * lv_linear(c.b); }
static double lv_contrast(cui_color foreground, cui_color background) {
    double a = lv_luminance(lv_over(foreground, background)), b = lv_luminance(background);
    return a > b ? (a + .05) / (b + .05) : (b + .05) / (a + .05);
}

/* 前景适配：优先保留原色；不足 4.5:1 就沿 OKLab 明度方向逐级修正，
 * 最后用黑/白兜底。半透明文字若无法达标，会提升为不透明（可读性优先）。 */
cui_color cui_logview_foreground_for_theme(cui_color source, cui_color background, cui_color canvas) {
    if (lv_to_lab(canvas).l >= .6 || !source.a) return source;
    cui_color effective = lv_over(background, canvas);
    if (lv_contrast(source, effective) >= 4.5) return source;
    cui_color white = CUI_RGB(0xffffff), black = CUI_RGB(0);
    bool brighten = lv_contrast(white, effective) >= 4.5;
    lv_lab original = lv_to_lab(source);
    /* 128 步保持色相方向；不假定量化/色域映射后对比度严格单调。 */
    for (unsigned i = 1; i <= 128; i++) {
        lv_lab trial = original;
        double t = i / 128.0;
        trial.l = original.l + ((brighten ? 1 : 0) - original.l) * t;
        cui_color candidate = lv_gamut(trial, source.a);
        if (lv_contrast(candidate, effective) >= 4.5) return candidate;
    }
    /* 半透明文字可能永远达不到 4.5：自动适配优先可读性，必要时转不透明。 */
    for (unsigned i = 0; i <= 128; i++) {
        lv_lab trial = original;
        double t = i / 128.0;
        trial.l = original.l + ((brighten ? 1 : 0) - original.l) * t;
        cui_color candidate = lv_gamut(trial, 255);
        if (lv_contrast(candidate, effective) >= 4.5) return candidate;
    }
    return brighten ? white : black;
}
