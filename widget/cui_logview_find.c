/* ============================================================================
 *  cui_logview_find.c  —  交互层：浮动搜索栏 + 内嵌 Peek 结果面板
 * ----------------------------------------------------------------------------
 *  一、这一层提供两个界面元素
 * ----------------------------------------------------------------------------
 *    ┌──────────────────────────────────────────────────────────────┐
 *    │ 日志正文                                  [Aa][ab][.*] 12/345│ ← 搜索栏
 *    │                                              [↑][↓][×]      │   (浮层)
 *    │  17  2024-05-11 12:00:01  ERROR crc mismatch                 │
 *    │  18  2024-05-11 12:00:02  WARN  retry 3/5                    │
 *    │ ┌──────────────────────────────────────────────────────────┐ │
 *    │ │ ▲ 搜索结果  12/345                                    ×  │ │ ← Peek 面板
 *    │ │ 17  2024-05-11 12:00:01  ERROR crc mismatch              │ │   (内嵌在正文里，
 *    │ │ 18  2024-05-11 12:00:02  WARN  retry 3/5                 │ │    文档全宽，
 *    │ │ ...                                                       │ │    自带滚动条)
 *    │ └──────────────────────────────────────────────────────────┘ │
 *    │  19  ...                                                     │
 *    └──────────────────────────────────────────────────────────────┘
 *
 *  二、为什么搜索栏必须是"浮层"而不是普通布局
 * ----------------------------------------------------------------------------
 *  日志查看器的主画布是"一块矩形 + 自绘"，里面没有子布局。想把搜索栏放在
 *  它上面，只有两条路：
 *    · 让宿主在外面再套一个容器，把搜索栏和日志画布并排放——但这会永久
 *      占用垂直空间，用户不开搜索时也要空一条；
 *    · 用 CUI 的浮动层（cui__float_begin/end）把它叠加在画布上。
 *  选后者。代价是我们必须自己处理"位置约束、拖动、z 序"，收益是搜索栏可以
 *  停在右上角、可以拖动、可以盖住正文（Monaco / VS Code 的做法）。
 *  Peek 面板则更特殊：它**参与正文的垂直排布**（正文在它下面让出高度），
 *  但几何又是绝对定位的，所以用 cui__absolute 在浮层里放一个文档全宽的矩形。
 *
 *  三、搜索栏的结构（一次绘制完成，没有单独的状态机）
 * ----------------------------------------------------------------------------
 *      field ┌────────────────────────────────────────────────┐
 *            │ [tags 横向滚动条] │ [输入框…………………] │[Aa][ab][.*]│
 *            └────────────────────────────────────────────────┘
 *                                              count 12/345  [↑][↓][×]
 *  · tags 是"附加条件"（其它规则），点历史里的勾选框会增加一条；
 *  · 三条规则（Aa/ab/.*）是当前输入框自己的选项，影响后台如何编译；
 *  · count 是"当前选区在合并结果里的序号 / 总数"；
 *  · ↑↓ 导航、× 关闭（停止这次查找：高亮与后台扫描结束，条件保留，
 *    下次 Ctrl+F 原样回来并重新查找，见 lf_stop_search）。
 *    会话历史仍然保留：下次 Ctrl+F 展开下拉就能把刚才的词捡回来。
 *  输入框用 cui__text_field 直接内嵌在自绘行里（不用 cui_input），原因是
 *  我们需要把三个开关按钮画在**输入框的边框内部**，公开 API 无法表达。
 *
 *  四、Peek 面板为什么要"视觉行"索引（extent 表）
 * ----------------------------------------------------------------------------
 *  结果面板显示的是稀疏的命中行：第 3 行和第 900 行可能来自文件的远端。
 *  但滚动条需要一个"总行数"来算滑块位置，而每条命中折行后占几行只有排版
 *  完才知道。所以排版时记录：
 *      lv_result_extent{ first, next, start, end, rows, complete }
 *        first/next  第几条命中到第几条命中（序号区间）
 *        start/end   这一段的原文字节范围
 *        rows        这一段实际排出了几个显示行
 *      于是"总视觉行数" = Σrows + 未排版命中的数量（先按 1 行估）。
 *  滚动到第 N 个视觉行时，用这张表把 N 反解成"第几条命中 + 该段第几行"，
 *  再让后台只排那一条命中行。这样即使有 100 万条命中，面板也不必排完。
 *  表按 first 排序（二分插入），并用 revision 在筛选条件变化时整体作废。
 *
 *  五、CUI 1.5 迁移要点（与本组件其它文件的约定一致）
 * ----------------------------------------------------------------------------
 *    ui->mx/my          → cui_mouse_pos()
 *    ui->mdown[]        → cui_mouse_down()
 *    ui->mpressed[]     → cui_mouse_clicked()   （"本帧刚按下"）
 *    ui->focus == X     → cui_focused_id(ui) == X
 *    ui->focus = X      → cui_request_component_focus()（目标必须是 component_input）
 *    ui->prev_focus_*   → prev_focus_order[k].id / .layer（1.5 改成了结构体数组）
 *    ui->scroll_dy      → cui_wheel_take()（行数增量，+y 向上，取走即清零）
 *  仍然必须用内部字段的三处：
 *    ui->focus_next_request + ui->tf_select_all
 *        cui__text_field 创建的不是 component_input 组件，公开的请求焦点 API
 *        对它无效；而"打开搜索栏就全选旧查询"需要这两个字段配合。
 *    ui->kpressed[] = 0
 *        历史下拉用方向键移动后要"吃掉"方向键，否则同一个按键会继续传给正文
 *        画布把日志也滚动一行。
 *    ui->scroll_dx / ui->scroll_target（仅 tags 横向滚动条）
 *        把竖向滚轮改判成横向位移，公开 API 没有"改写滚轮方向"的能力。
 * ==========================================================================*/
#include "cui_logview_internal.h"
#include "cui_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------------------
 *  codicon 字形
 * --------------------------------------------------------------------------
 *  CUI 已内置 Codicon 字体（U+EA60..EC33 区段），并把它登记为"图标字体"的
 *  附加源；所以直接用 CUI_FONT_ICONS 画码点即可，不需要自带 TTF，也不需要
 *  额外的 icon_font 字段。
 *  两个坑：
 *    · U+EB7E 在 cui_icons.h 里被命名为 RUN_BELOW（该名字来自 Lucide 的语义
 *      表），但字形本身正是 VS Code 的 whole-word 图标，所以这里用
 *      CUI_CODICON_WHOLE_WORD 这个有意义的别名，而不是写 RUN_BELOW。
 *    · 走 CUI_FONT_ICONS 时"请求字体"是 Lucide、真正提供字形的是 Codicon，
 *      属于跨字体取字形。CUI 过去会对这种情况统一放大 1.15 倍（为的是把图标
 *      混排进正文时补一点视觉重量），16px 的 codicon 于是被画成 18.4px：
 *      既撑出 22px 按钮的视觉中心，又让同一排里墨迹高度不同的 Aa / ab / .*
 *      各自偏几个像素。现已按"请求的本身就是图标字体就不再放大"处理，
 *      这里保持 16px（codicon 的设计网格）即可。
 *    · 纵向位置同样不能按 Lucide 的 cap 高度推：codicon 的字形在 em 框里
 *      普遍偏下（墨迹中心低 1.5px 左右），整排图标就会显得"沉"在按钮底部。
 *      CUI 现在把整段图标按栅格化后的墨迹盒在行框内垂直居中
 *      （cui_text.c 的 cui__draw_run），所以这里只要保证按钮是 22×22 且
 *      行高 1.0（见 lf_icon），图标自然居中，不需要再写任何 padding。
 * -------------------------------------------------------------------------*/
#define LV_ICON_CASE   CUI_CODICON_CASE_SENSITIVE          /* U+EAB1  "Aa" 区分大小写 */
#define LV_ICON_WORD   CUI_CODICON_WHOLE_WORD              /* U+EB7E  "ab" 带框 全词匹配 */
#define LV_ICON_REGEX  CUI_CODICON_REGEX                   /* U+EB38  ".*" 正则       */
#define LV_ICON_UP     CUI_CODICON_ARROW_UP                /* U+EAA1  上一个     */
#define LV_ICON_DOWN   CUI_CODICON_ARROW_DOWN              /* U+EA9A  下一个     */
#define LV_ICON_CLOSE  CUI_CODICON_CHROME_CLOSE            /* U+EAB8  关闭搜索栏 */
#define LV_ICON_X      CUI_CODICON_CLOSE                   /* U+EA76  关闭面板   */
#define LV_ICON_CHEVRON CUI_CODICON_CHEVRON_RIGHT          /* U+EAB6  历史箭头   */

/* 搜索栏的圆角半径（逻辑点）。栏体、历史下拉、栏内的开关按钮都用同一个值，
 * 免得"一块 4 点圆角、一块 14 点圆角"混在一起看起来不像同一套控件。 */
#define LV_FIND_RADIUS 4.0f

/* tags 横向滚动条的滚轮区域 id（与行 id 区分，理由同 LV_WHEEL_ID）。 */
#define LV_TAGS_WHEEL(id) ((cui_id)((id) ^ 0x74616773u))

/* 搜索栏跟随宿主明暗主题；只选择配色，不触碰搜索规则或异步任务。 */
static cui_color lf_color(cui_ctx *ui, unsigned dark, unsigned light) {
    return cui_get_theme_mode(ui) == CUI_THEME_LIGHT ? CUI_RGB(light) : CUI_RGB(dark);
}

/* 历史条目的身份 = 文本 + 三个匹配选项。只比文本会把
 * "abc（区分大小写）"和"abc（不区分）"当成同一条，重放时语义就变了。 */
static bool lf_equal(const lv_find_rule *a, const lv_find_rule *b) {
    return a->sensitive == b->sensitive && a->whole == b->whole && a->regex == b->regex && !strcmp(a->text, b->text);
}

/* ----------------------------------------------------------------------------
 *  共享历史对象
 * --------------------------------------------------------------------------
 *  表可以跨视图共用（宿主接同一份给所有 view），也可以由视图私有（默认）。
 *  身份仍是"文本 + 三个匹配选项"，排列是 MRU：最近用的在下标 0，越久不用越靠后，
 *  超过 CUI_LOGVIEW_HISTORY_MAX 条把最旧的一条挤掉。
 *
 *  chosen_order 也放在表里，所以"勾选为附加条件时的排序"是整份历史共享的
 *  （它是 UI 偏好，不是查询内容）。视图切走/关掉不会把这字段清掉，下次打开
 *  查找栏仍是上次的顺序。
 * -------------------------------------------------------------------------*/
struct cui_logview_history {
    unsigned count;
    unsigned long long revision;
    lv_find_rule items[CUI_LOGVIEW_HISTORY_MAX];
};

/* 视图保证有历史表：宿主接进来的共享对象优先，没接就自建一份私有表。 */
static cui_logview_history *lf_hist(lv_find *f) {
    if (!f->hist) {
        f->hist = cui_logview_history_create();
        f->hist_owned = f->hist != NULL;
    }
    return f->hist;
}

cui_logview_history *cui_logview_history_create(void) {
    return (cui_logview_history *)calloc(1, sizeof(cui_logview_history));
}

void cui_logview_history_destroy(cui_logview_history *history) {
    free(history);
}

int cui_logview_history_count(const cui_logview_history *history) {
    return history ? (int)history->count : 0;
}

bool cui_logview_history_get(const cui_logview_history *history, int index,
                             cui_logview_search_rule *out) {
    if (!history || !out || index < 0 || (unsigned)index >= history->count) return false;
    const lv_find_rule *r = &history->items[index];
    out->id = 0;
    out->text = r->text;
    out->case_sensitive = r->sensitive;
    out->whole_word = r->whole;
    out->regex = r->regex;
    out->enabled = true;
    return true;
}

/* 去重后置顶。返回 true 表示表变了（宿主据此决定要不要写盘）。
 * 已经在表头又原样再记一次（连按两下回车、回车后自动导航再记一遍）不算变化：
 * revision 不动，宿主就不会为此白写一次配置文件。 */
static bool lf_history_insert(cui_logview_history *h, const lv_find_rule *src) {
    if (!h || !src || !src->text[0]) return false;
    lv_find_rule copy = *src;
    copy.id = 0;
    unsigned at = 0;
    while (at < h->count && !lf_equal(&copy, &h->items[at])) at++;
    if (at == 0 && h->count > 0) return false;   /* 已经是最新一条，顺序没变 */
    /* 已存在则保留原来的"选择序号"，否则追加到末尾（满了先挤掉最旧的一条）。 */
    if (at < h->count) copy.chosen_order = h->items[at].chosen_order;
    else if (h->count < CUI_LOGVIEW_HISTORY_MAX) h->count++;
    else at = h->count - 1;
    memmove(h->items + 1, h->items, at * sizeof h->items[0]);
    h->items[0] = copy;
    h->revision++;
    return true;
}

cui_logview_status cui_logview_history_push(cui_logview_history *history,
                                            const cui_logview_search_rule *rule) {
    if (!history || !rule || !rule->text) return CUI_LOGVIEW_INVALID;
    if (strlen(rule->text) >= CUI_LOGVIEW_SEARCH_QUERY) return CUI_LOGVIEW_LIMIT;
    lv_find_rule copy;
    memset(&copy, 0, sizeof copy);
    snprintf(copy.text, sizeof copy.text, "%s", rule->text);
    copy.sensitive = rule->case_sensitive;
    copy.whole = rule->whole_word;
    copy.regex = rule->regex;
    copy.enabled = true;
    if (!copy.text[0]) return CUI_LOGVIEW_INVALID;
    lf_history_insert(history, &copy);
    return CUI_LOGVIEW_OK;
}

cui_logview_status cui_logview_history_replace(cui_logview_history *history,
                                               const cui_logview_search_rule *items, int count) {
    if (!history) return CUI_LOGVIEW_INVALID;
    if (count < 0) return CUI_LOGVIEW_INVALID;
    history->count = 0;
    history->revision++;
    if (!items) return CUI_LOGVIEW_OK;
    /* 倒着压：配置里第一条是"最近使用"，压完它才排在最前。 */
    for (int i = count - 1; i >= 0; i--) {
        if (!items[i].text || !items[i].text[0]) continue;
        if (strlen(items[i].text) >= CUI_LOGVIEW_SEARCH_QUERY) continue;
        lv_find_rule copy;
        memset(&copy, 0, sizeof copy);
        snprintf(copy.text, sizeof copy.text, "%s", items[i].text);
        copy.sensitive = items[i].case_sensitive;
        copy.whole = items[i].whole_word;
        copy.regex = items[i].regex;
        copy.enabled = true;
        lf_history_insert(history, &copy);
    }
    return CUI_LOGVIEW_OK;
}

unsigned long long cui_logview_history_revision(const cui_logview_history *history) {
    return history ? history->revision : 0;
}

void cui_logview_view_set_history(cui_logview_view *v, cui_logview_history *history) {
    if (!v) return;
    if (v->find.hist == history) return;
    /* 私有表在换出时立即回收；借来的表不归我们管。 */
    if (v->find.hist_owned) cui_logview_history_destroy(v->find.hist);
    v->find.hist = history;
    v->find.hist_owned = false;
    v->find.history_cursor = 0;
    v->find.history_last = -1;
    v->find.history_reveal = true;
}

/* 记一条历史：只有"用户确认过这次查找"才会走到这里，两种来源——
 *   ① 明确动作（回车、切 Aa/ab/.*、点历史、选区查找）在提交那一刻直接记；
 *   ② 导航成功后再补一次（F3、上一个/下一个按钮），把它提到表头。
 * 手动逐字输入不算确认：去抖自动提交只做"边打字边定位"，不记历史，
 * 要记必须再按一次回车。history_suppress 用于程序自己的跳转（pending_nav
 * 触发的自动导航），edited 表示输入还在编辑中，都不是"使用"。 */
static void lf_history(lv_find *f, uint32_t id) {
    if (f->history_suppress || f->edited) return;
    const lv_find_rule *rule = NULL;
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) if (f->rules[i].id == id) rule = &f->rules[i];
    if (!rule || !rule->text[0] || !rule->enabled) return;
    cui_logview_history *h = lf_hist(f);
    if (!h || !lf_history_insert(h, rule)) return;
    f->history_cursor = 0; f->history_last = -1; f->history_reveal = true;
}

/* 组件不替宿主决定"历史存在哪、什么格式、什么时候写"——那属于应用策略。
 * 持久化走共享历史对象（cui_logview_history_*），这两个接口保持 UNSUPPORTED。 */
cui_logview_status cui_logview_view_search_history_load(cui_logview_view *v, const char *path) {
    return v && path && path[0] ? CUI_LOGVIEW_UNSUPPORTED : CUI_LOGVIEW_INVALID;
}
cui_logview_status cui_logview_view_search_history_save(cui_logview_view *v, const char *path) {
    return v && path && path[0] ? CUI_LOGVIEW_UNSUPPORTED : CUI_LOGVIEW_INVALID;
}

