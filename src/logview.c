/* ============================================================================
 *  logview.c —— CIMTools 的"日志查看器"页面
 * ----------------------------------------------------------------------------
 *  一、这个文件的职责
 * ----------------------------------------------------------------------------
 *  把 widget/cui_logview*（日志正文）包成编辑器那样的**多标签页面**，并在页面
 *  底部挂一条状态栏。它自己不做任何日志解析、排版、搜索 —— 那些全是
 *  cui_logview_view 内部的后台线程在干。这里只解决"外壳"问题：
 *
 *      ┌──────────────────────────────────────────────────────────────┐
 *      │ ╭ serial.log ×╮ ╭ boot.log ×╮ ＋                              │ 标签条
 *      ├──────────────────────────────────────────────────────────────┤
 *      │                                                              │
 *      │   正文（cui_logview_view 自绘）   或   空态引导（虚线框）      │ 内容区
 *      │                                                              │
 *      ├──────────────────────────────────────────────────────────────┤
 *      │ ℹ 就绪        字节 1.2 MB  行 12,345  索引 ▓▓░ 15 px        │ 状态栏
 *      └──────────────────────────────────────────────────────────────┘
 *
 *  没有工具栏：标签条紧贴页面顶部，多出来的高度全给正文。打开文件靠空态引导
 *  （点虚线框）与拖入，"新建"就是标签条末尾那个 ＋，其余动作走键盘：
 *
 *      Ctrl+O   打开文件（新标签页）     Ctrl+T   新建空白标签页
 *      Ctrl+W   关闭当前标签页           Ctrl+F   查找（日志视图自己处理）
 *
 *  标签条本身由 cui_doc_tabs 画，＋ 是它自带的 new_tab 选项（见
 *  cui/src/cui_chrome.c）：紧贴最后一个标签的右边，标签多到挤满时改为贴住
 *  条带右缘，所以永远不会被挤没。
 *
 *  二、页面状态机（本文件唯一需要想清楚的地方）
 * ----------------------------------------------------------------------------
 *  一个标签有三种形态，靠两个字段区分：
 *
 *      path 为空                    → 空标签：内容区画"拖入/点击打开"引导
 *      path 非空、view == NULL      → 正在建立 或 建立失败（error 记录原因）
 *      path 非空、view != NULL      → 正常显示日志
 *
 *  **结构性改动一律排队到下一帧开头执行**（lv_apply）。原因有两条，都来自
 *  cui_logview 的组件契约：
 *
 *      ① 销毁：视图必须在本帧 `cui_end_frame` 之后才能释放，否则上一帧提交
 *         给渲染器的绘制数据会被引用到已释放的内存。
 *      ② 建立：建视图会在 CUI 里注册字体、启动线程；在布局中途做，本帧余下
 *         的绘制可能看到半初始化的字体状态。
 *
 *  所以「打开 / 关闭 / 新建 / 填充空标签」都只改标记与数组，真正的 create /
 *  destroy 在下一帧第一件事做掉。代价是一帧（16 ms）的延迟，用户看不出来。
 *
 *  三、标签的身份与标题
 * ----------------------------------------------------------------------------
 *  cui_doc_tabs 用**标题**当身份（同名标签必须带 "##" 键才能区分），它的悬停、
 *  位移、关闭按钮状态全挂在这个 id 上。所以每个标签的标题都写成
 *
 *      显示名 + "##" + 自增序号     例：serial.log##3
 *
 *  CUI 显示时只取 "##" 之前的部分（cui__display_len），而身份仍是整串。
 *  标签改名（空标签打开文件后）会换 id，该标签的悬停/拖动动画会重来一次——
 *  只发生一次，且发生在用户点完对话框之后，看不出来。
 *
 *  四、拖入文件
 * ----------------------------------------------------------------------------
 *  平台层把 WM_DROPFILES 转成 cui_input_file_drop，本页每帧读一次
 *  cui_dropped_file_count()。本工程没有会"认领"它们的拖放区组件，所以路径
 *  一直留给我们。规则：
 *
 *      · 当前只有一个空标签        → 直接填进这个标签，不新开
 *      · 其余情况                  → 每个文件新开一个标签，已打开的就切过去
 *
 *  五、主题
 * ----------------------------------------------------------------------------
 *  深浅两套必须一起切：CUI 自己的（工具栏/标签/状态栏）和日志视图的（画布/
 *  行号栏/高亮）。页面自己保存 light 开关，宿主每帧读一次同步 CUI 主题，
 *  页面则在 lv_apply 里把 logview 主题推给每个视图。
 * ==========================================================================*/

#include <cui/cui.h>
#include <cui/cui_app.h>
#include <cui/cui_icons.h>

#include "cui_logview.h"
#include "logview.h"
#include "annotate.h"    /* 标注菜单/对话框/插件会话（串口页与日志页共用） */
#include "appconfig.h"   /* 规则表与查找历史都由配置模块持有，全程序共用一套 */

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 本工程这份 CUI 的公开头文件没带 CUI_MIN / CUI_MAX / CUI_PI（上游有），而页面
 * 只需要这三样，就地补上，不必为此把内部头文件拖进来。 */
#ifndef CUI_MIN
#  define CUI_MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef CUI_MAX
#  define CUI_MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#define LV_PI 3.14159265358979323846f

/* ============================================================================
 *  一、业务规则表（高亮语法）
 * ----------------------------------------------------------------------------
 *  规则表本身存在配置模块里（appconfig.c 的默认值 + config.json 的 lexer.rules），
 *  这里只负责把它编译成组件要的 cui_logview_rules。这样日志查看器和串口面板
 *  用的是**同一张表**：改一处，两边一起变，也不会出现某个视图漏了某条规则。
 *  11 条默认规则的含义见 appconfig.c 的 k_default_rules。
 * ==========================================================================*/
cui_logview_status logview_shared_rules_create(cui_logview_rules **rules,
                                               char *error, size_t error_cap) {
    size_t count = 0;
    const cui_logview_rule *table = cim_config_rules(&count);
    if (!table || !count) return CUI_LOGVIEW_INVALID;
    return cui_logview_rules_create(table, count, rules, error, error_cap);
}

/* ============================================================================
 *  二、页面状态
 * ==========================================================================*/

#define LV_MAX_TABS   12    /* 标签上限：再多也读不过来，且标题条早已滚出屏幕 */
#define LV_PATH_MAX 1024    /* 路径缓冲：与 main 的命令行解析保持一致 */
#define LV_TITLE_MAX 320    /* 标题缓冲：显示名 + "##" + 序号 */
#define LV_STAT_SLOTS 6     /* 状态栏常驻文本槽（见 lv_status 的注释） */

/* 字号气泡的浮层 id。状态栏那一格既是触发器也是锚点：气泡贴着它向上展开，
 * 与右键菜单共用同一套 popup 生命周期（点外面/Esc 关）。 */
