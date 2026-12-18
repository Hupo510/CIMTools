/* ============================================================================
 *  mqttview_internal.h —— MQTT 页面内部共享头
 * ----------------------------------------------------------------------------
 *  只有 src/mqttview/ 下的 .c 才 include：会话配置/收藏存储、页面与会话状态、
 *  常量与跨文件函数原型。
 * ==========================================================================*/
#ifndef CIMTOOLS_MQTTVIEW_INTERNAL_H
#define CIMTOOLS_MQTTVIEW_INTERNAL_H

#include <cui/cui.h>
#include <cui/cui_icons.h>

#include "mqttview.h"
#include "appconfig.h"
#include "mqttx.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

/* ---- 容量上限 ------------------------------------------------------------ */
#define MV_MAX_TABS         12
#define MV_MAX_FAVS         64
#define MV_MAX_SUBS         64
#define MV_MAX_MSGS         200
#define MV_MAX_USER_PROPS   16
#define MV_ADDR_CAP         512
#define MV_HOST_CAP         256
#define MV_PATH_CAP         256
#define MV_ID_CAP           128
#define MV_USER_CAP         128
#define MV_PASS_CAP         128
#define MV_ALPN_CAP         128
#define MV_FILE_CAP         1024
#define MV_TOPIC_CAP        256
#define MV_WILL_CAP         8192
#define MV_SEND_CAP         (64 * 1024)
#define MV_MAX_SEND_HIST    20            /* 每会话发布负载历史条数（对照 MQTTX） */
#define MV_MAX_TOPIC_HIST   12            /* 每会话发布主题历史条数 */
#define MV_MSG_DATA_MAX     (256 * 1024)
#define MV_PREVIEW_CAP      640
#define MV_ERR_CAP          320
#define MV_NAME_CAP         128
#define MV_TIME_CAP         32

/* 连接协议：顺序与请求方式下拉一致：mqtt:// mqtts:// ws:// wss:// */
enum { MV_SCHEME_MQTT = 0, MV_SCHEME_MQTTS, MV_SCHEME_WS, MV_SCHEME_WSS, MV_SCHEME_COUNT };
/* 证书类型 */
enum { MV_CERT_SERVER = 0, MV_CERT_SELF = 1, MV_CERT_COUNT };
/* 发送负载格式（顺序与 MQTTX payloadTypeOptions 一致） */
enum {
    MV_FMT_PLAINTEXT = 0, MV_FMT_JSON, MV_FMT_BASE64, MV_FMT_HEX,
    MV_FMT_CBOR, MV_FMT_MSGPACK, MV_FMT_COUNT
};
/* 参数页签 */
enum { MV_PTAB_BASIC = 0, MV_PTAB_ADVANCED, MV_PTAB_PROPS, MV_PTAB_WILL, MV_PTAB_COUNT };
/* 会话连接状态 */
enum {
    MV_ST_DISCONNECTED = 0,
    MV_ST_CONNECTING,
    MV_ST_CONNECTED,
    MV_ST_DISCONNECTING,     /* 正在发 DISCONNECT（页面里基本即时完成） */
    MV_ST_RECONNECTING       /* 断线后等自动重连计时 */
};

typedef struct mv_cfg {
    int scheme;                          /* MV_SCHEME_* */
    char address[MV_ADDR_CAP];           /* host[:port][/path] */
    char client_id[MV_ID_CAP];
    char username[MV_USER_CAP];
    char password[MV_PASS_CAP];
    bool ssl_verify;                     /* SSL 安全：校验证书链与主机名 */
    char alpn[MV_ALPN_CAP];              /* 逗号分隔的 ALPN 协议名 */
    int cert_type;                       /* MV_CERT_* */
    char ca_file[MV_FILE_CAP];           /* 自签名证书：CA 证书文件 */
    char cert_file[MV_FILE_CAP];         /* 客户端证书（可选） */
    char key_file[MV_FILE_CAP];          /* 客户端私钥（可选） */
    int mqtt_version;                    /* 3 = 3.1, 4 = 3.1.1, 5 = 5.0 */
    int connect_timeout_s;               /* 连接超时（秒） */
    int keepalive;                       /* Keep Alive（秒） */
    bool auto_reconnect;
    int reconnect_period_ms;             /* 重连周期（毫秒） */
    bool clean_start;
    uint32_t session_expiry;             /* 会话过期时间（秒，MQTT5） */
    int receive_max;                     /* 接收最大值（0=不声明） */
    int max_packet_size;                 /* 最大数据包大小（0=不声明） */
    int topic_alias_max;                 /* 主题别名最大值（0=不声明） */
    bool request_response_info;          /* 请求响应信息（MQTT5） */
    bool request_problem_info;           /* 请求失败信息（MQTT5） */
    cui_kv_pair user_props[MV_MAX_USER_PROPS];
    int user_prop_count;
    char will_topic[MV_TOPIC_CAP];
    int will_qos;
    bool will_retain;
    char will_payload[MV_WILL_CAP];
} mv_cfg;

