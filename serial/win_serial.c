/** @file win_serial.c
 * @brief Windows 重叠 I/O 串口实现。
 */
#include "win_serial.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief 读取 Windows 调制解调器状态位。 */
static DWORD win_serial__read_modem_status(win_serial_handle serial);
/** @brief 取消指定的重叠 I/O 请求。 */
/** @brief 通过 Windows 取消接口终止指定的重叠 I/O。 */
static BOOL win_serial__cancel_overlapped_io(win_serial_handle serial, LPOVERLAPPED overlapped);
/** @brief 取消重叠 I/O 并有界等待其真正收尾（返回 FALSE 表示超时后仍被内核引用）。 */
static BOOL win_serial__cancel_and_reap(win_serial_handle serial, LPOVERLAPPED overlapped,
                                        DWORD *transferred, DWORD wait_ms);

// 串口添加前缀
/** @brief 将 COMn 转换为 Windows 设备路径 \\.\\COMn。 */
/** @brief 校验端口名称并生成 \\.\\COMn 设备路径。 */
static char *win_serial__port_with_prefix(char *dst, const char *port)
{
    const char COM_PREFIX[] = "COM";
    const char PORT_PREFIX[] = "\\\\.\\";
    if ((dst == NULL) || (port == NULL))
        return NULL;
    if (0 != memcmp(port, COM_PREFIX, strlen(COM_PREFIX)))
        return NULL;
    size_t port_len = strlen(port) + 1;
    size_t name_len = strlen(PORT_PREFIX);
    memcpy(dst, PORT_PREFIX, name_len);
    memcpy(dst + name_len, port, port_len);
    return dst;
}

// 串口打开
win_serial_handle win_serial_open(LPCSTR port_name, DWORD baud_rate, win_serial_byte_size byte_size, win_serial_stop_bits stop_bits, win_serial_parity parity, win_serial_timeout *timeout)
{
    char file_name[16];
    char *lp_port = win_serial__port_with_prefix(file_name, port_name);
    if (lp_port == NULL)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    win_serial_handle serial = (win_serial_handle)malloc(sizeof(win_serial));
    if (serial == NULL)
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    memset(serial, 0, sizeof(win_serial));
    serial->port_handle = INVALID_HANDLE_VALUE;
    serial->port_handle = CreateFileA(lp_port,
                                      GENERIC_READ | GENERIC_WRITE,
                                      0, 0,
                                      OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
                                      0);
    if (serial->port_handle == INVALID_HANDLE_VALUE)
        goto error;
    serial->baud_rate = baud_rate;
    serial->byte_size = byte_size;
    serial->parity = parity;
    serial->stop_bits = stop_bits;
    serial->read_timeout = timeout == NULL ? SERIAL_DEFAULT_TIMEOUT : timeout->read_timeout;
    serial->write_timeout = timeout == NULL ? SERIAL_DEFAULT_TIMEOUT : timeout->write_timeout;
    serial->inter_byte_timeout = timeout == NULL ? SERIAL_DEFAULT_TIMEOUT : timeout->inter_byte_timeout;
    memset(&serial->read_overlapped, 0, sizeof(OVERLAPPED));
    memset(&serial->write_overlapped, 0, sizeof(OVERLAPPED));
    memset(&serial->wait_overlapped, 0, sizeof(OVERLAPPED));
    serial->read_overlapped.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!serial->read_overlapped.hEvent)
        goto error;
    serial->write_overlapped.hEvent = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!serial->write_overlapped.hEvent)
        goto error;
    serial->wait_overlapped.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!serial->wait_overlapped.hEvent)
        goto error;
    if (!SetupComm(serial->port_handle, 4096, 4096)) // 设置4K的缓存
        goto error;
    if (!GetCommTimeouts(serial->port_handle, &serial->original_timeouts)) // 保持原始的超时配置
        goto error;
    if (!win_serial_configure_timeouts(serial)) // 设置超时参数
        goto error;
    if (!SetCommMask(serial->port_handle, EV_RXCHAR | EV_ERR))
        goto error;
    if (!win_serial_configure(serial)) // 设置DCB
        goto error;
    if (!PurgeComm(serial->port_handle, PURGE_TXCLEAR | PURGE_TXABORT | PURGE_RXCLEAR | PURGE_RXABORT)) // 清空缓存
        goto error;
    return serial;
