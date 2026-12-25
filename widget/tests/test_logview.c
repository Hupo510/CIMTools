/* ============================================================================
 *  test_logview.c —— cui_logview 数据层的无窗口自检
 * ----------------------------------------------------------------------------
 *  一、为什么只测数据层
 * ----------------------------------------------------------------------------
 *  整个组件分成两半：
 *
 *      数据层   store / scan / note    纯逻辑：文件、索引、搜索、备注
 *      渲染层   layout / view / find   依赖 cui_ctx + 真实字体 + GPU 表面
 *
 *  渲染层没有窗口就没有可信的测试结果（字体度量会退化、D3D 表面不存在），
 *  所以它们由 demo 程序人工验收。数据层则可以完全脱离 CUI：不建 ctx、不开窗口，
 *  十几毫秒跑完，适合放进提交前的自检。
 *
 *  这也正好验证重构时的分层是否**真的**解耦 —— 如果哪天有人在 store.c 里
 *  塞进一个 cui_draw_text，这个测试立刻链接不过。
 *
 *  二、覆盖范围
 * ----------------------------------------------------------------------------
 *      A  文件层：追加 / 索引 / 行边界（LF、CRLF、末尾无换行）/ 偏移反查
 *      B  异步 worker：OPEN 完成、READ 取回、LINE_AT、stop/destroy 顺序
 *      C  搜索：大小写敏感、全词、正则三种规则；合并索引、计数、排序、rank
 *      D  备注层：区间查询、重叠、预算上限、UTF-8 拒绝、原子替换、异步协议
 *      E  悬停状态机：350 ms 去抖、偏移变化重计时、提示文本拼装、作废
 *      F  标注卡片：默认参数、覆盖掩码、区间查询、active 优先级、旧悬停隔离
 *
 *  三、断言风格
 * ----------------------------------------------------------------------------
 *  不用 assert：assert 在 Release 下会被 NDEBUG 编译掉，而这个测试要在
 *  /O2 /DNDEBUG 下也能跑。所以自己记 g_pass / g_fail，最后把失败数当作
 *  进程退出码，脚本里 `if errorlevel 1` 就能拦住。
 *
 *  四、临时文件
 * ----------------------------------------------------------------------------
 *  固定在当前目录建 test_logview.tmp，每次先删。不写 %TEMP%：测试结束要能
 *  顺手看一眼文件内容，路径越直观越好。
 * ==========================================================================*/

/* 备注层测试要直接构造一个 view（不经过 cui_ctx），因此需要内部视图
 * 结构与内部原型，包含内部头文件即可。 */
#include "cui_logview_internal.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

/* ----------------------------------------------------------------------------
 *  断言与计数
 * -------------------------------------------------------------------------*/
static int g_pass, g_fail;

/* 记一条结果。what 用中文，方便对照代码里的功能块名字；
 * 失败时带上行号 —— 自检失败最常见的场景是"改了实现，忘了改断言"。 */
static void check(int condition, const char *what, int line) {
    if (condition) {
        g_pass++;
    } else {
        g_fail++;
        printf("  FAIL  %-56s (line %d)\n", what, line);
    }
}
#define OK(cond, what) check((cond) ? 1 : 0, (what), __LINE__)

/* 分节标题，让输出能一眼看出卡在哪一段 */
static void section(const char *title) { printf("\n[%s]\n", title); }

/* ----------------------------------------------------------------------------
 *  待测文件内容（24 字节，恰好覆盖三种行尾）
 * ----------------------------------------------------------------------------
 *      line0\n      6   → 行 0  [0,5)   LF 结尾
 *      line1\r\n    7   → 行 1  [6,11)  CRLF，range 要剥掉 CR
 *      line2\r\n    7   → 行 2  [13,18)
 *      last         4   → 行 3  [20,24) 末尾没有换行
 *  共 3 个 LF → 4 行。 */
static const char k_content[] = "line0\nline1\r\nline2\r\nlast";
#define CONTENT_SIZE 24
/* 文件层测试末尾追加了 "\nx"，所以后续阶段看到的长度是 26 */
#define CONTENT_FINAL (CONTENT_SIZE + 2)

/* ----------------------------------------------------------------------------
 *  轮询一个 worker 任务直到终态
 * ----------------------------------------------------------------------------
 *  worker 的所有任务都是异步的，测试里必须等。上限 3 秒足够：这里读的文件
 *  不到 1 KiB，慢只可能是线程没起来。返回最终 status（PENDING 表示超时）。 */
static cui_logview_status wait_task(cui_logview_worker *w, uint64_t id, cui_logview_progress *out) {
    cui_logview_progress p;
    for (int i = 0; i < 3000; i++) {
        if (cui_logview_worker_progress(w, id, &p) == CUI_LOGVIEW_OK && p.state == CUI_LOGVIEW_TASK_DONE) {
            if (out) *out = p;
            return p.status;
        }
        Sleep(1);
    }
    return CUI_LOGVIEW_PENDING;
}

/* ----------------------------------------------------------------------------
 *  轮询搜索器直到索引前沿追上已提交长度
 * ----------------------------------------------------------------------------
 *  判定条件是 committed_end >= size，而不是"running 变 false"：
 *  refresh 之后到扫描真正开始之间有一小段 running 仍为 false 的窗口，
 *  只看 running 会提前返回，读到空结果。 */
static cui_logview_status wait_search(cui_logview_search *s, uint64_t size) {
    cui_logview_search_state st;
    for (int i = 0; i < 2000; i++) {
        cui_logview_search_get_state(s, &st);
        if (st.status != CUI_LOGVIEW_PENDING && st.status != CUI_LOGVIEW_OK) return st.status;
        if (!st.running && st.committed_end >= size) return st.status;
        if (!st.running && st.scanned_end >= size) return st.status;
        Sleep(1);
    }
    printf("        搜索超时：running=%d status=%d committed=%llu scanned=%llu 期望=%llu\n",
           (int)st.running, (int)st.status, (unsigned long long)st.committed_end,
           (unsigned long long)st.scanned_end, (unsigned long long)size);
    return CUI_LOGVIEW_PENDING;
}

/* ============================================================================
 *  A  文件层
 * ==========================================================================*/
