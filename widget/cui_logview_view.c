/* ============================================================================
 *  cui_logview_view.c  —  视图层：状态机 / 快照交换 / 绘制 / 交互 / 样式 / 概览
 * ----------------------------------------------------------------------------
 *  一、这一层在系统里的位置
 * ----------------------------------------------------------------------------
 *  本文件把原项目的 7 个文件（view.c / cui.c / style.c / sgr_view.c /
 *  overview.c / word.c / occurrence.c）合并成一层，因为它们共享同一份
 *  "视图状态"（struct cui_logview_view），分开写只会让跨文件访问私有字段。
 *  分层的实际边界是**数据流**，不是函数名：
 *
 *       ┌──────────── 后台三个线程（store / scan / layout）───────────┐
 *       │  只有它们读磁盘、跑正则、算折行；只经互斥锁交换完整快照      │
 *       └──────────────────────────┬────────────────────────────────┘
 *                                  │ v->ready / v->result_ready
 *                    ┌─────────────▼─────────────┐
 *                    │  lv_poll（每帧一次）      │  换出快照、取走任务结果、
 *                    │                           │  提交追加/复制/索引
 *                    └─────────────┬─────────────┘
 *                                  │ v->shown（UI 独占）
 *       ┌──────────────────────────▼─────────────────────────────────┐
 *       │  lv_paint（绘制回调） → lv_rows_paint（正文）              │
 *       │                      → lv_overview_paint（滚动条标记）      │
 *       │  cui_logview_view_draw（输入）→ lv_hit / lv_move / 拖动     │
 *       └────────────────────────────────────────────────────────────┘
 *
 *  二、为什么是"整份快照交换"而不是"共享可变状态"
 * ----------------------------------------------------------------------------
 *  排版线程会同时改行数组、字素数组、行号、行高。如果 UI 线程边绘边读，就会
 *  出现"行数组已经换成新字号、行高还是旧字号"这种撕裂状态，光标与命中位置
 *  会错位一行。所以约定：
 *    · 排版线程产出**完整、不可变**的 lv_snapshot，一次性挂到 v->ready；
 *    · UI 在帧边界把它换到 v->shown，之后排版线程**不再触碰**它；
 *    · 绘制与命中测试永远只看 v->shown，因此整帧几何完全自洽；
 *    · 被替换掉的旧快照由 UI 释放（排版线程不知道 UI 什么时候用完）。
 *  代价是内存峰值 2~3 份快照（每份约几十 KB～几 MB），换来的是零撕裂。
 *
 *  三、坐标系统（看懂所有绘制代码的前提）
 * ----------------------------------------------------------------------------
 *    rect.xy              画布左上角（窗口坐标，DIP）
 *    v->gutter            行号栏宽度（由最大行号的数字宽度决定，最小 42）
 *    text_x = rect.x + gutter                  ← 正文第一个字素的左边界
 *    y      = rect.y + 4 + (i - top) * line_height   ← 第 i 行的行框顶
 *    s->baseline         行框顶到文字基线的距离（合并正文与最大控制标签 ascent）
 *    text_pad = baseline - cui__font_ascent(...)     ← 因为 cui_draw_text 的
 *                          位置参数是"行顶"，而它内部按字体 ascent 摆基线；
 *                          两者之差就是需要补偿的视觉偏移。
 *    c->x / c->width      字素相对 text_x 的偏移与宽度（排版层算好的）
 *  行号栏与正文之间的 1 像素分隔线、右侧 10 DIP 的滚动条、以及"距右边缘 12
 *  DIP 以内不参与命中"这几条硬编码都是原项目的行为，重构时保持一致。
 *
 *  四、样式表为什么是 2×5×64
 * ----------------------------------------------------------------------------
 *  一个字节偏移的最终前景色取决于三个维度：
 *      行状态   普通 / 当前行（caret 所在逻辑行）
 *      覆盖层   无 / 搜索命中 / 当前搜索命中 / 选区 / 同词高亮
 *      词法样式 0..63（词法引擎给出的 16 位 ID 中的低 6 位）
 *  这就是 2×5×64 = 640 个颜色。如果每个字素都现场算（OKLab 明度映射、
 *  WCAG 对比度修正、alpha 合成），一屏 5000 个字素就是 5000 次 pow() 调用。
 *  所以主题或样式变化时预计算这张表，绘制路径只剩一次数组下标。
 *  SGR（ANSI 转义）不走这张表：它是"每个字节区间一个显式颜色"，用 128 项
 *  对比度缓存兜住，避免给每种 RGB 组合分配样式槽。
 *
 *  五、交互状态机（鼠标）
 * ----------------------------------------------------------------------------
 *       press 在正文区          → dragging=true，设置 caret/selection
 *       press 在右边缘 12 DIP   → bar_drag=true，按字节比例跳转
 *       press 在行号栏          → 与正文同样处理（原项目行为）
 *       press 双击正文          → lv_word_click() 异步向两侧扩词
 *       move  且 dragging       → 持续更新 caret（可选自动滚动）
 *       move  且 bar_drag       → 单任务流水线：目标覆盖待发请求，不逐帧取消
 *       release                 → 清 dragging / bar_drag，若 bar_pending 则跳转
 *  "单任务流水线"是这里唯一不直觉的地方：拖动滚动条时如果每帧都发新请求并
 *  取消旧请求，在慢盘上会永远没有结果（每次都被下一帧取消）。所以规定
 *  "同一时刻最多一个在途请求，新目标只记录；在途请求完成或超过 50 ms 才发
 *  下一个"。
 *
 *  六、滚动条与概览：三条轨道
 * ----------------------------------------------------------------------------
 *  右侧 10 DIP 是滚动条底色，其中再切 3 条等宽轨道画业务标记：
 *      左轨道  业务标记（cui_logview_view_markers）+ 备注（annotation 色）
 *      中轨道  搜索命中分布（按 rule_id 过滤）
 *      右轨道  同词高亮分布
 *  滑块最后绘制（半透明 a=160），盖住标记而不是被标记盖住。这样"标记太密"
 *  不会让人看不清自己在文件的哪个位置。
 *  所有轨道都是 1024 个字节桶，O(桶数) 绘制，与命中数量无关。
 *
 *  七、选词与同词高亮（为什么都要异步）
 * ----------------------------------------------------------------------------
 *  双击一个词要回答两个问题："这个词从哪到哪"、"全文还有多少处"。前者要向
 *  两侧扫字节（可能跨几 MB），后者是一次全文件搜索。两者都不能在 UI 线程做。
 *    · 选词：以小片 READ（每帧最多 4096 字节）向左右扩展，最多持有一个在途
 *      任务；任务世代不匹配就丢弃（用户已经点别处了）。
 *    · 同词：把选中的词包装成正则（负向断言保证词边界），交给一个**独立的**
 *      搜索器实例（规则 ID 固定为 1），不占用搜索栏的规则槽。
 *
 *  八、与 CUI 的边界
 * ----------------------------------------------------------------------------
 *  用公开 API 的部分：画布/焦点/键盘归属/滚轮/文本度量与绘制/剪贴板/提示。
 *    · cui_canvas_ex(.focusable, .component_input)  —— 画布同时成为 Tab 停点
 *      与键盘输入宿主；配合 cui_component_has_input() 判断"按键该不该给我"，
 *      后者内部已经包含了模态层与浮层的遮挡判定（1.5 用结构化的
 *      cui_modal_layer 取代了 1.4 的 prev_modal_layer 字段）。
 *    · cui_mouse_clicked() 给出"本帧刚按下"（对应旧的 ui->mpressed[]），
 *      cui_canvas_result.pressed 是"按住期间持续为真"，语义不同不能混用。
 *    · cui_wheel_region() + cui_wheel_take() 取代直接读写 ui->scroll_dy：
 *      前者在绘制回调里声明矩形，后者在构建作用域里取走行数增量。
 *  必须用内部接口的部分（公开 API 没有等价能力）：
 *    · ui->click_count        双击计数（画布结果里不暴露）
 *    · ui->nodes[root] + cui__float_begin/end  悬停提示要按窗口坐标自由摆放
 *    · cui__font_ascent       逐字素绘制需要精确基线补偿
 * ==========================================================================*/
#include "cui_logview_internal.h"
#include "cui_internal.h"

#include <stdio.h>

#ifdef CUI_WIN_TEXT
#include <cui/cui_wintext.h>
#endif

/* ============================================================================
 *  一、字体
 * ----------------------------------------------------------------------------
 *  正文字体要求三条，缺一不可：
 *    1) 等宽（ASCII 每字符一格）——否则日志的列对齐全废；
 *    2) 有中文回退——串口日志里中文是常态；
 *    3) 走"编辑器行框"（cui__font_editor_metrics）——紧凑且视觉居中：
 *       行框只按可打印 ASCII 的真实墨迹上下界 + 各 1 逻辑点算，
 *       15px 字号下是 19px 而不是整字体极限盒给出的 22px。
 *       汉字另有一套"墨迹中心对齐"处理（CUI 的 cui__fallback_shift）：
 *       汉字的字身框下沿就压在基线上、没有降部，直接共基线会比拉丁字母
 *       高出 0.13em，看着"汉字偏上、行底空"；CUI 在绘制时把回退字形整体
 *       下沉同样的量，两种文字的视觉中心才对齐。
 *  控制标签字体（lv_control_load）也要打同一个标记：它和正文一起参与
 *  max() 合并行框，漏掉它整行就会被它的极限墨迹盒撑高。
 *  Consolas + NSimSun 回退正好满足前两条，CUI 的 CUI_FONT_MONO 默认角色
 *  其实就是同一套配置，所以这里不再自带 TTF：原项目为了"不依赖宿主装了
 *  什么字体"而自带 simsun.ttc 读取（40 行 + 64 MB 上限 + 失败路径），
 *  但既然宿主已经内置字体资源，重复自带只会让组件体积和启动时间变差。
 *
 *  控制标签字体必须**非等宽**：要把 "ESC" 三个字母按自然字距排进一个小方块，
 *  用等宽字体反而空洞。所以单独加载一个 family（默认 Consolas，weight 400）。
 * ==========================================================================*/
cui_font lv_font_load(cui_ctx *ui, cui_logview_view *v) {
    (void)v;
    if (!ui) return -1;
#ifdef CUI_WIN_TEXT
    cui_font mono = cui_font_load_system(ui, "Consolas", 400, true);
    cui_font chinese = cui_font_load_system(ui, "NSimSun", 400, false);
    if (mono < 0 || chinese < 0) return -1;
    cui_font_add_fallback(ui, mono, chinese);
    /* 两个专属字体都采用编辑器行框，后台与 UI 共用同一基线策略；
     * 否则排版层算出的 baseline 与绘制层的 ascent 会差 1~2 像素。 */
    cui__font_editor_metrics(ui, mono);
    cui__font_editor_metrics(ui, chinese);
    return mono;
#else
    /* 非 Windows 平台没有系统字体服务，退回 CUI 内置等宽角色。 */
    cui__font_editor_metrics(ui, CUI_FONT_MONO);
    return CUI_FONT_MONO;
#endif
}

/* 宿主可用的公开入口：正文那套等宽字体，见 cui_logview.h 的说明。 */
cui_font cui_logview_mono_font(cui_ctx *ui) {
    return lv_font_load(ui, NULL);
}

cui_font lv_control_load(cui_ctx *ui, cui_logview_view *v) {
    if (!ui) return -1;
#ifdef CUI_WIN_TEXT
    cui_font font = cui_font_load_system(ui, v->control_family, (int)v->control_style.weight, false);
    /* 控制标签（ESC / CR / LF 反显块）与正文共用同一行框，必须一起走编辑器
     * 度量：否则它会用整字体的极限墨迹盒参与 max()，把整行从 1.2em 撑到
     * 1.5em——多出来的空白全落在行底，正文看起来就是"偏上、底部空"。 */
    if (font >= 0) cui__font_editor_metrics(ui, font);
    return font;
#else
    return lv_font_load(ui, v);
#endif
}

/* ============================================================================
 *  二、生命周期
 * ==========================================================================*/
cui_logview_status cui_logview_view_create(cui_ctx *ui, const cui_logview_view_desc *d, cui_logview_view **out) {
    if (out) *out = NULL;
    if (!ui || !d || !out || !d->path) return CUI_LOGVIEW_INVALID;
    cui_logview_view *v = calloc(1, sizeof *v);
    if (!v) return CUI_LOGVIEW_NOMEM;
    /* 控制标签样式：family 字符串由本对象持有副本，调用方可以立刻释放 desc。
     * 默认值在这里补齐（而不是在头文件里用宏），因为 weight/size_scale 是
     * 浮点/整型混合，"0 表示默认"最省事。 */
    v->control_style = d->control_style;
    const char *family = d->control_style.family ? d->control_style.family : "Consolas";
    if (strlen(family) >= sizeof v->control_family) { free(v); return CUI_LOGVIEW_INVALID; }
    strcpy(v->control_family, family);
    v->control_style.family = v->control_family;
    if (!v->control_style.weight) v->control_style.weight = 400;
    if (!v->control_style.size_scale) v->control_style.size_scale = 1;
    if (v->control_style.weight < 100 || v->control_style.weight > 900 ||
        !isfinite(v->control_style.size_scale) ||
        v->control_style.size_scale < .5f || v->control_style.size_scale > 2) { free(v); return CUI_LOGVIEW_INVALID; }
    v->draw_font = lv_font_load(ui, v);
    v->control_font = lv_control_load(ui, v);
    if (v->draw_font < 0 || v->control_font < 0) { free(v); return CUI_LOGVIEW_INVALID; }
    if (cui__lv_mutex_init(&v->lock)) goto failed_mutex;
    if (cui__lv_cond_init(&v->wake)) goto failed_cond;
    /* 任务槽 64 / 载荷 16 MiB / 单次切片 256 KiB：
     *   64 个槽足够容纳"打开 + 索引 + 一屏读页 + 若干追加"的并发；
     *   16 MiB 载荷上限对应一个 4 屏的正文窗口；
     *   256 KiB 切片在机械硬盘上正好是一次寻道能顺读完的量。 */
    cui_logview_file_opts fo = {0}; fo.writable = d->writable;
    cui_logview_worker_opts wo = {64, 16 * 1024 * 1024, 256 * 1024};
    cui_logview_status status = cui_logview_worker_start(d->path, d->create, &fo, &wo, &v->io, &v->open_id);
    if (status != CUI_LOGVIEW_OK) goto failed_worker;
    v->size = d->font_size > 0 ? d->font_size : 14;
    if (!isfinite(v->size)) v->size = 14;
    if (v->size < 8) v->size = 8;
    if (v->size > 24) v->size = 24;
    v->copy_limit = d->copy_limit ? d->copy_limit : 1024 * 1024;
    if (v->copy_limit > 4 * 1024 * 1024) v->copy_limit = 4 * 1024 * 1024;
    v->no_probe = d->no_probe;
    v->dirty = true; v->pref_x = -1; v->status = CUI_LOGVIEW_PENDING;
    /* 搜索器先建：同词高亮、搜索栏、概览三处都要用它，且它借用 v->io，
     * 所以必须在 worker 之后、排版线程之前创建。 */
    if (cui_logview_search_create(v->io, NULL, &v->find.engine) != CUI_LOGVIEW_OK) {
        cui_logview_worker_destroy(v->io); goto failed_worker;
    }
    v->find.next_id = 1;
    if (lv_appearance_init(v) != CUI_LOGVIEW_OK) {
        lv_find_destroy(v); cui_logview_worker_destroy(v->io); goto failed_worker;
    }
    if (cui__lv_thread_start(&v->thread, lv_layout_main, v)) {
        lv_appearance_destroy(v); lv_find_destroy(v); lv_occurrence_destroy(v);
        cui_logview_worker_destroy(v->io); goto failed_worker;
    }
    *out = v; return CUI_LOGVIEW_OK;
failed_worker:
    cui__lv_cond_destroy(&v->wake);
failed_cond:
    cui__lv_mutex_destroy(&v->lock);
failed_mutex:
    free(v); return CUI_LOGVIEW_IO;
}

/* 销毁顺序是硬约定，错的顺序会崩：
 *    1) 置 closing + 唤醒排版线程 + join       —— 它可能正在等文件任务
 *    2) 搜索栏 / 词法（它们借用 worker）
 *    3) 同词搜索器、文件 worker
 *    4) 快照、锁
 *  反过来的话，排版线程会在 worker 已经销毁之后继续 submit，访问已释放内存。 */
void cui_logview_view_destroy(cui_logview_view *v) {
    if (!v) return;
    cui__lv_lock(&v->lock); v->closing = true; cui__lv_signal(&v->wake); cui__lv_unlock(&v->lock);
    cui__lv_join(v->thread);
    lv_find_destroy(v); lv_appearance_destroy(v); lv_occurrence_destroy(v);
    cui_logview_worker_destroy(v->io);
    lv_snapshot_free(v->ready); lv_snapshot_free(v->shown); lv_snapshot_free(v->staged);
    free(v->range_data);
    cui__lv_cond_destroy(&v->wake); cui__lv_mutex_destroy(&v->lock);
    free(v);
}

/* ============================================================================
 *  三、排版请求与每帧轮询
 * ----------------------------------------------------------------------------
 *  lv_request() 的"seeded"优化值得单独说明：
 *  用户每次滚动一行，锚点只移动了几十个字节。如果每次都从锚点后退找行首，
 *  就要重读 64 KiB、重排一整屏。而旧快照里其实**已经有**这一行的起点、行号和
 *  字素宽度。所以这里先在 shown 里找"包含新锚点的那一行"，把它前面 2 屏的位置
 *  作为排版起点直接告诉后台（job.seeded = true），后台就不用再找行首了。
 *  这条优化把小步滚动的代价从"读盘 + 全屏重排"降到"读盘 + 增量排版"。
 * ==========================================================================*/
void lv_request(cui_logview_view *v) {
    v->dirty = true;
    if (!v->opened || v->width <= 0 || v->height <= 0) return;
    cui__lv_lock(&v->lock);
    /* 单飞 + 尾部合并。
     *
     * 跟随末尾时每来一块数据都会要求重排。如果上一份还没排完就换代，后台排版
     * 会在 lv_cancelled 处被打断，紧接着下一份又被下一代打断——一旦追加快于
     * 排版（超长行、慢盘、规则很重），就会出现"每一份都没落地"的活锁，视口
     * 停在原地看着数据往下堆。跟随请求与在飞请求的差别只是尾巴又长了一截，
     * 让它把手上的这份排完、结果落地后本帧末尾再发一份即可：吞吐只受排版
     * 速度限制，画面持续推进。
     *
     * 位置类请求（滚动/跳转/字号/切主题）不参与合并——用户要立刻响应：只要
     * 退出跟随或几何变了，这里就走正常路径换代，把在飞任务取消掉。 */
    if (v->following && v->job.tail && (v->pending || v->busy || v->ready) &&
        v->job.width == v->width && v->job.height == v->height &&
        v->job.font_size == v->size) {
        cui__lv_unlock(&v->lock);
        return;   /* dirty 保持为真：结果落地后本帧末尾会再发一次 */
    }
    v->generation++;
    v->job.generation = v->generation;
    v->job.anchor = v->following ? v->info.size : v->anchor;
    if (v->job.anchor > v->info.size) v->job.anchor = v->info.size;
    v->job.size = v->info.size; v->job.font_size = v->size;
    v->job.width = v->width; v->job.height = v->height;
    v->job.center = v->center_match; v->job.tail = v->following; v->job.shift = v->shift;
    v->job.prefetch = v->prefetch; v->job.seeded = false;
    /* 相邻滚动直接复用已验证的显示行起点和行号，不再倒退读取/重复排版。 */
    lv_snapshot *shown = v->shown;
    if (shown && shown->width == v->width && shown->font_size == v->size) {
        unsigned screen = (unsigned)fmaxf(1, ceilf(v->height / shown->line_height));
        for (unsigned i = 0; i < shown->count; i++) {
            if (shown->rows[i].start <= v->job.anchor &&
                (v->job.anchor < shown->rows[i].next ||
                 (shown->eof && v->job.anchor == shown->size && i + 1 == shown->count))) {
                /* 只往回退 2 屏：再早的行不会出现在新视口里，带上去只是浪费。 */
                if (i >= screen * 2 || shown->rows[0].start == 0) {
                    unsigned start = i >= screen * 2 ? i - screen * 2 : 0;
                    lv_row *row = &shown->rows[start];
                    v->job.seeded = true; v->job.start = row->start; v->job.logical = row->logical_start;
                    v->job.number = row->number; v->job.number_known = row->number_known;
                }
                break;
            }
        }
    }
    v->pending = true; v->layout_completed = v->layout_total = 0;
    v->layout_error = CUI_LOGVIEW_PENDING;
    cui__lv_signal(&v->wake); cui__lv_unlock(&v->lock);
    v->dirty = false; v->shift = 0;
}

/* 文件信息单调合并：早提交的任务可能晚返回，绝不能让它把长度改小。 */
static void lv_info(cui_logview_view *v, const cui_logview_progress *p) {
    if (!p->file_info_valid) return;
    if (p->file.size > v->info.size) v->info.size = p->file.size;
    if (p->file.indexed_bytes >= v->info.indexed_bytes) {
        v->info.indexed_bytes = p->file.indexed_bytes; v->info.known_lines = p->file.known_lines;
    }
    v->info.index_complete = v->info.indexed_bytes == v->info.size;
}

/* ----------------------------------------------------------------------------
 *  每帧一次：收取所有"属于 UI 线程"的异步结果
 * --------------------------------------------------------------------------
 *  为什么只 take 自己的 ID：worker 里有 64 个槽，排版线程也在用。UI 如果
 *  盲目扫描全部槽位就会"抢走"排版线程的读页结果，导致排版永远等不到数据
 *  （自己 take 走了，对方 take 就是 PENDING→NOT_FOUND）。所以每个生产者
 *  只认自己记下的 ID。
 *
 *  顺序也有讲究：
 *    1) 先收文件和写/索引/复制结果（可能改变 info.size，进而决定要不要重排）
 *    2) 再交换排版快照（用 1) 更新过的几何去校验世代）
 *    3) 最后轮询搜索/样式/同词/选词（它们可能需要 wakeup）
 *
 *  render=false 是"后台泵"：只收 IO 结果、更新长度，不排版、不提交索引/刷新、
 *  不请求唤醒。标签页在后台不绘制时，宿主必须每帧调它一次——否则追加任务的
 *  完成项没人 take，32 个槽被占满，之后的 append 全部 WOULD_BLOCK，宿主只能
 *  丢显示数据（串口多开时这就是"后台标签丢很多"的直接原因）。
 * -------------------------------------------------------------------------*/
