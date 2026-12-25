/* ============================================================================
 *  cui_logview_note.c —— 备注层（note）：区间备注树 / 异步标注协议 / 悬停提示
 * ----------------------------------------------------------------------------
 *  一、这一层在做什么
 * ----------------------------------------------------------------------------
 *  "备注"= 挂在**原文字节区间**上的业务文本。组件完全不解释它的内容：
 *  既不解析、也不排版、更不参与搜索。组件只做四件事：
 *
 *      ①  保存   最多 4096 条 [start,end) 半开区间，每条正文 ≤ 4 KiB
 *      ②  查询   "某个字节偏移上压着哪些备注" —— O(log A + K)
 *      ③  绘制   在字符下沿画一条 annotation 色下划线（在 view.c 里读 contains）
 *      ④  悬停   指针稳定停在同一字素上 350 ms 后，回调业务方取详细内容
 *
 *  典型用途（本项目的真实场景）：串口日志里给某段数据打"CRC 校验失败"标记，
 *  鼠标移上去弹出错误码与建议；或者给一段 AT 交互标"模组无响应，已重试 3 次"。
 *
 *  这一层**没有任何 CUI 调用**，也不持有 cui_ctx。这是刻意的：
 *  备注树的生命周期跟着 view 走，而 cui_ctx 可能被重建（换 DPI、换字体、
 *  切主题）。把状态和 ui 指针解耦，就不需要在 ui 重建时搬移整棵树。
 *  需要绘制的地方（下划线、左轨道绿点、提示浮层）全部在 view.c：
 *
 *      view.c  lv_paint()          →  对每个字素调 lv_annotations_contains()
 *      view.c  lv_overview_rebuild →  调 lv_annotations_overview()
 *      view.c  lv_annotation_ui()  →  调 lv_annotations_hover() / _tooltip()
 *                                      并用 cui__float_begin/end 画浮层
 *
 *  换句话说：**note.c 决定"有什么、什么时候该弹"，view.c 决定"长什么样"。**
 *  这条分界让整个模块可以脱离渲染环境做单元测试（tests/test_logview.c 就是这么做的）。
 *
 * ----------------------------------------------------------------------------
 *  二、为什么是"字节区间"而不是"行号 / 列号"
 * ----------------------------------------------------------------------------
 *  日志文件是流式的：开头插入一行、或者窗口宽度变化导致重新折行，都会让
 *  "第 1832 行第 5 列"这个坐标瞬间失效。而"字节偏移 1048576..1048600"永远
 *  指向同一段原始数据 —— 只要文件不被改写。
 *
 *  由此推出两个约束，宿主必须遵守（头文件 §8 已声明）：
 *    · 端点是**显示字素边界**：调用方负责把选择区的字素对齐后再传进来，
 *      否则下划线会从半个 emoji 中间开始画，视觉上像是渲染错误。
 *    · 备注不随文件内容变化而自动迁移：文件被截断/追加后，落在 size 之外的
 *      区间仍留在树里（append 场景下前文不变，这是想要的行为）；一旦
 *      annotation_set 传入 end > v->info.size，直接拒绝（见 ln_budget_ok）。
 *
 * ----------------------------------------------------------------------------
 *  三、为什么用 treap，而不是数组 / 哈希表 / 红黑树
 * ----------------------------------------------------------------------------
 *  三种朴素方案各自的问题：
 *
 *    有序数组     插入 O(A) 搬移。4096 条时一次插入要 memmove 上百 KB，
 *                 而 UI 线程上"给一段选中文本加备注"是交互操作，不能有毛刺。
 *
 *    哈希表       能 O(1) 按 id 找，但**没法按位置查**。悬停要知道"offset
 *                 上压着谁"，哈希只能全表扫 —— 4096 条 × 每帧 = 不可接受。
 *
 *    红黑树       插入 O(log A) 没问题，但要写 5 种旋转 + 双黑修复，
 *                 近 200 行指针操作，还得为区间查询额外维护 max_end。
 *                 收益为零，风险极高（这类代码出错都是"偶发段错误"）。
 *
 *  treap 的取舍：
 *    · 键 = (start, id)，中序遍历天然按文本位置有序
 *    · 堆序键 = hash(id) 固定不变 —— 不用 rand()，所以**同一批 id 总是生成
 *      完全相同的树形**，出问题时可以稳定复现，不会"今天崩明天不崩"
 *    · 每个节点额外维护 max_end（子树内最大 end），剪枝后区间查询平均
 *      O(log A + K)，K 是真正命中的条数
 *    · 全部代码不到 60 行（insert / merge / remove / rotate / update）
 *
 *  为什么不是"随机优先级"而是 hash(id)：如果备注被删除后以同一 id 重建
 *  （很常见的"编辑备注"路径），固定优先级能保证新树形与旧的兼容，
 *  历史 max_end 也不会因为重排而大面积抖动。
 *
 * ----------------------------------------------------------------------------
 *  四、三条容量红线，以及"拒绝而不降级"
 * ----------------------------------------------------------------------------
 *      LN_MAX    = 4096 条
 *      LN_TEXT   = 单条正文 4096 字节
 *      LN_BYTES  = 全部正文合计 1 MiB
 *
 *  4096 条 × 平均 60 字节 ≈ 240 KiB 常驻，加上节点开销约 400 KiB ——
 *  对日志组件是可接受的上限。超过上限时**返回 CUI_LOGVIEW_LIMIT 并保持原状**，
 *  绝不"静默丢弃最旧的一条"：
 *    · 备注是业务数据，丢掉哪一条都可能让用户以为标记丢了 / 数据错乱；
 *    · 静默淘汰只能在事后被发现，而失败返回能让宿主当场弹提示。
 *  同理，"增改"是先分配新节点成功之后才拆旧节点（ln_set）—— 内存不足时
 *  旧备注完好无损，不会出现"改一半丢了"。
 *
 * ----------------------------------------------------------------------------
 *  五、异步标注协议：为什么是"拷一份请求"而不是"传指针"
 * ----------------------------------------------------------------------------
 *  宿主可能要弹对话框、起网络请求、甚至走一个线程池。这些都不允许发生在
 *  UI 线程的点击回调里。所以协议被切成三段：
 *
 *      ① annotate()           UI 线程：冻结当前非空选区 → 占一个槽 → 立即返回
 *      ② （宿主异步干活，完全自由）
 *      ③ annotation_complete() 任意线程 → 宿主自己切回 UI 线程后调
 *
 *  三条防线：
 *
 *    · 16 个槽（LN_PENDING）：这就是**背压**。宿主如果开了 16 个对话框还没
 *      收尾，第 17 个 annotate 直接 WOULD_BLOCK —— 用户不会意外刷出第 50 个
 *      模态窗口。
 *
 *    · document：每个 view 拿到一个进程内唯一的 64 位编号。视图销毁后地址
 *      可能被新视图复用，光靠指针无法区分"这是同一个 view"，而 document
 *      能。旧视图的迟到响应落到新视图上时，document 不匹配 → STALE。
 *
 *    · request：单调解号。complete 时逐字段比对 (document,request,start,end)
 *      四元组 —— 只比 request 不够，因为宿主有可能"拿到了新范围但回复了旧
 *      请求号"，那样会把内容绑到错误的区间上。
 *
 *  第三个防线是"查 id 是否已存在"：complete 想写的 id 如果已经在树里，
 *  说明这次回复是重复投递（宿主重试了），返回 INVALID 而不是覆盖。
 *
 * ----------------------------------------------------------------------------
 *  六、悬停状态机：为什么需要 350 ms
 * ----------------------------------------------------------------------------
 *  鼠标横扫过一行文字时，每帧都会经过不同的字素。如果"经过即弹出"，
 *  屏幕上会疯狂闪烁提示框，CPU 全花在布局浮层上。所以分成两个状态：
 *
 *      tracking  指针停在某个偏移上（但还没到时间）
 *      active    已经触发回调，正在等 / 已有内容
 *
 *  转移规则（ln_hover）：
 *
 *      指针不在字素上         →  立即 la_invalidate（tracking/active 一起清）
 *      偏移变了 / 世代变了    →  重新计时：since = now，状态回到 tracking
 *      同一偏移且 now-since≥.35 →  entries = 区间查询（最多取 8 个 id）
 *                                  request = ++serial
 *                                  active = true，回调一次 hover_handler
 *
 *  "偏移变了就重新计时"是必须的：否则鼠标慢慢划过一行，累计 350 ms 之后
 *  会在**最后一个**经过的字素上突然弹窗，用户根本没在那里停。
 *
 *  额外一条隐性失效条件：**世代（generation）**。窗口变宽导致重新折行、
 *  或者文件被追加导致锚点漂移，都会让"字节偏移 → 屏幕位置"的映射改变。
 *  此时同一个偏移可能不再在鼠标下面，所以 hover 记录里带上 hover_generation，
 *  与 v->generation 不一致就直接失效（ln_tooltip 里会再查一次）。
 *
 *  至于"指针移到提示框自己身上时不要消失"（held 逻辑），那是**视觉**问题，
 *  实现在 view.c 的 lv_annotation_ui()：它检测指针是否落在上一帧提示框矩形内，
 *  是则不调用 ln_hover，让状态自然冻结。这一层不感知鼠标坐标，只接收
 *  "有没有一个有效偏移"这个布尔值。
 *
 * ----------------------------------------------------------------------------
 *  七、提示文本拼装：为什么要自己写追加而不是 snprintf
 * ----------------------------------------------------------------------------
 *  提示内容由三段拼成：若干条备注正文 + 业务异步补的 extra + "还有 N 条"。
 *  每段都可能很长（单条上限 4 KiB），而提示框缓冲区也是 4 KiB。
 *  直接 snprintf 有两个坑：
 *    · 截断点可能落在 UTF-8 多字节序列中间，渲染时会出现半个汉字或乱码；
 *    · snprintf 返回的是"本应写入的长度"，用它推进游标会直接越界。
 *  所以 ln_append 自己算余量，超限时**回退到字符边界**再追加 "..."（ASCII，
 *  永不会破坏 UTF-8），并把余量不足 4 字节的情况直接放弃追加。
 *
 *  重叠备注合并显示，最多 8 条，超出时明确写 "... (+N annotations)" ——
 *  用户必须知道"还有更多"，否则会以为提示框内容是完整的。
 *
 * ----------------------------------------------------------------------------
 *  八、与左轨道（概览）的契约
 * ----------------------------------------------------------------------------
 *  lv_annotations_overview() 把"哪些位置有备注"压成 1024 个布尔桶。
 *  做法是**差分数组**：对每条备注算出首桶 a 与末桶 b，做 delta[a]++ / delta[b+1]--，
 *  最后一次前缀和得到 active>0。这样重叠的 100 条备注只贡献 200 次加减，
 *  而不是把 100 条各自点亮一遍全部桶（O(A×B) → O(A+B)）。
 *
 *  这个函数**只在备注分布变化时调用**（view.c 用 overview.dirty 标记），
 *  不在每帧跑：4096 条 × 遍历整棵树 × 1024 桶，每帧做一次就吃掉几毫秒。
 *
 * ----------------------------------------------------------------------------
 *  九、线程与所有权
 * ----------------------------------------------------------------------------
 *  整棵树和悬停状态**只允许 UI 线程访问**，没有任何锁。
 *  理由：宿主接口 annotate/complete/cancel 全部约定在 UI 线程调用（头文件 §8），
 *  而绘制与命中测试本来就在 UI 线程。加锁只会引入"回调里重入"的死锁风险
 *  （hover_handler 里调 annotation_set 是完全合法的用法）。
 *
 *  ln_document() 的全进程计数器是全文件唯一的共享可变量，用原子自增，
 *  允许从任意线程取号（避免宿主在 worker 里创建 view 时的数据竞争）。
 *
 *  生命周期：cui_logview_view_create 内 init，destroy 内 destroy。
 *  销毁之后宿主**不得**再拿着缓存下来的 request 调 complete —— 此时
 *  view 指针本身已无效，那是宿主侧的 use-after-free，组件无法防护。
 * ==========================================================================*/

