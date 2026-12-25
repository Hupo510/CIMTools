#ifndef WIN_SERIAL_H
#define WIN_SERIAL_H
#include <stdint.h>
#include <stdbool.h>
#include <Windows.h>

/** @brief Windows 串口数据位宽。 */
typedef enum
{
    WIN_SERIAL_FIVE_BITS = 5,
    WIN_SERIAL_SIX_BITS = 6,
    WIN_SERIAL_SEVEN_BITS = 7,
    WIN_SERIAL_EIGHT_BITS = 8
} win_serial_byte_size;

/** @brief Windows 串口校验方式。 */
typedef enum
{
    WIN_SERIAL_NO_PARITY = NOPARITY,
    WIN_SERIAL_ODD_PARITY = ODDPARITY,
    WIN_SERIAL_EVEN_PARITY = EVENPARITY,
    WIN_SERIAL_MARK_PARITY = MARKPARITY,
    WIN_SERIAL_SPACE_PARITY = SPACEPARITY
} win_serial_parity;

/** @brief Windows 串口停止位配置。 */
typedef enum
{
    WIN_SERIAL_ONE_STOP_BIT = ONESTOPBIT,
    WIN_SERIAL_ONE_POINT_FIVE_STOP_BITS = ONE5STOPBITS,
    WIN_SERIAL_TWO_STOP_BITS = TWOSTOPBITS
} win_serial_stop_bits;

/** @brief 串口对象及其异步 I/O 状态。 */
typedef struct win_serial
{
    DWORD baud_rate;
    win_serial_byte_size byte_size;
    win_serial_parity parity;
    win_serial_stop_bits stop_bits;
    LONG read_timeout, write_timeout, inter_byte_timeout;
    BOOL rs485_mode, rts_cts, dsr_dtr, xon_xoff, rts_state, dtr_state;
    bool is_open;
    DWORD last_error;
    HANDLE port_handle;
    COMMTIMEOUTS original_timeouts;
    OVERLAPPED read_overlapped, write_overlapped;
    /* 等"有数据可读"用的重叠事件（WaitCommEvent(EV_RXCHAR)）。mask 由内核在完成
     * 时写入，必须活到操作结束，所以放在对象里而不是栈上。 */
    OVERLAPPED wait_overlapped;
    DWORD wait_mask;
    /* 取消等待超时后仍可能被内核引用的重叠操作标记：对应 OVERLAPPED 不可再复用，
     * 其事件不可关闭、整个 win_serial 对象也不可释放（见 win_serial_close/destroy）。 */
    BOOL wait_abandoned, read_abandoned;
} win_serial;

/** @brief 串口默认超时配置。 */
typedef struct win_serial_timeout
{
    LONG read_timeout, write_timeout, inter_byte_timeout;
} win_serial_timeout;

typedef win_serial *win_serial_handle;

#define SERIAL_DEFAULT_TIMEOUT (-1L)

/* CancelIoEx 之后等待重叠操作真正收尾的上限（毫秒）。超过说明驱动/过滤驱动没有
 * 及时完成取消；此时绝不能再复用或释放该 OVERLAPPED（见 win_serial_wait_rx / read）。 */
#define WIN_SERIAL_CANCEL_WAIT_MS 300u

/**
 * @brief 打开并初始化 Windows 串口，创建异步读写所需的事件对象。
 * @param port_name 端口名称，例如 COM36。
 * @param baud_rate 波特率。
 * @param byte_size 调用参数。
 * @param stop_bits 调用参数。
 * @param parity 调用参数。
 * @param timeout 超时值；读取接口单位为毫秒，0 表示无限等待。
 * @return 成功返回 TRUE，失败返回 FALSE。
 */
win_serial_handle win_serial_open(LPCSTR port_name, DWORD baud_rate, win_serial_byte_size byte_size, win_serial_stop_bits stop_bits, win_serial_parity parity, win_serial_timeout *timeout);

/** @brief 应用 DCB 配置。
 * @param serial 串口句柄。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_configure(win_serial_handle serial);

/** @brief 应用超时配置。
 * @param serial 串口句柄。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_configure_timeouts(win_serial_handle serial);

/** @brief 关闭串口。
 * @param serial 串口句柄。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_close(win_serial_handle serial);

/** @brief 销毁串口对象。
 * @param serial 串口句柄。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_destroy(win_serial_handle serial);

/** @brief 取消异步读取。
 * @param serial 串口句柄。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_cancel_read(win_serial_handle serial);

/** @brief 阻塞等到"有数据可读"（EV_RXCHAR），数据到达才返回。
 *
 * 收包线程靠它睡在驱动上，而不是 Sleep() 轮询：没有数据时一个唤醒都不产生。
 * 唤醒后仍要用 win_serial_in_waiting + win_serial_read 取数，不要在这里读。
 * @param serial 串口句柄。
 * @param kick 宿主用来提前叫醒的事件（清理/关闭时 SetEvent）；NULL 表示只等数据。
 * @param timeout 毫秒；0 表示无限等（关闭/清理靠 kick 叫醒）。
 * @return 有数据 TRUE；超时、被叫醒或设备出错返回 FALSE（错误码见 last_error）。 */
BOOL win_serial_wait_rx(win_serial_handle serial, HANDLE kick, DWORD timeout);

/** @brief 取消 win_serial_wait_rx 的等待（可在其它线程调用）。
 * @param serial 串口句柄。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_cancel_wait(win_serial_handle serial);

/** @brief 取消异步写入。
 * @param serial 串口句柄。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_cancel_write(win_serial_handle serial);

/** @brief 查询输入字节数。
 * @param serial 串口句柄。
 * @return 待读取字节数。 */
