/*
 * CUI 应用层：几行代码即可获得窗口、事件循环与渲染器。
 *
 * 原生后端：Win32（Windows）、Cocoa（macOS）、X11（Linux/BSD）。
 * 可选后端：SDL2 和 GLFW（Wayland、主机、SDL 可运行的任何平台）。
 * 渲染在可用时使用 OpenGL 3.3，否则回退到内建的软件渲染器，
 * 因此应用也能在虚拟机和远程桌面中运行。
 *
 * 循环风格：
 *
 *     cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Notes" });
 *     while (cui_app_frame(app)) {
 *         cui_ctx *ui = cui_app_ui(app);
 *         ... components ...
 *     }
 *     cui_app_destroy(app);
 *
 * 回调风格（在 Windows/macOS 上还能获得平滑的实时窗口缩放）：
 *
 *     static void frame(cui_ctx *ui, void *user) { ... }
 *     int main(void) { return cui_app_run(&(cui_app_desc){ .title = "Notes" }, frame, NULL); }
 *
 * 循环由事件驱动：没有动画且无输入到达时，应用休眠，不占用 CPU。
 */
#ifndef CUI_APP_H
#define CUI_APP_H

#include "cui.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cui_app cui_app;

typedef enum cui_renderer_kind {
    CUI_RENDERER_AUTO = 0,     /* OpenGL，或在没有 GPU 时使用软件渲染（CPU 绘制的 OpenGL、X11 与 Win32） */
    CUI_RENDERER_OPENGL,
    CUI_RENDERER_SOFTWARE,
    CUI_RENDERER_GPU           /* 平台的原生 GPU 渲染器，在提供它的构建中：Windows 上为 Direct3D 12（CUI_D3D12），
       Linux 上为 Vulkan（CUI_VULKAN），macOS 上为 Metal（CUI_METAL）。也可用
       CUI_RENDERER=gpu，或其名称 */
} cui_renderer_kind;

/* 窗口的显示方式。 */
typedef enum cui_window_state {
    CUI_WINDOW_NORMAL = 0,
    CUI_WINDOW_MAXIMIZED,
    CUI_WINDOW_MINIMIZED,
    CUI_WINDOW_FULLSCREEN
} cui_window_state;

/* 窗口既未最大化也未最小化时的位置，以及它是否最大化：应用关闭时保存的内容
 * （cui_app_placement），并作为 cui_app_desc.placement 回传，以便在原来的位置打
 * 开。x 和 y 是窗口内容左上角在桌面坐标中的位置，y 向下增长：Windows 和 X11 上
 * 为像素，macOS 上为点。只需保存它们以便回传。width 和 height 是逻辑点，即
 * cui_app_size 的单位。state 为 CUI_WINDOW_NORMAL 或 CUI_WINDOW_MAXIMIZED；对于
 * 最小化的窗口，它是其恢复后的状态，因此从任务栏关闭的窗口会按原样重新打开。 */
typedef struct cui_window_placement {
    int x, y;
    int width, height;
    cui_window_state state;
    bool has_position;   /* false：由系统选择位置（Wayland 不会向窗口告知位置） */
} cui_window_placement;

typedef struct cui_app_desc {
    const char *title;          /* 默认 "CUI" */
    int width, height;          /* 逻辑尺寸，默认 1080 x 720 */
    int min_width, min_height;  /* 默认 360 x 280 */
    bool fixed_size;            /* 不可调整大小 */
    bool continuous;            /* 即使空闲也每帧渲染（游戏、视频） */
    bool no_vsync;              /* OpenGL：不等待显示；帧率上限为 120 Hz 或刷新率 */
    bool hidden;                /* 创建隐藏的窗口（用于测试） */
    cui_renderer_kind renderer;
    cui_theme_mode theme;
    cui_accent accent;
    bool follow_system_theme;   /* 在可用的平台上使用操作系统的浅色/深色设置 */
    /* Linux：应用的 ID，即其 .desktop 文件名去掉 ".desktop"，例如
     * "org.example.Notes"。桌面用它为窗口（任务栏、程序坞、Alt+Tab）显示应用名
     * 称和图标，并对窗口分组。在 X11 上设置 WM_CLASS，在 Wayland 上设置 app_id
     * （SDL2 和 GLFW 3.4）。在窗口创建时读取；在 Windows 和 macOS 上忽略。默认：
     * 无（此时 X11 后端将WM_CLASS 设为标题和 "CUI"）。 */
    const char *app_id;
    /* 对在关闭处重新打开的应用而言的打开位置：来自 cui_app_placement 的尺寸和位
     * 置，以及窗口是否曾最大化。其尺寸替代 width 和 height。不在任何屏幕上的位
     * 置交由系统处理，固定尺寸的窗口不会被最大化。在窗口创建时复制。默认：无，
     * 由系统选择位置。 */
    const cui_window_placement *placement;
    /* 以全屏打开（同 cui_app_fullscreen）。width/height 或 placement 是 cui_app_restore
     * 回退到的尺寸。默认：普通窗口。 */
    bool fullscreen;
} cui_app_desc;

