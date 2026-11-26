/** @file win_devnotify.c
 * @brief Windows 串口模块实现。
 */
#include "win_devnotify.h"
#include <string.h>

/* COM 设备类注册表信息。 */
// 定义 GUID_DEVINTERFACE_COMPORT，来源于 Windows 串口设备接口定义。
/** @brief COM 设备接口类别 GUID。 */
const GUID win_serial_com_port_guid = {0x86e0d1e0, 0x8089, 0x11d0, {0x9c, 0xe4, 0x08, 0x00, 0x3e, 0x30, 0x1f, 0x73}};

/** @brief 注册 COM 设备接口到达/移除通知。 */
HDEVNOTIFY win_serial_register_device_notify(HWND hwnd)
{
    DEV_BROADCAST_DEVICEINTERFACE notification_filter;
    ZeroMemory(&notification_filter, sizeof(notification_filter));
    notification_filter.dbcc_size = sizeof(DEV_BROADCAST_DEVICEINTERFACE);
    notification_filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    notification_filter.dbcc_classguid = win_serial_com_port_guid;
    return RegisterDeviceNotification(hwnd, &notification_filter, DEVICE_NOTIFY_WINDOW_HANDLE);
}

/** @brief 注销之前注册的设备通知。 */
BOOL win_serial_unregister_device_notify(HDEVNOTIFY handle)
{
    return UnregisterDeviceNotification(handle);
}

/** @brief 从 WM_DEVICECHANGE 参数解析并规范化设备实例 ID。 */
CHAR *win_serial_device_id_from_notify(LPARAM lp)
{
    PDEV_BROADCAST_DEVICEINTERFACE dbif = (PDEV_BROADCAST_DEVICEINTERFACE)lp;
    if (dbif == NULL || dbif->dbcc_devicetype != DBT_DEVTYP_DEVICEINTERFACE)
        return NULL;
    static CHAR str[MAX_PATH + 1] = "";
#ifdef UNICODE
    int len = WideCharToMultiByte(CP_ACP, 0, dbif->dbcc_name, -1, str, MAX_PATH, NULL, NULL);
    str[len] = '\0'; // 结束符号
#else
    int len = (int)strlen(dbif->dbcc_name);
    memcpy(str, dbif->dbcc_name, len);
    str[len] = '\0'; // 结束符号
#endif
    char *cursor = str, *end_cursor = NULL;
    if (strncmp(cursor, "\\\\?\\", 4) == 0)
        cursor += 4; // 去除头部 "\\?\"
    size_t size = strlen(cursor);
    for (size_t i = 0; i < size; i++)
    {
        if (cursor[i] != '#')
            continue;
        cursor[i] = '\\'; // #号替换为'\'
        if (cursor[i + 1] == '{')
            end_cursor = cursor + i; // 查找最后的#{guid}位置
    }
    if (end_cursor != NULL)
        *end_cursor = '\0'; // 截断#{guid}
    _strupr_s(cursor, sizeof(str)); // 转换为大写
    return cursor;
}






















