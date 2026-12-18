/* ============================================================================
 *  mv_params.c —— MQTT 会话参数卡片（cui_expandable_card + 四个参数页签）
 * ----------------------------------------------------------------------------
 *  基础：Client ID / 用户名 / 密码 / SSL/TLS / SSL 安全 / ALPN / 证书类型
 *        （自签名证书时附 CA 证书、客户端证书、客户端私钥；点文件夹按钮直接调
 *         cui_app_file_dialog → Windows 原生 GetOpenFileNameW 选择 PEM 文件，
 *         不用 CUI 内置 cui_file_picker）
 *  高级：MQTT 版本 / 连接超时时长 / Keep Alive / 自动重连 / 重连周期 /
 *        Clean Start / 会话过期时间 / 接收最大值 / 最大数据包大小 /
 *        主题别名最大值 / 请求响应信息 / 请求失败信息
 *  用户属性：cui_kv_editor 键值对（MQTT 5 CONNECT user properties）
 *  遗嘱消息：遗嘱主题 / QoS / Retain / 遗嘱内容
 *
 *  所有输入行统一为「左标题 + 右控件」：标题列宽按当前页签实际文案用
 *  cui_measure_text 现测取最大值（最小化标题与控件间距，各列仍左边缘对齐），
 *  比上下堆叠省近一半高度。页签区域（页签条 + 内容滚动区）高度按内容实测
 *  自适应，内容少时不留空白；上限为窗口高度的一半，超出才内部滚动。
 *  卡片标题栏说明在展开/收起两种状态下都显示当前配置的基础连接摘要。
 * ==========================================================================*/
#include "mqttview_internal.h"

#include <cui/cui_app.h>
#include <math.h>

static void mv_pid(const mv_session *s, const char *name, char *out, size_t cap) {
    snprintf(out, cap, "mqtt.s%llu.%s", (unsigned long long)s->id, name);
}

/* ------------------------------------------------------------------------ */
/* 标题列宽：按文案自动最小化（同页签所有行共用，保证控件左边缘对齐）               */
/* ------------------------------------------------------------------------ */

#define MV_LBL_FONT_SIZE 12.0f
#define MV_LBL_GAP 8.0f          /* 标题列右缘到控件左缘的间距 */

static float mv_labels_max_w(cui_ctx *ui, const char *const *labels, int count) {
    float w = 0.0f;
    for (int i = 0; i < count; i++) {
        if (!labels[i]) continue;
        cui_text_metrics m = cui_measure_text(ui, CUI_FONT_BODY, MV_LBL_FONT_SIZE, labels[i], -1);
        if (m.width > w) w = m.width;
    }
    w = ceilf(w) + 0.5f;      /* 贴齐字形右缘并留半个点，避免亚像素夹字 */
    if (w < 20.0f) w = 20.0f;
    return w;
}

/* ------------------------------------------------------------------------ */
/* 左标题 + 右控件 的紧凑行                                                    */
/* ------------------------------------------------------------------------ */

static void mv_label(cui_ctx *ui, float lw, const char *text) {
    cui_text(ui, text, .size = MV_LBL_FONT_SIZE, .color = CUI_COLOR_TEXT_SECONDARY,
             .width = CUI_PX(lw), .nowrap = true, .line_height = 1.3f);
}

/* 多行框的标题：顶部留一点内边距，和输入区的首行文字对齐 */
static void mv_label_top(cui_ctx *ui, float lw, const char *text) {
    cui_box(ui, .width = CUI_PX(lw), .height = CUI_FIT, .pad_top = 6.0f) {
        cui_text(ui, text, .size = MV_LBL_FONT_SIZE, .color = CUI_COLOR_TEXT_SECONDARY,
                 .width = CUI_FILL, .nowrap = true, .line_height = 1.3f);
    }
}

static bool mv_row_input(cui_ctx *ui, float lw, const char *id, const char *label, char *buf,
                         size_t cap, const char *placeholder, bool disabled, bool password,
                         bool clearable) {
    bool changed = false;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = MV_LBL_GAP, .align = CUI_ALIGN_CENTER) {
        mv_label(ui, lw, label);
        if (cui_input(ui, id, buf, cap, .placeholder = placeholder, .password = password,
                      .disabled = disabled, .clearable = clearable, .width = CUI_GROW(1))) {
            changed = true;
        }
    }
    return changed;
}

