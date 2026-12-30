/* ============================================================================
 *  src/version.h —— 程序版本号的唯一来源
 * ----------------------------------------------------------------------------
 *  发版只改下面三个数字。消费方：
 *    · assets/app.rc 的 VS_VERSION_INFO（资源管理器右键属性 / VersionInfo API）
 *    · src/main.c 的 --version 输出与设置「关于」页
 *    · src/updater.c 与 GitHub Releases 的 tag（vX.Y.Z）比较
 *    · tools/release.ps1 读它决定 tag 与资产文件名
 *  CIM_VER_STR 由三个数字拼出（"1.0.0"），不要再手写第二份字符串。
 * ==========================================================================*/
#ifndef CIMTOOLS_VERSION_H
#define CIMTOOLS_VERSION_H

#define CIM_VER_MAJOR 1
#define CIM_VER_MINOR 1
#define CIM_VER_PATCH 0

#define CIM_VER_JOIN3_(a, b, c) #a "." #b "." #c
#define CIM_VER_JOIN3(a, b, c)  CIM_VER_JOIN3_(a, b, c)
#define CIM_VER_STR CIM_VER_JOIN3(CIM_VER_MAJOR, CIM_VER_MINOR, CIM_VER_PATCH)

#endif /* CIMTOOLS_VERSION_H */
