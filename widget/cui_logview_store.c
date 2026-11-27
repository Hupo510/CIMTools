/* ============================================================================
 *  cui_logview_store.c  —  数据层：文件映射 + 行索引 + 异步任务队列 + 全文摘要
 * ----------------------------------------------------------------------------
 *  一、为什么需要这一层
 * ----------------------------------------------------------------------------
 *  串口日志的典型形态是"一个大文件，进程自己在后面不停追加"。这带来三个约束：
 *
 *    1) 不能整读：文件可能 4 GB，读进来就 OOM。
 *    2) 不能阻塞 UI：读盘、索引、fsync 都可能在机械硬盘上耗时几百毫秒。
 *    3) 不能让多个线程各开一个句柄：Windows 上其它进程还在写，句柄数、
 *       文件位置、共享模式都会互相打架。
 *
 *  所以本层只做两件事，并把它们封装成两个对象：
 *
 *    cui_logview_file    —— 单所有者、同步的文件原语。谁持有它谁就用，
 *                           内部用 mmap/MapViewOfFile 映射一个 16 MiB 窗口，
 *                           配一份"每 1 MiB 一块"的行目录，把"字节偏移 →
 *                           行号"的换算成本压到 O(1) 附近。
 *
 *    cui_logview_worker  —— 一个常驻线程 + 一个固定槽任务表。它独占上面那个
 *                           cui_logview_file，并把所有操作变成"提交任务 →
 *                           轮询进度 → 取走结果"的异步消息。整个进程里
 *                           只有这个线程碰文件句柄。
 *
 *  另外附带一个纯内存的全文摘要树（cui_logview_summary），给滚动条密度图和
 *  "日志级别分布"用；它也由 worker 线程驱动，不额外开线程。
 *
 *  二、行索引是怎么工作的
 * ----------------------------------------------------------------------------
 *  文件按 1 MiB 切块（CUI__LV_BLOCK）。扫描时把"截至该块末尾的累计 LF 数"
 *  记进目录项：
 *
 *      块 0        块 1        块 2
 *    ┌──────────┬──────────┬──────────┐
 *    │ lines=17 │ lines=42 │ lines=43 │   ← 每项 16 字节
 *    └──────────┴──────────┴──────────┘
 *      1 MiB      2 MiB      3 MiB
 *
 *  查"第 N 行从哪个字节开始"：先在目录里二分找到"第一个 lines >= N 的块"，
 *  然后只在该块内（最多 1 MiB）扫一遍换行即可。所以最坏成本是 1 MiB 的
 *  顺序扫描 + 一次二分，与文件总大小无关。
 *
 *  目录预算默认 16 MiB → 能装 1 M 个块 → 约 1 TB 文件。超出后返回 LIMIT，
 *  视图会把 "..." 显示在行号栏并且不再尝试索引。
 *
 *  三、任务调度（决定了"边索引边可以滚动"）
 * ----------------------------------------------------------------------------
 *  三档优先级，数字越小越优先：
 *
 *    普通任务  OPEN / APPEND / READ / REFRESH / FLUSH / LINE_RANGE / LINE_AT
 *              → 严格按提交 ID 的 FIFO 执行；同一个 APPEND/READ 的所有分片
 *                连续执行完，不允许其它任务插队（否则会撕裂写入顺序）。
 *    后台 1    INDEX（建行索引）
 *              → 每执行 1 片就让位；连续执行 8 片后必须让 8 个普通任务。
 *    后台 2    SUMMARY_SCAN（全文摘要）
 *              → 优先级低于 INDEX；每 8 片索引至少分给它 1 片，避免长文件饿死。
 *
 *  结果是：用户在大文件里滚轮/搜索时，读页请求总能抢在索引扫描之前完成。
 *
 *  四、背压（backpressure）
 * ----------------------------------------------------------------------------
 *  完成的任务**不会被丢弃**，会一直占着槽和字节预算，直到被 take 取走。
 *  因此消费者停止取结果时，生产者最多填满 64 个槽 / 8 MiB 载荷，然后
 *  submit 返回 WOULD_BLOCK，而不是无限吃内存。两个等待函数
 *  （lv_worker_wait / lv_worker_wait_capacity）把"检查谓词 + 睡眠"放在同一把
 *  锁内，避免丢失唤醒。
 *
 *  五、全文摘要树
 * ----------------------------------------------------------------------------
 *  固定 1024 个叶子 + 11 层内部节点（完全二叉，存在 tree[1..2047] 里）。
 *  叶子按"1 MiB × 2^shift"的区间划分；扫描时只改叶子，片尾统一重算 1023 个
 *  内部节点，所以每个 LF 不必更新 10 层。
 *  未结束的尾行只在生成快照时临时叠加，不污染树——这样追加不会重复计行。
 * ==========================================================================*/
#define CUI_LOGVIEW_BUILD 1
#include "cui_logview.h"

#include <stdio.h>

#if !defined(__wasm__) && !defined(__EMSCRIPTEN__) && !defined(CUI_NO_FILESYSTEM)
#define CUI__LV_NATIVE 1
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#endif
#else
#define CUI__LV_NATIVE 0
#endif

#include <time.h>

/* ---- 数据层常量 ----
 * BLOCK    行目录的分块粒度：1 MiB（越小越省重扫，越大目录越省）
 * WINDOW   映射窗口：16 MiB（一次换窗最坏扫 16 MiB，可接受）
 * INDEX_BUDGET 行目录默认预算：16 MiB */
#define CUI__LV_BLOCK UINT64_C(1048576)
#define CUI__LV_WINDOW ((size_t)16 * 1024 * 1024)
#define CUI__LV_INDEX_BUDGET ((size_t)16 * 1024 * 1024)

/* 行目录项：截至本块末尾的累计行数（= LF 个数）。 */
typedef struct { uint64_t end, lines; } cui__lv_block;

/* 单个被打开的文件。字段分三组：进度、目录、原生句柄。
 * 注意：所有字段只由文件所有者线程访问，本结构体不带锁。 */
struct cui_logview_file {
    uint64_t size;        /* 当前已提交长度（会随 append/refresh 增长） */
    uint64_t indexed;     /* 行索引已扫描到的字节位置 */
    uint64_t newlines;    /* 已扫描前缀里 LF 的个数 */
    uint64_t map_offset;  /* 当前映射窗口的起始偏移 */
    size_t map_length, alignment, count, capacity, index_budget;
    unsigned char *view;  /* 当前映射窗口（不要外泄给调用方） */
    cui__lv_block *blocks;
    bool writable, stale;
#if CUI__LV_NATIVE
#ifdef _WIN32
    HANDLE handle, mapping;
#else
    int fd;
#endif
#endif
};

/* ============================================================================
 * 一、文件原语
 * ==========================================================================*/

/* 解除当前映射。Windows 上要分别关视图和映射对象；
 * POSIX 上 munmap 必须带长度。两边的句柄（file handle/fd）不在这里关。 */
static void cui__lv_unmap(cui_logview_file *f) {
#if CUI__LV_NATIVE
#ifdef _WIN32
    if (f->view) UnmapViewOfFile(f->view);
    if (f->mapping) CloseHandle(f->mapping);
    f->mapping = NULL;
#else
    if (f->view) munmap(f->view, f->map_length);
#endif
#endif
    f->view = NULL;
    f->map_length = 0;
}

/* 释放单所有者文件：映射 → 句柄 → 行目录 → 结构体。
 * 顺序很重要：先解映射再关句柄，否则 Windows 上句柄还被引用。 */
void cui_logview_file_close(cui_logview_file *f) {
    if (!f) return;
    cui__lv_unmap(f);
#if CUI__LV_NATIVE
#ifdef _WIN32
    if (f->handle != INVALID_HANDLE_VALUE) CloseHandle(f->handle);
#else
    if (f->fd >= 0) close(f->fd);
#endif
#endif
    free(f->blocks);
    free(f);
}

