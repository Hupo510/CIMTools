/* ============================================================================
 *  httpview_internal.h —— HTTP 页面内部共享头
 * ----------------------------------------------------------------------------
 *  只有 src/httpview/ 下的 .c 才 include：页面状态（http_page、hv_request、
 *  hv_spec、hv_store）、常量与跨文件函数原型。
 * ==========================================================================*/
#ifndef CIMTOOLS_HTTPVIEW_INTERNAL_H
#define CIMTOOLS_HTTPVIEW_INTERNAL_H

#include <cui/cui.h>
#include <cui/cui_icons.h>

#include "httpview.h"
#include "appconfig.h"
#include "httpx.h"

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
#define HV_MAX_TABS        12            /* 最多同时打开 12 个请求页（另有首页） */
#define HV_MAX_FAVORITES   64            /* request.json 里最多保存 64 个收藏接口 */
#define HV_URL_CAP         2048
#define HV_BODY_CAP        (64 * 1024)   /* 请求体编辑缓冲（每页 64 KiB） */
#define HV_MAX_BODY_FIELDS 16            /* form-data / urlencoded 字段上限 */
#define HV_GQL_VARS_CAP    4096          /* GraphQL variables 编辑缓冲 */
#define HV_FILE_PATH_CAP   520           /* binary 请求体文件路径 */
#define HV_BINARY_MAX      (32u * 1024u * 1024u) /* 二进制请求体最大 32 MiB */
#define HV_BINARY_PREVIEW  (64u * 1024u) /* Content 预览最多读 64 KiB 二进制 */
#define HV_MAX_PARAMS      24
#define HV_MAX_HEADERS     32
#define HV_AUTH_CAP        512
#define HV_RESP_HDR_CAP    64            /* 展示用响应头条数上限 */
#define HV_EP_PARAMS       10            /* API Explorer 展开一个接口最多列几条参数 */
#define HV_JSON_VIEW_MAX   (512 * 1024)  /* 超过就改用代码编辑器，避免每帧解析大树 */
#define HV_MD_VIEW_MAX     (256 * 1024)

/* 请求体类型（顺序即 Body 页签的单选顺序，对齐 Postman） */
enum {
    HV_BODY_NONE = 0,
    HV_BODY_FORM_DATA,      /* multipart/form-data：字段列表 */
    HV_BODY_URLENCODED,     /* application/x-www-form-urlencoded：字段列表 */
    HV_BODY_RAW,            /* 原始文本 + 子格式（raw_lang 决定 Content-Type） */
    HV_BODY_BINARY,         /* 单个本地文件，application/octet-stream */
    HV_BODY_GRAPHQL,        /* GraphQL query + variables，包成 JSON */
    HV_BODY_COUNT
};
/* raw 子格式（顺序即格式下拉顺序） */
enum { HV_RAW_TEXT = 0, HV_RAW_JSON, HV_RAW_XML, HV_RAW_HTML, HV_RAW_JAVASCRIPT, HV_RAW_COUNT };
/* 认证方式 */
enum { HV_AUTH_NONE = 0, HV_AUTH_BEARER, HV_AUTH_BASIC, HV_AUTH_APIKEY, HV_AUTH_COUNT };
/* 请求页中段页签 */
enum { HV_RTAB_PARAMS = 0, HV_RTAB_AUTH, HV_RTAB_HEADERS, HV_RTAB_BODY, HV_RTAB_OPTIONS, HV_RTAB_CONTENT, HV_RTAB_COUNT };
/* 响应页签 */
enum { HV_RESP_BODY = 0, HV_RESP_HEADERS, HV_RESP_CONTENT, HV_RESP_COUNT };

/* 响应体查看方式（0 = 自动检测，其余是手动覆盖） */
typedef enum hv_view_mode {
    HV_VIEW_AUTO = 0,
    HV_VIEW_JSON,
    HV_VIEW_MARKDOWN,
    HV_VIEW_CODE,
    HV_VIEW_HEX,
    HV_VIEW_IMAGE,
    HV_VIEW_TEXT,
    HV_VIEW_COUNT
} hv_view_mode;