#include "cui_logview_internal.h"

#include <stdio.h>   /* snprintf：拼装 "... (+N annotations)" 这一行 */

/* ----------------------------------------------------------------------------
 *  容量红线（改动前请同步头文件 §8 的注释与 README 的预算表）
 * -------------------------------------------------------------------------*/
#define LN_MAX      4096              /* 备注条数上限 */
#define LN_TEXT     4096              /* 单条正文字节上限，也是提示缓冲区大小 */
#define LN_BYTES    (1024 * 1024)     /* 全部正文合计上限 1 MiB */
#define LN_PENDING  16                /* 未完成异步标注槽位数 = 背压深度 */
#define LN_HOLD     .35               /* 悬停去抖：350 ms 后才算"停住了" */
#define LN_HOVERED  8                 /* 一次悬停最多收集的备注 id 数 */
#define LN_MORE     64                /* "... (+N annotations)" 缓冲区 */
#define LN_RANGES_MAX 256             /* 单条卡片标注最多自定义下划线区间数 */

/* ----------------------------------------------------------------------------
 *  区间树节点
 * ----------------------------------------------------------------------------
 *  start/end 是半开区间 [start,end)，与 C 的迭代器惯例一致（空区间 start==end
 *  不会命中任何偏移）。max_end 是**子树**内最大 end，不是本节点的 —— 这是
 *  区间树剪枝的关键：查询时若 node->max_end <= at，说明整个子树都在 at 左边，
 *  可以整棵跳过。
 *
 *  text 可能是 NULL：表示"正文由 hover handler 异步提供"（头文件 §8 的约定），
 *  这种备注只用来在下划线/轨道上占位，弹窗内容走 extra 缓冲。
 * -------------------------------------------------------------------------*/
typedef struct ln_node {
    uint64_t id;                  /* 业务主键，0 保留为"无效/空槽" */
    uint64_t start, end;          /* 原文半开字节区间 */
    uint64_t max_end;             /* 子树内最大 end —— 剪枝依据 */
    uint64_t priority;            /* 堆序键 = hash(id)，固定不变 */
    struct ln_node *left, *right;
    char  *text;                  /* 正文，可为 NULL */
    size_t bytes;                 /* 正文长度（不含结尾 NUL），用于预算回收 */
    /* 标注卡片（cui_logview_view_annotation_set_card 创建）。card=false 的是
     * 旧式备注：只有下划线与 350ms 悬停提示，不画卡片。卡片字段全部在 UI
     * 线程读写；view.c 通过 lv_annotations_card* 这几个内部接口访问。 */
    bool   card;
    bool   pinned;                /* 钉住：常驻显示，不随指针移出隐藏 */
    float  dx, dy;                /* 卡片左下角相对选中文本首行左上角的偏移 */
    /* 自定义波浪下划线区间（annotation_set_card_ranges，绝对原文字节）。
     * range_count=0 时沿用整段 [start,end)。 */
    cui_logview_annotation_range *ranges;
    size_t range_count;
} ln_node;

/* ----------------------------------------------------------------------------
 *  备注层容器（lv_annotations 的定义点 —— 头文件只前置声明）
 * ----------------------------------------------------------------------------
 *  字段分四组：
 *    身份    document / serial / hover_generation
 *    数据    root / count / bytes
 *    协议    pending[16] / handler / hover_handler
 *    悬停    hover / tracking / active / since / extra / tooltip
 *
 *  extra 与 tooltip 都是 LN_TEXT+1 字节的**内联**缓冲，不是堆分配：
 *  它们每帧都可能被重写，堆分配会让"悬停"这种高频路径产生大量 malloc/free
 *  碎片。8 KiB 的固定开销换零分配，非常划算。
 * -------------------------------------------------------------------------*/
struct lv_annotations {
    uint64_t document;            /* 本视图的进程内唯一编号 */
    uint64_t serial;              /* 请求号单调递增；副作用是"作废旧回复" */
    uint64_t hover_generation;    /* 记录悬停开始时的排版世代 */

    ln_node *root;
    size_t count;                 /* 条数（不含 NULL 正文的特殊处理） */
    size_t bytes;                 /* 正文合计，用于 LN_BYTES 预算 */

    cui_logview_annotation_request pending[LN_PENDING];
    cui_logview_annotation_handler handler;
    void *handler_user;

    cui_logview_hover_handler hover_handler;
    void *hover_user;

    cui_logview_annotation_hover hover;
    bool tracking;                /* 指针停住了但还没到 350 ms */
    bool active;                  /* 已触发回调，内容可取 */
    double since;                 /* tracking 起始时间（cui_time 秒） */

