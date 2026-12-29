/*
 * CUI：面向 C 的现代原生 UI 组件。
 *
 * 整个组件库只需一个头文件。窗口层位于 cui_app.h，渲染器位于
 * cui_render.h，因此既可以使用 CUI 内置的窗口后端，也可以接入你自己的引擎。
 *
 *     #include <cui/cui.h>
 *     #include <cui/cui_app.h>
 *
 *     int main(void) {
 *         cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Hello" });
 *         bool on = false;
 *         while (cui_app_frame(app)) {
 *             cui_ctx *ui = cui_app_ui(app);
 *             cui_column(ui, .pad = 24, .gap = 12) {
 *                 cui_heading(ui, "Hello, CUI", 2);
 *                 cui_switch(ui, "Notifications", &on);
 *                 if (cui_button(ui, "Save", .variant = CUI_BUTTON_PRIMARY))
 *                     cui_toast(ui, "Saved", .tone = CUI_TONE_SUCCESS);
 *             }
 *         }
 *         cui_app_destroy(app);
 *     }
 *
 * 约定
 *   - 立即模式：每帧调用组件函数。函数返回发生了什么（点击、变更），
 *     并读写你自己的变量。
 *   - 每个接受选项的组件都有一个带具名参数的宏形式：
 *     cui_button(ui, "Save", .variant = CUI_BUTTON_PRIMARY)。
 *     *_ex 函数接受指向选项结构体的指针（在 C++ 中很方便）。
 *   - 容器使用作用域：cui_row(ui, .gap = 8) { ... }。不要在作用域内
 *     `return` 或 `break`；需要提前退出时使用显式的 begin/end 函数。
 *   - 单位是逻辑点。CUI 会为高 DPI 屏幕缩放一切。
 *   - 字符串是 UTF-8。"Label##key" 显示 "Label"，但用整个字符串作为
 *     标识，因此两个按钮可以共享同一个可见标签。"Label###key" 只使用
 *     "###key"，因此标签可以变化（计数、翻译），而组件保持其状态与聚焦。
 *
 * MIT 许可证。见 LICENSE。
 */
#ifndef CUI_H
#define CUI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

#include "cui_icons.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CUI_VERSION_MAJOR 1
#define CUI_VERSION_MINOR 5
#define CUI_VERSION_PATCH 0
#define CUI_VERSION_STRING "1.5.0"

#ifndef CUI_API
#  if defined(_WIN32) && defined(CUI_SHARED) && defined(CUI_BUILDING)
#    define CUI_API __declspec(dllexport)
#  elif defined(_WIN32) && defined(CUI_SHARED)
#    define CUI_API __declspec(dllimport)
#  elif defined(__GNUC__) && defined(CUI_SHARED)
#    define CUI_API __attribute__((visibility("default")))
#  else
#    define CUI_API
#  endif
#endif

#if defined(__GNUC__) || defined(__clang__)
#  define CUI_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#else
#  define CUI_PRINTF(fmt, args)
#endif

/* ------------------------------------------------------------------------ */
/* 基本类型 */
/* ------------------------------------------------------------------------ */

typedef struct cui_ctx cui_ctx;
typedef uint32_t cui_id;

/* C 中使用复合字面量，C++ 中使用花括号初始化。 */
#ifdef __cplusplus
#  define CUI__LIT(T) T
#else
#  define CUI__LIT(T) (T)
#endif

typedef struct cui_vec2 { float x, y; } cui_vec2;
typedef struct cui_rect { float x, y, w, h; } cui_rect;
typedef struct cui_color { uint8_t r, g, b, a; } cui_color;

#define CUI_RGB(hex)  (CUI__LIT(cui_color){ (uint8_t)(((hex) >> 16) & 0xff), (uint8_t)(((hex) >> 8) & 0xff), (uint8_t)((hex) & 0xff), 255 })
#define CUI_RGBA(hex) (CUI__LIT(cui_color){ (uint8_t)(((hex) >> 24) & 0xff), (uint8_t)(((hex) >> 16) & 0xff), (uint8_t)(((hex) >> 8) & 0xff), (uint8_t)((hex) & 0xff) })
#define CUI_TRANSPARENT (CUI__LIT(cui_color){ 0, 0, 0, 0 })

/* 语义颜色。使用这些颜色代替原始颜色，使 UI 跟随主题（浅色/深色）与强调色。
 * 凡是可以使用 cui_color 的地方都可以使用它们。 */
typedef enum cui_token {
    CUI_TOKEN_NONE = 0,
    CUI_TOKEN_BACKGROUND, CUI_TOKEN_SURFACE, CUI_TOKEN_SURFACE_RAISED, CUI_TOKEN_SURFACE_MUTED,
    CUI_TOKEN_FOREGROUND, CUI_TOKEN_TEXT_SECONDARY, CUI_TOKEN_TEXT_MUTED,
    CUI_TOKEN_BORDER, CUI_TOKEN_BORDER_SUBTLE, CUI_TOKEN_BORDER_STRONG,
    CUI_TOKEN_ACCENT, CUI_TOKEN_ACCENT_STRONG, CUI_TOKEN_ACCENT_SUBTLE, CUI_TOKEN_ACCENT_FOREGROUND,
    CUI_TOKEN_SUCCESS, CUI_TOKEN_WARNING, CUI_TOKEN_DANGER, CUI_TOKEN_INFO,
    CUI_TOKEN_CONTROL_ON, CUI_TOKEN_CONTROL_GLYPH, CUI_TOKEN_CONTROL_TRACK,
    CUI_TOKEN_CONTROL_TRACK_HOVER, CUI_TOKEN_CONTROL_THUMB, CUI_TOKEN_CONTROL_THUMB_ON,
    CUI_TOKEN_HOVER, CUI_TOKEN_ACTIVE, CUI_TOKEN_SCRIM, CUI_TOKEN_FOCUS_RING,
    CUI_TOKEN_SERIES_1, CUI_TOKEN_SERIES_2, CUI_TOKEN_SERIES_3, CUI_TOKEN_SERIES_4,
    CUI_TOKEN_SERIES_5, CUI_TOKEN_SERIES_6,
    CUI_TOKEN_CHROME,          /* 标题栏/文档标签条底色：亮色#F4F4F4(比白背景暗一点)，暗色=BACKGROUND */
    CUI_TOKEN_COUNT
} cui_token;

#define CUI_TOKEN_COLOR(t) (CUI__LIT(cui_color){ (uint8_t)(t), 0xC5, 0x1D, 0 })
#define CUI_COLOR_BACKGROUND      CUI_TOKEN_COLOR(CUI_TOKEN_BACKGROUND)
#define CUI_COLOR_SURFACE         CUI_TOKEN_COLOR(CUI_TOKEN_SURFACE)
#define CUI_COLOR_SURFACE_RAISED  CUI_TOKEN_COLOR(CUI_TOKEN_SURFACE_RAISED)
#define CUI_COLOR_SURFACE_MUTED   CUI_TOKEN_COLOR(CUI_TOKEN_SURFACE_MUTED)
#define CUI_COLOR_CHROME          CUI_TOKEN_COLOR(CUI_TOKEN_CHROME)
#define CUI_COLOR_FOREGROUND      CUI_TOKEN_COLOR(CUI_TOKEN_FOREGROUND)
#define CUI_COLOR_TEXT_SECONDARY  CUI_TOKEN_COLOR(CUI_TOKEN_TEXT_SECONDARY)
#define CUI_COLOR_TEXT_MUTED      CUI_TOKEN_COLOR(CUI_TOKEN_TEXT_MUTED)
#define CUI_COLOR_BORDER          CUI_TOKEN_COLOR(CUI_TOKEN_BORDER)
#define CUI_COLOR_BORDER_SUBTLE   CUI_TOKEN_COLOR(CUI_TOKEN_BORDER_SUBTLE)
#define CUI_COLOR_BORDER_STRONG   CUI_TOKEN_COLOR(CUI_TOKEN_BORDER_STRONG)
#define CUI_COLOR_ACCENT          CUI_TOKEN_COLOR(CUI_TOKEN_ACCENT)
#define CUI_COLOR_ACCENT_STRONG   CUI_TOKEN_COLOR(CUI_TOKEN_ACCENT_STRONG)
#define CUI_COLOR_ACCENT_SUBTLE   CUI_TOKEN_COLOR(CUI_TOKEN_ACCENT_SUBTLE)
#define CUI_COLOR_ACCENT_FOREGROUND CUI_TOKEN_COLOR(CUI_TOKEN_ACCENT_FOREGROUND)
#define CUI_COLOR_SUCCESS         CUI_TOKEN_COLOR(CUI_TOKEN_SUCCESS)
#define CUI_COLOR_WARNING         CUI_TOKEN_COLOR(CUI_TOKEN_WARNING)
#define CUI_COLOR_DANGER          CUI_TOKEN_COLOR(CUI_TOKEN_DANGER)
#define CUI_COLOR_INFO            CUI_TOKEN_COLOR(CUI_TOKEN_INFO)
#define CUI_COLOR_HOVER           CUI_TOKEN_COLOR(CUI_TOKEN_HOVER)
#define CUI_COLOR_SCRIM           CUI_TOKEN_COLOR(CUI_TOKEN_SCRIM)
#define CUI_COLOR_SERIES(n)       CUI_TOKEN_COLOR(CUI_TOKEN_SERIES_1 + ((n) % 6))

/* ------------------------------------------------------------------------ */
/* 上下文与帧 */
/* ------------------------------------------------------------------------ */

typedef enum cui_theme_mode { CUI_THEME_LIGHT = 0, CUI_THEME_DARK = 1 } cui_theme_mode;

typedef enum cui_accent {
    CUI_ACCENT_NEUTRAL = 0, CUI_ACCENT_VIOLET, CUI_ACCENT_BLUE, CUI_ACCENT_GREEN,
    CUI_ACCENT_AMBER, CUI_ACCENT_ORANGE, CUI_ACCENT_CORAL, CUI_ACCENT_ROSE,
    CUI_ACCENT_COUNT
} cui_accent;

typedef enum cui_texture_format { CUI_TEXTURE_R8 = 1, CUI_TEXTURE_RGBA8 = 4 } cui_texture_format;
typedef uintptr_t cui_texture;

/* CUI 与渲染器通信的方式。内置渲染器会替你填充它
 * （cui_render_gl_iface / cui_render_sw_iface）。实现它即可让 CUI 搭配任意
 * 图形 API。 */
typedef struct cui_renderer_iface {
    void *user;
    cui_texture (*texture_create)(void *user, int w, int h, cui_texture_format fmt, const void *pixels);
    void (*texture_update)(void *user, cui_texture tex, int x, int y, int w, int h, const void *pixels, int stride);
    void (*texture_destroy)(void *user, cui_texture tex);
} cui_renderer_iface;

typedef struct cui_allocator {
    void *(*alloc)(size_t size, void *user);
    void *(*realloc)(void *ptr, size_t size, void *user);
    void (*free)(void *ptr, void *user);
    void *user;
} cui_allocator;

/* 零值继承父级方向，在上下文根部则为 LTR。启用文本整形时，AUTO 使用后代文本中
 * 第一个强方向字符，忽略显式指定方向的子树。未启用文本整形时，AUTO 解析为 LTR。 */
typedef enum cui_direction {
    CUI_DIRECTION_INHERIT = 0, CUI_DIRECTION_LTR, CUI_DIRECTION_RTL, CUI_DIRECTION_AUTO
} cui_direction;

typedef struct cui_ctx_desc {
    cui_renderer_iface renderer;      /* 绘制所必需；可以稍后设置 */
    cui_allocator allocator;          /* 可选，默认为 malloc/free */
    cui_theme_mode theme;
    cui_accent accent;
    bool no_default_fonts;            /* 跳过内嵌的 Inter/Geist/Lucide 字体 */
    bool load_system_cjk;             /* 加载系统 CJK 字体作为回退（DirectWrite 路径已自带系统回退） */
    cui_direction direction;
} cui_ctx_desc;

CUI_API cui_ctx *cui_create(const cui_ctx_desc *desc);
CUI_API void cui_destroy(cui_ctx *ui);
CUI_API void cui_set_renderer(cui_ctx *ui, const cui_renderer_iface *renderer);

/* 可绘制区域的尺寸，以逻辑点计，以及到像素的缩放比
 * （典型 Retina 显示屏上为 2.0）。 */
CUI_API void cui_set_viewport(cui_ctx *ui, float width, float height, float scale);
CUI_API cui_vec2 cui_viewport_size(cui_ctx *ui);
CUI_API float cui_dpi_scale(cui_ctx *ui);

/* dt 是自上一帧起经过的时间，单位为秒。
 * 计时器使用完整时间间隔（最长一小时）。空闲后动画步长会被限制。 */
CUI_API void cui_begin_frame(cui_ctx *ui, float dt);
CUI_API void cui_end_frame(cui_ctx *ui);

/* 有内容正在动画或输入仍在稳定时为真。为假时，事件驱动应用可以休眠到下一个输入
 * 事件。 */
CUI_API bool cui_needs_redraw(cui_ctx *ui);
/* CUI 希望绘制下一帧所需的秒数（用于光标闪烁、提示气泡、轻提示）。
 * 负值表示“仅在输入时”。 */
CUI_API float cui_next_wakeup(cui_ctx *ui);
CUI_API void cui_request_redraw(cui_ctx *ui);
/* 即使没有输入，也在这么多秒内请求一帧，用于按计时器变化的内容（时钟、轮询、
 * 倒计时）。需要时每帧调用；随后空闲的应用会休眠到最早的那个时刻，而不是持续
 * 重绘。 */
CUI_API void cui_request_wakeup(cui_ctx *ui, float seconds);
CUI_API double cui_time(cui_ctx *ui);
CUI_API float cui_delta_time(cui_ctx *ui);   /* 距上一帧的秒数 */
CUI_API uint64_t cui_frame_count(cui_ctx *ui);

/* ------------------------------------------------------------------------ */
/* 输入（由平台层调用） */
/* ------------------------------------------------------------------------ */

typedef enum cui_mouse_button { CUI_MOUSE_LEFT = 0, CUI_MOUSE_RIGHT = 1, CUI_MOUSE_MIDDLE = 2 } cui_mouse_button;

typedef enum cui_key {
    CUI_KEY_NONE = 0,
    CUI_KEY_TAB, CUI_KEY_ENTER, CUI_KEY_ESCAPE, CUI_KEY_BACKSPACE, CUI_KEY_DELETE, CUI_KEY_SPACE,
    CUI_KEY_LEFT, CUI_KEY_RIGHT, CUI_KEY_UP, CUI_KEY_DOWN,
    CUI_KEY_HOME, CUI_KEY_END, CUI_KEY_PAGE_UP, CUI_KEY_PAGE_DOWN,
    CUI_KEY_A, CUI_KEY_B, CUI_KEY_C, CUI_KEY_D, CUI_KEY_E, CUI_KEY_F, CUI_KEY_G, CUI_KEY_H, CUI_KEY_I,
    CUI_KEY_J, CUI_KEY_K, CUI_KEY_L, CUI_KEY_M, CUI_KEY_N, CUI_KEY_O, CUI_KEY_P, CUI_KEY_Q, CUI_KEY_R,
    CUI_KEY_S, CUI_KEY_T, CUI_KEY_U, CUI_KEY_V, CUI_KEY_W, CUI_KEY_X, CUI_KEY_Y, CUI_KEY_Z,
    CUI_KEY_0, CUI_KEY_1, CUI_KEY_2, CUI_KEY_3, CUI_KEY_4, CUI_KEY_5, CUI_KEY_6, CUI_KEY_7, CUI_KEY_8, CUI_KEY_9,
    CUI_KEY_MINUS, CUI_KEY_EQUAL, CUI_KEY_COMMA, CUI_KEY_PERIOD, CUI_KEY_SLASH,
    CUI_KEY_F1, CUI_KEY_F2, CUI_KEY_F3, CUI_KEY_F4, CUI_KEY_F5, CUI_KEY_F6,
    CUI_KEY_F7, CUI_KEY_F8, CUI_KEY_F9, CUI_KEY_F10, CUI_KEY_F11, CUI_KEY_F12,
    CUI_KEY_LEFT_BRACKET, CUI_KEY_RIGHT_BRACKET, CUI_KEY_SEMICOLON,
    CUI_KEY_APOSTROPHE, CUI_KEY_BACKSLASH, CUI_KEY_GRAVE,
    CUI_KEY_COUNT
} cui_key;

typedef enum cui_mod {
    CUI_MOD_SHIFT = 1 << 0,
    CUI_MOD_CTRL  = 1 << 1,
    CUI_MOD_ALT   = 1 << 2,
    CUI_MOD_SUPER = 1 << 3   /* macOS 上为 Command 键，其他平台为 Windows 键 */
} cui_mod;

/* “主”快捷键修饰键：macOS 上为 Command，其他平台为 Ctrl。 */
#if defined(__APPLE__)
#  define CUI_MOD_PRIMARY CUI_MOD_SUPER
#else
#  define CUI_MOD_PRIMARY CUI_MOD_CTRL
#endif

typedef enum cui_cursor {
    CUI_CURSOR_ARROW = 0, CUI_CURSOR_HAND, CUI_CURSOR_TEXT, CUI_CURSOR_RESIZE_EW,
    CUI_CURSOR_RESIZE_NS, CUI_CURSOR_MOVE, CUI_CURSOR_NOT_ALLOWED, CUI_CURSOR_COUNT
} cui_cursor;

/* 可选的应用自持输入捕获，在旧式聚合之前执行。
 * 在 UI 线程上同步运行。事件与文本存储仅在回调期间借用。返回 true 消费该事件；
 * 返回 false 保留既有组件行为。回调内不允许构建 UI 或注入输入。需要保留的文本
 * 要复制。释放 user 前先注销。
 * 要重放捕获的输入，先注销，调用既有的 cui_input_* 入口，然后重新注册。
 * 旧式重放保留既有的文本长度限制。队列上限与错误策略由调用方负责。
 * 按键事件会保留每次调用，包括重复按下与仅修饰键的 CUI_KEY_NONE 事件。
 * 触摸事件（cui_input_touch 与 cui_input_touch_move）也以 CUI_INPUT_TOUCH 和
 * CUI_INPUT_TOUCH_MOVE 经过此接口。文件拖放不由此接口拦截。 */
typedef enum cui_input_event_kind {
    CUI_INPUT_MOUSE_MOVE, CUI_INPUT_MOUSE_BUTTON, CUI_INPUT_MOUSE_LEAVE,
    CUI_INPUT_SCROLL, CUI_INPUT_KEY, CUI_INPUT_TEXT, CUI_INPUT_FOCUS,
    CUI_INPUT_TOUCH, CUI_INPUT_TOUCH_MOVE
} cui_input_event_kind;
typedef struct cui_input_event {
    cui_input_event_kind kind;
    cui_vec2 position;          /* 仅鼠标移动与触摸 */
    cui_vec2 delta;             /* 仅滚动，单位与 cui_input_scroll 相同 */
    cui_mouse_button button;   /* 仅鼠标按键 */
    cui_key key;               /* 仅按键 */
    int mods;                  /* 仅按键；同时跟踪仅修饰键的事件 */
    int finger;                /* 仅触摸 */
    bool down;                 /* 仅按键/鼠标键/触摸 */
    bool focused;              /* 仅窗口聚焦 */
    const char *text;          /* 仅文本；以 NUL 结尾，借用 */
} cui_input_event;
typedef bool (*cui_input_hook_fn)(cui_ctx *ui, const cui_input_event *event, void *user);
/* NULL 表示注销。在输入投递之前安装；不要在钩子内部修改。 */
CUI_API void cui_set_input_hook(cui_ctx *ui, cui_input_hook_fn hook, void *user);

/* 在 begin_frame 之后、组件提交之前派发一个捕获的 KEY、TEXT 或 FOCUS 事件。派发
 * 时注销捕获。物理按键与修饰键状态在路由之前更新；返回 true 会阻止动作，但不阻
 * 止记账。返回 false 允许 CUI 执行默认行为，包括路由拒绝后仍进行 Tab 遍历。已处
 * 理的按下事件在释放之前不能驱动默认的按住动作。非活动输入只更新物理状态；FOCUS
 * 仍会调用 route 以通知生命周期。route 与文本是同步借用的。不要在 route 内构建
 * UI、递归、注入输入或修改钩子。命令类型、键位映射、回退作用域、排队以及任何所
 * 需的对账流程都由宿主负责。已处理的按键不会抑制单独投递的已提交文本。既有输入
 * 入口对选择退出的调用方保持其旧式行为。 */
typedef bool (*cui_input_route_fn)(cui_ctx *ui, void *user, const cui_input_event *event);
CUI_API void cui_dispatch_input(cui_ctx *ui, const cui_input_event *event, cui_input_route_fn route, void *user);
/* 在 route 内有效：此次按下是否重复了物理按住的键。 */
CUI_API bool cui_input_repeated(cui_ctx *ui);
/* 可参与默认动作的按住状态。cui_key_down 仍是物理状态。 */
CUI_API bool cui_key_action_down(cui_ctx *ui, cui_key key);

CUI_API void cui_input_mouse_move(cui_ctx *ui, float x, float y);
CUI_API void cui_input_mouse_button(cui_ctx *ui, cui_mouse_button button, bool down);
CUI_API void cui_input_mouse_leave(cui_ctx *ui);
CUI_API void cui_input_scroll(cui_ctx *ui, float dx, float dy);  /* 以行为单位；+dy 向上滚动 */
CUI_API void cui_input_key(cui_ctx *ui, cui_key key, bool down, int mods);
CUI_API void cui_input_text(cui_ctx *ui, const char *utf8);
CUI_API void cui_input_focus(cui_ctx *ui, bool window_focused);

/* 原始多点触控，供应用与以触摸为先的组件使用。手指由平台编号（0 通常是第一个
 * 落下的手指）。鼠标 API 仍可同时使用：后端可以同时提供两者。 */
#define CUI_TOUCH_MAX 10
CUI_API void cui_input_touch(cui_ctx *ui, int finger, bool down, float x, float y);
CUI_API void cui_input_touch_move(cui_ctx *ui, int finger, float x, float y);
CUI_API void cui_input_touch_cancel(cui_ctx *ui, int finger);   /* 系统手势夺走了该手指 */
/* 本帧的触摸：数量、每根手指的状态与位置；finger 为 -1 时读取第一个活动触摸（最
 * 早落下的那根），并在最后一根手指抬起的帧读取该手指。本帧抬起的手指在该帧内仍
 * 把最后位置保留在 cui_touch_pos 中，以便定位一次点按。 */
CUI_API int cui_touch_count(cui_ctx *ui);
CUI_API bool cui_touch_down(cui_ctx *ui, int finger);
CUI_API bool cui_touch_pressed(cui_ctx *ui, int finger);   /* 本帧落下 */
CUI_API bool cui_touch_released(cui_ctx *ui, int finger);  /* 本帧抬起 */
CUI_API cui_vec2 cui_touch_pos(cui_ctx *ui, int finger);
/* 从操作系统拖入的文件：拖拽悬停在窗口上时给出悬停（在平台会报告的地方），
 * 随后是放下本身。路径为 UTF-8 并被复制。 */
CUI_API void cui_input_file_hover(cui_ctx *ui, bool hovering, float x, float y);
CUI_API void cui_input_file_drop(cui_ctx *ui, const char *const *paths, int count, float x, float y);
/* 本帧放下的文件（拖放区先认领自己的）。 */
CUI_API int cui_dropped_file_count(cui_ctx *ui);
CUI_API const char *cui_dropped_file(cui_ctx *ui, int index);
CUI_API bool cui_file_drag_active(cui_ctx *ui);   /* 文件正被拖拽到窗口上方 */

/* 自绘标题栏（cui_title_bar）窗口的状态，由平台层经 cui_platform_iface.window_frame 报告。 */
typedef struct cui_window_frame {
    bool maximized;
    bool resizable;            /* false：无最大化按钮（固定尺寸窗口） */
} cui_window_frame;
/* cui_title_bar 的窗口按钮，由 cui_platform_iface.window_button 接收。 */
typedef enum cui_window_button {
    CUI_WINDOW_BUTTON_MINIMIZE, CUI_WINDOW_BUTTON_MAXIMIZE, CUI_WINDOW_BUTTON_RESTORE, CUI_WINDOW_BUTTON_CLOSE
} cui_window_button;

/* 平台服务。内置后端会设置这些。 */
typedef struct cui_platform_iface {
    void *user;
    void (*set_clipboard)(void *user, const char *utf8);
    const char *(*get_clipboard)(void *user);   /* 返回的字符串在下次调用前有效 */
    void (*set_cursor)(void *user, cui_cursor cursor);
    void (*set_text_input_rect)(void *user, cui_rect caret);  /* 输入法候选窗口位置 */
    /* 可选：把一个 emoji（UTF-8）绘制到 px × px 的 RGBA 缓冲区（直通 alpha），
     * 用于未加载 emoji 字体时；浏览器构建使用浏览器的 emoji。 */
    bool (*draw_emoji)(void *user, const char *utf8, int len, int px, unsigned char *rgba);
    /* 可选：用于无系统标题栏、由内容用 cui_title_bar 自绘的窗口：填写窗口状态并返回
     * true。无此钩子或返回 false 时由系统画标题栏，cui_title_bar 不带窗口按钮。
     * 平台在 cui_title_bar_hit_test 称为 caption 的区域上移动窗口。 */
    bool (*window_frame)(void *user, cui_window_frame *frame);
    /* 可选：执行 cui_title_bar 某个窗口按钮的点击。 */
    void (*window_button)(void *user, cui_window_button button);
    /* 可选：把程序/窗口图标渲染成 px×px 直通 RGBA（标题栏左侧显示真实图标）。返回 false 表示无图标。 */
    bool (*app_icon)(void *user, int px, unsigned char *rgba);
} cui_platform_iface;
CUI_API void cui_set_platform(cui_ctx *ui, const cui_platform_iface *platform);
/* 对 window_frame 钩子返回 true 的平台层：上一帧 cui_title_bar 在 (x,y)（窗口点）处是什么。
 * CAPTION 移动窗口（条的空白与标题）；MAXIMIZE 是最大化按钮（Win11 提供贴靠布局）；
 * NONE 是其余一切：控件、条上的弹层/对话框、拖拽控件期间的任何点、无标题栏帧的所有点。 */
typedef enum cui_title_bar_hit { CUI_TITLE_BAR_NONE = 0, CUI_TITLE_BAR_CAPTION, CUI_TITLE_BAR_MAXIMIZE } cui_title_bar_hit;
CUI_API cui_title_bar_hit cui_title_bar_hit_test(cui_ctx *ui, float x, float y);
/* 在组件提交或绘制期间请求光标。最后一次请求生效。帧结束时平台钩子收到该请求；
 * 下一帧以 CUI_CURSOR_ARROW 开始。 */
CUI_API void cui_set_cursor(cui_ctx *ui, cui_cursor cursor);
CUI_API cui_cursor cui_get_cursor(cui_ctx *ui);
/* 系统剪贴板，用于复制或粘贴的菜单项或状态栏项（"Copy path"）。它们与复制按钮、
 * 文本字段一样经过平台的剪贴板钩子：没有钩子时，设置不产生效果，获取返回 ""。返
 * 回的文本在下次调用前有效。 */
CUI_API void cui_set_clipboard_text(cui_ctx *ui, const char *text);
CUI_API const char *cui_get_clipboard_text(cui_ctx *ui);

/* 查询接口，适合应用级快捷键使用。 */
CUI_API bool cui_key_pressed(cui_ctx *ui, cui_key key);          /* 本帧按下（含重复） */
CUI_API bool cui_key_down(cui_ctx *ui, cui_key key);
CUI_API bool cui_shortcut(cui_ctx *ui, int mods, cui_key key);   /* 例如 cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_K) */
CUI_API int cui_key_mods(cui_ctx *ui);
CUI_API cui_vec2 cui_mouse_pos(cui_ctx *ui);
CUI_API bool cui_mouse_down(cui_ctx *ui, cui_mouse_button b);
CUI_API bool cui_mouse_clicked(cui_ctx *ui, cui_mouse_button b);
/* 本帧是否按下了双击（同一帧处于第二次按下、与上次点击在 0.4 秒/5 像素内）。 */
CUI_API bool cui_mouse_double_clicked(cui_ctx *ui, cui_mouse_button b);
/* 文本字段拥有键盘聚焦时为真（此时应用不应把键入当作快捷键）。 */
CUI_API bool cui_wants_keyboard(cui_ctx *ui);
CUI_API bool cui_wants_mouse(cui_ctx *ui);

/* ------------------------------------------------------------------------ */
/* 主题 */
/* ------------------------------------------------------------------------ */

typedef struct cui_shadow { float y, blur, spread; float alpha; } cui_shadow;

typedef struct cui_theme {
    cui_color colors[CUI_TOKEN_COUNT];
    cui_color tone_sky, tone_teal, tone_green, tone_amber, tone_rose, tone_orchid, tone_violet;

    float radius_control;   /* 按钮、输入框（默认 10） */
    float radius_panel;     /* 菜单、气泡浮层、嵌套面板（默认 14） */
    float radius_surface;   /* 卡片、对话框（默认 18） */

    float control_sm, control_md, control_lg;   /* 控件高度（30/36/44） */
    float text_xs, text_sm, text_body, text_lg; /* 11/12/13/15 */
    float heading[4];                           /* h1..h4：36/28/22/17 */

    cui_shadow shadow_resting[2], shadow_raised[2], shadow_floating[2];

    float motion;           /* 1 = 正常，0 = 减弱动效（无位移），>1 慢动作 */
    float font_scale;       /* 用户文本缩放倍数（默认 1） */
} cui_theme;

CUI_API void cui_set_theme(cui_ctx *ui, cui_theme_mode mode);
CUI_API cui_theme_mode cui_get_theme_mode(cui_ctx *ui);
CUI_API void cui_set_accent(cui_ctx *ui, cui_accent accent);
CUI_API cui_accent cui_get_accent(cui_ctx *ui);
/* 当前主题。编辑它以自定义；更改在下一帧生效。通过
 * cui_set_theme/cui_set_accent 进行的主题更改会平滑动画。 */
CUI_API cui_theme *cui_theme_get(cui_ctx *ui);
CUI_API void cui_set_reduced_motion(cui_ctx *ui, bool reduced);
CUI_API cui_color cui_color_of(cui_ctx *ui, cui_color c);   /* 解析令牌 */

/* 组件显示的文字，用于另一种语言。CUI 保留该指针（表必须比其使用期存活更久）
 * 并每帧读取，因此切换语言只需一次调用。留为 NULL 的条目回退到英文，因此部分表
 * 也可以。周从星期一开始，与所有 CUI 日历一致。NULL 恢复英文。
 *
 *     static const cui_strings es = { .month = { "enero", "febrero", ... }, .today = "Hoy" };
 *     cui_set_strings(ui, &es);
 *
 * 用于日期选择器、日期范围选择器、月历与周日历、甘特图、日历热力图、文件浏览器、
 * 调度选择器、时间直方图、运行时间条与 trace/flame 时钟尺。
 * 组件自身的选项（例如月历的 month_names）优先于该表。 */
typedef struct cui_strings {
    const char *month[12];          /* "January" ... */
    const char *month_short[12];    /* "Jan" ... */
    const char *weekday[7];         /* "Monday" ... "Sunday" */
    const char *weekday_short[7];   /* "Mon" ... */
    const char *weekday_min[7];     /* "Mo" ... */
    const char *today;              /* "Today" */
    bool day_first;                 /* v1.6：true 日在前("15 Nov"/"15 Nov 2025")；false(默认)月在前 */
} cui_strings;
CUI_API void cui_set_strings(cui_ctx *ui, const cui_strings *strings);
CUI_API const cui_strings *cui_get_strings(cui_ctx *ui);   /* 所设置的值，或 NULL */
CUI_API cui_color cui_token_color(cui_ctx *ui, cui_token token);
CUI_API const char *cui_accent_name(cui_accent accent);

/* 颜色辅助函数。混合在 OKLab 中进行，类似 CSS 的 color-mix(in oklab)。 */
CUI_API cui_color cui_oklch(float l, float c, float h_degrees, float alpha);
CUI_API cui_color cui_mix(cui_color a, cui_color b, float t);
CUI_API cui_color cui_alpha(cui_color c, float alpha_multiplier);
/* 侧栏底色：背景向强调色偏 8%。`cui_sidenav` 的面板就是它；底部状态栏这类
 * 贴着窗口边缘、和侧栏接成一整条的"框"也用它——两块相邻的面差哪怕一点色，
 * 一眼就看得出是拼起来的。 */
CUI_API cui_color cui_surface_sidebar(cui_ctx *ui);

/* ------------------------------------------------------------------------ */
/* 字体 */
/* ------------------------------------------------------------------------ */

typedef int cui_font;
enum {
    CUI_FONT_BODY = 0,     /* Inter Regular */
    CUI_FONT_MEDIUM = 1,   /* Inter Medium */
    CUI_FONT_DISPLAY = 2,  /* Geist Medium，用于 28pt 及以上的标题 */
    CUI_FONT_MONO = 3,     /* Geist Mono */
    CUI_FONT_ICONS = 4     /* Lucide 图标 */
};

/* 加载 TrueType/OpenType 字体。若 copy 为 false，数据必须保持存活。
 * 返回字体 id，失败时返回 -1。 */
CUI_API cui_font cui_font_load_memory(cui_ctx *ui, const void *data, size_t size, bool copy);
CUI_API cui_font cui_font_load_file(cui_ctx *ui, const char *path);
/* 替换某个内置角色（例如用你的品牌字体作为 CUI_FONT_BODY）。 */
CUI_API void cui_font_set_role(cui_ctx *ui, cui_font role, cui_font font);
/* `font` 中缺失的字形在 `fallback` 中查找（例如 CJK、emoji）。 */
CUI_API void cui_font_add_fallback(cui_ctx *ui, cui_font font, cui_font fallback);

typedef struct cui_text_metrics { float width, height, ascent, descent, line_height; } cui_text_metrics;
/* CUI_TEXT_SHAPING 可选地对静态 RTL 行进行整形；见 docs/integration.md。
 * 容器方向设置段落基准方向。不支持编辑与显式双向格式化；整形器实现了一个
 * 实验性的 OpenType 子集。 */
CUI_API cui_text_metrics cui_measure_text(cui_ctx *ui, cui_font font, float size, const char *text, int len);

/* ------------------------------------------------------------------------ */
/* 布局 */
/* ------------------------------------------------------------------------ */

typedef enum cui_size_kind { CUI_SIZE_FIT = 0, CUI_SIZE_GROW, CUI_SIZE_FIXED, CUI_SIZE_PERCENT } cui_size_kind;
typedef struct cui_size { cui_size_kind kind; float value; } cui_size;

#define CUI_FIT       (CUI__LIT(cui_size){ CUI_SIZE_FIT, 0 })
#define CUI_FILL      (CUI__LIT(cui_size){ CUI_SIZE_GROW, 1 })
#define CUI_GROW(w)   (CUI__LIT(cui_size){ CUI_SIZE_GROW, (float)(w) })
#define CUI_PX(v)     (CUI__LIT(cui_size){ CUI_SIZE_FIXED, (float)(v) })
#define CUI_PCT(p)    (CUI__LIT(cui_size){ CUI_SIZE_PERCENT, (float)(p) })   /* 父级的 0..100 */

typedef enum cui_dir { CUI_COLUMN = 0, CUI_ROW, CUI_STACK, CUI_GRID } cui_dir;
/* CUI_ALIGN_DEFAULT：列会拉伸其子项，行会将其居中。 */
typedef enum cui_align { CUI_ALIGN_DEFAULT = 0, CUI_ALIGN_START, CUI_ALIGN_CENTER, CUI_ALIGN_END, CUI_ALIGN_STRETCH } cui_align;
typedef enum cui_justify {
    CUI_JUSTIFY_START = 0, CUI_JUSTIFY_CENTER, CUI_JUSTIFY_END, CUI_JUSTIFY_BETWEEN, CUI_JUSTIFY_AROUND
} cui_justify;

typedef enum cui_elevation { CUI_ELEVATION_NONE = 0, CUI_ELEVATION_RESTING, CUI_ELEVATION_RAISED, CUI_ELEVATION_FLOATING } cui_elevation;

/* 所有容器的选项。所有字段均为可选。 */
typedef struct cui_box {
    int _;
    const char *id;            /* 用于滚动状态等的标识（默认为自动 id） */
    cui_dir dir;               /* CUI_COLUMN (default), CUI_ROW, CUI_STACK, CUI_GRID */
    cui_size width, height;    /* 默认：适应内容（列会在水平方向拉伸子项） */
    float min_width, max_width, min_height, max_height;
    float pad, pad_x, pad_y, pad_top, pad_right, pad_bottom, pad_left;
    float gap;                 /* 子项之间的间距（以及折行行之间的间距） */
    int columns;               /* CUI_GRID：列数（与 min_column_width 一起时为最大列数） */
    float min_column_width;    /* CUI_GRID：在此宽度下能容纳的列数，至少一列 */
    bool wrap;                 /* CUI_ROW：放不下的子项移到新行 */
    cui_align align;           /* 子项的交叉轴对齐 */
    cui_justify justify;       /* 主轴分布 */
    cui_color bg;              /* 背景 */
    cui_color border_color;    /* border > 0 时默认为 CUI_COLOR_BORDER */
    float border;              /* 边框宽度 */
    float radius;              /* 圆角半径；单角使用 radius_tl.. */
    float radius_tl, radius_tr, radius_br, radius_bl;
    cui_elevation elevation;
    bool scroll_x, scroll_y;   /* 把盒子变为滚动区域（裁剪内容） */
    bool clip;                 /* 将子项裁剪到盒子内 */
    float opacity;             /* 0 表示 1（完全不透明） */
    cui_direction direction;   /* 默认继承；镜像水平布局与内边距 */
} cui_box;

CUI_API cui_id cui_box_begin(cui_ctx *ui, const cui_box *opts);
CUI_API void cui_box_end(cui_ctx *ui);
CUI_API cui_id cui_row_begin(cui_ctx *ui, const cui_box *opts);
CUI_API cui_id cui_column_begin(cui_ctx *ui, const cui_box *opts);
CUI_API void cui_spacer(cui_ctx *ui);                         /* 弹性空间 */
CUI_API void cui_gap(cui_ctx *ui, float size);                /* 固定空间 */
CUI_API void cui_separator(cui_ctx *ui);                      /* 细线，跟随父级方向 */
/* 带颜色的细线。color 传 0/未设置时用主题 BORDER——深色主题下那条线只比背景亮
 * 一点点，夹在两段灰字中间基本看不见；要它当分隔用得传 BORDER_STRONG 这类更实的
 * 颜色。尺寸、方向与 cui_separator 完全一致（行里 1 点宽、高填满）。 */
CUI_API void cui_separator_ex(cui_ctx *ui, cui_color color);
/* 虚线分隔。尺寸、方向与 cui_separator 一致（行里 1 点宽、高填满），但线身按
 * `dash` 实 / `gap` 虚交替画——同样的颜色，虚线的平均亮度只有实线的 dash/(dash+gap)，
 * 所以它比实线更"退后"，适合一行文字中间那种"划一下表示分界、又不抢内容"的场合。
 * dash、gap 传 0 时用 2 / 2。`inset` 是两端各内缩的点数（0 = 贯穿整行）：贴着
 * 上下边框的竖线像表格框线，缩进 3–4 点就只是一道分隔。线宽固定为**物理 1 像素**
 * （不是 1 逻辑点），并对齐到像素中心，高分屏上不会被劈成两列半透明。颜色同样吃
 * 语义令牌，每帧解析，换主题自动跟随。 */
CUI_API void cui_separator_dashed(cui_ctx *ui, cui_color color, float dash, float gap, float inset);

/* 卡片：带边框、内边距宽裕的表面。 */
typedef struct cui_card_opts {
    int _;
    const char *id;            /* 卡片的标识，用于其悬停状态（默认为自动 id） */
    cui_size width, height;
    float min_width, max_width;  /* 例如 CUI_FILL 搭配 max_width：填满窄屏，在宽屏上停止 */
    float pad;
    float pad_x;               /* 左右内边距，单位为点；0 使用 `pad` */
    float pad_y;               /* 上下内边距，单位为点；0 使用 `pad` */
    float gap;
    cui_dir dir;
    cui_align align;
    bool wrap;                 /* CUI_ROW 卡片：放不下的子项移到新行 */
    bool hoverable;            /* 悬停时轻微上浮，并返回点击 */
    bool no_lift;              /* 悬停时只加阴影、不上浮：卡片贴在裁剪容器（滚动区）顶端时，
                                * 上浮的那 2 点会被裁掉，边框线看上去像被切了一刀 */
    bool muted;                /* 弱化表面，无边框 */
    bool selected;             /* 强调色边框 */
    float radius;              /* 圆角；0 用主题的 radius_surface。紧凑网格里要收小 */
} cui_card_opts;
CUI_API bool cui_card_begin(cui_ctx *ui, const cui_card_opts *opts);   /* 点击时返回 true（可悬停） */
CUI_API void cui_card_end(cui_ctx *ui);

/* 带平滑滚动与浮层滚动条的滚动区域。 */
typedef struct cui_scroll_opts {
    int _;
    const char *id;
    cui_size width, height;
    bool horizontal;            /* 同时水平滚动 */
    float pad, gap;
    bool fade_edges;            /* 在还有可滚动内容的边缘处，内容淡出 */
    cui_color fade_color;       /* 淡出到何种颜色（默认：周围最近的不透明盒子） */
} cui_scroll_opts;
CUI_API void cui_scroll_begin(cui_ctx *ui, const cui_scroll_opts *opts);
CUI_API void cui_scroll_end(cui_ctx *ui);
CUI_API void cui_scroll_to(cui_ctx *ui, const char *scroll_id, float y);
/* 以最小的幅度滚动区域，使 `row`（任意来自 cui_box_begin、cui_last_id 或
 * cui_make_id 的 id）可见；比较最新布局中的两个矩形：行完全可见或任一矩形尚不可
 * 知时不滚动，否则刚好滚动到显示其被裁剪的边缘；比视图更高的行把其顶部对齐到顶
 * 部。用于列表中的键盘选择。 */
CUI_API void cui_scroll_reveal(cui_ctx *ui, const char *scroll_id, cui_id row);

/* 可调整大小的分栏视图：两个面板，带可拖动的分隔条。`ratio` 是第一个面板的大小，
 * 取值 0..1。在两个面板之间调用 cui_split_next。 */
typedef struct cui_split_opts { int _; bool vertical; float min_first, min_second; cui_size width, height; } cui_split_opts;
CUI_API void cui_split_begin(cui_ctx *ui, const char *id, float *ratio, const cui_split_opts *opts);
CUI_API void cui_split_next(cui_ctx *ui);
CUI_API void cui_split_end(cui_ctx *ui);

/* ------------------------------------------------------------------------ */
/* 标识 */
/* ------------------------------------------------------------------------ */

CUI_API cui_id cui_make_id(cui_ctx *ui, const char *str);
CUI_API void cui_push_id(cui_ctx *ui, const char *str);
CUI_API void cui_push_id_int(cui_ctx *ui, int value);
CUI_API void cui_pop_id(cui_ctx *ui);
/* 最近一个组件的 id 与矩形（用于提示气泡、气泡浮层）。 */
CUI_API cui_id cui_last_id(cui_ctx *ui);
CUI_API cui_rect cui_last_rect(cui_ctx *ui);
/* 最新布局中任意组件或盒子 id 的矩形。 */
CUI_API cui_rect cui_get_rect(cui_ctx *ui, cui_id id);
CUI_API bool cui_last_hovered(cui_ctx *ui);
CUI_API bool cui_is_disabled(cui_ctx *ui);
CUI_API void cui_push_disabled(cui_ctx *ui, bool disabled);
CUI_API void cui_pop_disabled(cui_ctx *ui);
/* 左键按下即触发点击（默认 false=松开触发）。全局开关 + 可嵌套作用域。 */
CUI_API void cui_set_click_on_press(cui_ctx *ui, bool enabled);
CUI_API bool cui_is_click_on_press(cui_ctx *ui);
CUI_API void cui_push_click_on_press(cui_ctx *ui, bool enabled);
CUI_API void cui_pop_click_on_press(cui_ctx *ui);
/* 把 Tab / Shift+Tab 导航限制在活动作用域内构建的组件（例如多面板工作区中已聚焦
 * 的面板）。非活动作用域及其后代仍可点击，但不在 Tab 顺序中。没有活动作用域时，
 * Tab 会访问未纳入作用域的控件。打开的模态优先。 */
CUI_API void cui_push_focus_scope(cui_ctx *ui, cui_id id, bool active);
CUI_API void cui_pop_focus_scope(cui_ctx *ui);

/* ------------------------------------------------------------------------ */
/* 文本 */
/* ------------------------------------------------------------------------ */

typedef enum cui_text_align { CUI_TEXT_START = 0, CUI_TEXT_CENTER, CUI_TEXT_RIGHT, CUI_TEXT_LEFT, CUI_TEXT_END } cui_text_align;

typedef struct cui_text_opts {
    int _;
    cui_font font;             /* 默认 CUI_FONT_BODY (0) */
    float size;                /* 默认主题的 text_body */
    cui_color color;           /* 默认前景色 */
    cui_text_align align;
    bool nowrap;               /* 单行，放不下时用省略号 */
    bool tabular;              /* 等宽数字 */
    bool selectable;           /* 预留 */
    cui_size width;
    float line_height;         /* 倍数，默认 1.45 */
    cui_direction direction;   /* 继承；AUTO 会检查此文本 */
} cui_text_opts;

CUI_API void cui_text_ex(cui_ctx *ui, const char *text, const cui_text_opts *opts);
CUI_API void cui_textf(cui_ctx *ui, const char *fmt, ...) CUI_PRINTF(2, 3);
CUI_API void cui_heading(cui_ctx *ui, const char *text, int level);          /* 1..4 */
CUI_API void cui_label(cui_ctx *ui, const char *text);                       /* 中字重 */
CUI_API void cui_secondary(cui_ctx *ui, const char *text);                   /* 次要颜色 */
CUI_API void cui_muted(cui_ctx *ui, const char *text);                       /* 小号、弱化 */
CUI_API void cui_code(cui_ctx *ui, const char *text);                        /* 行内代码 */
CUI_API void cui_kbd(cui_ctx *ui, const char *keys);                         /* 键盘键帽，例如 "Ctrl K" */
CUI_API bool cui_link(cui_ctx *ui, const char *text);
CUI_API void cui_icon(cui_ctx *ui, const char *icon, float size, cui_color color);

/* ------------------------------------------------------------------------ */
/* 按钮 */
/* ------------------------------------------------------------------------ */

typedef enum cui_button_variant {
    CUI_BUTTON_DEFAULT = 0,    /* 按钮为次级，图标按钮为幽灵样式 */
    CUI_BUTTON_SECONDARY,      /* 中性填充 */
    CUI_BUTTON_PRIMARY,        /* 唯一的主操作 */
    CUI_BUTTON_OUTLINE,
    CUI_BUTTON_GHOST,
    CUI_BUTTON_DANGER,
    CUI_BUTTON_LINK
} cui_button_variant;

typedef enum cui_control_size { CUI_SIZE_MD = 0, CUI_SIZE_SM, CUI_SIZE_LG } cui_control_size;

typedef struct cui_button_opts {
    int _;
    cui_button_variant variant;
    cui_control_size size;
    const char *icon;          /* 前置图标，例如 CUI_ICON_PLUS */
    const char *icon_right;    /* 后置图标 */
    bool disabled;
    bool loading;              /* 加载指示器，忽略点击 */
    bool full_width;
    bool selected;             /* 切换态外观 */
    const char *tooltip;
    const char *shortcut;      /* 作为提示显示在提示气泡中，例如 "Ctrl S" */
    cui_size width;
    cui_color color;           /* 文字与图标颜色，例如切换态图标使用 CUI_COLOR_ACCENT */
    float pad;                 /* 内容留白；0 用默认。纯图标按钮会按 `图标 + 2×pad` 定宽高，
                                * 想让 x 贴着小卡片边缘时传 2 */
    /* 高度（点）。0 用 size 对应的 control_sm/md/lg。把按钮压到和旁边输入框
     * 一样高时用它——CUI_SIZE_SM 是 30，而面板里那排控件是 24。 */
    float height;
    /* 图标边长（点）。0 用 size 的默认值（sm 14 / md 16 / lg 18）。纯图标按钮
     * 想要"图标 16 点但外框还是 sm 的 30 见方"时用它，别为了图标把整个按钮
     * 升到 md——那样旁边那排控件会矮一截。 */
    float icon_size;
    /* 圆角（点）。0 用主题的 radius_control（10），并在矮按钮上被 h/2 再夹一次。
     * 纯图标按钮用 pad 收紧成 22 见方时，10 点已经等于半个边长，看上去就是个**圆**；
     * 想要"矩形圆角底"（图标按钮的常规样子）显式传 6 左右。 */
    float radius;
} cui_button_opts;

CUI_API bool cui_button_ex(cui_ctx *ui, const char *label, const cui_button_opts *opts);
/* 只含图标的方形/圆形按钮。给它一个提示气泡，使其有名称。 */
CUI_API bool cui_icon_button_ex(cui_ctx *ui, const char *icon, const cui_button_opts *opts);

/* 分段控件：一行选项，带滑动的高亮。 */
typedef struct cui_segmented_opts { int _; cui_control_size size; bool full_width; const char *const *icons; } cui_segmented_opts;
CUI_API bool cui_segmented_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_segmented_opts *opts);

/* ------------------------------------------------------------------------ */
/* 选择控件 */
/* ------------------------------------------------------------------------ */

typedef struct cui_check_opts {
    int _;
    const char *description;
    bool disabled;
    bool indeterminate;
    /* 控件与标签之间的距离（点）。0 用默认（勾选框/单选 10、开关 12）。
     * 一行里塞满了小控件时，勾选框旁边那段空白会显得比别处松——传 3 就贴着字了。 */
    float gap;
} cui_check_opts;
CUI_API bool cui_checkbox_ex(cui_ctx *ui, const char *label, bool *value, const cui_check_opts *opts);
CUI_API bool cui_switch_ex(cui_ctx *ui, const char *label, bool *value, const cui_check_opts *opts);
CUI_API bool cui_radio_ex(cui_ctx *ui, const char *label, int *value, int option, const cui_check_opts *opts);
CUI_API bool cui_radio_group(cui_ctx *ui, const char *id, const char *const *items, int count, int *index);

typedef struct cui_slider_opts {
    int _;
    float step;                /* 0 = 连续 */
    bool show_value;
    const char *format;        /* 值的 printf 格式，默认 "%.0f" */
    bool disabled;
    cui_size width;
} cui_slider_opts;
/* 弹性滑块：拖过两端时轨道像橡胶一样拉伸。 */
CUI_API bool cui_slider_ex(cui_ctx *ui, const char *label, float *value, float min, float max, const cui_slider_opts *opts);
/* 带两个不可交叉手柄的范围滑块。Tab 聚焦该范围，空格选中另一个手柄，
 * 滑块按键调整当前聚焦的手柄。 */
CUI_API bool cui_range_slider(cui_ctx *ui, const char *label, float *lo, float *hi, float min, float max);
CUI_API bool cui_rating(cui_ctx *ui, const char *id, int *value, int max);

typedef struct cui_chip_opts { int _; const char *icon; bool disabled; } cui_chip_opts;
CUI_API bool cui_chip_ex(cui_ctx *ui, const char *label, bool *selected, const cui_chip_opts *opts);

/* ------------------------------------------------------------------------ */
/* 文本输入 */
/* ------------------------------------------------------------------------ */

enum { CUI_CHANGED = 1, CUI_SUBMITTED = 2, CUI_FOCUSED = 4, CUI_BLURRED = 8 };

typedef struct cui_input_opts {
    int _;
    const char *label;         /* 字段上方的标签 */
    const char *placeholder;
    const char *icon;          /* 前置图标 */
    const char *hint;          /* 下方的辅助文本 */
    const char *error;         /* 下方的错误文本（红色） */
    bool password;             /* 用圆点代替文本，并带一个显示它的眼睛按钮（禁用时不可用） */
    bool disabled;
    bool clearable;            /* 非空时的 x 按钮 */
    bool autofocus;
    bool read_only;
    cui_control_size size;
    cui_size width;
    float height;              /* 高度，单位为点；正数对单行也生效（内联编辑用），负值填满空间 */
    cui_font font;             /* 文本字体，默认 CUI_FONT_BODY；等宽预览传 CUI_FONT_MONO 或宿主字体 */
    cui_color color;           /* 文本颜色；alpha 为 0 表示跟随主题前景色 */
    cui_color background;      /* 输入框底色；alpha 为 0 表示跟随主题 SURFACE */
    const char *prefix;        /* 值之前的弱化文本，例如 "$" 或 "https://" */
    const char *suffix;        /* 值之后的弱化文本，例如 "USD" 或 "kg" */
    /* 不画边框与圆角：多行输入区铺在一个面板里时，四周那道圆角框会把它切成
     * 一张"卡片"，和日志区、工具条的风格不搭。底色仍按 background/SURFACE 走。 */
    bool borderless;
    /* 多行输入区的最小高度（点）。0 用默认（填满布局时 80）；负数表示"一行字
     * 加内边距"——功能面板被拖矮时，输入区不该硬占着三行的高度不放。 */
    float min_height;
    /* 只收数字：键入、粘贴、输入法上屏的文本都会先滤一遍（只留 0-9），
     * 周期、端口号这类字段用它，省得调用方每次 CHANGED 都回头修正文本。 */
    bool digits_only;
    /* 左右内边距（点）。0 用默认 12。塞进一排小控件的窄字段（"1000 ms"）
     * 用默认值会显得中间空一大截，传 6 就贴着字了。 */
    float pad_x;
    /* 圆角（点）。0 用主题的 radius_control（10）；矮控件上它会被 h/2 再夹一次，
     * 24 点高的字段就是半个胶囊。和同排的紧凑下拉（圆角 6）并排时传 6 才齐。 */
    float radius;
    /* 静息态**像一段文字**：不铺 SURFACE 底色、边框透明，聚焦时才长成输入框。
     * 用在"一行里挤了七八个控件"的列表行上——每个字段都挂一块常亮的方框，整行
     * 看着像表格；而它又确实是可编辑的，所以聚焦时那圈边得回来。边框始终留 1 点
     * 占位（只是透明），收掉会让控件在聚焦那一刻宽出 2 点、整行跟着挪。 */
    bool quiet;
    /* 不画插入符。给"只读展示"用：内容在、能选中复制，但没有那个闪烁的光标，
     * 一眼就知道敲不进去（终端跑脚本时输入行显示的"正在执行的命令"就是它）。 */
    bool caret_hidden;
    /* 单行文本水平对齐（默认 CUI_TEXT_START，即靠左）。CUI_TEXT_CENTER 时内容与
     * 占位符在输入框内居中，插入符、选区、点击定位与输入法候选框位置同步居中；
     * CUI_TEXT_RIGHT / CUI_TEXT_END 为右对齐。内容宽于输入框时从起点滚动显示。
     * 多行文本域不适用。 */
    cui_text_align align;
} cui_input_opts;

/* 单行文本字段。返回 CUI_CHANGED / CUI_SUBMITTED（Enter）标志。 */
CUI_API int cui_input_ex(cui_ctx *ui, const char *id, char *buf, size_t cap, const cui_input_opts *opts);
/* 支持按词折行的多行文本区域。滚轮先滚动文本，在文本区域边缘处再传给外层滚动视
 * 图。 */
CUI_API int cui_textarea_ex(cui_ctx *ui, const char *id, char *buf, size_t cap, const cui_input_opts *opts);
/* 设置多行文本域的垂直滚动位置（点，0 为顶部），下一次绘制生效；不改变文本、焦点
 * 或选区。宿主替换文本内容后可用它把显示窗口滚回顶部。 */
CUI_API void cui_textarea_scroll_to(cui_ctx *ui, const char *id, float y);
/* 带搜索图标与清除按钮的搜索字段。 */
CUI_API int cui_search_ex(cui_ctx *ui, const char *id, char *buf, size_t cap, const cui_input_opts *opts);

typedef struct cui_number_opts {
    int _;
    const char *label;
    double step;
    int decimals;
    bool disabled;
    cui_size width;
    const char *suffix;        /* 值之后、- 与 + 按钮之前的弱化文本，例如 "kg" */
} cui_number_opts;
/* 有界的数值字段。只有完整且有限的草稿才会更新值。
 * Enter 或失去聚焦时按 opts.decimals 显示被接受的值。 */
CUI_API bool cui_number_ex(cui_ctx *ui, const char *id, double *value, double min, double max, const cui_number_opts *opts);

/* ------------------------------------------------------------------------ */
/* 选择器、组合框、日期选择器 */
/* ------------------------------------------------------------------------ */

/* 自定义输入的校验回调：text 已去掉首尾空白。返回 false 表示格式不合法，
 * 控件会弹一条轻提示并回退到进入编辑前的值。user 是 opts 里的 custom_user。 */
typedef bool (*cui_text_check_fn)(const char *text, void *user);

typedef struct cui_select_opts {
    int _;
    const char *label;
    const char *placeholder;
    const char *const *icons;
    bool searchable;           /* 组合框：键入以过滤选项 */
    bool disabled;
    cui_size width;
    /* 允许自定义输入：列表末尾多一项「自定义…」，选中后触发器就地变成输入框；
     * 双击触发器也能直接进入。回车提交，Esc 或失焦取消。
     * 提交成功后 *index 写回 count（即越界的那个下标）表示“当前是自定义值”，
     * 文本落在 custom_value 里；校验失败则轻提示并回退到进入编辑前的下标与文本。 */
    bool editable;
    const char *custom_label;  /* 自定义项的文字，默认「自定义…」 */
    char *custom_value;        /* 自定义值缓冲，editable 时必须给 */
    size_t custom_value_cap;
    cui_text_check_fn custom_check;
    void *custom_user;
    const char *custom_error;  /* 校验失败时轻提示的描述 */
} cui_select_opts;
/* Enter 打开列表或选中高亮项。可搜索的选择器在列表关闭后把聚焦返回其触发器。 */
CUI_API bool cui_select_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_select_opts *opts);

typedef struct cui_date { int year, month, day; } cui_date;   /* 月份 1..12 */
CUI_API cui_date cui_date_today(void);
CUI_API bool cui_calendar(cui_ctx *ui, const char *id, cui_date *value);
typedef struct cui_date_opts { int _; const char *label; const char *placeholder; cui_size width; } cui_date_opts;
CUI_API bool cui_date_picker_ex(cui_ctx *ui, const char *id, cui_date *value, const cui_date_opts *opts);

/* 颜色触发器 + HSV 弹层。返回 true 表示本次帧里颜色变了。
 *  size 为 SM 时高度与其它小控件一致（30），可以并排放进紧凑的工具行；
 *  compact 只画色块（hex 进提示气泡）；allow_clear 在预设色板末尾加一个透明
 *  网格格（悬停有提示），点它把 alpha 置 0（rgb 保留），用来表达"没有颜色"。
 *  alpha 为 0 时，触发器和预设项都画成棋盘格，而不是任何一种纯色。
 *  放进 cui_group 时不再画自己的边框与底色（外壳由组负责），高度扣掉组的上下
 *  内边距，和 toggle group 的成员完全对齐。 */
typedef struct cui_color_picker_opts {
    int _;
    cui_control_size size;
    bool compact;
    bool allow_clear;
} cui_color_picker_opts;
CUI_API bool cui_color_picker_ex(cui_ctx *ui, const char *id, cui_color *value, const cui_color_picker_opts *opts);
CUI_API bool cui_color_picker(cui_ctx *ui, const char *id, cui_color *value);

/* ------------------------------------------------------------------------ */
/* 导航 */
/* ------------------------------------------------------------------------ */

typedef enum cui_tabs_variant { CUI_TABS_UNDERLINE = 0, CUI_TABS_PILL } cui_tabs_variant;
typedef struct cui_tabs_opts {
    int _;
    cui_tabs_variant variant;
    const char *const *icons;
    bool full_width;
    /* 紧凑度：size 默认 MD；SM 会同时收短页签高度、字号与左右内边距，嵌在面板
     * 标题条、工具条里时不至于比正文还重。 */
    cui_control_size size;
    float pad;                 /* 每个页签的左右内边距（点）；0 用默认值 */
    float gap;                 /* 页签之间的间距（点）；0 用默认值 4 */
    bool no_rule;              /* 下划线页签不画底部那条 1 点分割线 */
    const char *const *badges; /* 可选：每个标签后的文本徽标（NULL 或空串省略） */
} cui_tabs_opts;
CUI_API bool cui_tabs_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_tabs_opts *opts);

/* 侧边栏导航项，带滑动选中高亮，同一组内所有项共享该高亮。 */
typedef struct cui_nav_opts {
    int _;
    const char *icon;
    const char *badge;         /* 项右边缘的小号文本，例如计数 */
    bool selected;             /* 当前页：中字重文本，组的高亮会滑向该项 */
    const char *group;         /* 组名相同的项共享一个高亮；`NULL` 把它们放入同一个公共组 */
} cui_nav_opts;
CUI_API bool cui_nav_item_ex(cui_ctx *ui, const char *label, const cui_nav_opts *opts);
CUI_API void cui_nav_section(cui_ctx *ui, const char *title);

/* 祖先链接，会显示键盘聚焦。返回被点击的索引，或 -1。 */
CUI_API int cui_breadcrumb(cui_ctx *ui, const char *const *items, int count);
/* 页码按钮，会显示键盘聚焦；page 从 0 开始。紧凑布局根据父级内宽选择。 */
CUI_API bool cui_pagination(cui_ctx *ui, const char *id, int *page, int page_count);
/* 流程步骤；标签会收缩以适应各自行的宽度。 */
CUI_API void cui_stepper(cui_ctx *ui, const char *const *steps, int count, int current);

/* ------------------------------------------------------------------------ */
/* 菜单与气泡浮层 */
/* ------------------------------------------------------------------------ */

typedef enum cui_placement {
    CUI_PLACE_BOTTOM_START = 0, CUI_PLACE_BOTTOM, CUI_PLACE_BOTTOM_END,
    CUI_PLACE_TOP_START, CUI_PLACE_TOP, CUI_PLACE_TOP_END,
    CUI_PLACE_RIGHT_START, CUI_PLACE_LEFT_START, CUI_PLACE_RIGHT, CUI_PLACE_LEFT
} cui_placement;

/* 锚定到上一个组件的气泡浮层。用 cui_popover_toggle / cui_popover_open 切换。 */
typedef struct cui_popover_opts {
    int _;
    cui_placement placement;
    float width;
    float pad;
    float gap;
    /* 不画浮层面板：背景、边框、圆角、阴影、内边距全部交给内容自己。
     * 用于"内容本身就是一个带边框的控件"（例如只放一个 cui_scrub）——
     * 否则面板的框会和控件的框叠成两层。 */
    bool plain;
    /* 按菜单处理键盘：上下方向键在 cui_menu_item 之间移动高亮，回车激活。
     * 用于自己拿 popover 拼的菜单（`cui_menu_begin` 要一个触发按钮，锚在
     * 侧栏条目这类地方时用不上）。 */
    bool menu;
    /* 宽度下限：`width` 留 0 时浮层按内容自适应，这一项保证它不会窄到
     * 贴住文字（菜单常见 180~220）。 */
    float min_width;
} cui_popover_opts;
CUI_API bool cui_popover_begin(cui_ctx *ui, const char *id, const cui_popover_opts *opts);
CUI_API void cui_popover_end(cui_ctx *ui);

/* 引导式导览：一次用聚光灯照亮一个控件，旁边有一张卡片说明该控件的作用，用于新
 * 手引导与“新功能”。窗口其余部分变暗；聚光灯从一个控件滑向另一个。在它指向的控
 * 件之后调用，*step 为 0 或更大时每帧调用；导览结束时把 *step 置为 -1。右方向键
 * 或 Enter 进入下一步，左方向键返回，Esc 结束导览。
 *
 *     static int step = 0;
 *     cui_button(ui, "Export");  steps[1].target = cui_last_id(ui);
 *     ...
 *     if (step >= 0) cui_tour(ui, "intro", steps, 4, &step);
 */
typedef struct cui_tour_step {
    cui_id target;             /* 要指向的控件（在其之后调用 cui_last_id）；0：卡片居中 */
    const char *title;         /* 该步骤卡片的标题；`NULL` 或 "" 表示不显示 */
    const char *body;          /* 标题下方的说明；按卡片宽度折行 */
    cui_placement placement;   /* 卡片位于目标的一侧，默认在其下方 */
} cui_tour_step;
typedef struct cui_tour_opts {
    int _;
    float width;               /* 卡片，默认 300 */
    float padding;             /* 聚光灯内目标周围的空间，默认 6 */
    bool block_target;         /* 被聚光照亮的控件也忽略指针 */
    const char *next_label, *back_label, *done_label;   /* 默认 "Next"、"Back"、"Done" */
    const char *count_format;  /* 步骤计数，默认 "%d of %d"（先步骤，后总数） */
} cui_tour_opts;
enum { CUI_TOUR_NONE = 0, CUI_TOUR_NEXT, CUI_TOUR_BACK, CUI_TOUR_DONE, CUI_TOUR_SKIPPED };
/* 本帧发生的事：CUI_TOUR_* 之一。 */
CUI_API int cui_tour_ex(cui_ctx *ui, const char *id, const cui_tour_step *steps, int count, int *step, const cui_tour_opts *opts);
CUI_API void cui_popover_open(cui_ctx *ui, const char *id);
CUI_API void cui_popover_close(cui_ctx *ui, const char *id);
CUI_API void cui_popover_toggle(cui_ctx *ui, const char *id);
CUI_API bool cui_popover_is_open(cui_ctx *ui, const char *id);

/* 下拉菜单：打开菜单的按钮。项被选中时返回 true。 */
typedef struct cui_menu_opts {
    int _;
    const char *icon;
    cui_button_variant variant;
    cui_placement placement;
    float width;
    bool icon_only;            /* 图标按钮（除非设置 `icon`，否则是省略号），其标签作为提示气泡 */
} cui_menu_opts;
CUI_API bool cui_menu_begin(cui_ctx *ui, const char *label, const cui_menu_opts *opts);
CUI_API void cui_menu_end(cui_ctx *ui);
/* 上下文菜单：在上一个组件上右键时打开。 */
CUI_API bool cui_context_menu_begin(cui_ctx *ui, const char *id);
CUI_API void cui_context_menu_end(cui_ctx *ui);
/* 自绘控件用的上下文菜单：在窗口坐标 (x, y) 处打开，不再要求"右键命中的
 * 恰好是上一个组件"。宿主自己判定右键是否落在自己的区域内（自绘画布没有
 * 子节点可以命中），命中时调用 open_at 定位，其余帧用 begin_at 填菜单项：
 *
 *     if (right_click_inside) cui_context_menu_open_at(ui, "board/menu", mx, my);
 *     if (!cui_context_menu_begin_at(ui, "board/menu")) return;
 *     if (cui_menu_item(ui, "Copy")) ...;
 *     cui_context_menu_end(ui);
 *
 * 菜单已打开时再次 open_at 只移动位置，不重置展开动画。 */
CUI_API void cui_context_menu_open_at(cui_ctx *ui, const char *id, float x, float y);
CUI_API bool cui_context_menu_begin_at(cui_ctx *ui, const char *id);

typedef struct cui_menu_item_opts {
    int _;
    const char *icon;
    const char *shortcut;
    bool danger;
    bool disabled;
    bool checked;              /* 项右边缘的对勾 */
    cui_font font;             /* 标签的字体，默认 CUI_FONT_BODY：样式菜单以各自样式显示每一项 */
    float text_size;           /* 标签字号（点），默认为正文字号；项会增高以容纳它 */
} cui_menu_item_opts;
CUI_API bool cui_menu_item_ex(cui_ctx *ui, const char *label, const cui_menu_item_opts *opts);
CUI_API void cui_menu_separator(cui_ctx *ui);
CUI_API void cui_menu_label(cui_ctx *ui, const char *text);

/* 带二级菜单的菜单项：右侧一个箭头，指针悬停（或按右方向键）就在右边展开子
 * 菜单，不必先点一下；指针离开子菜单后自动收起。子菜单本身是一个菜单，用常规
 * 菜单项填充，也可以放任意控件（分段控件、色板等），点选后不会自动关掉上级：
 *
 *     cui_popover(ui, "settings", .placement = CUI_PLACE_RIGHT) {
 *         if (cui_menu_submenu(ui, "主题", .width = 224)) {
 *             if (cui_menu_item(ui, "浅色", .checked = light)) set_light(true);
 *             if (cui_menu_item(ui, "深色", .checked = !light)) set_light(false);
 *         }
 *         cui_menu_separator(ui);
 *         if (cui_menu_item(ui, "更多设置…")) open_settings();
 *     }
 *
 * 父菜单一关，子菜单跟着关（不需要调用方再收一次）。 */
typedef struct cui_menu_submenu_opts {
    int _;
    const char *icon;
    float width;               /* 子菜单面板宽度，0 表示与父菜单同宽 */
} cui_menu_submenu_opts;
CUI_API bool cui_menu_submenu_begin(cui_ctx *ui, const char *label, const cui_menu_submenu_opts *opts);
CUI_API void cui_menu_submenu_end(cui_ctx *ui);

/* 上一个组件的提示气泡。首次悬停要等待延迟，延迟按实际经过时间计算，
 * 即使应用在帧之间休眠。 */
CUI_API void cui_tooltip(cui_ctx *ui, const char *text);

/* ------------------------------------------------------------------------ */
/* 对话框、抽屉面板、轻提示、警示 */
/* ------------------------------------------------------------------------ */

typedef struct cui_dialog_opts {
    int _;
    const char *description;
    float width;               /* 默认 440 */
    bool no_close_button;      /* 隐藏角落的 x（除非 `persistent`，Esc 与点击外部仍会关闭） */
    bool persistent;           /* 点击外部或 Esc 不会关闭 */
    bool draggable;            /* 头部可拖动对话框；它保持在窗口内 */
    bool resizable;            /* 边缘与角可调整大小，直至最小尺寸；内容放不下时被裁剪 */
} cui_dialog_opts;
/* 模态对话框。*open 为真时显示；关闭时置为 false。
 * Escape 会先离开已聚焦的文本字段，之后才能关闭对话框。 */
CUI_API bool cui_dialog_begin(cui_ctx *ui, const char *title, bool *open, const cui_dialog_opts *opts);
CUI_API void cui_dialog_end(cui_ctx *ui);
/* 用于对话框操作的右对齐行。 */
CUI_API void cui_dialog_footer_begin(cui_ctx *ui);
CUI_API void cui_dialog_footer_end(cui_ctx *ui);

typedef enum cui_side { CUI_SIDE_RIGHT = 0, CUI_SIDE_LEFT, CUI_SIDE_BOTTOM, CUI_SIDE_TOP } cui_side;
typedef struct cui_sheet_opts { int _; cui_side side; float size; const char *description; } cui_sheet_opts;
CUI_API bool cui_sheet_begin(cui_ctx *ui, const char *title, bool *open, const cui_sheet_opts *opts);
CUI_API void cui_sheet_end(cui_ctx *ui);

typedef enum cui_tone {
    CUI_TONE_NEUTRAL = 0, CUI_TONE_INFO, CUI_TONE_SUCCESS, CUI_TONE_WARNING, CUI_TONE_DANGER,
    CUI_TONE_VIOLET, CUI_TONE_TEAL, CUI_TONE_ROSE, CUI_TONE_ACCENT
} cui_tone;

typedef struct cui_toast_opts {
    int _;
    const char *description;
    cui_tone tone;
    float duration;            /* 秒数，默认 4；负值 = 直到被关闭 */
    const char *action;        /* 可选的操作按钮标签 */
    bool show_timer;           /* 消退的线条显示该操作还剩多久（撤销） */
} cui_toast_opts;
/* 排队一个轻提示。返回句柄；cui_toast_action_clicked(handle) 告知其操作按钮
 * 是否在轻提示开始关闭之前被按下。 */
CUI_API int cui_toast_ex(cui_ctx *ui, const char *title, const cui_toast_opts *opts);
CUI_API bool cui_toast_action_clicked(cui_ctx *ui, int handle);
CUI_API void cui_toast_dismiss(cui_ctx *ui, int handle);

typedef struct cui_alert_opts { int _; const char *description; cui_tone tone; const char *icon; bool dismissible; } cui_alert_opts;
/* 行内警示。被关闭后返回 false（在可关闭时）。 */
CUI_API bool cui_alert_ex(cui_ctx *ui, const char *title, const cui_alert_opts *opts);

/* ------------------------------------------------------------------------ */
/* 反馈与展示 */
/* ------------------------------------------------------------------------ */

typedef struct cui_progress_opts {
    int _;
    bool indeterminate;        /* 无值时：一段亮块（或在 `dither` 下，一条柔和点带）沿轨道移动 */
    cui_tone tone;
    float height;              /* 点，默认 6（使用 `dither` 时为 8） */
    const char *label;         /* 进度条上方带此名称的一行 */
    bool show_value;           /* 该行末尾的整数百分比 */
    cui_size width;
    bool dither;               /* 以点绘制：填充越过其边缘在 60 点内逐渐消散，未满时图案向前漂移；
                                * 减弱动效时保持静止 */
} cui_progress_opts;
CUI_API void cui_progress_ex(cui_ctx *ui, float value, const cui_progress_opts *opts);
/* 加载指示器：表示某件事正在进行，持续时间与你调用它一样长。`size` 是其高度
 * （点，为 0 时取 20）。默认样式是一个环，带扫过的弧线，减弱动效时保持静止。
 * 其他样式以点绘制在 8x8 有序抖动上，高度低于 32 点时一个点一个点，从 32 点起为
 * 两个点，每种样式对应一类等待：
 *
 *     cui_spinner(ui, 20);                                        the ring
 *     cui_spinner(ui, 14, .style = CUI_SPINNER_COMET);            inline, in a button or a chip
 *     cui_spinner(ui, 56, .style = CUI_SPINNER_RADAR);            searching a network
 *     cui_spinner(ui, 32, .style = CUI_SPINNER_UPLOAD, .color = CUI_COLOR_ACCENT);
 *
 * 抖动式加载指示器只在点移动时请求一帧（按样式为每秒 12 到 30 次），且只在屏幕
 * 上时请求；减弱动效时每种样式都停在一帧静止画面。 */
typedef enum cui_spinner_style {
    CUI_SPINNER_ARC = 0,       /* 一个环，带绕其扫过的弧线 */
    CUI_SPINNER_COMET,         /* 由点组成的环，有头有尾，尾部逐点变细 */
    CUI_SPINNER_DOT_MATRIX,    /* 5x5 的点阵，有一道波穿过，用于密集布局 */
    CUI_SPINNER_FILL_DRAIN,    /* 从底部填充、随后消散的方块：任务的一步 */
    CUI_SPINNER_RADAR,         /* 绕表盘扫过；经过时点会亮起：搜索、扫描 */
    CUI_SPINNER_RIPPLE,        /* 从一点扩散的圆环：连接、配对、等待对端 */
    CUI_SPINNER_UPLOAD,        /* 向上流动的折角箭头：发送 */
    CUI_SPINNER_DOWNLOAD,      /* 向下流动的折角箭头：接收 */
    CUI_SPINNER_TRANSFER,      /* 两者并排：双向同步 */
    CUI_SPINNER_ORBIT,         /* 两个点绕行，拖尾消散：同步 */
    CUI_SPINNER_BOUNCE,        /* 三个跳动的点，带短拖尾：正在输入、聊天回复 */
    CUI_SPINNER_SCAN,          /* 读取页面的扫描线：建立索引、导入 */
    CUI_SPINNER_PULSE,         /* 柔和圆盘的密度呼吸：录制、直播 */
    CUI_SPINNER_SPIRAL,        /* 三条臂旋转：漫长平静的后台等待 */
    CUI_SPINNER_PLASMA         /* 方块中缓慢移动的噪点：生成图像或音频 */
} cui_spinner_style;
typedef struct cui_spinner_opts {
    int _;
    cui_spinner_style style;
    cui_color color;           /* 默认环使用次要文字色，点使用文字色 */
    cui_color track;           /* 点的基色（彗星的环、点阵的点），默认 `color` 的 12% */
} cui_spinner_opts;
/* 多数样式为正方形；upload 与 download 的宽为高的 25/32，transfer 为 50/32，
   bounce 为 40/28，scan 为 28/32 */
CUI_API void cui_spinner_ex(cui_ctx *ui, float size, const cui_spinner_opts *opts);
CUI_API void (cui_spinner)(cui_ctx *ui, float size);   /* 环；下面的宏调用 cui_spinner_ex */
CUI_API void cui_skeleton(cui_ctx *ui, cui_size width, float height);
/* 骨架屏组：加载中内容的占位符，在其内部用 cui_skeleton 构建（按内容将来的行列
 * 来排），它们共享一道一起扫过的光泽。使用 `dither` 时以点绘制，一条更亮的点带
 * 在它们之上扫过，在屏幕上时每秒请求 20 帧；减弱动效时点带保持静止。组可以嵌套。
 *
 *     cui_skeleton_group(ui, .dither = true) {
 *         cui_row(ui, .gap = 10) { cui_skeleton(ui, CUI_PX(20), 20); cui_skeleton(ui, CUI_PCT(55), 6); }
 *         cui_skeleton(ui, CUI_FILL, 6);
 *     } */
typedef struct cui_skeleton_group_opts {
    int _;
    bool dither;               /* 以点绘制，并有更亮的点带在其上扫过 */
    cui_size width;            /* 默认：填充 */
    float gap;                 /* 内部构建内容之间的间距，默认 8 */
} cui_skeleton_group_opts;
CUI_API void cui_skeleton_group_begin_ex(cui_ctx *ui, const cui_skeleton_group_opts *opts);
CUI_API void cui_skeleton_group_end(cui_ctx *ui);

typedef struct cui_badge_opts {
    int _;
    cui_tone tone;
    bool dot;                  /* 文字前的小圆点，使用该色调的颜色 */
    bool solid;                /* 用该色调的纯色填充，而非其浅淡色调 */
    const char *icon;
    cui_control_size size;
} cui_badge_opts;
CUI_API void cui_badge_ex(cui_ctx *ui, const char *text, const cui_badge_opts *opts);

typedef struct cui_avatar_opts {
    int _;
    float size;
    cui_texture image;         /* 用来代替姓名首字母的图片 */
    const char *status;        /* 右下角的圆点："online" 绿色、"busy" 红色、"away" 琥珀色，其他为灰色 */
    bool square;               /* 圆角方形而非圆形 */
} cui_avatar_opts;
CUI_API void cui_avatar_ex(cui_ctx *ui, const char *name, const cui_avatar_opts *opts);
CUI_API void cui_avatar_group(cui_ctx *ui, const char *const *names, int count, int max_visible, float size);

typedef struct cui_empty_opts {
    int _;
    const char *icon;
    const char *description;
    const char *action;        /* 文字下方按钮的标签；按钮被点击时该调用返回 true */
} cui_empty_opts;
/* 空状态。其操作按钮被点击时返回 true。 */
CUI_API bool cui_empty_state_ex(cui_ctx *ui, const char *title, const cui_empty_opts *opts);

typedef struct cui_metric_opts {
    int _;
    float delta;                /* 在值旁以趋势箭头显示的变化，按百分比（4.2 显示为 +4.2%）；0 表示隐藏 */
    const char *delta_label;    /* 代替百分比显示的文本，例如 "+12 this week"；`delta` 仍决定箭头与颜色 */
    const float *spark;         /* 值下方迷你折线的数据；至少需要 2 个 */
    int spark_count;            /* `spark` 中的数值个数 */
    const char *icon;
    cui_size width;
    bool lower_is_better;       /* 构建时长、错误数、延迟：下降是好消息，以绿色显示 */
} cui_metric_opts;
CUI_API void cui_metric_ex(cui_ctx *ui, const char *label, const char *value, const cui_metric_opts *opts);

CUI_API void cui_meter(cui_ctx *ui, const char *label, float used, float total, const char *unit);

/* ------------------------------------------------------------------------ */
/* 数据展示 */
/* ------------------------------------------------------------------------ */

/* 手风琴 / 展开项。内容高度带动画。 */
CUI_API bool cui_accordion_begin(cui_ctx *ui, const char *title, bool *open);
CUI_API void cui_accordion_end(cui_ctx *ui);

/* 树视图节点。 */
typedef struct cui_tree_opts {
    int _;
    const char *icon;
    bool leaf;                 /* 无子项的节点：不显示折角箭头，显示文件图标，且不改动 `*open` */
    bool selected;             /* 以活动背景与中字重文本绘制 */
} cui_tree_opts;
CUI_API bool cui_tree_begin(cui_ctx *ui, const char *label, bool *open, const cui_tree_opts *opts);
CUI_API void cui_tree_end(cui_ctx *ui);
CUI_API bool cui_tree_clicked(cui_ctx *ui);   /* 最近一次 cui_tree_begin 创建的节点被点击 */

/* 列表项：可选中的行，带可选的图标、副标题与尾部文本。 */
typedef struct cui_list_item_opts {
    int _;
    const char *icon;
    const char *subtitle;      /* 标题下方的第二行，字号更小；会使行变高 */
    const char *trailing;      /* 右边缘的弱化文本，例如时间或计数 */
    bool selected;             /* 以活动背景绘制 */
    const char *avatar;        /* 姓名：用该人的头像（首字母）代替图标 */
} cui_list_item_opts;
CUI_API bool cui_list_item_ex(cui_ctx *ui, const char *title, const cui_list_item_opts *opts);

/* 虚拟列表：只构建可见行，因此百万行的列表依然很快。
 * 按此总行数把可见范围填入 first/last。 */
CUI_API void cui_virtual_list_begin(cui_ctx *ui, const char *id, int count, float row_height, cui_size height, int *first, int *last);
CUI_API void cui_virtual_list_end(cui_ctx *ui);

/* 表格：可排序的表头与可选中的行会显示键盘聚焦。 */
typedef struct cui_table_column {
    const char *title;         /* 列头的文本 */
    cui_size width;            /* 默认填充 */
    cui_text_align align;
    bool sortable;
    bool descending_first;     /* 首次点击从高到低排序（计数/大小/日期的阅读习惯） */
} cui_table_column;

typedef struct cui_table_sort { int column; bool descending; } cui_table_sort;

typedef struct cui_table_opts {
    int _;
    cui_table_sort *sort;      /* 可选，点击可排序表头时更新 */
    cui_size height;           /* 设置时滚动 */
    bool striped;
    bool compact;              /* 行高至少 36 点而非 44 */
    bool selectable;           /* 行可获取键盘聚焦并显示手形光标（把选中行的状态传给 `cui_table_row`） */
    bool plain;                /* 无表面/边框/圆角：表格直接坐在你画的背景上 */
} cui_table_opts;
CUI_API bool cui_table_begin_ex(cui_ctx *ui, const char *id, const cui_table_column *columns, int column_count, const cui_table_opts *opts);
/* 开始一行。行被点击时返回 true。 */
CUI_API bool cui_table_row(cui_ctx *ui, bool selected);
/* 在 cui_table_begin 与 cui_table_end 之间：以最小移动把第 `row` 行（0 为第一次
 * cui_table_row 调用）保持可见，同 cui_scroll_reveal，依据最近一次布局。
 * 仅设置 `height` 的表会滚动；其余表与尚未布局的行不做处理。 */
CUI_API void cui_table_reveal_row(cui_ctx *ui, int row);
/* 表块内的分组表头行，其后跟单元格（同 cui_table_row 之后）。它在第一个单元格开头、
 * 你添加的单元格之前画一个折叠箭头。点击/Enter/Space 切换 *open；Right 展开、Left 收起
 * （从右到左时相反）。无论 `selectable` 如何都获取键盘焦点，且从不画成选中态。
 * 它不占行号，故 cui_table_reveal_row 只数 cui_table_row 调用，条纹在其后重新开始。
 * 仅在 *open 为 true 时添加该组的行。*open 变化的那一帧返回 true。
 * 它作用的按键会被吞掉：其后 cui_key_pressed 报告 Left/Right/Enter/Space 未按下
 * （即使 *open 已如所求）。Ctrl/Alt/Super 组合键既不折叠也不被吞。 */
typedef struct cui_table_group_row_opts {
    int _;
    bool disabled;             /* 不可切换或聚焦；箭头变暗 */
} cui_table_group_row_opts;
CUI_API bool cui_table_group_row_ex(cui_ctx *ui, bool *open, const cui_table_group_row_opts *opts);
/* 下一个单元格；可在其中放入任意组件，或使用 cui_table_cell_text。 */
CUI_API void cui_table_cell(cui_ctx *ui);
CUI_API void cui_table_cell_text(cui_ctx *ui, const char *text);
CUI_API void cui_table_cell_textf(cui_ctx *ui, const char *fmt, ...) CUI_PRINTF(2, 3);
CUI_API void cui_table_end(cui_ctx *ui);

/* 图表 */
typedef struct cui_series {
    const char *name;          /* 在图例与悬停提示中显示 */
    const float *values;       /* 该系列的数据，每个点一个值 */
    int count;                 /* `values` 的个数 */
    cui_color color;           /* 默认：系列调色板 */
} cui_series;

/* 绘制在图表之上的线、阈值或点，带两行标签：标签为前景色，其下是弱化的细节。
 * 折线图与柱状图通过 cui_chart_opts 接收，散点图通过 cui_dot_chart_opts。
 * 会重叠的标签先移到其线的另一侧，再向下移。 */
typedef enum cui_annotation_kind {
    CUI_ANNOTATION_X = 0,      /* 位于 `x` 的垂直线，标签在其顶端 */
    CUI_ANNOTATION_Y,          /* 位于值 `y` 的虚线水平线，标签在其末端 */
    CUI_ANNOTATION_POINT       /* 位于 `x`、`y` 的点，标签在其旁边 */
} cui_annotation_kind;
typedef struct cui_chart_annotation {
    cui_annotation_kind kind;
    double x;                  /* 以图表的 x 单位表示：从 x_min 到 x_max，或在两者都未设置的折线图/柱状图中
       为该点的索引 */
    double y;                  /* 一个值，以图表的值单位表示 */
    const char *label;         /* 第一行，例如 "PEAK 203 MG"；`NULL` 表示该线没有标签 */
    const char *detail;        /* 第二行，弱化，例如 "13:06"；`NULL` 表示没有 */
    bool accent;               /* 线、点与标签使用强调色 */
    cui_color color;           /* 线、点与标签使用此颜色，例如 CUI_COLOR_SUCCESS；默认：由 `accent` 决定 */
} cui_chart_annotation;

typedef struct cui_chart_opts {
    int _;
    cui_size width;
    float height;              /* 默认 220 */
    const char *const *labels; /* x 轴标签 */
    int label_count;           /* `labels` 的个数；0 表示每个数据点一个 */
    bool area;                 /* 在折线下方填充 */
    bool no_grid;
    bool no_legend;
    bool stacked;              /* 柱在同一列中堆叠；折线堆叠在其之前的系列之上 */
    bool smooth;               /* 曲线 */
    const char *format;        /* 坐标轴与提示中的值格式，默认 "%.0f" */
    float min, max;            /* min != max 时固定 y 范围 */
    const cui_chart_annotation *annotations;   /* 绘制在图表之上的线与点（折线图与柱状图） */
    int annotation_count;      /* `annotations` 的个数 */
    bool dither;               /* 折线图：每个系列都用点填充，点从该系列线向色带底部逐渐变稀（隐含 `area`）；
                                * 配合 `stacked` 时，色带不会混合颜色 */
    double x_min, x_max;       /* 折线图与柱状图：第一个与最后一个点代表什么，以注释的 x 单位表示；
                                * 相等时：注释的 x 即为该点的索引 */
} cui_chart_opts;
CUI_API void cui_line_chart_ex(cui_ctx *ui, const char *id, const cui_series *series, int count, const cui_chart_opts *opts);
CUI_API void cui_bar_chart_ex(cui_ctx *ui, const char *id, const cui_series *series, int count, const cui_chart_opts *opts);
CUI_API void cui_donut_chart_ex(cui_ctx *ui, const char *id, const float *values, const char *const *labels, int count, const cui_chart_opts *opts);
CUI_API void cui_sparkline(cui_ctx *ui, const float *values, int count, cui_size width, float height, cui_color color);
CUI_API void cui_gauge(cui_ctx *ui, const char *label, float value, float size);

/* 图案指示条：堆叠的用量条（存储、预算、配额），其各部分在颜色与点的密度上都不
 * 同，因此在灰度、打印以及无法分辨色相的情况下仍可读。各部分之间留一个点的空隙，
 * `total` 的其余部分是轨道色的空闲空间。悬停某一部分或其图例项时，其余部分后退，
 * 并在条上方显示其名称、数值与占比；键盘用左、右方向键做同样的操作。返回被展示
 * 的部分，或 -1。 */
typedef struct cui_meter_part {
    const char *name;          /* 在图例与读数中 */
    float value;               /* 以指示条的单位 */
    cui_color color;           /* 默认：按顺序使用系列调色板 */
    float density;             /* 点亮点的占比，0..1；0 时依次取 1、0.66、0.42、0.24、0.14、0.08 */
} cui_meter_part;
typedef struct cui_pattern_meter_opts {
    int _;
    float total;               /* 整条的长度；0 表示各部分之和（无空闲空间） */
    const char *label;         /* 条上方的标题，例如 "Storage" */
    const char *unit;          /* 每个值之后，例如 "GB" */
    const char *format;        /* 值的 printf 格式，默认 "%g" */
    const char *free_label;    /* 空闲空间的图例项，默认 "Free"；"" 表示不显示 */
    bool grayscale;            /* 所有部分都用前景色，仅凭密度区分 */
    bool no_legend;
    float height;              /* 点，默认 18 */
    cui_size width;            /* 默认：填充 */
} cui_pattern_meter_opts;
CUI_API int cui_pattern_meter_ex(cui_ctx *ui, const char *id, const cui_meter_part *parts, int count, const cui_pattern_meter_opts *opts);

/* 图像 */
CUI_API cui_texture cui_image_create(cui_ctx *ui, int w, int h, const void *rgba);
/* 更新既有 RGBA8 纹理中的一个矩形并请求重绘。stride 是源行之间的字节距离：
 * 至少为 w * 4，紧凑排列时为 0。 */
CUI_API void cui_image_update(cui_ctx *ui, cui_texture tex, int x, int y, int w, int h, const void *rgba, int stride);
CUI_API cui_texture cui_image_load(cui_ctx *ui, const char *path, int *w, int *h);   /* UTF-8 路径，PNG/JPEG 经 stb_image */
CUI_API cui_texture cui_image_load_memory(cui_ctx *ui, const void *data, size_t size, int *w, int *h);   /* v1.6：从内存字节加载 */
CUI_API void cui_image_destroy(cui_ctx *ui, cui_texture tex);
typedef struct cui_image_opts {
    int _;
    cui_size width, height;
    float radius;              /* 圆角半径，单位为点 */
    cui_color tint;            /* 图像相乘的颜色；未设置时按原样绘制 */
} cui_image_opts;
CUI_API void cui_image_ex(cui_ctx *ui, cui_texture tex, const cui_image_opts *opts);

/* 图像查看器：缩放与平移图片。滚轮（或捏合，以 Ctrl+滚轮形式传入）围绕指针缩放，
 * 拖动平移，双击在适应视图与 100% 之间切换。查看器聚焦时，+ 与 - 缩放，0 适应视
 * 图，1 显示实际像素，方向键平移。缩放与平移带缓动。保留一个 cui_image_view 即
 * 可保留缩放与位置（零值：适应视图）。 */
typedef struct cui_image_view {
    float zoom;                /* 每个图像像素对应的屏幕点；0 表示让图像适应视图 */
    float cx, cy;              /* 视图中心处的图像点，单位为像素 */
} cui_image_view;
typedef struct cui_image_viewer_opts {
    int _;
    cui_size width, height;    /* 默认为其获得的宽度与 360 */
    float max_zoom;            /* 默认 16（1600%） */
    bool no_toolbar;           /* 角落的缩放按钮与百分比 */
    bool checkerboard;         /* 透明图像背后的网格 */
} cui_image_viewer_opts;
/* 视图变化时返回 true。 */
CUI_API bool cui_image_viewer_ex(cui_ctx *ui, const char *id, cui_texture tex, int image_w, int image_h, cui_image_view *view, const cui_image_viewer_opts *opts);

/* 裁剪器：图片上的裁剪矩形，以图像像素表示。在内部拖动可移动它，
 * 拖动角或边可调整其大小；拖动时外部变暗并显示三分线。聚焦时方向键移动裁剪框
 * （按住 Shift 为 10 像素）。零值裁剪框初始为该宽高比下最大的居中矩形。 */
typedef struct cui_cropper_opts {
    int _;
    cui_size width, height;    /* 默认为其获得的宽度与 360 */
    float aspect;              /* 要保持的宽 / 高，0 表示自由 */
    bool round;                /* 圆形遮罩，用于头像（保持 1:1 宽高比） */
    float min_size;            /* 最小边长，图像像素；默认 16 */
} cui_cropper_opts;
/* 裁剪框变化时返回 true。 */
CUI_API bool cui_cropper_ex(cui_ctx *ui, const char *id, cui_texture tex, int image_w, int image_h, cui_rect *crop, const cui_cropper_opts *opts);

/* ------------------------------------------------------------------------ */
/* 命令面板（阻塞式） */
/* ------------------------------------------------------------------------ */

typedef struct cui_command {
    const char *title;         /* 列表中命令的文本；在面板中键入时搜索的就是它 */
    const char *icon;
    const char *group;         /* 同一组命令上方的标题，仅在搜索为空时显示 */
    const char *shortcut;
} cui_command;
/* 聚光灯风格命令面板。返回所选命令的索引，或 -1。
 * 用快捷键打开：if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_K)) open = true; */
CUI_API int cui_command_palette(cui_ctx *ui, bool *open, const cui_command *commands, int count);

/* ------------------------------------------------------------------------ */
/* 更多组件 */
/* ------------------------------------------------------------------------ */

/* 单选卡片：较大的可选卡片，用于需要说明的选项（方案、模板）。 */
typedef struct cui_choice {
    const char *title;         /* 卡片标题，中字重；过长时折行 */
    const char *description;
    const char *icon;
    const char *badge;         /* 标题旁的强调色小徽标，例如 "Popular"；`NULL` 表示没有 */
} cui_choice;
typedef struct cui_radio_cards_opts {
    int _;
    int columns;               /* 每行卡片数；0 时最多 3 个选项排一行，更多时排 2 列 */
} cui_radio_cards_opts;
CUI_API bool cui_radio_cards_ex(cui_ctx *ui, const char *id, const cui_choice *choices, int count, int *index, const cui_radio_cards_opts *opts);

/* 标签输入：标签以逗号分隔存放在 buf 中。Enter 或逗号添加已键入的标签，
 * 在空字段上按退格删除最后一个。 */
typedef struct cui_tag_opts {
    int _;
    const char *label;
    const char *placeholder;
    int max_tags;              /* 字段最多容纳的标签数；达到后不再接受键入。0 表示不限制 */
    cui_size width;
} cui_tag_opts;
/* max_tags 会应用到每个标签，包括逗号分隔的一批标签。 */
CUI_API bool cui_tag_input_ex(cui_ctx *ui, const char *id, char *buf, size_t cap, const cui_tag_opts *opts);

/* 一次性验证码输入：`length` 个框；code 必须能容纳 length + 1 个字节。所有框都
 * 填满时返回 true，包括一次粘贴用另一个完整验证码替换一个完整验证码的情况。 */
CUI_API bool cui_otp_input(cui_ctx *ui, const char *id, char *code, int length);

/* 相连按钮。把按钮放在 begin 与 end 之间。 */
CUI_API void cui_button_group_begin(cui_ctx *ui);
CUI_API void cui_button_group_end(cui_ctx *ui);

/* 控件组：把若干紧凑控件圈进同一个圆角矩形，外框与 cui_toggle_group 完全一致
 * （SURFACE 底、1 点边框、四边 3 点内边距、成员间隔 2 点），整组高度等于 size
 * 对应的控件高。组内成员自己收紧形态：取色器不再画自己的边框与底色，色块缩到
 * 内边距以内；尺寸按 size 传入，不用手工减内边距。 */
CUI_API void cui_group_begin(cui_ctx *ui, cui_control_size size);
CUI_API void cui_group_end(cui_ctx *ui);

/* 把文本复制到剪贴板并用对勾确认的图标按钮。
 * 对勾出现或消失时，键盘聚焦仍留在该按钮上。 */
CUI_API bool cui_copy_button(cui_ctx *ui, const char *id, const char *text);

/* 按住确认：破坏性操作，按住时逐渐填充，填满时触发。只返回一次 true。 */
typedef struct cui_hold_opts {
    int _;
    float duration;            /* 按钮触发前需要按住的秒数，默认 1.2 */
    const char *icon;
    cui_button_variant variant;
} cui_hold_opts;
CUI_API bool cui_hold_button_ex(cui_ctx *ui, const char *label, const cui_hold_opts *opts);

/* 密码强度指示条（0 弱 .. 4 强）。返回评分。 */
CUI_API int cui_password_strength(cui_ctx *ui, const char *password);

/* 活动时间线项。 */
typedef struct cui_timeline_opts {
    int _;
    const char *time;          /* 标题右侧的弱化文本，例如 "2h ago" */
    const char *description;
    const char *icon;
    cui_tone tone;
    bool last;                 /* 最后一项：其点下方没有连接线，其后也没有空隙 */
} cui_timeline_opts;
CUI_API void cui_timeline_item_ex(cui_ctx *ui, const char *title, const cui_timeline_opts *opts);

/* 可重排列表：拖动行以重排。`order` 按显示顺序保存你的项索引，并在行被放下时重
 * 写。按显示顺序构建行：for (i...) cui_reorder_item(ui, i) { draw item order[i]
 * }。顺序变化的那一帧返回 true。
 *
 * 行的外壳尺寸可以在列表这一层统一给：gap 行内子项间距、row_gap 行与行之间、
 * pad 行的上下内边距、pad_left/pad_right 左右内边距。任一项留 0 表示默认
 * （10 / 6 / 10 / 14 / 8）。全是表单类控件、想让行更紧凑的列表可以把它们一起调小，
 * 不用去改组件里的默认值。 */
typedef struct cui_reorder_opts {
    int _;
    float gap;
    float row_gap;
    float pad;
    float pad_left;
    float pad_right;
} cui_reorder_opts;
CUI_API void cui_reorder_begin_ex(cui_ctx *ui, const char *id, int *order, int count, const cui_reorder_opts *opts);
CUI_API bool cui_reorder_end(cui_ctx *ui);
CUI_API void cui_reorder_item_begin(cui_ctx *ui, int position);
CUI_API void cui_reorder_item_end(cui_ctx *ui);

/* 圆形进度，值显示在中间。 */
CUI_API void cui_progress_ring(cui_ctx *ui, const char *label, float value, float size);

/* ------------------------------------------------------------------------ */
/* 更多操作 */
/* ------------------------------------------------------------------------ */

/* 分裂按钮：主操作加一个位于折角箭头上的相关操作菜单。
 * 点击主体时返回 0，选中菜单项 i 时返回 1 + i，其他情况返回 -1。 */
typedef struct cui_split_button_opts {
    int _;
    cui_button_variant variant;   /* 默认主要样式 */
    cui_control_size size;
    const char *icon;
    const char *const *item_icons;   /* 每个菜单项一个图标，按项的顺序；`NULL` 表示没有 */
    bool disabled;
} cui_split_button_opts;
CUI_API int cui_split_button_ex(cui_ctx *ui, const char *label, const char *const *items, int count, const cui_split_button_opts *opts);

/* 切换组：一行切换按钮（粗体、斜体……）。点击项 i 时切换 values[i]；
 * 设置 exclusive 时恰好一个保持开启。设置 icon_only 时标签变为提示气泡。
 * 左、右方向键把聚焦移动一项。有值变化时返回 true。 */
typedef struct cui_toggle_group_opts {
    int _;
    const char *const *icons;
    bool exclusive;            /* 点击某项会开启它并关闭其他所有项，类似单选按钮 */
    bool icon_only;            /* 有图标的项只显示图标，其标签作为提示气泡 */
    cui_control_size size;
    const char *tooltip;       /* 可选：悬停任意选项时显示的提示气泡 */
} cui_toggle_group_opts;
CUI_API bool cui_toggle_group_ex(cui_ctx *ui, const char *id, const char *const *labels, int count, bool *values, const cui_toggle_group_opts *opts);

/* 两步破坏性按钮：第一次点击使其变为带倒计时的确认状态，第二次点击确认。
 * 只返回一次 true。 */
typedef struct cui_confirm_opts {
    int _;
    const char *confirm_label;    /* 默认 "Click to confirm" */
    const char *icon;
    cui_button_variant variant;   /* 静息外观，默认次级 */
    cui_control_size size;
    float timeout;                /* 解除武装前的秒数，默认 3 */
} cui_confirm_opts;
CUI_API bool cui_confirm_button_ex(cui_ctx *ui, const char *label, const cui_confirm_opts *opts);

/* 显示其发起的任务结果的按钮：空闲，忙碌时显示加载指示器，然后是稳定下来的对勾
 * （或错误）。宽度在各状态之间平滑变形。空闲时被点击返回 true。 */
typedef enum cui_status { CUI_STATUS_IDLE = 0, CUI_STATUS_BUSY, CUI_STATUS_SUCCESS, CUI_STATUS_ERROR } cui_status;
typedef struct cui_status_button_opts {
    int _;
    const char *busy_label;       /* 默认 标签 + "..." */
    const char *success_label;    /* 默认 "Done" */
    const char *error_label;      /* 默认 "Failed" */
    const char *icon;
    cui_button_variant variant;   /* 默认主要样式 */
    cui_control_size size;
    /* 固定高度（点）。0 表示按 size 取主题值。工具条里常要和相邻的输入框、
     * 紧凑下拉对齐，那几个不一定是同一种 size，所以允许单独压高度。 */
    float height;
    bool disabled;
} cui_status_button_opts;
CUI_API bool cui_status_button_ex(cui_ctx *ui, const char *label, cui_status status, const cui_status_button_opts *opts);

/* 状态加载指示器：状态忙碌时是一个抖动环，工作结束时给出结果：它填充为成功色的
 * 圆盘并带对勾，或危险色的圆盘并带叉号，保持片刻后消散。整个过程它一直占住自己
 * 的空间。它显示内容期间返回 true，因此应用可以在出结果后停止调用它。
 *
 *     cui_status_spinner(ui, "save", saving ? CUI_STATUS_BUSY : ok ? CUI_STATUS_SUCCESS : CUI_STATUS_ERROR);
 *
 * 空闲时不显示任何内容。减弱动效时环保持静止，并立即显示结果。 */
typedef struct cui_status_spinner_opts {
    int _;
    float size;                /* 点，默认 20 */
    cui_color color;           /* 忙碌时的环，默认为文字色 */
    bool keep;                 /* 对勾或叉号保持而不消散 */
} cui_status_spinner_opts;
CUI_API bool cui_status_spinner_ex(cui_ctx *ui, const char *id, cui_status status, const cui_status_spinner_opts *opts);
#define cui_status_spinner(ui, id, status, ...) cui_status_spinner_ex((ui), (id), (status), CUI__OPTS(cui_status_spinner_opts, __VA_ARGS__))

/* 回应：带计数的图标胶囊。点击切换 `active` 并调整计数。
 * 返回发生变化的索引，或 -1。 */
typedef struct cui_reaction {
    const char *icon;
    int count;                 /* 图标旁的数字；点击加 1 或减 1 */
    bool active;               /* 用户已回应：胶囊高亮；点击会翻转它 */
} cui_reaction;
CUI_API int cui_reactions(cui_ctx *ui, const char *id, cui_reaction *items, int count);

/* 快速拨号：圆形浮动操作按钮，扇形展开相关操作。返回所选操作的索引，或 -1。 */
typedef struct cui_speed_action { const char *icon; const char *label; } cui_speed_action;
typedef struct cui_speed_dial_opts { int _; const char *icon; cui_placement placement; const char *tooltip; } cui_speed_dial_opts;
CUI_API int cui_speed_dial_ex(cui_ctx *ui, const char *id, const cui_speed_action *actions, int count, const cui_speed_dial_opts *opts);

/* 主题切换器：浅色、深色以及（可选的）跟随系统，以紧凑的图标分段控件呈现。mode
 * 为 0 浅色、1 深色、2 跟随系统。浅色与深色会替你应用；跟随系统时用操作系统的设
 * 置调用 cui_set_theme。mode 变化时返回 true。 */
CUI_API bool cui_theme_switcher(cui_ctx *ui, int *mode, bool with_system);
/* 带变形动画切换主题的太阳与月亮图标按钮。 */
CUI_API bool cui_theme_toggle(cui_ctx *ui);

/* 用户菜单：头像、姓名与一行详情，点击打开账户操作菜单。
 * 把菜单项放在 begin 与 end 之间。 */
typedef struct cui_user_menu_opts {
    int _;
    const char *detail;        /* 姓名下方的第二行，例如电子邮箱地址；也显示在菜单头部 */
    const char *status;        /* 头像上的状态点："online"、"busy"、"away" 或其他任意值（灰色） */
    cui_texture avatar;        /* 用作头像的图片，代替姓名首字母 */
    bool compact;              /* 只用头像作为按钮，宽度取决于需要；菜单在其下方打开 */
    cui_placement placement;
    float width;
} cui_user_menu_opts;
CUI_API bool cui_user_menu_begin(cui_ctx *ui, const char *name, const cui_user_menu_opts *opts);
CUI_API void cui_user_menu_end(cui_ctx *ui);

/* 滑动操作：把行向一侧拖动（或在触控板上滑动）以露出其背后的操作。
 * 长距离滑动会触发第一个操作。行内容放在 begin 与 end 之间；end 返回所选操作：
 * 左侧操作为 0..left_count-1，右侧操作为 100 + i，或 -1。 */
typedef struct cui_swipe_action { const char *icon; const char *label; cui_tone tone; } cui_swipe_action;
CUI_API void cui_swipe_item_begin(cui_ctx *ui, const char *id, const cui_swipe_action *left, int left_count,
                                  const cui_swipe_action *right, int right_count);
CUI_API int cui_swipe_item_end(cui_ctx *ui);

/* ------------------------------------------------------------------------ */
/* 数据网格 */
/* ------------------------------------------------------------------------ */

/* 用于大数据量的虚拟化表格：吸顶表头、可调整宽度且可排序的列、复选框选择
 * （单击、Ctrl+单击、Shift+单击、Ctrl+A）、键盘导航与可编辑单元格。
 * 只构建 [first, last) 内的行：
 *
 *     int first, last;
 *     if (cui_data_grid_begin(ui, "people", cols, 4, count, &first, &last, .selected = sel)) {
 *         for (int r = first; r < last; r++) {
 *             cui_data_grid_row(ui, r);
 *             cui_data_grid_cell_text(ui, people[r].name);
 *             ...
 *         }
 *         cui_data_grid_end(ui);
 *     }
 */
typedef struct cui_grid_column {
    const char *title;         /* 列头的文本 */
    float width;               /* 初始宽度，单位为点，默认 150 */
    cui_text_align align;
    bool sortable;
    bool fixed;                /* 不可调整大小 */
    int priority;              /* 0 为始终显示；网格过窄时，带优先级的列会隐藏，数字最大的先隐藏，
                                * 直到其余列放得下 */
    bool descending_first;     /* 首次点击从高到低排序（计数/大小/日期的阅读习惯） */
} cui_grid_column;
typedef struct cui_grid_opts {
    int _;
    cui_size width, height;    /* 默认填充 */
    float row_height;          /* 默认 40 */
    bool *selected;            /* 每行一个 bool；会添加一列复选框 */
    cui_table_sort *sort;      /* 可选；点击可排序表头会更新它，表头会显示其箭头。行由你自己排序 */
    bool striped;
    int *cursor;               /* 键盘所在行，可选；设置后会滚动使该行可见 */
    bool hide_checkboxes;      /* 与 selected 一起使用时：行仍可选（单击、Shift、Ctrl），但没有复选框列 */
    int *anchor;               /* Shift 范围起始的行，可选（像 cursor 一样传入传出） */
} cui_grid_opts;
/* 按当前行数返回可见范围，即使网格缩小之后也是如此。 */
CUI_API bool cui_data_grid_begin_ex(cui_ctx *ui, const char *id, const cui_grid_column *columns, int column_count, int row_count,
                                    int *first, int *last, const cui_grid_opts *opts);
CUI_API bool cui_data_grid_row(cui_ctx *ui, int row);   /* 行被点击时为 true */
CUI_API void cui_data_grid_cell(cui_ctx *ui);           /* 下一个单元格；在其中放入组件 */
CUI_API void cui_data_grid_cell_text(cui_ctx *ui, const char *text);
/* 可编辑文本单元格：双击（或在光标行上按 Enter）编辑，Enter 或点击别处提交，
 * Esc 还原。提交时为 true。 */
CUI_API bool cui_data_grid_cell_edit(cui_ctx *ui, char *buf, size_t cap);
/* 同样的可编辑文本，位于当前单元格内（例如在头像之后）。 */
CUI_API bool cui_data_grid_edit(cui_ctx *ui, char *buf, size_t cap);
CUI_API void cui_data_grid_end(cui_ctx *ui);

/* 树单元格：缩进、展开折角箭头与标签，用于树形表格（在表格或网格单元格中使用）。
 * *open 切换时返回 true。 */
CUI_API bool cui_tree_cell(cui_ctx *ui, const char *label, int depth, bool has_children, bool *open, const char *icon);

/* 过滤栏：一个搜索字段，每个启用的过滤器一个标签片（点击它选择值），
 * 以及“+ Filter”用于添加。selected[i] 是 fields[i] 所选选项的位掩码。
 * 有任何变化时返回 true。 */
typedef struct cui_filter_field {
    const char *name;          /* 字段名称，显示在其标签片与“+ Filter”菜单中 */
    const char *icon;
    const char *const *options;   /* 可供选择的值；最多 32 个，每个对应掩码的一位 */
    int option_count;          /* `options` 的个数 */
} cui_filter_field;
CUI_API bool cui_filter_bar(cui_ctx *ui, const char *id, const cui_filter_field *fields, int count, uint32_t *selected,
                            char *search, size_t search_cap);

/* ---- 树形表格与路径栏 ---- */

/* 树形表格：带列的可展开树（文件浏览器、场景图、调试器变量），构建在数据网格之
 * 上。节点由你持有：按索引链接的扁平数组，子节点可以稍后到达（懒加载）。表格每
 * 帧把树中展开的部分摊平，只构建视图内的行，因此 10 万个节点的开销与一屏相当。
 *
 *     cui_tree_table_begin(ui, "files", cols, 4, nodes, count, .sort = &sort, .cursor = &cursor);
 *     int n;
 *     while ((n = cui_tree_table_row(ui)) >= 0) {
 *         cui_tree_table_name(ui, files[n].name, files[n].icon);
 *         cui_data_grid_cell_text(ui, files[n].size);
 *     }
 *     cui_tree_table_events ev = cui_tree_table_end(ui);
 *     for (int k = 0; k < ev.load_count; k++) start_loading(ev.load[k]);
 *
 * 键盘：上、下方向键移动，右方向键展开节点或移到其第一个子节点，左方向键折叠它
 * 或移到其父节点，Home 与 End，Enter 激活，* 展开所有同级节点，键入会跳到对应名
 * 称（配合 .label）。选择行为与数据网格一致：单击、Shift 选择范围、Ctrl 切换、
 * Ctrl+A、Esc。过窄时按 cui_grid_column.priority 隐藏列。
 *
 * 使用 .draggable 时，拖动行可移动节点：拖动携带选择（或你抓住的未选中行），一
 * 条线或描边的行显示其落点，列表在接近边缘时滚动，把拖动停在已折叠的文件夹上会
 * 展开它，Esc 取消。表格只报告放下事件；用 cui_tree_move 移动节点：
 *
 *     if (ev.drop_count > 0)
 *         root = cui_tree_move(nodes, count, root, ev.dropped, ev.drop_count, ev.drop_target, ev.drop_where);
 *
 * 指针下节点的上下文菜单：在 cui_tree_table_end 之后、用该表格的 id 每帧构建。
 * 在行上右键（或在光标行上按 Shift+F10）会在指针处打开；选择之外的行会先成为选
 * 择，因此菜单作用于选择，或对单个节点作用于 `node`。当其节点被隐藏或移除时关闭。
 * 调用方从不构建该菜单的表格会忽略右键。
 *
 *     int node;
 *     cui_tree_table_menu(ui, "files", &node) {
 *         if (cui_menu_item(ui, "Rename")) rename_node(node);
 *     } */
enum {
    CUI_TREE_HAS_CHILDREN = 1 << 0,   /* 在子节点加载之前显示折角箭头 */
    CUI_TREE_OPEN         = 1 << 1,   /* 已展开（由表格切换） */
    CUI_TREE_SELECTED     = 1 << 2,   /* 由表格设置与清除 */
    CUI_TREE_LOADING      = 1 << 3    /* 子节点待加载：展开的节点会显示一行加载指示器；加载完成后清除它 */
};
enum { CUI_TREE_DROP_BEFORE, CUI_TREE_DROP_INSIDE, CUI_TREE_DROP_AFTER };   /* 被放下的节点去往何处，位于目标节点旁边 */
typedef struct cui_tree_node {
    int parent;                /* 顶层节点为 -1 */
    int first_child;           /* 没有子节点或尚未加载时为 -1 */
    int next_sibling;          /* 最后一个为 -1 */
    uint32_t flags;            /* CUI_TREE_* */
} cui_tree_node;
typedef struct cui_tree_table_opts {
    int _;
    cui_size width, height;    /* 默认填充 */
    float row_height;          /* 默认 32 */
    int root;                  /* 第一个顶层节点，默认 0 */
    cui_table_sort *sort;      /* 由可排序表头设置；每一层由你自己排序（cui_tree_sort） */
    int *cursor;               /* 键盘所在节点，可选（传入传出） */
    bool guides;               /* 为每个缩进层级绘制低调的垂直线 */
    const char *(*label)(void *user, int node);   /* 用于首字母跳转的名称，可选 */
    void *user;                /* 作为第一个参数传给 `label` 与 `can_drop` */
    bool draggable;            /* 行可拖动以移动节点；放下事件通过 cui_tree_table_events 传入 */
    bool (*can_drop)(void *user, int target, int where);   /* 可选：返回 false 拒绝把拖动的（选中的）节点放到该处 */
} cui_tree_table_opts;
typedef struct cui_tree_table_events {
    int activated;             /* 用 Enter 或双击选中的节点，否则为 -1 */
    int expanded, collapsed;   /* 本帧被展开或折叠的节点，否则为 -1 */
    const int *load;           /* 需要加载子节点的节点（每个现在都有 CUI_TREE_LOADING），本帧内有效 */
    int load_count;            /* `load` 中的节点数量；每帧最多 64 个 */
    bool selection_changed;    /* 本帧某个节点的 `CUI_TREE_SELECTED` 标志发生了变化 */
    bool sort_changed;         /* 按 *sort 重新排序每个同级列表 */
    const int *dropped;        /* 本帧被拖放的节点（.draggable），按树序排列，互不嵌套；仅本帧有效 */
    int drop_count;            /* `dropped` 中的节点数量，无拖放时为 0 */
    int drop_target, drop_where;   /* 取值为 CUI_TREE_DROP_BEFORE、_INSIDE（作为最后一个子节点）或 _AFTER
       此节点，否则为 -1 */
} cui_tree_table_events;
CUI_API void cui_tree_table_begin_ex(cui_ctx *ui, const char *id, const cui_grid_column *columns, int column_count,
                                     cui_tree_node *nodes, int node_count, const cui_tree_table_opts *opts);
/* 视图中的下一行：返回其节点，结束时返回 -1。随后构建它的
 * 单元格：先调用 cui_tree_table_name，再调用 cui_data_grid_cell(_text)。 */
CUI_API int cui_tree_table_row(cui_ctx *ui);
/* 第一个单元格：缩进、引导线、折叠箭头、一个图标和名称
 * （放不下时截断，并以提示气泡显示完整名称）。 */
CUI_API void cui_tree_table_name(cui_ctx *ui, const char *label, const char *icon);
CUI_API int cui_tree_table_depth(cui_ctx *ui);   /* 当前行的深度，顶层为 0 */
CUI_API cui_tree_table_events cui_tree_table_end(cui_ctx *ui);
/* 表格 `id` 的上下文菜单（在 cui_tree_table_end 之后调用）：菜单打开期间
 * 返回 true，*node 中是打开菜单所针对的节点；用
 * cui_menu_item 等函数填入菜单项，然后调用 cui_tree_table_menu_end。 */
CUI_API bool cui_tree_table_menu_begin(cui_ctx *ui, const char *id, int *node);
CUI_API void cui_tree_table_menu_end(cui_ctx *ui);
/* 按 cmp 对每个同级列表排序（稳定排序），并重新链接节点。返回
 * 新的顶层首节点。 */
CUI_API int cui_tree_sort(cui_tree_node *nodes, int node_count, int root, int (*cmp)(void *user, int a, int b), void *user);
/* 移动节点及其整棵子树，放到 target 之前、之内（最后一个子节点之后）或
 * 之后，保持它们的顺序，并重新链接节点。返回新的
 * 顶层首节点。若 target 是这些节点之一或位于其中之一内部，
 * 或某个节点被列出两次，则不移动任何内容。标志保持原样：若希望
 * 被移动的节点出现在视野中，请自行展开 target。 */
CUI_API int cui_tree_move(cui_tree_node *nodes, int node_count, int root, const int *move, int move_count, int target, int where);

/* 路径栏：用于文件和场景路径的面包屑。各段可点击，
 * 最后一段是当前位置。放不下的中间段
 * 折叠进一个 "..." 菜单。设置 .menus 后，第 k 段之后的箭头会打开
 * 一个菜单，由你填入第 k 段的子项（cui_path_bar_menu_begin）。
 * 点击空白部分（或当前段），或按 Ctrl+L，即可输入
 * 路径：Enter 提交，Esc 或点击别处取消。 */
typedef struct cui_path_bar_opts {
    int _;
    const char *icon;          /* 第一个段之前 */
    const char *text;          /* 编辑时的初始内容，默认是用 "/" 连接的各段 */
    const char *placeholder;
    cui_control_size size;
    cui_size width;            /* 默认填充 */
    bool menus;                /* 点击分隔符会打开下一段同级项的菜单 */
    bool no_edit;              /* 无文本模式 */
} cui_path_bar_opts;
typedef struct cui_path_bar_result {
    int clicked;               /* 被点击的段（在此处或在 "..." 菜单中），否则为 -1 */
    const char *submitted;     /* 按 Enter 后输入的路径，否则为 NULL；仅本帧有效 */
    bool editing;              /* 路径栏正在显示用于输入路径的文本框 */
} cui_path_bar_result;
CUI_API cui_path_bar_result cui_path_bar_ex(cui_ctx *ui, const char *id, const char *const *segments, int count, const cui_path_bar_opts *opts);
/* 分隔符 *segment 的菜单正在显示时返回 true：为该段的子项
 * 构建菜单项，然后调用 cui_path_bar_menu_end。 */
CUI_API bool cui_path_bar_menu_begin(cui_ctx *ui, const char *id, int *segment);
CUI_API void cui_path_bar_menu_end(cui_ctx *ui);
/* 文件浏览器与文件选择器（由 CUI 绘制的打开或保存对话框，与
 * 窗口其余部分一致；cui_app.h 中的 cui_app_file_dialog 打开
 * 系统自带的对话框）。浏览器列出文件夹（名称、
 * 修改日期和大小；文件夹在前，任意列均可排序），带有后退、
 * 前进和上一级、可输入的路径栏、过滤字段，以及
 * 可滚动的侧栏（位置和本机驱动器/卷）；默认侧栏
 * 只高亮最具体的所属位置或卷。双击或
 * Enter 打开文件夹或选取文件；Backspace 返回上一级，Alt+Left 和
 * Alt+Right 后退和前进，F5 重新加载文件夹和本机侧栏，
 * 输入字母会跳转到下一个以该字母开头的名称。
 * 文件夹在进入时（或重新加载时）读取一次，而非每帧读取，且
 * 只构建视图内的行。
 *
 * 列表通过 `list` 完成，默认是 cui_fs_list（本机磁盘；浏览器构建中
 * 没有），因此对话框可以显示任意树结构：zip、远程存储。
 *
 *     static bool open; static char path[512];
 *     if (cui_button(ui, "Open...")) open = true;
 *     if (cui_file_picker(ui, "open", &open, path, sizeof path, .filter = "*.png;*.jpg")) load(path);
 */
typedef struct cui_file_entry {
    const char *name;
    bool dir;
    uint64_t size;             /* 字节 */
    int64_t modified;          /* 自 1970 年起的秒数（UTC）；0 表示未知 */
} cui_file_entry;
/* 把文件夹列出到 out（名称复制到 names 中）。返回条目
 * 数量，无法读取文件夹时返回 -1。未设置 hidden 时，以点开头的名称
 * （以及 Windows 上的隐藏文件）会被略去。 */
typedef int (*cui_file_list_fn)(void *user, const char *path, cui_file_entry *out, int cap, char *names, size_t names_cap, bool hidden);
CUI_API int cui_fs_list(void *user, const char *path, cui_file_entry *out, int cap, char *names, size_t names_cap, bool hidden);

typedef struct cui_file_browser_opts {
    int _;
    cui_size width, height;    /* 默认填充，宽 380 */
    const char *filter;        /* 文件必须匹配的模式，例如 "*.png;*.jpg"；文件夹始终显示 */
    bool folders_only;         /* 只列出文件夹，不列出文件 */
    bool hidden;               /* 显示隐藏文件 */
    bool no_places;            /* 位置侧栏 */
    const char *const *places; /* 可滚动侧栏的完整路径，每项以其最后一部分显示 */
    int place_count;           /* `places` 中的条目数；places 为 NULL 时：主目录、桌面、文档、下载以及本机驱动器/挂载点 */
    cui_file_list_fn list;     /* 列出文件夹的函数；设置它即可浏览本机磁盘之外的内容 */
    void *list_user;           /* 作为第一个参数传给 `list`；`list` 默认为 cui_fs_list，即本机磁盘 */
    int max_entries;           /* 默认 20,000 */
} cui_file_browser_opts;
typedef struct cui_file_browser_result {
    const char *picked;        /* 被双击或按 Enter 的文件，完整路径；仅本帧有效 */
    const char *selected;      /* 选中条目的完整路径，或 NULL；仅本帧有效 */
    bool navigated;            /* *path 中的文件夹已变化 */
    bool error;                /* 文件夹无法读取 */
} cui_file_browser_result;
/* path：所显示的文件夹，由你持有；浏览时浏览器会写入它。 */
CUI_API cui_file_browser_result cui_file_browser_ex(cui_ctx *ui, const char *id, char *path, size_t path_cap, const cui_file_browser_opts *opts);

typedef struct cui_file_picker_opts {
    int _;
    const char *title;         /* 默认 "Open"、"Save" 或 "Choose a folder" */
    bool save;                 /* 一个名称字段和 Save 按钮 */
    bool folders;              /* 选择文件夹 */
    const char *start;         /* 起始文件夹，默认为当前目录 */
    const char *name;          /* 保存时：初始名称 */
    const char *filter;        /* 例如 "*.png;*.jpg" */
    const char *filter_label;  /* 例如 "Images" */
    cui_file_list_fn list;     /* 列出文件夹的函数（未设置时为本机磁盘）；默认 `cui_fs_list` */
    void *list_user;           /* 作为第一个参数传给 `list` */
} cui_file_picker_opts;
/* 对话框被确认时返回一次 true，所选路径在 out 中；
 * 随后 *open 变为 false，点击 Cancel 或按 Esc 时同样如此。 */
CUI_API bool cui_file_picker_ex(cui_ctx *ui, const char *id, bool *open, char *out, size_t out_cap, const cui_file_picker_opts *opts);

#define cui_tree_table_begin(ui, id, cols, ncols, nodes, n, ...) cui_tree_table_begin_ex((ui), (id), (cols), (ncols), (nodes), (n), CUI__OPTS(cui_tree_table_opts, __VA_ARGS__))
#define cui_path_bar(ui, id, segs, n, ...) cui_path_bar_ex((ui), (id), (segs), (n), CUI__OPTS(cui_path_bar_opts, __VA_ARGS__))
#define cui_file_browser(ui, id, path, cap, ...) cui_file_browser_ex((ui), (id), (path), (cap), CUI__OPTS(cui_file_browser_opts, __VA_ARGS__))
#define cui_terminal(ui, id, t, ...) cui_terminal_ex((ui), (id), (t), CUI__OPTS(cui_terminal_opts, __VA_ARGS__))
#define cui_file_picker(ui, id, open, out, cap, ...) cui_file_picker_ex((ui), (id), (open), (out), (cap), CUI__OPTS(cui_file_picker_opts, __VA_ARGS__))

/* ------------------------------------------------------------------------ */
/* 代码 */
/* ------------------------------------------------------------------------ */

/* 带语法高亮的代码块（lang："c"、"cpp"、"js"、"ts"、"python"、"rust"、"go"、
 * "json"、"shell"、"sql"，或 "text" 表示无高亮）、行号、标题栏和复制按钮。过长
 * 的行可横向滚动。 */
typedef struct cui_code_opts {
    int _;
    const char *lang;          /* "c"、"cpp"、"js"、"ts"、"python"、"rust"、"go"、"json"、"shell"、"sql" 或 "text"（无颜色）；显示在标题栏中 */
    const char *title;         /* 例如文件名 */
    bool line_numbers;         /* 左侧一列行号 */
    int highlight_from, highlight_to;   /* 要强调的行范围，从 1 开始 */
    float max_height;          /* 滚动超过此值，默认无限制 */
    float size;                /* 字号，默认 13 */
    bool no_header;            /* 不显示标题栏，即使设置了 lang */
} cui_code_opts;
CUI_API void cui_code_block_ex(cui_ctx *ui, const char *id, const char *code, const cui_code_opts *opts);

/* JSON 查看器：带类型着色和条目计数的可折叠树。
 * 文本不是合法 JSON 时返回 false（并显示错误）。 */
typedef struct cui_json_opts {
    int _;
    int expand_depth;          /* 初始展开的树的层数，默认 2 */
    float max_height;          /* 点；更高的内容会滚动。0 表示全部显示 */
} cui_json_opts;
CUI_API bool cui_json_view_ex(cui_ctx *ui, const char *id, const char *json, const cui_json_opts *opts);

/* ---- Markdown 视图 ---- */

/* Markdown 视图：把你的 markdown 文本（UTF-8）渲染为原生内容，每帧
 * 渲染，不保留副本：
 *
 *     static char notes[4096] = "## Release 2.4\n- [ ] Tag the release\n";
 *     cui_markdown_result r = cui_markdown(ui, "notes", notes);
 *     if (r.link) show_status(r.link);              (never opened for you)
 *     cui_markdown_apply_task(notes, &r);           (a checkbox was clicked)
 *
 * 支持：ATX 标题（# 到 ######）与 setext 标题（行下的 === 和 ---）、段落（单个
 * 换行是软换行；两个行尾空格、行尾反斜杠或 <br> 才换行）、**粗体**、*斜体*（以
 * 及 _ 形式）、~~删除线~~、`行内代码`、[链接](url) 和![图片](url)（显示为指向图
 * 片的链接）、<https://自动链接>、裸
 * https:// 和 www. 链接、反斜杠转义、&amp; &lt; &gt; &quot; &#39;
 * &nbsp;、无序列表（- * +）和有序列表（1. 或 1)），按缩进嵌套，
 * 任务项（- [ ] 和 - [x]）、块引用、围栏代码块（``` 或 ~~~
 * 带语言标记时由 cui_code_block 及其高亮器绘制）、缩进
 * 代码、分隔线（--- *** ___）以及带对齐行的管道表格
 * （用 cui_table 绘制，比其列更窄时横向滚动）。
 * 其余内容（HTML、引用式链接、脚注、数学公式）按纯文本
 * 显示。容器的嵌套深度最多 12 层；更深的内容按文本显示。
 *
 * 设置 .streaming 后（文本仍在到达，例如 AI 回复中），末尾未闭合的
 * **、*、~~、`、[link] 或 (url) 会按已闭合渲染，可能还会继续增长的标记
 * 会被暂缓，未完成的表格行或标题下划线会等待其所在行，
 * 因此追加文本不会在样式之间闪烁。未闭合的代码围栏始终延续到末尾。
 *
 * 链接使用强调色并带下划线，悬停时下划线加深，以提示气泡显示其
 * URL，可通过 Tab 聚焦并用 Enter 激活。文本不可
 * 选中（CUI 文本尚不支持选择）；代码块有复制按钮。
 * 解析只从帧内存池分配（每行约 16 字节，每个行内标记
 * 几十字节），因此长回复每帧都会重新解析。 */
typedef struct cui_markdown_opts {
    int _;
    cui_size width;            /* 默认填充 */
    bool fit_content;          /* 按内容所需宽度，最多到可用空间（聊天气泡） */
    int length;                /* 要显示的文本字节数，默认 strlen（此时文本不必以 NUL 结尾） */
    float size;                /* 正文字号，默认 theme text_body */
    cui_color color;           /* 正文文本颜色，默认前景色；链接也采用该颜色，并带下划线 */
    bool streaming;            /* 文本仍在到达 */
    bool compact;              /* 更小的标题和更紧的间距，用于聊天气泡 */
} cui_markdown_opts;
typedef struct cui_markdown_result {
    const char *link;          /* 本帧被点击（或用 Enter 激活）的链接的 URL，或 NULL；帧内存 */
    const char *hovered_link;  /* 指针下链接的 URL，或 NULL；帧内存 */
    int task_offset;           /* 有任务框被切换：其方括号之间字符在 text 中的字节偏移，否则为 -1 */
    int task_line;             /* 该项在 text 中的行号，从 1 开始；无则为 0 */
    bool task_checked;         /* 任务框被切换到的状态 */
    float height;              /* 最近一次布局中视图的高度 */
} cui_markdown_result;
CUI_API cui_markdown_result cui_markdown_ex(cui_ctx *ui, const char *id, const char *text, const cui_markdown_opts *opts);
/* 把报告的任务切换写入 text（方括号之间写入 'x' 或 ' '）。
 * 没有任何切换，或 text 在该处已无任务框时返回 false。 */
CUI_API bool cui_markdown_apply_task(char *text, const cui_markdown_result *result);
#ifndef __cplusplus
#define cui_markdown(ui, id, text, ...) cui_markdown_ex((ui), (id), (text), CUI__OPTS(cui_markdown_opts, __VA_ARGS__))
#endif

/* ---- 代码编辑器 ---- */

/* 代码编辑器：可编辑代码，带代码块的高亮、行号栏和等宽网格，
 * 适用于着色器编辑器、脚本控制台和配置文件。文本归你所有：一个以 NUL 结尾的
 * 缓冲区及其容量，就地编辑。
 *
 *     static char src[64 * 1024] = "void main() {\n}\n";
 *     cui_code_editor_result r = cui_code_editor(ui, "shader", src, sizeof src,
 *                                                .lang = "c", .height = 360);
 *     if (r.changed) recompile(src);
 *     cui_textf(ui, "Ln %d, Col %d", r.line, r.column);
 *
 * 设置 .lang = "text" 时保留缩进但不做语法着色；制表符前进到下一个 tab_size 列
 * 停靠点。行永不折行；长行横向滚动，行号栏保持不动。只对视图内的行做分词和绘制，
 * 因此数万行的文件依然流畅。放不进容量的编辑会被整体拒绝（r.refused）。聚焦时的
 * 按键：方向键、Ctrl+方向键按词移动、Home（先到首个字符，再到第 0 列）、End、
 * Page Up/Down、Ctrl+Home/End；Shift 扩展选择；Ctrl+A；Ctrl+C/X/V（无选择时复制
 * 整行）；Ctrl+Z、Ctrl+Shift+Z 或 Ctrl+Y；Tab 和 Shift+Tab 对选中的行增加和减少
 * 缩进；Enter 保持缩进（在左括号之后，或 Python 的冒号之后，再深一级）；Ctrl+F
 * 查找，Ctrl+G 跳转到行；Esc 关闭查找栏，否则清除选择，否则让下一个Tab 移动焦点。
 * 双击选中一个词，三击或点击行号栏选中一行。只读模式保留选择、复制和查找。 */
/* 高亮的字节范围：颜色 0 是强调色，1 到 6 是系列色 */
typedef struct cui_text_mark { int start, end; int color; } cui_text_mark;
typedef struct cui_code_editor_opts {
    int _;
    const char *lang;          /* 同 cui_code_block："c"、"cpp"、"js"、"ts"、"python"、"rust"、"go"、"json"、"shell"、"sql"；"text" 表示无高亮 */
    cui_size width;            /* 默认填充 */
    float height;              /* 默认 320；负值表示填满空间 */
    float size;                /* 字号，默认 13 */
    int tab_size;              /* 每级缩进的列数，默认 4 */
    bool use_tabs;             /* 用制表符而非空格缩进 */
    bool read_only;
    bool no_line_numbers;      /* 隐藏行号栏 */
    bool autofocus;
    const char *placeholder;   /* 文本为空时显示 */
    const cui_text_mark *marks;   /* 要高亮的范围（搜索结果、正则匹配），按起点排序 */
    int mark_count;            /* `marks` 的数量 */
} cui_code_editor_opts;
typedef struct cui_code_editor_result {
    bool changed;              /* 本帧文本发生了变化 */
    bool refused;              /* 某次编辑放不进容量，已被丢弃 */
    bool focused;              /* 编辑器或其查找栏拥有键盘 */
    int cursor, anchor;        /* 插入点与选择区的另一端，字节偏移 */
    int line, column;          /* 插入点所在行，从 1 开始；列按制表符的停靠位计算 */
    int line_count, length;    /* 行数，以及文本的字节数 */
    int bracket, bracket_match;   /* 插入点旁的括号及其配对括号的字节偏移，或 -1 */
    int find_matches, find_index; /* 查找栏打开时：匹配数量，以及当前选中项（从 1 开始，0 表示无） */
} cui_code_editor_result;
CUI_API cui_code_editor_result cui_code_editor_ex(cui_ctx *ui, const char *id, char *buf, size_t cap, const cui_code_editor_opts *opts);
/* 在编辑器的下一帧：把插入点放到某行某列（从 1 开始），
 * 聚焦编辑器并滚动到该处。在同一 id 作用域内调用。 */
CUI_API void cui_code_editor_goto(cui_ctx *ui, const char *id, int line, int column);
/* 在下一帧：选中 anchor..cursor 之间的字节，聚焦并滚动到该处。 */
CUI_API void cui_code_editor_select(cui_ctx *ui, const char *id, int anchor, int cursor);
/* 以 query 打开查找栏并选中下一个匹配（NULL 表示关闭）。 */
CUI_API void cui_code_editor_find(cui_ctx *ui, const char *id, const char *query);
#ifndef __cplusplus
#define cui_code_editor(ui, id, buf, cap, ...) cui_code_editor_ex((ui), (id), (buf), (cap), CUI__OPTS(cui_code_editor_opts, __VA_ARGS__))
#endif
/* ---- 差异查看器 ---- */

/* 差异查看器：逐行比较文本的两个版本，并排或
 * 内联显示，并标记改动行内部的词级改动。文本归你所有
 * （UTF-8，在调用期间读取）；视图保留一份副本，仅在其中一个
 * 发生变化时重新比对，因此每帧调用开销很低。
 *
 *     static cui_diff_mode mode = CUI_DIFF_SPLIT;
 *     static int change = 0;                       (the selected change, -1 none)
 *     cui_diff_result r = cui_diff_view(ui, "diff", before, after, .mode = mode, .current = &change,
 *                                       .language = "c", .old_title = "parser.c (main)", .new_title = "parser.c");
 *     if (cui_icon_button(ui, CUI_ICON_ARROW_DOWN, .tooltip = "Next change", .shortcut = "N"))
 *         change = CUI_MIN(change + 1, r.changes - 1);   (or any index: the view scrolls to it)
 *     cui_textf(ui, "+%d -%d", r.added, r.removed);
 *
 * 行差异使用 Myers 算法（最短编辑脚本，线性
 * 内存）。差异极大的长文本会被限制：超过约 1600 万搜索
 * 步后，剩余部分按替换显示，仍是正确的差异，但
 * 不是最短的（r.approximate）。插入和删除在可能时滑动到以
 * 空行结尾，使新增函数的显示效果最佳。成对的
 * 改动行在共同内容足够时会获得词级标记。
 *
 * 并排模式左侧显示旧文本、右侧显示新文本，各行对齐，
 * 新增或删除行的对面以空白填充；窄于
 * split_min_width（560 点）时改为内联显示（r.mode 指明是哪种）。
 * 每侧都有行号和 + 或 - 符号。未改动的片段在每处改动旁保留
 * .context 行（3 行）；更长的片段折叠为一行 "42 unchanged
 * lines"，点击即可展开。长于视图的行可横向滚动，
 * 两侧同步滚动；每行只绘制前 1024 字节。
 *
 * 视图聚焦时：N 或 Alt+Down 跳到下一处改动，P 或 Alt+Up 跳到
 * 上一处，方向键和 Page Up/Down 滚动，E 展开所有折叠，
 * Shift+E 再次折叠，Esc 清除选中的改动。点击某处
 * 改动即选中它。只构建可见的行。 */
typedef enum cui_diff_mode { CUI_DIFF_SPLIT = 0, CUI_DIFF_INLINE = 1 } cui_diff_mode;
typedef struct cui_diff_opts {
    int _;
    cui_diff_mode mode;
    const char *language;       /* 语法着色，同 cui_code_block："c"、"js"、"python"、…… */
    const char *old_title, *new_title;   /* 两侧上方的标题栏，例如文件名，并带 +/- 汇总 */
    int *current;               /* 选中的改动，可读可写（可为 NULL）；设置它会滚动到某处改动 */
    int context;                /* 每处改动旁保留的未改动行数，默认 3 */
    bool no_fold;               /* 显示所有未改动的行 */
    bool ignore_eol;            /* "\r\n" 等同于 "\n"，末尾缺少换行不计入差异 */
    float split_min_width;      /* 低于此宽度时并排模式改为内联显示，默认 560 */
    cui_size width;             /* 默认填充 */
    float height;               /* 默认：按行数，最多 420；负值表示填满空间 */
    float size;                 /* 字号，默认 12 */
} cui_diff_opts;
typedef struct cui_diff_result {
    int added, removed;         /* 行 */
    int changes;                /* 改动块（不含上下文的变化段） */
    int current;                /* 选中的改动，-1 表示无 */
    bool current_changed;       /* 本帧由按键、点击或 .current 触发 */
    cui_diff_mode mode;         /* 当前显示方式：并排放不下时为内联 */
    int folds, hidden;          /* 显示的折叠行，以及它们隐藏的未改动行 */
    bool recomputed;            /* 本帧有文本发生变化并完成了比对 */
    bool approximate;           /* 搜索达到上限：结果正确，但可能不是最短的 */
} cui_diff_result;
CUI_API cui_diff_result cui_diff_view_ex(cui_ctx *ui, const char *id, const char *old_text, const char *new_text, const cui_diff_opts *opts);
#define cui_diff_view(ui, id, old_text, new_text, ...) cui_diff_view_ex((ui), (id), (old_text), (new_text), CUI__OPTS(cui_diff_opts, __VA_ARGS__))

/* 折叠后视图所显示的行，例如用于在某行旁放置评论按钮。
 * 复制行 [first, first + cap) 并返回行数（视图首帧之前为 0）。
 * 在与视图相同的 id 作用域内调用。 */
typedef enum cui_diff_row_kind {
    CUI_DIFF_ROW_SAME = 0, CUI_DIFF_ROW_REMOVED, CUI_DIFF_ROW_ADDED,
    CUI_DIFF_ROW_CHANGED,       /* 并排模式：被删除的行与其替代它的新增行相邻 */
    CUI_DIFF_ROW_FOLD           /* 隐藏的未改动行，从 old_line / new_line 开始 */
} cui_diff_row_kind;
typedef struct cui_diff_row {
    cui_diff_row_kind kind;
    int old_line, new_line;     /* 从 0 开始，-1 表示无 */
    int change;                 /* 它所属的改动，或 -1 */
    int hidden;                 /* 折叠行：隐藏的行数 */
} cui_diff_row;
CUI_API int cui_diff_view_rows(cui_ctx *ui, const char *id, cui_diff_row *rows, int first, int cap);

/* 不创建视图的同一套差异计算。旧行 [old_start, old_start + old_count)
 * 变为新行 [new_start, new_start + new_count)，均从 0 开始；纯
 * 插入的 old_count 为 0，插入到旧行 old_start 之前。最多写入
 * cap 个改动块，并返回其数量（内存不足时返回 -1）。行以
 * "\n" 结尾；其前的 "\r" 属于行尾。使用 malloc 分配。 */
typedef struct cui_diff_hunk { int old_start, old_count, new_start, new_count; } cui_diff_hunk;
typedef struct cui_diff_stats {
    int added, removed, hunks;
    int old_lines, new_lines;
    bool approximate;
} cui_diff_stats;
enum { CUI_DIFF_IGNORE_EOL = 1 };   /* 标志 */
CUI_API int cui_diff_compute(const char *old_text, size_t old_len, const char *new_text, size_t new_len, unsigned flags,
                             cui_diff_hunk *hunks, int cap, cui_diff_stats *stats);
/* 同一行两个版本之间的词级标记，以字节范围表示（长度为 -1
 * 表示读到终止符）。两行共同内容太少、标记无助于理解，
 * 或某行过长（超过 2000 字节）时返回 false。 */
typedef struct cui_diff_range { int start, length; } cui_diff_range;
CUI_API bool cui_diff_words(const char *old_line, int old_len, const char *new_line, int new_len,
                            cui_diff_range *old_ranges, int *old_count, cui_diff_range *new_ranges, int *new_count, int cap);

/* ------------------------------------------------------------------------ */
/* 会话 */
/* ------------------------------------------------------------------------ */

/* 聊天消息气泡。同一人的连续消息设置 grouped 后会
 * 紧密堆叠，并且只显示一次头像。 */
typedef struct cui_chat_opts {
    int _;
    bool mine;                 /* 右对齐，强调色气泡 */
    const char *author;        /* 名称显示在一组消息的第一个气泡上方 */
    const char *time;          /* 显示在作者名称之后；自己的消息则显示在 `status` 之后 */
    const char *status;        /* 在自己的最后一条消息下方，例如 "Read" */
    bool grouped;              /* 接续上一条消息 */
    bool last_in_group;        /* 显示头像（他人消息）和状态（自己的消息） */
    cui_texture avatar;        /* 用图片作为发送者头像，替代首字母（他人的消息） */
    bool no_avatar;            /* 不画头像、不占头像列：单一角色场景直接显示气泡 */
    bool markdown;             /* 用 cui_markdown 渲染文本（紧凑，宽度按需） */
    cui_markdown_result *markdown_result;   /* 可选：markdown 报告的链接和任务切换 */
} cui_chat_opts;
CUI_API void cui_chat_message_ex(cui_ctx *ui, const char *text, const cui_chat_opts *opts);
CUI_API void cui_chat_divider(cui_ctx *ui, const char *label);       /* "Today" */
CUI_API void cui_typing_indicator(cui_ctx *ui, const char *name);    /* 跳动的圆点，在减弱动效下仍然显示 */

/* 带回复的评论。depth 使回复在连接线下方缩进。
 * 返回被点击项对应的 CUI_COMMENT_LIKE 或 CUI_COMMENT_REPLY 标志；
 * *liked 和 *likes 会替你更新。 */
enum { CUI_COMMENT_LIKE = 1, CUI_COMMENT_REPLY = 2 };
typedef struct cui_comment_opts {
    int _;
    const char *time;          /* 作者名称之后的弱化文本，例如 "2h ago" */
    int depth;                 /* 顶层评论为 0；每增加一级，回复在连接线下方缩进 44 点 */
    int *likes;                /* 点赞数，显示在心形旁；随 `*liked` 变化。可为 `NULL` */
    bool *liked;               /* 你是否已点赞：为心形着色，并在点击时翻转。`NULL`：只报告点击 */
    bool edited;               /* 在时间之后追加 "edited" */
    const char *badge;         /* 作者名称之后的小徽标，例如 "Author" */
} cui_comment_opts;
CUI_API int cui_comment_ex(cui_ctx *ui, const char *id, const char *author, const char *text, const cui_comment_opts *opts);

/* 在线状态：当前在场的人。重叠的头像各带一圈彩色圆环，
 * 悬停时展开并显示名称。 */
typedef struct cui_presence_user {
    const char *name;          /* 显示在提示气泡中，无头像时作为首字母显示 */
    cui_color color;
    cui_texture avatar;        /* 用来替代首字母显示的图片 */
    bool idle;                 /* 离开：头像变暗，圆环转为灰色，提示气泡加上 "(away)" */
} cui_presence_user;
CUI_API void cui_presence(cui_ctx *ui, const char *id, const cui_presence_user *users, int count, int max_visible, float size);

/* ------------------------------------------------------------------------ */
/* 媒体 */
/* ------------------------------------------------------------------------ */

/* 轮播：可滑动、拖动、滚动或用箭头和圆点翻页的幻灯片。
 * 在 begin 和 end 之间构建每一张幻灯片：
 *     cui_carousel(ui, "tour", 4, &index, .height = 220) {
 *         for (int k = 0; k < 4; k++) cui_carousel_slide(ui) { ... }
 *     }
 */
typedef struct cui_carousel_opts {
    int _;
    float height;
    float auto_advance;        /* 每张幻灯片停留多少秒后切到下一张，悬停时暂停；0 表示关闭 */
    float gap;
    bool no_arrows;            /* 隐藏悬停时显示的上一张和下一张箭头 */
    bool no_dots;              /* 隐藏幻灯片下方的页码圆点行 */
    bool loop;                 /* 越过最后一张后回到第一张，从第一张向前则回到最后一张 */
} cui_carousel_opts;
CUI_API bool cui_carousel_begin(cui_ctx *ui, const char *id, int count, int *index, const cui_carousel_opts *opts);
CUI_API void cui_carousel_slide_begin(cui_ctx *ui);
CUI_API void cui_carousel_slide_end(cui_ctx *ui);
CUI_API void cui_carousel_end(cui_ctx *ui);

/* 前后对比：拖动分隔线比较两张图片。*pos 取值 0..1。 */
typedef struct cui_compare_opts {
    int _;
    cui_size width;
    float height;
    const char *before_label;   /* 左上角的说明文字，默认 "Before" */
    const char *after_label;    /* 右上角的说明文字，默认 "After" */
    float aspect;               /* 图片的宽 / 高：它们被裁剪填满，永不拉伸 */
} cui_compare_opts;
CUI_API bool cui_image_compare_ex(cui_ctx *ui, const char *id, cui_texture before, cui_texture after, float *pos, const cui_compare_opts *opts);

/* 卡片堆叠：一叠卡片，顶部的卡片可向左或向右甩出。
 * 构建 `count` 张卡片；卡片 0 在最上面。end 在顶部卡片离开的那一帧
 * 返回 -1 或 1（向左或向右），否则返回 0。 */
typedef struct cui_card_stack_opts {
    int _;
    cui_size width;
    float height;
    int visible;               /* 同时显示的卡片数，默认 3 */
} cui_card_stack_opts;
CUI_API void cui_card_stack_begin(cui_ctx *ui, const char *id, int count, const cui_card_stack_opts *opts);
CUI_API void cui_card_stack_item_begin(cui_ctx *ui, int depth);
CUI_API void cui_card_stack_item_end(cui_ctx *ui);
CUI_API int cui_card_stack_end(cui_ctx *ui);

/* 里程表：数字逐位滚动到新的值。 */
typedef struct cui_counter_opts {
    int _;
    const char *format;
    float size;
    cui_font font;             /* 默认 `CUI_FONT_DISPLAY` */
    cui_color color;
    bool group_thousands;      /* 千位之间加逗号：48210 显示为 48,210 */
} cui_counter_opts;
CUI_API void cui_counter_ex(cui_ctx *ui, const char *id, double value, const cui_counter_opts *opts);

/* 滚动条：持续滚动的条目，悬停时暂停。 */
typedef struct cui_ticker_item {
    const char *label;
    const char *value;         /* 标签之后的文本，中等字重，例如价格；可为 `NULL` */
    float delta;               /* 百分比变化，以绿色或红色的趋势箭头显示；0 表示隐藏 */
    bool lower_is_better;      /* `delta` 下降是好消息：显示为绿色，上升显示为红色 */
} cui_ticker_item;   /* 下降为好：显示为绿色 */
typedef struct cui_ticker_opts {
    int _;
    float speed;               /* 每秒点数，默认 40 */
    float height;
} cui_ticker_opts;
CUI_API void cui_ticker_ex(cui_ctx *ui, const char *id, const cui_ticker_item *items, int count, const cui_ticker_opts *opts);

/* ------------------------------------------------------------------------ */
/* 更多图表 */
/* ------------------------------------------------------------------------ */
/* 下列每个图表都有悬停提示气泡，首次出现时播放一次动画，跟随主题，
 * 并返回被点击标记的索引，或 -1。颜色默认
 * 使用系列调色板；数字使用 `format`（printf，默认紧凑格式）。 */

/* 热力图：一个 rows x cols 的矩阵（values[row * cols + col]），从
 * 空白表面到强调色分五档，下方有范围以及 Less / More 图例。 */
typedef struct cui_heatmap_opts {
    int _;
    const char *const *row_labels;   /* 每行一个标签，位于网格左侧；`NULL` 表示无 */
    const char *const *col_labels;   /* 每列一个标签，位于网格下方；会重叠的标签被跳过 */
    float cell;                /* 单元格尺寸，默认适应宽度 */
    float min, max;            /* 取值范围，默认为数据本身的范围 */
    cui_color color;           /* 最高档的颜色，默认强调色；各档从空白表面向它混合 */
    const char *format;
    cui_size width;
} cui_heatmap_opts;
CUI_API int cui_heatmap_ex(cui_ctx *ui, const char *id, const float *values, int rows, int cols, const cui_heatmap_opts *opts);

/* 日历热力图：从 start 起每天一格，以周为列，分五个
 * 等级，带月份和星期标签以及 Less / More 图例。 */
typedef struct cui_calendar_heatmap_opts {
    int _;
    float cell;                /* 每天方格的大小（点），默认 11 */
    cui_color color;           /* 最高档的颜色，默认强调色 */
    const char *format;
    const char *unit;
} cui_calendar_heatmap_opts;
CUI_API int cui_calendar_heatmap_ex(cui_ctx *ui, const char *id, cui_date start, const float *values, int days, const cui_calendar_heatmap_opts *opts);

/* 矩形树图：矩形面积与其数值成正比，画在按大小分级的
 * 中性色块上，各带标签、数值和占比。强调色只标记悬停或
 * 选中的色块；条目自身的 `color` 则填充其色块。 */
typedef struct cui_viz_item {
    const char *label;
    float value;               /* 条目的数量：其面积、长度或占比，因图表而异（活动圆环：1 表示一整圈） */
    cui_color color;
} cui_viz_item;
typedef struct cui_treemap_opts {
    int _;
    cui_size width;
    float height;              /* 默认 300 */
    const char *format;        /* 数值格式，例如 "%.0f KB" */
    int *selected;             /* 选中条目或 -1，由你保存；点击选中，再次点击清除。`NULL`：无选择 */
} cui_treemap_opts;
CUI_API int cui_treemap_ex(cui_ctx *ui, const char *id, const cui_viz_item *items, int count, const cui_treemap_opts *opts);

/* 雷达图：共享坐标轴上的系列（series[i].values[axis]），细圆环上
 * 为清晰的浅色填充轮廓。最后一个系列显示其数据点，即最靠近
 * 指针的那个，并附带悬停值的标签片。 */
typedef struct cui_radar_opts {
    int _;
    float size;
    float max;                 /* 外环处的值；0 表示取一个高于最大值的整数 */
    const char *format;
    bool no_legend;
} cui_radar_opts;
CUI_API int cui_radar_chart_ex(cui_ctx *ui, const char *id, const cui_series *series, int count, const char *const *axes, int axis_count,
                               const cui_radar_opts *opts);

/* 漏斗图：各阶段按数值收窄，并显示彼此之间的转化率。 */
typedef struct cui_funnel_opts { int _; cui_size width; float height; const char *format; cui_color color; } cui_funnel_opts;
CUI_API int cui_funnel_ex(cui_ctx *ui, const char *id, const cui_viz_item *stages, int count, const cui_funnel_opts *opts);

/* 桑基图：节点之间的流向；列按从源头开始的链接排布。节点以
 * 你给定的颜色绘制为细条，流向从源色渐变到目标色，悬停某个节点
 * 或流向时，其上下游的整条路径都会高亮。 */
typedef struct cui_sankey_link {
    int from;                  /* 该流向离开的节点索引 */
    int to;                    /* 该流向进入的节点索引 */
    float value;               /* 流向的大小：决定链接的粗细 */
} cui_sankey_link;
typedef struct cui_sankey_opts {
    int _;
    cui_size width;
    float height;
    const char *format;
    float node_width;          /* 节点条的宽度（点），默认 6 */
    const cui_color *node_colors;   /* 每个节点一个，按含义着色；为 `NULL` 或未设置时，结果类节点回退到调色板，源和中间步骤回退到中性灰 */
} cui_sankey_opts;
/* 返回被点击的节点索引、node_count + 被点击的输入链接索引，或 -1。 */
CUI_API int cui_sankey_ex(cui_ctx *ui, const char *id, const char *const *nodes, int node_count, const cui_sankey_link *links, int link_count,
                          const cui_sankey_opts *opts);

/* 华夫图：按占比划分的 10 x 10 方格网格，带图例。 */
typedef struct cui_waffle_opts {
    int _;
    float cell;                /* 方格的大小（点），默认 18 */
    int columns;               /* 每行方格数，最多 60；默认 10 */
    int rows;                  /* 方格行数，最多 60；默认 10 */
    const char *format;
} cui_waffle_opts;
CUI_API int cui_waffle_ex(cui_ctx *ui, const char *id, const cui_viz_item *items, int count, const cui_waffle_opts *opts);

/* 分段条：一根条形被分成若干段，带数值和占比图例。 */
typedef struct cui_split_bar_opts { int _; cui_size width; float height; const char *format; bool no_legend; } cui_split_bar_opts;
CUI_API int cui_split_bar_ex(cui_ctx *ui, const char *id, const cui_viz_item *items, int count, const cui_split_bar_opts *opts);

/* 条形列表：按排名排列的水平条。行以标签为键，因此数值变化时，
 * 条形会增长，行会滑动到新的名次。 */
typedef struct cui_bar_list_opts {
    int _;
    cui_size width;
    const char *format;
    int max_rows;              /* 只显示从顶部起的这么多行；0 表示全部显示 */
    bool keep_order;           /* 保持给定顺序，而不是按数值从大到小排序 */
    cui_color color;
} cui_bar_list_opts;
CUI_API int cui_bar_list_ex(cui_ctx *ui, const char *id, const cui_viz_item *items, int count, const cui_bar_list_opts *opts);

/* 活动圆环：同心的进度圆环；超过 1 的数值继续绕圈。 */
typedef struct cui_rings_opts {
    int _;
    float size;
    float thickness;           /* 每个圆环的宽度（点）；0 表示使用 `size` 的十分之一，最少 8 */
    const char *center;        /* 圆环中央的大号文本，例如总计 */
    const char *caption;       /* `center` 下方的小号弱化文本；仅在设置 `center` 时显示 */
    bool legend;               /* 圆环旁的名称和占比 */
} cui_rings_opts;
CUI_API int cui_activity_rings_ex(cui_ctx *ui, const char *id, const cui_viz_item *rings, int count, const cui_rings_opts *opts);

/* 散点（或气泡）图：每个系列一组点，尺寸可选。 */
typedef struct cui_scatter_series {
    const char *name;          /* 显示在图例中，图例在两个及以上系列时出现 */
    const cui_vec2 *points;    /* 数据点，x 和 y 以数据单位表示 */
    const float *sizes;        /* 可选，每个点一个：构成气泡图，每个气泡相对最大值确定大小 */
    int count;                 /* `points`（以及 `sizes`）的数量 */
    cui_color color;
} cui_scatter_series;
typedef struct cui_scatter_opts {
    int _;
    cui_size width;
    float height;
    const char *x_label;       /* x 轴下方的标题；也用于在提示气泡中标注 x 值 */
    const char *y_label;       /* y 轴上方的标题；也用于在提示气泡中标注 y 值 */
    const char *x_format;      /* x 轴标签和提示气泡的 printf 格式 */
    const char *y_format;      /* y 轴标签和提示气泡的 printf 格式 */
    bool no_legend;
} cui_scatter_opts;
CUI_API int cui_scatter_chart_ex(cui_ctx *ui, const char *id, const cui_scatter_series *series, int count, const cui_scatter_opts *opts);

/* 径向仪表：把一个数值以大字显示在弧上，用于仪表盘（负载、速度、
 * 温度、对照目标的得分）。三种样式：
 *   CUI_GAUGE_SEGMENTS  一圈短线段，按各档色调点亮到数值处，
 *                       当前档的名称作为标签片显示在标签下方
 *   CUI_GAUGE_ARC       一条轨道和一条圆头端点、两端标出最小值和最大值的数值弧，
 *                       并在 `target` 处有标记
 *   CUI_GAUGE_RING      从顶部开始的细全圆环，下方显示 `detail`
 * 给出 `bands` 时 CUI_GAUGE_AUTO（默认）选择分段样式，否则选择弧
 * 样式。弧以弹簧动画填充到新数值。
 *
 *     static const cui_gauge_band bands[] = { { 60, CUI_TONE_SUCCESS }, { 85, CUI_TONE_WARNING, "Elevated" }, { 100, CUI_TONE_DANGER, "High" } };
 *     cui_radial_gauge(ui, "cpu", load, 0, 100, .unit = "%", .label = "CPU load", .bands = bands, .band_count = 3);
 *     cui_radial_gauge(ui, "disk", 38, 0, 100, .unit = "%", .label = "Disk", .style = CUI_GAUGE_RING, .detail = "190 of 500 GB");
 */
typedef struct cui_gauge_band {
    float to;                  /* 该档从上一档（或最小值）一直到此处 */
    cui_tone tone;             /* 其颜色 */
    const char *name;          /* 数值处于该档时显示为标签片（分段样式）；`NULL` 表示无 */
} cui_gauge_band;
typedef enum cui_gauge_style {
    CUI_GAUGE_AUTO = 0,        /* 有 `bands` 时用分段，否则用弧 */
    CUI_GAUGE_ARC,             /* 一条轨道和圆头端点、两端标出最小值和最大值的数值弧 */
    CUI_GAUGE_SEGMENTS,        /* 点亮到数值处的短线段，使用各档颜色 */
    CUI_GAUGE_RING             /* 从顶部开始的细全圆环 */
} cui_gauge_style;
typedef struct cui_radial_gauge_opts {
    int _;
    const char *label;         /* 位于数值下方 */
    const char *format;        /* 数值、两端和目标的格式，默认整数，较大的数缩写（1.8k） */
    const char *unit;          /* 位于数值之后，更小且弱化 */
    float size;                /* 宽度，默认 200；高度随扫过角度而定 */
    float sweep;               /* 弧的度数，默认 270（90 到 300）；圆环始终为一整圈 */
    const cui_gauge_band *bands;   /* 弧上着色的区段，每段从上一段延伸到自己的 `to`；最多 16 段 */
    int band_count;            /* `bands` 的数量 */
    int ticks;                 /* -1 隐藏弧两端的最小值和最大值标签 */
    float target;              /* 设置 show_target 时，弧上的标记 */
    bool show_target;          /* 在 `target` 处绘制标记，并用其数值标注（弧样式） */
    bool no_needle;            /* 为兼容旧代码保留；没有任何样式使用指针 */
    cui_gauge_style style;     /* CUI_GAUGE_AUTO 在有 `bands` 时选择分段，否则选择弧 */
    const char *detail;        /* 仪表下方的一行弱化文本，例如 "190 of 500 GB"；`NULL` 表示无 */
    cui_color color;           /* 数值的颜色；未设置时：数值所在档的颜色，否则为强调色（圆环：第一个系列色） */
} cui_radial_gauge_opts;
CUI_API void cui_radial_gauge_ex(cui_ctx *ui, const char *id, float value, float min, float max, const cui_radial_gauge_opts *opts);

/* K 线图：每个周期的开盘、最高、最低和收盘价，下方带成交量，
 * 用于价格。滚轮以指针为中心缩放，拖动（或 Shift+滚轮）
 * 平移，十字准线显示每根蜡烛的数值，价格轴适应
 * 视图内的蜡烛。缩放到每根蜡烛只有几个点时，蜡烛按
 * 像素列合并，因此很长的历史依然流畅。视图显示最新
 * 蜡烛时，会随新数据追加而跟随。图表聚焦时，Left 和 Right 移动
 * 十字准线（Shift：一次十根），Home 和 End 跳到两端，
 * + 和 - 缩放，0 适配全部内容。
 *
 *     cui_candlestick(ui, "btc", candles, count, .labels = dates, .overlays = &sma, .overlay_count = 1);
 */
typedef struct cui_candle {
    float open;                /* 周期开始时的价格 */
    float high;                /* 周期内的最高价 */
    float low;                 /* 周期内的最低价 */
    float close;               /* 周期结束时的价格 */
    float volume;              /* 周期内的成交量，绘制为蜡烛下方的柱；0 表示无 */
} cui_candle;
typedef struct cui_candlestick_opts {
    int _;
    cui_size width;
    float height;              /* 默认 320 */
    const char *const *labels; /* 每根蜡烛一个（日期或时间）：用于时间轴和提示气泡 */
    const char *format;        /* 价格格式，默认 "%.2f" */
    const cui_series *overlays;   /* 叠加在蜡烛上以折线绘制的系列；最多 4 个 */
    int overlay_count;         /* `overlays` 中的条目数：每条线每根蜡烛一个值，例如移动平均线 */
    bool no_volume;            /* 任一蜡烛有成交量时显示成交量柱 */
    bool ohlc;                 /* 用 OHLC 柱代替蜡烛实体 */
    cui_color up, down;        /* 默认使用成功色和危险色 */
} cui_candlestick_opts;
/* 返回十字准线（指针或按键）下的蜡烛，或 -1。 */
CUI_API int cui_candlestick_ex(cui_ctx *ui, const char *id, const cui_candle *candles, int count, const cui_candlestick_opts *opts);

/* ------------------------------------------------------------------------ */
/* 动效与文字效果 */
/* ------------------------------------------------------------------------ */
/* 以上全部遵循减弱动效：直接显示最终状态。 */

typedef struct cui_text_fx_opts {
    int _;
    cui_font font;             /* 默认 `CUI_FONT_BODY` (0) */
    float size;
    cui_color color;
    cui_size width;
    bool nowrap;               /* 保持文本在一行内，不折行 */
    float speed;               /* shimmer：每秒扫过次数；typewriter：每秒字符数 */
    float delay;               /* 开始前的秒数 */
    bool caret;                /* typewriter：输入时显示闪烁光标 */
} cui_text_fx_opts;
/* 带一道扫过高亮光的文本，用于 "Thinking..." 之类状态。 */
CUI_API void cui_shimmer_text_ex(cui_ctx *ui, const char *text, const cui_text_fx_opts *opts);
/* 逐字打出文本。文本增长时（流式 token）从原位置继续，
 * 其他变化则从头开始。完成时返回一次 true。 */
CUI_API bool cui_typewriter_ex(cui_ctx *ui, const char *id, const char *text, const cui_text_fx_opts *opts);
/* 文字逐个淡入并上浮到位，首次显示时以及
 * 每次文本变化时都会重播。 */
CUI_API void cui_text_reveal_ex(cui_ctx *ui, const char *id, const char *text, const cui_text_fx_opts *opts);
/* 一次一个词；下一个词滚动到位，宽度随之变化。 */
CUI_API void cui_word_rotate_ex(cui_ctx *ui, const char *id, const char *const *words, int count, float interval, const cui_text_fx_opts *opts);
/* 数字变化时逐位滚动到位：数值上升时向上，下降时
 * 向下，自左而右依次错开；未变的字符保持不动。
 * 传入格式化后的文本（"$64,210"、"1.2k"）；数字为等宽数字。 */
CUI_API void cui_number_roll_ex(cui_ctx *ui, const char *id, const char *text, const cui_text_fx_opts *opts);

/* 以从一种颜色到另一种颜色的渐变绘制文本；animate 使其漂移。 */
typedef struct cui_gradient_text_opts {
    int _;
    cui_font font;             /* 默认 `CUI_FONT_BODY` (0) */
    float size;
    cui_color from;            /* 左边缘的颜色；默认强调色，中性强调色下则为文本色 */
    cui_color to;              /* 右边缘的颜色，默认为 `from` 向 前景色混合 */
    bool animate;              /* 渐变沿文本漂移 */
    cui_size width;
} cui_gradient_text_opts;
CUI_API void cui_gradient_text_ex(cui_ctx *ui, const char *text, const cui_gradient_text_opts *opts);

/* 聚光卡片：一道柔和的光随指针掠过卡片，并照亮
 * 其边框最近的一段。beam 让光绕边框移动。 */
typedef struct cui_spotlight_opts {
    int _;
    cui_size width, height;
    float pad, gap;
    cui_color color;
    bool beam;                 /* 一道光始终绕卡片边缘移动 */
} cui_spotlight_opts;
CUI_API void cui_spotlight_begin(cui_ctx *ui, const char *id, const cui_spotlight_opts *opts);
CUI_API void cui_spotlight_end(cui_ctx *ui);

typedef enum cui_loader_style { CUI_LOADER_DOTS = 0, CUI_LOADER_BARS, CUI_LOADER_PULSE, CUI_LOADER_ORBIT, CUI_LOADER_GRID } cui_loader_style;
typedef struct cui_loader_opts { int _; cui_loader_style style; float size; cui_color color; } cui_loader_opts;
CUI_API void cui_loader_ex(cui_ctx *ui, const cui_loader_opts *opts);

/* Dock：一排图标，指针经过时放大，带标签，运行中的图标下方
 * 有一个圆点。每个条目被点击时返回 true。 */
typedef struct cui_dock_opts {
    int _;
    float size;
    float magnify;             /* 指针下图标的放大倍数，默认 1.55 */
} cui_dock_opts;
typedef struct cui_dock_item_opts {
    int _;
    cui_color color;
    bool running;              /* 图标下方的小圆点 */
    int badge;                 /* 图标上的计数徽标（超过 99 显示 "99+"）；0 表示无 */
} cui_dock_item_opts;
CUI_API void cui_dock_begin(cui_ctx *ui, const char *id, const cui_dock_opts *opts);
CUI_API bool cui_dock_item_ex(cui_ctx *ui, const char *icon, const char *label, const cui_dock_item_opts *opts);
CUI_API void cui_dock_separator(cui_ctx *ui);
CUI_API void cui_dock_end(cui_ctx *ui);

/* 用于紧凑布局的底部标签栏，选中项上有一个滑动的胶囊。 */
typedef struct cui_tab_bar_item {
    const char *icon;
    const char *label;
    int badge;                 /* 图标上的计数（超过 9 显示 "9+"）；0 表示无 */
} cui_tab_bar_item;
typedef struct cui_tab_bar_opts {
    int _;
    cui_size width;
    bool labels_on_selected_only;   /* 只有选中的标签显示标签文字，其余只显示图标 */
} cui_tab_bar_opts;
CUI_API bool cui_tab_bar_ex(cui_ctx *ui, const char *id, const cui_tab_bar_item *items, int count, int *selected, const cui_tab_bar_opts *opts);

/* 控制卡片：一个大号开关，带图标、标签和一行状态文字。 */
typedef struct cui_tile_opts {
    int _;
    const char *icon;
    const char *detail;        /* 标签下方的状态文字，默认 "On" 或 "Off" */
    cui_color color;
    cui_size width;
    bool wide;                 /* 在较矮的卡片中把图标放在文字旁，而非上方 */
} cui_tile_opts;
CUI_API bool cui_control_tile_ex(cui_ctx *ui, const char *label, bool *on, const cui_tile_opts *opts);

/* 波形：由峰值（0..1）构成的条。设置 progress 时，已播放部分
 * 着色，点击或拖动可定位；定位时返回 true。 */
typedef struct cui_waveform_opts {
    int _;
    cui_size width;
    float height;
    float bar;                 /* 每个条的宽度（点），默认 3 */
    float gap;
    cui_color color;
} cui_waveform_opts;
CUI_API bool cui_waveform_ex(cui_ctx *ui, const char *id, const float *peaks, int count, float *progress, const cui_waveform_opts *opts);

/* 正在播放卡片：封面图、标题、艺人、进度条和播放控制按钮。 */
typedef struct cui_now_playing {
    const char *title;         /* 曲目名称，中等字重 */
    const char *artist;        /* 显示在标题下方 */
    cui_texture art;           /* 封面纹理；0 表示显示一个 `art_color` 色块并带音符图标 */
    cui_color art_color;       /* 封面背后（或替代封面）色块的颜色 */
    float position;            /* 已播放的秒数；用户定位时写入 */
    float duration;            /* 曲目时长，单位秒 */
    bool playing;              /* 显示暂停而非播放；播放按钮会翻转它 */
} cui_now_playing;
typedef struct cui_now_playing_opts {
    int _;
    cui_size width;
    bool compact;              /* 更小的封面和内边距，且没有上一首按钮 */
} cui_now_playing_opts;
/* 用户的操作，来自正在播放卡片和语音留言：CUI_PLAYER_SPEED 是语音留言的倍速标签
 * 片 */
enum { CUI_PLAYER_TOGGLE = 1, CUI_PLAYER_PREV = 2, CUI_PLAYER_NEXT = 4, CUI_PLAYER_SEEK = 8, CUI_PLAYER_SPEED = 16 };
CUI_API int cui_now_playing_ex(cui_ctx *ui, const char *id, cui_now_playing *np, const cui_now_playing_opts *opts);

/* ------------------------------------------------------------------------ */
/* AI 界面 */
/* ------------------------------------------------------------------------ */

/* 推理过程：模型的思考。思考期间标题闪烁并
 * 计时；结束后显示 "Thought for 12s"，正文
 * 折叠。点击标题可展开或收起。在其中放入文本。 */
typedef struct cui_reasoning_opts {
    int _;
    bool thinking;             /* 仍在思考：标题闪烁且正文展开；该项变为 false 时折叠 */
    float seconds;             /* 耗时，用于标题："Thinking for 12s"，之后为 "Thought for 12s" */
    const char *title;         /* 用于替代 "Thinking" 和 "Thought for" 行的标题文本 */
} cui_reasoning_opts;
CUI_API bool cui_reasoning_begin(cui_ctx *ui, const char *id, const cui_reasoning_opts *opts);
CUI_API void cui_reasoning_end(cui_ctx *ui);

/* 工具调用：一行紧凑显示工具、详情及其状态；展开后
 * 显示输入和输出（可解析时按 JSON 显示）。 */
typedef enum cui_task_status { CUI_TASK_PENDING = 0, CUI_TASK_RUNNING, CUI_TASK_DONE, CUI_TASK_FAILED, CUI_TASK_SKIPPED } cui_task_status;
typedef struct cui_tool_call_opts {
    int _;
    cui_task_status status;
    const char *icon;
    const char *detail;        /* 工具名称之后的弱化文本，例如它作用的文件或查询 */
    const char *input;         /* 传给工具的内容；随后该行可展开显示它（可解析时按 JSON 显示） */
    const char *output;        /* 工具返回的内容，展开时显示；状态为失败时标为 "Error" */
    float seconds;             /* 调用耗时，除非处于等待状态，否则显示在行尾；0 表示隐藏 */
} cui_tool_call_opts;
CUI_API void cui_tool_call_ex(cui_ctx *ui, const char *id, const char *name, const cui_tool_call_opts *opts);

/* 代理计划：在一条连接的轨道上显示各步骤及其状态，以及进度。
 * 减弱动效下运行中的图标保持静止，工具调用中亦然。 */
typedef struct cui_plan_step {
    const char *title;         /* 步骤的文本；步骤运行期间闪烁 */
    const char *detail;        /* 标题下方更小的弱化文本行（步骤失败时为红色）；可为 `NULL` */
    cui_task_status status;
} cui_plan_step;
typedef struct cui_agent_plan_opts {
    int _;
    const char *title;         /* 计划标题，默认 "Plan" */
} cui_agent_plan_opts;
CUI_API int cui_agent_plan_ex(cui_ctx *ui, const char *id, const cui_plan_step *steps, int count, const cui_agent_plan_opts *opts);

/* 代理状态标签片：代理此刻正在做什么，以及持续了多久。 */
typedef struct cui_agent_status_opts {
    int _;
    cui_task_status status;
    float seconds;             /* 文本之后显示的已用时间，如 42s 或 1m 05s；0 表示隐藏 */
    const char *icon;
} cui_agent_status_opts;
CUI_API void cui_agent_status_ex(cui_ctx *ui, const char *text, const cui_agent_status_opts *opts);

/* 来源：回答所用文档的卡片，以及悬停时显示卡片的行内
 * 引用。两者被点击时返回 true / 索引。 */
typedef struct cui_source {
    const char *title;         /* 卡片的标题；`NULL` 时显示 URL 的域名 */
    const char *url;           /* 地址：显示其域名，整个 URL 作为卡片的提示气泡 */
    const char *snippet;       /* 摘要，显示在引用的悬停卡片中 */
} cui_source;
CUI_API int cui_source_list(cui_ctx *ui, const char *id, const cui_source *sources, int count);
CUI_API bool cui_citation(cui_ctx *ui, int number, const cui_source *source);

/* 上下文指示器：显示上下文占用程度的小圆环；悬停显示
 * 明细。超过 80% 变为琥珀色，超过 95% 变为红色。 */
typedef struct cui_context_opts {
    int _;
    const cui_viz_item *parts; /* 占满上下文的内容（标签、数量、颜色），用于悬停时的明细 */
    int part_count;            /* `parts` 的数量 */
    const char *unit;
} cui_context_opts;
CUI_API void cui_context_meter_ex(cui_ctx *ui, const char *id, float used, float limit, const cui_context_opts *opts);

/* 回复操作：回答下方的复制、重新生成、投票和分享。 */
enum { CUI_RESPONSE_COPY = 1, CUI_RESPONSE_REGENERATE = 2, CUI_RESPONSE_UP = 4, CUI_RESPONSE_DOWN = 8, CUI_RESPONSE_SHARE = 16 };
typedef struct cui_response_actions_opts {
    int _;
    const char *copy_text;     /* 复制按钮复制的文本；`NULL` 时省略该按钮 */
    int *vote;                 /* 1 为点赞，-1 为点踩，0 为无：显示在按钮上，点击时更新 */
    bool no_regenerate;        /* 隐藏重新生成按钮 */
    bool no_share;             /* 隐藏分享按钮 */
} cui_response_actions_opts;
CUI_API int cui_response_actions_ex(cui_ctx *ui, const char *id, const cui_response_actions_opts *opts);

/* 提示建议：用于开启对话的卡片。 */
typedef struct cui_prompt_suggestion {
    const char *icon;
    const char *title;         /* 卡片标题，中等字重 */
    const char *detail;        /* 标题下方更小的弱化文本；可为 `NULL` */
} cui_prompt_suggestion;
typedef struct cui_prompt_suggestions_opts {
    int _;
    int columns;               /* 每行卡片数，默认 2 */
} cui_prompt_suggestions_opts;
CUI_API int cui_prompt_suggestions_ex(cui_ctx *ui, const char *id, const cui_prompt_suggestion *items, int count, const cui_prompt_suggestions_opts *opts);

/* 模型选择器：按钮上显示当前模型；点开后显示带详情的列表。 */
typedef struct cui_model {
    const char *name;          /* 显示在按钮上，并作为列表中该行的标题 */
    const char *detail;        /* 列表中名称下方更小的弱化行，例如该模型擅长什么 */
    const char *badge;         /* 名称之后的小号强调色徽标，例如 "New"；`NULL` 表示无 */
    const char *icon;
} cui_model;
typedef struct cui_model_picker_opts {
    int _;
    bool ghost;                /* 按钮在悬停前无边框和填充，用于嵌入其他控件内部 */
    cui_placement placement;
} cui_model_picker_opts;
CUI_API bool cui_model_picker_ex(cui_ctx *ui, const char *id, const cui_model *models, int count, int *selected, const cui_model_picker_opts *opts);

/* 聊天输入区：可增高的文本域，带附件、模型选择器和
 * 在忙碌时变为停止的发送按钮。Enter 发送，Shift+Enter 换
 * 行。返回 CUI_COMPOSER_* 标志；*removed 是被点击其 x 的
 * 附件。
 *
 * 设置 `mic` 后，麦克风按钮请求录制语音消息
 * （CUI_COMPOSER_RECORD）。在你设置 `recording` 期间，输入区变为
 * 录音器：一个录制圆点、时间、作为语音波形滚动的麦克风
 * 电平、Cancel（CUI_COMPOSER_CANCEL，Escape）和 Send（CUI_COMPOSER_VOICE）。
 * 它本身不录制任何内容：你打开麦克风、推入其电平，并在
 * 录音被发送或丢弃时清除 `recording`。 */
enum { CUI_COMPOSER_SEND = 1, CUI_COMPOSER_STOP = 2, CUI_COMPOSER_ATTACH = 4, CUI_COMPOSER_REMOVE = 8, CUI_COMPOSER_MODEL = 16,
       CUI_COMPOSER_RECORD = 32, CUI_COMPOSER_CANCEL = 64, CUI_COMPOSER_VOICE = 128 };
typedef struct cui_composer_opts {
    int _;
    const char *placeholder;
    bool busy;                 /* 正在生成回复：发送按钮变为停止，Enter 不再发送 */
    const char *const *attachments;   /* 所附文件的名称，以标签片显示在文本上方，各带一个 x */
    int attachment_count;      /* `attachments` 的数量 */
    int *removed;              /* 被设置为被点击其 x 的附件索引（配合 `CUI_COMPOSER_REMOVE`） */
    const cui_model *models;   /* 附件按钮旁选择器的模型；`NULL` 表示无选择器 */
    int model_count;           /* `models` 的数量 */
    int *model;                /* 所选模型的索引，可读可写 */
    int max_lines;             /* 默认 8 */
    cui_size width;
    bool mic;                  /* 发送按钮旁的麦克风按钮，返回 `CUI_COMPOSER_RECORD` */
    bool recording;            /* 显示录音器而非文本：在 `CUI_COMPOSER_RECORD` 时设置，在取消或发送时清除 */
    const float *levels;       /* 录制期间麦克风的电平（0..1，最新的在后），绘制为滚动的语音波形 */
    int level_count;           /* `levels` 的数量 */
    float record_seconds;      /* 当前录音的时长，显示在录制圆点旁 */
} cui_composer_opts;
CUI_API int cui_chat_composer_ex(cui_ctx *ui, const char *id, char *buf, size_t cap, const cui_composer_opts *opts);

/* 语音会话当前在做什么，用于语音会话的标签（以及
 * 语音光球，后者显示前四种）。 */
typedef enum cui_voice_state { CUI_VOICE_IDLE = 0, CUI_VOICE_LISTENING, CUI_VOICE_THINKING, CUI_VOICE_SPEAKING, CUI_VOICE_MUTED } cui_voice_state;

/* 已弃用：请改用语音会话（cui_voice_session）、语音波形
 * （cui_voice_wave）或输入区的录音器。保留它是为了让现有代码
 * 仍可编译；不再增加新功能。
 * 语音光球：语音模式下的活动形状。level 是输入或输出的
 * 响度（0..1）。被点击时返回 true。 */
typedef struct cui_voice_orb_opts { int _; float size; cui_color color; } cui_voice_orb_opts;
CUI_API bool cui_voice_orb_ex(cui_ctx *ui, const char *id, cui_voice_state state, float level, const cui_voice_orb_opts *opts);

/* ------------------------------------------------------------------------ */
/* 语音 */
/* ------------------------------------------------------------------------ */

/* 语音波形：以细点绘制语音，13 行围绕中线镜像。
 * 每个电平（0..1，最新的在后）占一列，点的点亮程度与该电平
 * 覆盖该点的比例成正比，因此边缘保持平滑。
 *
 * 默认最新的电平从右侧滚入，最旧的在左边缘淡出：每次测量
 * 响度时把它推入缓冲区，条带只在你推入时移动。设置 `clip` 时
 * 整个缓冲区被重采样以适配宽度；同时设置 `progress` 时，已播放部分为
 * 强调色，其余为灰色，并带播放头，点击、拖动或方向键可定位
 * （定位时返回 true）。低于零的电平（CUI_VOICE_SILENT）表示完全
 * 没有音频，静音或思考中：该处只显示微弱的中线。
 *
 *     levels[n++] = mic_level();                       // each time you measure
 *     cui_voice_wave(ui, "mic", levels, n);
 */
#define CUI_VOICE_SILENT (-1.0f)
typedef enum cui_voice_owner { CUI_VOICE_YOU = 0, CUI_VOICE_REPLY = 1 } cui_voice_owner;
typedef struct cui_voice_wave_opts {
    int _;
    bool clip;                 /* 把整段剪辑重采样到宽度，而不是让最新电平从一侧滚入 */
    float *progress;           /* 剪辑的已播放比例（0..1）：为已播放部分着色、绘制播放头并支持定位；隐含 `clip` */
    const uint8_t *owners;     /* 每个电平一个，`CUI_VOICE_YOU` 或 `CUI_VOICE_REPLY`，用于同一时间轴上的两个声音；`NULL`：全部为 `owner` */
    cui_voice_owner owner;     /* 是谁的声音：你使用前景色，回复使用强调色 */
    cui_color color;           /* 点亮的点使用此颜色，而非 owner 的颜色 */
    float pitch;               /* 点中心之间的距离（点），默认 3.6；条带高 14 个间距 */
    float step;                /* 方向键每次定位的距离，占剪辑的比例，默认 0.05 */
    cui_size width;            /* 默认填充 */
} cui_voice_wave_opts;
CUI_API bool cui_voice_wave_ex(cui_ctx *ui, const char *id, const float *levels, int count, const cui_voice_wave_opts *opts);
/* 按剪辑条带的方式把剪辑重采样为 `columns` 个电平（每段取
 * 最响的电平；没有音频的段保持 CUI_VOICE_SILENT），用于
 * 随消息保存一段短波形。返回写入的数量。 */
CUI_API int cui_voice_resample(const float *levels, int count, float *out, int columns);

/* 语音留言：气泡中的一段录音，带播放和暂停、作为定位条的语音
 * 波形（点击或拖动；方向键逐步移动）、已播放时间和总长，
 * 以及循环切换 1x、1.5x 和 2x 的倍速标签片。它本身
 * 不播放任何内容：你播放音频，并在每帧传入播放位置。返回
 * CUI_PLAYER_TOGGLE、CUI_PLAYER_SEEK 和 CUI_PLAYER_SPEED。 */
typedef struct cui_voice_note {
    const float *levels;       /* 剪辑的响度，0..1，最早的在前（会重采样以适配） */
    int count;                 /* `levels` 的数量 */
    float position;            /* 已播放的秒数；用户定位时写入 */
    float duration;            /* 剪辑时长，单位秒 */
    float speed;               /* 播放倍速，1、1.5 或 2（0 按 1 处理）；标签片点击后切到下一个 */
    bool playing;              /* 显示暂停而非播放；播放按钮会翻转它 */
} cui_voice_note;
typedef struct cui_voice_note_opts {
    int _;
    bool mine;                 /* 你发送的消息：以强调色着色，并放在该行的末尾 */
    cui_size width;            /* 默认 330 点，容器更窄时更窄 */
} cui_voice_note_opts;
CUI_API int cui_voice_note_ex(cui_ctx *ui, const char *id, cui_voice_note *note, const cui_voice_note_opts *opts);

/* 语音会话：与助手在同一时间轴上的语音对话。波形随两个声音
 * 滚动，你为前景色，助手为强调色（在 `owners` 中标记每个电平）；
 * 一个标签说明当前情况（Listening、Thinking...、Speaking、Muted，即你传入的
 * `state`），并带图例、其下的实时转写以及 Mute 和 End 按钮。助手思考时
 * 没有声音，因此推入 CUI_VOICE_SILENT：条带显示
 * 一段平坦的间隙，而不是编造的波形。返回 CUI_VOICE_SESSION_*。 */
enum { CUI_VOICE_SESSION_MUTE = 1, CUI_VOICE_SESSION_END = 2 };
typedef struct cui_voice_session_opts {
    int _;
    const uint8_t *owners;     /* 每个电平一个：`CUI_VOICE_YOU` 或 `CUI_VOICE_REPLY`；`NULL`：全部为你 */
    const char *label;         /* 用于该状态的文本，替代 "Listening"、"Thinking..."、"Speaking"、"Muted" 或 "Waiting" */
    const char *transcript;    /* 当前轮已说出的话，显示在条带下方；`NULL` 表示无 */
    const char *upcoming;      /* 该轮尚未说出的剩余部分：在 `transcript` 之后淡化显示 */
    cui_voice_owner speaker;   /* 转写属于哪一方，显示在其前面 */
    const char *you;           /* 图例和转写中你的名称，默认 "You" */
    const char *assistant;     /* 助手的名称，默认 "Assistant" */
    bool *muted;               /* 麦克风已静音：按钮显示 Unmute，点击切换。`NULL` 时省略 Mute 按钮 */
    bool no_end;               /* 省略 End 按钮 */
    cui_size width;            /* 默认填充 */
} cui_voice_session_opts;
CUI_API int cui_voice_session_ex(cui_ctx *ui, const char *id, cui_voice_state state, const float *levels, int count, const cui_voice_session_opts *opts);

/* ------------------------------------------------------------------------ */
/* 规划 */
/* ------------------------------------------------------------------------ */

/* 看板：卡片可以在列之间及列内拖动。
 * 看板报告拖放结果；你在自己的数据中移动卡片：
 *
 *     cui_kanban_begin(ui, "board");
 *     for (int c = 0; c < ncols; c++) {
 *         cui_kanban_column_begin(ui, cols[c].title, cols[c].count, .dot = CUI_COLOR_SERIES(c));
 *         for (each card k in column c) {
 *             cui_kanban_card_begin(ui, card_id);   ... content ...   cui_kanban_card_end(ui);
 *         }
 *         cui_kanban_column_end(ui);
 *     }
 *     cui_kanban_move m;
 *     if (cui_kanban_end(ui, &m)) move_card(m.card, m.to_column, m.to_index);
 */
typedef struct cui_kanban_move {
    int card;                  /* 被放下卡片的 `card_id` */
    int from_column;           /* 它原所在列的索引，按列开始的顺序 */
    int to_column;             /* 它被放入的列的索引 */
    int to_index;              /* 它在那一列中的位置，计算时不计被拖动的卡片 */
} cui_kanban_move;
typedef struct cui_kanban_column_opts {
    int _;
    cui_color dot;             /* 标题前的此颜色小圆点；未设置则无 */
    int limit;                 /* 在制品上限：计数显示为 "3 / 5"，超过时变红；0 表示无 */
    float width;
} cui_kanban_column_opts;
CUI_API void cui_kanban_begin(cui_ctx *ui, const char *id);
CUI_API bool cui_kanban_column_begin_ex(cui_ctx *ui, const char *title, int card_count, const cui_kanban_column_opts *opts);   /* true：点击了 "+" */
CUI_API bool cui_kanban_card_begin(cui_ctx *ui, int card_id);   /* 被点击时为 true */
CUI_API void cui_kanban_card_end(cui_ctx *ui);
CUI_API void cui_kanban_column_end(cui_ctx *ui);
CUI_API bool cui_kanban_end(cui_ctx *ui, cui_kanban_move *move);

/* 周日历：小时网格上的七个日期列。拖动事件可移动
 * 它（以 15 分钟为步长），拖动其底边可调整大小。返回
 * 被点击事件的索引，或 -1。 */
typedef struct cui_cal_event {
    const char *title;         /* 显示在事件上 */
    const char *detail;        /* 第二行，例如地点，事件足够高时显示；可为 `NULL` */
    int day;                   /* 日期列，0（`week_start` 当天）到 6；拖动事件会改变它 */
    float start;               /* 以小时计的起始时间（13.5 为 13:30）；拖动事件会改变它 */
    float end;                 /* 以小时计的结束时间；移动或调整事件大小会改变它 */
    cui_tone tone;
} cui_cal_event;
typedef struct cui_week_opts {
    int _;
    float start_hour;          /* 显示的第一个小时，默认 7；与 `end_hour` 一同设置 */
    float end_hour;            /* 显示的最后一个小时，默认 21；仅当它大于 `start_hour` 时使用 */
    float hour_height;         /* 每小时的点数，默认 52 */
    cui_size height;
    bool read_only;
} cui_week_opts;
/* 返回被激活事件的索引或 -1。只读事件仍可激活。
 * 通过指针激活需要在松开前始终处于拖动阈值之内。
 * 事件列表缩短、日历被禁用或 `read_only` 变化时，拖动结束；
 * 再次移动事件需要重新按下。 */
CUI_API int cui_week_calendar_ex(cui_ctx *ui, const char *id, cui_date week_start, cui_cal_event *events, int count, const cui_week_opts *opts);

/* 月历：带事件的月网格。全天和多天事件是横跨其所覆盖日期的
 * 条；定时事件是一个圆点、一个时间和一个
 * 标题。某天放不下更多事件时显示 "+N more"，点击后打开列表。
 * 窄屏上单元格显示彩色圆点，选中日期的事件列在
 * 网格下方。
 *
 *     static cui_date month = { 2026, 11, 1 }, day;
 *     cui_month_result r = cui_month_calendar(ui, "cal", &month, events, count, .selected = &day);
 *     if (r.event >= 0) open_event(r.event);
 *     if (r.day_activated) new_event_on(day);
 *
 * 网格聚焦时，方向键移动选中日期（可进入下个月或
 * 上个月），Page Up 和 Page Down 切换月份，Home 回到今天，
 * Enter 激活选中日期，即使指针停在别的日期上。 */
typedef struct cui_month_event {
    const char *title;         /* 显示在事件的条上，或定时事件的时间之后 */
    cui_date start, end;       /* 含首尾；未设置或更早的结束日期表示一天 */
    float time;                /* 定时事件的小时（9.5 为 9:30）；设置 all_day 时忽略 */
    bool all_day;              /* 显示为条，与所有跨天事件一样 */
    cui_tone tone;
} cui_month_event;
typedef struct cui_month_opts {
    int _;
    cui_date *selected;        /* 选中的日期：由你读取和设置 */
    int first_weekday;         /* 0 为周一（默认）.. 6 为周日 */
    float cell_height;         /* 默认 104，手机上为 44 */
    const char *const *month_names;   /* 用于其他语言的 12 个名称，第一个为一月 */
    const char *const *day_names;     /* 7 个短名称，周一在前 */
    bool hour12;               /* 显示 9:30a 而不是 9:30 */
    cui_date today;            /* 设置后覆盖系统日期（其他时区、测试） */
} cui_month_opts;
typedef struct cui_month_result {
    int event;                 /* 被点击的事件，或 -1 */
    bool day_clicked;          /* 某天被点击或用按键移动过去（见 selected） */
    bool day_activated;        /* 双击或按 Enter：在该处添加事件 */
    bool month_changed;        /* 箭头、Today 或按键改变了 *month */
} cui_month_result;
CUI_API cui_month_result cui_month_calendar_ex(cui_ctx *ui, const char *id, cui_date *month, const cui_month_event *events, int count, const cui_month_opts *opts);

/* 甘特图：任务列表旁的条形时间轴。拖动条可移动
 * 它，拖动其两端可调整大小。条按状态着色（done、active、
 * planned），内部显示进度，依赖关系为带小箭头的
 * 柔和曲线，今天是一条强调色竖线。返回被点击任务的索引，或 -1。 */
typedef enum cui_gantt_state {
    CUI_GANTT_AUTO = 0,        /* 由进度和今天决定：1 为已完成，大于 0 为进行中；未开始的工作在今天之后开始则为计划中，否则为进行中 */
    CUI_GANTT_DONE,            /* 一条绿色条 */
    CUI_GANTT_ACTIVE,          /* 一条使用第一个系列色的条 */
    CUI_GANTT_PLANNED          /* 一条虚线、浅色着色的条 */
} cui_gantt_state;
typedef struct cui_gantt_task {
    const char *name;          /* 显示在任务列表中，放得下时也显示在条上 */
    const char *owner;         /* 一个名称：在任务列表中显示该人的头像；`NULL` 表示无 */
    int start;                 /* 条开始的日期，从 `origin` 起算；拖动条会改变它 */
    int end;                   /* 条结束的日期，从 `origin` 起算（长度为 end - start 天）；拖动会改变它 */
    float progress;            /* 0..1：条中填充为已完成的部分，末尾显示百分比 */
    cui_tone tone;             /* 设置后覆盖状态颜色 */
    int depends_on;            /* 此任务等待的任务索引：一条曲线从它的结束处延伸到本任务的开始处。-1 表示无 */
    bool milestone;            /* 在 `start` 处显示一个描边菱形，标注其名称和日期，而非条形；不可调整大小 */
    cui_gantt_state state;     /* done、active 或 planned；CUI_GANTT_AUTO 根据 `progress` 和 `today` 推断 */
} cui_gantt_task;
typedef struct cui_gantt_opts {
    int _;
    float day_width;           /* 每天的点数，默认 30 */
    float row_height;          /* 每个任务行的点数，默认 40 */
    cui_size height;
    int today;                 /* 标记为今天的日期，从 `origin` 起算，带强调色竖线和 "Today" 标签片；0 表示不标记 */
    bool read_only;
} cui_gantt_opts;
/* 返回被激活的任务索引，或 -1。只读任务同样会被激活。
 * 任务列表缩短、图表被禁用或
 * `read_only` 变化时，拖拽结束；再次移动条形需要重新按下。 */
CUI_API int cui_gantt_ex(cui_ctx *ui, const char *id, cui_gantt_task *tasks, int count, cui_date origin, int days, const cui_gantt_opts *opts);

/* ------------------------------------------------------------------------ */
/* 折叠展开 */
/* ------------------------------------------------------------------------ */

/* 悬停卡片：指针停留在上一个组件上时出现的丰富内容，
 * 指针位于两者任一时保持显示。 */
typedef struct cui_hover_card_opts {
    int _;
    cui_placement placement;
    float width;
    float delay;               /* 卡片出现前指针需停留在组件上的秒数，默认 0.45 */
} cui_hover_card_opts;
CUI_API bool cui_hover_card_begin(cui_ctx *ui, const char *id, const cui_hover_card_opts *opts);
CUI_API void cui_hover_card_end(cui_ctx *ui);

/* 确认气泡浮层：锚定在上一个组件上的小问题。
 * 用 cui_popover_open(ui, id) 打开。再次按 Enter 可确认。
 * 确认时返回 true。 */
typedef struct cui_confirm_popover_opts {
    int _;
    const char *title;            /* 顶部的问题，中等字重，例如 "Delete this file?" */
    const char *description;
    const char *confirm_label;    /* 默认 "Confirm" */
    const char *cancel_label;     /* 默认 "Cancel" */
    bool danger;
    cui_placement placement;
} cui_confirm_popover_opts;
CUI_API bool cui_confirm_popover_ex(cui_ctx *ui, const char *id, const cui_confirm_popover_opts *opts);

/* 把文本限制为几行，带渐隐以及 Show more / Show less。 */
typedef struct cui_expandable_text_opts {
    int _;
    int lines;                 /* 折叠时显示的行数，默认 3 */
    float size;
    cui_color color;
    cui_color fade_to;         /* 最后一行渐隐到的颜色；设为其背后表面的颜色，默认为背景色 */
} cui_expandable_text_opts;
CUI_API bool cui_expandable_text_ex(cui_ctx *ui, const char *id, const char *text, const cui_expandable_text_opts *opts);

/* 可展开卡片：点击其表头会以高度弹簧展开主体的卡片。 */
typedef struct cui_expandable_card_opts {
    int _;
    const char *description;
    const char *icon;
    const char *badge;         /* 表头中箭头之前的小徽标，颜色由 `badge_tone` 决定；`NULL` 表示没有 */
    cui_tone badge_tone;
    /* 自定义标题栏内容：在图标之后、徽标/箭头之前占满整行中间（行布局）。
     * 提供后不再绘制 title/description 文本；标题仍作为控件 ID。标题栏内的
     * 交互控件会优先拿到点击，其余空白/图标/箭头区域仍点击展开或收起。 */
    void (*header)(cui_ctx *ui, void *user);
    void *header_user;
} cui_expandable_card_opts;
CUI_API bool cui_expandable_card_begin(cui_ctx *ui, const char *title, bool *open, const cui_expandable_card_opts *opts);
CUI_API void cui_expandable_card_end(cui_ctx *ui);

/* 滚动区域的目录：在进度轨上高亮当前可见的小节，
 * 点击时滚动到该小节。在滚动区域内每个标题处放置
 * cui_toc_anchor(ui, "anchor")，并在与滚动区域相同的作用域中
 * 调用 cui_toc。返回活动项的索引。 */
typedef struct cui_toc_item {
    const char *title;         /* 列表中该条目的文本 */
    const char *anchor;        /* 该小节标题处传给 `cui_toc_anchor` 的名称 */
    int level;                 /* 缩进：顶层小节为 0，最多 4（每级 12 点） */
} cui_toc_item;
CUI_API int cui_toc(cui_ctx *ui, const char *scroll_id, const cui_toc_item *items, int count);
CUI_API void cui_toc_anchor(cui_ctx *ui, const char *anchor);

/* ------------------------------------------------------------------------ */
/* 更多反馈 */
/* ------------------------------------------------------------------------ */

/* 横跨视图顶部的公告横幅。被关闭时平滑折叠（*open 变为 false）。
 * 点击操作按钮时返回 true。 */
typedef struct cui_banner_opts {
    int _;
    cui_tone tone;
    const char *icon;
    const char *action;        /* 横幅中按钮的标签；被点击时调用返回 true */
    bool dismissible;
} cui_banner_opts;
CUI_API bool cui_banner_ex(cui_ctx *ui, const char *text, bool *open, const cui_banner_opts *opts);

/* 倒计时：日、时、分、秒以数字滚动的方块显示。 */
typedef struct cui_countdown_opts {
    int _;
    bool hide_days;            /* 不显示日方块；小时方块会把天数计入（49 小时，而不是 2 天 1 小时） */
    bool compact;              /* 小块之间以冒号连接，下方不带单位名称 */
} cui_countdown_opts;
CUI_API void cui_countdown_ex(cui_ctx *ui, const char *id, double seconds_left, const cui_countdown_opts *opts);

/* 上手清单：带进度和步骤的卡片。第一个未完成的步骤
 * 显示其说明和操作。点击步骤的圆圈可切换完成状态。
 * 返回操作被点击的步骤索引，或 -1。 */
typedef struct cui_check_step {
    const char *title;         /* 步骤的文本；步骤完成后变淡 */
    const char *description;
    const char *action;        /* 显示在第一个未完成步骤下方的按钮标签；`NULL` 表示没有 */
    bool done;                 /* 步骤已完成；点击其圆圈会翻转该状态 */
} cui_check_step;
typedef struct cui_checklist_opts {
    int _;
    const char *title;         /* 卡片的标题，默认 "Get started" */
    const char *description;
} cui_checklist_opts;
CUI_API int cui_checklist_ex(cui_ctx *ui, const char *id, cui_check_step *steps, int count, const cui_checklist_opts *opts);

/* 遮罩：用缓慢移动的、低饱和色调的抖动覆盖其中构建的内容
 * （一张图片、API key 之类的秘密、剧透），并保留其占位。
 * 点击，或按 Enter、Space，即可揭示：遮罩在约四分之一秒内
 * 逐点消散，当 *revealed 再次设为 false 时以同样方式恢复。
 * 覆盖期间，内容不接受点击，也不进入键盘焦点。减少动态效果时，
 * 噪点保持静止并立即揭示。
 *
 *     static bool shown;
 *     cui_veil(ui, "photo", &shown, .label = "Sensitive image", .hint = "Click to show", .toggle = true) {
 *         cui_image(ui, tex, .width = CUI_PX(240), .height = CUI_PX(150));
 *     }
 *
 * cui_veil_begin_ex 在点击或按键改变了 *revealed 的那一帧返回 true。 */
typedef struct cui_veil_opts {
    int _;
    const char *label;         /* 遮罩中间的一行文字，例如 "Sensitive image"；`NULL` 表示没有 */
    const char *hint;          /* 其下方较小的一行文字，例如 "Click to show" */
    bool toggle;               /* 点击已揭示的内容会重新覆盖它 */
    float radius;              /* 遮罩的圆角，默认 0 */
    cui_color color;           /* 遮罩的底色，默认为低饱和表面；其点阵是向文字颜色过渡的一步 */
    cui_size width;            /* 默认：内容的宽度 */
} cui_veil_opts;
CUI_API bool cui_veil_begin_ex(cui_ctx *ui, const char *id, bool *revealed, const cui_veil_opts *opts);
CUI_API void cui_veil_end(cui_ctx *ui);

/* ------------------------------------------------------------------------ */
/* 选择器 */
/* ------------------------------------------------------------------------ */

/* 多选：带有已选项标签片的字段，以及带复选框（和搜索）的
 * 列表。已选项的 selected[i] 为 true。 */
typedef struct cui_multi_select_opts {
    int _;
    const char *label;
    const char *placeholder;
    const char *const *icons;
    bool searchable;           /* 列表顶部的搜索字段，随输入过滤条目 */
    int max_chips;             /* "+N" 之前显示的标签片数量，默认 3 */
    cui_size width;
} cui_multi_select_opts;
CUI_API bool cui_multi_select_ex(cui_ctx *ui, const char *id, const char *const *items, int count, bool *selected, const cui_multi_select_opts *opts);

/* 日期范围。起始为零表示未选择任何日期。 */
typedef struct cui_date_range {
    cui_date start;            /* 范围的第一天；日期为零表示未选择任何日期 */
    cui_date end;              /* 范围的最后一天，含当天 */
} cui_date_range;
/* 并排显示一到两个月；点击选择起始日和结束日。 */
CUI_API bool cui_range_calendar(cui_ctx *ui, const char *id, cui_date_range *range, int months);
typedef struct cui_date_range_opts {
    int _;
    const char *label;
    const char *placeholder;
    cui_size width;
    bool no_presets;           /* 隐藏日历旁（或上方）的预设范围列表 */
} cui_date_range_opts;
CUI_API bool cui_date_range_picker_ex(cui_ctx *ui, const char *id, cui_date_range *range, const cui_date_range_opts *opts);
CUI_API int cui_date_to_days(cui_date d);      /* 自 1970-01-01 起的天数 */
CUI_API cui_date cui_date_from_days(int days);

/* 时间选择器：可打开小时和分钟列的字段。hour 为 0..23。 */
typedef struct cui_time_opts {
    int _;
    const char *label;
    bool twelve_hour;          /* 以 AM 和 PM 显示 1 到 12（如 "2:30 PM"）；`*hour` 仍为 0..23 */
    int minute_step;           /* 分钟列各项之间的分钟间隔，默认 5 */
    cui_size width;
} cui_time_opts;
CUI_API bool cui_time_picker_ex(cui_ctx *ui, const char *id, int *hour, int *minute, const cui_time_opts *opts);

/* 滚轮选择器：可拖动、滚动或用方向键翻阅的选项滚筒。
 * 多个并排可组成日期或时间卷轴。 */
/* join_left / join_right 把选中带的两端改为直角，使并排放置的
 * 滚轮共用一条连续的选中带。 */
typedef struct cui_wheel_opts {
    int _;
    int rows;                  /* 视图中显示的行数，取奇数以便选中项位于中间；默认 5 */
    cui_size width;
    bool loop;                 /* 条目循环回绕：最后一个之后又是第一个 */
    bool join_left;            /* 把选中带的左端改为直角，以便与左侧的滚轮拼接 */
    bool join_right;           /* 把选中带的右端改为直角，以便与右侧的滚轮拼接 */
} cui_wheel_opts;
CUI_API bool cui_wheel_picker_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_wheel_opts *opts);

/* 时间表盘：钟面。拖动手柄设置小时，然后设置分钟。 */
CUI_API bool cui_time_dial(cui_ctx *ui, const char *id, int *hour, int *minute, float size);

/* 标尺滑块：在固定标记下滑动的卷尺，带惯性
 * 和按步长吸附。 */
typedef struct cui_ruler_opts {
    int _;
    float step;
    int major_every;           /* 每第 N 个刻度为长刻度并带标签，默认 10；Shift+方向键一次移动这么多步 */
    float spacing;             /* 两个刻度（相距一个 `step`）之间的点数，默认 9 */
    const char *format;
    const char *unit;
    cui_size width;
} cui_ruler_opts;
CUI_API bool cui_ruler_slider_ex(cui_ctx *ui, const char *label, float *value, float min, float max, const cui_ruler_opts *opts);

/* 覆盖在其所过滤数据直方图上的范围滑块。 */
typedef struct cui_histogram_opts { int _; float height; const char *format; } cui_histogram_opts;
CUI_API bool cui_histogram_slider_ex(cui_ctx *ui, const char *label, const float *bins, int bin_count, float *lo, float *hi,
                                     float min, float max, const cui_histogram_opts *opts);

/* 旋钮、推子和电平表：音频、合成器和混音器面板的控件。
 *
 *     cui_knob(ui, "Cutoff", &cutoff, 20, 20000, .format = "%.0f", .unit = "Hz", .reset = 1000);
 *     cui_knob(ui, "Pan", &pan, -1, 1, .bipolar = true, .format = "%+.2f");
 *     cui_fader(ui, "Vocals", &gain_db, -60, 6, .unit = "dB", .ticks = marks, .tick_count = 6);
 *     cui_level_meter(ui, "vu", peaks, 2, .scale = true);   // peaks: linear sample peaks, 1.0 = 0 dBFS
 *
 * 旋钮通过上下拖动旋转（Shift 精细步进）；滚轮可转动聚焦的
 * 旋钮或推子。双击、Delete 或 Backspace 回到 `reset`
 * （未设置时为 0，并保持在范围内：0 dB、-1..1 的中间，或
 * 20..20000 的最小值）。方向键步进，Shift+方向键和 Page Up/Down 步进十倍，
 * Home 和 End 到达两端。 */
typedef struct cui_knob_opts {
    int _;
    const char *label;         /* 旋钮下方；为 NULL 时显示 id */
    const char *format;        /* 值的 printf 格式，默认 "%.0f" */
    const char *unit;          /* 值之后，例如 "Hz" 或 "dB" */
    float size;                /* 直径，默认 48 */
    float step;                /* 0 = 连续（按键每次移动范围的 1%） */
    float reset;               /* 双击时恢复的值，默认 0（会夹取到范围内） */
    bool bipolar;              /* 弧线从中间增长：声像、EQ 增益 */
    bool log_scale;            /* 相等转角按倍数改变值：频率、时间（min > 0） */
    bool hide_value;
    bool disabled;
    cui_color color;           /* 值弧线，默认使用控件颜色 */
} cui_knob_opts;
CUI_API bool cui_knob_ex(cui_ctx *ui, const char *id, float *value, float min, float max, const cui_knob_opts *opts);

typedef struct cui_fader_opts {
    int _;
    const char *label;         /* 垂直推子下方、水平推子之前；为 NULL 时显示 id */
    const char *format;        /* 默认 "%.1f" */
    const char *unit;
    float length;              /* 轨道长度，默认 160 */
    bool horizontal;           /* 轨道从左到右（标签在其之前），而不是自下而上 */
    float step;
    float reset;               /* 双击时恢复的值，默认 0（会夹取到范围内） */
    const float *ticks;        /* 在轨道旁标记并标注的数值，例如 dB 刻度；最多 32 个 */
    int tick_count;            /* `ticks` 中的条目数 */
    const float *meter;        /* 每个声道一个线性采样峰值，用于轨道旁的电平表；`NULL` 表示没有 */
    int meter_channels;        /* `meter` 中的条目数，最多 8；dB 推子的范围决定电平表的刻度 */
    bool hide_value;
    bool disabled;
} cui_fader_opts;
CUI_API bool cui_fader_ex(cui_ctx *ui, const char *id, float *value, float min, float max, const cui_fader_opts *opts);

/* 电平表：条形跳到每个新峰值，并以 `decay` dB/秒回落；
 * 峰值标记保持 `hold` 秒，削波灯亮起后保持到被点击。
 * 电平为线性采样峰值（1.0 即 0 dBFS）；绿色到 -18 dB，
 * 琥珀色到 -6 dB，之上为红色。 */
typedef struct cui_level_meter_opts {
    int _;
    float min_db, max_db;      /* 默认 -60 和 +6 */
    float length;              /* 默认 160 */
    float thickness;           /* 每个声道的条形宽度，默认 6 */
    bool horizontal;           /* 条形从左到右，而不是自下而上 */
    bool scale;                /* 条形旁的 dB 标签 */
    bool segmented;            /* 用 LED 段代替实心条 */
    float hold;                /* 峰值保持，单位秒；默认 1.5，< 0 表示不保持 */
    float decay;               /* 回落速率，dB/秒；默认 20 */
} cui_level_meter_opts;
/* 点击削波灯将其清除时返回 true。 */
CUI_API bool cui_level_meter_ex(cui_ctx *ui, const char *id, const float *levels, int channels, const cui_level_meter_opts *opts);

/* ------------------------------------------------------------------------ */
/* 采集 */
/* ------------------------------------------------------------------------ */

/* 签名板：用鼠标或笔绘制。笔画由库保存；
 * 用 cui_signature_points 读取（stroke_ends[i] 是第 i 个笔画
 * 最后一个点之后的位置）。 */
typedef struct cui_signature_opts {
    int _;
    cui_size width;
    float height;
    const char *placeholder;
    cui_color ink;             /* 笔画的颜色，默认为前景色 */
} cui_signature_opts;
CUI_API bool cui_signature_pad_ex(cui_ctx *ui, const char *id, const cui_signature_opts *opts);
CUI_API int cui_signature_points(cui_ctx *ui, const char *id, const cui_vec2 **points, const int **stroke_ends, int *stroke_count);
CUI_API void cui_signature_clear(cui_ctx *ui, const char *id);

/* 拖放区：从操作系统拖入文件，或点击浏览。返回本帧
 * 拖入的文件数（用 cui_dropped_file 读取），点击时返回 -1
 * （打开文件对话框），否则返回 0。accept 按扩展名过滤，
 * 例如 "png;jpg;pdf"。 */
typedef struct cui_dropzone_opts {
    int _;
    const char *title;         /* 默认 "Drop files here" */
    const char *description;   /* 默认 "or click to browse" */
    const char *icon;
    const char *accept;        /* 接受的扩展名，用分号分隔，例如 "png;jpg;pdf"；`NULL` 接受任意文件 */
    float height;              /* 默认 160 */
    cui_size width;
    bool compact;              /* 一行高度，而不是高区域 */
} cui_dropzone_opts;
CUI_API int cui_dropzone_ex(cui_ctx *ui, const char *id, const cui_dropzone_opts *opts);
CUI_API bool cui_path_has_extension(const char *path, const char *accept);

/* 头像上传：可接收拖入图片的圆形头像，悬停时带相机
 * 徽标。*image 变化时返回 1，点击（浏览）时返回 -1，
 * 否则返回 0。拖入的图片用 cui_image_load 加载。 */
CUI_API int cui_avatar_upload(cui_ctx *ui, const char *id, const char *name, cui_texture *image, float size);

/* ------------------------------------------------------------------------ */
/* 更多输入 */
/* ------------------------------------------------------------------------ */

/* 就地编辑：原地变为输入框的文本。点击（或聚焦时按 Enter）
 * 开始编辑，Enter 或点击别处保存，Esc 取消。提交编辑时
 * 返回 CUI_CHANGED。 */
typedef struct cui_inline_edit_opts {
    int _;
    cui_font font;             /* 文本和输入框的字体，默认 `CUI_FONT_MEDIUM` */
    float size;
    const char *placeholder;
    cui_size width;
    /* 宽度自适应时（不传 width）的下限与上限，单位点。下限保证空的时候还有
     * 一块能点的地方面，上限挡住"一段长备注把整行挤扁"。0 = 不限。 */
    float min_width;
    float max_width;
    /* 圆角（点）。0 用主题的 radius_item；和同排的输入框、下拉对齐时传同一个数。 */
    float radius;
    /* 画成**独立控件**：内边距与边框画在布局框里，宽度 = 文字 + 内边距。
     * 默认（false）是把内边距和边框挂在布局框外面（左右各 7 点），这样原地编辑
     * 时文字能和周围段落文字对齐——但它与相邻控件并排时会压进对方的间距里，
     * 看上去两个框粘在一起。列表行里用 true。 */
    bool boxed;
    /* 高度（点）。0 由行高推出来（正文 27 左右）。和同一排 24 点的输入框、下拉
     * 并排时传 24，几个框的上沿下沿才齐。 */
    float height;
    /* 静息态**就是一段文字**：不画 hover 底色、不画铅笔图标，只在聚焦时才变成
     * 带边框的输入框。列表行里的备注用它——平时一行里已经挤了七个控件，再给备注
     * 挂一块常驻的灰底，看着像第八个按钮；而编辑时又确实需要边框告诉用户"光标在
     * 这里"。配合显式的 `width` 用：宽度由调用方按文字量算好，进出编辑态都不跳。 */
    bool plain;
    /* 文字颜色。不传（或传全透明）跟随主题前景色；也可以直接传语义令牌
     * （`CUI_COLOR_TEXT_SECONDARY` 这类），每帧解析，换主题时自动跟着变。 */
    cui_color color;
} cui_inline_edit_opts;
CUI_API int cui_inline_edit_ex(cui_ctx *ui, const char *id, char *buf, size_t cap, const cui_inline_edit_opts *opts);

/* 拖拽字段：在其任意位置左右拖动即可改变值（Shift 精细
 * 步进），或点击输入数字。聚焦时方向键步进。 */
typedef struct cui_scrub_opts {
    int _;
    float step;                /* 默认 (max - min) / 100 */
    const char *format;        /* 默认 "%.0f" */
    const char *suffix;        /* 例如 "px" 或 "%" */
    const char *icon;          /* 代替标签显示 */
    cui_size width;
} cui_scrub_opts;
CUI_API bool cui_scrub_ex(cui_ctx *ui, const char *label, float *value, float min, float max, const cui_scrub_opts *opts);

/* 金额字段：以千位分隔符显示金额，按纯数字编辑，
 * 保持固定的小数位数。 */
typedef struct cui_money_opts {
    int _;
    const char *label;
    const char *symbol;        /* 金额之前的货币符号，默认 "$" */
    const char *code;          /* 金额之后的货币代码，例如 "USD" */
    int decimals;
    cui_size width;
    const char *hint;          /* 字段下方的辅助文本 */
} cui_money_opts;
CUI_API bool cui_money_input_ex(cui_ctx *ui, const char *id, double *value, const cui_money_opts *opts);

/* 快捷键录制器：点击并按下组合键进行录制。
 * Backspace 清除，Esc 取消。组合键变化时返回 true。
 * cui_shortcut_label 用于格式化组合键（"Ctrl Shift K"）。 */
typedef struct cui_key_combo { int mods; cui_key key; } cui_key_combo;
typedef struct cui_shortcut_recorder_opts { int _; const char *placeholder; cui_size width; } cui_shortcut_recorder_opts;
CUI_API bool cui_shortcut_recorder_ex(cui_ctx *ui, const char *id, cui_key_combo *combo, const cui_shortcut_recorder_opts *opts);
CUI_API const char *cui_shortcut_label(cui_ctx *ui, cui_key_combo combo);
CUI_API const char *cui_key_name(cui_key key);

/* ---- 节点编辑器 ---- */

/* 节点编辑器：画布上的节点带输入和输出引脚，画布可平移和
 * 缩放，节点之间以曲线连接。节点、引脚和连接由你持有；
 * 编辑器移动你传入的节点位置，并报告用户的操作：
 *
 *     if (cui_node_editor_begin(ui, "graph", &view, .height = CUI_PX(480))) {
 *         for (each node n) {
 *             cui_node_begin(ui, n->id, &n->x, &n->y, n->title);
 *             cui_node_input(ui, n->in_pin, "Color", .type = 1);
 *             cui_node_content(ui) { cui_slider(ui, "##fac", &n->factor, 0, 1); }
 *             cui_node_output(ui, n->out_pin, "Result", .type = 1);
 *             cui_node_end(ui);
 *         }
 *         for (each link l) cui_node_link(ui, l->id, l->from_pin, l->to_pin);
 *         int a, b, id;
 *         while (cui_node_link_created(ui, &a, &b)) add_link(a, b);   (output pin, input pin)
 *         while (cui_node_link_removed(ui, &id)) remove_link(id);
 *         while (cui_node_deleted(ui, &id)) remove_node(id);
 *         cui_node_editor_end(ui);
 *     }
 *
 * 节点、引脚和连接的 id 是你自己指定的整数（引脚 id 在
 * 编辑器内唯一）。滚动以指针为中心缩放；按住中键或按住 Space
 * 拖动可平移。拖动卡片移动它（连同其余选中项），
 * 点击选中，Shift 或 Ctrl 追加，在空白画布上拖动可
 * 框选。从引脚拖出可创建连接；把连接的输入端拖离其
 * 引脚可断开。Delete 删除选中项，F 适配显示所有节点。 */
typedef struct cui_node_view {
    float x;                   /* 画布原点的位置，单位为点，从编辑器左边缘算起；平移会改变它 */
    float y;                   /* 画布原点的位置，单位为点，从编辑器上边缘算起 */
    float zoom;                /* 画布的缩放；0 表示 1。保持在 `min_zoom` 与 `max_zoom` 之间 */
} cui_node_view;   /* 平移量，单位为点；缩放为 0 表示 1 */
typedef struct cui_node_editor_opts {
    int _;
    cui_size width, height;    /* 默认：填满宽度，高 440 */
    float min_zoom, max_zoom;  /* 默认 0.25 .. 2 */
    bool no_grid;
    bool minimap;              /* 右下角的图概览；点击可移动到该处 */
} cui_node_editor_opts;
CUI_API bool cui_node_editor_begin_ex(cui_ctx *ui, const char *id, cui_node_view *view, const cui_node_editor_opts *opts);
CUI_API void cui_node_editor_end(cui_ctx *ui);
/* 位于画布位置 (*x, *y) 的节点，拖动时更新。节点被选中时
 * 返回 true。 */
typedef struct cui_node_opts { int _; float width; const char *icon; } cui_node_opts;   /* 宽度默认 184 */
CUI_API bool cui_node_begin_ex(cui_ctx *ui, int node_id, float *x, float *y, const char *title, const cui_node_opts *opts);
CUI_API void cui_node_end(cui_ctx *ui);
/* 左侧（输入）或右侧（输出）带引脚的一行。type 从系列调色板中
 * 选取引脚颜色，并限制只连接到同类型的引脚
 * （0 连接任意引脚）。引脚有连接时返回 true。 */
typedef struct cui_pin_opts {
    int _;
    int type;                  /* 0 可连接任意引脚；其他数字只连接该类型的引脚，并决定其颜色 */
} cui_pin_opts;
CUI_API bool cui_node_input_ex(cui_ctx *ui, int pin_id, const char *label, const cui_pin_opts *opts);
CUI_API bool cui_node_output_ex(cui_ctx *ui, int pin_id, const char *label, const cui_pin_opts *opts);
/* 用于普通组件的一行。它们按 100% 布局并随视图
 * 缩放，因此在 100% 及以下缩放时文字最清晰。 */
CUI_API void cui_node_content_begin(cui_ctx *ui);
CUI_API void cui_node_content_end(cui_ctx *ui);
/* 从输出引脚到输入引脚的连接。被选中时返回 true。 */
CUI_API bool cui_node_link(cui_ctx *ui, int link_id, int from_pin, int to_pin);
/* 本帧用户所做的操作，每次调用返回一个事件；在
 * cui_node_editor_begin 之后调用（直到帧结束）。 */
CUI_API bool cui_node_link_created(cui_ctx *ui, int *from_pin, int *to_pin);
CUI_API bool cui_node_link_removed(cui_ctx *ui, int *link_id);
CUI_API bool cui_node_deleted(cui_ctx *ui, int *node_id);
#ifndef __cplusplus
#define cui_node_editor_begin(ui, id, view, ...) cui_node_editor_begin_ex((ui), (id), (view), CUI__OPTS(cui_node_editor_opts, __VA_ARGS__))
#define cui_node_begin(ui, node_id, x, y, title, ...) cui_node_begin_ex((ui), (node_id), (x), (y), (title), CUI__OPTS(cui_node_opts, __VA_ARGS__))
#define cui_node_input(ui, pin, label, ...)  cui_node_input_ex((ui), (pin), (label), CUI__OPTS(cui_pin_opts, __VA_ARGS__))
#define cui_node_output(ui, pin, label, ...) cui_node_output_ex((ui), (pin), (label), CUI__OPTS(cui_pin_opts, __VA_ARGS__))
#define cui_node_content(ui)                 CUI__SCOPE(cui_node_content_begin(ui), cui_node_content_end(ui))
#endif

/* ------------------------------------------------------------------------ */
/* 应用外壳：菜单栏、工具栏、状态栏、文档标签页 */
/* ------------------------------------------------------------------------ */

/* 菜单栏：窗口顶部的 File / Edit / View。每个菜单包含
 * 常规菜单项（cui_menu_item、cui_menu_separator、cui_menu_label）。
 * 菜单打开后，悬停另一个菜单会切换到它。单独按 Alt
 * 或 F10 聚焦菜单栏；方向键在菜单和菜单项之间移动，Enter
 * 选择，Esc 回退。Alt + 菜单的助记字母可打开它（默认是
 * 其标签的首字母，除非 `mnemonic` 另有指定）。 */
typedef struct cui_menu_bar_opts { int _; bool no_border; } cui_menu_bar_opts;
CUI_API void cui_menu_bar_begin(cui_ctx *ui, const char *id, const cui_menu_bar_opts *opts);
CUI_API void cui_menu_bar_end(cui_ctx *ui);
/* 菜单栏中的一个菜单。应构建其菜单项期间返回 true；
 * 仅此时调用 cui_menu_bar_menu_end。 */
typedef struct cui_menu_bar_menu_opts {
    int _;
    char mnemonic;             /* 用 Alt 打开该菜单的字母；0 使用标签的首个字母或数字 */
    float width;
    bool disabled;
} cui_menu_bar_menu_opts;
CUI_API bool cui_menu_bar_menu_begin(cui_ctx *ui, const char *label, const cui_menu_bar_menu_opts *opts);
CUI_API void cui_menu_bar_menu_end(cui_ctx *ui);

/* 工具栏：一行紧凑的图标按钮、开关、分隔符和小文本
 * 按钮。纯图标按钮以提示气泡作为其名称。放不下的项
 * 从末尾起折叠进 "more" 菜单；在那里选择的项
 * 在下一帧返回 true。Tab 在各项之间移动。
 *
 * 分组样式把各组项放在一个低饱和胶囊内的凸起槽中，
 * 末尾带可选的内嵌单选组和一个填充的主操作；
 * 浮动样式是一个带边框的胶囊，适用于浮在内容之上的栏
 * （格式栏、图片下方的操作）。两者都与其项同宽，
 * 并按父级给出的空间测量溢出。
 *
 *     cui_toolbar(ui, "edit", .style = CUI_TOOLBAR_GROUPED) {
 *         cui_toolbar_group(ui) { cui_toolbar_button(ui, CUI_ICON_UNDO_2, .tooltip = "Undo"); ... }
 *         cui_toolbar_group(ui) { ...; cui_toolbar_radio(ui, "mode", icons, 3, &mode, .labels = names); }
 *         if (cui_toolbar_primary(ui, CUI_ICON_SPARKLES, .tooltip = "Generate")) generate();
 *     }
 */
typedef enum cui_toolbar_style {
    CUI_TOOLBAR_PLAIN = 0,     /* 与父级同宽的条带，下方有细线 */
    CUI_TOOLBAR_GROUPED,       /* 一个低饱和胶囊内的凸起分组 */
    CUI_TOOLBAR_FLOATING       /* 一个带边框的表面胶囊 */
} cui_toolbar_style;
typedef struct cui_toolbar_opts {
    int _;
    bool no_border;            /* 朴素样式：条带下方无细线 */
    cui_toolbar_style style;
} cui_toolbar_opts;
CUI_API void cui_toolbar_begin(cui_ctx *ui, const char *id, const cui_toolbar_opts *opts);
CUI_API void cui_toolbar_end(cui_ctx *ui);
typedef struct cui_tool_opts {
    int _;
    const char *label;         /* 按钮上的文本（图标可为 NULL）；也是其在溢出菜单中的名称 */
    const char *tooltip;       /* 纯图标按钮的名称 */
    const char *shortcut;      /* 显示在提示气泡中，例如 "Ctrl B" */
    bool *toggle;              /* 开关按钮：点击翻转，为 true 时显示为按下 */
    bool disabled;
    cui_tone tone;             /* 图标和标签的颜色：普通按钮上始终生效（删除用 CUI_TONE_DANGER），开关按钮仅在开启时生效 */
    bool flyout;               /* 表示按钮会打开更多选项的角标（cui_flyout_mark） */
} cui_tool_opts;
CUI_API bool cui_toolbar_button_ex(cui_ctx *ui, const char *icon, const cui_tool_opts *opts);
CUI_API void cui_toolbar_separator(cui_ctx *ui);
CUI_API void cui_toolbar_spacer(cui_ctx *ui);   /* 把后续项推到右侧 */
/* 一组项：分组样式中为凸起槽，其他样式中用分隔符隔开。 */
CUI_API void cui_toolbar_group_begin(cui_ctx *ui);
CUI_API void cui_toolbar_group_end(cui_ctx *ui);
/* 一组内嵌图标，其中只有一个开启，类似分段控件。左右键
 * 切换选择。*index 变化时返回 true。在溢出菜单中，
 * 每个图标是一个以其标签命名的项。 */
typedef struct cui_toolbar_radio_opts {
    int _;
    const char *const *labels; /* 每个图标在溢出菜单中的名称；`NULL` 表示不命名 */
} cui_toolbar_radio_opts;
CUI_API bool cui_toolbar_radio_ex(cui_ctx *ui, const char *id, const char *const *icons, int count, int *index, const cui_toolbar_radio_opts *opts);
/* 分组工具栏末尾的主操作：一个以文字颜色填充的较大按钮。 */
CUI_API bool cui_toolbar_primary_ex(cui_ctx *ui, const char *icon, const cui_tool_opts *opts);
/* 每次点击在选项间步进的小型选择器（"1x"、"2x"、"4x"）。
 * *index 变化时返回 true。 */
CUI_API bool cui_toolbar_cycle_ex(cui_ctx *ui, const char *id, const char *const *items, int count, int *index, const cui_tool_opts *opts);
/* 上一个组件角落（末端一侧）的小三角，表示它会打开
 * 浮出层或菜单。任何按钮都可使用。 */
CUI_API void cui_flyout_mark(cui_ctx *ui);

/* 状态栏：窗口底部的细条，顶部有细线，
 * 自身无填充（把它放进具有所需背景的盒子中）。
 * 各项从左到右排列；cui_status_bar_spacer 把其余项推到右
 * 边缘。 */
typedef struct cui_status_bar_opts { int _; bool no_border; } cui_status_bar_opts;
CUI_API void cui_status_bar_begin(cui_ctx *ui, const char *id, const cui_status_bar_opts *opts);
CUI_API void cui_status_bar_end(cui_ctx *ui);
CUI_API void cui_status_bar_spacer(cui_ctx *ui);
/* 条目的图标边长与左右内边距。默认 12 / 6（条目行高 22，图标最多 16——上下各
 * 留 3 点就顶满了：状态栏高度由行高定，不会因为图标变大而变高）。
 * 纯图标条目想要更清晰的字形时传 `icon_size = 16, pad = 3`：整块正好 22×22，
 * 与其它条目的高一样，横向还省下 2 点。 */
typedef struct cui_status_item_opts {
    int _;
    const char *icon;
    cui_tone tone;
    const char *tooltip;
    bool disabled;
    float icon_size;           /* <= 0 时取 12 */
    float pad;                 /* <= 0 时取 6（左右各一边） */
} cui_status_item_opts;
/* 一条消息；`tone` 决定其图标颜色。 */
CUI_API void cui_status_bar_text_ex(cui_ctx *ui, const char *text, const cui_status_item_opts *opts);
/* 可点击的小项（"Ln 12, Col 4"、"UTF-8"）。点击时返回 true。 */
CUI_API bool cui_status_bar_item_ex(cui_ctx *ui, const char *label, const cui_status_item_opts *opts);
/* 带可选标签的小进度条。value 为 0..1。 */
typedef struct cui_status_progress_opts { int _; const char *label; bool indeterminate; float width; } cui_status_progress_opts;
CUI_API void cui_status_bar_progress_ex(cui_ctx *ui, float value, const cui_status_progress_opts *opts);

/* 文档标签页：编辑器风格的标签页。点击选中（*selected 被
 * 更新），x 或中键点击请求关闭，拖动可重排，
 * 标签放不下时条带会横向滚动。有未保存改动的标签页显示一个
 * 圆点，指针悬停时变为关闭按钮。选中的标签页
 * 以表面色填充，从而与下方内容连成一体；条带
 * 本身无填充，与其他栏一样。标签页按标题保持
 * 状态，因此同名的两个标签页要加一个键："main.c##src"。
 * 组件本身从不删除或移动你的标签页：它在结果中
 * 报告关闭或移动，由你应用（选择已随移动
 * 更新）。键盘焦点在条带上时，左右键选择，Home 和
 * End 跳转，Shift+左/右移动标签页，Delete 关闭它。设置
 * `shortcuts` 后，它还响应窗口任意位置的 Ctrl+Tab、Ctrl+Shift+Tab、
 * Ctrl+PageUp/Down 和 Ctrl+W（macOS 上为 Cmd+W）。 */
typedef struct cui_doc_tab {
    const char *title;         /* 标签页的文本及其标识；加上 "##key" 以区分同名的两个标签页 */
    const char *icon;
    const char *tooltip;
    bool dirty;                /* 未保存的改动：以圆点代替 x，指针悬停时 x 恢复 */
    bool no_close;             /* 这一页常驻：不画 x，中键、Delete 与 Ctrl+W 也关不掉 */
} cui_doc_tab;
typedef struct cui_doc_tabs_opts {
    int _;
    bool shortcuts;            /* Ctrl+Tab、Ctrl+Shift+Tab、Ctrl+PageUp/Down 和 Ctrl+W（macOS 上为 Cmd+W）在窗口任意位置生效 */
    bool no_close;             /* 标签页没有 x，无法关闭（中键点击、Delete 和 Ctrl+W 均无效） */
    bool no_reorder;           /* 标签页不能拖动，也不能用 Shift+左/右移动 */
    bool new_tab;              /* 条带末尾画一个 + 新建按钮（Chrome 式：紧贴最后一个标签页右边） */
    float new_tab_width;       /* + 按钮的边长，<= 0 时取默认 24 */
} cui_doc_tabs_opts;
typedef struct cui_doc_tabs_result {
    bool changed;              /* *selected 发生变化（点击、按键或移动） */
    int close;                 /* 要关闭的标签页，或 -1 */
    int move_from, move_to;    /* 把 move_from 处的标签页移动到 move_to，或 -1 */
    bool new_tab;              /* 点了 + 新建按钮（只在开启 new_tab 时可能为 true） */
} cui_doc_tabs_result;
CUI_API cui_doc_tabs_result cui_doc_tabs_ex(cui_ctx *ui, const char *id, const cui_doc_tab *tabs, int count, int *selected, const cui_doc_tabs_opts *opts);

/* ---- 停靠 ---- */

/* 停靠空间：IDE 风格的工作区，把你的面板布局成可调整大小的
 * 分栏树，其叶子以一个或多个面板作为文档标签页。
 * 每帧在 cui_dockspace_begin 与 cui_dockspace_end 之间提交每个
 * 面板；由停靠空间决定其位置，且只有当面板的标签页正在
 * 显示时才构建其内容：
 *
 *     cui_dockspace_begin(ui, "main", .layout = "dock1 h0.25([Scene tree],[Viewport])");
 *     if (cui_dock_panel_begin(ui, "Inspector", &show_inspector)) {
 *         ...content...
 *         cui_dock_panel_end(ui);
 *     }
 *     cui_dockspace_end(ui);
 *
 * 拖动分隔条调整大小。把标签页拖出条带即可重新停靠：放置
 * 目标会出现在指针所在叶子上方（中间将其堆叠为
 * 标签页，四个边拆分该叶子），也出现在停靠空间外缘沿线，
 * 并带有着色预览显示落点；Esc 取消。失去
 * 最后一个面板的叶子会折叠并入相邻叶子。标签页上的 x 会写入
 * *open = false；把它重新设为 true（例如从 View 菜单），面板
 * 会回到上次的位置，或作为最大叶子中的标签页。传 NULL 表示
 * 不可关闭的面板。面板由标题标识（"Log (3)###log"
 * 在标签变化时保持标识），在停靠空间内唯一，最长
 * 63 字节；一个停靠空间最多容纳 48 个面板。id 是全局的（它
 * 忽略 cui_push_id），因此 cui_dock_save 和 cui_dock_load 可在
 * 任意位置调用。停靠空间按上一帧的尺寸布局，因此出现或
 * 重新打开的面板要到下一帧才显示（会请求一帧）。
 * 在 cui_dock_panel_begin 之后，cui_last_rect 给出面板的标签页。
 *
 * 布局本身只是一份缓存：约 5 秒没被画到就会被回收，之后由
 * opts.layout 重建。所以"用户摆出来的布局"要由宿主自己留着——每帧
 * cui_dock_save 到自己的缓冲，再把这份文本作为下一帧的 .layout
 * 传回来（src/uartview.c 的 uv_layout_save 就是这么做）。这样切到
 * 别的页面几秒再回来能拿回同一份布局（把这份文本再存进配置，
 * 进程重启也一样）；只写一个常量给 .layout 的话，回收后就只剩
 * 那个常量。 */
typedef struct cui_dockspace_opts {
    int _;
    const char *layout;        /* 首次运行的布局，采用 cui_dock_save 格式 */
    cui_size width, height;    /* 默认填充 */
    float min_panel_width;     /* 默认 120；分栏到此为止（过窄时共享现有空间） */
    float min_panel_height;    /* 默认 96 */
    bool shortcuts;            /* Ctrl+Tab、Ctrl+Shift+Tab 和 Ctrl+W 作用于聚焦的叶子 */
} cui_dockspace_opts;
CUI_API void cui_dockspace_begin_ex(cui_ctx *ui, const char *id, const cui_dockspace_opts *opts);
CUI_API void cui_dockspace_end(cui_ctx *ui);
/* 应构建面板内容期间返回 true；随后调用
 * cui_dock_panel_end。 */
typedef struct cui_dock_panel_opts {
    int _;
    const char *icon;
    bool dirty;                /* 未保存的改动：面板的标签页以圆点代替其 x */
} cui_dock_panel_opts;
CUI_API bool cui_dock_panel_begin_ex(cui_ctx *ui, const char *title, bool *open, const cui_dock_panel_opts *opts);
CUI_API void cui_dock_panel_end(cui_ctx *ui);
/* 保存的布局：一行，例如
 *     dock1 h0.22([*Scene tree,Assets],v0.7([*Viewport],[*Log,-Console]))
 * h 并排拆分，v 上下堆叠，数字是第一个子节点的占比，
 * [..] 是叶子的标签页（按顺序），* 表示选中的标签页，- 表示已关闭的
 * 面板；反斜杠在名称中转义 , [ ] ( ) 及自身。cui_dock_save 返回完整长度（与
 * snprintf 一样）并写入能放下的部分，没有布局时返回 0。
 * cui_dock_load 替换布局（并在各面板的下一帧据其设置 *open）；
 * 尚不认识的名称会保留，等它们出现时再用。
 * 格式错误的文本返回 false，且不做任何更改。 */
CUI_API size_t cui_dock_save(cui_ctx *ui, const char *id, char *buf, size_t cap);
CUI_API bool cui_dock_load(cui_ctx *ui, const char *id, const char *text);
#ifndef __cplusplus
#define cui_dockspace_begin(ui, id, ...)    cui_dockspace_begin_ex((ui), (id), CUI__OPTS(cui_dockspace_opts, __VA_ARGS__))
#define cui_dockspace(ui, id, ...)          CUI__SCOPE(cui_dockspace_begin_ex((ui), (id), CUI__OPTS(cui_dockspace_opts, __VA_ARGS__)), cui_dockspace_end(ui))
#define cui_dock_panel_begin(ui, title, open, ...) cui_dock_panel_begin_ex((ui), (title), (open), CUI__OPTS(cui_dock_panel_opts, __VA_ARGS__))
#define cui_dock_panel(ui, title, open, ...) CUI__SCOPE_IF(cui_dock_panel_begin_ex((ui), (title), (open), CUI__OPTS(cui_dock_panel_opts, __VA_ARGS__)), cui_dock_panel_end(ui))
#endif
/* 工具面板：属性检查器、日志控制台 */
/* ------------------------------------------------------------------------ */

/* 属性检查器：折叠分组中的带标签行，左侧为标签列
 * （拖动两列之间的线可调整其宽度），右侧为编辑器。
 * 每行的值变化时返回 true。分组在下一个分组或
 * cui_inspector_end 处结束。
 *
 *     static bool transform_open = true;
 *     if (cui_inspector_begin(ui, "props")) {
 *         if (cui_inspector_group(ui, "Transform", &transform_open)) {
 *             cui_prop_vec3(ui, "Position", pos);
 *             cui_prop_float(ui, "Scale", &scale, .min = 0.01f, .max = 100, .step = 0.01f);
 *         }
 *         cui_inspector_end(ui);
 *     }
 *
 * 数字行为拖拽字段：左右拖动字段或其标签（Shift 精细
 * 步进），点击输入，方向键步进。这些行也可在检查器之外
 * 使用。 */
typedef struct cui_inspector_opts {
    int _;
    cui_size width;            /* 默认填充 */
    float label_width;         /* 初始标签列宽，单位为点，默认为宽度的 38% */
} cui_inspector_opts;
CUI_API bool cui_inspector_begin_ex(cui_ctx *ui, const char *id, const cui_inspector_opts *opts);
CUI_API void cui_inspector_end(cui_ctx *ui);
/* 折叠分组的表头。仅当返回 true 时构建其行（分组动画
 * 关闭期间仍为 true）。open 可为 NULL，表示不折叠的普通
 * 区段。 */
CUI_API bool cui_inspector_group(cui_ctx *ui, const char *title, bool *open);

typedef struct cui_prop_opts {
    int _;
    float min, max;            /* 数字行和向量行的范围；两者都为 0 表示无界 */
    float step;                /* 拖动和方向键步长，默认为范围的 1/100（无界时为 0.1） */
    const char *format;        /* printf 格式，默认由步长决定（0.01 时为 "%.2f"） */
    const char *suffix;        /* 值之后的单位，例如 "px" 或 "deg" */
    const char *placeholder;   /* 文本行 */
    const char *tooltip;       /* 显示在标签上 */
    bool disabled;
    bool checkbox;             /* 布尔行：用复选框代替开关 */
} cui_prop_opts;
CUI_API bool cui_prop_float_ex(cui_ctx *ui, const char *label, float *value, const cui_prop_opts *opts);
CUI_API bool cui_prop_int_ex(cui_ctx *ui, const char *label, int *value, const cui_prop_opts *opts);
CUI_API bool cui_prop_text_ex(cui_ctx *ui, const char *label, char *buf, size_t cap, const cui_prop_opts *opts);
CUI_API bool cui_prop_bool_ex(cui_ctx *ui, const char *label, bool *value, const cui_prop_opts *opts);
CUI_API bool cui_prop_enum_ex(cui_ctx *ui, const char *label, const char *const *items, int count, int *index, const cui_prop_opts *opts);
/* 一个色块和十六进制值，点击打开取色器。 */
CUI_API bool cui_prop_color_ex(cui_ctx *ui, const char *label, cui_color *value, const cui_prop_opts *opts);
/* 紧凑并排的 X、Y（Z、W）拖拽字段；value 存放 2、3 或 4 个浮点数。 */
CUI_API bool cui_prop_vec_ex(cui_ctx *ui, const char *label, float *value, int components, const cui_prop_opts *opts);

/* 日志控制台。存储由应用持有：给 cui_log_init 一个行记录
 * 数组和一个存放文本的字节缓冲区。追加从不分配；两者之一
 * 满时丢弃最旧的行（环形缓冲区）。长于文本缓冲区的行
 * 会被截断以适应。
 *
 *     static cui_log_line lines[4096];
 *     static char text[256 * 1024];
 *     static cui_log_buffer log;
 *     cui_log_init(&log, lines, 4096, text, sizeof text);
 *     log.now = seconds_since_start();             // optional timestamp source
 *     cui_log_append(&log, CUI_LOG_WARN, "Shader %s took %d ms", name, ms);
 *     ...
 *     cui_log_view(ui, "log", &log, .height = 320, .timestamps = true);
 *
 * 每次追加是一行：末尾的换行被去掉，其他控制
 * 字符显示为空格。视图维护自己的过滤、搜索、跟随
 * 和选择状态（匹配行的小索引，每个行槽最多一条
 * 记录，随上下文释放）。 */
typedef enum cui_log_level { CUI_LOG_TRACE = 0, CUI_LOG_DEBUG, CUI_LOG_INFO, CUI_LOG_WARN, CUI_LOG_ERROR, CUI_LOG_LEVEL_COUNT } cui_log_level;
typedef struct cui_log_line {
    uint32_t offset;           /* 行的文本在缓冲区 `text` 中的起始位置 */
    uint32_t len;              /* 文本字节数，不含结束符 */
    double time;               /* 追加时使用的时间戳，单位为秒 */
    uint8_t level;             /* 一个 `cui_log_level` */
} cui_log_line;
typedef struct cui_log_buffer {
    double now;                /* 赋给下一条追加行的时间戳（秒） */
    /* 以下内容由 cui_log_* 管理；读取它，不要写入 */
    cui_log_line *lines;       /* 传给 `cui_log_init` 的行记录 */
    int line_cap;              /* `lines` 可容纳的记录数 */
    char *text;                /* 传给 `cui_log_init` 的字节，存放各行的文本 */
    uint32_t text_cap;         /* `text` 的字节大小 */
    int first, count;          /* 行的环形缓冲：最旧的记录及其数量 */
    uint32_t text_end;         /* 下一条行的文本写入位置 */
    uint64_t total;            /* 累计追加的行数；缓冲区中的第 i 行编号为 total - count + i */
    int level_count[CUI_LOG_LEVEL_COUNT];   /* 缓冲区中各级别的行数，按 `cui_log_level` 索引 */
} cui_log_buffer;
CUI_API void cui_log_init(cui_log_buffer *buf, cui_log_line *lines, int line_cap, char *text, size_t text_cap);
CUI_API void cui_log_append(cui_log_buffer *buf, cui_log_level level, const char *fmt, ...) CUI_PRINTF(3, 4);
CUI_API void cui_log_appendv(cui_log_buffer *buf, cui_log_level level, const char *fmt, va_list ap);
/* 追加 len 字节（-1：直到结束符），并盖上 time 时间戳。 */
CUI_API void cui_log_append_text(cui_log_buffer *buf, cui_log_level level, double time, const char *text, int len);
CUI_API void cui_log_clear(cui_log_buffer *buf);
/* 第 i 行（0 = 最旧），越界时返回 NULL。*text 以结束符结尾（长度为 len 字节）。 */
CUI_API const cui_log_line *cui_log_get(const cui_log_buffer *buf, int i, const char **text);

typedef struct cui_log_view_opts {
    int _;
    cui_size width;            /* 默认填充 */
    float height;              /* 默认 320；负数表示填满空间 */
    bool timestamps;           /* 以 HH:MM:SS.mmm 显示每行的时间 */
    bool no_toolbar;           /* 仅显示行 */
    float size;                /* 字号，默认 12 */
} cui_log_view_opts;
/* 工具栏：级别过滤、可过滤并高亮匹配项的搜索字段、
 * Follow（保持最新一行在视图中；向上滚动会关闭，到达
 * 底部会重新开启）、Copy（选中的行，或所有显示的行）和 Clear。
 * 点击一行将其选中，Shift+点击选择范围；列表聚焦时，
 * 方向键移动，Shift+方向键扩展，Ctrl+A 全选，Ctrl+C 复制，Esc
 * 清除选择，End 重新跟随。 */
CUI_API void cui_log_view_ex(cui_ctx *ui, const char *id, cui_log_buffer *buf, const cui_log_view_opts *opts);

/* ---- 终端 ---- */
/* 终端：带 ANSI 颜色的程序输出，下方为带提示符和历史记录的
 * 输入行，适用于控制台、REPL 和构建工具。输出写入你持有的
 * 缓冲区（追加从不分配；满时丢弃最旧的行），并在
 * 到达时解析：\n 开始一行，\r 回到行首
 * （进度条原地重绘），\t、\b，以及 ESC [ ... m 设置
 * 颜色和样式（16 色、256 色和 24 位；粗体、暗淡、斜体、
 * 下划线、反显）。其他转义序列被跳过。
 *
 *     static char text[512 * 1024]; static cui_terminal_line lines[8192];
 *     static cui_terminal_buffer term;
 *     cui_terminal_init(&term, text, sizeof text, lines, 8192);    // once
 *     cui_terminal_write(&term, output, n);                          // as output arrives
 *     cui_terminal_result r = cui_terminal(ui, "term", &term, .height = 360);
 *     if (r.command) run_command(r.command);                         // echoed for you
 *
 * 长行会折行。视图跟随最新一行，直到你向上滚动。
 * 拖动选择，Ctrl+C 复制选区（无选区时改为设置
 * r.interrupt），Ctrl+L 清屏，上下键翻阅历史，点击
 * 输出区会把键盘焦点置于输入行。设了 `complete` 时，Tab
 * 由输入行自己吃掉（补全或什么都不做），不会把焦点
 * 切到别的控件。只绘制视图内的行。
 * 文本从左到右，每个字符一个单元格。 */
typedef struct cui_terminal_line {
    uint32_t offset;           /* 行的字节在缓冲区 `text` 中的起始位置 */
    uint32_t len;              /* 行的字节数，含其颜色序列 */
    uint32_t cols;             /* 折行前该行占用的字符单元格数 */
} cui_terminal_line;
typedef struct cui_terminal_buffer {
    /* 由 cui_terminal_* 管理；读取它，不要写入 */
    char *text;                /* 传给 `cui_terminal_init` 的字节，存放各行及其颜色序列 */
    uint32_t text_cap;         /* `text` 的字节大小 */
    cui_terminal_line *lines;  /* 传给 `cui_terminal_init` 的行记录 */
    int line_cap;              /* `lines` 可容纳的记录数；缓冲区不可用时为 0 */
    int first, count;          /* 行的环形缓冲；最后一行仍在写入 */
    uint32_t end;              /* 下一个字节的写入位置 */
    uint64_t total;            /* 累计开始的行数 */
    uint8_t mode;              /* 解析器：文本、转义、CSI 或 OSC */
    uint8_t seq_n;             /* 目前已读取的 `seq` 字节数 */
    char seq[30];              /* 正在读取的转义序列，使一次写入可以将其拆分 */
    bool cr;                   /* 已见到 \r：下一个字符从行首重新开始 */
} cui_terminal_buffer;
CUI_API void cui_terminal_init(cui_terminal_buffer *t, char *text, size_t text_cap, cui_terminal_line *lines, int line_cap);
CUI_API void cui_terminal_write(cui_terminal_buffer *t, const char *data, int len);   /* len 为 -1：直到结束符 */
CUI_API void cui_terminal_printf(cui_terminal_buffer *t, const char *fmt, ...) CUI_PRINTF(2, 3);
CUI_API void cui_terminal_clear(cui_terminal_buffer *t);
typedef struct cui_terminal_opts {
    int _;
    cui_size width;            /* 默认填充 */
    float height;              /* 默认 320；负数表示填满空间 */
    float size;                /* 字号，默认 13 */
    const char *prompt;        /* 默认 "$ " */
    bool no_input;             /* 仅输出 */
    /* Tab 补全。输入行有焦点、且按了不带修饰键的 Tab 时调用一次：把补全后的
     * 整行写进 out（cap 字节，超了就截断），返回 true 表示输入行该换成它。
     * 返回 false 或写回原样时 Tab 照常交给焦点切换，所以"这一处没有候选"不用
     * 自己判断，交回去就行。
     *
     * 想在补全时顺便列出候选，直接往 t 里写（此刻还没开始画，安全）；多个
     * 候选时把它们的公共前缀写进 out 是终端的惯例，调用方自己决定。
     * 回调在界面线程里被调用，与其它 Lua/宿主状态无关。 */
    bool (*complete)(void *user, cui_terminal_buffer *t, const char *line, char *out, size_t cap);
    void *complete_user;
    /* 输入行暂时不可用（上一条命令还在跑）。置位时输入行不接受键入/粘贴/
     * Enter、也不触发 Tab 补全，但**仍然可聚焦**——Ctrl+C 要能送到组件，
     * 否则"锁住输入"会把唯一的中断手段也一起锁掉。
     * 与 `no_input` 的区别是它保留这一行，只是空着或显示 `locked_text`。 */
    bool input_locked;
    /* 锁住时显示在输入行的文本（灰字、只读、无插入符）。调用方通常传"正在
     * 跑的那条命令"，用户一眼能看到卡在什么上面；为 NULL 时只显示占位提示。 */
    const char *locked_text;
} cui_terminal_opts;
typedef struct cui_terminal_result {
    const char *command;       /* 输入的行（Enter），已回显；仅本帧有效 */
    bool interrupt;            /* 无选中内容时的 Ctrl+C */
} cui_terminal_result;
CUI_API cui_terminal_result cui_terminal_ex(cui_ctx *ui, const char *id, cui_terminal_buffer *t, const cui_terminal_opts *opts);

/* ---- Emoji ----
 * 彩色 emoji 来自 emoji 字体：系统的（cui_emoji_font_load_system，未加载
 * 任何字体时选择器会自行调用）或应用自带的。位图彩色
 * 字体（macOS 上的 sbix、Linux 和 Android 上的 CBDT）和层叠字体（COLR 版本 0，
 * 如 Windows 上）都可被读取，单色 emoji 的普通轮廓字体
 * 也一样。带肤色、组合人物和旗帜的序列通过字体的连字
 * 查询。大字体按需从文件读取，而非整体加载。绘制过的
 * emoji 保存在一个纹理中复用。 */
CUI_API bool cui_emoji_font_load_file(cui_ctx *ui, const char *path);
CUI_API bool cui_emoji_font_load_memory(cui_ctx *ui, const void *data, size_t size, bool copy);
CUI_API bool cui_emoji_font_load_system(cui_ctx *ui);
CUI_API bool cui_emoji_supported(cui_ctx *ui, const char *utf8, int len);   /* 字体（或平台）可以绘制它 */
CUI_API void cui_draw_emoji(cui_ctx *ui, const char *utf8, int len, cui_rect r);
CUI_API void cui_emoji(cui_ctx *ui, const char *utf8, float size);           /* 作为组件的单个 emoji */

/* emoji 选择器：搜索、带标签页的分组、最近使用的 emoji、肤色，
 * 以及带名称的预览。返回本帧选中的 emoji（UTF-8，有效至下一帧），
 * 否则返回 NULL。把它放进气泡浮层即可从按钮打开。 */
typedef struct cui_emoji_picker_opts {
    int _;
    cui_size width;                   /* 默认最多 360 */
    float height;                     /* 网格；默认 280 */
    float size;                       /* emoji 大小；默认 26 */
    char *recent;                     /* 最近使用的 emoji 缓冲区，在此读取和更新，以便应用保存；`NULL` 表示保存在选择器内部 */
    size_t recent_cap;                /* `recent` 缓冲区的字节大小；其中存放最近使用的 emoji，最新的在前，以空格分隔 */
    int *tone;                        /* 肤色，0（无）到 5（深色），由应用保存 */
    const char *placeholder;          /* "Search emoji" */
    const char *empty_text;           /* "No emoji found" */
    const char *hint;                 /* 没有可预览内容时的预览区："Pick an emoji" */
    const char *const *group_names;   /* 10 个名称：先是最近使用，然后是 Unicode 的九个分组 */
    bool no_search;                   /* 隐藏搜索字段 */
    bool no_preview;                  /* 隐藏底部显示悬停 emoji 及其实名称的那一行 */
    bool no_tone;                     /* 隐藏肤色按钮 */
} cui_emoji_picker_opts;
CUI_API const char *cui_emoji_picker_ex(cui_ctx *ui, const char *id, const cui_emoji_picker_opts *opts);
#define cui_emoji_picker(ui, id, ...) cui_emoji_picker_ex((ui), (id), CUI__OPTS(cui_emoji_picker_opts, __VA_ARGS__))

/* ---- 十六进制查看器 ---- */

/* 十六进制查看器：偏移、十六进制字节以及相同字节的 ASCII 显示，
 * 使用等宽字体，适用于二进制工具、模拟器和调试器。字节由你
 * 持有（在调用期间读取，从不保留），选区可选地也由你
 * 持有：
 *
 *     static cui_hex_selection sel;
 *     static const cui_hex_range marks[] = {
 *         { 0, 8, CUI_TONE_INFO, "PNG signature" },
 *         { 8, 25, CUI_TONE_VIOLET, "IHDR chunk" },
 *     };
 *     cui_hex_result r = cui_hex_view(ui, "hex", file, file_size, &sel,
 *                                     .base = 0x80000000u, .ranges = marks, .range_count = 2);
 *     if (r.selection_changed) show_inspector(file + sel.start, sel.length);
 *
 * 只构建视图内的行，因此数兆字节的文件滚动起来与短文件
 * 一样快（滚动位置以行保存，所以超大文件也保持
 * 精确）。每行 16 字节（用 bytes_per_row 可为 8 或 32），每 8 字节有一个
 * 小间隔。视图过窄时依次降为每行更少字节
 * （最少 8），然后隐藏 ASCII 列，然后收紧边距，
 * 然后每行显示 4 字节；它从不横向滚动。悬停某个字节会在两列中标记它，
 * 位于高亮范围内的字节会以提示气泡显示该范围的标签。
 *
 * 点击字节将其选中，拖动或 Shift+点击选择范围。视图
 * 聚焦时：方向键移动光标字节，Shift+方向键扩展，Page Up/Down
 * 按屏移动，Home/End 到行首/行尾，Ctrl+Home/End
 * 到数据首/尾，Ctrl+A 全选，Esc 清除
 * 选区。Ctrl+C 以十六进制复制选区（"89 50 4E 47"），
 * Ctrl+Shift+C 以 ASCII 复制（其他字节为 '.'），最多 4 MiB 字节。
 *
 * 设置 .edit 后视图可编辑：输入十六进制数字会覆盖光标处的
 * 字节，先高位后低位，然后继续前移。编辑从不改变大小。 */
typedef struct cui_hex_range {
    size_t offset, length;
    cui_tone tone;             /* 为范围的背景着色 */
    const char *label;         /* 范围的提示气泡；可为 NULL */
} cui_hex_range;
/* 选中的字节。length 为 0 表示未选中任何内容；cursor 是按键
 * 移动的起始字节，也是选区的一端。可在代码中直接设置它
 * 以建立选区。 */
typedef struct cui_hex_selection {
    size_t start;              /* 第一个选中字节的偏移 */
    size_t length;             /* 选中的字节数；0 表示未选中任何内容 */
    size_t cursor;             /* 按键移动的起始字节；选区的一端 */
} cui_hex_selection;
typedef struct cui_hex_view_opts {
    int _;
    cui_size width;            /* 默认填充 */
    float height;              /* 默认：按行数，最多 320；负数表示填满空间 */
    uint64_t base;             /* 偏移列中为字节 0 显示的地址 */
    int bytes_per_row;         /* 8、16（默认）或 32 */
    const cui_hex_range *ranges;   /* 要高亮的字节范围，每个带色调和提示气泡标签 */
    int range_count;           /* `ranges` 中的条目数，按顺序绘制，靠后的在上层 */
    uint8_t *edit;             /* 用于显示和覆盖的可写字节，代替 data（通常为同一块内存）；NULL 表示只读 */
    bool no_ascii;             /* 隐藏 ASCII 列 */
    bool no_header;            /* 隐藏列头（00 01 .. 0F） */
    float size;                /* 字号，默认 12 */
} cui_hex_view_opts;
typedef struct cui_hex_result {
    cui_hex_selection selection;   /* 本帧之后的选区（传入 *sel 时与其相同） */
    bool selection_changed;        /* 由指针、按键或 cui_hex_view_goto 触发 */
    bool edited;                   /* 本帧 .edit 中的字节被覆盖 */
    size_t edit_offset;            /* 配合 `edited`：本帧被覆盖的第一个字节的偏移 */
    size_t edit_length;            /* 配合 `edited`：从 `edit_offset` 到最后一个被覆盖字节的字节数 */
    int64_t hovered;               /* 指针下的字节，或 -1 */
    bool copied;                   /* Ctrl+C 或 Ctrl+Shift+C 将选区放入剪贴板 */
} cui_hex_result;
/* sel 可为 NULL：此时视图自行保存选区。 */
CUI_API cui_hex_result cui_hex_view_ex(cui_ctx *ui, const char *id, const uint8_t *data, size_t size, cui_hex_selection *sel, const cui_hex_view_opts *opts);
/* 跳转到偏移：视图下一帧会把光标移到 offset，该字节
 * 成为选区并滚动到视野中（原先不可见时滚到中间）。
 * 把一个 "Go to" 字段接到它上面；每帧调用是安全的。 */
CUI_API void cui_hex_view_goto(cui_ctx *ui, const char *id, size_t offset);
/* ---- 火焰图 ---- */

/* 火焰图 / 性能分析时间线：时间从左到右，调用深度从上到
 * 下（第 d 行放置深度为 d 的跨度）。跨度、视图和
 * 选区由你持有；组件平移和缩放 *view 并写入 *selected。
 *
 *     static cui_flame_view view;              (zeroed: fits every span)
 *     static int selected = -1;
 *     cui_flame_sort(spans, count);            (once, after recording)
 *     cui_flame_result r = cui_flame_graph(ui, "profile", spans, count, &view, &selected);
 *     if (r.selection_changed && selected >= 0) show_details(&spans[selected]);
 *
 * 时间为秒（任意起点；标尺从最早的跨度算起）。
 * 跨度必须按深度、再按起点排序（cui_flame_sort 会完成），
 * 同一深度的跨度不得重叠：子跨度位于父跨度之内。只
 * 访问视图内的跨度（每行二分查找），因此 10 万个跨度的采集
 * 也能保持流畅；窄于一个像素的跨度合并为一段中性色。
 * 跨度只需在调用期间有效。color_key 决定颜色
 * （0：由名称哈希得出），因此同一函数保持其颜色。
 *
 * 鼠标：滚轮以指针为中心缩放，Shift+滚轮或横向滚动
 * 平移，拖动平移（横向，深层堆栈时也可上下）。点击选中
 * 一个跨度（点击空白清除），双击缩放到适配它（在空白处：
 * 适配全部）。悬停显示提示气泡：名称、时长及其占
 * 父级的比例（深度 0 时为占视图的比例）。
 * 聚焦时的按键：左/右移到该行的上一个/下一个跨度，
 * 上移到父级，下移到第一个子级（视图跟随）；Shift+左/
 * 右平移；+ 和 - 缩放；Enter 或 Space 缩放到选区；Home 或 F
 * 适配全部；Esc 适配全部，已适配时清除
 * 选区。缩放到跨度和适配都会带动画（减少动态
 * 效果时直接跳变）。不包含：聚合（合并调用树）火焰图
 * 模式。 */
typedef struct cui_flame_span {
    const char *name;          /* 放得下时绘制在跨度内，同时也显示在其提示气泡中 */
    double start, end;         /* 秒，end >= start */
    int depth;                 /* 行，0 = 顶部 */
    uint32_t color_key;        /* 0：由名称哈希得出 */
} cui_flame_span;
typedef struct cui_flame_view {
    double start, end;         /* 可见时间范围；end <= start 时适配所有跨度 */
    float scroll;              /* 顶部滚出的行数，单位为点 */
} cui_flame_view;
typedef struct cui_flame_opts {
    int _;
    cui_size width;            /* 默认填充 */
    float height;              /* 默认：适配行（最多 360） */
    float row_height;          /* 默认 20 */
    double min_range;          /* 最深缩放，单位为秒，默认 1e-8 */
} cui_flame_opts;
typedef struct cui_flame_result {
    bool selection_changed;    /* *selected 发生变化（点击或按键） */
    bool view_changed;         /* *view 发生变化（缩放、平移、适配、动画） */
    int hovered;               /* 指针下的跨度，或 -1 */
    int zoomed;                /* 本帧缩放到其上的跨度（双击、Enter），或 -1 */
} cui_flame_result;
/* selected：span 数组中的索引，无选中时为 -1（可为 NULL）。 */
CUI_API cui_flame_result cui_flame_graph_ex(cui_ctx *ui, const char *id, const cui_flame_span *spans, int count,
                                            cui_flame_view *view, int *selected, const cui_flame_opts *opts);
/* 按图所需顺序对跨度排序：先按深度，再按起点（相同时
 * 较长的在前）。 */
CUI_API void cui_flame_sort(cui_flame_span *spans, int count);
/* 某个跨度在最近一帧中绘制的位置，单位为点（不在视图内时
 * 尺寸为零）。flame 是图的 id：调用后立即取 cui_last_id(ui)。 */
CUI_API cui_rect cui_flame_span_rect(cui_ctx *ui, cui_id flame, const cui_flame_span *span);
/* ---- 曲线与渐变编辑器 ---- */

/* 曲线编辑器：绘图上的关键帧，用于缓动、动画时序和
 * 响应曲线。关键帧数组由你持有并按 x 排序；编辑器就地编辑
 * 它们（移动、手柄、模式、增删），并在结果中报告所做
 * 操作，这样你在每个关键帧旁保存的数据可以跟随：
 *
 *     static cui_curve_key ease[8] = { { 0, 0 }, { 0.42f, 0.1f }, { 1, 1 } };
 *     static int n = 3, sel = -1;
 *     cui_curve_result r = cui_curve_editor(ui, "ease", ease, &n, 8, .selected = &sel);
 *     if (r.added >= 0) insert_my_data(r.added);
 *     if (r.removed >= 0) remove_my_data(r.removed);
 *     ...
 *     float y = cui_curve_eval(ease, n, t);   (the same curve the editor draws)
 *
 * 关键帧的模式决定从它出发的线段：SMOOTH 和 FREE 为
 * 三次贝塞尔，LINEAR 为直线，STEP 保持该关键帧的值直到
 * 下一个关键帧。SMOOTH 关键帧自行计算切线（不过冲，两端和
 * 峰值处平坦）；FREE 关键帧使用其手柄，手柄以曲线单位
 * 相对于关键帧（in_dx <= 0，out_dx >= 0），并会缩短到
 * 相邻关键帧，使曲线不会回折。LINEAR 或 STEP 关键帧的
 * 入射线段以自动切线到达。第一个关键帧之前
 * 曲线保持第一个值，最后一个关键帧之后保持最后一个值。
 *
 * 拖动关键帧移动它（x 保持在其相邻关键帧之间，两轴都在
 * 范围内）；拖动选中关键帧的手柄（SMOOTH 关键帧会变为 FREE）；
 * Shift 或 `snap` 使拖动吸附到网格。双击空白处
 * 添加关键帧（点击靠近曲线时落在曲线上），Delete 或 Backspace 删除
 * 选中的关键帧（不少于两个）。关键帧可聚焦：Tab 在它们之间
 * 移动，方向键微调（Shift 精细步进）。悬停显示
 * 指针处的值。绘图下方的一行设置选中关键帧的
 * 模式和精确位置（编辑器较窄时其字段纵向堆叠）。 */
typedef enum cui_curve_mode {
    CUI_CURVE_SMOOTH = 0,      /* 自动切线 */
    CUI_CURVE_FREE,            /* 关键帧自身的手柄 */
    CUI_CURVE_LINEAR,          /* 到下一个关键帧的直线 */
    CUI_CURVE_STEP             /* 保持该值直到下一个关键帧 */
} cui_curve_mode;
typedef struct cui_curve_key {
    float x;                   /* 沿水平轴的位置，单位为曲线单位（时间线轨道中为秒） */
    float y;                   /* 关键帧处曲线的值 */
    float in_dx, in_dy;        /* 指向前一个关键帧的手柄，相对于该关键帧（FREE） */
    float out_dx, out_dy;      /* 指向下一个关键帧的手柄，相对于该关键帧（FREE） */
    uint8_t mode;              /* cui_curve_mode */
} cui_curve_key;
typedef struct cui_curve_opts {
    int _;
    float x_min, x_max;        /* 绘图范围；两者都为 0 表示 0..1。关键帧保持在其中 */
    float y_min, y_max;        /* 两者都为 0 表示 0..1；在上方和下方留出过冲空间 */
    cui_size width;            /* 默认填充 */
    float height;              /* 绘图高度，默认 220 */
    const char *x_format, *y_format;   /* 标签和读数的 printf 格式，默认由网格步长决定 */
    const char *x_label, *y_label;     /* 读数名称，默认 "X" 和 "Y"（例如 "Time"、"Value"） */
    int *selected;             /* 选中的关键帧或 -1，由你保存；NULL 表示保存在编辑器内部 */
    bool snap;                 /* 拖动始终吸附到网格（否则需按住 Shift） */
    bool show_playhead;        /* x = playhead 处的标记 */
    float playhead;            /* 播放头标记的 x，设置 `show_playhead` 时绘制 */
} cui_curve_opts;
typedef struct cui_curve_result {
    bool changed;              /* 关键帧移动、手柄或模式改变，或关键帧被增删 */
    int added;                 /* 本帧添加的关键帧索引，或 -1 */
    int removed;               /* 被删除关键帧原来的索引，或 -1 */
    int selected;              /* 选中的关键帧，或 -1 */
    bool hovered;              /* 指针位于绘图上： */
    float hover_x, hover_y;    /* 其下的 x 及该处曲线的值 */
} cui_curve_result;
CUI_API cui_curve_result cui_curve_editor_ex(cui_ctx *ui, const char *id, cui_curve_key *keys, int *count, int capacity, const cui_curve_opts *opts);
/* x 处曲线的值：与编辑器绘制的完全一致。keys 按 x 排序。 */
CUI_API float cui_curve_eval(const cui_curve_key *keys, int count, float x);

/* 渐变编辑器：棋盘格上的色标渐变（以便显示 alpha），
 * 下方为色标。色标由你持有；编辑器就地编辑它们
 * 并保持按位置排序。拖动色标移动它（可以越过相邻
 * 色标），把它拖离渐变条或按 Delete 可删除（不少于
 * 两个），点击渐变条或空白轨道可用该处的颜色添加色标。
 * 双击色标（或聚焦时按 Enter）打开取色器；渐变条下方的
 * 一行显示选中色标的颜色、位置和不透明度。色标可聚焦：
 * Tab 在它们之间移动，左右键微调（Shift 精细步进）。 */
typedef struct cui_gradient_stop {
    float pos;                 /* 沿渐变条的位置，0..1 */
    cui_color color;
} cui_gradient_stop;   /* pos 0..1 */
typedef struct cui_gradient_opts {
    int _;
    cui_size width;            /* 默认填充 */
    float height;              /* 渐变条高度，默认 28 */
    int *selected;             /* 选中的色标，由你保存；NULL 表示保存在编辑器内部 */
} cui_gradient_opts;
typedef struct cui_gradient_result {
    bool changed;              /* 色标移动、颜色改变，或被增删 */
    int added;                 /* 本帧添加的色标索引，或 -1 */
    int removed;               /* 被删除色标原来的索引，或 -1 */
    int selected;              /* 选中的色标 */
} cui_gradient_result;
CUI_API cui_gradient_result cui_gradient_editor_ex(cui_ctx *ui, const char *id, cui_gradient_stop *stops, int *count, int capacity, const cui_gradient_opts *opts);
/* t 处的颜色：与渐变条显示的完全一致（各通道包括 alpha
 * 在 sRGB 中于两侧色标之间插值；两端之外延续
 * 首尾色标的颜色）。 */
CUI_API cui_color cui_gradient_eval(const cui_gradient_stop *stops, int count, float t);

/* ---- 创意控件 ---- */

/* 状态标签：一个图标、一个标签和按状态着色的填充，用于表格单元格、卡片
 * 表头或标签组。"In progress" 会缓慢转动其虚线环（减少动态效果时
 * 保持静止）。标签为 NULL 时显示状态的英文名称。
 *
 *     cui_status_tag(ui, "Failed", CUI_TAG_FAILED);
 *     if (cui_status_tag(ui, name, CUI_TAG_CUSTOM, .icon = CUI_ICON_TAG, .tone = CUI_TONE_TEAL, .removable = true)) remove(name);
 */
typedef enum cui_tag_status {
    CUI_TAG_PENDING = 0, CUI_TAG_IN_PROGRESS, CUI_TAG_SUBMITTED, CUI_TAG_IN_REVIEW,
    CUI_TAG_SUCCESS, CUI_TAG_FAILED, CUI_TAG_EXPIRED,
    CUI_TAG_CUSTOM             /* 仅使用你的 `icon` 和 `tone` */
} cui_tag_status;
typedef struct cui_status_tag_opts {
    int _;
    cui_control_size size;     /* CUI_SIZE_SM 高 24 点，用于表格和标签组；默认 30 */
    bool removable;            /* 标签变为按钮，悬停时显示 x：点击时调用返回 true，或在 Enter、Delete 或 Backspace 时返回 true */
    const char *icon;          /* 代替状态的图标 */
    cui_tone tone;             /* 代替状态的颜色；0 表示保留原色（CUI_TAG_CUSTOM 为灰色） */
    const char *id;            /* 两个可删除标签同名时的标识 */
} cui_status_tag_opts;
CUI_API bool cui_status_tag_ex(cui_ctx *ui, const char *label, cui_tag_status status, const cui_status_tag_opts *opts);

/* 比例滑块：把一个整体分成两个有名称的部分，中间有可拖动的条。
 * *ratio 是第一部分所占比例，0..1。两个名称和百分比都保持可读：
 * 当某部分会窄到放不下它们时，分割就此停止。方向键移动一步（Shift：
 * 十步），Home 和 End 到达极限。
 *
 *     cui_ratio_slider(ui, "COFFEE", "MILK", &coffee, .tone = CUI_TONE_WARNING);
 */
typedef struct cui_ratio_slider_opts {
    int _;
    cui_tone tone;             /* 第一部分的颜色；0 使用强调色 */
    float step;                /* 方向键步长（以比例计），默认 0.01（百分之一） */
    float height;              /* 默认 52 */
    cui_size width;            /* 默认填充 */
    bool disabled;
} cui_ratio_slider_opts;
CUI_API bool cui_ratio_slider_ex(cui_ctx *ui, const char *first, const char *second, float *ratio, const cui_ratio_slider_opts *opts);

/* 以下控件位于控件槽中：一个圆角面板，标签在左，
 * 值在右，控件在其下方。`plain` 去掉面板，保留
 * 标签行和控件。以 "##" 开头的标签不显示标签行。
 * 接受操作按钮的控件返回以下标志： */
enum { CUI_WELL_CHANGED = 1, CUI_WELL_ACTION = 2 };   /* 值发生变化；操作按钮被按下 */

/* 渐变滑块：轨道本身就是取值的滑块（色相轮、白平衡
 * 色温、棋盘格上的不透明度，或你自己的色标），滑块头填充其
 * 下方的颜色。轨道之后可选一个工具按钮（吸管）报告
 * 点击。按键行为同滑块。返回 CUI_WELL_* 标志。
 *
 *     cui_gradient_slider(ui, "Hue", &hue, 0, 360, .swatch = true);
 *     cui_gradient_slider(ui, "Opacity", &alpha, 0, 1, .track = CUI_GRADIENT_OPACITY, .color = brush);
 */
typedef enum cui_gradient_track { CUI_GRADIENT_HUE = 0, CUI_GRADIENT_TEMPERATURE, CUI_GRADIENT_OPACITY } cui_gradient_track;
typedef struct cui_gradient_slider_opts {
    int _;
    cui_gradient_track track;  /* 内置轨道，默认为色相轮；设置 `stops` 时忽略 */
    const cui_gradient_stop *stops;  /* 你自己的轨道，位置 0..1 */
    int stop_count;
    cui_color color;           /* CUI_GRADIENT_OPACITY：渐入的颜色；未设置时：强调色 */
    cui_color *color_out;      /* 接收滑块头下方的颜色 */
    float step;                /* 吸附到从 min 起 step 的整数倍；0 = 连续 */
    const char *format;        /* 值的 printf 格式；色相默认 "%.0f°"，色温默认 "%.0f K"，不透明度为范围的百分比，色标为 "%.0f" */
    const char *value;         /* 标签右侧的文本，代替格式化后的值 */
    bool swatch;               /* 轨道之后一个使用滑块头下方颜色的圆点 */
    const char *tool;          /* 轨道之后按钮的图标，例如选择器；点击返回 CUI_WELL_ACTION */
    const char *tool_tooltip;  /* 工具按钮的名称 */
    bool tool_on;              /* 让工具按钮显示为按下，例如取色期间 */
    bool plain;                /* 不显示控件槽 */
    bool disabled;
} cui_gradient_slider_opts;
CUI_API int cui_gradient_slider_ex(cui_ctx *ui, const char *label, float *value, float min, float max, const cui_gradient_slider_opts *opts);

/* 步进滑块：几个带圆点标记的离散档位；滑块头吸附到每一档并在其间
 * 滑行。方向键移动一档，Home 和 End 到达两端。返回 CUI_WELL_* 标志。
 *
 *     cui_step_slider(ui, "Variations", &n, 1, 4, .tool = CUI_ICON_REFRESH_CW, .tool_tooltip = "Generate");
 */
typedef struct cui_step_slider_opts {
    int _;
    const char *const *labels; /* 每一档的名称，作为值显示：labels[*value - min] */
    const char *format;        /* 值的 printf 格式，默认 "%d" */
    const char *value;         /* 标签右侧的文本，代替该值 */
    const char *tool;          /* 轨道之后按钮的图标；点击返回 CUI_WELL_ACTION */
    const char *tool_tooltip;
    bool tool_on;
    bool plain;
    bool disabled;
} cui_step_slider_opts;
CUI_API int cui_step_slider_ex(cui_ctx *ui, const char *label, int *value, int min, int max, const cui_step_slider_opts *opts);

/* 调色板条：一行相连的色块（最多 16 个）。点击色块会锁定或
 * 解锁它，行后的洗牌按钮会重新生成未锁定的色块。指针下的
 * 色块会变宽并显示其十六进制代码。Tab 到达色块，左右键
 * 在它们之间移动，Space 或 Enter 锁定。锁定或颜色改变时
 * 返回 CUI_WELL_CHANGED，按下洗牌时返回 CUI_WELL_ACTION。
 *
 *     static uint32_t seed = 7;
 *     cui_palette_strip(ui, "Color palette", colors, locked, 5, .seed = &seed);
 */
typedef struct cui_palette_strip_opts {
    int _;
    uint32_t *seed;            /* 洗牌状态，由你持有：洗牌用它为未锁定的色块重新取色并推进它，因此相同的 seed 得到相同的颜色；NULL 表示仅报告按下 */
    const char *value;         /* 标签右侧的文本，例如 "Click a swatch to lock it" */
    bool no_shuffle;           /* 不显示洗牌按钮 */
    float height;              /* 默认 32 */
    bool plain;
} cui_palette_strip_opts;
CUI_API int cui_palette_strip_ex(cui_ctx *ui, const char *label, cui_color *colors, bool *locked, int count, const cui_palette_strip_opts *opts);

/* 宽高比选择器：每个选项绘制为按自身比例缩放的矩形，下方为其
 * 比例；可选一个虚线边框的 "Custom"。标签右侧的值是
 * 以像素为单位的尺寸。Tab 到达各选项，左右键在它们之间移动。
 *
 *     static const cui_aspect sizes[] = { { 1, 1 }, { 4, 3 }, { 16, 9 } };
 *     cui_aspect_picker(ui, "Aspect ratio", &pick, .ratios = sizes, .count = 3, .custom = true);
 */
typedef struct cui_aspect { int w, h; const char *label; } cui_aspect;   /* label 为 NULL 时显示 "w:h" */
typedef struct cui_aspect_picker_opts {
    int _;
    const cui_aspect *ratios;  /* 你的选项；NULL：1:1、4:5、3:2、16:9、9:16 和 21:9 */
    int count;
    bool custom;               /* 在分隔线后添加 "Custom" 选项；*index 等于选项数量时选中它 */
    const char *custom_label;  /* 默认 "Custom" */
    int base;                  /* 短边的像素值，用于标签右侧的尺寸；默认 1080，负数隐藏尺寸 */
    const char *value;         /* 标签右侧的文本，代替尺寸 */
    bool plain;
} cui_aspect_picker_opts;
CUI_API bool cui_aspect_picker_ex(cui_ctx *ui, const char *label, int *index, const cui_aspect_picker_opts *opts);

/* 带操作的选择字段：一个紧凑的分段选择，以及它所服务的
 * 操作的图标按钮（另存为 png、jpg 或 webp，然后下载）。返回 CUI_WELL_* 标志。
 *
 *     if (cui_option_action(ui, "Save as", formats, 3, &fmt, CUI_ICON_DOWNLOAD, .tooltip = "Download") & CUI_WELL_ACTION) save(fmt);
 */
typedef struct cui_option_action_opts {
    int _;
    const char *tooltip;       /* 操作按钮的名称 */
    bool action_on;            /* 让操作按钮显示为按下 */
    bool action_disabled;
    const char *value;         /* 标签右侧的文本 */
    bool plain;
} cui_option_action_opts;
CUI_API int cui_option_action_ex(cui_ctx *ui, const char *label, const char *const *items, int count, int *index, const char *icon, const cui_option_action_opts *opts);

/* 种子字段：以等宽字体显示的随机种子。骰子会摇出一个新种子，其
 * 数字滚动归位，锁将其固定（锁定时骰子不可用）。种子或
 * 锁变化时返回 CUI_WELL_CHANGED，摇动时返回 CUI_WELL_ACTION。
 *
 *     cui_seed_field(ui, "Seed", &seed, &fixed, .value = fixed ? "Same image every run" : "Random each run");
 */
typedef struct cui_seed_field_opts {
    int _;
    const char *value;         /* 标签右侧的文本 */
    const char *random_text;   /* 未锁定时字段中的模式词，默认 "random" */
    const char *fixed_text;    /* 锁定时的模式词，默认 "fixed" */
    bool plain;
} cui_seed_field_opts;
CUI_API int cui_seed_field_ex(cui_ctx *ui, const char *label, uint32_t *seed, bool *locked, const cui_seed_field_opts *opts);

/* ---- 时间线 ---- */

/* 时间线编辑器（摄影表）：左侧为轨道列表，顶部为时间标尺，
 * 每个轨道一行显示其关键帧（视频和音频轨道则为片段）。
 * 轨道、其关键帧和片段、播放头时间和选区由你持有；
 * 编辑器就地编辑它们并报告所做操作：
 *
 *     static cui_curve_key rot[32] = { { 0, 0 }, { 1, 30 }, { 2, 0 } };
 *     static bool rot_sel[32];                   (parallel to the keys)
 *     static cui_timeline_track tracks[] = {
 *         { "Hero", CUI_ICON_USER, 0 },
 *         { "Rotation", NULL, 1, .keys = rot, .key_count = 3, .key_capacity = 32, .key_selected = rot_sel },
 *     };
 *     static float t;
 *     cui_timeline_editor_result r = cui_timeline_editor(ui, "anim", tracks, 2, &t, .end = 4, .fps = 24);
 *     if (r.play_toggled) playing = !playing;    (you advance t while playing)
 *     float angle = cui_curve_eval(rot, tracks[1].key_count, t);
 *
 * 关键帧是曲线关键帧（x 为时间，单位秒，y 为值），因此轨道的
 * 数组可直接用于 cui_curve_editor 和 cui_curve_eval；模式决定
 * 标记：SMOOTH 和 FREE 为菱形，LINEAR 为圆形，STEP 为方形。
 * 关键帧保持按时间排序，且位于 start..end 之内。若某轨道之后的
 * 轨道更深，则它是分组：折叠箭头可收起它，其行把
 * 各轨道的关键帧显示为小标记。只访问视图内的行，
 * 也只搜索视图内的关键帧（二分查找），因此数千条
 * 轨道仍保持流畅。
 *
 * 鼠标：点击标尺或在其中拖动进行擦洗（吸附到帧）；点击
 * 关键帧选中它，Shift+点击追加，Ctrl+点击切换；在空白
 * 处拖动框选（Shift 或 Ctrl 追加到选区）；拖动
 * 选中的关键帧移动它们，按整帧移动（按住 Shift 自由移动）；
 * 双击某行在该处添加关键帧（落在曲线上，从而保持运动）；
 * 拖动片段移动它，拖动其两端裁剪；点击轨道名称
 * 选中其关键帧。滚轮以指针为中心缩放时间，Shift+滚轮或
 * 横向滚动平移，在轨道列表上滚动会滚动行，
 * 中键拖动可双向平移。悬停关键帧显示其时间和
 * 值。
 * 聚焦时的按键：左/右使播放头移动一帧（Shift：10 帧），
 * Alt+左/右移动选中的关键帧一帧（Shift：10 帧），上/下跳到
 * 上一个/下一个关键帧，Home/End 到起点/终点，Space 报告
 * 播放请求，Delete 或 Backspace 删除选中的关键帧和片段，Ctrl+A
 * 选中可见轨道上的所有关键帧，Esc 清除选区，F 适配
 * 整个序列（带动画，减少动态效果时直接跳变），+ 和 - 以
 * 播放头为中心缩放。播放头离开视图时视图会
 * 跟随。 */
typedef enum cui_timeline_ruler {
    CUI_TIMELINE_FRAMES = 0,   /* 帧号 */
    CUI_TIMELINE_SECONDS,      /* 1.5 s */
    CUI_TIMELINE_TIMECODE      /* 分:秒:帧（超过一小时也显示小时） */
} cui_timeline_ruler;
typedef struct cui_timeline_clip {
    float start, end;          /* 秒，end > start */
    float offset;              /* 片段在其媒体中的起始位置；裁剪起点会同步移动它 */
    const char *name;          /* 放得下时绘制在片段的条内，同时也显示在其提示气泡中 */
    bool selected;             /* 片段被选中：由点击设置和清除，由你保存 */
} cui_timeline_clip;
typedef struct cui_timeline_track {
    const char *name;          /* 显示在轨道列表和提示气泡中 */
    const char *icon;          /* 可选，位于名称之前 */
    int depth;                 /* 0 为顶层；其后更深的轨道属于它（一个分组） */
    bool collapsed;            /* 分组隐藏其轨道（其折叠箭头切换此状态） */
    bool muted, locked;        /* 由该行的按钮切换（.toggles）；锁定的轨道不可编辑 */
    uint8_t color;             /* 系列颜色 1..6；0 取所属分组的颜色，顶层则取下一个 */
    cui_curve_key *keys;       /* 按 x 排序：x 为时间（秒），y 为值（可为 NULL） */
    int key_count;             /* `keys` 中的关键帧数；增删关键帧时编辑器会改变它 */
    int key_capacity;          /* `keys` 的容量；已满（或为 0）时双击不会添加关键帧 */
    bool *key_selected;        /* 与 keys 平行，由你保存；NULL：关键帧会显示但不可选中 */
    cui_timeline_clip *clips;  /* 按起点排序，互不重叠（可为 NULL） */
    int clip_count;            /* `clips` 中的片段数；删除选中片段时会减小 */
} cui_timeline_track;
typedef struct cui_timeline_view {
    float start, end;          /* 可见时间范围；end <= start 时适配整个序列 */
    float scroll;              /* 顶部滚出的行数，单位为点 */
} cui_timeline_view;
typedef struct cui_timeline_editor_opts {
    int _;
    float start, end;          /* 序列时长（秒）；两者都为 0 表示 0..10 */
    float fps;                 /* 每秒帧数，默认 30：用于吸附、步进和帧标签 */
    int ruler;                 /* cui_timeline_ruler */
    cui_timeline_view *view;   /* NULL 表示保存在编辑器内部 */
    float *in, *out;           /* 播放范围：两者都设置时，标尺中出现可拖动的标记，范围外有阴影 */
    int *current_track, *current_key;   /* 最后点击或添加的关键帧，或 -1；由你保存（NULL：保存在编辑器内部） */
    cui_size width;            /* 默认填充 */
    float height;              /* 默认：适配所有轨道（最多 360） */
    float row_height;          /* 默认 26 */
    float track_width;         /* 轨道列表，默认 184；编辑器较窄时更窄（之后仅显示图标） */
    bool toggles;              /* 每个轨道上的隐藏和锁定按钮 */
    bool free_drag;            /* 拖动和擦洗不吸附到帧 */
} cui_timeline_editor_opts;
typedef struct cui_timeline_editor_result {
    bool changed;              /* 关键帧或片段移动、被增删，或轨道标志改变 */
    bool time_changed;         /* *time 发生移动（擦洗、点击标尺、按键） */
    bool scrubbing;            /* 播放头正在被拖动 */
    bool play_toggled;         /* Space：开始或停止播放 */
    bool selection_changed;    /* 本帧有按键或片段被选中或取消选中 */
    bool view_changed;         /* 可见时间范围或行滚动发生变化（缩放、平移、适配） */
    bool keys_moved;           /* 本帧选中的关键帧被移动（拖动或 Alt+方向键） */
    int added_track, added_key;  /* 本帧添加的关键帧（双击），或 -1 */
    int removed_keys, removed_clips;   /* 本帧删除的数量（Delete） */
    int clip_track, clip;      /* 本帧移动或裁剪的片段，或 -1 */
    int toggled;               /* 折叠、静音或锁定标志发生变化的轨道，或 -1 */
    int current_track;         /* 最后点击或添加的关键帧所在轨道，或 -1 */
    int current_key;           /* 该关键帧在其轨道中的索引，或 -1 */
    int hovered_track, hovered_key;    /* 指针下的关键帧，或 -1 */
} cui_timeline_editor_result;
/* time：播放头位置，单位为秒（可为 NULL）。 */
CUI_API cui_timeline_editor_result cui_timeline_editor_ex(cui_ctx *ui, const char *id, cui_timeline_track *tracks, int count,
                                                          float *time, const cui_timeline_editor_opts *opts);
#ifndef __cplusplus
#define cui_timeline_editor(ui, id, tracks, count, time, ...) \
    cui_timeline_editor_ex((ui), (id), (tracks), (count), (time), CUI__OPTS(cui_timeline_editor_opts, __VA_ARGS__))
#endif

/* ------------------------------------------------------------------------ */
/* 开发者工具 */
/* ------------------------------------------------------------------------ */

/* ---- 键值编辑器 ---- */

/* 成行的 key = value 键值对：HTTP 头、查询参数、环境变量。数组由你持有，组件就
 * 地编辑。复选框可开启或关闭某个键值对，在末尾空行输入即添加一对，x 删除一对。
 * 敏感值显示为圆点，点击眼睛图标可显示。重复使用的键，或含空格的键，会被标记。
 * 手机上每个键位于其值上方。只要有改动即返回 true。
 *
 *     static cui_kv_pair headers[16] = { { "Accept", "application/json", true } };
 *     static int n = 1;
 *     cui_kv_editor(ui, "headers", headers, &n, 16);
 */
typedef struct cui_kv_pair {
    char key[64];              /* 名称，例如 "Accept"；就地编辑 */
    char value[256];           /* 值，例如 "application/json"；就地编辑 */
    bool enabled;              /* 该键值对已启用；由其复选框切换 */
    bool secret;               /* 值显示为圆点，点击眼睛图标可显示；由锁按钮切换 */
} cui_kv_pair;
typedef struct cui_kv_editor_opts {
    int _;
    const char *key_placeholder;     /* 默认 "Key" */
    const char *value_placeholder;   /* 默认 "Value" */
    bool no_toggles;                 /* 不显示复选框：所有键值对均启用 */
    bool no_secrets;                 /* 不显示眼睛按钮 */
    bool read_only;
    bool no_auto_add;                /* 不自动追加尾部空行：由调用方用「追加」按钮显式增减行 */
    cui_size width;                  /* 默认填充 */
} cui_kv_editor_opts;
CUI_API bool cui_kv_editor_ex(cui_ctx *ui, const char *id, cui_kv_pair *pairs, int *count, int capacity, const cui_kv_editor_opts *opts);

/* ---- 问题面板 ---- */

/* 编译器和 linter 的诊断，按文件分组：错误、警告、提示和线索，各带位置、来源和
 * 代码。上方的开关按严重级别过滤（含计数），一个字段按文本过滤。文件的表头折叠
 * 其所在组。Up 和 Down 移动选中项，Left 和 Right 折叠与展开，Enter 或双击上报
 * `activated`（在该处打开文件）。只构建视野内的行，因此数千条诊断依然流畅。数组
 * 只需在调用期间有效。 */
typedef enum cui_severity { CUI_SEVERITY_ERROR = 0, CUI_SEVERITY_WARNING, CUI_SEVERITY_INFO, CUI_SEVERITY_HINT } cui_severity;
typedef struct cui_diagnostic {
    cui_severity severity;
    const char *message;             /* 该行的文本；悬停时显示完整消息 */
    const char *file;                /* 对行分组；NULL 或 "" 归入 "No file" */
    int line, column;                /* 从 1 开始；0 表示不显示 */
    const char *source;              /* "gcc"、"clang-tidy"……（可为 NULL） */
    const char *code;                /* "-Wunused-variable"……（可为 NULL） */
} cui_diagnostic;
typedef struct cui_problems_opts {
    int _;
    cui_size width;
    float height;
    bool no_toolbar;           /* 隐藏列表上方的严重级别开关和过滤字段 */
} cui_problems_opts;
typedef struct cui_problems_result {
    int selected;                    /* 选中的诊断，或 -1 */
    int activated;                   /* 本帧打开的诊断（Enter、双击），或 -1 */
    int shown;                       /* 通过过滤的诊断 */
} cui_problems_result;
CUI_API cui_problems_result cui_problems_ex(cui_ctx *ui, const char *id, const cui_diagnostic *diags, int count, const cui_problems_opts *opts);

/* ---- 流水线 ---- */

/* 一次 CI/CD 运行：阶段从左到右排列，每个阶段是一列作业，带其状态和耗时。阶段表
 * 头汇总其作业（失败、运行中、通过）。运行中的作业旋转。点击作业可获得其索引
 * （打开其日志）。低于 560 点时，阶段自上而下堆叠。 */
typedef enum cui_job_status { CUI_JOB_PENDING = 0, CUI_JOB_RUNNING, CUI_JOB_PASSED, CUI_JOB_FAILED, CUI_JOB_SKIPPED, CUI_JOB_CANCELED } cui_job_status;
typedef struct cui_pipeline_job {
    const char *name;                /* 显示在作业行上及其提示气泡中 */
    int stage;                       /* 阶段名称的索引 */
    cui_job_status status;
    float duration;                  /* 秒；尚未运行时为负 */
    bool allow_failure;              /* 失败不会使该阶段失败 */
} cui_pipeline_job;
typedef struct cui_pipeline_opts { int _; cui_size width; int *selected; /* 作业显示为选中，点击时设置 */ } cui_pipeline_opts;
typedef struct cui_pipeline_result {
    int clicked;               /* 本帧被点击的作业（或用 Enter 或 Space 选择），或 -1 */
    int hovered;               /* 指针下的作业，或 -1 */
} cui_pipeline_result;   /* 作业索引，或 -1 */
CUI_API cui_pipeline_result cui_pipeline_ex(cui_ctx *ui, const char *id, const char *const *stages, int stage_count,
                                            const cui_pipeline_job *jobs, int job_count, const cui_pipeline_opts *opts);

/* ---- 查询构建器 ---- */

/* 用 "all" 或 "any" 连接的条件，可嵌套分组：问题追踪器的过滤器、日志搜索或数据
 * 库视图。节点按顺序由你持有，各带其深度：节点 0 是外层分组（count 为 0 时为你
 * 创建）。规则选择字段、该字段类型对应的运算符和一个值；分组选择 all 或 any。只
 * 要有改动即返回 true。cui_query_text 将查询写成一句话，cui_query_match 用查询
 * 测试一条记录。 */
typedef enum cui_query_type { CUI_QUERY_TEXT = 0, CUI_QUERY_NUMBER, CUI_QUERY_CHOICE, CUI_QUERY_BOOL } cui_query_type;
typedef struct cui_query_field {
    const char *name;                /* 显示在字段选择中，以及 `cui_query_text` 写出的文本中 */
    cui_query_type type;
    const char *const *choices;      /* CUI_QUERY_CHOICE：可供选择的取值 */
    int choice_count;                /* `choices` 的数量 */
} cui_query_field;
typedef struct cui_query_node {
    int depth;                       /* 0 表示外层分组 */
    bool group;                      /* 其之后深一层的节点构成的分组；否则为一条规则 */
    bool any;                        /* 分组：任一规则（or）而非全部（and） */
    int field;                       /* 规则：字段的索引 */
    int op;                          /* 规则：见 cui_query_op_name */
    char value[64];                  /* 规则：用于比较的文本、数字或选项 */
} cui_query_node;
typedef struct cui_query_opts {
    int _;
    cui_size width;
    int max_depth;             /* 分组可嵌套的深度，默认 3 */
    bool read_only;
} cui_query_opts;
/* 只读和禁用的构建器保留输入规则与计数。 */
CUI_API bool cui_query_builder_ex(cui_ctx *ui, const char *id, const cui_query_field *fields, int field_count,
                                  cui_query_node *nodes, int *count, int capacity, const cui_query_opts *opts);
/* 某一类型的运算符：文本 "is"、"is not"、"contains"、"does not contain"、
 * "starts with"、"ends with"；数字 "="、"!="、">"、">="、"<"、"<="；选项
 * "is"、"is not"；布尔 "is true"、"is false"。最后一项之后为 NULL。 */
CUI_API const char *cui_query_op_name(cui_query_type type, int op);
CUI_API size_t cui_query_text(const cui_query_field *fields, int field_count, const cui_query_node *nodes, int count, char *out, size_t cap);
/* values[i] 是记录中字段 i 的值，以文本表示（"1"、"true"、"open"）。 */
CUI_API bool cui_query_match(const cui_query_field *fields, int field_count, const cui_query_node *nodes, int count, const char *const *values);

/* ---- 调度选择器 ---- */

/* 以友好的方式编辑 cron 调度：每 N 分钟、每小时的第几分钟、每天的某个时刻、
 * 每周的指定日期、每月的某一天，或自定义表达式。它读写 `cron`
 * （五个字段：分钟 小时 日 月 星期），并显示其含义及下次运行时间。
 * 星期和月份名称来自 cui_set_strings。 */
typedef struct cui_schedule_opts {
    int _;
    cui_size width;
    int64_t now;                     /* 后续运行时间从此处开始计算，Unix 秒；0：当前时钟 */
    bool utc;                        /* 使用 UTC 而非本地时间 */
    int next_count;                  /* 列出的运行次数，默认 3，0 表示隐藏 */
} cui_schedule_opts;
typedef struct cui_schedule_result {
    bool changed;              /* `cron` 本帧被编辑 */
    bool valid;                /* `cron` 是有效表达式 */
    int64_t next;              /* 下次运行时间，Unix 秒，0 表示无 */
} cui_schedule_result;
CUI_API cui_schedule_result cui_schedule_picker_ex(cui_ctx *ui, const char *id, char *cron, size_t cap, const cui_schedule_opts *opts);
/* `after`（Unix 秒）之后表达式首次匹配的时间，时区为 UTC 以东 utc_offset 分钟。
 * 支持 *、列表、范围、步长以及名称 JAN-DEC 和 SUN-SAT。无效或未来五年内
 * 永不运行时返回 false。 */
CUI_API bool cui_cron_next(const char *cron, int64_t after, int utc_offset, int64_t *next);
/* "Every weekday at 09:30"，位于帧内存中；无效时为 NULL。 */
CUI_API const char *cui_cron_describe(cui_ctx *ui, const char *cron);

/* ---- 键位映射 ---- */

/* 一张标有快捷键的键盘：每个已绑定的键显示其动作和所属类别的颜色，对应其上方
 * 所选的修饰键。被绑定两次的键标记为冲突。悬停某个键可查看其上的所有绑定；
 * 点击可获得该键（以便重新绑定）。键盘在从右到左的界面中保持自身布局，
 * 并按获得的宽度缩放。 */
typedef struct cui_keymap_binding {
    cui_key_combo combo;             /* 动作所绑定到的修饰键和按键 */
    const char *action;              /* 动作的名称，显示在按键上及其提示气泡中 */
    int category;                    /* 类别的索引，决定按键的颜色 */
} cui_keymap_binding;
typedef struct cui_keymap_opts {
    int _;
    cui_size width;
    const char *const *categories;   /* 图例的名称 */
    int category_count;              /* `categories` 的数量 */
    int *mods;                       /* 显示的修饰键；NULL：由组件自行保存 */
    bool no_function_row;            /* 省略功能键那一行 */
} cui_keymap_opts;
typedef struct cui_keymap_result {
    cui_key clicked;           /* 本帧被点击的按键，或 `CUI_KEY_NONE` */
    int conflicts;             /* 与其他绑定重复使用同一组合的绑定 */
} cui_keymap_result;
CUI_API cui_keymap_result cui_keymap_ex(cui_ctx *ui, const char *id, const cui_keymap_binding *bindings, int count, const cui_keymap_opts *opts);

/* ---- 提交图 ---- */

/* 版本历史：每个提交旁绘制分支泳道，最新的在前，并带其消息、分支和标签名、
 * 作者、日期和短哈希。每个提交按行号指明其父提交（父提交在数组中靠后），
 * 因此合并与分支会绘制为泳道之间的连线。只构建视野内的行。
 * Up 和 Down 移动选中项；Enter 或双击激活。 */
typedef struct cui_commit {
    const char *hash;                /* 提交 id；显示其前 7 个字符 */
    const char *message;             /* 显示第一行 */
    const char *author;              /* 显示在独立列中，窄面板会省略该列 */
    const char *date;                /* 已格式化："2 hours ago"、"Mar 3" */
    const char *refs;                /* "main, origin/main, tag: v1.2"，可为 NULL */
    int parent[2];                   /* 每个父提交的行号，-1 表示无 */
} cui_commit;
typedef struct cui_commit_graph_opts {
    int _;
    cui_size width;
    float height;
    int *selected;             /* 选中的行或 -1，由你保存；`NULL` 则保存在组件内 */
} cui_commit_graph_opts;
typedef struct cui_commit_graph_result {
    int clicked;               /* 本帧被点击的行，或 -1 */
    int activated;             /* 本帧被双击或用 Enter 选择的行，或 -1 */
    int hovered;               /* 指针下的行，或 -1 */
} cui_commit_graph_result;
CUI_API cui_commit_graph_result cui_commit_graph_ex(cui_ctx *ui, const char *id, const cui_commit *commits, int count, const cui_commit_graph_opts *opts);

/* ---- 依赖图 ---- */

/* 按层布局的节点和有向边（每条边指向更靠后的层，环被打破），用于构建目标、
 * 软件包、服务或调用图。图变化时计算布局。滚轮缩放，拖拽平移，点击选择；
 * 悬停节点会点亮它所依赖的以及依赖它的节点。F 适配整图。 */
typedef struct cui_graph_node {
    const char *label;
    const char *detail;        /* 标签下方较小的第二行，例如节点的类型；`NULL` 表示无 */
    cui_tone tone;
} cui_graph_node;
typedef struct cui_graph_edge {
    int from;                  /* 箭头起始节点的索引 */
    int to;                    /* 箭头指向节点的索引 */
} cui_graph_edge;
typedef struct cui_graph_opts {
    int _;
    cui_size width;
    float height;
    bool top_down;             /* 层自上而下堆叠而非并排排列 */
    int *selected;             /* 选中的节点或 -1，由你保存；`NULL` 则保存在组件内 */
} cui_graph_opts;
typedef struct cui_graph_result {
    int clicked;               /* 本帧被点击的节点，或 -1 */
    int activated;             /* 本帧被双击或用 Enter 选择的节点，或 -1 */
    int hovered;               /* 指针下的节点，或 -1 */
} cui_graph_result;
CUI_API cui_graph_result cui_graph_view_ex(cui_ctx *ui, const char *id, const cui_graph_node *nodes, int node_count,
                                           const cui_graph_edge *edges, int edge_count, const cui_graph_opts *opts);

/* ---- 网络瀑布图 ---- */

/* 以表格形式呈现 HTTP 请求，每个请求带一根时间条：排队、DNS、连接、TLS、等待首
 * 字节和下载，与其他项处于同一时间刻度，并标出页面的 DOMContentLoaded 和 load线。
 * 悬停条形可查看细分。窄面板会省略类型和大小两列。只构建视野内的行。Up 和 Down
 * 移动选中项。 */
typedef struct cui_net_request {
    const char *name;                /* 路径或 URL；显示最后一部分 */
    const char *method;              /* "GET" */
    int status;                      /* 等待中或失败时为 0 */
    const char *type;                /* "fetch"、"script"、"image"…… */
    double size;                     /* 传输的字节数 */
    double start;                    /* 自页面开始起的秒数 */
    float timing[6];                 /* 秒：queued、dns、connect、tls、waiting、download */
} cui_net_request;
typedef struct cui_waterfall_opts {
    int _;
    cui_size width;
    float height;
    int *selected;             /* 选中的请求或 -1，由你保存；`NULL` 则保存在组件内 */
    double dom_loaded, loaded; /* 秒；0：不画线 */
} cui_waterfall_opts;
typedef struct cui_waterfall_result {
    int clicked;               /* 本帧被点击的请求，或 -1 */
    int activated;             /* 本帧被双击或用 Enter 选择的请求，或 -1 */
    int hovered;               /* 指针下的请求，或 -1 */
} cui_waterfall_result;
CUI_API cui_waterfall_result cui_waterfall_ex(cui_ctx *ui, const char *id, const cui_net_request *requests, int count, const cui_waterfall_opts *opts);

/* ---- 追踪查看器 ---- */

/* 追踪时间线：每个线程、进程或服务一条泳道，各带其嵌套跨度，共享一根时间标尺，
 * 标记（帧、GC 停顿、部署）横跨所有泳道绘制。滚轮以指针为中心缩放，Shift+滚轮或
 * 拖拽平移，点击选中跨度，Shift+拖拽测量时间范围。点击泳道名称可折叠它。按键：
 * Left 和Right 在选中跨度所在泳道中步进，+ 和 - 缩放，F 适配，Esc 清除。跨度必
 * 须按轨道、深度和开始时间排序（cui_trace_sort），同一轨道同一深度内不得重叠。
 * 与火焰图一样，只访问视野内的内容。
 *
 * 连线绘制跨度之间的依赖（一个请求与它引发的工作、一条消息与它唤醒的轮次）：
 * 从某个跨度的结束到另一个跨度的开始画一条曲线，带箭头，横跨泳道。当连线覆盖的
 * 时间范围与视图相交时绘制；端点位于屏幕外时延伸至边缘。折叠泳道的连线汇聚到其
 * 顶行。与选中或悬停跨度相接的连线，以及指针下的连线（hovered_link），绘制为亮
 * 色，其余弱化。cui_trace_span_rect 给出跨度绘制的位置，供浮层使用。 */
typedef struct cui_trace_track {
    const char *name;          /* 泳道的名称，位于左侧列中 */
    bool collapsed;            /* 泳道只显示其顶行；点击其名称可切换 */
} cui_trace_track;
typedef struct cui_trace_span {
    const char *name;          /* 空间足够时绘制在跨度内，同时显示在其提示气泡中 */
    double start;              /* 跨度开始的时刻，单位为秒 */
    double end;                /* 跨度结束的时刻，单位为秒；end >= start */
    int track;                 /* 轨道的索引：该跨度所绘制到的泳道 */
    int depth;                 /* 泳道内的行，0 = 顶部；子跨度位于其父跨度内 */
    uint32_t color_key;        /* 选择颜色；0：由名称散列得出 */
} cui_trace_span;
typedef struct cui_trace_marker { const char *name; double time; cui_tone tone; } cui_trace_marker;
typedef struct cui_trace_link {
    int from, to;              /* 跨度的索引：从 `from` 的结束到 `to` 的开始 */
    cui_tone tone;             /* 曲线的颜色；CUI_TONE_NEUTRAL (0)：强调色 */
    float width;               /* 线宽，单位为点；0：1.25 */
    bool dashed;               /* 较弱或推断出的依赖 */
} cui_trace_link;
typedef struct cui_trace_view {
    double start, end;               /* 可见时间范围；end <= start 时适配全部 */
    float scroll;                    /* 向下滚动的点数 */
    double mark_start, mark_end;     /* 已测量的范围；mark_end <= mark_start：无 */
} cui_trace_view;
typedef struct cui_trace_opts {
    int _;
    cui_size width;
    float height;                    /* 默认 320 */
    float row_height;                /* 默认 20 */
    const cui_trace_marker *markers; /* 以线条绘制并横跨所有泳道的时刻，在标尺下方的条带中命名 */
    int marker_count;                /* `markers` 的数量 */
    const cui_trace_link *links;     /* 以跨度之间曲线形式绘制的依赖 */
    int link_count;                  /* `links` 的数量 */
} cui_trace_opts;
typedef struct cui_trace_result {
    bool selection_changed;    /* `*selected` 本帧发生变化（点击或按键） */
    bool view_changed;         /* `*view` 中的时间范围、滚动位置或测量发生变化 */
    int hovered;               /* 指针下的跨度，或 -1 */
    int hovered_link;          /* 指针下的连线（没有跨度时），或 -1 */
} cui_trace_result;
CUI_API cui_trace_result cui_trace_view_ex(cui_ctx *ui, const char *id, cui_trace_track *tracks, int track_count,
                                           const cui_trace_span *spans, int span_count, cui_trace_view *view, int *selected, const cui_trace_opts *opts);
CUI_API void cui_trace_sort(cui_trace_span *spans, int count);
/* 跨度绘制的位置，单位为点（超出视野，或位于折叠泳道顶行以下时为 0 尺寸）：
 * 其时间范围和行，与 cui_flame_span_rect 给出的相同；内部的条窄一个点，即相
 * 邻条之间的间隙，选中的细条会加宽到 3 个点。trace 是视图的 id：调用之后立即
 * 用cui_last_id(ui) 获取。调用之后立即查询时，由于本帧尚未布局，它以本帧视图、
 * 按上一帧的矩形作答；在 cui_end_frame 之后，给出本帧绘制它的位置，直至下一
 * 帧开始。 */
CUI_API cui_rect cui_trace_span_rect(cui_ctx *ui, cui_id trace, const cui_trace_span *span);

/* ---- 正则表达式与正则测试器 ---- */

/* 一个回溯引擎，支持常见语法：字面量与转义、. [] [^] 及范围、\d \w \s \D \W \S、
 * \b \B、^ $、分组 ( )、(?: ) 和 (?<name> )、| 以及量词 * + ? {n} {n,} {n,m}，
 * 各带惰性 ?。不支持环视和反向引用。cui_regex_search 查找位于 `from` 处或之后的
 * 第一个匹配，返回 1，无匹配返回 0，模式无效返回 -1，匹配耗时过久返回 -2
 * （*error 给出原因）。 */
#define CUI_REGEX_GROUPS 10
enum { CUI_REGEX_ICASE = 1, CUI_REGEX_MULTILINE = 2, CUI_REGEX_DOTALL = 4 };
typedef struct cui_regex_match {
    int start, end;                  /* 字节 */
    int groups;                      /* 模式中的捕获组 */
    int group_start[CUI_REGEX_GROUPS], group_end[CUI_REGEX_GROUPS];   /* 从 1 开始；组未参与匹配时为 -1 */
    char group_name[CUI_REGEX_GROUPS][24];   /* 每个 `(?<name> )` 组的名称，索引方式与 `group_start` 相同；未命名时为 "" */
} cui_regex_match;
CUI_API int cui_regex_search(const char *pattern, int flags, const char *text, int len, int from, cui_regex_match *m, const char **error);

/* 带标志的模式字段，作用于一段测试文本：每个匹配在文本中高亮，其分组以各自的
 * 颜色标注，下方的列表显示每个匹配及其分组。错误显示在模式下方。
 * 两个缓冲区都由你持有，并就地编辑。 */
typedef struct cui_regex_tester_opts {
    int _;
    cui_size width;
    float height;                    /* 测试文本的，默认 180 */
    int *flags;                      /* CUI_REGEX_*；NULL：由组件自行保存 */
} cui_regex_tester_opts;
typedef struct cui_regex_tester_result {
    bool valid;                /* 模式有效且匹配在时限内完成 */
    int matches;               /* 在测试文本中找到的匹配 */
    const char *error;         /* `valid` 为 false 时的原因；否则为 `NULL` */
} cui_regex_tester_result;
CUI_API cui_regex_tester_result cui_regex_tester_ex(cui_ctx *ui, const char *id, char *pattern, size_t pattern_cap, char *text, size_t text_cap,
                                                    const cui_regex_tester_opts *opts);

/* ---- 测试浏览器 ---- */

/* 以树形呈现测试结果：套件可折叠，每个测试显示其状态和耗时，失败项在其下方显示
 * 消息。套件的状态汇总其测试。工具栏可运行全部、统计结果，并按状态和名称过滤。
 * 悬停某行可显示其运行按钮。只构建视野内的行。Up 和 Down 移动，Left 和 Right 折
 * 叠，Enter 激活。条目按树序排列并带其深度；状态沿用流水线的定义。 */
typedef struct cui_test_item {
    const char *name;                /* 套件或测试的名称；工具栏的字段按此过滤 */
    int depth;                       /* 顶层套件为 0 */
    cui_job_status status;           /* 套件含测试时，其自身状态被忽略 */
    float duration;                  /* 秒，未运行时为负 */
    const char *message;             /* 失败原因，可为 NULL */
} cui_test_item;
typedef struct cui_test_explorer_opts { int _; cui_size width; float height; /* 默认 320 */ } cui_test_explorer_opts;
typedef struct cui_test_explorer_result {
    int selected, activated;         /* 条目，或 -1 */
    int run;                         /* 本帧按下了运行按钮的条目，或 -1 */
    bool run_all;                    /* 本帧按下了 Run all 按钮 */
    int passed, failed, skipped, total;   /* 测试，不含套件 */
} cui_test_explorer_result;
CUI_API cui_test_explorer_result cui_test_explorer_ex(cui_ctx *ui, const char *id, const cui_test_item *items, int count, const cui_test_explorer_opts *opts);

/* ---- 堆栈追踪 ---- */

/* 一个异常及其调用栈：错误的类型和消息，然后是各帧的函数和位置。
 * 连续的库帧折叠为一行。带源码的帧可展开显示其附近的代码行，失败行被标记；
 * 属于你自己代码的第一帧默认展开。一个按钮可将整个追踪复制为文本。 */
typedef struct cui_stack_frame {
    const char *function;            /* 函数名；`NULL` 或 "" 显示为 <anonymous> */
    const char *file;                /* 与行号和列号一同显示的路径；手机上仅显示文件名 */
    int line, column;                /* 从 1 开始；0 表示不显示 */
    bool external;                   /* 库或运行时代码 */
    const char *const *source;       /* 帧附近的源码行，可为 NULL */
    int source_count;                /* `source` 中的行数 */
    int source_first;                /* source[0] 的行号 */
} cui_stack_frame;
typedef struct cui_stack_trace_opts {
    int _;
    cui_size width;
    const char *title;               /* "TypeError" */
    const char *message;             /* "Cannot read properties of undefined" */
    const char *lang;                /* 高亮源码，与代码块一致 */
} cui_stack_trace_opts;
typedef struct cui_stack_trace_result { int clicked; /* 帧，或 -1 */ } cui_stack_trace_result;
CUI_API cui_stack_trace_result cui_stack_trace_ex(cui_ctx *ui, const char *id, const cui_stack_frame *frames, int count, const cui_stack_trace_opts *opts);

/* ---- HTTP 请求栏 ---- */

/* 方法、URL 和 Send，如同 API 客户端。在 URL 中按 Enter 即发送；
 * `loading` 期间按钮变为取消。cui_response_status 在一行中显示响应的
 * 状态、时间和大小。cui_url_params 和 cui_url_set_params 在 URL 的查询与
 * 键值对之间双向转换，进行解码和编码，使参数表能与 URL 保持同步。 */
typedef enum cui_http_method { CUI_HTTP_GET = 0, CUI_HTTP_POST, CUI_HTTP_PUT, CUI_HTTP_PATCH, CUI_HTTP_DELETE, CUI_HTTP_HEAD, CUI_HTTP_OPTIONS, CUI_HTTP_WEBSOCKET } cui_http_method;
typedef struct cui_request_bar_opts {
    int _;
    cui_size width;
    bool loading;              /* 请求进行中：按钮显示为 Cancel，Enter 不发送 */
    bool busy;                 /* 激活态（如 WebSocket 已连接）：按钮显示 busy_label，Enter 不发送；与 loading 可叠加 */
    bool read_only;            /* 锁定方法下拉与 URL 输入（连接中/已连接时仍可点按钮） */
    const char *placeholder;
    const char *action_label;  /* 空闲态按钮文本，默认 "Send" */
    const char *action_icon;   /* 空闲态按钮图标，默认 CUI_ICON_SEND */
    const char *busy_label;    /* 进行/激活态按钮文本，默认 "Cancel" */
    const char *busy_icon;     /* 进行/激活态按钮图标，默认 CUI_ICON_X */
} cui_request_bar_opts;
typedef struct cui_request_bar_result {
    bool send;                 /* 按下了 Send，或在 URL 中按了 Enter：开始请求 */
    bool cancel;               /* `loading` 期间按下了 Cancel */
    bool changed;              /* 本帧编辑了方法或 URL */
} cui_request_bar_result;
CUI_API cui_request_bar_result cui_request_bar_ex(cui_ctx *ui, const char *id, int *method, char *url, size_t cap, const cui_request_bar_opts *opts);
CUI_API void cui_response_status(cui_ctx *ui, int status, double seconds, double bytes);
CUI_API const char *cui_http_reason(int status);   /* "Not Found"；未知时为 "" */
CUI_API const char *cui_http_method_name(int method);
CUI_API int cui_url_params(const char *url, cui_kv_pair *pairs, int cap);   /* 返回写入的键值对数量 */
CUI_API bool cui_url_set_params(char *url, size_t cap, const cui_kv_pair *pairs, int count);   /* 启用的键值对；放不下时为 false */

/* ---- 可用性条 ---- */

/* 一个状态页：每个服务显示其当前状态、该周期内的可用率，以及每天一根按可用性着
 * 色的条形（无数据为灰色）。悬停条形可查看其日期和可用率。窄面板中只显示能放下
 * 的最近几天。 */
typedef struct cui_uptime_service {
    const char *name;                /* 显示在服务的条形上方 */
    const float *days;               /* 最旧在前：当天在线时长的比例，0..1；负值：无数据 */
    int day_count;                   /* `days` 中的数值个数 */
} cui_uptime_service;
typedef struct cui_uptime_opts { int _; cui_size width; cui_date last_day; /* 最后一个值的日期，用于提示气泡 */ } cui_uptime_opts;
typedef struct cui_uptime_result { int service, day; /* 指针下，或 -1 */ } cui_uptime_result;
CUI_API cui_uptime_result cui_uptime_ex(cui_ctx *ui, const char *id, const cui_uptime_service *services, int count, const cui_uptime_opts *opts);

/* ---- 时间直方图 ---- */

/* 按系列堆叠的事件计数随时间的分布（日志级别、状态类别），例如位于日志搜索上方。
 * 在其上拖拽可选择时间范围，点击可清除。悬停条形可查看其时间和计数。时间均为
 * Unix 秒。 */
typedef struct cui_histogram_series {
    const char *name;          /* 显示在图例和悬停提示气泡中 */
    const float *counts;       /* 每个桶一个计数；`NULL` 视为全零 */
    cui_tone tone;
} cui_histogram_series;
typedef struct cui_time_histogram_opts {
    int _;
    cui_size width;
    float height;              /* 默认 140 */
    bool utc;                  /* 以 UTC 而非本地时间标注时间 */
} cui_time_histogram_opts;
typedef struct cui_time_histogram_result {
    bool selection_changed;    /* `*sel_start` 或 `*sel_end` 本帧发生变化（拖拽，或将其清除的点击） */
    int hovered;               /* 桶，或 -1 */
} cui_time_histogram_result;
CUI_API cui_time_histogram_result cui_time_histogram_ex(cui_ctx *ui, const char *id, double start, double bucket_seconds, int buckets,
                                                        const cui_histogram_series *series, int series_count, double *sel_start, double *sel_end,
                                                        const cui_time_histogram_opts *opts);

/* ---- 覆盖率 ---- */

/* 按文件夹和文件的测试覆盖率：文件的路径构成树，每个文件夹汇总其内容，文件夹可
 * 折叠。行覆盖率显示为一根按阈值着色的条形，旁边是分支和函数。点击某列的标题可
 * 排序。Enter 或双击激活文件。窄面板只显示行。 */
typedef struct cui_coverage_file {
    const char *path;                /* "src/core/layout.c" */
    int lines;                       /* 可被覆盖的行数 */
    int lines_hit;                   /* 测试执行过的行数 */
    int branches, branches_hit;      /* 0 个分支：未测量 */
    int functions;                   /* 文件中的函数数 */
    int functions_hit;               /* 测试调用过的函数数 */
} cui_coverage_file;
typedef struct cui_coverage_opts { int _; cui_size width; float height; float low, high; /* 百分比；默认 50 和 80 */ } cui_coverage_opts;
typedef struct cui_coverage_result {
    int activated;             /* 本帧打开的文件（Enter 或双击），或 -1 */
    float lines;               /* 所有行中被覆盖的百分比 */
} cui_coverage_result;
CUI_API cui_coverage_result cui_coverage_ex(cui_ctx *ui, const char *id, const cui_coverage_file *files, int count, const cui_coverage_opts *opts);

/* ---- 代码追溯 ---- */

/* 带每行最后修改者的源码：同一提交的行共用一条追溯栏条目，含作者、时间差和哈希，
 * 边缘的条形越新的改动颜色越深。悬停追溯栏条目可查看提交摘要并标记其行；点击可
 * 获得该提交。只构建视野内的行。手机上追溯栏只保留深浅和首字母。 */
typedef struct cui_blame_commit {
    const char *hash;          /* 提交 id；显示其前 7 个字符 */
    const char *author;        /* 显示在追溯栏中；手机上显示为首字母 */
    const char *summary;       /* 提交的消息行，显示在追溯栏的提示气泡中 */
    int64_t time;              /* Unix 秒 */
} cui_blame_commit;
typedef struct cui_blame_opts {
    int _;
    cui_size width;
    float height;                    /* 默认 360 */
    const char *lang;                /* 高亮代码，与代码块一致 */
    int64_t now;                     /* 时间差计算到此为止；0：当前时钟 */
    int first_line;                  /* 首行的行号，默认 1 */
} cui_blame_opts;
typedef struct cui_blame_result {
    int clicked;               /* 本帧点击了其追溯栏条目的提交，或 -1 */
    int hovered;               /* 提交，或 -1 */
} cui_blame_result;
CUI_API cui_blame_result cui_blame_ex(cui_ctx *ui, const char *id, const char *const *lines, const int *line_commit, int line_count,
                                      const cui_blame_commit *commits, int commit_count, const cui_blame_opts *opts);

/* ---- 功能开关 ---- */

/* 开关与环境的对照：每个环境一个开关，以及该开关在此环境覆盖的用户比例，
 * 在气泡浮层中设置。一个字段按键或描述过滤。手机上一次显示一个环境，
 * 在列表上方选择。开关由你持有；它们就地变更。 */
#define CUI_FLAG_ENVS 8
typedef struct cui_feature_flag {
    const char *key;                 /* 开关的名称，使用代码字体；过滤字段搜索它 */
    const char *description;
    bool on[CUI_FLAG_ENVS];          /* 该开关在各环境中的开关控件，顺序与 `envs` 一致 */
    int rollout[CUI_FLAG_ENVS];      /* 开启时覆盖的用户百分比；0 和 100 表示全部 */
} cui_feature_flag;
typedef struct cui_feature_flags_opts { int _; cui_size width; float height; /* 默认适配这些开关 */ } cui_feature_flags_opts;
typedef struct cui_feature_flags_result { int flag, env; /* 本帧发生变化，或 -1 */ } cui_feature_flags_result;
CUI_API cui_feature_flags_result cui_feature_flags_ex(cui_ctx *ui, const char *id, cui_feature_flag *flags, int count,
                                                      const char *const *envs, int env_count, const cui_feature_flags_opts *opts);

/* ---- API 浏览器 ---- */

/* 按标签分组的端点，各带其方法、路径（参数被标记）和摘要；已弃用的加删除线。
 * 点击可展开端点的参数和一个 Try it 按钮。一个字段按路径、摘要或附注过滤。
 * Up 和 Down 移动，Enter 打开。 */
typedef struct cui_api_param {
    const char *name;          /* 参数的名称，使用代码字体 */
    const char *in;            /* 其位置："path"、"query"、"header" 或 "body" */
    const char *type;          /* 例如 "string"；显示在位置之前 */
    bool required;             /* 名称后的红色星号 */
    const char *description;   /* 参数的用途，显示在其类型和位置之后；可为 `NULL` */
} cui_api_param;
typedef struct cui_api_endpoint {
    const char *method;              /* "GET" */
    const char *path;                /* "/users/{id}" */
    const char *summary;             /* 路径后的一行；过滤字段搜索它 */
    const char *tag;                 /* 对列表分组；NULL 归入 "Other" */
    bool deprecated;                 /* 加删除线并弱化，附 "Deprecated" 徽标 */
    const cui_api_param *params;     /* 端点展开时列出的参数；可为 `NULL` */
    int param_count;                 /* `params` 的数量 */
    const char *note;                /* 行尾右对齐的附注（例如收藏名称）；可为 `NULL` */
} cui_api_endpoint;
typedef struct cui_api_explorer_opts {
    int _;
    cui_size width;
    float height;
    int *selected;             /* 选中的端点或 -1，由你保存；`NULL` 则保存在组件内 */
} cui_api_explorer_opts;
typedef struct cui_api_explorer_result {
    int selected;              /* 选中的端点，或 -1 */
    int try_it;                /* 端点，或 -1 */
} cui_api_explorer_result;
CUI_API cui_api_explorer_result cui_api_explorer_ex(cui_ctx *ui, const char *id, const cui_api_endpoint *endpoints, int count, const cui_api_explorer_opts *opts);

/* ------------------------------------------------------------------------ */
/* 仪表：点阵图表、事件轨道、读数、点阵显示 */
/* ------------------------------------------------------------------------ */

/* 坐标轴如何标注其数值。 */
typedef enum cui_axis_units {
    CUI_AXIS_NUMBER = 0,       /* 数字，按坐标轴格式打印（默认 "%g"） */
    CUI_AXIS_HOURS             /* 以一天中的时刻显示小时：12.25 为 12:15，30 为次日 06:00 */
} cui_axis_units;

/* 为坐标轴或读数写出 `value` 的标签，用于格式串无法描述的情形：月份名称、日期、
 * 某个区域的小数逗号。最多 `capacity` 字节，含结尾的零（`capacity` 至少为 64）；
 * 更长的文本被截断。在帧结束时调用，因此 `user` 必须保持有效直到 cui_end_frame。
 * 来自坐标轴的值可能带有标签步长的舍入误差：用作索引前先取整。
 *
 *     static void month_name(void *user, double value, char *out, size_t capacity) {
 *         static const char *const names[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
 *                                              "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
 *         long m = lround(value);
 *         (void)user;
 *         snprintf(out, capacity, "%s", m >= 1 && m <= 12 ? names[m - 1] : "");
 *     }
 */
typedef void (*cui_axis_label_fn)(void *user, double value, char *out, size_t capacity);

/* 点阵图表：数值绘制为点阵网格，点亮到每列的值，其上方的点变暗。多个系列堆叠，
 * 各自占据一个条带，`accent` 系列使用强调色绘制：即正在编辑的部分，或关键部分。
 * 指针，或聚焦后的方向键，显示其下方数值的读数；点击会返回命中位置，
 * 应用可在那里添加内容。
 *
 *     static float caffeine[96];             // one value every 15 minutes, 06:00 to 06:00
 *     cui_dot_series s[] = { { caffeine, "Caffeine" } };
 *     cui_dot_chart_result r = cui_dot_chart(ui, "mg", s, 1, 96, .x_min = 6, .x_max = 30,
 *                                            .x_units = CUI_AXIS_HOURS, .unit = "mg");
 *
 * 采样从 x_min 到 x_max 均匀分布；两个采样之间的列取两者之间的值。点阵图表与同
 * 宽的事件轨道堆叠时，其 x 位置对齐：两者右侧都为数值标签保留相同的留白。 */
typedef struct cui_dot_series {
    const float *values;       /* `count` 个值，每个采样一个；负值按 0 计 */
    const char *name;          /* 有多个系列时，在读数中为其命名 */
    bool accent;               /* 使用强调色绘制 */
} cui_dot_series;

typedef struct cui_dot_chart_opts {
    int _;
    cui_size width;
    float height;              /* 图表及其标签，默认 200 */
    double x_min, x_max;       /* 第一个和最后一个采样所代表的含义；相等：0 到 count - 1 */
    cui_axis_units x_units;
    const char *x_format;      /* 使用 CUI_AXIS_NUMBER 的 x 标签，默认 "%g" */
    double x_step;             /* x 标签的间距，以 x 单位表示；0 表示自动选择一个合适的 */
    float min, max;            /* min != max 时的数值范围；否则为 0 到最大堆叠值 */
    const char *format;        /* 读数中的数值，默认 "%.0f" */
    const char *unit;          /* 读数中数值之后，例如 "MG" */
    float pitch;               /* 点阵中心间距，单位为点，默认 6 */
    bool no_grid;              /* 隐藏空网格中暗淡的点 */
    bool no_axis;              /* 隐藏 x 标签，例如图表下方的事件轨道已有标签时 */
    bool no_readout;           /* 不显示指针下的数值标签 */
    const cui_chart_annotation *annotations;   /* 绘制在点阵之上的线条和点 */
    int annotation_count;      /* `annotations` 的数量 */
    cui_axis_label_fn x_label; /* 就地写出 x 标签和读数的 x，替代 x_units 和 x_format；x_units 仍决定间距 */
    void *x_label_user;        /* 作为第一个参数传给 `x_label` */
    cui_axis_label_fn value_label;   /* 就地写出读数的数值，替代 `format`；`unit` 仍紧随其后 */
    void *value_label_user;    /* 作为第一个参数传给 `value_label` */
} cui_dot_chart_opts;

typedef struct cui_dot_chart_result {
    int hovered;               /* 指针或键盘的采样位置，首次键盘激活时取中间，否则为 -1 */
    double x;                  /* 该采样的 x，以 x 单位表示 */
    float value;               /* 该处的堆叠值 */
    bool clicked;              /* 本帧图表被点击，或在其上按了 Enter：`x` 即位置 */
} cui_dot_chart_result;
CUI_API cui_dot_chart_result cui_dot_chart_ex(cui_ctx *ui, const char *id, const cui_dot_series *series, int series_count, int count, const cui_dot_chart_opts *opts);

/* 事件轨道：时间轴上的时刻，以可沿其拖拽的圆点表示。在空白处点击会在该处添加事
 * 件，双击某个事件会删除它。数组由你持有：轨道保持其有序，就地编辑，且绝不超过
 * `capacity`。
 *
 *     static double cups[8] = { 8, 11, 12.25 };   // hours
 *     static int ncups = 3, sel = -1;
 *     cui_event_track(ui, "cups", cups, &ncups, 8, 6, 30, .step = 0.25,
 *                     .units = CUI_AXIS_HOURS, .selected = &sel);
 *
 * 聚焦后的按键：Left 和 Right 将选中的事件移动一个步长（Shift：十个），
 * Up 和 Down 选择上一个和下一个事件，Enter 在选中事件之后一个步长处添加，
 * Delete 或 Backspace 删除它，Esc 清除选择。 */
typedef struct cui_event_track_opts {
    int _;
    cui_size width;
    double step;               /* 事件吸附到自 `min` 起该值的整数倍；0 表示不吸附 */
    cui_axis_units units;
    const char *format;        /* 使用 CUI_AXIS_NUMBER 的标签，默认 "%g" */
    double label_step;         /* 坐标轴标签的间距；0 表示自动选择一个合适的 */
    int *selected;             /* 选中的事件或 -1，由你保存；`NULL` 则保存在轨道内 */
    bool no_add;               /* 点击和 Enter 不添加事件 */
    bool no_remove;            /* 双击和 Delete 不删除事件 */
    bool no_axis;              /* 隐藏点下方的坐标轴标签 */
    cui_axis_label_fn label;   /* 就地写出坐标轴标签和选中事件的时间，替代 units 和 format；units 仍决定间距 */
    void *label_user;          /* 作为第一个参数传给 `label` */
} cui_event_track_opts;

typedef struct cui_event_track_result {
    bool changed;              /* 本帧有事件被移动、添加或删除 */
    int added;                 /* 本帧添加的事件的索引，或 -1 */
    int removed;               /* 被删除事件原来的索引，或 -1 */
    int selected;              /* 本帧之后的选中事件，或 -1 */
    bool dragging;             /* 有事件正在被拖拽 */
} cui_event_track_result;
CUI_API cui_event_track_result cui_event_track_ex(cui_ctx *ui, const char *id, double *times, int *count, int capacity,
                                                  double min, double max, const cui_event_track_opts *opts);

/* 读数：以一个数字，如同仪表的呈现方式。一个小标签、使用等宽字体的数值及其单位，
 * 以及其下方一行弱化的背景文字。
 *
 *     cui_readout(ui, "STILL IN YOU AT 23:00", "54", .unit = "MG", .detail = "under the 50 MG line by 00:10");
 */
typedef struct cui_readout_opts {
    int _;
    const char *unit;          /* 数值之后，更小且弱化，例如 "MG" */
    const char *detail;        /* 数值下方的一行弱化文字；`NULL` 表示无 */
    cui_control_size size;     /* 数值的字号：CUI_SIZE_SM 17、CUI_SIZE_MD 28（默认）、CUI_SIZE_LG 44 点 */
    cui_tone tone;             /* 数值的颜色；0 为前景色 */
    bool accent;               /* 数值使用强调色 */
    cui_text_align align;      /* 默认起点 */
    cui_size width;            /* 默认适配 */
} cui_readout_opts;
CUI_API void cui_readout_ex(cui_ctx *ui, const char *label, const char *value, const cui_readout_opts *opts);

/* 点阵显示：使用 5x7 点阵字体绘制的文本，用于时钟、计数器和状态行。可打印
 * ASCII、度数符号和中点有字形；其他字符显示为方框。未点亮的点显示为暗淡，除
 * 非设置了 `no_dim`。在窄于文本的盒子中，点阵会缩小以适配，或在使用
 * `marquee`时滚动文本。 */
typedef struct cui_dot_display_opts {
    int _;
    float pitch;               /* 点阵中心间距，单位为点，默认 4 */
    cui_color color;           /* 点亮的点；未设置：前景色 */
    bool accent;               /* 点亮的点使用强调色 */
    bool no_dim;               /* 隐藏未点亮的点 */
    bool marquee;              /* 文本宽于盒子时滚动而非缩小 */
    cui_text_align align;      /* 文本在更宽盒子中的位置，默认起点 */
    cui_size width;            /* 默认适配文本 */
} cui_dot_display_opts;
CUI_API void cui_dot_display_ex(cui_ctx *ui, const char *text, const cui_dot_display_opts *opts);

/* ------------------------------------------------------------------------ */
/* 画布与工具条：格式栏、实时光标、画布控件、结果卡片、 */
/* 选择栏 */
/* ------------------------------------------------------------------------ */

/* 格式栏：一个浮动的条，用于编辑文本选区的格式。色块打开颜色网格；粗体和下划线
 * 可切换；链接按钮上报点击；字号读数跟随文本样式，样式从一个各自按自身字号显示
 * 样式的菜单中选择；对齐和列表打开小的浮出菜单（角标会提示）；删除会先询问，在
 * 一个带 Delete 按钮的小提示中进行。你传入一个含格式的结构体，由该条就地编辑：
 *
 *     static cui_text_format f = { .style = 0, .size = 44 };
 *     int r = cui_format_bar(ui, "fmt", &f);
 *     if (r & CUI_FORMAT_CHANGED) apply(&f);
 *     if (r & CUI_FORMAT_DELETE) delete_selection();
 *
 * 它是一个浮动工具栏，因此 Tab 在其各项间移动，放不下的项进入工具栏的 "more" 菜
 * 单。 */
typedef enum cui_format_align {
    CUI_FORMAT_ALIGN_LEFT = 0, CUI_FORMAT_ALIGN_CENTER, CUI_FORMAT_ALIGN_RIGHT, CUI_FORMAT_ALIGN_JUSTIFY
} cui_format_align;
typedef enum cui_format_list {
    CUI_FORMAT_LIST_NONE = 0, CUI_FORMAT_LIST_BULLETS, CUI_FORMAT_LIST_NUMBERS, CUI_FORMAT_LIST_CHECKS
} cui_format_list;
typedef struct cui_text_format {
    cui_tone color;            /* 文本颜色，以色调给出以便跟随主题；CUI_TONE_NEUTRAL 为文本颜色 */
    bool bold, underline;
    bool link;                 /* 选区是链接：链接按钮显示为按下 */
    int style;                 /* 样式的索引（默认：0 Header、1 Title、2 Subtitle、3 Normal text） */
    float size;                /* 字号读数，使用你的单位；样式变化时由样式设置 */
    cui_format_align align;
    cui_format_list list;
} cui_text_format;
/* 样式菜单中的一个文本样式。 */
typedef struct cui_text_style {
    const char *name;          /* "Header" */
    float size;                /* 它在你的文档中设置的字号，显示在读数中，例如 44 */
    float preview_size;        /* 其名称在菜单中的字号，单位为点 */
    cui_font font;             /* 其名称在菜单中的字体 */
} cui_text_style;
typedef struct cui_format_bar_opts {
    int _;
    const cui_text_style *styles;  /* `NULL`：Header、Title、Subtitle 和 Normal text */
    int style_count;
    const cui_tone *colors;        /* 颜色网格；`NULL`：八种色调，文本颜色在前 */
    int color_count;
    const char *footer;            /* 样式下方一行弱化文字，默认 "Text options"；"" 表示省略 */
    const char *footer_keys;       /* 旁边的键帽提示，默认 "Ctrl Alt 0"（"" 表示无）；仅为提示，快捷键由你实现 */
    const char *delete_question;   /* 默认 "Delete this text?" */
    bool no_delete;                /* 省略删除按钮 */
    bool no_more;                  /* 省略 "..." 按钮 */
} cui_format_bar_opts;
enum {
    CUI_FORMAT_CHANGED = 1,        /* 格式的某个字段发生变化 */
    CUI_FORMAT_LINK = 2,           /* 链接按钮被点击 */
    CUI_FORMAT_DELETE = 4,         /* 删除已确认 */
    CUI_FORMAT_MORE = 8            /* "..." 按钮被点击 */
};
/* 返回 CUI_FORMAT_* 标志。 */
CUI_API int cui_format_bar_ex(cui_ctx *ui, const char *id, cui_text_format *format, const cui_format_bar_opts *opts);

/* 实时光标：其他人位于前一组件（画布、文档、节点编辑器）之上的指针，各为其颜色
 * 的箭头，带名称旗标和可选的聊天气泡。指针每次变化时你传入其位置；光标滑向那里，
 * 在任何帧率下速度相同。位置是相对组件左上角的点，或 `view` 下的画布点（节点编
 * 辑器的平移和缩放）。光标只绘制：不接收输入，也不获取焦点。
 *
 *     cui_node_editor_end(ui);
 *     cui_live_cursors(ui, "cursors", people, 3, .view = &view); */
typedef struct cui_live_user {
    const char *name;          /* 显示在旗标上，以及保持光标滑动的身份标识：请保持其稳定 */
    cui_color color;           /* 光标、旗标和头像；未设置：`tone` */
    cui_tone tone;             /* 当 `color` 未设置时，以主题色调表示颜色；0：由名称选择的色调 */
    float x, y;                /* 指针的位置 */
    const char *says;          /* 旗标下方的聊天气泡；`NULL` 表示无 */
    bool speaking;             /* 在线状态胶囊：在此人上显示一个圆环和跳动的电平条 */
    bool away;                 /* 指针被隐藏（已离开画布）；仍保留在在线状态胶囊中 */
    cui_texture avatar;        /* 在线状态胶囊：用图片代替首字母 */
} cui_live_user;
typedef struct cui_live_cursors_opts {
    int _;
    const cui_node_view *view; /* 位置为此平移和缩放下的画布点；`NULL`：组件内的点 */
    bool no_glide;             /* 直接跳到每个新位置 */
} cui_live_cursors_opts;
CUI_API void cui_live_cursors_ex(cui_ctx *ui, const char *id, const cui_live_user *users, int count, const cui_live_cursors_opts *opts);
/* 在线状态胶囊：谁在这里，以各自颜色的重叠头像表示。正在说话的人带有圆环，
 * 胶囊显示跳动的电平条及其名称。 */
typedef struct cui_presence_pill_opts {
    int _;
    float size;                /* 头像尺寸，默认 26 */
    int max_visible;           /* 默认 5；其余变为 "+n" */
} cui_presence_pill_opts;
CUI_API void cui_presence_pill_ex(cui_ctx *ui, const char *id, const cui_live_user *users, int count, const cui_presence_pill_opts *opts);
/* 选择环：围绕前一组件、以某人颜色绘制的圆环，用于表示“此项由 Kate 选中”，
 * 可选在其角上显示名称旗标。 */
typedef struct cui_selection_ring_opts {
    int _;
    const char *name;          /* 顶部端点角落的小旗标；`NULL` 表示无 */
    float radius;              /* 圆环的圆角半径；0 跟随组件的圆角 */
} cui_selection_ring_opts;
CUI_API void cui_selection_ring_ex(cui_ctx *ui, cui_color color, const cui_selection_ring_opts *opts);

/* 画布控件：浮在上一组件之上、位于其末端边缘的一条缩放控件工具条：
 * 放大、以百分比显示的缩放（点击重置为 100%）、缩小、适配，以及你自己的开关
 * （网格、图层）。它驱动一个平移缩放视图，与节点编辑器使用相同的结构体，
 * 因此可直接配合节点编辑器使用；缩放时保持组件中心不动并缓动到那里。
 * 缩放按预设步进（除非你传入自己的，25% 到 400%）。Tab 在按钮间移动。
 *
 *     static cui_node_view view;
 *     static bool grid = true;
 *     cui_canvas_toggle t[] = { { CUI_ICON_GRID_3X3, "Grid", &grid } };
 *     cui_node_editor_end(ui);
 *     cui_canvas_controls(ui, "zoom", &view, .content = bounds, .toggles = t, .toggle_count = 1); */
typedef struct cui_canvas_toggle {
    const char *icon;
    const char *label;         /* 提示气泡 */
    bool *on;                  /* 点击时翻转，为 true 时显示为按下 */
} cui_canvas_toggle;
typedef struct cui_canvas_controls_opts {
    int _;
    const float *steps;        /* 缩放预设，升序；`NULL`：0.25 0.33 0.5 0.67 0.8 1 1.25 1.5 2 3 4 */
    int step_count;
    cui_rect content;          /* 内容在画布点中的边界，用于适配；为空：仅上报适配 */
    const cui_canvas_toggle *toggles;
    int toggle_count;
    bool no_fit;               /* 省略适配按钮 */
    bool start_side;           /* 工具条位于起始边缘（左侧，从右到左界面中为右侧） */
} cui_canvas_controls_opts;
enum {
    CUI_CANVAS_ZOOMED = 1,     /* 缩放发生变化（放大、缩小、重置或适配） */
    CUI_CANVAS_FIT = 2,        /* 点击了适配 */
    CUI_CANVAS_TOGGLED = 4     /* 某个开关被切换 */
};
/* 返回 CUI_CANVAS_* 标志。 */
CUI_API int cui_canvas_controls_ex(cui_ctx *ui, const char *id, cui_node_view *view, const cui_canvas_controls_opts *opts);

/* 结果卡片：一张圆角图片，角上可选一个状态标签片，底部在柔和渐变上显示标题和说
 * 明，用于渲染、导出或生成的图片。将其操作按钮放在其下方的浮动工具栏中（使用
 * CUI_TOOLBAR_FLOATING 的 cui_toolbar，对 2x 或 PNG 之类的选择使用循环选择器）。
 * 图片填满卡片并被裁到其中。卡片可聚焦；点击、Enter 或 Space 返回 true（大图打
 * 开它）。 */
typedef struct cui_result_card_opts {
    int _;
    const char *caption;       /* 标题下方，会折行 */
    const char *badge;         /* 状态标签片，例如 "Done in 4.2 s"；`NULL` 表示无 */
    cui_tone badge_tone;       /* 标签片的圆点，默认 success */
    int image_w, image_h;      /* 图片的像素尺寸，用于在不拉伸的情况下裁剪它；0：拉伸 */
    cui_size width;            /* 默认填充，最大 320 */
    float aspect;              /* 高宽比，默认 1.25 */
} cui_result_card_opts;
CUI_API bool cui_result_card_ex(cui_ctx *ui, const char *id, cui_texture image, const char *title, const cui_result_card_opts *opts);

/* 选择栏：一个浮动条，在上一组件（列表、表格、网格）中有内容被选中时从下方滑出：
 * 显示 "3 selected" 和一个清除按钮，然后是带标签的动作。Esc 也会清除选择。
 * 传入计数，或在 `selected` 中传入你的标志数组，由它自行计数并清除。
 *
 *     static const cui_selection_action acts[] = { { CUI_ICON_MOVE, "Move" }, { CUI_ICON_TRASH_2, "Delete", CUI_TONE_DANGER } };
 *     int a = cui_selection_bar(ui, "bulk", 0, acts, 2, .selected = picked, .item_count = n);
 *     if (a == 1) delete_picked(); */
typedef struct cui_selection_action {
    const char *icon;
    const char *label;
    cui_tone tone;             /* 破坏性动作用 CUI_TONE_DANGER */
} cui_selection_action;
typedef struct cui_selection_bar_opts {
    int _;
    bool *selected;            /* 你的标志，每项一个：会被计数，并由清除按钮和 Esc 清除 */
    int item_count;            /* `selected` 中标志的数量 */
    const char *count_format;  /* 默认 "%d selected" */
    cui_id anchor;             /* 它所在的组件；0：前一个组件 */
    bool no_escape;            /* Esc 不清除 */
} cui_selection_bar_opts;
enum { CUI_SELECTION_NONE = -1, CUI_SELECTION_CLEARED = -2 };
/* 返回所选的动作，清除按钮或 Esc 清除了选区时为 CUI_SELECTION_CLEARED，
 * 否则为 CUI_SELECTION_NONE。 */
CUI_API int cui_selection_bar_ex(cui_ctx *ui, const char *id, int count, const cui_selection_action *actions, int action_count, const cui_selection_bar_opts *opts);

/* ------------------------------------------------------------------------ */
/* 自定义绘制 */
/* ------------------------------------------------------------------------ */

typedef struct cui_corners { float tl, tr, br, bl; } cui_corners;
#define CUI_CORNERS(r) (CUI__LIT(cui_corners){ (r), (r), (r), (r) })

CUI_API void cui_draw_rect(cui_ctx *ui, cui_rect r, cui_corners radius, cui_color fill);
CUI_API void cui_draw_rect_border(cui_ctx *ui, cui_rect r, cui_corners radius, cui_color fill, cui_color border, float border_width);
CUI_API void cui_draw_rect_gradient(cui_ctx *ui, cui_rect r, cui_corners radius, cui_color top, cui_color bottom);
CUI_API void cui_draw_shadow(cui_ctx *ui, cui_rect r, cui_corners radius, float blur, float spread, cui_vec2 offset, cui_color color);
CUI_API void cui_draw_line(cui_ctx *ui, cui_vec2 a, cui_vec2 b, float thickness, cui_color color);
CUI_API void cui_draw_polyline(cui_ctx *ui, const cui_vec2 *points, int count, float thickness, cui_color color, bool closed);
/* 物理像素采样点：直接按整数物理像素坐标填充 1×1 实心像素方块，无羽化、
 * 无变换；coverage 是 0..1 覆盖率（仅用于单像素线的边缘平滑过渡，1 表示
 * 按颜色原值实心输出，不通过整体压 alpha 来变细）。 */
typedef struct cui_pixel_sample {
    int x, y;          /* 物理像素坐标（像素左上角） */
    float coverage;    /* 0..1 覆盖率 */
} cui_pixel_sample;
CUI_API void cui_draw_pixel_samples(cui_ctx *ui, const cui_pixel_sample *samples, int count, cui_color color);
CUI_API void cui_draw_polygon(cui_ctx *ui, const cui_vec2 *points, int count, cui_color color);   /* 凸 */
CUI_API void cui_draw_circle(cui_ctx *ui, cui_vec2 center, float radius, cui_color color);
CUI_API void cui_draw_arc(cui_ctx *ui, cui_vec2 center, float radius, float a0, float a1, float thickness, cui_color color);
CUI_API void cui_draw_text(cui_ctx *ui, cui_font font, float size, cui_vec2 pos, cui_color color, const char *text, int len);
CUI_API void cui_draw_icon(cui_ctx *ui, const char *icon, cui_rect r, float size, cui_color color);
CUI_API void cui_draw_image(cui_ctx *ui, cui_texture tex, cui_rect r, cui_rect uv, cui_corners radius, cui_color tint);
CUI_API void cui_push_clip(cui_ctx *ui, cui_rect r);
CUI_API void cui_pop_clip(cui_ctx *ui);

/* 画布：一个给定尺寸、由你自行绘制的盒子。回调在布局之后（cui_end_frame 期间）
 * 以最终矩形运行；处于禁用作用域（cui_push_disabled）中时，它看到
 * cui_is_disabled返回 true。`user` 被浅拷贝到帧内存中（`user_size` 字节）；
 * `user` 内部的任何指针字段必须保持有效直到 cui_end_frame；临时字符串或切片请使
 * 用 cui_frame_alloc /cui_frame_strdup。返回交互信息。 */
typedef void (*cui_paint_fn)(cui_ctx *ui, cui_rect rect, void *user);
/* `rect` 是画布在上一帧的布局位置，以窗口点为单位（其第一帧为零），`mouse` 是相
 * 对该矩形左上角的指针位置。绘制回调获得本帧的最终矩形，画布移动或改变尺寸时二
 * 者不同；对于以窗口坐标保存的命中区域，请使用 cui_mouse_pos。 */
typedef struct cui_canvas_result { cui_rect rect; bool hovered, pressed, clicked; cui_vec2 mouse; } cui_canvas_result;
CUI_API cui_canvas_result cui_canvas(cui_ctx *ui, const char *id, cui_size width, cui_size height, cui_paint_fn paint, const void *user, size_t user_size);
/* 全零的选项结构体与 cui_canvas 行为相同。 */
typedef struct cui_canvas_opts {
    bool focusable;       /* Tab 停留点；获得键盘焦点时 Enter 或 Space 会点击它 */
    bool component_input; /* 需要 focusable；宿主转发按键而不触发按钮激活 */
} cui_canvas_opts;
CUI_API cui_canvas_result cui_canvas_ex(cui_ctx *ui, const char *id, cui_size width, cui_size height, cui_paint_fn paint, const void *user, size_t user_size, const cui_canvas_opts *opts);
/* 覆盖层画布：按 `rect`（以父节点矩形左上角为原点）放一块脱离流式布局的画布。
 * 它既不占兄弟节点的空间，又画在所有兄弟（含其子树）**之上**，命中同样优先，
 * 拖拽时 `pressed` 在指针移出 `rect` 后仍为真。
 *
 * 用于分隔条这类"视觉只有 1 点细线、抓取带却要更宽"的部件：细线随悬停变粗、
 * 折叠态换样式，都只是覆盖层的绘制变化，上下两段的位置与尺寸一动不动。
 * 与 `cui_canvas` 不同，绘制回调**不被裁剪到 `rect`**（只受祖先裁剪约束），
 * 所以线可以画出带外一两点。 */
CUI_API cui_canvas_result cui_overlay_canvas(cui_ctx *ui, const char *id, cui_rect rect, cui_paint_fn paint, const void *user, size_t user_size);
/* 为一个启用了 component_input 的已提交画布请求焦点。最后一次请求在 end_frame
 * 时生效并在此过期。目标不存在、被禁用或不参与时，当前焦点保持不变。移除会撤销
 * 参与焦点；内建的前向焦点行为不变。 */
CUI_API void cui_request_component_focus(cui_ctx *ui, cui_id id);
/* 从已完成的提交测试是否符合条件：在 end_frame 之后调用，或在下一帧提交组件
 * 之前调用。包含窗口、模态和弹窗的排除。宿主未提交的可见性/禁用变更仍由宿主
 * 负责。 */
CUI_API bool cui_component_has_input(cui_ctx *ui, cui_id id);
/* 当前所有者，包括内建项。仅有所有权并不代表符合条件。 */
CUI_API cui_id cui_focused_id(cui_ctx *ui);
/* 请求任意可聚焦控件的键盘焦点（该控件下次构建时生效；传 0 清除焦点）。 */
CUI_API void cui_focus_id(cui_ctx *ui, cui_id id);
CUI_API bool cui_window_focused(cui_ctx *ui);

/* `id` 是否拥有键盘焦点且显示其焦点环；供绘制回调使用。 */
CUI_API bool cui_focus_visible(cui_ctx *ui, cui_id id);

/* 帧级 arena 分配：零初始化的内存，有效直到下一次 cui_begin_frame。适用于将临时
 * 字符串或切片传入延迟执行的 cui_canvas 绘制回调，而不产生堆分配。上下文为空、
 * 尺寸为零或帧 arena 无法表示的尺寸时返回 NULL。 */
CUI_API void *cui_frame_alloc(cui_ctx *ui, size_t size);
CUI_API char *cui_frame_strdup(cui_ctx *ui, const char *s);

/* 原始 DEFLATE 解包（RFC 1951，**没有** zlib 的 2 字节头与 Adler 校验）。
 * 内嵌字体用的就是这条解码器，这里把它开放给宿主打包资源用：打包端用 zlib 的
 * `compressobj(..., wbits=-15)` 或任何 raw DEFLATE 编码都行。
 * 返回写进 dst 的字节数；输入损坏或 dst 放不下时返回 0（不抛错、不部分解包）。
 * 空输入返回 0，调用方应把 0 当成失败。 */
CUI_API size_t cui_inflate_raw(const void *src, size_t src_len, void *dst, size_t dst_cap);

/* 标记画布中接管滚轮的部分，用于像内建图表、图形和时间线那样缩放、平移或滚动其
 * 绘制内容的画布。从绘制回调中调用；在该矩形上滚轮停在此处，而不会滚动外层的滚
 * 动区域或页面。给它一个自己的 id，而不是画布的 id：该区域以该 id 保存滚动状态。
 * 禁用作用域中的画布不标记任何内容，因此那里滚轮会滚动页面。与所有命中区域一样，
 * 该区域是上一帧绘制的那个。 */
CUI_API void cui_wheel_region(cui_ctx *ui, cui_id id, cui_rect rect);
/* 返回本帧指向某个 cui_wheel_region id 的滚轮，以行数和 +y 向上表示，与
 * cui_input_scroll给出的方式相同，并消费它，因此每帧只调用一次。没有滚轮到来时
 * 返回 false 且不改动*delta；在禁用作用域中同样如此：请在构建画布的那个作用域中
 * 调用它。 */
CUI_API bool cui_wheel_take(cui_ctx *ui, cui_id id, cui_vec2 *delta);

/* 为你自己的组件提供按 id 的持久存储（首次使用时清零）。约 300 帧未使用的状态会
 * 被释放（若再次出现则重新清零），因此适用于可重建的内容。对于其中持有的资源，
 * 例如纹理，设置一个释放它们的函数：在状态消失或上下文销毁时运行。 */
CUI_API void *cui_state(cui_ctx *ui, cui_id id, size_t size);
CUI_API void cui_state_on_free(cui_ctx *ui, cui_id id, void (*fn)(cui_ctx *ui, void *data));

/* 动画辅助。数值通过弹簧趋向目标，并在运动过程中请求帧。减少动态效果时直接跳
 * 变。 */
CUI_API float cui_animate(cui_ctx *ui, cui_id id, float target);                 /* 平滑，无过冲 */
CUI_API float cui_animate_spring(cui_ctx *ui, cui_id id, float target, float duration, float bounce);

/* ------------------------------------------------------------------------ */
/* 绘制数据（由渲染器消费） */
/* ------------------------------------------------------------------------ */

/* 顶点着色模式。参考着色器见 docs/rendering.md。 */
enum { CUI_SHADE_TEXT = 0, CUI_SHADE_RRECT = 1, CUI_SHADE_SHADOW = 2, CUI_SHADE_IMAGE = 3, CUI_SHADE_SOLID = 4,
       CUI_SHADE_DITHER = 5   /* 有序抖动：在 border <= threshold(u, v) < color.a 处绘制 border_color 的点 */ };

typedef struct cui_vertex {
    float x, y;            /* 像素位置 */
    float u, v;            /* 纹理坐标 */
    float lx, ly;          /* 相对于形状中心的位置，像素 */
    float hw, hh;          /* 形状的半尺寸，像素 */
    float r_tl, r_tr, r_br, r_bl;  /* 圆角半径，像素 */
    float border;          /* 边框宽度（RRECT）或模糊 sigma（SHADOW） */
    float mode;            /* CUI_SHADE_* */
    cui_color color;       /* 填充 */
    cui_color border_color;
} cui_vertex;

typedef struct cui_draw_cmd {
    cui_rect clip;         /* 像素 */
    cui_texture texture;   /* 0 = 字体图集 */
    uint32_t index_offset;
    uint32_t index_count;
} cui_draw_cmd;

/* v1.6：垂直滚动区域整像素移动的可选提示（下一帧前有效）。渲染器可忽略；
 * 增量渲染器须先验证再平移像素。当前本地 layout 尚未发射（count=0），待后续移植。 */
typedef struct cui_scroll_blit {
    cui_id id;
    int x0, y0, x1, y1;         /* 半开 [x0,x1)x[y0,y1) 裁剪视口，帧缓冲像素 */
    int dy_px;                  /* 新旧 scroll_y 差（像素，正=内容上移） */
    int scroll_y_px;            /* 当前垂直滚动偏移（像素） */
    int cmd_first, cmd_last;    /* commands 半开区间 */
} cui_scroll_blit;

typedef struct cui_draw_data {
    const cui_vertex *vertices;
    int vertex_count;
    const uint32_t *indices;
    int index_count;
    const cui_draw_cmd *commands;
    int command_count;
    int width_px, height_px;   /* 帧缓冲尺寸 */
    cui_color clear_color;
    cui_texture font_atlas;
    const cui_scroll_blit *scroll_blits;
    int scroll_blit_count;
} cui_draw_data;

/* 在 cui_end_frame 之后有效，直至下一次 cui_begin_frame。 */
CUI_API const cui_draw_data *cui_get_draw_data(cui_ctx *ui);

/* ------------------------------------------------------------------------ */
/* 具名参数宏 */
/* ------------------------------------------------------------------------ */

#ifndef __cplusplus
#define CUI__OPTS(type, ...) (&(type){ ._ = 0, __VA_ARGS__ })
#define CUI__CAT2(a, b) a##b
#define CUI__CAT(a, b) CUI__CAT2(a, b)
#define CUI__V CUI__CAT(cui__scope_, __LINE__)
/* 在 begin 与 end 之间运行一次 body。 */
#define CUI__SCOPE(begin, end) for (int CUI__V = ((void)(begin), 0); !CUI__V; CUI__V = 1, (end))
/* 仅当 begin 返回 true 时运行 body（以及 end）。 */
#define CUI__SCOPE_IF(begin, end) for (int CUI__V = !(begin); !CUI__V; CUI__V = 1, (end))

/* 自定义标题栏：应用自绘代替系统 caption（需 desc.custom_title_bar / cui_app_set_custom_title_bar）。
 * 条内可放任意控件；空白处拖动移动窗口，双击最大化。系统窗口按钮（最小化/最大化/关闭）
 * 由平台经 window_button 钩子执行。侧边栏可用 .no_window_buttons 分段伸入标题栏。 */
typedef struct cui_title_bar_opts {
    int _;
    const char *icon;          /* 标题前的图标，强调色 */
    bool app_icon;             /* 改用程序/窗口真实图标（平台 app_icon 钩子），优先于 icon 字形 */
    const char *title;         /* 应用或文档名 */
    bool no_border;            /* 条下不画细线 */
    bool no_window_buttons;    /* 侧边栏上的分段：窗口按钮在另一段 */
} cui_title_bar_opts;
CUI_API void cui_title_bar_begin(cui_ctx *ui, const char *id, const cui_title_bar_opts *opts);
CUI_API void cui_title_bar_end(cui_ctx *ui);

#define cui_box(ui, ...)        CUI__SCOPE(cui_box_begin((ui), CUI__OPTS(cui_box, __VA_ARGS__)), cui_box_end(ui))
#define cui_row(ui, ...)        CUI__SCOPE(cui_row_begin((ui), CUI__OPTS(cui_box, __VA_ARGS__)), cui_box_end(ui))
#define cui_column(ui, ...)     CUI__SCOPE(cui_column_begin((ui), CUI__OPTS(cui_box, __VA_ARGS__)), cui_box_end(ui))
#define cui_card(ui, ...)       CUI__SCOPE(cui_card_begin((ui), CUI__OPTS(cui_card_opts, __VA_ARGS__)), cui_card_end(ui))
#define cui_title_bar(ui, id, ...)          CUI__SCOPE(cui_title_bar_begin((ui), (id), CUI__OPTS(cui_title_bar_opts, __VA_ARGS__)), cui_title_bar_end(ui))
#define cui_scroll(ui, ...)     CUI__SCOPE(cui_scroll_begin((ui), CUI__OPTS(cui_scroll_opts, __VA_ARGS__)), cui_scroll_end(ui))
#define cui_split(ui, id, ratio, ...) CUI__SCOPE(cui_split_begin((ui), (id), (ratio), CUI__OPTS(cui_split_opts, __VA_ARGS__)), cui_split_end(ui))
#define cui_id_scope(ui, str)   CUI__SCOPE(cui_push_id((ui), (str)), cui_pop_id(ui))
#define cui_disabled_scope(ui, d) CUI__SCOPE(cui_push_disabled((ui), (d)), cui_pop_disabled(ui))
#define cui_focus_scope(ui, id, active) CUI__SCOPE(cui_push_focus_scope((ui), (id), (active)), cui_pop_focus_scope(ui))

#define cui_text(ui, text, ...)             cui_text_ex((ui), (text), CUI__OPTS(cui_text_opts, __VA_ARGS__))
#define cui_button(ui, label, ...)          cui_button_ex((ui), (label), CUI__OPTS(cui_button_opts, __VA_ARGS__))
#define cui_icon_button(ui, icon, ...)      cui_icon_button_ex((ui), (icon), CUI__OPTS(cui_button_opts, __VA_ARGS__))
#define cui_segmented(ui, id, items, n, idx, ...) cui_segmented_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_segmented_opts, __VA_ARGS__))
#define cui_checkbox(ui, label, v, ...)     cui_checkbox_ex((ui), (label), (v), CUI__OPTS(cui_check_opts, __VA_ARGS__))
#define cui_switch(ui, label, v, ...)       cui_switch_ex((ui), (label), (v), CUI__OPTS(cui_check_opts, __VA_ARGS__))
#define cui_radio(ui, label, v, opt, ...)   cui_radio_ex((ui), (label), (v), (opt), CUI__OPTS(cui_check_opts, __VA_ARGS__))
#define cui_slider(ui, label, v, lo, hi, ...) cui_slider_ex((ui), (label), (v), (lo), (hi), CUI__OPTS(cui_slider_opts, __VA_ARGS__))
#define cui_chip(ui, label, sel, ...)       cui_chip_ex((ui), (label), (sel), CUI__OPTS(cui_chip_opts, __VA_ARGS__))
#define cui_input(ui, id, buf, cap, ...)    cui_input_ex((ui), (id), (buf), (cap), CUI__OPTS(cui_input_opts, __VA_ARGS__))
#define cui_textarea(ui, id, buf, cap, ...) cui_textarea_ex((ui), (id), (buf), (cap), CUI__OPTS(cui_input_opts, __VA_ARGS__))
#define cui_search(ui, id, buf, cap, ...)   cui_search_ex((ui), (id), (buf), (cap), CUI__OPTS(cui_input_opts, __VA_ARGS__))
#define cui_number(ui, id, v, lo, hi, ...)  cui_number_ex((ui), (id), (v), (lo), (hi), CUI__OPTS(cui_number_opts, __VA_ARGS__))
#define cui_select(ui, id, items, n, idx, ...) cui_select_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_select_opts, __VA_ARGS__))
#define cui_date_picker(ui, id, v, ...)     cui_date_picker_ex((ui), (id), (v), CUI__OPTS(cui_date_opts, __VA_ARGS__))
#define cui_tabs(ui, id, items, n, idx, ...) cui_tabs_ex((ui), (id), (items), (n), (idx), CUI__OPTS(cui_tabs_opts, __VA_ARGS__))
#define cui_nav_item(ui, label, ...)        cui_nav_item_ex((ui), (label), CUI__OPTS(cui_nav_opts, __VA_ARGS__))
#define cui_popover(ui, id, ...)            CUI__SCOPE_IF(cui_popover_begin((ui), (id), CUI__OPTS(cui_popover_opts, __VA_ARGS__)), cui_popover_end(ui))
#define cui_image_viewer(ui, id, tex, w, h, view, ...) cui_image_viewer_ex((ui), (id), (tex), (w), (h), (view), CUI__OPTS(cui_image_viewer_opts, __VA_ARGS__))
#define cui_cropper(ui, id, tex, w, h, crop, ...) cui_cropper_ex((ui), (id), (tex), (w), (h), (crop), CUI__OPTS(cui_cropper_opts, __VA_ARGS__))
#define cui_tour(ui, id, steps, count, step, ...) cui_tour_ex((ui), (id), (steps), (count), (step), CUI__OPTS(cui_tour_opts, __VA_ARGS__))
#define cui_menu(ui, label, ...)            CUI__SCOPE_IF(cui_menu_begin((ui), (label), CUI__OPTS(cui_menu_opts, __VA_ARGS__)), cui_menu_end(ui))
#define cui_context_menu(ui, id)            CUI__SCOPE_IF(cui_context_menu_begin((ui), (id)), cui_context_menu_end(ui))
#define cui_tree_table_menu(ui, id, node)  CUI__SCOPE_IF(cui_tree_table_menu_begin((ui), (id), (node)), cui_tree_table_menu_end(ui))
#define cui_menu_item(ui, label, ...)       cui_menu_item_ex((ui), (label), CUI__OPTS(cui_menu_item_opts, __VA_ARGS__))
#define cui_menu_submenu(ui, label, ...)    CUI__SCOPE_IF(cui_menu_submenu_begin((ui), (label), CUI__OPTS(cui_menu_submenu_opts, __VA_ARGS__)), cui_menu_submenu_end(ui))
#define cui_dialog(ui, title, open, ...)    CUI__SCOPE_IF(cui_dialog_begin((ui), (title), (open), CUI__OPTS(cui_dialog_opts, __VA_ARGS__)), cui_dialog_end(ui))
#define cui_dialog_footer(ui)               CUI__SCOPE(cui_dialog_footer_begin(ui), cui_dialog_footer_end(ui))
#define cui_sheet(ui, title, open, ...)     CUI__SCOPE_IF(cui_sheet_begin((ui), (title), (open), CUI__OPTS(cui_sheet_opts, __VA_ARGS__)), cui_sheet_end(ui))
#define cui_toast(ui, title, ...)           cui_toast_ex((ui), (title), CUI__OPTS(cui_toast_opts, __VA_ARGS__))
#define cui_alert(ui, title, ...)           cui_alert_ex((ui), (title), CUI__OPTS(cui_alert_opts, __VA_ARGS__))
#define cui_progress(ui, value, ...)        cui_progress_ex((ui), (value), CUI__OPTS(cui_progress_opts, __VA_ARGS__))
#define cui_spinner(ui, size, ...)          cui_spinner_ex((ui), (size), CUI__OPTS(cui_spinner_opts, __VA_ARGS__))
#define cui_skeleton_group(ui, ...)         CUI__SCOPE(cui_skeleton_group_begin_ex((ui), CUI__OPTS(cui_skeleton_group_opts, __VA_ARGS__)), cui_skeleton_group_end(ui))
#define cui_badge(ui, text, ...)            cui_badge_ex((ui), (text), CUI__OPTS(cui_badge_opts, __VA_ARGS__))
#define cui_avatar(ui, name, ...)           cui_avatar_ex((ui), (name), CUI__OPTS(cui_avatar_opts, __VA_ARGS__))
#define cui_empty_state(ui, title, ...)     cui_empty_state_ex((ui), (title), CUI__OPTS(cui_empty_opts, __VA_ARGS__))
#define cui_metric(ui, label, value, ...)   cui_metric_ex((ui), (label), (value), CUI__OPTS(cui_metric_opts, __VA_ARGS__))
#define cui_accordion(ui, title, open)      CUI__SCOPE_IF(cui_accordion_begin((ui), (title), (open)), cui_accordion_end(ui))
#define cui_tree(ui, label, open, ...)      CUI__SCOPE_IF(cui_tree_begin((ui), (label), (open), CUI__OPTS(cui_tree_opts, __VA_ARGS__)), cui_tree_end(ui))
#define cui_list_item(ui, title, ...)       cui_list_item_ex((ui), (title), CUI__OPTS(cui_list_item_opts, __VA_ARGS__))
#define cui_virtual_list(ui, id, n, rh, h, first, last) CUI__SCOPE(cui_virtual_list_begin((ui), (id), (n), (rh), (h), (first), (last)), cui_virtual_list_end(ui))
#define cui_table(ui, id, cols, ncols, ...) CUI__SCOPE_IF(cui_table_begin_ex((ui), (id), (cols), (ncols), CUI__OPTS(cui_table_opts, __VA_ARGS__)), cui_table_end(ui))
#define cui_table_group_row(ui, open, ...)  cui_table_group_row_ex((ui), (open), CUI__OPTS(cui_table_group_row_opts, __VA_ARGS__))
#define cui_line_chart(ui, id, s, n, ...)   cui_line_chart_ex((ui), (id), (s), (n), CUI__OPTS(cui_chart_opts, __VA_ARGS__))
#define cui_bar_chart(ui, id, s, n, ...)    cui_bar_chart_ex((ui), (id), (s), (n), CUI__OPTS(cui_chart_opts, __VA_ARGS__))
#define cui_donut_chart(ui, id, v, l, n, ...) cui_donut_chart_ex((ui), (id), (v), (l), (n), CUI__OPTS(cui_chart_opts, __VA_ARGS__))
#define cui_pattern_meter(ui, id, parts, n, ...) cui_pattern_meter_ex((ui), (id), (parts), (n), CUI__OPTS(cui_pattern_meter_opts, __VA_ARGS__))
#define cui_image(ui, tex, ...)             cui_image_ex((ui), (tex), CUI__OPTS(cui_image_opts, __VA_ARGS__))
#define cui_radio_cards(ui, id, ch, n, idx, ...) cui_radio_cards_ex((ui), (id), (ch), (n), (idx), CUI__OPTS(cui_radio_cards_opts, __VA_ARGS__))
#define cui_tag_input(ui, id, buf, cap, ...) cui_tag_input_ex((ui), (id), (buf), (cap), CUI__OPTS(cui_tag_opts, __VA_ARGS__))
#define cui_button_group(ui)                CUI__SCOPE(cui_button_group_begin(ui), cui_button_group_end(ui))
#define cui_group(ui, size)                 CUI__SCOPE(cui_group_begin((ui), (size)), cui_group_end(ui))
#define cui_hold_button(ui, label, ...)     cui_hold_button_ex((ui), (label), CUI__OPTS(cui_hold_opts, __VA_ARGS__))
#define cui_reorder_item(ui, pos)           CUI__SCOPE(cui_reorder_item_begin((ui), (pos)), cui_reorder_item_end(ui))
#define cui_reorder_begin(ui, id, order, n, ...) cui_reorder_begin_ex((ui), (id), (order), (n), CUI__OPTS(cui_reorder_opts, __VA_ARGS__))
#define cui_timeline_item(ui, title, ...)   cui_timeline_item_ex((ui), (title), CUI__OPTS(cui_timeline_opts, __VA_ARGS__))
#define cui_kanban_column_begin(ui, title, count, ...) cui_kanban_column_begin_ex((ui), (title), (count), CUI__OPTS(cui_kanban_column_opts, __VA_ARGS__))
#define cui_week_calendar(ui, id, week, events, count, ...) cui_week_calendar_ex((ui), (id), (week), (events), (count), CUI__OPTS(cui_week_opts, __VA_ARGS__))
#define cui_month_calendar(ui, id, month, events, count, ...) cui_month_calendar_ex((ui), (id), (month), (events), (count), CUI__OPTS(cui_month_opts, __VA_ARGS__))
#define cui_gantt(ui, id, tasks, count, origin, days, ...) cui_gantt_ex((ui), (id), (tasks), (count), (origin), (days), CUI__OPTS(cui_gantt_opts, __VA_ARGS__))
#define cui_reasoning(ui, id, ...)          CUI__SCOPE_IF(cui_reasoning_begin((ui), (id), CUI__OPTS(cui_reasoning_opts, __VA_ARGS__)), cui_reasoning_end(ui))
#define cui_tool_call(ui, id, name, ...)    cui_tool_call_ex((ui), (id), (name), CUI__OPTS(cui_tool_call_opts, __VA_ARGS__))
#define cui_agent_plan(ui, id, steps, n, ...) cui_agent_plan_ex((ui), (id), (steps), (n), CUI__OPTS(cui_agent_plan_opts, __VA_ARGS__))
#define cui_agent_status(ui, text, ...)     cui_agent_status_ex((ui), (text), CUI__OPTS(cui_agent_status_opts, __VA_ARGS__))
#define cui_context_meter(ui, id, used, limit, ...) cui_context_meter_ex((ui), (id), (used), (limit), CUI__OPTS(cui_context_opts, __VA_ARGS__))
#define cui_response_actions(ui, id, ...)   cui_response_actions_ex((ui), (id), CUI__OPTS(cui_response_actions_opts, __VA_ARGS__))
#define cui_prompt_suggestions(ui, id, items, n, ...) cui_prompt_suggestions_ex((ui), (id), (items), (n), CUI__OPTS(cui_prompt_suggestions_opts, __VA_ARGS__))
#define cui_model_picker(ui, id, models, n, sel, ...) cui_model_picker_ex((ui), (id), (models), (n), (sel), CUI__OPTS(cui_model_picker_opts, __VA_ARGS__))
#define cui_chat_composer(ui, id, buf, cap, ...) cui_chat_composer_ex((ui), (id), (buf), (cap), CUI__OPTS(cui_composer_opts, __VA_ARGS__))
#define cui_voice_orb(ui, id, state, level, ...) cui_voice_orb_ex((ui), (id), (state), (level), CUI__OPTS(cui_voice_orb_opts, __VA_ARGS__))
#define cui_voice_wave(ui, id, levels, n, ...) cui_voice_wave_ex((ui), (id), (levels), (n), CUI__OPTS(cui_voice_wave_opts, __VA_ARGS__))
#define cui_voice_note(ui, id, note, ...)   cui_voice_note_ex((ui), (id), (note), CUI__OPTS(cui_voice_note_opts, __VA_ARGS__))
#define cui_voice_session(ui, id, state, levels, n, ...) cui_voice_session_ex((ui), (id), (state), (levels), (n), CUI__OPTS(cui_voice_session_opts, __VA_ARGS__))
#define cui_shimmer_text(ui, text, ...)    cui_shimmer_text_ex((ui), (text), CUI__OPTS(cui_text_fx_opts, __VA_ARGS__))
#define cui_typewriter(ui, id, text, ...)   cui_typewriter_ex((ui), (id), (text), CUI__OPTS(cui_text_fx_opts, __VA_ARGS__))
#define cui_text_reveal(ui, id, text, ...)  cui_text_reveal_ex((ui), (id), (text), CUI__OPTS(cui_text_fx_opts, __VA_ARGS__))
#define cui_word_rotate(ui, id, words, n, interval, ...) cui_word_rotate_ex((ui), (id), (words), (n), (interval), CUI__OPTS(cui_text_fx_opts, __VA_ARGS__))
#define cui_number_roll(ui, id, text, ...)  cui_number_roll_ex((ui), (id), (text), CUI__OPTS(cui_text_fx_opts, __VA_ARGS__))
#define cui_gradient_text(ui, text, ...)  cui_gradient_text_ex((ui), (text), CUI__OPTS(cui_gradient_text_opts, __VA_ARGS__))
#define cui_spotlight(ui, id, ...)          CUI__SCOPE(cui_spotlight_begin((ui), (id), CUI__OPTS(cui_spotlight_opts, __VA_ARGS__)), cui_spotlight_end(ui))
#define cui_loader(ui, ...)                 cui_loader_ex((ui), CUI__OPTS(cui_loader_opts, __VA_ARGS__))
#define cui_dock(ui, id, ...)               CUI__SCOPE(cui_dock_begin((ui), (id), CUI__OPTS(cui_dock_opts, __VA_ARGS__)), cui_dock_end(ui))
#define cui_dock_item(ui, icon, label, ...) cui_dock_item_ex((ui), (icon), (label), CUI__OPTS(cui_dock_item_opts, __VA_ARGS__))
#define cui_tab_bar(ui, id, items, n, sel, ...) cui_tab_bar_ex((ui), (id), (items), (n), (sel), CUI__OPTS(cui_tab_bar_opts, __VA_ARGS__))
#define cui_control_tile(ui, label, on, ...) cui_control_tile_ex((ui), (label), (on), CUI__OPTS(cui_tile_opts, __VA_ARGS__))
#define cui_waveform(ui, id, peaks, n, progress, ...) cui_waveform_ex((ui), (id), (peaks), (n), (progress), CUI__OPTS(cui_waveform_opts, __VA_ARGS__))
#define cui_now_playing(ui, id, np, ...)    cui_now_playing_ex((ui), (id), (np), CUI__OPTS(cui_now_playing_opts, __VA_ARGS__))
#define cui_heatmap(ui, id, v, rows, cols, ...) cui_heatmap_ex((ui), (id), (v), (rows), (cols), CUI__OPTS(cui_heatmap_opts, __VA_ARGS__))
#define cui_calendar_heatmap(ui, id, start, v, days, ...) cui_calendar_heatmap_ex((ui), (id), (start), (v), (days), CUI__OPTS(cui_calendar_heatmap_opts, __VA_ARGS__))
#define cui_treemap(ui, id, items, n, ...)  cui_treemap_ex((ui), (id), (items), (n), CUI__OPTS(cui_treemap_opts, __VA_ARGS__))
#define cui_radar_chart(ui, id, s, n, axes, na, ...) cui_radar_chart_ex((ui), (id), (s), (n), (axes), (na), CUI__OPTS(cui_radar_opts, __VA_ARGS__))
#define cui_funnel(ui, id, stages, n, ...)  cui_funnel_ex((ui), (id), (stages), (n), CUI__OPTS(cui_funnel_opts, __VA_ARGS__))
#define cui_sankey(ui, id, nodes, nn, links, nl, ...) cui_sankey_ex((ui), (id), (nodes), (nn), (links), (nl), CUI__OPTS(cui_sankey_opts, __VA_ARGS__))
#define cui_waffle(ui, id, items, n, ...)   cui_waffle_ex((ui), (id), (items), (n), CUI__OPTS(cui_waffle_opts, __VA_ARGS__))
#define cui_split_bar(ui, id, items, n, ...) cui_split_bar_ex((ui), (id), (items), (n), CUI__OPTS(cui_split_bar_opts, __VA_ARGS__))
#define cui_bar_list(ui, id, items, n, ...) cui_bar_list_ex((ui), (id), (items), (n), CUI__OPTS(cui_bar_list_opts, __VA_ARGS__))
#define cui_activity_rings(ui, id, rings, n, ...) cui_activity_rings_ex((ui), (id), (rings), (n), CUI__OPTS(cui_rings_opts, __VA_ARGS__))
#define cui_scatter_chart(ui, id, s, n, ...) cui_scatter_chart_ex((ui), (id), (s), (n), CUI__OPTS(cui_scatter_opts, __VA_ARGS__))
#define cui_radial_gauge(ui, id, value, min, max, ...) cui_radial_gauge_ex((ui), (id), (value), (min), (max), CUI__OPTS(cui_radial_gauge_opts, __VA_ARGS__))
#define cui_candlestick(ui, id, candles, count, ...) cui_candlestick_ex((ui), (id), (candles), (count), CUI__OPTS(cui_candlestick_opts, __VA_ARGS__))
#define cui_chat_message(ui, text, ...)     cui_chat_message_ex((ui), (text), CUI__OPTS(cui_chat_opts, __VA_ARGS__))
#define cui_comment(ui, id, author, text, ...) cui_comment_ex((ui), (id), (author), (text), CUI__OPTS(cui_comment_opts, __VA_ARGS__))
#define cui_carousel(ui, id, count, index, ...) CUI__SCOPE(cui_carousel_begin((ui), (id), (count), (index), CUI__OPTS(cui_carousel_opts, __VA_ARGS__)), cui_carousel_end(ui))
#define cui_carousel_slide(ui)              CUI__SCOPE(cui_carousel_slide_begin(ui), cui_carousel_slide_end(ui))
#define cui_image_compare(ui, id, before, after, pos, ...) cui_image_compare_ex((ui), (id), (before), (after), (pos), CUI__OPTS(cui_compare_opts, __VA_ARGS__))
#define cui_card_stack_item(ui, depth)      CUI__SCOPE(cui_card_stack_item_begin((ui), (depth)), cui_card_stack_item_end(ui))
#define cui_counter(ui, id, value, ...)     cui_counter_ex((ui), (id), (value), CUI__OPTS(cui_counter_opts, __VA_ARGS__))
#define cui_ticker(ui, id, items, count, ...) cui_ticker_ex((ui), (id), (items), (count), CUI__OPTS(cui_ticker_opts, __VA_ARGS__))
#define cui_data_grid_begin(ui, id, cols, ncols, rows, first, last, ...) cui_data_grid_begin_ex((ui), (id), (cols), (ncols), (rows), (first), (last), CUI__OPTS(cui_grid_opts, __VA_ARGS__))
#define cui_code_block(ui, id, code, ...)   cui_code_block_ex((ui), (id), (code), CUI__OPTS(cui_code_opts, __VA_ARGS__))
#define cui_json_view(ui, id, json, ...)    cui_json_view_ex((ui), (id), (json), CUI__OPTS(cui_json_opts, __VA_ARGS__))
#define cui_hover_card(ui, id, ...)         CUI__SCOPE_IF(cui_hover_card_begin((ui), (id), CUI__OPTS(cui_hover_card_opts, __VA_ARGS__)), cui_hover_card_end(ui))
#define cui_confirm_popover(ui, id, ...)    cui_confirm_popover_ex((ui), (id), CUI__OPTS(cui_confirm_popover_opts, __VA_ARGS__))
#define cui_expandable_text(ui, id, text, ...) cui_expandable_text_ex((ui), (id), (text), CUI__OPTS(cui_expandable_text_opts, __VA_ARGS__))
#define cui_expandable_card(ui, title, open, ...) CUI__SCOPE_IF(cui_expandable_card_begin((ui), (title), (open), CUI__OPTS(cui_expandable_card_opts, __VA_ARGS__)), cui_expandable_card_end(ui))
#define cui_banner(ui, text, open, ...)     cui_banner_ex((ui), (text), (open), CUI__OPTS(cui_banner_opts, __VA_ARGS__))
#define cui_countdown(ui, id, seconds, ...) cui_countdown_ex((ui), (id), (seconds), CUI__OPTS(cui_countdown_opts, __VA_ARGS__))
#define cui_checklist(ui, id, steps, count, ...) cui_checklist_ex((ui), (id), (steps), (count), CUI__OPTS(cui_checklist_opts, __VA_ARGS__))
#define cui_veil(ui, id, revealed, ...)    CUI__SCOPE(cui_veil_begin_ex((ui), (id), (revealed), CUI__OPTS(cui_veil_opts, __VA_ARGS__)), cui_veil_end(ui))
#define cui_multi_select(ui, id, items, count, selected, ...) cui_multi_select_ex((ui), (id), (items), (count), (selected), CUI__OPTS(cui_multi_select_opts, __VA_ARGS__))
#define cui_date_range_picker(ui, id, range, ...) cui_date_range_picker_ex((ui), (id), (range), CUI__OPTS(cui_date_range_opts, __VA_ARGS__))
#define cui_time_picker(ui, id, hour, minute, ...) cui_time_picker_ex((ui), (id), (hour), (minute), CUI__OPTS(cui_time_opts, __VA_ARGS__))
#define cui_wheel_picker(ui, id, items, count, index, ...) cui_wheel_picker_ex((ui), (id), (items), (count), (index), CUI__OPTS(cui_wheel_opts, __VA_ARGS__))
#define cui_ruler_slider(ui, label, value, min, max, ...) cui_ruler_slider_ex((ui), (label), (value), (min), (max), CUI__OPTS(cui_ruler_opts, __VA_ARGS__))
#define cui_histogram_slider(ui, label, bins, n, lo, hi, min, max, ...) cui_histogram_slider_ex((ui), (label), (bins), (n), (lo), (hi), (min), (max), CUI__OPTS(cui_histogram_opts, __VA_ARGS__))
#define cui_knob(ui, id, value, min, max, ...) cui_knob_ex((ui), (id), (value), (min), (max), CUI__OPTS(cui_knob_opts, __VA_ARGS__))
#define cui_fader(ui, id, value, min, max, ...) cui_fader_ex((ui), (id), (value), (min), (max), CUI__OPTS(cui_fader_opts, __VA_ARGS__))
#define cui_level_meter(ui, id, levels, channels, ...) cui_level_meter_ex((ui), (id), (levels), (channels), CUI__OPTS(cui_level_meter_opts, __VA_ARGS__))
#define cui_signature_pad(ui, id, ...)      cui_signature_pad_ex((ui), (id), CUI__OPTS(cui_signature_opts, __VA_ARGS__))
#define cui_dropzone(ui, id, ...)           cui_dropzone_ex((ui), (id), CUI__OPTS(cui_dropzone_opts, __VA_ARGS__))
#define cui_split_button(ui, label, items, count, ...) cui_split_button_ex((ui), (label), (items), (count), CUI__OPTS(cui_split_button_opts, __VA_ARGS__))
#define cui_toggle_group(ui, id, labels, count, values, ...) cui_toggle_group_ex((ui), (id), (labels), (count), (values), CUI__OPTS(cui_toggle_group_opts, __VA_ARGS__))
#define cui_confirm_button(ui, label, ...)  cui_confirm_button_ex((ui), (label), CUI__OPTS(cui_confirm_opts, __VA_ARGS__))
#define cui_status_button(ui, label, status, ...) cui_status_button_ex((ui), (label), (status), CUI__OPTS(cui_status_button_opts, __VA_ARGS__))
#define cui_speed_dial(ui, id, actions, count, ...) cui_speed_dial_ex((ui), (id), (actions), (count), CUI__OPTS(cui_speed_dial_opts, __VA_ARGS__))
#define cui_user_menu(ui, name, ...)        CUI__SCOPE_IF(cui_user_menu_begin((ui), (name), CUI__OPTS(cui_user_menu_opts, __VA_ARGS__)), cui_user_menu_end(ui))
#define cui_inline_edit(ui, id, buf, cap, ...) cui_inline_edit_ex((ui), (id), (buf), (cap), CUI__OPTS(cui_inline_edit_opts, __VA_ARGS__))
#define cui_scrub(ui, label, value, min, max, ...) cui_scrub_ex((ui), (label), (value), (min), (max), CUI__OPTS(cui_scrub_opts, __VA_ARGS__))
#define cui_money_input(ui, id, value, ...) cui_money_input_ex((ui), (id), (value), CUI__OPTS(cui_money_opts, __VA_ARGS__))
#define cui_shortcut_recorder(ui, id, combo, ...) cui_shortcut_recorder_ex((ui), (id), (combo), CUI__OPTS(cui_shortcut_recorder_opts, __VA_ARGS__))
/* 应用外壳 */
#define cui_menu_bar(ui, id, ...)           CUI__SCOPE(cui_menu_bar_begin((ui), (id), CUI__OPTS(cui_menu_bar_opts, __VA_ARGS__)), cui_menu_bar_end(ui))
#define cui_menu_bar_menu(ui, label, ...)   CUI__SCOPE_IF(cui_menu_bar_menu_begin((ui), (label), CUI__OPTS(cui_menu_bar_menu_opts, __VA_ARGS__)), cui_menu_bar_menu_end(ui))
#define cui_toolbar(ui, id, ...)            CUI__SCOPE(cui_toolbar_begin((ui), (id), CUI__OPTS(cui_toolbar_opts, __VA_ARGS__)), cui_toolbar_end(ui))
#define cui_toolbar_button(ui, icon, ...)   cui_toolbar_button_ex((ui), (icon), CUI__OPTS(cui_tool_opts, __VA_ARGS__))
#define cui_toolbar_group(ui)               CUI__SCOPE(cui_toolbar_group_begin(ui), cui_toolbar_group_end(ui))
#define cui_toolbar_radio(ui, id, icons, n, index, ...) cui_toolbar_radio_ex((ui), (id), (icons), (n), (index), CUI__OPTS(cui_toolbar_radio_opts, __VA_ARGS__))
#define cui_toolbar_primary(ui, icon, ...)  cui_toolbar_primary_ex((ui), (icon), CUI__OPTS(cui_tool_opts, __VA_ARGS__))
#define cui_toolbar_cycle(ui, id, items, n, index, ...) cui_toolbar_cycle_ex((ui), (id), (items), (n), (index), CUI__OPTS(cui_tool_opts, __VA_ARGS__))
#define cui_status_bar(ui, id, ...)         CUI__SCOPE(cui_status_bar_begin((ui), (id), CUI__OPTS(cui_status_bar_opts, __VA_ARGS__)), cui_status_bar_end(ui))
#define cui_status_bar_text(ui, text, ...)  cui_status_bar_text_ex((ui), (text), CUI__OPTS(cui_status_item_opts, __VA_ARGS__))
#define cui_status_bar_item(ui, label, ...) cui_status_bar_item_ex((ui), (label), CUI__OPTS(cui_status_item_opts, __VA_ARGS__))
#define cui_status_bar_progress(ui, value, ...) cui_status_bar_progress_ex((ui), (value), CUI__OPTS(cui_status_progress_opts, __VA_ARGS__))
#define cui_doc_tabs(ui, id, tabs, count, selected, ...) cui_doc_tabs_ex((ui), (id), (tabs), (count), (selected), CUI__OPTS(cui_doc_tabs_opts, __VA_ARGS__))
/* 工具面板 */
#define cui_inspector_begin(ui, id, ...)    cui_inspector_begin_ex((ui), (id), CUI__OPTS(cui_inspector_opts, __VA_ARGS__))
#define cui_inspector(ui, id, ...)          CUI__SCOPE_IF(cui_inspector_begin_ex((ui), (id), CUI__OPTS(cui_inspector_opts, __VA_ARGS__)), cui_inspector_end(ui))
#define cui_prop_float(ui, label, v, ...)   cui_prop_float_ex((ui), (label), (v), CUI__OPTS(cui_prop_opts, __VA_ARGS__))
#define cui_prop_int(ui, label, v, ...)     cui_prop_int_ex((ui), (label), (v), CUI__OPTS(cui_prop_opts, __VA_ARGS__))
#define cui_prop_text(ui, label, buf, cap, ...) cui_prop_text_ex((ui), (label), (buf), (cap), CUI__OPTS(cui_prop_opts, __VA_ARGS__))
#define cui_prop_bool(ui, label, v, ...)    cui_prop_bool_ex((ui), (label), (v), CUI__OPTS(cui_prop_opts, __VA_ARGS__))
#define cui_prop_enum(ui, label, items, n, idx, ...) cui_prop_enum_ex((ui), (label), (items), (n), (idx), CUI__OPTS(cui_prop_opts, __VA_ARGS__))
#define cui_prop_color(ui, label, v, ...)   cui_prop_color_ex((ui), (label), (v), CUI__OPTS(cui_prop_opts, __VA_ARGS__))
#define cui_prop_vec2(ui, label, v, ...)    cui_prop_vec_ex((ui), (label), (v), 2, CUI__OPTS(cui_prop_opts, __VA_ARGS__))
#define cui_prop_vec3(ui, label, v, ...)    cui_prop_vec_ex((ui), (label), (v), 3, CUI__OPTS(cui_prop_opts, __VA_ARGS__))
#define cui_prop_vec4(ui, label, v, ...)    cui_prop_vec_ex((ui), (label), (v), 4, CUI__OPTS(cui_prop_opts, __VA_ARGS__))
#define cui_log_view(ui, id, buf, ...)      cui_log_view_ex((ui), (id), (buf), CUI__OPTS(cui_log_view_opts, __VA_ARGS__))
#define cui_hex_view(ui, id, data, size, sel, ...) cui_hex_view_ex((ui), (id), (data), (size), (sel), CUI__OPTS(cui_hex_view_opts, __VA_ARGS__))
#define cui_kv_editor(ui, id, pairs, count, capacity, ...) cui_kv_editor_ex((ui), (id), (pairs), (count), (capacity), CUI__OPTS(cui_kv_editor_opts, __VA_ARGS__))
#define cui_problems(ui, id, diags, count, ...) cui_problems_ex((ui), (id), (diags), (count), CUI__OPTS(cui_problems_opts, __VA_ARGS__))
#define cui_pipeline(ui, id, stages, stage_count, jobs, job_count, ...) \
    cui_pipeline_ex((ui), (id), (stages), (stage_count), (jobs), (job_count), CUI__OPTS(cui_pipeline_opts, __VA_ARGS__))
#define cui_query_builder(ui, id, fields, field_count, nodes, count, capacity, ...) \
    cui_query_builder_ex((ui), (id), (fields), (field_count), (nodes), (count), (capacity), CUI__OPTS(cui_query_opts, __VA_ARGS__))
#define cui_schedule_picker(ui, id, cron, cap, ...) cui_schedule_picker_ex((ui), (id), (cron), (cap), CUI__OPTS(cui_schedule_opts, __VA_ARGS__))
#define cui_keymap(ui, id, bindings, count, ...) cui_keymap_ex((ui), (id), (bindings), (count), CUI__OPTS(cui_keymap_opts, __VA_ARGS__))
#define cui_commit_graph(ui, id, commits, count, ...) cui_commit_graph_ex((ui), (id), (commits), (count), CUI__OPTS(cui_commit_graph_opts, __VA_ARGS__))
#define cui_graph_view(ui, id, nodes, node_count, edges, edge_count, ...) \
    cui_graph_view_ex((ui), (id), (nodes), (node_count), (edges), (edge_count), CUI__OPTS(cui_graph_opts, __VA_ARGS__))
#define cui_waterfall(ui, id, requests, count, ...) cui_waterfall_ex((ui), (id), (requests), (count), CUI__OPTS(cui_waterfall_opts, __VA_ARGS__))
#define cui_trace_view(ui, id, tracks, track_count, spans, span_count, view, selected, ...) \
    cui_trace_view_ex((ui), (id), (tracks), (track_count), (spans), (span_count), (view), (selected), CUI__OPTS(cui_trace_opts, __VA_ARGS__))
#define cui_regex_tester(ui, id, pat, pcap, text, tcap, ...) cui_regex_tester_ex((ui), (id), (pat), (pcap), (text), (tcap), CUI__OPTS(cui_regex_tester_opts, __VA_ARGS__))
#define cui_test_explorer(ui, id, items, n, ...) cui_test_explorer_ex((ui), (id), (items), (n), CUI__OPTS(cui_test_explorer_opts, __VA_ARGS__))
#define cui_stack_trace(ui, id, frames, n, ...) cui_stack_trace_ex((ui), (id), (frames), (n), CUI__OPTS(cui_stack_trace_opts, __VA_ARGS__))
#define cui_request_bar(ui, id, method, url, cap, ...) cui_request_bar_ex((ui), (id), (method), (url), (cap), CUI__OPTS(cui_request_bar_opts, __VA_ARGS__))
#define cui_uptime(ui, id, services, n, ...) cui_uptime_ex((ui), (id), (services), (n), CUI__OPTS(cui_uptime_opts, __VA_ARGS__))
#define cui_dot_chart(ui, id, series, nseries, count, ...) cui_dot_chart_ex((ui), (id), (series), (nseries), (count), CUI__OPTS(cui_dot_chart_opts, __VA_ARGS__))
#define cui_event_track(ui, id, times, count, cap, min, max, ...) \
    cui_event_track_ex((ui), (id), (times), (count), (cap), (min), (max), CUI__OPTS(cui_event_track_opts, __VA_ARGS__))
#define cui_readout(ui, label, value, ...)  cui_readout_ex((ui), (label), (value), CUI__OPTS(cui_readout_opts, __VA_ARGS__))
#define cui_dot_display(ui, text, ...)      cui_dot_display_ex((ui), (text), CUI__OPTS(cui_dot_display_opts, __VA_ARGS__))
#define cui_time_histogram(ui, id, start, bucket, buckets, series, nseries, sel_start, sel_end, ...) \
    cui_time_histogram_ex((ui), (id), (start), (bucket), (buckets), (series), (nseries), (sel_start), (sel_end), CUI__OPTS(cui_time_histogram_opts, __VA_ARGS__))
#define cui_coverage(ui, id, files, n, ...) cui_coverage_ex((ui), (id), (files), (n), CUI__OPTS(cui_coverage_opts, __VA_ARGS__))
#define cui_blame(ui, id, lines, line_commit, n, commits, ncommits, ...) \
    cui_blame_ex((ui), (id), (lines), (line_commit), (n), (commits), (ncommits), CUI__OPTS(cui_blame_opts, __VA_ARGS__))
#define cui_feature_flags(ui, id, flags, n, envs, nenvs, ...) cui_feature_flags_ex((ui), (id), (flags), (n), (envs), (nenvs), CUI__OPTS(cui_feature_flags_opts, __VA_ARGS__))
#define cui_api_explorer(ui, id, endpoints, n, ...) cui_api_explorer_ex((ui), (id), (endpoints), (n), CUI__OPTS(cui_api_explorer_opts, __VA_ARGS__))
#define cui_flame_graph(ui, id, spans, count, view, selected, ...) \
    cui_flame_graph_ex((ui), (id), (spans), (count), (view), (selected), CUI__OPTS(cui_flame_opts, __VA_ARGS__))
/* 曲线与渐变编辑器 */
#define cui_curve_editor(ui, id, keys, count, cap, ...) cui_curve_editor_ex((ui), (id), (keys), (count), (cap), CUI__OPTS(cui_curve_opts, __VA_ARGS__))
#define cui_gradient_editor(ui, id, stops, count, cap, ...) cui_gradient_editor_ex((ui), (id), (stops), (count), (cap), CUI__OPTS(cui_gradient_opts, __VA_ARGS__))
/* 创意控件 */
#define cui_status_tag(ui, label, status, ...) cui_status_tag_ex((ui), (label), (status), CUI__OPTS(cui_status_tag_opts, __VA_ARGS__))
#define cui_ratio_slider(ui, first, second, ratio, ...) cui_ratio_slider_ex((ui), (first), (second), (ratio), CUI__OPTS(cui_ratio_slider_opts, __VA_ARGS__))
#define cui_gradient_slider(ui, label, v, lo, hi, ...) cui_gradient_slider_ex((ui), (label), (v), (lo), (hi), CUI__OPTS(cui_gradient_slider_opts, __VA_ARGS__))
#define cui_step_slider(ui, label, v, lo, hi, ...) cui_step_slider_ex((ui), (label), (v), (lo), (hi), CUI__OPTS(cui_step_slider_opts, __VA_ARGS__))
#define cui_palette_strip(ui, label, colors, locked, n, ...) cui_palette_strip_ex((ui), (label), (colors), (locked), (n), CUI__OPTS(cui_palette_strip_opts, __VA_ARGS__))
#define cui_aspect_picker(ui, label, index, ...) cui_aspect_picker_ex((ui), (label), (index), CUI__OPTS(cui_aspect_picker_opts, __VA_ARGS__))
#define cui_option_action(ui, label, items, n, index, icon, ...) cui_option_action_ex((ui), (label), (items), (n), (index), (icon), CUI__OPTS(cui_option_action_opts, __VA_ARGS__))
#define cui_seed_field(ui, label, seed, locked, ...) cui_seed_field_ex((ui), (label), (seed), (locked), CUI__OPTS(cui_seed_field_opts, __VA_ARGS__))
/* 画布与工具条 */
#define cui_format_bar(ui, id, format, ...) cui_format_bar_ex((ui), (id), (format), CUI__OPTS(cui_format_bar_opts, __VA_ARGS__))
#define cui_live_cursors(ui, id, users, n, ...) cui_live_cursors_ex((ui), (id), (users), (n), CUI__OPTS(cui_live_cursors_opts, __VA_ARGS__))
#define cui_presence_pill(ui, id, users, n, ...) cui_presence_pill_ex((ui), (id), (users), (n), CUI__OPTS(cui_presence_pill_opts, __VA_ARGS__))
#define cui_selection_ring(ui, color, ...)  cui_selection_ring_ex((ui), (color), CUI__OPTS(cui_selection_ring_opts, __VA_ARGS__))
#define cui_canvas_controls(ui, id, view, ...) cui_canvas_controls_ex((ui), (id), (view), CUI__OPTS(cui_canvas_controls_opts, __VA_ARGS__))
#define cui_result_card(ui, id, image, title, ...) cui_result_card_ex((ui), (id), (image), (title), CUI__OPTS(cui_result_card_opts, __VA_ARGS__))
#define cui_selection_bar(ui, id, count, actions, n, ...) cui_selection_bar_ex((ui), (id), (count), (actions), (n), CUI__OPTS(cui_selection_bar_opts, __VA_ARGS__))
#endif /* !__cplusplus */

#ifdef __cplusplus
}
#endif

#endif /* CUI_H */
