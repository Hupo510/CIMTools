/* ============================================================================
 *  tv_page.c —— 开发小工具页面外壳：生命周期、PNG 资源图标、doc_tabs、首页切换
 * ----------------------------------------------------------------------------
 *  · 图标：assets/app.rc 把全部工具 PNG 以 RCDATA（ID 101..110）编进 exe；
 *    建页时用 Win32 FindResourceW / LoadResource / LockResource 取出内存，交给
 *    CUI 的 PNG 解码入口（cui__png_decode）转 RGBA，再 cui_image_create 成纹理。
 *  · 标签页：cui_doc_tabs，固定不可关闭的「首页」+ 已打开的工具页签（同一工具
 *    只开一个页签）；点击首页卡片打开/聚焦对应工具页签，页签可关闭、可拖动排序。
 *  · 首页/工具页绘制由 tv_home.c / tv_ref.c / tv_crc.c / tv_time.c / tv_voltage.c /
 *    tv_hex.c / tv_base64.c / tv_aes.c 分别负责；本文件只做路由与公共标题行。
 * ==========================================================================*/
#include "toolview_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

/* CUI 内置 stb_image 解码入口（cui/src/cui_image.c）：RGBA8，需 cui__png_free 释放。 */
extern unsigned char *cui__png_decode(const unsigned char *data, int len, int *w, int *h);
extern void cui__png_free(unsigned char *px);

const tv_tool_info tv_tools[TV_TOOL_COUNT] = {
    { "ASCII表",      "ASCII编码对照表",     TV_RES_ASCII },
    { "标准电容表",   "标准电容的容值表",    TV_RES_CAP   },
    { "CRC计算器",    "循环冗余校验计算器",  TV_RES_CRC   },
    { "标准电阻表",   "标准电阻的阻值表",    TV_RES_RES   },
    { "时间戳转换",   "时间戳转换工具",      TV_RES_TIME  },
    { "分压器计算器", "电阻分压计算器",      TV_RES_VOLT  },
    { "HEX/ASCII转换", "HEX 与 ASCII 互转工具", TV_RES_HEX },
    { "Base64编解码", "Base64 编解码工具", TV_RES_BASE64 },
    { "AES加解密",    "AES 对称加解密工具", TV_RES_AES },
    { "github加速器", "GitHub DNS 优选与 IP 测速", TV_RES_GHACCEL },
};

/* 从 exe 的 RCDATA 资源读取 PNG 并建立 CUI 纹理。失败返回 0。 */
static cui_texture tv_load_png_resource(cui_ctx *ui, int res_id, int *out_w, int *out_h) {
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
#ifdef _WIN32
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (!inst) return 0;
    HRSRC hr = FindResourceW(inst, MAKEINTRESOURCEW(res_id), MAKEINTRESOURCEW((WORD)RT_RCDATA));
    if (!hr) return 0;
    DWORD sz = SizeofResource(inst, hr);
    if (sz == 0) return 0;
    HGLOBAL hg = LoadResource(inst, hr);
    if (!hg) return 0;
    const unsigned char *data = (const unsigned char *)LockResource(hg);
    if (!data) return 0;
    int w = 0, h = 0;
    unsigned char *px = cui__png_decode(data, (int)sz, &w, &h);
    if (!px || w <= 0 || h <= 0) {
        if (px) cui__png_free(px);
        return 0;
    }
    cui_texture tex = cui_image_create(ui, w, h, px);
    cui__png_free(px);
    if (tex) {
        if (out_w) *out_w = w;
        if (out_h) *out_h = h;
    }
    return tex;
#else
    (void)ui; (void)res_id;
    return 0;
#endif
}

/* ------------------------------------------------------------------------ */
/* 生命周期                                                                  */
/* ------------------------------------------------------------------------ */

