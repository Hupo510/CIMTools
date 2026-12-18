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
#include "cui_select_input.h"

static void mv_send_hist_free(mv_session *s);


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

/* 接收显示：把解码结果写入预览缓冲（UTF-8 安全截断并补省略号） */
static void mv_preview_set_trunc(mv_msg *m, const char *text) {
    if (!m) return;
    size_t cap = sizeof m->preview;
    size_t n = strlen(text);
    if (n + 1 <= cap) {
        memcpy(m->preview, text, n + 1);
        return;
    }
    size_t cut = cap - 4;
    while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80) cut--;
    memcpy(m->preview, text, cut);
    memcpy(m->preview + cut, "…", 4);
}

/* 按当前接收显示格式重算一条接收消息的预览；失败时回退通用预览（JSON 非法回退
 * 原文，CBOR/MsgPack 等加错误前缀）。 */
static void mv_msg_apply_recv_fmt(mv_msg *m, int fmt) {
    if (!m) return;
    if (fmt <= MV_FMT_PLAINTEXT || fmt >= MV_FMT_COUNT) {
        mv_msg_build_preview(m);
        return;
    }
    char err[160];
    err[0] = 0;
    char *s = mv_payload_decode_display(fmt, (const unsigned char *)(m->data ? m->data : ""),
                                        m->len, err, sizeof err);
    if (s) {
        mv_preview_set_trunc(m, s);
        free(s);
        return;
    }
    mv_msg_build_preview(m);
    if (fmt == MV_FMT_JSON) return;     /* 与 MQTTX 一致：非法 JSON 回退原文显示 */
    char fallback[MV_PREVIEW_CAP];
    snprintf(fallback, sizeof fallback, "%s · %s", err[0] ? err : "解码失败", m->preview);
    mv_preview_set_trunc(m, fallback);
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
    if (!outgoing && s->recv_format > MV_FMT_PLAINTEXT)
        mv_msg_apply_recv_fmt(m, s->recv_format);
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
    mv_send_hist_free(s);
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
                    int idx = mv_store_upsert(&p->store, &s->fav_id, &s->cfg, NULL);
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

/* 把刚发送成功的负载文本追加到本会话历史（最多 20 条，丢弃最旧） */
static void mv_send_hist_push(mv_session *s) {
    if (!s) return;
    if (s->send_hist_count >= MV_MAX_SEND_HIST) {
        free(s->send_hist[0]);
        for (int i = 0; i + 1 < s->send_hist_count; i++) {
            s->send_hist[i] = s->send_hist[i + 1];
            s->send_hist_fmt[i] = s->send_hist_fmt[i + 1];
        }
        s->send_hist_count--;
    }
    size_t len = strlen(s->send_payload);
    char *copy = (char *)malloc(len + 1);
    if (!copy) return;
    memcpy(copy, s->send_payload, len + 1);
    int idx = s->send_hist_count++;
    s->send_hist[idx] = copy;
    s->send_hist_fmt[idx] = s->send_format;
    s->send_hist_idx = idx;
}

static void mv_send_hist_load(mv_session *s, int idx) {
    if (!s || idx < 0 || idx >= s->send_hist_count) return;
    s->send_hist_idx = idx;
    mv_str_copy(s->send_payload, sizeof s->send_payload, s->send_hist[idx]);
    int f = s->send_hist_fmt[idx];
    if (f < 0 || f >= MV_FMT_COUNT) f = MV_FMT_PLAINTEXT;
    s->send_format = f;
}

static void mv_send_hist_free(mv_session *s) {
    if (!s) return;
    for (int i = 0; i < s->send_hist_count; i++) {
        free(s->send_hist[i]);
        s->send_hist[i] = NULL;
    }
    s->send_hist_count = 0;
    s->send_hist_idx = -1;
}

/* 发布成功后的主题历史：去重后追加到末尾，最多 MV_MAX_TOPIC_HIST 条 */
static void mv_topic_hist_push(mv_session *s, const char *topic) {
    if (!s || !topic || !topic[0]) return;
    int found = -1;
    for (int i = 0; i < s->send_topic_hist_count; i++) {
        if (strcmp(s->send_topic_hist[i], topic) == 0) { found = i; break; }
    }
    if (found >= 0) {
        for (int i = found; i + 1 < s->send_topic_hist_count; i++)
            mv_str_copy(s->send_topic_hist[i], sizeof s->send_topic_hist[i],
                        s->send_topic_hist[i + 1]);
        s->send_topic_hist_count--;
    }
    if (s->send_topic_hist_count >= MV_MAX_TOPIC_HIST) {
        for (int i = 0; i + 1 < s->send_topic_hist_count; i++)
            mv_str_copy(s->send_topic_hist[i], sizeof s->send_topic_hist[i],
                        s->send_topic_hist[i + 1]);
        s->send_topic_hist_count--;
    }
    int idx = s->send_topic_hist_count++;
    mv_str_copy(s->send_topic_hist[idx], sizeof s->send_topic_hist[idx], topic);
}

/* 发送当前发布窗口内容：校验主题 / 编码负载（Plaintext/JSON/Base64/Hex/CBOR/
 * MsgPack）/ 组装 MQTT 5.0 PUBLISH 属性（用户属性、内容类型、载荷格式指示器、
 * 消息过期时间、主题别名、响应主题、关联数据、订阅标识符）→ mqttx_publish_v5。 */
static void mv_do_send(cui_ctx *ui, mv_session *s) {
    if (!s) return;
    if (s->state != MV_ST_CONNECTED || !s->conn) {
        if (ui) cui_toast(ui, "请先连接 MQTT Broker", .tone = CUI_TONE_WARNING);
        return;
    }
    bool v5 = (s->cfg.mqtt_version == 5);
    char topic[MV_TOPIC_CAP];
    {
        const char *t = s->send_topic;
        while (*t == ' ' || *t == '\t') t++;
        size_t tl = strlen(t);
        while (tl > 0 && (t[tl - 1] == ' ' || t[tl - 1] == '\t')) tl--;
        if (tl >= sizeof topic) tl = sizeof topic - 1;
        memcpy(topic, t, tl);
        topic[tl] = 0;
    }
    bool has_alias = v5 && s->send_topic_alias >= 1 && s->send_topic_alias <= 65535;
    if (!topic[0] && !has_alias) {
        if (ui) cui_toast(ui, v5 ? "请输入发布主题（MQTT 5 可留空并设置主题别名）" : "请输入发布主题",
                          .tone = CUI_TONE_WARNING);
        return;
    }
    if (topic[0] && (strchr(topic, '+') || strchr(topic, '#'))) {
        if (ui) cui_toast(ui, "发布主题不能包含通配符 + 或 #", .tone = CUI_TONE_WARNING);
        return;
    }
    if (v5) {
        if (s->send_topic_alias < 0 || s->send_topic_alias > 65535) {
            if (ui) cui_toast(ui, "主题别名必须在 1..65535 之间", .tone = CUI_TONE_WARNING);
            return;
        }
        if (s->send_sub_id > 268435455u) {
            if (ui) cui_toast(ui, "订阅标识符必须在 1..268435455 之间", .tone = CUI_TONE_WARNING);
            return;
        }
    }
    int fmt = s->send_format;
    if (fmt < 0 || fmt >= MV_FMT_COUNT) fmt = MV_FMT_PLAINTEXT;
    unsigned char *bytes = NULL;
    size_t blen = 0;
    char cerr[256];
    if (!mv_payload_encode(fmt, s->send_payload, &bytes, &blen, cerr, sizeof cerr)) {
        if (ui) cui_toast(ui, cerr[0] ? cerr : "负载编码失败", .tone = CUI_TONE_DANGER);
        return;
    }
    mqttx_pub_props pp;
    memset(&pp, 0, sizeof pp);
    pp.payload_format_indicator = -1;
    mqttx_prop props[MV_MAX_USER_PROPS];
    int np = 0;
    if (v5) {
        for (int i = 0; i < s->send_prop_count && i < MV_MAX_USER_PROPS &&
                        np < MQTTX_MAX_USER_PROPS; i++) {
            const cui_kv_pair *kv = &s->send_props[i];
            if (!kv->enabled || !kv->key[0]) continue;
            props[np].key = kv->key;
            props[np].value = kv->value;
            np++;
        }
        pp.user_props = np > 0 ? props : NULL;
        pp.user_prop_count = np;
        pp.content_type = s->send_content_type[0] ? s->send_content_type : NULL;
        pp.response_topic = s->send_response_topic[0] ? s->send_response_topic : NULL;
        pp.correlation_data = s->send_corr_data[0] ? s->send_corr_data : NULL;
        pp.payload_format_indicator = s->send_pfi ? 1 : -1;
        pp.message_expiry_interval = s->send_expiry;
        pp.topic_alias = s->send_topic_alias > 0 ? s->send_topic_alias : 0;
        pp.subscription_identifier = s->send_sub_id;
    }
    if (!mqttx_publish_v5(s->conn, topic, bytes, blen, s->send_qos, s->send_retain,
                          v5 ? &pp : NULL)) {
        free(bytes);
        if (ui) cui_toast(ui, "发送失败：连接已关闭或内存不足", .tone = CUI_TONE_DANGER);
        return;
    }
    {
        char shown_topic[MV_TOPIC_CAP];
        if (topic[0]) mv_str_copy(shown_topic, sizeof shown_topic, topic);
        else snprintf(shown_topic, sizeof shown_topic, "（主题别名 %d）", s->send_topic_alias);
        mv_session_add_msg(s, true, shown_topic, bytes, blen, s->send_qos, s->send_retain);
    }
    free(bytes);
    mv_send_hist_push(s);
    mv_topic_hist_push(s, topic);
}

static void mv_draw_msgs_panel(cui_ctx *ui, mqtt_page *p, mv_session *s) {
    char scroll_id[96], qos_id[96], payload_id[96], status_id[96];
    mv_pid(s, "msgscroll", scroll_id, sizeof scroll_id);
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
            /* 接收消息显示格式（对应 MQTTX 的 received payload decoded by） */
            char recv_id[96];
            mv_pid(s, "recv.fmt", recv_id, sizeof recv_id);
            static const char *const recv_items[MV_FMT_COUNT] = {
                "Plaintext", "JSON", "Base64", "Hex", "CBOR", "MsgPack"
            };
            int rf = s->recv_format;
            if (rf < 0 || rf >= MV_FMT_COUNT) rf = MV_FMT_PLAINTEXT;
            cui_text(ui, "接收显示", .size = 12, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            if (cui_select(ui, recv_id, recv_items, MV_FMT_COUNT, &rf, .width = CUI_PX(108))) {
                if (rf != s->recv_format && rf >= 0 && rf < MV_FMT_COUNT) {
                    s->recv_format = rf;
                    for (int i = 0; i < s->msg_count; i++) {
                        if (!s->msgs[i].outgoing) mv_msg_apply_recv_fmt(&s->msgs[i], rf);
                    }
                }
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

        /* 发送窗口（对照 MQTTX MsgPublish：主题/发送、负载格式、QoS、Retain、
         * Meta（MQTT 5 发布属性面板）、负载历史后退/前进、多行编辑区） */
        bool v_send5 = (s->cfg.mqtt_version == 5);
        int send_fmt = s->send_format;
        if (send_fmt < 0 || send_fmt >= MV_FMT_COUNT) send_fmt = MV_FMT_PLAINTEXT;
        bool can_send = connected && (s->send_topic[0] || (v_send5 && s->send_topic_alias > 0));
        char fmt_id[96], coll_id[96];
        mv_pid(s, "send.format", fmt_id, sizeof fmt_id);
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .bg = CUI_COLOR_SURFACE,
                .border = 1, .border_color = CUI_COLOR_BORDER, .radius = 10,
                .pad_x = 12, .pad_y = 8, .gap = 6) {
            /* 格式 / QoS / Retain / Meta / 负载历史 */
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                    .align = CUI_ALIGN_CENTER) {
                static const char *const fmt_items[MV_FMT_COUNT] = {
                    "Plaintext", "JSON", "Base64", "Hex", "CBOR", "MsgPack"
                };
                int fv = send_fmt;
                if (cui_select(ui, fmt_id, fmt_items, MV_FMT_COUNT, &fv, .width = CUI_PX(118))) {
                    if (fv != s->send_format && fv >= 0 && fv < MV_FMT_COUNT) {
                        char *tmp = (char *)malloc(MV_SEND_CAP);
                        if (tmp) {
                            char cv_err[192];
                            if (mv_payload_convert(s->send_format, fv, s->send_payload, tmp,
                                                   MV_SEND_CAP, cv_err, sizeof cv_err)) {
                                mv_str_copy(s->send_payload, sizeof s->send_payload, tmp);
                                s->send_format = fv;
                            } else {
                                cui_toast(ui, cv_err[0] ? cv_err : "负载格式转换失败",
                                          .tone = CUI_TONE_DANGER);
                            }
                            free(tmp);
                        }
                    }
                }
                static const char *const qos_items[3] = { "QoS 0", "QoS 1", "QoS 2" };
                int qv = s->send_qos;
                if (qv < 0 || qv > 2) qv = 0;
                if (cui_select(ui, qos_id, qos_items, 3, &qv, .width = CUI_PX(88))) {
                    s->send_qos = qv;
                }
                cui_checkbox(ui, "Retain", &s->send_retain, .gap = 4);
                char meta_pop[96];
                mv_pid(s, "send.meta", meta_pop, sizeof meta_pop);
                bool meta_pop_open = cui_popover_is_open(ui, meta_pop);
                if (cui_button(ui, "Meta", .size = CUI_SIZE_SM,
                               .variant = meta_pop_open ? CUI_BUTTON_PRIMARY : CUI_BUTTON_OUTLINE,
                               .icon = CUI_ICON_SETTINGS, .disabled = !v_send5,
                               .tooltip = v_send5 ? "MQTT 5.0 发布属性（点击弹出设置浮层）"
                                                  : "MQTT 5.0 专用属性；选择 MQTT 5.0 后可用")) {
                    cui_popover_toggle(ui, meta_pop);
                }
                /* Meta 设置浮层：紧贴 Meta 按钮上方弹出，不占用发送区高度 */
                bool meta_done = false;
                cui_popover(ui, meta_pop, .placement = CUI_PLACE_TOP_START, .width = 620,
                            .pad = 12, .gap = 8) {
                    char kv_id[96];
                    mv_pid(s, "send.metakv", kv_id, sizeof kv_id);
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                            .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_BETWEEN) {
                        cui_text(ui, "发布属性（MQTT 5.0 PUBLISH Properties）",
                                 .font = CUI_FONT_MEDIUM, .size = 13);
                        if (cui_button(ui, "完成", .size = CUI_SIZE_SM,
                                       .variant = CUI_BUTTON_OUTLINE)) {
                            meta_done = true;
                        }
                    }
                    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                            .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_BETWEEN) {
                        cui_text(ui, "用户属性（User Property）", .size = 12,
                                 .color = CUI_COLOR_TEXT_SECONDARY);
                        if (cui_icon_button(ui, CUI_ICON_PLUS, .tooltip = "追加用户属性",
                                            .variant = CUI_BUTTON_OUTLINE, .size = CUI_SIZE_SM,
                                            .height = 26.0f, .icon_size = 14.0f,
                                            .disabled = s->send_prop_count >= MV_MAX_USER_PROPS)) {
                            if (s->send_prop_count < MV_MAX_USER_PROPS) {
                                cui_kv_pair *np = &s->send_props[s->send_prop_count++];
                                memset(np, 0, sizeof *np);
                                np->enabled = true;
                            }
                        }
                    }
                    cui_kv_editor(ui, kv_id, s->send_props, &s->send_prop_count,
                                  MV_MAX_USER_PROPS, .key_placeholder = "属性名",
                                  .value_placeholder = "属性值", .no_toggles = false,
                                  .no_auto_add = true, .width = CUI_FILL);
                    static const char *const meta_labels[] = {
                        "内容类型", "消息过期时间", "载荷格式指示器", "主题别名",
                        "订阅标识符", "响应主题", "关联数据"
                    };
                    float mlw = mv_labels_max_w(ui, meta_labels,
                                    (int)(sizeof meta_labels / sizeof meta_labels[0]));
                    char mid[96];
                    cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID,
                            .columns = 2, .min_column_width = 220, .gap = 10,
                            .align = CUI_ALIGN_STRETCH) {
                        mv_pid(s, "send.ctype", mid, sizeof mid);
                        (void)mv_row_input(ui, mlw, mid, "内容类型", s->send_content_type,
                                           sizeof s->send_content_type, "如 application/json",
                                           false, false, true);
                        mv_pid(s, "send.expiry", mid, sizeof mid);
                        {
                            double v = (double)s->send_expiry;
                            if (mv_row_number(ui, mlw, mid, "消息过期时间", &v, 0,
                                              4294967295.0, "秒", 0, 60, false)) {
                                s->send_expiry = (uint32_t)(v < 0 ? 0 : v);
                            }
                        }
                        mv_pid(s, "send.pfi", mid, sizeof mid);
                        (void)mv_row_switch(ui, mlw, mid, "载荷格式指示器", &s->send_pfi, false);
                        mv_pid(s, "send.alias", mid, sizeof mid);
                        {
                            double v = (double)s->send_topic_alias;
                            if (mv_row_number(ui, mlw, mid, "主题别名", &v, 0, 65535, "", 0, 1,
                                              false)) {
                                s->send_topic_alias = (int)(v + 0.5);
                            }
                        }
                        mv_pid(s, "send.subid", mid, sizeof mid);
                        {
                            double v = (double)s->send_sub_id;
                            if (mv_row_number(ui, mlw, mid, "订阅标识符", &v, 0, 268435455.0, "",
                                              0, 1, false)) {
                                s->send_sub_id = (uint32_t)(v + 0.5);
                            }
                        }
                        mv_pid(s, "send.rtopic", mid, sizeof mid);
                        (void)mv_row_input(ui, mlw, mid, "响应主题", s->send_response_topic,
                                           sizeof s->send_response_topic, "如 reply/topic",
                                           false, false, true);
                        mv_pid(s, "send.corr", mid, sizeof mid);
                        (void)mv_row_input(ui, mlw, mid, "关联数据", s->send_corr_data,
                                           sizeof s->send_corr_data, "请求/响应关联数据（文本）",
                                           false, false, true);
                    }
                    cui_text(ui, "留空或 0 表示不发送；主题别名可与留空主题配合。",
                             .size = 11, .color = CUI_COLOR_TEXT_MUTED);
                }
                if (meta_done) cui_popover_close(ui, meta_pop);
                bool can_prev = s->send_hist_count > 0 && s->send_hist_idx > 0;
                bool can_next = s->send_hist_count > 0 && s->send_hist_idx >= 0 &&
                                s->send_hist_idx + 1 < s->send_hist_count;
                mv_pid(s, "send.prev", coll_id, sizeof coll_id);
                if (cui_icon_button(ui, CUI_ICON_CHEVRON_LEFT, .tooltip = "上一条负载",
                                    .disabled = !can_prev)) {
                    if (s->send_hist_idx > 0) mv_send_hist_load(s, s->send_hist_idx - 1);
                }
                char hcnt[32];
                if (s->send_hist_count > 0 && s->send_hist_idx >= 0)
                    snprintf(hcnt, sizeof hcnt, "%d/%d", s->send_hist_idx + 1, s->send_hist_count);
                else
                    snprintf(hcnt, sizeof hcnt, "0/%d", s->send_hist_count);
                cui_text(ui, hcnt, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                mv_pid(s, "send.next", coll_id, sizeof coll_id);
                if (cui_icon_button(ui, CUI_ICON_CHEVRON_RIGHT, .tooltip = "下一条负载",
                                    .disabled = !can_next)) {
                    mv_send_hist_load(s, s->send_hist_idx + 1);
                }
            }
            int pres = cui_textarea(ui, payload_id, s->send_payload, sizeof s->send_payload,
                                    .placeholder = mv_payload_placeholder(send_fmt),
                                    .height = 64.0f, .min_height = 48.0f, .width = CUI_FILL,
                                    .font = CUI_FONT_MONO);
            if ((pres & CUI_SUBMITTED) && can_send) mv_do_send(ui, s);
            /* 最底一行：主题输入（右侧展开发布主题历史）+ 发送按钮 */
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                    .align = CUI_ALIGN_CENTER) {
                /* 可输入 + 选项下拉输入框（widget/cui_select_input）：箭头内嵌在框内右侧。
                 * 历史按旧→新存放，组件按数组原序自上而下显示，这里倒序传入让最新主题在前 */
                const char *thist[MV_MAX_TOPIC_HIST];
                for (int i = 0; i < s->send_topic_hist_count; i++)
                    thist[i] = s->send_topic_hist[s->send_topic_hist_count - 1 - i];
                char tinput_id[96];
                mv_pid(s, "send.topichist", tinput_id, sizeof tinput_id);
                (void)cui_select_input(ui, tinput_id, thist, s->send_topic_hist_count,
                                       s->send_topic, sizeof s->send_topic,
                                       .width = CUI_GROW(1),
                                       /* 占位文字要活到帧末绘制：必须是静态字面量，不能是本地缓冲 */
                                       .placeholder = v_send5 ? "发布主题，如 demo/echo（留空时配合主题别名）"
                                                              : "发布主题，如 demo/echo",
                                       .list_title = "发布主题历史",
                                       .empty_text = "还没有发送过消息；发布成功后会在这里记录主题",
                                       .button_tooltip = "发布主题历史");
                if (cui_button(ui, "发送", .size = CUI_SIZE_SM, .variant = CUI_BUTTON_PRIMARY,
                               .icon = CUI_ICON_SEND, .disabled = !can_send)) {
                    mv_do_send(ui, s);
                }
            }
        }
    }
    (void)p;
}