static void lv_poll_ex(cui_ctx *ui, cui_logview_view *v, bool render) {
    cui_logview_result r = {0};
    bool changed = false;
    if (v->open_id && cui_logview_worker_take(v->io, v->open_id, &r) == CUI_LOGVIEW_OK) {
        v->open_id = 0; v->status = r.progress.status;
        v->opened = v->status == CUI_LOGVIEW_OK; lv_info(v, &r.progress);
        /* 打开时是空文件（串口日志就是新建一个空临时文件）：默认贴住末尾跟随。
         * 判据取打开那一刻的文件长度，而不是"首份快照装不装得下一屏"——首份
         * 快照落到哪一帧不确定，那时视口可能还没量过（height 为 0），拿它判会把
         * 空日志判成"装不下"，于是数据一到就沉到视口下面。已有内容的大文件
         * 仍然从文件头开始看，不能一打开就跳到结尾。 */
        if (v->opened && !v->shown && r.progress.file_info_valid && r.progress.file.size == 0)
            v->following = true;
        cui_logview_result_dispose(&r); changed = v->opened;
    }
    for (unsigned i = 0; i < 32; i++) if (v->writes[i] && cui_logview_worker_take(v->io, v->writes[i], &r) == CUI_LOGVIEW_OK) {
        v->writes[i] = 0; v->append_status = r.progress.status; lv_info(v, &r.progress);
        if (r.progress.completed) changed = true;
        cui_logview_result_dispose(&r);
    }
    /* 最多保留一个刷新任务（异步探测外部追加），文件操作仍由后台串行执行。 */
    if (v->refresh_id && cui_logview_worker_take(v->io, v->refresh_id, &r) == CUI_LOGVIEW_OK) {
        v->refresh_id = 0;
        uint64_t previous_size = v->info.size;
        lv_info(v, &r.progress);
        if (v->info.size > previous_size) changed = true;
        if (r.progress.status != CUI_LOGVIEW_OK) v->status = r.progress.status;
        /* STALE 一旦出现就是永久的：外部截断/改写的文件，行索引全部作废。 */
        if (r.progress.status == CUI_LOGVIEW_STALE) v->refresh_stale = true;
        cui_logview_result_dispose(&r);
    }
    if (v->opened && !v->refresh_stale && !v->no_probe) {
        double now = cui_time(ui);
        /* 200 ms 一次刷新：串口工具里数据到达的节奏远慢于此；
         * 背压时缩短到 20 ms 重试，避免队列满时静默停止刷新。
         * 后台标签不主动刷新：信息由 append 的完成项带回，没必要多占 worker。 */
        if (render && !v->refresh_id && now >= v->refresh_at) {
            cui_logview_request q = {0}; q.kind = CUI_LOGVIEW_TASK_REFRESH;
            cui_logview_status status = cui_logview_worker_submit(v->io, &q, &v->refresh_id);
            v->refresh_at = now + (status == CUI_LOGVIEW_WOULD_BLOCK ? .02 : .2);
        }
        /* 空闲宿主也唤醒：没有外部输入时也需要下一帧来消费刷新结果。 */
        if (render) cui_request_wakeup(ui, v->refresh_id ? .02f : (float)fmax(0, v->refresh_at - now));
    }
    if (v->index_id) {
        cui_logview_worker_progress(v->io, v->index_id, &v->index_progress);
        lv_info(v, &v->index_progress);
        if (cui_logview_worker_take(v->io, v->index_id, &r) == CUI_LOGVIEW_OK) {
            v->index_id = 0; lv_info(v, &r.progress);
            if (r.progress.status != CUI_LOGVIEW_OK) v->status = r.progress.status;
            /* 索引补齐后 "..." 要变成真实行号，所以需要重排一次。 */
            else if (v->shown && !v->shown->rows[0].number_known) changed = true;
            cui_logview_result_dispose(&r);
        }
    }
    if (v->copy_id && cui_logview_worker_take(v->io, v->copy_id, &r) == CUI_LOGVIEW_OK) {
        v->copy_id = 0; v->copy_status = r.progress.status;
        /* 选区是**原文字节**，行尾那些零宽 CR（`\r\n` 里的，或者一行末尾连着好几个
         * 的）会被 End/拖到行尾一起圈进来：用户看不见，粘出去却是不可见字符。
         * 只截尾部，且一路截到底——多行选区中段的 CRLF 是真正要保留的换行，
         * 不能动；靠前那一端的 CR 本来就不在范围里。 */
        const char *bytes = (const char *)r.data;
        size_t length = bytes ? r.data_size : 0;
        while (length && bytes[length - 1] == '\r') length--;
        if (v->copy_status == CUI_LOGVIEW_OK) {
            /* 剪贴板 API 收 C 字符串：内容里出现 NUL 就无法无损表达，
             * 明确报 INVALID 而不是悄悄截断。 */
            if (memchr(bytes, 0, length)) v->copy_status = CUI_LOGVIEW_INVALID;
            else {
                char *text = malloc(length + 1);
                if (!text) v->copy_status = CUI_LOGVIEW_NOMEM;
                else {
                    memcpy(text, bytes, length); text[length] = 0;
                    cui_set_clipboard_text(ui, text);
                    free(text);
                }
            }
        }
        cui_logview_result_dispose(&r);
    }
    if (v->range_id && cui_logview_worker_take(v->io, v->range_id, &r) == CUI_LOGVIEW_OK) {
        v->range_id = 0;
        v->range_status = r.progress.status;
        free(v->range_data);
        v->range_data = NULL;
        v->range_len = 0;
        v->range_ready = false;
        if (v->range_status == CUI_LOGVIEW_OK) {
            /* 选区原文按字节长度计（可含 NUL）：末尾补一个 NUL 只是方便当文本用。 */
            const char *bytes = (const char *)r.data;
            size_t length = bytes ? r.data_size : 0;
            char *buf = (char *)malloc(length + 1);
            if (!buf) v->range_status = CUI_LOGVIEW_NOMEM;
            else {
                if (length) memcpy(buf, bytes, length);
                buf[length] = 0;
                v->range_data = buf;
                v->range_len = length;
                v->range_ready = true;
            }
        }
        cui_logview_result_dispose(&r);
    }
    /* 后台泵到这里就够了：显示相关的事（快照交换、样式补齐、排版请求）
     * 都留给真正绘制的那一帧。changed 记成 dirty，切回前台立即重排。 */
    if (!render) {
        if (changed) v->dirty = true;
        return;
    }
    /* ---- 帧边界交换整个快照 ---- */
    cui__lv_lock(&v->lock);
    lv_snapshot *ready = v->ready; v->ready = NULL;
    cui_logview_status error = v->layout_error;
    cui__lv_unlock(&v->lock);
    /* staged 是"拿到了但词法样式还没补齐"的快照。先换进来，若补色不成功就
     * 留在 staged 里下一帧再试——绝不能拿一个样式不全的快照去替换 shown。 */
    if (ready) { lv_snapshot_free(v->staged); v->staged = ready; }
    ready = v->staged; v->staged = NULL;
    if (ready) {
        /* 预取期间（prefetch）后台可能比 UI 跑得快：交付时按最新锚点重定位，
         * 找不到锚点就丢弃这份快照，否则视口会往回跳一屏。 */
        if (ready->prefetch && ready->generation == v->generation) {
            unsigned screen = (unsigned)fmaxf(1, ceilf(v->height / ready->line_height));
            bool found = false;
            for (unsigned i = 0; i < ready->count; i++) if (ready->rows[i].start == v->anchor &&
                (ready->eof || ready->count - i >= screen)) { ready->top = i; found = true; break; }
            v->prefetch = false;
            if (!found) { lv_snapshot_free(ready); ready = NULL; v->dirty = true; }
        }
    }
    if (ready && ready->generation == v->generation && !lv_body_styles_prepare(ui, v, ready)) {
        v->staged = ready; ready = NULL;   /* 样式未齐：下一帧再来 */
    }
    if (ready) {
        if (ready->generation == v->generation) {
            bool first = v->shown == NULL;
            lv_snapshot_free(v->shown); v->shown = ready;
            v->center_match = false; v->anchor = ready->rows[ready->top].start;
            v->status = CUI_LOGVIEW_OK;
            v->scroll_pending = 0; v->prefetch = false;
            /* 首次加载就发现"内容不足一屏且已到文件末尾"→ 自动进入跟随模式，
             * 这是串口工具的默认期望（打开就跟着尾部走）。 */
            if (first && ready->eof && (float)ready->count * ready->line_height <= v->height) v->following = true;
            if (v->info.index_complete && !ready->rows[0].number_known) changed = true;
            /* 键盘在"冷启动"时按下的方向键会先记在 pending_key 里，
             * 等第一份快照到位后再执行，否则会没有几何可移动。 */
            if (v->pending_key != CUI_KEY_NONE) {
                cui_key key = v->pending_key; bool extend = v->pending_extend;
                v->pending_key = CUI_KEY_NONE; lv_move(v, key, extend, false);
            }
        } else lv_snapshot_free(ready);
    } else if (error != CUI_LOGVIEW_OK && error != CUI_LOGVIEW_PENDING && error != CUI_LOGVIEW_CANCELLED) {
        v->status = error;
    }
    /* 索引任务：一次只挂一个，完成后再补下一个（index 是分片推进的长任务）。
     * LIMIT 表示目录预算耗尽，再提交也没意义。 */
    if (v->opened && !v->refresh_stale && !v->index_id && !v->info.index_complete && v->status != CUI_LOGVIEW_LIMIT) {
        cui_logview_request q = {0}; q.kind = CUI_LOGVIEW_TASK_INDEX;
        cui_logview_worker_submit(v->io, &q, &v->index_id);
    }
    if (v->refresh_stale) v->status = CUI_LOGVIEW_STALE;
    if (!v->refresh_stale && (changed || v->dirty)) lv_request(v);
    lv_find_poll(ui, v);
    lv_appearance_poll(ui, v);
    lv_occurrence_poll(ui, v);
    lv_word_poll(ui, v);
}

void lv_poll(cui_ctx *ui, cui_logview_view *v) { lv_poll_ex(ui, v, true); }

/* 后台推进：只收 IO 完成项，不排版、不唤醒。见 lv_poll_ex 文件内说明。 */
void cui_logview_view_pump(cui_ctx *ui, cui_logview_view *v) {
    if (!v) return;
    lv_poll_ex(ui, v, false);
}

/* ============================================================================
 *  四、宿主可调用的状态操作
 * ==========================================================================*/

/* 追加：只做"提交任务"，不等结果。32 个槽是"最多 32 次未完成的追加"，
 * 满了返回 WOULD_BLOCK（调用方应该丢弃或等下一帧），而不是排队吃内存。 */
cui_logview_status cui_logview_view_append(cui_logview_view *v, const void *text, size_t length) {
    if (!v || (!text && length)) return CUI_LOGVIEW_INVALID;
    for (unsigned i = 0; i < 32; i++) if (!v->writes[i]) {
        cui_logview_request q = {0}; q.kind = CUI_LOGVIEW_TASK_APPEND; q.data = text; q.length = length;
        cui_logview_status status = cui_logview_worker_submit(v->io, &q, &v->writes[i]);
        v->append_status = status == CUI_LOGVIEW_OK ? CUI_LOGVIEW_PENDING : status;
        return status;
    }
    return CUI_LOGVIEW_WOULD_BLOCK;
}

/* 跳转：用原文字节偏移定位，不用"第几行"或"多少像素"。
 * 理由：行号会随追加而变，像素会随字号/折行而变，字节偏移永不变。 */
void cui_logview_view_reveal(cui_logview_view *v, uint64_t offset, bool tail) {
    if (!v) return;
    v->center_match = false;
    lv_annotations_clear_hover(v);
    v->pending_key = CUI_KEY_NONE;
    v->prefetch = false; v->scroll_pending = 0;
    v->anchor = offset < v->info.size ? offset : v->info.size;
    v->following = tail; v->shift = 0;
    lv_request(v);
}

/* 居中跳转：同样按字节偏移定位，但把目标行放到视口正中，并退出跟随。
 * 用途是"把光标/选区挪回眼前"（状态栏的行列格点击）——这时用户已经知道
 * 自己在哪一行，缺的是上下文，所以不采用 reveal 的"贴顶"语义。 */
void cui_logview_view_reveal_center(cui_logview_view *v, uint64_t offset) {
    if (!v) return;
    lv_annotations_clear_hover(v);
    v->pending_key = CUI_KEY_NONE;
    v->prefetch = false; v->scroll_pending = 0;
    v->anchor = offset < v->info.size ? offset : v->info.size;
    v->following = false; v->shift = 0;
    v->center_match = true;
    lv_request(v);
}

/* ----------------------------------------------------------------------------
 *  搜索结果跳转：中间三分之一是"稳定区"
 * --------------------------------------------------------------------------
 *  如果每次跳转都把目标放到屏幕正中，连续按 F3 时每一屏的上下文都会大幅变动，
 *  眼睛跟不上。所以：
 *    · 目标已经落在屏幕中间 1/3 → 什么都不做（连续命中同一屏时画面不动）；
 *    · 目标在缓存内但不在稳定区 → 只滚动本地快照（立即响应，无 IO）；
 *    · 目标不在缓存内 → 交给后台重排，并标记 center_match 让目标居中。
 * -------------------------------------------------------------------------*/
void lv_reveal_match(cui_logview_view *v, uint64_t offset) {
    if (!v) return;
    lv_snapshot *s = v->shown;
    unsigned screen = s ? (unsigned)fmaxf(1, floorf(v->height / s->line_height)) : 1;
    if (s && s->font_size == v->size && s->width == v->width) {
        for (unsigned i = 0; i < s->count; i++) {
            lv_row *row = &s->rows[i];
            if (offset < row->start || (offset >= row->next && !(s->eof && i + 1 == s->count && offset == row->end))) continue;
            float y = ((float)i - (float)s->top + .5f) * s->line_height;
            if (y >= v->height / 3 && y <= v->height * 2 / 3) {
                /* 快速连续导航回到当前稳定区时，废弃尚未交付的远跳目标。 */
                if (v->center_match) {
                    v->center_match = false; v->prefetch = false; v->following = false;
                    v->anchor = s->rows[s->top].start; v->shift = 0; lv_request(v);
                }
                return;
            }
            /* 缓存内滚动的前提是"滚完还有完整一屏可显示"，否则不如重排。 */
            int top = (int)i - (int)(screen / 2);
            if ((top >= 0 || !s->rows[0].start) && (s->eof || (int)s->count - top >= (int)screen)) {
                if (top < 0) top = 0;
                cui_logview_view_scroll(v, top - (int)s->top); return;
            }
            break;
        }
    }
    /* 未缓存目标交由后台排版；以目标行为锚点并向前偏移半屏（center_match）。 */
    lv_annotations_clear_hover(v); v->pending_key = CUI_KEY_NONE;
    v->prefetch = false; v->scroll_pending = 0; v->following = false;
    v->anchor = offset < v->info.size ? offset : v->info.size;
    v->center_match = true; v->shift = 0; lv_request(v);
}

/* 字号变化保留顶部原文字节锚点；旧快照直到新视口完成才替换（不闪白）。 */
void cui_logview_view_font_size(cui_logview_view *v, float size) {
    if (!v || !isfinite(size)) return;
    if (size < 8) size = 8;
    if (size > 24) size = 24;
    if (v->size != size) { v->size = size; v->prefetch = false; v->scroll_pending = 0; lv_request(v); }
}

/* ----------------------------------------------------------------------------
 *  滚动
 * --------------------------------------------------------------------------
 *  三种情况：
 *    1) 目标行还在缓存内 → 直接改 top，立即响应（绝大多数滚轮）；
 *    2) 目标越过缓存末尾但已到文件末尾 → 贴住底部并打开跟随；
 *    3) 目标越过缓存 → 先滚到边缘，把"没滚成的行数"累加进 scroll_pending，
 *       连同锚点一起交给后台。这样连续快速滚轮不会丢行（每次都重排一屏，
 *       但行数累计正确）。
 *  第四条：还剩不到一屏就到缓存边缘时触发 prefetch。预取期间普通滚动不再
 *  取消后台任务，否则大文件里滚动会一直"取消-重发"，永远等不到结果。
 * -------------------------------------------------------------------------*/
void cui_logview_view_scroll(cui_logview_view *v, int rows) {
    if (!v || !rows || !v->shown) return;
    v->center_match = false;
    lv_annotations_clear_hover(v);
    v->pending_key = CUI_KEY_NONE;
    if (rows > 1024) rows = 1024;
    if (rows < -1024) rows = -1024;
    lv_snapshot *s = v->shown;
    rows += v->scroll_pending; v->scroll_pending = 0;
    if (rows > 1024) rows = 1024;
    if (rows < -1024) rows = -1024;
    unsigned screen = (unsigned)fmaxf(1, floorf(v->height / s->line_height));
    unsigned max = s->count > screen ? s->count - screen : 0;
    int next = (int)s->top + rows;
    v->following = false;
    if (next >= 0 && next <= (int)max) {
        s->top = (unsigned)next; v->anchor = s->rows[s->top].start;
        if (s->eof && s->top == max) v->following = true;
        /* 滚动会改变等待中的重排锚点，不能让旧目标完成后把视口拉回去。 */
        if (v->generation != s->generation && !v->prefetch) lv_request(v);
    } else if (next > (int)max && s->eof) {
        s->top = max; v->anchor = s->rows[max].start; v->following = true;
        if (v->generation != s->generation && !v->prefetch) lv_request(v);
    } else {
        /* 先用已缓存的部分立即移动，余量累积到最新任务，连续滚轮不丢行数。 */
        unsigned edge = next < 0 ? 0 : max;
        v->scroll_pending = next - (int)edge;
        if (!edge && !s->rows[0].start && next < 0) v->scroll_pending = 0;   /* 已在文件头 */
        s->top = edge; v->anchor = s->rows[edge].start;
        v->shift = v->scroll_pending; v->prefetch = false;
        if (v->scroll_pending) lv_request(v);
        return;
    }
    /* 距缓存边缘一屏时预取；预取中的普通滚动仅更新 top，不反复取消后台。 */
    if (!v->prefetch && s->font_size == v->size && s->width == v->width &&
        ((s->top < screen && s->rows[0].start) || (!s->eof && s->count - s->top < screen * 2))) {
        v->prefetch = true; lv_request(v);
    }
}

/* 设置原文选区，范围裁剪到当前已提交长度（对未来位置做选区是无意义的）。 */
void cui_logview_view_select(cui_logview_view *v, uint64_t anchor, uint64_t caret) {
    if (v) lv_word_cancel(v);
    if (!v) return;
    v->pending_key = CUI_KEY_NONE;
    v->selection = anchor < v->info.size ? anchor : v->info.size;
    v->caret = caret < v->info.size ? caret : v->info.size;
    v->pref_x = -1;
}

/* 复制：独立于排版。旧布局换代不会改变"正在复制的固定原文范围"。 */
cui_logview_status cui_logview_view_copy(cui_logview_view *v) {
    if (!v) return CUI_LOGVIEW_INVALID;
    if (v->copy_id) return CUI_LOGVIEW_WOULD_BLOCK;
    uint64_t a = v->selection < v->caret ? v->selection : v->caret;
    uint64_t b = v->selection > v->caret ? v->selection : v->caret;
    if (a == b) return CUI_LOGVIEW_RANGE;
    if (b - a > v->copy_limit) { v->copy_status = CUI_LOGVIEW_LIMIT; return CUI_LOGVIEW_LIMIT; }
    cui_logview_request q = {0}; q.kind = CUI_LOGVIEW_TASK_READ; q.position = a; q.length = (size_t)(b - a);
    cui_logview_status status = cui_logview_worker_submit(v->io, &q, &v->copy_id);
    v->copy_status = status == CUI_LOGVIEW_OK ? CUI_LOGVIEW_PENDING : status;
    return status;
}

/* 异步读取原文区间 [start,end)：宿主（标注插件输入）用。同一时刻只挂一个任务；
 * 结果由 lv_poll 收进 range_data，take_range 把所有权交出去。 */
cui_logview_status cui_logview_view_read_range(cui_logview_view *v, uint64_t start, uint64_t end) {
    if (!v) return CUI_LOGVIEW_INVALID;
    if (v->range_id) return CUI_LOGVIEW_WOULD_BLOCK;
    if (start >= end) return CUI_LOGVIEW_RANGE;
    if (end > v->info.size) { v->range_status = CUI_LOGVIEW_RANGE; return CUI_LOGVIEW_RANGE; }
    if (end - start > v->copy_limit) { v->range_status = CUI_LOGVIEW_LIMIT; return CUI_LOGVIEW_LIMIT; }
    free(v->range_data);
    v->range_data = NULL;
    v->range_len = 0;
    v->range_ready = false;
    cui_logview_request q = {0};
    q.kind = CUI_LOGVIEW_TASK_READ;
    q.position = start;
    q.length = (size_t)(end - start);
    cui_logview_status status = cui_logview_worker_submit(v->io, &q, &v->range_id);
    v->range_status = status == CUI_LOGVIEW_OK ? CUI_LOGVIEW_PENDING : status;
    return status;
}

cui_logview_status cui_logview_view_take_range(cui_logview_view *v, char **out, size_t *out_len) {
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!v) return CUI_LOGVIEW_INVALID;
    if (v->range_id) return CUI_LOGVIEW_PENDING;
    if (v->range_ready) {
        char *data = v->range_data;
        size_t len = v->range_len;
        v->range_data = NULL;
        v->range_len = 0;
        v->range_ready = false;
        if (out) *out = data;
        else free(data);
        if (out_len) *out_len = len;
        return CUI_LOGVIEW_OK;
    }
    return v->range_status == CUI_LOGVIEW_OK ? CUI_LOGVIEW_PENDING : v->range_status;
}

/* 光标行列：行号取排版快照里的逻辑行号（未索引时为 0，与行号栏的 "..."
 * 一致）；列按逻辑行内的字素计数，软换行不把列号打回 1。光标不在已排版区
 * 时无法定位；字节 0 是唯一不需要快照就能确定的锚点。
 * 算出来的行会顺手记进 caret_hint：光标滚出视口后，状态栏那一格靠它继续
 * 显示上次的位置（见 cui_logview_view_caret_hint）。 */
static void lv_caret_position(cui_logview_view *v, uint64_t *line, uint64_t *column) {
    *line = 0; *column = 0;
    if (v->caret == 0) { *line = 1; *column = 1; }
    lv_snapshot *s = v->shown;
    if (!s) return;
    int row = -1;
    for (unsigned i = 0; i < s->count; i++)
        if (v->caret >= s->rows[i].start && v->caret <= s->rows[i].end) row = (int)i;
    if (row < 0) return;
    lv_row *r = &s->rows[row];
    if (r->number_known) *line = r->number + 1;
    int first = row;
    while (first > 0 && s->rows[first - 1].logical_start == r->logical_start) first--;
    uint64_t col = 1;
    for (int i = first; i <= row; i++) {
        lv_row *rr = &s->rows[i];
        bool stop = false;
        for (unsigned j = 0; j < rr->count; j++) {
            if (rr->cells[j].start >= v->caret) { stop = true; break; }
            col++;
        }
        if (stop) break;
    }
    *column = col;
    /* 算到了就记下来：行号在没索引到的时候也是 0，只有列没有意义，
     * 所以只认"行已知"的那一次。 */
    if (*line) {
        v->caret_hint_line = *line;
        v->caret_hint_column = *column;
        v->caret_hint_known = true;
    }
}

/* 状态栏用：光标离屏时给上次算出的行列，保证那一格不会滚动一下就消失。 */
bool cui_logview_view_caret_hint(cui_logview_view *v, uint64_t *line, uint64_t *column) {
    if (!v || !v->caret_hint_known) return false;
    if (line) *line = v->caret_hint_line;
    if (column) *column = v->caret_hint_column;
    return true;
}

/* 停在行尾的端点之后，连着有几个看不见的 CR 字节。
 *
 * 只有 LF 结束逻辑行，行尾的 CR 是**零宽字素**：End 键选到行尾、拖到行尾都会把它
 * 圈进选区，用户眼里却看不到这个字符。数据里还可能连着好几个（`\r\r\n` 这种被
 * 工控设备当换行用的写法），所以这里要一路数到底，不能只看最后一个。
 *
 * 只对"选区在原文顺序里靠后的那一端"有意义：靠前那一端停在行尾时，这些 CR 在它
 * 前面、根本不在选区里，再减就成了凭空减少。多行选区中间那些 CRLF 也不处理——
 * 它们是用户真正要保留的换行。
 *
 * 端点不在已排版快照里时判不出来，返回 0（宁可多数一个字节，也不能凭空减——
 * 数字变小但内容没变更让人困惑）。 */
static unsigned lv_trailing_cr(cui_logview_view *v, uint64_t at) {
    lv_snapshot *s = v->shown;
    if (!s || !at) return 0;
    for (unsigned i = 0; i < s->count; i++) {
        lv_row *r = &s->rows[i];
        if (r->end != at || !r->count) continue;
        unsigned n = 0;
        while (n < r->count) {
            const lv_cell *cell = &r->cells[r->count - 1 - n];
            if (cell->length || cell->control || cell->text[0] != '\r') break;
            n++;
        }
        return n;
    }
    return 0;
}

/* 对外状态快照：只复制值，不泄露任何工作线程内部指针。 */
void cui_logview_view_get_state(cui_logview_view *v, cui_logview_view_state *out) {
    if (!v || !out) return;
    memset(out, 0, sizeof *out);
    out->requested_generation = v->generation; out->requested_size = v->size;
    out->top_byte = v->anchor; out->anchor = v->selection; out->caret = v->caret;
    uint64_t span = v->caret > v->selection ? v->caret - v->selection : v->selection - v->caret;
    if (span) {
        /* 只在靠后的那一端剪行尾 CR；无选区时根本不查——0 - 1 会回绕成天文数字。 */
        uint64_t hi = v->caret > v->selection ? v->caret : v->selection;
        unsigned ghost = lv_trailing_cr(v, hi);
        out->selection_bytes = span > ghost ? span - ghost : 0;
    }
    out->size = v->info.size; out->known_lines = v->info.known_lines;
    out->following = v->following; out->index_complete = v->info.index_complete;
    out->status = v->status; out->copy_status = v->copy_status; out->append_status = v->append_status;
    lv_caret_position(v, &out->caret_line, &out->caret_column);
    if (v->shown) {
        out->displayed_generation = v->shown->generation; out->displayed_size = v->shown->font_size;
        out->displayed_width = v->shown->width;
        unsigned screen = (unsigned)ceilf(v->height / v->shown->line_height);
        out->visible_rows = v->shown->count - v->shown->top;
        if (out->visible_rows > screen) out->visible_rows = screen;
    }
    cui__lv_lock(&v->lock);
    out->loading = v->pending || v->busy || v->open_id != 0 || v->staged != NULL;
    out->layout_completed = v->layout_completed; out->layout_total = v->layout_total;
    cui__lv_unlock(&v->lock);
}

/* ============================================================================
 *  五、命中测试与键盘移动
 * ==========================================================================*/

/* 按"字素矩形的半宽分界"命中，不按字节数也不按"中文算两列"猜测。
 * 用半宽而不是左边界，是因为点在一个字符的右半边时用户期望落在这个字符之后。 */
uint64_t lv_hit(cui_logview_view *v, float x, float y, uint64_t *logical) {
    lv_snapshot *s = v->shown;
    if (!s) { *logical = 0; return 0; }
    int row = (int)s->top + (int)floorf(y / s->line_height);
    if (row < 0) row = 0;
    if (row >= (int)s->count) row = (int)s->count - 1;
    lv_row *r = &s->rows[row]; *logical = r->logical_start;
    for (unsigned i = 0; i < r->count; i++) if (x < r->cells[i].x + r->cells[i].width * .5f) return r->cells[i].start;
    return r->end;
}

/* 光标所在的显示行；软换行的边界归属后一个显示行（与编辑器一致）。 */
static int lv_caret_row(lv_snapshot *s, uint64_t caret) {
    int found = -1;
    for (unsigned i = 0; i < s->count; i++) if (caret >= s->rows[i].start && caret <= s->rows[i].end) found = (int)i;
    return found;
}

/* ----------------------------------------------------------------------------
 *  方向键 / Home / End
 * --------------------------------------------------------------------------
 *  三个细节：
 *    · 上下移动要保持"期望列"（pref_x）：从长行移到短行再移回来，列号不能丢。
 *      pref_x 只在上下移动时保留，左右移动会清掉。
 *    · Shift 扩展选区（动 caret 不动 selection），否则两者一起动。
 *    · 有选区时按左/右先"塌缩到选区边缘"，这是所有编辑器的通用行为。
 *    · 目标行不在当前快照里时，先 reveal 再记 pending_key，等新快照到位后重放
 *      这个按键（见 lv_poll 里的 pending_key 处理）。
 * -------------------------------------------------------------------------*/
