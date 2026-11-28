/* ============================================================================
 *  uartview.c —— 串口调试器页面
 * ----------------------------------------------------------------------------
 *  页面结构：
 *
 *      ┌──────────────┬──────────────────────────────────────────────────┐
 *      │ 串口设备     │ 接收日志（cui_logview）                          │
 *      │ 端口 / 参数  ├──────────────────────────────────────────────────┤
 *      │ 打开 / 关闭  │ 发送数据                                         │
 *      ├──────────────┴──────────────────────────────────────────────────┤
 *      │ cui_status_bar：当前焦点面板状态 / 连接状态 / RX / TX             │
 *      └─────────────────────────────────────────────────────────────────┘
 *
 *  串口读取在后台线程完成，数据先进入有界环形缓冲，再由 UI 线程按帧提交给
 *  cui_logview_view_append。这样设备暂时没有数据或波特率较低时，主循环不会
 *  被 ReadFile 的超时拖住。
 * ==========================================================================*/

#include <cui/cui.h>
#include <cui/cui_app.h>
#include <cui/cui_icons.h>

#include "cui_logview.h"
#include "logview.h"
#include "uartview.h"
#include "win_listports.h"
#include "win_serial.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#ifndef UV_MIN
#  define UV_MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef UV_MAX
#  define UV_MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

#define UV_RX_CAP             (4u * 1024u * 1024u)
#define UV_PENDING_MAX        (1u * 1024u * 1024u)
#define UV_DRAW_RX_LIMIT      (256u * 1024u)
#define UV_RX_CHUNK           65536u
#define UV_LOG_FLUSH_MS       80u
#define UV_LOG_RETRY_MS       20u
#define UV_LOG_FLUSH_BYTES    (256u * 1024u)
#define UV_FOCUS_ID_CAP       96
#define UV_PORT_CHOICE_CAP    64
#define UV_PORT_NAME_CAP      256
#define UV_LOG_PATH_CAP       2048

#define UV_DEVICE_TITLE       "串口设备###uart_ports"
#define UV_RECEIVE_TITLE      "接收日志###uart_receive"
#define UV_SEND_TITLE         "发送###uart_send"

typedef enum uv_focus_panel {
    UV_FOCUS_DEVICES = 0,
    UV_FOCUS_RECEIVE,
    UV_FOCUS_SEND,
    UV_FOCUS_COUNT
} uv_focus_panel;

typedef enum uv_config_field {
    UV_CONFIG_BAUD = 0,
    UV_CONFIG_DATA_BITS,
    UV_CONFIG_STOP_BITS,
    UV_CONFIG_PARITY
} uv_config_field;

typedef struct uv_rx_snapshot {
    unsigned long long received;
    unsigned long long dropped;
} uv_rx_snapshot;

struct uv_page {
    cui_logview_view *view;
    cui_logview_rules *rules;
    char log_path[UV_LOG_PATH_CAP];
    wchar_t log_path_w[1024];

    win_serial_port_list *ports;
    int selected_port;
    int baud_index;
    int data_bits_index;
    int stop_bits_index;
    int parity_index;
    int applied_baud_index;
    int applied_data_bits_index;
    int applied_stop_bits_index;
    int applied_parity_index;
    int applied_selected_port;
    ULONGLONG next_refresh;
    ULONGLONG next_log_flush;
    bool light;
    bool newline;
    bool horizontal;
    bool layout_dirty;

    win_serial_handle serial;
    HANDLE reader;
    volatile LONG stop_reader;

    CRITICAL_SECTION rx_lock;
    bool rx_lock_ready;
    unsigned char *rx;
    size_t rx_cap;
    size_t rx_head;
    size_t rx_tail;
    size_t rx_used;
    unsigned long long rx_total;
    unsigned long long rx_dropped;
    unsigned long long log_dropped;
    volatile LONG64 tx_total;

    /* 日志视图最多接受 32 个未完成追加；WOULD_BLOCK 时把数据留到下一帧。 */
    unsigned char *pending;
    size_t pending_len;
    size_t pending_cap;
    cui_logview_status append_status;
    unsigned char drain[UV_RX_CHUNK];

    uv_focus_panel focus;
    cui_id focus_ids[UV_FOCUS_COUNT][UV_FOCUS_ID_CAP];
    int focus_count[UV_FOCUS_COUNT];

    char send[8192];
    char message[256];
    char stat[5][192];
    const char *port_choices[UV_PORT_CHOICE_CAP];
};

static const char *const k_bauds[] = {
    "1200", "2400", "4800", "9600", "19200", "38400",
    "57600", "115200", "230400", "460800", "921600"
};
static const char *const k_data_bits[] = { "5", "6", "7", "8" };
static const char *const k_stop_bits[] = { "1", "1.5", "2" };
static const char *const k_parities[] = { "无", "奇", "偶", "标记", "空格" };

static const win_serial_byte_size k_data_bit_values[] = {
    WIN_SERIAL_FIVE_BITS, WIN_SERIAL_SIX_BITS, WIN_SERIAL_SEVEN_BITS, WIN_SERIAL_EIGHT_BITS
};
static const win_serial_stop_bits k_stop_bit_values[] = {
    WIN_SERIAL_ONE_STOP_BIT, WIN_SERIAL_ONE_POINT_FIVE_STOP_BITS, WIN_SERIAL_TWO_STOP_BITS
};
static const win_serial_parity k_parity_values[] = {
    WIN_SERIAL_NO_PARITY, WIN_SERIAL_ODD_PARITY, WIN_SERIAL_EVEN_PARITY,
    WIN_SERIAL_MARK_PARITY, WIN_SERIAL_SPACE_PARITY
};

