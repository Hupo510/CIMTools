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
    TV_TOOL_HEX,         /* HEX / ASCII 转换 */
    TV_TOOL_BASE64,      /* Base64 编解码 */
    TV_TOOL_AES,         /* AES 加解密 */
    TV_TOOL_GHACCEL,     /* github加速器 */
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
#define TV_RES_VOLT_BG 107   /* 分压器电路图背景 PNG */
#define TV_RES_HEX   108     /* HEX/ASCII 转换图标 PNG */
#define TV_RES_BASE64 109    /* Base64 编解码图标 PNG */
#define TV_RES_AES    110    /* AES 加解密图标 PNG */
#define TV_RES_GHACCEL 111   /* github加速器图标 PNG（取自 GithubProxy/assets/icon.png） */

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
extern const int tv_vol_serie[192];   /* voltage_divider.py ResSerie.SERIE */
extern const int tv_e_counts[TV_E_COUNT];
extern const int *const tv_e_series[TV_E_COUNT];
extern const char *const tv_e_names[TV_E_COUNT];
extern const char *const tv_e_tol[TV_E_COUNT];

/* 标准电阻表六列合并单元格（192 行，对应 tktools/res_serie.py 的 HTML 表格） */
#define TV_RES_ROWS  192
#define TV_RES_COLS  6
#define TV_RES_CELL_COUNT 378
typedef struct tv_res_cell {
    unsigned char col;       /* 0..5: E6/E12/E24/E48/E96/E192 */
    unsigned char row;       /* 起始行 0..191 */
    unsigned char span;      /* 合并行数（1..34） */
    char value[4];           /* 三位基准值，如 "100" */
} tv_res_cell;
extern const tv_res_cell tv_res_cells[TV_RES_CELL_COUNT];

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

#define TV_TZ_COUNT 16

typedef struct tv_time_state {
    bool inited;
    int ts_unit;             /* 0 = 秒 (s)，1 = 毫秒 (ms) */
    int tz;                  /* 时区索引（tv_time.c 的 k_tzones） */
    char ts[48];             /* 时间戳输入框 */
    char text[48];           /* 日期时间输入框（YYYY-MM-DD HH:MM:SS[.fff]） */
    bool ts_err;             /* 时间戳输入非法 */
    bool text_err;           /* 日期时间输入非法 */
    char result_text[64];    /* 时间戳 → 日期时间 结果 */
    char result_sec[32];     /* 日期时间 → 时间戳 结果（秒） */
    char result_ms[32];      /* 日期时间 → 时间戳 结果（毫秒） */
    bool has_result_text;
    bool has_result_ts;
    char now_sec[32];        /* 当前时间戳（秒，只读） */
    char now_ms[32];         /* 当前时间戳（毫秒，只读） */
    char now_text[64];       /* 当前时区日期时间（只读） */
    long long last_now_ms;
} tv_time_state;

#define TV_HEX_INPUT_CAP   (8 * 1024)
#define TV_HEX_OUTPUT_CAP  (TV_HEX_INPUT_CAP * 3 + 1)

typedef struct tv_hex_state {
    bool inited;
    int mode;                /* 0 = 智能识别，1 = HEX→ASCII，2 = ASCII→HEX */
    int encoding;            /* 字符编码索引（0 = UTF-8 默认，见 src/char_encoding.h） */
    bool upper;              /* HEX 输出大写（默认开） */
    bool spaced;             /* HEX 输出带空格（默认开） */
    bool escape;             /* 控制字符显示为转义符（默认关） */
    char input[TV_HEX_INPUT_CAP];
    char output[TV_HEX_OUTPUT_CAP];
    char decoded[TV_HEX_OUTPUT_CAP];  /* HEX 字节经 libiconv 解码出的 UTF-8 文本 */
    char mode_label[64];     /* 当前模式徽标 */
    char in_status[192];
    char out_status[256];
    bool in_err, out_err;
} tv_hex_state;

/* ---- Base64 编解码工具（tv_base64.c） ----------------------------------- */
#define TV_B64_INPUT_CAP   (16 * 1024)
#define TV_B64_BYTES_CAP   (TV_B64_INPUT_CAP * 2 + 16)   /* ASCII 按 UTF-16 编码最多 2 倍 */
#define TV_B64_TEXT_CAP    (TV_B64_BYTES_CAP * 2 + 16)   /* iconv 解码 UTF-8 最多约 2 倍 */
#define TV_B64_OUTPUT_CAP  (TV_B64_BYTES_CAP * 3 + 1)    /* HEX 带空格（每字节 3 字符） */

typedef struct tv_b64_state {
    bool inited;
    int in_mode;             /* 0 自动、1 ASCII、2 Hex、3 Base64 */
    int out_mode;            /* 0 自动、1 ASCII、2 Hex（cui_hex_view）、3 Base64 */
    int encoding;            /* 字符编码索引（共享 char_encoding，默认 UTF-8） */
    bool upper;              /* HEX 输出大写（默认开） */
    bool spaced;             /* HEX 输出带空格（默认开） */
    bool escape;             /* 控制字符显示为转义符（默认关） */
    int resolved_in;         /* 实际输入解析方式：1 ASCII、2 Hex、3 Base64 */
    int resolved_out;        /* 实际输出显示：1 ASCII、2 Hex（cui_hex_view）、3 Base64 */
    char input[TV_B64_INPUT_CAP];
    uint8_t bytes[TV_B64_BYTES_CAP];
    size_t nbytes;
    char text[TV_B64_TEXT_CAP];      /* 按编码解码出的 UTF-8 文本 */
    size_t text_len;
    char output[TV_B64_OUTPUT_CAP];  /* ASCII/Base64 文本；Hex 视图时保留 HEX 供复制 */
    char in_label[80];               /* 当前输入解析格式标注 */
    char out_label[80];              /* 当前输出显示格式标注 */
    char in_status[192];
    char out_status[256];
    bool in_err, out_err;
    bool has_bytes;
    cui_hex_selection hex_sel;       /* Hex（cui_hex_view）模式选区 */
} tv_b64_state;