DWORD win_serial_in_waiting(win_serial_handle serial);

/** @brief 查询输出字节数。
 * @param serial 串口句柄。
 * @return 待发送字节数。 */
DWORD win_serial_out_waiting(win_serial_handle serial);

/** @brief 异步读取数据。
 * @param serial 串口句柄。
 * @param buffer 接收缓冲区。
 * @param size 最大长度。
 * @param read_length 实际长度输出。
 * @param timeout 毫秒超时，0 为无限等待。
 * @return 缓冲区或 NULL。 */
LPVOID win_serial_read(win_serial_handle serial, LPVOID buffer, DWORD size, DWORD *read_length, DWORD timeout);

/** @brief 异步写入数据。
 * @param serial 串口句柄。
 * @param data 数据地址。
 * @param write_length 输入输出长度。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_write(win_serial_handle serial, LPVOID data, DWORD *write_length);

/** @brief 等待输出完成。
 * @param serial 串口句柄。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_flush(win_serial_handle serial);

/** @brief 清空输入缓冲区。
 * @param serial 串口句柄。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_reset_input_buffer(win_serial_handle serial);

/** @brief 清空输出缓冲区。
 * @param serial 串口句柄。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_reset_output_buffer(win_serial_handle serial);

/** @brief 设置 BREAK 状态。
 * @param serial 串口句柄。
 * @param break_state 是否激活。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_update_break_state(win_serial_handle serial, BOOL break_state);

/** @brief 设置缓冲区大小。
 * @param serial 串口句柄。
 * @param receive_size 接收大小。
 * @param transmit_size 发送大小。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_buffer_size(win_serial_handle serial, DWORD receive_size, DWORD transmit_size);

/** @brief 发送软件流控字符。
 * @param serial 串口句柄。
 * @param enable 是否发送 XON。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_output_flow_control(win_serial_handle serial, BOOL enable);

/** @brief 读取 CTS 状态。
 * @param serial 串口句柄。
 * @return 状态值。 */
BOOL win_serial_read_cts(win_serial_handle serial);

/** @brief 读取 DSR 状态。
 * @param serial 串口句柄。
 * @return 状态值。 */
BOOL win_serial_read_dsr(win_serial_handle serial);

/** @brief 读取 RI 状态。
 * @param serial 串口句柄。
 * @return 状态值。 */
BOOL win_serial_read_ri(win_serial_handle serial);

/** @brief 读取 CD 状态。
 * @param serial 串口句柄。
 * @return 状态值。 */
BOOL win_serial_read_cd(win_serial_handle serial);

/** @brief 设置 RTS。
 * @param serial 串口句柄。
 * @param rts 状态。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_write_rts(win_serial_handle serial, BOOL rts);

/** @brief 设置 DTR。
 * @param serial 串口句柄。
 * @param dtr 状态。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_write_dtr(win_serial_handle serial, BOOL dtr);

/** @brief 读取 RTS 的实际状态（来自 DCB 的 fRtsControl）。
 * @param serial 串口句柄。
 * @return 被拉住时为 TRUE；HANDSHAKE/TOGGLE 等由流控接管的情况算未置位。 */
BOOL win_serial_read_rts(win_serial_handle serial);

/** @brief 读取 DTR 的实际状态（来自 DCB 的 fDtrControl）。
 * @param serial 串口句柄。
 * @return 被拉住时为 TRUE。 */
BOOL win_serial_read_dtr(win_serial_handle serial);

/** @brief 设置波特率。
 * @param serial 串口句柄。
 * @param baud_rate 波特率。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_baud_rate(win_serial_handle serial, DWORD baud_rate);

/** @brief 设置数据位。
 * @param serial 串口句柄。
 * @param byte_size 数据位。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_byte_size(win_serial_handle serial, win_serial_byte_size byte_size);

/** @brief 设置校验。
 * @param serial 串口句柄。
 * @param parity 校验方式。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_parity(win_serial_handle serial, win_serial_parity parity);

/** @brief 设置停止位。
 * @param serial 串口句柄。
 * @param stop_bits 停止位。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_stop_bits(win_serial_handle serial, win_serial_stop_bits stop_bits);

/** @brief 设置 RS485。
 * @param serial 串口句柄。
 * @param rs485_mode 是否启用。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_rs485_mode(win_serial_handle serial, BOOL rs485_mode);

/** @brief 设置 RTS/CTS 流控。
 * @param serial 串口句柄。
 * @param rts_cts 是否启用。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_rts_cts(win_serial_handle serial, BOOL rts_cts);

/** @brief 设置 DSR/DTR 流控。
 * @param serial 串口句柄。
 * @param dsr_dtr 是否启用。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_dsr_dtr(win_serial_handle serial, BOOL dsr_dtr);

/** @brief 设置 XON/XOFF 流控。
 * @param serial 串口句柄。
 * @param xonxoff 是否启用。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_xon_xoff(win_serial_handle serial, BOOL xonxoff);

/** @brief 设置读取超时。
 * @param serial 串口句柄。
 * @param timeout 超时值。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_read_timeout(win_serial_handle serial, LONG timeout);

/** @brief 设置写入超时。
 * @param serial 串口句柄。
 * @param timeout 超时值。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_write_timeout(win_serial_handle serial, LONG timeout);

/** @brief 设置字节间隔超时。
 * @param serial 串口句柄。
 * @param timeout 超时值。
 * @return 成功 TRUE，失败 FALSE。 */
BOOL win_serial_set_inter_byte_timeout(win_serial_handle serial, LONG timeout);

/** @brief 获取并清除最近错误码。
 * @param serial 串口句柄。
 * @return Windows 错误码。 */
DWORD win_serial_get_last_error(win_serial_handle serial);

#endif