static int uv_baud_value(const uv_page *p) {
    int i = p->baud_index;
    if (i < 0 || i >= (int)(sizeof k_bauds / sizeof k_bauds[0])) i = 7;
    return atoi(k_bauds[i]);
}

static win_serial_byte_size uv_data_bits_value(const uv_page *p) {
    int i = p->data_bits_index;
    if (i < 0 || i >= (int)(sizeof k_data_bit_values / sizeof k_data_bit_values[0])) i = 3;
    return k_data_bit_values[i];
}

static win_serial_stop_bits uv_stop_bits_value(const uv_page *p) {
    int i = p->stop_bits_index;
    if (i < 0 || i >= (int)(sizeof k_stop_bit_values / sizeof k_stop_bit_values[0])) i = 0;
    return k_stop_bit_values[i];
}

static win_serial_parity uv_parity_value(const uv_page *p) {
    int i = p->parity_index;
    if (i < 0 || i >= (int)(sizeof k_parity_values / sizeof k_parity_values[0])) i = 0;
    return k_parity_values[i];
}

static char uv_parity_code(win_serial_parity parity) {
    switch (parity) {
        case WIN_SERIAL_ODD_PARITY:   return 'O';
        case WIN_SERIAL_EVEN_PARITY:  return 'E';
        case WIN_SERIAL_MARK_PARITY:  return 'M';
        case WIN_SERIAL_SPACE_PARITY: return 'S';
        case WIN_SERIAL_NO_PARITY:
        default:                      return 'N';
    }
}

static void uv_format_line(const uv_page *p, char *out, size_t cap) {
    int data_bits = p->data_bits_index;
    int stop_bits = p->stop_bits_index;
    if (data_bits < 0 || data_bits >= (int)(sizeof k_data_bits / sizeof k_data_bits[0]))
        data_bits = 3;
    if (stop_bits < 0 || stop_bits >= (int)(sizeof k_stop_bits / sizeof k_stop_bits[0]))
        stop_bits = 0;
    snprintf(out, cap, "%d %s%c%s", uv_baud_value(p), k_data_bits[data_bits],
             uv_parity_code(uv_parity_value(p)), k_stop_bits[stop_bits]);
}

static void uv_msg(uv_page *p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->message, sizeof p->message, fmt, ap);
    va_end(ap);
}

static void uv_focus(uv_page *p, uv_focus_panel panel) {
    if (panel >= 0 && panel < UV_FOCUS_COUNT) p->focus = panel;
}

static void uv_add_focus_id(uv_page *p, uv_focus_panel panel, cui_id id) {
    if (!p || !id || panel < 0 || panel >= UV_FOCUS_COUNT ||
        p->focus_count[panel] >= UV_FOCUS_ID_CAP)
        return;
    p->focus_ids[panel][p->focus_count[panel]++] = id;
}

static void uv_note_id(uv_page *p, cui_ctx *ui, uv_focus_panel panel) {
    if (!p || panel < 0 || panel >= UV_FOCUS_COUNT) return;
    uv_add_focus_id(p, panel, cui_last_id(ui));
}

static void uv_begin_focus_frame(uv_page *p) {
    memset(p->focus_count, 0, sizeof p->focus_count);
}

static void uv_sync_focus(uv_page *p, cui_ctx *ui) {
    cui_id focused = cui_focused_id(ui);
    if (!focused) return;
    for (int panel = 0; panel < UV_FOCUS_COUNT; panel++) {
        for (int i = 0; i < p->focus_count[panel]; i++) {
            if (p->focus_ids[panel][i] == focused) {
                p->focus = (uv_focus_panel)panel;
                return;
            }
        }
    }
}

static void uv_theme(uv_page *p) {
    if (!p->view) return;
    cui_logview_theme t;
    if (p->light) cui_logview_theme_light(&t);
    else          cui_logview_theme_default(&t);
    cui_logview_view_set_theme(p->view, &t);
}

static bool uv_grow_pending(uv_page *p, size_t need) {
    if (need <= p->pending_cap) return true;
    size_t cap = p->pending_cap ? p->pending_cap : UV_RX_CHUNK;
    while (cap < need && cap < UV_PENDING_MAX) cap *= 2;
    if (cap > UV_PENDING_MAX) cap = UV_PENDING_MAX;
    if (cap < need) return false;
    unsigned char *next = (unsigned char *)realloc(p->pending, cap);
    if (!next) return false;
    p->pending = next;
    p->pending_cap = cap;
    return true;
}

/* 数据先放进待提交缓冲；视图任务槽满时下一次 draw 再试。 */
static void uv_queue_log(uv_page *p, const void *data, size_t length) {
    if (!p || !data || !length) return;
    if (!uv_grow_pending(p, p->pending_len + length)) {
        p->log_dropped += length;
        uv_msg(p, "接收缓冲已满，丢弃 %llu 字节", (unsigned long long)length);
        return;
    }
    memcpy(p->pending + p->pending_len, data, length);
    p->pending_len += length;
}

