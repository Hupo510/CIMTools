/* ============================================================================
 *  tv_ghaccel.c —— 「github加速器」工具页
 * ----------------------------------------------------------------------------
 *  展示 ghaccel 的异步结果：每个 GitHub 域名的 DoH 解析 IP、TCP 443 延迟、
 *  最优 IP 与伪造 SNI。按钮只触发 ghaccel_probe（非阻塞），本页每帧读快照；
 *  ghaccel_tick 在主循环里泵 httpx 完成队列。
 * ==========================================================================*/
#include "toolview_internal.h"

#include "ghaccel.h"

#include <stdio.h>
#include <string.h>

static const char *const k_hosts[] = {
    "api.github.com",
    "github.com",
    "release-assets.githubusercontent.com",
    "objects.githubusercontent.com",
};

static const char *gh_state_name(int st) {
    switch (st) {
        case GH_ACCEL_RESOLVING: return "解析中";
        case GH_ACCEL_PROBING:   return "测速中";
        case GH_ACCEL_READY:     return "已就绪";
        case GH_ACCEL_ERROR:     return "失败";
        default:                 return "未测速";
    }
}

static void tv_gh_probe_all(void) {
    for (size_t i = 0; i < sizeof k_hosts / sizeof k_hosts[0]; i++)
        ghaccel_probe(k_hosts[i]);
}

void tv_ghaccel_draw(cui_ctx *ui, tv_page *p) {
    tv_draw_tool_header(ui, p, TV_TOOL_GHACCEL);
    const gh_accel_snapshot *snap = ghaccel_snapshot();
    bool running = false;
    for (int i = 0; i < snap->count; i++)
        if (snap->hosts[i].state == GH_ACCEL_RESOLVING
            || snap->hosts[i].state == GH_ACCEL_PROBING) running = true;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 16, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10, .align = CUI_ALIGN_CENTER) {
            if (cui_button(ui, "开始测速", .variant = CUI_BUTTON_PRIMARY))
                tv_gh_probe_all();
            if (cui_button(ui, "重新测速"))
                tv_gh_probe_all();
            cui_text(ui, running ? "正在解析 / 测速…" : "空闲",
                     .size = 12.0f,
                     .color = running ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = true);
        }
        cui_text(ui, "通过阿里 / 腾讯 DoH（多 ECS 视角）解析 GitHub 域名，再对每个 IP 做 TCP 443 延迟测速；"
                     "程序更新会优先使用最优 IP 并以伪造 SNI 连接（证书仍按伪造 SNI 主机校验）。",
                 .size = 12.0f, .color = CUI_COLOR_TEXT_SECONDARY);
        cui_scroll(ui, .id = "tv.gh.scroll", .width = CUI_FILL, .height = CUI_FILL) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10) {
                if (snap->count == 0) {
                    cui_text(ui, "尚未测速：点击「开始测速」解析 GitHub 域名并测试 IP 延迟。",
                             .size = 12.0f, .color = CUI_COLOR_TEXT_MUTED);
                }
                for (int i = 0; i < snap->count; i++) {
                    const gh_accel_host_info *h = &snap->hosts[i];
                    cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .radius = 10.0f, .border = 1,
                            .border_color = CUI_COLOR_BORDER, .pad = 12, .gap = 6) {
                        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                                .align = CUI_ALIGN_CENTER) {
                            cui_text(ui, h->host, .font = CUI_FONT_MEDIUM, .size = 14.0f,
                                     .color = CUI_COLOR_FOREGROUND, .nowrap = true);
                            cui_badge(ui, gh_state_name(h->state), .tone = CUI_TONE_INFO,
                                      .size = CUI_SIZE_SM, .dot = true);
                            cui_spacer(ui);
                            if (h->best_ip[0]) {
                                char best[192];
                                snprintf(best, sizeof best, "最优 %s · %.0f ms · 伪造 SNI %s",
                                         h->best_ip, h->best_ms, h->sni);
                                cui_text(ui, best, .size = 12.0f, .color = CUI_COLOR_ACCENT,
                                         .nowrap = true);
                            }
                        }
                        if (h->count == 0) {
                            cui_text(ui, h->state == GH_ACCEL_RESOLVING ? "正在解析 DNS…"
                                                                        : "暂无解析结果",
                                     .size = 12.0f, .color = CUI_COLOR_TEXT_MUTED);
                        } else {
                            for (int k = 0; k < h->count; k++) {
                                char line[160];
                                if (h->ms[k] > 0)
                                    snprintf(line, sizeof line, "%-15s  %.0f ms", h->ip[k], h->ms[k]);
                                else
                                    snprintf(line, sizeof line, "%-15s  不可达", h->ip[k]);
                                cui_text(ui, line, .font = CUI_FONT_MONO, .size = 12.0f,
                                         .color = h->ms[k] > 0 ? CUI_COLOR_FOREGROUND
                                                               : CUI_COLOR_TEXT_MUTED,
                                         .nowrap = true);
                            }
                        }
                        if (h->err[0])
                            cui_text(ui, h->err, .size = 12.0f, .color = CUI_COLOR_DANGER);
                    }
                }
            }
        }
    }
}
