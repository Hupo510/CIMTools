/* ============================================================================
 *  src/lexer_settings.h —— 词法分析规则设置面板（设置菜单 → 词法分析规则…）
 * ----------------------------------------------------------------------------
 *  规则表是**全局**的：一份配置，日志查看器和串口调试器共用。面板只编辑草稿，
 *  写回配置后由宿主让两边各自重新编译。
 *
 *  用法：
 *      lexer_panel *panel = lexer_panel_create();
 *      ...
 *      bool rules_changed = lexer_panel_draw(ui, panel, &open);   // 每帧都调
 *      if (rules_changed) { 重载两个页面的规则 }
 *      ...
 *      lexer_panel_destroy(panel);
 *
 *  `open` 由宿主持有（置 true 打开抽屉，抽屉的关闭按钮/Esc 会写回 false）。
 *  draw 必须在关闭后也继续调用：抽屉有退场动画，而且"改完立刻关"要补一次落盘。
 * ==========================================================================*/
#ifndef CIM_LEXER_SETTINGS_H
#define CIM_LEXER_SETTINGS_H

#include <cui/cui.h>

typedef struct lexer_panel lexer_panel;

lexer_panel *lexer_panel_create(void);
void lexer_panel_destroy(lexer_panel *panel);

/* 画抽屉。返回 true 表示这一帧把新规则写回了全局配置，调用方应让两个页面
 * 重载规则（否则要等下一帧的配置变更检测，慢一帧）。 */
bool lexer_panel_draw(cui_ctx *ui, lexer_panel *panel, bool *open);

#endif /* CIM_LEXER_SETTINGS_H */