static void uv_flush_log(uv_page *p) {
    if (!p || !p->view || !p->pending_len) return;
    cui_logview_status st = cui_logview_view_append(p->view, p->pending, p->pending_len);
    p->append_status = st;
    if (st == CUI_LOGVIEW_OK || st == CUI_LOGVIEW_PENDING) {
        p->pending_len = 0;
        /* 视图在 following 状态下会跟随新长度自动重排，不在这里每帧强制跳尾。 */
        p->next_log_flush = GetTickCount64() + UV_LOG_FLUSH_MS;
    } else if (st == CUI_LOGVIEW_WOULD_BLOCK) {
        p->next_log_flush = GetTickCount64() + UV_LOG_RETRY_MS;
    } else {
        p->log_dropped += p->pending_len;
        uv_msg(p, "日志视图追加失败（%d），丢弃 %llu 字节",
               (int)st, (unsigned long long)p->pending_len);
        p->pending_len = 0;
        p->next_log_flush = GetTickCount64() + UV_LOG_FLUSH_MS;
    }
}

static void uv_log_text(uv_page *p, const char *text) {
    uv_queue_log(p, text, strlen(text));
    uv_flush_log(p);
}

static void uv_logf(uv_page *p, const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    uv_log_text(p, line);
}

static void uv_restore_config_selection(uv_page *p, uv_config_field field) {
    switch (field) {
        case UV_CONFIG_BAUD:      p->baud_index = p->applied_baud_index; break;
        case UV_CONFIG_DATA_BITS: p->data_bits_index = p->applied_data_bits_index; break;
        case UV_CONFIG_STOP_BITS: p->stop_bits_index = p->applied_stop_bits_index; break;
        case UV_CONFIG_PARITY:    p->parity_index = p->applied_parity_index; break;
    }
}

static void uv_mark_config_applied(uv_page *p, uv_config_field field) {
    switch (field) {
        case UV_CONFIG_BAUD:      p->applied_baud_index = p->baud_index; break;
        case UV_CONFIG_DATA_BITS: p->applied_data_bits_index = p->data_bits_index; break;
        case UV_CONFIG_STOP_BITS: p->applied_stop_bits_index = p->stop_bits_index; break;
        case UV_CONFIG_PARITY:    p->applied_parity_index = p->parity_index; break;
    }
}

/* 串口打开后仍允许修改参数：选择控件变化时立即调用 DCB 配置接口。 */
static void uv_apply_live_config(uv_page *p, uv_config_field field) {
    if (!p->serial) return;

    BOOL ok = FALSE;
    SetLastError(ERROR_SUCCESS);
    const char *name = "串口参数";
    switch (field) {
        case UV_CONFIG_BAUD:
            ok = win_serial_set_baud_rate(p->serial, (DWORD)uv_baud_value(p));
            name = "波特率";
            break;
        case UV_CONFIG_DATA_BITS:
            ok = win_serial_set_byte_size(p->serial, uv_data_bits_value(p));
            name = "数据位";
            break;
        case UV_CONFIG_STOP_BITS:
            ok = win_serial_set_stop_bits(p->serial, uv_stop_bits_value(p));
            name = "停止位";
            break;
        case UV_CONFIG_PARITY:
            ok = win_serial_set_parity(p->serial, uv_parity_value(p));
            name = "校验位";
            break;
    }

    if (!ok) {
        uv_restore_config_selection(p, field);
        uv_msg(p, "%s实时调整失败（系统错误 %lu）", name,
               (unsigned long)GetLastError());
        return;
    }

    uv_mark_config_applied(p, field);
    char line[64];
    uv_format_line(p, line, sizeof line);
    uv_msg(p, "%s已实时调整：%s", name, line);
    uv_logf(p, "\r\n[配置] %s已调整为 %s\r\n", name, line);
}

static int uv_find_port_name(const uv_page *p, const char *name) {
    if (!p->ports || !name || !name[0]) return -1;
    for (size_t i = 0; i < p->ports->length; i++)
        if (p->ports->items[i] && p->ports->items[i]->port_name &&
            !strcmp(p->ports->items[i]->port_name, name))
            return (int)i;
    return -1;
}

static void uv_refresh_ports(uv_page *p, bool announce) {
    char keep[UV_PORT_NAME_CAP] = "";
    if (p->ports && p->selected_port >= 0 &&
        (size_t)p->selected_port < p->ports->length) {
        const char *name = p->ports->items[p->selected_port]->port_name;
        if (name) snprintf(keep, sizeof keep, "%s", name);
    }

    win_serial_list_ports_free(p->ports);
    p->ports = win_serial_list_ports_get();
    if (p->ports) win_serial_list_ports_sort(p->ports);

    int selected = uv_find_port_name(p, keep);
    if (selected < 0 && p->ports && p->ports->length) selected = 0;
    p->selected_port = selected;
    p->next_refresh = GetTickCount64() + 2500;
    if (announce) {
        uv_msg(p, "设备列表已刷新：%llu 个串口",
               (unsigned long long)(p->ports ? p->ports->length : 0));
    }
}