/* 自动 ID 跳过外部已用并避开零值；UINT32_MAX 回绕也不能覆盖已有规则。 */
static uint32_t lf_new_id(lv_find *f) {
    for (unsigned attempt = 0; attempt <= CUI_LOGVIEW_SEARCH_RULES; attempt++) {
        if (!f->next_id) f->next_id = 1;
        uint32_t id = f->next_id++; bool used = false;
        for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) if (f->rules[i].id == id) used = true;
        if (!used) return id;
    }
    return 0;
}

/* 把 UI 编辑缓冲提交成稳定规则；编译与取消都由后台搜索线程负责。
 * 提交后置 pending_nav：等这一轮扫描发布了同世代结果，自动跳到第一条命中
 * （编辑时"边打字边定位"的体验就来自这里）。
 *
 * remember 是"这次提交算不算确认过的查找"，决定要不要写进查找历史：
 *     手动逐字输入（去抖自动提交）  false —— 用户还在打字，按回车才算数
 *     回车 / 切匹配选项 / 点历史    true  —— 明确动作，当场记
 *     选区当查询词（Ctrl+F）        true  —— 用户选中了要查的东西
 * 记在提交这一刻而不是等导航成功，所以"查了但没有命中"也会留下记录。 */
static void lf_submit(cui_logview_view *v, bool remember) {
    lv_find *f = &v->find; lv_find_rule *r = &f->rules[f->active];
    if (!r->id) r->id = lf_new_id(f);
    cui_logview_search_rule rule = {r->id, r->text, r->sensitive, r->whole, r->regex, r->enabled};
    cui_logview_search_set(f->engine, &rule);
    f->edited = false;
    f->pending_history = remember;
    /* 当场记：edited 已清掉，lf_history 不会因为"还在编辑"跳过。 */
    if (remember) lf_history(f, r->id);
    f->pending_nav = true; f->pending_backwards = false;
}

/* 外部规则配置同步到工具栏：编辑某条规则不会覆盖其它规则。 */
cui_logview_status cui_logview_view_search_set(cui_logview_view *v, const cui_logview_search_rule *rule) {
    if (!v || !rule) return CUI_LOGVIEW_INVALID;
    cui_logview_status status = cui_logview_search_set(v->find.engine, rule);
    if (status != CUI_LOGVIEW_OK) return status;
    lv_find *f = &v->find; int slot = -1;
    for (int i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) if (f->rules[i].id == rule->id) slot = i;
    if (slot < 0) for (int i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) if (!f->rules[i].id) { slot = i; break; }
    if (slot < 0) return CUI_LOGVIEW_LIMIT;
    lv_find_rule *r = &f->rules[slot];
    r->id = rule->id;
    /* 文本用 strcpy 而不是 memcpy：rule->text 的契约是以 NUL 结尾的 UTF-8。 */
    strcpy(r->text, rule->text);
    r->sensitive = rule->case_sensitive; r->whole = rule->whole_word;
    r->regex = rule->regex; r->enabled = rule->enabled;
    if ((unsigned)slot != f->active) f->tags_reveal_id = r->id;
    if (f->next_id <= rule->id) f->next_id = rule->id + 1;
    return CUI_LOGVIEW_OK;
}

/* 删除本地配置与后台索引；若被删的正是当前筛选条件，回到合并结果。 */
cui_logview_status cui_logview_view_search_remove(cui_logview_view *v, uint32_t id) {
    if (!v) return CUI_LOGVIEW_INVALID;
    cui_logview_status status = cui_logview_search_remove(v->find.engine, id);
    /* 新增但尚未输入的条件还未提交给后台，也必须允许从 UI 删除。 */
    if (status == CUI_LOGVIEW_NOT_FOUND) for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
        if (v->find.rules[i].id == id) { status = CUI_LOGVIEW_OK; break; }
    if (status == CUI_LOGVIEW_OK) {
        v->find.history_sort_pending = true;
        for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
            if (v->find.rules[i].id == id) memset(&v->find.rules[i], 0, sizeof(lv_find_rule));
        if (v->find.filter == id) v->find.filter = 0;
    }
    return status;
}

void cui_logview_view_search_state(cui_logview_view *v, cui_logview_search_state *out) {
    if (v && out) cui_logview_search_get_state(v->find.engine, out);
}

/* ----------------------------------------------------------------------------
 *  "下一个/上一个结果"
 * --------------------------------------------------------------------------
 *  这一段是整个搜索功能里最容易出边界 bug 的地方，四个坑都在代码里处理了：
 *    1) 快照可能比引擎旧（本轮搜索还没发布），此时要重新 acquire，
 *       否则会拿着上一轮的结果做导航；
 *    2) 光标正好落在某个命中上时，向前导航要**跳过它**（否则原地打转）；
 *    3) 零长度命中（正则的 ^ 或 $）不能用 rank 定位，会永远停在同一处；
 *    4) 连续导航要能回到"上一条"，所以 nav_index 记录下来，命中集合没变时
 *       直接用它 ±1，而不是重新按字节 rank（那在重复文本里会跳错）。
 * -------------------------------------------------------------------------*/
bool cui_logview_view_search_next(cui_logview_view *v, uint32_t id, bool backwards) {
    if (!v) return false;
    cui_logview_search_snapshot *snap = cui_logview_search_retain(v->find.snapshot);
    /* API 调用可能早于下一 UI 帧；新查询完成时允许取得尚未显示的首批结果。 */
    if (!cui_logview_search_snapshot_matches(v->find.engine, snap) || !cui_logview_search_count(snap, id)) {
        cui_logview_search_release(snap); snap = cui_logview_search_acquire(v->find.engine);
    }
    uint64_t count = cui_logview_search_count(snap, id); cui_logview_search_hit h;
    if (!count) { cui_logview_search_release(snap); return false; }
    uint64_t at = v->caret < v->selection ? v->caret : v->selection;
    uint64_t index = cui_logview_search_rank(snap, id, at);
    lv_find *f = &v->find;
    cui_logview_search_marks marks; cui_logview_search_snapshot_markers(snap, &marks);
    /* 编辑中或世代已切换时不能用旧命中给新查询记历史。 */
    if (f->edited || !cui_logview_search_snapshot_matches(f->engine, snap)) { cui_logview_search_release(snap); return false; }
    bool same = f->nav_valid && f->nav_generation == marks.generation && f->nav_filter == id &&
        f->nav_start == v->selection && f->nav_end == v->caret && f->nav_index < count;
    if (same) index = backwards ? (f->nav_index ? f->nav_index - 1 : count - 1) : (f->nav_index + 1) % count;
    else if (backwards) index = index ? index - 1 : count - 1;
    else {
        if (cui_logview_search_get(snap, id, index, &h) && h.start == at &&
            h.end == (v->caret > v->selection ? v->caret : v->selection)) index++;
        if (index >= count) index = 0;
    }
    bool ok = cui_logview_search_get(snap, id, index, &h);
    if (ok) {
        lf_history(f, h.rule_id);
        /* 合并导航可能命中 tag，仍记录本次使用的主输入条件。 */
        if (f->rules[f->active].id != h.rule_id) lf_history(f, f->rules[f->active].id);
        cui_logview_view_select(v, h.start, h.end);
        lv_reveal_match(v, h.start);
        f->nav_valid = true; f->nav_index = index; f->nav_generation = marks.generation;
        f->nav_filter = id; f->nav_start = h.start; f->nav_end = h.end;
        /* 面板开着就跟着走：F3 / 上一条下一条之后，列表首行必须是"当前这一条"，
         * 否则正文跳到第 87 条命中、面板还停在 22，两处各说一套。 */
        if (f->peek) {
            f->near_byte = h.start;
            f->result_center = f->result_visual_seek = f->result_tail = false;
            f->rebuild = true;
        }
    }
    cui_logview_search_release(snap);
    return ok;
}

static void lv_find_resume(cui_logview_view *v);

/* 打开搜索栏（peek=true 同时打开结果面板）。
 * 结果面板的锚点是"当前光标"，不是第一条命中：用户从某处按 Ctrl+F，
 * 期望看到的是自己附近的结果，而不是文件开头的。 */
void cui_logview_view_search_open(cui_logview_view *v, bool peek) {
    if (!v) return;
    lv_find *f = &v->find;
    bool was_open = f->open;
    f->open = true; f->focus = true;
    if (!f->rules[f->active].id) { f->rules[f->active].id = lf_new_id(f); f->rules[f->active].enabled = true; }
    else if (!was_open) lv_find_resume(v);   /* 上次关栏时条件留在槽位里，这里接着重新查找 */
    if (peek) {
        f->peek = true; f->filter = 0;
        f->near_byte = f->zone_anchor = f->result_caret = v->caret;
        f->selection = false;
        f->result_center = f->result_focus = true;
        f->result_tail = f->result_visual_seek = false;
        f->zone_user_offset = 0;
        f->rebuild = true;
    }
}

/* 公开包装：与 Ctrl+F 完全同一条路径，供右键菜单的"查找"使用。 */
void cui_logview_view_search_open_selection(cui_logview_view *v) { lv_find_open_selection(v); }

/* ----------------------------------------------------------------------------
 *  跨文档带查找
 * --------------------------------------------------------------------------
 *  宿主换掉整份文档（串口页的"清理"就是重建视图 + 换一份空文件）时，视图里
 *  所有交互状态都会跟着视图一起销毁。查找条件不一样：用户要找的东西在新内容
 *  里同样要接着找，栏一关再重开、条件还得重新打一遍，等于把刚做的事作废。
 *
 *  capture 认"栏开着，或者还有条件留着"：关着但条件在槽位里的栏也要带过去
 *  （与"关栏再打开"同语义），否则清理会悄悄把用户关栏时保留的条件抹掉。
 *  restore 走与 Ctrl+F 相同的提交路径（lf_submit 之外的 lv_find_resume），因此
 *  新文档上会从头扫一遍，数据边到边长出来。
 *
 *  焦点不跟：restore 多半发生在按下"清理"之后，那一帧焦点属于状态栏按钮；
 *  把焦点抢到查询框上会让人以为又开了个新查找。f->focus 只在搜索栏自己要
 *  编辑时才置位（见 lv_paint 的 ui->focus_next_request）。
 * -------------------------------------------------------------------------*/
bool cui_logview_view_find_state_capture(cui_logview_view *v, cui_logview_find_state *out) {
    if (!v || !out) return false;
    lv_find *f = &v->find;
    memset(out, 0, sizeof *out);
    out->active = -1;
    /* 槽位里不只有输入框那一条：从历史里勾出来的附加条件（tags）各占一个槽位。
     * 按槽位顺序整批带走——勾选顺序就是标签条的显示顺序，换文档后不该重排。
     * 只分配了 id、还没输入过文本的槽位不算条件（空条件会让计数栏闪一下）。 */
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
        const lv_find_rule *r = &f->rules[i];
        if (!r->id || !r->text[0]) continue;
        cui_logview_find_cond *c = &out->conds[out->cond_count];
        snprintf(c->text, sizeof c->text, "%s", r->text);
        c->case_sensitive = r->sensitive;
        c->whole_word = r->whole;
        c->regex = r->regex;
        if (i == f->active) out->active = out->cond_count;
        out->cond_count++;
        if (out->cond_count >= CUI_LOGVIEW_SEARCH_RULES) break;
    }
    if (!f->open && out->cond_count == 0) return false;
    out->open = f->open;
    out->peek = f->open && f->peek;
    return true;
}

void cui_logview_view_find_state_restore(cui_logview_view *v, const cui_logview_find_state *st) {
    if (!v || !st) return;
    lv_find *f = &v->find;
    /* 新视图的槽位是空的，条件按捕获时的顺序逐条装回去。不能只装输入框那条：
     * tags 是这次查找的一部分，丢一条就等于替用户删掉一个标签，而"清理"只该
     * 换掉正文。 */
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) memset(&f->rules[i], 0, sizeof f->rules[i]);
    unsigned n = st->cond_count < 0 ? 0u : (unsigned)st->cond_count;
    if (n > CUI_LOGVIEW_SEARCH_RULES) n = CUI_LOGVIEW_SEARCH_RULES;
    for (unsigned i = 0; i < n; i++) {
        lv_find_rule *r = &f->rules[i];
        snprintf(r->text, sizeof r->text, "%s", st->conds[i].text);
        r->sensitive = st->conds[i].case_sensitive;
        r->whole = st->conds[i].whole_word;
        r->regex = st->conds[i].regex;
        r->enabled = true;
        r->id = lf_new_id(f);
    }
    /* 输入框那一条：捕获时带着槽位就原位恢复。输入框原本是空的（用户把当前
     * 条件转成了 tag，见 lf_history_toggle）就在末尾另开一个空槽位——绝不能
     * 把某条 tag 顶进输入框，那等于改写了用户的查找条件。 */
    if (st->active >= 0 && (unsigned)st->active < n) {
        f->active = (unsigned)st->active;
    } else if (n < CUI_LOGVIEW_SEARCH_RULES) {
        f->active = n;
        f->rules[n].id = lf_new_id(f);
        f->rules[n].enabled = true;
    } else {
        f->active = 0;   /* 槽位全满：极端情况下只能复用第一条，至少不丢栏 */
    }
    f->edited = false;
    f->pending_nav = f->pending_history = false;
    f->history_sort_pending = true;   /* 历史面板里"选中项在前"的排序按恢复的标签重算 */
    if (!st->open) return;            /* 关着的栏：条件留着，下次 Ctrl+F 原样回来 */
    f->open = true;
    f->focus = false;
    lv_find_resume(v);
    if (st->peek) {
        f->peek = true;
        f->filter = 0;
        f->near_byte = f->zone_anchor = f->result_caret = v->caret;
        f->selection = false;
        f->result_center = false;   /* 与展开时一致：首行是锚点行 */
        f->result_focus = false;    /* 同上：不抢焦点 */
        f->result_tail = f->result_visual_seek = false;
        f->zone_user_offset = 0;
        f->rebuild = true;
    }
}

/* 当前是否有"有效条件"。
 *
 * 判据必须逐条看槽位，而不是只看 `rules[active]`：搜索栏里的条件不止输入框那一条，
 * 从历史里勾出来的附加条件（tags）各占一个槽位。用户把当前条件勾成 tag 之后输入框
 * 就是空的（见 lf_history_toggle），此时"有没有在查东西"的答案仍然是"有"——栏里
 * 明明挂着 0/126。只认 active 会让"展开查找结果"跟着置灰，但那正是用户唯一想让
 * 它可用的时候。判据与 lv_find_resume 提交给引擎的条件严格一致：有 id、有文本、
 * enabled。 */
static bool lf_find_has_condition(const lv_find *f) {
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
        const lv_find_rule *r = &f->rules[i];
        if (r->id && r->text[0] && r->enabled) return true;
    }
    return false;
}

/* 当前条件是否"有结果可看"。菜单置灰用：只判断，不改任何状态。
 * 快照可能比引擎旧（本轮扫描还没发布），那种情况下也按"还没有结果"处理，
 * 点开一个必然是空的面板没有意义。 */
bool cui_logview_view_search_peek_ready(cui_logview_view *v) {
    if (!v) return false;
    lv_find *f = &v->find;
    if (!f->open || !lf_find_has_condition(f)) return false;
    cui_logview_search_snapshot *snap = cui_logview_search_retain(f->snapshot);
    bool ready = snap && cui_logview_search_snapshot_matches(f->engine, snap) &&
                 cui_logview_search_count(snap, 0) > 0;
    cui_logview_search_release(snap);
    return ready;
}

/* 就地展开结果面板，等价于在命中上 Ctrl+点击（面板贴着那条命中展开）。
 * 区别只在于"点哪一条"：这里点的是最近匹配——光标刚被导航过去的那条，
 * 或者光标之后最近的一条，这样展开的列表正是用户眼前的内容。
 * 面板的 y 由正文绘制按 zone_anchor 反解（见 lv_paint 里的 zone_y），
 * 所以锚点行不在视口里时必须先滚过去，否则面板会停在上一处锚点那里。 */
