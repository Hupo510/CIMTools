/* 通过 stb_image 加载图像：默认支持 PNG 与 JPEG。定义 CUI_IMAGE_ALL_FORMATS 可
 * 同时接受 BMP、GIF 与 TGA（多约 7 KB），或定义 CUI_NO_STB_IMAGE 完全去掉图像解
 * 码。 */
#include "cui_internal.h"
#include <limits.h>

#ifndef CUI_NO_STB_IMAGE
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#ifdef CUI_IMAGE_ALL_FORMATS
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_ONLY_TGA
#endif
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#ifndef STBI_WINDOWS_UTF8
#define STBI_WINDOWS_UTF8    /* CUI 的文件对话框与拖放提供 UTF-8 路径。 */
#endif
#if defined(__GNUC__) || defined(__clang__)
/* 即使关闭 GIF，stb_image 也声明 stbi_load_gif_from_memory；该警告在文件末尾报
 * 告，因此对整份文件保持静默 */
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#if defined(__clang__) && defined(__has_warning)
#if __has_warning("-Wunused-but-set-global")
/* 较新的 clang：HDR 的 gamma 与 scale 全局变量仅在开启 HDR 时被读取 */
#pragma clang diagnostic ignored "-Wunused-but-set-global"
#endif
#endif
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4996 4244 4456 4457)
#endif
#include "../third_party/stb_image.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

/* 彩色 emoji 位图（sbix、CBDT）是 PNG */
unsigned char *cui__png_decode(const unsigned char *data, int len, int *w, int *h) {
    int comp = 0;
    return stbi_load_from_memory(data, len, w, h, &comp, 4);
}
void cui__png_free(unsigned char *px) { stbi_image_free(px); }

/** 从应用或窗口后端提供的 UTF-8 路径加载图像。 */
cui_texture cui_image_load(cui_ctx *ui, const char *path, int *w, int *h) {
    int iw = 0, ih = 0, comp = 0;
    unsigned char *px = stbi_load(path, &iw, &ih, &comp, 4);
    if (!px) return 0;
    cui_texture t = cui_image_create(ui, iw, ih, px);
    stbi_image_free(px);
    if (w) *w = iw;
    if (h) *h = ih;
    return t;
}

/** 从应用持有的编码文件字节加载图像（v1.6 同步 de61fb2）。 */
cui_texture cui_image_load_memory(cui_ctx *ui, const void *data, size_t size, int *w, int *h) {
    if (!data || size == 0 || size > INT_MAX) return 0;
    int iw = 0, ih = 0, comp = 0;
    unsigned char *px = stbi_load_from_memory(data, (int)size, &iw, &ih, &comp, 4);
    if (!px) return 0;
    cui_texture t = cui_image_create(ui, iw, ih, px);
    stbi_image_free(px);
    if (w) *w = iw;
    if (h) *h = ih;
    return t;
}
#else
unsigned char *cui__png_decode(const unsigned char *data, int len, int *w, int *h) { (void)data; (void)len; (void)w; (void)h; return NULL; }
void cui__png_free(unsigned char *px) { (void)px; }
/** 在不含内置解码器的构建中报告加载不可用。 */
cui_texture cui_image_load(cui_ctx *ui, const char *path, int *w, int *h) {
    (void)ui; (void)path; (void)w; (void)h;
    return 0;
}
cui_texture cui_image_load_memory(cui_ctx *ui, const void *data, size_t size, int *w, int *h) {
    (void)ui; (void)data; (void)size; (void)w; (void)h;
    return 0;
}
#endif
