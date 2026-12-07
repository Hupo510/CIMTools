/* ============================================================================
 *  cui_logview_layout.c  —  排版层：字节流 → 字素簇 → 显示行 → 不可变快照
 * ----------------------------------------------------------------------------
 *  一、这一层到底在做什么
 * ----------------------------------------------------------------------------
 *  输入是一个"排版任务"（lv_job：从哪个字节开始、可用宽度多少、字号多大、
 *  是要跟随末尾还是要居中显示某个锚点），输出是一份"排版快照"（lv_snapshot）。
 *  中间做四件事：
 *
 *      原始字节        按 UTF-8 严格解码          一个"字素簇" = 一次光标停点
 *    ┌──────────┐   并按扩展规则向后吞并    ┌──────────────────────┐
 *    │ 0xE4 0xB8 │ ───────────────────────► │ {start,end,text,width}│
 *    │ 0xAD ... │   组合符/肤色/ZWJ/旗帜       └──────────────────────┘
 *    └──────────┘                                        │
 *                                                        ▼
 *      超过可用宽度就软换行                       累加 x，得到每字素的 x 坐标
 *    ┌────────────────────────────────┐      ┌──────────────────────────┐
 *    │ lv_row{start,end,next,cells[]} │ ◄────│ cell.x = 本行已累计宽度   │
 *    └────────────────────────────────┘      └──────────────────────────┘
 *                     │
 *                     ▼  一组显示行 + 行号 + 选定的首行
 *    ┌───────────────────────────────────────────────────────────────┐
 *    │ lv_snapshot{ rows[≤1024], top, eof, line_height, baseline … } │
 *    └───────────────────────────────────────────────────────────────┘
 *
 *  二、为什么必须有一个独立线程
 * ----------------------------------------------------------------------------
 *  排版是唯一"必须读正文才能算出下一帧"的操作，而它同时又最慢：
 *    · 一个 4 GB 的日志文件，用户拖动滚动条跳到 60% 位置，要先"后退找行首"；
 *    · 串口日志里动辄出现几十万字符的单行（一条没有换行的十六进制 dump）；
 *    · 字素簇切分要为每个字节做一次 UTF-8 解码；
 *    · 每个字素都要向字体查一次宽度（DirectWrite 的一次 TextLayout 是微秒级，
 *      十万字素就是一秒）。
 *  这些全部放在 UI 线程上做，界面直接卡死。所以本层跑在独立线程里，UI 线程
 *  每一帧只做两件事：把最新任务塞进 view->job，把 view->ready 换出来。
 *
 *  三、为什么"字素簇"而不是"码点"
 * ----------------------------------------------------------------------------
 *  如果按码点切，下面这些都会画错、更会选错：
 *    · "é" 可能是 U+0065 + U+0301（组合重音符）→ 拆开就成了两个字符；
 *    · "👍🏽" 是 U+1F44D + U+1F3FB（肤色修饰）→ 拆开就多画一个色块；
 *    · "👨‍👩‍👧" 是三个 emoji 用 U+200D（ZWJ）连起来的 → 拆开就变成三张脸；
 *    · "🇨🇳" 是两个 Regional Indicator 组成的旗帜 → 拆开就变成两个字母方块。
 *  这里实现的是一份**够用的子集**（见 lv_extend 的六个区间 + ZWJ + 旗帜配对），
 *  不是完整的 UAX #29。做到"不把上面四类拆散"就足够，代价是十几行代码；
 *  完整的 UAX #29 需要一张几千项的 Grapheme_Cluster_Break 表，收益微乎其微。
 *  明确声明：本层不宣称完整 UAX #14（换行）/ #29（字素）/ 双向文字一致性。
 *
 *  四、折行策略
 * ----------------------------------------------------------------------------
 *  规则很短，但顺序很重要：
 *    1) 逐字素累加宽度，只要"本行已有内容 且 再加一个字素就超宽"就换行；
 *    2) 换行前先看当前字素是不是 ASCII 字母。是的话，从行尾向前回溯到最近的
 *       非字母位置——这样英文单词整体掉到下一行，而不是被切成 "exam / ple"；
 *    3) 回溯后如果行首是空的（说明整行就是一个超长单词），放弃回溯，按字素
 *       硬切（否则会死循环）；
 *    4) Tab 按"4 个空格宽的制表站"对齐：下一站的 x 坐标 = 本行宽度的下一个
 *       4×空格宽倍数处，而不是固定加 4 个空格宽。这样多行 Tab 才能对齐。
 *  CJK 没有空格，天然可以在任意字素之间断开，所以规则 2 只对 ASCII 字母生效。
 *
 *  五、三个有界缓存（都在这层，都有硬上限，永不随文件增长）
 * ----------------------------------------------------------------------------
 *    checkpoints[1024]
 *        约每 4 KiB 记一个"已知的逻辑行起点 + 行号"。作用：连续滚动时下一次
 *        排版不用重新从锚点附近往后找行首。为什么是 4 KiB 而不是每行？因为
 *        一个 4 GB 文件可能有几千万行，存不下；4 KiB 粒度已经能把"后退找
 *        行首"的最坏回溯量限制在一次 64 KiB 读之内。
 *    measures[512]
 *        常用中英文字素的宽度（FNV-1a 哈希 → 直接映射）。滚动时同一批汉字会
 *        被反复度量，缓存命中后热路径完全不查字体表。**故意不做多路组相联**：
 *        冲突时只是重算一次，绝不会把另一个字素的宽度错用到正文——正确性优先
 *        于命中率。
 *    controls[128]
 *        控制字符标签（"ESC"/"NUL"/"LS"/"x9F"…）的宽度。控制标签用的是另一
 *        个字体的独立度量，比正文慢，所以单独缓存；宽度额外 +3 DIP 给反显框
 *        留边。
 *
 *  六、行号是从哪来的
 * ----------------------------------------------------------------------------
 *  本层不自己数行。原因：排版可能从文件任意位置开始（用户跳到 60%），从那里
 *  开始数只能得到"相对行号"。所以行号一律问文件 worker（LINE_AT 任务），拿到
 *  之后在本次排版中线性递增即可（每遇到一个 LF 就 +1）。
 *  当文件还没有索引到该位置时，number_known=false，行号栏显示 "..."，绝不
 *  拿估算值冒充真实行号。
 *
 *  七、快照的所有权（最容易出 UAF 的地方）
 * ----------------------------------------------------------------------------
 *    排版线程                           UI 线程
 *    ────────                           ───────
 *    calloc(lv_snapshot)
 *    填充 rows[*].cells（各自 realloc）
 *    加锁 → 覆盖 v->ready → 解锁
 *                                      加锁 → 换出 v->ready → 解锁
 *    之后**不再触碰**这份快照           独占使用 / 绘制
 *                                      用完 lv_snapshot_free()
 *  关键点：一旦发布，排版线程就不再引用它，所以 UI 绘制期间完全不需要持锁；
 *  被新快照替换掉的那份由 UI 线程负责释放（在 lv_poll 里）。
 *
 *  八、搜索结果面板为什么复用同一套排版
 * ----------------------------------------------------------------------------
 *  结果面板显示的是"命中行前后若干行"，本质和正文一样是"从某字节开始按宽度
 *  折行"。差别只有两点：
 *    · 每个命中行都要单独排版（命中行之间可能隔着几百 MB），所以外层是一个
 *      按命中序号的循环，每次把 lv_job 改成"只排这一行"再调用 lv_build；
 *    · 需要记录"哪几条命中对应快照里的哪几行"（lv_result_extent），供滚动条
 *      与"下一个结果"定位。
 *  复用而不是另写一套，是为了保证正文和结果面板的折行/度量**逐像素一致**，
 *  否则同一段文字在两个面板里换行位置不同，用户会觉得是 bug。
 *
 *  九、取消与世代（generation）
 * ----------------------------------------------------------------------------
 *  所有等待点（提交任务、等结果、每 128 个字素）都会检查 lv_cancelled()。
 *  判据是"view->job.generation 还是不是我这次的世代"——UI 每次发起新排版都
 *  会自增世代，所以连续滚轮只会保留最后一次，中间那些任务在一次检查内就退出。
 *  注意：取消之后仍要把已经提交的 IO 结果**取走并释放**，否则任务槽和输出
 *  缓冲区永远不归还，最终 submit 全部返回 WOULD_BLOCK（死锁）。
 *
 *  十、坐标与单位
 * ----------------------------------------------------------------------------
 *    · 原文位置：uint64_t 字节偏移，从 0 开始，指向文件里的绝对位置。
 *    · 几何：DIP（与 CUI 一致）。cell->x 是相对行首的偏移，row 本身不带 y，
 *      y 由视图层按 top 行号 × line_height 算出来。
 *    · 行框：baseline = max(正文 ascent, 控制标签 ascent)，
 *      line_height = ceil(baseline + max(正文 descent, 控制 descent))。
 *      字号、回退字体、DPI 一变就重新度量（快照里带着自己那份度量）。
 *      这里**故意不用** cui_measure_text 返回的 line_height——那是通用控件的
 *      1.45 倍行距，用在日志正文上会稀疏得没法看。
 *    · 两个字体都必须先调 cui__font_editor_metrics：编辑器行框取"可打印
 *      ASCII 的真实墨迹 + 上下各 1 逻辑点"。不这么做的话，没有标记的字体
 *      会用整字体极限墨迹盒（Consolas 1.31em）参与 max()，行高被撑到 1.5em，
 *      多出来的空白全在行底，正文看着就"偏上、下面空一截"。
 * ==========================================================================*/