/* 吸收文件增长；一旦发现变短就**永久**标记 STALE。
 * 为什么要永久：文件被外部截断后，已经发布出去的行目录和搜索命中全部失效，
 * 而组件没有"回滚到第 N 字节"的能力。直接让上层报错，比悄悄显示错位数据好。 */
cui_logview_status cui_logview_file_refresh(cui_logview_file *f) {
    if (!f) return CUI_LOGVIEW_INVALID;
    if (f->stale) return CUI_LOGVIEW_STALE;
#if CUI__LV_NATIVE
    uint64_t size;
    cui__lv_unmap(f);          /* 先解映射：追加后原窗口可能已不连续 */
#ifdef _WIN32
    LARGE_INTEGER n;
    if (!GetFileSizeEx(f->handle, &n) || n.QuadPart < 0) return CUI_LOGVIEW_IO;
    size = (uint64_t)n.QuadPart;
#else
    struct stat st;
    if (fstat(f->fd, &st) || st.st_size < 0 || !S_ISREG(st.st_mode)) return CUI_LOGVIEW_IO;
    size = (uint64_t)st.st_size;
#endif
    if (size < f->size) { f->stale = true; return CUI_LOGVIEW_STALE; }
    f->size = size;
    return CUI_LOGVIEW_OK;
#else
    return CUI_LOGVIEW_UNSUPPORTED;
#endif
}

/* 打开或独占创建。UTF-8 路径在 Windows 上先转宽字符，
 * 共享模式按用途区分：
 *   只读  → 允许别人继续写（FILE_SHARE_WRITE），这就是"边写边看"
 *   可写  → 独占写入，避免两个 writer 交错 */
static cui_logview_status cui__lv_open(const char *path, const cui_logview_file_opts *opts,
                                      bool create, cui_logview_file **out) {
    if (!out) return CUI_LOGVIEW_INVALID;
    *out = NULL;
    if (!path || !*path) return CUI_LOGVIEW_INVALID;
#if CUI__LV_NATIVE
    cui_logview_file *f = (cui_logview_file *)calloc(1, sizeof *f);
    if (!f) return CUI_LOGVIEW_NOMEM;
    f->writable = create || (opts && opts->writable);
    f->index_budget = opts && opts->index_budget ? opts->index_budget : CUI__LV_INDEX_BUDGET;
#ifdef _WIN32
    f->handle = INVALID_HANDLE_VALUE;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (!n) { free(f); return CUI_LOGVIEW_INVALID; }
    wchar_t *wide = (wchar_t *)malloc((size_t)n * sizeof *wide);
    if (!wide) { free(f); return CUI_LOGVIEW_NOMEM; }
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, n)) {
        free(wide); free(f); return CUI_LOGVIEW_INVALID;
    }
    f->handle = CreateFileW(wide, GENERIC_READ | (f->writable ? GENERIC_WRITE : 0),
                           /* 只读时允许外部追加；可写模式仍要求唯一写入者。 */
                           FILE_SHARE_READ | (f->writable ? 0 : FILE_SHARE_WRITE | FILE_SHARE_DELETE),
                           NULL, create ? CREATE_NEW : OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    free(wide);
    if (f->handle == INVALID_HANDLE_VALUE) { free(f); return CUI_LOGVIEW_IO; }
    /* 映射偏移必须是"分配粒度"的整数倍（通常是 64 KiB），不是页大小。 */
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    f->alignment = si.dwAllocationGranularity;
#else
    f->fd = open(path, (f->writable ? O_RDWR | O_APPEND : O_RDONLY) |
                       (create ? O_CREAT | O_EXCL : 0), 0666);
    if (f->fd < 0) { free(f); return CUI_LOGVIEW_IO; }
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) { cui_logview_file_close(f); return CUI_LOGVIEW_IO; }
    f->alignment = (size_t)page;
#endif
    cui_logview_status status = cui_logview_file_refresh(f);
    if (status != CUI_LOGVIEW_OK) { cui_logview_file_close(f); return status; }
    *out = f;
    return CUI_LOGVIEW_OK;
#else
    (void)opts; (void)create;
    return CUI_LOGVIEW_UNSUPPORTED;
#endif
}

/* 打开已有日志（默认只读）。 */
cui_logview_status cui_logview_file_open(const char *p, const cui_logview_file_opts *o, cui_logview_file **f) {
    return cui__lv_open(p, o, false, f);
}

/* 独占创建空日志并允许追加；已存在则失败（绝不覆盖已有日志）。 */
cui_logview_status cui_logview_file_create(const char *p, const cui_logview_file_opts *o, cui_logview_file **f) {
    return cui__lv_open(p, o, true, f);
}

/* 复制进度快照。known_lines 恒为"已扫描前缀的行数"，空文件也算 1 行。 */
cui_logview_status cui_logview_file_get_info(const cui_logview_file *f, cui_logview_file_info *out) {
    if (!f || !out) return CUI_LOGVIEW_INVALID;
    if (f->stale) return CUI_LOGVIEW_STALE;
    out->size = f->size;
    out->indexed_bytes = f->indexed;
    out->known_lines = f->newlines + 1;
    out->index_bytes = f->capacity * sizeof *f->blocks;
    out->mapped_bytes = f->map_length;
    out->index_complete = f->indexed == f->size;
    out->writable = f->writable;
    return CUI_LOGVIEW_OK;
}

/* 取得一个有界映射片段。返回的指针**在下次映射切换/追加/刷新/关闭后失效**，
 * 调用方必须立刻用完（本文件内所有调用点都是"取指针 → 立刻 memcpy/扫描"）。
 *
 * 换窗策略：只有当请求偏移落在当前窗口之外时才重新映射，窗口大小取
 * min(剩余长度, 16 MiB)，起点向下对齐到分配粒度。 */
static cui_logview_status cui__lv_span(cui_logview_file *f, uint64_t offset,
                                      const unsigned char **p, size_t *available) {
    if (offset >= f->size) return CUI_LOGVIEW_RANGE;
#if CUI__LV_NATIVE
    if (!f->view || offset < f->map_offset || offset - f->map_offset >= f->map_length) {
        cui__lv_unmap(f);
        f->map_offset = offset - offset % f->alignment;
        uint64_t left = f->size - f->map_offset;
        size_t length = left < CUI__LV_WINDOW ? (size_t)left : CUI__LV_WINDOW;
        /* 窗口对齐后仍够不到目标，说明单次映射窗口太小（不应发生）。 */
        if (length <= offset - f->map_offset) return CUI_LOGVIEW_UNSUPPORTED;
#ifdef _WIN32
        f->mapping = CreateFileMappingW(f->handle, NULL, PAGE_READONLY, 0, 0, NULL);
        if (!f->mapping) return CUI_LOGVIEW_IO;
        f->view = (unsigned char *)MapViewOfFile(f->mapping, FILE_MAP_READ,
                    (DWORD)(f->map_offset >> 32), (DWORD)f->map_offset, length);
        if (!f->view) { cui__lv_unmap(f); return CUI_LOGVIEW_IO; }
#else
        void *view = mmap(NULL, length, PROT_READ, MAP_SHARED, f->fd, (off_t)f->map_offset);
        if (view == MAP_FAILED) return CUI_LOGVIEW_IO;
        f->view = (unsigned char *)view;
#endif
        f->map_length = length;
    }
    size_t delta = (size_t)(offset - f->map_offset);
    *p = f->view + delta;
    *available = f->map_length - delta;
    return CUI_LOGVIEW_OK;
#else
    (void)p; (void)available;
    return CUI_LOGVIEW_UNSUPPORTED;
#endif
}