    char extra[LN_TEXT + 1];      /* 业务异步补的内容 */
    char tooltip[LN_TEXT + 1];    /* 拼装好的最终提示文本 */
};

/* ============================================================================
 *  一、身份与哈希
 * ==========================================================================*/

/* 每个 view 拿一个进程内唯一编号。
 *
 * 为什么需要它：视图销毁后 malloc 很可能把同一块地址还给下一个 view。
 * 此时"指针相等"不再意味着"同一个文档"，一个迟到的异步回复会被错误地
 * 绑到新视图上 —— 这是最难查的一类 bug（内容跑到不相关的文件里）。
 * 用一个只增不减的 64 位计数器，就能把"地址复用"和"同一视图"区分开。
 *
 * 用原子自增而不是加锁：宿主可能在 worker 线程里创建 view（例如预加载
 * 一批日志），此时若用非原子计数器就是数据竞争。 */
static uint64_t ln_document(void) {
#ifdef _WIN32
    /* InterlockedIncrement64 在 x64 上是单条 lock xadd，无锁且不阻塞 */
    static volatile LONG64 serial;
    return (uint64_t)InterlockedIncrement64(&serial);
#else
    static uint64_t serial;
    return __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED);
#endif
}

/* 把 id 打散成 treap 的堆序优先级（splitmix64 的收尾三步）。
 *
 * 为什么不用 rand()：
 *   · rand() 有全局状态，多个 view 交错插入会互相影响序列；
 *   · 更重要的是 —— 同一个 id 每次必须得到同一个优先级。用户在"编辑备注"
 *     时常常是 remove(id) 再 set(id)，固定优先级能让新树形与旧树形重合，
 *     避免整棵树的 max_end 大面积重算（那会让缓存变冷）。
 *
 * 质量要求：只要 id 低位有规律（业务常用 1,2,3…），原始值当优先级会让
 * treap 退化成链。splitmix64 的混淆足够把连续整数打散到全 64 位。 */
static uint64_t ln_hash(uint64_t x) {
    x += UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

/* ============================================================================
 *  二、treap 基本操作（insert / merge / remove / rotate）
 * ==========================================================================*/

/* 重算子树摘要。旋转和递归返回路径上都要调用。
 *
 * 只维护 max_end 一个量：条数与字节数由容器根部的 count/bytes 单独记，
 * 不在节点上重复维护 —— 少一份状态就少一处"忘记更新"的可能。 */
static void ln_update(ln_node *n) {
    if (!n) return;
    n->max_end = n->end;
    if (n->left  && n->left->max_end  > n->max_end) n->max_end = n->left->max_end;
    if (n->right && n->right->max_end > n->max_end) n->max_end = n->right->max_end;
}

/* 键比较：先按 start，再按 id。
 *
 * 加 id 这一层是为了**全序**：同一个 start 上可能挂着多条备注（例如两段
 * 业务各自标了同一行的开头），只有 start 无法区分，会有节点被静默丢弃。
 * 用 (start,id) 之后任意两条备注的键都不相等，插入永不丢数据。 */
static bool ln_less(const ln_node *a, const ln_node *b) {
    return a->start < b->start || (a->start == b->start && a->id < b->id);
}

/* 单旋转。left=true 表示把右孩子提上来（左旋）。
 *
 * 不做双旋：treap 的插入用"递归 + 单旋"天然覆盖了 LL/LR/RR/RL 四种失衡，
 * 因为旋转发生在递归返回的路径上，每一层只看自己的一对父子。
 * 这也是 treap 比 AVL/红黑树短得多的原因。 */
static ln_node *ln_rotate(ln_node *root, bool left) {
    ln_node *n = left ? root->right : root->left;
    if (left) { root->right = n->left; n->left  = root; }
    else      { root->left  = n->right; n->right = root; }
    /* 先更新被压下去的旧根，再更新新根 —— 顺序反了 max_end 会算错 */
    ln_update(root);
    ln_update(n);
    return n;
}

/* 插入：BST 定位 + 堆序上浮。
 *
 * 期望深度 O(log A)。递归深度上限与实际深度一致，A=4096 时即使运气极差
 * 也在几十层，栈上完全安全（不像朴素 BST 退化成链时可能 4096 层）。 */
static ln_node *ln_insert(ln_node *root, ln_node *node) {
    if (!root) return node;
    if (ln_less(node, root)) {
        root->left = ln_insert(root->left, node);
        /* 小顶堆：孩子优先级更小就把它转上来 */
        if (root->left->priority < root->priority) root = ln_rotate(root, false);
    } else {
        root->right = ln_insert(root->right, node);
        if (root->right->priority < root->priority) root = ln_rotate(root, true);
    }
    ln_update(root);
    return root;
}

/* 合并两棵"前者所有键 < 后者所有键"的树。用于删除：
 * 删掉一个节点时，它的左右子树恰好满足这个前提，一次合并即可。
 *
 * 注意这里**只搬指针，不动 text** —— 备注正文永远跟着自己的节点走。 */
static ln_node *ln_merge(ln_node *a, ln_node *b) {
    if (!a) return b;
    if (!b) return a;
    if (a->priority < b->priority) { a->right = ln_merge(a->right, b); ln_update(a); return a; }
    b->left = ln_merge(a, b->left); ln_update(b); return b;
}

/* 从树中摘掉**已知存在**的节点（按地址比较，不重新按键查找）。
 *
 * 为什么按地址：调用方（ln_set / annotation_remove）刚刚用 ln_find 拿到
 * 节点指针，再按 (start,id) 走一遍是重复工作；而且如果期间 id 被改过，
 * 按键查找会找不到。按地址摘除是 O(log A) 且绝对正确。
 *
 * 节点内存的释放由调用方负责 —— 这样 remove 路径和"改备注"路径可以共用
 * 同一段"先摘树、后 free 旧正文"的收尾代码。 */
static ln_node *ln_remove(ln_node *root, const ln_node *node) {
    if (!root) return NULL;
    if (root == node) return ln_merge(root->left, root->right);
    if (ln_less(node, root)) root->left  = ln_remove(root->left,  node);
    else                     root->right = ln_remove(root->right, node);
    ln_update(root);
    return root;
}

/* 回收整棵树。只在 view 销毁时执行一次。
 *
 * 递归而不是迭代：树深 O(log A)，且这里已经是销毁路径，不在意常数。
 * 先递归两侧再 free 自己（后序），否则会读到已释放的子指针。 */
static void ln_free_tree(ln_node *root) {
    if (!root) return;
    ln_free_tree(root->left);
    ln_free_tree(root->right);
    free(root->text);
    free(root->ranges);
    free(root);
}

/* ============================================================================
 *  三、查询：按 id（低频）与按位置（高频）
 * ==========================================================================*/

/* 按 id 找节点 —— 全树扫描。
 *
 * 为什么不做 id → 节点 的哈希表：树里最多 4096 个节点，而按 id 的操作
 * 只有"改备注前找旧节点"和"删除前找节点"两种低频路径（用户手动操作），
 * 一次扫 4096 个指针约 2 μs，完全可以接受。为它多维护一张哈希表（还要在
 * 每次旋转/删除时同步）只会引入不一致风险。
 *
 * 高频路径是"按位置查询"，那条走下面的 ln_query，靠 max_end 剪枝。 */
static ln_node *ln_find(ln_node *root, uint64_t id) {
    if (!root || root->id == id) return root;
    ln_node *n = ln_find(root->left, id);
    return n ? n : ln_find(root->right, id);
}

/* 收集所有覆盖 at 的备注 id —— 这是整个模块唯一的高频查询。
 *
 * 剪枝规则：node->max_end <= at 说明这棵子树里**最靠右的终点**都在 at 左边，
 * 整棵子树不可能命中，直接返回。
 *
 * 另一条剪枝：只在 node->start <= at 时才需要往右走 —— 右子树所有 start
 * 都 ≥ 本节点 start，若本节点 start 已经大于 at，右边更不可能。
 *
 * 计数与写入分离：*count 统计**真实命中数**（可能大于 capacity），
 * out 只写前 capacity 个。这样调用方能知道"还有更多"，从而显示 "+N"。
 * 截断而不失败，是因为调用方（悬停提示）只需要展示 8 条就够。 */
static void ln_query(const ln_node *root, uint64_t at, uint64_t *out,
                     size_t capacity, size_t *count) {
    if (!root || root->max_end <= at) return;
    ln_query(root->left, at, out, capacity, count);
    if (root->start <= at && at < root->end) {
        if (*count < capacity) out[*count] = root->id;
        (*count)++;
    }
    if (root->start <= at) ln_query(root->right, at, out, capacity, count);
}

/* ============================================================================
 *  四、校验：预算与 UTF-8
 * ==========================================================================*/

/* 拒绝非法 UTF-8。
 *
 * 为什么必须校验（而不是"渲染时再兜底"）：
 *   · 提示框走 CUI 的文本测量，非法序列会让字宽测量得到 0 或负值，
 *     浮层宽度算错，边界翻转逻辑跟着错；
 *   · 我们的截断逻辑是"回退到字符边界"，前提是字节序列本身合法。
 *
 * 校验规则用**最短编码**（overlong）判定，比"看首字节范围"严格：
 *   C0/C1 一律拒绝（任何 UTF-8 编码里都不合法）；
 *   E0 80..9F、F0 80..8F 这类 overlong 编码通过 cp < min 检出；
 *   代理区 D800..DFFF 拒绝（WTF-8 才会出现）；
 *   上限 0x10FFFF 拒绝（5/6 字节序列）。
 * 只看字节、不看语义 —— 组件的立场是"不解释内容"，非法字符由业务自己清洗。 */
static bool ln_utf8(const char *text, size_t n) {
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)text[i++];
        if (c < 128) continue;             /* ASCII 快路径，占绝大多数 */
        unsigned need;
        uint32_t cp, min;
        if (c >= 0xc2 && c <= 0xdf)      { need = 1; cp = c & 31; min = 128;   }
        else if (c >= 0xe0 && c <= 0xef) { need = 2; cp = c & 15; min = 2048;  }
        else if (c >= 0xf0 && c <= 0xf4) { need = 3; cp = c & 7;  min = 65536; }
        else return false;                 /* 0x80..0xC1、0xF5..0xFF 都不合法 */
        if (n - i < need) return false;    /* 序列在结尾被截断 */
        while (need--) {
            c = (unsigned char)text[i++];
            if ((c & 192) != 128) return false;   /* 续字节必须是 10xxxxxx */
            cp = (cp << 6) | (c & 63);
        }
        if (cp < min || cp > 0x10ffff) return false;
        if (cp >= 0xd800 && cp <= 0xdfff) return false;
    }
    return true;
}