typedef struct mv_fav {
    int id;
    char name[MV_NAME_CAP];
    char saved_at[MV_TIME_CAP];
    mv_cfg cfg;
} mv_fav;

typedef struct mv_store {
    mv_fav favs[MV_MAX_FAVS];
    int fav_count;
    int next_id;
    int selected;                        /* 首页选中项，-1 无 */
    char err[256];
} mv_store;

typedef struct mv_sub {
    char topic[MV_TOPIC_CAP];
    int qos;                             /* 请求 QoS */
    int granted;                         /* 已授权 QoS（-1 等待中） */
    uint32_t count;                      /* 该订阅匹配到的消息数 */
} mv_sub;

typedef struct mv_msg {
    bool outgoing;
    bool retained;
    bool truncated;
    char topic[MV_TOPIC_CAP];
    int qos;
    char time[16];                       /* HH:MM:SS */
    char *data;
    size_t len;
    size_t cap;
    char preview[MV_PREVIEW_CAP];        /* 聊天气泡显示文本 */
} mv_msg;

typedef struct mv_session {
    bool used;
    uint64_t id;                         /* 稳定控件 id 用 */
    mqtt_page *page;
    mv_cfg cfg;

    int fav_id;                          /* 0 = 尚未收藏 */
    char fav_name[MV_NAME_CAP];          /* 收藏命名弹层：名称输入框 */
    unsigned fav_dlg_gen;                /* 命名弹层每次打开 +1，换新输入框 id 以重新 autofocus */
    bool fav_focus;                      /* 弹层刚打开那帧让输入框抢焦点 */
    bool cfg_dirty;                      /* 收藏后改过配置，提示可更新 */

    bool params_open;                    /* MQTT 参数卡片展开状态 */
    int param_tab;                       /* MV_PTAB_* */
    float param_h[MV_PTAB_COUNT];        /* 各页签内容实测高度：滚动区按内容自适应（上限半窗） */

    int state;                           /* MV_ST_* */
    mqttx_conn *conn;
    char err[MV_ERR_CAP];
    ULONGLONG connect_started_ms;
    ULONGLONG connected_at_ms;
    ULONGLONG reconnect_at_ms;
    int reconnect_attempts;
    bool ever_connected;

    /* 订阅 */
    mv_sub subs[MV_MAX_SUBS];
    int sub_count;
    char new_sub_topic[MV_TOPIC_CAP];
    int new_sub_qos;

    /* 消息 */
    mv_msg msgs[MV_MAX_MSGS];
    int msg_count;
    bool msg_scroll_bottom;
    bool msg_scroll_settle;

    /* 发送窗口 */
    char send_topic[MV_TOPIC_CAP];
    char send_payload[MV_SEND_CAP];
    int send_qos;
    bool send_retain;
    int send_format;                     /* MV_FMT_* */

    /* 发布 MQTT 5 属性（Meta 悬浮窗，对照 MQTTX MsgPublish） */
    cui_kv_pair send_props[MV_MAX_USER_PROPS];
    int send_prop_count;
    char send_content_type[MV_ID_CAP];
    bool send_pfi;                       /* 载荷格式指示器（开 = 发送 1） */
    uint32_t send_expiry;                /* 消息过期时间（秒），0 = 不发送 */
    int send_topic_alias;                /* 主题别名 0 = 不发送，1..65535 */
    char send_response_topic[MV_TOPIC_CAP];
    char send_corr_data[MV_ID_CAP];
    uint32_t send_sub_id;                /* 订阅标识符 0 = 不发送 */

    /* 发布负载历史（后退 / 前进） */
    char *send_hist[MV_MAX_SEND_HIST];
    int send_hist_fmt[MV_MAX_SEND_HIST];
    int send_hist_count;
    int send_hist_idx;                   /* 0..count-1；-1 = 无 */

    /* 发布主题历史（主题输入框右侧下拉选择） */
    char send_topic_hist[MV_MAX_TOPIC_HIST][MV_TOPIC_CAP];
    int send_topic_hist_count;

    /* 接收消息显示格式（MV_FMT_*；仅影响接收气泡的预览解码） */
    int recv_format;

} mv_session;

static inline bool mv_session_is_active(const mv_session *s) {
    return s && (s->state == MV_ST_CONNECTING || s->state == MV_ST_CONNECTED ||
                 s->state == MV_ST_DISCONNECTING || s->state == MV_ST_RECONNECTING);
}

struct mqtt_page {
    cui_ctx *ui;
    bool light;
    mqttx_client *client;
    void (*wake)(void *user);
    void *wake_user;

    mv_store store;

    mv_session slots[MV_MAX_TABS];
    uint64_t next_sess_id;

    int tab_order[MV_MAX_TABS + 1];      /* -1 = 首页；否则槽位下标 */
    int tab_count;
    int active_slot;                     /* -1 = 首页 */
};