error:
    {
        /* 保存失败原因：清理用的 CloseHandle 会把 GetLastError 改写掉 */
        DWORD saved = GetLastError();
        if (serial->wait_overlapped.hEvent != NULL)
            CloseHandle(serial->wait_overlapped.hEvent);
        if (serial->write_overlapped.hEvent != NULL)
            CloseHandle(serial->write_overlapped.hEvent);
        if (serial->read_overlapped.hEvent != NULL)
            CloseHandle(serial->read_overlapped.hEvent);
        if (serial->port_handle != INVALID_HANDLE_VALUE)
            CloseHandle(serial->port_handle);
        free(serial);
        SetLastError(saved == ERROR_SUCCESS ? ERROR_GEN_FAILURE : saved);
    }
    return NULL;
}

// 关闭串口
BOOL win_serial_close(win_serial_handle serial)
{
    if (serial == NULL)
        return FALSE;
    BOOL closed = FALSE;
    if (serial->port_handle != INVALID_HANDLE_VALUE)
    {
        SetCommTimeouts(serial->port_handle, &serial->original_timeouts);
        win_serial_cancel_read(serial);
        win_serial_cancel_write(serial);
        win_serial_cancel_wait(serial);
        CloseHandle(serial->port_handle);
        serial->port_handle = INVALID_HANDLE_VALUE;
        closed = TRUE;
    }
    /* 被标记 abandoned 的重叠操作仍可能被内核引用：不能关闭它的事件（也不能释放对象），
     * 否则驱动完成时可能写已释放/复用的句柄与内存。正常情况下三个事件在释放阶段成对关闭。 */
    if (serial->read_overlapped.hEvent != NULL && !serial->read_abandoned)
    {
        CloseHandle(serial->read_overlapped.hEvent);
        serial->read_overlapped.hEvent = NULL;
    }
    if (serial->write_overlapped.hEvent != NULL)
    {
        CloseHandle(serial->write_overlapped.hEvent);
        serial->write_overlapped.hEvent = NULL;
    }
    if (serial->wait_overlapped.hEvent != NULL && !serial->wait_abandoned)
    {
        CloseHandle(serial->wait_overlapped.hEvent);
        serial->wait_overlapped.hEvent = NULL;
    }
    return closed;
}

// 销毁串口
BOOL win_serial_destroy(win_serial_handle serial)
{
    if (serial == NULL)
        return FALSE;
    win_serial_close(serial); // 确保关闭
    /* 极端情况下驱动没有按时完成取消：该对象仍被内核引用，故意不 free，
     * 避免释放后使用；正常路径（两标志都为 FALSE）照常释放。 */
    if (serial->read_abandoned || serial->wait_abandoned)
        return TRUE;
    free(serial);
    return TRUE;
}

// 取消阻塞读取操作，可能会从其他线程调用
BOOL win_serial_cancel_read(win_serial_handle serial)
{
    return win_serial__cancel_overlapped_io(serial, &serial->read_overlapped);
}

// 取消阻塞写入操作，可能从其他线程调用
BOOL win_serial_cancel_write(win_serial_handle serial)
{
    return win_serial__cancel_overlapped_io(serial, &serial->write_overlapped);
}

// 取消"等数据"的等待，可能从其他线程调用（关闭、清理时用）
BOOL win_serial_cancel_wait(win_serial_handle serial)
{
    return win_serial__cancel_overlapped_io(serial, &serial->wait_overlapped);
}