/* ============================================================================
 *  五、生命周期
 * ==========================================================================*/

/* 建一个空文档：不扫描文件、不预分配任何节点。
 *
 * 备注树按需增长 —— 绝大多数日志视图一条备注都没有，给它预分配 4096 个
 * 节点槽（约 300 KiB）是纯浪费。 */
cui_logview_status lv_annotations_init(cui_logview_view *v) {
    v->annotations = calloc(1, sizeof *v->annotations);
    if (!v->annotations) return CUI_LOGVIEW_NOMEM;
    v->annotations->document = ln_document();
    return CUI_LOGVIEW_OK;
}

/* 拆掉整棵树。调用后 v->annotations = NULL，所有接口都必须能容忍这个状态。
 * 宿主若还持有旧 request 去调 complete，会先被 !v->annotations 挡下。 */
void lv_annotations_destroy(cui_logview_view *v) {
    if (!v) return;
    v->card.active = 0;
    v->card.sticky = v->card.inside = false;
    v->card.hide_at = 0;
    if (!v->annotations) return;
    ln_free_tree(v->annotations->root);
    free(v->annotations);
    v->annotations = NULL;
}

/* ============================================================================
 *  六、异步标注协议（host ↔ 组件）
 * ==========================================================================*/

/* 登记业务回调。换 handler 意味着"上一批请求作废"（可能是业务模块被卸载），
 * 所以顺手清空 16 个槽 —— 但**不**动 serial：作废靠槽位清空体现，serial 只有
 * 单调递增才能保证"旧回复永远对不上新请求"。
 *
 * 槽位清空后业务方那些还活着的异步任务仍然会跑完并来 complete，
 * 届时四元组比对失败 → STALE。这是设计意图：组件不负责取消宿主的工作，
 * 只负责不认它。 */
void cui_logview_view_annotation_handler(cui_logview_view *v,
                                         cui_logview_annotation_handler handler,
                                         void *user) {
    if (!v || !v->annotations) return;     /* init 失败时静默忽略，避免空指针 */
    lv_annotations *a = v->annotations;
    a->handler = handler;
    a->handler_user = user;
    memset(a->pending, 0, sizeof a->pending);
}

/* 冻结当前非空选区，交给业务方去弹框/取值。
 *
 * 返回的 request 是**值拷贝**，宿主可以随便存、随便传线程 —— 里面没有指针。
 * 两个端点已经归一化（start < end），宿主不需要关心用户是往前拖还是往后拖。
 *
 * 槽位从 0 开始线性找空位：16 个槽的线性扫描比"环形游标"更可预测，
 * 而且先占满再阻塞的行为对宿主更直观。 */
cui_logview_status cui_logview_view_annotate(cui_logview_view *v,
                                             cui_logview_annotation_request *out) {
    if (!v || !v->annotations) return CUI_LOGVIEW_INVALID;
    lv_annotations *a = v->annotations;
    if (!a->handler) return CUI_LOGVIEW_UNSUPPORTED;   /* 没装回调 = 功能未启用 */

    /* 选区两端归一化：selection 与 caret 谁是起点取决于拖拽方向 */
    uint64_t start = v->selection < v->caret ? v->selection : v->caret;
    uint64_t end   = v->selection > v->caret ? v->selection : v->caret;
    if (start == end) return CUI_LOGVIEW_RANGE;        /* 空选区没有可标注内容 */

    for (unsigned i = 0; i < LN_PENDING; i++) {
        if (!a->pending[i].request) {
            /* request 用 ++serial 保证非零（0 是"空槽"标记），且全局单调 */
            cui_logview_annotation_request q = {a->document, ++a->serial, start, end};
            a->pending[i] = q;
            if (out) *out = q;
            /* 同步回调：宿主拿到 request 后必须立刻返回，不允许在这里
             * 调 complete（那样槽位还没算"占用完成"，逻辑上仍是合法但无意义）。
             * 更不允许在回调里销毁 view。 */
            a->handler(a->handler_user, &q);
            return CUI_LOGVIEW_OK;
        }
    }
    /* 16 个都在飞：这就是背压，让宿主的 UI 先去处理已有对话框 */
    return CUI_LOGVIEW_WOULD_BLOCK;
}

/* 业务异步完成 → 落库。
 *
 * 校验顺序很重要，先便宜后昂贵：
 *   ① 四元组比对（4 次整数比较）—— 挡住过期/伪造响应
 *   ② id 是否已存在（全树扫描）   —— 挡住重复投递
 *   ③ 真正插入（含预算与 UTF-8 校验）
 *
 * 只有插入成功才清槽位。失败（LIMIT/NOMEM/INVALID）时槽位仍然占着，
 * 宿主可以换个内容重试，或者显式 cancel —— 这样"失败"不会悄悄消耗背压额度。 */
cui_logview_status cui_logview_view_annotation_complete(cui_logview_view *v,
                                                        const cui_logview_annotation_request *q,
                                                        uint64_t id, const char *text) {
    if (!v || !q || !v->annotations) return CUI_LOGVIEW_INVALID;
    lv_annotations *a = v->annotations;
    for (unsigned i = 0; i < LN_PENDING; i++) {
        cui_logview_annotation_request *p = &a->pending[i];
        if (p->request && p->document == q->document && p->request == q->request &&
            p->start == q->start && p->end == q->end) {
            /* id 已存在 = 宿主重试了同一个回复。覆盖会改变用户已看到的内容，
             * 所以拒绝；要改内容请走 annotation_set。 */
            if (ln_find(a->root, id)) return CUI_LOGVIEW_INVALID;
            cui_logview_status status = cui_logview_view_annotation_set(v, id, q->start, q->end, text);
            if (status == CUI_LOGVIEW_OK) p->request = 0;   /* 归还槽位 */
            return status;
        }
    }
    return CUI_LOGVIEW_STALE;   /* 文档号不符 / 请求号不符 / 已被 cancel */
}

/* 外部对话框被取消 → 立刻归还槽位。
 *
 * 与 complete 的区别：这里**不校验** start/end，只认 request 号。
 * 因为这个接口的语义是"我不干了"，宽松一点更实用：宿主只要记得请求号
 * 就能把额度退回来，不必再把原始范围存一遍。 */
