/* ============================================================================
 *  cui_logview.h  —  CUI 日志查看器组件（本组件唯一的核心头文件）
 * ----------------------------------------------------------------------------
 *  一、这个组件是什么
 * ----------------------------------------------------------------------------
 *  一个"文件即文档"的大日志查看器：正文永远留在磁盘上，内存里只有
 *    · 一块 16 MiB 的文件映射窗口（mmap / MapViewOfFile）
 *    · 一份 16 MiB 上限的行目录（每 1 MiB 一个块，记录该块末尾的行号）
 *    · 一份有界的"排版快照"（默认 1024 显示行 / 128 K 字素）
 *    · 若干固定尺寸的索引（搜索结果分页索引、词法样式缓存、概览桶）
 *  因此可以打开几个 GB 的串口日志、边写边看、拖动滚动条任意跳转，
 *  而 UI 线程一帧的耗时与文件大小无关。
 *
 *  二、线程模型（这是理解本组件的第一关键）
 * ----------------------------------------------------------------------------
 *      UI 线程                     排版线程                搜索线程       文件线程
 *   ┌──────────────────┐      ┌────────────────┐      ┌────────────┐  ┌──────────┐
 *   │ draw()           │      │ lv_layout_main │      │ ls_main    │  │ worker   │
 *   │  · 消费完成结果   │      │  · 读文件片段   │      │  · PCRE2   │  │ 唯一持有  │
 *   │  · 交换排版快照   │◄────►│  · 字素/折行    │      │  · KMP     │  │ 文件句柄  │
 *   │  · 绘制          │ 快照 │  · 发布世代     │      │  · 分页索引 │  │ 串行执行  │
 *   │  · 处理鼠标键盘   │      └────────────────┘      └────────────┘  └──────────┘
 *   └──────────────────┘              │                     │              ▲
 *            │                        └────── READ ─────────┴──────────────┘
 *            └──────────────── 提交任务（异步、有背压）─────────────────────┘
 *
 *    · 文件只有一个所有者：cui_logview_worker。其它线程**只允许**通过
 *      submit/take 提交异步任务，绝不直接读文件、绝不持有映射指针。
 *    · 排版线程与 UI 线程**不共享可变状态**，只通过互斥锁交换"完整快照"。
 *      UI 拿到快照后独占，后台不再触碰其内存，所以绘制期间无需持锁。
 *    · UI 线程每一帧只做 O(可见行) 的工作；任何可能慢的操作（读、正则、
 *      折行、词法）全部在后台。
 *
 *  三、文件划分（本组件共 6 个 .c + 1 个头文件）
 * ----------------------------------------------------------------------------
 *    cui_logview_store.c   数据层：文件映射/行目录 + 异步任务队列 + 全文摘要
 *    cui_logview_scan.c    扫描层：多规则搜索(PCRE2/KMP) + 词法引擎 + SGR
 *                          + OKLab 主题色换算
 *    cui_logview_layout.c  排版层：UTF-8 字素簇切分、字节↔行号换算、
 *                          按宽度折行、控制字符标签度量、快照发布
 *    cui_logview_view.c    视图层：状态机、快照交换、正文绘制、鼠标键盘、
 *                          主题/样式/SGR 解析、选词、同词高亮、滚动条
 *    cui_logview_find.c    交互层：浮层搜索栏（多条件 chips/历史/选项）
 *                          + 全宽结果面板（Peek）
 *    cui_logview_note.c    备注层：区间树备注 + 350ms 去抖悬停提示
 *
 *  四、与 CUI 的边界（哪些用公开 API，哪些必须用内部接口）
 * ----------------------------------------------------------------------------
 *  能用公开 API 的一律用公开 API：
 *    · 画布与输入      cui_canvas_ex(..., .focusable/.component_input)
 *    · 键盘归属判定    cui_component_has_input()   ← 内含模态/浮层遮挡判定
 *    · 请求焦点        cui_request_component_focus()
 *    · 滚轮            cui_wheel_region() / cui_wheel_take()
 *    · 帧内存          cui_frame_alloc()
 *    · 文本度量/绘制   cui_measure_text() / cui_draw_text()
 *    · 字体            cui_font_load_system()（Consolas + NSimSun 回退）
 *    · 图标            CUI_FONT_ICONS + CUI_CODICON_*（宿主已内置 codicon）
 *    · 剪贴板          cui_set_clipboard_text()
 *    · 提示/通知       cui_tooltip() / cui_toast()
 *  确实没有公开替代、且必须精确控制像素的少数几处，才用 cui_internal.h：
 *    · cui__text_field   需要在输入框内嵌 Aa / ab / .* 三个开关与内联 chips
 *    · cui__float_begin/end + cui__absolute   浮层按窗口坐标自由摆放
 *    · cui__popup_begin/end/set/get           搜索历史下拉（带 z 序）
 *    · cui__state_entry  给浮层指定一个"虚拟锚点矩形"
 *    · cui__draw_triangles  Peek 面板上方的小三角
 *    · cui__font_ascent / cui__fs / cui__font_editor_metrics
 *    · ui->mpressed[]    需要"本帧刚按下"语义（公开 API 只在松开时给 clicked）
 *
 *  五、坐标系与单位
 * ----------------------------------------------------------------------------
 *    · 所有对外位置都是"原文字节偏移"（uint64_t），不是行号也不是像素。
 *      理由：行号会随追加而变，像素会随字号/折行而变，字节永不变。
 *    · 所有对内几何都是 DIP（与 CUI 一致），需要物理像素时乘/除 cui_dpi_scale。
 *    · 逻辑行只由 LF 分隔；CR 保留原始字节但不额外分行；行末一个 CR 不计入
 *      行范围（与编辑器一致，方便复制出干净的文本）。
 *
 *  六、内存预算（默认值，均可在 desc/opts 中下调）
 * ----------------------------------------------------------------------------
 *    行目录     16 MiB   → 1 MiB/块 → 最多 16 M 块 → 约 16 TB 文件仍可索引
 *    映射窗口   16 MiB   → 一次只映射光标附近，跳转时换窗
 *    排版快照   ≤1024 行 / 131072 字素，每行 cells 独立 realloc
 *    搜索索引   无上限（可设 memory_limit）→ 每 128 条压缩成一页
 *    词法缓存   2 MiB / 16 块 / 256 检查点
 *    备注       4096 条 / 单条 4 KiB / 合计 1 MiB
 *    概览       固定 1024 桶 × 3 轨道，一次构建 48 KiB 临时树
 *
 *  七、生命周期（严格顺序，违反会崩）
 * ----------------------------------------------------------------------------
 *    create ──► draw(每帧一次) ──► append/reveal/scroll/select/copy ...
 *       │                                    │
 *       └────────────── destroy ◄────────────┘
 *    · create 在 UI 线程执行（只做字体加载与线程创建，不读正文）
 *    · draw 同一 view 每帧只能调用一次，且必须在 cui_end_frame 之前
 *    · destroy 必须在"本帧绘制完成之后"，且之后不得再有其它 API 调用
 *    · 销毁顺序由组件内部保证：排版 → 搜索 → 词法 → 文件 worker
 *
 *  八、宿主只需要看的接口（其余是进阶/测试用）
 * ----------------------------------------------------------------------------
 *    cui_logview_view_create / _draw / _append / _reveal / _scroll /
 *    _select / _copy / _get_state / _destroy
 *    cui_logview_view_search_set / _remove / _next / _open / _state
 *    cui_logview_view_set_theme / _set_style / _set_painter
 *
 *  编译：本文件是唯一头文件。组件自身的 .c 定义 CUI_LOGVIEW_BUILD 后可以看到
 *  内部结构与内部原型；宿主只包含本文件时看不到任何私有类型。
 * ==========================================================================*/
