-- ==LuaPlugin==
-- @name MCU协议解析
-- @version 1.0
-- @author Hupo
-- @description 从选中文本中提取十六进制数据并按 GAgent MCU 协议解析命令字与数据字段
-- @namespace gagent.mcu.plugin
-- @type annotate
-- @menu:annotate "GAgent解析/MCU协议解析":"annotate_mcu"
-- ==/LuaPlugin==
-- ============================================================================
--  gatmcu.lua —— GAgent MCU 协议解析（从 NoteSerial gagent/gatmcu.py 移植）
-- ----------------------------------------------------------------------------
--  标注插件：选中日志/串口里的 MCU 串口协议十六进制数据（可带任意日志前缀、
--  空格、换行、逗号、0x 前缀）→ 右键"标注"→「GAgent解析 → MCU协议解析」。
--
--  协议帧
--        FF FF             帧头
--        <载荷>            载荷里若出现 "FF 55" 会去掉其中的 0x55（转义还原），
--                          载荷最后 1 字节是前面所有字节之和的低 8 位校验和
--        载荷布局： [2 字节 rlen 大端] [1 字节 cmd] [1 字节 sn]
--                  [2 字节 flag 大端] [数据字段…] [1 字节校验和]
--
--  解析流程
--    1) 用 hexbase.decode 从任意选中文本里剔除时间戳/日志前缀和非 Hex 文字，
--       只取合法 Hex 字节，并保留合法 Hex 在原选区里的区间（波浪线只标 Hex 部分）；
--    2) GatMCU.parse 校验帧头、长度、去掉 FF 55 中的 55、校验和，取出
--       rlen / cmd / sn / flag / data；
--    3) 在 GatMCU_CMDS 命令表里按 cmd 顺序找第一条匹配的命令（与 Python 一致），
--       先输出：
--           MCU协议数据: len=.., cmd=0x.., sn=0x.., flag=0x...., payload=...
--       再输出 "<命令名>(0x..) <方向>"，随后按字段顺序逐项解析：
--           STR  字符串（dlen=0 时以 \0 结束；extend 时前 dlen 字节是长度）
--           HEX  小写十六进制
--           INT  无符号大端整数（有 enum 时输出 "[值]说明"）
--    4) 返回 文本, 区间数组。
--
--  模块用法
--        local mcu = require("gagent.gatmcu")
--        print(mcu.parse_mcu("FFFF..."))
--        local ok, err = pcall(mcu.parse, raw_bytes)   -- GatMCU 实例
-- ============================================================================

local base = require("gagent.gatbase")
local GType, GDir, GData, GCmd = base.GType, base.GDir, base.GData, base.GCmd

local GatMCU = {}
GatMCU.__index = GatMCU
GatMCU.HEAD = 0xFFFF