// 阻塞等到"输入缓冲里有数据"（EV_RXCHAR）。数据一到，驱动的完成例程就把它唤醒，
// 所以没有数据时这个线程一个唤醒都不产生——收包循环因此可以完全不用 Sleep 轮询。
//
// 同时等一个宿主事件 kick：清理/关闭时 SetEvent 就能立刻叫醒它。**不要改成"只等
// 数据 + 外部 CancelIoEx"**：CancelIoEx 可能赶在 WaitCommEvent 真正挂起之前到达，
// 那一下就白取消了，线程要睡满一个超时才会回来看请求（表现为点了清理没反应）。
BOOL win_serial_wait_rx(win_serial_handle serial, HANDLE kick, DWORD timeout)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    if (serial->wait_abandoned)
    {
        /* 上一次取消没能按时收尾，该 OVERLAPPED 仍被内核占用：不能再次发起 WaitCommEvent */
        serial->last_error = ERROR_IO_DEVICE;
        return FALSE;
    }
    serial->last_error = ERROR_SUCCESS;
    serial->wait_mask = 0;
    ResetEvent(serial->wait_overlapped.hEvent);
    if (!WaitCommEvent(serial->port_handle, &serial->wait_mask, &serial->wait_overlapped))
    {
        DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING)
        {
            serial->last_error = err;
            return FALSE;
        }
    }
    HANDLE wait_on[2] = { serial->wait_overlapped.hEvent, kick };
    DWORD wait_result = WaitForMultipleObjects(kick != NULL ? 2 : 1, wait_on, FALSE,
                                               timeout == 0 ? INFINITE : timeout);
    if (wait_result != WAIT_OBJECT_0)
    {
        /* 超时 / 被宿主叫醒 / 等待出错：撤销这次等待并有界等待它真正结束（不能用无上限的
         * GetOverlappedResult(TRUE)，否则驱动不及时响应取消会把收包线程/关闭流程永远卡住）。
         * 超时仍没收尾就标记 abandoned：绝不再复用这个 OVERLAPPED，也不再释放它。 */
        DWORD transferred = 0;
        if (!win_serial__cancel_and_reap(serial, &serial->wait_overlapped, &transferred,
                                         WIN_SERIAL_CANCEL_WAIT_MS))
        {
            serial->wait_abandoned = TRUE;
            serial->last_error = ERROR_IO_DEVICE;
            return FALSE;
        }
        serial->last_error = wait_result == WAIT_TIMEOUT ? WAIT_TIMEOUT : ERROR_OPERATION_ABORTED;
        return FALSE;
    }
    DWORD transferred = 0;
    if (!GetOverlappedResult(serial->port_handle, &serial->wait_overlapped, &transferred, FALSE))
    {
        serial->last_error = GetLastError();
        return FALSE;
    }
    return TRUE;
}

// 返回当前输入缓冲区中的字节数
DWORD win_serial_in_waiting(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return 0;
    DWORD flags = 0;
    COMSTAT comstat = {0};
    if (!ClearCommError(serial->port_handle, &flags, &comstat))
        return 0;
    return comstat.cbInQue;
}

// 返回输出缓冲区中的字节数
DWORD win_serial_out_waiting(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return 0;
    DWORD flags = 0;
    COMSTAT comstat = {0};
    if (!ClearCommError(serial->port_handle, &flags, &comstat))
        return 0;
    return comstat.cbOutQue;
}

