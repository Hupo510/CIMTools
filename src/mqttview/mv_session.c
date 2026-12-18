/* ============================================================================
 *  mv_session.c —— MQTT 单个会话页：连接行 / 参数卡片 / 订阅 / 消息 / 发送
 * ----------------------------------------------------------------------------
 *  上半：常驻连接行（协议下拉、host[:port][/path]、连接/断开、收藏按钮）+
 *        mv_draw_params_card（cui_expandable_card 内的四个参数页签）；
 *        连接成功后自动收起参数卡片。
 *  下半：左侧订阅主题列表（添加订阅弹层、自绘主题标签：主题、QoS、右上角
 *        悬停红色圆叉取消订阅 / 未悬停显示消息计数、tooltip 显示完整主题）；
 *        右侧上为 cui_chat_message 消息列表（主题/QoS/时间/内容），下为发送窗口。
 *
 *  自动重连在界面线程实现：连接成功后意外断开（非用户点击断开）且开启
 *  “自动重连”时，经过“重连周期”用原配置重新 mqttx_connect，成功后重新
 *  订阅列表里已有的全部主题。
 * ==========================================================================*/
#include "mqttview_internal.h"

/* ------------------------------------------------------------------------ */
/* 小工具                                                                    */
/* ------------------------------------------------------------------------ */

static void mv_pid(const mv_session *s, const char *name, char *out, size_t cap) {
    snprintf(out, cap, "mqtt.s%llu.%s", (unsigned long long)s->id, name);
}

static bool mv_sub_find(const mv_session *s, const char *topic) {
    if (!s || !topic) return false;
    for (int i = 0; i < s->sub_count; i++) {
        if (strcmp(s->subs[i].topic, topic) == 0) return true;
    }
    return false;
}

static int mv_sub_index(const mv_session *s, const char *topic) {
    if (!s || !topic) return -1;
    for (int i = 0; i < s->sub_count; i++) {
        if (strcmp(s->subs[i].topic, topic) == 0) return i;
    }
    return -1;
}

static void mv_sub_remove_at(mv_session *s, int idx) {
    if (!s || idx < 0 || idx >= s->sub_count) return;
    for (int i = idx; i + 1 < s->sub_count; i++) s->subs[i] = s->subs[i + 1];
    s->sub_count--;
}

static bool mv_sub_add(mv_session *s, const char *topic, int qos) {
    if (!s || !topic || !topic[0]) return false;
    if (s->sub_count >= MV_MAX_SUBS) return false;
    if (mv_sub_find(s, topic)) return false;
    mv_sub *sub = &s->subs[s->sub_count++];
    memset(sub, 0, sizeof *sub);
    mv_str_copy(sub->topic, sizeof sub->topic, topic);
    sub->qos = qos < 0 || qos > 2 ? 0 : qos;
    sub->granted = -1;
    sub->count = 0;
    return true;
}

void mv_session_add_msg(mv_session *s, bool outgoing, const char *topic,
                        const void *data, size_t len, int qos, bool retained) {
    if (!s) return;
    if (s->msg_count >= MV_MAX_MSGS) {
        free(s->msgs[0].data);
        memmove(&s->msgs[0], &s->msgs[1], sizeof(s->msgs[0]) * (MV_MAX_MSGS - 1));
        s->msg_count = MV_MAX_MSGS - 1;
    }
    mv_msg *m = &s->msgs[s->msg_count];
    memset(m, 0, sizeof *m);
    m->outgoing = outgoing;
    m->retained = retained;
    m->qos = qos < 0 || qos > 2 ? 0 : qos;
    mv_str_copy(m->topic, sizeof m->topic, topic ? topic : "");
    if (len > MV_MSG_DATA_MAX) { len = MV_MSG_DATA_MAX; m->truncated = true; }
    if (len > 0 && data) {
        m->data = (char *)malloc(len + 1);
        if (!m->data) { m->len = 0; }
        else {
            memcpy(m->data, data, len);
            m->data[len] = 0;
            m->len = len;
            m->cap = len + 1;
        }
    }
    mv_fmt_time_now(m->time, sizeof m->time);
    mv_msg_build_preview(m);
    s->msg_count++;
    s->msg_scroll_bottom = true;
    s->msg_scroll_settle = false;
}

/* ------------------------------------------------------------------------ */
/* 连接 / 断开 / 自动重连                                                     */
/* ------------------------------------------------------------------------ */

static void mv_session_schedule_reconnect(mqtt_page *p, mv_session *s, const char *reason) {
    if (!s) return;
    s->reconnect_attempts++;
    if (s->cfg.auto_reconnect) {
        int period = s->cfg.reconnect_period_ms;
        if (period < 200) period = 4000;
        s->state = MV_ST_RECONNECTING;
        s->reconnect_at_ms = GetTickCount64() + (ULONGLONG)period;
        snprintf(s->err, sizeof s->err, "%s（%d ms 后自动重连）",
                 (reason && reason[0]) ? reason : "连接已断开", period);
    } else {
        s->state = MV_ST_DISCONNECTED;
        s->reconnect_at_ms = 0;
        snprintf(s->err, sizeof s->err, "%s", (reason && reason[0]) ? reason : "连接已断开");
        if (p && p->ui) {
            char msg[360];
            snprintf(msg, sizeof msg, "连接已断开：%s", s->err);
            cui_toast(p->ui, msg, .tone = CUI_TONE_WARNING);
        }
    }
}

