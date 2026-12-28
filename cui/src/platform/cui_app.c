/* 共享应用循环：渲染器选择、帧节奏、事件驱动的休眠与截图。后端负责提供窗口与事
 * 件。 */
#include "cui_platform.h"

static cui_app *cui__current_app;
static void cui__app_set_clip(void *user, const char *utf8);
static const char *cui__app_get_clip(void *user);

static bool cui__env_is(const char *name, const char *value) {
    const char *v = getenv(name);
    return v && strcmp(v, value) == 0;
}

/* 平台的 GPU 渲染器（cui_gpu_*），仅在包含它的构建中存在 */
#if defined(CUI_D3D12) && defined(_WIN32)
#define CUI__APP_GPU 1
#define CUI__APP_GPU_NAME "d3d12"
#elif defined(CUI_METAL) && defined(__APPLE__)
#define CUI__APP_GPU 1
#define CUI__APP_GPU_NAME "metal"
#elif defined(CUI_VULKAN) && defined(__linux__)
#define CUI__APP_GPU 1
#define CUI__APP_GPU_NAME "vulkan"
#else
#define CUI__APP_GPU 0
#endif

#if CUI__APP_GPU && defined(__linux__)
/* X11 后端交给 cui_gpu_create 的窗口及其当前尺寸；其他 Linux 后端（GLFW、SDL）
 * 没有这一项。 */
extern cui_x11_window *cui__plat_x11_window(cui_app *app) __attribute__((weak));
#endif

static void cui__app_make_software(cui_app *app) {
    if (!app->sw) app->sw = cui_sw_create();
    cui_sw_set_incremental(app->sw, true);   /* 只重绘发生变化的部分 */
    app->software = true;
    cui_renderer_iface iface = cui_sw_iface(app->sw);
    cui_set_renderer(app->ui, &iface);
}

