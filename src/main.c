/* ============================================================================
 *  gui/main.c —— CIMTools 主程序：日志查看界面
 * ----------------------------------------------------------------------------
 *  一、这个文件负责什么
 * ----------------------------------------------------------------------------
 *  它只是一层"外壳"：按钮栏 + 状态栏 + 一块画布。真正的日志渲染、排版线程、
 *  文件映射、搜索索引、备注、悬停，全部在 widget/cui_logview* 里，这里只做
 *  三件事：
 *
 *      ①  把用户操作翻译成组件调用（打开 / 重新加载 / 搜索 / 首行 / 末尾）
 *      ②  每帧调一次 cui_logview_view_draw()，把宽高交给 CUI 布局
 *      ③  读回组件状态，拼成一行可读的诊断信息
 *
 *  之所以刻意保持"薄"：日志组件的正确性靠它自己的测试保证（widget/tests/
 *  test_logview.c），UI 层每多一行逻辑，就多一处需要跟着组件改的地方。
 *
 *  二、与 logview 原 demo 的差异
 * ----------------------------------------------------------------------------
 *      · **不默认打开示例文件**。启动后是空态，只显示一句提示；
 *        想直接打开可以给它一个命令行路径。
 *      · 去掉了 --smoke / --smoke-search / 自动截图那套自检脚手架
 *        （那是给 demo 做布局自动验证用的，不是用户功能）。
 *      · 换文件/重新加载改成"下一帧生效"的延迟替换，理由见第五条。
 *      · 规则表用指定初始化器，字段顺序不再依赖结构体定义顺序。
 *
 *  三、启动流程
 * ----------------------------------------------------------------------------
 *      cui_app_create              建窗口（深色主题，1200×800）
 *        ↓
 *      cui_logview_rules_create    编译 11 条业务正则（失败就退出并打印原因）
 *        ↓
 *      中文字体                    把 CUI_FONT_BODY/MEDIUM 换成微软雅黑，
 *                                  否则按钮和状态栏里的中文会缺字
 *        ↓
 *      解析命令行                  可选路径 + --light
 *        ↓
 *      主循环                      每帧 draw()
 *
 *  四、帧内顺序（很重要）
 * ----------------------------------------------------------------------------
 *      apply_pending()      ← 先把上一帧排队的换文件动作做掉
 *      按钮栏 / 提示行       ← 用户点击在这里设置 pending
 *      cui_logview_view_draw()  ← 画正文（内部含 poll → 绘制 → 输入处理）
 *      状态栏               ← 必须在 draw **之后**读，否则拿到的是上一帧的数
 *
 *  五、为什么换文件要"延迟到下一帧"
 * ----------------------------------------------------------------------------
 *  组件契约写得很明确：一个 view 每帧只能绘制一次，并且必须在本帧
 *  cui_end_frame 之后才能销毁。按钮回调发生在布局过程中 —— 此刻本帧还没结束，
 *  被销毁的 view 上一帧提交的绘制数据可能仍被引用。
 *
 *  所以这里不在点击时直接销毁，而是记下路径，下一帧的开头（上一帧已彻底结束、
 *  本帧还没绘制任何东西）再替换。代价是点击后有一帧的视觉延迟（16 ms，看不出），
 *  换来的是彻底避开"在布局中途释放节点"这类最难查的崩溃。
 * ==========================================================================*/

#include <cui/cui.h>
#include <cui/cui_app.h>

#include "cui_logview.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>   /* CommandLineToArgvW：按 UTF-16 取命令行，中文路径不乱码 */
#endif

