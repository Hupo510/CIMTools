/* ============================================================================
 *  src/main.c —— CIMTools 主程序：侧边栏导航 + 页面路由 + 设置菜单
 * ----------------------------------------------------------------------------
 *  一、这个文件负责什么
 * ----------------------------------------------------------------------------
 *  它只做"应用外壳"，一屏四件事：
 *
 *      ┌──────────┬─────────────────────────────────────────────────────┐
 *      │          │                                                     │
 *      │ 侧边栏   │                当前页面（由 sidenav 决定）           │
 *      │ (sidenav)│                                                     │
 *      │ ──────── │                                                     │
 *      │  ⚙ 设置  │  ← 钉在侧栏底部；点一下右边弹出主题菜单              │
 *      └──────────┴─────────────────────────────────────────────────────┘
 *
 *      ① 建窗口、设主题与中文字体（CUI 内置 Inter 不含 CJK，不换字体全是方框）
 *      ② 用 cui_sidenav 做导航：条目 → 页面下标，点谁画谁
 *      ③ 侧栏底部的"设置"弹出浮层菜单，用来切明暗主题
 *      ④ 每帧把主题意图统一施加给 CUI 与页面（两侧必须一起切）
 *
 *  业务规则（11 条日志高亮正则）、标签页、状态栏都在页面里，main 不碰。
 *
 *  真正的界面（工具栏 / 标签页 / 正文 / 状态栏）全在 src/logview.c；日志的
 *  解析、排版、搜索在 widget/cui_logview*。main 里每多一行逻辑，就多一处要跟
 *  组件一起改的地方，所以刻意保持薄。
 *
 *  二、为什么导航用"下标"而不是函数指针
 * ----------------------------------------------------------------------------
 *  cui_sidenav 的 selected 就是 entries 数组的下标，且是双向的（用户点击会写
 *  回）。把页面 id 定义成同一个顺序的枚举，路由就是一次 switch，不需要维护
 *  "id → 回调"的映射表。新增页面时只有两处要改：k_nav 加一条、switch 加一个
 *  case。switch 里留着 default 兜底（落在串口页）：下标越界时宁可画第一页，
 *  也不要留一屏空白。
 *
 *  三、"设置"为什么是 ACTION，为什么钉在底部
 * ----------------------------------------------------------------------------
 *  它是**动作**不是页面：点它弹出主题菜单，页面不变。所以条目的 kind 写成
 *  CUI_SIDENAV_ACTION——不写 selected、不画选中底，点击经 opts.activated 回报。
 *  否则"设置"会一直亮着，看上去像打开了一个并不存在的设置页，而当前页反而
 *  没了高亮。
 *
 *  `.bottom = true` 让它脱离滚动列表、钉在面板底部（cui_sidenav 会多画一条
 *  分隔线）。数组下标仍然是 2，selected 的语义不受影响——只是这个下标永远
 *  不会被写进 selected。
 *
 *  四、浮层为什么要紧跟侧栏调用
 * ----------------------------------------------------------------------------
 *  cui_popover 的锚点约定是"上一个组件"（内部就是 ui->last_id）。cui_sidenav
 *  画完之后会把它指回侧栏的条目，所以这里必须在**侧栏之后、页面之前**调用，
 *  中间不能插入别的控件：页面会建几百个节点，把 last_id 顶掉，浮层就跑到正文
 *  里去定位了。
 *
 *  五、启动流程
 * ----------------------------------------------------------------------------
 *      cui_app_create            建窗口（深色优先，1200×800）
 *        ↓
 *      logview_page_create       建"日志查看器"页面（编译规则、自带一个空标签）
 *        ↓
 *      主循环                    每帧 draw()
 *
 *  六、主题联动
 * ----------------------------------------------------------------------------
 *  主题有两个写入口：页面工具栏的太阳/月亮按钮（写页面自己的 light），以及
 *  侧栏设置菜单（写宿主的 light）。两者不能各切各的——CUI 令牌和日志视图的
 *  配色必须同帧切换，否则会出现"侧栏还是深色、正文已经变浅"的一帧。
 *
 *  做法：谁翻都只改"意图"，由 draw() 的第一段统一施加，每帧最多切一次。
 *  s->light_push 用来区分这次不一致是谁造成的（菜单改的 → 推给页面；页面
 *  按钮改的 → 跟页面）。
 * ==========================================================================*/

#include <cui/cui.h>
#include <cui/cui_app.h>
#include <cui/cui_icons.h>