/* ------------------------------------------------------------------------ */
/* 会话页                                                                    */
/* ------------------------------------------------------------------------ */

/* ------------------------------------------------------------------------ */
/* 标题栏连接行（嵌在 MQTT 参数卡片标题栏里，与齿轮/箭头同一行）                 */
/* ------------------------------------------------------------------------ */

static int mv_fav_dialog(cui_ctx *ui, mqtt_page *p, mv_session *s);

void mv_conn_header(cui_ctx *ui, void *user) {
    mv_session *s = (mv_session *)user;
    if (!ui || !s || !s->page) return;
    mqtt_page *p = s->page;
    mv_cfg *c = &s->cfg;
    bool active = mv_session_is_active(s);
    char scheme_id[96], addr_id[96];
    mv_pid(s, "scheme", scheme_id, sizeof scheme_id);
    mv_pid(s, "addr", addr_id, sizeof addr_id);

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
                                       ? (s->cfg_dirty ? "重命名/更新收藏会话" : "已收藏（点击重命名/更新）")
                                       : "收藏当前会话",
                        .selected = s->fav_id > 0,
                        .variant = CUI_BUTTON_OUTLINE)) {
        if (!c->address[0]) {
            cui_toast(ui, "请先填写服务器地址再收藏", .tone = CUI_TONE_WARNING);
        } else {
            char dlg_id[96];
            mv_pid(s, "favdlg", dlg_id, sizeof dlg_id);
            if (!cui_popover_is_open(ui, dlg_id)) {
                /* 新收藏留空让用户命名；更新已有收藏时带出当前名称 */
                int fi = mv_store_find_id(&p->store, s->fav_id);
                if (fi >= 0) mv_str_copy(s->fav_name, sizeof s->fav_name, p->store.favs[fi].name);
                else s->fav_name[0] = 0;
                s->fav_dlg_gen++;
                s->fav_focus = true;
            }
            cui_popover_toggle(ui, dlg_id);
        }
    }
    {
        /* 紧跟星标：弹层锚点就是它。关闭与保存写在弹层作用域之外 */
        char dlg_id[96];
        mv_pid(s, "favdlg", dlg_id, sizeof dlg_id);
        int fav_act = mv_fav_dialog(ui, p, s);
        if (fav_act) {
            cui_popover_close(ui, dlg_id);
            if (fav_act == 1) {
                int old = s->fav_id;
                int idx = mv_store_upsert(&p->store, &s->fav_id, c, s->fav_name);
                if (idx >= 0) {
                    s->cfg_dirty = false;
                    mv_str_copy(s->fav_name, sizeof s->fav_name, p->store.favs[idx].name);
                    mv_store_save(&p->store);
                    cui_toast(ui, old > 0 ? "已更新收藏会话" : "已收藏当前会话",
                              .tone = CUI_TONE_SUCCESS,
                              .description = p->store.favs[idx].name);
                } else {
                    s->fav_id = old;
                    cui_toast(ui, "收藏失败：最多保存 64 个会话",
                              .tone = CUI_TONE_DANGER);
                }
            }
        }
    }
}

