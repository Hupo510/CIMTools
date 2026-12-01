/* ============================================================================
 *  appconfig.h —— 程序配置的唯一存放处
 * ----------------------------------------------------------------------------
 *  配置落在 `%LOCALAPPDATA%\<CIMTOOLS_APP_NAME>\config.json`（见下），格式是
 *  JSON，读写用仓库内 vendored 的 Jansson。这个模块是"配置"这件事的唯一入口：
 *  界面代码不碰文件、不拼 JSON，只调用这里的 getter / setter。
 *
 *  存了什么（与界面的对应关系）
 * ----------------------------------------------------------------------------
 *      主题 / 强调色     cui_app_desc.theme、cui_app_desc.accent
 *      词法规则表        logview 与每个串口面板的高亮规则（全程序共用一套）
 *      查找历史          Ctrl+F 下拉里的历史（全程序共用一套，最多 100 条）
 *      自定义波特率      用户在波特率下拉里输入并成功生效的速率
 *      最近串口设备      上次打开的那一路，下次启动默认选它
 *
 *  写盘策略
 * ----------------------------------------------------------------------------
 *  "改了就写"：setter 立刻把内存里的模型序列化到临时文件，成功后再原子替换
 *  正式文件（MoveFileExW + MOVEFILE_REPLACE_EXISTING）。写失败只记一次
 *  stderr，界面照常跑——配置丢了是小事，把程序卡死是大事。
 *
 *  唯一不能由 setter 直接触发的改动是查找历史：历史由组件在用户导航时维护，
 *  宿主拿不到那个瞬间。所以主循环每帧调一次 cim_config_tick()，它比较历史
 *  对象的 revision，变了就写盘（同一帧内完成，人眼看不出来）。
 * ==========================================================================*/
#ifndef CIMTOOLS_APPCONFIG_H
#define CIMTOOLS_APPCONFIG_H

#include <cui/cui.h>

#include <stdbool.h>
#include <stddef.h>

#include "cui_logview.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 应用名：决定配置目录 `%LOCALAPPDATA%\<名字>`。改名（比如做便携版换一套配置）
 * 只需要改这一个宏，路径、目录、文件名都跟着变。 */
#define CIMTOOLS_APP_NAME "CIMTools"

/* 自定义波特率最多记这么多档；自定义串口最多记这么多个。 */
#define CIM_CONFIG_BAUD_MAX 24
#define CIM_CONFIG_PORT_MAX 8
#define CIM_CONFIG_PORT_CAP 64
/* 词法规则条数上限（与组件允许的样式数同量级，多出来的会忽略） */
#define CIM_CONFIG_RULE_MAX 32
#define CIM_CONFIG_PATTERN_CAP 256

/* 读取配置。文件不存在、解析失败、字段类型不对都只是"用默认值"，绝不失败退出。
 * 返回 false 表示这次没有读到可用文件（用的全是默认值）。幂等。 */
bool cim_config_load(void);

/* 释放内部资源（查找历史对象）。进程退出前调用一次。 */
void cim_config_shutdown(void);

/* 实际使用的配置文件路径（UTF-8）。诊断用，界面不显示它。 */
const char *cim_config_path(void);

/* 立即写盘。正常不用调：setter 已经写过了；这是给"批改一堆再一起写"留的口子。 */
void cim_config_save(void);

/* 每帧调用一次：把组件侧的变化（查找历史）落到盘上。开销是两个整数比较。 */
void cim_config_tick(void);

/* ---- 主题与强调色 ---- */
bool cim_config_light(void);
void cim_config_set_light(bool light);
int cim_config_accent(void);              /* cui_accent */
void cim_config_set_accent(int accent);

/* ---- 词法分析规则（全局共用一套）----
 * 返回的表在进程生命周期内有效，`pattern` 指向模块内部存储；没有配置时是
 * 内置的 11 条默认规则。count 不为 NULL 时写入条数。 */
const cui_logview_rule *cim_config_rules(size_t *count);
/* 整体替换（深拷贝 pattern）。count 为 0 或规则非法时忽略并返回 false。 */
bool cim_config_set_rules(const cui_logview_rule *rules, size_t count);

/* ---- 查找历史（全局共用一套）----
 * 对象由本模块持有，交给各视图用 cui_logview_view_set_history 接上即可。 */
cui_logview_history *cim_config_history(void);

/* ---- 自定义波特率（最近添加的在前）---- */
int cim_config_baud_count(void);
int cim_config_baud_at(int index);        /* 越界返回 0 */
/* 记一条速率：已在表里就提前，表满挤掉最久不用的那条。返回是否真的变过。 */
bool cim_config_baud_add(int rate);

/* ---- 最近打开的串口设备（MRU，最多 CIM_CONFIG_PORT_MAX 个）---- */
int cim_config_port_count(void);
const char *cim_config_port_at(int index);   /* index 0 = 最近打开的 */
const char *cim_config_last_port(void);      /* 没有记录时返回空串 */
bool cim_config_port_add(const char *name);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_APPCONFIG_H */