#define LV_FONT_POP "logview/font"

/* 主题色令牌 → 实际色值。公开头文件只提供 CUI_COLOR_* 令牌，取色要自己解析；
 * 内部头文件的 CUI_C 宏在这里不可用（logview.c 只依赖公开 API）。 */
#define LV_C(ui, tok) cui_color_of((ui), CUI_COLOR_##tok)

/* 一个标签。path 为空表示"还没打开文件的空标签"。 */
typedef struct {
    char path[LV_PATH_MAX];    /* UTF-8 路径；空串 = 空标签 */
    char title[LV_TITLE_MAX];  /* 给 cui_doc_tabs 的标题，含 "##" 键 */
    cui_logview_view *view;    /* NULL = 还没建立（或建立失败） */
    cui_logview_status error;  /* view 为 NULL 且 path 非空时的失败原因，0 = 没试过/正常 */
} lv_tab;

struct lv_page {
    cui_logview_rules *rules;  /* 借用：宿主持有，本页不释放 */
    lv_tab tabs[LV_MAX_TABS];
    int count;
    int selected;
    unsigned next_key;         /* "##" 后面的自增键，保证标题唯一 */
    bool light;                /* 当前是否浅色 */
    bool theme_dirty;          /* 需要把主题推给所有视图 */
    char message[256];         /* 状态栏左侧的"最近一次操作" */

    /* 字号气泡里 scrub 的可变值。scrub 需要一个活得比本帧久的 float 指针，
     * 而 state.requested_size 是排版完成后回写的只读结果，不能直接拿来拖。
     * 打开气泡时用它播种，拖动时它就是"用户当下想要的值"。 */
    float font_draft;

    /* 延迟销毁队列：本帧关掉的视图，下一帧开头再释放 */
    cui_logview_view *dying[LV_MAX_TABS];
    int dying_count;

    /* 打开请求队列：本帧点的文件，下一帧开头再建视图 */
    char req[8][LV_PATH_MAX];
    int req_count;

    /* 空态引导的悬停/拖入平滑值与"上一帧的悬停结论"。
     * 画布是立即模式：本帧提交的绘制参数要在调用前填好，所以这里用上一帧的
     * 结论驱动本帧画面（延迟一帧，人眼看不出来）。 */
    float empty_hover, empty_drag;
    bool empty_hovered;

    /* 右键菜单当前绑定的视图。菜单开着时用户切了标签，菜单必须收起来——
     * 否则"复制/滚动"会作用到另一份日志上。 */
    cui_logview_view *ctx_view;

    /* 标注：插件表 + 当前会话（插件菜单 / 内容输入对话框）。view 指向当前绑定
     * 视图，视图销毁前必须 annot_session_detach。 */
    annot_plugins plugins;
    annot_session annot;

    /* 状态栏文本。必须活得比本帧长：cui_status_bar_text 只保存指针，
     * 真正绘制发生在 end_frame 之后，那时函数的栈帧早没了。 */
    char stat[LV_STAT_SLOTS][96];
};

/* ============================================================================
 *  三、小工具
 * ==========================================================================*/

/* 往状态栏左侧塞一条提示（格式化）。 */
static void lv_msg(lv_page *p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->message, sizeof p->message, fmt, ap);
    va_end(ap);
}

/* 取路径的最后一段（同时吃 '/' 和 '\\'）：Windows 与 WSL 风格的路径都能用。
 * 末尾如果是分隔符（拖进来一个目录）就先剥掉。 */
static void lv_basename(const char *path, char *out, size_t cap) {
    if (!cap) return;
    if (!path || !path[0]) { out[0] = 0; return; }
    size_t len = strlen(path);
    while (len > 1 && (path[len - 1] == '/' || path[len - 1] == '\\')) len--;
    size_t start = len;
    while (start > 0 && path[start - 1] != '/' && path[start - 1] != '\\') start--;
    size_t n = len - start;
    if (n >= cap) n = cap - 1;
    memcpy(out, path + start, n);
    out[n] = 0;
}

/* 给标签起标题：显示名 + "##" + 键。键在整个会话里不变，改名也不会撞 id。 */
static void lv_name_tab(lv_tab *t, unsigned key) {
    char base[200];
    if (t->path[0]) lv_basename(t->path, base, sizeof base);
    else            snprintf(base, sizeof base, u8"未命名");
    /* 文件名里若自带 "##"，显示会被截断；真实日志文件名几乎不可能出现连续
     * 两个井号，遇到也只是标题短一点，不影响功能。 */
    snprintf(t->title, sizeof t->title, "%s##%u", base, key);
}

/* 字节数的人读形式：B / KB / MB / GB，1024 进制，与资源管理器一致。 */
static void lv_fmt_bytes(unsigned long long v, char *out, size_t cap) {
    if (v < 1024ULL)                    snprintf(out, cap, "%llu B", v);
    else if (v < 1024ULL * 1024ULL)     snprintf(out, cap, "%.1f KB", (double)v / 1024.0);
    else if (v < 1024ULL * 1024ULL * 1024ULL)
                                        snprintf(out, cap, "%.1f MB", (double)v / (1024.0 * 1024.0));
    else                                snprintf(out, cap, "%.2f GB", (double)v / (1024.0 * 1024.0 * 1024.0));
}

/* 计数加千位分隔符。状态栏每帧都在变，没有分隔符的话数字宽度一直跳。 */
static void lv_fmt_count(unsigned long long v, char *out, size_t cap) {
    char raw[32];
    snprintf(raw, sizeof raw, "%llu", v);
    size_t n = strlen(raw), o = 0;
    for (size_t i = 0; i < n && o + 1 < cap; i++) {
        if (i > 0 && (n - i) % 3 == 0) out[o++] = ',';
        out[o++] = raw[i];
    }
    out[o] = 0;
}

/* 已经打开这个路径的标签下标；没有则 -1。路径按字节比较：组件的路径约定就是
 * UTF-8 原样字符串，同一文件从对话框和拖放进来的写法一致。 */
static int lv_find_path(const lv_page *p, const char *path) {
    for (int i = 0; i < p->count; i++)
        if (p->tabs[i].path[0] && strcmp(p->tabs[i].path, path) == 0) return i;
    return -1;
}

/* 追加一个标签（不建视图，视图在 lv_apply 里建）。返回下标，满了返回 -1。 */
static int lv_add_tab(lv_page *p, const char *path) {
    if (p->count >= LV_MAX_TABS) return -1;
    lv_tab *t = &p->tabs[p->count];
    memset(t, 0, sizeof *t);
    if (path && path[0]) snprintf(t->path, sizeof t->path, "%s", path);
    lv_name_tab(t, p->next_key++);
    return p->count++;
}