static void test_file_layer(void) {
    section("A 文件层：追加 / 索引 / 行边界");

    DeleteFileA("test_logview.tmp");
    cui_logview_file *file = NULL;
    cui_logview_file_opts fo = {.writable = true, .index_budget = 0};
    cui_logview_status st = cui_logview_file_create("test_logview.tmp", &fo, &file);
    OK(st == CUI_LOGVIEW_OK && file, "create 可写新文件");

    size_t written = 0;
    st = cui_logview_file_append(file, k_content, CONTENT_SIZE, &written);
    OK(st == CUI_LOGVIEW_OK && written == CONTENT_SIZE, "append 写入 24 字节");
    OK(cui_logview_file_flush(file) == CUI_LOGVIEW_OK, "flush 成功");

    cui_logview_file_info info;
    OK(cui_logview_file_get_info(file, &info) == CUI_LOGVIEW_OK && info.size == CONTENT_SIZE,
       "get_info 报告 size = 24");
    /* 刚 append 完还没 index：索引没有覆盖到末尾。注意 known_lines 此时可能
     * 已经是 1 —— 偏移 0 永远是第一行的起点，不需要扫描就能确定。 */
    OK(!info.index_complete, "尚未索引时 index_complete = false");
    OK(info.known_lines <= 1, "尚未索引时 known_lines 不超过 1");

    /* 一次性索引完：预算给足，返回 OK 表示已到文件末尾 */
    st = cui_logview_file_index(file, 1 << 20);
    OK(st == CUI_LOGVIEW_OK, "index 一次扫到末尾");
    OK(cui_logview_file_get_info(file, &info) == CUI_LOGVIEW_OK && info.known_lines == 4,
       "index 后已知 4 行（3 个 LF + 1）");
    OK(info.index_complete, "index_complete 为真");

    /* 行起点 */
    uint64_t off = 0;
    OK(cui_logview_file_line_start(file, 0, &off) == CUI_LOGVIEW_OK && off == 0, "line_start(0) = 0");
    OK(cui_logview_file_line_start(file, 1, &off) == CUI_LOGVIEW_OK && off == 6, "line_start(1) = 6");
    OK(cui_logview_file_line_start(file, 2, &off) == CUI_LOGVIEW_OK && off == 13, "line_start(2) = 13");
    OK(cui_logview_file_line_start(file, 3, &off) == CUI_LOGVIEW_OK && off == 20, "line_start(3) = 20");
    OK(cui_logview_file_line_start(file, 4, &off) != CUI_LOGVIEW_OK, "line_start(4) 越界不返回 OK");

    /* 行范围：LF 与末尾一个 CR 都要剥掉 */
    uint64_t s0 = 0, e0 = 0;
    OK(cui_logview_file_line_range(file, 0, &s0, &e0) == CUI_LOGVIEW_OK && s0 == 0 && e0 == 5,
       "line_range(0) = [0,5)，LF 被剥掉");
    OK(cui_logview_file_line_range(file, 1, &s0, &e0) == CUI_LOGVIEW_OK && s0 == 6 && e0 == 11,
       "line_range(1) = [6,11)，CRLF 两者都剥掉");
    OK(cui_logview_file_line_range(file, 3, &s0, &e0) == CUI_LOGVIEW_OK && s0 == 20 && e0 == 24,
       "line_range(3) = [20,24)，末尾无换行");

    /* 偏移反查行号 */
    uint64_t line = 0;
    OK(cui_logview_file_line_at(file, 0, &line) == CUI_LOGVIEW_OK && line == 0, "line_at(0) = 0");
    OK(cui_logview_file_line_at(file, 6, &line) == CUI_LOGVIEW_OK && line == 1, "line_at(6) = 1");
    OK(cui_logview_file_line_at(file, 20, &line) == CUI_LOGVIEW_OK && line == 3, "line_at(20) = 3");

    /* 精确读取，输出不加 NUL */
    char buf[8] = {0};
    OK(cui_logview_file_read(file, 6, buf, 5) == CUI_LOGVIEW_OK && memcmp(buf, "line1", 5) == 0,
       "read(6,5) = \"line1\"");

    /* 追加后 refresh：长度变化是可检测的，size 应立即变大 */
    OK(cui_logview_file_append(file, "\nx", 2, &written) == CUI_LOGVIEW_OK, "追加 \"\\nx\"");
    OK(cui_logview_file_refresh(file) == CUI_LOGVIEW_OK, "refresh 成功");
    OK(cui_logview_file_get_info(file, &info) == CUI_LOGVIEW_OK && info.size == CONTENT_FINAL,
       "refresh 后 size = 26");

    cui_logview_file_close(file);
    OK(1, "close 不崩溃");
}

/* ============================================================================
 *  B  异步 worker
 * ==========================================================================*/
static void test_worker(void) {
    section("B 异步 worker：OPEN / READ / LINE_AT");

    cui_logview_worker *w = NULL;
    cui_logview_file_opts fo = {.writable = false, .index_budget = 0};
    cui_logview_worker_opts wo = {0};
    uint64_t open_id = 0;
    cui_logview_status st = cui_logview_worker_start("test_logview.tmp", false, &fo, &wo, &w, &open_id);
    OK(st == CUI_LOGVIEW_OK && w && open_id == 1, "worker_start 返回 1 号任务（OPEN）");
    if (!w) { OK(0, "worker 未创建，B 段跳过"); return; }

    /* OPEN 是第 1 号任务，"取它的结果"就是拿文件信息 */
    cui_logview_progress p;
    OK(wait_task(w, open_id, &p) == CUI_LOGVIEW_OK, "OPEN 任务完成且无错误");
    OK(p.file_info_valid && p.file.size >= CONTENT_SIZE, "OPEN 结果带回文件长度");

    /* READ：position 是字节偏移，length 是长度 */
    uint64_t id = 0;
    cui_logview_request req = {.kind = CUI_LOGVIEW_TASK_READ, .generation = 7, .position = 6, .length = 5};
    OK(cui_logview_worker_submit(w, &req, &id) == CUI_LOGVIEW_OK && id >= 2, "submit READ 成功");

    OK(wait_task(w, id, NULL) == CUI_LOGVIEW_OK, "READ 任务完成");
    cui_logview_result res;
    memset(&res, 0, sizeof res);
    st = cui_logview_worker_take(w, id, &res);
    OK(st == CUI_LOGVIEW_OK, "take READ 结果");
    OK(res.progress.status == CUI_LOGVIEW_OK && res.data_size == 5 && res.data &&
       memcmp(res.data, "line1", 5) == 0, "READ 内容 = \"line1\"");
    OK(res.progress.generation == 7, "generation 原样回传");
    /* take 出去的缓冲由调用方释放，否则每读一页泄漏一次 */
    cui_logview_result_dispose(&res);

    /* 已取走的结果再 take 一次必须失败（不能重复交出同一块内存） */
    memset(&res, 0, sizeof res);
    OK(cui_logview_worker_take(w, id, &res) != CUI_LOGVIEW_OK, "已取走的任务不能再 take");

    /* LINE_AT：查询偏移属于第几行。新 worker 只打开了文件没建索引，
     * 所以这里接受 OK 或 PENDING 两种 —— 关键是不能崩且状态可解释。 */
    cui_logview_request lreq = {.kind = CUI_LOGVIEW_TASK_LINE_AT, .generation = 8, .position = 13};
    OK(cui_logview_worker_submit(w, &lreq, &id) == CUI_LOGVIEW_OK, "submit LINE_AT 成功");
    wait_task(w, id, NULL);
    memset(&res, 0, sizeof res);
    st = cui_logview_worker_take(w, id, &res);
    OK(st == CUI_LOGVIEW_OK &&
       (res.progress.status == CUI_LOGVIEW_OK || res.progress.status == CUI_LOGVIEW_PENDING),
       "LINE_AT 返回可解释的状态");
    cui_logview_result_dispose(&res);

    /* 停止顺序：先 stop 再 destroy。反过来的话 worker 线程可能还在写结果 */
    OK(cui_logview_worker_stop(w, false) == CUI_LOGVIEW_OK, "stop(false) 排空");
    cui_logview_worker_destroy(w);
    OK(1, "destroy 不崩溃");
}