#include "cui_logview_internal.h"
#include "cui_internal.h"

#include <stdio.h>
#include <time.h>

/* ----------------------------------------------------------------------------
 *  排版任务在读取文件时的"读者"上下文
 * --------------------------------------------------------------------------
 *  lv_reader 把"我是谁、我在读什么、我读到哪了"打成一包，好处是下面所有
 *  函数（lv_io / lv_byte / lv_decode / lv_cluster / lv_build）都只需要一个参数，
 *  不必到处传 view / job / generation。
 *
 *  bytes / offset / length 是"跨字素有效的读取缓存"：
 *    读一个字素可能要摸 1~4 个连续字节，而一次 READ 是 64 KiB。如果每个字节
 *    都单独发一次 READ，十万字素就是十万次异步往返，慢到不可用。所以这里做
 *    一个"最多 64 KiB 的滑动窗口"：字节落在窗口内就直接取，落出去才重新读。
 *
 *  result=true 表示这是"搜索结果面板"的排版（此时 job.size 会被反复改写为
 *  单条命中的行范围，而 document_size 恒为文件总长，lv_byte 用它算剩余量）。
 * -------------------------------------------------------------------------*/
typedef struct {
    cui_logview_view *view;
    lv_job job;
    unsigned char *bytes;   /* 当前 64 KiB 窗口（malloc 出来的私有副本） */
    uint64_t offset;        /* 窗口在原文中的起始字节 */
    size_t length;          /* 窗口实际有效字节数（末尾可能不足 64 KiB） */
    cui_logview_status status;
    bool result;
    uint64_t document_size;
} lv_reader;

/* 一个"已知折行起点"：原文字节偏移 + 对应的逻辑行号。 */
typedef struct { uint64_t offset, logical; } lv_checkpoint;

typedef struct {
    float width, size;          /* 上次排版用的可用宽度与字号；变了就整块清空 */
    unsigned count, next;
    lv_checkpoint points[1024];
    /* 跨任务缓存常用中英文字素宽度，避免每次滚动重复查询字体。 */
    struct { unsigned length; char text[64]; float width; } measures[512];
    struct { unsigned length; char text[64]; float width; } controls[128];
} lv_layout_cache;

/* 控制字符标签的度量。
 * 与原项目的 lv_control_metrics 保持同名字段/同符号约定（ascent/descent 都是
 * **正数**），这样正文行框公式一眼就能看懂：
 *      line_height = ceil(baseline + max(正 descent 们))
 * 注意 CUI 的 cui_text_metrics.descent 是**负数**，转换在本文件底部。 */
typedef struct { float ascent, descent, capital, width; } lv_control_metrics;

/* ----------------------------------------------------------------------------
 *  控制标签度量：把 CUI 的文本度量转换成本层约定的"正数 descent"
 * --------------------------------------------------------------------------
 *  原项目在 Windows 上走自己实现的 DirectWrite 度量（control.cpp），因为正文
 *  用的是 CUI 的等宽网格、控制标签要的是**自然推进**（"ESC" 三个字母按真实
 *  字距排，不占固定网格）。这次重构把它整个删掉：CUI 的 cui_measure_text 对
 *  一个非 mono 字体本来就返回自然推进宽度，不需要另一套实现。
 * -------------------------------------------------------------------------*/
static bool lv_control_measure(cui_ctx *ui, cui_font font, float size, const char *text,
    size_t length, lv_control_metrics *out) {
    cui_text_metrics m = cui_measure_text(ui, font, size, text, (int)length);
    out->width = m.width;
    out->ascent = m.ascent;
    out->descent = -m.descent;   /* CUI 是负值，这里统一成正数 */
    return true;
}

/* ----------------------------------------------------------------------------
 *  字素宽度缓存（512 项直接映射）
 * --------------------------------------------------------------------------
 *  哈希用 FNV-1a：一次乘法一次异或，对 ≤64 字节的短串足够快，且不需要预先
 *  知道长度。命中判据是"长度相同 **且** 字节完全相同"——只比长度会把 "ab"
 *  和 "cd" 混为一谈，那是真正的渲染错误。
 * -------------------------------------------------------------------------*/
static float lv_measure(lv_layout_cache *cache, cui_ctx *ui, cui_font font, float size, const lv_cell *cell) {
    unsigned hash = 2166136261u;
    for (unsigned i = 0; i < cell->length; i++) hash = (hash ^ (unsigned char)cell->text[i]) * 16777619u;
    unsigned slot = hash % 512;
    if (cache->measures[slot].length != cell->length || memcmp(cache->measures[slot].text, cell->text, cell->length)) {
        cache->measures[slot].length = cell->length;
        memcpy(cache->measures[slot].text, cell->text, cell->length);
        cache->measures[slot].width = cui_measure_text(ui, font, size, cell->text, (int)cell->length).width;
    }
    return cache->measures[slot].width;
}

/* ----------------------------------------------------------------------------
 *  记录一个折行检查点（环形，固定 1024 项）
 * --------------------------------------------------------------------------
 *  两个"不记"的条件，都是为了避免缓存被无意义的数据挤满：
 *    · 行起点已经到达或越过文件末尾 → 下次用不上；
 *    · 距文件末尾不足 256 字节 → 这一行还会被继续追加改写，起点不稳定。
 *  另外"距上一个检查点不足 4 KiB 就不记"，防止几千个短行把 1024 个槽瞬间填满
 *  （串口日志里一行十几个字节是常态）。
 * -------------------------------------------------------------------------*/