/* ---- 请求规格（请求页与收藏共用） --------------------------------------- */
typedef struct hv_spec {
    int method;                             /* CUI_HTTP_* (0..6) */
    char url[HV_URL_CAP];
    cui_kv_pair params[HV_MAX_PARAMS];
    int param_count;
    cui_kv_pair headers[HV_MAX_HEADERS];
    int header_count;
    int auth_kind;                          /* HV_AUTH_* */
    char auth_a[HV_AUTH_CAP];               /* Bearer token / Basic 用户名 / API Key 键名 */
    char auth_b[HV_AUTH_CAP];               /* Basic 密码 / API Key 值 */
    char auth_in[16];                       /* API Key 位置："header" / "query" */
    int body_kind;                          /* HV_BODY_* */
    int raw_lang;                           /* HV_RAW_*，body_kind == HV_BODY_RAW 时的子格式 */
    char *body;                             /* NUL 结尾；容量见 body_cap（raw/GraphQL query） */
    size_t body_cap;
    cui_kv_pair body_fields[HV_MAX_BODY_FIELDS];
    int body_field_count;                   /* form-data / urlencoded 字段数 */
    char body_file[HV_FILE_PATH_CAP];       /* binary 请求体文件路径（UTF-8） */
    char gql_vars[HV_GQL_VARS_CAP];         /* GraphQL variables（JSON 文本） */
    char timeout_text[16];                  /* Options 页签里的超时输入框文本（毫秒） */
    int timeout_ms;
    bool follow;                            /* 跟随 3xx */
    bool verify;                            /* 校验 TLS 证书 */
} hv_spec;

typedef struct hv_favorite {
    int id;
    char name[128];
    char tag[64];
    hv_spec spec;
} hv_favorite;

typedef struct hv_store {
    hv_favorite favs[HV_MAX_FAVORITES];
    int fav_count;
    int next_id;
    int selected;                           /* API Explorer 选中的收藏下标，-1 无 */
    char err[256];                          /* 最近一次读写错误（空 = 无） */
} hv_store;

/* ---- 一个请求页 ---------------------------------------------------------- */
typedef struct hv_request {
    bool used;
    bool closing;                           /* 标签已关、正在等取消回调；槽位暂不复用 */
    bool pending;                           /* 有请求在 httpx（含已取消未回调） */
    httpx_req *in_flight;
    uint64_t id;                            /* 单调递增，用来生成稳定的控件 id */
    cui_ctx *ui;
    struct http_page *owner;
    hv_spec spec;

    int fav_id;                             /* 来自/已收藏的收藏 id，0 = 未收藏 */
    bool body_file_dlg;                     /* binary 的选文件对话框是否打开 */
    int req_tab;                            /* HV_RTAB_* */
    int resp_tab;                           /* HV_RESP_* */
    int body_view;                          /* hv_view_mode；HV_VIEW_AUTO = 自动 */

    bool loading;
    ULONGLONG started_ms;
    bool has_response;
    int resp_status;
    double resp_seconds;
    size_t resp_bytes;
    char resp_err[256];
    char resp_ctype[160];
    char resp_status_line[256];
    cui_kv_pair resp_hdr[HV_RESP_HDR_CAP];
    int resp_hdr_count;

    char *resp_body;                        /* NUL 结尾（二进制安全靠 resp_body_len） */
    size_t resp_body_len;
    char *resp_heads;
    size_t resp_heads_len;
    unsigned resp_gen;                      /* 响应代号：更换响应时 +1，用于刷新控件状态 */

    /* 自动格式检测缓存（每个响应只算一次；jansson 解析不便宜） */
    unsigned view_gen;
    int auto_mode;
    const char *auto_lang;
    char auto_label[48];

    cui_hex_selection hex_sel;
    cui_texture img_tex;
    int img_w, img_h;
    bool img_tried;
    bool img_ok;
} hv_request;

/* ---- 页面状态 ------------------------------------------------------------ */
struct http_page {
    cui_ctx *ui;
    bool light;
    httpx_client *client;
    void (*wake)(void *user);
    void *wake_user;

    hv_store store;

    hv_request slots[HV_MAX_TABS];
    uint64_t next_req_id;

    int tab_order[HV_MAX_TABS + 1];         /* -1 = 首页；否则槽位下标 */
    int tab_count;
    int active_slot;                        /* -1 = 首页 */