cui_logview_status cui_logview_view_search_peek(cui_logview_view *v) {
    if (!v) return CUI_LOGVIEW_INVALID;
    lv_find *f = &v->find;
    /* 与 peek_ready 同一判据：勾成 tag 之后输入框是空的，条件仍在（合并索引里
     * 有命中），这里也要认。锚点按合并顺序取，所以标签命中的那一条同样能展开。 */
    if (!f->open || !lf_find_has_condition(f)) return CUI_LOGVIEW_NOT_FOUND;
    cui_logview_search_snapshot *snap = cui_logview_search_retain(f->snapshot);
    if (!snap || !cui_logview_search_snapshot_matches(f->engine, snap)) {
        cui_logview_search_release(snap);
        snap = cui_logview_search_acquire(f->engine);
    }
    if (!snap) return CUI_LOGVIEW_PENDING;
    uint64_t total = cui_logview_search_count(snap, 0);
    /* rank(caret+1) = 起点在光标之前（含光标上那条）的命中条数，0-based 就是 rank-1。 */
    uint64_t rank = total ? cui_logview_search_rank(snap, 0, v->caret + 1) : 0;
    cui_logview_search_hit hit;
    memset(&hit, 0, sizeof hit);
    bool found = false;
    if (rank && cui_logview_search_get(snap, 0, rank - 1, &hit) && hit.end >= v->caret)
        found = true;                                        /* 光标正落在这条命中上 */
    if (!found && rank < total) found = cui_logview_search_get(snap, 0, rank, &hit);
    if (!found && rank)         found = cui_logview_search_get(snap, 0, rank - 1, &hit);
    cui_logview_search_release(snap);
    if (!found) return CUI_LOGVIEW_NOT_FOUND;

    /* 与 Ctrl+点击同一套展开状态：不改 caret/选区，展开后焦点交给结果面板，
     * 键盘继续 PgDn/F3 时作用于面板。filter 归零：菜单展开的是全部结果。 */
    f->peek = true; f->filter = 0;
    f->selection = f->dragging = false;
    f->near_byte = f->zone_anchor = hit.start;
    f->result_caret = v->caret;
    /* 首行 = 当前命中那一行：不居中。居中的话第一行是命中上方半屏的上下文，
     * 用户点开"展开查找结果"看到的却不是那一行本身。 */
    f->result_center = false; f->result_focus = true; f->rebuild = true;
    f->result_tail = f->result_visual_seek = false;
    f->zone_user_offset = 0;     /* 每次展开都从"贴着锚点行下沿"开始 */
    f->last_click = -1;
    lv_word_cancel(v);
    lv_reveal_match(v, hit.start);
    return CUI_LOGVIEW_OK;
}

/* 关掉搜索栏 = 停止这一次查找，条件本身留着。
 *
 * 关栏意味着"先看看正文"，不是"把查询忘了"：所以要从引擎里摘掉规则，让命中
 * 高亮和后台扫描一起停下（否则看不见的条件还在默默占着扫描线程），但输入框里
 * 的文本、Aa/ab/.* 这些选项、以及当前是哪一条规则，都原样留在本地槽位里。
 * 下次 Ctrl+F 打开时 lv_find_resume() 会把同一个 id 重新提交回引擎，查找从
 * 头开始跑。会话历史（MRU）同样不动。 */
static void lf_stop_search(cui_logview_view *v) {
    lv_find *f = &v->find;
    f->open = f->peek = false;
    /* 逐条从引擎摘掉规则。打开栏就分配了 id、但还没提交过文本的规则，引擎
     * 那边返回 NOT_FOUND，这正是预期：本地槽位不用动。 */
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
        if (f->rules[i].id) cui_logview_search_remove(f->engine, f->rules[i].id);
    /* 筛选与在途导航属于"这一次"的临时状态，条件回来时应该从合并结果重新开始 */
    f->filter = 0;
    f->edited = f->pending_nav = f->pending_history = false;
    f->nav_valid = false;
    /* 立刻放开快照，否则编号/高亮要等下一帧轮询才发现引擎变了 */
    cui_logview_search_release(f->snapshot); f->snapshot = NULL;
    f->snapshot_revision = f->snapshot_generation = 0;
    f->snapshot_at = 0;
}

/* 重新展开搜索栏时把留在槽位里的条件重新提交回引擎，查找从头再跑一遍。
 * 附加 tag 也是条件的一部分，所以一条条都恢复，而不只是当前输入框那一条；
 * 没有文本的规则跳过：空条件在引擎里没有可做的事，还会让计数栏闪一下。 */
static void lv_find_resume(cui_logview_view *v) {
    lv_find *f = &v->find;
    bool any = false;
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) {
        lv_find_rule *r = &f->rules[i];
        if (!r->id || !r->text[0]) continue;
        cui_logview_search_rule rule = {r->id, r->text, r->sensitive, r->whole, r->regex, r->enabled};
        if (cui_logview_search_set(f->engine, &rule) == CUI_LOGVIEW_OK) any = true;
    }
    if (!any) return;
    f->edited = false;
    f->pending_history = false;
    f->pending_nav = true; f->pending_backwards = false;
}

/* 把一段选区原文收敛成"真正能命中的查询词"。
 *
 * 为什么必须收敛：选区的两个端点都落在**字节**坐标上，而行尾有一个不可见的
 * CR（零宽字素），End 键与"拖到行尾"都会把它圈进选区——于是选 `[0m` 得到
 * 四个字节 `[ 0 m \r`。搜索引擎是逐行匹配、并且在匹配前就把行尾 CR 去掉的，
 * 带着这个 CR 去查必然零结果（状态栏那句"已选择4"正是这么来的）。
 * 换行更麻烦：跨行的查询在逐行引擎里**不可能**命中。
 *
 * 所以规则是：去掉两端空白（含 \r\n）→ 只取第一行 → 再去掉行尾空白。
 * 多行选区取首行不是偷懒：逐行引擎没有"跨行匹配"这回事，把整段拼成查询词
 * 只会得到一个必然 0 结果的词；而多行选中时用户要的通常就是第一行那句话。
 * 返回写入 out 的字节数；0 表示这段选区没有可用文本。 */
static size_t lf_query_text(const char *data, size_t n, char *out, size_t cap) {
    size_t a = 0, b = n;
    while (a < b && (data[a] == ' ' || data[a] == '\t' || data[a] == '\r' || data[a] == '\n')) a++;
    while (b > a && (data[b - 1] == ' ' || data[b - 1] == '\t' || data[b - 1] == '\r' || data[b - 1] == '\n')) b--;
    for (size_t i = a; i < b; i++) if (data[i] == '\r' || data[i] == '\n') { b = i; break; }
    while (b > a && (data[b - 1] == ' ' || data[b - 1] == '\t')) b--;
    if (b <= a || b - a >= cap) return 0;
    memcpy(out, data + a, b - a); out[b - a] = 0;
    return b - a;
}

/* Ctrl+F：把当前选区异步读成查询词。
 * 不直接 memcpy 正文：正文只在磁盘上，读它必须走后台；而且选区可能含 NUL
 * 或超长（几 MB），那种情况应当"什么都不填"而不是填一段被截断的文本。 */
void lv_find_open_selection(cui_logview_view *v) {
    cui_logview_view_search_open(v, false);
    uint64_t a = v->selection < v->caret ? v->selection : v->caret;
    uint64_t b = v->selection > v->caret ? v->selection : v->caret;
    if (a == b || b - a >= CUI_LOGVIEW_SEARCH_QUERY || v->find.query_id) return;
    cui_logview_request q = {0};
    q.kind = CUI_LOGVIEW_TASK_READ; q.position = a; q.length = (size_t)(b - a);
    cui_logview_worker_submit(v->io, &q, &v->find.query_id);
    v->find.query_rule = v->find.rules[v->find.active].id;
}

/* ----------------------------------------------------------------------------
 *  结果面板的"视觉行"索引
 * --------------------------------------------------------------------------
 *  三个函数构成一个坐标系转换：
 *      lf_visual_total()     总视觉行数（= 已排版行 + 未排版命中的估算）
 *      lf_visual_position()  某个显示行在全局的第几行（滚动条位置）
 *      lf_result_seek()      全局第 N 行 → 第几条命中 + 段内第几行（反解）
 *  三个都必须处理"表还没覆盖到"的情况（表是按需增长的），所以到处都有
 *  fallback 到"未排版命中按 1 行估"的分支。
 * -------------------------------------------------------------------------*/
static void lf_extents_merge(lv_find *f, const lv_snapshot *page) {
    for (unsigned k = 0; k < page->extent_count; k++) {
        lv_result_extent entry = page->extents[k];
        /* 按 first 二分找插入点：表永远保持有序，反解才能线性扫。 */
        unsigned lo = 0, hi = f->result_extent_count;
        while (lo < hi) { unsigned mid = (lo + hi) / 2; if (f->result_extents[mid].first < entry.first) lo = mid + 1; else hi = mid; }
        if (lo < f->result_extent_count && f->result_extents[lo].first == entry.first) {
            lv_result_extent *old = &f->result_extents[lo];
            /* 同一条命中被重排过：行数取较大者（折行只会因为宽度变小而变多），
             * complete 取或（任一次排到文件末尾就算完整）。 */
            if (old->end == entry.end && old->rows > entry.rows) { entry.rows = old->rows; entry.complete |= old->complete; }
            *old = entry; continue;
        }
        if (f->result_extent_count == f->result_extent_capacity) {
            unsigned capacity = f->result_extent_capacity ? f->result_extent_capacity * 2 : 64;
            if (capacity < f->result_extent_capacity) return;   /* 溢出保护 */
            void *memory = realloc(f->result_extents, (size_t)capacity * sizeof entry);
            if (!memory) return;                                 /* 失败就少一条，不影响已显示内容 */
            f->result_extents = memory; f->result_extent_capacity = capacity;
        }
        memmove(f->result_extents + lo + 1, f->result_extents + lo,
            (f->result_extent_count - lo) * sizeof entry);
        f->result_extents[lo] = entry; f->result_extent_count++;
    }
}

/* 总视觉行数：条数 + Σ(实际行数 − 1)。用 long double 累加，
 * 因为 100 万条命中 × 每条几千行时 uint64 会溢出。 */
static uint64_t lf_visual_total(lv_find *f) {
    long double total = (long double)cui_logview_search_count(f->peek_snapshot, 0);
    for (unsigned i = 0; i < f->result_extent_count; i++) {
        lv_result_extent *e = &f->result_extents[i];
        total += (long double)e->rows - (e->next - e->first);
    }
    return total > 0 ? (uint64_t)total : 0;
}

/* 某个显示行的全局视觉行号。 */
static uint64_t lf_visual_position(lv_find *f, const lv_row *row) {
    long double position = (long double)row->result_index;
    for (unsigned i = 0; i < f->result_extent_count; i++) {
        lv_result_extent *e = &f->result_extents[i];
        if (e->first >= row->result_index) break;
        position += (long double)e->rows - (e->next - e->first);
    }
    return (uint64_t)fmaxl(0, position) + row->visual_index;
}

/* 全局第 visual 行 → 命中的哪一段。tail=true 表示直接跳到最末一条。
 * 三段扫描：未排版的命中区间（gap）→ 已排版段内部 → 尾部未覆盖区间。 */
static void lf_result_seek(lv_find *f, uint64_t visual, bool tail) {
    f->result_scroll_pending = 0;
    uint64_t ordinal = 0, at = 0, byte = 0, row = 0;
    uint64_t total = cui_logview_search_count(f->peek_snapshot, 0);
    bool found = false;
    if (!total) return;
    if (tail) {
        cui_logview_search_hit hit;
        if (!cui_logview_search_get(f->peek_snapshot, 0, total - 1, &hit)) return;
        byte = hit.line_end; found = true;
    } else for (unsigned i = 0; i < f->result_extent_count; i++) {
        lv_result_extent *e = &f->result_extents[i];
        uint64_t gap = e->first - ordinal;
        if (visual < at + gap) {
            /* 落在"还没排版"的命中区间里：每条按 1 行估，直接取对应命中的行首。 */
            ordinal += visual - at;
            cui_logview_search_hit hit;
            if (!cui_logview_search_get(f->peek_snapshot, 0, ordinal, &hit)) return;
            byte = hit.line_start; found = true; break;
        }
        at += gap;
        if (visual < at + e->rows) { byte = e->start; row = visual - at; found = true; break; }
        at += e->rows; ordinal = e->next;
    }
    if (!found) {
        if (visual >= at) ordinal += visual - at;
        if (ordinal >= total) ordinal = total - 1;
        cui_logview_search_hit hit;
        if (!cui_logview_search_get(f->peek_snapshot, 0, ordinal, &hit)) return;
        byte = hit.line_start;
    }
    /* 只有目标真的变了才请求重排，否则滚动条拖动会一直触发排版。 */
    if (f->near_byte != byte || f->result_visual_row != row || f->result_tail != tail ||
        (!tail && !f->result_visual_seek)) {
        f->near_byte = byte; f->result_visual_row = row;
        f->result_visual_seek = !tail; f->result_tail = tail;
        f->result_center = false; f->selection = false; f->rebuild = true;
    }
}

/* 提交一次结果面板排版任务。只在 UI 线程调用，且只写 job 字段，
 * 真正的读取/折行发生在排版线程。 */
static void lf_reset(cui_logview_view *v) {
    lv_find *f = &v->find;
    if (f->result_center) f->result_tail = f->result_visual_seek = false;
    if (f->result_width <= 0 || f->result_height <= 0) return;
    /* 拖选期间冻结快照：否则后台发布新结果会让选区端点指向另一段文本。 */
    if (!f->selection || !f->peek_snapshot) {
        cui_logview_search_release(f->peek_snapshot);
        f->peek_snapshot = cui_logview_search_retain(f->snapshot);
        f->peek_generation = f->snapshot_revision;
    }
    cui__lv_lock(&v->lock);
    cui_logview_search_release(v->result_source);
    v->result_source = cui_logview_search_retain(f->peek_snapshot);
    lv_job *job = &v->result_job;
    job->generation++; job->anchor = f->near_byte; job->size = v->info.size;
    /* 结果面板与正文用同一套边距，保证同一段文字在两处折行位置一致。 */
    job->width = fmaxf(8, f->result_width - v->gutter - 14);
    job->height = fmaxf(1, f->result_height - 8);
    job->font_size = v->size;
    job->center = f->result_center; job->shift = f->result_shift;
    job->tail = f->result_tail; job->visual_seek = f->result_visual_seek;
    job->visual_row = f->result_visual_row;
    v->result_pending = true; v->result_error = CUI_LOGVIEW_OK;
    job->prefetch = f->result_prefetch; f->result_prefetch = false;
    job->seeded = false; job->seed_visual = 0;
    /* 相邻滚动优化：如果旧页里已经排好了目标行前面的 2 屏，直接告诉后台
     * "从这里开始"，省掉一次"后退找行首"和一次全屏重排。前提是目标行
     * 与起点属于同一个逻辑行（否则行号会算错）。 */
    if (f->result_page && !job->center && !job->visual_seek && !job->tail &&
        f->result_page->width == job->width && f->result_page->font_size == job->font_size) {
        lv_snapshot *page = f->result_page; unsigned at = 0;
        while (at + 1 < page->count && page->rows[at + 1].start <= job->anchor) at++;
        unsigned back = 2 * (unsigned)ceilf(job->height / page->line_height) + 3;
        unsigned seed = at > back ? at - back : 0;
        if (page->rows[seed].logical_start == page->rows[at].logical_start) {
            job->seeded = true; job->start = page->rows[seed].start;
            job->seed_visual = page->rows[seed].visual_index;
        }
    }
    cui__lv_signal(&v->wake); cui__lv_unlock(&v->lock);
    f->rebuild = false; f->result_center = false; f->result_shift = 0;
    if (!cui_logview_search_count(f->peek_snapshot, 0)) { lv_snapshot_free(f->result_page); f->result_page = NULL; }
}

static void lf_result_scroll(cui_ctx *ui, cui_logview_view *v, int steps);

/* ============================================================================
 *  每帧轮询：搜索快照交换 + 结果页交换 + 编辑去抖 + 自动导航
 * ==========================================================================*/
