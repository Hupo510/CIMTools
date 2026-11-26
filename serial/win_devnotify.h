#ifndef WIN_SERIAL_DEVNOTIFY_H
#define WIN_SERIAL_DEVNOTIFY_H

/** @file win_devnotify.h
 * @brief Windows 串口设备到达和移除通知接口。
 */
#include <stdint.h>
#include <stdbool.h>
#include <Windows.h>
#include <dbt.h>

/** @brief 为窗口注册 COM 设备接口通知。 
 * @param hwnd 接收 WM_DEVICECHANGE 的窗口句柄。 
 */
HDEVNOTIFY win_serial_register_device_notify(HWND hwnd);

/** @brief 注销窗口上的设备通知句柄。
 * @param handle 注册返回的通知句柄。
 */
BOOL win_serial_unregister_device_notify(HDEVNOTIFY handle);

/** @brief 从设备变化消息中提取规范化的设备实例标识。
 * @param lp WM_DEVICECHANGE 消息的 LPARAM。
 * @return 静态缓冲区中的设备标识，解析失败时返回 NULL。
 */
CHAR *win_serial_device_id_from_notify(LPARAM lp);

#endif

