cui_app *cui_app_create(const cui_app_desc *desc) {
    cui_app *app = calloc(1, sizeof *app);
    if (!app) return NULL;
    if (desc) app->desc = *desc;
    cui_app_desc *d = &app->desc;
    if (!d->title) d->title = "CUI";
    snprintf(app->title, sizeof app->title, "%s", d->title);
    d->title = app->title;
    if (d->app_id && !d->app_id[0]) d->app_id = NULL;
    if (d->width <= 0) d->width = 1080;
    if (d->height <= 0) d->height = 720;
    if (d->min_width <= 0) d->min_width = 360;
    if (d->min_height <= 0) d->min_height = 280;
    if (d->placement) {
        /* 后端从 width 与 height 读取尺寸，打开时只读取最大化状态 */
        app->placement = *d->placement;
        d->placement = &app->placement;
        cui_window_placement *p = &app->placement;
        if (p->width > 0) d->width = p->width;
        if (p->height > 0) d->height = p->height;
        if (d->width < d->min_width) d->width = d->min_width;
        if (d->height < d->min_height) d->height = d->min_height;
        p->width = d->width;
        p->height = d->height;
        if (p->state != CUI_WINDOW_MAXIMIZED || d->fixed_size) p->state = CUI_WINDOW_NORMAL;
    }
    cui_theme_mode mode = d->theme;
    if (d->follow_system_theme) {
        int dark = cui__plat_system_dark();
        if (dark >= 0) mode = dark ? CUI_THEME_DARK : CUI_THEME_LIGHT;
    }
    /* CUI_THEME=dark|light 与 CUI_ACCENT=<name> 覆盖应用自身的选择
     * （便于截图，或换另一套主题试用应用） */
    if (cui__env_is("CUI_THEME", "dark")) mode = CUI_THEME_DARK;
    if (cui__env_is("CUI_THEME", "light")) mode = CUI_THEME_LIGHT;
    static const char *accents[CUI_ACCENT_COUNT] = { "neutral", "violet", "blue", "green", "amber", "orange", "coral", "rose" };
    for (int i = 0; i < CUI_ACCENT_COUNT; i++)
        if (cui__env_is("CUI_ACCENT", accents[i])) d->accent = (cui_accent)i;
    d->theme = mode;
    /* CUI_NO_VSYNC=1：关闭垂直同步（性能测试对比 CPU/GPU 渲染开销；正式交互不设） */
    if (cui__env_is("CUI_NO_VSYNC", "1")) d->no_vsync = true;
    cui_ctx_desc cd;
    memset(&cd, 0, sizeof cd);
    cd.theme = mode;
    cd.accent = d->accent;
    app->ui = cui_create(&cd);
    if (!app->ui) { free(app); return NULL; }
    if (!cui__plat_init(app)) {
        fprintf(stderr, "cui: could not create a window (%s backend)\n", cui__plat_name());
        cui_destroy(app->ui);
        free(app);
        return NULL;
    }
#if CUI__APP_GPU
    /* 平台的 GPU 渲染器（Direct3D 12、Vulkan 或 Metal），在以下情况使用：
     * CUI_RENDERER_GPU，或 CUI_RENDERER=gpu 或其名称（d3d12、vulkan、metal） */
    if (d->renderer == CUI_RENDERER_GPU || cui__env_is("CUI_RENDERER", "gpu") || cui__env_is("CUI_RENDERER", CUI__APP_GPU_NAME)) {
#if defined(__linux__)
        void *gpu_window = cui__plat_x11_window ? cui__plat_x11_window(app) : NULL;   /* 只有 X11 后端会借出窗口 */
#else
        void *gpu_window = cui__plat_native(app);
#endif
        const char *plat = cui__plat_name();
        if (gpu_window && (!strcmp(plat, "win32") || !strcmp(plat, "cocoa") || !strcmp(plat, "x11")))
            app->gpu = cui_gpu_create(gpu_window, !d->no_vsync);
        if (!app->gpu) fprintf(stderr, "cui: the %s renderer is unavailable\n", CUI__APP_GPU_NAME);
    }
#endif
    bool want_gl = !app->gpu && d->renderer != CUI_RENDERER_SOFTWARE && !cui__env_is("CUI_RENDERER", "software");
    if (want_gl && cui__plat_gl_create(app, !d->no_vsync)) {
        app->gl = cui_gl_create(cui__plat_gl_proc);
        /* 在 CPU 上绘制 OpenGL（虚拟机、远程会话）的开销是软件渲染器的数倍，因
         * 为后者只重绘发生变化的部分。当窗口同样能接受软件渲染的画面时，Auto 会
         * 选择软件渲染器。 */
        bool can_switch = !strcmp(cui__plat_name(), "x11") || !strcmp(cui__plat_name(), "win32");
        if (app->gl && cui_gl_is_software(app->gl) && d->renderer == CUI_RENDERER_AUTO && can_switch && !cui__env_is("CUI_RENDERER", "opengl")) {
            cui_gl_destroy(app->gl);
            app->gl = NULL;
            cui__plat_gl_release(app);
        }
    }
#if CUI__APP_GPU
    if (app->gpu) {
        cui_renderer_iface iface = cui_gpu_iface(app->gpu);
        cui_set_renderer(app->ui, &iface);
        app->renderer = CUI_RENDERER_GPU;
    } else
#endif
    if (app->gl) {
        cui_renderer_iface iface = cui_gl_iface(app->gl);
        cui_set_renderer(app->ui, &iface);
        app->renderer = CUI_RENDERER_OPENGL;
    } else {
        if (d->renderer == CUI_RENDERER_OPENGL) fprintf(stderr, "cui: OpenGL unavailable, using the software renderer\n");
        cui__app_make_software(app);
        app->renderer = CUI_RENDERER_SOFTWARE;
    }
    cui_platform_iface pi;
    memset(&pi, 0, sizeof pi);
    pi.user = app;
    /* 把缺失的剪贴板回调合并进应用已通过 cui_set_platform 安装的回调，而不是替
     * 换它们 */
    cui_ctx *ui = app->ui;
    if (!ui->platform.set_clipboard) { pi.set_clipboard = cui__app_set_clip; pi.get_clipboard = cui__app_get_clip; }
    else { pi.set_clipboard = ui->platform.set_clipboard; pi.get_clipboard = ui->platform.get_clipboard; }
    if (ui->platform.set_cursor) pi.set_cursor = ui->platform.set_cursor;
    if (ui->platform.set_text_input_rect) pi.set_text_input_rect = ui->platform.set_text_input_rect;
    if (ui->platform.draw_emoji) pi.draw_emoji = ui->platform.draw_emoji;
    cui_set_platform(ui, &pi);
    app->running = true;
    app->last_time = cui__plat_now();
    app->bench = getenv("CUI_RENDER_BENCH") && getenv("CUI_RENDER_BENCH")[0] == '1';
    if (app->bench) {
        const char *warm = getenv("CUI_RENDER_BENCH_WARMUP");
        app->bench_warmup = warm ? (unsigned)atoi(warm) : 0;
    }
    app->bench_start = app->last_time;
    app->screenshot_path = getenv("CUI_SCREENSHOT");
    if (app->screenshot_path) {
        const char *f = getenv("CUI_SCREENSHOT_FRAMES");
        app->screenshot_frames = f ? atoi(f) : 90;
        d->continuous = true;
    }
    if (!d->hidden) cui__plat_show(app);
    cui__current_app = app;
    return app;
}