void lv_move(cui_logview_view *v, cui_key key, bool extend, bool control) {
    if (!v->shown) return;
    lv_snapshot *s = v->shown;
    uint64_t pos = v->caret;
    if (control && (key == CUI_KEY_HOME || key == CUI_KEY_END)) {
        pos = key == CUI_KEY_HOME ? 0 : v->info.size;
        v->caret = pos; if (!extend) v->selection = pos;
        cui_logview_view_reveal(v, pos, key == CUI_KEY_END); return;
    }
    if (!extend && v->selection != pos && (key == CUI_KEY_LEFT || key == CUI_KEY_RIGHT)) {
        if (key == CUI_KEY_LEFT && v->selection < pos) pos = v->selection;
        if (key == CUI_KEY_RIGHT && v->selection > pos) pos = v->selection;
    } else {
        int ri = lv_caret_row(s, pos);
        if (ri < 0) { cui_logview_view_reveal(v, pos, false); return; }
        lv_row *row = &s->rows[ri];
        if (key == CUI_KEY_HOME) pos = row->start;
        else if (key == CUI_KEY_END) pos = row->end;
        else if (key == CUI_KEY_LEFT) {
            if (pos == row->start && ri > 0) {
                lv_row *previous = &s->rows[ri - 1];
                pos = previous->end;
                /* 软换行时上一行的 end 与本行 start 相同，要再退一个末字素。 */
                if (pos == v->caret && previous->count) pos = previous->cells[previous->count - 1].start;
            }
            else if (pos == row->start && ri == 0 && pos) {
                /* 已经在缓存第一行：必须重排到更早的位置，记下按键等重放。 */
                cui_logview_view_reveal(v, pos - 1, false);
                v->pending_key = key; v->pending_extend = extend; return;
            }
            else for (unsigned i = 0; i < row->count; i++) if (row->cells[i].end >= pos) { pos = row->cells[i].start; break; }
        } else if (key == CUI_KEY_RIGHT) {
            if (pos == row->end && ri + 1 < (int)s->count) pos = s->rows[ri + 1].start;
            else for (unsigned i = 0; i < row->count; i++) if (row->cells[i].end > pos) { pos = row->cells[i].end; break; }
        } else if (key == CUI_KEY_UP || key == CUI_KEY_DOWN) {
            if (v->pref_x < 0) {
                v->pref_x = 0;
                for (unsigned i = 0; i < row->count; i++) {
                    if (row->cells[i].start >= pos) break;
                    v->pref_x = row->cells[i].x + row->cells[i].width;
                }
            }
            int target = ri + (key == CUI_KEY_UP ? -1 : 1);
            if (target >= 0 && target < (int)s->count) {
                uint64_t logical;
                pos = lv_hit(v, v->pref_x, (float)(target - (int)s->top) * s->line_height + 1, &logical);
            } else {
                /* 目标行在缓存外：向上要"往前一字节"（会回到上一行末），
                 * 向下要"到本行末"（会进到下一行首）。 */
                if ((key == CUI_KEY_UP && row->start) || (key == CUI_KEY_DOWN && !s->eof)) {
                    cui_logview_view_reveal(v, key == CUI_KEY_UP ? row->start - 1 : row->end, false);
                    v->pending_key = key; v->pending_extend = extend;
                }
                return;
            }
        }
    }
    v->caret = pos; if (!extend) v->selection = pos;
    if (key != CUI_KEY_UP && key != CUI_KEY_DOWN) v->pref_x = -1;
    v->following = false;
    /* 保证光标可见：只在越出视口时滚动，避免每次移动都微调视口。 */
    int ri = lv_caret_row(s, pos);
    if (ri >= 0) {
        v->caret_line = s->rows[ri].logical_start;
        int screen = (int)fmaxf(1, floorf(v->height / s->line_height));
        if (ri < (int)s->top) cui_logview_view_scroll(v, ri - (int)s->top);
        else if (ri >= (int)s->top + screen) cui_logview_view_scroll(v, ri - (int)s->top - screen + 1);
    }
}

/* ============================================================================
 *  六、主题与样式
 * ==========================================================================*/

/* 默认深色主题：色相克制（蓝灰阶），只有搜索/注释有彩色。
 * 串口工具是长时间盯着的界面，高饱和配色很快会累。 */
void cui_logview_theme_default(cui_logview_theme *t) {
    if (!t) return;
    t->background = CUI_RGB(0x151a22); t->foreground = CUI_RGB(0xdce4ef);
    t->gutter_background = CUI_RGB(0x1d232d); t->gutter_border = CUI_RGB(0x303947); t->active_line_number = CUI_RGB(0xffffff);
    t->line_number = CUI_RGB(0x8996ab); t->current_line = CUI_RGB(0x253044);
    t->selection = CUI_RGB(0x375a82); t->caret = CUI_RGB(0xffffff);
    t->control_background = CUI_RGB(0x000000); t->control_foreground = CUI_RGB(0xe1ffb0);
    t->scrollbar = CUI_RGB(0x202936); t->thumb = CUI_RGB(0x697a91);
    t->search = CUI_RGB(0x665020); t->current_search = CUI_RGB(0xd38a25);
    t->annotation = CUI_RGB(0x83d5cb); t->annotation_wave = CUI_RGB(0x7ee38f);   /* 标注波浪线：提亮后的柔和绿色 */
    /* 标注卡片：比日志底色 #151a22 明显更亮的蓝灰，带 78% 不透明度（微透出下方正文）。 */
    t->annotation_card_background = CUI_RGBA(0x2b374ac8); t->annotation_card_border = CUI_RGB(0x4a5a73);
    t->tooltip_background = CUI_RGB(0x263445); t->tooltip_foreground = CUI_RGB(0xf0f3f7);
}

/* 浅色主题：独立配置而不是"深色取反"。取反会把黄色搜索标记变成蓝色，
 * 而且正文对比度会掉到 WCAG 下限以下。 */
void cui_logview_theme_light(cui_logview_theme *t) {
    if (!t) return;
    cui_logview_theme_default(t);
    t->background = CUI_RGB(0xffffff); t->foreground = CUI_RGB(0x24292f);
    t->gutter_background = CUI_RGB(0xf3f4f6); t->gutter_border = CUI_RGB(0xdce1e7); t->active_line_number = CUI_RGB(0x0969da);
    t->line_number = CUI_RGB(0x6e7781); t->current_line = CUI_RGB(0xf0f4f8);
    t->selection = CUI_RGB(0xadd6ff); t->caret = CUI_RGB(0x000000);
    t->scrollbar = CUI_RGB(0xeeeeee); t->thumb = CUI_RGB(0x9aa4af);
    t->search = CUI_RGB(0xffedab); t->current_search = CUI_RGB(0xf0bd54);
    t->annotation = CUI_RGB(0x0969da); t->annotation_wave = CUI_RGB(0x1a7f37);   /* 浅色底：深绿，保证对比度 */
    /* 标注卡片：白底日志上用淡蓝灰底 + 浅蓝灰描边区分，带 78% 不透明度。 */
    t->annotation_card_background = CUI_RGBA(0xe4ecf7c8); t->annotation_card_border = CUI_RGB(0xb8c6d9);
    t->tooltip_background = CUI_RGB(0xf3f5f7); t->tooltip_foreground = CUI_RGB(0x24292f);
}

/* 把前景色按 alpha 合成到背景上（整数运算，四舍五入）。
 * 只在主题/样式变化与 SGR 首次出现时调用，不在逐字素热路径上。 */
static cui_color lv_style_over(cui_color f, cui_color b) {
    unsigned a = f.a;
    return (cui_color){
        (uint8_t)((f.r * a + b.r * (255 - a) + 127) / 255),
        (uint8_t)((f.g * a + b.g * (255 - a) + 127) / 255),
        (uint8_t)((f.b * a + b.b * (255 - a) + 127) / 255), 255};
}

/* 同词高亮用"选区色降强度后合成到背景"：既能看出与搜索命中的区别，
 * 又不会比真正的选区更抢眼。 */
cui_color lv_occurrence_color(const cui_logview_theme *theme) {
    cui_color color = theme->selection;
    color.a = (uint8_t)((unsigned)color.a * 3 / 4);
    return lv_style_over(color, theme->background);
}

/* ----------------------------------------------------------------------------
 *  解析一个样式 ID：预计算 2×5 个前景色
 * --------------------------------------------------------------------------
 *  背景按"实际绘制顺序"逐层合成：
 *      底色（背景 / 当前行高亮）
 *        → 词法样式背景（可带 ADAPT_BACKGROUND 的 OKLab 映射）
 *        → 交互覆盖层（搜索 / 当前搜索 / 选区 / 同词）
 *  然后如果样式声明了 ADAPT_FOREGROUND，就按这个最终背景做 WCAG 对比度修正。
 *  关键点：**修正必须在所有背景叠加之后做**，否则"选区压在深色背景上"这种
 *  组合算出来的对比度是错的。
 * -------------------------------------------------------------------------*/
static void lv_resolve_style(cui_logview_view *v, unsigned id) {
    v->appearance.resolved_styles[id] = v->appearance.styles[id];
    if (v->appearance.styles[id].flags & CUI_LOGVIEW_ADAPT_BACKGROUND)
        v->appearance.resolved_styles[id].background = cui_logview_background_for_theme(
            v->appearance.styles[id].background, v->appearance.theme.background);
    cui_logview_text_style *style = &v->appearance.resolved_styles[id];
    cui_logview_theme *theme = &v->appearance.theme;
    for (unsigned active = 0; active < 2; active++) for (unsigned overlay = 0; overlay < 5; overlay++) {
        cui_color back = active ? lv_style_over(theme->current_line, theme->background) : theme->background;
        back = lv_style_over(style->background, back);
        if (overlay) back = lv_style_over(
            overlay == 1 ? theme->search : overlay == 2 ? theme->current_search :
            overlay == 4 ? lv_occurrence_color(theme) : theme->selection, back);
        v->appearance.foregrounds[active][overlay][id] =
            (style->flags & CUI_LOGVIEW_ADAPT_FOREGROUND) ?
            cui_logview_foreground_for_theme(v->appearance.styles[id].foreground, back, theme->background) :
            style->foreground;
    }
    /* resolved_styles[id].foreground 用"默认背景下的颜色"作为兜底，
     * lv_text_style() 走的就是这条路径（无覆盖、非当前行）。 */
    style->foreground = v->appearance.foregrounds[0][0][id];
}

/* 换主题：只重绘。不重新排版、不取消搜索、不动选区。
 * 未显式注册的样式跟随主题前景色，这样宿主只给主题就能让默认文本正常。 */
void cui_logview_view_set_theme(cui_logview_view *v, const cui_logview_theme *theme) {
    if (!v || !theme) return;
    v->appearance.theme = *theme;
    for (unsigned i = 0; i < CUI_LOGVIEW_STYLE_COUNT; i++) {
        if (!v->appearance.explicit_style[i]) v->appearance.styles[i].foreground = theme->foreground;
        lv_resolve_style(v, i);
    }
}

/* 注册一个样式的颜色/装饰。ID 0 是"默认样式"，宿主可以改但通常不该改。
 * 字体标志（BOLD/ITALIC）交给 painter 处理；下划线/删除线由本层自己画矩形——
 * 因为 CUI 的文本绘制没有下划线能力，自己画还能精确控制像素对齐。 */
cui_logview_status cui_logview_view_set_style(cui_logview_view *v, uint16_t id, const cui_logview_text_style *style) {
    if (!v || !style || id >= CUI_LOGVIEW_STYLE_COUNT ||
        (style->flags & ~(unsigned)(CUI_LOGVIEW_UNDERLINE | CUI_LOGVIEW_STRIKE | CUI_LOGVIEW_BOLD |
                                    CUI_LOGVIEW_ITALIC | CUI_LOGVIEW_ADAPT_BACKGROUND |
                                    CUI_LOGVIEW_ADAPT_FOREGROUND))) return CUI_LOGVIEW_INVALID;
    v->appearance.styles[id] = *style;
    v->appearance.explicit_style[id] = true;
    lv_resolve_style(v, id);
    return CUI_LOGVIEW_OK;
}

/* 换词法回调：结果面板里逐行抓的样式引用必须丢（它们来自旧回调的语义），
 * 正文的绘制快照**不丢**——原因见下面那行注释。 */
void cui_logview_view_set_lexer(cui_logview_view *v, const cui_logview_lexer_desc *desc) {
    if (!v) return;
    if (v->find.result_page) for (unsigned i = 0; i < v->find.result_page->count; i++) {
        cui_logview_style_release(v->find.result_page->rows[i].styles); v->find.result_page->rows[i].styles = NULL;
    }
    if (v->find.result_staged) for (unsigned i = 0; i < v->find.result_staged->count; i++) {
        cui_logview_style_release(v->find.result_staged->rows[i].styles); v->find.result_staged->rows[i].styles = NULL;
    }
    /* 正文快照留到新样式就绪为止：它是上一代规则的"分段 + 配色"，丢掉就等于
     * 下一次绘制整屏按默认样式（单一前景色）重画一遍——改一条规则的配色，正文
     * 就会白闪一下，串口日志尤其明显（每帧都在追加，新样式要好几帧才补齐）。
     * 留着是安全的：快照持有的是缓存块的引用计数，块本身由 lexer 管理且不会被
     * 这里释放；样式 id 在新旧两代里含义相同（都是"第 i 条规则"），所以这期间
     * 看到的是"旧分段配新颜色"，最多一两帧，比整屏掉色轻得多。
     * lv_appearance_poll 会比对 snapshot_revision 与 state.revision（换回调时
     * 已经自增），新样式一补齐就把它换掉。 */
    memset(&v->appearance.desc, 0, sizeof v->appearance.desc);
    if (desc) v->appearance.desc = *desc;
    /* SGR 是独立开关，不能被"重新设置词法回调"顺手关掉。 */
    if (v->appearance.sgr_enabled) v->appearance.desc.sgr = true;
    cui_logview_lexer_set(v->appearance.lexer, &v->appearance.desc);
}

void cui_logview_view_lexer_state(cui_logview_view *v, cui_logview_lexer_state *out) {
    if (v) cui_logview_lexer_get_state(v->appearance.lexer, out);
}

/* 自定义前景绘制钩子。契约：只画字素，不改度量、不覆盖选区背景、不重入本组件
 * 的任何 API（否则会重入 lv_poll 造成状态撕裂）。 */
void cui_logview_view_set_painter(cui_logview_view *v, cui_logview_text_painter paint, void *user) {
    if (!v) return;
    v->appearance.painter = paint; v->appearance.painter_user = user;
}

/* ----------------------------------------------------------------------------
 *  结果面板的样式补齐
 * --------------------------------------------------------------------------
 *  结果面板的显示行是**稀疏**的：第 3 行和第 900 行可能来自文件的两个远端。
 *  如果按"起始字节到结束字节"整段请求词法，就会把中间的几百 MB 全部算一遍。
 *  所以这里逐行调 acquire_range，缺哪行补哪行，并限制总请求量（3 屏）。
 * -------------------------------------------------------------------------*/
bool lv_result_styles_prepare(cui_ctx *ui, cui_logview_view *v, lv_snapshot *page, bool prefetch) {
    bool result_missing = false;
    if (page && (v->appearance.desc.lex || v->appearance.desc.sgr)) {
        unsigned last = page->top + (unsigned)ceilf(fmaxf(1, v->find.result_height) / page->line_height);
        if (last > page->count) last = page->count;
        unsigned margin = last - page->top;
        /* 远离视口的行先释放样式引用，避免 16 块词法缓存被历史行占满。 */
        for (unsigned i = 0; i < page->count; i++)
            if ((i + margin < page->top || i > last + margin) && page->rows[i].styles) {
                cui_logview_style_release(page->rows[i].styles); page->rows[i].styles = NULL;
            }
        unsigned lo = page->top > margin ? page->top - margin : 0;
        unsigned hi = last + margin < page->count ? last + margin : page->count;
        /* 三遍：可见区 → 沿滚动方向一屏 → 反方向一屏。 */
        unsigned begin[3] = {page->top, last, lo}, end[3] = {last, hi, page->top};
        if (v->find.result_direction < 0) { begin[1] = lo; end[1] = page->top; begin[2] = last; end[2] = hi; }
        for (unsigned pass = 0; pass < (prefetch ? 3u : 1u) && !result_missing; pass++)
        for (unsigned i = begin[pass]; i < end[pass]; i++) {
            lv_row *row = &page->rows[i];
            if (row->styles || !row->count) continue;
            cui_logview_style_snapshot *styles = cui_logview_lexer_acquire_range(v->appearance.lexer, row->start, row->end);
            if (!styles) {
                if (!(v->find.preview_errors & (UINT64_C(1) << CUI_LOGVIEW_NOMEM))) {
                    cui_toast(ui, "结果词法缓存分配失败", .tone = CUI_TONE_DANGER);
                    v->find.preview_errors |= UINT64_C(1) << CUI_LOGVIEW_NOMEM;
                }
                return true;   /* 失败也要继续显示，只是没有颜色 */
            }
            bool complete = true; uint64_t missing = row->start;
            for (unsigned k = 0; k < row->count; k++) {
                uint16_t id;
                if (!cui_logview_style_at(styles, row->cells[k].start, &id)) { complete = false; missing = row->cells[k].start; break; }
            }
            if (complete) { row->styles = styles; continue; }
            cui_logview_style_release(styles);
            cui_logview_lexer_request(v->appearance.lexer, v->info.size, missing, row->end);
            cui_logview_lexer_state state; cui_logview_lexer_get_state(v->appearance.lexer, &state);
            if (state.status != CUI_LOGVIEW_OK && state.status != CUI_LOGVIEW_PENDING) {
                uint64_t bit = UINT64_C(1) << (unsigned)state.status;
                if (!(v->find.preview_errors & bit)) { cui_toast(ui, "结果词法分析失败", .tone = CUI_TONE_DANGER); v->find.preview_errors |= bit; }
                return true;
            }
            result_missing = true; cui_request_wakeup(ui, .005f); break;
        }
    }
    return !result_missing;
}

/* 正文样式发布：只有当**全部可见字素**都有样式时才替换快照。
 * 部分覆盖的快照会让"这半屏有颜色、那半屏没有"闪烁，所以宁可晚一帧。 */
static int lv_body_styles_publish(cui_logview_view *v, lv_snapshot *page) {
    cui_logview_style_snapshot *styles = cui_logview_lexer_acquire(v->appearance.lexer);
    if (!styles) return -1;
    unsigned last = page->top + (unsigned)ceilf(v->height / page->line_height) + 1;
    if (last > page->count) last = page->count;
    for (unsigned i = page->top; i < last; i++) for (unsigned k = 0; k < page->rows[i].count; k++) {
        uint16_t id;
        if (!cui_logview_style_at(styles, page->rows[i].cells[k].start, &id)) {
            cui_logview_style_release(styles); return false;
        }
    }
    cui_logview_style_release(v->appearance.snapshot); v->appearance.snapshot = styles;
    return true;
}

/* 返回 true = 可以交付；false = 样式还没齐，调用方把快照留在 staged。
 *
 * 补色是"增强"，几何才是契约：交付被无限期挡在补色上，比晚一点上色糟糕得多。
 * 跟随末尾时可见区一直在往后移，而每次追加都会作废 EOF 那个词法块、要求重扫，
 * 于是"所有可见字素都有样式"这个条件可以在数据不停的情况下永远不成立——视口
 * 会停在原地看着数据往下堆（实测 1.6 MB/s 停 9 秒，无换行的流直接永久停住）。
 * 所以这里给一段很短的等待窗口，超时就先按无样式交付；词法补齐后
 * lv_appearance_poll 会在原地重新发布样式（snapshot_revision 变了），文字颜色
 * 随后自己补上，不需要再来一份快照。 */
bool lv_body_styles_prepare(cui_ctx *ui, cui_logview_view *v, lv_snapshot *page) {
    if (!page || !page->count || (!v->appearance.desc.lex && !v->appearance.desc.sgr)) return true;
    unsigned last = page->top + (unsigned)ceilf(v->height / page->line_height) + 1;
    if (last > page->count) last = page->count;
    cui_logview_lexer_request(v->appearance.lexer, v->info.size, page->rows[page->top].start, page->rows[last - 1].next);
    int published = lv_body_styles_publish(v, page);
    if (published < 0) { v->status = CUI_LOGVIEW_NOMEM; v->staged_since = 0; return true; }
    if (published > 0) { v->staged_since = 0; return true; }
    cui_logview_lexer_state state; cui_logview_lexer_get_state(v->appearance.lexer, &state);
    /* 词法任务已经失败时不要再等，直接显示无颜色的正文（比一直转圈好）。 */
    if (state.status != CUI_LOGVIEW_OK && state.status != CUI_LOGVIEW_PENDING) { v->staged_since = 0; return true; }
    double now = cui_time(ui);
    if (v->staged_since <= 0) v->staged_since = now;
    if (now - v->staged_since >= .04) { v->staged_since = 0; return true; }   /* 40 ms 兜底 */
    cui_request_wakeup(ui, .005f); return false;
}

/* ----------------------------------------------------------------------------
 *  每帧的样式/词法调度
 * --------------------------------------------------------------------------
 *  预取窗口的计算是这一段的重点：
 *    · 可见区必须最优先（用户在看的）；
 *    · 沿滚动方向预取（往下滚就多算下面），量按可见区大小 ×4，夹在 64~128 KiB；
 *    · 反方向只留 32 KiB（用户很少马上回滚）；
 *    · 方向变化时（首尾翻转）立刻重算，因为预取预算要换边。
 * -------------------------------------------------------------------------*/
void lv_appearance_poll(cui_ctx *ui, cui_logview_view *v) {
    /* 待交付正文正在补色，不用旧视口覆盖它的词法请求。 */
    if (v->staged) { cui_logview_lexer_get_state(v->appearance.lexer, &v->appearance.state); return; }
    bool result_missing = v->find.result_staged != NULL || v->find.result_scroll_pending != 0;
    if (!result_missing) result_missing = !lv_result_styles_prepare(ui, v, v->find.peek ? v->find.result_page : NULL, true);
    lv_snapshot *s = v->shown;
    if (!result_missing && s && s->count) {
        unsigned last = s->top;
        float y = 0;
        while (last + 1 < s->count && y + s->line_height < v->height) { last++; y += s->line_height; }
        uint64_t start = s->rows[s->top].start, end = s->rows[last].next;
        if (start != v->appearance.viewport_start)
            v->appearance.direction = start < v->appearance.viewport_start ? -1 : 1;
        v->appearance.viewport_start = start;
        uint64_t ahead = end - start;
        ahead = ahead > 32768 ? 131072 : ahead * 4;
        if (ahead < 65536) ahead = 65536;
        uint64_t before = v->appearance.direction < 0 ? ahead : 32768;
        uint64_t after = v->appearance.direction < 0 ? 32768 : ahead;
        cui_logview_lexer_request_window(v->appearance.lexer, v->info.size, start, end,
            start > before ? start - before : 0,
            after < v->info.size - end ? end + after : v->info.size,
            v->appearance.direction);
    }
    cui_logview_lexer_get_state(v->appearance.lexer, &v->appearance.state);
    /* 词法快照换了世代就重新取一份；没有词法回调时直接整份取用。 */
    if (!v->appearance.snapshot || v->appearance.snapshot_revision != v->appearance.state.revision) {
        if (!v->appearance.desc.lex && !v->appearance.desc.sgr) {
            cui_logview_style_release(v->appearance.snapshot);
            v->appearance.snapshot = cui_logview_lexer_acquire(v->appearance.lexer);
            v->appearance.snapshot_revision = v->appearance.state.revision;
        } else if (s && lv_body_styles_publish(v, s) > 0)
            v->appearance.snapshot_revision = v->appearance.state.revision;
    }
    /* 可见区没补完就 5 ms 后再来；已完成则 25 ms（只为等新命中）。 */
    if (v->appearance.state.running)
        cui_request_wakeup(ui, v->appearance.state.visible_complete ? .025f : .005f);
}

/* 取某个偏移的样式（不关心背景状态）。未知偏移返回样式 0，不猜测。 */
cui_logview_text_style lv_text_style(cui_logview_view *v, uint64_t offset) {
    uint16_t id = 0; cui_logview_style_at(v->appearance.snapshot, offset, &id);
    return lv_sgr_resolve(v, offset, v->appearance.resolved_styles[id], false, 0);
}

/* 绘制用：直接查"行状态 × 覆盖层 × 样式"的预计算表，再做 SGR 覆盖。 */
cui_logview_text_style lv_text_style_paint(cui_logview_view *v, uint64_t offset, bool active, unsigned overlay) {
    uint16_t id = 0; cui_logview_style_at(v->appearance.snapshot, offset, &id);
    cui_logview_text_style style = v->appearance.resolved_styles[id];
    style.foreground = v->appearance.foregrounds[active ? 1 : 0][overlay < 5 ? overlay : 0][id];
    return lv_sgr_resolve(v, offset, style, active, overlay);
}

cui_logview_status lv_appearance_init(cui_logview_view *v) {
    cui_logview_theme t; cui_logview_theme_default(&t); cui_logview_view_set_theme(v, &t);
    cui_logview_status status = cui_logview_lexer_create(v->io, &v->appearance.lexer);
    if (status != CUI_LOGVIEW_OK) return status;
    status = lv_annotations_init(v);
    if (status != CUI_LOGVIEW_OK) { cui_logview_lexer_destroy(v->appearance.lexer); v->appearance.lexer = NULL; }
    return status;
}

/* 先释放 UI 的样式引用，再停止词法线程，之后才允许销毁文件 worker。 */
void lv_appearance_destroy(cui_logview_view *v) {
    cui_logview_style_release(v->appearance.snapshot);
    cui_logview_lexer_destroy(v->appearance.lexer);
    free(v->appearance.paint_overlays);
    lv_annotations_destroy(v);
}

/* ============================================================================
 *  七、SGR（ANSI 转义）覆盖
 * ----------------------------------------------------------------------------
 *  串口日志里 ESC[...m 很常见（尤其是带颜色的设备输出）。词法层把它解析成
 *  "区间 + 显式颜色"，本层负责把它和主题调和：
 *    · 16 色用两套调色板（深色/浅色主题各一套），256 色按 xterm 定义算；
 *    · RGB 原值直接用，不做 OKLab 映射（用户明确指定了颜色，不该被改）；
 *    · 显式背景色上如果继承前景对比度不足 4.5:1，强制换黑/白；
 *    · 交互覆盖（选区/搜索）期间优先可辨认性，撤销覆盖立刻还原精确 RGB。
 *  对比度计算是 pow()，所以用 128 项缓存兜住"同一种颜色组合"。
 * ==========================================================================*/