/* ---- mv_common.c -------------------------------------------------------- */
void mv_str_copy(char *dst, size_t cap, const char *src);
const char *mv_scheme_name(int scheme);
const char *mv_scheme_tls_note(int scheme);
bool mv_scheme_is_tls(int scheme);
bool mv_scheme_is_ws(int scheme);
int mv_scheme_default_port(int scheme);
const char *mv_version_name(int ver);
bool mv_parse_address(const char *addr, int scheme, char *host, size_t host_cap,
                      int *port, char *path, size_t path_cap, char *err, size_t err_cap);
bool mv_topic_match(const char *filter, const char *topic);
void mv_fmt_time_now(char *out, size_t cap);
void mv_fmt_topic_line(char *out, size_t cap, const char *topic, size_t max_bytes);
void mv_msg_build_preview(mv_msg *m);
void mv_fmt_duration(int ms, char *out, size_t cap);
bool mv_valid_topic(const char *topic);
const char *mv_state_text(int state);
cui_tone mv_state_tone(int state);

/* ---- mv_store.c --------------------------------------------------------- */
void mv_cfg_init(mv_cfg *c);
void mv_store_init(mv_store *st);
bool mv_store_load(mv_store *st);
bool mv_store_save(mv_store *st);
int mv_store_find_id(const mv_store *st, int id);
/* name 非空时作为收藏名称写入（去首尾空白）；为 NULL 时更新已有收藏保留原名，
 * 新增收藏则使用默认名「协议+地址」。 */
int mv_store_upsert(mv_store *st, int *fav_id, const mv_cfg *cfg, const char *name);
void mv_store_remove(mv_store *st, int idx);
void mv_cfg_apply_defaults(mv_cfg *c);

/* ---- mv_page.c ---------------------------------------------------------- */
int mv_page_new_session(mqtt_page *p, const mv_cfg *src, int fav_id);
void mv_page_close_slot(mqtt_page *p, int slot);
void mv_tab_sync(mqtt_page *p);
int mv_tab_index(const mqtt_page *p, int slot);
void mv_tab_move(mqtt_page *p, int from, int to);
void mv_session_clear(mv_session *s);

/* ---- mv_home.c ---------------------------------------------------------- */
void mv_draw_home(cui_ctx *ui, mqtt_page *p);

/* ---- mv_params.c -------------------------------------------------------- */
void mv_draw_params_card(cui_ctx *ui, mqtt_page *p, mv_session *s, float win_h);
/* 参数卡片 / 发送 Meta 共用的紧凑表单行（左标题固定列宽 + 右控件） */
float mv_labels_max_w(cui_ctx *ui, const char *const *labels, int count);
void mv_label(cui_ctx *ui, float lw, const char *text);
bool mv_row_input(cui_ctx *ui, float lw, const char *id, const char *label, char *buf,
                  size_t cap, const char *placeholder, bool disabled, bool password,
                  bool clearable);
bool mv_row_select(cui_ctx *ui, float lw, const char *id, const char *label,
                   const char *const *items, int count, int *sel, bool disabled);
bool mv_row_number(cui_ctx *ui, float lw, const char *id, const char *label, double *v,
                   double min, double max, const char *suffix, int decimals, double step,
                   bool disabled);
bool mv_row_switch(cui_ctx *ui, float lw, const char *id, const char *label, bool *value,
                   bool disabled);

/* ---- mv_codec.c --------------------------------------------------------- */
const char *mv_payload_format_name(int fmt);
const char *mv_payload_placeholder(int fmt);
bool mv_payload_convert(int from, int to, const char *in, char *out, size_t out_cap,
                        char *err, size_t err_cap);
bool mv_payload_encode(int fmt, const char *text, unsigned char **out, size_t *out_len,
                       char *err, size_t err_cap);
/* 接收显示：按 fmt 解码字节为可读文本（JSON/CBOR/MsgPack 美化 JSON，Base64/Hex 编码回文本）。
 * 成功返回 malloc 字符串（调用方 free），失败返回 NULL 并在 err 说明。 */
char *mv_payload_decode_display(int fmt, const unsigned char *data, size_t len,
                                char *err, size_t err_cap);

/* ---- mv_session.c ------------------------------------------------------- */
void mv_draw_session(cui_ctx *ui, mqtt_page *p, int slot);
/* cui_expandable_card 自定义标题栏内容：协议/地址/连接按钮/收藏（与参数卡片同一行） */
void mv_conn_header(cui_ctx *ui, void *user);
void mv_session_tick(cui_ctx *ui, mqtt_page *p, mv_session *s);
void mv_session_on_event(void *user, mqttx_conn *conn, const mqttx_event *ev);
void mv_session_disconnect(mqtt_page *p, mv_session *s, bool user_initiated);
void mv_session_destroy(mqtt_page *p, mv_session *s);
void mv_session_add_msg(mv_session *s, bool outgoing, const char *topic,
                        const void *data, size_t len, int qos, bool retained);

#endif /* CIMTOOLS_MQTTVIEW_INTERNAL_H */