static void lv_checkpoint_add(lv_layout_cache *cache, const lv_row *row, uint64_t size) {
    if (row->start >= size || size - row->start < 256) return;
    if (cache->count) {
        unsigned last = (cache->next + 1023) % 1024;
        uint64_t old = cache->points[last].offset;
        if (row->start >= old && row->start - old < 4096) return;
    }
    cache->points[cache->next].offset = row->start;
    cache->points[cache->next].logical = row->logical_start;
    cache->next = (cache->next + 1) % 1024;
    if (cache->count < 1024) cache->count++;
}

/* 短暂等待文件线程。只允许在排版线程调用——UI 线程上 1 ms 就是掉 1/16 帧。 */
static void lv_pause(void) {
#ifdef _WIN32
    Sleep(1);
#else
    struct timespec ts = {0, 1000000}; nanosleep(&ts, NULL);
#endif
}

/* ----------------------------------------------------------------------------
 *  世代检查：本次排版还有没有必要继续
 * --------------------------------------------------------------------------
 *  三种情况要退出：
 *    · view->closing       视图正在销毁；
 *    · 世代已被 UI 换掉     用户又滚了一下，这次的结果没人要了；
 *  注意"结果面板"和"正文"各有自己的世代（result_job / job），必须分开比，
 *  否则正文滚动会把正在进行的结果面板排版误杀。
 * -------------------------------------------------------------------------*/
static bool lv_cancelled(lv_reader *r) {
    cui_logview_view *v = r->view;
    cui__lv_lock(&v->lock);
    bool cancel = v->closing || (r->result ? v->result_job.generation : v->job.generation) != r->job.generation;
    cui__lv_unlock(&v->lock);
    if (cancel) r->status = CUI_LOGVIEW_CANCELLED;
    return cancel;
}

/* ----------------------------------------------------------------------------
 *  同步等待单个异步 IO 结果（在排版线程里"同步化"异步接口）
 * --------------------------------------------------------------------------
 *  文件只有一个所有者（worker 线程），所以排版线程想读字节只能提交任务再等。
 *  这里把"提交 → 轮询 → 取走"包成一个看起来同步的函数，让上面的排版代码
 *  可以写成直白的顺序逻辑。
 *
 *  三个容易写错的点：
 *    1) submit 可能返回 WOULD_BLOCK（队列满/载荷预算不足）。必须 sleep 1 ms
 *       后重试，不能忙等——忙等会饿死 worker 线程（单核机器上直接卡死）。
 *    2) take 返回 PENDING 表示"还没跑完"，要用 lv_worker_wait 等条件变量，
 *       不能自己 sleep（那会引入最多 2 ms 的量化延迟，滚动时能感觉到）。
 *    3) **取消之后仍必须 take**。否则任务槽不回收，64 个槽填满后所有 submit
 *       都返回 WOULD_BLOCK，整个视图永久卡住。所以取消时先 cancel 再 take，
 *       拿到结果后立刻 dispose。
 * -------------------------------------------------------------------------*/
static bool lv_io(lv_reader *r, cui_logview_task_kind kind, uint64_t at, size_t length, cui_logview_result *out) {
    cui_logview_request q = {0};
    q.kind = kind; q.position = at; q.length = length; q.generation = r->job.generation;
    uint64_t id = 0;
    cui_logview_status status;
    do {
        if (lv_cancelled(r)) return false;
        status = cui_logview_worker_submit(r->view->io, &q, &id);
        if (status == CUI_LOGVIEW_WOULD_BLOCK) lv_pause();
    } while (status == CUI_LOGVIEW_WOULD_BLOCK);
    if (status != CUI_LOGVIEW_OK) { r->status = status; return false; }
    for (;;) {
        if (lv_cancelled(r)) cui_logview_worker_cancel(r->view->io, id);
        status = cui_logview_worker_take(r->view->io, id, out);
        if (status == CUI_LOGVIEW_OK) break;
        if (status != CUI_LOGVIEW_PENDING) { r->status = status; return false; }
        lv_worker_wait(r->view->io, id);
    }
    if (r->status == CUI_LOGVIEW_CANCELLED) { cui_logview_result_dispose(out); return false; }
    return true;
}

/* ----------------------------------------------------------------------------
 *  取一个原文字节（带 64 KiB 滑动窗口）
 * --------------------------------------------------------------------------
 *  返回 -1 表示越界/失败。窗口失效时整块重读，不做"部分复用"——部分复用要
 *  处理跨窗口边界，代码会复杂一倍，而重读一个 64 KiB 块在页缓存里只有几微秒。
 * -------------------------------------------------------------------------*/
static int lv_byte(lv_reader *r, uint64_t at) {
    if (at >= r->job.size || r->status != CUI_LOGVIEW_OK) return -1;
    if (!r->bytes || at < r->offset || at - r->offset >= r->length) {
        free(r->bytes); r->bytes = NULL;
        uint64_t remaining = (r->result ? r->document_size : r->job.size) - at;
        size_t n = remaining < LV_CHUNK ? (size_t)remaining : LV_CHUNK;
        cui_logview_result out = {0};
        if (!lv_io(r, CUI_LOGVIEW_TASK_READ, at, n, &out)) return -1;
        if (out.progress.status != CUI_LOGVIEW_OK) {
            r->status = out.progress.status; cui_logview_result_dispose(&out); return -1;
        }
        r->bytes = out.data; r->length = out.data_size; r->offset = at;
    }
    return r->bytes[(size_t)(at - r->offset)];
}

/* ----------------------------------------------------------------------------
 *  严格 UTF-8 解码
 * --------------------------------------------------------------------------
 *  "严格"指：拒绝过长编码（overlong）、拒绝代理区 U+D800..U+DFFF、拒绝
 *  > U+10FFFF。目的不是学术正确，而是**不能让坏字节把后续内容吞掉**：串口
 *  日志里截断的多字节序列非常多，一旦宽容解码，一个坏字节可能吃掉后面 1~3
 *  个正常字符，用户就再也搜不到那几行。
 *
 *  坏字节的处理：只消费 1 个字节，返回 U+FFFD，由 lv_cluster 显示成 "xHH"，
 *  后续字节重新参与解码。这样"坏一个字节"最多坏一个显示字素。
 * -------------------------------------------------------------------------*/