// 从串行端口读取大小字节。如果设置了超时，则可能需要个字符。在没有超时的情况下，它将阻塞，直到读取请求的字节数
LPVOID win_serial_read(win_serial_handle serial, LPVOID caller_buffer, DWORD size, DWORD *read_length, DWORD timeout)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE) || size == 0)
        return NULL;
    if (serial->read_abandoned)
    {
        /* 上一次取消没能按时收尾，read_overlapped 仍被内核引用：不能再次发起 ReadFile */
        serial->last_error = ERROR_IO_DEVICE;
        return NULL;
    }
    serial->last_error = ERROR_SUCCESS;
    DWORD errors = 0, available = 0, transferred = 0;
    COMSTAT comstat = {0};
    if (!ClearCommError(serial->port_handle, &errors, &comstat))
        return NULL;
    available = min(comstat.cbInQue, size);
    if (available == 0 && timeout != 0)
        available = size;
    if (available == 0)
        return NULL;
    LPVOID read_buffer = caller_buffer;
    BOOL owns_buffer = FALSE;
    if (read_buffer == NULL)
    {
        read_buffer = malloc(available);
        owns_buffer = TRUE;
    }
    if (read_buffer == NULL)
        return NULL;
    ResetEvent(serial->read_overlapped.hEvent);
    if (!ReadFile(serial->port_handle, read_buffer, available, &transferred, &serial->read_overlapped))
    {
        serial->last_error = GetLastError();
        if (serial->last_error != ERROR_SUCCESS && serial->last_error != ERROR_IO_PENDING)
            goto fail;
    }
    /* 使用事件等待重叠读取完成；有限超时到期后取消请求并保留已完成字节数。
     * 取消后的收尾改为有界等待（见 win_serial__cancel_and_reap）：超时仍没收尾就
     * 标记 read_abandoned，既不复用也不释放这个 OVERLAPPED。 */
    DWORD wait_result = WaitForSingleObject(serial->read_overlapped.hEvent, timeout == 0 ? INFINITE : timeout);
    if (wait_result != WAIT_OBJECT_0)
    {
        DWORD saved_wait_error = GetLastError();
        if (!win_serial__cancel_and_reap(serial, &serial->read_overlapped, &transferred,
                                         WIN_SERIAL_CANCEL_WAIT_MS))
        {
            serial->read_abandoned = TRUE;
            serial->last_error = ERROR_IO_DEVICE;
            if (read_length != NULL)
                *read_length = 0;
            goto fail;
        }
        if (wait_result == WAIT_TIMEOUT)
        {
            serial->last_error = WAIT_TIMEOUT;
        }
        else
        {
            serial->last_error = wait_result == WAIT_FAILED ? saved_wait_error : ERROR_OPERATION_ABORTED;
            if (serial->last_error != ERROR_OPERATION_ABORTED)
                goto fail;
        }
    }
    else if (!GetOverlappedResult(serial->port_handle, &serial->read_overlapped, &transferred, FALSE))
    {
        serial->last_error = GetLastError();
        if (serial->last_error != ERROR_OPERATION_ABORTED)
            goto fail;
    }
    if (read_length != NULL)
        *read_length = transferred;
    if (transferred == 0 && owns_buffer)
    {
        free(read_buffer);
        return NULL;
    }
    return read_buffer;
fail:
    if (owns_buffer)
        free(read_buffer);
    return NULL;
}

// 通过串行端口输出给定的字节字符串
BOOL win_serial_write(win_serial_handle serial, LPVOID data, DWORD *write_length)
{
    if ((data == NULL) || (write_length == NULL) || (*write_length == 0))
        return FALSE;
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->last_error = ERROR_SUCCESS;
    DWORD n = 0;
    if (!WriteFile(serial->port_handle, data, *write_length, &n, &serial->write_overlapped))
    {
        serial->last_error = GetLastError();
        if ((serial->last_error != ERROR_IO_PENDING) && (serial->last_error != ERROR_SUCCESS))
            return FALSE;
    }
    if (!GetOverlappedResult(serial->port_handle, &serial->write_overlapped, &n, TRUE))
    {
        serial->last_error = GetLastError();
        if (serial->last_error != ERROR_OPERATION_ABORTED)
            return FALSE;
        if (*write_length != n)
            return FALSE;
    }
    *write_length = n;
    return TRUE;
}

// 文件类对象的刷新。在这种情况下，请等待所有数据写入
BOOL win_serial_flush(win_serial_handle serial)
{
    while (win_serial_out_waiting(serial))
        Sleep(50);
    return TRUE;
}

// 清除输入缓冲区，丢弃缓冲区中的所有内容
BOOL win_serial_reset_input_buffer(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    return PurgeComm(serial->port_handle, PURGE_RXCLEAR | PURGE_RXABORT);
}

// 清除输出缓冲区，中止当前输出并丢弃缓冲区中的所有内容
BOOL win_serial_reset_output_buffer(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    return PurgeComm(serial->port_handle, PURGE_TXCLEAR | PURGE_TXABORT);
}