#ifndef CUI_LOGVIEW_H
#define CUI_LOGVIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 视图层需要 CUI 的上下文/颜色/矩形/按键等基础类型。 */
#include <cui/cui.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------------
 * §0  导出宏
 * --------------------------------------------------------------------------
 * 静态链接（本工程的默认方式）时两个宏都为空。做 DLL 时定义
 * CUI_LOGVIEW_SHARED；编译组件自身时再定义 CUI_LOGVIEW_BUILDING。
 * -------------------------------------------------------------------------*/
#ifndef CUI_LOGVIEW_API
# if defined(_WIN32) && defined(CUI_LOGVIEW_SHARED)
#  if defined(CUI_LOGVIEW_BUILDING)
#   define CUI_LOGVIEW_API __declspec(dllexport)
#  else
#   define CUI_LOGVIEW_API __declspec(dllimport)
#  endif
# elif defined(__GNUC__) && defined(CUI_LOGVIEW_SHARED)
#  define CUI_LOGVIEW_API __attribute__((visibility("default")))
# else
#  define CUI_LOGVIEW_API
# endif
#endif

/* 可选：滚动条左侧的"扫描进度"细条。默认关闭——串口工具里它意义不大，
 * 而且会占用 2 个物理像素。打开时组件与调用方必须使用一致的宏值。 */
#ifndef CUI_LOGVIEW_SCROLL_PROGRESS
#define CUI_LOGVIEW_SCROLL_PROGRESS 0
#endif

/* 搜索规则条数上限。改动它必须同时重编译组件与调用方（结构体里有定长数组）。 */
#ifndef CUI_LOGVIEW_SEARCH_RULES
#define CUI_LOGVIEW_SEARCH_RULES 36
#endif

/* 单条查询文本上限（含结尾 NUL，所以有效 1023 字节）。 */
#define CUI_LOGVIEW_SEARCH_QUERY 1024

/* 视图句柄前置声明：主题/样式/搜索等接口都直接接收它。 */
typedef struct cui_logview_view cui_logview_view;

/* ============================================================================
 * §1  状态码
 * ----------------------------------------------------------------------------
 *  统一用一套状态码描述"文件/任务/搜索/词法/备注"的结果，避免调用方在多个
 *  枚举之间来回转换。约定：
 *    OK        成功
 *    PENDING   异步进行中 / 索引尚未覆盖到（**不是错误**）
 *    INVALID   参数非法（调用方 bug）
 *    IO        系统调用失败
 *    NOMEM     内存分配失败
 *    READ_ONLY 目标文件不可写
 *    RANGE     字节范围越界或逻辑上无效
 *    LIMIT     触碰预算/上限（结果被明确截断，绝不静默省略）
 *    STALE     文件被外部截断，或异步回复已过期
 *    UNSUPPORTED  该平台/该配置不支持
 *    WOULD_BLOCK  背压：队列满或字节预算不足，稍后重试
 *    CANCELLED 协作式取消（已写入的数据不回滚）
 *    CLOSED    对象已停止接收新任务
 *    NOT_FOUND 任务/规则/备注 ID 不存在
 *    FINISHED  任务已完成（取消失败时用来区分"没找到"和"已完成"）
 * ==========================================================================*/
typedef enum cui_logview_status {
    CUI_LOGVIEW_OK = 0, CUI_LOGVIEW_PENDING, CUI_LOGVIEW_INVALID,
    CUI_LOGVIEW_IO, CUI_LOGVIEW_NOMEM, CUI_LOGVIEW_READ_ONLY,
    CUI_LOGVIEW_RANGE, CUI_LOGVIEW_LIMIT, CUI_LOGVIEW_STALE,
    CUI_LOGVIEW_UNSUPPORTED, CUI_LOGVIEW_WOULD_BLOCK, CUI_LOGVIEW_CANCELLED,
    CUI_LOGVIEW_CLOSED, CUI_LOGVIEW_NOT_FOUND, CUI_LOGVIEW_FINISHED
} cui_logview_status;

/* ============================================================================
 * §2  数据层（store）：同步文件原语
 * ----------------------------------------------------------------------------
 *  这一层是"单所有者 + 同步"的：谁持有 cui_logview_file，谁就独占它。
 *  正常使用不要直接碰它——视图内部已经有一个 cui_logview_worker 在管。
 *  只有两种情况会用到：
 *    · 单元测试（不建线程，直接读文件验证行索引语义）
 *    · 宿主自己的离线分析工具
 *
 *  契约：
 *    · 文件必须"只追加"。外部截断/改写不支持；Windows 上检测到变短会永久
 *      标记 STALE，之后所有调用都返回 STALE。
 *    · 每次访问同一句柄必须串行化（这一层不带锁）。
 *    · 绝不把映射指针暴露给调用方，只拷贝出去。
 * ==========================================================================*/
typedef struct cui_logview_file cui_logview_file;

typedef struct cui_logview_file_opts {
    bool writable;        /* true：以追加权限打开（仍要求唯一写入者） */
    size_t index_budget;  /* 行目录字节上限，0 = 16 MiB */
} cui_logview_file_opts;

typedef struct cui_logview_file_info {
    uint64_t size;          /* 当前已提交文件长度 */
    uint64_t indexed_bytes; /* 已被行索引扫描过的前缀长度 */
    uint64_t known_lines;   /* 已扫描前缀的真实行数（不是估算总数） */
    size_t index_bytes;     /* 行目录占用的字节数 */
    size_t mapped_bytes;    /* 当前映射窗口大小 */
    bool index_complete;    /* indexed_bytes == size */
    bool writable;
} cui_logview_file_info;