static uint32_t lv_decode(lv_reader *r, uint64_t at, unsigned *n) {
    int a = lv_byte(r, at); *n = 1;
    if (a < 0) return 0xfffd;
    if (a < 128) return (uint32_t)a;
    /* 首字节的合法取值范围：0xC2..0xDF 两字节（0xC0/0xC1 是过长编码），
     * 0xE0..0xEF 三字节，0xF0..0xF4 四字节（0xF5.. 超出 Unicode 范围）。 */
    unsigned count = a >= 0xc2 && a <= 0xdf ? 2 : a >= 0xe0 && a <= 0xef ? 3 : a >= 0xf0 && a <= 0xf4 ? 4 : 0;
    if (!count || r->job.size - at < count) return 0xfffd;
    uint32_t cp = (uint32_t)a & ((1u << (7 - count)) - 1);
    for (unsigned i = 1; i < count; i++) {
        int b = lv_byte(r, at + i);
        if (b < 0x80 || b > 0xbf) return 0xfffd;   /* 后续字节必须是 10xxxxxx */
        cp = (cp << 6) | ((uint32_t)b & 63);
    }
    /* 过长编码与代理区在 UTF-8 里都是非法的，解出来只可能是攻击或损坏。 */
    if ((count == 3 && cp < 0x800) || (count == 4 && cp < 0x10000) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return 0xfffd;
    *n = count; return cp;
}

/* ----------------------------------------------------------------------------
 *  扩展字符（Extend）判定：这些码点必须粘在前一个字素上，不能单独停光标
 * --------------------------------------------------------------------------
 *    U+0300..036F  组合变音符号（é 的第二半）
 *    U+1AB0..1AFF  组合变音扩展
 *    U+1DC0..1DFF  组合变音补充
 *    U+20D0..20FF  组合符号（箭头、圈等）
 *    U+FE00..FE0F  变体选择符（VS1..VS16，控制 emoji 呈现样式）
 *    U+FE20..FE2F  组合半标记
 *    U+1F3FB..1F3FF emoji 肤色修饰（👍🏽 的第二半）
 *    U+E0100..E01EF 变体选择符补充（IVS，CJK 罕用字形）
 * -------------------------------------------------------------------------*/
static bool lv_extend(uint32_t c) {
    return (c >= 0x300 && c <= 0x36f) || (c >= 0x1ab0 && c <= 0x1aff) ||
        (c >= 0x1dc0 && c <= 0x1dff) || (c >= 0x20d0 && c <= 0x20ff) ||
        (c >= 0xfe00 && c <= 0xfe0f) || (c >= 0xfe20 && c <= 0xfe2f) ||
        (c >= 0x1f3fb && c <= 0x1f3ff) || (c >= 0xe0100 && c <= 0xe01ef);
}

/* ----------------------------------------------------------------------------
 *  构建一个"字素簇"
 * --------------------------------------------------------------------------
 *  产出 lv_cell 的三类形态：
 *    A) 普通字素    text = 原始 UTF-8 字节，length = 字节数，control=false
 *    B) 控制标签    text = "ESC"/"NUL"/"LS"/"PAD"/"x9F" 等助记符，control=true
 *                   原始字节备份在 text[60..63]，供"复制选区"还原真实内容
 *    C) CR / Tab    length=0、text[0] 存原始字节。这两种字符不显形：
 *                   CR 是零宽（行结束只认 LF），Tab 由排版阶段换算成制表站宽度
 *
 *  为什么控制字符要显形？串口日志里 ESC / 0x00 / 0x11 极其常见，不显示用户
 *  完全看不出"为什么这行里有个看不见的东西"。显示成反显小方块 + ASCII 助记符
 *  （与 Scintilla 的做法一致）是唯一不破坏"字节偏移即坐标"这个不变量的方案。
 *
 *  长度上限：一个 cell 的 text 是 64 字节，其中 [60..63] 留给原始字节备份，
 *  所以正常字素最多 60 字节（约 20 个汉字的组合序列）。超了直接返回 LIMIT，
 *  **绝不悄悄切断**——切断了字素边界就错了，后面所有光标位置都会错位。
 * -------------------------------------------------------------------------*/
static bool lv_cluster(lv_reader *r, uint64_t at, lv_cell *cell) {
    static const char *names[32] = {"NUL","SOH","STX","ETX","EOT","ENQ","ACK","BEL","BS","HT","LF","VT","FF","CR","SO","SI","DLE","DC1","DC2","DC3","DC4","NAK","SYN","ETB","CAN","EM","SUB","ESC","FS","GS","RS","US"};
    memset(cell, 0, sizeof *cell); cell->start = at;
    unsigned n; uint32_t cp = lv_decode(r, at, &n);
    /* 默认隐藏 EOL 与制表标记；保留原始字节范围和 Tab 的制表站宽度。
     * 单独 CR 不产生标签（否则 Windows 日志每行尾都多一个反显方块），
     * 行索引仍遵守组件既有 LF/CRLF 规则。 */
    if (cp == '\r' || cp == '\t') {
        cell->end = at + n; cell->length = 0; cell->text[0] = (char)cp; return true;
    }
    if (cp < 32 || (cp >= 127 && cp <= 159) || cp == 0x2028 || cp == 0x2029) {
        cell->control = true; cell->end = at + n;
        const char *label = cp < 32 ? names[cp] : cp == 127 ? "DEL" : "FMT";
        /* ASCII 沿用标准译码；C.1 区（128..159）与 Unicode 分隔符用专门名字；
         * 其余格式控制符显示四位十六进制码点，避免全都叫 "FMT" 无法区分。 */
        if (cp >= 128 && cp <= 159) {
            static const char *c1[] = {"PAD","HOP","BPH","NBH","IND","NEL","SSA","ESA","HTS","HTJ","VTS","PLD","PLU","RI","SS2","SS3","DCS","PU1","PU2","STS","CCH","MW","SPA","EPA","SOS","SGCI","SCI","CSI","ST","OSC","PM","APC"};
            strcpy(cell->text, c1[cp - 128]);
        } else if (cp == 0x2028 || cp == 0x2029) strcpy(cell->text, cp == 0x2028 ? "LS" : "PS");
        else if (cp > 127) snprintf(cell->text, sizeof cell->text, "%04X", (unsigned)cp);
        else strcpy(cell->text, label);
        cell->length = (unsigned)strlen(cell->text);
        /* 标签远小于 60 字节，末 4 字节保留原文供结果片段复制，不扩大正文 cell。 */
        for (unsigned i = 0; i < n; i++) cell->text[60 + i] = (char)lv_byte(r, at + i);
        return true;
    }
    uint64_t end = at + n;
    bool join = false;
    bool regional = cp >= 0x1f1e6 && cp <= 0x1f1ff;
    if (cp == 0xfffd && n == 1 && lv_byte(r, at) >= 128) {
        /* 非法 UTF-8 单字节以 xHH 显示，保留原始字节范围供复制与命中。
         * 为什么显示而不是跳过：串口里坏字节常常就是现场，跳过等于丢证据。 */
        snprintf(cell->text, sizeof cell->text, "x%02X", (unsigned)lv_byte(r, at));
        cell->control = true; cell->length = 3; cell->end = end; cell->text[60] = (char)lv_byte(r, at); return true;
    }
    /* 向后吞并"必须粘连"的码点。四个终止条件：
     *   · 遇到 LF/CR/其它控制字符 → 行边界，字素必然结束；
     *   · 既不是扩展字符、也不是 ZWJ、也不在"旗帜配对"里 → 结束；
     *   · ZWJ 之后的下一个码点无论是什么都继续吞（emoji 家庭序列）；
     *   · 超出 64 字节容量 → LIMIT。 */
    while (end < r->job.size) {
        unsigned next_n; uint32_t next = lv_decode(r, end, &next_n);
        if (next == '\n' || next == '\r' || next < 32) break;
        if (!lv_extend(next) && next != 0x200d && !join && !(regional && next >= 0x1f1e6 && next <= 0x1f1ff)) break;
        join = next == 0x200d; regional = false; end += next_n;
        if (end - at > sizeof cell->text) { r->status = CUI_LOGVIEW_LIMIT; return false; }
    }
    cell->end = end; cell->length = (unsigned)(end - at);
    for (unsigned i = 0; i < cell->length; i++) cell->text[i] = (char)lv_byte(r, at + i);
    return r->status == CUI_LOGVIEW_OK;
}

/* ----------------------------------------------------------------------------
 *  释放一份完整快照
 * --------------------------------------------------------------------------
 *  每行的 cells 是独立 realloc 出来的，styles 是引用计数的样式快照，
 *  所以必须逐行释放。这里允许传 NULL（UI 侧大量地方是"可选快照"）。
 * -------------------------------------------------------------------------*/
void lv_snapshot_free(lv_snapshot *s) {
    if (!s) return;
    for (unsigned i = 0; i < s->count; i++) { free(s->rows[i].cells); cui_logview_style_release(s->rows[i].styles); }
    free(s);
}

/* ----------------------------------------------------------------------------
 *  把一个完成行推入快照（带"锚点远离即淘汰"的滚动缓存语义）
 * --------------------------------------------------------------------------
 *  keep 决定了最多保留多少行。超出后从**数组头部**丢弃——因为排版是从锚点
 *  向两个方向推进的，最旧的总是离锚点最远的。
 *  两道保险：行数上限 keep，字素总量上限 LV_CELLS。后者防止"一屏只有 3 行但
 *  每行 10 万字符"把内存吃光（超了返回 false → LIMIT）。
 * -------------------------------------------------------------------------*/
static bool lv_push(lv_snapshot *s, lv_row *row, unsigned keep) {
    if (s->count == keep) {
        s->cells -= s->rows[0].count; free(s->rows[0].cells);
        memmove(s->rows, s->rows + 1, (s->count - 1) * sizeof *s->rows); s->count--;
    }
    if (s->cells + row->count > LV_CELLS) return false;
    row->visual_index = s->visual_count++;
    s->rows[s->count++] = *row; s->cells += row->count;
    memset(row, 0, sizeof *row); return true;
}

/* 在一个显示行追加字素。容量按 2 倍增长（32→64→128…），4096 个封顶。 */
static bool lv_add(lv_row *row, const lv_cell *cell) {
    if (row->count == 4096) return false;
    if (row->count == row->capacity) {
        unsigned cap = row->capacity ? row->capacity * 2 : 32;
        lv_cell *p = realloc(row->cells, cap * sizeof *p);
        if (!p) return false;
        row->cells = p; row->capacity = cap;
    }
    row->cells[row->count++] = *cell; return true;
}

/* ----------------------------------------------------------------------------
 *  从某个字节位置向后找第 lines 个逻辑行起点
 * --------------------------------------------------------------------------
 *  用途：用户"跳到 60% 位置"时，锚点落在某一行中间；要显示上下文就必须先
 *  退回到这一行（及前几行）的行首。
 *  实现是**分片后退**：每次最多读 64 KiB，从尾部向前扫 LF。这样：
 *    · 内存与文件大小无关（固定 64 KiB）；
 *    · 每个分片之间可以取消（用户继续拖动滚动条时立刻停）；
 *    · 绝不把"随手的窗口边界"当成行首——只认真正的 LF。
 *  返回 0 有两种含义（文件开头 / 被取消），调用方看 r->status 区分。
 * -------------------------------------------------------------------------*/
static uint64_t lv_line_start(lv_reader *r, uint64_t at, unsigned lines) {
    /* 往回最多找一个块（64 KiB）。超长行（hex dump、没有 LF 的二进制流）在这
     * 一块里找不到行首，就从块边界开始排：那一行本来就要折行，从行中间开始
     * 排不影响可见结果。不设上限会一路扫回文件开头，单次排版成本变成 O(文件
     * 大小)——跟随末尾时每次追加都重排一遍，视口就再也追不上了。 */
    uint64_t stop = at > LV_CHUNK ? at - LV_CHUNK : 0;
    while (at > stop) {
        uint64_t base = at > LV_CHUNK ? at - LV_CHUNK : 0;
        if (base < stop) base = stop;
        cui_logview_result out = {0};
        if (!lv_io(r, CUI_LOGVIEW_TASK_READ, base, (size_t)(at - base), &out)) return stop;
        if (out.progress.status != CUI_LOGVIEW_OK) { r->status = out.progress.status; cui_logview_result_dispose(&out); return stop; }
        unsigned char *p = out.data;
        for (size_t i = out.data_size; i; i--) if (p[i - 1] == '\n' && !--lines) {
            uint64_t start = base + i; cui_logview_result_dispose(&out); return start;
        }
        cui_logview_result_dispose(&out); at = base;
    }
    return stop;
}

/* ============================================================================
 *  核心：把一段文件排版成一份快照
 * ----------------------------------------------------------------------------
 *  参数
 *    r        读者（含 job 与读取缓存）
 *    measure  排版专用的 CUI 上下文（**不要**传 UI 线程的 ctx，字体对象
 *             属于创建它的上下文）
 *    font     正文字体（等宽 + 中文回退 + 编辑器行框）
 *    control  控制标签字体（自然推进，非等宽）
 *    cache    跨任务缓存
 *
 *  返回 NULL 表示失败/取消，具体原因在 r->status 里。
 * ==========================================================================*/
static lv_snapshot *lv_build(lv_reader *r, cui_ctx *measure, cui_font font, cui_font control,
    lv_layout_cache *cache) {
    lv_job *j = &r->job;
    /* 只在锚点附近 8 KiB 内找行首：用户的意图是"看这附近"，不是"从文件头
     * 精确数到这一行"。真正的行号交给 LINE_AT 任务查索引，不需要在这里数。 */
    uint64_t nearby = j->anchor > 8192 ? j->anchor - 8192 : 0;
    uint64_t pos = 0, logical_start = 0;
    /* 宽度或字号变了，所有缓存的度量与检查点都失效（换行位置全变）。 */
    if (cache->width != j->width || cache->size != j->font_size) {
        memset(cache, 0, sizeof *cache); cache->width = j->width; cache->size = j->font_size;
    }
    /* 冷跳转要向前准备"一屏的逻辑行"，因为每个逻辑行软换行后可能占多行。
     * 居中定位（搜索结果跳转）需要更多上下文，普通滚动只需要 1 行。 */
    unsigned context = j->center ? (unsigned)fmaxf(2, ceilf(j->height / fmaxf(1, j->font_size))) : 1;
    pos = j->seeded ? j->start : lv_line_start(r, j->center ? j->anchor : nearby, context);
    logical_start = pos;
    /* 如果能用"已知检查点"把起点往前推（更接近锚点），就用它——这样连续小
     * 幅滚动时几乎不用后退扫描。条件很严：必须 ≤ nearby 且 ≥ 当前 pos，
     * 保证"更靠近锚点但不会越过锚点"。居中定位时不用，因为它要的是精确上下文。 */
    for (unsigned i = 0; i < cache->count; i++) if (!j->center && cache->points[i].offset <= nearby && cache->points[i].offset >= pos) {
        pos = cache->points[i].offset; logical_start = cache->points[i].logical;
    }
    /* seeded 表示调用方已经精确指定了起点（结果面板单行排版），优先级最高。 */
    if (j->seeded) { pos = j->start; logical_start = j->logical; }
    if (r->status != CUI_LOGVIEW_OK) return NULL;
    lv_snapshot *s = calloc(1, sizeof *s);
    if (!s) { r->status = CUI_LOGVIEW_NOMEM; return NULL; }
    s->generation = j->generation; s->anchor = j->anchor; s->size = j->size;
    if (r->result && j->seeded) s->visual_count = j->seed_visual;
    s->font_size = j->font_size; s->width = j->width; s->height = j->height;
    /* 采用 CUI 的编辑器行框：字体已被标记为 editor_metrics，ascent/descent
     * 就是"可打印 ASCII 墨迹 + 上下各 1 逻辑点"，所以这里只需合并回退链上的
     * 最大范围。measure.line_height 另含通用控件的 1.45 倍行距，此处不采用
     * （日志正文用 1.45 倍行距会让一屏少显示 30% 的行）。
     * 汉字不是"改行框"能解决的：它的字身框下沿就在基线上、没有降部，光调
     * ascent/descent 只会让整行一起偏移。CUI 在绘制层按墨迹中心把回退字形
     * 下沉（cui__fallback_shift），这里拿到的行框因此对中英混排同样成立。 */
    cui_text_metrics metrics = cui_measure_text(measure, font, j->font_size, "", 0);
    s->control_size = j->font_size * r->view->control_style.size_scale;
    lv_control_metrics cm = {0};
    (void)lv_control_measure(measure, control, s->control_size, "", 0, &cm);
    /* 大写高度单独查一次（不是逐字素查）：控制标签的反显方块高度按大写字母
     * 高度定，这样 "ESC" 这种全大写标签刚好填满方块，不显得上下空旷。 */
    cm.capital = cui__font_cap_height(measure, control, s->control_size);
    s->control_ascent = cm.ascent; s->control_descent = cm.descent; s->control_capital = cm.capital;
    s->baseline = fmaxf(metrics.ascent, cm.ascent);
    s->line_height = ceilf(s->baseline + fmaxf(-metrics.descent, cm.descent));
    s->tail = j->tail; s->prefetch = j->prefetch;
    /* 一屏能显示多少行。上限 500：再多的行数说明 height 或 line_height 里
     * 有一个是错的（例如 line_height 被算成 0.5px），直接拒绝比崩溃好。 */
    unsigned screen = (unsigned)ceilf(j->height / s->line_height);
    if (screen < 1) screen = 1;
    if (screen > 500) { r->status = CUI_LOGVIEW_LIMIT; lv_snapshot_free(s); return NULL; }
    /* keep = 前后各 3 屏 + 8 行余量。留缓冲的理由：滚动一格时新的一行往往
     * 已经在缓存里，命中就不必重新排版（滚轮的响应速度主要靠这个）。 */
    unsigned keep = screen * 6 + 8;
    if (keep > LV_ROWS) keep = LV_ROWS;
    unsigned ahead = screen * 3;
    if (j->shift > 0) ahead += (unsigned)j->shift;
    if (ahead > keep - screen) ahead = keep - screen;
    /* 行号：问文件 worker 要"pos 所在的逻辑行号"。索引还没扫到这里就
     * number_known=false，界面显示 "..."，绝不猜。 */
    uint64_t number = 0; bool known = pos == 0;
    cui_logview_result out = {0};
    if (j->seeded && j->number_known) { known = true; number = j->number; }
    else if (lv_io(r, CUI_LOGVIEW_TASK_LINE_AT, pos, 0, &out)) {
        if (out.progress.status == CUI_LOGVIEW_OK) { known = true; number = out.progress.line; }
        cui_logview_result_dispose(&out);
    }
    lv_row row = {0}; row.start = pos; row.logical_start = logical_start; row.number = number; row.number_known = known;
    float x = 0;
    unsigned after = 0, batch = 0;
    /* 一个空格的实际宽度：既是 Tab 制表站的单位，也是"空格宽度为 0 时"的兜底
     * （某些字体的空格会被度量成 0，此时退化成 0.5em）。 */
    float space = cui_measure_text(measure, font, j->font_size, " ", 1).width;
    if (space <= 0) space = j->font_size * .5f;
    /* 日志正文 95% 以上是 ASCII。给它一张 128 项的直接查表缓存，
     * 巨行扫描时完全不进哈希、不进字体表。-1 表示"还没测过"。 */
    float ascii[128]; for (unsigned i = 0; i < 128; i++) ascii[i] = -1;
    uint64_t origin = pos;
    if (j->visual_seek) j->anchor = j->size;
    while (r->status == CUI_LOGVIEW_OK) {
        /* 视觉行定位：边排版边数显示行，数到目标行就把锚点定在这里。
         * 因为软换行后的"显示行号"只有排版时才知道，无法预先计算。 */
        if (j->visual_seek && s->visual_count == j->visual_row) { j->anchor = row.start; j->visual_seek = false; }
        if (!(batch++ % 128)) {
            if (lv_cancelled(r)) break;
            /* 每 128 个字素发布一次进度（不是每帧，因为本线程不按帧走）。
             * 只写两个数字，持锁时间可忽略。 */
            cui__lv_lock(&r->view->lock);
            if (!r->result && r->view->job.generation == j->generation) {
                r->view->layout_completed = pos - origin;
                /* 非尾随布局只计算附近片段，事先不知道总字节数，使用不定进度。 */
                r->view->layout_total = j->tail ? j->size - origin : 0;
            }
            cui__lv_unlock(&r->view->lock);
        }
        int ch = pos < j->size ? lv_byte(r, pos) : -1;
        /* CR 按零宽字节处理（它是普通字素，width 在下面被算成 0）；只有 LF
         * 结束逻辑行。这样 Windows 的 CRLF 与 Unix 的 LF 行为一致。 */
        if (pos == j->size || ch == '\n') {
            uint64_t next = pos + (pos == j->size ? 0 : 1);
            row.end = pos; row.next = next;
            lv_checkpoint_add(cache, &row, j->size);
            if (!lv_push(s, &row, keep)) { r->status = CUI_LOGVIEW_LIMIT; break; }
            if (next > j->anchor) after++;
            if (pos == j->size) { s->eof = true; break; }
            pos = next; number++;
            row.start = row.logical_start = pos; row.number = number; row.number_known = known; x = 0;
        } else {
            lv_cell cell;
            if (!lv_cluster(r, pos, &cell)) break;
            if (cell.control) {
                /* 有界控制标签缓存（128 项，hash*33 直接映射）。控制标签用另一个
                 * 字体度量，比正文慢一个量级，而串口日志里同一批控制字符会反复
                 * 出现，缓存收益很高。+3 DIP 是反显方块的左右留白。 */
                unsigned hash = 0; for (unsigned k = 0; k < cell.length; k++) hash = hash * 33 + (unsigned char)cell.text[k];
                unsigned slot = hash % 128;
                if (cache->controls[slot].length != cell.length || memcmp(cache->controls[slot].text, cell.text, cell.length)) {
                    (void)lv_control_measure(measure, control, s->control_size, cell.text, cell.length, &cm);
                    cache->controls[slot].length = cell.length;
                    memcpy(cache->controls[slot].text, cell.text, cell.length);
                    cache->controls[slot].width = cm.width + 3;
                }
                cell.width = cache->controls[slot].width;
            }
            else if (cell.length == 1 && (unsigned char)cell.text[0] < 128) {
                unsigned c = (unsigned char)cell.text[0];
                if (ascii[c] < 0) ascii[c] = cui_measure_text(measure, font, j->font_size, cell.text, 1).width;
                cell.width = ascii[c];
            } else cell.width = lv_measure(cache, measure, font, j->font_size, &cell);
            /* Tab 制表站：跳到"下一个 4 空格宽的整数倍位置"，而不是固定加 4 空格。
             * 这样多行源码/表格里的 Tab 才能纵向对齐。 */
            if (ch == '\t' && !cell.control) cell.width = (floorf(x / (space * 4)) + 1) * space * 4 - x;
            if (cell.width < 0) cell.width = 0;   /* 某些组合字素的推进可能是负的 */
            if (row.count && x + cell.width > j->width) {
                uint64_t logical = row.logical_start;
                /* 英文单词优先整体移到下一行；超宽单词才按字素强制换行。
                 * 只对 ASCII 字母回溯：CJK 没有词边界，回溯没有意义还更慢。 */
                if (cell.length == 1 && ((cell.text[0] >= 'a' && cell.text[0] <= 'z') || (cell.text[0] >= 'A' && cell.text[0] <= 'Z'))) {
                    unsigned boundary = row.count;
                    while (boundary && row.cells[boundary - 1].length == 1 &&
                        ((row.cells[boundary - 1].text[0] >= 'a' && row.cells[boundary - 1].text[0] <= 'z') ||
                         (row.cells[boundary - 1].text[0] >= 'A' && row.cells[boundary - 1].text[0] <= 'Z'))) boundary--;
                    if (boundary && boundary < row.count) {
                        /* 回溯成功：把 boundary 之后的字素退回去，下一行从这里重新排。
                         * 注意 pos 改成 boundary 的起始字节，而不是当前字素的起点。 */
                        pos = row.cells[boundary].start; row.count = boundary;
                        row.end = row.next = pos;
                        lv_checkpoint_add(cache, &row, j->size);
                        if (!lv_push(s, &row, keep)) { r->status = CUI_LOGVIEW_LIMIT; break; }
                        if (pos > j->anchor) after++;
                        row.start = pos; row.logical_start = logical; row.number = number; row.number_known = known; x = 0;
                        continue;
                    }
                }
                /* 回溯不成立（整行就是一个超宽单词，或当前不是字母）：硬切。 */
                row.end = row.next = pos;
                lv_checkpoint_add(cache, &row, j->size);
                if (!lv_push(s, &row, keep)) { r->status = CUI_LOGVIEW_LIMIT; break; }
                if (pos > j->anchor) after++;
                row.start = pos; row.logical_start = logical; row.number = number; row.number_known = known; x = 0;
                /* 换行后这个 Tab 从新行的 0 位置开始，制表站重新算。 */
                if (ch == '\t' && !cell.control) cell.width = space * 4;
            }
            cell.x = x;
            if (!lv_add(&row, &cell)) { r->status = CUI_LOGVIEW_LIMIT; break; }
            x += cell.width; pos = cell.end;
        }
        /* 非尾随布局：锚点之后攒够 ahead 行就停（不必排完全文）。 */
        if (!j->tail && after >= ahead) break;
    }
    free(row.cells);
    if (r->status != CUI_LOGVIEW_OK) { lv_snapshot_free(s); return NULL; }
    if (!s->count) { r->status = CUI_LOGVIEW_IO; lv_snapshot_free(s); return NULL; }
    /* 选首行：找到"包含锚点的最后一行"，再按 center/shift 偏移。 */
    unsigned top = 0;
    for (unsigned i = 0; i < s->count; i++) if (s->rows[i].start <= j->anchor) top = i;
    int chosen = (int)top + (j->center ? -(int)(screen / 2) : j->shift);
    /* 尾部定位必须按完整可见行数计算，否则末行会被裁掉一部分。
     * 用 floor 而不是 ceil：半行显示在底部是正常现象，但"最后一个完整行被
     * 藏起来"用户会以为日志丢了。 */
    unsigned visible = (unsigned)fmaxf(1, floorf(j->height / s->line_height));
    int max = s->count > visible ? (int)(s->count - visible) : 0;
    if (j->tail) chosen = max;
    if (j->center && s->eof && chosen > max) chosen = max;
    if (chosen < 0) chosen = 0;
    if (chosen >= (int)s->count) chosen = (int)s->count - 1;
    s->top = (unsigned)chosen;
    return s;
}

/* ============================================================================
 *  结果面板排版：按命中序号跳读，多段命中行拼成一份快照
 * ----------------------------------------------------------------------------
 *  与正文排版的关键差异：
 *    · 每次只排"一条命中所在的逻辑行"（把 job.size 改成 hit.line_end），
 *      因为相邻命中之间可能隔几百 MB，不能顺序排；
 *    · 每条命中行排完后把它的行全部搬进输出快照，并记一条 extent
 *      （第几条命中 → 快照第几行开始/结束）供滚动定位；
 *    · 行号用"同一 64 KiB 窗口内累计 LF"的方式推，避免每条命中都发一次
 *      LINE_AT（几百条命中就是几百次往返）；
 *    · "目标行"（离用户锚点最近的那条命中）要额外记住它在快照里的行号。
 * ==========================================================================*/
static lv_snapshot *lv_build_results(lv_reader *r, cui_logview_search_snapshot *source, cui_ctx *measure,
    cui_font font, cui_font control, lv_layout_cache *cache) {
    lv_job job = r->job; uint64_t total = cui_logview_search_count(source, 0);
    if (!total) return NULL;
    unsigned screen = (unsigned)fmaxf(1, ceilf(job.height / fmaxf(1, job.font_size)));
    /* 找到"首次命中"：先按锚点排序定位，再往前退一屏，这样锚点上方也有上下文。 */
    uint64_t index = cui_logview_search_rank(source, 0, job.anchor); cui_logview_search_hit hit;
    if (index >= total) index = total - 1;
    if (index && cui_logview_search_get(source, 0, index - 1, &hit) && hit.line_end >= job.anchor) index--;
    uint64_t first = index;
    for (unsigned k = 0; k < screen * 2 && first; k++) {
        if (!cui_logview_search_get(source, 0, first - 1, &hit)) break;
        first = cui_logview_search_rank(source, 0, hit.line_start);
    }
    lv_snapshot *out = NULL; unsigned target = 0; bool reached = false, number_known = false;
    uint64_t number_at = 0, number = 0;
    for (index = first; index < total && !lv_cancelled(r);) {
        if (!cui_logview_search_get(source, 0, index, &hit)) break;
        r->job = job;
        r->job.seeded = true; r->job.start = hit.line_start; r->job.logical = hit.line_start;
        /* anchor 只在这一行的范围内有效；出了范围就退化成行首，避免 lv_build
         * 里的"选首行"逻辑被越界的锚点带偏。 */
        r->job.size = hit.line_end;
        r->job.anchor = job.anchor >= hit.line_start && job.anchor <= hit.line_end ? job.anchor : hit.line_start;
        r->job.number_known = false;
        /* 同一 64 KiB 读取缓存内直接累计 LF，避免每个命中行各发一次 LINE_AT
         * 和短 READ。命中密集时这一条能把往返次数从 N 降到 1。 */
        if (number_known && r->bytes && number_at >= r->offset && hit.line_start >= number_at && hit.line_start - r->offset <= r->length) {
            for (uint64_t p = number_at; p < hit.line_start; p++) if (r->bytes[p - r->offset] == '\n') number++;
            r->job.number_known = true; r->job.number = number;
        }
        bool before = hit.line_end < job.anchor;
        bool target_line = job.anchor >= hit.line_start && job.anchor <= hit.line_end;
        r->job.seed_visual = 0;
        /* 目标行且 UI 指定了精确起点：保留 UI 的 start/seed_visual，让
         * "视觉行定位"（结果面板里再细分的显示行）继续有效。 */
        if (target_line && job.seeded && !job.tail && !job.visual_seek && job.start >= hit.line_start && job.start <= job.anchor) {
            r->job.start = job.start; r->job.seed_visual = job.seed_visual;
        }
        /* tail 只对"锚点上方的那一条命中"开启：这样那条命中会显示它的末尾几行，
         * 视觉上接着锚点往下走，而不是从行首重新开始。 */
        r->job.center = false; r->job.shift = 0; r->job.tail = before || (job.tail && target_line);
        r->job.visual_seek = job.visual_seek && target_line; r->job.visual_row = job.visual_row;
        /* 仅布局此命中行；行内很远的命中仍使用正文的有界滚动缓存。 */
        lv_snapshot *part = lv_build(r, measure, font, control, cache);
        if (!part) break;
        number_known = part->rows[0].number_known; number = part->rows[0].number; number_at = hit.line_start;
        if (!out) {
            out = calloc(1, sizeof *out);
            if (!out) { lv_snapshot_free(part); r->status = CUI_LOGVIEW_NOMEM; break; }
            /* 借用 part 的度量参数（字体/行高/宽度），但行数组从空开始。 */
            *out = *part; out->count = 0; out->cells = 0; out->extent_count = 0;
            memset(out->rows, 0, sizeof out->rows); out->size = job.size;
        }
        /* 计算"下一条命中的序号"，跳过落在同一行里的其它命中（同一原文行只显示一次）。 */
        uint64_t next = cui_logview_search_rank(source, 0, hit.line_end == UINT64_MAX ? hit.line_end : hit.line_end + 1);
        if (next <= index) next = index + 1;
        if (out->extent_count < LV_ROWS) {
            lv_result_extent *e = &out->extents[out->extent_count++];
            e->first = index; e->next = next; e->start = hit.line_start; e->end = hit.line_end;
            e->rows = part->visual_count; e->complete = part->eof;
        }
        /* 锚点上方的命中行只保留末尾 2 屏：上方内容再多，用户也不会往回看。 */
        unsigned begin = before && part->count > screen * 2 ? part->count - screen * 2 : 0;
        for (unsigned k = begin; k < part->count && out->count < LV_ROWS; k++) {
            lv_row *row = &part->rows[k];
            if (job.visual_seek && target_line ? row->visual_index <= job.visual_row : row->start <= job.anchor) { target = out->count; reached = true; }
            row->result_index = index; out->rows[out->count++] = *row; out->cells += row->count; row->cells = NULL;
        }
        if (before && out->count > screen * 2) {
            unsigned drop = out->count - screen * 2;
            for (unsigned k = 0; k < drop; k++) { out->cells -= out->rows[k].count; free(out->rows[k].cells); }
            memmove(out->rows, out->rows + drop, screen * 2 * sizeof *out->rows);
            out->count = screen * 2; target = screen * 2 - 1;
        }
        bool whole = part->eof; lv_snapshot_free(part);
        out->eof = whole && next >= total;
        /* 三个终止条件：行数满、目标之后已攒够 2 屏、或这一行没排到文件末尾
         * （说明是巨行，继续排只会把内存耗光）。 */
        if (out->count >= LV_ROWS || (reached && out->count - target > screen * 2) || !whole) break;
        index = next;
    }
    r->job = job;
    if (r->status != CUI_LOGVIEW_OK) { lv_snapshot_free(out); return NULL; }
    if (out) {
        unsigned visible = (unsigned)fmaxf(1, floorf(job.height / out->line_height));
        int top = job.tail ? (int)out->count - (int)visible
                           : (int)target + (job.center ? -(int)(visible / 2) : job.shift);
        if (top < 0) top = 0;
        if (top >= (int)out->count) top = (int)out->count - 1;
        /* 已经排到结果末尾、末页又不足一屏：把最后一行贴到底边，不在面板下沿留
         * 一条空带。拖高面板、F3 跳到末尾附近的命中都走这里，所以"拖多大都填满"。
         * 上方的上下文排版阶段已经备了几屏（lv_build_results 的 first），够移。 */
        if (!job.tail && out->eof && out->count > visible &&
            top + (int)visible > (int)out->count)
            top = (int)out->count - (int)visible;
        out->top = (unsigned)top; out->generation = job.generation; out->anchor = job.anchor;
    }
    return out;
}

/* ============================================================================
 *  排版线程主循环
 * ----------------------------------------------------------------------------
 *  一个线程服务两种任务（正文 / 结果面板），优先级：结果面板 > 正文。
 *  理由是"结果面板是用户刚点击出来的，必须马上看到"；而正文排版有 shown 快照
 *  顶着，晚一帧用户看不出来。
 *
 *  线程自己持有一个独立的 CUI 上下文（无渲染器、无内嵌字体），只用它做文本
 *  度量。为什么不复用 UI 的 ctx？CUI 的字体对象属于创建它的上下文，跨线程用
 *  同一个 ctx 会让字体缓存和度量状态被两个线程同时改，那是数据竞争。
 *  代价是同一份字体被加载两次（约几百 KB），换来的是零共享、零锁。
 *
 *  等待策略：条件变量 + 谓词（closing / pending / result_pending 三者皆假就睡），
 *  不轮询、不定时唤醒。UI 每次发起排版都会 signal。
 * ==========================================================================*/
CUI__LV_THREAD_RETURN lv_layout_main(void *arg) {
    cui_logview_view *v = arg;
    cui_ctx_desc desc = {0}; desc.no_default_fonts = true;
    cui_ctx *measure = cui_create(&desc);
    cui_font font = lv_font_load(measure, v);
    cui_font control = lv_control_load(measure, v);
    lv_layout_cache cache = {0};
    cui__lv_lock(&v->lock);
    for (;;) {
        while (!v->closing && !v->pending && !v->result_pending) cui__lv_wait(&v->wake, &v->lock);
        if (v->closing) break;
        /* ---- 优先：搜索结果面板 ---- */
        if (!v->pending && v->result_pending) {
            lv_reader reader = {0};
            reader.view = v; reader.job = v->result_job; reader.result = true; reader.status = CUI_LOGVIEW_OK;
            reader.document_size = reader.job.size;
            /* retain 让快照在本线程使用期间不会被搜索线程回收。 */
            cui_logview_search_snapshot *source = cui_logview_search_retain(v->result_source);
            v->result_pending = false; v->result_busy = true; cui__lv_unlock(&v->lock);
            lv_snapshot *page = lv_build_results(&reader, source, measure, font, control, &cache);
            free(reader.bytes); cui_logview_search_release(source);
            cui__lv_lock(&v->lock); v->result_busy = false;
            /* 世代校验：期间用户可能已经关掉面板或换了筛选条件。 */
            if (reader.job.generation == v->result_job.generation && !v->closing) {
                lv_snapshot_free(v->result_ready); v->result_ready = page; v->result_error = reader.status;
            } else lv_snapshot_free(page);
            continue;
        }
        /* ---- 正文 ---- */
        lv_reader reader = {0}; reader.view = v; reader.job = v->job; reader.status = CUI_LOGVIEW_OK;
        v->pending = false; v->busy = true;
        cui__lv_unlock(&v->lock);
        lv_snapshot *snapshot = NULL;
        /* 字体加载失败（系统缺 Consolas/NSimSun）时不要调度量函数，直接报错。 */
        if (font < 0 || control < 0) reader.status = CUI_LOGVIEW_INVALID;
        else snapshot = lv_build(&reader, measure, font, control, &cache);
        free(reader.bytes);
        cui__lv_lock(&v->lock);
        v->busy = false;
        if (reader.job.generation == v->job.generation && !v->closing) {
            lv_snapshot_free(v->ready); v->ready = snapshot;
            v->layout_error = reader.status;
        } else lv_snapshot_free(snapshot);
    }
    cui__lv_unlock(&v->lock);
    if (measure) cui_destroy(measure);
    return 0;
}
