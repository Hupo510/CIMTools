/** @file lua_pack.h
 *  @brief 内嵌的 script 资源包：api 接口说明 + examples 示例 + plugins 插件。
 *
 *  api/ 与 examples/ 是给用户看的（编辑器补全、照抄示例），plugins/ 是现成插件，
 *  都必须出现在 %LOCALAPPDATA%\CIMTools\script\ 下才会被脚本选择器扫到。安装目录
 *  可能不可写，所以资源以压缩包（assets/lua.pak）编进 exe 的资源段（RCDATA 类型，
 *  名字 LUA_PACK，见 assets/app.rc），启动时用 FindResource 取出来解到用户目录
 *  （见 lua/resource/）。
 *
 *  更新策略是"按文件比对"，不是每次启动全量覆盖：
 *    · 文件不存在          → 写入；
 *    · 内容与包里一致      → 不动（不刷修改时间）；
 *    · 内容是上次部署的旧版 → 覆盖成新版；
 *    · 内容被用户改过      → **保留用户的**，不再覆盖（记录在 .lua-pack.txt）。
 *  这条规则让"示例脚本"既能随程序升级，又不会把用户的改动吃掉。
 */
#ifndef LUA_PACK_H
#define LUA_PACK_H

#ifdef __cplusplus
extern "C" {
#endif

/* 把内嵌资源同步到 %LOCALAPPDATA%\CIMTools\script\。
 * 返回本次新增/更新的文件数；0 表示已经是最新的；<0 表示资源包损坏或取不到目录
 * （此时什么都不写，程序照常启动）。不抛错、不弹窗——启动路径上的失败只应降级。 */
int lua_pack_deploy(void);

#ifdef __cplusplus
}
#endif

#endif /* LUA_PACK_H */