/* 打开已有文件（只读，允许别的进程继续追加）/ 独占创建新文件。
 * 路径为 UTF-8。create 永不覆盖已存在的文件。失败时 *out 置 NULL。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_file_open(const char *path, const cui_logview_file_opts *opts, cui_logview_file **out);
CUI_LOGVIEW_API cui_logview_status cui_logview_file_create(const char *path, const cui_logview_file_opts *opts, cui_logview_file **out);
CUI_LOGVIEW_API void cui_logview_file_close(cui_logview_file *file);
CUI_LOGVIEW_API cui_logview_status cui_logview_file_get_info(const cui_logview_file *file, cui_logview_file_info *out);

/* 释放当前映射并重新读取文件长度。变短则永久 STALE。
 * 注意：同长度原地改写无法检测，属于违反契约的行为。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_file_refresh(cui_logview_file *file);

/* 追加写入。不自动补换行。IO 失败时 *written 仍报告已提交字节数。
 * 写成功不等于落盘——需要 durable 请单独调用 flush。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_file_append(cui_logview_file *file, const void *data, size_t len, size_t *written);
CUI_LOGVIEW_API cui_logview_status cui_logview_file_flush(cui_logview_file *file);

/* 精确字节范围读取，输出不加 NUL。IO 失败时输出可能被部分修改。
 * 在 EOF 处读 0 字节是合法的。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_file_read(cui_logview_file *file, uint64_t offset, void *out, size_t len);

/* 在 byte_budget 预算内增量扫描换行，保存扫描前沿。
 * 只有 LF 产生新行；CR 与连续 CR 都不换行。
 * 返回 OK 表示已扫到文件末尾，PENDING 表示还有剩余。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_file_index(cui_logview_file *file, uint64_t byte_budget);

/* 逻辑行从 0 开始；空文件也算一行；行数 = LF 数 + 1。
 * 行范围省略 LF 与末尾一个 CR，中间 CR 原样保留。
 * 查询不会推进索引：尚未扫描到的位置返回 PENDING。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_file_line_start(cui_logview_file *file, uint64_t line, uint64_t *offset);
CUI_LOGVIEW_API cui_logview_status cui_logview_file_line_range(cui_logview_file *file, uint64_t line, uint64_t *start, uint64_t *end);
CUI_LOGVIEW_API cui_logview_status cui_logview_file_line_at(cui_logview_file *file, uint64_t offset, uint64_t *line);

/* ============================================================================
 * §3  数据层（store）：异步文件所有者
 * ----------------------------------------------------------------------------
 *  一个 worker = 一个线程 + 一个文件 + 一个固定槽任务表。
 *    · submit 提交任务（复制输入），立即返回任务 ID
 *    · progress 轮询进度（纯拷贝，不回调，建议 20~50 Hz）
 *    · take 取走"终态结果"（含 READ 的数据），调用方必须 dispose
 *    · 完成的任务**不会被丢弃**，一直占着槽直到被 take → 天然背压
 *
 *  调度策略（重要，关系到"边扫描边可交互"）：
 *    · 普通任务（OPEN/APPEND/READ/REFRESH/FLUSH/LINE_*）严格 FIFO，
 *      同一个 APPEND/READ 的所有分片连续执行，不会被别的任务插队
 *    · INDEX 是后台任务：每片之间让位，最多连续 8 片后必须让 8 个普通任务
 *    · SUMMARY_SCAN 优先级低于 INDEX：每 8 片索引至少给它 1 片
 *  这样即使正在扫描 4 GB 文件建索引，用户的滚动/搜索读页仍然是即时的。
 * ==========================================================================*/
typedef struct cui_logview_worker cui_logview_worker;

typedef enum cui_logview_task_kind {
    CUI_LOGVIEW_TASK_OPEN = 0,      /* 由 worker_start 内部产生，不可 submit */
    CUI_LOGVIEW_TASK_APPEND,
    CUI_LOGVIEW_TASK_READ,
    CUI_LOGVIEW_TASK_INDEX,
    CUI_LOGVIEW_TASK_REFRESH,
    CUI_LOGVIEW_TASK_FLUSH,
    CUI_LOGVIEW_TASK_LINE_RANGE,
    CUI_LOGVIEW_TASK_LINE_AT,
    CUI_LOGVIEW_TASK_SUMMARY_SCAN,  /* length=0；首次派发时固定目标长度 */
    CUI_LOGVIEW_TASK_SUMMARY_GET    /* length=sizeof(summary_snapshot)，position=1..256 */
} cui_logview_task_kind;

typedef enum cui_logview_task_state {
    CUI_LOGVIEW_TASK_QUEUED = 0, CUI_LOGVIEW_TASK_RUNNING, CUI_LOGVIEW_TASK_DONE
} cui_logview_task_state;

typedef struct cui_logview_worker_opts {
    size_t task_capacity;   /* 任务槽数，0 = 64，上限 4096（含未取走的完成项） */
    size_t payload_budget;  /* 载荷字节预算，0 = 8 MiB */
    size_t slice_bytes;     /* 单片字节数，0 = 256 KiB，上限 1 MiB */
} cui_logview_worker_opts;

typedef struct cui_logview_request {
    cui_logview_task_kind kind;
    uint64_t generation;   /* 调用方自定义版本号，原样回传，用于丢弃过期结果 */
    uint64_t position;     /* READ/LINE_AT：字节偏移；LINE_RANGE：行号 */
    const void *data;      /* APPEND 输入，提交时复制，返回后可释放 */
    size_t length;         /* APPEND/READ 字节数；其余为 0 */
} cui_logview_request;

typedef struct cui_logview_progress {
    uint64_t id, generation;
    cui_logview_task_kind kind;
    cui_logview_task_state state;
    cui_logview_status status; /* 运行中为 PENDING；完成后是终态。
                                * 注意 DONE 查询也可能返回 PENDING：
                                * 例如要查的行还没被索引覆盖。 */
    uint64_t completed, total;
    bool total_known;
    uint64_t start, end, line; /* LINE_RANGE / LINE_AT 的结果 */
    bool file_info_valid;
    cui_logview_file_info file;
} cui_logview_progress;

typedef struct cui_logview_result {
    cui_logview_progress progress;
    void *data;        /* READ：独立的不可变字节缓冲（不是映射指针） */
    size_t data_size;  /* 失败/取消时为已成功的长度 */
} cui_logview_result;

typedef struct cui_logview_worker_info {
    size_t retained_tasks, unfinished_tasks, payload_bytes;
    bool accepting, stopped;
} cui_logview_worker_info;

/* 启动常驻线程并把 open/create 作为第 1 号任务排队。
 * 路径被复制（调用方可立即释放）。文件在后台线程打开，失败也通过
 * 异步结果返回；后续任务会继承该失败。
 * 任务 ID 从 1 开始，只在本文 worker 内唯一。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_worker_start(const char *path, bool create,
    const cui_logview_file_opts *file_opts, const cui_logview_worker_opts *opts,
    cui_logview_worker **out, uint64_t *open_id);
CUI_LOGVIEW_API cui_logview_status cui_logview_worker_submit(cui_logview_worker *worker,
    const cui_logview_request *request, uint64_t *id);

/* 协作式取消：在分片边界检查，已写入的字节保留，正在进行的系统调用可能成功。
 * 已 DONE 的任务返回 FINISHED；不存在的 ID 返回 NOT_FOUND。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_worker_cancel(cui_logview_worker *worker, uint64_t id);
CUI_LOGVIEW_API cui_logview_status cui_logview_worker_progress(cui_logview_worker *worker,
    uint64_t id, cui_logview_progress *out);
CUI_LOGVIEW_API cui_logview_status cui_logview_worker_get_info(cui_logview_worker *worker,
    cui_logview_worker_info *out);

/* 取走终态结果。返回 OK 只代表"取到了结果"，成功与否看 progress.status。
 * PENDING/NOT_FOUND 时不修改输出。取走后必须 dispose 才能复用结构体。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_worker_take(cui_logview_worker *worker,
    uint64_t id, cui_logview_result *out);
CUI_LOGVIEW_API void cui_logview_result_dispose(cui_logview_result *result);

/* 停止接收新任务。cancel=false 排空已接受的任务；true 取消所有未完成任务。
 * 只能从排空升级为取消，不能反向。stop 不等待线程，也**不代表 flush**。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_worker_stop(cui_logview_worker *worker, bool cancel);

/* 取消 + join + 释放未取走的结果。可能在系统调用上短暂阻塞。
 * 所有生产者/消费者调用必须先停止；destroy 不得与任何 API 并发。
 * 已 take 出去的缓冲区不受影响。 */