#include "cui_sidenav.h"
#include "logview.h"
#include "uartview.h"
#include "appconfig.h"   /* 主题/强调色、高亮规则、查找历史、波特率、最近串口都在这 */
#include "lexer_settings.h"   /* 设置菜单里的词法渲染规则抽屉 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>   /* CommandLineToArgvW：按 UTF-16 取命令行，中文路径不乱码 */
#endif

/* 调试注入钩子。定义 CIM_HARNESS 宏时才参与编译：`tools/build_app.sh -h` 会额外
 * 编进 `tools/harness/inject.c`，由它按 CIM_SCRIPT 往帧里灌鼠标和键盘，配合
 * `CUI_SCREENSHOT` 就能在无人值守下复现「点哪里、输入什么、看到什么」。
 * 正式构建没有这个宏，这两行不产生任何代码。实现说明见 AGENTS.md「调试」。 */
#ifdef CIM_HARNESS
void cim_inject(cui_app *app, cui_ctx *ui, int frame);
void cim_after_draw(cui_ctx *ui, int frame);
#endif

/* ============================================================================
 *  一、导航条目
 * ----------------------------------------------------------------------------
 *  label 是展开态的长名称，compact_label 是折叠态的短名称（企业微信那种做法：
 *  "日志查看器 / 日志"）。折叠时瓦片只有 56 点宽，长名称会被省略号截断。
 *
 *  图标用 Codicon 的 CUI_CODICON_*：CUI 的图标角色字体是 Lucide，但遇到
 *  Lucide 里没有的码点会回退到内置的 Codicon，所以这里直接写 Codicon 常量即可。
 *
 *  **数组顺序 = 下标**，与下面的 nav_index 一一对应。
 * ==========================================================================*/
static const cui_sidenav_entry k_nav[] = {
    { .icon = CUI_CODICON_PLUG, .label = "串口调试器", .compact_label = "串口" },
    { .icon = CUI_ICON_FILE_TEXT, .label = "日志查看器", .compact_label = "日志" },
    /* 设置：动作型条目，钉在面板底部 */
    { .kind = CUI_SIDENAV_ACTION, .bottom = true,
      .icon = CUI_CODICON_SETTINGS_GEAR,
      .label = "设置", .compact_label = "设置" },
};

/* 侧栏下标。前 PAGE_COUNT 个依次对应页面，后面的都是动作。 */
typedef enum {
    NAV_UARTVIEW = 0,       /* 与 PAGE_UARTVIEW 同值，共用一套下标 */
    NAV_LOGVIEW,
    NAV_SETTINGS,
    NAV_COUNT
} nav_index;

/* 页面 id。顺序必须与 k_nav 的前几项一致。 */
typedef enum {
    PAGE_UARTVIEW = 0,
    PAGE_LOGVIEW,
    PAGE_COUNT
} page_id;

/* 设置菜单的浮层 id（cui_popover 的键，同时也是状态 id） */
#define SETTINGS_MENU "main/settings_menu"

/* ============================================================================
 *  二、应用状态
 * ==========================================================================*/
typedef struct {
    cui_app *app;                       /* 建窗口；页面内部弹文件对话框时用 NULL 取当前 app */
    lv_page *logview;                   /* 日志查看器页面（高亮规则也归它管） */
    uv_page *uartview;                  /* 串口调试器页面 */
    lexer_panel *lexer;                 /* 词法规则抽屉：一份规则，两个页面共用 */
    bool lexer_open;                    /* 抽屉的开合意图（关闭动画期间仍为 true） */

    int page;                           /* 当前页面下标，双向绑定到 sidenav */
    int nav_mode;                       /* 侧边栏形态 CUI_SIDENAV_*，双向绑定 */
    bool light;                         /* 主题意图：true = 浅色 */
    bool light_push;                    /* 这个意图是设置菜单改的，帧首要推给页面 */
} app_state;

/* ============================================================================
 *  三、页面路由
 * ----------------------------------------------------------------------------
 *  每个页面自己吃满容器（宽高都是 FILL）：页面内部怎么分层是它的事，
 *  main 只负责把"该谁上"这件事说清楚。
 * ==========================================================================*/
static void draw_page(app_state *s, cui_ctx *ui, int page) {
    switch (page) {
        case PAGE_LOGVIEW:
            logview_page_draw(ui, s->logview);
            break;
        case PAGE_UARTVIEW:
        default:
            uartview_page_draw(ui, s->uartview);
            break;
    }
}

