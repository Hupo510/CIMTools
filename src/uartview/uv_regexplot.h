/* ============================================================================
 *  uv_regexplot.h —— 串口页「正则绘图」页签的内部状态与接口
 * ----------------------------------------------------------------------------
 *  功能面板第 5 个页签：用 PCRE2 正则逐行匹配串口原始接收流，按捕获组提取数值，
 *  交给 widget/cui_line_plot.c 画折线图。X 轴可选 index（样本序号）或 time
 *  （每行到达的本地时间）。正则、历史、X 轴模式与各捕获组的名称/单位/启用状态
 *  都保存在这里；历史落在 appconfig（state.json 的 uart.regex_plot）。
 *
 *  线程约定：收包线程只往环形缓冲写字节，匹配与绘图全在 UI 线程（uv_port_drain
 *  把字节交过来时喂进 uv_rp_feed；预览编译、正则测试与超时刷半行在 uv_rp_tick）。
 *  pcre2 指针在头里留成 void*，免得这份内部头把 pcre2.h 带到每个页面文件里。
 * ==========================================================================*/
#ifndef CIMTOOLS_UV_REGEXPLOT_H
#define CIMTOOLS_UV_REGEXPLOT_H

#include <cui/cui.h>
#include "cui_line_plot.h"
#include "appconfig.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct uv_port;

#define UV_RP_MAX_GROUPS   CIM_CONFIG_RP_GROUPS   /* 必须等于 CUI_LINE_PLOT_MAX_SERIES */
#define UV_RP_PATTERN_CAP  CIM_CONFIG_RP_PATTERN_CAP
#define UV_RP_TEST_CAP     2048                   /* 测试文本缓冲 */
#define UV_RP_LINE_CAP     1024                   /* 单行原始数据缓冲 */
#define UV_RP_TEST_MATCHES 64                     /* 测试时保留的匹配数 */
#define UV_RP_MAX_POINTS   100000                 /* 图表保留的最大点数 */

/* 一条测试匹配：整段与每个捕获组在测试文本里的字节区间，-1 = 未参与。 */
typedef struct uv_rp_test_match {
    int start, end;
    int gs[UV_RP_MAX_GROUPS + 1];   /* 0 = 整段匹配，1..N = 捕获组 */
    int ge[UV_RP_MAX_GROUPS + 1];
} uv_rp_test_match;

typedef struct uv_rp_state {
    bool initialized;
    /* ---- 用户可编辑的设置（运行中冻结） ---- */
    char pattern[UV_RP_PATTERN_CAP];
    int x_mode;                       /* CUI_LINE_PLOT_X_INDEX / CUI_LINE_PLOT_X_TIME */
    int flags;                        /* CUI_REGEX_ICASE | MULTILINE | DOTALL */
    cim_rp_group groups[UV_RP_MAX_GROUPS];
    int group_count;                  /* 当前编译出来的可配置组数（<= UV_RP_MAX_GROUPS） */
    char test_text[UV_RP_TEST_CAP];   /* 设置面板里的测试文本（仅会话内） */
    bool settings_open;               /* 设置面板展开（与图表占用同一块空间） */
    bool running;
    bool pending_start;               /* 运行按钮已点，等下一帧 tick 编译后启动 */
    bool dirty;                       /* 设置变化：tick 刷新测试并清掉旧图 */

    /* ---- 编译结果（预览测试与运行共用） ---- */
    void *code;                       /* pcre2_code* */
    void *match_data;                 /* pcre2_match_data* */
    void *match_ctx;                  /* pcre2_match_context* */
    char compiled_pattern[UV_RP_PATTERN_CAP];
    int compiled_flags;
    bool compiled_once;
    bool compile_ok;                  /* 非空正则且编译成功 */
    int compile_offset;
    char compile_error[128];
    int capture_count;                /* 正则里的捕获组总数（可能大于 8） */
    char regex_names[UV_RP_MAX_GROUPS][32];  /* (?<name>...) 提供的默认组名 */

    /* ---- 测试快照（tick 计算，draw 只读） ---- */
    unsigned int test_sig;
    bool test_done;
    int test_count;
    bool test_more;
    uv_rp_test_match tests[UV_RP_TEST_MATCHES];
    cui_text_mark *marks;             /* 高亮区间数组（容量 mark_cap） */
    int mark_count, mark_cap;

    /* ---- 运行期：行缓冲与匹配 ---- */
    char line[UV_RP_LINE_CAP];
    size_t line_len;
    unsigned long long line_since;    /* 行缓冲最后一次收到字节的时刻 */
    unsigned long long points;        /* 已追加的样本点 */
    unsigned long long matched_lines; /* 有数值输出的匹配行数 */

    /* ---- 折线图 ---- */
    cui_line_plot plot;
    bool plot_ready;
    int series_count;
    int series_group[UV_RP_MAX_GROUPS];   /* 曲线下标 -> 捕获组下标（0 起） */
} uv_rp_state;

/* 槽位分配时调：清零状态并从最近一条历史恢复设置。 */
void uv_rp_init(struct uv_port *a);
/* 关闭端口/销毁页面时调：停匹配、释放图表/编译对象/高亮数组，清零状态。幂等。 */
void uv_rp_reset(struct uv_port *a);
/* 每帧（tick，与可见性无关）：按需编译正则、刷新测试结果、处理待启动、超时冲刷半行。 */
void uv_rp_tick(cui_ctx *ui, struct uv_port *a, unsigned long long now);
/* 收包搬运时喂原始字节（UI 线程）：按行切分并用当前正则匹配，追加到图表。 */
void uv_rp_feed(struct uv_port *a, const unsigned char *data, size_t len,
                unsigned long long now);
/* 画功能面板第 5 个页签。 */
void uv_draw_regex_plot(cui_ctx *ui, struct uv_port *a);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_UV_REGEXPLOT_H */