/* 检查配置并构造 mqttx_opts（栈上临时；立即调用 mqttx_connect） */
typedef struct mv_conn_prep {
    mqttx_opts o;
    char host[MV_HOST_CAP];
    char path[MV_PATH_CAP];
    mqttx_prop props[MV_MAX_USER_PROPS];
} mv_conn_prep;

static bool mv_prep_opts(mv_session *s, mv_conn_prep *pr, char *err, size_t err_cap) {
    mv_cfg *c = &s->cfg;
    int port = 0;
    memset(pr, 0, sizeof *pr);
    if (err && err_cap) err[0] = 0;
    if (!mv_parse_address(c->address, c->scheme, pr->host, sizeof pr->host,
                          &port, pr->path, sizeof pr->path, err, err_cap)) {
        return false;
    }
    if (c->scheme != MV_SCHEME_MQTT && c->scheme != MV_SCHEME_MQTTS &&
        !mv_scheme_is_ws(c->scheme)) {
        if (err) snprintf(err, err_cap, "不支持的连接协议");
        return false;
    }
    if (mv_scheme_is_tls(c->scheme) && c->cert_type == MV_CERT_SELF) {
        if ((c->cert_file[0] && !c->key_file[0]) || (!c->cert_file[0] && c->key_file[0])) {
            if (err) snprintf(err, err_cap, "客户端证书与私钥必须成对填写（cert / key）");
            return false;
        }
    }
    if (!c->clean_start && !c->client_id[0]) {
        if (err) snprintf(err, err_cap, "Clean Start 关闭时必须填写 Client ID");
        return false;
    }

    mqttx_opts *o = &pr->o;
    o->host = pr->host;
    o->port = port;
    o->client_id = c->client_id[0] ? c->client_id : NULL;
    o->username = c->username[0] ? c->username : (c->password[0] ? "" : NULL);
    o->password = c->password[0] ? c->password : NULL;
    o->keepalive = c->keepalive;
    o->clean_start = c->clean_start ? 1 : 0;
    o->protocol = c->mqtt_version;
    o->timeout_ms = c->connect_timeout_s * 1000;
    o->tls = mv_scheme_is_tls(c->scheme) ? 1 : 0;
    o->ws = mv_scheme_is_ws(c->scheme) ? 1 : 0;
    o->ws_path = o->ws ? pr->path : NULL;
    o->verify = c->ssl_verify ? 1 : 0;
    o->insecure = 0;
    o->tls_version = NULL;
    o->alpn = (o->tls && c->alpn[0]) ? c->alpn : NULL;
    if (o->tls && c->cert_type == MV_CERT_SELF) {
        o->cafile = c->ca_file[0] ? c->ca_file : NULL;
        o->certfile = c->cert_file[0] ? c->cert_file : NULL;
        o->keyfile = c->key_file[0] ? c->key_file : NULL;
    }
    if (c->will_topic[0]) {
        o->will_topic = c->will_topic;
        o->will_payload = c->will_payload;
        o->will_payload_len = strlen(c->will_payload);
        o->will_qos = c->will_qos;
        o->will_retain = c->will_retain ? 1 : 0;
    }
    if (c->mqtt_version == 5) {
        o->session_expiry_set = 1;
        o->session_expiry_interval = c->session_expiry;
        o->receive_maximum = c->receive_max;
        o->maximum_packet_size = c->max_packet_size > 0 ? (uint32_t)c->max_packet_size : 0;
        o->topic_alias_maximum = c->topic_alias_max;
        o->request_response_information = c->request_response_info ? 1 : 0;
        o->request_problem_information = c->request_problem_info ? 1 : 0;
        int n = 0;
        for (int i = 0; i < c->user_prop_count && i < MV_MAX_USER_PROPS && n < MQTTX_MAX_USER_PROPS; i++) {
            const cui_kv_pair *kv = &c->user_props[i];
            if (!kv->enabled || !kv->key[0]) continue;
            pr->props[n].key = kv->key;
            pr->props[n].value = kv->value;
            n++;
        }
        if (n > 0) {
            o->user_props = pr->props;
            o->user_prop_count = n;
        }
    }
    return true;
}

static void mv_session_start_connect(mqtt_page *p, mv_session *s, bool from_reconnect) {
    if (!p || !s) return;
    s->reconnect_at_ms = 0;
    if (!from_reconnect) s->reconnect_attempts = 0;
    if (s->conn) {
        mqttx_disconnect(s->conn);
        mqttx_conn_destroy(s->conn);
        s->conn = NULL;
    }
    if (!p->client) {
        p->client = NULL;
        snprintf(s->err, sizeof s->err, "MQTT 客户端未初始化");
        s->state = MV_ST_DISCONNECTED;
        if (p->ui) cui_toast(p->ui, s->err, .tone = CUI_TONE_DANGER);
        return;
    }
    mv_conn_prep pr;
    char err[256];
    if (!mv_prep_opts(s, &pr, err, sizeof err)) {
        snprintf(s->err, sizeof s->err, "%s", err);
        s->state = MV_ST_DISCONNECTED;
        if (p->ui && !from_reconnect) cui_toast(p->ui, err, .tone = CUI_TONE_WARNING);
        return;
    }
    mqttx_conn *conn = mqttx_connect(p->client, &pr.o, mv_session_on_event, s);
    if (!conn) {
        snprintf(s->err, sizeof s->err, "提交 MQTT 连接失败（内存不足或客户端已关闭）");
        s->state = MV_ST_DISCONNECTED;
        if (p->ui) cui_toast(p->ui, s->err, .tone = CUI_TONE_DANGER);
        return;
    }
    s->conn = conn;
    s->state = MV_ST_CONNECTING;
    s->connect_started_ms = GetTickCount64();
    s->connected_at_ms = 0;
    s->err[0] = 0;
    for (int i = 0; i < s->sub_count; i++) s->subs[i].granted = -1;
}