/* ============================================================================
 *  四、设置菜单
 * ----------------------------------------------------------------------------
 *  侧栏"设置"条目点开后从右缘弹出的浮层：两个单选项，当前主题打勾。
 *  菜单项用 cui_menu_item —— 它自带悬停底、右侧对勾、选中后自动关掉浮层，
 *  自己用按钮拼一套只会漏掉键盘与焦点行为。
 * ==========================================================================*/
static void want_light(app_state *s, bool light) {
    if (s->light == light) return;      /* 点当前主题：什么都不做，菜单照样关 */
    s->light = light;
    s->light_push = true;               /* 帧首统一生效，避免半深半浅的一帧 */
    /* 主题是"会话之间的记忆"：点完就写盘，下次启动直接是这一套。写盘失败
     * 只在 stderr 留一行，不影响本次会话。 */
    cim_config_set_light(light);
}

/* 画主题菜单。**无条件调用**：浮层关闭时要靠它跑完退场动画（begin 返回
 * false 就不进函数体，所以这里不需要 if (open)）。 */
static void draw_settings_menu(app_state *s, cui_ctx *ui) {
    cui_popover(ui, SETTINGS_MENU, .placement = CUI_PLACE_RIGHT, .width = 190) {
        cui_menu_label(ui, "主题");
        if (cui_menu_item(ui, "浅色", .icon = CUI_ICON_SUN, .checked = s->light))
            want_light(s, true);
        if (cui_menu_item(ui, "深色", .icon = CUI_ICON_MOON, .checked = !s->light))
            want_light(s, false);
        cui_menu_separator(ui);
        /* 规则是全局的：抽屉里改完，日志页与串口页同时换新规则（见 draw 末尾）。 */
        if (cui_menu_item(ui, "词法渲染规则…", .icon = CUI_CODICON_REGEX))
            s->lexer_open = true;
    }
}

/* ============================================================================
 *  五、每帧绘制
 * ----------------------------------------------------------------------------
 *  帧内顺序：
 *      ⓪ 吸收别的实例（或手工编辑）刚写下的配置，并把攒下的历史落盘
 *      ① 施加主题（两个写入口的意图在这里合流）
 *      ② 一行：侧边栏 + 设置菜单 + 页面区
 *
 *  ⓪ 必须在最前面：本帧后面画的每一处都要用最新值。它也是唯一改配置的帧内入口——
 *  页面里的 setter 只改内存 + 立刻落盘，不会在这里再写一遍。
 *
 *  sidenav 通过 opts.selected 告诉我们"用户点了哪一项"，写回 s->page 后本帧
 *  生效（页面切走时走它自己的延迟销毁队列，所以这里直接切是安全的）。
 * ==========================================================================*/