/* ============================================================================
 *  C  搜索（三种规则 + 合并索引）
 * ==========================================================================*/
static void test_search(void) {
    section("C 搜索：大小写 / 全词 / 正则");

    cui_logview_worker *w = NULL;
    cui_logview_file_opts fo = {.writable = false, .index_budget = 0};
    cui_logview_worker_opts wo = {0};
    uint64_t open_id = 0;
    if (cui_logview_worker_start("test_logview.tmp", false, &fo, &wo, &w, &open_id) != CUI_LOGVIEW_OK || !w) {
        OK(0, "worker_start 失败，C 段跳过");
        return;
    }
    wait_task(w, open_id, NULL);

    cui_logview_search *s = NULL;
    cui_logview_search_opts so = {0};
    OK(cui_logview_search_create(w, &so, &s) == CUI_LOGVIEW_OK && s, "search_create 成功");
    if (!s) { cui_logview_worker_destroy(w); return; }

    /* 规则 1：大小写敏感的普通子串 —— "line" 在前三行各出现一次 */
    cui_logview_search_rule r1 = {.id = 1, .text = "line", .case_sensitive = true, .enabled = true};
    OK(cui_logview_search_set(s, &r1) == CUI_LOGVIEW_OK, "set 规则 1（敏感子串）");

    /* 规则 2：全词 —— "line0" 里 line 后跟数字，UCP 的 \p{N} 断言必须排除它 */
    cui_logview_search_rule r2 = {.id = 2, .text = "line", .case_sensitive = true,
                                  .whole_word = true, .enabled = true};
    OK(cui_logview_search_set(s, &r2) == CUI_LOGVIEW_OK, "set 规则 2（全词）");

    /* 规则 3：正则 */
    cui_logview_search_rule r3 = {.id = 3, .text = "line[0-9]", .case_sensitive = true,
                                  .regex = true, .enabled = true};
    OK(cui_logview_search_set(s, &r3) == CUI_LOGVIEW_OK, "set 规则 3（正则）");

    /* 大小写敏感的另一面：大写查询在全文小写的文件里应为 0 命中 */
    cui_logview_search_rule r4 = {.id = 4, .text = "LINE", .case_sensitive = true, .enabled = true};
    OK(cui_logview_search_set(s, &r4) == CUI_LOGVIEW_OK, "set 规则 4（大写，应 0 命中）");

    OK(cui_logview_search_refresh(s, CONTENT_FINAL) == CUI_LOGVIEW_OK, "search_refresh 通知已提交长度");

    cui_logview_status st = wait_search(s, CONTENT_FINAL);
    OK(st == CUI_LOGVIEW_OK, "扫描完成且无错误");
    if (st != CUI_LOGVIEW_OK) {
        cui_logview_search_state bad;
        cui_logview_search_get_state(s, &bad);
        printf("        搜索失败：status=%d rule=%u error=%s\n", (int)bad.status, bad.error_rule, bad.error);
    }

    cui_logview_search_snapshot *snap = cui_logview_search_acquire(s);
    OK(snap != NULL, "acquire 快照");
    if (snap) {
        OK(cui_logview_search_count(snap, 1) == 3, "规则 1 命中 3 次");
        OK(cui_logview_search_count(snap, 2) == 0, "规则 2 全词命中 0 次（line0 不算）");
        OK(cui_logview_search_count(snap, 3) == 3, "规则 3 正则命中 3 次");
        OK(cui_logview_search_count(snap, 4) == 0, "规则 4 大写命中 0 次");
        OK(cui_logview_search_count(snap, 0) == 6, "合并索引（rule 0）= 3 + 0 + 3 + 0");

        /* 合并索引按 (start,end,rule_id) 排序：第一条必须是偏移 0 的 line */
        cui_logview_search_hit hit;
        memset(&hit, 0, sizeof hit);
        OK(cui_logview_search_get(snap, 0, 0, &hit) && hit.start == 0 && hit.end == 4,
           "合并结果第一条 = [0,4)");
        /* rank：start < 6 的命中数。合并索引里规则 1 与规则 3 在偏移 0 各有一条，
         * 所以是 2 而不是 1（同一个位置被两条规则命中会各占一条记录）。 */
        OK(cui_logview_search_rank(snap, 0, 6) == 2, "rank(6) = 2（偏移 0 被两条规则各命中一次）");
        OK(cui_logview_search_rank(snap, 0, 0) == 0, "rank(0) = 0");
        /* 偏移 7 之前共有 4 条：0 处两条、6 处两条 */
        OK(cui_logview_search_rank(snap, 0, 7) == 4, "rank(7) = 4");
        /* 命中必须能落到完整逻辑行上（结果面板要显示整行） */
        OK(hit.line_start == 0 && hit.line_end == 5, "命中的行范围 = [0,5)");
        /* 越界序号必须返回 false 而不是读越界 */
        OK(!cui_logview_search_get(snap, 0, 9999, &hit), "越界序号返回 false");

        cui_logview_search_release(snap);
    }

    /* 删规则 1：其它规则的索引必须保持有效（不能整体重建失败） */
    OK(cui_logview_search_remove(s, 1) == CUI_LOGVIEW_OK, "remove 规则 1");
    wait_search(s, CONTENT_FINAL);
    snap = cui_logview_search_acquire(s);
    if (snap) {
        OK(cui_logview_search_count(snap, 1) == 0, "规则 1 删除后计数归零");
        OK(cui_logview_search_count(snap, 3) == 3, "规则 3 索引仍然有效");
        cui_logview_search_release(snap);
    }

    /* 销毁顺序：先搜索器（它借用 worker），再 worker */
    cui_logview_search_destroy(s);
    cui_logview_worker_stop(w, false);
    cui_logview_worker_destroy(w);
    OK(1, "搜索器与 worker 按序销毁");
}

