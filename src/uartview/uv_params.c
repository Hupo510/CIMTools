/* ============================================================================
 *  uv_params.c —— 参数取值
 * ----------------------------------------------------------------------------
 *  波特率候选表（常用值 + 用户自定义，按数值有序插入）、数据位 / 停止位 /
 *  校验位的下标与枚举值映射、参数摘要的格式化。
 * ----------------------------------------------------------------------------
 *  页面结构与常量见 uartview_internal.h。
 * ============================================================================*/

#include "uartview_internal.h"

const char *const k_bauds[] = {
    "1200", "2400", "4800", "9600", "19200", "38400",
    "57600", "115200", "230400", "460800", "921600"
};
#define UV_BAUD_COUNT  ((int)(sizeof k_bauds / sizeof k_bauds[0]))
/* 候选表容量 UV_BAUD_POOL_MAX 与校验失败的说明 UV_BAUD_ERROR 在内部头里
 * （跨文件的 extern 数组要用同一个长度）。 */
const char *const k_data_bits[] = { "5", "6", "7", "8" };
const char *const k_stop_bits[] = { "1", "1.5", "2" };
const char *const k_parities[] = { "无", "奇", "偶", "标记", "空格" };
/* 接收显示的两种格式。顺序与 UV_FMT_HEX / UV_FMT_ASCII 一致 */
const char *const k_formats[] = { "HEX", "ASCII" };
/* 发送内容末尾的换行。顺序与 UV_CR_* 一致 */
const char *const k_cr_items[] = { "CRLF", "LF", "CR", "无" };

const win_serial_byte_size k_data_bit_values[] = {
    WIN_SERIAL_FIVE_BITS, WIN_SERIAL_SIX_BITS, WIN_SERIAL_SEVEN_BITS, WIN_SERIAL_EIGHT_BITS
};
const win_serial_stop_bits k_stop_bit_values[] = {
    WIN_SERIAL_ONE_STOP_BIT, WIN_SERIAL_ONE_POINT_FIVE_STOP_BITS, WIN_SERIAL_TWO_STOP_BITS
};
const win_serial_parity k_parity_values[] = {
    WIN_SERIAL_NO_PARITY, WIN_SERIAL_ODD_PARITY, WIN_SERIAL_EVEN_PARITY,
    WIN_SERIAL_MARK_PARITY, WIN_SERIAL_SPACE_PARITY
};

/* ------------------------------------------------------------------------ */
/* 参数取值                                                                 */
/* ------------------------------------------------------------------------ */

/* 波特率候选表：常用值起步，用户自定义的值按数值大小插进来，主页卡片与状态栏
 * 两处下拉共用同一张表 —— 在哪边输入过一个速率，另一边也能直接选到。
 *
 * 表里存整数而不是字符串：插入时只需挪动 int，字符串每帧按需格式化到
 * uv_baud_label 里，既不用维护一堆固定长度的文本格，也不会出现指针失效。 */
int uv_baud_rates[UV_BAUD_POOL_MAX];
char uv_baud_label[UV_BAUD_POOL_MAX][12];
const char *uv_baud_items[UV_BAUD_POOL_MAX];
int uv_baud_n;
bool uv_baud_pool_ready;

bool uv_baud_is_builtin(int rate) {
    for (int i = 0; i < UV_BAUD_COUNT; i++)
        if (atoi(k_bauds[i]) == rate) return true;
    return false;
}

/* 前向声明：建表时要插入配置里的自定义速率，而插入函数定义在后面。 */
int uv_baud_intern(int rate);

void uv_baud_pool_init(void) {
    if (uv_baud_pool_ready) return;
    /* 先立旗标再填表：uv_baud_intern 也会调本函数，靠它避免递归。 */
    uv_baud_pool_ready = true;
    for (int i = 0; i < UV_BAUD_COUNT && uv_baud_n < UV_BAUD_POOL_MAX; i++)
        uv_baud_rates[uv_baud_n++] = atoi(k_bauds[i]);
    /* 上次用过并成功生效的自定义速率：照样按大小插进表里，下次展开就能直接选 */
    int saved = cim_config_baud_count();
    for (int i = 0; i < saved; i++) {
        int rate = cim_config_baud_at(i);
        if (rate >= 50 && rate <= 4000000) uv_baud_intern(rate);
    }
}

/* 完整重建候选池：内置档打头（有序），再把配置里的自定义档按数值大小插入。
 * 与 uv_baud_pool_init 的区别是会清掉配置里已删除的自定义速率。 */
