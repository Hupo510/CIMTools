/*
 * toolview_internal.h —— 开发小工具页面的内部共享定义（仅 src/toolview/*.c 使用）
 */
#ifndef CIMTOOLS_TOOLVIEW_INTERNAL_H
#define CIMTOOLS_TOOLVIEW_INTERNAL_H

#include "toolview.h"

#include <stdint.h>
#include <stddef.h>
#include <time.h>

/* ------------------------------------------------------------------------ */
/* 工具列表                                                                  */
/* ------------------------------------------------------------------------ */

enum {
    TV_TOOL_ASCII = 0,   /* ASCII表 */
    TV_TOOL_CAP,         /* 标准电容表 */
    TV_TOOL_CRC,         /* CRC计算器 */
    TV_TOOL_RES,         /* 标准电阻表 */
    TV_TOOL_TIME,        /* 时间戳转换 */
    TV_TOOL_VOLT,        /* 分压器计算器 */
    TV_TOOL_COUNT
};

#define TV_TAB_MAX (TV_TOOL_COUNT + 1)

/* 编进 exe 的 PNG 资源 ID（与 assets/app.rc 一一对应） */
#define TV_RES_ASCII 101
#define TV_RES_CAP   102
#define TV_RES_CRC   103
#define TV_RES_RES   104
#define TV_RES_TIME  105
#define TV_RES_VOLT  106

typedef struct tv_tool_info {
    const char *name;        /* 工具页签 / 卡片标题 */
    const char *desc;        /* 卡片副标题 / 工具页说明 */
    int res_id;              /* assets/app.rc 中的 RCDATA 资源 ID */
} tv_tool_info;

extern const tv_tool_info tv_tools[TV_TOOL_COUNT];

/* ------------------------------------------------------------------------ */
/* 内置参考表（tv_tables.c）                                                 */
/* ------------------------------------------------------------------------ */

#define TV_ASCII_COUNT 256
#define TV_CAP_COLS    11
#define TV_CAP_ROWS    24
#define TV_CAPV_COLS   5
#define TV_CAPV_ROWS   17
#define TV_E_COUNT     6

typedef struct tv_ascii_row {
    const char *ch;          /* 控制字符缩写 / 可打印字符（0..255） */
    const char *html;        /* HTML 数字实体，如 &#65; */
    const char *esc;         /* 字符转义（控制字符）或 HTML 名称实体 */
    const char *desc;        /* 中文描述 */
} tv_ascii_row;

extern const tv_ascii_row tv_ascii_rows[TV_ASCII_COUNT];
extern const char *const tv_cap_head[TV_CAP_COLS];
extern const char tv_cap_values[TV_CAP_ROWS][TV_CAP_COLS][12];
extern const char *const tv_capv_head[TV_CAPV_COLS];
extern const char tv_capv_values[TV_CAPV_ROWS][TV_CAPV_COLS][12];
extern const int tv_e6[6];
extern const int tv_e12[12];
extern const int tv_e24[24];
extern const int tv_e48[48];
extern const int tv_e96[96];
extern const int tv_e192[192];
extern const int tv_e_counts[TV_E_COUNT];
extern const int *const tv_e_series[TV_E_COUNT];
extern const char *const tv_e_names[TV_E_COUNT];
extern const char *const tv_e_tol[TV_E_COUNT];

/* ------------------------------------------------------------------------ */
/* CRC 模型（tv_crc.c）                                                     */
/* ------------------------------------------------------------------------ */

#define TV_CRC_MODELS   16
#define TV_CRC_INPUT_CAP (16 * 1024)        /* 文本输入缓冲（16 KiB） */
#define TV_CRC_FILE_CAP  (512 * 1024)       /* 导入文件最大读取 512 KiB */
#define TV_CRC_PATH_CAP  520

typedef struct tv_crc_model {
    const char *label;       /* 下拉里显示的完整型号（含多项式） */
    int width;               /* 8 / 16 / 32 */
    uint32_t init, poly, xorout;
    bool refin, refout;
} tv_crc_model;

extern const tv_crc_model tv_crc_models[TV_CRC_MODELS];