CUI_LOGVIEW_API void cui_logview_worker_destroy(cui_logview_worker *worker);

/* ---- 全文多级摘要（滚动条密度 / 日志级别分布）----
 * 固定 1024 叶子 + 11 层树，输入缓冲 64 KiB，不为每行分配对象。
 * 增量、仅追加、可在任意切片之间停止；取消后保留扫描前沿。 */
#define CUI_LOGVIEW_SUMMARY_BUCKETS 256
#define CUI_LOGVIEW_SUMMARY_LEVELS 7
enum { CUI_LOGVIEW_LEVEL_UNKNOWN, CUI_LOGVIEW_LEVEL_TRACE, CUI_LOGVIEW_LEVEL_DEBUG,
       CUI_LOGVIEW_LEVEL_INFO, CUI_LOGVIEW_LEVEL_WARN, CUI_LOGVIEW_LEVEL_ERROR,
       CUI_LOGVIEW_LEVEL_FATAL };

typedef struct cui_logview_summary cui_logview_summary;

typedef struct {
    uint64_t lines, bytes, longest, levels[CUI_LOGVIEW_SUMMARY_LEVELS];
} cui_logview_summary_stats;

typedef struct {
    uint64_t start, end;
    cui_logview_summary_stats stats;
} cui_logview_summary_bucket;

typedef struct {
    uint64_t generation, scanned, target;
    size_t memory_bytes;
    unsigned count, base_shift, level;
    bool ready, complete;
    cui_logview_summary_bucket buckets[CUI_LOGVIEW_SUMMARY_BUCKETS];
} cui_logview_summary_snapshot;

CUI_LOGVIEW_API cui_logview_status cui_logview_summary_create(cui_logview_summary **out);
/* 累计 LF 逻辑行：CRLF 不计入行长，孤立 CR 计入，长度单位是原文字节。
 * target 必须单调不减且不超过文件当前长度；每次最多 64 KiB。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_summary_step(cui_logview_summary *summary, cui_logview_file *file,
    uint64_t target, size_t budget, uint64_t *scanned);
/* resolution 1..256：选取不超过该数量的整层聚合，不返回借用指针。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_summary_snapshot_get(const cui_logview_summary *summary,
    unsigned resolution, cui_logview_summary_snapshot *out);
CUI_LOGVIEW_API void cui_logview_summary_destroy(cui_logview_summary *summary);

/* ============================================================================
 * §4  扫描层（scan）：多规则搜索
 * ----------------------------------------------------------------------------
 *  一个搜索器 = 一个线程 + 最多 36 条规则 + 每规则一份压缩分页索引。
 *  设计要点：
 *    · 单次顺序读取，所有规则共用同一行缓冲（多规则不重复读盘）
 *    · 精确大小写 + 无全词 + 非正则 → KMP（比 PCRE2 快，且能流式取消）
 *    · 其余 → PCRE2（UTF/UCP，全词用 \p{L}\p{N}\p{M}\p{Pc} 负向断言）
 *    · 结果按 128 条压缩成一页（变长整数），追加时只共享满页、重算尾页
 *    · 扫描过程中每 100ms 发布一次不可变快照 → 计数和滚动条位置"实时长出来"
 *    · 取消时把已完成的部分存成 resume 快照，下一轮从稳定行前沿接着算
 * ==========================================================================*/
typedef struct cui_logview_search cui_logview_search;
typedef struct cui_logview_search_snapshot cui_logview_search_snapshot;

typedef struct {
    uint32_t id;                  /* 非零稳定标识；查询时 0 表示"合并全部规则" */
    const char *text;             /* UTF-8，最多 1023 字节；空串表示停用 */
    bool case_sensitive, whole_word, regex, enabled;
} cui_logview_search_rule;

typedef struct {
    size_t memory_limit;  /* 结果索引字节预算，0 = 不限制（分配失败才 NOMEM） */
    size_t line_limit;    /* 单行字节上限，0 = 8 MiB */
    uint32_t match_limit; /* 单行正则步数上限，0 = 100000 */
} cui_logview_search_opts;

typedef struct {
    uint64_t start, end;              /* 命中本身 */
    uint64_t line_start, line_end;    /* 命中所在的完整逻辑行 */
    uint32_t rule_id;
} cui_logview_search_hit;

typedef struct {
    uint64_t generation, published_generation, committed_end, scanned_end, count;
    uint64_t published_revision;      /* 同一世代内约 10 Hz 递增 */
    uint64_t work_completed, work_total; /* 本世代**共享遍历**的物理读取字节 */
    size_t memory_bytes;
    bool running;
    cui_logview_status status;
    uint32_t error_rule;
    char error[192];
    /* 已发现的实时计数（不代表已发布到索引）。 */
    uint32_t live_rule_ids[CUI_LOGVIEW_SEARCH_RULES];
    uint64_t live_counts[CUI_LOGVIEW_SEARCH_RULES];
    uint64_t rule_scanned_bytes[CUI_LOGVIEW_SEARCH_RULES];
} cui_logview_search_state;

/* 固定 1024 位置桶：只是"扫描中已发现命中"的可视化，不代表索引已完成。 */
#define CUI_LOGVIEW_SEARCH_MARK_BINS 1024
typedef struct {
    uint64_t generation, revision, size;
    uint32_t ids[CUI_LOGVIEW_SEARCH_RULES];
    uint64_t bits[CUI_LOGVIEW_SEARCH_RULES][CUI_LOGVIEW_SEARCH_MARK_BINS / 64];
} cui_logview_search_marks;

/* 从同一快照取位图/世代/版本，保证正文、计数、标记三者同步。 */
CUI_LOGVIEW_API void cui_logview_search_snapshot_markers(const cui_logview_search_snapshot *snapshot, cui_logview_search_marks *out);
/* 短锁按值复制，允许扫描中刷新；按 ids 合并各规则位图。 */
CUI_LOGVIEW_API void cui_logview_search_markers(cui_logview_search *search, cui_logview_search_marks *out);