tv_page *toolview_page_create(cui_ctx *ui) {
    tv_page *p = (tv_page *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->ui = ui;
    p->active_tool = -1;
    for (int i = 0; i < TV_TOOL_COUNT; i++) {
        p->icons[i] = tv_load_png_resource(ui, tv_tools[i].res_id, &p->icon_w[i], &p->icon_h[i]);
    }
    p->voltage_bg = tv_load_png_resource(ui, TV_RES_VOLT_BG, &p->voltage_bg_w, &p->voltage_bg_h);
    return p;
}

void toolview_page_set_light(tv_page *p, bool light) {
    if (p) p->light = light;
}

void tv_init_tool(tv_page *p, int tool) {
    if (!p || tool < 0 || tool >= TV_TOOL_COUNT) return;
    p->inited[tool] = true;
}

void tv_open_tool(tv_page *p, int tool) {
    if (!p || tool < 0 || tool >= TV_TOOL_COUNT) return;
    if (!p->open[tool]) {
        p->open[tool] = true;
        if (p->order_count < TV_TOOL_COUNT) p->order[p->order_count++] = tool;
    }
    p->active_tool = tool;
    if (!p->inited[tool]) tv_init_tool(p, tool);
}

void tv_close_tool(tv_page *p, int tool) {
    if (!p || tool < 0 || tool >= TV_TOOL_COUNT || !p->open[tool]) return;
    int at = -1;
    for (int i = 0; i < p->order_count; i++) {
        if (p->order[i] == tool) { at = i; break; }
    }
    if (at >= 0) {
        for (int i = at; i + 1 < p->order_count; i++) p->order[i] = p->order[i + 1];
        p->order_count--;
    }
    p->open[tool] = false;
    if (p->active_tool == tool) {
        if (p->order_count > 0) {
            if (at >= p->order_count) at = p->order_count - 1;
            if (at < 0) at = 0;
            p->active_tool = p->order[at];
        } else {
            p->active_tool = -1;
        }
    }
}

void toolview_page_tick(cui_ctx *ui, tv_page *p) {
    if (!p) return;
    if (p->active_tool == TV_TOOL_TIME) {
        tv_time_tick(p);
        if (ui) cui_request_wakeup(ui, 0.25f);   /* 每秒刷新当前时间 */
    }
}

void toolview_page_destroy(tv_page *p) {
    if (!p) return;
    tv_crc_free_file(&p->crc);
    for (int i = 0; i < TV_TOOL_COUNT; i++) {
        if (p->icons[i] && p->ui) {
            cui_image_destroy(p->ui, p->icons[i]);
            p->icons[i] = 0;
        }
    }
    if (p->voltage_bg && p->ui) {
        cui_image_destroy(p->ui, p->voltage_bg);
        p->voltage_bg = 0;
    }
    free(p);
}

/* ------------------------------------------------------------------------ */
/* 标签条                                                                    */
/* ------------------------------------------------------------------------ */

void toolview_page_draw_tabs(cui_ctx *ui, tv_page *p) {
    cui_doc_tab tabs[TV_TAB_MAX];
    char titles[TV_TAB_MAX][128];
    memset(tabs, 0, sizeof tabs);
    int n = 0;
    tabs[n].title = "首页##tv.home";
    tabs[n].icon = CUI_CODICON_HOME;
    tabs[n].tooltip = "开发小工具：点击工具卡片打开";
    tabs[n].no_close = true;    /* 首页常驻：不显示 x */
    n++;
    for (int i = 0; i < p->order_count; i++) {
        int t = p->order[i];
        if (t < 0 || t >= TV_TOOL_COUNT) continue;
        snprintf(titles[n], sizeof titles[n], "%s##tv%d", tv_tools[t].name, t);
        tabs[n].title = titles[n];
        tabs[n].icon = CUI_CODICON_TOOLS;
        tabs[n].tooltip = tv_tools[t].desc;
        n++;
    }
    int old_sel = 0;
    if (p->active_tool >= 0) {
        for (int i = 0; i < p->order_count; i++) {
            if (p->order[i] == p->active_tool) { old_sel = i + 1; break; }
        }
    }
    int sel = old_sel;
    if (sel < 0 || sel >= n) sel = 0;
    cui_doc_tabs_result r = cui_doc_tabs(ui, "tools/tabs", tabs, n, &sel, .shortcuts = true);

    if (r.move_from > 0 && r.move_to > 0 && r.move_from < n && r.move_to < n) {
        int a = r.move_from - 1, b = r.move_to - 1;
        if (a >= 0 && b >= 0 && a < p->order_count && b < p->order_count && a != b) {
            int tmp = p->order[a];
            if (a < b) {
                for (int i = a; i < b; i++) p->order[i] = p->order[i + 1];
            } else {
                for (int i = a; i > b; i--) p->order[i] = p->order[i - 1];
            }
            p->order[b] = tmp;
            old_sel = b + 1;
        }
    }
    if (r.close > 0 && r.close < n) {
        int t = p->order[r.close - 1];
        tv_close_tool(p, t);
        return;
    }
    if (sel != old_sel) {
        p->active_tool = (sel <= 0 || sel > p->order_count) ? -1 : p->order[sel - 1];
    }
}

/* ------------------------------------------------------------------------ */
/* 工具页公共标题行                                                          */
/* ------------------------------------------------------------------------ */

void tv_draw_tool_header(cui_ctx *ui, tv_page *p, int tool) {
    if (!ui || !p || tool < 0 || tool >= TV_TOOL_COUNT) return;
    const tv_tool_info *info = &tv_tools[tool];
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10,
            .pad_left = 16, .pad_right = 16, .pad_top = 10, .pad_bottom = 8,
            .align = CUI_ALIGN_CENTER) {
        if (p->icons[tool]) {
            cui_image(ui, p->icons[tool], .width = CUI_PX(44), .height = CUI_PX(44));
        } else {
            cui_box(ui, .width = CUI_PX(44), .height = CUI_PX(44), .radius = 8.0f,
                    .bg = CUI_COLOR_SURFACE_MUTED) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FILL,
                        .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    cui_icon(ui, CUI_CODICON_TOOLS, 20.0f, CUI_COLOR_TEXT_MUTED);
                }
            }
        }
        cui_column(ui, .width = CUI_GROW(1), .height = CUI_FIT, .gap = 2.0f) {
            cui_text(ui, info->name, .font = CUI_FONT_MEDIUM, .size = 18.0f,
                     .color = CUI_COLOR_FOREGROUND, .nowrap = true);
            cui_text(ui, info->desc, .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
        }
    }
    cui_separator(ui);
}