-- GAgent MCU 协议命令字表（与 gagent/gatmcu.py 的 GatMCU_CMDS 一一对应）
local GatMCU_CMDS = {
    GCmd("获取设备信息", 0x0001, GDir.MOD2MCU),
    GCmd("获取设备信息<ACK>", 0x0002, GDir.MCU2MOD, {
        GData("通用串口协议版本号", 8, GType.STR),
        GData("业务协议版本号", 8, GType.STR),
        GData("硬件版本号", 8, GType.STR),
        GData("软件版本号", 8, GType.STR),
        GData("产品标识码", 32, GType.STR),
        GData("可绑定状态失效时间", 2, GType.INT),
        GData("设备属性", 8, GType.HEX),
        GData("产品秘钥", 32, GType.STR),
        GData("环境参数", 2, GType.STR, true),
    }),
    GCmd("模组向MCU发送业务指令", 0x0003, GDir.MOD2MCU, {
        GData("业务指令", 0, GType.HEX),
    }),
    GCmd("模组向MCU发送业务指令<ACK>", 0x0004, GDir.MCU2MOD, {
        GData("业务指令", 0, GType.HEX),
    }),
    GCmd("MCU向模组上报业务指令", 0x0005, GDir.MCU2MOD, {
        GData("业务指令", 0, GType.HEX),
    }),
    GCmd("MCU向模组上报业务指令<ACK>", 0x0006, GDir.MOD2MCU, {
        GData("result", 1, GType.INT, false, -1, { [0] = "成功", [1] = "失败" }),
    }),
    GCmd("通知模组进入配置模式", 0x0009, GDir.MCU2MOD, {
        GData("配置方式", 1, GType.INT, false, -1, { [1] = "SoftAP方式", [2] = "AirLink方式", [3] = "GPRS类型设备设置APN", [4] = "接写入配置信息模式" }),
        GData("apn", 1, GType.STR, true),
        GData("ssid", 1, GType.STR, true),
        GData("password", 1, GType.STR, true),
        GData("bssid", 1, GType.STR, true),
        GData("tz", 4, GType.STR, true),
        GData("serverName", 1, GType.STR, true),
    }),
    GCmd("通知模组进入配置模式<ACK>", 0x000a, GDir.MOD2MCU),
    GCmd("重置模组", 0x000b, GDir.MCU2MOD),
    GCmd("重置模组<ACK>", 0x000c, GDir.MOD2MCU),
    GCmd("心跳", 0x0007, GDir.MOD2MCU),
    GCmd("心跳<ACK>", 0x0008, GDir.MCU2MOD),
    GCmd("推送模组工作状态", 0x000d, GDir.MOD2MCU, {
        GData("模组工作状态", 2, GType.HEX),
    }),
    GCmd("推送模组工作状态<ACK>", 0x000e, GDir.MCU2MOD),
    GCmd("非法数据包通知", 0x0011, GDir.MOD2MCU, {
        GData("错误码", 1, GType.INT, false, -1, { [1] = "校验和错误", [2] = "命令不可识别", [3] = "其它错误", [4] = "文件类型不匹配" }),
    }),
    GCmd("非法数据包通知", 0x0012, GDir.MCU2MOD, {
        GData("错误码", 1, GType.INT, false, -1, { [1] = "校验和错误", [2] = "命令不可识别", [3] = "其它错误", [4] = "文件类型不匹配" }),
    }),
    GCmd("MCU通知模组进入可绑定模式", 0x0015, GDir.MCU2MOD),
    GCmd("MCU通知模组进入可绑定模式<ACK>", 0x0016, GDir.MOD2MCU),
    GCmd("MCU重启通讯模组", 0x0029, GDir.MCU2MOD),
    GCmd("MCU重启通讯模组<ACL>", 0x002a, GDir.MOD2MCU),
    GCmd("重启MCU", 0x000f, GDir.MOD2MCU),
    GCmd("重启MCU<ACK>", 0x0010, GDir.MCU2MOD),
    GCmd("MCU请求模组进入产测模式", 0x0013, GDir.MCU2MOD),
    GCmd("MCU请求模组进入产测模式<ACK>", 0x0014, GDir.MOD2MCU),
    GCmd("MCU请求获取网络时间", 0x0017, GDir.MCU2MOD),
    GCmd("MCU请求获取网络时间<ACK>", 0x0018, GDir.MOD2MCU, {
        GData("年", 2, GType.INT),
        GData("月", 1, GType.INT),
        GData("日", 1, GType.INT),
        GData("时", 1, GType.INT),
        GData("分", 1, GType.INT),
        GData("秒", 1, GType.INT),
        GData("NTP", 4, GType.INT),
    }),
    GCmd("大数据下发: 数据发起者请求向数据接收者发送大数据", 0x0019, GDir.BOTHWAY, {
        GData("数据大小", 4, GType.INT),
        GData("数据校验码", 2, GType.STR, true),
    }),
    GCmd("大数据下发: 数据发起者请求向数据接收者发送大数据<ACK>", 0x001a, GDir.BOTHWAY),
    GCmd("大数据下发: 数据接收者告知数据发起者可以开始发送数据", 0x001b, GDir.BOTHWAY, {
        GData("数据校验码", 2, GType.HEX, true),
        GData("分片大小", 2, GType.INT),
    }),
    GCmd("大数据下发: 数据接收者告知数据发起者可以开始发送数据<ACK>", 0x001c, GDir.BOTHWAY),
    GCmd("大数据下发: 数据发送者向数据接收者下发数据分片", 0x001d, GDir.BOTHWAY, {
        GData("分片序号", 2, GType.INT),
        GData("总分片数", 2, GType.INT),
        GData("分片数据内容", 0, GType.HEX),
    }),
    GCmd("大数据下发: 数据发送者向数据接收者下发数据分片<ACK>", 0x001e, GDir.BOTHWAY),
    GCmd("大数据下发: 数据发起者向数据接收者通知取消数据下发", 0x001f, GDir.BOTHWAY),
    GCmd("大数据下发: 数据发起者向数据接收者通知取消数据下发<ACK>", 0x0020, GDir.BOTHWAY),
    GCmd("大数据下发: 数据接收者向数据发起者通知取消数据下发", 0x0027, GDir.BOTHWAY),
    GCmd("大数据下发: 数据接收者向数据发起者通知取消数据下发<ACK>", 0x0028, GDir.BOTHWAY),
    GCmd("MCU获取通讯模组的信息", 0x0021, GDir.MCU2MOD, {
        GData("Type", 1, GType.INT, false, -1, { [0] = "返回基本信息" }),
    }),
    GCmd("MCU获取通讯模组的信息<ACK>", 0x0022, GDir.MOD2MCU, {
        GData("ModuleType", 1, GType.INT, false, -1, { [1] = "WiFi模组", [2] = "2G模组", [3] = "NB模组", [4] = "3G模组", [5] = "4G模组" }),
        GData("通用串口协议版本号", 8, GType.STR),
        GData("硬件版本号", 8, GType.STR),
        GData("软件版本号", 8, GType.STR),
        GData("MAC/IMEI", 16, GType.STR),
        GData("IP/IMSI", 16, GType.STR),
        GData("设备属性", 0, GType.HEX),
    }),
    GCmd("MCU请求通讯模组进行事务处理", 0x0023, GDir.MCU2MOD, {
        GData("事务数据", 0, GType.HEX),
    }),
    GCmd("MCU请求通讯模组进行事务处理<ACK>", 0x0024, GDir.MOD2MCU, {
        GData("事务数据", 0, GType.HEX),
    }),
    GCmd("MCU请求通讯模组进行事务处理结果通知", 0x0025, GDir.MOD2MCU, {
        GData("事务数据", 0, GType.HEX),
    }),
    GCmd("MCU请求通讯模组进行事务处理结果通知<ACK>", 0x0026, GDir.MCU2MOD, {
        GData("事务数据", 0, GType.HEX),
    }),
    GCmd("模拟设备请求连接云端", 0x002d, GDir.MCU2MOD, {
        GData("mac", 1, GType.STR, true),
        GData("pk", 1, GType.STR, true),
        GData("pks", 1, GType.STR, true),
        GData("did", 1, GType.STR, true),
        GData("passcode", 1, GType.STR, true),
        GData("arg", 1, GType.STR, true),
    }),
    GCmd("模拟设备请求连接云端<ACK>", 0x002e, GDir.MOD2MCU),
    GCmd("模拟设备请求连接云端结果", 0x002f, GDir.MOD2MCU, {
        GData("result", 1, GType.INT, false, -1, { [0] = "连接成功" }),
        GData("did", 1, GType.STR, true),
        GData("passcode", 1, GType.STR, true),
        GData("arg", 1, GType.STR, true),
    }),
    GCmd("模拟设备请求连接云端结果<ACK>", 0x002f, GDir.MCU2MOD),
    GCmd("模拟设备上传数据到客户端", 0x0031, GDir.MCU2MOD, {
        GData("did", 1, GType.STR, true),
        GData("src", 2, GType.HEX, true),
        GData("arg", 1, GType.STR, true),
    }),
    GCmd("模拟设备上传数据到客户端<ACK>", 0x0032, GDir.MOD2MCU),
    GCmd("模拟设备上传数据到客户端结果", 0x0033, GDir.MOD2MCU, {
        GData("result", 1, GType.INT, false, -1, { [0] = "数据发送" }),
        GData("arg", 1, GType.STR, true),
        GData("did", 1, GType.STR, true),
    }),
    GCmd("模拟设备上传数据到客户端结果<ACK>", 0x0034, GDir.MCU2MOD),
    GCmd("模拟设备请求断开和云端的连接", 0x0035, GDir.MCU2MOD, {
        GData("arg", 1, GType.STR, true),
        GData("did", 1, GType.STR, true),
    }),
    GCmd("模拟设备请求断开和云端的连接<ACK>", 0x0036, GDir.MOD2MCU),
    GCmd("模拟设备请求断开和云端的连接结果", 0x0037, GDir.MOD2MCU, {
        GData("result", 1, GType.INT, false, -1, { [0] = "断开成功" }),
        GData("arg", 1, GType.STR, true),
        GData("did", 1, GType.STR, true),
    }),
    GCmd("模拟设备请求断开和云端的连接结果<ACK>", 0x0038, GDir.MCU2MOD),
    GCmd("模拟设备请求解重置", 0x0039, GDir.MCU2MOD, {
        GData("mac", 1, GType.STR, true),
        GData("pk", 1, GType.STR, true),
        GData("pks", 1, GType.STR, true),
        GData("did", 1, GType.STR, true),
        GData("passcode", 1, GType.STR, true),
        GData("arg", 1, GType.STR, true),
    }),
    GCmd("模拟设备请求解重置<ACK>", 0x003a, GDir.MOD2MCU),
    GCmd("模拟设备请求重置结果", 0x003b, GDir.MOD2MCU, {
        GData("result", 1, GType.INT, false, -1, { [0] = "解除绑定关系成功" }),
        GData("mac", 1, GType.STR, true),
        GData("arg", 1, GType.STR, true),
    }),
    GCmd("模拟设备请求重置结果<ACK>", 0x003c, GDir.MCU2MOD),
    GCmd("MCU向模组发送启动设备扫描", 0x003d, GDir.MCU2MOD, {
        GData("子设备扫描时间(单位:s)", 2, GType.INT),
    }),
    GCmd("MCU向模组发送启动设备扫描<ACK>", 0x003e, GDir.MOD2MCU),
    GCmd("模组向MCU发送设备扫描结果信息", 0x003f, GDir.MOD2MCU, {
        GData("did", 1, GType.STR, true),
        GData("mac", 1, GType.STR, true),
        GData("固件版本号", 1, GType.STR, true),
        GData("产品标识", 1, GType.STR, true),
        GData("设备属性", 8, GType.HEX),
        GData("API服务器域名", 0, GType.STR),
        GData("通讯协议版本号", 0, GType.STR),
    }),
    GCmd("模组向MCU发送设备扫描结果信息<ACK>", 0x0040, GDir.MCU2MOD),
    GCmd("模组向MCU发送子设备状态", 0x0041, GDir.MOD2MCU, {
        GData("mac", 1, GType.STR, true),
        GData("p0", 2, GType.HEX, true),
    }),
    GCmd("模组向MCU发送子设备状态<ACK>", 0x0042, GDir.MCU2MOD),
    GCmd("MCU请求模组广播子设备数据", 0x0043, GDir.MCU2MOD, {
        GData("mac", 1, GType.STR, true),
        GData("p0", 2, GType.HEX, true),
    }),
    GCmd("MCU请求模组广播子设备数据<ACK>", 0x0044, GDir.MOD2MCU),
    GCmd("GPS发起者请求获取或上报GPS数据", 0x004b, GDir.BOTHWAY, {
        GData("gps", 2, GType.HEX, true),
    }),
    GCmd("GPS接收者响应GPS数据请求", 0x004c, GDir.BOTHWAY, {
        GData("gps", 2, GType.HEX, true),
    }),
    GCmd("MCU请求模组执行AT指令", 0x004f, GDir.MCU2MOD, {
        GData("AT", 2, GType.STR, true),
    }),
    GCmd("MCU请求模组执行AT指令<ACK>", 0x0050, GDir.MOD2MCU, {
        GData("result", 1, GType.INT, false, -1, { [0] = "不支持AT指令,MCU不需要等待结果", [1] = "支持AT指令,MCU需要等待结果" }),
    }),
    GCmd("模组通知MCU AT指令执行结果", 0x0051, GDir.MOD2MCU, {
        GData("AT_Res", 2, GType.STR, true),
    }),
    GCmd("模组通知MCU AT指令执行结果<ACK>", 0x0052, GDir.MCU2MOD),
    GCmd("子设备请求注册与OTA检查", 0x0053, GDir.MCU2MOD, {
        GData("pk", 1, GType.STR, true),
        GData("pks", 1, GType.STR, true),
        GData("devExtra", 8, GType.HEX),
        GData("arg", 1, GType.STR, true),
        GData("is_reset", 1, GType.INT, false, -1, { [0] = "批量注册", [1] = "批量注销" }),
        GData("devNum", 1, GType.INT),
        GData("mac", 1, GType.STR, true),
        GData("meshId", 1, GType.STR, true),
        GData("ModuleHardVer", 8, GType.STR),
        GData("ModuleSoftVer", 8, GType.STR),
        GData("McuHardVer", 8, GType.STR),
        GData("McuSoftVer", 8, GType.STR),
    }),
    GCmd("子设备请求注册与OTA检查<ACK>", 0x0054, GDir.MOD2MCU),
    GCmd("子设备注册结果通知", 0x0055, GDir.MOD2MCU, {
        GData("arg", 1, GType.STR, true),
        GData("devNum", 1, GType.INT),
        GData("result", 1, GType.INT, false, -1, { [0] = "注册成功", [1] = "注册失败" }),
        GData("mac", 1, GType.STR, true),
    }),
    GCmd("子设备注册结果通知<ACK>", 0x0056, GDir.MCU2MOD),
    GCmd("子设备请求模组做版本号上传与检查固件更新", 0x0080, GDir.MCU2MOD, {
        GData("devNum", 1, GType.INT),
        GData("did", 1, GType.STR, true),
        GData("ModuleHardVer", 8, GType.STR),
        GData("ModuleSoftVer", 8, GType.STR),
        GData("McuHardVer", 8, GType.STR),
        GData("McuSoftVer", 8, GType.STR),
    }),
    GCmd("子设备请求模组做版本号上传与检查固件更新<ACK>", 0x0081, GDir.MOD2MCU),
    GCmd("模组告知MCU子设备需要更新固件", 0x0082, GDir.MOD2MCU, {
        GData("OTADevsType", 1, GType.INT, false, -1, { [1] = "did", [2] = "mac" }),
        GData("OTADevs", 2, GType.STR, true),
        GData("OTAType", 1, GType.INT, false, -1, { [0] = "模组", [1] = "MCU" }),
        GData("OldSoftVer", 8, GType.STR),
        GData("NewSoftVer", 8, GType.STR),
        GData("FileSize", 4, GType.INT),
        GData("CheckCode", 1, GType.STR, true),
    }),
    GCmd("模组告知MCU子设备需要更新固件<ACK>", 0x0083, GDir.MCU2MOD, {
        GData("结果", 1, GType.INT, false, -1, { [0] = "接受本次推送", [2] = "取消本次推送" }),
    }),
    GCmd("模组推送网络时间", 0x0057, GDir.MOD2MCU, {
        GData("年", 2, GType.INT),
        GData("月", 1, GType.INT),
        GData("日", 1, GType.INT),
        GData("时", 1, GType.INT),
        GData("分", 1, GType.INT),
        GData("秒", 1, GType.INT),
        GData("NTP", 4, GType.INT),
    }),
    GCmd("模组推送网络时间<ACK>", 0x0058, GDir.MCU2MOD),
    GCmd("模组设置MCU上报日志级别", 0x0059, GDir.MOD2MCU, {
        GData("biz_log", 1, GType.INT, false, -1, { [0] = "不需要上报" }),
        GData("debug_log", 1, GType.INT, false, -1, { [0] = "不需要上报" }),
    }),
    GCmd("模组设置MCU上报日志级别<ACK>", 0x005a, GDir.MCU2MOD),
    GCmd("MCU请求上报日志", 0x005b, GDir.MCU2MOD, {
        GData("logLen", 2, GType.INT),
        GData("logTS", 4, GType.INT),
        GData("logPayload", 0, GType.STR),
    }),
    GCmd("MCU请求上报日志<ACK>", 0x005c, GDir.MOD2MCU, {
        GData("Result", 1, GType.INT, false, -1, { [0] = "成功" }),
    }),
    GCmd("MCU配置模组BLE使能", 0x005e, GDir.MCU2MOD, {
        GData("配置方式", 1, GType.INT, false, -1, { [0] = "关闭BLE", [1] = "开启BLE" }),
    }),
    GCmd("MCU配置模组BLE使能<ACK>", 0x005f, GDir.MOD2MCU, {
        GData("配置结果", 1, GType.INT, false, -1, { [0] = "成功", [1] = "失败" }),
    }),
    GCmd("MCU配置模组低功耗模式使能", 0x0060, GDir.MCU2MOD, {
        GData("配置方式", 1, GType.INT, false, -1, { [0] = "关闭低功耗模式", [1] = "开启低功耗模式" }),
    }),
    GCmd("MCU配置模组低功耗模式使能<ACK>", 0x0061, GDir.MOD2MCU, {
        GData("配置结果", 1, GType.INT, false, -1, { [0] = "成功", [1] = "失败" }),
    }),
    GCmd("模组通知MCU低功耗模式状态", 0x0062, GDir.MOD2MCU, {
        GData("配置方式", 1, GType.INT, false, -1, { [0] = "关闭低功耗模式", [1] = "开启低功耗模式" }),
    }),
    GCmd("模组通知MCU低功耗模式状态<ACK>", 0x0063, GDir.MCU2MOD),
    GCmd("MCU配置模组Beacon扫描使能", 0x0064, GDir.MCU2MOD, {
        GData("配置方式", 1, GType.INT, false, -1, { [0] = "关闭Beacon扫描", [1] = "开启Beacon扫描" }),
        GData("地址类型", 1, GType.INT, false, -1, { [0] = "BLE_ADDR_TYPE_PUBLIC", [1] = "BLE_ADDR_TYPE_RANDOM", [2] = "BLE_ADDR_TYPE_RPA_PUBLIC", [3] = "BLE_ADDR_TYPE_RPA_RANDOM" }),
        GData("设备地址", 6, GType.HEX),
        GData("过滤数据", 1, GType.HEX, true),
    }),
    GCmd("MCU配置模组Beacon扫描使能<ACK>", 0x0065, GDir.MOD2MCU),
    GCmd("模组通知MCU扫描到的Beacon数据包", 0x0066, GDir.MOD2MCU, {
        GData("地址类型", 1, GType.INT, false, -1, { [0] = "BLE_ADDR_TYPE_PUBLIC", [1] = "BLE_ADDR_TYPE_RANDOM", [2] = "BLE_ADDR_TYPE_RPA_PUBLIC", [3] = "BLE_ADDR_TYPE_RPA_RANDOM" }),
        GData("设备地址", 6, GType.HEX),
        GData("广播数据", 1, GType.HEX, true),
    }),
    GCmd("模组通知MCU扫描到的Beacon数据包<ACK>", 0x0067, GDir.MCU2MOD),
    GCmd("模组向预授权工具请求授权", 0x0045, GDir.MOD2MCU, {
        GData("is_authorized", 1, GType.INT, false, -1, { [0] = "没有被授权过", [1] = "模组已经被授权过" }),
        GData("mac", 1, GType.STR, true),
        GData("硬件版本号", 8, GType.STR),
        GData("软件版本号", 8, GType.STR),
        GData("pk", 1, GType.STR, true),
    }),
    GCmd("模组向预授权工具请求授权<ACK>", 0x0046, GDir.MCU2MOD, {
        GData("resutl", 1, GType.INT, false, -1, { [0] = "模组不需要授权", [1] = "模组需要授权" }),
    }),
    GCmd("预授权工具向模组发送授权秘钥信息", 0x0047, GDir.MCU2MOD, {
        GData("force_write", 1, GType.INT, false, -1, { [0] = "非强制写入", [1] = "强制写入" }),
        GData("mac", 1, GType.STR, true),
        GData("authkey", 1, GType.STR, true),
    }),
    GCmd("预授权工具向模组发送授权秘钥信息<ACK>", 0x0048, GDir.MOD2MCU, {
        GData("result", 1, GType.INT, false, -1, { [0] = "秘钥写入成功", [1] = "模组已经存在秘钥，不接受新的 authKey", [2] = "Flash 错误", [3] = "mac 不匹配", [4] = "authKey 长度非法" }),
    }),
    GCmd("抽检工具向模组请求抽检参数", 0x004d, GDir.MCU2MOD),
    GCmd("抽检工具向模组请求抽检参数<ACK>", 0x004e, GDir.MOD2MCU, {
        GData("Data", 2, GType.STR, true),
    }),
    GCmd("MCU向通讯模组请求修改BLE mac地址", 0x00a0, GDir.MCU2MOD, {
        GData("MAC", 1, GType.HEX, true),
    }),
    GCmd("MCU向通讯模组请求修改BLE mac地址<ACK>", 0x00a1, GDir.MOD2MCU, {
        GData("处理结果", 1, GType.INT, false, -1, { [0] = "成功", [1] = "MAC 长度错误", [2] = "NVS 写入失败" }),
        GData("当前 MAC", 0, GType.HEX),
    }),
}
GatMCU.CMDS = GatMCU_CMDS