void mv_session_disconnect(mqtt_page *p, mv_session *s, bool user_initiated) {
    (void)p; (void)user_initiated;
    if (!s) return;
    if (s->conn) {
        mqttx_disconnect(s->conn);
        mqttx_conn_destroy(s->conn);
        s->conn = NULL;
    }
    s->state = MV_ST_DISCONNECTED;
    s->err[0] = 0;
    s->reconnect_at_ms = 0;
    s->reconnect_attempts = 0;
    s->connected_at_ms = 0;
    for (int i = 0; i < s->sub_count; i++) s->subs[i].granted = -1;
}

void mv_session_destroy(mqtt_page *p, mv_session *s) {
    if (!s) return;
    if (s->conn) {
        mqttx_disconnect(s->conn);
        mqttx_conn_destroy(s->conn);
        s->conn = NULL;
    }
    for (int i = 0; i < s->msg_count; i++) {
        free(s->msgs[i].data);
        s->msgs[i].data = NULL;
    }
    s->msg_count = 0;
    s->state = MV_ST_DISCONNECTED;
    s->page = NULL;
    (void)p;
}

/* ------------------------------------------------------------------------ */
/* mqttx 事件（界面线程，由 mqttview_page_tick 的 pump 调用）                 */
/* ------------------------------------------------------------------------ */

void mv_session_on_event(void *user, mqttx_conn *conn, const mqttx_event *ev) {
    mv_session *s = (mv_session *)user;
    mqtt_page *p;
    if (!s || !ev) return;
    p = s->page;
    if (!p) return;

    switch (ev->type) {
        case MQTX_EV_CONNECTED:
            if (ev->status == 0) {
                s->state = MV_ST_CONNECTED;
                s->err[0] = 0;
                s->connected_at_ms = GetTickCount64();
                s->reconnect_at_ms = 0;
                s->reconnect_attempts = 0;
                s->ever_connected = true;
                s->params_open = false;          /* 连接成功后自动收起参数卡片 */
                {
                    bool was_new = (s->fav_id == 0 || mv_store_find_id(&p->store, s->fav_id) < 0);
                    int idx = mv_store_upsert(&p->store, &s->fav_id, &s->cfg);
                    if (idx >= 0) {
                        s->cfg_dirty = false;
                        mv_store_save(&p->store);
                        if (was_new && p->ui) {
                            char desc[260];
                            snprintf(desc, sizeof desc, "%s%s（MQTT %s）已保存到 mqtt_sessions.json",
                                     mv_scheme_name(s->cfg.scheme), s->cfg.address,
                                     mv_version_name(s->cfg.mqtt_version));
                            cui_toast(p->ui, "连接成功，已自动保存会话",
                                      .tone = CUI_TONE_SUCCESS, .description = desc);
                        }
                    }
                }
                /* 重新订阅已有主题（首次连接时可能为空） */
                if (s->conn) {
                    for (int i = 0; i < s->sub_count; i++) {
                        if (!mv_valid_topic(s->subs[i].topic)) continue;
                        if (mqttx_subscribe(s->conn, s->subs[i].topic, s->subs[i].qos))
                            s->subs[i].granted = -1;
                    }
                }
            } else {
                char msg[180];
                snprintf(msg, sizeof msg, "连接被拒绝：%s", ev->err[0] ? ev->err : "未知原因");
                snprintf(s->err, sizeof s->err, "%s", msg);
                s->state = MV_ST_DISCONNECTED;
                if (s->conn == conn) {
                    mqttx_conn_destroy(s->conn);
                    s->conn = NULL;
                } else if (conn) {
                    mqttx_conn_destroy(conn);
                }
                s->reconnect_at_ms = 0;
                if (p->ui) cui_toast(p->ui, msg, .tone = CUI_TONE_DANGER);
            }
            return;

        case MQTX_EV_DISCONNECTED: {
            if (s->conn == conn) {
                mqttx_conn_destroy(s->conn);
                s->conn = NULL;
            } else if (conn) {
                mqttx_conn_destroy(conn);
            }
            if (s->state == MV_ST_DISCONNECTING) {
                s->state = MV_ST_DISCONNECTED;
                s->err[0] = 0;
                return;
            }
            mv_session_schedule_reconnect(p, s, ev->err[0] ? ev->err : "连接已断开");
            if (p->ui && s->state == MV_ST_RECONNECTING)
                cui_request_wakeup(p->ui, 0.05f);
            return;
        }

        case MQTX_EV_MESSAGE: {
            const char *topic = ev->topic ? ev->topic : "";
            mv_session_add_msg(s, false, topic, ev->payload, ev->payload_len,
                               ev->qos, ev->retain != 0);
            for (int i = 0; i < s->sub_count; i++) {
                if (mv_topic_match(s->subs[i].topic, topic)) {
                    if (s->subs[i].count < 0xFFFFFFFFu) s->subs[i].count++;
                }
            }
            return;
        }

        case MQTX_EV_PUBLISHED:
            if (ev->status != 0 && p->ui) {
                char msg[300];
                snprintf(msg, sizeof msg, "发布失败：%s", ev->err[0] ? ev->err : "MQTT 发布失败");
                cui_toast(p->ui, msg, .tone = CUI_TONE_DANGER);
            }
            return;

        case MQTX_EV_SUBSCRIBED: {
            const char *topic = ev->topic ? ev->topic : "";
            int idx = mv_sub_index(s, topic);
            if (ev->status == 0) {
                if (idx >= 0) s->subs[idx].granted = ev->qos;
            } else {
                if (p->ui) {
                    char msg[340];
                    snprintf(msg, sizeof msg, "订阅失败：%s%s%s",
                             topic[0] ? topic : "主题", ev->err[0] ? " · " : "",
                             ev->err[0] ? ev->err : "");
                    cui_toast(p->ui, msg, .tone = CUI_TONE_WARNING);
                }
                if (idx >= 0) mv_sub_remove_at(s, idx);
            }
            return;
        }

        case MQTX_EV_UNSUBSCRIBED:
            if (ev->status != 0 && p->ui) {
                char msg[320];
                snprintf(msg, sizeof msg, "取消订阅失败：%s",
                         ev->err[0] ? ev->err : "未知原因");
                cui_toast(p->ui, msg, .tone = CUI_TONE_WARNING);
            }
            return;

        default:
            return;
    }
}

