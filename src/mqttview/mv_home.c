/* ============================================================================
 *  mv_home.c —— MQTT 工作台首页：收藏/保存过的会话列表
 * ----------------------------------------------------------------------------
 *  首页固定不可关闭。每张卡片展示协议（mqtt:// / mqtts:// / ws:// / wss://）、
 *  地址、MQTT 版本、Client ID、用户名与保存时间；单击选中，双击打开一个填充
 *  了该会话配置的新会话页。工具条可删除选中收藏或新建空白会话。
 * ==========================================================================*/
#include "mqttview_internal.h"

void mv_draw_home(cui_ctx *ui, mqtt_page *p) {
    if (!ui || !p) return;
    int open_idx = -1;
    char open_reason[64];
    open_reason[0] = 0;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 16, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_BETWEEN) {
            cui_row(ui, .width = CUI_FIT, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_text(ui, "MQTT 会话", .font = CUI_FONT_MEDIUM, .size = 18);
                char cnt[64];
                snprintf(cnt, sizeof cnt, "收藏 %d", p->store.fav_count);
                cui_badge(ui, cnt, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM, .dot = true);
            }
            cui_row(ui, .width = CUI_FIT, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
                if (p->store.fav_count > 0 && p->store.selected >= 0 &&
                    p->store.selected < p->store.fav_count) {
                    if (cui_button(ui, "删除选中", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_OUTLINE,
                                   .icon = CUI_ICON_TRASH_2)) {
                        int idx = p->store.selected;
                        int del_id = p->store.favs[idx].id;
                        char nm[MV_NAME_CAP];
                        mv_str_copy(nm, sizeof nm, p->store.favs[idx].name);
                        mv_store_remove(&p->store, idx);
                        mv_store_save(&p->store);
                        for (int k = 0; k < MV_MAX_TABS; k++) {
                            if (p->slots[k].used && p->slots[k].fav_id == del_id) {
                                p->slots[k].fav_id = 0;
                                p->slots[k].cfg_dirty = false;
                            }
                        }
                        char msg[220];
                        snprintf(msg, sizeof msg, "已删除收藏：%s", nm[0] ? nm : "未命名");
                        cui_toast(ui, msg, .tone = CUI_TONE_SUCCESS,
                                  .description = "mqtt_sessions.json 已更新");
                    }
                }
                if (cui_button(ui, "新建会话###mqtt.home.new", .size = CUI_SIZE_SM,
                               .variant = CUI_BUTTON_PRIMARY, .icon = CUI_ICON_PLUS)) {
                    int ns = mv_page_new_session(p, NULL, 0);
                    if (ns >= 0) p->active_slot = ns;
                    else cui_toast(ui, "最多同时打开 12 个 MQTT 会话", .tone = CUI_TONE_WARNING);
                }
            }
        }
        cui_text(ui, "收藏的 MQTT 会话保存在 mqtt_sessions.json；双击卡片打开对应会话页。连接成功会自动保存当前会话。",
                 .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        if (p->store.err[0])
            cui_text(ui, p->store.err, .size = 12, .color = CUI_COLOR_DANGER);

        int n = p->store.fav_count;
        if (p->store.selected < -1) p->store.selected = -1;
        if (p->store.selected >= n) p->store.selected = n > 0 ? n - 1 : -1;

        if (n <= 0) {
            cui_box(ui, .width = CUI_FILL, .height = CUI_FILL) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER,
                           .align = CUI_ALIGN_CENTER, .gap = 6) {
                    if (cui_empty_state(ui, "还没有收藏的 MQTT 会话", .icon = CUI_ICON_SERVER,
                                        .description = "点击「新建会话」填写 Broker 地址并连接；连接成功后会自动保存到首页，也可以点击连接栏右侧的收藏按钮手动保存。",
                                        .action = "新建会话###mqtt.home.empty")) {
                        int ns = mv_page_new_session(p, NULL, 0);
                        if (ns >= 0) p->active_slot = ns;
                        else cui_toast(ui, "最多同时打开 12 个 MQTT 会话", .tone = CUI_TONE_WARNING);
                    }
                }
            }
        } else {
            cui_scroll(ui, .id = "mqtt.home.scroll", .width = CUI_FILL, .height = CUI_FILL,
                       .gap = 8) {
                for (int i = 0; i < n; i++) {
                    mv_fav *f = &p->store.favs[i];
                    char id[64];
                    snprintf(id, sizeof id, "mqtt.home.card.%d", f->id);
                    cui_id cid = cui_make_id(ui, id);
                    cui_rect rr = cui_get_rect(ui, cid);
                    cui_vec2 mp = cui_mouse_pos(ui);
                    bool hover = rr.w > 0 && mp.x >= rr.x && mp.x <= rr.x + rr.w &&
                                 mp.y >= rr.y && mp.y <= rr.y + rr.h;
                    bool clicked = hover && cui_mouse_clicked(ui, CUI_MOUSE_LEFT);
                    bool dbl = hover && cui_mouse_double_clicked(ui, CUI_MOUSE_LEFT);
                    bool selected = p->store.selected == i;

                    if (dbl) {
                        open_idx = i;
                    } else if (clicked) {
                        p->store.selected = i;
                        selected = true;
                    }

                    cui_box(ui, .id = id, .width = CUI_FILL, .height = CUI_FIT,
                            .pad_x = 14, .pad_y = 12, .radius = 10, .border = 1,
                            .bg = selected ? CUI_COLOR_SURFACE_RAISED : CUI_COLOR_SURFACE,
                            .border_color = selected ? CUI_COLOR_ACCENT : CUI_COLOR_BORDER) {
                        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 12,
                                .align = CUI_ALIGN_CENTER) {
                            cui_box(ui, .width = CUI_PX(42), .height = CUI_PX(42), .radius = 10,
                                    .bg = CUI_COLOR_ACCENT_SUBTLE,
                                    .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                                cui_icon(ui, CUI_ICON_SERVER, 20, CUI_COLOR_ACCENT);
                            }
                            cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 5) {
                                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6,
                                        .align = CUI_ALIGN_CENTER, .wrap = true) {
                                    char scheme[16];
                                    snprintf(scheme, sizeof scheme, "%s", mv_scheme_name(f->cfg.scheme));
                                    cui_badge(ui, scheme,
                                              .tone = mv_scheme_is_tls(f->cfg.scheme) ? CUI_TONE_SUCCESS : CUI_TONE_INFO,
                                              .size = CUI_SIZE_SM, .dot = true);
                                    cui_text(ui, f->cfg.address[0] ? f->cfg.address : "（未填写地址）",
                                             .font = CUI_FONT_MONO, .size = 13, .nowrap = true);
                                    char ver[32];
                                    snprintf(ver, sizeof ver, "MQTT %s", mv_version_name(f->cfg.mqtt_version));
                                    cui_badge(ui, ver, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                    if (mv_scheme_is_tls(f->cfg.scheme) && !f->cfg.ssl_verify)
                                        cui_badge(ui, "跳过证书校验", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                                }
                                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 12,
                                        .align = CUI_ALIGN_CENTER, .wrap = true) {
                                    char meta[320];
                                    if (f->cfg.client_id[0])
                                        snprintf(meta, sizeof meta, "Client ID: %s", f->cfg.client_id);
                                    else
                                        snprintf(meta, sizeof meta, "Client ID: 自动生成");
                                    cui_text(ui, meta, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                                             .nowrap = true);
                                    if (f->cfg.username[0]) {
                                        char u[180];
                                        snprintf(u, sizeof u, "用户: %s", f->cfg.username);
                                        cui_text(ui, u, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                                                 .nowrap = true);
                                    }
                                    if (f->saved_at[0]) {
                                        char t[96];
                                        snprintf(t, sizeof t, "保存于 %s", f->saved_at);
                                        cui_text(ui, t, .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                                    }
                                }
                            }
                            /* 收藏名称：条目右侧居右显示 */
                            if (f->name[0]) {
                                cui_box(ui, .width = CUI_PX(180), .height = CUI_FIT) {
                                    cui_text(ui, f->name, .width = CUI_FILL, .size = 12,
                                             .color = CUI_COLOR_TEXT_SECONDARY,
                                             .align = CUI_TEXT_RIGHT, .nowrap = true);
                                }
                            }
                            cui_icon(ui, CUI_ICON_CHEVRON_RIGHT, 16, CUI_COLOR_TEXT_MUTED);
                        }
                    }
                    if (hover) cui_tooltip(ui, "双击打开此会话");
                }
            }
        }
    }

    if (open_idx >= 0 && open_idx < p->store.fav_count) {
        mv_fav *f = &p->store.favs[open_idx];
        int ns = mv_page_new_session(p, &f->cfg, f->id);
        if (ns >= 0) {
            p->active_slot = ns;
        } else {
            cui_toast(ui, "最多同时打开 12 个 MQTT 会话", .tone = CUI_TONE_WARNING);
        }
        (void)open_reason;
    }
}