void cui_app_destroy(cui_app *app) {
    if (!app) return;
    if (app->bench && app->bench_frames) {
        double elapsed = cui__plat_now() - app->bench_start;
        const char *name = app->renderer == CUI_RENDERER_GPU ? "d3d12" : app->renderer == CUI_RENDERER_OPENGL ? "opengl" : "software";
        double render_ms = app->bench_render * 1000.0 / app->bench_frames;
        double frame_ms = elapsed * 1000.0 / app->bench_frames;
        fprintf(stderr, "cui: renderer=%s frames=%u render_ms=%.3f frame_ms=%.3f\n",
                name, app->bench_frames, render_ms, frame_ms);
        const char *path = getenv("CUI_RENDER_BENCH_FILE");
        if (path && path[0]) {
            FILE *f = fopen(path, "w");
            if (f) {
                fprintf(f, "renderer=%s frames=%u render_ms=%.3f frame_ms=%.3f\n",
                        name, app->bench_frames, render_ms, frame_ms);
                fclose(f);
            }
        }
    }
    if (cui__current_app == app) cui__current_app = NULL;
    if (app->in_frame) { cui_end_frame(app->ui); app->in_frame = false; }
    /* 在 GL 上下文仍存在时释放纹理 */
    cui_set_renderer(app->ui, NULL);
    if (app->gl) cui_gl_destroy(app->gl);
    app->gl = NULL;
#if CUI__APP_GPU
    if (app->gpu) cui_gpu_destroy(app->gpu);   /* 其纹理已随上面的 cui_set_renderer 一同释放 */
    app->gpu = NULL;
#endif
    /* 在 UI 上下文销毁之前关闭窗口：窗口销毁期间操作系统仍可能投递焦点与尺寸消
     * 息 */
    cui__plat_shutdown(app);
    if (app->sw) cui_sw_destroy(app->sw);
    free(app->sw_pixels);
    cui_destroy(app->ui);
    free(app->clipboard);
    free(app);
}

/* NULL 表示正在运行的应用：cui_app_run 的回调没有其他方式指明它 */
static cui_app *cui__app_or_current(cui_app *app) { return app ? app : cui__current_app; }

cui_ctx *cui_app_ui(cui_app *app) { app = cui__app_or_current(app); return app ? app->ui : NULL; }
void cui_app_quit(cui_app *app) { app = cui__app_or_current(app); if (app) app->running = false; }

/** 开关关闭拦截；关闭时丢弃待处理的请求。 */
void cui_app_set_intercept_close(cui_app *app, bool intercept) {
    app = cui__app_or_current(app);
    if (!app) return;
    app->intercept_close = intercept;
    if (!intercept) app->close_requested = false;
}

/** 返回并清除拦截保留的关闭请求（读一次即清）。 */
bool cui_app_close_requested(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return false;
    bool requested = app->close_requested;
    app->close_requested = false;
    return requested;
}

/** 后端关闭请求的唯一入口：结束循环，或拦截时置标志并画一帧让应用看到。 */
void cui__app_request_close(cui_app *app) {
    if (!app->intercept_close) { app->running = false; return; }
    app->close_requested = true;
    cui_request_redraw(app->ui);
}
bool cui_app_is_software(cui_app *app) { app = cui__app_or_current(app); return app && app->software; }
void cui_app_set_sw_threads(cui_app *app, int threads) {
    app = cui__app_or_current(app);
    if (app && app->sw) cui_sw_set_threads(app->sw, threads);
}
void *cui_app_native_window(cui_app *app) { app = cui__app_or_current(app); return app ? cui__plat_native(app) : NULL; }
void cui_app_wake(cui_app *app) { if (app && app->running) cui__plat_wake(app); }
const char *cui_app_backend(cui_app *app) { (void)app; return cui__plat_name(); }