cui_logview_status cui_logview_view_annotation_cancel(cui_logview_view *v, uint64_t request) {
    if (!v || !request || !v->annotations) return CUI_LOGVIEW_INVALID;
    for (unsigned i = 0; i < LN_PENDING; i++) {
        if (v->annotations->pending[i].request == request) {
            v->annotations->pending[i].request = 0;
            return CUI_LOGVIEW_OK;
        }
    }
    return CUI_LOGVIEW_STALE;
}

/* ============================================================================
 *  七、同步增改 / 删除（UI 直接操作，不经对话框）
 * ==========================================================================*/

/* 两张卡片标注的实际标记文本是否相交：带自定义 ranges 看 ranges 段，
 * 否则看整段 [start,end)；半开区间只在共享非空字节时才算相交（首尾相接不算）。 */
static bool ln_card_ranges_overlap(const ln_node *n, uint64_t s, uint64_t e,
                                   const cui_logview_annotation_range *r, size_t rc) {
    if (!n->card || n->end <= s || n->start >= e) return false;
    size_t nn = n->range_count ? n->range_count : 1;
    size_t qn = rc ? rc : 1;
    for (size_t i = 0; i < nn; i++) {
        uint64_t a0 = n->range_count ? n->ranges[i].start : n->start;
        uint64_t a1 = n->range_count ? n->ranges[i].end : n->end;
        for (size_t j = 0; j < qn; j++) {
            uint64_t b0 = rc ? r[j].start : s;
            uint64_t b1 = rc ? r[j].end : e;
            if (a0 < b1 && b0 < a1) return true;
        }
    }
    return false;
}

/* 遍历与新卡片标记区间相交的其它卡片（跳过 skip_id 自身与普通备注）。
 * out == NULL 时只统计 hits 与 bytes；否则把节点指针写进 out（容量 cap）。
 * 剪枝依据：子树 max_end <= s 时整棵子树都在新区间左侧；BST 右子树键均 >= 当前
 * start，故当前 start >= e 时右子树全部 >= e，不必再进。 */
static void ln_overlap_walk(ln_node *root, uint64_t skip_id, uint64_t s, uint64_t e,
                            const cui_logview_annotation_range *r, size_t rc,
                            size_t *hits, size_t *bytes, ln_node **out, size_t cap) {
    if (!root || root->max_end <= s) return;
    ln_overlap_walk(root->left, skip_id, s, e, r, rc, hits, bytes, out, cap);
    if (root->start < e && root->card && root->id != skip_id &&
        ln_card_ranges_overlap(root, s, e, r, rc)) {
        if (out && *hits < cap) out[*hits] = root;
        if (bytes) *bytes += root->bytes;
        (*hits)++;
    }
    if (root->start < e)
        ln_overlap_walk(root->right, skip_id, s, e, r, rc, hits, bytes, out, cap);
}

/* 增改一条备注的实现（旧式备注与卡片标注共用）。
 *
 * "原子式增改"的含义：新节点（含正文拷贝与 ranges、待摘除重叠节点表）**全部
 * 分配成功之后**才拆旧节点与自动取消重叠卡片。反过来的话，一旦 malloc 失败就会
 * 得到"旧标注已经删掉、新内容没写进去"的状态。现在任何失败都保持原样。
 *
 * 预算检查里减去 old->bytes 与被自动取消卡片所占的字节数是必要的：替换/重叠
 * 替换会释放这些旧占用，否则"把 1 MiB 备注改成另一段 1 MiB"或满额重叠替换会误判超限。
 *
 * 成功路径最后做三件事：标脏概览、作废悬停（内容变了，正在显示的提示是旧的）、
 * 返回 OK。作废悬停不需要等下一帧 —— 提示框里的文字必须是新内容。
 *
 * card=true 走标注卡片路径：text 必须是非空 UTF-8（空内容没有可显示的卡片），
 * dx/dy 必须是有限值；创建后把 v->card.active 指向它并要求保持显示（sticky），
 * 于是"确认对话框 → 卡片立刻出现在选中行上方"不需要宿主再做任何事。 */
static cui_logview_status ln_set(cui_logview_view *v, uint64_t id,
                                 uint64_t start, uint64_t end, const char *text,
                                 bool card, const cui_logview_annotation_card *spec,
                                 const cui_logview_annotation_range *ranges, size_t range_count) {
    if (!v || !v->annotations || !id || start >= end) return CUI_LOGVIEW_INVALID;
    if (end > v->info.size) return CUI_LOGVIEW_INVALID;   /* 区间必须落在已知文件长度内 */

    lv_annotations *a = v->annotations;
    ln_node *old = ln_find(a->root, id);
    size_t bytes = text ? strlen(text) : 0;
    if (card && (!text || !bytes)) return CUI_LOGVIEW_INVALID;
    /* 卡片偏移必须是有限数：NaN/Inf 写进树里会让后续的夹取与绘制全变成 NaN */
    if (card && spec && (!isfinite(spec->dx) || !isfinite(spec->dy))) return CUI_LOGVIEW_INVALID;
    if (range_count && !card) return CUI_LOGVIEW_INVALID;
    if (range_count > LN_RANGES_MAX) return CUI_LOGVIEW_LIMIT;
    for (size_t i = 0; i < range_count; i++) {
        if (ranges[i].start >= ranges[i].end) return CUI_LOGVIEW_INVALID;
        if (ranges[i].start < start || ranges[i].end > end) return CUI_LOGVIEW_INVALID;
    }

    /* 卡片标注自动取消重叠：找出实际标记文本相交的其它卡片（普通备注不受影响）。
     * 只统计不摘树，预算按摘除后的占用算；真正摘树放到新节点分配成功之后。 */
    size_t victim_hits = 0, victim_bytes = 0;
    if (card)
        ln_overlap_walk(a->root, id, start, end, ranges, range_count,
                        &victim_hits, &victim_bytes, NULL, 0);

    /* 三条红线：单条、合计、条数。用减法把"改"与重叠替换里释放的旧占用都扣掉 */
    uint64_t after_bytes = (uint64_t)a->bytes - (uint64_t)victim_bytes -
                           (uint64_t)(old ? old->bytes : 0) + (uint64_t)bytes;
    uint64_t after_count = (uint64_t)a->count - (uint64_t)victim_hits + (old ? 0u : 1u);
    if (bytes > LN_TEXT || after_bytes > LN_BYTES || after_count > LN_MAX)
        return CUI_LOGVIEW_LIMIT;

    if (text && !ln_utf8(text, bytes)) return CUI_LOGVIEW_INVALID;

    /* 先分配 —— 分配阶段失败可以安然返回，什么都没改 */
    ln_node *node = calloc(1, sizeof *node);
    if (!node) return CUI_LOGVIEW_NOMEM;
    if (text) {
        node->text = malloc(bytes + 1);
        if (!node->text) { free(node); return CUI_LOGVIEW_NOMEM; }
        memcpy(node->text, text, bytes + 1);   /* bytes+1：连结尾 NUL 一起拷 */
    }
    if (range_count) {
        node->ranges = malloc(sizeof *node->ranges * range_count);
        if (!node->ranges) { free(node->text); free(node); return CUI_LOGVIEW_NOMEM; }
        memcpy(node->ranges, ranges, sizeof *node->ranges * range_count);
        node->range_count = range_count;
    }
    node->id = id;
    node->start = start;
    node->end = node->max_end = end;
    node->bytes = bytes;
    node->priority = ln_hash(id);   /* 固定优先级：同 id 重建得到同树形 */
    node->card = card;
    if (card) {
        node->pinned = spec ? spec->pinned : false;
        node->dx = spec && isfinite(spec->dx) ? spec->dx : 0.0f;
        node->dy = spec && isfinite(spec->dy) ? spec->dy : 0.0f;
    }

    /* 与旧备注/重叠卡片有关的一切分配都在此之前完成；此后不再失败 */
    ln_node **victims = NULL;
    if (victim_hits) {
        victims = (ln_node **)malloc(victim_hits * sizeof *victims);
        if (!victims) {
            free(node->text);
            free(node->ranges);
            free(node);
            return CUI_LOGVIEW_NOMEM;
        }
        size_t filled = 0, dummy_bytes = 0;
        ln_overlap_walk(a->root, id, start, end, ranges, range_count,
                        &filled, &dummy_bytes, victims, victim_hits);
        if (filled < victim_hits) victim_hits = filled;
    }

    /* 新节点就绪，现在才拆旧的（同 id 旧节点 + 标记区间相交的其它卡片） */
    if (old) {
        a->root = ln_remove(a->root, old);
        a->bytes -= old->bytes;
        free(old->text);
        free(old->ranges);
        free(old);
    } else {
        a->count++;    /* 只有新增才动条数；替换时条数不变 */
    }
    for (size_t i = 0; i < victim_hits; i++) {
        ln_node *victim = victims[i];
        if (!victim) continue;
        a->root = ln_remove(a->root, victim);
        a->bytes -= victim->bytes;
        a->count--;
        free(victim->text);
        free(victim->ranges);
        free(victim);
    }
    free(victims);
    a->root = ln_insert(a->root, node);
    a->bytes += bytes;
    v->overview.dirty = true;   /* 让概览轨道下一帧重建 */
    /* 内容变了：正在显示的悬停提示必须消失，否则会照着旧文案继续画 */
    a->serial++;
    a->tracking = a->active = false;
    memset(&a->hover, 0, sizeof a->hover);
    a->extra[0] = a->tooltip[0] = 0;
    if (card) {
        /* 新卡片立刻显示；sticky 让它在指针尚未移入/移出之前一直保留 */
        v->card.active = id;
        v->card.sticky = true;
        v->card.inside = false;
        v->card.hide_at = 0;
    } else if (v->card.active == id) {
        v->card.active = 0;
        v->card.sticky = false;
        v->card.hide_at = 0;
    }
    return CUI_LOGVIEW_OK;
}