static DWORD WINAPI uv_reader_main(LPVOID user) {
    uv_page *p = (uv_page *)user;
    unsigned char chunk[4096];

    while (!InterlockedCompareExchange(&p->stop_reader, 0, 0)) {
        DWORD available = win_serial_in_waiting(p->serial);
        if (!available) {
            Sleep(10);
            continue;
        }

        DWORD want = UV_MIN(available, (DWORD)sizeof chunk);
        DWORD got = 0;
        if (!win_serial_read(p->serial, chunk, want, &got, 50) || !got)
            continue;

        EnterCriticalSection(&p->rx_lock);
        if (got >= p->rx_cap) {
            size_t drop = p->rx_used;
            p->rx_tail = p->rx_head;
            p->rx_used = 0;
            p->rx_dropped += drop;
            memcpy(p->rx, chunk + got - p->rx_cap, p->rx_cap);
            p->rx_head = 0;
            p->rx_used = p->rx_cap;
            p->rx_total += got;
        } else {
            size_t overflow = 0;
            if (p->rx_used + got > p->rx_cap)
                overflow = p->rx_used + got - p->rx_cap;
            if (overflow) {
                p->rx_tail = (p->rx_tail + overflow) % p->rx_cap;
                p->rx_used -= overflow;
                p->rx_dropped += overflow;
            }
            size_t first = UV_MIN((size_t)got, p->rx_cap - p->rx_head);
            memcpy(p->rx + p->rx_head, chunk, first);
            if (first < got) memcpy(p->rx, chunk + first, got - first);
            p->rx_head = (p->rx_head + got) % p->rx_cap;
            p->rx_used += got;
            p->rx_total += got;
        }
        LeaveCriticalSection(&p->rx_lock);
    }
    return 0;
}

static uv_rx_snapshot uv_rx_counts(uv_page *p) {
    uv_rx_snapshot s = {0};
    EnterCriticalSection(&p->rx_lock);
    s.received = p->rx_total;
    s.dropped = p->rx_dropped;
    LeaveCriticalSection(&p->rx_lock);
    return s;
}

static void uv_drain_rx(uv_page *p) {
    if (!p->view) return;

    size_t total = 0;
    while (total < UV_DRAW_RX_LIMIT) {
        size_t take = 0;
        EnterCriticalSection(&p->rx_lock);
        take = UV_MIN(p->rx_used, UV_RX_CHUNK);
        if (take) {
            size_t first = UV_MIN(take, p->rx_cap - p->rx_tail);
            memcpy(p->drain, p->rx + p->rx_tail, first);
            if (first < take) memcpy(p->drain + first, p->rx, take - first);
            p->rx_tail = (p->rx_tail + take) % p->rx_cap;
            p->rx_used -= take;
        }
        LeaveCriticalSection(&p->rx_lock);
        if (!take) break;
        uv_queue_log(p, p->drain, take);
        total += take;
    }
    ULONGLONG now = GetTickCount64();
    if (p->pending_len >= UV_LOG_FLUSH_BYTES || now >= p->next_log_flush)
        uv_flush_log(p);
}

static bool uv_open_port(uv_page *p) {
    if (p->serial) return true;
    if (!p->ports || p->selected_port < 0 ||
        (size_t)p->selected_port >= p->ports->length) {
        uv_msg(p, "请先选择一个串口设备");
        return false;
    }

    const char *name = p->ports->items[p->selected_port]->port_name;
    int baud = uv_baud_value(p);
    win_serial_byte_size data_bits = uv_data_bits_value(p);
    win_serial_stop_bits stop_bits = uv_stop_bits_value(p);
    win_serial_parity parity = uv_parity_value(p);
    char line[64];
    uv_format_line(p, line, sizeof line);
    win_serial_timeout timeout = {100, 1000, 10};
    SetLastError(ERROR_SUCCESS);
    p->serial = win_serial_open(name, (DWORD)baud, data_bits, stop_bits,
                                parity, &timeout);
    if (!p->serial) {
        DWORD error = GetLastError();
        uv_msg(p, "无法打开 %s @ %s（系统错误 %lu）", name, line,
               (unsigned long)error);
        uv_logf(p, "\r\n[系统] 打开 %s 失败，系统错误 %lu\r\n", name,
                (unsigned long)error);
        return false;
    }

    InterlockedExchange(&p->stop_reader, 0);
    p->reader = CreateThread(NULL, 0, uv_reader_main, p, 0, NULL);
    if (!p->reader) {
        DWORD error = GetLastError();
        win_serial_destroy(p->serial);
        p->serial = NULL;
        uv_msg(p, "无法创建串口接收线程（系统错误 %lu）", (unsigned long)error);
        return false;
    }

    p->applied_baud_index = p->baud_index;
    p->applied_data_bits_index = p->data_bits_index;
    p->applied_stop_bits_index = p->stop_bits_index;
    p->applied_parity_index = p->parity_index;
    p->applied_selected_port = p->selected_port;
    uv_msg(p, "已打开 %s @ %s", name, line);
    uv_logf(p, "\r\n[系统] 已打开 %s @ %s\r\n", name, line);
    return true;
}

static void uv_close_port(uv_page *p, bool announce) {
    if (!p->serial && !p->reader) return;

    InterlockedExchange(&p->stop_reader, 1);
    if (p->serial) win_serial_cancel_read(p->serial);
    if (p->reader) {
        WaitForSingleObject(p->reader, 2000);
        CloseHandle(p->reader);
        p->reader = NULL;
    }
    if (p->serial) {
        win_serial_destroy(p->serial);
        p->serial = NULL;
    }
    InterlockedExchange(&p->stop_reader, 0);
    if (announce) {
        uv_msg(p, "串口已关闭");
        uv_log_text(p, "\r\n[系统] 串口已关闭\r\n");
    }
}