CUI_API cui_app *cui_app_create(const cui_app_desc *desc);
CUI_API void cui_app_destroy(cui_app *app);

/* 从**任意线程**请求一帧：把事件循环从等待中叫醒，让它跑一次 frame。
 *
 * 用途：后台线程产生了必须尽快显示的数据（串口收包、日志流），而界面此刻静止
 * 时只剩无限等待。只做"叫醒"，不保证一定出帧：被 `cui_app_destroy` 之后调用
 * 无效果，所以调用方仍要自己保证线程先于应用退出（宿主先 join 线程再 destroy）。
 * 频率高时自己节流（例如 ≤60 次/秒），否则会把事件队列刷满。 */
CUI_API void cui_app_wake(cui_app *app);

/* 呈现上一帧，等待输入或动画，然后开始新帧。窗口关闭或调用了 cui_app_quit 后
 * 返回 false。 */
CUI_API bool cui_app_frame(cui_app *app);
CUI_API cui_ctx *cui_app_ui(cui_app *app);

/* 创建应用，调用 frame() 直到窗口关闭，然后销毁它。 */
CUI_API int cui_app_run(const cui_app_desc *desc, void (*frame)(cui_ctx *ui, void *user), void *user);

/* 以下函数以 NULL 表示“正在运行的应用”，cui_app_run 的回调即以此访问其窗口：
 * cui_app_quit(NULL)。 */
/* 在当前帧之后结束循环：cui_app_frame 返回 false，cui_app_run 返回。 */
CUI_API void cui_app_quit(cui_app *app);
/* 让应用在窗口关闭前询问（如有未保存工作）。开启拦截后，关闭请求（关闭按钮、Alt+F4、
 * cui_title_bar 的关闭按钮）保持循环运行；cui_app_close_requested 随后返回 true 一次，
 * 由应用决定何时 cui_app_quit 真正关闭。关闭拦截会丢弃待处理请求。在窗口线程调用。 */
CUI_API void cui_app_set_intercept_close(cui_app *app, bool intercept);
/* 拦截开启期间收到关闭请求后返回 true 一次（调用前的多次请求计为一次）。 */
CUI_API bool cui_app_close_requested(cui_app *app);
CUI_API void cui_app_set_title(cui_app *app, const char *title);
/* 窗口的逻辑尺寸，单位为点（与 cui_app_desc.width 的单位相同）。 */
CUI_API void cui_app_set_size(cui_app *app, int width, int height);
CUI_API cui_vec2 cui_app_size(cui_app *app);
/* 在其显示器上最大化窗口，如同标题栏的最大化按钮。NULL 表示正在运行的应用，因此
 * cui_app_run 的回调可在其第一帧调用它；使用循环形式时在 cui_app_create 之后立
 * 即调用即可。固定尺寸的窗口，或窗口管理器不支持时，不做任何操作（不支持 EWMH
 * 的 X11 窗口管理器）。 */
CUI_API void cui_app_maximize(cui_app *app);
/* 将窗口最小化到任务栏或程序坞。窗口管理器不支持时不做任何操作。 */
CUI_API void cui_app_minimize(cui_app *app);
/* 让窗口内容铺满其显示器，无标题栏/边框/任务栏遮挡，显示器分辨率不变。
 * cui_app_restore 回退。固定尺寸窗口与 cui_app_create 之后立即调用亦可；
 * cui_app_desc.fullscreen 以该状态打开。重复调用不做任何操作。 */
CUI_API void cui_app_fullscreen(cui_app *app);
/* 撤销最大化、最小化或全屏：已最大化的窗口恢复其正常尺寸和位置，已最小化的窗口恢复为
 * 之前的样子，已全屏的窗口回到此前的尺寸、位置与最大化状态。 */
CUI_API void cui_app_restore(cui_app *app);
/* 正常、最大化或最小化，按系统当前的报告。在 X11 上，窗口管理器执行
 * cui_app_maximize、cui_app_minimize 和 cui_app_restore 的请求，因此新状态可能
 * 需要几帧才在此显示。 */
CUI_API cui_window_state cui_app_window_state(cui_app *app);
/* 移动窗口，使其内容的左上角位于桌面坐标中的 x、y，坐标系同
 * cui_window_placement。适用于正常窗口：在 Windows 上，已最大化或最小化的窗口
 * 会在恢复时采用新位置；其他平台由窗口管理器决定。窗口无法自行定位的地方
 * （Wayland）不做任何操作。 */
CUI_API void cui_app_set_position(cui_app *app, int x, int y);
/* 将窗口的正常尺寸和位置，以及它是否已最大化或恢复后最大化，写入 out，
 * 在其最大化或最小化期间同样如此，以便应用在关闭时保存。没有应用时返回 false。 */
CUI_API bool cui_app_placement(cui_app *app, cui_window_placement *out);
/* 开始或停止跟随操作系统的浅色/深色设置，如同创建时的
 * cui_app_desc.follow_system_theme，用于带浅色、深色和跟随系统的主题切换器。
 * 开始时立即应用操作系统设置，前提是平台会报告该设置。停止时保留当前主题，因
 * 此其后的 cui_set_theme 会生效。后续的操作系统变更在 Windows 和 macOS 上会
 * 被跟随。 */