/* 跨窗口复制字节范围，绝不把映射指针暴露出去。
 * 加这层复制是为了让调用方（排版/搜索线程）拿到的是"自己的、可长期持有"的
 * 缓冲区，而不是随时会被换窗搞失效的指针。 */
cui_logview_status cui_logview_file_read(cui_logview_file *f, uint64_t offset, void *out, size_t len) {
    if (!f || (!out && len)) return CUI_LOGVIEW_INVALID;
    if (f->stale) return CUI_LOGVIEW_STALE;
    if (offset > f->size || (uint64_t)len > f->size - offset) return CUI_LOGVIEW_RANGE;
    unsigned char *dst = (unsigned char *)out;
    while (len) {
        const unsigned char *p;
        size_t n;
        cui_logview_status status = cui__lv_span(f, offset, &p, &n);
        if (status != CUI_LOGVIEW_OK) return status;
        if (n > len) n = len;
        memcpy(dst, p, n);
        dst += n; offset += n; len -= n;
    }
    return CUI_LOGVIEW_OK;
}

/* 末尾追加。分片写（每片最多 1 MiB）以便被取消检查打断；
 * 即使中途失败也把已写字节计入 *written 并同步 f->size —— 长度必须与磁盘一致，
 * 否则后续 refresh 会把"部分写入"误判成截断。 */
cui_logview_status cui_logview_file_append(cui_logview_file *f, const void *data, size_t len, size_t *written) {
    if (written) *written = 0;
    if (!f || !written || (!data && len)) return CUI_LOGVIEW_INVALID;
    if (f->stale) return CUI_LOGVIEW_STALE;
    if (!f->writable) return CUI_LOGVIEW_READ_ONLY;
#if CUI__LV_NATIVE
    cui_logview_status status = cui_logview_file_refresh(f);
    if (status != CUI_LOGVIEW_OK) return status;
    if (f->size > INT64_MAX || (uint64_t)len > (uint64_t)INT64_MAX - f->size) return CUI_LOGVIEW_RANGE;
#ifdef _WIN32
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    if (!SetFilePointerEx(f->handle, zero, NULL, FILE_END)) return CUI_LOGVIEW_IO;
#endif
    while (*written < len) {
        size_t count = len - *written;
        if (count > 1024 * 1024) count = 1024 * 1024;
#ifdef _WIN32
        DWORD n = 0;
        BOOL ok = WriteFile(f->handle, (const unsigned char *)data + *written, (DWORD)count, &n, NULL);
        *written += n; f->size += n;
        if (!ok || !n) return CUI_LOGVIEW_IO;
#else
        ssize_t n = write(f->fd, (const unsigned char *)data + *written, count);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return CUI_LOGVIEW_IO;
        *written += (size_t)n; f->size += (uint64_t)n;
#endif
    }
    return CUI_LOGVIEW_OK;
#else
    return CUI_LOGVIEW_UNSUPPORTED;
#endif
}

/* 显式持久化。写入成功 ≠ 已落盘，需要 durable 时必须单独调用。
 * 故意不把 flush 塞进 append：串口场景每行 flush 会把吞吐打到个位数。 */
cui_logview_status cui_logview_file_flush(cui_logview_file *f) {
    if (!f) return CUI_LOGVIEW_INVALID;
    if (f->stale) return CUI_LOGVIEW_STALE;
    if (!f->writable) return CUI_LOGVIEW_READ_ONLY;
#if CUI__LV_NATIVE
#ifdef _WIN32
    return FlushFileBuffers(f->handle) ? CUI_LOGVIEW_OK : CUI_LOGVIEW_IO;
#else
    int result;
    do { result = fsync(f->fd); } while (result && errno == EINTR);
    return result ? CUI_LOGVIEW_IO : CUI_LOGVIEW_OK;
#endif
#else
    return CUI_LOGVIEW_UNSUPPORTED;
#endif
}

/* 在预算内扩容行目录。增长策略：64 起、每次翻倍、封顶 = 预算/项大小。
 * 用 realloc 而不是预分配：小文件不该为 16 MiB 目录买单。 */
static cui_logview_status cui__lv_reserve(cui_logview_file *f) {
    if (f->count < f->capacity) return CUI_LOGVIEW_OK;
    size_t max = f->index_budget / sizeof *f->blocks;
    if (f->count >= max) return CUI_LOGVIEW_LIMIT;
    size_t cap = f->capacity ? (f->capacity > max / 2 ? max : f->capacity * 2) : (max < 64 ? max : 64);
    cui__lv_block *blocks = (cui__lv_block *)realloc(f->blocks, cap * sizeof *blocks);
    if (!blocks) return CUI_LOGVIEW_NOMEM;
    f->blocks = blocks; f->capacity = cap;
    return CUI_LOGVIEW_OK;
}

/* 逻辑行只由 LF 分隔。用运行库优化的 memchr 线性扫描，
 * 不需要跨块保存 CR 状态——这也是"CR 不换行"能实现得这么简单的原因。 */
static inline const unsigned char *lv_eol_find(const unsigned char *p, size_t n) {
    return (const unsigned char *)memchr(p, '\n', n);
}

/* 按字节预算增量扫描换行，保存扫描前沿。
 * 循环不变量：
 *   · f->indexed 之前的字节全部扫完，f->newlines 是这段里的 LF 数
 *   · f->blocks[f->count-1].end == f->indexed（除 count==0）
 * 每次进入一个新的 1 MiB 块才需要扩容目录。 */
cui_logview_status cui_logview_file_index(cui_logview_file *f, uint64_t budget) {
    if (!f) return CUI_LOGVIEW_INVALID;
    if (f->stale) return CUI_LOGVIEW_STALE;
    while (budget && f->indexed < f->size) {
        bool new_block = f->indexed % CUI__LV_BLOCK == 0;
        cui_logview_status status;
        if (new_block && (status = cui__lv_reserve(f)) != CUI_LOGVIEW_OK) return status;
        const unsigned char *p;
        size_t n;
        status = cui__lv_span(f, f->indexed, &p, &n);
        if (status != CUI_LOGVIEW_OK) return status;
        uint64_t chunk = CUI__LV_BLOCK - f->indexed % CUI__LV_BLOCK;
        if (chunk > budget) chunk = budget;
        if ((uint64_t)n > chunk) n = (size_t)chunk;
        const unsigned char *cur = p, *end = p + n;
        while (cur < end) {
            const unsigned char *lf = lv_eol_find(cur, (size_t)(end - cur));
            if (!lf) break;
            f->newlines++;
            cur = lf + 1;
        }
        f->indexed += n; budget -= n;
        if (new_block) f->count++;
        f->blocks[f->count - 1].end = f->indexed;
        f->blocks[f->count - 1].lines = f->newlines;
    }
    /* 扫到末尾才 OK，否则 PENDING —— 调用方据此决定"还要不要继续派发"。 */
    return f->indexed == f->size ? CUI_LOGVIEW_OK : CUI_LOGVIEW_PENDING;
}

/* 二分块目录 + 块内局部扫描，定位第 line 行的起始字节。
 * 关键细节：二分找的是"第一个累计行数 >= line 的块"，然后在块内数够
 * (line - 上一块累计行数) 个 LF 即可。 */
