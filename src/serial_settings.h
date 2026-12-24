/* ============================================================================
 *  serial_settings.h —— 「串口参数设置」抽屉
 * ----------------------------------------------------------------------------
 *  设置菜单 →「串口参数…」打开右侧抽屉（cui_sheet）：
 *    1. 自定义波特率管理：查看已保存的自定义波特率（不含 11 档内置波特率），
 *       输入新速率添加、单条删除、设为默认波特率（last_baud）或一键清空；
 *       改动写 config.json 的 uart.bauds（删除带墓碑防并集复活）并立即重建
 *       串口页的波特率下拉候选池。
 *    2. 串口日志写入目录：查看/修改原始串口日志（rawlog）的默认写入目录
 *       （config.json 的 uart.log_dir），支持浏览选择目录、保存前规范化与
 *       可写性检查、一键恢复默认（<配置目录>\logs）及在资源管理器中打开。
 *    3. 日志统计与清理：统计生效目录直属 *.log 的数量、累计大小、正在写入
 *       占用、7/30 天前可清理体积；按「7 天前 / 30 天前 / 全部」两步确认清理，
 *       自动跳过正在写入的日志，不递归子目录、不碰非 .log 文件。
 * ==========================================================================*/
#ifndef CIMTOOLS_SERIAL_SETTINGS_H
#define CIMTOOLS_SERIAL_SETTINGS_H

#include <cui/cui.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct serial_panel serial_panel;

serial_panel *serial_panel_create(void);
void serial_panel_destroy(serial_panel *p);
/* 每帧调用（关闭后也要调：抽屉有退场动画）。 */
void serial_panel_draw(cui_ctx *ui, serial_panel *p, bool *open);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_SERIAL_SETTINGS_H */