/* 借用已启动的文件 worker；销毁顺序：先搜索器，再 worker。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_search_create(cui_logview_worker *io,
    const cui_logview_search_opts *opts, cui_logview_search **out);
/* 增改一条规则，其它规则索引保持有效；正则编译在后台线程完成。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_search_set(cui_logview_search *s, const cui_logview_search_rule *rule);
CUI_LOGVIEW_API cui_logview_status cui_logview_search_remove(cui_logview_search *s, uint32_t id);
/* 通知最新已提交长度。只接受追加；连续更新会合并，并从旧末行重搜。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_search_refresh(cui_logview_search *s, uint64_t size);
CUI_LOGVIEW_API void cui_logview_search_cancel(cui_logview_search *s);
CUI_LOGVIEW_API void cui_logview_search_get_state(cui_logview_search *s, cui_logview_search_state *out);

/* 取不可变快照（拖选时可冻结）。用完必须 release，且早于 destroy。 */
CUI_LOGVIEW_API cui_logview_search_snapshot *cui_logview_search_acquire(cui_logview_search *s);
CUI_LOGVIEW_API bool cui_logview_search_snapshot_matches(cui_logview_search *search, const cui_logview_search_snapshot *snapshot);
CUI_LOGVIEW_API bool cui_logview_search_snapshot_replaces(const cui_logview_search_snapshot *previous, const cui_logview_search_snapshot *next);
CUI_LOGVIEW_API cui_logview_search_snapshot *cui_logview_search_retain(cui_logview_search_snapshot *snapshot);
CUI_LOGVIEW_API void cui_logview_search_release(cui_logview_search_snapshot *snapshot);

/* rule_id=0 查合并索引；命中按 (start,end,rule_id) 排序，不复制第二份结果。 */
CUI_LOGVIEW_API uint64_t cui_logview_search_count(const cui_logview_search_snapshot *snapshot, uint32_t rule_id);
CUI_LOGVIEW_API bool cui_logview_search_get(const cui_logview_search_snapshot *snapshot, uint32_t rule_id,
    uint64_t ordinal, cui_logview_search_hit *out);
/* 返回 start < position 的命中个数；用于"下一个结果"和像素桶统计。 */
CUI_LOGVIEW_API uint64_t cui_logview_search_rank(const cui_logview_search_snapshot *snapshot,
    uint32_t rule_id, uint64_t position);
CUI_LOGVIEW_API void cui_logview_search_destroy(cui_logview_search *s);

/* ============================================================================
 * §5  扫描层（scan）：词法 / 样式 / SGR / 主题色
 * ----------------------------------------------------------------------------
 *  样式 ID 是一个 16 位整数：
 *    0            默认样式（不占缓存）
 *    1..63        宿主注册的样式（见 cui_logview_view_set_style）
 *    64..         保留位（SGR 的 FAINT/INVERSE/HIDDEN/DOUBLE 等标志位）
 *  词法引擎只回答"某个字节偏移是什么样式 ID"，具体颜色由视图层按当前主题
 *  解析（所以换主题只重绘，不重新分析）。
 * ==========================================================================*/
#define CUI_LOGVIEW_STYLE_COUNT 64
#define CUI_LOGVIEW_LEX_STATE 64

typedef struct cui_logview_lexer cui_logview_lexer;
typedef struct cui_logview_style_snapshot cui_logview_style_snapshot;

typedef struct {
    uint32_t start, length;  /* 当前输入片段内的原始字节区间，必须有序不重叠 */
    uint16_t style;
} cui_logview_style_run;

typedef struct {
    uint64_t offset, document_size;
    const unsigned char *text;
    size_t length;
    bool eof;
    const unsigned char *entry_state; /* 固定 64 字节进入状态；文件起点全零 */
    bool (*cancelled)(void *context);
    void *cancel_context;
} cui_logview_lex_input;

/* 在专用线程调用：填充有界输出与 exit_state；style=0 不必输出。
 * 返回 LIMIT 表示输出不足（绝不静默省略）。输入按完整 LF 行分块，末块可未结束。
 * 回调必须：定期检查 cancelled / 不重入 UI 或视图 API / 不保留输入输出指针 /
 * 只依赖输入与进入状态（不得因未来追加改变已结束的非 EOF 块）。 */
typedef cui_logview_status (*cui_logview_lex_fn)(void *user, const cui_logview_lex_input *input,
    cui_logview_style_run *runs, size_t capacity, size_t *count, unsigned char exit_state[CUI_LOGVIEW_LEX_STATE]);

typedef struct {
    cui_logview_lex_fn lex;
    void *user;
    bool stateless; /* true：各逻辑行独立，可从可见行直接启动；false：重放前缀状态 */
    bool sgr;       /* 同一次后台读取顺带解析行内 SGR，不依赖 lex 回调 */
} cui_logview_lexer_desc;

typedef struct {
    uint64_t generation, completed, total;
    size_t cache_bytes, blocks, checkpoints;
    bool running;
    cui_logview_status status;
    /* 累计诊断值：滚动不换 generation，只有回调配置变化才使旧任务失效。 */
    uint64_t requests, cache_hits, read_bytes, analyzed_bytes, published_blocks, cancelled_tasks, revision;
    bool visible_complete;
} cui_logview_lexer_state;

/* 引擎借用文件 worker；每输入最多 1 MiB、4096 runs、16 块缓存 / 256 检查点。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_lexer_create(cui_logview_worker *io, cui_logview_lexer **out);
/* 替换回调并使旧样式与检查点失效；NULL 停用。user 不由引擎释放。 */
CUI_LOGVIEW_API void cui_logview_lexer_set(cui_logview_lexer *lexer, const cui_logview_lexer_desc *desc);
CUI_LOGVIEW_API cui_logview_status cui_logview_lexer_request(cui_logview_lexer *lexer, uint64_t size, uint64_t start, uint64_t end);
/* 可见缺口优先，其后按 direction（负数向上）填充有界预取；滚动不取消在途块。
 * 预取每侧最多 128 KiB，总窗口最多 384 KiB；可见跨度超过该值返回 LIMIT。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_lexer_request_window(cui_logview_lexer *lexer,
    uint64_t size, uint64_t start, uint64_t end, uint64_t prefetch_start, uint64_t prefetch_end, int direction);
CUI_LOGVIEW_API cui_logview_style_snapshot *cui_logview_lexer_acquire(cui_logview_lexer *lexer);
CUI_LOGVIEW_API cui_logview_style_snapshot *cui_logview_lexer_acquire_range(cui_logview_lexer *lexer, uint64_t start, uint64_t end);
CUI_LOGVIEW_API void cui_logview_style_release(cui_logview_style_snapshot *snapshot);
/* 未知返回 false / 默认样式，绝不猜测跨行状态；字素取首字节的样式。 */
CUI_LOGVIEW_API bool cui_logview_style_at(const cui_logview_style_snapshot *snapshot, uint64_t offset, uint16_t *style);
CUI_LOGVIEW_API void cui_logview_lexer_get_state(cui_logview_lexer *lexer, cui_logview_lexer_state *out);
CUI_LOGVIEW_API void cui_logview_lexer_destroy(cui_logview_lexer *lexer);

/* ---- 文本样式标志 ---- */
enum {
    CUI_LOGVIEW_UNDERLINE = 1,
    CUI_LOGVIEW_STRIKE = 2,
    CUI_LOGVIEW_BOLD = 4,
    CUI_LOGVIEW_ITALIC = 8,
    CUI_LOGVIEW_ADAPT_BACKGROUND = 16, /* 背景色按主题做 OKLab 明度映射 */
    CUI_LOGVIEW_ADAPT_FOREGROUND = 32  /* 前景色按对比度自动修正 */
};