// 向驱动程序推荐缓冲区大小（设备驱动程序可以忽略此值）。必须在端口打开后调用
BOOL win_serial_set_buffer_size(win_serial_handle serial, DWORD receive_size, DWORD transmit_size)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    return SetupComm(serial->port_handle, receive_size, transmit_size);
}

// 手动控制流量-启用软件流量控制时。
// 这将与从其他设备接收XON（真）或XOFF（假）并相应地控制传输的情况相同
BOOL win_serial_set_output_flow_control(win_serial_handle serial, BOOL enable)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    return EscapeCommFunction(serial->port_handle, enable ? SETXON : SETXOFF);
}

// 读取终端状态行：清除发送
BOOL win_serial_read_cts(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    return MS_CTS_ON & win_serial__read_modem_status(serial);
}

// 读取终端状态行：数据集就绪
BOOL win_serial_read_dsr(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    return MS_DSR_ON & win_serial__read_modem_status(serial);
}

// 读取终端状态行：振铃指示器
BOOL win_serial_read_ri(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    return MS_RING_ON & win_serial__read_modem_status(serial);
}

// 读取终端状态行：载波检测
BOOL win_serial_read_cd(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    return MS_RLSD_ON & win_serial__read_modem_status(serial);
}

// 设置终端状态行：请求发送
BOOL win_serial_write_rts(win_serial_handle serial, BOOL rts)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->rts_state = rts;
    return EscapeCommFunction(serial->port_handle, rts ? SETRTS : CLRRTS);
}

// 读取终端状态行：请求发送。
// 引脚电平本身没有查询接口，最接近"线路现在是什么样"的就是 DCB 里的
// fRtsControl：ENABLE 表示这根线被我们拉住，DISABLE 表示放开，HANDSHAKE /
// TOGGLE 表示由硬件流控或发送节奏接管（此时用户控制不了它，按放开算）。
// 读不到 DCB 时退回库内记录的值，至少不会让界面凭空乱跳。
BOOL win_serial_read_rts(win_serial_handle serial)
{
    DCB dcb;
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    if (!GetCommState(serial->port_handle, &dcb))
        return serial->rts_state;
    serial->rts_state = (dcb.fRtsControl == RTS_CONTROL_ENABLE);
    return serial->rts_state;
}

// 设置终端状态行：数据终端就绪
BOOL win_serial_write_dtr(win_serial_handle serial, BOOL dtr)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->dtr_state = dtr;
    return EscapeCommFunction(serial->port_handle, dtr ? SETDTR : CLRDTR);
}

// 读取终端状态行：数据终端就绪。与 win_serial_read_rts 同理，看 DCB 的
// fDtrControl：ENABLE 才是"这根线被拉住"，HANDSHAKE 归流控管。
BOOL win_serial_read_dtr(win_serial_handle serial)
{
    DCB dcb;
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    if (!GetCommState(serial->port_handle, &dcb))
        return serial->dtr_state;
    serial->dtr_state = (dcb.fDtrControl == DTR_CONTROL_ENABLE);
    return serial->dtr_state;
}

// 设置断点：控制TXD。激活后，可以进行传输
BOOL win_serial_update_break_state(win_serial_handle serial, BOOL break_state)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    if (break_state)
        return SetCommBreak(serial->port_handle);
    else
        return ClearCommBreak(serial->port_handle);
}

BOOL win_serial_set_baud_rate(win_serial_handle serial, DWORD baud_rate)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->baud_rate = baud_rate;
    return win_serial_configure(serial);
}
BOOL win_serial_set_byte_size(win_serial_handle serial, win_serial_byte_size byte_size)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->byte_size = byte_size;
    return win_serial_configure(serial);
}
BOOL win_serial_set_parity(win_serial_handle serial, win_serial_parity parity)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->parity = parity;
    return win_serial_configure(serial);
}
BOOL win_serial_set_stop_bits(win_serial_handle serial, win_serial_stop_bits stop_bits)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->stop_bits = stop_bits;
    return win_serial_configure(serial);
}