bool cui_app_renderer_available(cui_app *app, cui_renderer_kind kind) {
    app = cui__app_or_current(app);
    if (!app) return false;
    if (kind == CUI_RENDERER_OPENGL) return true;
    if (kind != CUI_RENDERER_GPU) return false;
#if CUI__APP_GPU
    if (app->renderer == CUI_RENDERER_GPU && app->gpu) return true;
    void *window = cui__plat_native(app);
    if (!window) return false;
    cui_gpu_renderer *probe = cui_gpu_create(window, !app->desc.no_vsync);
    if (!probe) return false;
    cui_gpu_destroy(probe);
    return true;
#else
    return false;
#endif
}

cui_renderer_kind cui_app_renderer(cui_app *app) {
    app = cui__app_or_current(app);
    return app ? app->renderer : CUI_RENDERER_AUTO;
}

/* ---- 原生窗口消息登记 ----------------------------------------------------------
 * 表很小（CUI_APP_MSG_MAX 条），登记与注销都不在热路径上；查找发生在窗口过程
 * 收到一条**无人认领**的消息时，条数为 0 就只剩一次整数比较。 */
bool cui_app_register_msg(cui_app *app, unsigned int msg, cui_app_msg_fn fn, void *user) {
    app = cui__app_or_current(app);
    if (!app || !fn) return false;
    for (int i = 0; i < app->msg_hook_count; i++) {
        if (app->msg_hooks[i].msg == msg && app->msg_hooks[i].fn == fn) {
            app->msg_hooks[i].user = user;      /* 重复登记同一项：只换用户数据 */
            return true;
        }
    }
    if (app->msg_hook_count >= CUI_APP_MSG_MAX) return false;
    cui_app_msg_hook *h = &app->msg_hooks[app->msg_hook_count++];
    h->msg = msg;
    h->fn = fn;
    h->user = user;
    return true;
}

void cui_app_unregister_msg(cui_app *app, unsigned int msg, cui_app_msg_fn fn) {
    app = cui__app_or_current(app);
    if (!app) return;
    for (int i = 0; i < app->msg_hook_count; i++) {
        if (app->msg_hooks[i].msg != msg || app->msg_hooks[i].fn != fn) continue;
        /* 后面的项前移：顺序无关紧要，但保持"按登记顺序尝试"的语义简单 */
        for (int j = i; j + 1 < app->msg_hook_count; j++) app->msg_hooks[j] = app->msg_hooks[j + 1];
        app->msg_hook_count--;
        return;
    }
}

bool cui__app_dispatch_msg(cui_app *app, unsigned int msg, uintptr_t wparam, uintptr_t lparam, intptr_t *result) {
    if (!app || app->msg_hook_count == 0) return false;
    for (int i = 0; i < app->msg_hook_count; i++) {
        if (app->msg_hooks[i].msg != msg) continue;
        if (app->msg_hooks[i].fn(app->msg_hooks[i].user, msg, wparam, lparam, result)) return true;
    }
    return false;
}

void cui_app_set_title(cui_app *app, const char *title) {
    app = cui__app_or_current(app);
    if (!app) return;
    snprintf(app->title, sizeof app->title, "%s", title ? title : "");
    cui__plat_set_title(app, app->title);
}

/* 全屏窗口占用其显示器的尺寸与位置，故缩放/移动/最大化在全屏时一律不做。 */
void cui_app_set_size(cui_app *app, int w, int h) {
    app = cui__app_or_current(app);
    if (app && !cui__plat_is_fullscreen(app)) cui__plat_set_size(app, w, h);
}