void cui_logview_view_set_sgr(cui_logview_view *v, bool enabled) {
    if (!v || v->appearance.desc.sgr == enabled) return;
    v->appearance.sgr_enabled = enabled;
    cui_logview_lexer_desc desc = v->appearance.desc; desc.sgr = enabled;
    cui_logview_view_set_lexer(v, &desc);
}

static cui_color sg_palette(unsigned index, bool light) {
    static const uint32_t colors[2][16] = {
        {0x808080,0xcd3131,0x0dbc79,0xe5c07b,0x569cd6,0xc586c0,0x29b8db,0xe5e5e5,
         0xa0a0a0,0xf14c4c,0x23d18b,0xf5f543,0x6caaff,0xe592e5,0x58e6f0,0xffffff},
        {0x24292f,0xa31515,0x167c32,0x795e00,0x0451a5,0x862f9e,0x007777,0x777777,
         0x555555,0xc42828,0x168329,0x896500,0x2464c4,0x9b369b,0x007f8b,0x999999}
    };
    if (index < 16) return CUI_RGB(colors[light ? 1 : 0][index]);
    if (index >= 232) { unsigned c = 8 + 10 * (index - 232); return (cui_color){(uint8_t)c,(uint8_t)c,(uint8_t)c,255}; }
    static const unsigned steps[] = {0,95,135,175,215,255};
    index -= 16;
    return (cui_color){(uint8_t)steps[index / 36],(uint8_t)steps[(index / 6) % 6],(uint8_t)steps[index % 6],255};
}

/* kind: 0 继承词法，1 索引色，2 RGB，3 主题默认。 */
static cui_color sg_color(uint8_t kind, uint32_t color, cui_color inherited, cui_color normal, bool light) {
    if (kind == 1) return sg_palette(color, light);
    if (kind == 2) return CUI_RGB(color);
    return kind == 3 ? normal : inherited;
}

static cui_color sg_mix(cui_color a, cui_color b, unsigned weight) {
    return (cui_color){
        (uint8_t)((a.r * weight + b.r * (255 - weight) + 127) / 255),
        (uint8_t)((a.g * weight + b.g * (255 - weight) + 127) / 255),
        (uint8_t)((a.b * weight + b.b * (255 - weight) + 127) / 255), 255};
}

static double sg_luminance(cui_color color) {
    double c[3] = {color.r / 255.0, color.g / 255.0, color.b / 255.0};
    for (unsigned i = 0; i < 3; i++) c[i] = c[i] <= .04045 ? c[i] / 12.92 : pow((c[i] + .055) / 1.055, 2.4);
    return c[0] * .2126 + c[1] * .7152 + c[2] * .0722;
}

/* 继承前景在新背景上不足 4.5:1 时选黑/白；显式 SGR 色仅在交互覆盖时调用。
 * 0.179 是 sRGB 中间灰的相对亮度，用它决定"往黑还是往白改"更符合感知。 */
static cui_color sg_readable(cui_logview_view *v, cui_color foreground, cui_color background) {
    foreground = sg_mix(foreground, background, foreground.a);
    uint32_t f = ((uint32_t)foreground.r << 16) | ((uint32_t)foreground.g << 8) | foreground.b;
    uint32_t b = ((uint32_t)background.r << 16) | ((uint32_t)background.g << 8) | background.b;
    unsigned slot = (unsigned)((f * 16777619u) ^ b) % 128;
    if (v->appearance.sgr_contrast[slot].valid &&
        v->appearance.sgr_contrast[slot].foreground == f &&
        v->appearance.sgr_contrast[slot].background == b)
        return v->appearance.sgr_contrast[slot].result;
    double a = sg_luminance(foreground), z = sg_luminance(background);
    cui_color result = foreground;
    if ((fmax(a, z) + .05) / (fmin(a, z) + .05) < 4.5)
        result = z > .179 ? CUI_RGB(0x000000) : CUI_RGB(0xffffff);
    v->appearance.sgr_contrast[slot].valid = true;
    v->appearance.sgr_contrast[slot].foreground = f;
    v->appearance.sgr_contrast[slot].background = b;
    v->appearance.sgr_contrast[slot].result = result;
    return result;
}

/* SGR 显式属性优先于词法；查找/选区仍在背景最上层，控制序列弱化但保留原文。 */
cui_logview_text_style lv_sgr_resolve(cui_logview_view *v, uint64_t offset, cui_logview_text_style base, bool active, unsigned overlay) {
    if (!v->appearance.desc.sgr) return base;
    cui_logview_sgr_style sgr = {0};
    cui_logview_sgr_at(v->appearance.snapshot, offset, &sgr);
    if (!sgr.mask && !sgr.foreground_kind && !sgr.background_kind && !sgr.sequence) return base;
    cui_logview_theme *theme = &v->appearance.theme;
    bool light = (unsigned)theme->background.r + theme->background.g + theme->background.b > 384;
    /* sequence=true 表示"这个字节属于 ESC 序列本身"：用行号灰显示，
     * 让人看得见"这里有控制序列"但不抢正文注意力。 */
    if (sgr.sequence) { base.foreground = theme->line_number; base.background = (cui_color){0}; base.flags = 0; return base; }
    unsigned ordinary = CUI_LOGVIEW_BOLD | CUI_LOGVIEW_ITALIC | CUI_LOGVIEW_UNDERLINE | CUI_LOGVIEW_STRIKE;
    base.flags = (base.flags & ~(sgr.mask & ordinary)) | (sgr.attributes & ordinary);
    base.foreground = sg_color(sgr.foreground_kind, sgr.foreground, base.foreground, theme->foreground, light);
    base.background = sg_color(sgr.background_kind, sgr.background, base.background, theme->background, light);
    cui_color canvas = active ? theme->current_line : theme->background;
    cui_color background = base.background.a ? sg_mix(base.background, canvas, base.background.a) : canvas;
    if (sgr.background_kind && (sgr.foreground_kind == 0 || sgr.foreground_kind == 3))
        base.foreground = sg_readable(v, base.foreground, background);
    if (sgr.attributes & CUI_LOGVIEW_SGR_INVERSE) {
        cui_color old = base.foreground; base.foreground = background; base.background = old; background = old;
    }
    if (sgr.attributes & CUI_LOGVIEW_SGR_FAINT) base.foreground = sg_mix(base.foreground, background, 160);
    if (sgr.attributes & CUI_LOGVIEW_SGR_DOUBLE) base.flags |= CUI_LOGVIEW_SGR_DOUBLE;
    if (sgr.attributes & CUI_LOGVIEW_SGR_HIDDEN) base.flags |= CUI_LOGVIEW_SGR_HIDDEN;
    if (overlay) {
        /* 交互覆盖期间优先可辨认性；撤销覆盖立即还原精确 SGR RGB。 */
        cui_color over = overlay == 3 ? theme->selection : overlay == 4 ? lv_occurrence_color(theme) :
                         overlay == 2 ? theme->current_search : theme->search;
        cui_color back = sg_mix(over, background, over.a);
        base.foreground = sg_readable(v, base.foreground, back);
        base.flags &= ~CUI_LOGVIEW_SGR_HIDDEN;
    }
    return base;
}

/* ============================================================================
 *  八、概览（滚动条旁的三条轨道）
 * ==========================================================================*/

/* 桶边界的整数版 ceil(size*i/BINS)：用浮点会在 16 TB 文件上丢精度，
 * 直接把桶算错一格。 */
static uint64_t lo_boundary(uint64_t size, unsigned i) {
    return (size / CUI_LOGVIEW_OVERVIEW_BINS) * i +
        ((size % CUI_LOGVIEW_OVERVIEW_BINS) * i + (CUI_LOGVIEW_OVERVIEW_BINS - 1)) / CUI_LOGVIEW_OVERVIEW_BINS;
}

/* 包含 EOF 点，UINT64_MAX 不做 +1，避免溢出。 */
unsigned lv_overview_bin(uint64_t size, uint64_t offset) {
    if (!size) return 0;
    if (offset >= size) return (CUI_LOGVIEW_OVERVIEW_BINS - 1);
    unsigned a = 0, b = CUI_LOGVIEW_OVERVIEW_BINS;
    while (a + 1 < b) { unsigned m = (a + b) / 2; if (lo_boundary(size, m) <= offset) a = m; else b = m; }
    return a;
}

cui_logview_status cui_logview_view_overview(cui_logview_view *v, const cui_logview_overview_options *o) {
    if (!v || !o) return CUI_LOGVIEW_INVALID;
    v->overview.options = *o; v->overview.dirty = true; return CUI_LOGVIEW_OK;
}

/* 先校验整批输入再替换：背压或错误不得破坏旧标记（半更新的标记会误导用户）。 */
cui_logview_status cui_logview_view_markers(cui_logview_view *v, const cui_logview_marker *marks, size_t n) {
    if (!v || (!marks && n)) return CUI_LOGVIEW_INVALID;
    if (n > CUI_LOGVIEW_OVERVIEW_MARKS) return CUI_LOGVIEW_LIMIT;
    for (size_t i = 0; i < n; i++)
        if (marks[i].start > marks[i].end || (marks[i].lanes & ~7u)) return CUI_LOGVIEW_INVALID;
    if (n) memcpy(v->overview.marks, marks, n * sizeof *marks);
    v->overview.count = (unsigned)n; v->overview.dirty = true; return CUI_LOGVIEW_OK;
}

void cui_logview_view_overview_state(cui_logview_view *v, cui_logview_overview_state *s) {
    if (!v || !s) return;
    s->memory_bytes = sizeof v->overview;
    s->bins = CUI_LOGVIEW_OVERVIEW_BINS;
    s->markers = v->overview.count;
    s->primitives = v->overview.primitives;
    s->rebuilds = v->overview.rebuilds;
}

/* ----------------------------------------------------------------------------
 *  重建分布
 * --------------------------------------------------------------------------
 *  只有在"尺寸 / 搜索世代 / 已提交长度 / 命中数 / 标记版本"任一变化时才重建，
 *  并且流式搜索期间限制到 10 Hz。代价是 1024×规则数 次 rank 查询，
 *  在百万级命中下约几毫秒——每秒 10 次是可以接受的，每帧都做就不行。
 * -------------------------------------------------------------------------*/
static void lo_update(cui_ctx *ui, cui_logview_view *v) {
    lv_overview *o = &v->overview;
    uint64_t count = cui_logview_search_count(v->find.snapshot, o->options.rule_id);
    cui_logview_search_marks marks; cui_logview_search_snapshot_markers(v->find.snapshot, &marks);
    if (!o->dirty && o->size == v->info.size && o->generation == v->find.state.published_generation &&
        o->committed == v->find.state.committed_end && o->hits == count &&
        o->marker_revision == marks.revision) return;
    if (!o->dirty && o->marker_revision == marks.revision && o->size == v->info.size &&
        o->generation == v->find.state.published_generation && cui_time(ui) - o->rebuilt_at < .1) {
        cui_request_wakeup(ui, .1f); return;
    }
    o->rebuilt_at = cui_time(ui);
    o->dirty = false; o->size = v->info.size; o->generation = v->find.state.published_generation;
    o->committed = v->find.state.committed_end; o->hits = count; o->rebuilds++;
    memset(o->search, 0, sizeof o->search); memset(o->marked, 0, sizeof o->marked);
    o->marker_revision = marks.revision;
    for (unsigned rule = 0; rule < CUI_LOGVIEW_SEARCH_RULES; rule++)
        if (marks.ids[rule] && (!o->options.rule_id || o->options.rule_id == marks.ids[rule]))
            for (unsigned i = 0; i < CUI_LOGVIEW_OVERVIEW_BINS; i++)
                o->search[i] |= (marks.bits[rule][i / 64] >> (i % 64)) & 1;
    if (cui_logview_marker_summary_build(o->size, o->marks, o->count, &o->aggregated) != CUI_LOGVIEW_OK) {
        o->dirty = true; return;
    }
    /* 外部摘要（宿主在后台算好的概览）按桶区间重采样到本文件尺寸上 */
    if (o->has_external) for (unsigned i = 0; i < CUI_LOGVIEW_OVERVIEW_BINS; i++) {
        uint64_t begin = lo_boundary(o->external.size, i), end = lo_boundary(o->external.size, i + 1);
        if (begin > o->size) continue;
        unsigned a = lv_overview_bin(o->size, begin), b = lv_overview_bin(o->size, end > begin ? end - 1 : begin);
        for (unsigned lane = 0; lane < 3; lane++) if (o->external.colors[lane][i].a)
            for (unsigned k = a; k <= b; k++) o->aggregated.colors[lane][k] = o->external.colors[lane][i];
    }
    for (unsigned i = 0; i < CUI_LOGVIEW_OVERVIEW_BINS; i++) {
        o->marked[i] = o->aggregated.colors[0][i].a != 0;
        o->colors[i] = o->aggregated.colors[0][i];
    }
    lv_annotations_overview(v, o->notes);
}

/* 绘制计数同时形成可回归验证的硬预算；不绘制微型字体、不创建图集条目。 */
static void lo_rect(cui_ctx *ui, lv_overview *o, cui_rect r, cui_color color) {
    if (r.w <= 0 || r.h <= 0) return;
    cui_draw_rect(ui, r, CUI_CORNERS(0), color); o->primitives++;
}

/* 同轨道同颜色相邻桶合并成一条矩形：屏幕分辨率有限，1024 个桶本来就画不出
 * 1024 条独立线，合并后绘制命令数从"桶数"降到"颜色段数"。 */
static void lo_lane(cui_ctx *ui, cui_logview_view *v, cui_rect track, unsigned lane) {
    lv_overview *o = &v->overview; unsigned i = 0, B = CUI_LOGVIEW_OVERVIEW_BINS;
    while (i < B) {
        cui_color color = o->aggregated.colors[lane][i];
        if (lane == 1 && v->occurrence.bins[i]) color = v->appearance.theme.selection;
        if (lane == 1 && o->notes[i]) color = v->appearance.theme.annotation;
        if (lane == 2 && o->search[i]) color = v->appearance.theme.current_search;
        unsigned end = i + 1;
        while (end < B) {
            cui_color next = o->aggregated.colors[lane][end];
            if (lane == 1 && v->occurrence.bins[end]) next = v->appearance.theme.selection;
            if (lane == 1 && o->notes[end]) next = v->appearance.theme.annotation;
            if (lane == 2 && o->search[end]) next = v->appearance.theme.current_search;
            if (memcmp(&color, &next, sizeof color)) break;
            end++;
        }
        if (color.a) {
            /* 对齐到物理像素再取整，避免 1 DIP 宽的线在 1.25 倍缩放下忽隐忽现。 */
            float scale = cui_dpi_scale(ui);
            float a = floorf(track.h * i / B * scale) / scale;
            float b = ceilf(track.h * end / B * scale) / scale;
            lo_rect(ui, o, (cui_rect){track.x, track.y + a, track.w, fmaxf(3 / scale, b - a)}, color);
        }
        i = end;
    }
}

/* 右侧滚动条（10 DIP）的物理像素盒。左边界向上对齐、右边界向下对齐到物理
 * 像素：右边不再统一让出 1 像素——以前滑块、标记的宽度都按 `rect.w - pixel`
 * 算，比轨道窄一列，右边就露出一条轨道色的缝，看着像"缺了个像素"。对齐后两边
 * 都落在真实像素上，1.25 / 1.5 倍缩放下也不会留半像素。 */
static cui_rect lv_scrollbar_box(cui_ctx *ui, cui_rect rect) {
    float scale = cui_dpi_scale(ui), pixel = 1 / scale;
    float x0 = ceilf((rect.x + rect.w - 10) * scale) / scale;
    float x1 = floorf((rect.x + rect.w) * scale) / scale;
    if (x1 - x0 < 6 * pixel) x1 = x0 + 10;   /* 极窄/极端缩放下保住轨道宽度 */
    return (cui_rect){x0, rect.y, x1 - x0, rect.h};
}

/* 所有全局位置用同一个 [0,size] → 轨道映射，不用滑块行高近似。 */
void lv_overview_paint(cui_ctx *ui, cui_logview_view *v, cui_rect rect) {
    lv_overview *o = &v->overview;
    lo_update(ui, v);
    o->primitives = 0;
    float pixel = 1 / cui_dpi_scale(ui);
    cui_push_clip(ui, rect);
    /* 滚动条占右侧 10 DIP；开了扫描进度条时再让出 2 像素。 */
    cui_rect bar = lv_scrollbar_box(ui, rect);
    float left = bar.x + (CUI_LOGVIEW_SCROLL_PROGRESS ? 2 * pixel : 0);
    float lane_width = (bar.x + bar.w - left) / 3;
    for (unsigned lane = 0; lane < 3; lane++)
        lo_lane(ui, v, (cui_rect){left + lane * lane_width, rect.y, lane_width, rect.h}, lane);
    /* 当前选区与光标位置独立突出，不能被大量普通命中淹没。 */
    if (v->selection != v->caret && o->size) {
        uint64_t a = v->selection < v->caret ? v->selection : v->caret;
        uint64_t b = v->selection > v->caret ? v->selection : v->caret;
        float y = rect.y + (float)((double)a / o->size) * rect.h;
        lo_rect(ui, o, (cui_rect){left, y, 3 * lane_width,
            fmaxf(2 * pixel, (float)((double)(b - a) / o->size) * rect.h)}, v->appearance.theme.current_search);
    }
    double caret = o->size ? (double)v->caret / (double)o->size : 0;
    lo_rect(ui, o, (cui_rect){left, rect.y + (float)caret * (rect.h - pixel), 3 * lane_width, pixel}, v->appearance.theme.caret);
    cui_pop_clip(ui);
}

/* ----------------------------------------------------------------------------
 *  业务标记摘要构建：线段树，固定 48 KiB，与标记数量无关
 * --------------------------------------------------------------------------
 *  每个轨道一棵"最大优先级"线段树，节点存胜出的标记下标（不是颜色），
 *  这样同优先级时可以用"下标更大者胜"实现"后出现的覆盖先出现的"。
 *  构建 O(N log B)，输出 O(B)。标记数可以上百万。
 * -------------------------------------------------------------------------*/
static size_t lo_winner(const cui_logview_marker *marks, size_t a, size_t b) {
    if (a == SIZE_MAX) return b;
    if (b == SIZE_MAX) return a;
    return marks[a].priority > marks[b].priority || (marks[a].priority == marks[b].priority && a > b) ? a : b;
}

cui_logview_status cui_logview_marker_summary_build(uint64_t size, const cui_logview_marker *marks, size_t count, cui_logview_marker_summary *out) {
    if (!out || (!marks && count)) return CUI_LOGVIEW_INVALID;
    for (size_t i = 0; i < count; i++)
        if (marks[i].start > marks[i].end || (marks[i].lanes & ~7u)) return CUI_LOGVIEW_INVALID;
    const unsigned B = CUI_LOGVIEW_OVERVIEW_BINS;
    size_t *tree = malloc(3 * 2 * B * sizeof *tree);
    if (!tree) return CUI_LOGVIEW_NOMEM;
    for (unsigned i = 0; i < 3 * 2 * B; i++) tree[i] = SIZE_MAX;
    for (size_t m = 0; m < count; m++) {
        if (marks[m].start > size || !marks[m].color.a) continue;
        unsigned lanes = marks[m].lanes ? marks[m].lanes : 1;
        unsigned first = lv_overview_bin(size, marks[m].start);
        unsigned last = lv_overview_bin(size, marks[m].end > marks[m].start ? marks[m].end - 1 : marks[m].start);
        if (size && marks[m].end > marks[m].start && marks[m].end >= size) last = B - 1;
        for (unsigned lane = 0; lane < 3; lane++) if (lanes & (1u << lane)) {
            /* 区间 [first,last] 的线段树覆盖，迭代写法（递归会爆栈在深树上） */
            unsigned a = first + B, b = last + B + 1;
            size_t *t = tree + lane * 2 * B;
            while (a < b) {
                if (a & 1) { t[a] = lo_winner(marks, t[a], m); a++; }
                if (b & 1) { --b; t[b] = lo_winner(marks, t[b], m); }
                a /= 2; b /= 2;
            }
        }
    }
    memset(out, 0, sizeof *out); out->size = size; out->count = count;
    for (unsigned lane = 0; lane < 3; lane++) {
        size_t *t = tree + lane * 2 * B;
        /* 自根向下推，把父节点的胜出者下发给子节点。 */
        for (unsigned i = 1; i < B; i++) {
            t[i * 2] = lo_winner(marks, t[i * 2], t[i]);
            t[i * 2 + 1] = lo_winner(marks, t[i * 2 + 1], t[i]);
        }
        for (unsigned i = 0; i < B; i++) if (t[B + i] != SIZE_MAX) out->colors[lane][i] = marks[t[B + i]].color;
    }
    free(tree); return CUI_LOGVIEW_OK;
}

cui_logview_status cui_logview_view_marker_summary(cui_logview_view *v, const cui_logview_marker_summary *summary) {
    if (!v) return CUI_LOGVIEW_INVALID;
    v->overview.has_external = summary != NULL;
    if (summary) v->overview.external = *summary;
    v->overview.dirty = true;
    return CUI_LOGVIEW_OK;
}

/* ----------------------------------------------------------------------------
 *  滑块几何
 * --------------------------------------------------------------------------
 *  滑块大小按"可见字节 / 总字节"算，位置按"起始字节 / 可滚动字节"算。
 *  为什么用字节而不是行数：折行后总行数要全文排版才知道，而字节数是现成的。
 *  副作用是"短行多的区域滑块走得快"，但位置指示仍然单调、可点击，够用。
 *  最小 20 DIP 是"还能用鼠标抓住"的底线。
 *
 *  `scrollable` 可以为 NULL：内容一屏放得下（span 为 0）时返回 false，绘制方
 *  据此**不画滑块**——满高的滑块和轨道一样长，整条滚动条糊成一块，看不出
 *  "这里没有可滚的东西"。轨道照画，右侧不会因为有没有滑块而跳宽度。
 * -------------------------------------------------------------------------*/
void lv_scrollbar_geometry(cui_logview_view *v, float height, bool *scrollable,
                           float *top, float *thumb) {
    uint64_t visible = 0, start = v->anchor;
    lv_snapshot *s = v->shown;
    if (s && s->count) {
        unsigned end = s->top + (unsigned)ceilf(v->height / s->line_height);
        if (end > s->count) end = s->count;
        start = s->rows[s->top].start;
        visible = s->rows[end ? end - 1 : 0].next - start;
    }
    /* 长度必须和 visible 取自同一份快照。v->info.size 是"已经落盘的字节数"，
     * 排版快照要晚一两帧才跟上：追加时先用新长度配旧快照，会算出并不存在的
     * 溢出（span 从 0 蹦到几十字节），滑块随之出现又消失——一屏放得下时就是
     * 一条闪烁的滑块。快照自己带着它排到的长度，两边天然一致。 */
    uint64_t total = s ? s->size : v->info.size;
    double fraction = total ? fmin(1, (double)visible / (double)total) : 1;
    *thumb = fminf(height, fmaxf(20, (float)(height * fraction)));
    uint64_t span = total > visible ? total - visible : 0;
    if (scrollable) *scrollable = span > 0;
    /* 拖动期间锁定 bar_extent：否则"拖动→锚点变→可见范围变→extent 变"会让
     * 滑块在指针下抖动。 */
    if (!v->bar_drag || v->bar_offset == UINT64_MAX) v->bar_extent = span;
    double at = span ? fmin(1, (double)start / (double)span) : 0;
    if (v->following) at = 1;
    if (v->bar_drag && v->bar_offset != UINT64_MAX)
        at = v->bar_extent ? fmin(1, (double)v->bar_offset / (double)v->bar_extent) : 0;
    *top = (height - *thumb) * (float)at;
}

/* ============================================================================
 *  九、双击选词（按 Unicode 词边界向两侧异步扩展）
 * ==========================================================================*/
void lv_word_cancel(cui_logview_view *v) {
    lv_occurrence_clear(v);
    v->word.active = false;
    v->word.generation++;
    /* 取消只是"不要结果了"，已提交的 READ 仍要由 poll 取走以归还任务槽。 */
    if (v->word.id) cui_logview_worker_cancel(v->io, v->word.id);
}

/* 替换双击选词的 ASCII 字符集合。NULL 恢复默认 A-Za-z0-9_。
 * 只接受可打印 ASCII：把非 ASCII 放进"单词字符"集合会让"按词边界"这件事
 * 变得没有定义（不同语言的词概念不同），所以直接拒绝而不是猜。 */
cui_logview_status cui_logview_view_set_word_chars(cui_logview_view *v, const char *characters) {
    if (!v) return CUI_LOGVIEW_INVALID;
    if (!characters) characters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
    unsigned char map[128] = {0};
    for (const unsigned char *p = (const unsigned char *)characters; *p; p++) {
        if (*p < 32 || *p >= 127) return CUI_LOGVIEW_INVALID;
        map[*p] = 1;
    }
    lv_word_cancel(v); memcpy(v->word.chars, map, sizeof map); v->word.configured = true;
    return CUI_LOGVIEW_OK;
}

/* 严格解码一个 UTF-8 标量；0 表示无效或不完整，绝不把续字节当作字符。 */
size_t lv_word_decode(const unsigned char *s, size_t length, uint32_t *cp) {
    if (!length) return 0;
    unsigned n = s[0] < 128 ? 1 : s[0] >= 0xc2 && s[0] <= 0xdf ? 2 : s[0] >= 0xe0 && s[0] <= 0xef ? 3 : s[0] >= 0xf0 && s[0] <= 0xf4 ? 4 : 0;
    if (!n || n > length) return 0;
    uint32_t c = s[0] & (n == 1 ? 127 : n == 2 ? 31 : n == 3 ? 15 : 7);
    for (unsigned i = 1; i < n; i++) { if ((s[i] & 0xc0) != 0x80) return 0; c = (c << 6) | (s[i] & 63); }
    if ((n == 2 && c < 128) || (n == 3 && c < 2048) || (n == 4 && c < 65536) || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) return 0;
    *cp = c; return n;
}