/* ============================================================================
 *  D  备注层
 * ============================================================================
 *  用一个静态的 view 而不是栈上的：struct cui_logview_view 有几十 KiB
 *  （仅 lv_find 里就有 8 条 1 KiB 的查询缓冲），放静态区既省栈也自动零初始化。 */
static cui_logview_view g_view;

/* 每个子段开始时把 view 清成"文件有 1 MiB、世代 1"的干净状态。
 * 调用前必须已经 destroy 过上一棵树，否则这里会把指针直接抹掉造成泄漏。 */
static void reset_view(void) {
    memset(&g_view, 0, sizeof g_view);
    g_view.info.size = 1 << 20;
    g_view.generation = 1;
}

/* 标注回调：只做值拷贝。
 * 绝不能在回调里调 complete —— 那会在 annotate 的栈帧里重入同一棵树的修改。 */
static cui_logview_annotation_request g_sink;
static void on_annotate(void *user, const cui_logview_annotation_request *request) {
    (void)user;
    g_sink = *request;
}

static void test_notes_ranges(void) {
    section("D1 备注层：区间查询与重叠");

    reset_view();
    OK(lv_annotations_init(&g_view) == CUI_LOGVIEW_OK, "lv_annotations_init 成功");

    OK(cui_logview_view_annotation_set(&g_view, 1, 0, 5, "第一条") == CUI_LOGVIEW_OK, "set(1,[0,5))");
    OK(lv_annotations_contains(&g_view, 0), "contains(0) = true");
    OK(lv_annotations_contains(&g_view, 4), "contains(4) = true");
    OK(!lv_annotations_contains(&g_view, 5), "contains(5) = false（半开区间）");

    uint64_t ids[8];
    OK(cui_logview_view_annotations_at(&g_view, 3, ids, 8) == 1 && ids[0] == 1, "at(3) 命中 1 条");

    /* 重叠：第二条跨 [2,9)，与第一条在 [2,5) 相叠 */
    OK(cui_logview_view_annotation_set(&g_view, 2, 2, 9, "重叠") == CUI_LOGVIEW_OK, "set(2,[2,9))");
    OK(cui_logview_view_annotations_at(&g_view, 3, ids, 8) == 2, "重叠区 at(3) 命中 2 条");
    /* capacity 只影响写出数量，不影响返回值 —— 调用方靠这个判断"还有更多" */
    OK(cui_logview_view_annotations_at(&g_view, 3, ids, 1) == 2, "capacity=1 时仍报告总数 2");
    OK(cui_logview_view_annotations_at(&g_view, 100, ids, 8) == 0, "区间外 at(100) 命中 0 条");

    /* 原子替换：同一个 id 改内容与范围，条数不变、位置跟着变 */
    OK(cui_logview_view_annotation_set(&g_view, 1, 10, 20, "改过的第一条") == CUI_LOGVIEW_OK, "替换 set(1)");
    OK(lv_annotations_contains(&g_view, 15), "新范围 [10,20) 命中");
    OK(cui_logview_view_annotation_set(&g_view, 1, 0, 5, NULL) == CUI_LOGVIEW_OK, "text=NULL 的占位备注");
    OK(lv_annotations_contains(&g_view, 0), "占位备注同样参与区间查询");

    /* 概览桶 */
    bool bins[CUI_LOGVIEW_OVERVIEW_BINS];
    memset(bins, 0, sizeof bins);
    lv_annotations_overview(&g_view, bins);
    int lit = 0;
    for (unsigned i = 0; i < CUI_LOGVIEW_OVERVIEW_BINS; i++) if (bins[i]) lit++;
    OK(lit > 0, "概览轨道有点亮的桶");
    OK(lit < CUI_LOGVIEW_OVERVIEW_BINS, "概览轨道没有全亮（桶映射没退化）");

    /* 删除 */
    OK(cui_logview_view_annotation_remove(&g_view, 2) == CUI_LOGVIEW_OK, "remove(2)");
    OK(cui_logview_view_annotation_remove(&g_view, 2) == CUI_LOGVIEW_NOT_FOUND, "重复 remove 返回 NOT_FOUND");
    /* 删掉 2 号（[2,9)）之后，偏移 3 上只剩 1 号的 [0,5) */
    OK(cui_logview_view_annotations_at(&g_view, 3, ids, 8) == 1 && ids[0] == 1,
       "删除后 at(3) 只剩 1 号");
    OK(cui_logview_view_annotations_at(&g_view, 6, ids, 8) == 0, "原来只被 2 号覆盖的偏移 6 归零");

    lv_annotations_destroy(&g_view);
    OK(g_view.annotations == NULL, "destroy 后指针归零");
    /* 销毁后所有接口都必须能容忍 NULL，不能崩 */
    OK(!lv_annotations_contains(&g_view, 0), "destroy 后 contains 安全返回 false");
    OK(lv_annotations_tooltip(&g_view) == NULL, "destroy 后 tooltip 安全返回 NULL");
}