/* 关掉一个标签：视图进延迟销毁队列，数组左移，选中项跟着修正。
 * 关掉最后一个时自动补一个空标签——页面永远至少有一页，避免"空白画布 +
 * 无处可点"的死胡同。 */
static void lv_close_tab(lv_page *p, int idx) {
    if (idx < 0 || idx >= p->count) return;
    if (p->tabs[idx].view && p->dying_count < LV_MAX_TABS) {
        if (p->annot.view == p->tabs[idx].view) annot_session_detach(&p->annot);
        p->dying[p->dying_count++] = p->tabs[idx].view;
        p->tabs[idx].view = NULL;
    }
    for (int i = idx; i + 1 < p->count; i++) p->tabs[i] = p->tabs[i + 1];
    p->count--;
    if (p->selected > idx) p->selected--;
    if (p->selected >= p->count) p->selected = p->count - 1;
    if (p->count <= 0) {
        p->selected = 0;
        lv_add_tab(p, NULL);   /* 补一个空标签 */
    }
}

/* 把 from 处的标签移到 to（拖动重排的回调）。选中项不用管——cui_doc_tabs 已经
 * 把"选中项跟随移动"算好写回来了。 */
static void lv_move_tab(lv_page *p, int from, int to) {
    if (from < 0 || to < 0 || from >= p->count || to >= p->count || from == to) return;
    lv_tab tmp = p->tabs[from];
    if (from < to) {
        for (int i = from; i < to; i++) p->tabs[i] = p->tabs[i + 1];
    } else {
        for (int i = from; i > to; i--) p->tabs[i] = p->tabs[i - 1];
    }
    p->tabs[to] = tmp;
}

/* 把当前主题推给一个视图。 */
static void lv_theme_view(const lv_page *p, cui_logview_view *v) {
    if (!v) return;
    cui_logview_theme t;
    if (p->light) cui_logview_theme_light(&t);
    else          cui_logview_theme_default(&t);
    cui_logview_view_set_theme(v, &t);
}

/* ============================================================================
 *  四、帧首：把上一帧排队的结构性改动做掉
 * ==========================================================================*/

/* 视图经 annotation_handler 同步回调（Ctrl+Shift+A / Ctrl+M）：打开标注插件菜单。
 * 能收到快捷键的只有当前绘制的标签视图，所以以选中标签为准；弹出位置传 (-1,-1)
 * 表示在真正弹出时取当时指针位置。 */
static void lv_annot_request(void *user, const cui_logview_annotation_request *q) {
    lv_page *p = (lv_page *)user;
    if (!p || !q) return;
    lv_tab *t = (p->selected >= 0 && p->selected < p->count) ? &p->tabs[p->selected] : NULL;
    cui_logview_view *view = t ? t->view : p->ctx_view;
    if (!view) return;
    annot_session_begin(&p->annot, &p->plugins, view, q->request, q->start, q->end, -1, -1);
}

/* 为"有路径但还没有视图"的标签建立视图。失败就记下原因、标签保留——
 * 用户至少能看到是哪个文件打不开，而不是标签莫名消失。 */
static void lv_ensure_view(cui_ctx *ui, lv_page *p, int idx) {
    lv_tab *t = &p->tabs[idx];
    if (t->view || !t->path[0] || t->error) return;

    /* desc 里除了 path 全可省略：字号 15 是日志正文的舒适值（8..48 可用
     * Ctrl+滚轮缩放），其余走默认（控制字符标签、1 MiB 复制上限）。 */
    cui_logview_view_desc desc;
    memset(&desc, 0, sizeof desc);
    desc.path = t->path;
    desc.font_size = 15;

    cui_logview_status st = cui_logview_view_create(ui, &desc, &t->view);
    if (st != CUI_LOGVIEW_OK || !t->view) {
        t->view = NULL;
        t->error = st ? st : CUI_LOGVIEW_INVALID;
        lv_msg(p, "打开失败（%d）：%s", (int)t->error, t->path);
        return;
    }

    lv_theme_view(p, t->view);

    /* 查找历史全程序共用一份：在日志查看器里搜过的词，切到串口面板按 Ctrl+F
     * 也能从下拉里捡回来。对象归配置模块所有，视图只是借用。 */
    cui_logview_view_set_history(t->view, cim_config_history());

    /* 把 11 条正则编成样式 ID 并绑定到视图。失败不销毁视图：正文仍可读，
     * 只是没有高亮，状态栏说明原因。 */
    if (p->rules) {
        st = cui_logview_rules_attach(p->rules, ui, t->view);
        if (st != CUI_LOGVIEW_OK) lv_msg(p, "高亮配置失败（%d）", (int)st);
    }

    /* 串口日志常带 ANSI 颜色转义（尤其 Linux 侧抓的），默认开启 SGR 解析。
     * 纯文本日志不受影响：没有 ESC 就不产生任何区间。 */
    cui_logview_view_set_sgr(t->view, true);
    /* 标注入口（Ctrl+Shift+A / Ctrl+M）经回调交给页面上的标注会话 */
    cui_logview_view_annotation_handler(t->view, lv_annot_request, p);
}

/**
 * @brief 执行上一帧排队的改动：销毁 → 打开 → 建视图 → 推主题。
 *
 * 顺序刻意固定：先销毁再创建，避免"关一个开一个"时同一帧里同时持有新旧两套
 * 后台线程；主题放最后，新建的视图也能一次到位。
 */
static void lv_apply(cui_ctx *ui, lv_page *p) {
    for (int i = 0; i < p->dying_count; i++) {
        if (p->annot.view == p->dying[i]) annot_session_detach(&p->annot);
        cui_logview_view_destroy(p->dying[i]);
    }
    p->dying_count = 0;

    for (int i = 0; i < p->req_count; i++) {
        const char *path = p->req[i];
        int found = lv_find_path(p, path);
        if (found >= 0) {
            /* 已经开着：切过去，不重复打开——同一份文件开两个视图会白占两套
             * 内存映射与两份排版线程。上一次打开失败的话顺手重试一次。 */
            p->selected = found;
            if (p->tabs[found].error) p->tabs[found].error = CUI_LOGVIEW_OK;
            lv_msg(p, p->tabs[found].view ? "已切换到：%s" : "重新打开：%s", path);
            continue;
        }
        /* 优先填进"空标签"（用户刚点了新建），否则追加新标签。 */
        int target = -1;
        for (int k = 0; k < p->count; k++)
            if (!p->tabs[k].path[0]) { target = k; break; }
        if (target < 0) {
            target = lv_add_tab(p, path);
        } else {
            snprintf(p->tabs[target].path, sizeof p->tabs[target].path, "%s", path);
            lv_name_tab(&p->tabs[target], p->next_key++);
            p->tabs[target].error = CUI_LOGVIEW_OK;
        }
        if (target < 0) {
            lv_msg(p, "标签已达上限（%d 个）", LV_MAX_TABS);
            continue;
        }
        p->selected = target;
        lv_msg(p, "已打开：%s", path);
    }
    p->req_count = 0;

    for (int i = 0; i < p->count; i++) lv_ensure_view(ui, p, i);

    if (p->theme_dirty) {
        for (int i = 0; i < p->count; i++) lv_theme_view(p, p->tabs[i].view);
        p->theme_dirty = false;
    }
}