/* 选词与同词正则**唯一共享**的分隔符表：空白、C1、中文及全角标点。
 * 精确避开全角字母数字、汉字迭代符、长音符——不能把整个 CJK 区块当标点，
 * 否则中文日志里双击永远选不出一个词。
 * 一处定义、两处使用（lv_word_char 与 lv_word_separator_class），
 * 保证"选中什么"和"高亮什么"永远一致。 */
static const uint32_t lw_separators[][2] = {
    {0x80,0xa0},{0x1680,0x1680},{0x2000,0x200a},{0x2010,0x2029},
    {0x202f,0x202f},{0x205f,0x205f},{0x3000,0x3003},{0x3008,0x3011},
    {0x3014,0x301f},{0x3030,0x3030},{0x303d,0x303d},{0xfeff,0xfeff},
    {0xff01,0xff0f},{0xff1a,0xff20},{0xff3b,0xff40},{0xff5b,0xff65}
};

/* ASCII 沿用可配置集合，中文标点与空白在 Unicode 连续词之间形成边界。 */
bool lv_word_char(cui_logview_view *v, uint32_t c) {
    if (c < 128) return v->word.chars[c] != 0;
    for (size_t i = 0; i < sizeof lw_separators / sizeof *lw_separators; i++)
        if (c >= lw_separators[i][0] && c <= lw_separators[i][1]) return false;
    return true;
}

/* 从同一张表生成 PCRE 字符类，杜绝"选择"与"高亮"各维护一份规则而漂移。 */
bool lv_word_separator_class(char *out, size_t capacity) {
    size_t used = 0;
    for (size_t i = 0; i < sizeof lw_separators / sizeof *lw_separators; i++) {
        uint32_t a = lw_separators[i][0], b = lw_separators[i][1];
        int n = a == b ? snprintf(out + used, capacity - used, "\\x{%x}", a) :
                         snprintf(out + used, capacity - used, "\\x{%x}-\\x{%x}", a, b);
        if (n < 0 || (size_t)n >= capacity - used) return false;
        used += (size_t)n;
    }
    return true;
}

/* 按字形实际覆盖区域命中，避免点击末字符右半部时选到后面的标点。 */
void lv_word_click(cui_logview_view *v, float x, float y) {
    if (!v->shown) return;
    if (!v->word.configured) cui_logview_view_set_word_chars(v, NULL);
    lv_snapshot *s = v->shown;
    int index = (int)s->top + (int)floorf(y / s->line_height);
    if (index < 0 || index >= (int)s->count) return;
    lv_row *r = &s->rows[index];
    for (unsigned i = 0; i < r->count; i++) {
        lv_cell *c = &r->cells[i];
        if (c->width <= 0 || x < c->x || x >= c->x + c->width) continue;
        v->selection = c->start; v->caret = c->end;
        /* 先命中完整字素，再按 UTF-8 标量扩展，中文和混合文本共用同一边界。 */
        uint32_t cp = 0;
        if (c->control || c->end - c->start != c->length ||
            !lv_word_decode((const unsigned char *)c->text, c->length, &cp) || !lv_word_char(v, cp)) return;
        v->word.start = c->start; v->word.end = c->end; v->word.size = s->size;
        v->word.expected_anchor = v->selection; v->word.expected_caret = v->caret;
        v->word.phase = 0; v->word.active = true;
        return;
    }
}

/* ----------------------------------------------------------------------------
 *  每帧最多处理 4096 字节，一次一个异步 READ
 * --------------------------------------------------------------------------
 *  为什么限制 4096：一个"词"可能是一整行十六进制 dump（几十 KB）。一次读完
 *  要分配大缓冲，还要等一次大 IO；分片推进则是"每帧一点点，界面一直活着"。
 *  phase 0 = 向左扩展，1 = 向右扩展，2 = 完成。
 *  expected_anchor/caret 是"发起时的目标选区"：用户中途点了别处就放弃。
 * -------------------------------------------------------------------------*/
void lv_word_poll(cui_ctx *ui, cui_logview_view *v) {
    if (v->word.active && (v->selection != v->word.expected_anchor || v->caret != v->word.expected_caret))
        lv_word_cancel(v);
    if (v->word.id) {
        cui_logview_result result = {0};
        if (cui_logview_worker_take(v->io, v->word.id, &result) != CUI_LOGVIEW_OK) {
            cui_request_wakeup(ui, .005f); return;
        }
        v->word.id = 0;
        bool current = result.progress.generation == v->word.generation;
        if (current && v->word.active && result.progress.status == CUI_LOGVIEW_OK) {
            const unsigned char *bytes = result.data;
            if (!v->word.phase) {
                /* 向左：从一个字节序列的末尾往前逐字素判断是否仍属同一个词。
                 * READ 左边界可能截在 UTF-8 中间，这种情况保留为 partial，
                 * 下一次（更靠左的）读取会覆盖重算。 */
                size_t n = result.data_size;
                bool partial = false;
                while (n) {
                    size_t begin = n - 1;
                    while (begin && (bytes[begin] & 0xc0) == 0x80) begin--;
                    if (!begin && (bytes[begin] & 0xc0) == 0x80 && v->word.read_at) { partial = true; break; }
                    uint32_t cp = 0; size_t used = lv_word_decode(bytes + begin, n - begin, &cp);
                    if (used != n - begin || !used || !lv_word_char(v, cp)) break;
                    n = begin;
                }
                v->word.start = v->word.read_at + n;
                if ((n && !partial) || !v->word.start) v->word.phase = 1;
            } else {
                size_t n = 0;
                bool partial = false;
                while (n < result.data_size) {
                    uint32_t cp = 0; size_t used = lv_word_decode(bytes + n, result.data_size - n, &cp);
                    if (!used) {
                        /* 末尾被截断的多字节序列：只有当后面还有数据时才算 partial */
                        unsigned need = bytes[n] >= 0xc2 && bytes[n] <= 0xdf ? 2 : bytes[n] >= 0xe0 && bytes[n] <= 0xef ? 3 : bytes[n] >= 0xf0 && bytes[n] <= 0xf4 ? 4 : 0;
                        partial = need > result.data_size - n && v->word.read_at + result.data_size < v->word.size;
                        break;
                    }
                    if (!lv_word_char(v, cp)) break;
                    n += used;
                }
                v->word.end = v->word.read_at + n;
                if ((n < result.data_size && !partial) || v->word.end == v->word.size) v->word.phase = 2;
            }
        } else if (current) v->word.active = false;
        cui_logview_result_dispose(&result);
    }
    if (!v->word.active) return;
    if (!v->word.phase && !v->word.start) v->word.phase = 1;   /* 已在文件开头 */
    if (v->word.phase == 1 && v->word.end == v->word.size) v->word.phase = 2;  /* 已在文件末尾 */
    if (v->word.phase == 2) {
        v->selection = v->word.start; v->caret = v->word.end; v->word.active = false;
        lv_occurrence_request(v, v->word.start, v->word.end);
        return;
    }
    uint64_t left = v->word.phase ? v->word.size - v->word.end : v->word.start;
    size_t n = left > 4096 ? 4096 : (size_t)left;
    v->word.read_at = v->word.phase ? v->word.end : v->word.start - n;
    cui_logview_request request = {0};
    request.kind = CUI_LOGVIEW_TASK_READ;
    request.position = v->word.read_at; request.length = n;
    request.generation = v->word.generation;
    cui_logview_status status = cui_logview_worker_submit(v->io, &request, &v->word.id);
    if (status != CUI_LOGVIEW_OK && status != CUI_LOGVIEW_WOULD_BLOCK) v->word.active = false;
    if (v->word.active) cui_request_wakeup(ui, .005f);
}

/* ============================================================================
 *  十、同词高亮（独立搜索器，规则 ID 固定为 1）
 * ==========================================================================*/
void lv_occurrence_clear(cui_logview_view *v) {
    if (v->occurrence.engine) cui_logview_search_remove(v->occurrence.engine, 1);
    if (v->occurrence.read_id) cui_logview_worker_cancel(v->io, v->occurrence.read_id);
    cui_logview_search_release(v->occurrence.snapshot); v->occurrence.snapshot = NULL;
    v->occurrence.query[0] = 0; v->occurrence.pending = false;
    v->occurrence.generation++; v->occurrence.error_shown = false;
    memset(&v->occurrence.state, 0, sizeof v->occurrence.state);
    memset(v->occurrence.bins, 0, sizeof v->occurrence.bins);
}

/* 只记录双击得到的完整词区间。超过查询长度上限时明确报 LIMIT，
 * 而不是截断成一个错误的搜索词（截断后高亮的就不是用户双击的那个词了）。 */
void lv_occurrence_request(cui_logview_view *v, uint64_t start, uint64_t end) {
    lv_occurrence_clear(v);
    v->occurrence.start = start; v->occurrence.end = end; v->occurrence.due = 0;
    if (end <= start || end - start >= CUI_LOGVIEW_SEARCH_QUERY) {
        v->occurrence.state.status = CUI_LOGVIEW_LIMIT; return;
    }
    v->occurrence.pending = true;
}

/* 把"选中的词"包装成"带词边界的正则"。
 * 负向断言里放的是"所有分隔符"的补集，这样中文/日文这类没有空格的文本也能
 * 正确判断边界，而不是像 \b 那样只认 ASCII 的 \w。 */
static bool lw_query(cui_logview_view *v, const unsigned char *text, size_t length) {
    char classes[512] = {0}; size_t used = 0;
    /* 先把"非单词 ASCII"压缩成连续区间，写成 \x00-\x20 这样 */
    for (unsigned i = 0; i < 128; i++) if (!v->word.chars[i]) {
        unsigned end = i; while (end + 1 < 128 && !v->word.chars[end + 1]) end++;
        int n = end > i ? snprintf(classes + used, sizeof classes - used, "\\x%02x-\\x%02x", i, end)
                        : snprintf(classes + used, sizeof classes - used, "\\x%02x", i);
        if (n < 0 || (size_t)n >= sizeof classes - used) return false;
        used += (size_t)n; i = end;
    }
    if (!lv_word_separator_class(classes + used, sizeof classes - used)) return false;
    /* 防御：确认待搜索的文本本身全由单词字符组成（否则不可能是"词"） */
    for (size_t at = 0; at < length;) {
        uint32_t cp = 0; size_t size = lv_word_decode(text + at, length - at, &cp);
        if (!size || !lv_word_char(v, cp)) return false;
        at += size;
    }
    /* 正则元字符转义（用户双击得到的文本可能含 . * [ 等） */
    char literal[CUI_LOGVIEW_SEARCH_QUERY]; size_t n = 0;
    for (size_t i = 0; i < length; i++) {
        if (!text[i]) return false;
        if (strchr("\\.^$|()[]{}*+?", text[i])) { if (n + 1 >= sizeof literal) return false; literal[n++] = '\\'; }
        if (n + 1 >= sizeof literal) return false;
        literal[n++] = (char)text[i];
    }
    literal[n] = 0;
    int written = snprintf(v->occurrence.query, sizeof v->occurrence.query,
        "(?<![^%s])%s(?![^%s])", classes, literal, classes);
    return written > 0 && (size_t)written < sizeof v->occurrence.query;
}

void lv_occurrence_poll(cui_ctx *ui, cui_logview_view *v) {
    /* 选区被改动 → 同词高亮立刻失效（否则会高亮"另一个词"） */
    if ((v->occurrence.pending || v->occurrence.query[0]) &&
        (v->selection != v->occurrence.start || v->caret != v->occurrence.end)) lv_occurrence_clear(v);
    if (v->occurrence.read_id) {
        cui_logview_result result = {0};
        if (cui_logview_worker_take(v->io, v->occurrence.read_id, &result) == CUI_LOGVIEW_OK) {
            v->occurrence.read_id = 0;
            if (v->occurrence.pending && result.progress.generation == v->occurrence.generation) {
                v->occurrence.pending = false; v->occurrence.state.status = result.progress.status;
                if (result.progress.status == CUI_LOGVIEW_OK && result.data_size == v->occurrence.end - v->occurrence.start) {
                    if (!lw_query(v, result.data, result.data_size)) {
                        v->occurrence.query[0] = 0; v->occurrence.state.status = CUI_LOGVIEW_LIMIT;
                    } else {
                        /* 搜索器懒创建：绝大多数会话不会双击，不占一个线程 */
                        if (!v->occurrence.engine)
                            v->occurrence.state.status = cui_logview_search_create(v->io, NULL, &v->occurrence.engine);
                        if (v->occurrence.engine) {
                            cui_logview_search_rule rule = {1, v->occurrence.query, true, false, true, true};
                            v->occurrence.state.status = cui_logview_search_set(v->occurrence.engine, &rule);
                        }
                    }
                }
            }
            cui_logview_result_dispose(&result);
        }
    }
    if (v->occurrence.pending && !v->occurrence.read_id) {
        /* 150 ms 去抖：双击过程中会连续触发，只让最后一次真正扫描。
         * 全文件扫描要占满一个搜索线程，不能让"顺手双击"引发雪崩。 */
        if (!v->occurrence.due) v->occurrence.due = cui_time(ui) + .15;
        if (cui_time(ui) >= v->occurrence.due) {
            cui_logview_request request = {0};
            request.kind = CUI_LOGVIEW_TASK_READ;
            request.position = v->occurrence.start;
            request.length = (size_t)(v->occurrence.end - v->occurrence.start);
            request.generation = v->occurrence.generation;
            cui_logview_status status = cui_logview_worker_submit(v->io, &request, &v->occurrence.read_id);
            if (status != CUI_LOGVIEW_OK && status != CUI_LOGVIEW_WOULD_BLOCK) {
                v->occurrence.pending = false; v->occurrence.state.status = status;
            }
        }
    }
    if (v->occurrence.engine && v->occurrence.query[0]) {
        cui_logview_search_refresh(v->occurrence.engine, v->info.size);
        cui_logview_search_get_state(v->occurrence.engine, &v->occurrence.state);
        /* 正文计数 + 位置桶 + 世代在同一次交换里更新；扫描中限 10 Hz。 */
        if (v->occurrence.revision != v->occurrence.state.published_revision &&
            (cui_time(ui) >= v->occurrence.bins_at || !v->occurrence.state.running || !v->occurrence.snapshot)) {
            cui_logview_search_snapshot *snap = cui_logview_search_acquire(v->occurrence.engine);
            cui_logview_search_marks marks;
            cui_logview_search_snapshot_markers(snap, &marks);
            if (marks.generation == v->occurrence.state.generation &&
                (!v->occurrence.state.running || cui_logview_search_snapshot_replaces(v->occurrence.snapshot, snap))) {
                cui_logview_search_release(v->occurrence.snapshot);
                v->occurrence.snapshot = snap; snap = NULL;
                v->occurrence.revision = marks.revision; v->occurrence.bins_at = cui_time(ui) + .1;
                memset(v->occurrence.bins, 0, sizeof v->occurrence.bins);
                for (unsigned rule = 0; rule < CUI_LOGVIEW_SEARCH_RULES; rule++) if (marks.ids[rule] == 1)
                    for (unsigned i = 0; i < CUI_LOGVIEW_OVERVIEW_BINS; i++)
                        v->occurrence.bins[i] |= (marks.bits[rule][i / 64] >> (i % 64)) & 1;
            }
            cui_logview_search_release(snap);
        }
        v->occurrence.state.count = cui_logview_search_count(v->occurrence.snapshot, 1);
    }
    if (v->occurrence.state.status == CUI_LOGVIEW_NOMEM && !v->occurrence.error_shown) {
        cui_toast(ui, "同词高亮内存分配失败", .description = "已停止搜索；现有结果可能不完整。", .tone = CUI_TONE_DANGER);
        v->occurrence.error_shown = true;
    }
    if (v->occurrence.pending || v->occurrence.read_id || v->occurrence.state.running)
        cui_request_wakeup(ui, .02f);
}

/* 先释放快照再 join 搜索线程，且必须先于文件 worker 销毁。 */
void lv_occurrence_destroy(cui_logview_view *v) {
    cui_logview_search_release(v->occurrence.snapshot);
    cui_logview_search_destroy(v->occurrence.engine);
}

void cui_logview_view_occurrence_state(cui_logview_view *v, cui_logview_search_state *out) {
    if (v && out) *out = v->occurrence.state;
}

/* ============================================================================
 *  十一、绘制
 * ==========================================================================*/

/* 根据原始偏移查行内 X。字素数组是按顺序的，命中即返回；
 * 落在行末之后返回"最后一个字素的右边界"（光标停在行尾时用）。 */
static float lv_x(const lv_row *r, uint64_t at) {
    for (unsigned i = 0; i < r->count; i++) if (at <= r->cells[i].start) return r->cells[i].x;
    return r->count ? r->cells[r->count - 1].x + r->cells[r->count - 1].width : 0;
}

#if CUI_LOGVIEW_SCROLL_PROGRESS
/* 扫描进度细条：只占垂直轨道左侧 2 个物理像素，不占用正文底边。
 * 并发任务取"已知比例的最小值"（最慢的那个决定用户什么时候能看全）；
 * 全部未知总量时显示一条缓慢下移的短段，表示"在干活"而不是"卡住了"。 */
static void lv_progress_paint(cui_ctx *ui, cui_rect rect, cui_logview_view *v) {
    cui_logview_view_state state; cui_logview_view_get_state(v, &state);
    bool active[5] = {v->index_id != 0, v->find.state.running, v->occurrence.state.running, v->appearance.state.running, state.loading};
    uint64_t done[5] = {v->index_progress.completed, v->find.state.work_completed, v->occurrence.state.work_completed, v->appearance.state.completed, state.layout_completed};
    uint64_t total[5] = {v->index_progress.total, v->find.state.work_total, v->occurrence.state.work_total, v->appearance.state.total, state.layout_total};
    bool any = v->copy_id || v->range_id || v->word.active || v->occurrence.pending || v->occurrence.read_id;
    for (unsigned i = 0; i < 32; i++) any |= v->writes[i] != 0;
    bool known = false; double fraction = 1;
    for (unsigned i = 0; i < 5; i++) if (active[i]) {
        any = true;
        if (total[i]) { double f = (double)done[i] / total[i]; if (f < fraction) fraction = f; known = true; }
    }
    if (!any) return;
    float scale = cui_dpi_scale(ui), pixel = 1 / scale;
    cui_color back = v->appearance.theme.scrollbar, fore = v->appearance.theme.thumb;
    /* 仅向滑块色混合约 16%，随主题变化且不使用醒目的独立任务颜色。 */
    cui_color color = {
        (uint8_t)((back.r * 215 + fore.r * 40) / 255),
        (uint8_t)((back.g * 215 + fore.g * 40) / 255),
        (uint8_t)((back.b * 215 + fore.b * 40) / 255), 255};
    float y = rect.y, h = rect.h;
    if (known) h *= (float)fraction;
    else { h *= .16f; y += (rect.h - h) * (float)fmod(cui_time(ui) * .35, 1.0); }
    cui_draw_rect(ui, (cui_rect){lv_scrollbar_box(ui, rect).x, y, 2 * pixel, h}, CUI_CORNERS(0), color);
    cui_request_wakeup(ui, .05f);
}
#endif

/* ----------------------------------------------------------------------------
 *  正文绘制（主文档与结果面板共用）
 * --------------------------------------------------------------------------
 *  单个显示行的绘制顺序是有意为之：
 *    1) 当前行高亮（最底）
 *    2) 词法背景色（可能覆盖当前行高亮的一部分）
 *    3) 搜索/同词覆盖层（lv_find_highlights）
 *    4) 选区；紧跟 4.5) 选区之内那一段命中的重描（lv_find_selection_marks）
 *    5) 行号（只在逻辑行首行显示，软换行的后续行不重复显示行号）
 *    6) 字素（控制标签走反显方块，普通字素走文本）
 *    7) 下划线/删除线/双下划线/备注下划线
 *    8) 光标
 *  顺序错的后果很具体：选区画在文字之上会盖住字；行号画在正文之后会被
 *  长行裁掉右边缘；备注下划线画在选区之下则看不见。4.5 这一层是因为选区
 *  必然整块覆盖 3，不补一层的话"选中一段"就等于把这段的命中标记删掉。
 * -------------------------------------------------------------------------*/
/* 单像素线光栅化工具：4×4 子采样 + 距离场覆盖率，得到真实的 1 物理像素宽
 * 线段面积覆盖率（0..1）。主体像素 coverage=1 按主题原色输出，边缘像素按
 * 实际覆盖率与背景自然过渡（线性 alpha，不做 gamma 提亮，避免把线“加宽”），
 * 观感是细而连续、柔和的单像素线。坐标均为物理像素连续坐标（像素边为整数）。 */
#define LV_LINE_SS 4
#define LV_LINE_SS_INV (1.0f / ((float)(LV_LINE_SS * LV_LINE_SS)))
#define LV_LINE_W (0.5f)   /* 1 物理像素线宽的一半（半径） */

static float lv_dist_point_seg(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay;
    float l2 = vx * vx + vy * vy;
    float t = l2 > 1e-8f ? ((px - ax) * vx + (py - ay) * vy) / l2 : 0.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float dx = px - (ax + vx * t), dy = py - (ay + vy * t);
    return sqrtf(dx * dx + dy * dy);
}

/* 专用绘制：单像素波浪下划线。
 * 按物理像素列在波峰/波谷附近逐像素做 4×4 子采样，用“采样点到正弦曲线的
 * 垂直距离 ≤ 线宽一半”统计面积覆盖率：线宽严格 1 物理像素、不增粗，边缘
 * 柔和过渡（线性覆盖率），主体按主题原色实心输出。相位按全局 x 连续，跨
 * 字素自然衔接。 */
static void lv_draw_wave_1px(cui_ctx *ui, float left, float right, float origin_x,
                             float base, float amp, float period, cui_color color) {
    if (right <= left) return;
    float scale = cui_dpi_scale(ui);
    if (scale <= 0) return;
    int px0 = (int)floorf(left * scale);
    int px1 = (int)floorf(right * scale);
    if (px1 <= px0) px1 = px0 + 1;
    int cols = px1 - px0;
    if (cols > 4096) cols = 4096;
    cui_pixel_sample *sm = cui_frame_alloc(ui, sizeof(cui_pixel_sample) * (size_t)cols * 6);
    if (!sm) return;
    const float tau = 6.28318530718f;
    float k = tau / period;
    int n = 0;
    for (int i = 0; i < cols; i++) {
        int col = px0 + i;
        float xc_log = ((float)col + 0.5f) / scale;
        float yc_phys = (base + sinf((xc_log - origin_x) * k) * amp) * scale;
        int row_c = (int)floorf(yc_phys);
        /* 一个像素列内曲线纵向最多偏移 |slope|·1px（<1px），取中心行上下各 2 行。 */
        for (int ry = row_c - 2; ry <= row_c + 2; ry++) {
            float cov = 0.0f;
            for (int sy = 0; sy < LV_LINE_SS; sy++) {
                float py = (float)ry + ((float)sy + 0.5f) / (float)LV_LINE_SS;
                for (int sx = 0; sx < LV_LINE_SS; sx++) {
                    float px = (float)col + ((float)sx + 0.5f) / (float)LV_LINE_SS;
                    float phase = (px / scale - origin_x) * k;
                    float yphys = (base + sinf(phase) * amp) * scale;
                    float slope = amp * k * cosf(phase);
                    float dist = fabsf(py - yphys) / sqrtf(1.0f + slope * slope);
                    if (dist <= LV_LINE_W) cov += LV_LINE_SS_INV;
                }
            }
            if (cov > 0.001f) {
                if (cov > 1.0f) cov = 1.0f;
                sm[n++] = (cui_pixel_sample){ col, ry, cov };
            }
        }
    }
    if (n > 0) cui_draw_pixel_samples(ui, sm, n, color);
}

/* 专用绘制：单像素虚线连接线（波浪线 → 卡片）。
 * 沿主轴逐列（陡线逐行）在候选像素内做 4×4 子采样，统计到线段的距离 ≤ 0.5px
 * 的面积覆盖率：恒为 1 物理像素宽、不增粗，主体原色、边缘线性覆盖率柔和过渡，
 * 与波浪线同一套光栅标准。连接线为虚线（实/空长度见 LV_LINK_DASH_*），沿弧长
 * 从起点 a 起算，避免实线穿过正文时与文字混在一起；虚线端点同样由子采样自然
 * 抗锯齿。
 * 水平/垂直连接线先把线中心吸附到物理像素中心（floor + 0.5）：若线恰好压在
 * 像素边界上，距离 ≤0.5px 会把左右/上下各一列都算成约 50% 覆盖，视觉上变成
 * 2 个像素；吸附到像素中心后只有一列 coverage=1、邻列为 0，严格 1 像素。 */
#define LV_LINK_DASH_ON 3.0f    /* 虚线实段长度（DIP） */
#define LV_LINK_DASH_GAP 2.5f   /* 虚线空段长度（DIP） */

/* 采样点是否落在虚线实段内：按点在物理坐标线段上的投影弧长取模。 */
static bool lv_link_dash_on(float px, float py, float ax, float ay,
                            float dx, float dy, float len, float len2, float scale) {
    if (len <= 1e-4f) return true;
    float t = ((px - ax) * dx + (py - ay) * dy) / len2;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float period = (LV_LINK_DASH_ON + LV_LINK_DASH_GAP) * scale;
    float on = LV_LINK_DASH_ON * scale;
    float m = fmodf(t * len, period);
    if (m < 0.0f) m += period;
    return m < on;
}