/* ============================================================================
 *  一、业务规则表（宿主提供，组件只负责编译与绘制）
 * ----------------------------------------------------------------------------
 *  这 11 条规则覆盖了串口/嵌入式日志里最常见的记号：
 *
 *      时间戳 [12:34:56.789]     灰   最不抢眼，但保留结构
 *      浮点数 / 科学计数法        绿   ADC、温度、电压
 *      MAC 地址 AA:BB:CC:DD:EE:FF 青   蓝牙/WiFi 调试
 *      "引号字符串"              青绿 AT 命令与响应
 *      0x 十六进制               紫   寄存器值
 *      十六进制字节串            橙   收发的原始帧
 *      长十六进制串              蓝   CRC / 句柄 / 地址
 *      普通整数                  蓝   计数、状态码
 *      info / debug / error      黄/蓝/红 日志级别
 *
 *  字段：pattern / regex / foreground / background / bold / italic / underline
 *        / background_set / fixed_background
 *  只写前四个就够了，其余零初始化即为"不加粗、不斜体、不换背景"。
 *
 *  注意 regex=false 表示"区分大小写的字面量"（不是正则），info/debug/error
 *  这三条故意用字面量 —— 日志级别通常就是小写，字面量比正则快一个数量级。
 * ==========================================================================*/
static const cui_logview_rule k_rules[] = {
    /* 时间戳：[12:34:56.789] —— 灰色，让眼睛能快速跳过 */
    {.pattern = "\\[\\d{2}:\\d{2}:\\d{2}\\.\\d{3}\\]", .regex = true, .foreground = 0x666678},
    /* 浮点数与科学计数法：1.23e-5 */
    {.pattern = "\\d*\\.\\d+([eE][-+]?\\d+)?", .regex = true, .foreground = 0x2e7d32},
    /* MAC 地址：AA:BB:CC:DD:EE:FF */
    {.pattern = "[0-9a-fA-F]{2}(:[0-9a-fA-F]{2}){5}", .regex = true, .foreground = 0x008c64},
    /* 双引号串：AT 命令与模组响应 */
    {.pattern = "\"\\S+?\"", .regex = true, .foreground = 0x009688},
    /* 0x 前缀的十六进制常量 */
    {.pattern = "0[xX][0-9a-fA-F]+", .regex = true, .foreground = 0xcc31c9},
    /* 空格分隔的十六进制字节串：收发的原始帧 */
    {.pattern = "\\b([0-9a-fA-F]{2}\\s)+([0-9a-fA-F]{2})", .regex = true, .foreground = 0xff9800},
    /* 4 位以上的十六进制串：CRC、句柄、地址 */
    {.pattern = "\\b[0-9a-fA-F]{4,}\\b", .regex = true, .foreground = 0x3680af},
    /* 普通十进制整数 */
    {.pattern = "\\d+", .regex = true, .foreground = 0x3680af},
    /* 日志级别：字面量匹配，info 加粗突出 */
    {.pattern = "info",  .regex = false, .foreground = 0xfbbd01, .bold = true},
    {.pattern = "debug", .regex = false, .foreground = 0x01aeed, .underline = true},
    {.pattern = "error", .regex = false, .foreground = 0xff0000, .bold = true},
};

/* ============================================================================
 *  二、应用状态
 * ----------------------------------------------------------------------------
 *  路径用 4096 字节定长缓冲，不 malloc：日志正文由组件通过 mmap 读取，
 *  这里只是"记住上次打开的路径"，几百字节足够，也不需要生命周期管理。 */
typedef struct {
    cui_app *app;                  /* 只用于设标题、弹文件对话框 */
    cui_logview_view *view;        /* NULL 表示还没打开任何文件（空态） */
    cui_logview_rules *rules;      /* 业务规则，进程内只有一个 */

    char path[4096];               /* 当前已打开文件的 UTF-8 路径 */
    char message[256];             /* 状态栏下方的提示文字 */

    /* 延迟替换：点击"打开/重新加载"只记录意图，下一帧开头才真正执行 */
    char pending_path[4096];
    bool pending_open;

    bool light;                    /* 浅色主题开关 */
} app_state;

/* ============================================================================
 *  三、主题切换
 * ----------------------------------------------------------------------------
 *  两套主题必须**一起**切：CUI 自己的（按钮/文字/背景）和日志组件的
 *  （画布/行号栏/选区/搜索高亮）。
 *
 *  切换只重绘，不重新排版、不取消搜索、不丢选区 —— 组件内部保证这一点，
 *  所以这里不需要重建 view（重建会丢掉滚动位置和搜索状态）。 */