cui_logview_status cui_logview_view_annotation_set(cui_logview_view *v, uint64_t id,
                                                   uint64_t start, uint64_t end,
                                                   const char *text) {
    return ln_set(v, id, start, end, text, false, NULL, NULL, 0);
}

cui_logview_status cui_logview_view_annotation_set_card(cui_logview_view *v, uint64_t id,
                                                        uint64_t start, uint64_t end,
                                                        const char *text,
                                                        const cui_logview_annotation_card *card) {
    return ln_set(v, id, start, end, text, true, card, NULL, 0);
}

cui_logview_status cui_logview_view_annotation_set_card_ranges(cui_logview_view *v, uint64_t id,
                                                               uint64_t start, uint64_t end,
                                                               const char *text,
                                                               const cui_logview_annotation_card *card,
                                                               const cui_logview_annotation_range *ranges,
                                                               size_t range_count) {
    if (range_count && !ranges) return CUI_LOGVIEW_INVALID;
    return ln_set(v, id, start, end, text, true, card, ranges, range_count);
}

/* 修改已有卡片标注的 pinned / 偏移。不改树结构、不动正文、不改变预算，
 * 所以这里不做任何分配；id 不是卡片标注时返回 INVALID（旧式备注没有卡片）。 */
cui_logview_status cui_logview_view_annotation_card_set(cui_logview_view *v, uint64_t id,
                                                        const cui_logview_annotation_card *card) {
    if (!v || !v->annotations || !id || !card) return CUI_LOGVIEW_INVALID;
    ln_node *node = ln_find(v->annotations->root, id);
    if (!node) return CUI_LOGVIEW_NOT_FOUND;
    if (!node->card) return CUI_LOGVIEW_INVALID;
    node->pinned = card->pinned;
    if (isfinite(card->dx)) node->dx = card->dx;
    if (isfinite(card->dy)) node->dy = card->dy;
    return CUI_LOGVIEW_OK;
}

bool cui_logview_view_annotation_card_get(cui_logview_view *v, uint64_t id,
                                          cui_logview_annotation_card *card) {
    if (!v || !v->annotations || !id || !card) return false;
    ln_node *node = ln_find(v->annotations->root, id);
    if (!node || !node->card) return false;
    card->pinned = node->pinned;
    card->dx = node->dx;
    card->dy = node->dy;
    return true;
}

/* 删除一条备注。
 *
 * 只动备注树：不改正文、不动光标、不碰搜索索引。所以结果面板、同词高亮、
 * 滚动位置全都不受影响 —— 这是"备注是旁挂数据"的直接体现。 */
cui_logview_status cui_logview_view_annotation_remove(cui_logview_view *v, uint64_t id) {
    if (!v || !v->annotations) return CUI_LOGVIEW_INVALID;
    lv_annotations *a = v->annotations;
    ln_node *node = ln_find(a->root, id);
    if (!node) return CUI_LOGVIEW_NOT_FOUND;
    a->root = ln_remove(a->root, node);
    a->bytes -= node->bytes;
    a->count--;
    free(node->text);
    free(node->ranges);
    free(node);
    v->overview.dirty = true;
    if (v->card.active == id) { v->card.active = 0; v->card.sticky = false; v->card.inside = false; v->card.hide_at = 0; }
    /* 与 set 同样的收尾：提示内容已失效 */
    a->serial++;
    a->tracking = a->active = false;
    memset(&a->hover, 0, sizeof a->hover);
    a->extra[0] = a->tooltip[0] = 0;
    return CUI_LOGVIEW_OK;
}

/* ============================================================================
 *  七之二、标注卡片查询/修改（view.c 绘制与交互用）
 * ==========================================================================*/

/* 收集 start ∈ [lo, hi) 的卡片标注（按树的中序，即文本位置升序）。
 *
 * 只按 start 过滤而不是区间相交：卡片锚在"选中文本首行左上角"，start 不在
 * 可见范围内就说明锚点行已经滚出屏幕，按约定不绘制。用 (start,id) 的全序
 * 做 BST 剪枝：start >= hi 时整棵右子树都越界，只走左边。 */
static void ln_collect_cards(const ln_node *n, uint64_t lo, uint64_t hi,
                             lv_annotation_card_ref *out, size_t capacity, size_t *count) {
    if (!n || n->start >= hi) {
        if (n) ln_collect_cards(n->left, lo, hi, out, capacity, count);
        return;
    }
    ln_collect_cards(n->left, lo, hi, out, capacity, count);
    if (n->start >= lo && n->card) {
        if (*count < capacity) {
            lv_annotation_card_ref *r = &out[*count];
            r->id = n->id;
            r->start = n->start;
            r->end = n->end;
            r->text = n->text ? n->text : "";
            r->pinned = n->pinned;
            r->dx = n->dx;
            r->dy = n->dy;
            r->ranges = n->ranges;
            r->range_count = n->range_count;
        }
        (*count)++;
    }
    ln_collect_cards(n->right, lo, hi, out, capacity, count);
}

size_t lv_annotations_cards(cui_logview_view *v, uint64_t lo, uint64_t hi,
                            lv_annotation_card_ref *out, size_t capacity) {
    if (!v || !v->annotations || (!out && capacity)) return 0;
    size_t count = 0;
    if (lo < hi) ln_collect_cards(v->annotations->root, lo, hi, out, capacity, &count);
    return count;
}

bool lv_annotations_card(cui_logview_view *v, uint64_t id, lv_annotation_card_ref *out) {
    if (!v || !v->annotations || !id || !out) return false;
    ln_node *n = ln_find(v->annotations->root, id);
    if (!n || !n->card) return false;
    out->id = n->id;
    out->start = n->start;
    out->end = n->end;
    out->text = n->text ? n->text : "";
    out->pinned = n->pinned;
    out->dx = n->dx;
    out->dy = n->dy;
    out->ranges = n->ranges;
    out->range_count = n->range_count;
    return true;
}

cui_logview_status lv_annotations_card_write(cui_logview_view *v, uint64_t id,
                                             bool pinned, float dx, float dy) {
    if (!v || !v->annotations || !id) return CUI_LOGVIEW_INVALID;
    ln_node *n = ln_find(v->annotations->root, id);
    if (!n) return CUI_LOGVIEW_NOT_FOUND;
    if (!n->card) return CUI_LOGVIEW_INVALID;
    n->pinned = pinned;
    if (isfinite(dx)) n->dx = dx;
    if (isfinite(dy)) n->dy = dy;
    return CUI_LOGVIEW_OK;
}

/* 查询覆盖某偏移的全部备注 id（宿主用途：右键菜单列出"这一段有哪些标记"）。
 * 返回真实总数，可能大于 capacity —— 调用方据此判断是否被截断。 */