-- 解析一整帧 MCU 协议数据（字节串）→ GatMCU 实例；协议错误抛 error(msg, 0)。
function GatMCU.parse(data)
    if type(data) ~= "string" then error("GatMCU协议数据不是字符串", 0) end
    local b1, b2 = data:byte(1), data:byte(2)
    if not b1 or not b2 or b1 * 256 + b2 ~= GatMCU.HEAD then
        error("GatMCU协议头错误", 0)
    end
    if #data < 7 then error("GatMCU协议数据长度错误", 0) end

    -- 去掉 0xFF 后面的 0x55（Python: if i > 2 and data[i] == 0x55 and data[i-1] == 0xFF）
    local buf = {}
    for i = 3, #data do
        local cur, prev = data:byte(i), data:byte(i - 1)
        if not (i > 3 and cur == 0x55 and prev == 0xFF) then
            buf[#buf + 1] = string.char(cur)
        end
    end
    local payload = table.concat(buf)

    if #payload < 7 then error("GatMCU协议数据长度错误", 0) end
    local sum = 0
    for i = 1, #payload - 1 do
        sum = (sum + payload:byte(i)) % 256
    end
    local check = payload:byte(#payload)
    if check ~= sum then
        error(string.format("GatMCU协议校验和错误，期望0x%02x，实际0x%02x", sum, check), 0)
    end

    local rlen = payload:byte(1) * 256 + payload:byte(2)
    local cmd = payload:byte(3)
    local sn = payload:byte(4)
    local flag = payload:byte(5) * 256 + payload:byte(6)
    local body = payload:sub(7, #payload - 1)
    return setmetatable({
        rlen = rlen,
        cmd = cmd,
        sn = sn,
        flag = flag,
        data = body,
    }, GatMCU)
end

-- 把解析出的 GatMCU 实例格式化成多行文本（对应 Python parse_mcu 的输出）。
local function format_mcu(mcu)
    local out = {}
    out[#out + 1] = string.format(
        "MCU协议数据: len=%d, cmd=0x%02x, sn=0x%02x, flag=0x%04x, payload=%s\n",
        mcu.rlen, mcu.cmd, mcu.sn, mcu.flag, base.to_hex(mcu.data))
    for i = 1, #GatMCU_CMDS do
        local cmd = GatMCU_CMDS[i]
        if cmd.cmd == mcu.cmd then
            cmd:parse(out, mcu.data, mcu.flag)
            break
        end
    end
    local text = table.concat(out)
    return (text:match("^%s*(.-)%s*$"))
end

-- 兼容 Python 的 parse_mcu(hex)：hex 为十六进制文本，返回解析文本（出错返回原因文本）。
function GatMCU.parse_mcu(hex)
    local data, herr = base.from_hex(hex)
    if not data then return herr end
    local ok, res = pcall(function()
        return format_mcu(GatMCU.parse(data))
    end)
    if not ok then return tostring(res) end
    return res
end

local function load_hexbase()
    local ok, hb = pcall(require, "hexbase")
    if ok and type(hb) == "table" and type(hb.decode) == "function" then
        return hb, nil
    end
    return nil, tostring(hb)
end

-- 标注插件入口：菜单「GAgent解析/MCU协议解析」。
-- input 是选中的文本，返回 解析文本, 区间数组；失败返回 nil, 原因。
function GatMCU.annotate_mcu(input, params)
    local text = tostring(input or "")
    if text:gsub("%s+", "") == "" then return nil, "选中的文本是空的" end
    local hb, herr = load_hexbase()
    if not hb then return nil, "无法加载 hexbase 模块：" .. tostring(herr) end
    local raw, ranges, derr = hb.decode(text)
    if not raw then
        return nil, tostring(derr or "选中的文本里没有合法的十六进制数据")
    end
    local ok, res = pcall(function()
        return format_mcu(GatMCU.parse(raw))
    end)
    if not ok then return nil, tostring(res) end
    return res, ranges
end

return GatMCU