typedef struct { cui_color foreground, background; unsigned flags; } cui_logview_text_style;

/* 纯颜色换算：浅色原值/透明值不变；深色走保色相 OKLab 明度映射；保留 alpha。
 * 只在样式或主题变化时调用，不进逐字热路径。 */
CUI_LOGVIEW_API cui_color cui_logview_background_for_theme(cui_color source, cui_color canvas);
CUI_LOGVIEW_API cui_color cui_logview_foreground_for_theme(cui_color source, cui_color background, cui_color canvas);

/* ---- 主题 ---- */
typedef struct {
    cui_color background, foreground, line_number, current_line, selection, caret;
    cui_color control_background, control_foreground, scrollbar, thumb;
    cui_color search, current_search, annotation, tooltip_background, tooltip_foreground;
    cui_color gutter_background, gutter_border, active_line_number; /* 编辑器式行号栏 */
} cui_logview_theme;

/* 默认深色主题 / 浅色主题。切换只重绘，不重新排版、不取消搜索或选区。 */
CUI_LOGVIEW_API void cui_logview_theme_default(cui_logview_theme *theme);
CUI_LOGVIEW_API void cui_logview_theme_light(cui_logview_theme *theme);
CUI_LOGVIEW_API void cui_logview_view_set_theme(cui_logview_view *view, const cui_logview_theme *theme);
/* 注册样式 ID 的颜色/装饰。flags 只允许 §5 的 6 个位。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_view_set_style(cui_logview_view *view, uint16_t id, const cui_logview_text_style *style);
CUI_LOGVIEW_API void cui_logview_view_set_lexer(cui_logview_view *view, const cui_logview_lexer_desc *desc);
CUI_LOGVIEW_API void cui_logview_view_lexer_state(cui_logview_view *view, cui_logview_lexer_state *out);

/* 可选前景绘制钩子：只画给定字素，不改变度量、不覆盖选区背景、不重入视图 API。 */
typedef void (*cui_logview_text_painter)(cui_ctx *ui, cui_rect rect, cui_font font, float size,
    const char *text, size_t length, const cui_logview_text_style *style, void *user);
CUI_LOGVIEW_API void cui_logview_view_set_painter(cui_logview_view *view, cui_logview_text_painter paint, void *user);

/* ---- 通用规则词法（宿主给正则，组件给样式）----
 * 适合串口日志的"ERROR 标红、WARN 标黄"这类需求；规则数据完全由应用提供。 */
#define CUI_LOGVIEW_RULE_LIMIT (CUI_LOGVIEW_STYLE_COUNT - 1)
typedef struct cui_logview_rules cui_logview_rules;

typedef struct {
    const char *pattern;        /* UTF-8 正则，或区分大小写的字面量 */
    bool regex;
    unsigned foreground, background; /* 0xRRGGBB；背景 0 表示透明 */
    bool bold, italic, underline;
    bool background_set;        /* 显式黑色背景时置 true */
    bool fixed_background;      /* true 保持原色，false 随主题适配 */
} cui_logview_rule;

CUI_LOGVIEW_API cui_logview_status cui_logview_rules_create(const cui_logview_rule *rules, size_t count,
    cui_logview_rules **out, char *error, size_t capacity);
CUI_LOGVIEW_API void cui_logview_rules_destroy(cui_logview_rules *rules);
/* 注册样式与回调到某个视图。一个 rules 对象只能绑定一个 UI 上下文。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_rules_attach(cui_logview_rules *rules, cui_ctx *ui, cui_logview_view *view);
/* 可选：指定与正文匹配的粗体/斜体变体；-1 回退正文，字体由 ui 持有。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_rules_set_fonts(cui_logview_rules *rules, cui_ctx *ui,
    cui_font bold, cui_font italic, cui_font bold_italic);
/* 可直接作为 cui_logview_lex_fn 使用：完整 LF 行内匹配，最左优先、同起点按配置顺序。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_rules_scan(void *user, const cui_logview_lex_input *input,
    cui_logview_style_run *runs, size_t capacity, size_t *count, unsigned char state[CUI_LOGVIEW_LEX_STATE]);

/* ---- 行内 SGR（ANSI 转义）----
 * 固定状态 + 稀疏区间，不占词法样式 ID。默认关闭（串口日志里通常是噪声）。 */
enum { CUI_LOGVIEW_SGR_FAINT = 64, CUI_LOGVIEW_SGR_INVERSE = 128,
       CUI_LOGVIEW_SGR_HIDDEN = 256, CUI_LOGVIEW_SGR_DOUBLE = 512 };

/* kind: 0 继承词法，1 索引色，2 RGB，3 主题默认；mask 区分"未指定"与"明确关闭"。 */
typedef struct {
    uint32_t foreground, background;
    uint16_t attributes, mask;
    uint8_t foreground_kind, background_kind, sequence, reserved;
} cui_logview_sgr_style;

typedef struct { uint32_t start, length; cui_logview_sgr_style style; } cui_logview_sgr_run;

/* 输入必须从完整 LF 逻辑行开始；EOF 可允许不完整。失败不得发布部分结果。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_sgr_scan(const cui_logview_lex_input *input,
    cui_logview_sgr_run *runs, size_t capacity, size_t *count);
CUI_LOGVIEW_API bool cui_logview_sgr_at(const cui_logview_style_snapshot *snapshot,
    uint64_t offset, cui_logview_sgr_style *style);
CUI_LOGVIEW_API void cui_logview_view_set_sgr(cui_logview_view *view, bool enabled);

/* ============================================================================
 * §6  概览与标记（滚动条上的业务标注）
 * ----------------------------------------------------------------------------
 *  滚动条右侧被切成 3 条轨道（左/中/右），每条 1024 个字节桶：
 *    左轨道   业务标记 + 备注（优先级高者胜，同优先级后者胜）
 *    中轨道   搜索命中分布（按规则过滤）
 *    右轨道   当前选区 / 光标位置
 *  全部是固定内存、O(N log B) 构建，不读正文、不做全文缩略图。
 * ==========================================================================*/
#define CUI_LOGVIEW_OVERVIEW_BINS 1024
#define CUI_LOGVIEW_OVERVIEW_MARKS 1024
enum { CUI_LOGVIEW_LANE_LEFT = 1, CUI_LOGVIEW_LANE_CENTER = 2, CUI_LOGVIEW_LANE_RIGHT = 4, CUI_LOGVIEW_LANE_ALL = 7 };

/* 原文字节半开区间；start==end 表示一个点。重叠时优先级高者胜出。 */
typedef struct { uint64_t start, end; cui_color color; unsigned lanes, priority; } cui_logview_marker;
typedef struct { uint64_t size, count; cui_color colors[3][CUI_LOGVIEW_OVERVIEW_BINS]; } cui_logview_marker_summary;