static bool mv_row_select(cui_ctx *ui, float lw, const char *id, const char *label,
                          const char *const *items, int count, int *sel, bool disabled) {
    bool changed = false;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = MV_LBL_GAP, .align = CUI_ALIGN_CENTER) {
        mv_label(ui, lw, label);
        if (cui_select(ui, id, items, count, sel, .disabled = disabled, .width = CUI_GROW(1))) {
            changed = true;
        }
    }
    return changed;
}

static bool mv_row_number(cui_ctx *ui, float lw, const char *id, const char *label, double *v,
                          double min, double max, const char *suffix, int decimals, double step,
                          bool disabled) {
    bool changed = false;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = MV_LBL_GAP, .align = CUI_ALIGN_CENTER) {
        mv_label(ui, lw, label);
        if (cui_number(ui, id, v, min, max, .decimals = decimals, .step = step, .suffix = suffix,
                       .disabled = disabled, .width = CUI_GROW(1))) {
            changed = true;
        }
    }
    return changed;
}

/* 开关：label 同时是控件 ID，必须用 "###id" 隐藏标签保证唯一。 */
static bool mv_row_switch(cui_ctx *ui, float lw, const char *id, const char *label, bool *value,
                          bool disabled) {
    bool changed = false;
    char sid[128];
    snprintf(sid, sizeof sid, "###%s", id);
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = MV_LBL_GAP, .align = CUI_ALIGN_CENTER) {
        mv_label(ui, lw, label);
        if (cui_switch(ui, sid, value, .disabled = disabled)) changed = true;
    }
    return changed;
}

static void mv_row_textarea(cui_ctx *ui, float lw, const char *id, const char *label, char *buf,
                            size_t cap, const char *placeholder, float height, bool disabled) {
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = MV_LBL_GAP, .align = CUI_ALIGN_START) {
        mv_label_top(ui, lw, label);
        cui_box(ui, .width = CUI_GROW(1), .height = CUI_FIT) {
            cui_textarea(ui, id, buf, cap, .placeholder = placeholder, .disabled = disabled,
                         .height = height, .min_height = 48.0f, .width = CUI_FILL);
        }
    }
}

/* 证书文件行：文件夹按钮直接弹 Windows 系统文件对话框（GetOpenFileNameW）。
 * CUI 内置 cui_file_picker 是页面内浏览面板，在本页滚动/模态场景下不能正常
 * 选文件，因此不用它。filter 是 cui_app_file_dialog 约定的分号分隔扩展名
 * （如 "pem;crt;cer"），平台层会补上「所有文件 *.*」。 */
