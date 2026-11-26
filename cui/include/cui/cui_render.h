/*
 * CUI 渲染器
 *
 * CUI 生成一份由顶点、索引和绘制命令构成的普通列表
 * （cui_draw_data）。库自带两个渲染器：
 *
 *   - OpenGL 3.3 core / OpenGL ES 3.0 (cui_gl_*)
 *  - 可移植的软件光栅化器 (cui_sw_*)，可渲染到任意 32 位
 *    像素缓冲区。它不需要 GPU，因此适用于测试、
 *    截图、服务器，也可作为回退方案。
 *
 * 编写自己的渲染器（Vulkan、Metal、Direct3D、WebGPU、sokol、bgfx）
 * 只需一个着色器。见 docs/rendering.md。
 */
#ifndef CUI_RENDER_H
#define CUI_RENDER_H

#include "cui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 软件渲染器 ---- */

typedef enum cui_sw_format {
    CUI_SW_RGBA = 0,   /* 内存中为字节序 R、G、B、A */
    CUI_SW_BGRA = 1    /* 内存中为字节序 B、G、R、A（Win32 DIB、X11、Cairo） */
} cui_sw_format;

typedef struct cui_sw_renderer cui_sw_renderer;

CUI_API cui_sw_renderer *cui_sw_create(void);
CUI_API void cui_sw_destroy(cui_sw_renderer *r);
/* 传给 cui_create / cui_set_renderer 的纹理回调。 */
CUI_API cui_renderer_iface cui_sw_iface(cui_sw_renderer *r);
/* 把绘制数据渲染到 width x height 的像素缓冲区。stride 以字节为单位。 */
CUI_API void cui_sw_render(cui_sw_renderer *r, const cui_draw_data *dd, void *pixels,
                           int width, int height, int stride, cui_sw_format format);
/* 工作线程数（1 表示单线程，默认：核心数，最多 8）。 */
CUI_API void cui_sw_set_threads(cui_sw_renderer *r, int threads);
/* 增量渲染：再次传入同一缓冲区、且上次调用绘制的内容仍在其内时，只重绘发生变化
 * 的部分。一帧中只有某个按钮的悬停状态变化，代价就只在这一个按钮。默认关闭。
 * cui_sw_last_damage 给出上次调用绘制的矩形（以像素为单位），因此只需把该部分复
 * 制到屏幕；没有变化时返回 false。 */
CUI_API void cui_sw_set_incremental(cui_sw_renderer *r, bool on);
CUI_API bool cui_sw_last_damage(const cui_sw_renderer *r, int *x, int *y, int *w, int *h);

/* 写出 PNG 文件（RGBA 像素）。失败时返回 false。 */
CUI_API bool cui_write_png(const char *path, const void *rgba, int width, int height, int stride);

/* ---- OpenGL 渲染器 ---- */

typedef void *(*cui_gl_loader)(const char *name);
typedef struct cui_gl_renderer cui_gl_renderer;

/* 在 GL 上下文成为当前上下文后创建。`loader` 用于解析 GL 函数
 * （wglGetProcAddress、glXGetProcAddress、SDL_GL_GetProcAddress、
 * glfwGetProcAddress 等）。上下文不支持 GL 3.3 / ES 3 时返回 NULL。 */
CUI_API cui_gl_renderer *cui_gl_create(cui_gl_loader loader);
CUI_API void cui_gl_destroy(cui_gl_renderer *r);
CUI_API cui_renderer_iface cui_gl_iface(cui_gl_renderer *r);
/* 渲染到当前绑定的 framebuffer。在自己的场景之上绘制 UI 时，把 clear 设为
 * false。 */
CUI_API void cui_gl_render(cui_gl_renderer *r, const cui_draw_data *dd, bool clear);
/* 把绑定的 framebuffer 读入一个自上而下的 RGBA 缓冲区。 */
CUI_API void cui_gl_read_pixels(cui_gl_renderer *r, int width, int height, void *rgba);
/* 当 OpenGL 驱动在 CPU 上绘制时为真（Mesa llvmpipe、SwiftShader 等，例如虚拟机
 * 和远程会话中）。此时 CUI 自带的软件渲染器只重绘变化部分，开销低得多。 */
CUI_API bool cui_gl_is_software(const cui_gl_renderer *r);

/* ---- Direct3D 12、Vulkan 与 Metal（以 CUI_D3D12、CUI_VULKAN、CUI_METAL 构建）
 * ---- */

/* 平台的 GPU 渲染器：接收 OpenGL 渲染器所用的绘制数据（顶点、索引、命令），以相
 * 同着色器、相同方式绘制到窗口自身的交换链或图层。每个平台一个：Windows 上为
 * Direct3D 12，Linux 上为 Vulkan，macOS 上为 Metal。 */
typedef struct cui_gpu_renderer cui_gpu_renderer;

/* Linux：cui_gpu_create 接收的窗口。应用负责维持 width 与 height
 * （像素）为最新，并保证它与渲染器同生命周期。 */
typedef struct cui_x11_window {
    void *display;              /* Display * */
    unsigned long window;       /* Window（X11） */
    int width, height;
} cui_x11_window;

/* window：Windows 上为 HWND，Linux 上为 cui_x11_window *，macOS 上为 NSWindow *
 * （其内容视图会获得一个 CAMetalLayer）。设备或窗口无法建立时为 NULL。把
 * CUI_GPU设为适配器名称的一部分（例如 "nvidia"）可指定 GPU。 */
CUI_API cui_gpu_renderer *cui_gpu_create(void *window, bool vsync);
CUI_API void cui_gpu_destroy(cui_gpu_renderer *r);
CUI_API cui_renderer_iface cui_gpu_iface(cui_gpu_renderer *r);
/* 绘制并呈现。 */
CUI_API void cui_gpu_render(cui_gpu_renderer *r, const cui_draw_data *dd);
/* 绘制，把帧读回 rgba（width_px * height_px * 4，自上而下）并呈现。 */
CUI_API bool cui_gpu_render_capture(cui_gpu_renderer *r, const cui_draw_data *dd, void *rgba);

#ifdef __cplusplus
}
#endif

#endif /* CUI_RENDER_H */
