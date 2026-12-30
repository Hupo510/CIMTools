/* ============================================================================
 *  toolview.h —— 开发小工具页面（导航「开发小工具」/ 短名「工具」）
 * ----------------------------------------------------------------------------
 *  外壳用 cui_doc_tabs：固定首页卡片网格列出 10 个小工具（tktools 项目的 C 语言
 *  与 CUI 移植版 + HEX/ASCII 转换工具 + Base64 编解码工具 + AES 加解密工具），点击卡片
 *  打开对应工具页签；同一工具只保留一个页签。
 *
 *  工具列表：
 *    · ASCII表        —— ASCII 0..255 编码对照表（可筛选）
 *    · 标准电容表     —— 标准电容值与常见耐压表
 *    · CRC计算器      —— 15 种常用 CRC 模型 + 自定义模型，ASCII/HEX/文件输入
 *    · 标准电阻表     —— E6/E12/E24/E48/E96/E192 标准阻值系列
 *    · 时间戳转换     —— Unix 时间戳（秒/毫秒）⇄ 日期时间、多时区选择、当前时间显示
 *    · 分压器计算器   —— 电路图 PNG 上叠加输入框、电阻分压/带负载/功率、标准电阻匹配全部结果与误差
 *    · HEX/ASCII转换  —— HEX 与 ASCII 互转（自动识别/手动模式、大小写/空格/转义选项、粘贴复制）
 *    · Base64编解码   —— Base64 编码/解码（输入自动/ASCII/Hex/Base64；输出自动/ASCII/Hex/Base64，Hex 用 cui_hex_view）
 *    · AES加解密      —— mbedtls AES-128/192/256 CBC/ECB/CTR/CFB/OFB（PKCS7；密钥/IV HEX；输入输出格式同 Base64 工具）
 *    · github加速器   —— DoH 优选 GitHub IP + TCP 延迟测速 + 伪造 SNI 路由（升级下载复用）
 *
 *  工具图标 PNG 由 tktools 脚本中的 ICON（b85 编码的 PNG）还原，放在
 *  assets/images/ 并由 assets/app.rc 以 RCDATA 编进 exe，运行时用 Win32 的
 *  FindResourceW / LoadResource / LockResource 取出并解码为 CUI 纹理。
 * ==========================================================================*/
#ifndef CIMTOOLS_TOOLVIEW_H
#define CIMTOOLS_TOOLVIEW_H

#include <cui/cui.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tv_page tv_page;

/* 建页面并加载 6 个工具图标纹理。返回 NULL 表示内存不足。 */
tv_page *toolview_page_create(cui_ctx *ui);

/* 每帧推进（时间戳工具每秒刷新当前时间，必要时预约重绘）。与当前页是否可见无关。 */
void toolview_page_tick(cui_ctx *ui, tv_page *p);

/* 每帧绘制一次，宽高吃满页面区。 */
void toolview_page_draw(cui_ctx *ui, tv_page *p);
/* 只画文档标签条（供主标题栏嵌入调用）。 */
void toolview_page_draw_tabs(cui_ctx *ui, tv_page *p);

/* 主题切换（页面内均为 CUI 原生控件）。 */
void toolview_page_set_light(tv_page *p, bool light);

/* 释放图标纹理、CRC 文件缓冲并释放页面。必须在 cui_app_destroy 之前调用。 */
void toolview_page_destroy(tv_page *p);

#ifdef __cplusplus
}
#endif

#endif /* CIMTOOLS_TOOLVIEW_H */