void lv_find_poll(cui_ctx *ui, cui_logview_view *v) {
    lv_find *f = &v->find;
    bool was_running = f->state.running;
    if (v->opened) cui_logview_search_refresh(f->engine, v->info.size);
    cui_logview_search_get_state(f->engine, &f->state);
    if (f->state.running && !was_running) f->progress_since = cui_time(ui);
    /* 查询变动立即清除旧世代；帧边界一次交换正文/计数/标记所共用的快照。 */
    if (f->snapshot && !cui_logview_search_snapshot_matches(f->engine, f->snapshot)) {
        cui_logview_search_release(f->snapshot); f->snapshot = NULL; f->snapshot_revision = 0;
    }
    /* 扫描中限 10 Hz 换快照（每帧都换会让计数疯狂跳动）；完成后立即换。 */
    if (f->snapshot_revision != f->state.published_revision &&
        (cui_time(ui) >= f->snapshot_at || !f->state.running || !f->snapshot)) {
        cui_logview_search_snapshot *snap = cui_logview_search_acquire(f->engine);
        cui_logview_search_marks marks;
        cui_logview_search_snapshot_markers(snap, &marks);
        if (marks.generation == f->state.generation &&
            (!f->state.running || cui_logview_search_snapshot_replaces(f->snapshot, snap))) {
            cui_logview_search_release(f->snapshot); f->snapshot = snap; snap = NULL;
            f->snapshot_generation = marks.generation; f->snapshot_revision = marks.revision;
            f->snapshot_at = cui_time(ui) + .1;
        }
        cui_logview_search_release(snap);
    }
    /* Ctrl+F 的选区读取结果：只在"规则没被换掉、内容不含 NUL、长度合法"时填入。
     * 原文不直接当查询词：先收敛掉行尾不可见的 CR/LF 与两端空白（见 lf_query_text），
     * 否则"选到行尾"这种最常见的用法会查不到任何东西。 */
    cui_logview_result result = {0};
    if (f->query_id && cui_logview_worker_take(v->io, f->query_id, &result) == CUI_LOGVIEW_OK) {
        f->query_id = 0;
        if (f->query_rule == f->rules[f->active].id && result.progress.status == CUI_LOGVIEW_OK &&
            result.data_size < CUI_LOGVIEW_SEARCH_QUERY && !memchr(result.data, 0, result.data_size)) {
            lv_find_rule *r = &f->rules[f->active];
            if (lf_query_text(result.data, result.data_size, r->text, sizeof r->text)) {
                /* 选区当查询词时默认按字面量、区分大小写：用户选的是原文，
                 * 期望"找同样的这段字"，不是"按正则解释它"。 */
                r->regex = false; r->enabled = true; lf_submit(v, true); f->focus = true;
            }
        }
        cui_logview_result_dispose(&result);
    }
    /* ---- 结果页交付 ---- */
    cui__lv_lock(&v->lock);
    lv_snapshot *ready = v->result_ready; v->result_ready = NULL;
    bool busy = v->result_pending || v->result_busy;
    cui_logview_status result_error = v->result_error;
    uint64_t result_generation = v->result_job.generation;
    cui_logview_search_snapshot *ready_source =
        ready && ready->generation == result_generation ? cui_logview_search_retain(v->result_source) : NULL;
    cui__lv_unlock(&v->lock);
    if (ready) {
        lv_snapshot_free(f->result_staged);
        cui_logview_search_release(f->result_staged_source);
        f->result_staged = ready; f->result_staged_source = ready_source;
        ready = NULL; ready_source = NULL;
    }
    /* staged：样式还没补齐的结果页。补齐后才允许替换可见页，
     * 否则会出现"半屏有颜色"的闪烁。 */
    if (f->result_staged) {
        if (f->result_staged->generation != result_generation || (f->selection && f->result_staged->prefetch)) {
            lv_snapshot_free(f->result_staged); f->result_staged = NULL;
            cui_logview_search_release(f->result_staged_source); f->result_staged_source = NULL;
        } else {
            lv_snapshot *stage = f->result_staged; unsigned saved_top = stage->top;
            /* 预取页交付：按旧页锚点重定位 top，防止视口回跳。 */
            if (stage->prefetch && f->result_page) {
                uint64_t anchor = f->result_page->rows[f->result_page->top].start;
                for (unsigned i = 0; i < stage->count; i++) if (stage->rows[i].start == anchor) { stage->top = i; break; }
            }
            /* 应用滚动累积量：滚轮滚过缓存边缘时行数记在 result_scroll_pending，
             * 新页一到就一次性滚过去。 */
            int top = (int)stage->top + f->result_scroll_pending;
            unsigned visible = (unsigned)fmaxf(1, floorf((f->result_height - 8) / stage->line_height));
            int max = stage->count > visible ? (int)(stage->count - visible) : 0;
            if (top < 0) top = 0;
            if (top > max && f->result_scroll_pending) top = max;
            stage->top = (unsigned)top;
            if (lv_result_styles_prepare(ui, v, stage, false)) {
                ready = stage; ready_source = f->result_staged_source;
                f->result_staged = NULL; f->result_staged_source = NULL;
                f->result_scroll_pending = 0;
            } else { stage->top = saved_top; busy = true; cui_request_wakeup(ui, .005f); }
        }
    }
    if (ready) {
        if (ready->generation == result_generation) {
            lv_snapshot *old = f->result_page;
            /* 样式快照复用：同一原文行在新旧页里都有的话，把旧引用搬过去，
             * 省掉一次同步获取（结果面板滚动时命中率很高）。 */
            if (old) {
                unsigned k = 0;
                for (unsigned i = 0; i < ready->count; i++) {
                    while (k < old->count && old->rows[k].start < ready->rows[i].start) k++;
                    if (!ready->rows[i].styles && k < old->count &&
                        old->rows[k].start == ready->rows[i].start && old->rows[k].end == ready->rows[i].end &&
                        f->result_page_source == ready_source) {
                        ready->rows[i].styles = old->rows[k].styles; old->rows[k].styles = NULL;
                    }
                }
            }
            lv_snapshot_free(old);
            f->result_page = ready;
            cui_logview_search_release(f->result_page_source);
            f->result_page_source = ready_source; ready_source = NULL;
            /* 筛选条件变了（peek_generation 变）就整表作废，否则继续累加。 */
            if (f->result_extent_revision != f->peek_generation) {
                f->result_extent_count = 0; f->result_extent_revision = f->peek_generation;
            }
            lf_extents_merge(f, ready);
        } else lv_snapshot_free(ready);
    }
    cui_logview_search_release(ready_source);
    /* 关闭 Peek：把所有结果相关资源一次清空，包括在途任务（用世代 +1 让它作废）。 */
    if (!f->peek && (v->result_source || f->result_page || f->peek_snapshot || f->result_staged)) {
        lv_snapshot_free(f->result_staged); f->result_staged = NULL;
        cui_logview_search_release(f->result_staged_source); f->result_staged_source = NULL;
        cui__lv_lock(&v->lock);
        v->result_job.generation++; v->result_pending = false;
        cui_logview_search_release(v->result_source); v->result_source = NULL;
        lv_snapshot_free(v->result_ready); v->result_ready = NULL;
        cui__lv_unlock(&v->lock);
        lv_snapshot_free(f->result_page); f->result_page = NULL;
        cui_logview_search_release(f->peek_snapshot); f->peek_snapshot = NULL;
        cui_logview_search_release(f->result_page_source); f->result_page_source = NULL;
        f->rebuild = f->selection = f->dragging = false;
        f->peek_generation = 0; f->result_scroll_pending = 0; f->result_direction = 0;
    }
    if (f->peek) {
        if (!busy && f->result_scroll_pending) {
            int steps = f->result_scroll_pending; f->result_scroll_pending = 0;
            lf_result_scroll(ui, v, steps);
        }
        lv_snapshot *page = f->result_page;
        /* 预取判定：向上看"上面还有没有内容"，向下看"下面还剩不到 2 屏"。 */
        if (!busy && !f->rebuild && !f->selection && page && !f->result_center) {
            unsigned screen = (unsigned)fmaxf(1, ceilf(f->result_height / page->line_height));
            bool earlier = page->rows[0].result_index > 0 || page->rows[0].visual_index > 0;
            bool prefetch = f->result_direction < 0 ? earlier && page->top < screen
                                                     : !page->eof && page->count - page->top < screen * 2;
            if (prefetch) { f->near_byte = page->rows[page->top].start; f->result_prefetch = true; f->rebuild = true; }
        }
        /* 滚动条拖动期间保留在途任务，只合并最新目标；否则每帧取消会让排版饿死。 */
        if ((f->rebuild && (!busy || !f->result_bar_drag)) ||
            (!f->selection && !f->dragging && f->peek_generation != f->snapshot_revision)) lf_reset(v);
        if (busy) cui_request_wakeup(ui, .005f);
        if (result_error != CUI_LOGVIEW_OK && result_error != CUI_LOGVIEW_CANCELLED) {
            uint64_t bit = UINT64_C(1) << (unsigned)result_error;
            if (!(f->preview_errors & bit)) { cui_toast(ui, "结果读取或排版失败", .tone = CUI_TONE_DANGER); f->preview_errors |= bit; }
        }
    }
    /* 编辑去抖 180 ms：打字时不每键都全文重扫（大文件会卡），
     * 又不能让用户觉得"要等很久"，180 ms 大约是两个按键间隔的两倍。 */
    if (f->edited && cui_time(ui) - f->changed_at >= .18) lf_submit(v, false);
    cui_logview_search_get_state(f->engine, &f->state);
    /* 同一查询的异常只通知一次，避免每帧重复入队 toast。 */
    if (f->state.error[0] && (f->error_generation != f->state.generation ||
        f->error_rule != f->state.error_rule || strcmp(f->error_text, f->state.error))) {
        char detail[224];
        snprintf(detail, sizeof detail, "R%u: %s", f->state.error_rule, f->state.error);
        cui_toast(ui, "搜索异常", .description = detail, .tone = CUI_TONE_DANGER);
        f->error_generation = f->state.generation; f->error_rule = f->state.error_rule;
        strcpy(f->error_text, f->state.error);
    }
    /* 自动跳转：等本轮扫描发布完成（同世代）再跳，否则会跳到上一轮的命中上。
     * 历史已经在上面的 lf_submit(remember=true) 里记过了，这里的导航只是补一次
     * "提到表头"（幂等，已在表头就不动 revision）。手动输入那次提交没确认，
     * 靠 history_suppress 挡住自动导航顺手记历史。 */
    if (f->pending_nav && !f->edited && !f->state.running &&
        f->state.published_generation == f->state.generation) {
        f->pending_nav = false; f->history_suppress = !f->pending_history;
        cui_logview_view_search_next(v, f->filter, f->pending_backwards);
        f->history_suppress = false;
        f->pending_history = false;
    }
    if (f->edited || f->state.running || f->query_id) cui_request_wakeup(ui, .05f);
}

/* ============================================================================
 *  正文里的命中高亮
 * ==========================================================================*/

/* 字节端点映射到已排版字素的 X，匹配跨软换行时每个显示行都绘制。 */
static float lf_x(const lv_row *row, uint64_t at) {
    for (unsigned i = 0; i < row->count; i++) if (at <= row->cells[i].start) return row->cells[i].x;
    return row->count ? row->cells[row->count - 1].x + row->cells[row->count - 1].width : 0;
}

/* 命中色：自动同词最低调，当前导航到的那条用 current_search，其余用 search。 */
static cui_color lf_hit_color(cui_logview_view *v, const cui_logview_search_hit *h, bool automatic) {
    if (automatic) return lv_occurrence_color(&v->appearance.theme);
    return (h->start == v->selection && h->end == v->caret) ? v->appearance.theme.current_search
                                                           : v->appearance.theme.search;
}

/* 把命中色按 3:1 压进底下的颜色。
 * 用在这里的唯一场景是"命中落在选区里"：纯命中色会抹掉"这段被选中"，
 * 纯选区色会抹掉"这里有命中"，两个信息都得留下，所以只能混。 */
static cui_color lf_over(cui_color mark, cui_color base) {
    return (cui_color){
        (uint8_t)((mark.r * 3 + base.r + 2) / 4),
        (uint8_t)((mark.g * 3 + base.g + 2) / 4),
        (uint8_t)((mark.b * 3 + base.b + 2) / 4), 255};
}

/* 遍历"某条规则落在本显示行上的命中"。
 * 分成两处绘制（选区之下、选区之上各一遍），共用这一个遍历器，
 * 免得两处各写一份 rank/get 循环后悄悄走样。 */
typedef struct {
    cui_logview_search_snapshot *snapshot;
    uint32_t id;
    uint64_t ordinal;
} lf_scan;

static void lf_scan_begin(lf_scan *it, cui_logview_view *v, const lv_row *row, unsigned r) {
    bool automatic = r == 0;
    it->snapshot = automatic ? v->occurrence.snapshot : v->find.snapshot;
    it->id = automatic ? 1 : v->find.rules[r - 1].id;
    it->ordinal = cui_logview_search_rank(it->snapshot, it->id, row->start);
    if (it->ordinal) it->ordinal--;          /* 起于上一显示行、延续到本行的匹配 */
}

static bool lf_scan_next(lf_scan *it, const lv_row *row, cui_logview_search_hit *h) {
    while (cui_logview_search_get(it->snapshot, it->id, it->ordinal++, h) && h->start <= row->end)
        if (!(h->end < row->start || (h->end == row->start && h->start != h->end))) return true;
    return false;
}

/* ----------------------------------------------------------------------------
 *  绘制一行的所有命中覆盖
 * --------------------------------------------------------------------------
 *  三个要点：
 *    1) 遍历"每条规则"，而不是遍历"合并结果"：这样能按规则上不同颜色，
 *       也能让"当前导航到的命中"单独用 current_search 色；
 *    2) 每条规则从 rank(row->start)-1 开始扫，而不是从 rank 开始：一个匹配
 *       可能**起于上一显示行**而延续到本行，从 rank 开始会漏掉它；
 *    3) 顺带把覆盖类型写进 paint_overlays[]，供 lv_text_style_paint 修正前景
 *       对比度（黄底黑字 vs 深底白字）。自动同词高亮用类型 4，且优先级最低。
 * -------------------------------------------------------------------------*/
void lv_find_highlights(cui_ctx *ui, cui_logview_view *v, const lv_row *row, float x, float y, float height) {
    lv_find *f = &v->find;
    /* 覆盖标记缓冲跟着"最长显示行"增长，之后复用，不每行分配。 */
    if (v->appearance.paint_capacity < row->count) {
        void *memory = realloc(v->appearance.paint_overlays, row->count);
        if (memory) { v->appearance.paint_overlays = memory; v->appearance.paint_capacity = row->count; }
    }
    bool mark = v->appearance.paint_capacity >= row->count;
    if (mark && row->count) memset(v->appearance.paint_overlays, 0, row->count);
    for (unsigned r = 0; r <= CUI_LOGVIEW_SEARCH_RULES; r++) {
        bool automatic = r == 0;
        if (automatic ? !v->occurrence.snapshot : !f->rules[r - 1].id) continue;
        lf_scan it;
        lf_scan_begin(&it, v, row, r);
        cui_logview_search_hit h;
        while (lf_scan_next(&it, row, &h)) {
            float a = lf_x(row, h.start), b = lf_x(row, h.end);
            cui_draw_rect(ui, (cui_rect){x + a, y, fmaxf(2, b - a), height}, CUI_CORNERS(0),
                          lf_hit_color(v, &h, automatic));
            /* 悬停的那一条加 1 像素下划线（VS Code 的蓝线），提示"点它能跳" */
            if (!automatic && f->hovered && (cui_key_mods(ui) & CUI_MOD_CTRL) &&
                h.rule_id == f->hover_hit.rule_id && h.start == f->hover_hit.start && h.end == f->hover_hit.end)
                cui_draw_rect(ui, (cui_rect){x + a, y + height - 2 / cui_dpi_scale(ui),
                    fmaxf(2, b - a), 1 / cui_dpi_scale(ui)}, CUI_CORNERS(0), CUI_RGB(0x3794ff));
            if (mark) {
                /* 二分找到第一个落在 [a, a+width) 内的字素，然后线性标记。
                 * 覆盖范围用字素 x 判断而不是字节范围，因为软换行后同一字节
                 * 区间在不同显示行上的 x 是重新算过的。 */
                unsigned low = 0, high = row->count;
                while (low < high) { unsigned mid = low + (high - low) / 2; if (row->cells[mid].x < a) low = mid + 1; else high = mid; }
                for (unsigned k = low; k < row->count && row->cells[k].x < a + fmaxf(2, b - a); k++)
                    v->appearance.paint_overlays[k] = automatic ? 4
                        : (h.start == v->selection && h.end == v->caret) ? 2 : 1;
            }
        }
    }
}

/* 选区之上的那一层：把"落在选区里的命中"重新描一遍。
 *
 * 为什么要有这一层：选区整行覆盖，命中色画在它下面就被完全盖掉了，
 * 于是"选中一段文字"看起来就像把这段的查找结果删掉了（用户报的就是这个）。
 * 这里只重描与选区相交的那一段，颜色是命中色压在选区色上（lf_over），
 * 选区之外的部分保持原样，所以"选区 + 命中"两个信息同时成立。
 * 同词高亮也走这条路：它的颜色同样会被选区吃掉。 */
void lv_find_selection_marks(cui_ctx *ui, cui_logview_view *v, const lv_row *row,
                             float x, float y, float height, uint64_t sa, uint64_t sb) {
    if (sa >= sb || !row->count) return;
    lv_find *f = &v->find;
    for (unsigned r = 0; r <= CUI_LOGVIEW_SEARCH_RULES; r++) {
        bool automatic = r == 0;
        if (automatic ? !v->occurrence.snapshot : !f->rules[r - 1].id) continue;
        lf_scan it;
        lf_scan_begin(&it, v, row, r);
        cui_logview_search_hit h;
        while (lf_scan_next(&it, row, &h)) {
            if (h.end <= sa || h.start >= sb) continue;
            float a = lf_x(row, h.start > sa ? h.start : sa);
            float b = lf_x(row, h.end < sb ? h.end : sb);
            cui_draw_rect(ui, (cui_rect){x + a, y, fmaxf(2, b - a), height}, CUI_CORNERS(0),
                          lf_over(lf_hit_color(v, &h, automatic), v->appearance.theme.selection));
        }
    }
}

/* ============================================================================
 *  搜索栏的小部件
 * ==========================================================================*/

