/* ============================================================================
 *  mv_params.c —— MQTT 会话参数卡片（cui_expandable_card + 四个参数页签）
 * ----------------------------------------------------------------------------
 *  基础：Client ID / 用户名 / 密码 / SSL/TLS / SSL 安全 / ALPN / 证书类型
 *        （自签名证书时附 CA 证书、客户端证书、客户端私钥文件选择）
 *  高级：MQTT 版本 / 连接超时时长 / Keep Alive / 自动重连 / 重连周期 /
 *        Clean Start / 会话过期时间 / 接收最大值 / 最大数据包大小 /
 *        主题别名最大值 / 请求响应信息 / 请求失败信息
 *  用户属性：cui_kv_editor 键值对（MQTT 5 CONNECT user properties）
 *  遗嘱消息：遗嘱主题 / QoS / Retain / 遗嘱内容
 *
 *  页签区域总高度（页签条 + 内容滚动区）不超过窗口高度的一半，内容超出时
 *  在各页签自己的 cui_scroll 内滚动。连接活动期间参数只读。
 * ==========================================================================*/
#include "mqttview_internal.h"

static void mv_pid(const mv_session *s, const char *name, char *out, size_t cap) {
    snprintf(out, cap, "mqtt.s%llu.%s", (unsigned long long)s->id, name);
}

/* 开关用「###id」作为隐藏标签：控件 ID 必须全局唯一（同名字符串会串状态），
 * 可见标题另用 cui_text 画在上面。 */
static void mv_cell_switch(cui_ctx *ui, const char *id, const char *label, bool *value, bool disabled) {
    char sid[128];
    snprintf(sid, sizeof sid, "###%s", id);
    cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 4) {
        cui_text(ui, label, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
        cui_switch(ui, sid, value, .disabled = disabled);
    }
}

static void mv_file_field(cui_ctx *ui, const char *id, const char *label, const char *placeholder,
                          char *buf, size_t cap, bool disabled, bool *pick_open,
                          const char *dlg_title, const char *filter) {
    cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 4) {
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6, .align = CUI_ALIGN_END) {
            cui_box(ui, .width = CUI_GROW(1), .height = CUI_FIT) {
                cui_input(ui, id, buf, cap, .label = label, .placeholder = placeholder,
                          .disabled = disabled, .width = CUI_FILL);
            }
            if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .tooltip = "选择文件",
                                .disabled = disabled, .variant = CUI_BUTTON_OUTLINE)) {
                if (pick_open) *pick_open = true;
            }
        }
    }
    if (pick_open && cui_file_picker(ui, id, pick_open, buf, cap,
                                     .title = dlg_title, .filter = filter)) {
        /* 选择完成，buf 已由组件写入 */
    }
}

