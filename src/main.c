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
 *      │  ⚙ 设置  │  ← 钉在侧栏底部；右边弹出菜单，悬停「主题」/「渲染器」再展开 │
 *      └──────────┴─────────────────────────────────────────────────────┘
 *
 *      ① 建窗口、设主题与中文字体（CUI 内置 Inter 不含 CJK，不换字体全是方框）
 *      ② 用 cui_sidenav 做导航：条目 → 页面下标，点谁画谁
 *      ③ 侧栏底部的"设置"弹出浮层菜单：两个二级面板——「主题」（明暗 + 强调色）
 *         与「渲染器」（OpenGL / D3D12，写入 config.json，重启后生效）；
 *         另有「插件参数…」（plugins.json）与「词法渲染规则…」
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
 *      uartview_page_create      建"串口调试器"页面（自带收包线程与设备通知）
 *        ↓
 *      term_page_create          建"Lua 终端"页面（自带一个标签，虚拟机懒建）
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
#include "uartview/uartview.h"   /* 串口页：模块内部分文件，对外只有这一个头 */
#include "term/term_page.h"      /* Lua 终端页：标签条 + 每页一个虚拟机 */
#include "httpview/httpview.h"  /* HTTP 接口调试工作台：doc_tabs + 请求/响应查看 */
#include "mqttview/mqttview.h"  /* MQTT 客户端调试工作台：首页收藏 + 会话/订阅/消息 */
#include "toolview/toolview.h"  /* 开发小工具：6 个 tktools 移植工具（卡片首页 + 工具页签） */
#include "appconfig.h"   /* 主题/强调色、高亮规则、查找历史、波特率、最近串口都在这 */
#include "version.h"     /* 版本号唯一来源：--version 与「关于」页用 CIM_VER_STR */
#include "lua_pack.h"    /* 内嵌的 script 资源包（api 说明 + examples 示例） */
#include "lua_plugin.h"  /* 插件框架：后台扫描 script\plugins 并执行 annotate 插件 */
#include "lexer_settings.h"   /* 设置菜单里的词法渲染规则抽屉 */
#include "plugin_settings.h"   /* 设置菜单里的插件参数抽屉 + plugins.json 持久参数 */
#include "python_env.h"       /* Python 运行环境：按版本建 venv、pip 检查与库列表 */
#include "python_settings.h"  /* 设置菜单里的 Python 运行环境抽屉 */
#include "serial_settings.h"  /* 设置菜单里的串口参数设置抽屉（波特率/日志目录与清理） */
#include "updater.h"          /* GitHub Releases 检查更新（只查不装，下载见步骤 4） */
#include "ghaccel.h"          /* GitHub 加速：DoH 优选 IP + TCP 测速 + 伪造 SNI 路由 */
#include "lua_python.h"       /* Lua↔Python 桥的预热/刷新/回收 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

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
    /* 终端：折叠态瓦片只有 56 点宽，"lua终端"会被截断，所以短名用"终端" */
    { .icon = CUI_CODICON_TERMINAL, .label = "lua终端", .compact_label = "终端" },
    /* HTTP 接口调试：短名 "HTTP"，长名 "HTTP接口调试" */
    { .icon = CUI_ICON_GLOBE, .label = "HTTP接口调试", .compact_label = "HTTP" },
    /* MQTT 客户端：短名 "MQTT"，长名 "MQTT客户端" */
    { .icon = CUI_ICON_RADIO, .label = "MQTT客户端", .compact_label = "MQTT" },
    /* 开发小工具：短名「工具」，长名「开发小工具」 */
    { .icon = CUI_CODICON_TOOLS, .label = "开发小工具", .compact_label = "工具" },
    /* 设置：动作型条目，钉在面板底部 */
    { .kind = CUI_SIDENAV_ACTION, .bottom = true,
      .icon = CUI_CODICON_SETTINGS_GEAR,
      .label = "设置", .compact_label = "设置" },
};

/* 侧栏下标。前 PAGE_COUNT 个依次对应页面，后面的都是动作。 */
typedef enum {
    NAV_UARTVIEW = 0,       /* 与 PAGE_UARTVIEW 同值，共用一套下标 */
    NAV_LOGVIEW,
    NAV_TERM,
    NAV_HTTP,
    NAV_MQTT,
    NAV_TOOLS,
    NAV_SETTINGS,
    NAV_COUNT
} nav_index;

/* 页面 id。顺序必须与 k_nav 的前几项一致。 */
typedef enum {
    PAGE_UARTVIEW = 0,
    PAGE_LOGVIEW,
    PAGE_TERM,
    PAGE_HTTP,
    PAGE_MQTT,
    PAGE_TOOLS,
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
    term_page *term;                    /* Lua 终端页面（多标签，每页一个执行环境） */
    http_page *http;                    /* HTTP 接口调试工作台（首页 Explorer + 请求页） */
    mqtt_page *mqtt;                    /* MQTT 客户端调试工作台（首页收藏 + 会话页） */
    tv_page *tools;                     /* 开发小工具：卡片首页 + 6 个工具页签 */
    lexer_panel *lexer;                 /* 词法规则抽屉：一份规则，两个页面共用 */
    bool lexer_open;                    /* 抽屉的开合意图（关闭动画期间仍为 true） */
    plugin_panel *plugin_settings;      /* 插件参数抽屉：持久参数保存到 plugins.json */
    bool plugin_settings_open;          /* 插件参数抽屉的开合意图 */
    python_panel *python_settings;      /* Python 运行环境抽屉：DLL/venv/库列表 */
    bool python_settings_open;          /* Python 抽屉的开合意图 */
    serial_panel *serial_settings;      /* 串口参数设置抽屉：自定义波特率、日志目录与清理 */
    bool serial_settings_open;          /* 串口参数设置抽屉的开合意图 */
    bool about_open;                    /* 「关于」对话框的开合意图（设置菜单 → 关于…） */
    bool update_open;                   /* 「发现新版本」对话框的开合意图 */
    bool update_background;             /* 后台更新：下载中关闭对话框，用浮动圆环显示进度 */
    int up_toast;                       /* 发现新版本的 toast 句柄（点「查看」开更新对话框） */
    int up_prev_state;                  /* 上一帧的 updater 状态，只在翻转时弹提示 */
    bool py_venv_was_ready;             /* venv 就绪状态翻转：补一次 sys.path 刷新 */

    int page;                           /* 当前页面下标，双向绑定到 sidenav */
    int nav_mode;                       /* 侧边栏形态 CUI_SIDENAV_*，双向绑定 */
    bool light;                         /* 主题意图：true = 浅色 */
    bool light_push;                    /* 这个意图是设置菜单改的，帧首要推给页面 */
    int renderer;                       /* 配置选中的渲染器（重启后生效）：0=OpenGL，1=Direct3D 12 */
    int active_renderer;                /* 本进程实际使用的渲染器：0=OpenGL，1=Direct3D 12 */
    bool d3d_checked;                   /* 是否已探测过 D3D12 运行环境 */
    bool d3d_available;                 /* 最近一次探测结果 */
    bool topmost;                       /* 窗口置顶意图（标题栏图钉按钮） */
} app_state;