static void apply_theme(app_state *s, cui_ctx *ui) {
    cui_set_theme(ui, s->light ? CUI_THEME_LIGHT : CUI_THEME_DARK);
    if (!s->view) return;
    cui_logview_theme theme;
    if (s->light) cui_logview_theme_light(&theme);
    else          cui_logview_theme_default(&theme);
    cui_logview_view_set_theme(s->view, &theme);
}

/* ============================================================================
 *  四、打开 / 重新加载
 * ==========================================================================*/

/* 请求打开某个文件 —— 只排队，不做实际动作。
 * 真正的替换在 apply_pending() 里，原因见文件头第五条。 */
static void request_open(app_state *s, const char *path) {
    if (!path || !path[0]) return;
    if (strlen(path) >= sizeof s->pending_path) {
        snprintf(s->message, sizeof s->message, "路径过长（上限 %u 字节）",
                 (unsigned)(sizeof s->pending_path - 1));
        return;
    }
    strcpy(s->pending_path, path);
    s->pending_open = true;
}

/* 真正建立视图。调用时机：本帧开头，上一帧已经彻底结束。
 *
 * 失败路径的处理原则：**先把旧视图拆干净，再建新的**。如果反过来
 * （先建新的、失败后保留旧的），用户会看到"按钮点了没反应、还停在老文件上"，
 * 而状态栏写着"创建视图失败"，两处信息打架。这里统一成"没打开就是空态"。 */
static void apply_pending(app_state *s, cui_ctx *ui) {
    if (!s->pending_open || !s->rules) return;
    s->pending_open = false;

    if (s->view) {
        cui_logview_view_destroy(s->view);
        s->view = NULL;
    }
    strcpy(s->path, s->pending_path);

    /* desc 里除了 path 全都可省略：字号 15 是日志正文的舒适值（8..48 可用
     * Ctrl+滚轮缩放），其余走默认（控制字符标签、1 MiB 复制上限）。
     * 注意不再有 icon_font_path —— 图标字体已内置，组件直接用 CUI_CODICON_*。 */
    cui_logview_view_desc desc = {0};
    desc.path = s->path;
    desc.font_size = 15;

    cui_logview_status status = cui_logview_view_create(ui, &desc, &s->view);
    if (status != CUI_LOGVIEW_OK) {
        s->view = NULL;
        snprintf(s->message, sizeof s->message, "创建视图失败（%d）：%s", (int)status, s->path);
        return;
    }

    apply_theme(s, ui);

    /* 把 11 条正则编成样式 ID 并绑定到视图；失败就整体回退到空态，
     * 否则用户会看到一个没有任何高亮的日志窗口，却不知道为什么。 */
    status = cui_logview_rules_attach(s->rules, ui, s->view);
    if (status != CUI_LOGVIEW_OK) {
        cui_logview_view_destroy(s->view);
        s->view = NULL;
        snprintf(s->message, sizeof s->message, "词法配置失败（%d）", (int)status);
        return;
    }

    /* 串口日志里常带 ANSI 颜色转义（尤其 Linux 侧抓的），默认开启 SGR 解析。
     * 纯文本日志不受影响：没有 ESC 就不产生任何区间。 */
    cui_logview_view_set_sgr(s->view, true);

    cui_app_set_title(s->app, s->path);
    snprintf(s->message, sizeof s->message,
             "只读查看 · UTF-8 · 仅内存映射，不生成缓存文件");
}

/* 原生"打开文件"对话框。返回的是 UTF-8 路径；用户取消时什么都不做。 */
static void choose_log(app_state *s) {
    char path[4096];
    cui_file_dialog_opts options = {0};
    options.title = "打开日志文件";
    options.kind = CUI_FILE_OPEN;
    options.filter_name = "日志文件";
    options.filter = "log;txt;log.*";   /* 以 ';' 分隔的扩展名 */
    if (cui_app_file_dialog(s->app, &options, path, sizeof path)) request_open(s, path);
}

