/** @file win_listports.c
 * @brief Windows 串口模块实现。
 */
#include "win_listports.h"
#include <Windows.h>
#include <SetupApi.h>
#include <initguid.h>
#include <devguid.h>
#include <devpkey.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

/** @brief Windows FILETIME 与 Unix 时间纪元之间的偏移量。 */
#define EPOCH_AS_FILETIME 116444736000000000

/** @brief 把 Windows 宽字符文本转换成 CUI 使用的 UTF-8。 */
static void win_serial__wide_to_utf8(const wchar_t *source, char *dest, size_t capacity)
{
    if (dest == NULL || capacity == 0)
        return;
    dest[0] = '\0';
    if (source == NULL || source[0] == L'\0')
        return;
    WideCharToMultiByte(CP_UTF8, 0, source, -1, dest, (int)capacity, NULL, NULL);
    dest[capacity - 1] = '\0';
}

/** @brief 创建并深拷贝一个串口信息对象。 */
/** @brief 分配并复制串口名称、设备描述和设备标识。 */
static win_serial_port_info *win_serial__port_info_new(const char *port_name, const char *device_description, const char *device_id, uint64_t file_time)
{
    win_serial_port_info *info = (win_serial_port_info *)calloc(1, sizeof(win_serial_port_info));
    size_t name_len = strlen(port_name) + 1;
    char *name_ptr = (char *)malloc(name_len);
    memcpy(name_ptr, port_name, name_len);
    info->port_name = name_ptr;
    size_t desc_len = strlen(device_description) + 1;
    char *desc_ptr = (char *)malloc(desc_len);
    memcpy(desc_ptr, device_description, desc_len);
    info->device_description = desc_ptr;
    size_t id_len = strlen(device_id) + 1;
    char *id_ptr = (char *)malloc(id_len);
    memcpy(id_ptr, device_id, id_len);
    info->device_id = id_ptr;
    info->file_time = file_time;
    return info;
}

/** @brief 释放串口信息对象及其字符串成员。 */
/** @brief 释放端口信息及其拥有的字符串内存。 */
static void win_serial__port_info_free(win_serial_port_info *info)
{
    if (info == NULL)
        return;
    free((void *)info->port_name);
    free((void *)info->device_description);
    free((void *)info->device_id);
    free((void *)info);
}

/** @brief 将端口信息追加到动态列表并按需扩容。 */
/** @brief 将端口对象加入动态数组并在容量不足时扩容。 */
static win_serial_port_list *win_serial__port_list_append(win_serial_port_list *list, win_serial_port_info *info)
{
    if (list == NULL)
    {
        list = (win_serial_port_list *)calloc(1, sizeof(win_serial_port_list));
        list->length = 0;
        list->capacity = 2;
        list->items = (win_serial_port_info **)malloc(sizeof(win_serial_port_info *) * list->capacity);
    }
    if (info == NULL)
        return list;
    if ((list->length + 1) > list->capacity) // 需要扩充
    {
        size_t cap = list->capacity;
        win_serial_port_info **items = list->items;
        list->capacity *= 2;
        list->items = (win_serial_port_info **)malloc(sizeof(win_serial_port_info *) * list->capacity);
        memcpy(list->items, items, sizeof(win_serial_port_info *) * cap);
        free((void *)items);
    }
    list->items[list->length] = info;
    list->length++;
    return list;
}

/** @brief 释放列表及全部成员。 */
/** @brief 逆序释放列表中的端口对象和数组。 */
static win_serial_port_list *win_serial__port_list_free(win_serial_port_list *list)
{
    if (list == NULL)
        return NULL;
    for (size_t i = 0; i < list->length; i++)
        win_serial__port_info_free(list->items[i]);
    free((void *)list->items);
    free((void *)list);
    return NULL;
}

// 串口列表追加信息
win_serial_port_list *win_serial_list_ports_append(win_serial_port_list *list, const char *port_name, const char *device_description, const char *device_id, uint64_t file_time)
{
    win_serial_port_info *item = win_serial__port_info_new(port_name, device_description, device_id, file_time);
    return win_serial__port_list_append(list, item);
}