static void draw(app_state *s, cui_ctx *ui) {
    /* ---- ⓪ 跨实例同步：别的实例（或用户手工）刚改了配置，先把新值吸收进来 ----
     * tick 放帧首是有意的：本帧下面所有绘制都用最新值，不会出现"这一帧还是旧的、
     * 下一帧才变。它同时负责把上一帧组件侧攒下的查找历史写回盘（见 appconfig.c）。
     * 返回的是"真的变了的部分"，没变的不用白推一遍。 */
    cim_config_changes chg = cim_config_tick();
    if (chg.theme) {
        /* 主题以配置为准：另一个实例切了浅色，这边跟着切。light_push 让帧首那段
         * 逻辑把意图推给页面，而不是反过来被页面覆盖。 */
        s->light = cim_config_light();
        s->light_push = true;
        cui_accent accent = (cui_accent)cim_config_accent();
        if (cui_get_accent(ui) != accent) cui_set_accent(ui, accent);
    }
    if (chg.lexer) {
        /* 规则表整张换了：两边各自重新编译并换到已打开的视图上 */
        logview_page_reload_rules(ui, s->logview);
        uartview_page_reload_rules(ui, s->uartview);
    }
    if (chg.bauds || chg.baud_last) uartview_page_sync_bauds();

    /* ---- ① 数据泵：先把收到的字节搬进日志，再看主题与绘制 ----
     * 放在这里而不是 uartview_page_draw 里：接收缓冲只有 1 MB，满了会丢数据，
     * 而"这一页画不画"取决于用户停在哪个页面。数据通路不能挂在可见性上。 */
    uartview_page_tick(ui, s->uartview);

    /* ---- ② 主题：每帧最多切一次，且必须在任何绘制之前 ---- */
    bool page_light = logview_page_light(s->logview);
    if (page_light != s->light) {
        if (s->light_push) logview_page_set_light(s->logview, s->light);  /* 菜单改的 → 推给页面 */
        else s->light = page_light;                                      /* 工具栏按钮改的 → 跟页面 */
    }
    s->light_push = false;
    uartview_page_set_light(s->uartview, s->light);
    if ((cui_get_theme_mode(ui) == CUI_THEME_LIGHT) != s->light)
        cui_set_theme(ui, s->light ? CUI_THEME_LIGHT : CUI_THEME_DARK);
    /* 这里也写一次：主题有两个写入口（设置菜单、日志页工具栏按钮），后者是页面
     * 说了算，只有走到这里才知道最终意图。setter 在值没变时什么都不做。 */
    cim_config_set_light(s->light);

    /* ---- ② 外壳：左导航（+ 设置菜单）+ 右页面 ---- */
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        int nav_act = -1;
        /* 侧边栏：宽度由它自己管（拖右缘或双击在折叠/展开之间切换）。
         * selected 双向：用户点击后这里会拿到新的下标。 */
        if (s->page < 0 || s->page >= PAGE_COUNT) s->page = PAGE_UARTVIEW;
        cui_sidenav(ui, k_nav, NAV_COUNT,
                    .id = "main/nav", .mode = &s->nav_mode, .selected = &s->page,
                    .activated = &nav_act);

        /* 设置被点亮：菜单开/关一次。紧跟侧栏调用是硬要求，见文件头第四节。 */
        if (nav_act == NAV_SETTINGS) cui_popover_toggle(ui, SETTINGS_MENU);
        draw_settings_menu(s, ui);

        /* 页面区：撑满剩余宽度与全部高度 */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
            draw_page(s, ui, s->page);
        }
    }

    /* ---- ③ 词法规则抽屉 ----
     * 放在外壳之后：它是浮层，不该参与行布局。规则是全局的，写回配置后两个
     * 页面都要重新编译（各自有一个 rules 对象，视图持有它的裸指针）。 */
    if (lexer_panel_draw(ui, s->lexer, &s->lexer_open)) {
        logview_page_reload_rules(ui, s->logview);
        uartview_page_reload_rules(ui, s->uartview);
    }

    /* ---- ④ 收尾 ----
     * 查找历史与跨实例同步都在帧首的 cim_config_tick() 里做（见 ⓪），这里不再重复。
     * 历史晚一帧落盘，人眼看不出差别，但换来的是"帧内只有一个入口改配置"。 */
}

/* ============================================================================
 *  六、命令行
 * ----------------------------------------------------------------------------
 *  用 GetCommandLineW + CommandLineToArgvW 而不是 main 的 argv：CIMTools 用
 *  mainCRTStartup + ANSI argv，中文路径会被按 936 转码，"D:\日志\串口.log"
 *  这种路径直接打不开。宽字符取回来再统一转 UTF-8，与组件的路径约定一致。
 *
 *  支持：
 *      <path>      启动后直接打开该文件（不传就停在空标签页）
 *      --light     以浅色主题启动
 * ==========================================================================*/
static void parse_arguments(app_state *s, char *path, size_t cap) {
    if (cap) path[0] = 0;
#ifdef _WIN32
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return;
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--light")) { s->light = true; continue; }
        /* 转换失败就把路径清空，宁可停在空标签页也不要打开一个乱码路径 */
        if (!WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, path, (int)cap, NULL, NULL))
            path[0] = 0;
    }
    LocalFree(argv);
#else
    (void)s;
#endif
}

/* ============================================================================
 *  七、入口
 * ==========================================================================*/

/* 收包线程的唤醒回调：只投一条空消息，任意线程可调。 */
static void app_wake(void *user) { cui_app_wake((cui_app *)user); }