static void uv_send(uv_page *p) {
    if (!p->serial) {
        uv_msg(p, "请先打开串口");
        return;
    }

    size_t len = strlen(p->send);
    bool add_newline = p->newline;
    if (!len && !add_newline) {
        uv_msg(p, "发送内容为空");
        return;
    }

    size_t total = len + (add_newline ? 2 : 0);
    unsigned char *data = (unsigned char *)malloc(total);
    if (!data) {
        uv_msg(p, "内存不足，无法发送");
        return;
    }
    memcpy(data, p->send, len);
    if (add_newline) {
        data[len] = '\r';
        data[len + 1] = '\n';
    }

    DWORD n = (DWORD)total;
    BOOL ok = win_serial_write(p->serial, data, &n);
    free(data);
    if (!ok) {
        uv_msg(p, "发送失败（系统错误 %lu）",
               (unsigned long)win_serial_get_last_error(p->serial));
        return;
    }
    InterlockedAdd64(&p->tx_total, n);
    uv_msg(p, "已发送 %lu 字节", (unsigned long)n);
}

static void uv_draw_config_controls(cui_ctx *ui, uv_page *p,
                                    float baud_width, float data_width,
                                    float stop_width, float parity_width) {
    cui_text(ui, u8"波特率", .size = 12, .nowrap = true);
    if (cui_select(ui, "uart.baud", k_bauds,
                   (int)(sizeof k_bauds / sizeof k_bauds[0]),
                   &p->baud_index, .width = CUI_PX(baud_width))) {
        uv_focus(p, UV_FOCUS_DEVICES);
        uv_apply_live_config(p, UV_CONFIG_BAUD);
    }
    uv_note_id(p, ui, UV_FOCUS_DEVICES);
    uv_add_focus_id(p, UV_FOCUS_DEVICES, cui_make_id(ui, "uart.baud"));

    cui_text(ui, u8"数据位", .size = 12, .nowrap = true);
    if (cui_select(ui, "uart.data_bits", k_data_bits,
                   (int)(sizeof k_data_bits / sizeof k_data_bits[0]),
                   &p->data_bits_index, .width = CUI_PX(data_width))) {
        uv_focus(p, UV_FOCUS_DEVICES);
        uv_apply_live_config(p, UV_CONFIG_DATA_BITS);
    }
    uv_note_id(p, ui, UV_FOCUS_DEVICES);
    uv_add_focus_id(p, UV_FOCUS_DEVICES, cui_make_id(ui, "uart.data_bits"));

    cui_text(ui, u8"停止位", .size = 12, .nowrap = true);
    if (cui_select(ui, "uart.stop_bits", k_stop_bits,
                   (int)(sizeof k_stop_bits / sizeof k_stop_bits[0]),
                   &p->stop_bits_index, .width = CUI_PX(stop_width))) {
        uv_focus(p, UV_FOCUS_DEVICES);
        uv_apply_live_config(p, UV_CONFIG_STOP_BITS);
    }
    uv_note_id(p, ui, UV_FOCUS_DEVICES);
    uv_add_focus_id(p, UV_FOCUS_DEVICES, cui_make_id(ui, "uart.stop_bits"));

    cui_text(ui, u8"校验", .size = 12, .nowrap = true);
    if (cui_select(ui, "uart.parity", k_parities,
                   (int)(sizeof k_parities / sizeof k_parities[0]),
                   &p->parity_index, .width = CUI_PX(parity_width))) {
        uv_focus(p, UV_FOCUS_DEVICES);
        uv_apply_live_config(p, UV_CONFIG_PARITY);
    }
    uv_note_id(p, ui, UV_FOCUS_DEVICES);
    uv_add_focus_id(p, UV_FOCUS_DEVICES, cui_make_id(ui, "uart.parity"));
}

static void uv_toggle_device_layout(uv_page *p) {
    p->horizontal = !p->horizontal;
    p->layout_dirty = true;
}

static bool uv_draw_layout_toggle(cui_ctx *ui, uv_page *p) {
    bool clicked = cui_icon_button(ui, CUI_ICON_LAYOUT_DASHBOARD,
                                   .size = CUI_SIZE_SM,
                                   .tooltip = p->horizontal
                                                  ? "切换为竖排设备列表"
                                                  : "切换为横排设备工具栏");
    if (clicked) {
        uv_focus(p, UV_FOCUS_DEVICES);
        uv_toggle_device_layout(p);
    }
    uv_note_id(p, ui, UV_FOCUS_DEVICES);
    return clicked;
}

static int uv_prepare_port_choices(uv_page *p) {
    int count = 0;
    if (!p->ports) return 0;
    for (size_t i = 0; i < p->ports->length && count < UV_PORT_CHOICE_CAP; i++) {
        win_serial_port_info *info = p->ports->items[i];
        if (info && info->port_name) p->port_choices[count++] = info->port_name;
    }
    return count;
}