/* ------------------------------------------------------------------------ */
/* 整页绘制                                                                  */
/* ------------------------------------------------------------------------ */

void toolview_page_draw(cui_ctx *ui, tv_page *p) {
    if (!ui || !p) return;
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0,
               .bg = CUI_COLOR_SURFACE_MUTED) {
        /* 标签条已并入主标题栏（toolview_page_draw_tabs 由 main 调用） */
        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true,
                .bg = CUI_COLOR_SURFACE) {
            if (p->active_tool < 0 || p->active_tool >= TV_TOOL_COUNT ||
                !p->open[p->active_tool]) {
                tv_draw_home(ui, p);
            } else {
                int t = p->active_tool;
                if (!p->inited[t]) tv_init_tool(p, t);
                switch (t) {
                    case TV_TOOL_ASCII: tv_draw_ascii(ui, p); break;
                    case TV_TOOL_CAP:   tv_draw_cap(ui, p); break;
                    case TV_TOOL_CRC:   tv_crc_draw(ui, p); break;
                    case TV_TOOL_RES:   tv_draw_res(ui, p); break;
                    case TV_TOOL_TIME:  tv_time_draw(ui, p); break;
                    case TV_TOOL_VOLT:  tv_voltage_draw(ui, p); break;
                    case TV_TOOL_HEX:   tv_hex_draw(ui, p); break;
                    case TV_TOOL_BASE64: tv_base64_draw(ui, p); break;
                    case TV_TOOL_AES:   tv_aes_draw(ui, p); break;
                    case TV_TOOL_GHACCEL: tv_ghaccel_draw(ui, p); break;
                    default: tv_draw_home(ui, p); break;
                }
            }
        }
    }
}