    /* API Explorer 每帧从这里取端点描述（数组内指针指向这些缓冲） */
    cui_api_endpoint home_eps[HV_MAX_FAVORITES];
    cui_api_param home_ep_params[HV_MAX_FAVORITES][HV_EP_PARAMS];
    char home_ep_tag[HV_MAX_FAVORITES][64];
    char home_ep_path[HV_MAX_FAVORITES][256];
    char home_ep_summary[HV_MAX_FAVORITES][192];
    char home_ep_method[HV_MAX_FAVORITES][12];
    char home_ep_pname[HV_MAX_FAVORITES][HV_EP_PARAMS][48];
    char home_ep_ptype[HV_MAX_FAVORITES][HV_EP_PARAMS][24];
    char home_ep_pin[HV_MAX_FAVORITES][HV_EP_PARAMS][16];
    char home_ep_pdesc[HV_MAX_FAVORITES][HV_EP_PARAMS][160];

    bool store_dirty;                       /* 选中项变了，攒到 tick 写盘 */
    ULONGLONG dirty_at;

    /* Content 页签的原始报文缓冲（请求/响应页签共用，按需扩容） */
    char *raw_buf;
    size_t raw_cap;
};

/* ---- hv_store.c：规格与 request.json ------------------------------------ */
void hv_spec_init(hv_spec *s);
/* 深拷贝：body_cap > 0 时总是分配可写缓冲（至少 body_cap 字节）；body_cap == 0
 * 时按源字符串实际长度分配（无 body 则为 NULL）。目标需未初始化或已释放。 */
bool hv_spec_copy(hv_spec *dst, const hv_spec *src, size_t body_cap);
void hv_spec_free(hv_spec *s);
const char *hv_spec_body(const hv_spec *s);
const char *hv_auth_in_str(const hv_spec *s);

void hv_store_init(hv_store *st);
bool hv_store_load(hv_store *st);
bool hv_store_save(hv_store *st);
int hv_store_find_id(const hv_store *st, int id);
int hv_store_add(hv_store *st, const hv_spec *spec, const char *name, const char *tag);
int hv_store_update_or_add(hv_store *st, int *fav_id, const hv_spec *spec,
                          const char *name, const char *tag);
void hv_store_remove(hv_store *st, int idx);

/* ---- hv_common.c -------------------------------------------------------- */
void hv_str_copy(char *dst, size_t cap, const char *src);
bool hv_str_ieq(const char *a, const char *b);
bool hv_str_istarts(const char *s, const char *prefix);
bool hv_str_icontains(const char *s, const char *needle);
size_t hv_b64_encode(const unsigned char *in, size_t n, char *out, size_t cap);
bool hv_url_append_query(char *url, size_t cap, const char *key, const char *val);
void hv_fmt_bytes(size_t v, char *out, size_t cap);
void hv_request_label(const hv_request *req, char *out, size_t cap);
void hv_auto_name_tag(const hv_spec *spec, char *name, size_t name_cap,
                      char *tag, size_t tag_cap);
int hv_parse_timeout(const hv_spec *spec);
char *hv_raw_buf(http_page *p, size_t need, size_t *cap_out);
bool hv_url_encode_append(char *out, size_t cap, size_t *len, const char *s);
bool hv_file_info(const char *utf8_path, size_t *size_out, char *err, size_t err_cap);
char *hv_read_file(const char *utf8_path, size_t max_read, size_t *read_out,
                   size_t *full_out, char *err, size_t err_cap);

/* ---- hv_page.c ---------------------------------------------------------- */
int hv_page_new_request(http_page *p, const hv_spec *src, int fav_id);
void hv_page_close_slot(http_page *p, int slot);
void hv_tab_sync(http_page *p);
int hv_tab_index(const http_page *p, int slot);
void hv_tab_move(http_page *p, int from, int to);
void hv_page_on_done(void *user, httpx_req *hreq, const httpx_result *res);

/* ---- hv_home.c ---------------------------------------------------------- */
void hv_draw_home(cui_ctx *ui, http_page *p);

/* ---- hv_request.c ------------------------------------------------------- */
void hv_draw_request(cui_ctx *ui, http_page *p, int slot);
void hv_req_send(http_page *p, hv_request *req);
void hv_req_cancel(http_page *p, hv_request *req);

/* ---- hv_response.c ------------------------------------------------------ */
void hv_resp_clear(http_page *p, hv_request *req);
void hv_resp_apply(http_page *p, hv_request *req, const httpx_result *res);
void hv_resp_parse_headers(hv_request *req);
void hv_draw_response(cui_ctx *ui, http_page *p, hv_request *req, int slot, float mid_h);

#endif /* CIMTOOLS_HTTPVIEW_INTERNAL_H */