static void uv_draw_devices(cui_ctx *ui, uv_page *p) {
    cui_dock_panel(ui, UV_DEVICE_TITLE, NULL, .icon = CUI_CODICON_PLUG) {
        uv_note_id(p, ui, UV_FOCUS_DEVICES);
        bool connected = p->serial != NULL;

        if (p->horizontal) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_FILL,
                    .pad_x = 6, .pad_y = 4, .gap = 6,
                    .align = CUI_ALIGN_CENTER) {
                if (cui_button(ui, connected ? "关闭" : "打开",
                               .variant = connected ? CUI_BUTTON_OUTLINE
                                                    : CUI_BUTTON_PRIMARY,
                               .size = CUI_SIZE_SM,
                               .width = CUI_PX(62))) {
                    uv_focus(p, UV_FOCUS_DEVICES);
                    if (connected) uv_close_port(p, true);
                    else uv_open_port(p);
                }
                uv_note_id(p, ui, UV_FOCUS_DEVICES);

                int port_count = uv_prepare_port_choices(p);
                if (port_count > 0) {
                    if (cui_select(ui, "uart.port", p->port_choices, port_count,
                                   &p->selected_port,
                                   .placeholder = "串口",
                                   .width = CUI_PX(112))) {
                        uv_focus(p, UV_FOCUS_DEVICES);
                        if (connected && p->selected_port != p->applied_selected_port) {
                            p->selected_port = p->applied_selected_port;
                            uv_msg(p, "请先关闭当前串口再切换设备");
                        }
                    }
                    uv_note_id(p, ui, UV_FOCUS_DEVICES);
                    uv_add_focus_id(p, UV_FOCUS_DEVICES, cui_make_id(ui, "uart.port"));
                } else {
                    cui_text(ui, u8"无串口", .size = 12, .nowrap = true);
                }

                uv_draw_config_controls(ui, p, 90, 48, 54, 64);

                if (cui_icon_button(ui, CUI_ICON_REFRESH_CW,
                                    .size = CUI_SIZE_SM,
                                    .tooltip = "刷新设备列表",
                                    .disabled = connected)) {
                    uv_focus(p, UV_FOCUS_DEVICES);
                    uv_refresh_ports(p, true);
                }
                uv_note_id(p, ui, UV_FOCUS_DEVICES);
                uv_draw_layout_toggle(ui, p);
            }
        } else {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 4, .gap = 3) {
            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 6,
                    .align = CUI_ALIGN_CENTER) {
                snprintf(p->stat[0], sizeof p->stat[0], "端口 %llu",
                         (unsigned long long)(p->ports ? p->ports->length : 0));
                cui_text(ui, p->stat[0], .width = CUI_FILL, .size = 12,
                         .color = CUI_COLOR_TEXT_SECONDARY);
                if (cui_icon_button(ui, CUI_ICON_REFRESH_CW,
                                    .size = CUI_SIZE_SM,
                                    .tooltip = "刷新设备列表",
                                    .disabled = connected)) {
                    uv_focus(p, UV_FOCUS_DEVICES);
                    uv_refresh_ports(p, true);
                }
                uv_note_id(p, ui, UV_FOCUS_DEVICES);
                uv_draw_layout_toggle(ui, p);
            }

            if (!p->ports || !p->ports->length) {
                cui_text(ui, "未发现串口设备", .width = CUI_FILL,
                         .color = CUI_COLOR_TEXT_SECONDARY);
            } else {
                cui_scroll(ui, .id = "uart.ports.scroll", .width = CUI_FILL,
                           .height = CUI_FILL, .gap = 3) {
                    for (size_t i = 0; i < p->ports->length; i++) {
                        win_serial_port_info *info = p->ports->items[i];
                        if (!info || !info->port_name) continue;
                        if (cui_list_item(ui, info->port_name,
                                          .icon = CUI_CODICON_PLUG,
                                          .trailing = connected &&
                                                        p->selected_port == (int)i
                                                        ? "已连接" : NULL,
                                          .selected = p->selected_port == (int)i)) {
                            uv_focus(p, UV_FOCUS_DEVICES);
                            if (!connected) p->selected_port = (int)i;
                            else if (p->selected_port != (int)i)
                                uv_msg(p, "请先关闭当前串口再切换设备");
                        }
                        uv_note_id(p, ui, UV_FOCUS_DEVICES);
                    }
                }
            }

            if (p->ports && p->selected_port >= 0 &&
                (size_t)p->selected_port < p->ports->length) {
                const char *description =
                    p->ports->items[p->selected_port]->device_description;
                if (description && description[0])
                    cui_text(ui, description, .width = CUI_FILL, .size = 11,
                             .nowrap = true, .color = CUI_COLOR_TEXT_SECONDARY);
            }

            if (cui_button(ui, connected ? "关闭串口" : "打开串口",
                           .variant = connected ? CUI_BUTTON_OUTLINE
                                                : CUI_BUTTON_PRIMARY,
                           .icon = connected ? CUI_CODICON_DEBUG_DISCONNECT
                                             : CUI_CODICON_PLUG,
                           .size = CUI_SIZE_SM,
                           .full_width = true,
                           .disabled = !connected &&
                                       (!p->ports || !p->ports->length))) {
                uv_focus(p, UV_FOCUS_DEVICES);
                if (connected) uv_close_port(p, true);
                else uv_open_port(p);
            }
            uv_note_id(p, ui, UV_FOCUS_DEVICES);
        }
    }
}
}

static void uv_draw_receive(cui_ctx *ui, uv_page *p) {
    cui_dock_panel(ui, UV_RECEIVE_TITLE, NULL, .icon = CUI_ICON_TERMINAL) {
        uv_note_id(p, ui, UV_FOCUS_RECEIVE);
        if (p->view) {
            cui_logview_view_draw(ui, "uart.receive.log", p->view,
                                  CUI_FILL, CUI_FILL);
            uv_add_focus_id(p, UV_FOCUS_RECEIVE,
                            cui_make_id(ui, "uart.receive.log"));
            uv_note_id(p, ui, UV_FOCUS_RECEIVE);
        } else {
            cui_text(ui, "日志视图不可用", .width = CUI_FILL,
                     .color = CUI_COLOR_TEXT_SECONDARY);
        }
    }
}