/* ----------------------------------------------------------------------------
 *  Codicon 开关按钮
 * --------------------------------------------------------------------------
 *  为什么不用 cui_icon_button：那一个按宿主主题渲染，而搜索栏是"叠加在日志
 *  上的局部面板"，配色必须跟搜索栏自己的深/浅配色走，否则会出现"面板是深色、
 *  按钮是浅色"的割裂。所以这里手工建节点，但保留 CUI 的交互语义
 *  （CUI_IF_FOCUSABLE → Tab 可达、Enter/Space 可点、悬停提示）。
 * -------------------------------------------------------------------------*/
static bool lf_icon(cui_ctx *ui, lv_find *find, const char *id_text, const char *glyph,
    const char *tip, bool selected) {
    (void)find;
    cui_id id = cui_make_id(ui, id_text);
    cui_interact hit = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    int index = cui__node_new(ui, id);
    cui_node *node = &ui->nodes[index];
    bool disabled = cui_is_disabled(ui);
    node->opacity = disabled ? .4f : 1;
    node->w = node->h = CUI_PX(22); node->dir = CUI_ROW;
    node->align = CUI_ALIGN_CENTER; node->justify = CUI_JUSTIFY_CENTER;
    node->radius = CUI_CORNERS(2);
    /* 选中态用"蓝底"，悬停态用"浅灰底"，都只在搜索栏自己的配色里取。 */
    node->bg = selected ? lf_color(ui, 0x264f78, 0xcce8ff)
                        : hit.hovered ? lf_color(ui, 0x30363d, 0xe4e8ec) : (cui_color){0};
    if (selected || hit.focus_visible) { node->border = 1; node->border_color = lf_color(ui, 0x007acc, 0x007acc); }
    cui__mark_interactive(ui, index, CUI_IF_FOCUSABLE); cui__open(ui, index);
    /* 图标字体按 16pt 设计框画；CUI 内置的 codicon 就是 16px 网格。 */
    cui_text(ui, glyph, .font = CUI_FONT_ICONS, .size = 16.0f, .color = lf_color(ui, 0xc5c5c5, 0x424242));
    /* 取消默认 1.3 倍行高，让图标在 22×22 的方框里真正居中。 */
    ui->nodes[ui->last_node].line_height = 1.0f;
    cui__close(ui); ui->last_id = id; ui->last_node = index;
    if (hit.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui_tooltip(ui, tip);
    return hit.clicked && !disabled;
}

/* 文件遍历进度覆盖在输入框内：2 物理像素高，与底边内沿留 1 物理像素。
 * 延迟 150 ms 才显示：短追加通常瞬间结束，每批都闪一下灰条反而更吵。 */
static void lf_progress_paint(cui_ctx *ui, cui_node *node, void *data) {
    lv_find *f = data;
    if (!f->state.running || cui_time(ui) - f->progress_since < .15 ||
        !f->state.work_total || !f->state.work_completed) return;
    double fraction = fmin(1.0, (double)f->state.work_completed / (double)f->state.work_total);
    float dpi = cui_dpi_scale(ui), pixel = 1.0f / dpi;
    float left = ceilf((node->rect.x + node->border) * dpi) + 2;
    float right = floorf((node->rect.x + node->rect.w - node->border) * dpi) - 2;
    float bottom = floorf((node->rect.y + node->rect.h - node->border) * dpi);
    float length = floorf((right - left) * (float)fraction);
    if (length <= 0 || node->rect.h < node->border * 2 + 3 * pixel) return;
    cui_draw_rect(ui, (cui_rect){left * pixel, (bottom - 3) * pixel, length * pixel, 2 * pixel},
        CUI_CORNERS(0), CUI_RGB(0x888888));
}

/* 每条条件独立显示"当前选区是它的第几条"，不把合并索引的序号误用到单规则。 */
static uint64_t lf_current(cui_logview_view *v, uint32_t id) {
    lv_find *f = &v->find;
    if (!f->snapshot) return 0;
    uint64_t start = v->selection < v->caret ? v->selection : v->caret;
    uint64_t end = v->selection > v->caret ? v->selection : v->caret;
    uint64_t rank = cui_logview_search_rank(f->snapshot, id, start);
    cui_logview_search_hit hit;
    return cui_logview_search_get(f->snapshot, id, rank, &hit) && hit.start == start && hit.end == end ? rank + 1 : 0;
}

/* 计数与正文、标记来自同一不可变快照，不再另取更靠前的 live_counts
 * （那会让"12/345"里的 345 与实际可跳转的条数不一致）。 */
static void lf_counts(cui_ctx *ui, lv_find *f) {
    (void)ui;
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
        f->counts[i] = f->rules[i].id ? cui_logview_search_count(f->snapshot, f->rules[i].id) : 0;
}

/* 历史条目是否已经是某个"附加条件"（tag）。返回槽位，-1 表示不是。
 * 排除 active 槽：主输入框里的条件不算 tag，否则勾选它会把输入框自己删掉。 */
static int lf_tag_slot(lv_find *f, const lv_find_rule *rule) {
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++)
        if (i != f->active && f->rules[i].id && lf_equal(&f->rules[i], rule)) return (int)i;
    return -1;
}

/* 双击/回车历史条目：把它填回主输入框（而不是新增一条 tag）。 */
static void lf_history_apply(cui_logview_view *v, unsigned index) {
    lv_find *f = &v->find;
    cui_logview_history *h = lf_hist(f);
    if (!h || index >= h->count) return;
    f->query_rule = 0;   /* 不让尚未完成的 Ctrl+F 选区读取覆盖已选历史 */
    int duplicate = lf_tag_slot(f, &h->items[index]);
    if (duplicate >= 0) cui_logview_view_search_remove(v, f->rules[duplicate].id);
    uint32_t id = f->rules[f->active].id;
    f->rules[f->active] = h->items[index];
    f->rules[f->active].id = id ? id : lf_new_id(f);   /* 保留原槽位 id，索引不重建 */
    f->rules[f->active].enabled = true;
    f->filter = 0; lf_submit(v, true); f->focus = true;
}

/* 勾选/取消历史条目 = 增加/删除一条附加条件。 */
static void lf_history_toggle(cui_ctx *ui, cui_logview_view *v, unsigned index) {
    lv_find *f = &v->find;
    cui_logview_history *h = lf_hist(f);
    if (!h || index >= h->count) return;
    lv_find_rule rule = h->items[index];
    int slot = lf_tag_slot(f, &rule);
    if (slot >= 0) { cui_logview_view_search_remove(v, f->rules[slot].id); f->history_sort_pending = true; return; }
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) if (!f->rules[i].id) { slot = (int)i; break; }
    if (slot < 0) {
        char text[96];
        snprintf(text, sizeof text, u8"最多同时使用%d条搜索条件", CUI_LOGVIEW_SEARCH_RULES);
        cui_toast(ui, text, .tone = CUI_TONE_WARNING);
        return;
    }
    if (f->edited) lf_submit(v, false);
    /* 勾选的正是当前输入框里的条件：把它"转换"成 tag（换槽位、换新 id），
     * 避免同一条件在输入框和 tags 里各出现一次而重复计数。 */
    if (lf_equal(&f->rules[f->active], &rule)) {
        f->tags_reveal_id = f->rules[f->active].id;
        f->active = (unsigned)slot;
        memset(&f->rules[slot], 0, sizeof f->rules[slot]);
        f->rules[slot].id = lf_new_id(f);
        f->rules[slot].enabled = true; f->focus = true;
    } else {
        cui_logview_search_rule search = {lf_new_id(f), rule.text, rule.sensitive, rule.whole, rule.regex, true};
        cui_logview_view_search_set(v, &search);
    }
    f->filter = 0;
    h->items[index].chosen_order = ++f->history_choice_clock;
    f->history_sort_pending = true;
}

/* 关闭弹层才稳定排序：选中项在前，最近选择在前，其他项维持原顺序。
 * 为什么用插入排序而不是 qsort：插入排序是稳定的，而"其他项维持原顺序"
 * 正是稳定性的要求；历史最多 100 条，O(n²) 无感。 */
static void lf_history_sort(lv_find *f) {
    if (!f->history_sort_pending) return;
    cui_logview_history *h = lf_hist(f);
    if (!h) return;
    for (unsigned i = 1; i < h->count; i++) {
        lv_find_rule item = h->items[i];
        bool selected = lf_tag_slot(f, &item) >= 0;
        unsigned j = i;
        while (j) {
            bool previous = lf_tag_slot(f, &h->items[j - 1]) >= 0;
            if (!selected || (previous && item.chosen_order <= h->items[j - 1].chosen_order)) break;
            h->items[j] = h->items[j - 1]; j--;
        }
        h->items[j] = item;
    }
    f->history_sort_pending = false; f->history_cursor = 0;
    f->history_last = -1; f->history_reveal = true;
}

/* Codicon 按 16px 绘制，仅裁出中央 8×16：不把窄箭头拉伸到整个点击区。 */
static void lf_history_arrow(cui_ctx *ui, cui_node *node, void *data) {
    (void)data;
    float x = node->rect.x + (node->rect.w - 16) / 2, y = node->rect.y + (node->rect.h - 16) / 2;
    cui_color c = lf_color(ui, 0xcccccc, 0x555555);
    cui_push_clip(ui, (cui_rect){x + 4, y, 8, 16});
    cui_draw_text(ui, CUI_FONT_ICONS, 16, (cui_vec2){x, y}, c, LV_ICON_CHEVRON, -1);
    cui_pop_clip(ui);
}

/* tags 条的滚轮接管：用独立 id 登记，避免覆盖 CUI 真实滚动范围。
 * （滚动条本身是 .scroll_x=true 的普通滚动域，我们只是在它上面多盖一层
 *   只接收滚轮的命中区域。） */
static void lf_tags_wheel(cui_ctx *ui, cui_node *node, void *data) {
    (void)data;
    cui__paint_wheel_hit(ui, LV_TAGS_WHEEL(node->id), node->rect);
}

/* 与边框同色的竖向虚线，按物理像素对齐，3px 实线 / 2px 空隙。
 * 用虚线而不是实线：实线会让"输入框"看起来被切成两个框。 */
static void lf_divider_paint(cui_ctx *ui, cui_node *node, void *data) {
    cui_color color = *(cui_color *)data;
    float dpi = cui_dpi_scale(ui);
    float x = roundf(node->rect.x * dpi), top = roundf(node->rect.y * dpi);
    float bottom = roundf((node->rect.y + node->rect.h) * dpi) - ceilf(dpi) - 1;
    top += ceilf(dpi) + 1;   /* 避开上下边框，并额外保留 1 物理像素空白 */
    for (float y = top; y < bottom; y += 5)
        cui_draw_rect(ui, (cui_rect){x / dpi, y / dpi, 1 / dpi, fminf(3, bottom - y) / dpi}, CUI_CORNERS(0), color);
}

/* ----------------------------------------------------------------------------
 *  历史下拉
 * --------------------------------------------------------------------------
 *  行为和 Gallery 的多选一致：独立勾选框 + 点击行填入 + 双击?? 这里双击就是
 *  "填入并关闭"（350 ms 内再次点击同一行）。列表项右侧用小图标显示三个匹配
 *  选项，让用户一眼看出这条历史是"区分大小写 + 全词 + 非正则"。
 * -------------------------------------------------------------------------*/
static void lf_history_popup(cui_ctx *ui, cui_logview_view *v, cui_id pid, cui_id anchor, float width) {
    lv_find *f = &v->find;
    int toggle = -1, replace = -1;
    cui_popup *popup = cui__popup_get(ui, pid, false);
    if (popup) popup->z = 1600;   /* 高于搜索栏(1500)与结果层(1250) */
    if (!popup || !popup->open) lf_history_sort(f);
    if (!cui__popup_begin(ui, pid, anchor, CUI_PLACE_BOTTOM_START, width, 6, 0, false)) {
        lf_history_sort(f); return;
    }
    /* 下拉面板的圆角跟查找栏主体保持一致（都是 4 点小圆角）。
     * popup 默认套的是主题的 radius_panel（14），那么大的圆角挂在只有
     * 一个输入框这么宽的下拉上显得很"气泡"，和输入框自己的 4 点圆角、
     * 4 点的外层容器放在一起也不搭。begin 之后根节点就是 ui->last_node
     * （begin 内部没有再建节点），直接改它的圆角即可。 */
    ui->nodes[ui->last_node].radius = CUI_CORNERS(LV_FIND_RADIUS);
    cui_logview_history *h = lf_hist(f);
    unsigned history_count = h ? h->count : 0;
    if (!history_count) cui_text(ui, "跳转到搜索结果后记录历史", .size = 12);
    cui_scroll(ui, .id = "history-list",
        .height = CUI_PX(fminf(280, history_count * 28.0f)), .width = CUI_FILL) {
        for (unsigned i = 0; i < history_count; i++) {
            lv_find_rule *entry = &h->items[i];
            cui_push_id_int(ui, (int)i);
            cui_row(ui, .width = CUI_FILL, .height = CUI_PX(28), .align = CUI_ALIGN_CENTER, .gap = 8,
                .pad_left = 6, .pad_right = 6, .radius = 6,
                .bg = i == f->history_cursor ? CUI_C(ui, ACTIVE) : (cui_color){0}) {
                bool selected = lf_tag_slot(f, entry) >= 0;
                if (cui_checkbox(ui, "##select", &selected)) toggle = (int)i;
                /* 行本体是一个可聚焦的手工节点：点了就把这条填进输入框。
                 * 不能用 cui_button，因为整行需要"文字靠左 + 图标靠右"。 */
                cui_id id = cui_make_id(ui, "entry");
                cui_interact hit = cui__interact(ui, id, CUI_IF_FOCUSABLE);
                int n = cui__node_new(ui, id);
                ui->nodes[n].w = CUI_FILL; ui->nodes[n].h = CUI_PX(26);
                ui->nodes[n].justify = CUI_JUSTIFY_CENTER;
                cui__mark_interactive(ui, n, CUI_IF_FOCUSABLE); cui__open(ui, n);
                cui_text(ui, entry->text, .width = CUI_FILL, .nowrap = true, .size = 12);
                cui__close(ui);
                if (hit.clicked) {
                    if (f->history_last == (int)i && cui_time(ui) - f->history_click_at < .35) replace = (int)i;
                    f->history_last = (int)i; f->history_click_at = cui_time(ui); f->history_cursor = i;
                }
                if (entry->sensitive) cui_text(ui, LV_ICON_CASE, .font = CUI_FONT_ICONS, .size = 16, .nowrap = true);
                if (entry->whole) cui_text(ui, LV_ICON_WORD, .font = CUI_FONT_ICONS, .size = 16, .nowrap = true);
                if (entry->regex) cui_text(ui, LV_ICON_REGEX, .font = CUI_FONT_ICONS, .size = 16, .nowrap = true);
            }
            cui_pop_id(ui);
        }
    }
    if (f->history_reveal) { cui_scroll_to(ui, "history-list", f->history_cursor * 28.0f); f->history_reveal = false; }
    cui__popup_end(ui);
    if (toggle >= 0) lf_history_toggle(ui, v, (unsigned)toggle);
    if (replace >= 0) { lf_history_apply(v, (unsigned)replace); cui__popup_set(ui, pid, false); }
    if (!popup->open) lf_history_sort(f);
}

/* ============================================================================
 *  搜索栏绘制
 * ==========================================================================*/