void mv_session_tick(cui_ctx *ui, mqtt_page *p, mv_session *s) {
    if (!p || !s || !s->used) return;
    if (s->state == MV_ST_RECONNECTING && s->reconnect_at_ms &&
        GetTickCount64() >= s->reconnect_at_ms) {
        mv_session_start_connect(p, s, true);
    }
    if (ui && s->state == MV_ST_RECONNECTING && s->reconnect_at_ms) {
        ULONGLONG now = GetTickCount64();
        float wait = s->reconnect_at_ms > now ? (float)(s->reconnect_at_ms - now) / 1000.0f : 0.02f;
        if (wait < 0.02f) wait = 0.02f;
        if (wait > 2.0f) wait = 2.0f;
        cui_request_wakeup(ui, wait);
    }
}

/* ------------------------------------------------------------------------ */
/* 订阅主题标签（自绘）                                                       */
/* ------------------------------------------------------------------------ */

typedef struct mv_tag_paint {
    char topic[MV_TOPIC_CAP];
    int qos;
    int count;
} mv_tag_paint;

static float mv_tag_ellipsize(cui_ctx *ui, cui_font font, float size, const char *src,
                              float max_w, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(out, src, n);
    out[n] = 0;
    if (max_w <= 0) { out[0] = 0; return 0; }
    cui_text_metrics m = cui_measure_text(ui, font, size, out, -1);
    if (m.width <= max_w) return m.width;
    /* 逐步缩短并补省略号 */
    while (n > 0) {
        n--;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
        size_t o = n < cap - 4 ? n : cap - 4;
        memcpy(out, src, o);
        out[o] = 0;
        strcat(out, "…");
        m = cui_measure_text(ui, font, size, out, -1);
        if (m.width <= max_w) return m.width;
    }
    snprintf(out, cap, "…");
    return cui_measure_text(ui, font, size, out, -1).width;
}

static void mv_paint_sub_tag(cui_ctx *ui, cui_rect r, void *user) {
    mv_tag_paint *d = (mv_tag_paint *)user;
    if (!ui || !d || r.w <= 1 || r.h <= 1) return;
    cui_vec2 mp = cui_mouse_pos(ui);
    float bx = r.x + r.w - 12.0f, by = r.y + 11.0f;
    float dx = mp.x - bx, dy = mp.y - by;
    bool on_badge = dx * dx + dy * dy <= 11.0f * 11.0f;
    bool on_tag = mp.x >= r.x && mp.x <= r.x + r.w && mp.y >= r.y && mp.y <= r.y + r.h;

    cui_color bg = on_tag ? cui_color_of(ui, CUI_COLOR_SURFACE_RAISED) : cui_color_of(ui, CUI_COLOR_SURFACE);
    cui_color border = on_tag ? cui_color_of(ui, CUI_COLOR_BORDER_STRONG) : cui_color_of(ui, CUI_COLOR_BORDER);
    cui_corners rad = CUI_CORNERS(10.0f);
    cui_draw_rect_border(ui, r, rad, bg, border, 1.0f);

    const float font_size = 12.5f;
    char qos_text[32];
    snprintf(qos_text, sizeof qos_text, "QoS %d", d->qos);
    cui_text_metrics qm = cui_measure_text(ui, CUI_FONT_BODY, font_size, qos_text, -1);
    float qos_x = r.x + r.w - 12.0f - qm.width;
    cui_text_metrics qtm = cui_measure_text(ui, CUI_FONT_BODY, font_size, qos_text, -1);
    float mid_y = r.y + (r.h - qtm.height) * 0.5f;

    /* 主题：左侧，避让 QoS 与右上角徽标 */
    char shown[200];
    float max_w = qos_x - 10.0f - (r.x + 12.0f);
    if (max_w < 20.0f) max_w = 20.0f;
    mv_tag_ellipsize(ui, CUI_FONT_MEDIUM, font_size, d->topic, max_w, shown, sizeof shown);
    cui_text_metrics tm = cui_measure_text(ui, CUI_FONT_MEDIUM, font_size, shown, -1);
    cui_draw_text(ui, CUI_FONT_MEDIUM, font_size,
                  (cui_vec2){ r.x + 12.0f, r.y + (r.h - tm.height) * 0.5f },
                  cui_color_of(ui, CUI_COLOR_FOREGROUND), shown, -1);

    /* QoS 值：右侧 */
    cui_draw_text(ui, CUI_FONT_BODY, font_size,
                  (cui_vec2){ qos_x, mid_y },
                  cui_color_of(ui, CUI_COLOR_TEXT_SECONDARY), qos_text, -1);

    /* 右上角圆形区域：悬停红底叉，否则显示消息数 */
    if (on_badge) {
        cui_draw_circle(ui, (cui_vec2){ bx, by }, 9.0f, cui_color_of(ui, CUI_COLOR_DANGER));
        cui_draw_icon(ui, CUI_ICON_X, (cui_rect){ bx - 5.5f, by - 5.5f, 11.0f, 11.0f }, 11.0f,
                      cui_color_of(ui, CUI_COLOR_ACCENT_FOREGROUND));
    } else {
        char num[16];
        if (d->count > 99) snprintf(num, sizeof num, "99+");
        else snprintf(num, sizeof num, "%d", d->count);
        cui_color cb = cui_alpha(cui_color_of(ui, CUI_COLOR_ACCENT), 0.20f);
        cui_draw_circle(ui, (cui_vec2){ bx, by }, 9.0f, cb);
        float fs = d->count > 99 ? 9.0f : 10.0f;
        cui_text_metrics nm = cui_measure_text(ui, CUI_FONT_MEDIUM, fs, num, -1);
        cui_draw_text(ui, CUI_FONT_MEDIUM, fs,
                      (cui_vec2){ bx - nm.width * 0.5f, by - nm.height * 0.5f },
                      cui_color_of(ui, CUI_COLOR_ACCENT), num, -1);
    }
}