CUI_API void cui_app_follow_system_theme(cui_app *app, bool follow);
/* 软件渲染器正在绘制时为 true（没有可用的 OpenGL，或被要求使用）。 */
CUI_API bool cui_app_is_software(cui_app *app);
/* 软件渲染器用多少线程绘制（同 cui_sw_set_threads）：1 仅用窗口线程，超出 1..32 的值被夹取。
 * 默认：核心数（至多 8）。OpenGL/GPU 绘制时不做任何操作。在窗口线程调用；NULL 表示运行中的应用。 */
CUI_API void cui_app_set_sw_threads(cui_app *app, int threads);
/* 当前渲染器是否能在此窗口上创建。Direct3D 12 会实际创建设备与交换链后再释放；
 * OpenGL 不做破坏性探测，直接返回 true。供宿主在保存“重启后生效”的渲染器设置前
 * 检查运行环境。 */
CUI_API bool cui_app_renderer_available(cui_app *app, cui_renderer_kind kind);
/* 创建时实际生效的渲染器（CUI_RENDERER_OPENGL / CUI_RENDERER_GPU / CUI_RENDERER_SOFTWARE）。
 * 渲染器在窗口生命周期内固定，修改需重启应用并重新传入 cui_app_desc.renderer。 */
CUI_API cui_renderer_kind cui_app_renderer(cui_app *app);
/* HWND、NSWindow*、X11 Window（转换为 uintptr_t）、SDL_Window* 或 GLFWwindow*。 */
CUI_API void *cui_app_native_window(cui_app *app);
/* 当前活跃后端的名称："win32"、"cocoa"、"x11"、"sdl2"、"glfw"。 */
CUI_API const char *cui_app_backend(cui_app *app);

/* 原生窗口消息回调。窗口过程收到注册过的消息时，在事件循环线程里同步调用。
 *
 * 用途：接通只有原生窗口才收得到的通知（WM_DEVICECHANGE、WM_POWERBROADCAST
 * 等），应用不必自己去挂窗口子类过程。回调返回 true 表示已处理，返回值写进
 * result 作为该消息的结果；返回 false 则继续交给后端默认处理（DefWindowProc）。
 *
 * 只有 Windows 后端会派发：其他平台的窗口系统没有可对应的"窗口消息"，注册
 * 只是登记，永远不会被调用。后端自己已经处理的消息（鼠标、键盘、绘制等）不会
 * 走到回调，注册它们没有意义。 */
typedef bool (*cui_app_msg_fn)(void *user, unsigned int msg, uintptr_t wparam, uintptr_t lparam, intptr_t *result);

/* 一次最多登记这么多条消息；满了返回 false。 */
#define CUI_APP_MSG_MAX 8

/* 登记 msg 的回调（同一 msg 可登记多个，按登记顺序尝试）。user 原样传回。
 * 在 cui_app_create 之后、事件循环运行期间任意时刻调用都可以，但不要在与
 * 该消息自己的回调里增删登记项。 */
CUI_API bool cui_app_register_msg(cui_app *app, unsigned int msg, cui_app_msg_fn fn, void *user);

/* 注销登记项：只移除 msg 与 fn 都相同的那一条。没有匹配项时什么都不做。 */
CUI_API void cui_app_unregister_msg(cui_app *app, unsigned int msg, cui_app_msg_fn fn);

/* 原生文件对话框。阻塞；用户确认后返回 true 并将所选路径（UTF-8）写入 out。在
 * Linux 上，安装了 zenity 或 kdialog 时使用它们。传入 NULL 作为 app 表示使用当
 * 前应用（在 cui_app_run 回调中很方便）。在 Windows 上，调用线程已使用多线程
 * COM 单元时，文件夹选择器也可用。 */
typedef enum cui_file_dialog_kind { CUI_FILE_OPEN = 0, CUI_FILE_SAVE, CUI_FILE_FOLDER } cui_file_dialog_kind;
typedef struct cui_file_dialog_opts {
    cui_file_dialog_kind kind;
    const char *title;
    const char *filter_name;    /* 例如 "Images" */
    const char *filter;         /* 以 ';' 分隔的扩展名，例如 "png;jpg" */
    const char *default_name;   /* 保存对话框：建议的文件名，Windows 上可带其目录 */
} cui_file_dialog_opts;
CUI_API bool cui_app_file_dialog(cui_app *app, const cui_file_dialog_opts *opts, char *out, size_t cap);

/* 使用系统的默认处理程序打开 URL 或文件。 */
CUI_API bool cui_app_open_url(const char *url);

/* 将整个当前 UI 渲染到 RGBA 缓冲区（任意后端）。缓冲区可以为空或复用。
 * 缓冲区过小时返回 false。 */
CUI_API bool cui_app_screenshot(cui_app *app, void *rgba, int width, int height);

#ifdef __cplusplus
}
#endif

#endif /* CUI_APP_H */