static void lv_draw_link_1px(cui_ctx *ui, cui_vec2 a, cui_vec2 b, cui_color color) {
    float scale = cui_dpi_scale(ui);
    if (scale <= 0) return;
    float ax = a.x * scale, ay = a.y * scale;
    float bx = b.x * scale, by = b.y * scale;
    if (fabsf(bx - ax) < 0.25f) {
        float sx = floorf((ax + bx) * 0.5f) + 0.5f;
        ax = bx = sx;
    }
    if (fabsf(by - ay) < 0.25f) {
        float sy = floorf((ay + by) * 0.5f) + 0.5f;
        ay = by = sy;
    }
    float ddx = bx - ax, ddy = by - ay;
    float len2 = ddx * ddx + ddy * ddy;
    float len = sqrtf(len2);
    int x0 = (int)floorf(fminf(ax, bx)) - 1;
    int x1 = (int)ceilf(fmaxf(ax, bx)) + 1;
    int y0 = (int)floorf(fminf(ay, by)) - 1;
    int y1 = (int)ceilf(fmaxf(ay, by)) + 1;
    int cols = x1 - x0, rows = y1 - y0;
    if (cols <= 0 || rows <= 0) return;
    bool xmajor = fabsf(bx - ax) >= fabsf(by - ay);
    int major = xmajor ? cols : rows;
    if (major > 8192) major = 8192;
    cui_pixel_sample *sm = cui_frame_alloc(ui, sizeof(cui_pixel_sample) * (size_t)major * 6);
    if (!sm) return;
    int n = 0;
    if (xmajor) {
        for (int x = x0; x < x1 && x < x0 + major; x++) {
            float t = fabsf(bx - ax) > 1e-6f ? (((float)x + 0.5f) - ax) / (bx - ax) : 0.0f;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            float yc = ay + (by - ay) * t;
            int rc = (int)floorf(yc);
            for (int ry = rc - 2; ry <= rc + 2; ry++) {
                if (ry < y0 || ry >= y1) continue;
                float cov = 0.0f;
                for (int sy = 0; sy < LV_LINE_SS; sy++) {
                    float py = (float)ry + ((float)sy + 0.5f) / (float)LV_LINE_SS;
                    for (int sx = 0; sx < LV_LINE_SS; sx++) {
                        float px = (float)x + ((float)sx + 0.5f) / (float)LV_LINE_SS;
                        if (lv_dist_point_seg(px, py, ax, ay, bx, by) <= LV_LINE_W &&
                            lv_link_dash_on(px, py, ax, ay, ddx, ddy, len, len2, scale))
                            cov += LV_LINE_SS_INV;
                    }
                }
                if (cov > 0.001f) {
                    if (cov > 1.0f) cov = 1.0f;
                    sm[n++] = (cui_pixel_sample){ x, ry, cov };
                }
            }
        }
    } else {
        for (int y = y0; y < y1 && y < y0 + major; y++) {
            float t = fabsf(by - ay) > 1e-6f ? (((float)y + 0.5f) - ay) / (by - ay) : 0.0f;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            float xc = ax + (bx - ax) * t;
            int cc = (int)floorf(xc);
            for (int rx = cc - 2; rx <= cc + 2; rx++) {
                if (rx < x0 || rx >= x1) continue;
                float cov = 0.0f;
                for (int sy = 0; sy < LV_LINE_SS; sy++) {
                    float py = (float)y + ((float)sy + 0.5f) / (float)LV_LINE_SS;
                    for (int sx = 0; sx < LV_LINE_SS; sx++) {
                        float px = (float)rx + ((float)sx + 0.5f) / (float)LV_LINE_SS;
                        if (lv_dist_point_seg(px, py, ax, ay, bx, by) <= LV_LINE_W &&
                            lv_link_dash_on(px, py, ax, ay, ddx, ddy, len, len2, scale))
                            cov += LV_LINE_SS_INV;
                    }
                }
                if (cov > 0.001f) {
                    if (cov > 1.0f) cov = 1.0f;
                    sm[n++] = (cui_pixel_sample){ rx, y, cov };
                }
            }
        }
    }
    if (n > 0) cui_draw_pixel_samples(ui, sm, n, color);
}

void lv_rows_paint(cui_ctx *ui, cui_logview_view *v, lv_snapshot *s, cui_rect rect, cui_id id) {
    if (!s) return;
    char number[32];
    cui_draw_rect(ui, rect, CUI_CORNERS(0), v->appearance.theme.background);
    cui_draw_rect(ui, (cui_rect){rect.x, rect.y, v->gutter, rect.h}, CUI_CORNERS(0), v->appearance.theme.gutter_background);
    uint64_t sa = v->selection < v->caret ? v->selection : v->caret;
    uint64_t sb = v->selection > v->caret ? v->selection : v->caret;
    /* 根据本次光标位置更新逻辑行高亮，程序设选区也能正确着色。 */
    for (unsigned i = 0; i < s->count; i++)
        if (v->caret >= s->rows[i].start &&
            (v->caret <= s->rows[i].end || (s->eof && i + 1 == s->count && v->caret == s->size)))
            v->caret_line = s->rows[i].logical_start;
    float y = rect.y + 4, text_x = rect.x + v->gutter;
    /* 整行共用公共字体度量，行号和正文共用基线，额外行距均分到上下。 */
    float text_pad = s->baseline - cui__font_ascent(ui, v->draw_font, s->font_size);
    /* 右侧留 12 DIP 给滚动条，并整体裁剪一次（内部每行再窄裁一次）。 */
    cui_push_clip(ui, (cui_rect){rect.x, rect.y, rect.w - 12, rect.h});
    for (unsigned i = s->top; i < s->count && y < rect.y + rect.h; i++, y += s->line_height) {
        lv_row *r = &s->rows[i];
        /* 结果面板的每一行可能有自己的样式快照（稀疏命中行），
         * 临时替换当前快照指针，画完还原。 */
        cui_logview_style_snapshot *saved_styles = v->appearance.snapshot;
        if (r->styles) v->appearance.snapshot = r->styles;
        if (r->logical_start == v->caret_line)
            cui_draw_rect(ui, (cui_rect){text_x, y, rect.w - v->gutter - 12, s->line_height},
                CUI_CORNERS(0), v->appearance.theme.current_line);
        /* 词法背景在查找/选区下方，改变样式不能遮住交互覆盖层。 */
        for (unsigned k = 0; k < r->count; k++) {
            lv_cell *c = &r->cells[k];
            cui_logview_text_style style = lv_text_style(v, c->start);
            cui_color background = cui_color_of(ui, style.background);
            if (background.a)
                cui_draw_rect(ui, (cui_rect){text_x + c->x, y, c->width, s->line_height}, CUI_CORNERS(0), background);
        }
        lv_find_highlights(ui, v, r, text_x, y, s->line_height);
        if (sa < sb && sa < r->next && sb > r->start) {
            /* 选区跨行时：起点在本行就按字素 X 算，终点超出本行就画到右边界 */
            float a = lv_x(r, sa), b = sb > r->end ? s->width : lv_x(r, sb);
            cui_draw_rect(ui, (cui_rect){text_x + a, y, fmaxf(2, b - a), s->line_height},
                CUI_CORNERS(0), v->appearance.theme.selection);
            /* 选区整块覆盖，会把压在它下面的查找/同词标记全吃掉；
             * 所以选区之内的那一段命中要在选区**之上**再描一遍。 */
            lv_find_selection_marks(ui, v, r, text_x, y, s->line_height, sa, sb);
        }
        if (r->start == r->logical_start) {
            /* 只在逻辑行首显示行号：软换行产生的后续显示行不重复编号。
             * 还没索引到就显示 "..."，绝不猜。 */
            if (r->number_known) snprintf(number, sizeof number, "%llu", (unsigned long long)(r->number + 1));
            else strcpy(number, "...");
            float number_width = cui_measure_text(ui, v->draw_font, s->font_size, number, -1).width;
            cui_draw_text(ui, v->draw_font, s->font_size, (cui_vec2){text_x - 9 - number_width, y + text_pad},
                r->logical_start == v->caret_line ? v->appearance.theme.active_line_number : v->appearance.theme.line_number,
                number, -1);
        }
        cui_push_clip(ui, (cui_rect){text_x, y, fmaxf(1, rect.w - v->gutter - 12), s->line_height});
        for (unsigned k = 0; k < r->count; k++) {
            lv_cell *c = &r->cells[k];
            unsigned overlay = v->appearance.paint_capacity >= r->count ? v->appearance.paint_overlays[k] : 0;
            if (sa < sb && c->start >= sa && c->start < sb) overlay = 3;   /* 3 = 选区 */
            cui_logview_text_style style = lv_text_style_paint(v, c->start, r->logical_start == v->caret_line, overlay);
            if (style.flags & CUI_LOGVIEW_SGR_HIDDEN) continue;
            if (c->control) {
                /* Scintilla 式横排反显：宽度由后台按全文标签测量，左右共留 3 DIP。
                 * 与正文共用基线；方块用词法前景做底、有效词法背景做字色。
                 * 两层矩形的错位（y+1 高 h-2 的中央条 + x+1 宽 w-2 的侧条）
                 * 组合出一个像素级的切角，和 DirectWrite 的 DrawTextBlob 一致。
                 *
                 * 色块的高度与位置必须"以大写字高为轴、上下对称"：
                 *   · 方块高度 = cap + 2*pad（cap 见 lv_layout.c 的 control_capital），
                 *     标签是 "ESC"/"NUL" 这类全大写助记符，墨迹下沿正好压在基线上，
                 *     上沿就是 cap → 方块上下各留 pad。
                 *   · cap 不能先 ceil：取整只会让上沿多出 0~1 点，色块中心随之下移
                 *     半格，于是"上面窄、下面宽"，看起来字被顶到方块上头。这里用
                 *     精确的 cap，交给光栅化按物理像素对齐。
                 *   · 下沿曾写成 baseline + 1 + pad（那 1 点是给 S/C 这类圆形字符的
                 *     视觉溢出留的），但基线以下的墨迹实际不足 1 点，反而把方块
                 *     撑高了 1 点，正是"下边比上边宽"的来源；现在由 pad 统一承担。
                 * 外扩部分仍受行框裁剪，不会真的画到相邻行里去。 */
                float baseline = y + s->baseline;
                float cap = s->control_capital;
                float pad = 1.0f;
                cui_color fore = v->control_style.custom_colors ? v->control_style.foreground : style.foreground;
                cui_color back = cui_color_of(ui, v->control_style.custom_colors ? v->control_style.background : style.background);
                if (!back.a) back = v->appearance.theme.background;
                float blob_top = fmaxf(y, baseline - cap - pad);
                float blob_bottom = fminf(y + s->line_height, baseline + pad);
                cui_rect blob = {text_x + c->x + 1, blob_top, c->width - 1, 0};
                blob.h = blob_bottom - blob.y;
                cui_draw_rect(ui, (cui_rect){blob.x, blob.y + 1, blob.w, fmaxf(0, blob.h - 2)}, CUI_CORNERS(0), fore);
                cui_draw_rect(ui, (cui_rect){blob.x + 1, blob.y, fmaxf(0, blob.w - 2), blob.h}, CUI_CORNERS(0), fore);
                /* 标签只能进入背景的内部矩形（与 DrawTextClippedUTF8 对齐）。 */
                cui_push_clip(ui, (cui_rect){blob.x + 1, blob.y, fmaxf(0, blob.w - 2), blob.h});
                cui_draw_text(ui, v->control_font, s->control_size,
                    (cui_vec2){text_x + c->x + 2, baseline - cui__font_ascent(ui, v->control_font, s->control_size)},
                    back, c->text, (int)c->length);
                cui_pop_clip(ui);
            } else if (v->appearance.painter) {
                /* 宿主自定义绘制：只画字素，几何由我们已经算好 */
                v->appearance.painter(ui, (cui_rect){text_x + c->x, y, c->width, s->line_height},
                    v->draw_font, s->font_size, c->text, c->length, &style, v->appearance.painter_user);
            } else {
                cui_draw_text(ui, v->draw_font, s->font_size, (cui_vec2){text_x + c->x, y + text_pad},
                    style.foreground, c->text, (int)c->length);
            }
            /* 装饰线：都是 1 物理像素，位置按字素矩形算，不按字体下划线度量
             * （不同字体的下划线位置差 1~2 像素，日志正文里看起来会歪）。 */
            float pixel = 1 / cui_dpi_scale(ui);
            if (style.flags & CUI_LOGVIEW_UNDERLINE)
                cui_draw_rect(ui, (cui_rect){text_x + c->x, y + s->line_height - 2 * pixel, c->width, pixel},
                    CUI_CORNERS(0), style.foreground);
            if (style.flags & CUI_LOGVIEW_SGR_DOUBLE)
                cui_draw_rect(ui, (cui_rect){text_x + c->x, y + s->line_height - 4 * pixel, c->width, pixel},
                    CUI_CORNERS(0), style.foreground);
            if (style.flags & CUI_LOGVIEW_STRIKE)
                cui_draw_rect(ui, (cui_rect){text_x + c->x, y + s->line_height * .5f, c->width, pixel},
                    CUI_CORNERS(0), style.foreground);
            /* 备注下划线画在行框最底部，和拼写检查的波浪线位置一致。
             * 普通备注（annotation_set）画直线；卡片标注（annotation_set_card）
             * 画锯齿波浪线。同一段文字两种都压着时两条都画，互不覆盖。 */
            unsigned note_marks = lv_annotations_marks(v, c->start);
            if (note_marks & 1u)
                cui_draw_rect(ui, (cui_rect){text_x + c->x, y + s->line_height - pixel, c->width, pixel},
                    CUI_CORNERS(0), v->appearance.theme.annotation);
            if (note_marks & 2u) {
                /* 单像素波浪下划线：周期 7 DIP、振幅 1 DIP 的正弦波，由专用
                 * 函数按物理像素逐点绘制，线宽严格 1 物理像素、颜色取主题原值。 */
                float left = text_x + c->x, width = c->width;
                float base = y + s->line_height - 1.0f - 2.0f * pixel;
                lv_draw_wave_1px(ui, left, left + width, text_x, base, 1.0f, 7.0f,
                                 v->appearance.theme.annotation_wave);
            }
        }
        /* 光标：只在焦点归我、位置落在本行、且处于"亮"的那 65% 周期时绘制。
         * 用 65% 而不是 50%，是因为完全对称的闪烁在视觉上显得更慢。 */
        if (cui_focused_id(ui) == id && v->caret >= r->start &&
            (v->caret <= r->end || (s->eof && i + 1 == s->count && v->caret == s->size)) &&
            fmod(cui_time(ui), 1.0) < .65) {
            /* 走 CUI 的光标原语：像素空间取整 + 实心四边形，宽度恒为 1 物理像素。
             * 以前用 cui_draw_rect(1/scale 宽) 走 SDF 抗锯齿路径，一旦光标 x 落在
             * 半像素上（非整数 DPI、容器缩放），覆盖率会被摊到两列，看起来是 2px。 */
            cui__draw_caret(ui, text_x + lv_x(r, v->caret), y, s->line_height, v->appearance.theme.caret);
        }
        cui_pop_clip(ui);
        v->appearance.snapshot = saved_styles;
        /* Peek 面板是"内嵌在正文里"的：找到 zone_anchor 所在行，把后续行的 y
         * 整体下移，让面板插在正文中间而不是浮在上面。
         * 空隙必须算到**面板下沿**为止，而不是"高度 + 面板相对锚点行的偏移"：
         * 上沿往上拖之后面板整体高于锚点行，按高度的老公式会多留一条空带
         * （面板底边和下一行正文之间的一段死白）。 */
        if (s == v->shown && v->find.peek && r->start <= v->find.zone_anchor &&
            (r->next > v->find.zone_anchor || (r->start == r->end && r->end == v->find.zone_anchor))) {
            v->find.zone_y = y + s->line_height - rect.y;
            v->find.zone_gap = fmaxf(0, v->find.zone_top + v->find.zone_height - v->find.zone_y);
            y += v->find.zone_gap;
        }
    }
    cui_pop_clip(ui);
}

/* ----------------------------------------------------------------------------
 *  画布绘制回调
 * --------------------------------------------------------------------------
 *  这里做三件事，顺序有意义：
 *    1) 用 rect 反推排版参数（宽度/行数栏宽），变了就请求重排；
 *    2) 声明滚轮区域（必须在绘制阶段登记，下一帧才生效）；
 *    3) 画背景 → 正文 → 滚动条 → 概览 → 滑块。
 *  第 1 步"仍然用旧快照绘制"很关键：新几何要等后台排版完成，这期间界面必须
 *  继续显示旧内容（而不是空白或错位），所以 v->width/height 是"期望值"，
 *  v->shown 是"当前可画的东西"。
 * -------------------------------------------------------------------------*/
typedef struct { cui_logview_view *view; cui_id id; } lv_paint_data;

static void lv_paint(cui_ctx *ui, cui_rect rect, void *user) {
    lv_paint_data *data = user;
    cui_logview_view *v = data->view;
    v->rect = rect;
    /* 行号栏宽度由"最大行号的数字宽度 + 18 DIP"决定，最小 42。
     * 用 known_lines+1 而不是"最后一行行号"：索引未完成时也能给出合理宽度。 */
    char number[32];
    snprintf(number, sizeof number, "%llu", (unsigned long long)(v->info.known_lines ? v->info.known_lines : 1));
    float gutter = fmaxf(42, cui_measure_text(ui, v->draw_font, v->size, number, -1).width + 18);
    float width = fmaxf(8, rect.w - gutter - 14), height = fmaxf(1, rect.h - 8);
    float display_size = v->shown ? v->shown->font_size : v->size;
    v->gutter = fmaxf(42, cui_measure_text(ui, v->draw_font, display_size, number, -1).width + 18);
    /* 0.1 DIP 的容差：避免浮点抖动导致每帧都请求重排。 */
    if (fabsf(v->width - width) > .1f || fabsf(v->height - height) > .1f || v->dpi != cui_dpi_scale(ui)) {
        v->width = width; v->height = height; v->dpi = cui_dpi_scale(ui);
        v->prefetch = false; lv_request(v);
    }
    /* 滚轮区域：整块画布（含行号栏），滚动条上的拖动由 press 逻辑单独处理。 */
    cui_wheel_region(ui, LV_WHEEL_ID(data->id), rect);
    cui_draw_rect(ui, rect, CUI_CORNERS(0), v->appearance.theme.background);
    /* 行号栏独立底色 + 1 DIP 分隔线：正文当前行高亮不会抹掉栏边界。 */
    cui_draw_rect(ui, (cui_rect){rect.x, rect.y, v->gutter, rect.h}, CUI_CORNERS(0), v->appearance.theme.gutter_background);
    cui_draw_rect(ui, (cui_rect){rect.x + v->gutter - 1, rect.y, 1, rect.h}, CUI_CORNERS(0), v->appearance.theme.gutter_border);
    lv_snapshot *s = v->shown;
    if (s) {
        lv_rows_paint(ui, v, s, rect, data->id);
        /* 原文比例导航条：拖动与位置显示用同一套字节坐标，
         * 折行总高未知时不伪造精确高度（那会让滑块在滚动中抖动）。 */
        float top, thumb;
        bool scrollable;
        lv_scrollbar_geometry(v, rect.h, &scrollable, &top, &thumb);
        cui_rect bar = lv_scrollbar_box(ui, rect);
        cui_draw_rect(ui, bar, CUI_CORNERS(0), v->appearance.theme.scrollbar);
#if CUI_LOGVIEW_SCROLL_PROGRESS
        lv_progress_paint(ui, rect, v);
#endif
        lv_overview_paint(ui, v, rect);
        /* 滑块最后绘制：半透明覆盖所有标记，标记不会反过来挡住滑块。
         * 一屏放得下时不画滑块：满高的滑块和轨道一样长，整条糊成一块。 */
        if (scrollable) {
            cui_color slider = v->appearance.theme.thumb; slider.a = 160;
            float left = bar.x + (CUI_LOGVIEW_SCROLL_PROGRESS ? 2 / cui_dpi_scale(ui) : 0);
            cui_draw_rect(ui, (cui_rect){left, rect.y + top, bar.x + bar.w - left, thumb}, CUI_CORNERS(0), slider);
        }
    } else {
        /* 还没有任何快照：画一个占位提示。注意仍要画滚动条底色，
         * 否则窗口从"有内容"切到"加载中"时右侧会闪一下白。 */
        cui_draw_rect(ui, lv_scrollbar_box(ui, rect), CUI_CORNERS(0), v->appearance.theme.scrollbar);
#if CUI_LOGVIEW_SCROLL_PROGRESS
        lv_progress_paint(ui, rect, v);
#endif
        const char *message = v->status == CUI_LOGVIEW_PENDING || v->status == CUI_LOGVIEW_OK ? "Loading log..." : "Log view error";
        cui_draw_text(ui, v->draw_font, v->size, (cui_vec2){rect.x + 12, rect.y + 12}, v->appearance.theme.line_number, message, -1);
    }
    /* 唤醒节奏：正在加载就 1 ms（下一帧立刻消费结果，不引入 50 ms 的量化
     * 延迟），有后台任务 50 ms。
     *
     * 有焦点时只为光标闪烁出帧：光标是 1 秒周期、亮 65% 的**硬闪**（见正文绘制
     * 处），只有两次翻转需要重画。按 100 ms 轮询是 5 倍的多余重绘——日志上有
     * 几万行时每一帧都不便宜，宿主就这样永远醒着。这里算到下一个翻转点，多给
     * 20 ms 余量，免得提早醒来看到旧相位、白画一帧。 */
    cui_logview_view_state state; cui_logview_view_get_state(v, &state);
    if (state.loading) cui_request_wakeup(ui, .001f);
    else if (v->index_id || v->copy_id || v->range_id) cui_request_wakeup(ui, .05f);
    for (unsigned i = 0; i < 32; i++) if (v->writes[i]) { cui_request_wakeup(ui, .05f); break; }
    if (cui_focused_id(ui) == data->id) {
        double phase = fmod(cui_time(ui), 1.0);
        double next = (phase < .65 ? .65 - phase : 1.0 - phase) + .02;
        cui_request_wakeup(ui, (float)next);
    }
}

/* ----------------------------------------------------------------------------
 *  标注卡片（note 层 card 备注的自绘浮层）
 * --------------------------------------------------------------------------
 *  一条带卡片的备注由 note 层保存（区间 + 正文 + pinned + dx/dy 偏移），
 *  这里只负责"何时画、画成什么样、怎么交互"，不持有任何业务数据。
 *
 *  显示状态机（v->card，全部只在 UI 线程读写）：
 *      pinned 卡片    锚点行可见就常驻绘制；
 *      active 卡片    非 pinned 时，指针悬停在它覆盖的文本上、或指针压在卡片上
 *                     时显示；指针移出即回到隐藏；
 *      sticky         新建卡片后保持显示，直到指针进入卡片又离开、或点了正文
 *                     别处，用户不会因为"点完确定鼠标不在字上"而看不到卡片。
 *
 *  卡片用 cui__float_begin 建一个浮动根节点，整块由 lv_card_paint 自绘：
 *  左侧 6 点手柄（CUI_ICON_GRIP_VERTICAL，按住拖动，把新偏移写回 note 树）、
 *  中间多行文本（按宽度折行，鼠标拖选 + Ctrl+C）、右侧 close / pin / copy
 *  三个按钮（指针进入卡片才显示，避免平时占满视线）。卡片尺寸尽量紧凑：宽度
 *  刚好包住文字（超长才折行），高度由文字行数决定；单行时按钮横排，两行及
 *  以上竖排（单行横排垂直居中，多行按钮组贴右上角对齐；竖排按钮高度按卡片
 *  高度动态收缩，绝不溢出卡片）。按钮悬停时给简短提示。卡片与本卡片的波浪
 *  下划线之间画一条视觉 0.1 物理像素细线，取两者间的最短路径，指示标注属于
 *  哪段文本。
 *
 *  z 序取 CUI__Z_HOVER：在正文（主树）与 Peek 浮层之上、查找栏（CUI__Z_FIND）
 *  与弹出层/对话框（CUI__Z_LAYER+）之下；卡片不会盖住查找栏或模态框。
 *  锚点所在显示行滚出可见区就不参与绘制（lv_annotation_ui 只收集可见行的锚点）。
 *  非钉住卡片在指针离开文本/卡片后延时 1 秒再隐藏，期间可把指针移到移动后的
 *  卡片上继续操作。
 * ------------------------------------------------------------------------- */
#define LV_CARD_MAX_TEXT    340.0f   /* 正文列最大宽度（超过即折行） */
#define LV_CARD_MAX_LINES   20       /* 最多显示 20 行，超出部分用花字提示；复制仍可拿全文 */
#define LV_CARD_PAD         5.0f
#define LV_CARD_GRIP_W      12.0f
#define LV_CARD_GAP         4.0f
#define LV_CARD_BTN_W       18.0f
#define LV_CARD_BTN_H       18.0f
#define LV_CARD_BTN_GAP     2.0f
#define LV_CARD_BTN_EDGE    2.0f   /* 按钮组距卡片上/下边缘的留白（贴右上角对齐） */
#define LV_CARD_HIDE_DELAY  1.0      /* 指针离开选中文本/卡片后，非钉住卡片延时隐藏的秒数 */
#define LV_CARD_HOVER_DELAY 0.3      /* 指针停在标注文本上静止触发卡片显示的毫秒数（秒） */
#define LV_CARD_HOVER_SLOP  1.5f     /* 判定"静止"的指针位移容差（DIP），微小抖动不算移动 */
#define LV_CARD_VIEW_MAX    64       /* 一屏最多同时处理的卡片锚点数（防止病态数据拖慢一帧） */

/* 单张卡片的交互状态（cui_state 持久化，按卡片 id 隔离）：
 * 拖动/选择是跨帧的，不能放在栈上。 */
typedef struct {
    bool grip_drag, text_drag;
    float grab_x, grab_y;          /* 按下时指针相对卡片左上角的偏移（拖动手柄用） */
    int sel_anchor, sel_a, sel_b;  /* 正文选区（字节偏移，相对卡片正文副本）；-1 = 无选区 */
    int press_button;              /* 按下的右侧按钮：0 close / 1 pin / 2 copy / -1 无 */
    double copied_at;              /* 最近一次复制成功的时刻（按钮短暂高亮） */
} lv_card_state;