/* ------------------------------------------------------------------------ */
/* 左侧订阅面板                                                              */
/* ------------------------------------------------------------------------ */

static void mv_draw_subs_panel(cui_ctx *ui, mqtt_page *p, mv_session *s) {
    char popid[96], input_id[112], select_id[112], btn_id[112];
    mv_pid(s, "addsub", popid, sizeof popid);
    snprintf(input_id, sizeof input_id, "%s.topic", popid);
    snprintf(select_id, sizeof select_id, "%s.qos", popid);
    snprintf(btn_id, sizeof btn_id, "%s.ok", popid);

    bool connected = (s->state == MV_ST_CONNECTED && s->conn != NULL);
    int remove_idx = -1;

    cui_box(ui, .width = CUI_PX(286), .height = CUI_FILL, .bg = CUI_COLOR_SURFACE,
            .border = 1, .border_color = CUI_COLOR_BORDER, .radius = 12,
            .pad = 12, .gap = 8) {
        bool toggle = false;
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_BETWEEN) {
            cui_row(ui, .width = CUI_FIT, .height = CUI_FIT, .gap = 6, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_FILTER, 15, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "订阅主题", .font = CUI_FONT_MEDIUM, .size = 13);
                char cnt[24];
                snprintf(cnt, sizeof cnt, "%d", s->sub_count);
                cui_badge(ui, cnt, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            }
            if (cui_button(ui, "添加订阅", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_PRIMARY,
                           .icon = CUI_ICON_PLUS)) {
                toggle = true;
            }
        }
        if (toggle) cui_popover_toggle(ui, popid);

        {
            bool do_close = false, do_sub = false;
            cui_popover(ui, popid, .placement = CUI_PLACE_BOTTOM_START, .width = 320, .pad = 12) {
                cui_text(ui, "添加订阅", .font = CUI_FONT_MEDIUM, .size = 13);
                cui_input(ui, input_id, s->new_sub_topic, sizeof s->new_sub_topic,
                          .label = "主题过滤器", .placeholder = "如 devices/+/temp 或 alert/#",
                          .width = CUI_FILL, .autofocus = true);
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_END) {
                    static const char *const qos_items[3] = { "QoS 0", "QoS 1", "QoS 2" };
                    int qv = s->new_sub_qos;
                    if (qv < 0 || qv > 2) qv = 0;
                    if (cui_select(ui, select_id, qos_items, 3, &qv, .label = "QoS",
                                   .width = CUI_PX(120))) {
                        s->new_sub_qos = qv;
                    }
                    cui_box(ui, .width = CUI_GROW(1), .height = CUI_FIT) {
                        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                                .justify = CUI_JUSTIFY_END, .align = CUI_ALIGN_CENTER) {
                            if (cui_button(ui, "取消", .size = CUI_SIZE_SM,
                                           .variant = CUI_BUTTON_GHOST)) {
                                do_close = true;
                            }
                            if (cui_button(ui, "订阅", .size = CUI_SIZE_SM,
                                           .variant = CUI_BUTTON_PRIMARY, .icon = CUI_ICON_PLUS)) {
                                do_sub = true;
                            }
                        }
                    }
                }
                (void)btn_id;
                cui_text(ui, "未连接时也可先添加，连接成功后自动订阅；已连接时立即发送 SUBSCRIBE。",
                         .size = 11, .color = CUI_COLOR_TEXT_MUTED);
            }
            if (do_close) cui_popover_close(ui, popid);
            if (do_sub) {
                const char *topic = s->new_sub_topic;
                while (*topic == ' ' || *topic == '\t') topic++;
                size_t tl = strlen(topic);
                while (tl > 0 && (topic[tl - 1] == ' ' || topic[tl - 1] == '\t')) tl--;
                char clean[MV_TOPIC_CAP];
                if (tl >= sizeof clean) tl = sizeof clean - 1;
                memcpy(clean, topic, tl);
                clean[tl] = 0;
                if (!clean[0]) {
                    if (p->ui) cui_toast(ui, "请输入订阅主题", .tone = CUI_TONE_WARNING);
                } else if (mv_sub_find(s, clean)) {
                    if (p->ui) cui_toast(ui, "该主题已在订阅列表中", .tone = CUI_TONE_WARNING);
                } else if (s->sub_count >= MV_MAX_SUBS) {
                    if (p->ui) cui_toast(ui, "订阅主题过多（最多 64 个）", .tone = CUI_TONE_WARNING);
                } else {
                    bool ok = true;
                    if (connected) ok = mqttx_subscribe(s->conn, clean, s->new_sub_qos);
                    if (!ok) {
                        if (p->ui) cui_toast(ui, "提交订阅失败（连接已关闭或内存不足）",
                                             .tone = CUI_TONE_DANGER);
                    } else {
                        mv_sub_add(s, clean, s->new_sub_qos);
                        if (!s->send_topic[0] && !strchr(clean, '+') && !strchr(clean, '#'))
                            mv_str_copy(s->send_topic, sizeof s->send_topic, clean);
                        s->new_sub_topic[0] = 0;
                        cui_popover_close(ui, popid);
                    }
                }
            }
        }

        if (s->sub_count == 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER,
                       .align = CUI_ALIGN_CENTER, .gap = 6, .pad_y = 20) {
                cui_icon(ui, CUI_ICON_FILTER, 26, CUI_COLOR_TEXT_MUTED);
                cui_text(ui, "还没有订阅主题", .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "点击上方「添加订阅」订阅设备主题", .size = 12,
                         .color = CUI_COLOR_TEXT_MUTED);
            }
        } else {
            char sid[64];
            mv_pid(s, "subscroll", sid, sizeof sid);
            cui_scroll(ui, .id = sid, .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
                for (int i = 0; i < s->sub_count; i++) {
                    mv_sub *sub = &s->subs[i];
                    char tid[80];
                    snprintf(tid, sizeof tid, "mqtt.s%llu.sub.%d", (unsigned long long)s->id, i);
                    mv_tag_paint tp;
                    memset(&tp, 0, sizeof tp);
                    mv_str_copy(tp.topic, sizeof tp.topic, sub->topic);
                    tp.qos = sub->granted >= 0 ? sub->granted : sub->qos;
                    tp.count = (int)(sub->count > 999999 ? 999999 : sub->count);
                    cui_canvas_result cr = cui_canvas(ui, tid, CUI_FILL, CUI_PX(50),
                                                      mv_paint_sub_tag, &tp, sizeof tp);
                    {
                        char tipid[96];
                        snprintf(tipid, sizeof tipid, "mqtt.s%llu.subtip.%d",
                                 (unsigned long long)s->id, i);
                        cui_hover_card(ui, tipid, .placement = CUI_PLACE_TOP, .width = 420,
                                       .delay = 0.25f) {
                            cui_text(ui, "完整主题", .size = 11, .color = CUI_COLOR_TEXT_SECONDARY);
                            cui_text(ui, sub->topic, .font = CUI_FONT_MONO, .size = 12,
                                     .color = CUI_COLOR_FOREGROUND);
                        }
                    }
                    if (cr.clicked) {
                        float bx = 12.0f, by = 11.0f;
                        float dx = cr.mouse.x - (cr.rect.w - bx);
                        float dy = cr.mouse.y - by;
                        if (dx * dx + dy * dy <= 11.0f * 11.0f) remove_idx = i;
                    }
                }
            }
        }
    }

    if (remove_idx >= 0 && remove_idx < s->sub_count) {
        char topic[MV_TOPIC_CAP];
        mv_str_copy(topic, sizeof topic, s->subs[remove_idx].topic);
        if (s->state == MV_ST_CONNECTED && s->conn)
            (void)mqttx_unsubscribe(s->conn, topic);
        mv_sub_remove_at(s, remove_idx);
    }
}