cui_logview_status cui_logview_file_line_start(cui_logview_file *f, uint64_t line, uint64_t *offset) {
    if (!f || !offset) return CUI_LOGVIEW_INVALID;
    if (f->stale) return CUI_LOGVIEW_STALE;
    if (!line) { *offset = 0; return CUI_LOGVIEW_OK; }
    if (line > f->newlines) return f->indexed == f->size ? CUI_LOGVIEW_RANGE : CUI_LOGVIEW_PENDING;
    size_t lo = 0, hi = f->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (f->blocks[mid].lines < line) lo = mid + 1; else hi = mid;
    }
    uint64_t pos = (uint64_t)lo * CUI__LV_BLOCK;
    uint64_t left = line - (lo ? f->blocks[lo - 1].lines : 0);
    uint64_t end = f->blocks[lo].end;
    while (pos < end) {
        const unsigned char *p;
        size_t n;
        cui_logview_status status = cui__lv_span(f, pos, &p, &n);
        if (status != CUI_LOGVIEW_OK) return status;
        if ((uint64_t)n > end - pos) n = (size_t)(end - pos);
        const unsigned char *cur = p, *limit = p + n;
        while (cur < limit) {
            const unsigned char *lf = lv_eol_find(cur, (size_t)(limit - cur));
            if (!lf) break;
            if (!--left) {
                *offset = pos + (uint64_t)(lf - p) + 1;
                return CUI_LOGVIEW_OK;
            }
            cur = lf + 1;
        }
        pos += n;
    }
    /* 目录说这行存在，实际扫不到 → 文件被动过了，标记失效。 */
    f->stale = true;
    return CUI_LOGVIEW_STALE;
}

/* 取一行的字节范围：start = 行首，end = LF 之前（且去掉末尾一个 CR）。
 * 末行没有 LF 时以文件末尾为终点。 */
cui_logview_status cui_logview_file_line_range(cui_logview_file *f, uint64_t line, uint64_t *start, uint64_t *end) {
    if (!f || !start || !end) return CUI_LOGVIEW_INVALID;
    uint64_t a, b;
    cui_logview_status status = cui_logview_file_line_start(f, line, &a);
    if (status != CUI_LOGVIEW_OK) return status;
    if (line == f->newlines) {
        if (f->indexed != f->size) return CUI_LOGVIEW_PENDING;
        b = f->size;
    } else {
        status = cui_logview_file_line_start(f, line + 1, &b);
        if (status != CUI_LOGVIEW_OK) return status;
        b--; /* 只有 LF 才是行分隔符，所以下一行起点减一正好是 LF 的位置。 */
    }
    /* 去掉行末一个 CR（CRLF 文件复制出来的文本才干净）。 */
    if (b > a) {
        unsigned char ch;
        status = cui_logview_file_read(f, b - 1, &ch, 1);
        if (status != CUI_LOGVIEW_OK) return status;
        if (ch == '\r') b--;
    }
    *start = a; *end = b;
    return CUI_LOGVIEW_OK;
}

/* 反查：某个字节偏移属于第几行（0 基）。
 * 用块前缀计数 + 块内数 LF，成本同样是"一次二分 + 最多 1 MiB 扫描"。 */
cui_logview_status cui_logview_file_line_at(cui_logview_file *f, uint64_t offset, uint64_t *line) {
    if (!f || !line) return CUI_LOGVIEW_INVALID;
    if (f->stale) return CUI_LOGVIEW_STALE;
    if (offset > f->size) return CUI_LOGVIEW_RANGE;
    if (offset > f->indexed) return CUI_LOGVIEW_PENDING;
    if (offset == f->indexed) { *line = f->newlines; return CUI_LOGVIEW_OK; }
    size_t block = (size_t)(offset / CUI__LV_BLOCK);
    uint64_t pos = (uint64_t)block * CUI__LV_BLOCK;
    uint64_t result = block ? f->blocks[block - 1].lines : 0;
    while (pos < offset) {
        const unsigned char *p;
        size_t n;
        cui_logview_status status = cui__lv_span(f, pos, &p, &n);
        if (status != CUI_LOGVIEW_OK) return status;
        if ((uint64_t)n > offset - pos) n = (size_t)(offset - pos);
        const unsigned char *cur = p, *end = p + n;
        while (cur < end) {
            const unsigned char *lf = lv_eol_find(cur, (size_t)(end - cur));
            if (!lf) break;
            result++;
            cur = lf + 1;
        }
        pos += n;
    }
    *line = result;
    return CUI_LOGVIEW_OK;
}

/* ============================================================================
 * 二、全文摘要树（纯内存，由 worker 线程驱动）
 * ==========================================================================*/
struct cui_logview_summary {
    cui_logview_summary_stats tree[2048];  /* [1..1023] 内部节点，[1024..2047] 叶子 */
    unsigned char input[65536], prefix[256];
    uint64_t scanned, target, line_start, length, generation;
    unsigned shift, prefix_length;
    bool ready, last_cr;
};

/* 合并两棵子树的**可加**计数（行数/字节数/各级别计数）与最大值（最长行）。
 * 各计数都不超过已扫描字节数 + 1，所以 uint64 绝不会溢出。 */
static cui_logview_summary_stats ls_merge(cui_logview_summary_stats a, const cui_logview_summary_stats *b) {
    a.lines += b->lines; a.bytes += b->bytes;
    if (b->longest > a.longest) a.longest = b->longest;
    for (unsigned i = 0; i < CUI_LOGVIEW_SUMMARY_LEVELS; i++) a.levels[i] += b->levels[i];
    return a;
}

/* 从叶子重建全部内部层：固定 1023 次合并，与原文大小无关。 */
void lv_summary_rebuild(cui_logview_summary *s) {
    for (unsigned i = 1023; i; i--) s->tree[i] = ls_merge(s->tree[i * 2], &s->tree[i * 2 + 1]);
}

/* 覆盖范围翻倍：把 1024 个叶子两两合并到下一层的 512 个槽里，然后清空后半。
 * 从低到高写入不会破坏还没读的源对。 */
static void ls_grow(cui_logview_summary *s, uint64_t target) {
    while (target && ((target - 1) >> s->shift) >= 1024) {
        for (unsigned i = 0; i < 512; i++) s->tree[1024 + i] = ls_merge(s->tree[1024 + 2 * i], &s->tree[1025 + 2 * i]);
        memset(s->tree + 1536, 0, 512 * sizeof *s->tree); s->shift++;
    }
}