/* 一帧内收集到的一张可见卡片（几何 + 帧内存副本）。 */
typedef struct {
    lv_annotation_card_ref ref;
    int row;
    float anchor_x, anchor_y;      /* 选中文本首行首字素 x 与文字上边缘 y（窗口坐标） */
    float w, h, x, y;              /* 卡片矩形（窗口坐标） */
    float text_x, text_y, text_w;  /* 正文列相对卡片左上角的位置 */
    float line_h;
    int line_count;
    bool truncated;
    bool btn_vertical;             /* 右侧三个按钮：单行横排，多行竖排 */
    float btn_h, btn_gap, btn_icon;/* 竖排时为塞进卡片高度而动态收缩的按钮度量 */
    int text_len;
    const char *text;              /* 帧内存副本：即使本帧删除备注，绘制回调仍安全 */
    cui_text_layout_line *lines;   /* 折行结果（帧内存） */
    bool deleted;                  /* 本帧被 close 按钮删掉，不再绘制 */
    /* 卡片到底下波浪线的最短连接线（窗口坐标；valid=false 表示不画）。 */
    bool link_valid;
    float link_ax, link_ay, link_bx, link_by;
} lv_card_frame;

/* 交给绘制回调的数据（帧内存，值拷贝语义）。 */
typedef struct {
    cui_font font;
    float font_size, line_h, text_pad;
    float w, h;
    float text_x, text_y, text_w;
    const char *text;
    int text_len;
    int line_count;
    bool truncated;
    const cui_text_layout_line *lines;
    cui_color card_bg, card_border;
    int sel_a, sel_b;
    bool show_buttons;
    cui_rect btn[3];               /* 三个按钮的窗口坐标矩形（命中与绘制共用，避免错位） */
    int btn_action[3];             /* 每个矩形对应的动作：0 close / 1 pin / 2 copy */
    float btn_icon;
    bool pinned;
    bool dragging;
    int hot_button;
    double copied_at;
} lv_card_paint_data;

/* 连接线节点的绘制数据（窗口坐标）。 */
typedef struct {
    cui_vec2 a, b;
    float thick;
    cui_color color;
} lv_card_link_data;