void lv_find_draw(cui_ctx *ui, cui_logview_view *v, cui_id canvas_id) {
    lv_find *f = &v->find;
    if (!f->open || v->rect.w < 20) return;
    cui_push_id_int(ui, (int)canvas_id); cui_push_id(ui, "logview-find");
    cui_id fid = cui_make_id(ui, "floating");
    /* z 取页面带里最高的那一档，不是更大的裸数字：搜索栏要盖住正文，但必须被
     * 抽屉/对话框连同遮罩一起盖住，否则它会浮在抽屉标题上，而且它那块鼠标也
     * 不会落到遮罩上——"点抽屉外面关闭"会跟着失效。 */
    int root = cui__float_begin(ui, fid, CUI__Z_FIND, 0, CUI__PLACE_POINT, 0);
    cui_vec2 mouse = cui_mouse_pos(ui);
    unsigned total_rows = 1;
    float available = fmaxf(1, v->rect.w - 14);
    lf_counts(ui, f);
    /* 计数文本宽度决定面板宽度：预先量一次，避免面板宽度在 9/10/100 之间跳动。 */
    char count[64];
    snprintf(count, sizeof count, "%llu/%llu",
        (unsigned long long)lf_current(v, 0), (unsigned long long)cui_logview_search_count(f->snapshot, 0));
    float count_width = fmaxf(84, ceilf(cui_measure_text(ui, CUI_FONT_BODY, cui__fs(ui, 12), count, -1).width));
    float w = fminf(560 + count_width - 84, available);
    cui_rect previous = cui_get_rect(ui, fid);
    float panel_height = fminf(v->rect.h, fmaxf(8 + total_rows * 29.0f, previous.h));
    float px = f->panel_moved ? f->panel_x : available - w;
    float py = f->panel_moved ? f->panel_y : 0;
    /* 仅空白处按下才启动拖动；输入框、开关按钮、结果区保留各自的鼠标行为。 */
    if (ui->hot == fid && cui_mouse_clicked(ui, CUI_MOUSE_LEFT)) {
        f->panel_drag = f->panel_moved = true;
        f->grab_x = mouse.x - previous.x; f->grab_y = mouse.y - previous.y;
        ui->active = fid;   /* 声明"本帧开始由我拖动"，公开 API 没有等价物 */
    }
    if (!cui_mouse_down(ui, CUI_MOUSE_LEFT)) f->panel_drag = false;
    if (f->panel_drag) {
        px = mouse.x - v->rect.x - f->grab_x;
        py = mouse.y - v->rect.y - f->grab_y;
    }
    /* 约束在正文矩形内：面板不能被拖到日志画布之外，否则用户会"找不到它"。 */
    px = fmaxf(0, fminf(px, available - w));
    py = fmaxf(0, fminf(py, v->rect.h - panel_height));
    f->panel_x = px; f->panel_y = py;
    float x = v->rect.x + px;
    cui_node *node = &ui->nodes[root];
    node->fpos = true; node->fx = x; node->fy = v->rect.y + py;
    node->w = CUI_PX(w); node->h = CUI_FIT; node->dir = CUI_COLUMN;
    node->bg = lf_color(ui, 0x181d22, 0xf3f3f3);
    node->radius = CUI_CORNERS(LV_FIND_RADIUS);
    /* 浮在正文上方的查找栏给一层投影（与弹出面板同档 theme 阴影），
     * 让面板和底下的日志正文拉开层次；暗色主题下同时带上顶部高光。 */
    node->elevation = CUI_ELEVATION_FLOATING;
    node->elevation_alpha = 1.0f;
    node->flags |= CUI_NF_HIT_OPAQUE | CUI_NF_CLIP;
    node->max_h = fmaxf(1, v->rect.h - py);
    cui__mark_interactive(ui, root, 0);
    node->pad[0] = node->pad[1] = node->pad[2] = node->pad[3] = 4;
    node->gap = 3;
    bool shift = (cui_key_mods(ui) & CUI_MOD_SHIFT) != 0;
    cui_id pid = cui_make_id(ui, "history-popup"), history_anchor = 0;
    cui_id input_id = 0; uint32_t remove = 0;
    /* 关栏（点 ×，或第二次 Esc）要等这一帧画完再处理：本帧的节点还指着输入框
     * 缓冲，半途改状态会让还没提交的绘制读到不一致的内容。 */
    bool close_bar = false;
    if (!f->rules[f->active].id) {
        f->rules[f->active].id = lf_new_id(f);
        f->rules[f->active].enabled = true;
    }
    {
        unsigned i = f->active;
        lv_find_rule *r = &f->rules[i];
        bool changed = false;
        cui_push_id_int(ui, (int)r->id);
        cui_id query = cui_make_id(ui, "query");
        if (f->active == i) {
            input_id = query;
            /* 打开搜索栏时把焦点给输入框并全选旧查询。
             * 这两行是**故意**用内部字段：cui__text_field 建的不是
             * component_input 组件，cui_request_component_focus 对它无效，
             * 而"全选"根本没有公开入口。 */
            if (f->focus) { ui->focus_next_request = query; ui->tf_select_all = query; f->focus = false; }
        }
        cui_row(ui, .width = CUI_FILL, .height = CUI_PX(26), .gap = 3, .align = CUI_ALIGN_CENTER) {
            /* 一个 2px 圆角边框包住"tags + 分隔线 + 输入框 + 三个开关"，
             * 输入框本身用无边框模式内嵌，看起来是一个整体控件。 */
            cui_row(ui, .id = "field", .width = CUI_FILL, .height = CUI_PX(26), .gap = 0,
                .pad_left = 2, .pad_right = 2, .align = CUI_ALIGN_CENTER, .radius = 2, .border = 1,
                .bg = lf_color(ui, 0x10151b, 0xffffff),
                .border_color = cui_focused_id(ui) == query ? lf_color(ui, 0x007acc, 0x007acc)
                                                            : lf_color(ui, 0x3c4148, 0xb9bec4)) {
                cui_color field_border = ui->nodes[ui->last_node].border_color;
                /* 扫描进度条在子控件之后绘制（CUI_NF_PAINT_AFTER），
                 * 这样不会被输入框自己的背景盖住，也不参与布局与命中。 */
                bool searching = lf_find_has_condition(f);
                if (searching) {
                    cui_node *field = &ui->nodes[ui->last_node];
                    field->paint = lf_progress_paint; field->paint_data = f;
                    field->flags |= CUI_NF_PAINT_AFTER;
                }
                /* ---- 历史下拉箭头 ---- */
                cui_id hid = cui_make_id(ui, "history");
                history_anchor = cui_make_id(ui, "field");
                cui_interact hh = cui__interact(ui, hid, CUI_IF_FOCUSABLE);
                int hn = cui__node_new(ui, hid);
                ui->nodes[hn].w = CUI_PX(12); ui->nodes[hn].h = CUI_PX(22);
                ui->nodes[hn].radius = CUI_CORNERS(2);
                ui->nodes[hn].bg = hh.hovered ? lf_color(ui, 0x30363d, 0xe4e8ec) : (cui_color){0};
                if (hh.focus_visible) { ui->nodes[hn].border = 1; ui->nodes[hn].border_color = lf_color(ui, 0x007acc, 0x007acc); }
                if (hh.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
                ui->nodes[hn].paint = lf_history_arrow; ui->nodes[hn].paint_data = f;
                cui__mark_interactive(ui, hn, CUI_IF_FOCUSABLE);
                cui_popup *hp = cui__popup_get(ui, pid, true);
                if (hh.clicked) { cui__popup_set(ui, pid, !hp->open); f->history_last = -1; f->history_reveal = true; }
                /* 方向键/回车归属判定：焦点在输入框本身，或焦点落在下拉里的
                 * 任意一项（后者说明用户正在用键盘在列表里移动）。 */
                bool history_keys = cui_focused_id(ui) == query;
                if (hp->open) for (int k = 0; k < ui->prev_focus_count; k++)
                    if (ui->prev_focus_order[k].id == ui->focus && ui->prev_focus_order[k].layer == pid) history_keys = true;
                if (history_keys && (cui_key_pressed(ui, CUI_KEY_UP) || cui_key_pressed(ui, CUI_KEY_DOWN))) {
                    unsigned total = (unsigned)cui_logview_history_count(f->hist);
                    if (!hp->open) { cui__popup_set(ui, pid, true); f->history_cursor = 0; }
                    else if (total) f->history_cursor = (f->history_cursor + total +
                        (cui_key_pressed(ui, CUI_KEY_DOWN) ? 1 : -1)) % total;
                    f->history_reveal = true;
                    /* 吃掉方向键，否则同一个按键会继续传给正文画布把日志也滚一行。 */
                    ui->kpressed[CUI_KEY_UP] = ui->kpressed[CUI_KEY_DOWN] = 0;
                }
                if (hp->open && history_keys && cui_key_pressed(ui, CUI_KEY_ENTER)) {
                    lf_history_apply(v, f->history_cursor);
                    cui__popup_set(ui, pid, false);
                    ui->kpressed[CUI_KEY_ENTER] = 0;
                }
                /* ---- tags 计量 ---- */
                /* 按实际字宽 + 紧凑内边距计量，不为单个 tag 预留整块 180px。
                 * 每个 tag 的占用 = 标签宽 + 关闭按钮(16) + 间隙 + 边框。 */
                unsigned tags = 0;
                float tags_width = 0, label_widths[CUI_LOGVIEW_SEARCH_RULES] = {0};
                for (unsigned t = 0; t < CUI_LOGVIEW_SEARCH_RULES; t++) if (t != i && f->rules[t].id) {
                    label_widths[t] = fminf(100, ceilf(cui_measure_text(ui, CUI_FONT_MEDIUM, cui__fs(ui, 12), f->rules[t].text, -1).width));
                    tags_width += label_widths[t] + 6 + 2 + 2 + 16 + (tags ? 3 : 0);
                    tags++;
                }
                /* 输入框至少保留 100px；窄宿主优先压缩 tags（tags 本身可横向滚动）。 */
                float field_width = w - 8 - count_width - 3 * 22 - 4 * 3;
                float tag_budget = fmaxf(0, field_width - 4 - 12 - 7 - 3 * 22 - 100);
                cui_id tags_id = cui_make_id(ui, "tags");
                /* 竖向滚轮改成 tags 横向滚动：鼠标停在标签条上滚，直觉上是"左右翻"。
                 * 这里改写 ui->scroll_dx / scroll_target 是必要的——公开 API 只能
                 * "取走"滚轮，不能改变它的方向再交给下一个控件。 */
                if (tags) {
                    cui_vec2 wheel;
                    if (cui_wheel_take(ui, LV_TAGS_WHEEL(tags_id), &wheel) && wheel.y != 0) {
                        ui->scroll_dx += wheel.y;
                        ui->scroll_target = tags_id;
                    }
                }
                if (tags) cui_row(ui, .id = "tags", .width = CUI_PX(fminf(tags_width, tag_budget)),
                    .height = CUI_PX(20), .gap = 3, .align = CUI_ALIGN_CENTER, .scroll_x = true) {
                    int strip = ui->last_node;
                    ui->nodes[strip].paint = lf_tags_wheel;
                    ui->nodes[strip].flags |= CUI_NF_PAINT_AFTER;
                    /* 新加的 tag 自动滚入视野：算出它的右边缘，直接设置滚动偏移。 */
                    float end = 0;
                    for (unsigned t = 0; t < CUI_LOGVIEW_SEARCH_RULES; t++) if (t != i && f->rules[t].id) {
                        end += label_widths[t] + 26 + (end > 0 ? 3 : 0);
                        if (f->rules[t].id == f->tags_reveal_id) {
                            cui_scroll_state *scroll = cui_state(ui, tags_id, sizeof *scroll);
                            scroll->x = scroll->tx = fmaxf(0, end - fminf(tags_width, tag_budget));
                            ui->nodes[strip].scroll_x = scroll->x;
                            f->tags_reveal_id = 0;
                            break;
                        }
                    }
                    for (unsigned t = 0; t < CUI_LOGVIEW_SEARCH_RULES; t++) if (t != i && f->rules[t].id) {
                        cui_push_id_int(ui, (int)f->rules[t].id);
                        cui_row(ui, .id = "tag", .width = CUI_FIT, .height = CUI_PX(20), .gap = 2,
                            .pad_left = 6, .pad_right = 2, .radius = 4,
                            .align = CUI_ALIGN_CENTER, .bg = CUI_C(ui, ACTIVE)) {
                            /* 不让 tag 被父行拉伸：它应该是内容宽度，不是等分宽度。 */
                            ui->nodes[ui->last_node].self_align = CUI__ALIGN_NOSTRETCH;
                            cui_text(ui, f->rules[t].text, .font = CUI_FONT_MEDIUM,
                                .width = CUI_PX(label_widths[t]), .nowrap = true, .size = 12, .line_height = 1.2f);
                            cui_row(ui, .id = "tag-close", .width = CUI_PX(16), .height = CUI_PX(16)) {
                                if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM, .variant = CUI_BUTTON_GHOST))
                                    remove = f->rules[t].id;
                                /* 强制 16×16：默认的 SM 尺寸会让行高被撑开。 */
                                ui->nodes[ui->last_node].w = ui->nodes[ui->last_node].h = CUI_PX(16);
                            }
                        }
                        cui_pop_id(ui);
                    }
                }
                if (tags) {
                    /* 竖虚线分隔 tags 与输入框：2px 空隙 + 1px 线 + 4px 空隙 */
                    cui__leaf(ui, 0, CUI_PX(2), CUI_PX(1));
                    int divider = cui__leaf(ui, cui_make_id(ui, "tag-divider"), CUI_PX(1), CUI_PX(26));
                    /* 颜色必须在帧 arena 里分配：节点可能存活到本帧绘制结束。 */
                    cui_color *color = cui__frame_alloc(ui, sizeof *color);
                    *color = field_border;
                    ui->nodes[divider].paint = lf_divider_paint; ui->nodes[divider].paint_data = color;
                }
                cui__leaf(ui, 0, CUI_PX(4), CUI_PX(1));
                /* ---- 输入框本体 ---- */
                cui_input_opts options = {0};
                options.width = CUI_FILL; options.size = CUI_SIZE_SM; options.placeholder = "查找";
                /* 临时改写两个主题令牌，让输入框的正文/占位色跟搜索栏配色一致；
                 * 画完立刻还原，绝不泄漏到宿主其它控件。 */
                cui_color foreground = ui->theme.colors[CUI_TOKEN_FOREGROUND];
                cui_color muted = ui->theme.colors[CUI_TOKEN_TEXT_MUTED];
                ui->theme.colors[CUI_TOKEN_FOREGROUND] = lf_color(ui, 0xcccccc, 0x333333);
                ui->theme.colors[CUI_TOKEN_TEXT_MUTED] = lf_color(ui, 0x858585, 0x666666);
                ui->tf_override = true; ui->tf_font = v->draw_font; ui->tf_size = 13;
                int before = ui->node_count;
                int flags = cui__text_field(ui, query, r->text, sizeof r->text, &options, false, 1, NULL);
                ui->theme.colors[CUI_TOKEN_FOREGROUND] = foreground;
                ui->theme.colors[CUI_TOKEN_TEXT_MUTED] = muted;
                /* 压缩输入框高度到 22：默认 SM 是 24，会让整行 26 的框看起来不齐。 */
                for (int n = before; n < ui->node_count; n++) if (ui->nodes[n].id == query) {
                    ui->nodes[n].h = CUI_PX(22); ui->nodes[n].min_w = 1; break;
                }
                if (flags & (CUI_FOCUSED | CUI_CHANGED | CUI_SUBMITTED)) {
                    if (f->active != i && f->edited) lf_submit(v, false);
                    f->active = i; f->filter = 0; input_id = query;
                }
                if (flags & CUI_CHANGED) { f->edited = true; f->changed_at = cui_time(ui); r->enabled = true; }
                /* 回车提交时记住 Shift 状态：Shift+Enter = 反向查找。 */
                if (flags & CUI_SUBMITTED) { lf_submit(v, true); f->pending_backwards = shift; }
                /* 三个选项互斥：正则接管整个匹配模式（正则自带 (?i)、边界写法），
                 * 打开它就必须关掉另外两个；反过来打开大小写/整词也就退出正则。
                 * 大小写与整词可以同时开。正则模式下前两项不生效，提示里说明白，
                 * 免得"关着"被误读成"不区分大小写"。 */
                const char *case_tip = r->regex ? "区分大小写（正则模式下不生效，用 (?i) 表示不区分）"
                                                : "区分大小写 (Alt+C)";
                const char *word_tip = r->regex ? "全词匹配（正则模式下不生效，用 \\b 自己写边界）"
                                                : "全词匹配 (Alt+W)";
                if (lf_icon(ui, f, "case", LV_ICON_CASE, case_tip, r->sensitive)) {
                    r->sensitive = !r->sensitive;
                    if (r->sensitive) r->regex = false;
                    changed = true;
                }
                if (lf_icon(ui, f, "word", LV_ICON_WORD, word_tip, r->whole)) {
                    r->whole = !r->whole;
                    if (r->whole) r->regex = false;
                    changed = true;
                }
                if (lf_icon(ui, f, "regex", LV_ICON_REGEX, "使用正则表达式 (Alt+R)", r->regex)) {
                    r->regex = !r->regex;
                    if (r->regex) { r->sensitive = false; r->whole = false; }
                    changed = true;
                }
            }
            cui_text(ui, count, .width = CUI_PX(count_width), .nowrap = true, .size = 12, .color = lf_color(ui, 0xcccccc, 0x333333));
            ui->nodes[ui->last_node].id = cui_make_id(ui, "count");
            ui->nodes[ui->last_node].min_w = count_width;
            /* 计数可以先发布，但导航只能使用"已经提交且同世代"的索引，
             * 所以没命中时把两个箭头一起禁用（视觉上也说明"没东西可跳"）。 */
            cui_push_disabled(ui, !cui_logview_search_count(f->snapshot, 0));
            if (lf_icon(ui, f, "previous", LV_ICON_UP, "上一个结果", false)) { f->filter = 0; cui_logview_view_search_next(v, 0, true); }
            if (lf_icon(ui, f, "next", LV_ICON_DOWN, "下一个结果", false)) { f->filter = 0; cui_logview_view_search_next(v, 0, false); }
            cui_pop_disabled(ui);
            if (lf_icon(ui, f, "close", LV_ICON_CLOSE, "关闭查找栏（停止查找，条件保留）", false)) {
                close_bar = true; cui__popup_set(ui, pid, false);
                /* 输入框一关，焦点就没人接了；不还给正文的话，接着按 Ctrl+F /
                 * F3 都没反应，得先点一下正文才行。与 Esc 分支保持一致。 */
                cui_request_component_focus(ui, canvas_id);
            }
        }
        /* Alt+C / Alt+W / Alt+R：给不离开键盘的用户准备的快捷开关，互斥规则同上。 */
        if ((cui_key_mods(ui) & CUI_MOD_ALT) && cui_focused_id(ui) == query) {
            if (cui_key_pressed(ui, CUI_KEY_C)) {
                r->sensitive = !r->sensitive;
                if (r->sensitive) r->regex = false;
                changed = true;
            }
            if (cui_key_pressed(ui, CUI_KEY_W)) {
                r->whole = !r->whole;
                if (r->whole) r->regex = false;
                changed = true;
            }
            if (cui_key_pressed(ui, CUI_KEY_R)) {
                r->regex = !r->regex;
                if (r->regex) { r->sensitive = false; r->whole = false; }
                changed = true;
            }
        }
        if (changed) {
            if (f->active != i && f->edited) lf_submit(v, false);
            f->active = i; f->filter = 0; lf_submit(v, true);
        }
        cui_pop_id(ui);
    }
    if (remove) cui_logview_view_search_remove(v, remove);
    /* 按键归属：焦点在正文画布、在输入框、在结果面板，或在我的浮层内任意
     * 子控件上（栅格化后的图标按钮、下拉项都算）。不满足就不抢 F3/Esc。 */
    bool owns_keys = cui_focused_id(ui) == canvas_id || cui_focused_id(ui) == input_id ||
                     cui_focused_id(ui) == cui_make_id(ui, "peek");
    for (int i = 0; i < ui->focus_count; i++)
        if (ui->focus_order[i].id == ui->focus && ui->focus_order[i].layer == fid) owns_keys = true;
    if (owns_keys && cui_key_pressed(ui, CUI_KEY_F3)) cui_logview_view_search_next(v, f->filter, shift);
    cui_rect history_field = cui_get_rect(ui, history_anchor);
    lf_history_popup(ui, v, pid, history_anchor, history_field.w > 0 ? history_field.w : fminf(w, 360));
    if (owns_keys && cui_key_pressed(ui, CUI_KEY_ESCAPE)) {
        /* Esc 分两级：先关 Peek 面板，再关搜索栏。一次全关会让用户
         * "只想收起结果"时丢掉搜索栏，还得重新按 Ctrl+F。
         * 关到搜索栏这一级时与 × 同一个语义：停止查找，条件留着。 */
        if (f->peek) f->peek = false;
        else close_bar = true;
        cui_request_component_focus(ui, canvas_id);
    }
    cui__float_end(ui); cui_pop_id(ui); cui_pop_id(ui);
    /* 关栏 = 停止这次查找：撤掉引擎里的规则，高亮与后台扫描随之停下，
     * 输入框里的条件留在槽位里（见 lf_stop_search / lv_find_resume）。 */
    if (close_bar) lf_stop_search(v);
}