/* ============================================================================
 *  五、拖入文件
 * ==========================================================================*/

/**
 * @brief 收下本帧被拖进窗口的文件。
 *
 * 若当前只有**一个空标签**就把它填满（用户通常是想"在这里打开"）；否则一个
 * 文件一个标签，已开过的直接切过去。
 */
static void lv_handle_drops(cui_ctx *ui, lv_page *p) {
    int n = cui_dropped_file_count(ui);
    if (n <= 0) return;
    int handled = 0;
    for (int i = 0; i < n; i++) {
        const char *path = cui_dropped_file(ui, i);
        if (!path || !path[0]) continue;
        if (lv_find_path(p, path) >= 0) { logview_page_open(p, path); handled++; continue; }
        if (p->count == 1 && !p->tabs[0].path[0]) {
            /* 唯一的空标签：直接填充，不新开 */
            snprintf(p->tabs[0].path, sizeof p->tabs[0].path, "%s", path);
            lv_name_tab(&p->tabs[0], p->next_key++);
            p->tabs[0].error = CUI_LOGVIEW_OK;
            p->selected = 0;
            handled++;
            continue;
        }
        logview_page_open(p, path);   /* 排队，下一帧建视图 */
        handled++;
    }
    if (handled == 1) lv_msg(p, "正在打开：%s", cui_dropped_file(ui, 0));
    else if (handled > 1) lv_msg(p, "已接收 %d 个文件", handled);
}

/* ============================================================================
 *  六、空态引导（还没打开文件的标签）
 * ----------------------------------------------------------------------------
 *  一块虚线圆角框 + 图标 + 两行文字，整块就是点击目标：点它弹系统文件对话框，
 *  也可以直接把文件拖进来。本工程这份 CUI 没带 cui_dropzone 的实现，自己画
 *  更可控，虚线框在深色主题下也比实线框更清楚。
 * ==========================================================================*/

/* 画一段虚线（相位延续），供虚线圆角框使用。 */
static void lv_dash_line(cui_ctx *ui, cui_vec2 a, cui_vec2 b, float th, cui_color c,
                         float dash, float gap, float *phase) {
    float dx = b.x - a.x, dy = b.y - a.y;
    float len = sqrtf(dx * dx + dy * dy);
    if (len <= 0) return;
    float ux = dx / len, uy = dy / len;
    float pos = 0, period = dash + gap;
    while (pos < len) {
        float in = fmodf(*phase, period);
        float seg = (in < dash ? dash - in : period - in);
        if (seg > len - pos) seg = len - pos;
        if (in < dash) {
            /* 落在"实线"相位里：画出这一段 */
            cui_draw_line(ui,
                          (cui_vec2){ a.x + ux * pos, a.y + uy * pos },
                          (cui_vec2){ a.x + ux * (pos + seg), a.y + uy * (pos + seg) },
                          th, c);
        }
        pos += seg;
        *phase += seg;
    }
}

/* 虚线圆角矩形：直边按虚线走，四个角用小段圆弧逼近；虚线相位连贯，转角处
 * 不会突然出现一段实线或一个大空档。 */
static void lv_dashed_rrect(cui_ctx *ui, cui_rect r, float rad, cui_color c,
                            float th, float dash, float gap) {
    rad = CUI_MIN(rad, CUI_MIN(r.w, r.h) * 0.5f);
    float x0 = r.x + th * 0.5f, y0 = r.y + th * 0.5f;
    float x1 = r.x + r.w - th * 0.5f, y1 = r.y + r.h - th * 0.5f;
    float phase = 0;

    lv_dash_line(ui, (cui_vec2){ x0 + rad, y0 }, (cui_vec2){ x1 - rad, y0 }, th, c, dash, gap, &phase);

    struct { float cx, cy, a0; } corners[4] = {
        { x1 - rad, y0 + rad, -LV_PI * 0.5f },   /* 右上 */
        { x1 - rad, y1 - rad, 0 },                /* 右下 */
        { x0 + rad, y1 - rad, LV_PI * 0.5f },    /* 左下 */
        { x0 + rad, y0 + rad, LV_PI },           /* 左上 */
    };
    for (int k = 0; k < 4; k++) {
        /* 90° 的角：按 1.5 点弧长切成小段。注意"角度"与"弧长"是两回事——
         * 角度是 PI/2，弧长是 rad * PI/2；虚线相位按弧长推进，画弧按角度推进。 */
        float span = LV_PI * 0.5f;
        float arc = rad * span;
        int steps = (int)(arc / 1.5f);
        if (steps < 1) steps = 1;
        float dstep = span / (float)steps;   /* 每段的角度 */
        float dlen = arc / (float)steps;     /* 每段的弧长 */
        for (int s = 0; s < steps; s++) {
            if (fmodf(phase, dash + gap) < dash) {
                float a0 = corners[k].a0 + dstep * (float)s;
                cui_draw_arc(ui, (cui_vec2){ corners[k].cx, corners[k].cy }, rad,
                             a0, a0 + dstep, th, c);
            }
            phase += dlen;
        }
        /* 角后面接的那条直边（最后一段不画：它会回到上边起点） */
        if (k == 0)
            lv_dash_line(ui, (cui_vec2){ x1, y0 + rad }, (cui_vec2){ x1, y1 - rad }, th, c, dash, gap, &phase);
        else if (k == 1)
            lv_dash_line(ui, (cui_vec2){ x1 - rad, y1 }, (cui_vec2){ x0 + rad, y1 }, th, c, dash, gap, &phase);
        else if (k == 2)
            lv_dash_line(ui, (cui_vec2){ x0, y1 - rad }, (cui_vec2){ x0, y0 + rad }, th, c, dash, gap, &phase);
    }
}

/* 空态画布的绘制参数。构建期填好，绘制期只读（画布按值拷贝进帧内存）。 */
typedef struct {
    const char *title;    /* 主标题 */
    const char *desc;     /* 副标题 */
    float drag;           /* 有文件正被拖动时的平滑值 0..1 */
    float hover;          /* 鼠标悬停的平滑值 0..1 */
    cui_color accent;
} lv_empty_paint;

/* 在 (cx, cy) 处居中画一行字。cui_draw_text 的 pos 是**行顶**，所以要减半行高；
 * 行高取 cui_measure_text 的真实值，不能凭字号猜。 */