size_t cui_logview_view_annotations_at(cui_logview_view *v, uint64_t offset,
                                       uint64_t *out, size_t capacity) {
    if (!v || !v->annotations || (!out && capacity)) return 0;
    size_t count = 0;
    ln_query(v->annotations->root, offset, out, capacity, &count);
    return count;
}

/* 是否存在覆盖该偏移的备注 —— 绘制下划线时的 **逐字素** 热路径。
 *
 * 故意不复用 ln_query：
 *   · 一个字素一个调用，一行 200 个字素就是 200 次；
 *   · ln_query 要写 out 数组、统计总数，而这些在这里全是无用功。
 *
 * 改写成"沿一条路径下降"的迭代版本：因为只要**存在性**，命中第一个就返回。
 * 每层仍然用 max_end 剪枝，所以平均还是 O(log A)，但没有递归和数组写入。
 *
 * 向左优先（left 命中就继续左）能让"同一起点上叠了很多条"的情况更快命中。 */
/* 该节点是否在 at 处生效：普通备注看 [start,end)；卡片带自定义区间时只看区间。 */
static bool ln_node_hit(const ln_node *n, uint64_t at) {
    if (!n || at < n->start || at >= n->end) return false;
    if (n->card && n->range_count) {
        for (size_t i = 0; i < n->range_count; i++)
            if (at >= n->ranges[i].start && at < n->ranges[i].end) return true;
        return false;
    }
    return true;
}

bool lv_annotations_contains(cui_logview_view *v, uint64_t offset) {
    if (!v || !v->annotations) return false;
    ln_node *n = v->annotations->root;
    while (n && n->max_end > offset) {
        if (n->start <= offset && offset < n->end && ln_node_hit(n, offset)) return true;
        /* 左子树范围内还有可能命中才往左，否则一定是右边 */
        if (n->left && n->left->max_end > offset) n = n->left;
        else n = n->right;
    }
    return false;
}

/* 覆盖 offset 的备注类型掩码（按需查询：直线下划线 / 波浪下划线）。
 *
 * 不能像 lv_annotations_contains 那样命中一条就返回：同一段文字上可以同时
 * 压着普通备注和卡片标注，两种下划线都要画。但仍保留 max_end 剪枝，且凑齐
 * 两种后立刻停（*mask == 3），所以常见情况下只比 contains 多走几个节点。 */
static void ln_marks(const ln_node *n, uint64_t at, unsigned *mask) {
    if (!n || *mask == 3 || n->max_end <= at) return;
    if (n->left && n->left->max_end > at) ln_marks(n->left, at, mask);
    if (n->start <= at && at < n->end && ln_node_hit(n, at)) *mask |= n->card ? 2u : 1u;
    if (n->start <= at && *mask != 3) ln_marks(n->right, at, mask);
}

unsigned lv_annotations_marks(cui_logview_view *v, uint64_t offset) {
    if (!v || !v->annotations) return 0;
    unsigned mask = 0;
    ln_marks(v->annotations->root, offset, &mask);
    return mask;
}

/* 收集覆盖 at 的卡片标注 id。优先返回当前 active 卡片（避免悬停在重叠卡片
 * 上时目标突然跳到另一条），其中 preferred 记录"active 卡片确实覆盖 at"。 */
static void ln_card_at(const ln_node *n, uint64_t at, uint64_t prefer,
                       uint64_t *found, bool *preferred) {
    if (!n || n->max_end <= at) return;
    ln_card_at(n->left, at, prefer, found, preferred);
    if (n->start <= at && at < n->end && n->card && ln_node_hit(n, at)) {
        if (n->id == prefer) *preferred = true;
        if (!*found) *found = n->id;
    }
    if (n->start <= at) ln_card_at(n->right, at, prefer, found, preferred);
}

uint64_t lv_annotations_card_at(cui_logview_view *v, uint64_t offset) {
    if (!v || !v->annotations) return 0;
    uint64_t found = 0;
    bool preferred = false;
    ln_card_at(v->annotations->root, offset, v->card.active, &found, &preferred);
    return preferred ? v->card.active : found;
}

/* ============================================================================
 *  八、悬停状态机与提示文本
 * ==========================================================================*/

/* 作废悬停（内部工具）。
 *
 * 三个动作必须一起做，缺一个都会留下脏状态：
 *   serial++  让在飞的 hover 回调回复变成 STALE
 *   tracking/active=false  让下一帧重新开始计时
 *   memset hover + 清空两个缓冲  让 lv_annotations_tooltip 立刻返回 NULL
 *
 * 调用点：指针离开字素、偏移变化、世代变化、备注增删、handler 更换、
 * 以及"显式导航"（键盘滚动/跳转）—— 后者在 view.c 里通过
 * lv_annotations_clear_hover 触发，因为键盘操作时指针没动，
 * 光靠 hover(valid=false) 是不成立的。 */
static void ln_invalidate(lv_annotations *a) {
    a->serial++;
    a->tracking = a->active = false;
    memset(&a->hover, 0, sizeof a->hover);
    a->extra[0] = a->tooltip[0] = 0;
}

/* 显式导航时立刻失效悬停。
 *
 * 场景：用户按 PageDown 翻页，指针可能还停在同一屏幕坐标上，但底下的字
 * 已经换了一整屏。此时若不作废，提示框会继续显示"上一屏那条备注"的内容，
 * 而且因为偏移没变，计时不会重来 —— 用户会看到明显错误的提示。
 * view.c 在每个会改变 v->generation 或滚动位置的操作后都会调这里。 */
void lv_annotations_clear_hover(cui_logview_view *v) {
    if (v && v->annotations) ln_invalidate(v->annotations);
}

/* 登记悬停回调（可选）。
 *
 * 有回调的场合：备注正文是 NULL（只占位），详细内容要临时去查（例如去
 * 数据库取完整错误码说明）。此时 350 ms 到点后先弹一个"Loading annotation..."，
 * 再回调业务；业务算完调 hover_complete 把文字塞进 extra，下一帧提示就更新了。
 *
 * 换 handler 要作废当前悬停：旧 handler 的回复已经没有接收方了。 */
void cui_logview_view_hover_handler(cui_logview_view *v,
                                    cui_logview_hover_handler handler, void *user) {
    if (!v || !v->annotations) return;
    v->annotations->hover_handler = handler;
    v->annotations->hover_user = user;
    ln_invalidate(v->annotations);
}

/* 业务异步补内容。
 *
 * 只接受"当前这一个"悬停请求 —— 五个字段全部比对：
 *   document    视图身份（防地址复用）
 *   request     悬停请求号（防旧回复）
 *   offset      偏移（防用户已经移开了）
 *   hover_generation 排版世代（防折行变化导致坐标失效）
 *   a->active   悬停是否仍然有效（防已经离开）
 *
 * 为什么不能"宽松接受"：提示框位置由当前悬停的字素决定，如果接受了一个
 * 已经过期的内容，用户会看到 A 处的说明出现在 B 处 —— 比不显示更糟。 */
cui_logview_status cui_logview_view_hover_complete(cui_logview_view *v,
                                                   const cui_logview_annotation_hover *q,
                                                   const char *text) {
    if (!v || !q || !text || !v->annotations) return CUI_LOGVIEW_INVALID;
    lv_annotations *a = v->annotations;
    if (!a->active || q->document != a->document || q->request != a->hover.request ||
        q->offset != a->hover.offset || a->hover_generation != v->generation)
        return CUI_LOGVIEW_STALE;

    size_t bytes = strlen(text);
    if (bytes > LN_TEXT) return CUI_LOGVIEW_LIMIT;   /* 不截断：让业务自己决定 */
    if (!ln_utf8(text, bytes)) return CUI_LOGVIEW_INVALID;
    memcpy(a->extra, text, bytes + 1);
    return CUI_LOGVIEW_OK;
}

/* 悬停主状态机 —— 每帧由 view.c 的 lv_annotation_ui() 调用一次。
 *
 * 参数：
 *   valid   指针是否**正好**落在某个字素矩形内（行尾空白/行号栏都算 false）
 *   offset  命中的字素起始字节偏移（valid=false 时忽略）
 *   now     cui_time() 秒
 *
 * 注意 view.c 在"指针压在提示框自己身上"时根本不会调本函数（held 逻辑），
 * 于是这里的状态自然冻结，提示框不会因为鼠标移向它而消失。 */