/* 释放所有搜索快照后停止搜索线程；尚未消费的预览 READ 由文件 worker 销毁回收。 */
void lv_find_destroy(cui_logview_view *v) {
    /* 私有历史随视图回收；宿主接进来的共享表不归视图管。 */
    if (v->find.hist_owned) cui_logview_history_destroy(v->find.hist);
    v->find.hist = NULL;
    lv_snapshot_free(v->find.result_staged);
    cui_logview_search_release(v->find.result_staged_source);
    free(v->find.result_extents);
    lv_snapshot_free(v->find.result_page);
    lv_snapshot_free(v->result_ready);
    cui_logview_search_release(v->result_source);
    cui_logview_search_release(v->find.result_page_source);
    cui_logview_search_release(v->find.snapshot);
    cui_logview_search_release(v->find.peek_snapshot);
    cui_logview_search_destroy(v->find.engine);
}

/* ============================================================================
 *  正文悬停：命中提示 + Ctrl+点击打开 Peek
 * ----------------------------------------------------------------------------
 *  只接受"正文实际字素命中"，行尾空白不吸附；重叠条件按稳定槽序展示。
 *  450 ms 悬停才出提示：鼠标划过正文是很常见的动作，立刻弹提示会很吵。
 *  Ctrl+点击（注意是 hit.pressed 的"刚按下"瞬间）打开 Peek 面板并把锚点
 *  定位到该命中，同时把面板放在不让正文挤压到目标行的地方。
 * ==========================================================================*/
bool lv_find_hover(cui_ctx *ui, cui_logview_view *v, cui_canvas_result hit, bool result) {
    lv_find *f = &v->find;
    cui_vec2 mouse = cui_mouse_pos(ui);
    /* 鼠标在 Peek 面板矩形内时，正文不再把它当成"正文悬停"。 */
    if (!result && f->peek && mouse.x >= f->result_rect.x && mouse.x < f->result_rect.x + f->result_rect.w &&
        mouse.y >= f->result_rect.y && mouse.y < f->result_rect.y + f->result_rect.h) return false;
    bool was = f->hovered; f->hovered = false;
    lv_snapshot *s = result ? f->result_page : v->shown;
    cui_logview_search_snapshot *snapshot = result ? f->result_page_source : f->snapshot;
    if (!hit.hovered || !s || !snapshot || (!result && !f->snapshot)) return false;
    int row = (int)floorf((hit.mouse.y - 4) / s->line_height) + (int)s->top;
    if (row < 0 || row >= (int)s->count) return false;
    lv_row *r = &s->rows[row];
    float local = hit.mouse.x - v->gutter;
    uint64_t pos = UINT64_MAX;
    for (unsigned i = 0; i < r->count; i++)
        if (local >= r->cells[i].x && local < r->cells[i].x + r->cells[i].width) { pos = r->cells[i].start; break; }
    if (pos == UINT64_MAX) return false;
    for (unsigned i = 0; i < CUI_LOGVIEW_SEARCH_RULES; i++) if (f->rules[i].id) {
        uint32_t id = f->rules[i].id;
        /* 找"最后一个 start <= pos 的命中"，再看它是否覆盖 pos：
         * 用 rank(pos+1) 而不是 rank(pos)，因为零长命中在 pos 处需要包含自身。 */
        uint64_t rank = cui_logview_search_rank(snapshot, id, pos + 1);
        cui_logview_search_hit match;
        if (!rank || !cui_logview_search_get(snapshot, id, rank - 1, &match) || match.start > pos || match.end <= pos) continue;
        if (!was || f->hover_hit.rule_id != id || f->hover_hit.start != match.start || f->hover_hit.end != match.end)
            f->hover_since = cui_time(ui);
        f->hovered = true; f->hover_hit = match;
        f->hover_index = rank; f->hover_total = cui_logview_search_count(snapshot, id);
        float a = lf_x(r, match.start), b = lf_x(r, match.end);
        f->hover_rect = (cui_rect){hit.rect.x + v->gutter + a, hit.rect.y + 4 + (row - s->top) * s->line_height,
            fmaxf(2, b - a), s->line_height};
        if (cui_time(ui) - f->hover_since >= .45 && !cui_mouse_down(ui, CUI_MOUSE_LEFT)) {
            char text[CUI_LOGVIEW_SEARCH_QUERY + 128];
            snprintf(text, sizeof text, u8"当前搜索条件“%s”\n结果索引：%llu/%llu",
                f->rules[i].text, (unsigned long long)rank, (unsigned long long)f->hover_total);
            cui_push_id_int(ui, (int)ui->last_id);
            cui_id anchor = cui_make_id(ui, "result-tooltip-anchor");
            /* 用"虚拟锚点"（cui__state_entry 直接写一个矩形）让浮层贴着命中位置，
             * 而不是贴着整个画布。 */
            cui__state_entry(ui, anchor)->rect = f->hover_rect;
            int tip = cui__float_begin(ui, cui_make_id(ui, "result-tooltip"), CUI__Z_TIP, anchor, CUI_PLACE_TOP_START, 6);
            cui_node *node = &ui->nodes[tip];
            node->w = node->h = CUI_FIT;
            node->pad[0] = node->pad[2] = 6; node->pad[1] = node->pad[3] = 8;
            node->bg = v->appearance.theme.tooltip_background;
            node->radius = CUI_CORNERS(4);
            node->border = 1; node->border_color = v->appearance.theme.gutter_border;
            cui_text(ui, text, .size = 12,
                .width = CUI_PX(fminf(420, cui_measure_text(ui, CUI_FONT_BODY, 12, text, -1).width)),
                .color = v->appearance.theme.tooltip_foreground);
            cui__float_end(ui); cui_pop_id(ui);
        } else cui_request_wakeup(ui, .05f);
        if (cui_key_mods(ui) & CUI_MOD_CTRL) {
            cui__set_cursor(ui, CUI_CURSOR_HAND);
            if (!result && hit.pressed && cui_mouse_clicked(ui, CUI_MOUSE_LEFT)) {
                /* Ctrl+点击 → 在正文里就地展开 Peek 面板（Monaco 的 Peek 行为）：
                 * 面板插在命中行下面，正文整体下移，视觉上"从这里展开"。 */
                f->peek = true; f->filter = 0;
                f->selection = f->dragging = false;
                f->near_byte = match.start;
                /* 首行就是刚点的那条命中（与菜单展开同一约定），不居中。 */
                f->result_center = false; f->result_focus = true; f->rebuild = true;
                lv_word_cancel(v);
                uint64_t caret = lv_hit(v, hit.mouse.x - v->gutter, hit.mouse.y - 4, &v->caret_line);
                cui_logview_view_select(v, caret, caret);
                f->result_caret = caret;
                f->result_tail = f->result_visual_seek = false;
                f->zone_y = f->hover_rect.y + f->hover_rect.h - v->rect.y;
                f->zone_arrow = f->hover_rect.x - v->rect.x;
                f->zone_anchor = match.start;
                f->zone_height = fminf(360, fmaxf(80, v->rect.h * .55f));
                f->zone_user_offset = 0;   /* 新展开：贴着命中行下沿 */
                /* 面板放在命中行下方后，如果剩余空间不足就先滚一下正文，
                 * 否则面板会顶到画布底部被压缩。 */
                float space = v->rect.h - f->zone_height - 8;
                if (f->zone_y > space) cui_logview_view_scroll(v, (int)ceilf((f->zone_y - space) / s->line_height));
                f->last_click = -1;
                return true;
            }
        }
        break;
    }
    return false;
}

/* ============================================================================
 *  Peek 结果面板
 * ==========================================================================*/

static unsigned lf_result_row(lv_snapshot *s, float y) {
    int row = (int)s->top + (int)floorf((y - 4) / s->line_height);
    if (row < 0) row = 0;
    if (row >= (int)s->count) row = (int)s->count - 1;
    return (unsigned)row;
}

/* 返回"行内字节偏移"（相对 row->start），不是绝对偏移：
 * 选区端点用相对坐标保存，这样结果页重排后端点仍然落在同一位置。 */
static unsigned lf_result_byte(const lv_row *r, float x) {
    for (unsigned i = 0; i < r->count; i++)
        if (x < r->cells[i].x + r->cells[i].width * .5f) return (unsigned)(r->cells[i].start - r->start);
    return (unsigned)(r->end - r->start);
}

/* 复制结果面板里的选区。有两个特殊处理：
 *   · 控制字符标签要复制**原始字节**（text[60..]），不是助记符；
 *   · 隐藏的 Tab/CR 在 cell 里 length==0，仍按 1 字节原文复制。
 *  另外跨逻辑行时补 '\n'，同一逻辑行的软换行不补（否则复制出来会多出换行）。 */
static void lf_result_copy(cui_ctx *ui, cui_logview_view *v) {
    lv_find *f = &v->find;
    lv_snapshot *s = f->result_page;
    if (!s || !f->selection) return;
    unsigned ar = f->selected_row, br = f->end_row;
    unsigned ab = f->selected_byte, bb = f->end_byte;
    if (ar > br || (ar == br && ab > bb)) { unsigned t = ar; ar = br; br = t; t = ab; ab = bb; bb = t; }
    if (br >= s->count) return;
    /* 先算容量上限：字素字节数之和 + 每字素 1 字节余量 + 行数（换行）。 */
    size_t used = 0, capacity = 1 + (br - ar);
    for (unsigned i = ar; i <= br; i++)
        for (unsigned k = 0; k < s->rows[i].count; k++) capacity += s->rows[i].cells[k].length + 1;
    char *text = malloc(capacity);
    if (!text) { v->copy_status = CUI_LOGVIEW_NOMEM; return; }
    for (unsigned i = ar; i <= br; i++) {
        lv_row *r = &s->rows[i];
        uint64_t a = r->start + (i == ar ? ab : 0);
        uint64_t b = i == br ? r->start + bb : r->end;
        for (unsigned k = 0; k < r->count; k++) if (r->cells[k].start >= a && r->cells[k].start < b) {
            lv_cell *c = &r->cells[k];
            const char *bytes = c->text;
            size_t length = c->length;
            if (c->control) { bytes = c->text + 60; length = (size_t)(c->end - c->start); }
            else if (!length && c->end > c->start) length = 1;   /* 隐藏的 Tab/CR 仍按原文复制 */
            /* 剪贴板是 C 字符串；含 NUL 就无法无损表达，明确报错而不是截断。 */
            if (memchr(bytes, 0, length)) { free(text); v->copy_status = CUI_LOGVIEW_INVALID; return; }
            memcpy(text + used, bytes, length); used += length;
        }
        if (i < br && s->rows[i + 1].logical_start != r->logical_start) text[used++] = '\n';
    }
    text[used] = 0;
    cui_set_clipboard_text(ui, text);
    free(text);
    v->copy_status = CUI_LOGVIEW_OK;
}

/* 结果面板内滚动。三种情况：
 *  1) 新 top 仍在新页范围内 → 直接改 top 并补样式，立即响应；
 *  2) 不在范围内但后台空闲 → 提交重排（带 shift，让后台按偏移定位）；
 *  3) 后台忙 → 只累加 pending，等这次排版完成后一次性应用（避免每帧取消）。 */
static void lf_result_scroll(cui_ctx *ui, cui_logview_view *v, int steps) {
    lv_find *f = &v->find;
    lv_snapshot *s = f->result_page;
    if (!s || !s->count) return;
    f->result_direction = steps < 0 ? -1 : 1;
    f->selection = f->dragging = false;
    f->result_tail = f->result_visual_seek = false;
    int top = (int)s->top + steps;
    unsigned screen = (unsigned)fmaxf(1, floorf(f->result_height / s->line_height));
    if (top >= 0 && (unsigned)top < s->count && ((unsigned)top + screen < s->count || s->eof)) {
        if (s->eof && (unsigned)top + screen > s->count)
            top = s->count > screen ? (int)(s->count - screen) : 0;
        unsigned old = s->top; s->top = (unsigned)top;
        if (!lv_result_styles_prepare(ui, v, s, false)) {
            s->top = old;
            if (abs(f->result_scroll_pending) < LV_ROWS) f->result_scroll_pending += steps;
            return;
        }
        f->near_byte = s->rows[s->top].start;
        return;
    }
    cui__lv_lock(&v->lock);
    bool busy = v->result_pending || v->result_busy;
    cui__lv_unlock(&v->lock);
    busy |= f->result_staged != NULL;
    if (!busy) { f->near_byte = s->rows[s->top].start; f->result_shift = steps; f->rebuild = true; }
    else if (abs(f->result_scroll_pending) < LV_ROWS) f->result_scroll_pending += steps;
}

/* 结果面板的画布绘制。
 * user 传的是一个小结构体（而不是 &v）：因为绘制回调里还需要知道自己的
 * 滚轮区域 id，而绘制阶段已经拿不到当初的 id 作用域了。 */
typedef struct { cui_logview_view *view; cui_id wheel; } lf_result_data;