/* ASCII 词字符判定：避免把 TERROR / ERROR42 误识别成 ERROR。 */
static bool ls_word(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

/* 在行首 256 字节内找日志级别关键字，取最高级别。
 * 注意：如果某个词正好顶到 256 字节前缀的边界，说明它可能被截断，
 * 此时**不分类**——宁可漏一个，也不要把 ERRORsuffix 报成 ERROR。 */
static unsigned ls_level(const cui_logview_summary *s) {
    static const char *words[] = {"TRACE", "DEBUG", "INFO", "WARN", "WARNING", "ERROR", "ERR", "FATAL", "CRITICAL"};
    static const unsigned levels[] = {1, 2, 3, 4, 4, 5, 5, 6, 6};
    unsigned best = 0;
    for (unsigned i = 0; i < s->prefix_length;) {
        if (!ls_word(s->prefix[i])) { i++; continue; }
        unsigned a = i; while (i < s->prefix_length && ls_word(s->prefix[i])) i++;
        if (i == s->prefix_length && s->length > s->prefix_length) break;
        for (unsigned k = 0; k < sizeof levels / sizeof *levels; k++) {
            size_t n = strlen(words[k]); if (n != i - a) continue;
            bool same = true;
            for (unsigned j = 0; j < n; j++) {
                unsigned char c = s->prefix[a + j];
                if (c >= 'a' && c <= 'z') c -= 32;
                if (c != (unsigned char)words[k][j]) { same = false; break; }
            }
            if (same && levels[k] > best) best = levels[k];
        }
    }
    return best;
}

/* 统计"当前正在累计的这一行"。CRLF 的 CR 不计入行长（与行范围接口一致）。 */
static cui_logview_summary_stats ls_line(const cui_logview_summary *s, bool lf) {
    cui_logview_summary_stats r = {0}; r.lines = 1;
    (void)lf;
    r.bytes = s->length - (s->last_cr && s->length ? 1 : 0);
    r.longest = r.bytes;
    r.levels[ls_level(s)] = 1;
    return r;
}

/* 创建：只分配固定结构，不读文件、不预扫描。shift 从 8 开始
 * （每桶 256 字节），所以小文件也能有足够分辨率。 */
cui_logview_status cui_logview_summary_create(cui_logview_summary **out) {
    if (!out) return CUI_LOGVIEW_INVALID;
    *out = calloc(1, sizeof **out); if (!*out) return CUI_LOGVIEW_NOMEM;
    (*out)->shift = 8;
    return CUI_LOGVIEW_OK;
}

/* 推进一片：只修改叶子，片尾统一重建内部层。
 * 一行归属的桶由**行起始偏移**决定（不是行结束），这样追加时同一行的归属不变。 */
cui_logview_status cui_logview_summary_step(cui_logview_summary *s, cui_logview_file *file, uint64_t target, size_t budget, uint64_t *scanned) {
    if (!s || !file || !scanned) return CUI_LOGVIEW_INVALID;
    *scanned = s->scanned; cui_logview_file_info info;
    cui_logview_status status = cui_logview_file_get_info(file, &info);
    if (status != CUI_LOGVIEW_OK) return status;
    if (target < s->target || target > info.size) return CUI_LOGVIEW_RANGE;
    bool changed = !s->ready || target != s->target;
    ls_grow(s, target); s->target = target; s->ready = true;
    if (budget > sizeof s->input) budget = sizeof s->input;
    if (target - s->scanned < budget) budget = (size_t)(target - s->scanned);
    if (budget) {
        status = cui_logview_file_read(file, s->scanned, s->input, budget);
        if (status != CUI_LOGVIEW_OK) { lv_summary_rebuild(s); return status; }
        for (size_t i = 0; i < budget; i++) {
            unsigned char c = s->input[i];
            /* 只有 LF 提交一行；CR 随尾行保留，跨片追加不会提前计行。 */
            if (c == '\n') {
                unsigned bin = (unsigned)(s->line_start >> s->shift); if (bin > 1023) bin = 1023;
                cui_logview_summary_stats row = ls_line(s, true);
                s->tree[1024 + bin] = ls_merge(s->tree[1024 + bin], &row);
                s->line_start = s->scanned + i + 1; s->length = 0; s->prefix_length = 0; s->last_cr = false;
            } else {
                if (s->prefix_length < sizeof s->prefix) s->prefix[s->prefix_length++] = c;
                s->length++; s->last_cr = c == '\r';
            }
        }
        s->scanned += budget; changed = true;
    }
    if (changed) { lv_summary_rebuild(s); s->generation++; }
    *scanned = s->scanned;
    return s->scanned == s->target ? CUI_LOGVIEW_OK : CUI_LOGVIEW_PENDING;
}

/* 取快照：选一个"不超过 resolution 的整层"，复制出去。
 * EOF 处的未结束尾行只是**叠加到输出**，不写回树——否则下次追加会重复计行。 */
cui_logview_status cui_logview_summary_snapshot_get(const cui_logview_summary *s, unsigned resolution, cui_logview_summary_snapshot *out) {
    if (!s || !out || !resolution || resolution > CUI_LOGVIEW_SUMMARY_BUCKETS) return CUI_LOGVIEW_INVALID;
    memset(out, 0, sizeof *out); out->memory_bytes = sizeof *s;
    out->generation = s->generation; out->scanned = s->scanned; out->target = s->target;
    out->ready = s->ready; out->complete = s->ready && s->scanned == s->target; out->base_shift = s->shift;
    if (!s->ready) return CUI_LOGVIEW_PENDING;
    unsigned count = s->target ? (unsigned)((s->target - 1) >> s->shift) + 1 : 1, level = 0;
    while (count > resolution) { count = (count + 1) / 2; level++; }
    out->count = count; out->level = level; unsigned shift = s->shift + level;
    for (unsigned i = 0; i < count; i++) {
        cui_logview_summary_bucket *b = &out->buckets[i];
        b->start = shift < 64 ? (uint64_t)i << shift : 0;
        uint64_t left = s->target - b->start;
        b->end = shift < 64 && left > (UINT64_C(1) << shift) ? b->start + (UINT64_C(1) << shift) : s->target;
        b->stats = s->tree[(1024 >> level) + i];
    }
    if (out->complete) {
        unsigned bin = shift < 64 ? (unsigned)(s->line_start >> shift) : 0;
        if (bin >= count) bin = count - 1;
        cui_logview_summary_stats tail = ls_line(s, false);
        out->buckets[bin].stats = ls_merge(out->buckets[bin].stats, &tail);
    }
    return CUI_LOGVIEW_OK;
}

/* 没有借用快照或外部资源，释放即结束。 */
void cui_logview_summary_destroy(cui_logview_summary *s) { free(s); }

/* ============================================================================
 * 三、异步文件所有者（worker）
 * ==========================================================================*/
#if CUI__LV_NATIVE

typedef struct {
    cui_logview_request request;
    cui_logview_progress progress;
    unsigned char *payload;   /* 输入副本 / 输出缓冲，take 后所有权转移 */
    size_t charge;            /* 本任务占用的字节预算 */
    uint64_t base;            /* INDEX 首次派发时的索引前沿 */
    bool used, cancel, begun;
} cui__lv_task;

struct cui_logview_worker {
    cui__lv_mutex mutex;
    cui__lv_cond wake;
    cui__lv_thread thread;
    cui__lv_task *tasks;
    size_t capacity, payload_budget, payload_bytes, retained, unfinished, slice;
    uint64_t next_id;
    bool accepting, stopped;
    /* 以下字段只有 worker 线程自己访问（打开的文件与摘要树）。 */
    cui_logview_file *file;
    cui_logview_summary *summary;
    cui_logview_file_opts file_opts;
    bool create, opened;
    cui_logview_status open_status;
};

/* 在固定槽数组里按 ID 线性查找。调用者必须持锁。
 * 64 个槽的线性查找比哈希表更快，也没有额外内存。 */
static cui__lv_task *cui__lv_find(cui_logview_worker *w, uint64_t id) {
    for (size_t i = 0; i < w->capacity; i++)
        if (w->tasks[i].used && w->tasks[i].progress.id == id) return &w->tasks[i];
    return NULL;
}

/* 等待某个任务完成（最多 2 ms）。为什么用超时而不是无限等：
 * 排版线程在等 IO 的同时还要定期检查"世代是否已过期"，2 ms 的量化延迟
 * 换来的是滚动时的即时取消响应。谓词检查与等待在同一把锁内，不会丢唤醒。 */
void lv_worker_wait(cui_logview_worker *w, uint64_t id) {
    if (!w) return;
    cui__lv_lock(&w->mutex);
    cui__lv_task *task = cui__lv_find(w, id);
    if (task && task->progress.state != CUI_LOGVIEW_TASK_DONE) {
#ifdef _WIN32
        SleepConditionVariableCS(&w->wake, &w->mutex, 2);
#else
        struct timespec until; clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 2000000;
        if (until.tv_nsec >= 1000000000) { until.tv_sec++; until.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&w->wake, &w->mutex, &until);
#endif
    }
    cui__lv_unlock(&w->mutex);
}

/* 背压等待：槽满或字节预算不足时短暂等待，调用前后都要重新检查取消。 */
void lv_worker_wait_capacity(cui_logview_worker *w, size_t length) {
    if (!w) return;
    cui__lv_lock(&w->mutex);
    if (w->accepting && (w->retained == w->capacity || length > w->payload_budget - w->payload_bytes)) {
#ifdef _WIN32
        SleepConditionVariableCS(&w->wake, &w->mutex, 2);
#else
        struct timespec until; clock_gettime(CLOCK_REALTIME, &until); until.tv_nsec += 2000000;
        if (until.tv_nsec >= 1000000000) { until.tv_sec++; until.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&w->wake, &w->mutex, &until);
#endif
    }
    cui__lv_unlock(&w->mutex);
}

/* 执行一片任务。只在 worker 线程、锁外、对**局部副本**执行；
 * 执行完把 progress 一次性写回共享槽（单次拷贝，没有数据竞争）。 */
static bool cui__lv_step(cui_logview_worker *w, cui__lv_task *t) {
    cui_logview_progress *p = &t->progress;
    cui_logview_status s = CUI_LOGVIEW_OK;
    bool done = true;
    if (t->cancel) {
        s = CUI_LOGVIEW_CANCELLED;
        if (p->kind == CUI_LOGVIEW_TASK_OPEN) { w->opened = true; w->open_status = s; }
    } else if (p->kind == CUI_LOGVIEW_TASK_OPEN) {
        /* OPEN 一定最先执行：它就是第 1 号任务，别的东西都在它后面排队。 */
        s = w->create ? cui_logview_file_create((const char *)t->payload, &w->file_opts, &w->file)
                      : cui_logview_file_open((const char *)t->payload, &w->file_opts, &w->file);
        w->opened = true;
        w->open_status = s;
    } else if (w->open_status != CUI_LOGVIEW_OK) {
        /* 打开失败后所有任务立刻同步失败，不再尝试读盘。 */
        s = w->open_status;
    } else {
        size_t n = 0;
        if (p->kind == CUI_LOGVIEW_TASK_READ || p->kind == CUI_LOGVIEW_TASK_APPEND) {
            n = t->request.length - (size_t)p->completed;
            if (n > w->slice) n = w->slice;
        }
        switch (p->kind) {
        case CUI_LOGVIEW_TASK_APPEND: {
            size_t written = 0;
            /* 即使 0 字节也要走一遍，以保证只读/错误语义一致。 */
            s = cui_logview_file_append(w->file, t->payload ? t->payload + (size_t)p->completed : NULL, n, &written);
            p->completed += written;
            done = s != CUI_LOGVIEW_OK || p->completed == p->total;
            break;
        }
        case CUI_LOGVIEW_TASK_READ: {
            /* 首次派发时先整体校验范围，避免"读到一半才发现越界"。 */
            if (!t->begun) {
                cui_logview_file_info info;
                s = cui_logview_file_get_info(w->file, &info);
                if (s == CUI_LOGVIEW_OK && (t->request.position > info.size ||
                    (uint64_t)t->request.length > info.size - t->request.position)) s = CUI_LOGVIEW_RANGE;
            }
            if (s == CUI_LOGVIEW_OK) {
                s = cui_logview_file_read(w->file, t->request.position + p->completed,
                        t->payload ? t->payload + (size_t)p->completed : NULL, n);
                if (s == CUI_LOGVIEW_OK) p->completed += n;
            }
            done = s != CUI_LOGVIEW_OK || p->completed == p->total;
            break;
        }
        case CUI_LOGVIEW_TASK_INDEX: {
            cui_logview_file_info info;
            s = cui_logview_file_get_info(w->file, &info);
            if (s != CUI_LOGVIEW_OK) break;
            /* 目标长度在**首次派发**时固定，不是提交时：提交后文件还可能变长。 */
            if (!t->begun) {
                t->base = info.indexed_bytes;
                p->total = info.size - t->base;
                p->total_known = true;
            }
            uint64_t target = t->base + p->total;
            uint64_t remaining = info.indexed_bytes < target ? target - info.indexed_bytes : 0;
            if (remaining) {
                s = cui_logview_file_index(w->file, remaining < w->slice ? remaining : w->slice);
                if (s == CUI_LOGVIEW_PENDING) s = CUI_LOGVIEW_OK; /* 分片未完成不算错误 */
            }
            cui_logview_file_info after;
            cui_logview_status gs = cui_logview_file_get_info(w->file, &after);
            if (gs == CUI_LOGVIEW_OK) {
                p->completed = after.indexed_bytes - t->base;
                if (p->completed > p->total) p->completed = p->total;
            } else if (s == CUI_LOGVIEW_OK) s = gs;
            done = s != CUI_LOGVIEW_OK || p->completed == p->total;
            break;
        }
        case CUI_LOGVIEW_TASK_REFRESH: s = cui_logview_file_refresh(w->file); break;
        case CUI_LOGVIEW_TASK_FLUSH:   s = cui_logview_file_flush(w->file); break;
        case CUI_LOGVIEW_TASK_LINE_RANGE:
            s = cui_logview_file_line_range(w->file, t->request.position, &p->start, &p->end); break;
        case CUI_LOGVIEW_TASK_LINE_AT:
            s = cui_logview_file_line_at(w->file, t->request.position, &p->line); break;
        case CUI_LOGVIEW_TASK_SUMMARY_SCAN: {
            cui_logview_file_info info;
            if (!t->begun) {
                s = cui_logview_file_get_info(w->file, &info); if (s != CUI_LOGVIEW_OK) break;
                p->total = info.size; p->total_known = true;
                if (!w->summary) s = cui_logview_summary_create(&w->summary);
            }
            if (s == CUI_LOGVIEW_OK) {
                s = cui_logview_summary_step(w->summary, w->file, p->total, w->slice, &p->completed);
                done = s != CUI_LOGVIEW_PENDING;
            }
            break;
        }
        case CUI_LOGVIEW_TASK_SUMMARY_GET:
            s = w->summary ? cui_logview_summary_snapshot_get(w->summary, (unsigned)t->request.position,
                (cui_logview_summary_snapshot *)t->payload) : CUI_LOGVIEW_PENDING;
            if (s == CUI_LOGVIEW_OK) p->completed = p->total;
            break;
        default: s = CUI_LOGVIEW_INVALID; break;
        }
    }
    t->begun = true;
    p->file_info_valid = w->file && cui_logview_file_get_info(w->file, &p->file) == CUI_LOGVIEW_OK;
    p->state = done ? CUI_LOGVIEW_TASK_DONE : CUI_LOGVIEW_TASK_RUNNING;
    p->status = done ? s : CUI_LOGVIEW_PENDING;
    return done;
}

/* 摘要扫描必须按 ID 串行：两个扫描任务的 frontier 交错推进会算错。 */
static bool cui__lv_summary_task(cui_logview_task_kind kind) {
    return kind == CUI_LOGVIEW_TASK_SUMMARY_SCAN;
}

/* worker 线程主循环。
 *
 * 选任务的逻辑值得单独解释：
 *   1) 每轮在槽表里找出"最老的普通任务 / 最老的索引任务 / 最老的摘要任务"。
 *   2) 优先普通任务；但连续执行 8 个普通任务后，让后台跑一片（防饥饿）。
 *   3) INDEX 之上再压 SUMMARY：连续 8 片索引后必须给摘要一片。
 *   4) 一旦选中 INDEX 或 SUMMARY，执行一片就重新选（分片让位）。
 *   5) 普通任务如果没做完（READ/APPEND 分片），保持 active 继续做，
 *      保证同一个任务的所有分片连续执行。 */
static CUI__LV_THREAD_RETURN cui__lv_run(void *arg) {
    cui_logview_worker *w = (cui_logview_worker *)arg;
    cui__lv_task *active = NULL;
    unsigned foreground = 0, indexing = 0;
    cui__lv_lock(&w->mutex);
    for (;;) {
        if (!active) {
            cui__lv_task *normal = NULL, *index = NULL, *summary = NULL;
            for (size_t i = 0; i < w->capacity; i++) {
                cui__lv_task *t = &w->tasks[i];
                if (!t->used || t->progress.state == CUI_LOGVIEW_TASK_DONE) continue;
                cui__lv_task **candidate = cui__lv_summary_task(t->progress.kind) ? &summary :
                    t->progress.kind == CUI_LOGVIEW_TASK_INDEX ? &index : &normal;
                if (!*candidate || t->progress.id < (*candidate)->progress.id) *candidate = t;
            }
            /* 三档调度：普通任务 FIFO 优先；后台在 8 个普通任务后强制插一片；
             * INDEX 优先于 SUMMARY，每 8 片索引分给摘要 1 片。 */
            cui__lv_task *background = summary && (!index || indexing >= 8) ? summary : index;
            active = background && w->opened && (!normal || foreground >= 8) ? background : normal;
            if (!active) active = background;
        }
        if (!active) {
            if (!w->accepting) break;      /* 停止接收且已排空 → 退出线程 */
            cui__lv_wait(&w->wake, &w->mutex);
            continue;
        }
        active->progress.state = CUI_LOGVIEW_TASK_RUNNING;
        cui__lv_task local = *active;      /* 锁外只操作副本 */
        cui__lv_unlock(&w->mutex);
        bool done = cui__lv_step(w, &local);
        cui__lv_lock(&w->mutex);
        active->progress = local.progress;
        active->begun = local.begun;
        active->base = local.base;
        /* 不要覆盖 active->cancel：生产者可能在系统调用期间置过它，
         * 下一片开始前必须还能看到。 */
        if (done) {
            w->unfinished--;
            cui__lv_signal(&w->wake); /* 让等待结果的读者不必等下一个定时器节拍 */
            /* READ / SUMMARY_GET 的输出缓冲要留给 take，不能在这里释放。 */
            if (active->progress.kind != CUI_LOGVIEW_TASK_READ && active->progress.kind != CUI_LOGVIEW_TASK_SUMMARY_GET) {
                free(active->payload); active->payload = NULL;
                w->payload_bytes -= active->charge; active->charge = 0;
            }
        }
        if (active->progress.kind == CUI_LOGVIEW_TASK_INDEX || cui__lv_summary_task(active->progress.kind)) {
            /* 后台任务每次只做一片，然后重新评估优先级。 */
            if (cui__lv_summary_task(active->progress.kind)) indexing = 0;
            else if (indexing < 8) indexing++;
            foreground = 0;
            active = NULL;
        } else if (done) {
            if (foreground < 8) foreground++;
            active = NULL;
        }
    }
    cui__lv_unlock(&w->mutex);
    /* 线程退出时由它自己关闭文件（唯一所有者）。 */
    cui_logview_summary_destroy(w->summary);
    cui_logview_file_close(w->file);
    w->file = NULL;
    cui__lv_lock(&w->mutex);
    w->stopped = true;
    cui__lv_unlock(&w->mutex);
    return 0;
}

/* 启动：分配槽表 → 把路径复制进 0 号槽作为 OPEN 任务 → 建线程。
 * 注意路径长度受 payload 预算约束（避免病态长路径吃满内存）。 */
cui_logview_status cui_logview_worker_start(const char *path, bool create,
    const cui_logview_file_opts *file_opts, const cui_logview_worker_opts *opts,
    cui_logview_worker **out, uint64_t *open_id) {
    if (out) *out = NULL;
    if (open_id) *open_id = 0;
    if (!out || !open_id || !path || !*path) return CUI_LOGVIEW_INVALID;
    size_t cap = opts && opts->task_capacity ? opts->task_capacity : 64;
    size_t budget = opts && opts->payload_budget ? opts->payload_budget : 8 * 1024 * 1024;
    size_t slice = opts && opts->slice_bytes ? opts->slice_bytes : 256 * 1024;
    if (cap > 4096 || slice > 1024 * 1024) return CUI_LOGVIEW_INVALID;
    size_t path_len = 0;
    while (path_len < budget && path[path_len]) path_len++;
    if (path_len == budget) return CUI_LOGVIEW_LIMIT;
    cui_logview_worker *w = (cui_logview_worker *)calloc(1, sizeof *w);
    if (!w) return CUI_LOGVIEW_NOMEM;
    w->tasks = (cui__lv_task *)calloc(cap, sizeof *w->tasks);
    if (!w->tasks) { free(w); return CUI_LOGVIEW_NOMEM; }
    w->tasks[0].payload = (unsigned char *)malloc(path_len + 1);
    if (!w->tasks[0].payload) { free(w->tasks); free(w); return CUI_LOGVIEW_NOMEM; }
    memcpy(w->tasks[0].payload, path, path_len + 1);
    if (cui__lv_mutex_init(&w->mutex)) goto failed_mutex;
    if (cui__lv_cond_init(&w->wake)) goto failed_cond;
    w->capacity = cap; w->payload_budget = budget; w->slice = slice;
    w->payload_bytes = path_len + 1;
    w->retained = w->unfinished = 1;
    w->next_id = 2; w->accepting = true; w->create = create;
    if (file_opts) w->file_opts = *file_opts;
    w->tasks[0].used = true;
    w->tasks[0].charge = path_len + 1;
    w->tasks[0].progress.id = 1;
    w->tasks[0].progress.kind = CUI_LOGVIEW_TASK_OPEN;
    w->tasks[0].progress.status = CUI_LOGVIEW_PENDING;
    if (cui__lv_thread_start(&w->thread, cui__lv_run, w)) goto failed_thread;
    *out = w; *open_id = 1;
    return CUI_LOGVIEW_OK;
failed_thread:
    cui__lv_cond_destroy(&w->wake);
failed_cond:
    cui__lv_mutex_destroy(&w->mutex);
failed_mutex:
    free(w->tasks[0].payload); free(w->tasks); free(w);
    return CUI_LOGVIEW_IO;
}

/* 提交任务：先查队列与字节预算，再复制输入、分配 ID、唤醒线程。
 * APPEND 的输入必须复制（调用方返回后立刻可以释放/复用缓冲）。 */
cui_logview_status cui_logview_worker_submit(cui_logview_worker *w,
    const cui_logview_request *r, uint64_t *id) {
    if (id) *id = 0;
    if (!w || !r || !id || r->kind <= CUI_LOGVIEW_TASK_OPEN || r->kind > CUI_LOGVIEW_TASK_SUMMARY_GET)
        return CUI_LOGVIEW_INVALID;
    bool bytes = r->kind == CUI_LOGVIEW_TASK_READ || r->kind == CUI_LOGVIEW_TASK_APPEND || r->kind == CUI_LOGVIEW_TASK_SUMMARY_GET;
    if (r->kind == CUI_LOGVIEW_TASK_SUMMARY_GET &&
        (r->length != sizeof(cui_logview_summary_snapshot) || r->position < 1 || r->position > 256)) return CUI_LOGVIEW_INVALID;
    if ((!bytes && r->length) || (r->kind == CUI_LOGVIEW_TASK_APPEND && r->length && !r->data))
        return CUI_LOGVIEW_INVALID;
    cui__lv_lock(&w->mutex);
    cui_logview_status status = CUI_LOGVIEW_OK;
    if (!w->accepting) status = CUI_LOGVIEW_CLOSED;
    else if (r->length > w->payload_budget || !w->next_id) status = CUI_LOGVIEW_LIMIT;
    else if (w->retained == w->capacity || r->length > w->payload_budget - w->payload_bytes)
        status = CUI_LOGVIEW_WOULD_BLOCK;
    if (status != CUI_LOGVIEW_OK) { cui__lv_unlock(&w->mutex); return status; }
    unsigned char *payload = r->length ? (unsigned char *)malloc(r->length) : NULL;
    if (r->length && !payload) { cui__lv_unlock(&w->mutex); return CUI_LOGVIEW_NOMEM; }
    if ((r->kind == CUI_LOGVIEW_TASK_APPEND) && r->length) memcpy(payload, r->data, r->length);
    cui__lv_task *t = NULL;
    for (size_t i = 0; i < w->capacity; i++) if (!w->tasks[i].used) { t = &w->tasks[i]; break; }
    memset(t, 0, sizeof *t);
    t->used = true; t->request = *r;
    t->request.data = NULL; /* 绝不保留生产者的裸指针 */
    t->payload = payload; t->charge = r->length;
    t->progress.id = w->next_id++;
    t->progress.generation = r->generation;
    t->progress.kind = r->kind;
    t->progress.status = CUI_LOGVIEW_PENDING;
    t->progress.total = bytes ? r->length : 0;
    t->progress.total_known = bytes;
    *id = t->progress.id;
    w->payload_bytes += t->charge; w->retained++; w->unfinished++;
    cui__lv_signal(&w->wake);
    cui__lv_unlock(&w->mutex);
    return CUI_LOGVIEW_OK;
}

/* 请求协作式取消。不回滚已写入的数据，也不打断正在进行的系统调用。 */
cui_logview_status cui_logview_worker_cancel(cui_logview_worker *w, uint64_t id) {
    if (!w) return CUI_LOGVIEW_INVALID;
    cui__lv_lock(&w->mutex);
    cui__lv_task *t = cui__lv_find(w, id);
    cui_logview_status s = !t ? CUI_LOGVIEW_NOT_FOUND :
        t->progress.state == CUI_LOGVIEW_TASK_DONE ? CUI_LOGVIEW_FINISHED : CUI_LOGVIEW_OK;
    if (s == CUI_LOGVIEW_OK) { t->cancel = true; cui__lv_signal(&w->wake); }
    cui__lv_unlock(&w->mutex);
    return s;
}

/* 持锁复制完整进度快照，不返回可变内部指针。 */
cui_logview_status cui_logview_worker_progress(cui_logview_worker *w, uint64_t id, cui_logview_progress *out) {
    if (!w || !out) return CUI_LOGVIEW_INVALID;
    cui__lv_lock(&w->mutex);
    cui__lv_task *t = cui__lv_find(w, id);
    if (t) *out = t->progress;
    cui__lv_unlock(&w->mutex);
    return t ? CUI_LOGVIEW_OK : CUI_LOGVIEW_NOT_FOUND;
}

/* 队列占用与停止状态，供 UI 决定是否继续派发。 */
cui_logview_status cui_logview_worker_get_info(cui_logview_worker *w, cui_logview_worker_info *out) {
    if (!w || !out) return CUI_LOGVIEW_INVALID;
    cui__lv_lock(&w->mutex);
    out->retained_tasks = w->retained; out->unfinished_tasks = w->unfinished;
    out->payload_bytes = w->payload_bytes; out->accepting = w->accepting; out->stopped = w->stopped;
    cui__lv_unlock(&w->mutex);
    return CUI_LOGVIEW_OK;
}

/* 取走终态结果：把 payload 所有权交给调用方，归还槽与字节预算，
 * 然后立刻唤醒背压等待者。 */
cui_logview_status cui_logview_worker_take(cui_logview_worker *w, uint64_t id, cui_logview_result *out) {
    if (!w || !out) return CUI_LOGVIEW_INVALID;
    cui__lv_lock(&w->mutex);
    cui__lv_task *t = cui__lv_find(w, id);
    cui_logview_status s = !t ? CUI_LOGVIEW_NOT_FOUND :
        t->progress.state != CUI_LOGVIEW_TASK_DONE ? CUI_LOGVIEW_PENDING : CUI_LOGVIEW_OK;
    if (s == CUI_LOGVIEW_OK) {
        memset(out, 0, sizeof *out);
        out->progress = t->progress;
        out->data = t->payload;
        if (t->progress.kind == CUI_LOGVIEW_TASK_READ || t->progress.kind == CUI_LOGVIEW_TASK_SUMMARY_GET)
            out->data_size = (size_t)t->progress.completed;
        w->payload_bytes -= t->charge; w->retained--;
        memset(t, 0, sizeof *t);
        cui__lv_signal(&w->wake); /* 归还了槽/字节预算，立即通知背压等待者 */
    }
    cui__lv_unlock(&w->mutex);
    return s;
}

/* 释放结果缓冲并清零，防止重复释放。 */
void cui_logview_result_dispose(cui_logview_result *result) {
    if (!result) return;
    free(result->data);
    memset(result, 0, sizeof *result);
}

/* 停止接收新任务；可选择排空或直接取消。本调用不等待线程（destroy 才 join）。 */
cui_logview_status cui_logview_worker_stop(cui_logview_worker *w, bool cancel) {
    if (!w) return CUI_LOGVIEW_INVALID;
    cui__lv_lock(&w->mutex);
    w->accepting = false;
    if (cancel) for (size_t i = 0; i < w->capacity; i++) {
        if (w->tasks[i].used && w->tasks[i].progress.state != CUI_LOGVIEW_TASK_DONE) w->tasks[i].cancel = true;
    }
    cui__lv_signal(&w->wake);
    cui__lv_unlock(&w->mutex);
    return CUI_LOGVIEW_OK;
}

/* 取消 + join + 释放。调用前必须保证没有并发 API 调用。
 * 未 take 的 READ 缓冲在这里被 free。 */
void cui_logview_worker_destroy(cui_logview_worker *w) {
    if (!w) return;
    cui_logview_worker_stop(w, true);
    cui__lv_join(w->thread);
    for (size_t i = 0; i < w->capacity; i++) free(w->tasks[i].payload);
    free(w->tasks);
    cui__lv_cond_destroy(&w->wake);
    cui__lv_mutex_destroy(&w->mutex);
    free(w);
}

#else /* 无原生线程/文件系统：保持 API 可链接，全部返回 UNSUPPORTED。 */

/* 没有后台时没有可等待的任务。 */
void lv_worker_wait(cui_logview_worker *w, uint64_t id) { (void)w; (void)id; }
void lv_worker_wait_capacity(cui_logview_worker *w, size_t length) { (void)w; (void)length; }
cui_logview_status cui_logview_worker_start(const char *p, bool c, const cui_logview_file_opts *f,
    const cui_logview_worker_opts *o, cui_logview_worker **out, uint64_t *id) {
    (void)p; (void)c; (void)f; (void)o;
    if (out) *out = NULL;
    if (id) *id = 0;
    return CUI_LOGVIEW_UNSUPPORTED;
}
cui_logview_status cui_logview_worker_submit(cui_logview_worker *w, const cui_logview_request *r, uint64_t *id) {
    (void)w; (void)r; if (id) *id = 0; return CUI_LOGVIEW_UNSUPPORTED;
}
cui_logview_status cui_logview_worker_cancel(cui_logview_worker *w, uint64_t id) {
    (void)w; (void)id; return CUI_LOGVIEW_UNSUPPORTED;
}
cui_logview_status cui_logview_worker_progress(cui_logview_worker *w, uint64_t id, cui_logview_progress *o) {
    (void)w; (void)id; (void)o; return CUI_LOGVIEW_UNSUPPORTED;
}
cui_logview_status cui_logview_worker_get_info(cui_logview_worker *w, cui_logview_worker_info *o) {
    (void)w; (void)o; return CUI_LOGVIEW_UNSUPPORTED;
}
cui_logview_status cui_logview_worker_take(cui_logview_worker *w, uint64_t id, cui_logview_result *o) {
    (void)w; (void)id; (void)o; return CUI_LOGVIEW_UNSUPPORTED;
}
void cui_logview_result_dispose(cui_logview_result *r) { if (r) { free(r->data); memset(r, 0, sizeof *r); } }
cui_logview_status cui_logview_worker_stop(cui_logview_worker *w, bool cancel) {
    (void)w; (void)cancel; return CUI_LOGVIEW_UNSUPPORTED;
}
void cui_logview_worker_destroy(cui_logview_worker *w) { (void)w; }

#endif