static void test_notes_validation(void) {
    section("D2 备注层：参数与 UTF-8 校验");

    reset_view();
    lv_annotations_init(&g_view);

    OK(cui_logview_view_annotation_set(&g_view, 0, 0, 5, "x") == CUI_LOGVIEW_INVALID, "id=0 被拒");
    OK(cui_logview_view_annotation_set(&g_view, 3, 5, 5, "x") == CUI_LOGVIEW_INVALID, "空区间被拒");
    OK(cui_logview_view_annotation_set(&g_view, 3, 4, 3, "x") == CUI_LOGVIEW_INVALID, "反向区间被拒");
    OK(cui_logview_view_annotation_set(&g_view, 3, 0, (uint64_t)g_view.info.size + 1, "x") == CUI_LOGVIEW_INVALID,
       "超出文件长度被拒");
    /* C0 80 是经典的 overlong 编码，任何合法 UTF-8 里都不允许 */
    OK(cui_logview_view_annotation_set(&g_view, 3, 0, 5, "\xC0\x80") == CUI_LOGVIEW_INVALID,
       "非法 UTF-8（overlong）被拒");
    /* 代理区 U+D800 单独出现也不合法（WTF-8 才会出现） */
    OK(cui_logview_view_annotation_set(&g_view, 3, 0, 5, "\xED\xA0\x80") == CUI_LOGVIEW_INVALID,
       "非法 UTF-8（代理区）被拒");
    /* 合法的多字节内容必须被接受：中文与 emoji 都是常规用例 */
    OK(cui_logview_view_annotation_set(&g_view, 4, 0, 5, "\xE4\xB8\xAD\xF0\x9F\x91\x8D") == CUI_LOGVIEW_OK,
       "合法 UTF-8（中文 + emoji）被接受");
    /* 失败不应污染已有数据 */
    OK(cui_logview_view_annotation_set(&g_view, 4, 0, 5, "\xC0\x80") == CUI_LOGVIEW_INVALID, "改坏内容被拒");
    OK(lv_annotations_contains(&g_view, 0), "被拒后旧备注完好");

    lv_annotations_destroy(&g_view);

    /* 条数上限：4096 条之后必须返回 LIMIT，而不是静默丢弃最旧的一条 */
    reset_view();
    lv_annotations_init(&g_view);
    int limit_hit = 0;
    for (unsigned i = 1; i <= 4098; i++) {
        cui_logview_status st = cui_logview_view_annotation_set(&g_view, 1000 + i, i, i + 1, "x");
        if (st == CUI_LOGVIEW_LIMIT) { limit_hit = 1; break; }
        if (st != CUI_LOGVIEW_OK) { printf("        非预期状态 %d（第 %u 条）\n", (int)st, i); break; }
    }
    OK(limit_hit, "超过 4096 条时返回 LIMIT");
    /* 超限之后已有的备注必须还在（这批备注覆盖 [1,4097)，所以查偏移 5） */
    OK(lv_annotations_contains(&g_view, 5), "超限后已有备注仍然存在");
    OK(lv_annotations_contains(&g_view, 4000), "最后成功插入的那条也在");
    lv_annotations_destroy(&g_view);
}

static void test_notes_async(void) {
    section("D3 备注层：异步标注协议");

    reset_view();
    lv_annotations_init(&g_view);

    cui_logview_annotation_request req;
    OK(cui_logview_view_annotate(&g_view, &req) == CUI_LOGVIEW_UNSUPPORTED,
       "未装 handler 时 annotate 返回 UNSUPPORTED");

    cui_logview_view_annotation_handler(&g_view, on_annotate, NULL);
    g_view.selection = 5;
    g_view.caret = 0;    /* 反向选区：起点大于终点，接口必须自己归一化 */
    memset(&g_sink, 0, sizeof g_sink);
    OK(cui_logview_view_annotate(&g_view, &req) == CUI_LOGVIEW_OK, "annotate 成功");
    OK(g_sink.request != 0 && g_sink.start == 0 && g_sink.end == 5, "回调收到归一化区间 [0,5)");
    OK(g_sink.start == req.start && g_sink.end == req.end, "out 参数与回调内容一致");
    /* document 是进程内唯一编号，非零即可；它的具体值属于备注层内部状态
     * （lv_annotations 的定义在 note.c 里，外部看不到），这里不做断言。 */
    OK(g_sink.document != 0, "document 已分配（非零）");

    /* 空选区没有可标注内容 */
    g_view.caret = 5;
    OK(cui_logview_view_annotate(&g_view, &req) == CUI_LOGVIEW_RANGE, "空选区返回 RANGE");
    g_view.caret = 0;

    /* 四元组比对：请求号 / 范围 任一不符都必须拒绝 */
    cui_logview_annotation_request fake = g_sink;
    fake.request = 999999;
    OK(cui_logview_view_annotation_complete(&g_view, &fake, 10, "x") == CUI_LOGVIEW_STALE,
       "请求号不符 → STALE");
    fake = g_sink;
    fake.start = 1;
    OK(cui_logview_view_annotation_complete(&g_view, &fake, 10, "x") == CUI_LOGVIEW_STALE,
       "范围不符 → STALE");
    fake = g_sink;
    fake.document ^= 1;
    OK(cui_logview_view_annotation_complete(&g_view, &fake, 10, "x") == CUI_LOGVIEW_STALE,
       "文档号不符 → STALE");

    /* 正确回复被接受，备注就地出现在 [0,5) */
    OK(cui_logview_view_annotation_complete(&g_view, &g_sink, 10, "模组无响应") == CUI_LOGVIEW_OK,
       "正确回复被接受");
    OK(lv_annotations_contains(&g_view, 0), "回复落库后区间命中");
    /* 槽位已归还：同一份回复再投一次必须是 STALE（不能重复占位） */
    OK(cui_logview_view_annotation_complete(&g_view, &g_sink, 11, "重复") == CUI_LOGVIEW_STALE,
       "重复投递同一条回复 → STALE");

    /* 背压：16 个槽全占满后第 17 个必须 WOULD_BLOCK，cancel 归还一个就能继续 */
    g_view.caret = 0;
    g_view.selection = 5;
    int filled = 0;
    for (int i = 0; i < 16; i++) {
        if (cui_logview_view_annotate(&g_view, &req) == CUI_LOGVIEW_OK) filled++;
    }
    OK(filled == 16, "连续 16 次 annotate 全部成功占槽");
    OK(cui_logview_view_annotate(&g_view, &req) == CUI_LOGVIEW_WOULD_BLOCK, "第 17 次返回 WOULD_BLOCK");
    uint64_t last_request = g_sink.request;
    OK(cui_logview_view_annotation_cancel(&g_view, last_request) == CUI_LOGVIEW_OK, "cancel 归还槽位");
    OK(cui_logview_view_annotate(&g_view, &req) == CUI_LOGVIEW_OK, "归还后可再 annotate");
    OK(cui_logview_view_annotation_cancel(&g_view, last_request) == CUI_LOGVIEW_STALE,
       "重复 cancel → STALE");

    /* 换 handler 会清空所有在飞请求 */
    cui_logview_view_annotation_handler(&g_view, on_annotate, NULL);
    OK(cui_logview_view_annotation_cancel(&g_view, g_sink.request) == CUI_LOGVIEW_STALE,
       "换 handler 后旧请求号全部失效");

    lv_annotations_destroy(&g_view);
}