static float lv_card_clamp(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

/* 正文折行宽度的自然宽度：按 '\n' 分段测最宽的一行，再夹到 [MIN, MAX]。 */
static float lv_card_natural_width(cui_ctx *ui, cui_font font, float size, const char *text) {
    float best = 0;
    const char *p = text;
    for (;;) {
        const char *nl = strchr(p, '\n');
        int len = nl ? (int)(nl - p) : (int)strlen(p);
        float w = cui_measure_text(ui, font, size, p, len).width;
        if (w > best) best = w;
        if (!nl) break;
        p = nl + 1;
    }
    return best;
}

/* 计算结果面板（Peek）插入点所在显示行；无面板或未找到返回 -1。 */
static int lv_card_zone_row(cui_logview_view *v, lv_snapshot *s) {
    if (!v->find.peek) return -1;
    for (unsigned i = s->top; i < s->count; i++) {
        lv_row *rr = &s->rows[i];
        if (rr->start > v->find.zone_anchor) break;
        if (rr->start <= v->find.zone_anchor &&
            (rr->next > v->find.zone_anchor ||
             (rr->start == rr->end && rr->end == v->find.zone_anchor)))
            return (int)i;
    }
    return -1;
}

/* 显示行顶部的窗口 y：与 lv_rows_paint 的几何完全一致，并计入 Peek 插入空隙。 */
static float lv_card_row_top(cui_logview_view *v, lv_snapshot *s, cui_rect rect,
                             unsigned i, int zone_row) {
    float y = rect.y + 4 + (float)(i - s->top) * s->line_height;
    if (zone_row >= 0 && (int)i > zone_row) y += v->find.zone_gap;
    return y;
}

/* 找到卡片锚点（start 所在显示行的首字素 x 与**文字上边缘** y）。
 * 只接受当前可见的显示行；锚点行滚出视口返回 false（卡片不绘制）。
 * 与 lv_rows_paint 使用同一套行几何：y = rect.y + 4 + (i - top) * line_h，
 * 并补上 Peek 面板在第 zone_row 行之后插入的 zone_gap；再按同样公式加上
 * text_pad（行顶到文字上边缘的距离），使默认位置 (dy=0) 的卡片底部
 * 正好紧贴文字上边缘。 */
static bool lv_card_anchor(cui_ctx *ui, cui_logview_view *v, lv_snapshot *s, cui_rect rect,
                           uint64_t start, float *out_x, float *out_y, int *out_row) {
    int zone_row = lv_card_zone_row(v, s);
    float text_x = rect.x + v->gutter;
    float text_pad = s->baseline - cui__font_ascent(ui, v->draw_font, s->font_size);
    for (unsigned i = s->top; i < s->count; i++) {
        float base_y = lv_card_row_top(v, s, rect, i, zone_row);
        if (base_y >= rect.y + rect.h) break;
        lv_row *r = &s->rows[i];
        if (r->next > r->start && start >= r->start && start < r->next) {
            *out_x = text_x + lv_x(r, start);
            *out_y = base_y + text_pad;
            *out_row = (int)i;
            return true;
        }
    }
    return false;
}

/* 计算卡片的尺寸与位置。宽度先由正文自然宽度决定（不设下限，短文本刚好包住；
 * 只有超过 LV_CARD_MAX_TEXT 才封顶折行），高度 = 折行后的行数 × 行高。
 * 按钮排布：单行横排并垂直居中；两行及以上竖排且贴右上角对齐，竖排按钮
 * 高度按卡片高度动态收缩，保证 3 个按钮完整落在卡片内。位置 = 锚点 +
 * (dx,dy) 并夹在
 * 窗口安全区（与 CUI 浮动层的 8 DIP 视口边距一致，保证布局后的 rect 与这里
 * 交互命中的矩形完全重合）。 */
static void lv_card_measure(cui_ctx *ui, lv_card_frame *f, float font_size) {
    cui_font font = CUI_FONT_BODY;
    float line_h = fmaxf(font_size * 1.25f, cui__font_line_height(ui, font, font_size));
    float natural = lv_card_natural_width(ui, font, font_size, f->text);
    float tw = lv_card_clamp(natural, 1.0f, LV_CARD_MAX_TEXT);
    int n = cui__text_wrap(ui, font, font_size, f->text, f->text_len, tw, f->lines, LV_CARD_MAX_LINES);
    f->line_count = n < 1 ? 1 : (n > LV_CARD_MAX_LINES ? LV_CARD_MAX_LINES : n);
    f->truncated = n > LV_CARD_MAX_LINES;
    f->line_h = line_h;
    f->h = (float)f->line_count * line_h + 2 * LV_CARD_PAD;
    f->btn_vertical = f->line_count >= 2;
    if (f->btn_vertical) {
        /* 竖排：贴右上角，上下各留 LV_CARD_BTN_EDGE、按钮间 1 DIP，
         * 剩余高度均分给 3 个按钮（卡片够高时按钮保持自然高度，余量留在下方）。 */
        f->btn_gap = 1.0f;
        f->btn_h = (f->h - 2.0f * LV_CARD_BTN_EDGE - 2.0f * f->btn_gap) / 3.0f;
        if (f->btn_h > LV_CARD_BTN_H) f->btn_h = LV_CARD_BTN_H;
        if (f->btn_h < 8.0f) f->btn_h = 8.0f;
        f->btn_icon = fminf(13.0f, f->btn_h - 1.0f);
        if (f->btn_icon < 6.0f) f->btn_icon = 6.0f;
    } else {
        f->btn_h = LV_CARD_BTN_H;
        f->btn_gap = LV_CARD_BTN_GAP;
        f->btn_icon = 13.0f;
    }
    float btn_area_w = f->btn_vertical ? LV_CARD_BTN_W : (3 * LV_CARD_BTN_W + 2 * LV_CARD_BTN_GAP);
    f->text_x = LV_CARD_PAD + LV_CARD_GRIP_W + LV_CARD_GAP;
    f->text_w = tw;
    f->w = f->text_x + tw + LV_CARD_GAP + btn_area_w + LV_CARD_PAD;
    f->text_y = LV_CARD_PAD;
    cui_vec2 vp = cui_viewport_size(ui);
    float x = f->anchor_x + f->ref.dx;
    float y = f->anchor_y + f->ref.dy - f->h;   /* dy 是卡片左下角相对文字上边缘的偏移；默认 0 = 紧贴文字上边缘 */
    x = lv_card_clamp(x, 8, fmaxf(8, vp.x - 8 - f->w));
    y = lv_card_clamp(y, 8, fmaxf(8, vp.y - 8 - f->h));
    f->x = roundf(x);
    f->y = roundf(y);
}

/* 右侧三个按钮的几何：命中、绘制、提示共用同一份矩形。
 * 单行横排顺序 copy / pin / close（左→右）；多行竖排顺序 close / pin / copy（上→下）。
 * act[i] 给出第 i 个槽位对应的动作（0 close / 1 pin / 2 copy）。 */
typedef struct { cui_rect r[3]; int act[3]; float icon; } lv_card_buttons;

static lv_card_buttons lv_card_button_geom(const lv_card_frame *f) {
    lv_card_buttons b;
    if (f->btn_vertical) {
        float x = f->x + f->w - LV_CARD_PAD - LV_CARD_BTN_W;
        float y = f->y + LV_CARD_BTN_EDGE;
        for (int i = 0; i < 3; i++) {
            b.r[i] = (cui_rect){ x, y + (float)i * (f->btn_h + f->btn_gap), LV_CARD_BTN_W, f->btn_h };
            b.act[i] = i;
        }
    } else {
        float total = 3 * LV_CARD_BTN_W + 2 * LV_CARD_BTN_GAP;
        float x = f->x + f->w - LV_CARD_PAD - total;
        float y = f->y + (f->h - LV_CARD_BTN_H) * .5f;
        for (int i = 0; i < 3; i++) {
            b.r[i] = (cui_rect){ x + (float)i * (LV_CARD_BTN_W + LV_CARD_BTN_GAP), y,
                                 LV_CARD_BTN_W, LV_CARD_BTN_H };
            b.act[i] = 2 - i;   /* 左→右：copy(2) / pin(1) / close(0) */
        }
    }
    b.icon = f->btn_icon;
    return b;
}

/* 卡片正文命中：窗口坐标 → 字节偏移（夹在正文范围内）。 */
static int lv_card_text_hit(cui_ctx *ui, const lv_card_frame *f, float font_size,
                            float mx, float my) {
    float line_h = f->line_h;
    int line = (int)floorf((my - (f->y + f->text_y)) / line_h);
    if (line < 0) line = 0;
    if (line >= f->line_count) line = f->line_count - 1;
    if (line < 0) return 0;
    const cui_text_layout_line *ln = &f->lines[line];
    float x = mx - (f->x + f->text_x);
    if (x < 0) x = 0;
    if (x > ln->width) x = ln->width;
    int off = cui__text_hit(ui, CUI_FONT_BODY, font_size, f->text + ln->start, ln->end - ln->start, x);
    int pos = ln->start + off;
    if (pos < 0) pos = 0;
    if (pos > f->text_len) pos = f->text_len;
    return pos;
}

/* 计算卡片到波浪下划线的连接线（窗口坐标，存入 f->link_*）。
 * 连接线在波浪下划线一侧只允许连到整段波浪线的开头或结尾（选中文本的首字素
 * 左缘 / 末字素右缘，跨行选区即首行波浪的起点与末行波浪的终点），不允许从波浪
 * 线中间某点引出；两个端点候选分别求到卡片矩形的距离，取距离更近的一个。
 * 默认位置（未拖动，dx=dy=0）时优先匹配卡片左侧头部：卡片终点取左边缘
 * （卡片在文字上方时即左下角），由 clamp(wy) 落在卡片垂直范围内；拖动后走
 * 最短路径：端点水平落在卡片范围内时是竖直线，否则连到卡片最近角/边。
 * 连接线起点落在波浪线基准线上，终点落在卡片边缘。 */
static void lv_card_link_geom(cui_logview_view *v, lv_snapshot *s, cui_rect rect,
                              lv_card_frame *f, float pixel) {
    f->link_valid = false;
    uint64_t start = f->ref.start, end = f->ref.end;
    if (end <= start) return;
    bool default_pos = f->ref.dx == 0.0f && f->ref.dy == 0.0f;
    float text_x = rect.x + v->gutter;
    int zone_row = lv_card_zone_row(v, s);
    float rx0 = f->x, rx1 = f->x + f->w, ry0 = f->y, ry1 = f->y + f->h;
    /* 收集整段波浪线的两个端点：首段左缘（开头）与末段右缘（结尾）。 */
    bool have = false;
    float sx = 0, sy = 0, ex = 0, ey = 0;
    for (unsigned i = s->top; i < s->count; i++) {
        float y = lv_card_row_top(v, s, rect, i, zone_row);
        if (y >= rect.y + rect.h) break;
        lv_row *r = &s->rows[i];
        if (r->next <= start || r->start >= end) continue;
        bool any = false;
        float x0 = 0, x1 = 0;
        for (unsigned k = 0; k < r->count; k++) {
            lv_cell *c = &r->cells[k];
            if (c->start >= start && c->start < end) {
                float a = text_x + c->x, b = a + c->width;
                if (!any) { x0 = a; x1 = b; any = true; }
                else { if (a < x0) x0 = a; if (b > x1) x1 = b; }
            }
        }
        if (!any) continue;
        float wy = y + s->line_height - 1.0f - 2.0f * pixel;  /* 与波浪线基准 y 一致 */
        if (!have) { sx = x0; sy = wy; ex = x1; ey = wy; have = true; }
        else { ex = x1; ey = wy; }
    }
    if (!have) return;
    float px[2] = { sx, ex }, py[2] = { sy, ey };
    int cand_n = 2;
    if (ex == sx && ey == sy) cand_n = 1;  /* 单段且退化：两个端点重合 */
    float best = 1e30f;
    for (int ci = 0; ci < cand_n; ci++) {
        float qx, qy;
        if (default_pos) {
            /* 默认位置：优先连到卡片左侧头部（左边缘，卡片在文字上方时即左下角）。 */
            qx = rx0;
            qy = lv_card_clamp(py[ci], ry0, ry1);
        } else {
            qx = lv_card_clamp(px[ci], rx0, rx1);
            qy = lv_card_clamp(py[ci], ry0, ry1);
        }
        float dx = px[ci] - qx, dy = py[ci] - qy;
        float d = sqrtf(dx * dx + dy * dy);
        if (d < best) {
            best = d;
            f->link_valid = true;
            f->link_ax = px[ci]; f->link_ay = py[ci];
            f->link_bx = qx; f->link_by = qy;
        }
    }
    if (f->link_valid && best < 0.5f) f->link_valid = false;  /* 卡片压在波浪线上：无需连线 */
}

/* 连接线绘制：调用专用单像素连接线函数，线宽 1 物理像素、颜色原值。 */
static void lv_card_link_paint(cui_ctx *ui, cui_node *n, void *data) {
    (void)n;
    lv_card_link_data *p = data;
    if (!p) return;
    lv_draw_link_1px(ui, p->a, p->b, p->color);
}

/* 自绘：阴影 → 圆角面与描边 → 左侧手柄 → 正文（选区底色 + 文本）→ 右侧按钮。 */
static void lv_card_paint(cui_ctx *ui, cui_node *n, void *data) {
    lv_card_paint_data *p = data;
    if (!p) return;
    cui_rect r = n->rect;
    float radius = fmaxf(6.0f, ui->theme.radius_control - 4.0f);
    /* 卡片底色来自日志主题（可带 alpha，半透明透出下方正文）；文字/图标仍为不透明前景色。 */
    cui_color surface = p->card_bg;
    cui_color border = p->card_border;
    cui_color fg = cui_color_of(ui, CUI_C(ui, FOREGROUND));
    cui_color muted = cui_color_of(ui, CUI_C(ui, TEXT_MUTED));
    cui_color accent = cui_color_of(ui, CUI_C(ui, ACCENT));
    cui_color hover_bg = cui_color_of(ui, CUI_C(ui, HOVER));
    cui__draw_elevation(ui, r, CUI_CORNERS(radius),
        p->dragging ? CUI_ELEVATION_FLOATING : CUI_ELEVATION_RESTING, 1.0f);
    cui_draw_rect_border(ui, r, CUI_CORNERS(radius), surface, border, 1.0f);
    /* 左侧六点手柄：垂直居中。 */
    cui_rect grip = { r.x + LV_CARD_PAD, r.y + (r.h - 14) * .5f, LV_CARD_GRIP_W, 14 };
    cui_draw_icon(ui, CUI_ICON_GRIP_VERTICAL, grip, 14, muted);
    /* 正文：每行独立定位，按选区与行区间的交集画底色。 */
    cui_push_clip(ui, (cui_rect){ r.x + p->text_x - 2, r.y + p->text_y - 2,
                                  p->text_w + 4, (float)p->line_count * p->line_h + 4 });
    float sel_alpha = 0;
    cui_color sel = cui_alpha(accent, 0.28f);
    (void)sel_alpha;
    for (int i = 0; i < p->line_count; i++) {
        const cui_text_layout_line *ln = &p->lines[i];
        float ly = r.y + p->text_y + (float)i * p->line_h;
        float tx = r.x + p->text_x;
        if (p->sel_a >= 0 && p->sel_b > p->sel_a && ln->end > ln->start) {
            int a = p->sel_a > ln->start ? p->sel_a : ln->start;
            int b = p->sel_b < ln->end ? p->sel_b : ln->end;
            if (p->sel_b > ln->start && p->sel_a < ln->end && a < b) {
                a -= ln->start; b -= ln->start;
                float x0 = tx + cui__text_width(ui, p->font, p->font_size, p->text + ln->start, a, false);
                float x1 = tx + cui__text_width(ui, p->font, p->font_size, p->text + ln->start, b, false);
                if (x1 <= x0) x1 = x0 + 2;
                cui_draw_rect(ui, (cui_rect){x0, ly, x1 - x0, p->line_h}, CUI_CORNERS(2), sel);
            }
        }
        if (ln->end > ln->start)
            cui_draw_text(ui, p->font, p->font_size, (cui_vec2){tx, ly + p->text_pad},
                          fg, p->text + ln->start, ln->end - ln->start);
    }
    if (p->truncated) {
        /* 行数超出上限：右下角标 "..."，提示还有内容（复制按钮仍复制全文）。 */
        float w = cui_measure_text(ui, p->font, p->font_size, "...", -1).width;
        cui_draw_text(ui, p->font, p->font_size,
            (cui_vec2){ r.x + p->text_x + p->text_w - w,
                        r.y + p->text_y + (float)(p->line_count - 1) * p->line_h + p->text_pad },
            muted, "...", -1);
    }
    cui_pop_clip(ui);
    /* 右侧按钮：只有指针停在卡片上才显示；矩形与命中/提示共用同一份几何，
     * 热区高亮、钉住/复制成功用强调色。 */
    if (p->show_buttons) {
        for (int i = 0; i < 3; i++) {
            cui_rect br = p->btn[i];
            int act = p->btn_action[i];
            bool hot = p->hot_button == act;
            if (hot) cui_draw_rect(ui, br, CUI_CORNERS(4), hover_bg);
            const char *icon = act == 0 ? CUI_CODICON_CLOSE
                             : act == 1 ? (p->pinned ? CUI_CODICON_PINNED : CUI_CODICON_PIN)
                                        : CUI_CODICON_COPY;
            cui_color c = hot ? fg : muted;
            if (act == 1 && p->pinned) c = accent;
            if (act == 2 && p->copied_at > 0 && cui_time(ui) - p->copied_at < .9) c = accent;
            cui_draw_icon(ui, icon, br, p->btn_icon, c);
        }
    }
}

/* 建一张卡片：交互（拖动 / 选区 / 按钮 / 复制）在构建阶段处理，绘制在帧末
 * 由 lv_card_paint 完成。返回后调用方只关心 f->deleted（本帧被删除）。 */
static void lv_card_build(cui_ctx *ui, cui_logview_view *v, lv_card_frame *f,
                          cui_vec2 mouse, cui_id canvas_id, float font_size, double now,
                          lv_snapshot *s, cui_rect rect) {
    cui_push_id_int(ui, (int)canvas_id);
    cui_push_id_int(ui, (int)(uint32_t)(f->ref.id ^ (f->ref.id >> 32)));
    cui_id node_id = cui_make_id(ui, "annotation-card");
    cui_id state_id = cui_make_id(ui, "annotation-card-state");
    int flags = CUI_IF_DRAG | CUI_IF_FOCUSABLE;
    cui_interact ir = cui__interact(ui, node_id, flags);
    lv_card_state *cs = cui_state(ui, state_id, sizeof *cs);
    lv_card_state dummy;
    if (!cs) { memset(&dummy, 0, sizeof dummy); dummy.sel_a = dummy.sel_b = -1; cs = &dummy; }
    if (cs->sel_a < 0 && cs->sel_b < 0) cs->sel_a = cs->sel_b = -1;

    bool down = cui_mouse_down(ui, CUI_MOUSE_LEFT);
    float lx = mouse.x - f->x, ly = mouse.y - f->y;
    lv_card_buttons btns = lv_card_button_geom(f);
    int hot_btn = -1;   /* 当前悬停按钮的动作：0 close / 1 pin / 2 copy */
    for (int b = 0; b < 3 && ir.hovered; b++) {
        cui_rect br = btns.r[b];
        if (mouse.x >= br.x && mouse.x < br.x + br.w &&
            mouse.y >= br.y && mouse.y < br.y + br.h) { hot_btn = btns.act[b]; break; }
    }
    bool over_grip = ir.hovered && hot_btn < 0 &&
        lx >= 0 && lx < LV_CARD_PAD + LV_CARD_GRIP_W + LV_CARD_GAP * .5f;
    bool over_text = ir.hovered && hot_btn < 0 && !over_grip &&
        lx >= f->text_x - 2 && lx <= f->text_x + f->text_w + 2 &&
        ly >= f->text_y - 2 && ly <= f->text_y + (float)f->line_count * f->line_h + 2;
    /* 按钮悬停提示：复用 CUI 的标准气泡（锚在整张卡片顶部，延迟/淡入由 CUI 管）。 */
    if (hot_btn >= 0) {
        const char *tip = hot_btn == 0 ? "删除标注"
                        : hot_btn == 1 ? (f->ref.pinned ? "取消钉住" : "钉住标注")
                                       : "复制标注";
        ui->last_id = node_id;
        cui_tooltip(ui, tip);
    }

    /* 1) 刚按下：决定这一轮是拖手柄、选文本还是按按钮。 */
    if (ir.hovered && cui_mouse_clicked(ui, CUI_MOUSE_LEFT)) {
        cs->press_button = -1;
        if (hot_btn >= 0) {
            cs->press_button = hot_btn;
            cs->grip_drag = cs->text_drag = false;
        } else if (over_grip) {
            cs->grip_drag = true;
            cs->grab_x = lx;
            cs->grab_y = ly;
            cs->text_drag = false;
        } else if (over_text) {
            int off = lv_card_text_hit(ui, f, font_size, mouse.x, mouse.y);
            cs->text_drag = true;
            cs->sel_anchor = off;
            cs->sel_a = cs->sel_b = off;
            cs->grip_drag = false;
        } else {
            cs->grip_drag = cs->text_drag = false;
        }
    }
    /* 2) 按钮：松开且仍停在同一个按钮上才算点击。 */
    if (ir.clicked && cs->press_button >= 0 && hot_btn == cs->press_button) {
        int b = cs->press_button;
        if (b == 0) {
            f->deleted = true;
            if (v->card.active == f->ref.id) {
                v->card.active = 0; v->card.sticky = false; v->card.inside = false; v->card.hide_at = 0;
            }
            cui_logview_view_annotation_remove(v, f->ref.id);
        } else if (b == 1) {
            bool pin = !f->ref.pinned;
            if (lv_annotations_card_write(v, f->ref.id, pin, f->ref.dx, f->ref.dy) == CUI_LOGVIEW_OK)
                f->ref.pinned = pin;
        } else if (b == 2) {
            cui_set_clipboard_text(ui, f->text);
            cs->copied_at = now;
        }
    }
    if (!down) cs->press_button = -1;

    /* 3) 拖手柄：实时改写卡片位置并把新偏移写回备注树（松手后也记住）。 */
    if (cs->grip_drag) {
        if (down) {
            /* 拖动范围限制在 logview 画布（窗口）内，不允许拖出窗口范围。 */
            float minx = ceilf(rect.x), miny = ceilf(rect.y);
            float maxx = floorf(rect.x + rect.w - f->w);
            float maxy = floorf(rect.y + rect.h - f->h);
            if (maxx < minx) maxx = minx;
            if (maxy < miny) maxy = miny;
            float nx = lv_card_clamp(mouse.x - cs->grab_x, minx, maxx);
            float ny = lv_card_clamp(mouse.y - cs->grab_y, miny, maxy);
            nx = roundf(nx); ny = roundf(ny);
            if (nx != f->x || ny != f->y) {
                f->x = nx; f->y = ny;
                float dx = f->x - f->anchor_x;
                float dy = (f->y + f->h) - f->anchor_y;
                if (lv_annotations_card_write(v, f->ref.id, f->ref.pinned, dx, dy) == CUI_LOGVIEW_OK) {
                    f->ref.dx = dx;
                    f->ref.dy = dy;
                }
            }
            /* 拖动过程中保持卡片可见（即使指针移到卡片外） */
            v->card.active = f->ref.id;
            v->card.sticky = true;
            v->card.hide_at = 0;
        } else {
            cs->grip_drag = false;
            /* 松手后结束保持期：指针不在卡片/文本上时按 1 秒延时规则隐藏，
             * 这段时间足以把指针移到卡片上继续操作。 */
            v->card.sticky = false;
            if (v->card.active == f->ref.id && v->card.hide_at == 0)
                v->card.hide_at = now + LV_CARD_HIDE_DELAY;
        }
    }
    /* 4) 拖选正文：按下时已设 anchor，按住移动更新焦点，松开结束。 */
    if (cs->text_drag) {
        if (down) {
            int off = lv_card_text_hit(ui, f, font_size, mouse.x, mouse.y);
            if (off != cs->sel_anchor) {
                cs->sel_a = cs->sel_anchor < off ? cs->sel_anchor : off;
                cs->sel_b = cs->sel_anchor > off ? cs->sel_anchor : off;
            } else {
                cs->sel_a = cs->sel_b = off;
            }
        } else {
            cs->text_drag = false;
        }
    }
    /* 5) 键盘：卡片聚焦时 Ctrl+C 复制选中正文；无选区时不动。 */
    bool ctrl = (cui_key_mods(ui) & CUI_MOD_CTRL) != 0;
    if (ir.focused && ctrl && cui_key_pressed(ui, CUI_KEY_C) && cs->sel_b > cs->sel_a) {
        int len = cs->sel_b - cs->sel_a;
        if (len > 0 && len <= f->text_len) {
            char *tmp = cui_frame_alloc(ui, (size_t)len + 1);
            if (tmp) {
                memcpy(tmp, f->text + cs->sel_a, (size_t)len);
                tmp[len] = 0;
                cui_set_clipboard_text(ui, tmp);
                cs->copied_at = now;
            }
        }
    }
    /* 6) 光标：拖动/手柄用移动光标，正文用文本光标，按钮用手形。 */
    if (cs->grip_drag) cui__set_cursor(ui, CUI_CURSOR_MOVE);
    else if (over_text) cui__set_cursor(ui, CUI_CURSOR_TEXT);
    else if (hot_btn >= 0) cui__set_cursor(ui, CUI_CURSOR_HAND);
    else if (over_grip) cui__set_cursor(ui, CUI_CURSOR_MOVE);

    if (!f->deleted) {
        lv_card_paint_data *pd = cui_frame_alloc(ui, sizeof *pd);
        if (!pd) { cui_pop_id(ui); cui_pop_id(ui); return; }
        lv_card_buttons pb = lv_card_button_geom(f);   /* 拖动后位置可能已变，重算 */
        pd->font = CUI_FONT_BODY;
        pd->font_size = font_size;
        pd->line_h = f->line_h;
        pd->text_pad = fmaxf(0, (f->line_h - cui__font_line_height(ui, CUI_FONT_BODY, font_size)) * .5f);
        pd->w = f->w; pd->h = f->h;
        pd->text_x = f->text_x; pd->text_y = f->text_y; pd->text_w = f->text_w;
        pd->text = f->text; pd->text_len = f->text_len;
        pd->line_count = f->line_count; pd->truncated = f->truncated; pd->lines = f->lines;
        pd->card_bg = v->appearance.theme.annotation_card_background;
        pd->card_border = v->appearance.theme.annotation_card_border;
        pd->sel_a = cs->sel_a; pd->sel_b = cs->sel_b;
        pd->show_buttons = ir.hovered || ir.active;
        for (int b = 0; b < 3; b++) { pd->btn[b] = pb.r[b]; pd->btn_action[b] = pb.act[b]; }
        pd->btn_icon = pb.icon;
        pd->pinned = f->ref.pinned;
        pd->dragging = cs->grip_drag;
        pd->hot_button = hot_btn;
        pd->copied_at = cs->copied_at;
        /* 连接线在卡片下方一层、正文上方：从波浪下划线到卡片的最短路径。 */
        float pixel = 1.0f / cui_dpi_scale(ui);
        lv_card_link_geom(v, s, rect, f, pixel);
        if (f->link_valid) {
            lv_card_link_data *ld = cui_frame_alloc(ui, sizeof *ld);
            if (ld) {
                ld->a = (cui_vec2){f->link_ax, f->link_ay};
                ld->b = (cui_vec2){f->link_bx, f->link_by};
                ld->thick = pixel;   /* 兼容字段：实际线宽固定 1 物理像素 */
                ld->color = v->appearance.theme.annotation_wave;
                float minx = fminf(f->link_ax, f->link_bx) - 2;
                float miny = fminf(f->link_ay, f->link_by) - 2;
                float bw = fabsf(f->link_bx - f->link_ax) + 4;
                float bh = fabsf(f->link_by - f->link_ay) + 4;
                cui_id link_id = cui_make_id(ui, "annotation-link");
                int lroot = cui__float_begin(ui, link_id, CUI__Z_HOVER - 1, 0, CUI__PLACE_POINT, 0);
                cui_node *ln = &ui->nodes[lroot];
                ln->fpos = true;
                ln->fx = minx; ln->fy = miny;
                ln->w = CUI_PX(fmaxf(1.0f, bw)); ln->h = CUI_PX(fmaxf(1.0f, bh));
                ln->paint = lv_card_link_paint;
                ln->paint_data = ld;
                cui__float_end(ui);
            }
        }
        int root = cui__float_begin(ui, node_id, CUI__Z_HOVER, 0, CUI__PLACE_POINT, 0);
        cui_node *cn = &ui->nodes[root];
        cn->fpos = true;
        cn->fx = f->x; cn->fy = f->y;
        cn->w = CUI_PX(f->w); cn->h = CUI_PX(f->h);
        cn->flags |= CUI_NF_HIT_OPAQUE;
        cn->paint = lv_card_paint;
        cn->paint_data = pd;
        cui__mark_interactive(ui, root, flags);
        cui__float_end(ui);
    }
    cui_pop_id(ui);
    cui_pop_id(ui);
}

/* 清掉卡片的悬停/保持/延时隐藏状态。 */
static void lv_card_clear(cui_logview_view *v) {
    v->card.active = 0;
    v->card.sticky = false;
    v->card.inside = false;
    v->card.hide_at = 0;
    v->card.hover_since = 0;
}

/* 每帧的卡片入口：收集可见行上的卡片 → 更新显示状态 → 逐张构建/绘制。 */
static void lv_cards_ui(cui_ctx *ui, cui_logview_view *v, cui_canvas_result hit,
                        cui_id canvas_id, bool text_valid, uint64_t text_offset) {
    lv_snapshot *s = v->shown;
    if (!s || hit.rect.w <= 0 || hit.rect.h <= 0) return;
    /* 可见行范围：与 lv_rows_paint 相同的 y 循环，找到最后一个可见行。 */
    unsigned last = s->top;
    float y = hit.rect.y + 4;
    for (unsigned i = s->top; i < s->count && y < hit.rect.y + hit.rect.h; i++, y += s->line_height)
        last = i;
    if (s->top >= s->count) return;
    uint64_t lo = s->rows[s->top].start;
    uint64_t hi = s->rows[last].next;
    if (hi <= s->rows[last].start) hi = s->rows[last].start + 1;
    else hi += 1;
    lv_annotation_card_ref raw[LV_CARD_VIEW_MAX];
    size_t total = lv_annotations_cards(v, lo, hi, raw, LV_CARD_VIEW_MAX);
    size_t count = total < LV_CARD_VIEW_MAX ? total : LV_CARD_VIEW_MAX;
    if (!count) {
        /* 可见区没有任何卡片锚点：清掉瞬态 active（pinned 卡片滚回来时照常画） */
        lv_card_clear(v);
        return;
    }
    lv_card_frame frames[LV_CARD_VIEW_MAX];
    int fn = 0;
    float font_size = cui__fs(ui, ui->theme.text_body);
    for (size_t i = 0; i < count; i++) {
        lv_card_frame *f = &frames[fn];
        memset(f, 0, sizeof *f);
        f->ref = raw[i];
        if (!f->ref.text) continue;
        f->text_len = (int)strlen(f->ref.text);
        if (!lv_card_anchor(ui, v, s, hit.rect, f->ref.start,
                            &f->anchor_x, &f->anchor_y, &f->row))
            continue;
        fn++;
    }
    if (!fn) {
        lv_card_clear(v);
        return;
    }
    /* 帧内存副本（正文 + 折行），保证即使交互中删除备注，帧末绘制仍安全。 */
    for (int i = 0; i < fn; i++) {
        lv_card_frame *f = &frames[i];
        f->text = cui_frame_strdup(ui, f->ref.text);
        f->lines = cui_frame_alloc(ui, sizeof(cui_text_layout_line) * LV_CARD_MAX_LINES);
        if (!f->text || !f->lines) { f->deleted = true; continue; }
        lv_card_measure(ui, f, font_size);
    }
    cui_vec2 mouse = cui_mouse_pos(ui);
    bool down = cui_mouse_down(ui, CUI_MOUSE_LEFT);
    /* 悬停文本命中的卡片（按下拖动正文时不算悬停切换）。 */
    uint64_t hover_id = (text_valid && !down) ? lv_annotations_card_at(v, text_offset) : 0;
    bool active_found = false;
    for (int i = 0; i < fn; i++) if (frames[i].ref.id == v->card.active) { active_found = true; break; }
    if (v->card.active && !active_found) lv_card_clear(v);
    double now = cui_time(ui);
    /* 悬停文本的 300ms 判定：鼠标滑过不触发，必须在已标注文本上静止满
     * LV_CARD_HOVER_DELAY 才显示卡片；指针移动超过容差会重新计时。
     * 已显示的卡片（active 就是 hover_id，或 pinned/拖动中）不受影响。 */
    uint64_t hover_show = 0;
    bool hover_waiting = false;
    if (hover_id) {
        if (v->card.active == hover_id) {
            hover_show = hover_id;
            v->card.hover_since = 0;
        } else {
            if (v->card.hover_since <= 0 ||
                fabsf(mouse.x - v->card.hover_x) > LV_CARD_HOVER_SLOP ||
                fabsf(mouse.y - v->card.hover_y) > LV_CARD_HOVER_SLOP) {
                v->card.hover_since = now;
                v->card.hover_x = mouse.x;
                v->card.hover_y = mouse.y;
            }
            if (now - v->card.hover_since >= LV_CARD_HOVER_DELAY) {
                hover_show = hover_id;
                v->card.hover_since = 0;
            } else {
                hover_waiting = true;
            }
        }
    } else {
        v->card.hover_since = 0;
    }
    /* 指针压在当前显示的某张卡片上（只考虑 pinned 或 active 的卡片）。 */
    uint64_t over_id = 0;
    for (int i = 0; i < fn; i++) {
        lv_card_frame *f = &frames[i];
        if (f->deleted) continue;
        if (!(f->ref.pinned || f->ref.id == v->card.active)) continue;
        if (mouse.x >= f->x && mouse.x < f->x + f->w &&
            mouse.y >= f->y && mouse.y < f->y + f->h) {
            if (!over_id || f->ref.id == v->card.active) over_id = f->ref.id;
        }
    }
    bool over_card = over_id != 0;
    v->card.inside = over_card;
    /* 旧 active 是否钉住（用于判断离开后是否隐藏） */
    bool active_pinned = false;
    for (int i = 0; i < fn; i++)
        if (frames[i].ref.id == v->card.active) active_pinned = frames[i].ref.pinned;
    if (over_card) {
        if (v->card.active != over_id) v->card.active = over_id;
        v->card.sticky = false;   /* 指针已经进入卡片：之后离开按悬停规则延时隐藏 */
        v->card.hide_at = 0;
    } else if (hover_show) {
        v->card.active = hover_show;
        v->card.sticky = false;   /* 指针在标注文本上静止满 300ms：离开后延时 1 秒再隐藏 */
        v->card.hide_at = 0;
    } else if (down) {
        /* 按住左键（拖手柄/拖选正文）：保持可见，不计时 */
        v->card.hide_at = 0;
    } else if (v->card.sticky) {
        /* 新建后的保持期：不动 */
        v->card.hide_at = 0;
    } else if (v->card.active) {
        if (active_pinned) {
            v->card.hide_at = 0;
        } else {
            /* 指针离开文本/卡片：延时 1 秒再隐藏，期间可把指针移到卡片上操作 */
            if (v->card.hide_at == 0) v->card.hide_at = now + LV_CARD_HIDE_DELAY;
            if (now >= v->card.hide_at) {
                v->card.active = 0;
                v->card.hide_at = 0;
            }
        }
    } else {
        v->card.hide_at = 0;
    }
    /* 在正文其它地方按下：视为"点了别处"，清掉 sticky/悬停态 */
    if (v->card.active && hit.pressed && !over_card && !hover_id) {
        v->card.sticky = false;
        if (!active_pinned) lv_card_clear(v);
    }
    for (int i = 0; i < fn; i++) {
        lv_card_frame *f = &frames[i];
        if (f->deleted) continue;
        bool shown = f->ref.pinned || f->ref.id == v->card.active;
        if (!shown) continue;
        lv_card_build(ui, v, f, mouse, canvas_id, font_size, now, s, hit.rect);
        if (f->deleted) {
            if (v->card.active == f->ref.id) lv_card_clear(v);
        }
    }
    if (v->card.active || v->card.sticky || v->card.inside || hover_waiting) cui_request_wakeup(ui, .05f);
}

/* ----------------------------------------------------------------------------
 *  备注悬停提示
 * --------------------------------------------------------------------------
 *  只在指针正好落在某个字素矩形内时才认为"悬停在某处"——不能把行尾空白或
 *  行号栏吸附成某个备注位置，否则提示会在鼠标还没到字上时就冒出来。
 *  提示框"粘住"逻辑（held）：如果指针已经在提示框自己上面，就不再更新目标，
 *  否则鼠标移向提示框的途中提示会消失，用户永远点不到里面的内容。
 *  浮层用 cui__float_begin/end 按窗口坐标自由摆放：CUI 的常规布局无法表达
 *  "跟随鼠标、遇边界翻转"这种定位。
 * -------------------------------------------------------------------------*/
static void lv_annotation_ui(cui_ctx *ui, cui_logview_view *v, cui_canvas_result hit, cui_id canvas_id) {
    bool valid = false; uint64_t offset = 0; lv_snapshot *s = v->shown;
    cui_vec2 mouse = cui_mouse_pos(ui);
    cui_push_id_int(ui, (int)canvas_id);
    cui_id tip_id = cui_make_id(ui, "annotation-tooltip");
    cui_pop_id(ui);
    cui_rect previous = cui_get_rect(ui, tip_id);
    bool held = lv_annotations_tooltip(v) &&
        mouse.x >= previous.x && mouse.x < previous.x + previous.w &&
        mouse.y >= previous.y && mouse.y < previous.y + previous.h;
    float bottom = mouse.y + 2;
    if (hit.hovered && !cui_mouse_down(ui, CUI_MOUSE_LEFT) && s && hit.mouse.y >= 4) {
        unsigned row = s->top + (unsigned)((hit.mouse.y - 4) / s->line_height);
        float x = hit.mouse.x - v->gutter;
        if (row < s->count && hit.mouse.x < hit.rect.w - 12) for (unsigned i = 0; i < s->rows[row].count; i++) {
            lv_cell *c = &s->rows[row].cells[i];
            if (x >= c->x && x < c->x + c->width) {
                valid = true; offset = c->start;
                bottom = hit.rect.y + 4 + (float)(row - s->top + 1) * s->line_height;
                break;
            }
        }
    }
    if (!held) lv_annotations_hover(v, valid, offset, cui_time(ui));
    if (valid || held) cui_request_wakeup(ui, .05f);
    /* 标注卡片：悬停文本 / 卡片本身时显示，随正文滚动。旧提示框对卡片标注
     * 返回 NULL（note 层跳过），所以两者不会在同一段文字上重复显示。 */
    lv_cards_ui(ui, v, hit, canvas_id, valid, offset);
    const char *text = lv_annotations_tooltip(v);
    if (!text) return;
    /* 浮层内容是纯文本，用日志字体显示中文；限高 220 防止占满应用窗口。 */
    cui_push_id_int(ui, (int)canvas_id);
    int root = cui__float_begin(ui, tip_id, CUI__Z_HOVER, 0, CUI__PLACE_POINT, 0);
    cui_node *node = &ui->nodes[root];
    cui_vec2 viewport = cui_viewport_size(ui);
    float width = fminf(420, viewport.x - 12);
    if (width < 20) width = 20;
    node->fpos = true;
    node->fx = held ? previous.x : fmaxf(0, fminf(mouse.x, viewport.x - width));
    node->fy = held ? previous.y : bottom;
    /* 竖向翻转：下面放不下就放到指针上方（减去一行行高，别贴着字） */
    if (node->fy + 196 > viewport.y) node->fy = fmaxf(0, bottom - 196 - (s ? s->line_height : 20));
    node->w = CUI_PX(width); node->h = CUI_FIT; node->max_h = 220;
    node->flags |= CUI_NF_CLIP | CUI_NF_HIT_OPAQUE;
    node->bg = cui_color_of(ui, v->appearance.theme.tooltip_background);
    node->dir = CUI_COLUMN;
    node->pad[0] = node->pad[1] = node->pad[2] = node->pad[3] = 8;
    cui_scroll(ui, "annotation-content", .height = CUI_PX(fminf(180, fmaxf(24, viewport.y - 24)))) {
        cui_text(ui, text, .font = v->draw_font, .size = 13, .color = v->appearance.theme.tooltip_foreground, .width = CUI_FILL);
    }
    cui__float_end(ui);
    cui_pop_id(ui);
}

/* ============================================================================
 *  十二、对外绘制入口（输入处理也在这里）
 * ----------------------------------------------------------------------------
 *  一次调用内的顺序：poll → canvas（含绘制）→ 输入 → 子面板 → 提示。
 *  poll 必须在 canvas 之前，否则本帧的绘制用的是上一帧的快照（差一帧）。
 * ==========================================================================*/
void cui_logview_view_draw(cui_ctx *ui, const char *id, cui_logview_view *v, cui_size width, cui_size height) {
    if (!ui || !v) return;
    lv_poll(ui, v);
    const char *canvas_id = id ? id : "logview";
    lv_paint_data data = {v, cui_make_id(ui, canvas_id)};
    /* focusable：成为 Tab 停点；component_input：焦点归我时按键转给我，
     * 而不是像按钮那样把 Enter/Space 当成"激活"。 */
    cui_canvas_opts opts = {.focusable = true, .component_input = true};
    cui_canvas_result hit = cui_canvas_ex(ui, canvas_id, width, height, lv_paint, &data, sizeof data, &opts);
    /* 正文区给 I 形文本光标：行号栏右侧、滚动条左侧（右侧 12 DIP 留给滚动条），
     * 行号栏和滚动条本身仍然是箭头。CUI 的光标以"本帧最后一次请求"为准，
     * 因此这里先设；后面 lv_find_hover 命中 Ctrl+点击的链接时会改成手形。 */
    if (hit.hovered && hit.mouse.x >= v->gutter && hit.mouse.x < hit.rect.w - 12)
        cui__set_cursor(ui, CUI_CURSOR_TEXT);
    bool shift = (cui_key_mods(ui) & CUI_MOD_SHIFT) != 0;
    bool ctrl = (cui_key_mods(ui) & CUI_MOD_CTRL) != 0;
    /* 内嵌的结果面板占用了显示高度，下面的正文仍使用原始排版行坐标，
     * 所以命中时要先把鼠标 y 减去面板高度。 */
    if (v->find.peek && hit.mouse.y >= v->find.zone_y + v->find.zone_gap) hit.mouse.y -= v->find.zone_gap;
    bool result_click = lv_find_hover(ui, v, hit, false);
    /* "本帧刚按下"用 cui_mouse_clicked：hit.pressed 是"按住期间持续为真"，
     * 用它会导致拖动时每帧都重新开始一次选区。 */
    if (!result_click && hit.pressed && cui_mouse_clicked(ui, CUI_MOUSE_LEFT)) {
        v->pending_key = CUI_KEY_NONE;
        v->bar_drag = hit.mouse.x >= hit.rect.w - 12;
        /* 操作滚动条只改变视口，不改变选区和同词索引。 */
        if (!v->bar_drag) lv_word_cancel(v);
        if (v->bar_drag) {
            float top;
            lv_scrollbar_geometry(v, hit.rect.h, NULL, &top, &v->bar_thumb);
            /* 点在滑块上就"抓住"它（保留抓取偏移），点在外面就跳过去并居中。 */
            v->bar_grab = hit.mouse.y >= top && hit.mouse.y <= top + v->bar_thumb ? hit.mouse.y - top : v->bar_thumb * .5f;
            v->bar_offset = UINT64_MAX;   /* 拖动开始前不锁定 extent */
        }
        v->dragging = !v->bar_drag;
        if (!v->bar_drag && v->shown) {
            uint64_t pos = lv_hit(v, hit.mouse.x - v->gutter, hit.mouse.y - 4, &v->caret_line);
            if (!shift) v->selection = pos;
            v->caret = pos; v->following = false; v->pref_x = -1;
            /* 双击选词：click_count 没有公开 API（画布结果不暴露双击），
             * 所以这里读 ui->click_count，与 CUI 内建控件判定双击的方式一致。 */
            if (!shift && ui->click_count == 2 && hit.mouse.x >= v->gutter) {
                lv_word_click(v, hit.mouse.x - v->gutter, hit.mouse.y - 4);
                v->dragging = false;   /* 本次按下不能再被普通拖动覆盖为单点光标 */
            }
        }
    }
    /* 松开：把待发的滚动条跳转真正提交一次。拖动期间只记目标，不逐帧提交。 */
    if (!cui_mouse_down(ui, CUI_MOUSE_LEFT)) {
        if (v->bar_pending) { v->bar_pending = false; cui_logview_view_reveal(v, v->bar_offset, v->bar_tail); }
        v->dragging = false; v->bar_drag = false;
    }
    if (v->bar_drag && hit.rect.h > 0) {
        float ratio = (hit.mouse.y - v->bar_grab) / fmaxf(1, hit.rect.h - v->bar_thumb);
        if (ratio < 0) ratio = 0;
        if (ratio > 1) ratio = 1;
        /* 到最底部直接取文件长度（而不是 extent×1），保证能"真正跟随到末尾" */
        uint64_t pos = ratio >= 1 ? v->info.size : (uint64_t)((long double)v->bar_extent * ratio);
        bool tail = ratio >= 1;
        if (v->bar_offset != pos || v->bar_tail != tail) {
            v->bar_offset = pos; v->bar_tail = tail; v->bar_pending = true;
        }
        /* 单任务流水线：目标覆盖待发请求；只有"当前没有在途任务"或"距上次
         * 派发超过 50 ms"才真正提交。逐帧取消会让慢盘上永远没有结果。 */
        cui_logview_view_state state; cui_logview_view_get_state(v, &state);
        if (v->bar_pending && (!state.loading || cui_time(ui) - v->bar_dispatched > .05)) {
            v->bar_pending = false; v->bar_dispatched = cui_time(ui);
            cui_logview_view_reveal(v, v->bar_offset, v->bar_tail);
        }
    } else if (v->dragging && v->shown) {
        v->caret = lv_hit(v, hit.mouse.x - v->gutter, hit.mouse.y - 4, &v->caret_line);
        /* 拖到画布外自动滚一格：标准的"拖选到边缘"行为 */
        if (hit.mouse.y < 0) cui_logview_view_scroll(v, -1);
        if (hit.mouse.y > hit.rect.h) cui_logview_view_scroll(v, 1);
    }
    /* 滚轮：@y 正数向上。Ctrl+滚轮改字号（一档 1 DIP），否则滚动 3 行/格。
     * 3 行是终端与编辑器的常见档位（1 行太慢、5 行太跳）。 */
    cui_vec2 wheel;
    if (cui_wheel_take(ui, LV_WHEEL_ID(data.id), &wheel) && wheel.y != 0) {
        if (ctrl) cui_logview_view_font_size(v, v->size + wheel.y);
        else cui_logview_view_scroll(v, (int)(wheel.y > 0 ? -ceilf(wheel.y * 3) : -floorf(wheel.y * 3)));
    }
    /* 键盘：只有当"焦点在我、且没有被模态/浮层盖住"时才处理整块按键。
     * cui_component_has_input 内部已包含遮挡判定，不需要再比层面。 */
    if (cui_component_has_input(ui, data.id)) {
        const cui_key keys[] = {CUI_KEY_LEFT, CUI_KEY_RIGHT, CUI_KEY_UP, CUI_KEY_DOWN, CUI_KEY_HOME, CUI_KEY_END};
        for (unsigned i = 0; i < sizeof keys / sizeof *keys; i++)
            if (cui_key_pressed(ui, keys[i])) lv_move(v, keys[i], shift, ctrl);
        if (ctrl && !shift && cui_key_pressed(ui, CUI_KEY_A)) cui_logview_view_select(v, 0, v->info.size);
        if (ctrl && cui_key_pressed(ui, CUI_KEY_C)) cui_logview_view_copy(v);
        if (ctrl && cui_key_pressed(ui, CUI_KEY_F)) lv_find_open_selection(v);
        /* Ctrl+Shift+A 与右键菜单"标注 Ctrl+Shift+A"同一条路径：打开宿主的
         * 标注菜单（经 annotation_handler 的同步回调，与 Ctrl+M 共用请求槽）。
         * Ctrl+M 保留为旧的直接标注入口，宿主注册了 handler 即可用。 */
        if (ctrl && shift && cui_key_pressed(ui, CUI_KEY_A)) cui_logview_view_annotate(v, NULL);
        if (ctrl && cui_key_pressed(ui, CUI_KEY_M)) cui_logview_view_annotate(v, NULL);
        /* F3 只在搜索栏关闭时响应：栏打开时 F3 属于搜索栏（它自己会处理）。 */
        if (!v->find.open && cui_key_pressed(ui, CUI_KEY_F3)) cui_logview_view_search_next(v, v->find.filter, shift);
        if (cui_key_pressed(ui, CUI_KEY_PAGE_DOWN)) cui_logview_view_scroll(v, 10);
        if (cui_key_pressed(ui, CUI_KEY_PAGE_UP)) cui_logview_view_scroll(v, -10);
    }
    /* 子面板最后绘制（浮层 z 序更高）：搜索栏 → 结果面板 → 备注提示。 */
    lv_find_draw(ui, v, data.id);
    lv_result_draw(ui, v, data.id);
    lv_annotation_ui(ui, v, hit, data.id);
}