static bool mv_has_word(const char *s) {
    for (; s && *s; s++) {
        if (*s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') return true;
    }
    return false;
}

/* 收藏会话命名弹层（对照串口页收藏）：星标打开，输入名称后保存。
 * 返回 0 = 未操作，1 = 保存，2 = 取消；关闭弹层留给调用方（弹层作用域内
 * cui_popover_close 用同一字符串算出的 id 不同，关不掉）。 */
static int mv_fav_dialog(cui_ctx *ui, mqtt_page *p, mv_session *s) {
    int act = 0;
    char dlg_id[96], in_id[112], line[340];
    mv_pid(s, "favdlg", dlg_id, sizeof dlg_id);
    /* 输入框 id 带打开代数：CUI 的 autofocus 只在控件首次建立状态时生效，
     * 每次重新打开用新 id 才能再次自动聚焦。 */
    snprintf(in_id, sizeof in_id, "%s.name.%u", dlg_id, s->fav_dlg_gen);
    bool updating = mv_store_find_id(&p->store, s->fav_id) >= 0;
    snprintf(line, sizeof line, "%s%s", mv_scheme_name(s->cfg.scheme), s->cfg.address);
    cui_popover(ui, dlg_id, .placement = CUI_PLACE_BOTTOM_END, .width = 340) {
        cui_column(ui, .width = CUI_FILL, .gap = 10) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 2) {
                cui_text(ui, updating ? "更新收藏名称" : "收藏当前会话",
                         .size = 13, .color = CUI_COLOR_FOREGROUND);
                cui_text(ui, line, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
            }
            int r = cui_input(ui, in_id, s->fav_name, sizeof s->fav_name,
                              .placeholder = "给收藏会话起个名称，如「生产 Broker」",
                              .autofocus = s->fav_focus, .clearable = true);
            s->fav_focus = false;       /* 只在打开那一帧抢焦点 */
            bool ok = mv_has_word(s->fav_name);
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT,
                    .justify = CUI_JUSTIFY_END, .gap = 8, .align = CUI_ALIGN_CENTER) {
                if (cui_button(ui, "取消", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM))
                    act = 2;
                if (cui_button(ui, "保存", .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                               .disabled = !ok) ||
                    ((r & CUI_SUBMITTED) && ok)) {
                    act = 1;
                }
            }
        }
    }
    return act;
}

/* ------------------------------------------------------------------------ */
/* 会话页                                                                    */
/* ------------------------------------------------------------------------ */

void mv_draw_session(cui_ctx *ui, mqtt_page *p, int slot) {
    if (!ui || !p || slot < 0 || slot >= MV_MAX_TABS || !p->slots[slot].used) return;
    mv_session *s = &p->slots[slot];
    cui_vec2 vp = cui_viewport_size(ui);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6,
                   .pad_left = 12, .pad_right = 12, .pad_top = 10, .pad_bottom = 8) {
            /* 可展开/收起的 MQTT 参数卡片：连接行嵌在卡片标题栏内，标题栏下是
             * 四个参数页签（高度自适应，上限半窗，超出内部滚动）。 */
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