/* ============================================================================
 *  E  悬停状态机
 * ==========================================================================*/
static void test_hover(void) {
    section("E 悬停：350 ms 去抖 / 重计时 / 提示拼装");

    reset_view();
    lv_annotations_init(&g_view);
    cui_logview_view_annotation_set(&g_view, 1, 0, 24, "CRC 校验失败");
    g_view.generation = 3;

    /* 第一次 hover 只进入 tracking，不该有任何提示 */
    lv_annotations_hover(&g_view, true, 3, 100.0);
    OK(lv_annotations_tooltip(&g_view) == NULL, "刚开始跟踪时不弹提示");

    /* 时间不够（0.30 s < 0.35 s）仍不弹 */
    lv_annotations_hover(&g_view, true, 3, 100.30);
    OK(lv_annotations_tooltip(&g_view) == NULL, "300 ms 时仍不弹");

    /* 超过 350 ms 才弹 */
    lv_annotations_hover(&g_view, true, 3, 100.40);
    const char *tip = lv_annotations_tooltip(&g_view);
    OK(tip != NULL && strstr(tip, "CRC") != NULL, "400 ms 后弹出备注正文");

    /* 偏移变了 → 重新计时，提示立刻消失 */
    lv_annotations_hover(&g_view, true, 7, 100.45);
    OK(lv_annotations_tooltip(&g_view) == NULL, "换字素后提示作废并重新计时");

    /* 新位置停够时间再弹一次 */
    lv_annotations_hover(&g_view, true, 7, 100.90);
    OK(lv_annotations_tooltip(&g_view) != NULL, "新位置停够时间后再次弹出");

    /* 指针离开字素 → 作废 */
    lv_annotations_hover(&g_view, false, 0, 100.95);
    OK(lv_annotations_tooltip(&g_view) == NULL, "指针离开字素后提示消失");

    /* 世代变化（重新折行）→ 同一个偏移也不再算命中 */
    lv_annotations_hover(&g_view, true, 3, 200.0);
    lv_annotations_hover(&g_view, true, 3, 200.5);
    OK(lv_annotations_tooltip(&g_view) != NULL, "世代未变时提示可用");
    g_view.generation = 4;
    OK(lv_annotations_tooltip(&g_view) == NULL, "世代变化后旧悬停失效");

    /* 显式导航（键盘翻页）必须能主动作废：此时指针没动，靠 hover(false) 无效 */
    g_view.generation = 5;
    lv_annotations_hover(&g_view, true, 3, 300.0);
    lv_annotations_hover(&g_view, true, 3, 300.5);
    OK(lv_annotations_tooltip(&g_view) != NULL, "导航前提示可用");
    lv_annotations_clear_hover(&g_view);
    OK(lv_annotations_tooltip(&g_view) == NULL, "clear_hover 立即作废");

    /* 备注增删同样要能作废正在显示的提示（内容已经不成立了） */
    lv_annotations_hover(&g_view, true, 3, 400.0);
    lv_annotations_hover(&g_view, true, 3, 400.5);
    OK(lv_annotations_tooltip(&g_view) != NULL, "增删前提示可用");
    cui_logview_view_annotation_set(&g_view, 1, 0, 24, "改了内容");
    OK(lv_annotations_tooltip(&g_view) == NULL, "备注变更后提示作废");

    lv_annotations_destroy(&g_view);
}

/* ============================================================================
 *  F  标注卡片数据层
 * ==========================================================================*/