static void lf_result_paint(cui_ctx *ui, cui_rect rect, void *data) {
    lf_result_data *d = data;
    cui_logview_view *v = d->view;
    lv_find *f = &v->find;
    f->result_rect = rect;
    /* 几何变了（窗口缩放/字号变化）就作废视觉行表并重排：
     * 行数变了，"第 N 个视觉行"的换算全部失效。 */
    if (fabsf(f->result_width - rect.w) > .1f || fabsf(f->result_height - rect.h) > .1f || f->result_font != v->size) {
        if (fabsf(f->result_width - rect.w) > .1f || f->result_font != v->size) f->result_extent_count = 0;
        if (!f->rebuild && f->result_page && f->result_page->count)
            f->near_byte = f->result_page->rows[f->result_page->top].start;
        f->result_tail = f->result_visual_seek = false;
        f->result_width = rect.w; f->result_height = rect.h; f->result_font = v->size;
        f->selection = false; f->rebuild = true;
    }
    cui_wheel_region(ui, d->wheel, rect);
    lv_snapshot *s = f->result_page;
    cui_draw_rect(ui, rect, CUI_CORNERS(0), v->appearance.theme.background);
    if (!s) return;
    /* 借用 lv_rows_paint 画正文：它按"当前搜索快照"着色，所以这里把
     * f->snapshot 临时换成结果页自己的源快照，并把选区换上结果面板的选区。
     * 画完必须全部还原——否则正文的着色会串到结果面板的搜索条件上。 */
    cui_logview_search_snapshot *saved = f->snapshot;
    f->snapshot = f->result_page_source;
    uint64_t selection = v->selection, caret = v->caret, line = v->caret_line;
    v->selection = v->caret = f->result_caret;
    if (f->selection && f->selected_row < s->count && f->end_row < s->count) {
        v->selection = s->rows[f->selected_row].start + f->selected_byte;
        v->caret = s->rows[f->end_row].start + f->end_byte;
    }
    lv_rows_paint(ui, v, s, rect, 0);
    v->selection = selection; v->caret = caret; v->caret_line = line;
    f->snapshot = saved;
    /* 面板自己的滚动条：位置按"视觉行"而不是字节，
     * 因为结果面板的内容是稀疏行，字节比例没有意义。 */
    uint64_t total = lf_visual_total(f);
    uint64_t visible = (uint64_t)fmaxf(1, floorf((rect.h - 8) / s->line_height));
    float thumb = fminf(rect.h, fmaxf(18, rect.h * fminf(1, (float)((double)visible / fmax(1, (double)total)))));
    f->result_thumb = thumb;
    uint64_t span = total > visible ? total - visible : 0;
    uint64_t position = lf_visual_position(f, &s->rows[s->top]);
    if (s->eof && s->top + visible >= s->count) position = span;
    float y = span ? (rect.h - thumb) * (float)fmin(1, (double)position / span) : 0;
    cui_draw_rect(ui, (cui_rect){rect.x + rect.w - 10, rect.y, 10, rect.h}, CUI_CORNERS(0), v->appearance.theme.scrollbar);
    /* 结果一屏放得下（span 为 0）就不画滑块：满高的滑块等于整条轨道，
     * 看不出"这里没有可滚的东西"。轨道照画，宽度不跳。 */
    if (span)
        cui_draw_rect(ui, (cui_rect){rect.x + rect.w - 9, rect.y + y, 8, thumb}, CUI_CORNERS(2), v->appearance.theme.thumb);
}

/* 面板左上角的小三角，指向"这个面板是从上面哪一行展开的"。
 * 用 cui__draw_triangles 直接画三角形：CUI 的矩形/圆角图元画不出指针尖。 */
static void lf_zone_arrow(cui_ctx *ui, cui_node *node, void *data) {
    (void)node;
    cui_logview_view *v = data;
    lv_find *f = &v->find;
    /* 只有"面板贴着锚点行下沿"时这个尖才有指向意义：上沿被拖上去之后，
     * 尖指向的是面板自己的边，反而让人以为面板没对齐文字。 */
    if (fabsf(f->zone_user_offset) > .5f) return;
    float x = v->rect.x + fminf(v->rect.w - 8, fmaxf(8, f->zone_arrow + 4));
    float y = v->rect.y + f->zone_top;
    cui_color color = CUI_RGB(0x007acc);
    cui_cvert vertices[] = {{x - 6, y, color}, {x, y - 6, color}, {x + 6, y, color}};
    uint32_t indices[] = {0, 1, 2};
    cui__draw_triangles(ui, vertices, 3, indices, 3);
}

/* ----------------------------------------------------------------------------
 *  Peek 面板（Monaco 式）
 * --------------------------------------------------------------------------
 *  结构是"一个全屏透明浮层 + 内部一个绝对定位的文档全宽矩形"：
 *    · 为什么用全屏浮层：普通 popover 有 8px 的窗口边距，而这里要贴满文档宽度；
 *    · 为什么内部还要 cui__absolute：面板的 y 由正文排版算出来（插在第几行之
 *      后），只有绝对定位能表达"在正文流里挖一个洞"。
 *  交互：双击命中行跳回正文、拖上沿/下沿 5px 条调整高度、Esc 关闭。
 *  "上沿也能拖"不是对称性洁癖：命中在结果列表开头附近时，用户唯一的诉求是
 *  往上多看几条已经翻过去的上下文，而正文下方并没有富余空间。
 * -------------------------------------------------------------------------*/
void lv_result_draw(cui_ctx *ui, cui_logview_view *v, cui_id canvas_id) {
    lv_find *f = &v->find;
    if (!f->peek || v->rect.w < 20 || v->rect.h < 60) return;
    cui_push_id_int(ui, (int)canvas_id); cui_push_id(ui, "logview-find");
    cui_vec2 mouse = cui_mouse_pos(ui);
    float height = f->zone_user_height > 0 ? f->zone_user_height : fminf(360, fmaxf(80, v->rect.h * .55f));
    float bottom = v->rect.h - 4;
    /* 面板 top 默认就在锚点行下沿；拖上沿后可以盖住锚点行及其上方。 */
    f->zone_top = fmaxf(0, fminf(f->zone_y + f->zone_user_offset, bottom - 80));
    height = fmaxf(40, fminf(height, bottom - f->zone_top));
    f->zone_height = height;
    float y = v->rect.y + f->zone_top;
    /* 全屏透明浮层内放文档绝对矩形，绕过普通 popover 固定 8px 窗口边距。 */
    int layer = cui__float_begin(ui, cui_make_id(ui, "result-layer"), CUI__Z_PEEK, 0, CUI__PLACE_FULL, 0);
    ui->nodes[layer].paint = lf_zone_arrow; ui->nodes[layer].paint_data = v;
    int root = cui__absolute(ui, cui_make_id(ui, "result-zone"), v->rect.x, y, v->rect.w, height);
    cui__open(ui, root);
    cui_node *node = &ui->nodes[root];
    node->dir = CUI_COLUMN;
    node->bg = lf_color(ui, 0x15232e, 0xf2f8fc);
    node->border_color = CUI_RGB(0x007acc); node->border = 1;
    node->flags |= CUI_NF_HIT_OPAQUE | CUI_NF_CLIP;
    cui__mark_interactive(ui, root, 0);
    /* ---- 上沿 5px 拖拽条：下沿钉住，改 top 与高度 ----
     * 与底部那条对称。命中落在结果列表开头附近时，用户想多看的是"已经翻过去"
     * 的那几条，正文下方并没有富余空间，所以只能往上长。 */
    cui_canvas_result top_handle = cui_canvas(ui, "result-resize-top", CUI_FILL, CUI_PX(5), NULL, NULL, 0);
    if (top_handle.hovered || (f->zone_resizing && f->zone_resize_top))
        cui__set_cursor(ui, CUI_CURSOR_RESIZE_NS);
    if (top_handle.pressed && cui_mouse_clicked(ui, CUI_MOUSE_LEFT)) {
        f->zone_resizing = true; f->zone_resize_top = true;
        f->zone_resize_grab = mouse.y - (v->rect.y + f->zone_top);
        f->zone_resize_bottom = v->rect.y + f->zone_top + f->zone_height;
    }
    /* ---- 面板标题栏 ---- */
    cui_row(ui, .width = CUI_FILL, .height = CUI_PX(28), .align = CUI_ALIGN_CENTER, .gap = 6,
        .pad_top = 2, .pad_bottom = 2, .pad_left = 6, .pad_right = 6) {
        char title[96];
        /* 序号用 near_byte 反查 rank：这样标题里的 "12/345" 与当前显示位置一致，
         * 而不是"最后一次点击的位置"。 */
        uint64_t ordinal = cui_logview_search_rank(f->peek_snapshot, 0, f->near_byte);
        uint64_t total = cui_logview_search_count(f->peek_snapshot, 0);
        snprintf(title, sizeof title, u8"搜索结果  %llu/%llu",
            (unsigned long long)(total ? (ordinal < total ? ordinal + 1 : total) : 0), (unsigned long long)total);
        cui_text(ui, title, .width = CUI_FILL, .size = 12, .nowrap = true);
        if (lf_icon(ui, f, "result-close", LV_ICON_X, "关闭搜索结果", false)) {
            f->peek = false;
            cui_request_component_focus(ui, canvas_id);
        }
    }
    /* ---- 结果画布 ---- */
    cui_id peek_id = cui_make_id(ui, "peek");
    lf_result_data rdata = {v, LV_WHEEL_ID(peek_id)};
    cui_canvas_opts popts = {.focusable = true, .component_input = true};
    if (f->result_focus) { cui_request_component_focus(ui, peek_id); f->result_focus = false; }
    cui_canvas_result hit = cui_canvas_ex(ui, "peek", CUI_FILL, CUI_FILL, lf_result_paint, &rdata, sizeof rdata, &popts);
    /* Peek 面板里也是正文：同样给 I 形文本光标（行号栏、滚动条除外）。
     * 底部的 5px 拖拽条更晚绘制，它的上下箭头光标会覆盖这里。 */
    if (hit.hovered && hit.mouse.x >= v->gutter && hit.mouse.x < hit.rect.w - 12)
        cui__set_cursor(ui, CUI_CURSOR_TEXT);
    if (hit.hovered) lv_find_hover(ui, v, hit, true);
    lv_snapshot *s = f->result_page;
    if (hit.pressed && cui_mouse_clicked(ui, CUI_MOUSE_LEFT)) {
        f->result_bar_drag = hit.mouse.x >= hit.rect.w - 12;
        if (f->result_bar_drag) {
            /* 抓滑块：点在滑块上就保留抓取偏移，点在外面就居中。 */
            float thumb = f->result_thumb;
            uint64_t total = lf_visual_total(f);
            uint64_t visible = s ? (uint64_t)fmaxf(1, floorf((hit.rect.h - 8) / s->line_height)) : 1;
            uint64_t span = total > visible ? total - visible : 0;
            uint64_t position = s ? lf_visual_position(f, &s->rows[s->top]) : 0;
            float top = span ? (hit.rect.h - thumb) * (float)fmin(1, (double)position / span) : 0;
            f->result_bar_grab = hit.mouse.y >= top && hit.mouse.y < top + thumb ? hit.mouse.y - top : thumb * .5f;
        }
        if (!f->result_bar_drag && s && s->count) {
            unsigned row = lf_result_row(s, hit.mouse.y);
            lv_row *r = &s->rows[row];
            unsigned byte = lf_result_byte(r, hit.mouse.x - v->gutter);
            /* 350 ms 内同一逻辑行再次点击 = 双击 → 跳回正文该命中 */
            if (cui_time(ui) - f->last_click < .35 && f->last_line == r->logical_start && !f->dragging) {
                uint64_t pos = r->start + byte;
                cui_logview_search_hit target = {0};
                cui_logview_search_snapshot *source = f->result_page_source;
                uint64_t rank = cui_logview_search_rank(source, 0, pos + 1);
                bool matched = rank && cui_logview_search_get(source, 0, rank - 1, &target) && target.start <= pos && target.end >= pos;
                /* 点在命中之外（比如行尾空白）就退化成"选这一整行的命中" */
                if (!matched) {
                    rank = cui_logview_search_rank(source, 0, r->logical_start);
                    matched = cui_logview_search_get(source, 0, rank, &target) && target.line_start == r->logical_start;
                }
                if (matched) {
                    cui_logview_view_select(v, target.start, target.end);
                    cui_logview_search_marks marks;
                    cui_logview_search_snapshot_markers(source, &marks);
                    /* 只有世代一致时这条命中值得记历史（否则是上一轮的结果）。 */
                    if (marks.generation == f->state.generation) {
                        lf_history(f, target.rule_id);
                        if (f->rules[f->active].id != target.rule_id) lf_history(f, f->rules[f->active].id);
                    }
                    pos = target.start;
                } else cui_logview_view_select(v, pos, pos);
                lv_reveal_match(v, pos);
                f->peek = false;
                cui_request_component_focus(ui, canvas_id);
            } else {
                /* Shift+点击扩展选区；否则重新开始 */
                if (!(cui_key_mods(ui) & CUI_MOD_SHIFT) || !f->selection) { f->selected_row = row; f->selected_byte = byte; }
                f->end_row = row; f->end_byte = byte;
                f->selection = f->dragging = true;
            }
            f->last_click = cui_time(ui); f->last_line = r->logical_start;
        }
    }
    if (!cui_mouse_down(ui, CUI_MOUSE_LEFT)) { f->dragging = false; f->result_bar_drag = false; }
    if (f->result_bar_drag) {
        uint64_t total = lf_visual_total(f);
        uint64_t visible = s ? (uint64_t)fmaxf(1, floorf((hit.rect.h - 8) / s->line_height)) : 1;
        uint64_t span = total > visible ? total - visible : 0;
        float ratio = fmaxf(0, fminf(1, (hit.mouse.y - f->result_bar_grab) / fmaxf(1, hit.rect.h - f->result_thumb)));
        lf_result_seek(f, (uint64_t)((long double)span * ratio), ratio >= 1);
    } else if (f->dragging && s && s->count) {
        unsigned row = lf_result_row(s, hit.mouse.y);
        f->end_row = row;
        f->end_byte = lf_result_byte(&s->rows[row], hit.mouse.x - v->gutter);
    }
    /* 面板内滚轮也是 3 行/格，和正文一致（同一个用户预期）。 */
    cui_vec2 wheel;
    if (cui_wheel_take(ui, LV_WHEEL_ID(peek_id), &wheel) && wheel.y != 0)
        lf_result_scroll(ui, v, wheel.y > 0 ? -3 : 3);
    if (cui_component_has_input(ui, peek_id)) {
        if ((cui_key_mods(ui) & CUI_MOD_CTRL) && cui_key_pressed(ui, CUI_KEY_C)) lf_result_copy(ui, v);
        if (cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_PAGE_DOWN)) lf_result_scroll(ui, v, 3);
        if (cui_key_pressed(ui, CUI_KEY_UP) || cui_key_pressed(ui, CUI_KEY_PAGE_UP)) lf_result_scroll(ui, v, -3);
        if (cui_key_pressed(ui, CUI_KEY_HOME) || cui_key_pressed(ui, CUI_KEY_END))
            lf_result_seek(f, 0, cui_key_pressed(ui, CUI_KEY_END));
        if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) { f->peek = false; cui_request_component_focus(ui, canvas_id); }
    }
    /* ---- 底部 5px 拖拽条：调整面板高度 --- */
    cui_canvas_result resize = cui_canvas(ui, "result-resize", CUI_FILL, CUI_PX(5), NULL, NULL, 0);
    if (resize.hovered || f->zone_resizing) cui__set_cursor(ui, CUI_CURSOR_RESIZE_NS);
    if (resize.pressed && cui_mouse_clicked(ui, CUI_MOUSE_LEFT)) {
        f->zone_resizing = true; f->zone_resize_top = false;
        /* 下沿拖拽只改高度：把当前 top 记成偏移，上沿留在原处（包括用户之前
         * 往上拖过的情况，那时高度从新的 top 往下算）。 */
        f->zone_user_offset = f->zone_top - f->zone_y;
        f->zone_resize_grab = mouse.y - (v->rect.y + f->zone_top + f->zone_height);
        /* 拖高度会让行数变化，视觉行表作废；同时把锚点固定在当前 top。 */
        if (s && s->count) {
            f->near_byte = s->rows[s->top].start;
            f->result_center = f->result_visual_seek = f->result_tail = false;
        }
    }
    if (f->zone_resizing && cui_mouse_down(ui, CUI_MOUSE_LEFT)) {
        if (f->zone_resize_top) {
            /* 拖上沿：下沿钉住。top 上界是锚点行下沿——再往下拖就是"把面板从
             * 命中行上撕下来"，中间留一条空白，缩小该由下沿负责；下界是
             * 下沿上方 40 点（最小高度）。 */
            float fixed = f->zone_resize_bottom;
            float ceiling = fminf(fixed - 40, v->rect.y + f->zone_y);
            float top = fmaxf(0, fminf(mouse.y - f->zone_resize_grab, ceiling));
            float offset = (top - v->rect.y) - f->zone_y;
            float height_now = fmaxf(40, fixed - top);
            if (fabsf(offset - f->zone_user_offset) > .5f || fabsf(height_now - f->zone_user_height) > .5f) {
                f->zone_user_offset = offset;
                f->zone_user_height = height_now;
                f->selection = false;
            }
        } else {
            float requested = fmaxf(80, fminf(bottom - f->zone_top, mouse.y - f->zone_resize_grab - v->rect.y - f->zone_top));
            if (fabsf(requested - f->zone_user_height) > .5f) { f->zone_user_height = requested; f->selection = false; }
        }
    }
    if (!cui_mouse_down(ui, CUI_MOUSE_LEFT)) { f->zone_resizing = false; f->zone_resize_top = false; }
    cui__close(ui); cui__float_end(ui); cui_pop_id(ui); cui_pop_id(ui);
}