/* ------------------------------------------------------------------------ */
/* 基础                                                                      */
/* ------------------------------------------------------------------------ */
static void mv_tab_basic(cui_ctx *ui, mv_session *s) {
    mv_cfg *c = &s->cfg;
    bool dis = mv_session_is_active(s);
    bool tls = mv_scheme_is_tls(c->scheme);
    char id[96];

    cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID, .columns = 2,
            .min_column_width = 240, .gap = 12, .align = CUI_ALIGN_STRETCH) {
        mv_pid(s, "b.clientid", id, sizeof id);
        cui_input(ui, id, c->client_id, sizeof c->client_id, .label = "Client ID",
                  .placeholder = "留空自动生成", .disabled = dis, .width = CUI_FILL,
                  .clearable = true);
        mv_pid(s, "b.username", id, sizeof id);
        cui_input(ui, id, c->username, sizeof c->username, .label = "用户名",
                  .placeholder = "可选", .disabled = dis, .width = CUI_FILL, .clearable = true);
        mv_pid(s, "b.password", id, sizeof id);
        cui_input(ui, id, c->password, sizeof c->password, .label = "密码",
                  .placeholder = "可选", .password = true, .disabled = dis,
                  .width = CUI_FILL, .clearable = true);
        mv_pid(s, "b.alpn", id, sizeof id);
        cui_input(ui, id, c->alpn, sizeof c->alpn, .label = "ALPN",
                  .placeholder = "如 mqtt, h2（逗号分隔）",
                  .disabled = dis || !tls, .width = CUI_FILL, .clearable = true);
        mv_pid(s, "b.ssl", id, sizeof id);
        {
            bool tls_val = tls;
            mv_cell_switch(ui, id, "SSL/TLS", &tls_val, dis);
            if (tls_val != tls) c->scheme ^= 1;
            tls = mv_scheme_is_tls(c->scheme);
        }
        mv_pid(s, "b.verify", id, sizeof id);
        mv_cell_switch(ui, id, "SSL 安全（校验证书与主机名）", &c->ssl_verify, dis || !tls);
        {
            static const char *const cert_items[MV_CERT_COUNT] = {
                "服务器证书（CA / 系统信任）", "自签名证书（指定 CA / 客户端证书）"
            };
            int sel = c->cert_type;
            if (sel < 0 || sel >= MV_CERT_COUNT) sel = MV_CERT_SERVER;
            mv_pid(s, "b.certtype", id, sizeof id);
            if (cui_select(ui, id, cert_items, MV_CERT_COUNT, &sel,
                           .label = "证书类型", .disabled = dis || !tls,
                           .width = CUI_FILL)) {
                c->cert_type = sel;
            }
        }
    }

    if (!tls) {
        cui_text(ui, "SSL/TLS 关闭时使用明文连接（mqtt:// / ws://）。",
                 .size = 12, .color = CUI_COLOR_TEXT_MUTED);
    } else if (c->cert_type == MV_CERT_SERVER) {
        cui_text(ui, "服务器证书：使用 Windows 系统证书库校验证书链与主机名；关闭「SSL 安全」可跳过校验（仅调试）。",
                 .size = 12, .color = CUI_COLOR_TEXT_MUTED);
    } else {
        cui_text(ui, "自签名证书：以下文件均使用本机 PEM 文件路径；CA 留空时退回系统证书库，客户端证书与私钥需成对填写。",
                 .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        mv_pid(s, "b.ca", id, sizeof id);
        mv_file_field(ui, id, "CA 证书", "CA 证书 PEM 路径，如 C:\\certs\\ca.pem",
                      c->ca_file, sizeof c->ca_file, dis, &s->pick_ca,
                      "选择 CA 证书", "*.pem;*.crt;*.cer;*.der");
        mv_pid(s, "b.cert", id, sizeof id);
        mv_file_field(ui, id, "客户端证书", "客户端证书 PEM 路径（可选，需与私钥成对）",
                      c->cert_file, sizeof c->cert_file, dis, &s->pick_cert,
                      "选择客户端证书", "*.pem;*.crt;*.cer");
        mv_pid(s, "b.key", id, sizeof id);
        mv_file_field(ui, id, "客户端私钥", "客户端私钥 PEM 路径（可选，需与证书成对）",
                      c->key_file, sizeof c->key_file, dis, &s->pick_key,
                      "选择客户端私钥", "*.pem;*.key");
    }
}