/* O(N log B + B)，固定 O(B) 临时空间；允许百万级标记，不读正文。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_marker_summary_build(uint64_t size, const cui_logview_marker *marks,
    size_t count, cui_logview_marker_summary *out);
CUI_LOGVIEW_API cui_logview_status cui_logview_view_marker_summary(cui_logview_view *view, const cui_logview_marker_summary *summary);

typedef struct {
    uint32_t rule_id; /* 0 = 合并全部搜索规则 */
} cui_logview_overview_options;

typedef struct {
    size_t memory_bytes;
    unsigned bins, markers, primitives; /* primitives = 最近一帧的绘制命令数 */
    uint64_t rebuilds;
} cui_logview_overview_state;

CUI_LOGVIEW_API cui_logview_status cui_logview_view_overview(cui_logview_view *view, const cui_logview_overview_options *options);
/* 复制有界业务标记（书签/错误/注释）。NULL+0 清空。允许指向未来追加的位置。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_view_markers(cui_logview_view *view, const cui_logview_marker *markers, size_t count);
CUI_LOGVIEW_API void cui_logview_view_overview_state(cui_logview_view *view, cui_logview_overview_state *state);

/* ============================================================================
 * §7  视图层（view）：宿主入口
 * ----------------------------------------------------------------------------
 *  desc 里的每一项都能省略（零初始化即最常见配置）。
 *  字体：不读 TTF。默认用 Consolas + NSimSun 回退（CUI 系统字体），
 *        字号 8..48，Ctrl+滚轮缩放。
 *  图标：宿主内置的 codicon 字形，通过 CUI_FONT_ICONS + CUI_CODICON_* 使用。
 * ==========================================================================*/

/* 控制字符（\x01..\x1F 等）的独立标签样式：
 *   字号随正文缩放，零初始化时继承正文颜色。
 *   family 默认 Consolas，weight 默认 400（100..900），size_scale 默认 1（0.5..2）。
 *   标签绘制方式与 Scintilla 一致：反显小方块里写 ASCII 助记符。 */
typedef struct cui_logview_control_style {
    const char *family;
    unsigned weight;
    float size_scale;
    bool custom_colors;
    cui_color foreground, background; /* 反显前的前/背景色；绘制方块时互换 */
} cui_logview_control_style;

typedef struct cui_logview_view_desc {
    const char *path;      /* 日志 UTF-8 路径（必需） */
    bool create, writable; /* create=独占新建；writable=允许 append 写入 */
    float font_size;       /* 默认 14，范围 8..48 */
    size_t copy_limit;     /* 单次复制字节上限，默认 1 MiB，上限 4 MiB */
    cui_logview_control_style control_style;
} cui_logview_view_desc;

typedef struct cui_logview_view_state {
    uint64_t requested_generation, displayed_generation;
    uint64_t top_byte, anchor, caret, size, known_lines;
    float requested_size, displayed_size, displayed_width;
    unsigned visible_rows;
    bool loading, following, index_complete;
    cui_logview_status status, copy_status, append_status;
    uint64_t layout_completed, layout_total;
} cui_logview_view_state;

/* UI 线程初始化字体并启动排版/文件线程；正文不在 UI 线程读取。
 * draw 每约 200 ms 异步检测外部追加，并注册空闲唤醒。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_view_create(cui_ctx *ui,
    const cui_logview_view_desc *desc, cui_logview_view **out);

/* UI 每帧调用一次。宽高由 CUI 布局控制；内部注册自己的后台轮询唤醒。
 * 同一 view 每帧只能绘制一次，且必须在本帧 cui_end_frame 之后才能销毁。 */
CUI_LOGVIEW_API void cui_logview_view_draw(cui_ctx *ui, const char *id,
    cui_logview_view *view, cui_size width, cui_size height);

/* 以下接口均由 UI 线程调用。append 会复制内容，完成结果由视图自动消费。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_view_append(cui_logview_view *view, const void *text, size_t length);
/* 跳到原文字节位置；tail=true 表示切换为"持续跟随末尾"。 */
CUI_LOGVIEW_API void cui_logview_view_reveal(cui_logview_view *view, uint64_t offset, bool tail);
CUI_LOGVIEW_API void cui_logview_view_font_size(cui_logview_view *view, float size);
CUI_LOGVIEW_API void cui_logview_view_scroll(cui_logview_view *view, int rows);
/* 设置原文字节选区。交互产生的选区按字素边界；程序调用需自行保证边界。 */
CUI_LOGVIEW_API void cui_logview_view_select(cui_logview_view *view, uint64_t anchor, uint64_t caret);
/* 替换双击选词的 ASCII 字符集合（可打印字符，不是正则）。NULL 恢复 A-Z/a-z/0-9/_。
 * 空串禁用 ASCII 扩展；非 ASCII 或控制字节返回 INVALID 并保留旧配置。
 * Unicode 侧按"非分隔符连续串"扩展（中文/混合文本，不做中文分词）。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_view_set_word_chars(cui_logview_view *view, const char *characters);
/* 异步复制，随后由 draw 在 UI 线程提交剪贴板。
 * NUL 返回 INVALID（避免静默截断）；超限返回 LIMIT 且不改剪贴板。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_view_copy(cui_logview_view *view);
CUI_LOGVIEW_API void cui_logview_view_get_state(cui_logview_view *view, cui_logview_view_state *out);
CUI_LOGVIEW_API void cui_logview_view_destroy(cui_logview_view *view);
CUI_LOGVIEW_API void cui_logview_view_occurrence_state(cui_logview_view *view, cui_logview_search_state *out);

/* ---- 搜索栏与结果面板 ---- */
CUI_LOGVIEW_API cui_logview_status cui_logview_view_search_set(cui_logview_view *view, const cui_logview_search_rule *rule);
CUI_LOGVIEW_API cui_logview_status cui_logview_view_search_remove(cui_logview_view *view, uint32_t id);
CUI_LOGVIEW_API void cui_logview_view_search_state(cui_logview_view *view, cui_logview_search_state *out);
/* 前后定位并选中结果；rule_id=0 用合并顺序，末尾循环。 */
CUI_LOGVIEW_API bool cui_logview_view_search_next(cui_logview_view *view, uint32_t rule_id, bool backwards);
/* 显示搜索栏；peek=true 同时打开全文档宽的合并结果面板。 */
CUI_LOGVIEW_API void cui_logview_view_search_open(cui_logview_view *view, bool peek);
/* Ctrl+F 同款：有选区时后台读入选区填进查询框并开始搜索；无选区只展开搜索栏。 */
CUI_LOGVIEW_API void cui_logview_view_search_open_selection(cui_logview_view *view);
/* 预留：历史持久化。当前仅会话历史，返回 UNSUPPORTED（不读不写文件）。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_view_search_history_load(cui_logview_view *view, const char *path);
CUI_LOGVIEW_API cui_logview_status cui_logview_view_search_history_save(cui_logview_view *view, const char *path);

/* ============================================================================
 * §8  备注层（note）：区间备注 + 悬停提示
 * ----------------------------------------------------------------------------
 *  备注是"挂在原文字节区间上的业务文本"，组件不解释内容，只负责：
 *    · 用 treap（区间树）保存 4096 条以内备注，查询 O(log A + K)
 *    · 在字符下沿画一条 annotation 色下划线，在左轨道点亮对应桶
 *    · 350 ms 去抖后回调业务方取详细内容（可选）
 *  典型用途：串口日志里给某段数据打"CRC 校验失败"标记。
 * ==========================================================================*/