static void uv_draw_send(cui_ctx *ui, uv_page *p) {
    cui_dock_panel(ui, UV_SEND_TITLE, NULL, .icon = CUI_ICON_SEND) {
        uv_note_id(p, ui, UV_FOCUS_SEND);
        bool connected = p->serial != NULL;
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 4, .gap = 3) {
            int input = cui_textarea(ui, "uart.send.input", p->send, sizeof p->send,
                                     .placeholder = connected ? "输入发送数据…"
                                                              : "打开串口后可发送",
                                     .size = CUI_SIZE_SM,
                                     .height = -1,
                                     .disabled = !connected);
            if (input & (CUI_CHANGED | CUI_FOCUSED)) uv_focus(p, UV_FOCUS_SEND);
            uv_add_focus_id(p, UV_FOCUS_SEND,
                            cui_make_id(ui, "uart.send.input"));
            uv_note_id(p, ui, UV_FOCUS_SEND);

            cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .gap = 8,
                    .align = CUI_ALIGN_CENTER) {
                if (cui_checkbox(ui, "CRLF", &p->newline)) {
                    uv_focus(p, UV_FOCUS_SEND);
                }
                uv_note_id(p, ui, UV_FOCUS_SEND);
                snprintf(p->stat[1], sizeof p->stat[1], "%llu 字节",
                         (unsigned long long)strlen(p->send));
                cui_text(ui, p->stat[1], .width = CUI_FILL,
                         .color = CUI_COLOR_TEXT_SECONDARY);
                if (cui_button(ui, "清空", .variant = CUI_BUTTON_GHOST,
                               .size = CUI_SIZE_SM,
                               .disabled = !connected || !p->send[0])) {
                    uv_focus(p, UV_FOCUS_SEND);
                    p->send[0] = 0;
                }
                uv_note_id(p, ui, UV_FOCUS_SEND);
                if (cui_button(ui, "发送", .variant = CUI_BUTTON_PRIMARY,
                               .icon = CUI_CODICON_SEND,
                               .size = CUI_SIZE_SM,
                               .disabled = !connected)) {
                    uv_focus(p, UV_FOCUS_SEND);
                    uv_send(p);
                }
                uv_note_id(p, ui, UV_FOCUS_SEND);
            }
        }
    }
}

static void uv_config_bar(cui_ctx *ui, uv_page *p) {
    cui_row(ui, .width = CUI_FILL, .height = CUI_FIT, .pad_x = 8, .pad_y = 4,
            .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true,
            .bg = CUI_COLOR_SURFACE_MUTED) {
        cui_text(ui, u8"串口配置", .size = 12, .nowrap = true,
                 .color = CUI_COLOR_TEXT_SECONDARY);
        uv_draw_config_controls(ui, p, 90, 50, 54, 70);
    }
}

static void uv_status(cui_ctx *ui, uv_page *p) {
    uv_rx_snapshot rx = uv_rx_counts(p);
    uv_focus_panel focus = p->focus;

    switch (focus) {
        case UV_FOCUS_RECEIVE:
            snprintf(p->stat[0], sizeof p->stat[0],
                     u8"焦点：接收日志 | 已接收 %llu 字节",
                     rx.received);
            break;
        case UV_FOCUS_SEND:
            snprintf(p->stat[0], sizeof p->stat[0],
                     u8"焦点：串口发送 | 待发送 %llu 字节",
                     (unsigned long long)strlen(p->send));
            break;
        case UV_FOCUS_DEVICES:
        default:
            snprintf(p->stat[0], sizeof p->stat[0],
                     u8"焦点：串口设备 | %llu 个端口",
                     (unsigned long long)(p->ports ? p->ports->length : 0));
            break;
    }

    const char *port = "未选择";
    if (p->ports && p->selected_port >= 0 &&
        (size_t)p->selected_port < p->ports->length &&
        p->ports->items[p->selected_port]->port_name)
        port = p->ports->items[p->selected_port]->port_name;

    if (p->serial)
        snprintf(p->stat[1], sizeof p->stat[1], u8"%s | 已打开", port);
    else
        snprintf(p->stat[1], sizeof p->stat[1], u8"%s | 已关闭", port);

    snprintf(p->stat[2], sizeof p->stat[2], "RX %llu B | 丢弃 %llu B",
             rx.received, rx.dropped + p->log_dropped);
    snprintf(p->stat[3], sizeof p->stat[3], "TX %llu B",
             (unsigned long long)p->tx_total);
    snprintf(p->stat[4], sizeof p->stat[4], "%s",
             p->message[0] ? p->message : "就绪");

    cui_column(ui, .width = CUI_FILL, .height = CUI_FIT,
               .bg = CUI_COLOR_BACKGROUND) {
        cui_status_bar(ui, "uart.status", .no_border = false) {
            cui_status_bar_text(ui, p->stat[4], .icon = CUI_CODICON_INFO);
            cui_status_bar_spacer(ui);
            cui_status_bar_text(ui, p->stat[0],
                                .tone = focus == UV_FOCUS_SEND
                                            ? CUI_TONE_INFO : CUI_TONE_NEUTRAL);
            cui_status_bar_text(ui, p->stat[1],
                                .tone = p->serial ? CUI_TONE_SUCCESS
                                                  : CUI_TONE_NEUTRAL);
            if (cui_status_bar_item(ui, u8"跳到末尾",
                                    .icon = CUI_ICON_ARROW_DOWN,
                                    .tooltip = "跟随最新接收数据",
                                    .disabled = !p->view)) {
                if (p->view)
                    cui_logview_view_reveal(p->view, UINT64_MAX, true);
            }
            cui_status_bar_item(ui, p->stat[2], .tooltip = "接收与丢弃字节");
            cui_status_bar_item(ui, p->stat[3], .tooltip = "发送字节");
        }
    }
}

