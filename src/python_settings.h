/* ============================================================================
 *  python_settings.h —— 「Python 运行环境」设置抽屉
 * ----------------------------------------------------------------------------
 *  设置菜单 →「Python 运行环境…」打开右侧抽屉（cui_sheet）：
 *    · 选择 Python DLL（自动扫描到的候选 + 浏览 DLL 文件）；
 *    · 展示按版本创建的虚拟环境状态（创建中 / 就绪 / 失败原因）；
 *    · 列出该虚拟环境中已安装的第三方库及版本（支持手动刷新）。
 *  选中 DLL 后立即写入 config.json（python.dll），并触发 src/python_env.c 的
 *  后台任务创建 %LOCALAPPDATA%\CIMTools\script\.venv\<版本>\ 与读取库列表。
 * ==========================================================================*/
#ifndef CIMTOOLS_PYTHON_SETTINGS_H
#define CIMTOOLS_PYTHON_SETTINGS_H

#include <cui/cui.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct python_panel python_panel;

python_panel *python_panel_create(void);
void python_panel_destroy(python_panel *p);
/* 每帧调用（关闭后也要调：抽屉有退场动画）。 */
void python_panel_draw(cui_ctx *ui, python_panel *p, bool *open);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_PYTHON_SETTINGS_H */