static void lv_text_centered(cui_ctx *ui, cui_font f, float size, float cx, float cy,
                             cui_color c, const char *text) {
    if (!text || !text[0]) return;
    cui_text_metrics m = cui_measure_text(ui, f, size, text, -1);
    cui_draw_text(ui, f, size, (cui_vec2){ cx - m.width * 0.5f, cy - m.height * 0.5f }, c, text, -1);
}

static void lv_paint_empty(cui_ctx *ui, cui_rect r, void *user) {
    lv_empty_paint *p = user;
    if (r.w <= 2 || r.h <= 2) return;

    /* 内容区底色：与日志正文一致，从空态切到正文时不会闪一下 */
    cui_draw_rect(ui, r, CUI_CORNERS(0), LV_C(ui, BACKGROUND));

    /* 虚线框：内缩 32，最大 560×240，始终居中 */
    float w = CUI_MIN(r.w - 64.0f, 560.0f);
    float h = CUI_MIN(r.h - 64.0f, 240.0f);
    if (w < 180) w = CUI_MAX(80.0f, r.w - 24.0f);
    if (h < 110) h = CUI_MAX(64.0f, r.h - 24.0f);
    cui_rect box = { r.x + (r.w - w) * 0.5f, r.y + (r.h - h) * 0.5f, w, h };

    float k = CUI_MAX(p->hover, p->drag);
    /* 底色：平时是表面色，悬停/拖入时向强调色偏一点 */
    cui_draw_rect(ui, box, CUI_CORNERS(12), cui_mix(LV_C(ui, SURFACE), p->accent, 0.10f * k));

    /* 虚线：平时是普通边框色，悬停提亮，拖入时整圈变强调色 */
    cui_color edge = cui_mix(LV_C(ui, BORDER_STRONG), p->accent, p->drag);
    lv_dashed_rrect(ui, box, 12, cui_alpha(edge, 0.55f + 0.45f * k), 1.4f, 6, 5);

    /* 图标：一行大图标，居中偏上 */
    float icon = 38;
    cui_rect ir = { box.x + (box.w - icon) * 0.5f, box.y + 40, icon, icon };
    cui_draw_icon(ui, p->drag > 0.5f ? CUI_CODICON_CLOUD_UPLOAD : CUI_CODICON_FILE, ir, icon,
                  cui_mix(LV_C(ui, TEXT_MUTED), p->accent, k));

    /* 两行文字：主标题（中等字号）+ 说明（小字号、次要色） */
    float cx = box.x + box.w * 0.5f;
    float fh = cui_measure_text(ui, CUI_FONT_MEDIUM, 15, p->title, -1).height;
    float title_cy = ir.y + icon + 20 + fh * 0.5f;
    lv_text_centered(ui, CUI_FONT_MEDIUM, 15, cx, title_cy,
                     cui_mix(LV_C(ui, FOREGROUND), p->accent, p->drag), p->title);
    lv_text_centered(ui, CUI_FONT_BODY, 12, cx, title_cy + fh * 0.5f + 14,
                     LV_C(ui, TEXT_MUTED), p->desc);
}

/* 弹系统文件对话框并取路径（实现在第七节，空态与 Ctrl+O 共用）。 */
static bool lv_pick_file(char *path, size_t cap);

/* 空标签的内容区：画布 + 点击打开。 */
static void lv_draw_empty(cui_ctx *ui, lv_page *p, lv_tab *t) {    /* 用上一帧的结论画这一帧，再更新给下一帧（画布参数必须调用前填好） */
    p->empty_hover += ((p->empty_hovered ? 1.0f : 0.0f) - p->empty_hover) * 0.20f;
    float drag_target = cui_file_drag_active(ui) ? 1.0f : 0.0f;
    p->empty_drag += (drag_target - p->empty_drag) * 0.30f;

    lv_empty_paint pd;
    memset(&pd, 0, sizeof pd);
    if (t->error) {
        pd.title = "无法打开这个文件";
        pd.desc  = "文件可能不存在、被占用，或不是文本文件";
    } else {
        pd.title = "打开或拖入日志文件";
        pd.desc  = "支持 log / txt 与任意文本；点击这里选择文件";
    }
    pd.drag = p->empty_drag;
    pd.hover = p->empty_hover;
    pd.accent = LV_C(ui, ACCENT);

    cui_canvas_opts co;
    memset(&co, 0, sizeof co);
    co.focusable = true;
    cui_canvas_result cr = cui_canvas_ex(ui, "logview/empty", CUI_FILL, CUI_FILL,
                                         lv_paint_empty, &pd, sizeof pd, &co);
    p->empty_hovered = cr.hovered;

    if (cr.hovered) cui_set_cursor(ui, CUI_CURSOR_HAND);

    if (cr.clicked) {
        /* 点击 → 系统文件对话框；选中的文件填进这个标签（下一帧建视图） */
        char path[LV_PATH_MAX];
        if (lv_pick_file(path, sizeof path)) {
            int found = lv_find_path(p, path);
            if (found >= 0 && &p->tabs[found] != t) {
                /* 已有别的标签开着同一个文件：切过去，本空标签保持空着 */
                p->selected = found;
                lv_msg(p, "已切换到：%s", path);
            } else {
                snprintf(t->path, sizeof t->path, "%s", path);
                lv_name_tab(t, p->next_key++);
                t->error = CUI_LOGVIEW_OK;
                lv_msg(p, "已打开：%s", path);
            }
        }
    }
}

/* ============================================================================
 *  七、文件选择
 * ----------------------------------------------------------------------------
 *  页面没有工具栏了，弹系统对话框的地方只剩两处：空态引导（填进当前空标签）
 *  与 Ctrl+O（新开标签）。两边都先走这里拿路径。
 * ==========================================================================*/
static bool lv_pick_file(char *path, size_t cap) {
    cui_file_dialog_opts o;
    memset(&o, 0, sizeof o);
    o.title = "打开日志文件";
    o.kind = CUI_FILE_OPEN;
    o.filter_name = "日志文件";
    o.filter = "log;txt;log.*";   /* 以 ';' 分隔的扩展名 */
    path[0] = 0;
    return cui_app_file_dialog(NULL, &o, path, (int)cap) && path[0];
}

/* Ctrl+O：选中的文件走打开队列，在（空标签或新标签）里开。 */
static void lv_shortcuts(cui_ctx *ui, lv_page *p) {
    if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_O)) {
        char path[LV_PATH_MAX];
        if (lv_pick_file(path, sizeof path)) logview_page_open(p, path);
    }
}

/* ============================================================================
 *  八、状态栏
 * ----------------------------------------------------------------------------
 *  左：最近一次操作提示。右：当前标签的运行状态（光标位置/字节/行数/索引/
 *  字号/同词）。
 *  所有文本都写进 p->stat 槽位——cui_status_bar_text 只保存指针，真正绘制在
 *  end_frame 之后，函数的栈帧那时已经没了。
 * ==========================================================================*/