#ifdef CIM_HARNESS
static app_state *s_harness_state;   /* 测试钩子用：updlg 直接开更新对话框 */
void cim_test_open_update_dialog(void) { if (s_harness_state) s_harness_state->update_open = true; }
void cim_test_updater_state(void) {
    const updater_info *u = updater_snapshot();
    fprintf(stderr, "cim: updater state=%d open=%d dl=%lld/%lld err=%s\n",
            u->state, s_harness_state ? s_harness_state->update_open : -1,
            u->dl_now, u->dl_total, u->err);
}
void cim_test_apply_update(void) {
    /* 验收钩子：READY 时走真实安装路径并退出；非 READY 无操作（脚本可多次重试） */
    const updater_info *u = updater_snapshot();
    fprintf(stderr, "cim: upinst state=%d\n", u->state);
    if (u->state == UP_READY && s_harness_state) {
        bool ok = updater_apply();
        fprintf(stderr, "cim: apply=%d err=%s\n", ok ? 1 : 0, u->err);
        if (ok) cui_app_quit(s_harness_state->app);
    }
}
void cim_test_bg_download(void) {
    if (updater_snapshot()->state == UP_AVAILABLE && s_harness_state) {
        updater_download();
        s_harness_state->update_background = true;
        s_harness_state->update_open = false;
    }
}
#endif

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
        case PAGE_TERM:
            term_page_draw(ui, s->term);
            break;
        case PAGE_HTTP:
            httpview_page_draw(ui, s->http);
            break;
        case PAGE_MQTT:
            mqttview_page_draw(ui, s->mqtt);
            break;
        case PAGE_TOOLS:
            toolview_page_draw(ui, s->tools);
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
 *  侧栏"设置"条目点开后从右缘弹出的浮层。一级有"主题"与"渲染器"两个可展开项，
 *  指针落上去就在右边自动展开二级面板（cui_menu_submenu 管展开/收起、右方向
 *  键与 Esc）：主题面板里是明暗模式与强调色；渲染器面板是 OpenGL/D3D12 二选一
 *  分段控件（与主题同样的二级面板样式），选择立即写入 config.json、重启生效。
 *  "插件参数…"与"词法渲染规则…"仍然是一级项，点开抽屉。
 *
 *  二级面板照 gallery 侧栏的主题块做：一行分段控件（太阳/月亮）+ 一排色点。
 *  都是普通控件，点选只改状态、不会把菜单关掉，可以连着试几种配色。
 *
 *  菜单项用 cui_menu_item / cui_menu_submenu —— 它们自带悬停底、右侧对勾与
 *  选中后关浮层的行为，自己用按钮拼一套只会漏掉键盘与焦点。
 * ==========================================================================*/
static void want_light(app_state *s, bool light) {
    if (s->light == light) return;      /* 点当前主题：什么都不做，菜单照样关 */
    s->light = light;
    s->light_push = true;               /* 帧首统一生效，避免半深半浅的一帧 */
    /* 主题是"会话之间的记忆"：点完就写盘，下次启动直接是这一套。写盘失败
     * 只在 stderr 留一行，不影响本次会话。 */
    cim_config_set_light(light);
}

/* 强调色：写配置（跨实例同步靠它）+ 当场推给 CUI，切换由组件自己做补间。 */
static void want_accent(cui_ctx *ui, int accent) {
    cim_config_set_accent(accent);
    cui_set_accent(ui, (cui_accent)accent);
}

/* 选择渲染器：写入 config.json，重启应用后生效。选 D3D12 前先真实探测一次运行环境
 * （设备 + 交换链），不可用则拒绝且不改配置；当前进程的渲染器始终不变。 */
static void want_renderer(app_state *s, cui_ctx *ui, int renderer) {
    renderer = renderer == 1 ? 1 : 0;
    if (renderer == s->renderer) return;
    if (renderer == 1) {
        s->d3d_checked = true;
        s->d3d_available = cui_app_renderer_available(s->app, CUI_RENDERER_GPU);
        if (!s->d3d_available) {
            if (ui) cui_toast(ui, "当前环境不可用 D3D12，未保存切换", .tone = CUI_TONE_WARNING);
            return;
        }
    }
    s->renderer = renderer;
    cim_config_set_renderer(renderer);
    if (ui && renderer != s->active_renderer)
        cui_toast(ui, "渲染器已保存，重启后生效", .tone = CUI_TONE_SUCCESS);
}

/* 色点：选中那个外面套一圈前景色描边，描边与色块之间留一圈底色再画色。 */
typedef struct { cui_color color; bool selected; } swatch_data;

static void paint_swatch(cui_ctx *ui, cui_rect r, void *user) {
    swatch_data *d = user;
    cui_vec2 c = { r.x + r.w / 2, r.y + r.h / 2 };
    if (d->selected) cui_draw_circle(ui, c, r.w / 2, cui_color_of(ui, CUI_COLOR_FOREGROUND));
    cui_draw_circle(ui, c, r.w / 2 - (d->selected ? 2.0f : 0.0f), cui_color_of(ui, CUI_COLOR_SURFACE_MUTED));
    cui_draw_circle(ui, c, r.w / 2 - 4, d->color);
}