typedef struct { uint64_t document, request, start, end; } cui_logview_annotation_request;
typedef struct {
    uint64_t document, request, offset;
    uint64_t ids[8]; size_t count, total;
} cui_logview_annotation_hover;

/* UI 线程通知业务：只给固定原文范围，不同步读大选区，不负责写正文。
 * 业务可异步工作，再回 UI 线程 complete；不可在回调中销毁 view。 */
typedef void (*cui_logview_annotation_handler)(void *user, const cui_logview_annotation_request *request);
typedef void (*cui_logview_hover_handler)(void *user, const cui_logview_annotation_hover *request);

/* 替换 handler 会取消旧的未完成请求；正文 Ctrl+M 走同一个 request 接口。 */
CUI_LOGVIEW_API void cui_logview_view_annotation_handler(cui_logview_view *view, cui_logview_annotation_handler handler, void *user);
CUI_LOGVIEW_API cui_logview_status cui_logview_view_annotate(cui_logview_view *view, cui_logview_annotation_request *out);
CUI_LOGVIEW_API cui_logview_status cui_logview_view_annotation_complete(cui_logview_view *view,
    const cui_logview_annotation_request *request, uint64_t id, const char *text);
CUI_LOGVIEW_API cui_logview_status cui_logview_view_annotation_cancel(cui_logview_view *view, uint64_t request);
/* UI 直接增改/删除固定范围备注；端点为显示字素边界由调用方保证。
 * text=NULL 表示内容由 hover handler 提供。
 * 限 4096 条 / 单条 4096 字节 / 合计 1 MiB；失败保留原备注。 */
CUI_LOGVIEW_API cui_logview_status cui_logview_view_annotation_set(cui_logview_view *view, uint64_t id, uint64_t start, uint64_t end, const char *text);
CUI_LOGVIEW_API cui_logview_status cui_logview_view_annotation_remove(cui_logview_view *view, uint64_t id);
/* 查询覆盖 offset 的全部备注，返回总数；out 最多写 capacity 个 ID。 */
CUI_LOGVIEW_API size_t cui_logview_view_annotations_at(cui_logview_view *view, uint64_t offset, uint64_t *out, size_t capacity);
CUI_LOGVIEW_API void cui_logview_view_hover_handler(cui_logview_view *view, cui_logview_hover_handler handler, void *user);
CUI_LOGVIEW_API cui_logview_status cui_logview_view_hover_complete(cui_logview_view *view,
    const cui_logview_annotation_hover *request, const char *text);

/* ============================================================================
 * §9  以下为组件内部实现（宿主不应包含）
 * ----------------------------------------------------------------------------
 *  定义 CUI_LOGVIEW_BUILD 后可见：线程适配层、私有结构体、跨文件内部原型。
 *  这样既满足"只有一个头文件"，又不会把 windows.h / 私有布局泄露给宿主。
 * ==========================================================================*/
#ifdef CUI_LOGVIEW_BUILD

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

/* ---- §9.1 线程适配（仅 Win32 / pthread 两种，不做抽象层）----
 * 为什么不用 C 11 threads：MSVC 直到 VS2022 仍不完整支持 <threads.h>，
 * 而 pthread 侧又需要 POSIX 2008。这里用 40 行内联函数覆盖全部需求：
 * 互斥锁、条件变量、线程创建/join。 */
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

/* ---- §9.2 排版快照的规模上限 ----
 * LV_ROWS  一个快照最多缓存的显示行数（前后各留几屏，滚动时命中率最高）
 * LV_CELLS 一个快照最多缓存的字素总数（防止超长行把内存吃光）
 * LV_CHUNK 后台单次读取的字节数（同时是"后退找行首"的步长） */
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
    /* 会话内 MRU：文本 + 三个匹配选项共同构成历史身份。 */
    lv_find_rule history[100];
    unsigned history_count, history_cursor;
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
    float zone_user_height, zone_top, zone_gap, zone_resize_grab, result_bar_grab, result_thumb;
} lv_find;

typedef struct lv_annotations lv_annotations;

/* 外观层：主题 + 64 个样式的"已解析颜色"缓存 + 当前词法快照。
 * foregrounds[普通/当前行][无覆盖/搜索/当前搜索/选区/同词][style]
 * 这张 2×5×64 的表在主题变化时重算一次，绘制时直接查表，零颜色运算。 */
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

/* 视图主体。
 * 字段按"谁在用"分组，每组前面有注释。阅读顺序建议：
 *   overview → occurrence → appearance → annotations → find → word
 *   → io/thread/job（后台） → 布局参数 → 交互状态 → 结果状态 */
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
    uint64_t open_id, index_id, copy_id, writes[32];
    lv_snapshot *staged;         /* UI 持有、等待补色的正文快照 */
    uint64_t refresh_id;
    double refresh_at;
    bool refresh_stale;
    cui_logview_file_info info;
    cui_logview_progress index_progress;

    /* --- 布局/交互参数 --- */
    uint64_t generation, anchor, caret, selection, caret_line;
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

/* ---- §9.3 跨文件内部原型（按模块分组）---- */

/* 概览（view.c）：只消费已发布的快照，不读文件。 */
unsigned lv_overview_bin(uint64_t size, uint64_t offset);
void lv_overview_paint(cui_ctx *ui, cui_logview_view *v, cui_rect rect);
void lv_scrollbar_geometry(cui_logview_view *v, float height, float *top, float *thumb);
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
bool lv_find_hover(cui_ctx *ui, cui_logview_view *v, cui_canvas_result hit, bool result);
void lv_result_draw(cui_ctx *ui, cui_logview_view *v, cui_id canvas_id);
void lv_find_destroy(cui_logview_view *v);

/* 备注（note.c） */
cui_logview_status lv_annotations_init(cui_logview_view *v);
void lv_annotations_destroy(cui_logview_view *v);
void lv_annotations_hover(cui_logview_view *v, bool valid, uint64_t offset, double now);
const char *lv_annotations_tooltip(cui_logview_view *v);
bool lv_annotations_contains(cui_logview_view *v, uint64_t offset);
void lv_annotations_clear_hover(cui_logview_view *v);

/* 字体（view.c）：UI 线程与排版线程各建一份，参数必须完全一致，否则
 * 两侧度量不同会导致光标/命中错位。 */
cui_font lv_font_load(cui_ctx *ui, cui_logview_view *v);
cui_font lv_control_load(cui_ctx *ui, cui_logview_view *v);

/* 文件线程等待（store.c）：只给后台线程用，UI 线程不得调用。 */
void lv_worker_wait(cui_logview_worker *worker, uint64_t id);
void lv_worker_wait_capacity(cui_logview_worker *worker, size_t length);

/* 摘要树内部重建（store.c） */
void lv_summary_rebuild(cui_logview_summary *s);

#endif /* CUI_LOGVIEW_BUILD */

#ifdef __cplusplus
}
#endif

#endif /* CUI_LOGVIEW_H */