static void lv_status(cui_ctx *ui, lv_page *p) {
    lv_tab *t = (p->selected >= 0 && p->selected < p->count) ? &p->tabs[p->selected] : NULL;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .bg = cui_surface_sidebar(ui)) {
        cui_status_bar(ui, "logview/status", .no_border = false) {
            cui_status_bar_text(ui, p->message[0] ? p->message : "就绪", .icon = CUI_CODICON_INFO);
            cui_status_bar_spacer(ui);

            if (!t || !t->view) {
                /* 空态/失败态：没有运行状态可报，只报标签数与原因 */
                if (t && t->error) {
                    cui_status_bar_text(ui, "打开失败", .tone = CUI_TONE_DANGER);
                } else {
                    cui_status_bar_text(ui, "未打开文件");
                }
                if (p->count > 1) {
                    snprintf(p->stat[0], sizeof p->stat[0], u8"%d 个标签页", p->count);
                    cui_status_bar_item(ui, p->stat[0]);
                }
            } else {
                /* 本帧的 draw 已经跑过（状态栏在正文之后），读到的就是本帧状态 */
                cui_logview_view_state st;
                memset(&st, 0, sizeof st);
                cui_logview_view_get_state(t->view, &st);

                /* 顺序按"宽度变化频率"排：光标位置最左，宽度会涨的字节数最右。
                 * 光标一动行列就得跟着变，它右侧的格一涨就会把它左右推。
                 * 文字会变的格都带 "###稳定 key"：控件 id 取自标签文字，
                 * 不带 key 每变一次 id 就换一个，悬停与提示气泡的计时全部重来。 */

                /* 光标位置。行列取 caret_hint：行号索引还没扫到时它返回 false，
                 * 整项先不出现，不显示猜出来的行号；光标滚出视口后沿用上次的值
                 * （否则"点一下回到光标"的入口正好在最需要它的时候消失）。
                 * 已选择按原文字节计，与文件大小、复制上限同一单位；行尾 CR 由
                 * view 减掉——它是零宽字素，End/拖到行尾会把它圈进选区，
                 * 但用户眼里没有这个字，算进去只会让人以为选多了。
                 * 点击把光标所在行居中显示（不动光标、不改选区）。 */
                {
                    uint64_t line = 0, col = 0;
                    if (cui_logview_view_caret_hint(t->view, &line, &col)) {
                        uint64_t sel = st.selection_bytes;
                        if (sel)
                            snprintf(p->stat[5], sizeof p->stat[5],
                                     u8"行%llu, 列%llu (已选择%llu)###logview.bar.caret",
                                     (unsigned long long)line, (unsigned long long)col,
                                     (unsigned long long)sel);
                        else
                            snprintf(p->stat[5], sizeof p->stat[5],
                                     u8"行%llu, 列%llu###logview.bar.caret",
                                     (unsigned long long)line, (unsigned long long)col);
                        if (cui_status_bar_item(ui, p->stat[5],
                                                .tooltip = "光标位置\n点击把光标所在行居中显示"))
                            cui_logview_view_reveal_center(t->view, st.caret);
                    }
                }

                cui_logview_search_state occ;
                memset(&occ, 0, sizeof occ);
                cui_logview_view_occurrence_state(t->view, &occ);
                if (occ.count > 0) {
                    char num[48];
                    lv_fmt_count((unsigned long long)occ.count, num, sizeof num);
                    snprintf(p->stat[4], sizeof p->stat[4], u8"%s 处同词###logview.bar.occ", num);
                    cui_status_bar_item(ui, p->stat[4]);
                }

                /* 字号：点这一格向上弹一个气泡，里面是一个可左右拖动的 scrub。
                 * 组件把字号夹在 8..24（cui_logview_view_font_size），scrub
                 * 也用同一区间——否则拖到 48 却只生效到 24，看着像"拖不动"。 */
                snprintf(p->stat[3], sizeof p->stat[3], "%.0f px###logview.bar.font",
                         st.requested_size);
                if (cui_status_bar_item(ui, p->stat[3],
                                        .tooltip = "字体大小\n点击调整（可左右拖动）")) {
                    /* 用当前生效值播种：气泡每次重新打开都从"现在是多少"开始。
                     * requested_size 在首帧排版前是 0，退回组件的默认 15。 */
                    p->font_draft = st.requested_size > 0 ? st.requested_size : 15;
                    cui_popover_toggle(ui, LV_FONT_POP);
                }
                /* 气泡紧跟在触发它的那一格之后构建：cui_popover 的锚点是
                 * ui->last_id，隔到别处调用就会锚到最后一个节点上去。
                 * 浮层是独立根节点（CUI_NF_FLOATING），不影响状态栏的排版预算。
                 * plain：里面只有一个 cui_scrub，它自己就有边框——再套一层浮层
                 * 面板就是两层框，圆角还对不上，看着像多了一圈。 */
                cui_popover(ui, LV_FONT_POP, .placement = CUI_PLACE_TOP_END, .plain = true) {
                    float size = p->font_draft > 0 ? p->font_draft : st.requested_size;
                    if (cui_scrub(ui, "字号", &size, 8, 24,
                                  .step = 1, .format = "%.0f", .suffix = "px")) {
                        p->font_draft = size;
                        cui_logview_view_font_size(t->view, size);
                    } else {
                        p->font_draft = size;
                    }
                }

                /* 索引进度：只在没完成时出现，避免常驻噪音 */
                if (!st.index_complete && st.layout_total > 0) {
                    double k = (double)st.layout_completed / (double)st.layout_total;
                    cui_status_bar_progress(ui, (float)k, .label = "索引", .width = 56);
                }

                lv_fmt_bytes((unsigned long long)st.size, p->stat[1], sizeof p->stat[1]);
                snprintf(p->stat[0], sizeof p->stat[0], u8"字节 %s###logview.bar.size", p->stat[1]);
                cui_status_bar_item(ui, p->stat[0], .tooltip = "文件大小");
            }
        }
    }
}

/* ============================================================================
 *  九、标签条
 * ==========================================================================*/