/* 强调色的本色（与 CUI 内置调色板一致；中性色取 #555 而不是近黑，浅色面板上
 * 才看得见）。顺序必须与 cui_accent 一致。 */
static const unsigned k_accent_hex[CUI_ACCENT_COUNT] = {
    0x555555, 0x7747ff, 0x0562ef, 0x00864b, 0xf3ad20, 0xc25300, 0xd1403a, 0xd23286
};

/* 二级面板：明暗模式 + 强调色。由 cui_menu_submenu 在展开时才调用，收起的
 * 那几帧也要画（它自己跑退场动画），所以这里不做可见性判断。 */
static void draw_theme_submenu(app_state *s, cui_ctx *ui) {
    cui_column(ui, .gap = 8) {
        const char *modes[2] = { "浅色", "深色" };
        const char *mode_icons[2] = { CUI_ICON_SUN, CUI_ICON_MOON };
        int mode = s->light ? 0 : 1;
        if (cui_segmented(ui, "settings/theme_mode", modes, 2, &mode,
                          .full_width = true, .icons = mode_icons, .size = CUI_SIZE_SM))
            want_light(s, mode == 0);

        /* 色点之间的间距就是面板的自适应宽度：8 个 20 点色点 + 4 点间隔 = 188，
         * 加上面板内边距刚好 200。以后改成 9 个色点，面板自己会变宽。 */
        cui_row(ui, .gap = 4, .justify = CUI_JUSTIFY_BETWEEN) {
            int cur = cim_config_accent();
            for (int a = 0; a < CUI_ACCENT_COUNT; a++) {
                swatch_data d = { CUI_RGB(k_accent_hex[a]), cur == a };
                char id[32];
                snprintf(id, sizeof id, "settings/accent-%d", a);
                cui_canvas_result r = cui_canvas(ui, id, CUI_PX(20), CUI_PX(20), paint_swatch, &d, sizeof d);
                cui_tooltip(ui, cui_accent_name((cui_accent)a));
                if (r.clicked) want_accent(ui, a);
            }
        }
    }
}

/* 渲染器二级面板：与主题二级面板同为二选一分段控件。选择写入 config.json，重启后
 * 生效；当前运行渲染器与配置不一致时在面板下方提示，D3D 探测失败也给出原因。 */