/* ------------------------------------------------------------------------ */
/* 高级                                                                      */
/* ------------------------------------------------------------------------ */
static void mv_tab_advanced(cui_ctx *ui, mv_session *s) {
    mv_cfg *c = &s->cfg;
    bool dis = mv_session_is_active(s);
    bool v5 = c->mqtt_version == 5;
    char id[96];

    cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID, .columns = 2,
            .min_column_width = 240, .gap = 12, .align = CUI_ALIGN_STRETCH) {
        {
            static const char *const vers[3] = { "3.1", "3.1.1", "5.0" };
            int sel = c->mqtt_version == 3 ? 0 : (c->mqtt_version == 5 ? 2 : 1);
            mv_pid(s, "a.ver", id, sizeof id);
            if (cui_select(ui, id, vers, 3, &sel, .label = "MQTT 版本",
                           .disabled = dis, .width = CUI_FILL)) {
                c->mqtt_version = sel == 0 ? 3 : (sel == 2 ? 5 : 4);
            }
        }
        {
            double v = (double)c->connect_timeout_s;
            mv_pid(s, "a.timeout", id, sizeof id);
            if (cui_number(ui, id, &v, 1, 600, .label = "连接超时时长",
                           .decimals = 0, .step = 1, .suffix = "秒",
                           .disabled = dis, .width = CUI_FILL)) {
                c->connect_timeout_s = (int)(v + 0.5);
            }
        }
        {
            double v = (double)c->keepalive;
            mv_pid(s, "a.keepalive", id, sizeof id);
            if (cui_number(ui, id, &v, 0, 65535, .label = "Keep Alive",
                           .decimals = 0, .step = 1, .suffix = "秒",
                           .disabled = dis, .width = CUI_FILL)) {
                c->keepalive = (int)(v + 0.5);
            }
        }
        mv_pid(s, "a.reconn_on", id, sizeof id);
        mv_cell_switch(ui, id, "自动重连", &c->auto_reconnect, dis);
        {
            double v = (double)c->reconnect_period_ms;
            mv_pid(s, "a.reconn", id, sizeof id);
            if (cui_number(ui, id, &v, 200, 3600000, .label = "重连周期",
                           .decimals = 0, .step = 1000, .suffix = "毫秒",
                           .disabled = dis || !c->auto_reconnect, .width = CUI_FILL)) {
                c->reconnect_period_ms = (int)(v + 0.5);
            }
        }
        mv_pid(s, "a.clean", id, sizeof id);
        mv_cell_switch(ui, id, "Clean Start", &c->clean_start, dis);
        {
            double v = (double)c->session_expiry;
            mv_pid(s, "a.expiry", id, sizeof id);
            if (cui_number(ui, id, &v, 0, 4294967295.0, .label = "会话过期时间（秒）",
                           .decimals = 0, .step = 60, .suffix = "秒",
                           .disabled = dis || !v5, .width = CUI_FILL)) {
                c->session_expiry = (uint32_t)(v < 0 ? 0 : v);
            }
        }
        {
            double v = (double)c->receive_max;
            mv_pid(s, "a.recvmax", id, sizeof id);
            if (cui_number(ui, id, &v, 0, 65535, .label = "接收最大值（0 = 不声明）",
                           .decimals = 0, .step = 1, .suffix = "条",
                           .disabled = dis || !v5, .width = CUI_FILL)) {
                c->receive_max = (int)(v + 0.5);
            }
        }
        {
            double v = (double)c->max_packet_size;
            mv_pid(s, "a.maxpkt", id, sizeof id);
            if (cui_number(ui, id, &v, 0, 268435455.0, .label = "最大数据包大小（0 = 不声明）",
                           .decimals = 0, .step = 1024, .suffix = "字节",
                           .disabled = dis || !v5, .width = CUI_FILL)) {
                c->max_packet_size = (int)(v + 0.5);
            }
        }
        {
            double v = (double)c->topic_alias_max;
            mv_pid(s, "a.alias", id, sizeof id);
            if (cui_number(ui, id, &v, 0, 65535, .label = "主题别名最大值（0 = 不声明）",
                           .decimals = 0, .step = 1, .suffix = "个",
                           .disabled = dis || !v5, .width = CUI_FILL)) {
                c->topic_alias_max = (int)(v + 0.5);
            }
        }
        mv_pid(s, "a.rri", id, sizeof id);
        mv_cell_switch(ui, id, "请求响应信息", &c->request_response_info, dis || !v5);
        mv_pid(s, "a.rpi", id, sizeof id);
        mv_cell_switch(ui, id, "请求失败信息", &c->request_problem_info, dis || !v5);
    }
    if (!v5) {
        cui_text(ui, "会话过期时间、接收最大值、最大数据包大小、主题别名最大值与请求响应/失败信息为 MQTT 5.0 属性；选择 5.0 后生效。",
                 .size = 12, .color = CUI_COLOR_TEXT_MUTED);
    }
}

/* ------------------------------------------------------------------------ */
/* 用户属性                                                                  */
/* ------------------------------------------------------------------------ */
static void mv_tab_props(cui_ctx *ui, mv_session *s) {
    mv_cfg *c = &s->cfg;
    bool dis = mv_session_is_active(s);
    char id[96];
    if (c->mqtt_version != 5) {
        cui_text(ui, "用户属性仅在 MQTT 5.0 的 CONNECT 报文里发送；当前版本不是 5.0，切换到 5.0 后生效。",
                 .size = 12, .color = CUI_COLOR_WARNING);
    }
    mv_pid(s, "p.kv", id, sizeof id);
    cui_kv_editor(ui, id, c->user_props, &c->user_prop_count, MV_MAX_USER_PROPS,
                  .key_placeholder = "属性名", .value_placeholder = "属性值",
                  .no_toggles = false, .read_only = dis, .width = CUI_FILL);
    cui_text(ui, "键值对作为 MQTT 5 CONNECT 的 User Property 随连接发送（如 batch-publish、traceId 等）。",
             .size = 12, .color = CUI_COLOR_TEXT_MUTED);
}