static void test_cards(void) {
    section("F 标注卡片：参数 / 查询 / 覆盖掩码 / 旧悬停隔离");

    reset_view();
    lv_annotations_init(&g_view);

    /* 默认参数：不钉住，左下角贴选中行上方 6 DIP */
    OK(cui_logview_view_annotation_set_card(&g_view, 1, 10, 20, "第一条", NULL) == CUI_LOGVIEW_OK,
       "set_card(1,[10,20)) 使用默认参数成功");
    cui_logview_annotation_card card;
    OK(cui_logview_view_annotation_card_get(&g_view, 1, &card), "card_get(1) 命中");
    OK(!card.pinned && card.dx == 0.0f && card.dy == 0.0f, "默认参数 = 未钉住 (0,0)");
    /* 新建后 active 指向它并要求保持显示（sticky），直到指针移入再移出 */
    OK(g_view.card.active == 1 && g_view.card.sticky && !g_view.card.inside,
       "新建卡片立刻成为 active 且 sticky");

    /* 空内容 / 非有限偏移 / 非卡片 id 的约束 */
    OK(cui_logview_view_annotation_set_card(&g_view, 2, 10, 20, "", NULL) == CUI_LOGVIEW_INVALID,
       "空内容不能创建卡片标注");
    cui_logview_annotation_card bad = {false, NAN, 0.0f};
    OK(cui_logview_view_annotation_set_card(&g_view, 2, 10, 20, "x", &bad) == CUI_LOGVIEW_INVALID,
       "非有限 dx 被拒");
    OK(cui_logview_view_annotation_set(&g_view, 3, 0, 5, "旧式备注") == CUI_LOGVIEW_OK,
       "同区间可再挂普通备注");
    OK(cui_logview_view_annotation_card_get(&g_view, 3, &card) == false, "普通备注不是卡片");
    OK(cui_logview_view_annotation_card_set(&g_view, 3, &(cui_logview_annotation_card){true, 0, 0}) == CUI_LOGVIEW_INVALID,
       "card_set 拒绝普通备注");
    OK(cui_logview_view_annotation_card_set(&g_view, 99, &(cui_logview_annotation_card){true, 0, 0}) == CUI_LOGVIEW_NOT_FOUND,
       "card_set 不存在的 id → NOT_FOUND");

    /* 覆盖掩码：bit0 直线（普通备注），bit1 波浪（卡片） */
    OK(lv_annotations_marks(&g_view, 12) == 2u, "偏移 12 只有卡片 → 掩码 2");
    OK(lv_annotations_marks(&g_view, 3) == 1u, "偏移 3 只有普通备注 → 掩码 1");
    OK(lv_annotations_marks(&g_view, 7) == 0u, "偏移 7 无备注 → 掩码 0");
    OK(cui_logview_view_annotation_set_card(&g_view, 4, 0, 8, "叠在普通备注上", NULL) == CUI_LOGVIEW_OK,
       "卡片与普通备注区间重叠");
    OK(lv_annotations_marks(&g_view, 3) == 3u, "两段重叠处掩码为 3");

    /* 查询：start ∈ [lo, hi)，按 start 升序，返回值是真实命中数 */
    lv_annotation_card_ref refs[4];
    memset(refs, 0, sizeof refs);
    OK(lv_annotations_cards(&g_view, 0, 10, refs, 4) == 1, "cards([0,10)) 只命中 start=0 的 4 号");
    OK(refs[0].id == 4 && refs[0].start == 0 && refs[0].end == 8 &&
       refs[0].text && strcmp(refs[0].text, "叠在普通备注上") == 0,
       "card_ref 带 start/end 与正文");
    OK(lv_annotations_cards(&g_view, 0, 25, refs, 4) == 2, "cards([0,25)) 命中 2 张卡片");
    OK(refs[0].id == 4 && refs[1].id == 1 && refs[1].start == 10 && refs[1].end == 20,
       "结果按 start 升序");
    OK(lv_annotations_cards(&g_view, 0, 25, refs, 1) == 2, "capacity=1 仍报告总数 2");
    OK(lv_annotations_cards(&g_view, 25, 30, refs, 4) == 0, "区间外 0 张");
    OK(lv_annotations_cards(&g_view, 10, 10, refs, 4) == 0, "空区间 0 张");

    /* 单条查询与写回 */
    lv_annotation_card_ref one;
    OK(lv_annotations_card(&g_view, 1, &one) && one.id == 1 && one.start == 10 && one.end == 20 &&
       !one.pinned && one.dx == 0.0f && one.dy == 0.0f, "lv_annotations_card(1) 字段一致");
    OK(!lv_annotations_card(&g_view, 3, &one), "普通备注查不到卡片");
    OK(lv_annotations_card_write(&g_view, 1, true, 12.5f, 20.25f) == CUI_LOGVIEW_OK, "写回 pinned/偏移");
    OK(lv_annotations_card(&g_view, 1, &one) && one.pinned && one.dx == 12.5f && one.dy == 20.25f,
       "写回后卡片字段更新");
    /* 非有限偏移不覆盖旧值，但 pinned 照常生效 */
    OK(lv_annotations_card_write(&g_view, 1, false, NAN, INFINITY) == CUI_LOGVIEW_OK, "写回含非有限偏移");
    OK(lv_annotations_card(&g_view, 1, &one) && !one.pinned && one.dx == 12.5f && one.dy == 20.25f,
       "非有限偏移不覆盖旧值");
    OK(lv_annotations_card_write(&g_view, 3, true, 0, 0) == CUI_LOGVIEW_INVALID, "card_write 拒绝普通备注");
    OK(lv_annotations_card_write(&g_view, 99, true, 0, 0) == CUI_LOGVIEW_NOT_FOUND, "card_write 未知 id");

    /* 公开的 card_set 同样只改卡片参数、不动正文与区间 */
    OK(cui_logview_view_annotation_card_set(&g_view, 1,
                                            &(cui_logview_annotation_card){true, -4.0f, -10.0f}) == CUI_LOGVIEW_OK,
       "公开 card_set 成功");
    OK(cui_logview_view_annotation_card_get(&g_view, 1, &card) && card.pinned &&
       card.dx == -4.0f && card.dy == -10.0f, "card_get 读到 card_set 的值");
    OK(lv_annotations_contains(&g_view, 12), "改卡片参数不影响区间");

    /* card_at：优先返回 active 卡片；active 不覆盖该偏移时退回第一条命中 */
    g_view.card.active = 4;
    OK(lv_annotations_card_at(&g_view, 3) == 4, "重叠处优先返回 active 卡片");
    g_view.card.active = 1;   /* 1 号覆盖 [10,20)，不覆盖 3 */
    OK(lv_annotations_card_at(&g_view, 3) == 4, "active 不覆盖时退回其他卡片");
    OK(lv_annotations_card_at(&g_view, 15) == 1, "仅 1 号覆盖处返回 1");
    OK(lv_annotations_card_at(&g_view, 8) == 0, "普通备注/无卡片处返回 0");

    /* 旧悬停提示拼装跳过卡片：卡片自己接管显示，不能弹出旧式 tooltip */
    lv_annotations_hover(&g_view, true, 15, 100.0);
    lv_annotations_hover(&g_view, true, 15, 100.5);
    OK(lv_annotations_tooltip(&g_view) == NULL, "卡片标注不参与旧式 tooltip");

    /* 删除：清 active 并让 card_get 失配；同位置的普通备注不受影响 */
    g_view.card.active = 4;
    g_view.card.sticky = true;
    OK(cui_logview_view_annotation_remove(&g_view, 4) == CUI_LOGVIEW_OK, "remove(4)");
    OK(g_view.card.active == 0 && !g_view.card.sticky, "删除 active 卡片后状态清空");
    OK(!cui_logview_view_annotation_card_get(&g_view, 4, &card), "删除后 card_get 失配");
    OK(lv_annotations_marks(&g_view, 3) == 1u, "删掉卡片后重叠处只剩普通备注");
    OK(lv_annotations_card_at(&g_view, 15) == 1, "其他卡片仍可查询");

    lv_annotations_destroy(&g_view);
    OK(!lv_annotations_card(&g_view, 1, &one), "destroy 后卡片查询安全返回 false");
    OK(lv_annotations_marks(&g_view, 15) == 0u, "destroy 后掩码安全归零");
    OK(lv_annotations_card_at(&g_view, 15) == 0, "destroy 后 card_at 安全归零");
}