/** @brief 读取系统当前存在的串口设备。 */
win_serial_port_list *win_serial_list_ports_get(void)
{
    win_serial_port_list *list = NULL; // 收集端口列表
    HDEVINFO device_info = SetupDiGetClassDevsW((const GUID *)&GUID_DEVCLASS_PORTS, NULL, NULL, DIGCF_PRESENT);
    if (device_info == INVALID_HANDLE_VALUE)
        return NULL;
    for (int index = 0;; index++)
    {
        SP_DEVINFO_DATA device_data = {0};
        device_data.cbSize = sizeof(SP_DEVINFO_DATA);
        if (!SetupDiEnumDeviceInfo(device_info, index, &device_data))
            break;
        HKEY device_key = SetupDiOpenDevRegKey(device_info, &device_data, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE);
        if (device_key == INVALID_HANDLE_VALUE)
            continue;
        char port_name[256] = ""; // 端口名
        DWORD value_size = sizeof(port_name);
        DWORD value_type = 0;
        LONG registry_result = RegQueryValueExA(device_key, "PortName", NULL, &value_type, (LPBYTE)port_name, &value_size);
        RegCloseKey(device_key);
        if ((registry_result != ERROR_SUCCESS) || (value_type != REG_SZ))
            continue;
        port_name[sizeof(port_name) - 1] = '\0';
        wchar_t wide_description[MAX_PATH + 1] = {0}; // 设备描述（宽字符）
        char device_description[MAX_PATH * 3 + 1] = ""; // UTF-8 设备描述
        /* 部分虚拟串口没有 SPDRP_DEVICEDESC；名称仍可枚举，描述交给界面显示默认值。 */
        if (SetupDiGetDeviceRegistryPropertyW(device_info, &device_data, SPDRP_DEVICEDESC, NULL,
                                             (PBYTE)wide_description, sizeof(wide_description), NULL))
            win_serial__wide_to_utf8(wide_description, device_description, sizeof(device_description));
        char device_id[MAX_PATH + 1] = ""; // 设备实例ID
        if (!SetupDiGetDeviceInstanceIdA(device_info, &device_data, device_id, sizeof(device_id) - 1, NULL))
            continue;
        _strupr_s(device_id, sizeof(device_id)); // 设备实例ID统一转换成大写
        uint64_t ft = 0;                         // 最后挂载时间(部分系统获取失败,置0不影响列表显示)
        DEVPROPTYPE property_type = 0;
        FILETIME file_time = {0};
        const DEVPROPKEY propkey = DEVPKEY_Device_LastArrivalDate; // 最后挂载时间
        if (SetupDiGetDevicePropertyW(device_info, &device_data, &propkey, &property_type, (PBYTE)&file_time, sizeof(file_time), NULL, 0))
        {
            ft = file_time.dwLowDateTime + ((uint64_t)file_time.dwHighDateTime << 32);
            // ft -= EPOCH_AS_FILETIME; // 减去偏移时间
            // ft /= 10000;             // 转换成ms数
        }
        win_serial_port_info *item = win_serial__port_info_new(port_name, device_description, device_id, ft);
        list = win_serial__port_list_append(list, item);
    }
    SetupDiDestroyDeviceInfoList(device_info); // 删除设备信息集并释放所有关联的内存
    return list;
}

/** @brief 根据设备实例 ID 查询端口信息。 */
win_serial_port_info *win_serial_port_info_from_id(const char *device_instance_id)
{
    HDEVINFO device_info = INVALID_HANDLE_VALUE;
    SP_DEVINFO_DATA device_data = {0};
    device_data.cbSize = sizeof(SP_DEVINFO_DATA);
    win_serial_port_info *info = NULL;

    device_info = SetupDiCreateDeviceInfoList(NULL, NULL); // 创建设备信息集
    if (device_info == INVALID_HANDLE_VALUE)
        return NULL;
    if (!SetupDiOpenDeviceInfoA(device_info, device_instance_id, NULL, 0, &device_data)) // 直接通过实例ID打开设备信息
        goto destroy;

    HKEY device_key = SetupDiOpenDevRegKey(device_info, &device_data, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE);
    if (device_key == INVALID_HANDLE_VALUE)
        goto destroy;
    char port_name[256] = ""; // 端口名
    DWORD value_size = sizeof(port_name);
    DWORD value_type = 0;
    LONG registry_result = RegQueryValueExA(device_key, "PortName", NULL, &value_type, (LPBYTE)port_name, &value_size);
    RegCloseKey(device_key);
    if ((registry_result != ERROR_SUCCESS) || (value_type != REG_SZ))
        goto destroy;
    port_name[sizeof(port_name) - 1] = '\0';
    wchar_t wide_description[MAX_PATH + 1] = {0}; // 设备描述（宽字符）
    char device_description[MAX_PATH * 3 + 1] = ""; // UTF-8 设备描述
    if (SetupDiGetDeviceRegistryPropertyW(device_info, &device_data, SPDRP_DEVICEDESC, NULL,
                                         (PBYTE)wide_description, sizeof(wide_description), NULL))
        win_serial__wide_to_utf8(wide_description, device_description, sizeof(device_description));
    uint64_t ft = 0; // 最后挂载时间(部分系统获取失败,置0不影响使用)
    DEVPROPTYPE property_type = 0;
    FILETIME file_time = {0};
    const DEVPROPKEY propkey = DEVPKEY_Device_LastArrivalDate; // 最后挂载时间
    if (SetupDiGetDevicePropertyW(device_info, &device_data, &propkey, &property_type, (PBYTE)&file_time, sizeof(file_time), NULL, 0))
    {
        ft = file_time.dwLowDateTime + ((uint64_t)file_time.dwHighDateTime << 32);
        // ft -= EPOCH_AS_FILETIME; // 减去偏移时间
        // ft /= 10000;             // 转换成ms数
    }
    info = win_serial__port_info_new(port_name, device_description, device_instance_id, ft);

destroy:
    SetupDiDestroyDeviceInfoList(device_info);
    return info;
}

// 串口端口信息释放
void win_serial_port_info_free(win_serial_port_info *info)
{
    win_serial__port_info_free(info);
}

// 串口列表端口列表排序
void win_serial_list_ports_sort(win_serial_port_list *list)
{
    if (list == NULL)
        return;
    size_t i, j;
    win_serial_port_info *info;
    for (i = 0; i + 1 < list->length; i++)
    {
        for (j = 0; j + 1 < list->length - i; j++)
        {
            if (list->items[j]->file_time < list->items[j + 1]->file_time)
            {
                info = list->items[j];
                list->items[j] = list->items[j + 1];
                list->items[j + 1] = info;
            }
        }
    }
}

// 串口列表端口列表释放
void win_serial_list_ports_free(win_serial_port_list *list)
{
    win_serial__port_list_free(list);
}