static void draw_renderer_submenu(app_state *s, cui_ctx *ui) {
    cui_column(ui, .gap = 8) {
        const char *modes[2] = { "OpenGL", "D3D12" };
        int mode = s->renderer ? 1 : 0;
        if (cui_segmented(ui, "settings/renderer", modes, 2, &mode,
                          .full_width = true, .size = CUI_SIZE_SM))
            want_renderer(s, ui, mode);
        if (s->renderer != s->active_renderer) {
            char hint[64];
            snprintf(hint, sizeof hint, "重启后生效（当前：%s）",
                     s->active_renderer ? "D3D12" : "OpenGL");
            cui_text(ui, hint, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
        }
        if (s->d3d_checked && !s->d3d_available)
            cui_text(ui, "当前环境不可用 D3D12", .size = 11.5f,
                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
    }
}

/* 画设置菜单。**无条件调用**：浮层关闭时要靠它跑完退场动画（begin 返回
 * false 就不进函数体，所以这里不需要 if (open)）。 */
static void draw_settings_menu(app_state *s, cui_ctx *ui) {
    /* pad 6 与 cui_menu 一致：默认的 16 是给"内容型"气泡的，菜单用会把行缩得
     * 又窄又散。宽度按内容自适应（不写 width），min_width 只保证不窄到贴字；
     * 以后加更长的项，面板自己会长。 */
    cui_popover(ui, SETTINGS_MENU, .placement = CUI_PLACE_RIGHT, .pad = 6, .menu = true, .min_width = 200) {
        cui_menu_submenu(ui, "主题") { draw_theme_submenu(s, ui); }
        cui_menu_submenu(ui, "渲染器") { draw_renderer_submenu(s, ui); }
        cui_menu_separator(ui);
        /* 插件参数：普通 @param 在抽屉里设置并保存到 plugins.json；带 temp 标记的
         * 临时参数不在这里，首次调用插件时弹框询问并记在当前 Lua 虚拟机里。 */
        if (cui_menu_item(ui, "插件参数…", .icon = CUI_ICON_PACKAGE))
            s->plugin_settings_open = true;
        /* 规则是全局的：抽屉里改完，日志页与串口页同时换新规则（见 draw 末尾）。 */
        if (cui_menu_item(ui, "词法渲染规则…", .icon = CUI_CODICON_REGEX))
            s->lexer_open = true;
        if (cui_menu_item(ui, "Python 运行环境…", .icon = CUI_CODICON_CODE))
            s->python_settings_open = true;
        if (cui_menu_item(ui, "串口参数…", .icon = CUI_CODICON_PLUG))
            s->serial_settings_open = true;
        cui_menu_separator(ui);
        if (cui_menu_item(ui, "关于…", .icon = CUI_CODICON_INFO))
            s->about_open = true;
    }
}

/* 标题栏搜索浮层 id */
/* 后台更新浮动圆环：右下角绝对定位覆盖层，画底圆+轨道+进度弧+百分比。
 * 点击重新打开更新对话框（可转前台/安装）。仅下载中绘制。 */
typedef struct { float frac; int pct; } up_ring_data;
static void up_ring_paint(cui_ctx *ui, cui_rect r, void *user) {
    const up_ring_data *d = user;
    cui_vec2 c = { r.x + r.w / 2, r.y + r.h / 2 };
    float rad = r.w / 2;
    cui_draw_circle(ui, c, rad, cui_color_of(ui, CUI_COLOR_SURFACE));
    cui_draw_arc(ui, c, rad - 3, 0, 2 * 3.14159265f, 4, cui_color_of(ui, CUI_COLOR_BORDER));
    if (d->frac > 0)
        cui_draw_arc(ui, c, rad - 3, -3.14159265f / 2,
                     -3.14159265f / 2 + d->frac * 2 * 3.14159265f, 4,
                     cui_color_of(ui, CUI_COLOR_ACCENT));
    char t[16];
    snprintf(t, sizeof t, "%d%%", d->pct);
    cui_draw_text(ui, CUI_FONT_DISPLAY, 14, (cui_vec2){ c.x - 16, c.y - 8 },
                  cui_color_of(ui, CUI_COLOR_FOREGROUND), t, -1);
}

/* 当前页的文档标签条（嵌入标题栏，页面本体不再画它） */
static void draw_page_tabs(app_state *s, cui_ctx *ui, int page) {
    switch (page) {
    case PAGE_LOGVIEW: logview_page_draw_tabs(ui, s->logview); break;
    case PAGE_TERM: term_page_draw_tabs(ui, s->term); break;
    case PAGE_HTTP: httpview_page_draw_tabs(ui, s->http); break;
    case PAGE_MQTT: mqttview_page_draw_tabs(ui, s->mqtt); break;
    case PAGE_TOOLS: toolview_page_draw_tabs(ui, s->tools); break;
    default: uartview_page_draw_tabs(ui, s->uartview); break;
    }
}

/* 自绘标题栏（右上区域）：左=当前页文档标签条；右=主题切换+系统窗口按钮。
 * 无程序图标/标题文本/搜索框；导航栏在左侧竖直独立占位；backdrop 已屏蔽。 */
static void draw_title_bar(app_state *s, cui_ctx *ui) {
    cui_title_bar(ui, "main/tb") {
        draw_page_tabs(s, ui, s->page);
        /* 标签条右侧拖动窗口区：至少 1.5 个系统按钮宽（46*1.5=69），多余空间也归它 */
        cui_box(ui, .width = CUI_FILL, .min_width = 69.0f) { }
        if (cui_icon_button(ui, s->topmost ? CUI_CODICON_PINNED : CUI_CODICON_PIN,
                            .size = CUI_SIZE_SM,
                            .variant = (s->topmost ? CUI_BUTTON_SECONDARY : CUI_BUTTON_DEFAULT),
                            .tooltip = s->topmost ? "取消窗口置顶" : "窗口置顶")) {
            s->topmost = !s->topmost;
            cui_app_set_topmost(NULL, s->topmost);
        }
        if (cui_icon_button(ui, s->light ? CUI_ICON_MOON : CUI_ICON_SUN, .size = CUI_SIZE_SM, .tooltip = "切换深色/浅色"))
            want_light(s, !s->light);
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
     * 返回的是"真的变了的部分"，没变的不用白推一遍。
     *
     * 只有**共享设置**会出现在这里（theme / lexer / history / bauds / favorites）。
     * 分栏比例、默认波特率、最近串口在 state.json 里，属于"本机这一次的状态"，
     * 别的实例改了也不会推过来——那是设计意图，不是漏了。 */
    cim_config_changes chg = cim_config_tick();
    if (chg.theme) {
        /* 主题以配置为准：另一个实例切了浅色，这边跟着切。light_push 让帧首那段
         * 逻辑把意图推给页面，而不是反过来被页面覆盖。 */
        s->light = cim_config_light();
        s->light_push = true;
        cui_accent accent = (cui_accent)cim_config_accent();
        if (cui_get_accent(ui) != accent) cui_set_accent(ui, accent);
    }
    if (chg.renderer) {
        /* 别的实例/手工改了 config.json：只同步选择项（同样重启后生效），不热切换 */
        int wanted = cim_config_renderer();
        if (wanted != s->renderer) s->renderer = wanted;
    }
    if (chg.python) {
        /* 别的实例/手工改了 config.json 里的 python.dll：同步选择并重建对应环境 */
        python_env_set_dll(cim_config_python_dll());
    }
    /* Python 运行时预热：首帧在界面主线程完成加载/初始化，保证退出时能在同一
     * 线程 Finalize；venv 从"未就绪"变"就绪"时补一次 site.addsitedir（处理 .pth）。 */
    {
        char py_dll[PY_ENV_PATH_CAP];
        python_env_selected_dll(py_dll, sizeof py_dll);
        if (py_dll[0] && !lex_python_initialized()) {
            char py_err[512];
            (void)lex_python_prewarm(py_err, sizeof py_err);
        }
        bool ready = python_env_venv_ready();
        if (ready && !s->py_venv_was_ready) lex_python_refresh_paths();
        s->py_venv_was_ready = ready;
    }
    if (chg.lexer) {
        /* 规则表整张换了：两边各自重新编译并换到已打开的视图上 */
        logview_page_reload_rules(ui, s->logview);
        uartview_page_reload_rules(ui, s->uartview);
    }
    /* 自定义波特率表变了：候选下拉要补上新档（默认波特率是状态，不会从这儿来） */
    if (chg.bauds) uartview_page_sync_bauds();

    /* ---- ① 数据泵：先把收到的字节搬进日志，再看主题与绘制 ----
     * 放在这里而不是 uartview_page_draw 里：接收缓冲只有 1 MB，满了会丢数据，
     * 而"这一页画不画"取决于用户停在哪个页面。数据通路不能挂在可见性上。 */
    uartview_page_tick(ui, s->uartview);

    /* 插件任务推进：选区读取/HTTP 回调到点后放进协程继续跑。每帧一次，
     * 即使当前页面不画也要跑（后台页签里发起的翻译不能停在半路）。 */
    lua_plugin_tick();

    /* HTTP 请求泵：把 httpx 完成队列搬回 UI 线程并推进响应状态；与当前页是否
     * 可见无关，后台页签里的请求也要照常收结果。 */
    httpview_page_tick(ui, s->http);
    /* MQTT 客户端泵：泵出 mqttx 事件并处理自动重连计时（与页面是否可见无关）。 */
    mqttview_page_tick(ui, s->mqtt);
    /* 开发小工具：时间戳页每秒刷新当前时间（后台页签也推进）。 */
    toolview_page_tick(ui, s->tools);

    /* 更新检查：泵 httpx 完成队列 + 启动延迟自动检查。状态翻转才弹提示，
     * 不每帧重复 toast；自动检查发现新版只提示，不擅自弹对话框。 */
    ghaccel_tick();
    updater_tick();
    {
        const updater_info *us = updater_snapshot();
        if (us->state != s->up_prev_state) {
            if (us->state == UP_AVAILABLE) {
                char t[64];
                snprintf(t, sizeof t, "发现新版本 v%s", us->latest);
                s->up_toast = cui_toast(ui, t, .tone = CUI_TONE_INFO,
                                        .action = "查看", .duration = 8.0f);
            } else if (us->state == UP_UPTODATE && us->manual) {
                cui_toast(ui, "已是最新版本", .tone = CUI_TONE_SUCCESS);
            } else if (us->state == UP_ERROR && (us->manual || s->up_prev_state == UP_DOWNLOADING)) {
                cui_toast(ui, "检查更新失败", .description = us->err, .tone = CUI_TONE_WARNING);
            } else if (us->state == UP_READY) {
                /* 下载校验完成：把更新对话框带到前台，等用户按「立即更新」 */
                s->update_open = true;
                s->update_background = false;
            }
            s->up_prev_state = us->state;
        }
        if (s->up_toast && cui_toast_action_clicked(ui, s->up_toast)) {
            s->update_open = true;
            s->up_toast = 0;
        }
    }

    /* ---- ② 主题：每帧最多切一次，且必须在任何绘制之前 ---- */
    bool page_light = logview_page_light(s->logview);
    if (page_light != s->light) {
        if (s->light_push) logview_page_set_light(s->logview, s->light);  /* 菜单改的 → 推给页面 */
        else s->light = page_light;                                      /* 工具栏按钮改的 → 跟页面 */
    }
    s->light_push = false;
    uartview_page_set_light(s->uartview, s->light);
    httpview_page_set_light(s->http, s->light);
    mqttview_page_set_light(s->mqtt, s->light);
    toolview_page_set_light(s->tools, s->light);
    if ((cui_get_theme_mode(ui) == CUI_THEME_LIGHT) != s->light)
        cui_set_theme(ui, s->light ? CUI_THEME_LIGHT : CUI_THEME_DARK);
    /* 这里也写一次：主题有两个写入口（设置菜单、日志页工具栏按钮），后者是页面
     * 说了算，只有走到这里才知道最终意图。setter 在值没变时什么都不做。 */
    cim_config_set_light(s->light);

    /* ---- ② 外壳：左竖直导航栏 + 右列（上标题栏[内嵌当前页标签条] / 下内容） ---- */
    if (s->page < 0 || s->page >= PAGE_COUNT) s->page = PAGE_UARTVIEW;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        int nav_act = -1;
        /* 侧边栏：竖直占左侧整列；selected 双向，点击写回 s->page。 */
        cui_sidenav(ui, k_nav, NAV_COUNT,
                    .id = "main/nav", .mode = &s->nav_mode, .selected = &s->page,
                    .activated = &nav_act);
        /* 设置被点亮：菜单开/关一次。紧跟侧栏调用是硬要求（浮层锚在侧栏条目上）。 */
        if (nav_act == NAV_SETTINGS) cui_popover_toggle(ui, SETTINGS_MENU);
        draw_settings_menu(s, ui);

        /* 右列：上标题栏（右上）、下内容（右下） */
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
            draw_title_bar(s, ui);
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
                draw_page(s, ui, s->page);
            }
        }
    }

    /* ---- ③ 词法规则抽屉 ----
     * 放在外壳之后：它是浮层，不该参与行布局。规则是全局的，写回配置后两个
     * 页面都要重新编译（各自有一个 rules 对象，视图持有它的裸指针）。 */
    if (lexer_panel_draw(ui, s->lexer, &s->lexer_open)) {
        logview_page_reload_rules(ui, s->logview);
        uartview_page_reload_rules(ui, s->uartview);
    }

    /* ---- ③·补 插件参数抽屉（导航栏"设置"菜单 → 插件参数…）----
     * 只编辑 plugins.json 里的持久参数；调用插件时按需读取，不需要通知页面。 */
    plugin_panel_draw(ui, s->plugin_settings, &s->plugin_settings_open);

    /* ---- ③·再补 Python 运行环境抽屉（设置菜单 → Python 运行环境…）----
     * 选择 DLL 后由后台线程创建 .venv 并刷新库列表；抽屉里只读快照。 */
    python_panel_draw(ui, s->python_settings, &s->python_settings_open);

    /* ---- ③·再补串口参数设置抽屉（设置菜单 → 串口参数…）---- */
    serial_panel_draw(ui, s->serial_settings, &s->serial_settings_open);

    /* ---- ③·再补「关于」对话框（设置菜单 → 关于…）----
     * 版本号直接取 CIM_VER_STR（与 exe 资源同源，见 version.h），不读 PE 资源。
     * 无条件调用：关闭时要靠它跑完退场动画。 */
    cui_dialog(ui, "关于 CIMTools", &s->about_open, .width = 420) {
        cui_column(ui, .gap = 6) {
            cui_text(ui, "CIMTools v" CIM_VER_STR, .size = 18.0f);
            cui_text(ui, "串口 / 日志 / 协议调试工具箱", .color = CUI_COLOR_TEXT_SECONDARY);
            if (cui_link(ui, "github.com/Hupo510/CIMTools"))
                ShellExecuteW(NULL, L"open", L"https://github.com/Hupo510/CIMTools",
                              NULL, NULL, SW_SHOWNORMAL);
            cui_separator(ui);
            bool auto_ck = cim_config_update_auto_check();
            if (cui_switch(ui, "自动检查更新", &auto_ck))
                cim_config_set_update_auto_check(auto_ck);
            cui_row(ui, .gap = 8) {
                const updater_info *us = updater_snapshot();
                if (cui_button(ui, "检查更新", .loading = us->state == UP_CHECKING))
                    updater_check(true);
                if (us->state == UP_CHECKING)
                    cui_text(ui, "正在检查…", .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                else if (us->state == UP_UPTODATE)
                    cui_text(ui, "已是最新版本", .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                else if (us->state == UP_AVAILABLE) {
                    char t[48];
                    snprintf(t, sizeof t, "发现新版本 v%s", us->latest);
                    cui_text(ui, t, .color = CUI_COLOR_ACCENT, .nowrap = true);
                } else if (us->state == UP_ERROR)
                    cui_text(ui, us->err, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }
            cui_muted(ui, "许可：MIT + STRICT NO CLAUDE（MITNC-2.0-STRICT）；第三方组件见 Licenses.txt");
        }
        cui_dialog_footer(ui) {
            if (cui_button(ui, "关闭")) s->about_open = false;
        }
    }

    /* ---- ③·再补「发现新版本」对话框（toast「查看」打开）----
     * 更新日志用 Release 正文原文；「立即更新」在步骤 4 加入，当前先给
     * 打开下载页 / 跳过此版本 / 稍后三个出口。 */
    {
        const updater_info *us = updater_snapshot();
        char title[64], desc[96];
        snprintf(title, sizeof title, "发现新版本 v%s", us->latest[0] ? us->latest : "?");
        snprintf(desc, sizeof desc, "当前 v%s → v%s", CIM_VER_STR, us->latest);
        cui_dialog(ui, title, &s->update_open, .width = 560, .description = desc) {
            cui_scroll(ui, .id = "up.notes", .height = CUI_PX(300)) {
                cui_text(ui, us->notes[0] ? us->notes : "（该版本没有填写更新说明）");
            }
            if (us->state == UP_DOWNLOADING) {
                /* 进度来自 uv 线程的原子写；total 为 0（无 Content-Length）时
                 * 退化为不确定态滚动条。 */
                char lbl[96];
                if (us->dl_total > 0)
                    snprintf(lbl, sizeof lbl, "正在下载新版本（%.1f / %.1f MB）",
                             (double)us->dl_now / 1048576.0, (double)us->dl_total / 1048576.0);
                else
                    snprintf(lbl, sizeof lbl, "正在下载新版本…");
                float frac = us->dl_total > 0
                    ? (float)((double)us->dl_now / (double)us->dl_total) : 0.0f;
                cui_progress(ui, frac, .indeterminate = us->dl_total <= 0,
                           .label = lbl, .show_value = us->dl_total > 0);
            }
            if (us->state == UP_ERROR && us->err[0])
                cui_text(ui, us->err, .color = CUI_COLOR_DANGER);
            cui_muted(ui, "自动更新会重启本程序；下载中断会从已下载部分续传；其它已打开的实例需自行重启后生效。");
            cui_dialog_footer(ui) {
                if (us->state == UP_AVAILABLE && us->exe_url[0]) {
                    if (cui_button(ui, "立即更新", .variant = CUI_BUTTON_PRIMARY))
                        updater_download();
                    if (cui_button(ui, "后台更新")) {
                        updater_download();
                        s->update_background = true;
                        s->update_open = false;
                    }
                } else if (us->state == UP_ERROR && us->exe_url[0]) {
                    if (cui_button(ui, "重试", .variant = CUI_BUTTON_PRIMARY))
                        updater_download();
                } else if (us->state == UP_DOWNLOADING) {
                    cui_button(ui, "正在下载…", .loading = true, .disabled = true);
                } else if (us->state == UP_READY) {
                    if (cui_button(ui, "立即更新", .variant = CUI_BUTTON_PRIMARY)) {
                        if (updater_apply()) cui_app_quit(s->app);
                        else cui_toast(ui, "无法自动更新", .description = us->err,
                                       .tone = CUI_TONE_WARNING);
                    }
                }
                if (cui_button(ui, "打开下载页") && us->page_url[0]) {
                    wchar_t w[1024];
                    MultiByteToWideChar(CP_UTF8, 0, us->page_url, -1, w, 1024);
                    ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
                }
                if (cui_button(ui, "跳过此版本")) {
                    cim_config_set_update_skip(us->latest);
                    s->update_open = false;
                }
                if (cui_button(ui, "稍后")) s->update_open = false;
            }
        }
        /* 下载中点右上角叉（或 Esc/点外）关闭对话框 → 自动转后台更新，
         * 浮动圆环继续显示进度；下载本身不受影响。 */
        if (us->state == UP_DOWNLOADING && !s->update_open)
            s->update_background = true;
    }

    /* ---- ③·再补 后台更新浮动圆环（下载中且选择了后台）----
     * 右下角绝对定位；点击重新打开更新对话框。 */
    {
        const updater_info *us = updater_snapshot();
        if (s->update_background && us->state == UP_DOWNLOADING) {
            cui_vec2 vs = cui_viewport_size(ui);
            float sz = 56;
            cui_rect rr = { vs.x - sz - 16, vs.y - sz - 16, sz, sz };
            up_ring_data rd;
            rd.frac = us->dl_total > 0 ? (float)((double)us->dl_now / (double)us->dl_total) : 0;
            rd.pct = (int)(rd.frac * 100 + 0.5f);
            cui_canvas_result cr = cui_overlay_canvas(ui, "up.ring", rr, up_ring_paint, &rd, sizeof rd);
            cui_tooltip(ui, "后台下载更新中，点击查看");
            if (cr.clicked) { s->update_open = true; s->update_background = false; }
        }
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

#ifdef _WIN32
/* 命令行开关扫描（--version / --selftest 这类"查询即退出"的命令用）。 */
static bool has_flag(const wchar_t *flag) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    bool found = false;
    for (int i = 1; i < argc; i++)
        if (!wcscmp(argv[i], flag)) { found = true; break; }
    LocalFree(argv);
    return found;
}

/* GUI 子系统没有自己的控制台：先 AttachConsole 到父进程（cmd/PowerShell）写
 * stdout；没有父控制台（双击运行）就退化成 MessageBox。 */
static void console_out(const char *line) {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD n = 0;
        if (out && out != INVALID_HANDLE_VALUE)
            WriteFile(out, line, (DWORD)strlen(line), &n, NULL);
        FreeConsole();
    } else {
        wchar_t w[512];
        MultiByteToWideChar(CP_UTF8, 0, line, -1, w, 512);
        MessageBoxW(NULL, w, L"CIMTools", MB_OK | MB_ICONINFORMATION);
    }
}

/* --apply-update <旧 exe 路径> <旧 pid>：更新器模式，由 updater_apply 启动的
 * **新 exe** 走这里：等旧进程退出 → 旧 exe 改名 .bak → 新 exe（本进程自身）
 * 移入旧路径 → 重启旧路径。必须在 cim_config_load / 建窗口之前处理：这个
 * 实例只是"搬运工"，不读配置、不建窗口、不碰配置锁。
 * 返回 -1 = 不是更新器模式（正常启动）；否则为进程退出码。
 *
 * 为什么改名而不是覆盖：Windows 下运行中的 exe 映像不能删除/覆盖，但**可以
 * 改名**；多开的其它实例仍锁着旧映像时改名照样成功，它们继续跑旧版直到退出。 */
static int apply_update_mode(void) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return -1;
    int at = -1;
    for (int i = 1; i < argc; i++)
        if (!wcscmp(argv[i], L"--apply-update")) { at = i; break; }
    if (at < 0 || at + 2 >= argc) { LocalFree(argv); return -1; }
    wchar_t old[1024];
    wcsncpy(old, argv[at + 1], 1023);
    old[1023] = 0;
    DWORD pid = (DWORD)wcstoul(argv[at + 2], NULL, 10);
    LocalFree(argv);

    wchar_t self[1024];
    DWORD n = GetModuleFileNameW(NULL, self, 1024);
    if (!n || n >= 1024) return 1;

    /* 等旧进程正常退出（最多 30 s）。宁可更新失败，不杀用户进程丢数据。 */
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (p) {
        DWORD w = WaitForSingleObject(p, 30000);
        CloseHandle(p);
        if (w == WAIT_TIMEOUT) {
            MessageBoxW(NULL, L"旧进程 30 秒内未退出，更新已取消（原程序不受影响）。",
                        L"CIMTools 更新", MB_OK | MB_ICONWARNING);
            return 1;
        }
    }

    wchar_t bak[1100];
    _snwprintf(bak, 1100, L"%s.bak", old);
    bak[1099] = 0;
    DeleteFileW(bak);   /* 上次残留；删不掉（别的实例在跑）时下面改名会失败并报错 */
    if (!MoveFileExW(old, bak, 0)) {
        MessageBoxW(NULL, L"无法备份旧版本（可能还有其它实例在运行），更新已取消。",
                    L"CIMTools 更新", MB_OK | MB_ICONWARNING);
        return 1;
    }
    if (!MoveFileExW(self, old, 0)) {
        /* 跨盘符：不带 COPY_ALLOWED 的 MoveFileEx 会失败，退化为复制+删源 */
        if (!CopyFileW(self, old, FALSE)) {
            MoveFileExW(bak, old, 0);   /* 回滚，保住旧版 */
            MessageBoxW(NULL, L"无法移入新版本，已回滚到旧版本。",
                        L"CIMTools 更新", MB_OK | MB_ICONERROR);
            return 1;
        }
        DeleteFileW(self);
    }

    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (CreateProcessW(old, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        MessageBoxW(NULL, L"更新完成，但重启失败，请手动打开程序。",
                    L"CIMTools 更新", MB_OK | MB_ICONWARNING);
        return 1;
    }
    return 0;
}
#endif

int main(void) {
#ifdef _WIN32
    /* 查询命令：必须在 cim_config_load / 建窗口之前处理，不启动应用。 */
    if (has_flag(L"--version")) {
        console_out("CIMTools v" CIM_VER_STR "\n");
        return 0;
    }
    if (has_flag(L"--selftest")) {
        int fails = updater_selftest();
        int gfails = ghaccel_selftest();
        char line[128];
        snprintf(line, sizeof line, "updater selftest: %d fails\nghaccel selftest: %d fails\n",
                 fails, gfails);
        console_out(line);
        return (fails || gfails) ? 1 : 0;
    }
    {
        int au = apply_update_mode();
        if (au >= 0) return au;
    }
#endif
    app_state s;
    memset(&s, 0, sizeof s);
#ifdef CIM_HARNESS
    s_harness_state = &s;
#endif
    s.page = PAGE_UARTVIEW;
    s.nav_mode = CUI_SIDENAV_COMPACT;

    /* 配置最先读：主题、强调色要在建窗口之前定下来（窗口的第一帧就是最终配色，
     * 不会先闪一下深色再变浅）。读不到文件时全部走默认值，不算错误。 */
    cim_config_load();
    s.light = cim_config_light();
    s.renderer = cim_config_renderer();
    /* 插件持久参数（plugins.json）与 config 同目录；文件不存在/损坏都按默认值。 */
    plugin_settings_load();

    /* 内嵌的 script 资源（api 接口说明 + examples 示例）同步到
     * %LOCALAPPDATA%\CIMTools\script：按文件比对，只写真正新增/变过的那些，
     * 用户改过的保留。失败（目录不可写、包损坏）只降级，不影响启动。 */
    lua_pack_deploy();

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
    desc.renderer = s.renderer ? CUI_RENDERER_GPU : CUI_RENDERER_OPENGL;
    desc.custom_title_bar = true;   /* 自绘标题栏：搜索定位 + 主题/背景按钮 + 系统窗口按钮 */
    desc.load_system_cjk = true;    /* 中文回退 */

#ifdef CIM_HARNESS
    /* 注入脚本按帧号推进，而界面静止时 cui_app_frame 会阻塞等事件——不强制连续
     * 出帧的话，脚本可能永远等不到第 N 帧，表现就是"命令卡死不动"。
     * CIM_IDLE=1 关掉这一条：脚本仍按帧号推进（帧还会来，只是不再每 1/60 秒一帧），
     * 用来量真实应用的**空闲**行为（正式版没有 continuous，见 hook_page_tick）。 */
    {
        const char *idle = getenv("CIM_IDLE");
        desc.continuous = !(idle && idle[0] == '1');
    }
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
    s.active_renderer = cui_app_renderer(s.app) == CUI_RENDERER_GPU ? 1 : 0;
    if (s.active_renderer == 1) {
        s.d3d_checked = true;
        s.d3d_available = true;
    }
    if (desc.renderer == CUI_RENDERER_GPU && !s.active_renderer) {
        /* 配置要 D3D12 但当前环境起不来：本次回退 OpenGL，并把配置改回与实际一致 */
        s.d3d_checked = true;
        s.d3d_available = false;
        s.renderer = 0;
        cim_config_set_renderer(0);
    }

    cui_ctx *ui = cui_app_ui(s.app);

    /* 把窗口句柄交给配置监听线程：它发现别的实例改了配置会往这里 PostMessage，
     * 把睡在消息循环里的主循环叫醒（静止时不出帧，也就没人去同步）。 */
    cim_config_attach_window(cui_app_native_window(s.app));

    /* 插件扫描在后台线程跑（不阻塞启动）：递归读 %LOCALAPPDATA%\CIMTools\script\plugins
     * 下所有 *.lua 的头部；完成时经 waker 敲醒主循环，菜单下次展开即可看到插件。 */
    lua_plugin_registry_set_waker(app_wake, s.app);
    lua_plugin_registry_start();

    /* Python 运行环境：读 config.json 的 python.dll，后台检查/创建对应版本的
     * 虚拟环境并读取已安装库；工作线程完成时通过 waker 叫醒界面刷新抽屉。 */
    python_env_init(cim_config_python_dll());
    python_env_set_waker(app_wake, s.app);

    /* 更新检查：自己的 httpx 客户端，完成时同样经 waker 敲醒主循环。
     * 自动检查的调度（启动 5 秒后、每天至多一次）在 updater_tick 里。 */
    updater_init(app_wake, s.app);
    ghaccel_init(app_wake, s.app);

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
    /* 终端页：不依赖 CUI 上下文就能建（它自己的缓冲是普通内存），但要在主循环
     * 之前建好——第一帧就要能画。 */
    s.term = term_page_create();
    if (!s.term) {
        uartview_page_destroy(s.uartview);
        logview_page_destroy(s.logview);
        cui_app_destroy(s.app);
        return 7;
    }
    s.http = httpview_page_create(ui);
    if (!s.http) {
        term_page_destroy(s.term);
        uartview_page_destroy(s.uartview);
        logview_page_destroy(s.logview);
        cui_app_destroy(s.app);
        return 8;
    }
    httpview_page_set_waker(s.http, app_wake, s.app);
    s.mqtt = mqttview_page_create(ui);
    if (!s.mqtt) {
        httpview_page_destroy(s.http);
        term_page_destroy(s.term);
        uartview_page_destroy(s.uartview);
        logview_page_destroy(s.logview);
        cui_app_destroy(s.app);
        return 9;
    }
    mqttview_page_set_waker(s.mqtt, app_wake, s.app);
    s.tools = toolview_page_create(ui);
    if (!s.tools) {
        mqttview_page_destroy(s.mqtt);
        httpview_page_destroy(s.http);
        term_page_destroy(s.term);
        uartview_page_destroy(s.uartview);
        logview_page_destroy(s.logview);
        cui_app_destroy(s.app);
        return 10;
    }
    /* 收包线程要能把界面从"无限等待"里叫醒：否则界面闲着时没有帧，数据泵不跑，
     * 1 MB 接收缓冲满了就静默丢包（见 uartview_page_tick 的说明）。 */
    uartview_page_set_waker(s.uartview, app_wake, s.app);
    /* 终端页同理，理由不同：脚本在终端线程里跑，`sys.write` 画的进度条不会
     * 让界面重画，没有这个唤醒就变成"一秒跳一次"（见 term_page_set_waker）。 */
    term_page_set_waker(s.term, app_wake, s.app);
    /* 串口插拔交给系统通知：注册设备通知，并在窗口消息循环里接 WM_DEVICECHANGE。
     * 之后设备列表只在真发生插拔时变化，不再定时重枚举。注销由页面销毁时
     * 自己做（窗口还活着），这里不需要配对调用。 */
    uartview_page_watch_devices(s.uartview, s.app);
    s.lexer = lexer_panel_create();
    if (!s.lexer) {
        toolview_page_destroy(s.tools);
        mqttview_page_destroy(s.mqtt);
        httpview_page_destroy(s.http);
        term_page_destroy(s.term);
        uartview_page_destroy(s.uartview);
        logview_page_destroy(s.logview);
        cui_app_destroy(s.app);
        return 6;
    }
    s.plugin_settings = plugin_panel_create();
    if (!s.plugin_settings) {
        lexer_panel_destroy(s.lexer);
        toolview_page_destroy(s.tools);
        mqttview_page_destroy(s.mqtt);
        httpview_page_destroy(s.http);
        term_page_destroy(s.term);
        uartview_page_destroy(s.uartview);
        logview_page_destroy(s.logview);
        cui_app_destroy(s.app);
        return 6;
    }
    s.python_settings = python_panel_create();
    if (!s.python_settings) {
        plugin_panel_destroy(s.plugin_settings);
        lexer_panel_destroy(s.lexer);
        toolview_page_destroy(s.tools);
        mqttview_page_destroy(s.mqtt);
        httpview_page_destroy(s.http);
        term_page_destroy(s.term);
        uartview_page_destroy(s.uartview);
        logview_page_destroy(s.logview);
        cui_app_destroy(s.app);
        return 6;
    }
    s.serial_settings = serial_panel_create();
    if (!s.serial_settings) {
        python_panel_destroy(s.python_settings);
        plugin_panel_destroy(s.plugin_settings);
        lexer_panel_destroy(s.lexer);
        toolview_page_destroy(s.tools);
        mqttview_page_destroy(s.mqtt);
        httpview_page_destroy(s.http);
        term_page_destroy(s.term);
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
    plugin_panel_destroy(s.plugin_settings);
    python_panel_destroy(s.python_settings);
    serial_panel_destroy(s.serial_settings);
    term_page_destroy(s.term);
    toolview_page_destroy(s.tools);
    mqttview_page_destroy(s.mqtt);
    httpview_page_destroy(s.http);
    uartview_page_destroy(s.uartview);
    logview_page_destroy(s.logview);
    /* 页面与抽屉都拆完后再收插件：标注会话/设置抽屉不再持有注册表里的插件指针。 */
    plugin_settings_shutdown();
    lua_plugin_registry_shutdown();
    lua_plugin_runtime_shutdown();
    /* 所有 Lua 虚拟机（终端/串口/插件）都已销毁，再回收内嵌 Python 与工作线程。 */
    lex_python_shutdown();
    python_env_shutdown();
    updater_shutdown();
    ghaccel_shutdown();
    /* 先停配置目录监听（等待监听线程退出，期间它可能还会往主窗口 PostMessageW 叫醒），
     * 再销毁窗口与渲染后端：顺序反了会把消息投给已销毁的 HWND。 */
    cim_config_shutdown();
    cui_app_destroy(s.app);
    return 0;
}