/* ------------------------------------------------------------------------ */
/* 右侧消息列表 + 发送窗口                                                    */
/* ------------------------------------------------------------------------ */

static void mv_do_send(cui_ctx *ui, mv_session *s) {
    if (!s) return;
    if (s->state != MV_ST_CONNECTED || !s->conn) {
        if (ui) cui_toast(ui, "请先连接 MQTT Broker", .tone = CUI_TONE_WARNING);
        return;
    }
    if (!mv_valid_topic(s->send_topic) || !s->send_topic[0]) {
        if (ui) cui_toast(ui, "请输入发布主题", .tone = CUI_TONE_WARNING);
        return;
    }
    size_t len = strlen(s->send_payload);
    if (!mqttx_publish(s->conn, s->send_topic, s->send_payload, len,
                       s->send_qos, s->send_retain)) {
        if (ui) cui_toast(ui, "发送失败：连接已关闭或内存不足", .tone = CUI_TONE_DANGER);
        return;
    }
    mv_session_add_msg(s, true, s->send_topic, s->send_payload, len,
                       s->send_qos, s->send_retain);
}

static void mv_draw_msgs_panel(cui_ctx *ui, mqtt_page *p, mv_session *s) {
    char scroll_id[96], topic_id[96], qos_id[96], payload_id[96], status_id[96];
    mv_pid(s, "msgscroll", scroll_id, sizeof scroll_id);
    mv_pid(s, "send.topic", topic_id, sizeof topic_id);
    mv_pid(s, "send.qos", qos_id, sizeof qos_id);
    mv_pid(s, "send.payload", payload_id, sizeof payload_id);
    mv_pid(s, "status", status_id, sizeof status_id);
    bool connected = (s->state == MV_ST_CONNECTED && s->conn != NULL);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 8) {
        /* 状态行 */
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_badge(ui, mv_state_text(s->state),
                      .tone = mv_state_tone(s->state), .size = CUI_SIZE_SM, .dot = true);
            if (s->err[0]) {
                cui_text(ui, s->err, .size = 12,
                         .color = s->state == MV_ST_RECONNECTING ? CUI_COLOR_WARNING : CUI_COLOR_DANGER,
                         .nowrap = true, .width = CUI_GROW(1));
            } else {
                char meta[128];
                if (s->state == MV_ST_CONNECTED)
                    snprintf(meta, sizeof meta, "%s%s · %s", mv_scheme_name(s->cfg.scheme),
                             s->cfg.address, mv_version_name(s->cfg.mqtt_version));
                else
                    snprintf(meta, sizeof meta, "消息 %d 条 · 订阅 %d 个", s->msg_count, s->sub_count);
                cui_text(ui, meta, .size = 12, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_GROW(1));
            }
        }
        (void)status_id;

        /* 消息滚动区（cui_chat_message 气泡） */
        {
            bool settle2 = false;
            if (s->msg_scroll_bottom) cui_scroll_to(ui, scroll_id, 1e9f);
            cui_scroll(ui, .id = scroll_id, .width = CUI_FILL, .height = CUI_FILL, .gap = 2) {
                if (s->msg_count == 0) {
                    cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .justify = CUI_JUSTIFY_CENTER,
                               .align = CUI_ALIGN_CENTER, .gap = 4, .pad_y = 16) {
                        cui_icon(ui, CUI_ICON_MESSAGE_SQUARE, 24, CUI_COLOR_TEXT_MUTED);
                        cui_text(ui, connected ? "已连接，等待消息…" : "暂无消息",
                                 .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
                        if (connected)
                            cui_text(ui, "在左侧订阅主题后接收消息；在下方填写主题与内容即可发布。",
                                     .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                        else
                            cui_text(ui, "点击上方「连接」连接 Broker；采集到的消息会显示在这里。",
                                     .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                    }
                } else {
                    for (int i = 0; i < s->msg_count; i++) {
                        mv_msg *m = &s->msgs[i];
                        char tline[320];
                        mv_fmt_topic_line(tline, sizeof tline, m->topic, 60);
                        const char *txt = m->preview[0] ? m->preview : "（空消息）";
                        if (m->outgoing) {
                            char status[420];
                            snprintf(status, sizeof status, "%s · QoS %d%s",
                                     tline, m->qos, m->retained ? " · retained" : "");
                            cui_chat_message(ui, txt, .mine = true,
                                             .status = status, .time = m->time,
                                             .last_in_group = true);
                        } else {
                            char tm[160];
                            snprintf(tm, sizeof tm, "QoS %d%s · %s",
                                     m->qos, m->retained ? " · retained" : "", m->time);
                            cui_chat_message(ui, txt, .author = tline, .time = tm,
                                             .last_in_group = true, .no_avatar = true);
                        }
                    }
                }
                if (s->state == MV_ST_CONNECTING)
                    cui_chat_divider(ui, "正在连接 Broker…");
                else if (s->state == MV_ST_RECONNECTING) {
                    char lab[260];
                    snprintf(lab, sizeof lab, "连接断开，等待自动重连…%s",
                             s->reconnect_attempts > 0 ? "（将重新订阅已有主题）" : "");
                    cui_chat_divider(ui, lab);
                } else if (s->state == MV_ST_DISCONNECTED && s->err[0] && s->msg_count > 0) {
                    char lab[340];
                    snprintf(lab, sizeof lab, "连接已断开：%s", s->err);
                    cui_chat_divider(ui, lab);
                }
            }
            settle2 = s->msg_scroll_bottom;
            if (settle2) {
                if (s->msg_scroll_settle) {
                    s->msg_scroll_bottom = false;
                    s->msg_scroll_settle = false;
                } else {
                    s->msg_scroll_settle = true;
                    if (ui) cui_request_wakeup(ui, 0.02f);
                }
            }
        }

        /* 发送窗口 */
        bool can_send = connected && s->send_topic[0];
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .bg = CUI_COLOR_SURFACE,
                .border = 1, .border_color = CUI_COLOR_BORDER, .radius = 10,
                .pad_x = 12, .pad_y = 8, .gap = 6) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                    .align = CUI_ALIGN_CENTER) {
                cui_text(ui, "发布", .font = CUI_FONT_MEDIUM, .size = 13);
                cui_input(ui, topic_id, s->send_topic, sizeof s->send_topic,
                          .placeholder = "发布主题，如 demo/echo", .width = CUI_GROW(1),
                          .quiet = false);
                static const char *const qos_items[3] = { "QoS 0", "QoS 1", "QoS 2" };
                int qv = s->send_qos;
                if (qv < 0 || qv > 2) qv = 0;
                if (cui_select(ui, qos_id, qos_items, 3, &qv, .width = CUI_PX(88))) {
                    s->send_qos = qv;
                }
                cui_checkbox(ui, "Retain", &s->send_retain, .gap = 4);
                if (cui_button(ui, "发送", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_PRIMARY,
                               .icon = CUI_ICON_SEND, .disabled = !can_send)) {
                    mv_do_send(ui, s);
                }
            }
            int pres = cui_textarea(ui, payload_id, s->send_payload, sizeof s->send_payload,
                                    .placeholder = "消息内容（UTF-8 文本，支持多行）",
                                    .height = 64.0f, .min_height = 48.0f, .width = CUI_FILL,
                                    .font = CUI_FONT_MONO);
            if ((pres & CUI_SUBMITTED) && can_send) mv_do_send(ui, s);
        }
    }
    (void)p;
}