/* ============================================================================
 *  五、界面
 * ----------------------------------------------------------------------------
 *  布局（自上而下）：
 *
 *      ┌───────────────────────────────────────────────┐
 *      │ [打开文件][重新加载][搜索/结果][首行][末尾][主题] │  按钮栏
 *      │ 鼠标拖选 · Ctrl+C 复制 · Ctrl+F 搜索 · …        │  快捷键提示
 *      │ ┌───────────────────────────────────────────┐ │
 *      │ │             日志正文（组件自绘）            │ │  占据剩余全部高度
 *      │ └───────────────────────────────────────────┘ │
 *      │ 字节 … 行数 … 字号 … 状态 … 同词 … 词法 …      │  诊断行
 *      │ （最近一次操作的提示）                          │
 *      └───────────────────────────────────────────────┘
 * ==========================================================================*/
static void draw(app_state *s, cui_ctx *ui) {
    /* 第一件事：把上一帧排队的换文件动作做掉 */
    apply_pending(s, ui);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 8, .gap = 6) {
        cui_row(ui, .width = CUI_FILL, .gap = 8) {
            if (cui_button(ui, "打开文件")) choose_log(s);

            /* 重新加载 = 用同一路径重建视图（文件被外部改写/轮转后用） */
            if (cui_button(ui, "重新加载") && s->path[0]) request_open(s, s->path);

            /* 搜索栏 + Peek 结果面板（全文档宽的合并结果列表） */
            if (cui_button(ui, "搜索 / 结果") && s->view) cui_logview_view_search_open(s->view, true);

            if (cui_button(ui, "首行") && s->view) cui_logview_view_reveal(s->view, 0, false);
            /* tail=true：跳到底部并切换为"持续跟随"，新内容到来自动滚动 */
            if (cui_button(ui, "末尾") && s->view) cui_logview_view_reveal(s->view, 0, true);

            if (cui_button(ui, s->light ? "主题：浅色" : "主题：深色")) {
                s->light = !s->light;
                apply_theme(s, ui);
            }
        }

        cui_secondary(ui, "鼠标拖选 · Ctrl+C 复制 · Ctrl+F 搜索 · Ctrl+滚轮缩放 · 窗口缩放自动换行");

        if (s->view) {
            /* 正文：宽高都吃满剩余空间。CUI 负责给尺寸，组件负责一切内部行为 */
            cui_logview_view_draw(ui, "viewer", s->view, CUI_FILL, CUI_FILL);

            /* 以下三项必须在 draw 之后读：draw 内部才轮询后台任务，
             * 提前读拿到的是上一帧（或更早）的状态。 */
            cui_logview_view_state state;
            memset(&state, 0, sizeof state);
            cui_logview_view_get_state(s->view, &state);

            cui_logview_lexer_state lex;
            memset(&lex, 0, sizeof lex);
            cui_logview_view_lexer_state(s->view, &lex);

            cui_logview_search_state occurrence;
            memset(&occurrence, 0, sizeof occurrence);
            cui_logview_view_occurrence_state(s->view, &occurrence);

            /* 一行塞下全部关键诊断值，方便现场判断"卡住了还是正在算"：
             *   字节数 / 已知行数（索引未完成时标注）/ 字号 /
             *   状态码 / 双击同词命中数 / 词法任务状态 */
            cui_textf(ui, "字节 %llu   行数 %llu%s   字号 %.0f   状态 %d   同词 %llu（%d）   词法 %d%s",
                (unsigned long long)state.size,
                (unsigned long long)state.known_lines,
                state.index_complete ? "" : "（索引中）",
                state.requested_size,
                (int)state.status,
                (unsigned long long)occurrence.count,
                (int)occurrence.status,
                (int)lex.status,
                lex.running ? "（计算中）" : "");
        } else {
            /* 空态：启动时就是这样，不默认打开任何文件 */
            cui_text(ui, "点击“打开文件”选择日志，或把路径作为命令行参数传入。");
        }

        cui_secondary(ui, s->message);
    }
}