void uv_baud_pool_rebuild(void) {
    uv_baud_pool_init();
    uv_baud_n = 0;
    for (int i = 0; i < UV_BAUD_COUNT && uv_baud_n < UV_BAUD_POOL_MAX; i++) {
        int rate = atoi(k_bauds[i]);
        if (rate >= 50 && rate <= 4000000) uv_baud_intern(rate);
    }
    int saved = cim_config_baud_count();
    for (int i = 0; i < saved; i++) {
        int rate = cim_config_baud_at(i);
        if (rate >= 50 && rate <= 4000000) uv_baud_intern(rate);
    }
}

/* 速率在表里的位置；不在表里返回 -1 */
int uv_baud_find(int rate) {
    uv_baud_pool_init();
    for (int i = 0; i < uv_baud_n; i++) if (uv_baud_rates[i] == rate) return i;
    return -1;
}

/* 按数值大小插入，返回它插入后的下标；已在表里就返回原位。 */
int uv_baud_intern(int rate) {
    uv_baud_pool_init();
    int pos = 0;
    while (pos < uv_baud_n && uv_baud_rates[pos] < rate) pos++;
    if (pos < uv_baud_n && uv_baud_rates[pos] == rate) return pos;
    if (uv_baud_n >= UV_BAUD_POOL_MAX) {
        /* 表满：挤掉数值最大的那一格——用户刚输入的通常比它更常用 */
        uv_baud_n--;
        if (pos > uv_baud_n) pos = uv_baud_n;
    }
    memmove(uv_baud_rates + pos + 1, uv_baud_rates + pos,
            sizeof uv_baud_rates[0] * (size_t)(uv_baud_n - pos));
    uv_baud_rates[pos] = rate;
    uv_baud_n++;
    return pos;
}

/* 把整数表铺成下拉要的字符串数组，返回项数。每帧调一次，开销可以忽略。 */
int uv_baud_items_build(const char **items) {
    uv_baud_pool_init();
    for (int i = 0; i < uv_baud_n; i++) {
        snprintf(uv_baud_label[i], sizeof uv_baud_label[i], "%d", uv_baud_rates[i]);
        items[i] = uv_baud_label[i];
    }
    return uv_baud_n;
}

/* 越界或未设值一律退回 115200，与旧的「下标不合法就用默认值」保持一致。 */
int uv_baud_rate(const uv_baud *b) {
    return b->rate > 0 ? b->rate : 115200;
}

/* 下拉的自定义输入校验：只收纯数字，范围按常见串口驱动能给到的上限与下限。
 * 返回 false 时控件会轻提示（文案见 UV_BAUD_ERROR）并回退到编辑前的值。 */
bool uv_baud_check(const char *text, void *user) {
    (void)user;
    if (!text || !*text) return false;
    long long v = 0;
    for (const char *c = text; *c; c++) {
        if (*c < '0' || *c > '9') return false;
        v = v * 10 + (*c - '0');
        if (v > 100000000LL) return false;
    }
    return v >= 50 && v <= 4000000;
}

win_serial_byte_size uv_data_bits_value(int index) {
    int n = (int)(sizeof k_data_bit_values / sizeof k_data_bit_values[0]);
    if (index < 0 || index >= n) index = 3;
    return k_data_bit_values[index];
}

win_serial_stop_bits uv_stop_bits_value(int index) {
    int n = (int)(sizeof k_stop_bit_values / sizeof k_stop_bit_values[0]);
    if (index < 0 || index >= n) index = 0;
    return k_stop_bit_values[index];
}

win_serial_parity uv_parity_value(int index) {
    int n = (int)(sizeof k_parity_values / sizeof k_parity_values[0]);
    if (index < 0 || index >= n) index = 0;
    return k_parity_values[index];
}

char uv_parity_code(win_serial_parity parity) {
    switch (parity) {
        case WIN_SERIAL_ODD_PARITY:   return 'O';
        case WIN_SERIAL_EVEN_PARITY:  return 'E';
        case WIN_SERIAL_MARK_PARITY:  return 'M';
        case WIN_SERIAL_SPACE_PARITY: return 'S';
        case WIN_SERIAL_NO_PARITY:
        default:                      return 'N';
    }
}

/* "115200 8N1"：状态栏和日志里用的是同一串 */
void uv_format_line(const uv_baud *b, int data_bits_index, int stop_bits_index,
                           int parity_index, char *out, size_t cap) {
    int db = data_bits_index;
    int sb = stop_bits_index;
    if (db < 0 || db >= (int)(sizeof k_data_bits / sizeof k_data_bits[0])) db = 3;
    if (sb < 0 || sb >= (int)(sizeof k_stop_bits / sizeof k_stop_bits[0])) sb = 0;
    snprintf(out, cap, "%d %s%c%s", uv_baud_rate(b), k_data_bits[db],
             uv_parity_code(uv_parity_value(parity_index)), k_stop_bits[sb]);
}
