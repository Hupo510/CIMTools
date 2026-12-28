/* 共享应用循环与窗口后端之间的接口。 */
#ifndef CUI_PLATFORM_H
#define CUI_PLATFORM_H

#include "../cui_internal.h"
#include "cui/cui_app.h"
#include "cui/cui_render.h"

/* 一条消息登记项：msg + 回调 + 用户数据。 */
typedef struct cui_app_msg_hook {
    unsigned int msg;
    cui_app_msg_fn fn;
    void *user;
} cui_app_msg_hook;

struct cui_app {
    cui_ctx *ui;
    cui_app_desc desc;
    char title[256];
    cui_gl_renderer *gl;
    cui_sw_renderer *sw;
    struct cui_gpu_renderer *gpu;       /* 平台的 GPU 渲染器（CUI_D3D12、CUI_VULKAN 或 CUI_METAL 构建） */
    uint8_t *sw_pixels;
    int sw_w, sw_h;
    bool software;
    cui_renderer_kind renderer;
    bool running;
    bool intercept_close;      /* cui_app_set_intercept_close：关闭请求改置 close_requested */
    bool close_requested;
    bool in_frame;
    bool presented_once;
    bool force_present;       /* 软件渲染：窗口需要整幅画面重新绘制（暴露、缩放） */
    double last_time;
    double last_present;
    double hz, hz_checked;     /* 显示器刷新率（后端无法获知时为 60）及其被请求的时间 */
    double pace_start;         /* 垂直同步检查：当前这段动画帧的起点 */
    int pace_frames, pace_fast;
    bool vsync_off;            /* 已要求垂直同步，但交换并不等待：改由时钟控制节奏 */
    bool present_fast;         /* 后端为窗口过渡以不等待垂直同步的方式呈现：改由时钟控制节奏 */
    void (*frame_cb)(cui_ctx *ui, void *user);
    void *frame_user;
    bool in_live_resize;
    void *plat;                /* 后端状态 */
    /* 可选零拷贝软件渲染表面：后端返回可直接写入的 BGRA 缓冲（如 win32 DIB section），
     * 软件渲染器直接画进去，呈现时只需 BitBlt，省一次 malloc+memcpy。不支持时为 NULL。 */
    void *(*sw_surface)(cui_app *app, int width, int height, int *stride);
    char *clipboard;           /* 最后交给 CUI 的剪贴板字符串 */
    const char *screenshot_path;  /* CUI_SCREENSHOT：保存 PNG 并退出 */
    int screenshot_frames;
    int frames;
    bool bench;
    unsigned bench_warmup;    /* 正式计数前跳过的帧数（日志索引、首帧字形准备等） */
    double bench_start;
    double bench_render;
    unsigned bench_frames;
    cui_window_placement placement;   /* desc.placement 所指向的副本（当提供时） */

    /* 用户登记的原生窗口消息回调（cui_app_register_msg）。为空时消息循环只多
     * 一次整数比较，不影响任何按键、鼠标路径。 */
    cui_app_msg_hook msg_hooks[CUI_APP_MSG_MAX];
    int msg_hook_count;
};

/* 由各后端实现。 */
bool cui__plat_init(cui_app *app);
void cui__plat_shutdown(cui_app *app);
bool cui__plat_gl_create(cui_app *app, bool vsync);
void *cui__plat_gl_proc(const char *name);
void cui__plat_gl_swap(cui_app *app);
double cui__plat_refresh_hz(cui_app *app);   /* 窗口所在显示器的刷新率，未知时为 0 */
void cui__plat_gl_release(cui_app *app);   /* 丢弃 GL 上下文：窗口继续以软件渲染画面 */
void cui__plat_present(cui_app *app, const void *bgra, int w, int h, int stride);
/* 软件渲染：只显示缓冲区中发生变化的部分 (x, y, pw, ph)；后端不支持时返回 false，
 * 改为显示整个缓冲区 */
bool cui__plat_present_part(cui_app *app, const void *bgra, int w, int h, int stride, int x, int y, int pw, int ph);
void cui__plat_wait(cui_app *app, double timeout);   /* < 0 时等待下一个事件 */
/* 从任意线程叫醒事件循环（投递一条空消息即可）。应用已退出时无操作。 */
void cui__plat_wake(cui_app *app);
void cui__plat_metrics(cui_app *app, float *w, float *h, float *scale, int *fb_w, int *fb_h);
void cui__plat_set_title(cui_app *app, const char *title);
/* 让窗口的非客户区（标题栏、边框）与当前主题一致。每帧渲染完调用一次，
 * 内部自己缓存上次的值，没变就是一次比较。 */
void cui__plat_sync_theme(cui_app *app);
void cui__plat_set_size(cui_app *app, int w, int h);
void cui__plat_show(cui_app *app);
void *cui__plat_native(cui_app *app);
const char *cui__plat_name(void);
double cui__plat_now(void);
int cui__plat_system_dark(void);                      /* -1 未知，0 浅色，1 深色 */
bool cui__plat_file_dialog(cui_app *app, const cui_file_dialog_opts *o, char *out, size_t cap);
bool cui__plat_open_url(const char *url);

/* 后端共用的辅助函数。 */
void cui__app_render(cui_app *app);                   /* 结束帧（若已开启）、渲染、呈现 */
void cui__app_live_frame(cui_app *app);               /* 在缩放循环内部运行一帧 */
/* 后端关闭请求的唯一入口：未拦截时结束循环；拦截时置标志并请求重绘让应用看到 */
void cui__app_request_close(cui_app *app);
void cui__app_set_clipboard_cache(cui_app *app, const char *utf8);
/* 把一条原生窗口消息交给用户登记的回调：第一条返回 true 的就算处理完，
 * 其 result 作为消息结果。没有登记项或没人处理时返回 false。 */
bool cui__app_dispatch_msg(cui_app *app, unsigned int msg, uintptr_t wparam, uintptr_t lparam, intptr_t *result);

void cui__plat_maximize(cui_app *app);
void cui__plat_minimize(cui_app *app);
void cui__plat_restore(cui_app *app);
/* 进入/退出全屏。cui_app.c 仅在状态变化时调用，且只从未最小化的窗口进入。
 * 退出回到此前的尺寸、位置与最大化状态。 */
void cui__plat_set_fullscreen(cui_app *app, bool on);
bool cui__plat_is_fullscreen(cui_app *app);              /* 全屏窗口被最小化期间也为 true */
cui_window_state cui__plat_window_state(cui_app *app);
void cui__plat_set_position(cui_app *app, int x, int y);
/* 填写正常尺寸与位置以及状态：最小化后还原为最大化的窗口也记为最大化。
 * desc.placement 若已设置，则已设置好 desc.width 与 desc.height；cui__plat_init
 * 放置窗口，cui__plat_show 以最大化打开它。 */
void cui__plat_placement(cui_app *app, cui_window_placement *out);

#endif