uv_page *uartview_page_create(cui_ctx *ui, bool light) {
    if (!ui) return NULL;
    uv_page *p = (uv_page *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->light = light;
    p->newline = true;
    p->baud_index = 7;
    p->data_bits_index = 3;
    p->stop_bits_index = 0;
    p->parity_index = 0;
    p->selected_port = -1;
    p->focus = UV_FOCUS_DEVICES;
    p->rx_cap = UV_RX_CAP;
    p->rx = (unsigned char *)malloc(p->rx_cap);
    if (!p->rx) {
        free(p);
        return NULL;
    }

    InitializeCriticalSection(&p->rx_lock);
    p->rx_lock_ready = true;

    wchar_t temp_dir[1024];
    DWORD temp_len = GetTempPathW((DWORD)(sizeof temp_dir / sizeof temp_dir[0]),
                                  temp_dir);
    if (!temp_len || temp_len >= sizeof temp_dir / sizeof temp_dir[0] ||
        !GetTempFileNameW(temp_dir, L"uv", 0, p->log_path_w)) {
        uartview_page_destroy(p);
        return NULL;
    }
    int path_len = WideCharToMultiByte(CP_UTF8, 0, p->log_path_w, -1,
                                       p->log_path, sizeof p->log_path,
                                       NULL, NULL);
    if (!path_len) {
        uartview_page_destroy(p);
        return NULL;
    }

    cui_logview_view_desc desc;
    memset(&desc, 0, sizeof desc);
    desc.path = p->log_path;
    desc.create = false;
    desc.writable = true;
    desc.font_size = 14;
    cui_logview_status status = cui_logview_view_create(ui, &desc, &p->view);
    if (status != CUI_LOGVIEW_OK || !p->view) {
        uartview_page_destroy(p);
        return NULL;
    }
    cui_logview_view_set_sgr(p->view, true);
    char rules_error[256] = {0};
    status = logview_shared_rules_create(&p->rules, rules_error, sizeof rules_error);
    if (status == CUI_LOGVIEW_OK) {
        cui_logview_status attach = cui_logview_rules_attach(p->rules, ui, p->view);
        if (attach != CUI_LOGVIEW_OK) {
            snprintf(rules_error, sizeof rules_error, u8"绑定失败(%d)", (int)attach);
            status = attach;
            fprintf(stderr, u8"串口高亮规则绑定失败：%d\n", (int)attach);
        }
    } else {
        p->rules = NULL;
        fprintf(stderr, u8"串口高亮规则编译失败：%s\n", rules_error);
    }
    uv_theme(p);
    cui_logview_view_reveal(p->view, UINT64_MAX, true);
    uv_log_text(p, "\r\n[串口调试器] 等待打开串口。\r\n");

    uv_refresh_ports(p, false);
    if (status != CUI_LOGVIEW_OK)
        uv_msg(p, "高亮规则不可用：%s", rules_error);
    else if (!p->ports || !p->ports->length)
        uv_msg(p, "未发现串口设备，可点击刷新重试");
    else
        uv_msg(p, "请选择串口并打开");
    return p;
}

void uartview_page_draw(cui_ctx *ui, uv_page *p) {
    if (!ui || !p) return;

    if (!p->serial && GetTickCount64() >= p->next_refresh)
        uv_refresh_ports(p, false);
    uv_drain_rx(p);
    uv_begin_focus_frame(p);
    if (p->layout_dirty) {
        const char *layout = p->horizontal
            ? "dock1 v0.10([uart_ports],v0.78([uart_receive],[uart_send]))"
            : "dock1 h0.17([uart_ports],v0.78([uart_receive],[uart_send]))";
        if (cui_dock_load(ui, "uartview/dockspace", layout))
            p->layout_dirty = false;
    }

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 0) {
        cui_dockspace(ui, "uartview/dockspace",
                      .layout = "dock1 h0.17([uart_ports],v0.78([uart_receive],[uart_send]))",
                      .width = CUI_FILL, .height = CUI_FILL,
                      .min_panel_width = 150, .min_panel_height = 72) {
            uv_draw_devices(ui, p);
            uv_draw_receive(ui, p);
            uv_draw_send(ui, p);
        }
        if (!p->horizontal) uv_config_bar(ui, p);
        uv_sync_focus(p, ui);
        uv_status(ui, p);
    }
}

void uartview_page_set_light(uv_page *p, bool light) {
    if (!p || p->light == light) return;
    p->light = light;
    uv_theme(p);
}

void uartview_page_destroy(uv_page *p) {
    if (!p) return;
    uv_close_port(p, false);
    if (p->view) {
        cui_logview_view_destroy(p->view);
        p->view = NULL;
    }
    if (p->rules) cui_logview_rules_destroy(p->rules);
    if (p->log_path_w[0]) DeleteFileW(p->log_path_w);
    win_serial_list_ports_free(p->ports);
    if (p->rx_lock_ready) DeleteCriticalSection(&p->rx_lock);
    free(p->pending);
    free(p->rx);
    free(p);
}