/* ------------------------------------------------------------------------ */
/* 遗嘱消息                                                                  */
/* ------------------------------------------------------------------------ */
static void mv_tab_will(cui_ctx *ui, mv_session *s) {
    mv_cfg *c = &s->cfg;
    bool dis = mv_session_is_active(s);
    char id[96];

    cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 10) {
        mv_pid(s, "w.topic", id, sizeof id);
        cui_input(ui, id, c->will_topic, sizeof c->will_topic, .label = "遗嘱消息主题",
                  .placeholder = "如 devices/01/status（留空则不发送遗嘱）",
                  .disabled = dis, .width = CUI_FILL, .clearable = true);
        cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 16, .align = CUI_ALIGN_END) {
            static const char *const qos_items[3] = { "QoS 0", "QoS 1", "QoS 2" };
            int sel = c->will_qos;
            if (sel < 0 || sel > 2) sel = 0;
            mv_pid(s, "w.qos", id, sizeof id);
            if (cui_select(ui, id, qos_items, 3, &sel, .label = "遗嘱消息 QoS",
                           .disabled = dis, .width = CUI_PX(160))) {
                c->will_qos = sel;
            }
            cui_box(ui, .width = CUI_FILL, .height = CUI_FIT) {
                mv_pid(s, "w.retain_on", id, sizeof id);
                mv_cell_switch(ui, id, "遗嘱消息保留标志（Retain）", &c->will_retain, dis);
            }
        }
        mv_pid(s, "w.payload", id, sizeof id);
        cui_textarea(ui, id, c->will_payload, sizeof c->will_payload,
                     .label = "遗嘱消息", .placeholder = "遗嘱消息内容（UTF-8 文本）",
                     .disabled = dis, .height = 96.0f, .min_height = 64.0f, .width = CUI_FILL);
    }
}

void mv_draw_params_card(cui_ctx *ui, mqtt_page *p, mv_session *s, float win_h) {
    (void)p;
    if (!ui || !s) return;
    char tabs_id[96], scroll_id[96], empty_id[64];
    static const char *const tab_names[MV_PTAB_COUNT] = {
        "基础", "高级", "用户属性", "遗嘱消息"
    };
    mv_pid(s, "ptabs", tabs_id, sizeof tabs_id);
    snprintf(empty_id, sizeof empty_id, "mqtt.s%llu.p", (unsigned long long)s->id);

    /* 页签区域（页签条 + 内容）不超过窗口高度的一半 */
    float body_h = win_h * 0.5f - 115.0f;
    if (body_h < 130.0f) body_h = 130.0f;
    if (body_h > 400.0f) body_h = 400.0f;

    const char *badge = mv_state_text(s->state);
    cui_tone tone = mv_state_tone(s->state);
    char desc[192];
    if (s->state == MV_ST_CONNECTED) {
        snprintf(desc, sizeof desc, "%s%s · MQTT %s · Client ID %s",
                 mv_scheme_name(s->cfg.scheme), s->cfg.address,
                 mv_version_name(s->cfg.mqtt_version),
                 s->cfg.client_id[0] ? s->cfg.client_id : "自动生成");
    } else if (s->state == MV_ST_RECONNECTING && s->err[0]) {
        snprintf(desc, sizeof desc, "%s", s->err);
    } else {
        snprintf(desc, sizeof desc, "基础连接、MQTT 5 高级属性、用户属性与遗嘱消息");
    }

    cui_expandable_card(ui, "MQTT 参数", &s->params_open,
                        .icon = CUI_ICON_SETTINGS, .description = desc,
                        .badge = badge, .badge_tone = tone) {
        cui_tabs(ui, tabs_id, tab_names, MV_PTAB_COUNT, &s->param_tab,
                 .size = CUI_SIZE_SM, .no_rule = true);
        if (s->param_tab < 0 || s->param_tab >= MV_PTAB_COUNT) s->param_tab = MV_PTAB_BASIC;
        snprintf(scroll_id, sizeof scroll_id, "mqtt.s%llu.pscroll.%d",
                 (unsigned long long)s->id, s->param_tab);
        cui_separator(ui);
        cui_scroll(ui, .id = scroll_id, .width = CUI_FILL, .height = CUI_PX(body_h), .gap = 10) {
            switch (s->param_tab) {
                case MV_PTAB_ADVANCED: mv_tab_advanced(ui, s); break;
                case MV_PTAB_PROPS: mv_tab_props(ui, s); break;
                case MV_PTAB_WILL: mv_tab_will(ui, s); break;
                case MV_PTAB_BASIC:
                default: mv_tab_basic(ui, s); break;
            }
        }
    }
    (void)empty_id;
}