BOOL win_serial_set_rs485_mode(win_serial_handle serial, BOOL rs485_mode)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->rs485_mode = rs485_mode;
    return win_serial_configure(serial);
}
BOOL win_serial_set_rts_cts(win_serial_handle serial, BOOL rts_cts)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->rts_cts = rts_cts;
    return win_serial_configure(serial);
}
BOOL win_serial_set_dsr_dtr(win_serial_handle serial, BOOL dsr_dtr)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->dsr_dtr = dsr_dtr;
    return win_serial_configure(serial);
}
BOOL win_serial_set_xon_xoff(win_serial_handle serial, BOOL xonxoff)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->xon_xoff = xonxoff;
    return win_serial_configure(serial);
}
BOOL win_serial_set_read_timeout(win_serial_handle serial, LONG timeout)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->read_timeout = timeout;
    return win_serial_configure_timeouts(serial);
}
BOOL win_serial_set_write_timeout(win_serial_handle serial, LONG timeout)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->write_timeout = timeout;
    return win_serial_configure_timeouts(serial);
}
BOOL win_serial_set_inter_byte_timeout(win_serial_handle serial, LONG timeout)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    serial->inter_byte_timeout = timeout;
    return win_serial_configure_timeouts(serial);
}

// 获取上一次的错误
DWORD win_serial_get_last_error(win_serial_handle serial)
{
    if (serial == NULL)
        return ERROR_SUCCESS;
    DWORD error = serial->last_error;
    serial->last_error = ERROR_SUCCESS;
    return error;
}

// 重新配置超时参数
BOOL win_serial_configure_timeouts(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    COMMTIMEOUTS timeouts = {0}; // https://blog.csdn.net/kfhzy/article/details/10076191
    if (serial->read_timeout < 0)
    { // 默认全部0
        timeouts.ReadIntervalTimeout = 0;
        timeouts.ReadTotalTimeoutMultiplier = 0;
        timeouts.ReadTotalTimeoutConstant = 0;
    }
    else if (serial->read_timeout == 0)
    { // 读操作将立即返回存放在输入缓冲区的字符
        timeouts.ReadIntervalTimeout = MAXDWORD;
        timeouts.ReadTotalTimeoutMultiplier = 0;
        timeouts.ReadTotalTimeoutConstant = 0;
    }
    else
    {
        timeouts.ReadIntervalTimeout = 0;                         // 任意相邻连个字符之间的超时设置
        timeouts.ReadTotalTimeoutMultiplier = 0;                  // 读操作总的超时时间的系数
        timeouts.ReadTotalTimeoutConstant = serial->read_timeout; // 读操作总的超时时间的修正常量
    }
    if ((serial->read_timeout > 0) && (serial->inter_byte_timeout > 0))
        timeouts.ReadIntervalTimeout = serial->inter_byte_timeout; // 任意相邻连个字符之间的超时设置
    if (serial->write_timeout < 0)
    { // 默认全部0
        timeouts.WriteTotalTimeoutConstant = 0;
        timeouts.WriteTotalTimeoutMultiplier = 0;
    }
    else if (serial->write_timeout == 0)
    { // 写操作无超时
        timeouts.WriteTotalTimeoutConstant = MAXDWORD;
        timeouts.WriteTotalTimeoutMultiplier = 0;
    }
    else
    {
        timeouts.WriteTotalTimeoutConstant = serial->write_timeout; // 写操作总的超时时间的修正常量
        timeouts.WriteTotalTimeoutMultiplier = 0;                   // 写操作总的超时时间的修正常量
    }
    return SetCommTimeouts(serial->port_handle, &timeouts);
}