/* 把标签数组喂给 cui_doc_tabs，并把它的"关闭 / 移动 / 新建"结果落回自己的数组。 */
static void lv_tabs(cui_ctx *ui, lv_page *p) {
    cui_doc_tab tabs[LV_MAX_TABS];
    memset(tabs, 0, sizeof tabs);
    for (int i = 0; i < p->count; i++) {
        tabs[i].title = p->tabs[i].title;
        tabs[i].icon = CUI_ICON_FILE_TEXT;
        tabs[i].tooltip = p->tabs[i].path[0] ? p->tabs[i].path : "空白标签页";
        tabs[i].dirty = false;
    }
    int sel_before = p->selected;
    int sel = p->selected;
    /* new_tab：条带末尾画 ＋（Chrome 式，紧贴最后一个标签，挤满时贴右缘不消失） */
    cui_doc_tabs_result r = cui_doc_tabs(ui, "logview/tabs", tabs, p->count, &sel,
                                         .shortcuts = true, .new_tab = true);
    p->selected = sel;
    if (p->selected < 0 && p->count > 0) p->selected = 0;

    /* 切了标签：字号气泡讲的是上一条日志的字号，留着会去改新标签。
     * 关标签同理（selected 也会变），所以只看选中项有没有变。
     * 先问 is_open 再 close：close 会给不存在的浮层建状态，没必要。 */
    if (p->selected != sel_before && cui_popover_is_open(ui, LV_FONT_POP))
        cui_popover_close(ui, LV_FONT_POP);

    /* 先移动再关闭：若同一帧里两件事都发生（拖动落点 + x 关闭），按"先摆好
     * 位置、再删"处理，关闭的下标才是移动后的真实下标。新建放最后：关闭
     * 最后一个标签时会自动补一个空标签，此时"新建"落在那之后才符合直觉。 */
    if (r.move_from >= 0) lv_move_tab(p, r.move_from, r.move_to);
    if (r.close >= 0) lv_close_tab(p, r.close);
    if (r.new_tab) {
        int idx = lv_add_tab(p, NULL);
        if (idx < 0) lv_msg(p, "标签已达上限（%d 个）", LV_MAX_TABS);
        else { p->selected = idx; lv_msg(p, "已新建空白标签页"); }
    }
}

/* ============================================================================
 *  十、右键菜单
 * ----------------------------------------------------------------------------
 *  正文是自绘画布（cui_canvas），内部没有任何子控件可以命中，所以不能直接用
 *  cui_context_menu 的"右键落在上一个组件上"判定。这里自己判定：
 *
 *      ① 正文组件的**上一帧矩形**（cui_get_rect）就是命中区域；
 *      ② 本帧刚按下右键且指针在其中 → cui_context_menu_open_at 定位到鼠标；
 *      ③ 之后每帧 cui_context_menu_begin_at 填项（弹层归 CUI 管：点外面、
 *         Esc、选完一项都会自己关）。
 *
 *  菜单项：复制（无选区时禁用）、查找、展开查找结果（无命中时禁用）、分隔线、
 *  滚动到顶部、滚动到底部、自动适配。每一项都配了含义对应的 codicon 图标。
 *
 *  自动适配的含义：本组件按窗口宽度自动折行，所以"适配"就是让字号跟着窗口
 *  宽度走——宽窗口放大到更易读，窄窗口缩小以减少折行。以 15 px / 900 DIP
 *  为基准线性换算，结果夹在 8..30 之间（与 Ctrl+滚轮的可调范围一致）。
 * ==========================================================================*/
#define LV_CTX_ID "logview/context"

/**
 * @brief 正文的右键菜单：定位、填充、分派。
 *
 * @param body_id   正文画布在本帧 id 栈下的 id（与 view_draw 内部一致）
 * @param right_hit 本帧右键是否落在正文里（调用方已用上一帧矩形判定）
 */
static void lv_context_menu(cui_ctx *ui, lv_page *p, lv_tab *t, cui_id body_id, bool right_hit) {
    if (!t || !t->view) return;

    /* 换了标签：菜单说的"复制/滚动"已经是别的正文了，收掉 */
    if (p->ctx_view && p->ctx_view != t->view) {
        cui_popover_close(ui, LV_CTX_ID);
        p->ctx_view = NULL;
    }

    if (right_hit) {
        cui_vec2 m = cui_mouse_pos(ui);
        cui_context_menu_open_at(ui, LV_CTX_ID, m.x, m.y);
        p->ctx_view = t->view;
    }
    if (!cui_context_menu_begin_at(ui, LV_CTX_ID)) return;

    /* 选区判定：anchor 与 caret 都来自组件（交互产生的选区一定按字素边界，
     * 这里只比较两个值，不需要知道边界在哪）。 */
    cui_logview_view_state st;
    memset(&st, 0, sizeof st);
    cui_logview_view_get_state(t->view, &st);
    bool has_selection = st.anchor != st.caret;

    if (cui_menu_item(ui, "复制", .icon = CUI_CODICON_COPY, .shortcut = "Ctrl+C",
                      .disabled = !has_selection)) {
        cui_logview_status cs = cui_logview_view_copy(t->view);
        if (cs == CUI_LOGVIEW_OK || cs == CUI_LOGVIEW_PENDING) lv_msg(p, "已复制选中内容");
        else if (cs == CUI_LOGVIEW_LIMIT)                 lv_msg(p, "选区超过单次复制上限");
        else                                             lv_msg(p, "复制失败（%d）", (int)cs);
    }
    if (cui_menu_item(ui, "查找", .icon = CUI_CODICON_SEARCH, .shortcut = "Ctrl+F")) {
        /* 与 Ctrl+F 同一条路径：有选区时后台读入选区填进查询框并开始搜索，
         * 没有选区时只展开查找栏（函数内部处理两种情况）。 */
        cui_logview_view_search_open_selection(t->view);
        lv_msg(p, "查找");
    }
    if (cui_menu_item(ui, "标注", .icon = CUI_CODICON_EDIT, .shortcut = "Ctrl+Shift+A",
                      .disabled = !has_selection)) {
        uint64_t sel0 = st.anchor < st.caret ? st.anchor : st.caret;
        uint64_t sel1 = st.anchor < st.caret ? st.caret : st.anchor;
        cui_vec2 mm = cui_mouse_pos(ui);
        annot_session_begin(&p->annot, &p->plugins, t->view, 0, sel0, sel1, mm.x, mm.y);
    }
    /* 展开结果面板：与"在命中上 Ctrl+单击"完全同一效果，只是锚点取最近匹配，
     * 不需要用户先把鼠标移到某条命中上。没有有效条件/还没命中时置灰。
     * 快捷键栏写"Ctrl+单击"：它组合的是鼠标不是按键，所以不进 cui_shortcut，
     * 只在菜单里把这个手势说明白（与串口页一致）。 */
    if (cui_menu_item(ui, "展开查找结果", .icon = CUI_CODICON_LIST_UNORDERED,
                      .shortcut = "Ctrl+单击",
                      .disabled = !cui_logview_view_search_peek_ready(t->view))) {
        if (cui_logview_view_search_peek(t->view) == CUI_LOGVIEW_OK)
            lv_msg(p, "已展开最近匹配附近的结果");
        else
            lv_msg(p, "没有可展开的查找结果");
    }

    cui_menu_separator(ui);

    /* 顶部：reveal(0) 让后台从文件头重排；底部：reveal(末尾, tail) 直接切到
     * "持续跟随末尾"，两处都不依赖已缓存的范围，大文件同样一步到位。 */
    if (cui_menu_item(ui, "滚动到顶部", .icon = CUI_CODICON_ARROW_UP)) {
        cui_logview_view_reveal(t->view, 0, false);
        lv_msg(p, "已滚动到顶部");
    }
    if (cui_menu_item(ui, "滚动到底部", .icon = CUI_CODICON_ARROW_DOWN)) {
        cui_logview_view_reveal(t->view, UINT64_MAX, true);
        lv_msg(p, "已滚动到底部");
    }

    cui_context_menu_end(ui);
}