void cui_app_follow_system_theme(cui_app *app, bool follow) {
    app = cui__app_or_current(app);
    if (!app) return;
    app->desc.follow_system_theme = follow;    /* 操作系统设置变化时由后端读取 */
    if (!follow) return;
    int dark = cui__plat_system_dark();
    if (dark >= 0) cui_set_theme(app->ui, dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
}

cui_vec2 cui_app_size(cui_app *app) {
    float w, h, s;
    int fw, fh;
    app = cui__app_or_current(app);
    if (!app) { cui_vec2 none = { 0, 0 }; return none; }
    cui__plat_metrics(app, &w, &h, &s, &fw, &fh);
    cui_vec2 v = { w, h };
    return v;
}

static void cui__app_set_clip(void *user, const char *utf8) { cui__app_set_clipboard_cache(user, utf8); }
static const char *cui__app_get_clip(void *user) { cui_app *app = user; return app->clipboard; }

void cui__app_set_clipboard_cache(cui_app *app, const char *utf8) {
    free(app->clipboard);
    app->clipboard = NULL;
    if (!utf8) return;
    size_t n = strlen(utf8);
    app->clipboard = malloc(n + 1);
    if (app->clipboard) memcpy(app->clipboard, utf8, n + 1);
}

void cui__app_render(cui_app *app) {
    if (app->in_frame) {
        cui_end_frame(app->ui);
        app->in_frame = false;
    }
    const cui_draw_data *dd = cui_get_draw_data(app->ui);
    double render_start = app->bench ? cui__plat_now() : 0;
    int w = dd->width_px, h = dd->height_px;
    if (w <= 0 || h <= 0) return;
#if CUI__APP_GPU
    if (app->gpu) {
#if defined(__linux__)
        cui__plat_x11_window(app);   /* 渲染器从中读取窗口尺寸 */
#endif
        cui_gpu_render(app->gpu, dd);
    } else
#endif
    if (app->gl) {
        cui_gl_render(app->gl, dd, true);
        cui__plat_gl_swap(app);
    } else {
        int sw_stride = w * 4;
        void *target = app->sw_surface ? app->sw_surface(app, w, h, &sw_stride) : NULL;
        if (target) {
            /* 零拷贝：渲染器直接画进后端表面（DIB），释放自建缓冲 */
            if (app->sw_pixels) { free(app->sw_pixels); app->sw_pixels = NULL; app->sw_w = app->sw_h = 0; }
        } else {
            if (w != app->sw_w || h != app->sw_h) {
                free(app->sw_pixels);
                app->sw_pixels = malloc((size_t)w * (size_t)h * 4);
                app->sw_w = w; app->sw_h = h;
            }
            if (!app->sw_pixels) return;
            target = app->sw_pixels;
            sw_stride = w * 4;
        }
        cui_sw_render(app->sw, dd, target, w, h, sw_stride, CUI_SW_BGRA);
        int dx, dy, dw, dh;
        bool changed = cui_sw_last_damage(app->sw, &dx, &dy, &dw, &dh);
        if (app->force_present || !app->presented_once || (changed && !cui__plat_present_part(app, target, w, h, sw_stride, dx, dy, dw, dh)))
            cui__plat_present(app, target, w, h, sw_stride);
        app->force_present = false;
    }
    app->presented_once = true;
    if (app->bench) {
        double render_end = cui__plat_now();
        if (app->bench_warmup > 0) {
            if (--app->bench_warmup == 0) {   /* 预热结束：从这里开始统计帧数与耗时 */
                app->bench_start = render_end;
                app->bench_render = 0;
                app->bench_frames = 0;
            }
        } else {
            app->bench_render += render_end - render_start;
            app->bench_frames++;
        }
    }
    app->last_present = cui__plat_now();
    /* 非客户区（Windows 的标题栏与边框）由系统画，框内的主题管不到它：这里每帧
     * 比一次明暗，变了才通知后端。放在渲染之后，用户这一帧在 draw 里切了主题，
     * 标题栏与客户区就同时变，不会错开一帧。 */
    cui__plat_sync_theme(app);
}

static void cui__app_begin(cui_app *app) {
    float w, h, s;
    int fw, fh;
    cui__plat_metrics(app, &w, &h, &s, &fw, &fh);
    cui_set_viewport(app->ui, w, h, s);
    double now = cui__plat_now();
    float dt = (float)(now - app->last_time);
    app->last_time = now;
    if (dt <= 0) dt = 1.0f / 120.0f;
    cui_begin_frame(app->ui, dt);
    app->in_frame = true;
}

bool cui_app_frame(cui_app *app) {
    if (app->in_frame) {
        cui__app_render(app);
        if (app->screenshot_path && ++app->frames >= app->screenshot_frames) {
            const cui_draw_data *dd = cui_get_draw_data(app->ui);
            int w = dd->width_px, h = dd->height_px;
            unsigned char *px = malloc((size_t)w * (size_t)h * 4);
            if (px && cui_app_screenshot(app, px, w, h)) {
                bool ok = cui_write_png(app->screenshot_path, px, w, h, w * 4);
                fprintf(stderr, "cui: %s %s\n", ok ? "saved" : "could not save", app->screenshot_path);
            }
            free(px);
            app->running = false;
        }
    }
    if (!app->running) return false;
    cui_ctx *ui = app->ui;
    double timeout;
    if (app->desc.continuous || cui_needs_redraw(ui) || !app->presented_once) {
        /* 动画帧按显示器刷新率到来。启用垂直同步时，交换会等待刷新；软件渲染器，
         * 以及忽略交换间隔的驱动（软件 GL、强制关闭垂直同步的设置），则按时钟控
         * 制节奏，避免绘制无人看到的帧。 */
        timeout = 0;
        double now = cui__plat_now();
        if (app->hz <= 0 || now - app->hz_checked > 2.0) {   /* 部分时钟从 0 开始 */
            double hz = cui__plat_refresh_hz(app);
            app->hz = hz >= 24 && hz <= 1000 ? hz : 60;
            app->hz_checked = now;
        }
        if ((app->gl || app->gpu) && !app->desc.no_vsync && !app->vsync_off && !app->present_fast) {
            /* 连续两轮 20 帧都快于显示器刷新：交换没有等待
             * （只测一轮不够：暂停之后驱动可能排队若干帧而不等待） */
            if (app->pace_frames++ == 0) app->pace_start = app->last_present;
            else if (app->pace_frames == 21) {
                double span = app->last_present - app->pace_start;
                app->pace_fast = span > 0 && 20.0 / span > app->hz * 1.3 ? app->pace_fast + 1 : 0;
                if (app->pace_fast >= 2) app->vsync_off = true;
                app->pace_frames = 0;
            }
        }
        /* 基准测试（CUI_RENDER_BENCH=1 + CUI_NO_VSYNC=1）按实际最大吞吐连续跑，
         * 不套 120 Hz 的帧率帽，便于比较两种后端的纯渲染/整帧耗时。 */
        bool bench_free = app->bench && app->desc.no_vsync;
        if (!bench_free && ((!app->gl && !app->gpu) || app->desc.no_vsync || app->vsync_off || app->present_fast)) {
            /* 每个周期一帧，从上一帧开始时计时；期间到来的事件会被处理，但不会
             * 让帧提前开始 */
            double until = app->last_time + 1.0 / (app->desc.no_vsync && app->hz < 120 ? 120 : app->hz);
            for (double left = until - now; left > 0.0005 && app->running; left = until - cui__plat_now())
                cui__plat_wait(app, left);
        }
    } else {
        app->pace_frames = 0;
        app->pace_fast = 0;
        float wake = cui_next_wakeup(ui);
        timeout = wake >= 0 ? wake : -1;
    }
    cui__plat_wait(app, timeout);
    if (!app->running) return false;
    cui__app_begin(app);
    return true;
}

void cui__app_live_frame(cui_app *app) {
    /* 操作系统运行模态缩放循环时由后端调用 */
    if (!app->frame_cb || app->in_live_resize) {
        if (!app->in_frame) {
            const cui_draw_data *dd = cui_get_draw_data(app->ui);
            if (dd->vertex_count) cui__app_render(app);
        }
        return;
    }
    app->in_live_resize = true;
    if (app->in_frame) { cui_end_frame(app->ui); app->in_frame = false; }
    cui__app_begin(app);
    app->frame_cb(app->ui, app->frame_user);
    cui__app_render(app);
    app->in_live_resize = false;
}

int cui_app_run(const cui_app_desc *desc, void (*frame)(cui_ctx *ui, void *user), void *user) {
    cui_app *app = cui_app_create(desc);
    if (!app) return 1;
    app->frame_cb = frame;
    app->frame_user = user;
    while (cui_app_frame(app)) {
        if (frame) frame(app->ui, user);
    }
    cui_app_destroy(app);
    return 0;
}

/** 渲染当前 UI 的完整截图。 */
bool cui_app_screenshot(cui_app *app, void *rgba, int width, int height) {
    const cui_draw_data *dd = cui_get_draw_data(app->ui);
    if (width < dd->width_px || height < dd->height_px || !rgba) return false;
#if CUI__APP_GPU
    if (app->gpu) {   /* 截图过程自行绘制并呈现该帧：一次，而非两次 */
        if (app->in_frame) {
            cui_end_frame(app->ui);
            app->in_frame = false;
        }
        dd = cui_get_draw_data(app->ui);
#if defined(__linux__)
        cui__plat_x11_window(app);   /* 渲染器从中读取窗口尺寸 */
#endif
        if (dd->width_px <= 0 || dd->height_px <= 0 || !cui_gpu_render_capture(app->gpu, dd, rgba)) return false;
        app->presented_once = true;
        app->last_present = cui__plat_now();
        return true;
    }
#endif
    if (app->in_frame) cui__app_render(app);
    dd = cui_get_draw_data(app->ui);
    int w = dd->width_px, h = dd->height_px;
    if (app->gl) {
        /* 不交换地重新渲染，使后缓冲区保存该帧 */
        cui_gl_render(app->gl, dd, true);
        cui_gl_read_pixels(app->gl, w, h, rgba);
    } else {
        /* 调用方可能已在同一地址清空或重新分配了缓冲区。 */
        cui__sw_render_screenshot(app->sw, dd, rgba, width * 4);
    }
    return true;
}

bool cui_app_file_dialog(cui_app *app, const cui_file_dialog_opts *opts, char *out, size_t cap) {
    cui_file_dialog_opts d;
    memset(&d, 0, sizeof d);
    if (!opts) opts = &d;
    if (!app) app = cui__current_app;
    if (!out || cap == 0 || !app) return false;
    out[0] = 0;
    bool ok = cui__plat_file_dialog(app, opts, out, cap);
    /* 对话框运行了自己的循环：输入状态已过期，时间也跳变了 */
    cui_input_focus(app->ui, false);   /* 释放按键、鼠标按钮与修饰键 */
    cui_input_focus(app->ui, true);
    cui_input_mouse_leave(app->ui);
    app->last_time = cui__plat_now();
    cui_request_redraw(app->ui);
    return ok && out[0];
}

bool cui_app_open_url(const char *url) { return url && *url && cui__plat_open_url(url); }

void cui_app_maximize(cui_app *app) {
    app = cui__app_or_current(app);
    /* 固定尺寸窗口没有最大化状态：在 Win32 上其边框已移除，而其他后端仍会把它放
     * 大 */
    if (app && !app->desc.fixed_size && !cui__plat_is_fullscreen(app)) cui__plat_maximize(app);
}

void cui_app_minimize(cui_app *app) { app = cui__app_or_current(app); if (app) cui__plat_minimize(app); }

void cui_app_fullscreen(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return;
    if (cui__plat_window_state(app) == CUI_WINDOW_MINIMIZED) cui__plat_restore(app);   /* 同 maximize 先唤回 */
    if (!cui__plat_is_fullscreen(app)) cui__plat_set_fullscreen(app, true);
}

void cui_app_restore(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return;
    if (cui_app_window_state(app) == CUI_WINDOW_FULLSCREEN) cui__plat_set_fullscreen(app, false);
    else cui__plat_restore(app);   /* 最小化的全屏窗口唤回后仍全屏 */
}

void cui_app_set_position(cui_app *app, int x, int y) {
    app = cui__app_or_current(app);
    if (app && !cui__plat_is_fullscreen(app)) cui__plat_set_position(app, x, y);
}

cui_window_state cui_app_window_state(cui_app *app) {
    app = cui__app_or_current(app);
    if (!app) return CUI_WINDOW_NORMAL;
    cui_window_state state = cui__plat_window_state(app);
    return state != CUI_WINDOW_MINIMIZED && cui__plat_is_fullscreen(app) ? CUI_WINDOW_FULLSCREEN : state;
}

bool cui_app_placement(cui_app *app, cui_window_placement *out) {
    app = cui__app_or_current(app);
    if (!app || !out) return false;
    memset(out, 0, sizeof *out);
    cui__plat_placement(app, out);
    return true;
}
