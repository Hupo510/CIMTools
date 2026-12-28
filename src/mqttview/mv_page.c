/* ============================================================================
 *  mv_page.c —— MQTT 工作台外壳：生命周期、文档标签条、每帧调度
 * ----------------------------------------------------------------------------
 *  与 HTTP 调试页同一套 cui_doc_tabs 外壳：首页固定不可关闭，后面最多 12 个
 *  会话页；标签可拖动、关闭，关闭时销毁该页的 mqttx 会话（后台作业立即丢弃）。
 *  每帧 tick 负责泵出 mqttx 事件、处理自动重连计时并给在途连接预约重绘。
 * ==========================================================================*/
#include "mqttview_internal.h"

static void mv_client_wake(void *user) {
    mqtt_page *p = (mqtt_page *)user;
    if (p && p->wake) p->wake(p->wake_user);
}

void mqttview_page_set_waker(mqtt_page *p, void (*wake)(void *user), void *user) {
    if (!p) return;
    p->wake = wake;
    p->wake_user = user;
}

mqtt_page *mqttview_page_create(cui_ctx *ui) {
    mqtt_page *p = (mqtt_page *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->ui = ui;
    p->active_slot = -1;
    p->next_sess_id = 1;
    mv_store_load(&p->store);

    mqttx_host host;
    memset(&host, 0, sizeof host);
    host.user = p;
    host.wake = mv_client_wake;
    p->client = mqttx_client_new(&host);
    return p;
}

void mqttview_page_set_light(mqtt_page *p, bool light) {
    if (p) p->light = light;
}

void mqttview_page_tick(cui_ctx *ui, mqtt_page *p) {
    if (!p) return;
    if (p->client) mqttx_client_pump(p->client);
    for (int i = 0; i < MV_MAX_TABS; i++) {
        if (p->slots[i].used) mv_session_tick(ui, p, &p->slots[i]);
    }
}

/* ------------------------------------------------------------------------ */
/* 会话槽位与标签顺序                                                        */
/* ------------------------------------------------------------------------ */

void mv_tab_sync(mqtt_page *p) {
    if (!p) return;
    int n = 0;
    bool home = false;
    for (int i = 0; i < p->tab_count; i++) {
        int s = p->tab_order[i];
        if (s == -1) {
            if (home) continue;
            home = true;
            p->tab_order[n++] = -1;
        } else if (s >= 0 && s < MV_MAX_TABS && p->slots[s].used) {
            p->tab_order[n++] = s;
        }
    }
    if (!home) {
        for (int i = n; i > 0; i--) p->tab_order[i] = p->tab_order[i - 1];
        p->tab_order[0] = -1;
        n++;
    }
    for (int s = 0; s < MV_MAX_TABS; s++) {
        if (!p->slots[s].used) continue;
        bool have = false;
        for (int i = 0; i < n; i++) if (p->tab_order[i] == s) { have = true; break; }
        if (!have && n < MV_MAX_TABS + 1) p->tab_order[n++] = s;
    }
    p->tab_count = n;
    if (p->active_slot < -1) p->active_slot = -1;
    if (p->active_slot >= 0 &&
        (p->active_slot >= MV_MAX_TABS || !p->slots[p->active_slot].used))
        p->active_slot = -1;
}

int mv_tab_index(const mqtt_page *p, int slot) {
    if (!p) return -1;
    for (int i = 0; i < p->tab_count; i++) if (p->tab_order[i] == slot) return i;
    return -1;
}

void mv_tab_move(mqtt_page *p, int from, int to) {
    if (!p || from < 0 || to < 0 || from >= p->tab_count || to >= p->tab_count || from == to) return;
    int tmp = p->tab_order[from];
    if (from < to) {
        for (int i = from; i < to; i++) p->tab_order[i] = p->tab_order[i + 1];
    } else {
        for (int i = from; i > to; i--) p->tab_order[i] = p->tab_order[i - 1];
    }
    p->tab_order[to] = tmp;
}

void mv_session_clear(mv_session *s) {
    if (!s) return;
    for (int i = 0; i < s->msg_count; i++) {
        free(s->msgs[i].data);
        s->msgs[i].data = NULL;
    }
    s->msg_count = 0;
}

int mv_page_new_session(mqtt_page *p, const mv_cfg *src, int fav_id) {
    if (!p) return -1;
    int slot = -1;
    for (int i = 0; i < MV_MAX_TABS; i++) {
        if (!p->slots[i].used) { slot = i; break; }
    }
    if (slot < 0) return -1;
    mv_session *s = &p->slots[slot];
    memset(s, 0, sizeof *s);
    s->used = true;
    s->page = p;
    s->id = p->next_sess_id++;
    if (src) s->cfg = *src;
    else mv_cfg_init(&s->cfg);
    mv_cfg_apply_defaults(&s->cfg);
    s->fav_id = fav_id;
    s->params_open = true;
    s->param_tab = MV_PTAB_BASIC;
    s->state = MV_ST_DISCONNECTED;
    s->new_sub_qos = 0;
    s->send_qos = 0;
    s->send_format = MV_FMT_PLAINTEXT;
    s->send_hist_idx = -1;
    /* Meta 用户属性默认给一组空 KV：打开悬浮窗就能直接填，而不是一片空白 */
    s->send_prop_count = 1;
    s->send_props[0].enabled = true;
    s->msg_scroll_bottom = true;
    /* 发送窗口主题默认沿用第一个订阅或空 */
    mv_tab_sync(p);
    return slot;
}

void mv_page_close_slot(mqtt_page *p, int slot) {
    if (!p || slot < 0 || slot >= MV_MAX_TABS || !p->slots[slot].used) return;
    mv_session *s = &p->slots[slot];
    mv_session_destroy(p, s);
    s->used = false;
    mv_tab_sync(p);
    if (p->active_slot == slot) p->active_slot = -1;
}

void mqttview_page_destroy(mqtt_page *p) {
    if (!p) return;
    for (int i = 0; i < MV_MAX_TABS; i++) {
        if (p->slots[i].used) {
            mv_session_destroy(p, &p->slots[i]);
            p->slots[i].used = false;
        }
    }
    if (p->client) {
        mqttx_client_free(p->client);
        p->client = NULL;
    }
    free(p);
}

/* ------------------------------------------------------------------------ */
/* 标签条                                                                    */
/* ------------------------------------------------------------------------ */

/* 标签标题：已收藏且命名过的会话显示收藏名称，否则用「协议+地址」。
 * 名称里的 '#' 换成空格，避免破坏 doc_tabs 的 "##s<id>" 键分隔。 */
static void mv_tab_label(const mqtt_page *p, const mv_session *s, char *out, size_t cap) {
    if (!s || !out || cap == 0) return;
    int fi = p ? mv_store_find_id(&p->store, s->fav_id) : -1;
    if (fi >= 0 && p->store.favs[fi].name[0]) {
        snprintf(out, cap, "%s", p->store.favs[fi].name);
        for (char *c = out; *c; c++) {
            if (*c == '#' || *c == '\r' || *c == '\n' || *c == '\t') *c = ' ';
        }
    } else if (s->cfg.address[0]) {
        snprintf(out, cap, "%s%s", mv_scheme_name(s->cfg.scheme), s->cfg.address);
    } else {
        snprintf(out, cap, "新会话");
    }
    /* 标签过长时截断，保持可读 */
    size_t n = strlen(out);
    if (n > 34) {
        size_t cut = 34;
        while (cut > 0 && ((unsigned char)out[cut] & 0xC0) == 0x80) cut--;
        out[cut] = 0;
        strncat(out, "…", cap - strlen(out) - 1);
    }
}

void mqttview_page_draw_tabs(cui_ctx *ui, mqtt_page *p) {
    mv_tab_sync(p);
    if (p->tab_count <= 0) {
        p->tab_order[0] = -1;
        p->tab_count = 1;
    }
    cui_doc_tab tabs[MV_MAX_TABS + 1];
    char titles[MV_MAX_TABS + 1][160];
    char tips[MV_MAX_TABS + 1][560];
    memset(tabs, 0, sizeof tabs);
    int n = 0;
    for (int i = 0; i < p->tab_count; i++) {
        int s = p->tab_order[i];
        if (s < 0) {
            tabs[n].title = "首页##mqtt.home";
            tabs[n].icon = CUI_CODICON_HOME;
            tabs[n].tooltip = "收藏的 MQTT 会话";
            tabs[n].no_close = false;   /* 首页也显示 x（关闭请求被 s<0 守卫忽略，首页常驻） */
        } else if (s < MV_MAX_TABS && p->slots[s].used) {
            mv_session *sess = &p->slots[s];
            mv_tab_label(p, sess, titles[n], sizeof titles[n]);
            size_t l = strlen(titles[n]);
            snprintf(titles[n] + l, sizeof titles[n] - l, "##s%llu", (unsigned long long)sess->id);
            snprintf(tips[n], sizeof tips[n], "%s%s（%s · MQTT %s）",
                     mv_scheme_name(sess->cfg.scheme), sess->cfg.address,
                     mv_scheme_is_tls(sess->cfg.scheme) ? "TLS" : "明文",
                     mv_version_name(sess->cfg.mqtt_version));
            tabs[n].title = titles[n];
            tabs[n].icon = CUI_ICON_SERVER;
            tabs[n].tooltip = tips[n];
        } else {
            tabs[n].title = "新会话";
            tabs[n].icon = CUI_ICON_SERVER;
        }
        n++;
    }

    int sel = mv_tab_index(p, p->active_slot >= 0 ? p->active_slot : -1);
    if (sel < 0) sel = 0;
    cui_doc_tabs_result r = cui_doc_tabs(ui, "mqtt/tabs", tabs, n, &sel,
                                        .shortcuts = true, .new_tab = true);

    if (r.move_from >= 0 && r.move_to >= 0) mv_tab_move(p, r.move_from, r.move_to);
    if (r.new_tab) {
        int ns = mv_page_new_session(p, NULL, 0);
        if (ns >= 0) {
            mv_tab_sync(p);
            sel = mv_tab_index(p, ns);
        } else {
            cui_toast(ui, "最多同时打开 12 个 MQTT 会话", .tone = CUI_TONE_WARNING);
        }
    }
    if (r.close >= 0 && r.close < n) {
        int s = (r.close < p->tab_count) ? p->tab_order[r.close] : -1;
        if (s >= 0) {
            mv_page_close_slot(p, s);
            mv_tab_sync(p);
            if (sel > r.close) sel--;
            else if (sel == r.close) sel = r.close < p->tab_count ? r.close : p->tab_count - 1;
        }
    }
    mv_tab_sync(p);
    if (sel < 0) sel = 0;
    if (sel >= p->tab_count) sel = p->tab_count - 1;
    p->active_slot = (sel >= 0 && sel < p->tab_count) ? p->tab_order[sel] : -1;
}

void mqttview_page_draw(cui_ctx *ui, mqtt_page *p) {
    if (!ui || !p) return;
    mv_tab_sync(p);
    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0,
               .bg = CUI_COLOR_SURFACE_MUTED) {
        /* 标签条已并入主标题栏（mqttview_page_draw_tabs 由 main 调用） */
        cui_box(ui, .width = CUI_FILL, .height = CUI_FILL, .clip = true,
                .bg = CUI_COLOR_SURFACE) {
            if (p->active_slot < 0 || p->active_slot >= MV_MAX_TABS ||
                !p->slots[p->active_slot].used)
                mv_draw_home(ui, p);
            else
                mv_draw_session(ui, p, p->active_slot);
        }
    }
}