// 重新配置端口
BOOL win_serial_configure(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    DCB comDCB = {0};
    comDCB.DCBlength = sizeof(DCB);
    if (!GetCommState(serial->port_handle, &comDCB))
        return FALSE;
    comDCB.BaudRate = serial->baud_rate;
    comDCB.ByteSize = serial->byte_size;
    comDCB.StopBits = serial->stop_bits;
    comDCB.Parity = serial->parity;
    comDCB.fParity = serial->parity == WIN_SERIAL_NO_PARITY ? FALSE : TRUE;
    comDCB.fBinary = TRUE; // 使能二进制传输
    if (serial->rs485_mode)
    {
        comDCB.fRtsControl = RTS_CONTROL_TOGGLE;
        comDCB.fOutxCtsFlow = FALSE;
    }
    else
    {
        if (serial->rts_cts)
            comDCB.fRtsControl = RTS_CONTROL_HANDSHAKE;
        else
            comDCB.fRtsControl = serial->rts_state ? RTS_CONTROL_ENABLE : RTS_CONTROL_DISABLE;
        comDCB.fOutxCtsFlow = serial->rts_cts;
    }
    if (serial->dsr_dtr)
        comDCB.fDtrControl = DTR_CONTROL_HANDSHAKE;
    else
        comDCB.fDtrControl = serial->dtr_state ? DTR_CONTROL_ENABLE : DTR_CONTROL_DISABLE;
    comDCB.fOutxDsrFlow = serial->dsr_dtr;
    comDCB.fOutX = serial->xon_xoff;
    comDCB.fInX = serial->xon_xoff;
    comDCB.fNull = FALSE;
    comDCB.fErrorChar = FALSE;
    comDCB.fAbortOnError = FALSE;
    comDCB.XonChar = 17;  // DC1
    comDCB.XoffChar = 19; // C3
    return SetCommState(serial->port_handle, &comDCB);
}

// 取消阻塞读取操作，可能会从其他线程调用
/** @brief 取消指定的重叠 I/O 请求。 */
/** @brief 通过 Windows 取消接口终止指定的重叠 I/O。 */
static BOOL win_serial__cancel_overlapped_io(win_serial_handle serial, LPOVERLAPPED overlapped)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return FALSE;
    return CancelIoEx(serial->port_handle, overlapped);
}

/* 取消指定 OVERLAPPED 的重叠操作，并等待它真正结束：
 *   - 返回 TRUE：操作已结束（成功、被取消或出错都算结束），*transferred 写完成字节数；
 *   - 返回 FALSE：等待超过 wait_ms 仍未完成，该 OVERLAPPED 仍被内核引用（不可复用/释放）。
 * 不用 GetOverlappedResult(..., TRUE) 是因为驱动/过滤驱动若迟迟不响应取消，会让调用线程
 * 永久阻塞（进而拖死收包线程和关闭串口流程）；这里改成短切片轮询 + 有界总超时。 */
static BOOL win_serial__cancel_and_reap(win_serial_handle serial, LPOVERLAPPED overlapped,
                                        DWORD *transferred, DWORD wait_ms)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE) || overlapped == NULL)
        return FALSE;
    CancelIoEx(serial->port_handle, overlapped);
    ULONGLONG deadline = GetTickCount64() + wait_ms;
    for (;;)
    {
        DWORD got = 0;
        if (GetOverlappedResult(serial->port_handle, overlapped, &got, FALSE))
        {
            if (transferred != NULL)
                *transferred = got;
            return TRUE;
        }
        DWORD err = GetLastError();
        if (err != ERROR_IO_INCOMPLETE)
        {
            if (transferred != NULL)
                *transferred = got;
            return TRUE;
        }
        ULONGLONG now = GetTickCount64();
        if (now >= deadline)
        {
            if (transferred != NULL)
                *transferred = got;
            return FALSE;
        }
        DWORD slice = (DWORD)(deadline - now);
        if (slice > 15)
            slice = 15;
        WaitForSingleObject(overlapped->hEvent, slice);
    }
}

/** @brief 读取 Windows 调制解调器状态位。 */
static DWORD win_serial__read_modem_status(win_serial_handle serial)
{
    if ((serial == NULL) || (serial->port_handle == INVALID_HANDLE_VALUE))
        return 0;
    DWORD stat = 0;
    if (!GetCommModemStatus(serial->port_handle, &stat))
        return 0;
    return stat;
}



