static void mv_row_file(cui_ctx *ui, float lw, const char *id, const char *label,
                        const char *placeholder, char *buf, size_t cap, bool disabled,
                        const char *dlg_title, const char *filter) {
    bool picked = false;
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = MV_LBL_GAP, .align = CUI_ALIGN_CENTER) {
        mv_label(ui, lw, label);
        cui_box(ui, .width = CUI_GROW(1), .height = CUI_FIT) {
            cui_input(ui, id, buf, cap, .placeholder = placeholder, .disabled = disabled,
                      .width = CUI_FILL);
        }
        /* 图标按钮的 ID 由 tooltip/图标推导：三行文件选择器会撞同一 ID，
         * 用各自输入框的 id 压一层作用域，保证点哪行开的是哪行的对话框。 */
        cui_push_id(ui, id);
        picked = cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .tooltip = "选择文件",
                                 .disabled = disabled, .variant = CUI_BUTTON_OUTLINE);
        cui_pop_id(ui);
    }
    if (picked && !disabled) {
        cui_file_dialog_opts o;
        memset(&o, 0, sizeof o);
        o.kind = CUI_FILE_OPEN;
        o.title = dlg_title;
        o.filter_name = "证书文件";
        o.filter = filter;
        char out[MV_FILE_CAP];
        out[0] = 0;
        /* app 传 NULL：平台层取当前应用并释放对话框期间过期的输入状态 */
        if (cui_app_file_dialog(NULL, &o, out, (int)sizeof out) && out[0]) {
            mv_str_copy(buf, cap, out);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 基础                                                                      */
/* ------------------------------------------------------------------------ */
static void mv_tab_basic(cui_ctx *ui, mv_session *s) {
    static const char *const base_labels[] = {
        "Client ID", "用户名", "密码", "ALPN", "SSL/TLS", "SSL 安全", "证书类型"
    };
    static const char *const cert_labels[] = { "CA 证书", "客户端证书", "客户端私钥" };
    mv_cfg *c = &s->cfg;
    bool dis = mv_session_is_active(s);
    bool tls = mv_scheme_is_tls(c->scheme);
    char id[96];
    /* 标题列宽取基础页与自签名证书区所有标题的最大值，两个网格左边缘一致 */
    float lw = mv_labels_max_w(ui, base_labels,
                               (int)(sizeof base_labels / sizeof base_labels[0]));
    float cw = mv_labels_max_w(ui, cert_labels,
                               (int)(sizeof cert_labels / sizeof cert_labels[0]));
    if (cw > lw) lw = cw;

    cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID, .columns = 2,
            .min_column_width = 240, .gap = 12, .align = CUI_ALIGN_STRETCH) {
        mv_pid(s, "b.clientid", id, sizeof id);
        (void)mv_row_input(ui, lw, id, "Client ID", c->client_id, sizeof c->client_id,
                           "留空自动生成", dis, false, true);
        mv_pid(s, "b.username", id, sizeof id);
        (void)mv_row_input(ui, lw, id, "用户名", c->username, sizeof c->username,
                           "可选", dis, false, true);
        mv_pid(s, "b.password", id, sizeof id);
        (void)mv_row_input(ui, lw, id, "密码", c->password, sizeof c->password,
                           "可选", dis, true, true);
        mv_pid(s, "b.alpn", id, sizeof id);
        (void)mv_row_input(ui, lw, id, "ALPN", c->alpn, sizeof c->alpn,
                           "如 mqtt, h2（逗号分隔）", dis || !tls, false, true);
        mv_pid(s, "b.ssl", id, sizeof id);
        {
            bool tls_val = tls;
            (void)mv_row_switch(ui, lw, id, "SSL/TLS", &tls_val, dis);
            if (tls_val != tls) c->scheme ^= 1;
            tls = mv_scheme_is_tls(c->scheme);
        }
        mv_pid(s, "b.verify", id, sizeof id);
        (void)mv_row_switch(ui, lw, id, "SSL 安全", &c->ssl_verify, dis || !tls);
        {
            static const char *const cert_items[MV_CERT_COUNT] = {
                "服务器证书（CA / 系统信任）", "自签名证书（指定 CA / 客户端证书）"
            };
            int sel = c->cert_type;
            if (sel < 0 || sel >= MV_CERT_COUNT) sel = MV_CERT_SERVER;
            mv_pid(s, "b.certtype", id, sizeof id);
            if (mv_row_select(ui, lw, id, "证书类型", cert_items, MV_CERT_COUNT, &sel, dis || !tls)) {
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
        cui_text(ui, "自签名证书：CA 留空时退回系统证书库，客户端证书与私钥需成对填写。",
                 .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID, .columns = 2,
                .min_column_width = 240, .gap = 12, .align = CUI_ALIGN_STRETCH) {
            mv_pid(s, "b.ca", id, sizeof id);
            mv_row_file(ui, lw, id, "CA 证书", "CA 证书 PEM 路径，如 C:\\certs\\ca.pem",
                        c->ca_file, sizeof c->ca_file, dis,
                        "选择 CA 证书", "pem;crt;cer;der");
            mv_pid(s, "b.cert", id, sizeof id);
            mv_row_file(ui, lw, id, "客户端证书", "客户端证书 PEM 路径（可选）",
                        c->cert_file, sizeof c->cert_file, dis,
                        "选择客户端证书", "pem;crt;cer");
            mv_pid(s, "b.key", id, sizeof id);
            mv_row_file(ui, lw, id, "客户端私钥", "客户端私钥 PEM 路径（可选）",
                        c->key_file, sizeof c->key_file, dis,
                        "选择客户端私钥", "pem;key");
        }
    }
}

/* ------------------------------------------------------------------------ */
/* 高级                                                                      */
/* ------------------------------------------------------------------------ */
static void mv_tab_advanced(cui_ctx *ui, mv_session *s) {
    static const char *const adv_labels[] = {
        "MQTT 版本", "连接超时时长", "Keep Alive", "自动重连", "重连周期", "Clean Start",
        "会话过期时间", "接收最大值", "最大数据包大小", "主题别名最大值",
        "请求响应信息", "请求失败信息"
    };
    mv_cfg *c = &s->cfg;
    bool dis = mv_session_is_active(s);
    bool v5 = c->mqtt_version == 5;
    char id[96];
    float lw = mv_labels_max_w(ui, adv_labels, (int)(sizeof adv_labels / sizeof adv_labels[0]));

    cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID, .columns = 2,
            .min_column_width = 240, .gap = 12, .align = CUI_ALIGN_STRETCH) {
        {
            static const char *const vers[3] = { "3.1", "3.1.1", "5.0" };
            int sel = c->mqtt_version == 3 ? 0 : (c->mqtt_version == 5 ? 2 : 1);
            mv_pid(s, "a.ver", id, sizeof id);
            if (mv_row_select(ui, lw, id, "MQTT 版本", vers, 3, &sel, dis)) {
                c->mqtt_version = sel == 0 ? 3 : (sel == 2 ? 5 : 4);
            }
        }
        {
            double v = (double)c->connect_timeout_s;
            mv_pid(s, "a.timeout", id, sizeof id);
            if (mv_row_number(ui, lw, id, "连接超时时长", &v, 1, 600, "秒", 0, 1, dis)) {
                c->connect_timeout_s = (int)(v + 0.5);
            }
        }
        {
            double v = (double)c->keepalive;
            mv_pid(s, "a.keepalive", id, sizeof id);
            if (mv_row_number(ui, lw, id, "Keep Alive", &v, 0, 65535, "秒", 0, 1, dis)) {
                c->keepalive = (int)(v + 0.5);
            }
        }
        mv_pid(s, "a.reconn_on", id, sizeof id);
        (void)mv_row_switch(ui, lw, id, "自动重连", &c->auto_reconnect, dis);
        {
            double v = (double)c->reconnect_period_ms;
            mv_pid(s, "a.reconn", id, sizeof id);
            if (mv_row_number(ui, lw, id, "重连周期", &v, 200, 3600000, "毫秒", 0, 1000,
                              dis || !c->auto_reconnect)) {
                c->reconnect_period_ms = (int)(v + 0.5);
            }
        }
        mv_pid(s, "a.clean", id, sizeof id);
        (void)mv_row_switch(ui, lw, id, "Clean Start", &c->clean_start, dis);
        {
            double v = (double)c->session_expiry;
            mv_pid(s, "a.expiry", id, sizeof id);
            if (mv_row_number(ui, lw, id, "会话过期时间", &v, 0, 4294967295.0, "秒", 0, 60,
                              dis || !v5)) {
                c->session_expiry = (uint32_t)(v < 0 ? 0 : v);
            }
        }
        {
            double v = (double)c->receive_max;
            mv_pid(s, "a.recvmax", id, sizeof id);
            if (mv_row_number(ui, lw, id, "接收最大值", &v, 0, 65535, "条", 0, 1, dis || !v5)) {
                c->receive_max = (int)(v + 0.5);
            }
        }
        {
            double v = (double)c->max_packet_size;
            mv_pid(s, "a.maxpkt", id, sizeof id);
            if (mv_row_number(ui, lw, id, "最大数据包大小", &v, 0, 268435455.0, "字节", 0, 1024,
                              dis || !v5)) {
                c->max_packet_size = (int)(v + 0.5);
            }
        }
        {
            double v = (double)c->topic_alias_max;
            mv_pid(s, "a.alias", id, sizeof id);
            if (mv_row_number(ui, lw, id, "主题别名最大值", &v, 0, 65535, "个", 0, 1, dis || !v5)) {
                c->topic_alias_max = (int)(v + 0.5);
            }
        }
        mv_pid(s, "a.rri", id, sizeof id);
        (void)mv_row_switch(ui, lw, id, "请求响应信息", &c->request_response_info, dis || !v5);
        mv_pid(s, "a.rpi", id, sizeof id);
        (void)mv_row_switch(ui, lw, id, "请求失败信息", &c->request_problem_info, dis || !v5);
    }
    if (!v5) {
        cui_text(ui, "会话过期时间、接收最大值、最大数据包大小、主题别名最大值与请求响应/失败信息为 MQTT 5.0 属性（0 = 不发送）；选择 5.0 后生效。",
                 .size = 12, .color = CUI_COLOR_TEXT_MUTED);
    } else {
        cui_text(ui, "以上 MQTT 5.0 属性在值为 0 或开关关闭时不随 CONNECT 发送。",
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
    static const char *const will_labels[] = { "遗嘱主题", "遗嘱 QoS", "保留标志", "遗嘱内容" };
    mv_cfg *c = &s->cfg;
    bool dis = mv_session_is_active(s);
    char id[96];
    float lw = mv_labels_max_w(ui, will_labels,
                               (int)(sizeof will_labels / sizeof will_labels[0]));

    cui_column(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8) {
        mv_pid(s, "w.topic", id, sizeof id);
        (void)mv_row_input(ui, lw, id, "遗嘱主题", c->will_topic, sizeof c->will_topic,
                           "如 devices/01/status（留空则不发送遗嘱）", dis, false, true);
        cui_box(ui, .width = CUI_FILL, .height = CUI_FIT, .dir = CUI_GRID, .columns = 2,
                .min_column_width = 240, .gap = 12, .align = CUI_ALIGN_STRETCH) {
            static const char *const qos_items[3] = { "QoS 0", "QoS 1", "QoS 2" };
            int sel = c->will_qos;
            if (sel < 0 || sel > 2) sel = 0;
            mv_pid(s, "w.qos", id, sizeof id);
            if (mv_row_select(ui, lw, id, "遗嘱 QoS", qos_items, 3, &sel, dis)) {
                c->will_qos = sel;
            }
            mv_pid(s, "w.retain_on", id, sizeof id);
            (void)mv_row_switch(ui, lw, id, "保留标志", &c->will_retain, dis);
        }
        mv_pid(s, "w.payload", id, sizeof id);
        mv_row_textarea(ui, lw, id, "遗嘱内容", c->will_payload, sizeof c->will_payload,
                        "遗嘱消息内容（UTF-8 文本）", 72.0f, dis);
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

    /* 页签区域最多占窗口高度的一半；实际高度按当前页签内容自适应
     * （内容少时收起空白，超出上限才出现内部滚动）。 */
    float max_h = win_h * 0.5f - 100.0f;
    if (max_h < 100.0f) max_h = 100.0f;
    if (max_h > 400.0f) max_h = 400.0f;
    int tab = s->param_tab;
    if (tab < 0 || tab >= MV_PTAB_COUNT) tab = MV_PTAB_BASIC;
    float body_h = s->param_h[tab] > 0.0f ? s->param_h[tab] + 3.0f : max_h;
    if (body_h > max_h) body_h = max_h;
    if (body_h < 48.0f) body_h = 48.0f;

    /* 卡片标题栏：齿轮（展开/收起）+ 连接行（协议/地址/连接/收藏）+ 箭头；
     * 点击空白、齿轮或箭头都展开/收起参数页签，栏内控件优先获得点击。 */
    cui_expandable_card(ui, "MQTT 参数", &s->params_open,
                        .icon = CUI_ICON_SETTINGS,
                        .header = mv_conn_header, .header_user = s) {
        int prev_tab = s->param_tab;
        cui_tabs(ui, tabs_id, tab_names, MV_PTAB_COUNT, &s->param_tab,
                 .size = CUI_SIZE_SM, .no_rule = true);
        if (s->param_tab < 0 || s->param_tab >= MV_PTAB_COUNT) s->param_tab = MV_PTAB_BASIC;
        if (s->param_tab != prev_tab) {
            tab = s->param_tab;
            body_h = s->param_h[tab] > 0.0f ? s->param_h[tab] + 3.0f : max_h;
            if (body_h > max_h) body_h = max_h;
            if (body_h < 48.0f) body_h = 48.0f;
        }
        snprintf(scroll_id, sizeof scroll_id, "mqtt.s%llu.pscroll.%d",
                 (unsigned long long)s->id, tab);
        char meas_id[96];
        snprintf(meas_id, sizeof meas_id, "mqtt.s%llu.pcontent.%d",
                 (unsigned long long)s->id, tab);
        cui_separator(ui);
        cui_scroll(ui, .id = scroll_id, .width = CUI_FILL, .height = CUI_PX(body_h), .gap = 0) {
            cui_box(ui, .id = meas_id, .width = CUI_FILL, .height = CUI_FIT, .gap = 8) {
                switch (tab) {
                    case MV_PTAB_ADVANCED: mv_tab_advanced(ui, s); break;
                    case MV_PTAB_PROPS: mv_tab_props(ui, s); break;
                    case MV_PTAB_WILL: mv_tab_will(ui, s); break;
                    case MV_PTAB_BASIC:
                    default: mv_tab_basic(ui, s); break;
                }
            }
        }
        cui_rect mr = cui_get_rect(ui, cui_make_id(ui, meas_id));
        if (mr.h > 0.0f && mr.w > 0.0f) s->param_h[tab] = mr.h;
    }
    (void)empty_id;
}