static void test_card_overlap(void) {
    section("F2 标注卡片：标记文本相交时自动取消上一次卡片标注");

    reset_view();
    OK(lv_annotations_init(&g_view) == CUI_LOGVIEW_OK, "lv_annotations_init 成功");

    /* 普通备注不受卡片重叠取消影响；首尾相接（[10,20) 与 [20,30)）不算相交 */
    OK(cui_logview_view_annotation_set(&g_view, 90, 12, 18, "普通备注") == CUI_LOGVIEW_OK,
       "挂普通备注 [12,18)");
    OK(cui_logview_view_annotation_set_card(&g_view, 1, 10, 20, "卡片1", NULL) == CUI_LOGVIEW_OK,
       "建卡片1 [10,20)");
    OK(cui_logview_view_annotation_set_card(&g_view, 2, 20, 30, "卡片2相邻", NULL) == CUI_LOGVIEW_OK,
       "建相邻卡片2 [20,30)");
    cui_logview_annotation_card card;
    OK(cui_logview_view_annotation_card_get(&g_view, 1, &card), "首尾相接时卡片1仍在");
    OK(lv_annotations_card_at(&g_view, 19) == 1 && lv_annotations_card_at(&g_view, 20) == 2,
       "卡片1与卡片2各自覆盖端点两侧");

    /* 新卡片3 [15,25) 同时与卡片1（[15,20)）和卡片2（[20,25)）相交 → 两张旧卡片都被取消 */
    OK(cui_logview_view_annotation_set_card(&g_view, 3, 15, 25, "卡片3覆盖", NULL) == CUI_LOGVIEW_OK,
       "建重叠卡片3 [15,25)");
    OK(!cui_logview_view_annotation_card_get(&g_view, 1, &card) &&
       !cui_logview_view_annotation_card_get(&g_view, 2, &card) &&
       cui_logview_view_annotation_card_get(&g_view, 3, &card), "重叠的旧卡片1/2被移除，新卡片3保留");
    OK(g_view.card.active == 3, "active 指向新卡片3");
    OK(lv_annotations_marks(&g_view, 26) == 0u, "卡片2原区间末端 26 已无波浪线");
    OK(lv_annotations_marks(&g_view, 13) == 1u && lv_annotations_marks(&g_view, 16) == 3u,
       "普通备注仍在（13 掩码 1），16 处与新卡片叠加掩码 3");

    /* 钉住的卡片也参与自动取消 */
    OK(cui_logview_view_annotation_card_set(&g_view, 3, &(cui_logview_annotation_card){true, 0, 0}) == CUI_LOGVIEW_OK,
       "把卡片3钉住");
    OK(cui_logview_view_annotation_set_card(&g_view, 4, 0, 16, "卡片4", NULL) == CUI_LOGVIEW_OK,
       "建卡片4 [0,16) 与钉住的卡片3在 [15,16) 相交");
    OK(!cui_logview_view_annotation_card_get(&g_view, 3, &card) && g_view.card.active == 4,
       "钉住的旧卡片同样被自动取消");

    /* 自定义 ranges：只按真实标记段判断相交，而不是按选区外框 [start,end) */
    const cui_logview_annotation_range r5[] = {{105, 110}, {190, 195}};
    const cui_logview_annotation_range r6[] = {{130, 135}};
    const cui_logview_annotation_range r7[] = {{108, 112}};
    OK(cui_logview_view_annotation_set_card_ranges(&g_view, 5, 100, 200, "卡片5多段",
                                                  NULL, r5, 2) == CUI_LOGVIEW_OK,
       "建多段卡片5 ranges={{105,110},{190,195}}");
    OK(cui_logview_view_annotation_set_card_ranges(&g_view, 6, 120, 180, "卡片6外框在5内但段不相交",
                                                  NULL, r6, 1) == CUI_LOGVIEW_OK,
       "建卡片6 ranges={{130,135}}（选区在5内但标记段不相交）");
    OK(cui_logview_view_annotation_card_get(&g_view, 5, &card) &&
       cui_logview_view_annotation_card_get(&g_view, 6, &card), "标记段不相交时两张卡片共存");
    OK(lv_annotations_card_at(&g_view, 107) == 5 && lv_annotations_card_at(&g_view, 132) == 6,
       "107 归卡片5、132 归卡片6");

    OK(cui_logview_view_annotation_set_card_ranges(&g_view, 7, 108, 195, "卡片7只交5一段",
                                                  NULL, r7, 1) == CUI_LOGVIEW_OK,
       "建卡片7 ranges={{108,112}}，与5的[105,110)相交但不交6");
    OK(!cui_logview_view_annotation_card_get(&g_view, 5, &card) &&
       cui_logview_view_annotation_card_get(&g_view, 6, &card) &&
       cui_logview_view_annotation_card_get(&g_view, 7, &card), "只移除真正相交的卡片5，卡片6保留");
    OK(lv_annotations_card_at(&g_view, 107) == 0 && lv_annotations_card_at(&g_view, 109) == 7 &&
       lv_annotations_card_at(&g_view, 132) == 6, "旧卡片5的波浪线已清，新卡片7与卡片6各归各位");

    /* 同 id 替换不会误删自身；删除带 ranges 的卡片状态干净 */
    OK(cui_logview_view_annotation_set_card_ranges(&g_view, 7, 108, 195, "卡片7原地改",
                                                  NULL, r7, 1) == CUI_LOGVIEW_OK, "同 id 7 替换成功");
    uint64_t ids_at_109[8];
    OK(cui_logview_view_annotations_at(&g_view, 109, ids_at_109, 8) == 1 && ids_at_109[0] == 7,
       "同 id 替换后 109 处仍只有一条 id=7");
    OK(cui_logview_view_annotation_remove(&g_view, 7) == CUI_LOGVIEW_OK && g_view.card.active == 0,
       "删除带 ranges 的 active 卡片后 active 清零");

    lv_annotations_destroy(&g_view);
}

/* ============================================================================
 *  main
 * ==========================================================================*/
int main(void) {
    /* 控制台切到 UTF-8：源码是 /utf-8 编译的，输出也是 UTF-8 字节，
     * 不切码页的话 cmd 会按 936 解释，中文全变乱码。 */
    SetConsoleOutputCP(CP_UTF8);
    printf("cui_logview 数据层自检\n");
    printf("=====================================================\n");

    test_file_layer();
    test_worker();
    test_search();
    test_notes_ranges();
    test_notes_validation();
    test_notes_async();
    test_hover();
    test_cards();
    test_card_overlap();

    printf("\n=====================================================\n");
    printf("通过 %d 项，失败 %d 项\n", g_pass, g_fail);
    DeleteFileA("test_logview.tmp");
    return g_fail;
}
