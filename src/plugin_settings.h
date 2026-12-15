/* ============================================================================
 *  plugin_settings.h —— 插件持久参数（plugins.json）+ 设置抽屉
 * ----------------------------------------------------------------------------
 *  插件的 @param 分两类：
 *    · 普通参数     在"设置 → 插件参数…"抽屉里编辑，保存到
 *                   %LOCALAPPDATA%\\CIMTools\\plugins.json，调用插件时直接取用；
 *    · 临时参数     声明里带 temp 标记，不进设置抽屉（抽屉里只列出名字作提示），
 *                   由调用方（标注会话）在当前 Lua 虚拟机首次调用时弹框询问，
 *                   记在 VM 内部，随 VM 销毁（见 lua_plugin.h）。
 *
 *  plugins.json 结构（值按 @param 类型存成 JSON 的 string/integer/real/bool）：
 *      {
 *        "version": 1,
 *        "plugins": {
 *          "<@namespace，缺省用相对路径>": { "<参数名>": <值> }
 *        }
 *      }
 *  读不到、字段类型不对、超出 @param 范围的值一律按"没设置"处理（调用时用默认值）。
 * ==========================================================================*/
#ifndef CIMTOOLS_PLUGIN_SETTINGS_H
#define CIMTOOLS_PLUGIN_SETTINGS_H

#include <cui/cui.h>

#include "lua_plugin.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 持久参数存储（进程启动时 load 一次；setter 立刻落盘） ---- */
void plugin_settings_load(void);
void plugin_settings_shutdown(void);
/* plugins.json 的 UTF-8 路径（诊断用；取不到配置目录时为空串）。 */
const char *plugin_settings_path(void);
/* 取某插件某参数当前生效的存储值（已按类型/约束规范化）；没存过或非法返回 false。
 * 临时参数永远返回 false（它们不在 plugins.json 里）。 */
bool plugin_settings_get(const lua_plugin *pl, const char *param, char *out, size_t cap);
/* 只改内存里那份（不写盘）；非法值/临时参数返回 false。 */
bool plugin_settings_put(const lua_plugin *pl, const char *param, const char *value);
/* 把内存里的整份插件参数原子写回 plugins.json。失败原因见 plugin_settings_error()。 */
bool plugin_settings_save(void);
/* put + save 一步完成。 */
bool plugin_settings_set(const lua_plugin *pl, const char *param, const char *value);
const char *plugin_settings_error(void);

/* ---- 设置抽屉（导航栏"设置"菜单 → 插件参数…） ---- */
typedef struct plugin_panel plugin_panel;

plugin_panel *plugin_panel_create(void);
void plugin_panel_destroy(plugin_panel *panel);
/* 每帧调用（关闭后也要调：抽屉有退场动画，关闭时还要把未落盘的草稿补写一次）。
 * `open` 由宿主持有，置 true 打开。返回本帧是否有改动（目前宿主不需要据此做事）。 */
bool plugin_panel_draw(cui_ctx *ui, plugin_panel *panel, bool *open);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_PLUGIN_SETTINGS_H */