/* ============================================================================
 *  六、命令行
 * ----------------------------------------------------------------------------
 *  用 GetCommandLineW + CommandLineToArgvW 而不是 main 的 argv：
 *  CIMTools 用 mainCRTStartup + ANSI argv，中文路径会被按 936 转码，
 *  "D:\日志\串口.log" 这种路径直接打不开。宽字符取回来再统一转 UTF-8，
 *  与组件的路径约定一致。
 *
 *  支持：
 *      <path>      直接打开该文件（不传就停在空态）
 *      --light     以浅色主题启动
 * ==========================================================================*/
static void parse_arguments(app_state *s) {
#ifdef _WIN32
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return;
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--light")) { s->light = true; continue; }
        /* 转换失败就把路径清空，宁可空态也不要打开一个乱码路径 */
        if (!WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, s->path, sizeof s->path, NULL, NULL))
            s->path[0] = 0;
    }
    LocalFree(argv);
#else
    (void)s;
#endif
}

/* ============================================================================
 *  七、入口
 * ==========================================================================*/
int main(void) {
    app_state s;
    memset(&s, 0, sizeof s);

    parse_arguments(&s);

    /* 深色优先：日志阅读长时间盯屏，深底浅字更省眼；按钮可随时切换。
     * 最小尺寸 900×360 是因为按钮栏本身就要 6 个按钮的宽度，
     * 再窄会把"主题"按钮挤到第二行。 */
    cui_app_desc desc = {0};
    desc.title = "CIMTools · 日志查看";
    desc.width = 1200;
    desc.height = 800;
    desc.min_width = 900;
    desc.min_height = 360;
    desc.theme = s.light ? CUI_THEME_LIGHT : CUI_THEME_DARK;

    s.app = cui_app_create(&desc);
    if (!s.app) return 1;

    cui_ctx *ui = cui_app_ui(s.app);

    /* 正则在这里一次性编译好（进程内复用）。失败说明某条 pattern 写错了，
     * 属于开发期错误，直接打 stderr 退出，比在界面上弹一句"词法配置失败"好查。 */
    char error[256] = {0};
    if (cui_logview_rules_create(k_rules, sizeof k_rules / sizeof k_rules[0],
                                 &s.rules, error, sizeof error) != CUI_LOGVIEW_OK) {
        fprintf(stderr, "规则编译失败：%s\n", error);
        cui_app_destroy(s.app);
        return 4;
    }

    /* 中文界面必须有中文字体：CUI 内置的 Inter 不含 CJK，按钮和状态栏会方框。
     * 微软雅黑是 Win7 以后都在的系统字体；加载失败就退回默认（英文界面仍可用）。 */
#ifdef _WIN32
    char font_path[1024];
    const char *root = getenv("WINDIR");
    snprintf(font_path, sizeof font_path, "%s/Fonts/msyh.ttc", root ? root : "C:/Windows");
    cui_font cjk = cui_font_load_file(ui, font_path);
    if (cjk >= 0) {
        cui_font_set_role(ui, CUI_FONT_BODY, cjk);
        cui_font_set_role(ui, CUI_FONT_MEDIUM, cjk);
    }
#endif

    /* 命令行给了路径就打开；没给就停在空态（**不**默认打开测试文件） */
    request_open(&s, s.path);

    while (cui_app_frame(s.app)) draw(&s, ui);

    /* 退出顺序不能反：视图借用 CUI 的字体与绘制上下文，必须先于 app 销毁；
     * 规则对象只持有正则码，但同样在 view 之后释放（attach 时登记了指针）。 */
    if (s.view) cui_logview_view_destroy(s.view);
    cui_logview_rules_destroy(s.rules);
    cui_app_destroy(s.app);
    return 0;
}
