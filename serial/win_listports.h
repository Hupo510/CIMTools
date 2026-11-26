#ifndef WIN_SERIAL_LISTPORTS_H
#define WIN_SERIAL_LISTPORTS_H

/** @file win_listports.h
 * @brief Windows SetupAPI 串口枚举接口。
 */
#include <stdint.h>

typedef struct
{
    const char *port_name;          /**< 端口名称。 */
    const char *device_description; /**< 设备描述。 */
    const char *device_id;          /**< 设备实例 ID。 */
    uint64_t file_time;             /**< 设备最近接入时间。 */
} win_serial_port_info;

/** @brief 动态管理串口设备信息指针的列表。 */
typedef struct
{
    size_t length;                /**< 当前元素数量。 */
    size_t capacity;              /**< 已分配元素容量。 */
    win_serial_port_info **items; /**< 元素指针数组。 */
} win_serial_port_list;

/** @brief 枚举当前存在的串口设备。
 * @return 新建列表，调用者必须释放；没有设备或系统调用失败时返回 NULL。
 */
win_serial_port_list *win_serial_list_ports_get(void);

/** @brief 按设备最近接入时间降序排列。
 * @param list 待排序的端口列表。
 */
void win_serial_list_ports_sort(win_serial_port_list *list);

/** @brief 释放串口列表及其所有元素。
 * @param list 要释放的列表，可以为 NULL。
 */
void win_serial_list_ports_free(win_serial_port_list *list);

/** @brief 创建一个端口信息并追加到列表末尾。
 * @param list 原列表，可以为 NULL。
 * @param port_name 端口名称。
 * @param device_description 设备描述。
 * @param device_id 设备实例标识。
 * @param file_time 设备最近接入时间。
 * @return 返回追加后的列表，失败时返回原列表。
 */
win_serial_port_list *win_serial_list_ports_append(win_serial_port_list *list, const char *port_name,
                                                   const char *device_description, const char *device_id, uint64_t file_time);
/** @brief 根据设备实例标识查询单个端口信息。
 * @param device_instance_id 设备实例标识。
 * @return 返回新建信息，查询失败时返回 NULL。
 */
win_serial_port_info *win_serial_port_info_from_id(const char *device_instance_id);

/** @brief 释放单个端口信息对象。
 * @param info 要释放的端口信息。
 */
void win_serial_port_info_free(win_serial_port_info *info);

#endif