typedef struct tv_crc_state {
    char input[TV_CRC_INPUT_CAP];
    int hex_mode;            /* 0 = ASCII 文本，1 = HEX */
    int model;               /* 0 = 自定义，1..15 preset */
    int width;               /* 自定义宽度 8 / 16 / 32 */
    char init_hex[16], poly_hex[16], xorout_hex[16];
    bool refin, refout;
    bool inited;
    char out_hex[48];
    char out_bin[80];
    char msg[192];
    bool msg_err;
    bool has_file;
    char file_name[192];
    unsigned char *file_data;
    size_t file_len;
} tv_crc_state;

/* ------------------------------------------------------------------------ */
/* 其他工具状态                                                              */
/* ------------------------------------------------------------------------ */

typedef struct tv_res_state {
    int tab;                 /* 0..5 = E6..E192 */
} tv_res_state;

typedef struct tv_time_state {
    bool inited;
    char ts[32];             /* 时间戳输入框（Unix 秒） */
    char text[40];           /* 北京时间输入框（YYYY-MM-DD HH:MM:SS） */
    bool ts_err;             /* 时间戳输入非法 */
    bool text_err;           /* 时间文本非法 */
    char now_ts[32];         /* 当前时间戳（只读） */
    char now_text[48];       /* 当前北京时间（只读） */
    time_t last_now;
} tv_time_state;

#define TV_MATCH_MAX 128

typedef struct tv_match {
    double r1, r2, acc;
} tv_match;

typedef struct tv_vol_state {
    bool inited;
    char vin[24], r1[24], r2[24], vout[24], rl[24];
    char r1r2[24], voutvin[24];
    char power[32];
    bool rl_used;
    tv_match matches[TV_MATCH_MAX];
    int match_count;
    int match_idx;
    int match_kind;          /* 1 = 按 R1/R2 匹配；2 = 按 Vout/Vin 匹配 */
    char msg[160];
    bool msg_err;
} tv_vol_state;

/* ------------------------------------------------------------------------ */
/* 页面状态                                                                  */
/* ------------------------------------------------------------------------ */

struct tv_page {
    cui_ctx *ui;
    bool light;
    int active_tool;                     /* -1 = 首页，否则 TV_TOOL_* */
    bool open[TV_TOOL_COUNT];
    bool inited[TV_TOOL_COUNT];
    int order[TV_TOOL_COUNT];            /* 已打开工具页签顺序 */
    int order_count;
    cui_texture icons[TV_TOOL_COUNT];
    int icon_w[TV_TOOL_COUNT], icon_h[TV_TOOL_COUNT];
    char ascii_filter[64];
    tv_crc_state crc;
    tv_res_state res;
    tv_time_state tm;
    tv_vol_state vol;
};

/* ---- tv_page.c ---------------------------------------------------------- */
void tv_open_tool(tv_page *p, int tool);
void tv_close_tool(tv_page *p, int tool);
void tv_init_tool(tv_page *p, int tool);
void tv_draw_tool_header(cui_ctx *ui, tv_page *p, int tool);
void tv_format_size(double v, const char *unit, char *out, size_t cap);

/* ---- tv_home.c ---------------------------------------------------------- */
void tv_draw_home(cui_ctx *ui, tv_page *p);

/* ---- tv_ref.c ----------------------------------------------------------- */
void tv_draw_ascii(cui_ctx *ui, tv_page *p);
void tv_draw_cap(cui_ctx *ui, tv_page *p);
void tv_draw_res(cui_ctx *ui, tv_page *p);

/* ---- tv_crc.c ----------------------------------------------------------- */
void tv_crc_free_file(tv_crc_state *st);
void tv_crc_draw(cui_ctx *ui, tv_page *p);

/* ---- tv_time.c ---------------------------------------------------------- */
void tv_time_tick(tv_page *p);
void tv_time_draw(cui_ctx *ui, tv_page *p);

/* ---- tv_voltage.c ------------------------------------------------------- */
void tv_voltage_draw(cui_ctx *ui, tv_page *p);

#endif /* CIMTOOLS_TOOLVIEW_INTERNAL_H */