/* ============================================================================
 *  十一、对外接口
 * ==========================================================================*/

lv_page *logview_page_create(bool light) {
    lv_page *p = (lv_page *)calloc(1, sizeof *p);
    if (!p) return NULL;

    /* 业务规则随页面一起建、一起销：它只服务日志视图，没有第二个使用者。
     * 失败说明某条 pattern 写错了，属于开发期错误——打个提示，页面仍可显示
     * 纯文本（没有高亮），不因此拒绝启动。 */
    char error[256] = {0};
    if (logview_shared_rules_create(&p->rules, error, sizeof error) != CUI_LOGVIEW_OK) {
        p->rules = NULL;
        fprintf(stderr, u8"高亮规则编译失败：%s\n", error);
    }

    p->light = light;
    p->selected = 0;
    annot_plugins_init(&p->plugins);
    annot_session_init(&p->annot, &p->plugins, "logview/annot/menu");
    /* 插件状态在页面创建时加载，不留给第一次打开菜单的绘制帧 */
    annot_plugin_count(&p->plugins);
    lv_msg(p, "拖入日志文件，或点击空白处打开");
    /* 起始就有一个空标签：用户永远有个可以点的落点，不用先点"新建" */
    lv_add_tab(p, NULL);
    return p;
}

void logview_page_open(lv_page *p, const char *path) {
    if (!p || !path || !path[0]) return;
    if (p->req_count >= (int)(sizeof p->req / sizeof p->req[0])) {
        lv_msg(p, "打开请求过多，已忽略：%s", path);
        return;
    }
    snprintf(p->req[p->req_count], sizeof p->req[0], "%s", path);
    p->req_count++;
}

void logview_page_draw(cui_ctx *ui, lv_page *p) {
    if (!p) return;
    lv_shortcuts(ui, p);
    lv_apply(ui, p);
    lv_handle_drops(ui, p);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        lv_tabs(ui, p);

        /* 正文：本帧选中的标签。空标签画引导，有视图画日志。 */
        lv_tab *t = (p->selected >= 0 && p->selected < p->count) ? &p->tabs[p->selected] : NULL;
        if (!t) {
            /* 正常不会到这里（lv_close_tab 会补一页），防御性分支：留白总比崩好 */
            cui_spacer(ui);
        } else if (t->view) {
            /* 右键命中判定用**上一帧**矩形（与 CUI 内部命中测试同一套规则）；
             * 本帧矩形要等 draw 提交后才能取到。 */
            cui_id body = cui_make_id(ui, "logview/body");
            cui_rect br = cui_get_rect(ui, body);
            cui_vec2 m = cui_mouse_pos(ui);
            bool right_hit = cui_mouse_clicked(ui, CUI_MOUSE_RIGHT) &&
                             m.x >= br.x && m.x < br.x + br.w &&
                             m.y >= br.y && m.y < br.y + br.h;
            /* 一个视图每帧只能画一次；id 固定，滚动与查找状态都挂在上面 */
            cui_logview_view_draw(ui, "logview/body", t->view, CUI_FILL, CUI_FILL);
            lv_context_menu(ui, p, t, body, right_hit);
        } else {
            lv_draw_empty(ui, p, t);
        }

        lv_status(ui, p);
    }
    /* 标注插件菜单 / 标注内容输入对话框（浮层，挂在页这一层统一画） */
    annot_session_draw(ui, &p->annot);
}

void logview_page_destroy(lv_page *p) {
    if (!p) return;
    /* 主循环已经退出，不在帧内，可以立刻销毁 */
    annot_session_detach(&p->annot);
    for (int i = 0; i < p->count; i++)
        if (p->tabs[i].view) cui_logview_view_destroy(p->tabs[i].view);
    for (int i = 0; i < p->dying_count; i++) cui_logview_view_destroy(p->dying[i]);
    /* 规则对象在 view 之后释放：attach 时视图登记了它的样式码指针 */
    if (p->rules) cui_logview_rules_destroy(p->rules);
    annot_plugins_free(&p->plugins);
    free(p);
}

bool logview_page_light(const lv_page *p) { return p ? p->light : false; }

void logview_page_set_light(lv_page *p, bool light) {
    if (!p || p->light == light) return;
    p->light = light;
    /* 视图的配色在下一帧帧首统一推（lv_apply）：本帧正文按新配色画、
     * 而 CUI 令牌还是旧的，会出现半深半浅的一帧。 */
    p->theme_dirty = true;
}

int logview_page_tab_count(const lv_page *p) { return p ? p->count : 0; }

bool logview_page_reload_rules(cui_ctx *ui, lv_page *p) {
    if (!p || !ui) return false;
    char error[256] = {0};
    cui_logview_rules *fresh = NULL;
    if (logview_shared_rules_create(&fresh, error, sizeof error) != CUI_LOGVIEW_OK || !fresh) {
        fprintf(stderr, u8"高亮规则编译失败，继续用旧的：%s\n", error);
        return false;
    }
    /* 先把所有还活着的视图接到新表上，再释放旧表：视图里存的是规则对象的裸
     * 指针（painter 与 lexer 回调的 user），顺序反了就是 use-after-free。
     * 延迟销毁队列里的视图也得接——它们下一帧帧首才会被 destroy，中间照样被
     * 引用着。 */
    bool all = true;
    for (int i = 0; i < p->count; i++)
        if (p->tabs[i].view && cui_logview_rules_attach(fresh, ui, p->tabs[i].view) != CUI_LOGVIEW_OK)
            all = false;
    for (int i = 0; i < p->dying_count; i++)
        if (p->dying[i] && cui_logview_rules_attach(fresh, ui, p->dying[i]) != CUI_LOGVIEW_OK)
            all = false;
    if (!all) {
        /* 有视图没接上：旧表不能放（它可能还被那个视图指着），只能留着不释放。
         * 泄漏一个几 KB 的规则对象，比踩悬垂指针好；这种失败本身就不该发生。 */
        lv_msg(p, u8"高亮规则切换不完整，暂时沿用旧规则");
        return false;
    }
    if (p->rules) cui_logview_rules_destroy(p->rules);
    p->rules = fresh;
    lv_msg(p, u8"高亮规则已按配置更新");
    return true;
}