int main(void) {
    app_state s;
    memset(&s, 0, sizeof s);
    s.page = PAGE_UARTVIEW;
    s.nav_mode = CUI_SIDENAV_COMPACT;

    /* 配置最先读：主题、强调色要在建窗口之前定下来（窗口的第一帧就是最终配色，
     * 不会先闪一下深色再变浅）。读不到文件时全部走默认值，不算错误。 */
    cim_config_load();
    s.light = cim_config_light();

    char initial_path[1024];
    parse_arguments(&s, initial_path, sizeof initial_path);

    /* 深色优先：日志阅读长时间盯屏，深底浅字更省眼；侧栏"设置 → 主题"或
     * 工具栏上的太阳/月亮按钮可随时切换。最小 900×560 是为了同时放下侧边栏
     * 216 + 工具栏 6 个按钮，以及串口页空面板那张约 420 点高的卡片（再矮就会
     * 把"打开串口"裁掉）。 */
    cui_app_desc desc;
    memset(&desc, 0, sizeof desc);
    desc.title = "CIMTools";
    desc.width = 1200;
    desc.height = 800;
    desc.min_width = 900;
    desc.min_height = 560;
    desc.accent = (cui_accent)cim_config_accent();
    desc.theme = s.light ? CUI_THEME_LIGHT : CUI_THEME_DARK;

#ifdef CIM_HARNESS
    /* 注入脚本按帧号推进，而界面静止时 cui_app_frame 会阻塞等事件——不强制连续
     * 出帧的话，脚本可能永远等不到第 N 帧，表现就是"命令卡死不动"。 */
    desc.continuous = true;
    /* CIM_WINDOW=900x640 直接以指定客户区尺寸起窗：验收"窗口缩窄时状态栏怎么
     * 省条目"这类布局问题不必手动拖窗口，跑出来的截图还是可复现的。 */
    {
        const char *win = getenv("CIM_WINDOW");
        int w = 0, h = 0;
        if (win && sscanf(win, "%dx%d", &w, &h) == 2 && w >= desc.min_width && h >= desc.min_height) {
            desc.width = w;
            desc.height = h;
        }
    }
#endif

    s.app = cui_app_create(&desc);
    if (!s.app) return 1;

    cui_ctx *ui = cui_app_ui(s.app);

    /* 把窗口句柄交给配置监听线程：它发现别的实例改了配置会往这里 PostMessage，
     * 把睡在消息循环里的主循环叫醒（静止时不出帧，也就没人去同步）。 */
    cim_config_attach_window(cui_app_native_window(s.app));

    /* 页面：内部编译高亮规则，并自带一个空标签页，等用户点开或拖入文件 */
    s.logview = logview_page_create(s.light);
    if (!s.logview) {
        cui_app_destroy(s.app);
        return 4;
    }
    s.uartview = uartview_page_create(ui, s.light);
    if (!s.uartview) {
        logview_page_destroy(s.logview);
        cui_app_destroy(s.app);
        return 5;
    }
    /* 收包线程要能把界面从"无限等待"里叫醒：否则界面闲着时没有帧，数据泵不跑，
     * 1 MB 接收缓冲满了就静默丢包（见 uartview_page_tick 的说明）。 */
    uartview_page_set_waker(s.uartview, app_wake, s.app);
    /* 串口插拔交给系统通知：注册设备通知，并在窗口消息循环里接 WM_DEVICECHANGE。
     * 之后设备列表只在真发生插拔时变化，不再定时重枚举。注销由页面销毁时
     * 自己做（窗口还活着），这里不需要配对调用。 */
    uartview_page_watch_devices(s.uartview, s.app);
    s.lexer = lexer_panel_create();
    if (!s.lexer) {
        uartview_page_destroy(s.uartview);
        logview_page_destroy(s.logview);
        cui_app_destroy(s.app);
        return 6;
    }
    /* 命令行给了路径就直接打开（走页面的排队机制，第一帧生效），并切到日志页：
     * 默认页是串口，用户显式给了一个日志文件，就该落在能看见它的那一页 */
    if (initial_path[0]) {
        s.page = PAGE_LOGVIEW;
        logview_page_open(s.logview, initial_path);
    }

#ifdef CIM_HARNESS
    /* 注入必须在本帧 draw 之前：draw 内部才读输入、写控件状态。frame 从 0 递增，
     * 脚本里的帧号就是它的值。 */
    int hf = 0;
    while (cui_app_frame(s.app)) {
        cim_inject(s.app, ui, hf);
        draw(&s, ui);
        cim_after_draw(ui, hf);
        hf++;
    }
#else
    while (cui_app_frame(s.app)) draw(&s, ui);
#endif

    /* 退出顺序不能反：页面借用 CUI 的字体与绘制上下文，必须先于 app 销毁。
     * 页面内部会把日志视图、标签、高亮规则一起收掉。 */
    lexer_panel_destroy(s.lexer);
    uartview_page_destroy(s.uartview);
    logview_page_destroy(s.logview);
    cui_app_destroy(s.app);
    cim_config_shutdown();
    return 0;
}