/* ------------------------------------------------------------------------ */
/* 会话页                                                                    */
/* ------------------------------------------------------------------------ */

void mv_draw_session(cui_ctx *ui, mqtt_page *p, int slot) {
    if (!ui || !p || slot < 0 || slot >= MV_MAX_TABS || !p->slots[slot].used) return;
    mv_session *s = &p->slots[slot];
    mv_cfg *c = &s->cfg;
    bool active = mv_session_is_active(s);
    cui_vec2 vp = cui_viewport_size(ui);

    char scheme_id[96], addr_id[96], star_id[96];
    mv_pid(s, "scheme", scheme_id, sizeof scheme_id);
    mv_pid(s, "addr", addr_id, sizeof addr_id);
    mv_pid(s, "star", star_id, sizeof star_id);
    (void)star_id;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6,
                   .pad_left = 12, .pad_right = 12, .pad_top = 10, .pad_bottom = 8) {
            /* 常驻连接行：请求方式 / 服务器地址 / 连接按钮 (+收藏) */
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .bg = CUI_COLOR_SURFACE,
                    .border = 1, .border_color = CUI_COLOR_BORDER, .radius = 12,
                    .pad_x = 10, .pad_y = 8) {
                cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                        .align = CUI_ALIGN_CENTER) {
                    static const char *const schemes[MV_SCHEME_COUNT] = {
                        "mqtt://", "mqtts://", "ws://", "wss://"
                    };
                    int sch = c->scheme;
                    if (sch < 0 || sch >= MV_SCHEME_COUNT) sch = MV_SCHEME_MQTT;
                    if (cui_select(ui, scheme_id, schemes, MV_SCHEME_COUNT, &sch,
                                   .disabled = active, .width = CUI_PX(118))) {
                        c->scheme = sch;
                        s->cfg_dirty = true;
                    }
                    if (cui_input(ui, addr_id, c->address, sizeof c->address,
                                  .placeholder = "host[:port][/path]，如 broker.emqx.io:1883 或 host:8083/mqtt",
                                  .disabled = active, .width = CUI_GROW(1))) {
                        s->cfg_dirty = true;
                    }
                    if (s->state == MV_ST_DISCONNECTED) {
                        if (cui_button(ui, "连接", .variant = CUI_BUTTON_PRIMARY,
                                       .icon = CUI_ICON_LINK)) {
                            mv_session_start_connect(p, s, false);
                        }
                    } else if (s->state == MV_ST_CONNECTED) {
                        if (cui_button(ui, "断开", .variant = CUI_BUTTON_OUTLINE,
                                       .icon = CUI_ICON_X)) {
                            mv_session_disconnect(p, s, true);
                        }
                    } else if (s->state == MV_ST_CONNECTING) {
                        if (cui_button(ui, "取消连接", .variant = CUI_BUTTON_OUTLINE,
                                       .icon = CUI_ICON_X)) {
                            mv_session_disconnect(p, s, true);
                        }
                    } else if (s->state == MV_ST_RECONNECTING) {
                        if (cui_button(ui, "停止重连", .variant = CUI_BUTTON_OUTLINE,
                                       .icon = CUI_ICON_X)) {
                            mv_session_disconnect(p, s, true);
                        }
                    } else {
                        cui_button(ui, "断开中…", .variant = CUI_BUTTON_OUTLINE, .disabled = true);
                    }
                    if (cui_icon_button(ui, CUI_ICON_BOOKMARK,
                                        .tooltip = s->fav_id > 0
                                                       ? (s->cfg_dirty ? "更新收藏会话" : "已收藏（点击更新）")
                                                       : "收藏当前会话",
                                        .selected = s->fav_id > 0,
                                        .variant = CUI_BUTTON_OUTLINE)) {
                        if (!c->address[0]) {
                            cui_toast(ui, "请先填写服务器地址再收藏", .tone = CUI_TONE_WARNING);
                        } else {
                            int old = s->fav_id;
                            int idx = mv_store_upsert(&p->store, &s->fav_id, c);
                            if (idx >= 0) {
                                s->cfg_dirty = false;
                                mv_store_save(&p->store);
                                cui_toast(ui, old > 0 ? "已更新收藏会话" : "已收藏当前会话",
                                          .tone = CUI_TONE_SUCCESS,
                                          .description = s->fav_id > 0 && p->store.fav_count > 0
                                                             ? p->store.favs[idx].name : NULL);
                            } else {
                                s->fav_id = old;
                                cui_toast(ui, "收藏失败：最多保存 64 个会话",
                                          .tone = CUI_TONE_DANGER);
                            }
                        }
                    }
                }
            }
            /* 可展开/收起的 MQTT 参数卡片（四个页签，最大半窗高度，内部滚动） */
            mv_draw_params_card(ui, p, s, vp.y);
        }

        /* 下半：左订阅列表 + 右消息/发送 */
        cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                .pad_left = 12, .pad_right = 12, .pad_bottom = 12) {
            mv_draw_subs_panel(ui, p, s);
            mv_draw_msgs_panel(ui, p, s);
        }
    }
}