void lv_annotations_hover(cui_logview_view *v, bool valid, uint64_t offset, double now) {
    if (!v || !v->annotations) return;
    lv_annotations *a = v->annotations;

    if (!valid) {
        /* 只在"本来在跟踪"时才作废：避免每帧对空状态做 memset（悬停框外
         * 移动鼠标是最常见的状态，这条提前返回省掉大量无谓工作） */
        if (a->tracking) ln_invalidate(a);
        return;
    }

    if (!a->tracking || a->hover.offset != offset || a->hover_generation != v->generation) {
        /* 三件事任一成立就重新计时：
         *   本来没在跟踪 / 换了字素 / 排版变了（同偏移已不是同一个位置） */
        ln_invalidate(a);
        a->tracking = true;
        a->hover.offset = offset;
        a->hover_generation = v->generation;
        a->since = now;
        return;
    }

    /* 同一偏移、同一世代，且已经停够 350 ms → 正式触发一次 */
    if (!a->active && now - a->since >= LN_HOLD) {
        /* 只收集前 8 个 id：提示框再多也看不清，而 total 保留真实值
         * 用于显示 "... (+N annotations)" */
        a->hover.total = cui_logview_view_annotations_at(v, offset, a->hover.ids, LN_HOVERED);
        a->hover.count = a->hover.total < LN_HOVERED ? a->hover.total : LN_HOVERED;
        a->hover.document = a->document;
        a->hover.request = ++a->serial;   /* 每轮悬停一个新请求号 */
        a->active = true;
        /* 只在这个时刻回调一次 —— 不是每帧。业务方可以放心在里面起异步任务。
         * 若备注正文自己就够用（count>0 且 text 非 NULL），宿主可以不装
         * hover_handler，此时提示框直接显示备注正文，零回调开销。 */
        if (a->hover.count && a->hover_handler)
            a->hover_handler(a->hover_user, &a->hover);
    }
}

/* 有界追加，超限时截断到字符边界并补 "..."。
 *
 * 三个细节：
 *   ① room 是"剩余可写字节数"，写作位置是 buffer+used，结尾要维护 NUL；
 *   ② 截断点回退：UTF-8 续字节形如 10xxxxxx（(c & 192) == 128），
 *      往前退到不是续字节的位置，就落在字符起点上；
 *   ③ room < 4 时直接放弃 —— 塞不下 "..." 又塞不下任何完整字符，
 *      硬写会把结尾 NUL 挤掉。 */
static void ln_append(char *buffer, const char *text) {
    size_t used = strlen(buffer);
    size_t n = strlen(text);
    size_t room = LN_TEXT - used;
    if (n <= room) { memcpy(buffer + used, text, n + 1); return; }   /* 含 NUL */
    if (room < 4) return;
    n = room - 4;                                  /* 给 "..." 留 3 字节 + NUL */
    while (n && ((unsigned char)text[n] & 192) == 128) n--;   /* 回退到字符边界 */
    memcpy(buffer + used, text, n);
    memcpy(buffer + used + n, "...", 4);
}

/* 拼装当前提示文本；没有可显示内容时返回 NULL。
 *
 * 拼装顺序：命中备注正文（最多 8 条，空行分隔）→ 业务补的 extra →
 *           "... (+N annotations)" → 兜底的 "Loading annotation..."。
 *
 * 每次调用都会**重写** a->tooltip。返回值指向内部缓冲，只在下次调用前有效 ——
 * 这就是为什么返回 const 且文档里写明"不要存"。也不做线程安全：只在 UI 线程用。
 *
 * 最后一个兜底很关键：备注正文全是 NULL（纯占位）且 handler 还没回，
 * 若返回 NULL 就什么也不显示，用户会以为悬停功能坏了。显示 "Loading..."
 * 明确告诉他"正在取"。 */
const char *lv_annotations_tooltip(cui_logview_view *v) {
    if (!v || !v->annotations) return NULL;
    lv_annotations *a = v->annotations;
    a->tooltip[0] = 0;
    /* 世代不符 = 排版已变，这个悬停位置在新的排版下不再对应鼠标位置 */
    if (!a->active || !a->hover.count || a->hover_generation != v->generation) return NULL;

    for (size_t i = 0; i < a->hover.count; i++) {
        ln_node *n = ln_find(a->root, a->hover.ids[i]);
        /* 卡片标注由 view.c 的悬浮卡片接管显示；这里跳过，免得同一段文字
         * 同时弹出旧提示框与新卡片。 */
        if (!n || n->card || !n->text || !n->text[0]) continue;    /* 纯占位/卡片备注跳过 */
        if (a->tooltip[0]) ln_append(a->tooltip, "\n\n");  /* 多条之间空一行 */
        ln_append(a->tooltip, n->text);
    }

    /* 业务异步补的内容接在后面，与备注正文之间同样空一行 */
    if (a->extra[0]) {
        if (a->tooltip[0]) ln_append(a->tooltip, "\n\n");
        ln_append(a->tooltip, a->extra);
    }

    /* 明确报告"被截断"：用户必须知道提示框不是全部内容 */
    if (a->hover.total > LN_HOVERED) {
        char more[LN_MORE];
        snprintf(more, sizeof more, "\n... (+%llu annotations)",
                 (unsigned long long)(a->hover.total - LN_HOVERED));
        ln_append(a->tooltip, more);
    }

    /* 什么内容都没有但有回调 → 说明内容还在路上 */
    if (!a->tooltip[0] && a->hover_handler) ln_append(a->tooltip, "Loading annotation...");
    return a->tooltip[0] ? a->tooltip : NULL;
}

/* ============================================================================
 *  九、概览（左轨道）备注分布
 * ==========================================================================*/

/* 区间 → 差分桶。
 *
 * 把 [start,end) 折算成 [a,b] 两个桶下标（end 用 end-1 参与计算，
 * 因为区间是半开的；空区间 start==end 时退化成只点 start 一个桶）。
 * delta[a]++ / delta[b+1]-- 之后一次前缀和就是"这个桶里有没有备注"。
 *
 * 为什么用差分而不是"每个桶去查一次树"：1024 桶 × 每条 O(log A) 是
 * O(B log A)；差分是 O(A + B)。备注多时差一个数量级。
 *
 * b+1 可能等于 CUI_LOGVIEW_OVERVIEW_BINS（当 b 是最后一桶），
 * 所以 delta 必须开 BINS+1 个元素。 */
static void ln_overview_ranges(ln_node *node, uint64_t size, int *delta) {
    if (!node) return;
    ln_overview_ranges(node->left, size, delta);
    if (node->card && node->range_count) {
        for (size_t i = 0; i < node->range_count; i++) {
            uint64_t rs = node->ranges[i].start, re = node->ranges[i].end;
            if (rs > size) continue;
            unsigned a = lv_overview_bin(size, rs);
            unsigned b = lv_overview_bin(size, re > rs ? re - 1 : rs);
            delta[a]++;
            delta[b + 1]--;
        }
    } else if (node->start <= size) {
        unsigned a = lv_overview_bin(size, node->start);
        unsigned b = lv_overview_bin(size, node->end > node->start ? node->end - 1 : node->start);
        delta[a]++;
        delta[b + 1]--;
    }
    ln_overview_ranges(node->right, size, delta);
}

/* 生成 1024 个布尔桶，交给 view.c 的概览绘制。
 *
 * 只在 v->overview.dirty 被置起时调用（备注增删），**不在每帧跑**：
 * 4096 条 × 遍历 × 1024 桶，每帧做一次就是几毫秒的事，足以让滚动掉帧。
 *
 * view 没有备注层（init 失败）时也要把 bins 全部写 false —— 否则调用方会
 * 读到上一轮的脏数据，轨道上留下幽灵点。 */
void lv_annotations_overview(cui_logview_view *v, bool *bins) {
    int delta[CUI_LOGVIEW_OVERVIEW_BINS + 1] = {0};
    int active = 0;

    if (v && v->annotations) {
        ln_overview_ranges(v->annotations->root, v->info.size, delta);
        for (unsigned i = 0; i < CUI_LOGVIEW_OVERVIEW_BINS; i++) {
            active += delta[i];
            bins[i] = active > 0;   /* 重叠区间：计数回落前一直为真 */
        }
        return;
    }
    for (unsigned i = 0; i < CUI_LOGVIEW_OVERVIEW_BINS; i++) bins[i] = false;
}