/* ---- AES 加解密工具（tv_aes.c） ---------------------------------------- */
#define TV_AES_KEY_HEX_CAP 128
#define TV_AES_IV_HEX_CAP  64
#define TV_AES_INPUT_CAP   (16 * 1024)
#define TV_AES_BYTES_CAP   (TV_AES_INPUT_CAP * 2 + 64)     /* 输入解析/按编码编码后的字节 */
#define TV_AES_CIPHER_CAP  (TV_AES_BYTES_CAP + 32)         /* PKCS7 最多补一块 */
#define TV_AES_TEXT_CAP    (TV_AES_CIPHER_CAP * 2 + 16)    /* iconv 解码 UTF-8 */
#define TV_AES_OUTPUT_CAP  (TV_AES_CIPHER_CAP * 3 + 1)     /* HEX 带空格（每字节 3 字符） */

typedef struct tv_aes_state {
    bool inited;
    int op;                  /* 0 加密、1 解密 */
    int mode;                /* 0 CBC、1 ECB、2 CTR、3 CFB、4 OFB */
    bool padding;            /* PKCS7 填充（仅 CBC/ECB 块模式有效，默认开） */
    int in_mode;             /* 0 自动、1 ASCII、2 Hex、3 Base64 */
    int out_mode;            /* 0 自动、1 ASCII、2 Hex（cui_hex_view）、3 Base64 */
    int encoding;            /* 字符编码索引（共享 char_encoding，默认 UTF-8） */
    bool upper;              /* HEX 输出大写（默认开） */
    bool spaced;             /* HEX 输出带空格（默认开） */
    bool escape;             /* 控制字符显示为转义符（默认关） */
    int resolved_in;         /* 1 ASCII、2 Hex、3 Base64 */
    int resolved_out;        /* 1 ASCII、2 Hex（cui_hex_view）、3 Base64 */
    char key_hex[TV_AES_KEY_HEX_CAP];   /* 密钥 HEX（16/24/32 字节） */
    char iv_hex[TV_AES_IV_HEX_CAP];     /* IV HEX（16 字节，ECB 不使用） */
    char input[TV_AES_INPUT_CAP];
    uint8_t bytes[TV_AES_BYTES_CAP];    /* 输入按格式解析出的字节 */
    size_t nbytes;
    uint8_t work[TV_AES_BYTES_CAP + 16];/* 填充分组缓冲 */
    uint8_t cipher[TV_AES_CIPHER_CAP];  /* 加密/解密结果字节 */
    size_t cipher_len;
    bool has_result;
    char text[TV_AES_TEXT_CAP];         /* 按编码解码出的 UTF-8 文本 */
    size_t text_len;
    char output[TV_AES_OUTPUT_CAP];     /* ASCII/Base64 文本；Hex 视图时保留 HEX 供复制 */
    char in_label[80];                  /* 当前输入格式标注 */
    char out_label[80];                 /* 当前输出显示标注 */
    char param_status[192];             /* 密钥/IV/模式 状态或错误 */
    bool param_err;
    char in_status[192];
    char out_status[256];
    bool in_err, out_err;
    cui_hex_selection hex_sel;
} tv_aes_state;

#define TV_MATCH_MAX 192

typedef struct tv_match {
    double r1, r2, acc;
} tv_match;

typedef struct tv_vol_state {
    bool inited;
    char vin[24], r1[24], r2[24], vout[24], rl[24];
    char r1r2[24], voutvin[24];
    char power[32];
    bool rl_used;
    unsigned dirty;          /* 输入框用户改动但尚未提交（Enter/失焦/点别处）的字段位 */
    cui_rect field_rect[7];  /* 7 个输入框最近一帧矩形（判断点击是否离开该输入框） */
    tv_match matches[TV_MATCH_MAX];
    int match_count;
    int match_idx;
    int match_kind;          /* 1 = 按 R1/R2 匹配；2 = 按 Vout/Vin 匹配 */
    double match_target;     /* 匹配时的目标比例（R1/R2 或 Vout/Vin） */
    double match_rl;         /* 匹配时的负载电阻（match_kind == 2 且启用时） */
    bool match_rl_used;      /* 匹配时是否启用 RL */
    char match_label[80];    /* 目标说明（结果列表表头显示） */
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
    cui_texture voltage_bg;              /* 分压器电路图背景（RCDATA 107） */
    int voltage_bg_w, voltage_bg_h;
    char ascii_filter[64];
    tv_crc_state crc;
    tv_res_state res;
    tv_time_state tm;
    tv_vol_state vol;
    tv_hex_state hex;
    tv_b64_state b64;
    tv_aes_state aes;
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

/* ---- tv_hex.c ----------------------------------------------------------- */
void tv_hex_draw(cui_ctx *ui, tv_page *p);

/* ---- tv_base64.c -------------------------------------------------------- */
void tv_base64_draw(cui_ctx *ui, tv_page *p);

/* ---- tv_aes.c ----------------------------------------------------------- */
void tv_aes_draw(cui_ctx *ui, tv_page *p);

/* ---- tv_ghaccel.c ------------------------------------------------------- */
void tv_ghaccel_draw(cui_ctx *ui, tv_page *p);

#endif /* CIMTOOLS_TOOLVIEW_INTERNAL_H */
