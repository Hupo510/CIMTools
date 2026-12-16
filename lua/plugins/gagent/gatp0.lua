-- ==LuaPlugin==
-- @name P0协议解析
-- @version 1.0
-- @author Hupo
-- @description 从选中文本中提取十六进制数据并按 GAgent P0 协议解析命令字与数据字段
-- @namespace gagent.p0.plugin
-- @type annotate
-- @menu:annotate "GAgent解析/P0协议解析":"annotate_p0"
-- ==/LuaPlugin==
-- ============================================================================
--  gatp0.lua —— GAgent P0 协议解析（从 NoteSerial gagent/gatp0.py 移植）
-- ----------------------------------------------------------------------------
--  标注插件：选中日志/串口里的 P0 十六进制数据（可带任意日志前缀、空格、换行、
--  逗号、0x 前缀）→ 右键"标注"→「GAgent解析 → P0协议解析」。
--
--  协议帧
--        [4 字节帧头 00 00 00 03]
--        [剩余长度：1~4 字节变长编码，每字节低 7 位，最高位为 1 表示还有后续]
--        [1 字节 flag] [2 字节 cmd] [数据字段…]
--
--  解析流程
--    1) 用 hexbase.decode 从任意选中文本里剔除时间戳/日志前缀和非 Hex 文字，
--       只取合法 Hex 字节，并保留合法 Hex 在原选区里的区间（波浪线只标 Hex 部分）；
--    2) GatP0.parse 校验帧头并取出 rlen / flag / cmd / data；
--    3) 在 GatP0_CMDS 命令表里按 cmd 顺序找第一条匹配的命令（与 Python 一致：
--       同一 cmd 出现多次时用排在前面的），先输出：
--           P0协议数据: len=.. flag=0x.. cmd=0x.... data=...
--       再输出 "<命令名>(0x....) <方向>"，随后按字段顺序逐项解析：
--           STR  字符串（dlen=0 时以 \0 结束；extend 时前 dlen 字节是长度）
--           HEX  小写十六进制
--           INT  无符号大端整数（有 enum 时输出 "[值]说明"）
--    4) 返回 文本, 区间数组。
--
--  模块用法
--        local p0 = require("gagent.gatp0")
--        print(p0.parse_p0("000000030e0000440000000000000000000100"))
--        local ok, err = pcall(p0.parse, raw_bytes)   -- GatP0 实例
-- ============================================================================

local base = require("gagent.gatbase")
local GType, GDir, GData, GCmd = base.GType, base.GDir, base.GData, base.GCmd

local GatP0 = {}
GatP0.__index = GatP0
GatP0.HEAD = 0x00000003

-- GAgent P0 协议命令字表（与 gagent/gatp0.py 的 GatP0_CMDS 一一对应）
local GatP0_CMDS = {
    GCmd("配置设备(SoftAP方式)", 0x0001, GDir.APP2DEV, {
        GData("SSID", 2, GType.STR, true),
        GData("Password", 2, GType.STR, true),
    }),
    GCmd("配置设备(SoftAP方式)<ACK>", 0x0002, GDir.DEV2APP),
    GCmd("配置成功广播", 0x0019, GDir.DEV2APP, {
        GData("MAC", 2, GType.HEX, true),
        GData("PK", 2, GType.STR, true),
        GData("DID", 2, GType.STR, true),
        GData("设备属性", 8, GType.HEX),
        GData("API服务器域名", 0, GType.STR),
        GData("通信协议版本号", 0, GType.STR),
        GData("WiFi模组软件版本号", 8, GType.STR),
        GData("MCU软件版本号", 8, GType.STR),
    }),
    GCmd("发现设备", 0x0003, GDir.APP2DEV),
    GCmd("发现设备<ACK>", 0x0004, GDir.DEV2APP, {
        GData("DID", 2, GType.STR, true),
        GData("MAC", 2, GType.HEX, true),
        GData("固件版本号", 2, GType.STR, true),
        GData("PK", 2, GType.STR, true),
        GData("设备属性", 8, GType.HEX),
        GData("API服务器域名", 0, GType.STR),
        GData("通信协议版本号", 0, GType.STR),
        GData("MCU软件版本号", 8, GType.STR),
    }),
    GCmd("发现设备(上电通知)", 0x0005, GDir.DEV2APP, {
        GData("DID", 2, GType.STR, true),
        GData("MAC", 2, GType.HEX, true),
        GData("固件版本号", 2, GType.STR, true),
        GData("PK", 2, GType.STR, true),
        GData("设备属性", 8, GType.HEX),
        GData("API服务器域名", 0, GType.STR),
        GData("通信协议版本号", 0, GType.STR),
        GData("MCU软件版本号", 8, GType.STR),
    }),
    GCmd("绑定设备", 0x0006, GDir.APP2DEV),
    GCmd("绑定设备<ACK>", 0x0007, GDir.DEV2APP, {
        GData("Passcode", 2, GType.STR, true),
    }),
    GCmd("登陆设备", 0x0008, GDir.APP2DEV, {
        GData("Passcode", 2, GType.STR, true),
        GData("DID", 2, GType.STR, true),
    }),
    GCmd("登陆设备<ACK>", 0x0009, GDir.DEV2APP, {
        GData("结果", 1, GType.INT),
        GData("DID", 2, GType.STR, true),
    }),
    GCmd("透传业务指令", 0x0090, GDir.APP2DEV, {
        GData("业务指令", 0, GType.HEX),
    }),
    GCmd("透传业务指令<ACK>", 0x0090, GDir.DEV2APP, {
        GData("业务指令", 0, GType.HEX),
    }),
    GCmd("透传业务指令(带ACK)", 0x0093, GDir.BOTHWAY, {
        GData("SN", 4, GType.HEX),
        GData("DID", 2, GType.STR, true, 1),
        GData("业务指令", 0, GType.HEX),
    }),
    GCmd("透传业务指令(带ACK)<ACK>", 0x0094, GDir.BOTHWAY, {
        GData("SN", 4, GType.HEX),
        GData("DID", 2, GType.STR, true, 1),
        GData("业务指令", 0, GType.HEX),
    }),
    GCmd("App请求设备查询WiFi热点列表", 0x000c, GDir.APP2DEV),
    GCmd("App请求设备查询WiFi热点列表<ACK>", 0x000d, GDir.DEV2APP, {
        GData("WiFi热点列表", 0, GType.HEX),
    }),
    GCmd("App读取设备信息", 0x0013, GDir.APP2DEV),
    GCmd("App读取设备信息<ACK>", 0x0014, GDir.DEV2APP, {
        GData("WiFi模组硬件版本号", 8, GType.STR),
        GData("WiFi模组软件版本号", 8, GType.STR),
        GData("MCU硬件版本号", 8, GType.STR),
        GData("MCU软件版本号", 8, GType.STR),
        GData("业务协议版本号", 8, GType.STR),
        GData("保留区1", 8, GType.HEX),
        GData("保留区2", 2, GType.HEX, true),
        GData("产品标识码", 2, GType.STR, true),
        GData("模组硬件平台信息", 0, GType.STR),
    }),
    GCmd("心跳", 0x0015, GDir.APP2DEV),
    GCmd("心跳<ACK>", 0x0016, GDir.DEV2APP),
    GCmd("App请求WiFi模组退出产测模式", 0x0017, GDir.APP2DEV),
    GCmd("App请求WiFi模组退出产测模式<ACK>", 0x0018, GDir.DEV2APP),
    GCmd("设备向APP单播发送日志", 0x001a, GDir.DEV2APP, {
        GData("DID", 2, GType.STR, true),
        GData("MAC", 2, GType.HEX, true),
        GData("产品标识", 2, GType.STR, true),
        GData("日志内容", 0, GType.STR),
    }),
    GCmd("设备向APP单播发送日志<ACK>", 0x001b, GDir.APP2DEV),
    GCmd("App设置设备信息", 0x001c, GDir.APP2DEV, {
        GData("设置信息", 0, GType.STR),
    }),
    GCmd("App设置设备信息<ACK>", 0x001d, GDir.DEV2APP),
    GCmd("App询问设备是否处于固件升级状态", 0x001e, GDir.APP2DEV),
    GCmd("App询问设备是否处于固件升级状态<ACK>", 0x001f, GDir.DEV2APP, {
        GData("状态", 1, GType.INT, false, -1, { [0] = "设备未处于固件升级状态", [1] = "设备处于固件升级状态" }),
    }),
    GCmd("App升级设备固件", 0x0020, GDir.APP2DEV, {
        GData("固件类型", 1, GType.INT),
        GData("软件版本号", 1, GType.STR, true),
        GData("固件MD5", 32, GType.STR),
        GData("固件长度", 4, GType.INT),
        GData("固件加密内容", 0, GType.HEX),
    }),
    GCmd("App升级设备固件<ACK>", 0x0021, GDir.DEV2APP, {
        GData("状态", 1, GType.INT, false, -1, { [0] = "升级成功", [1] = "校验失败", [2] = "升级失败", [3] = "软件版本号过低" }),
    }),
    GCmd("配置设备(SoftAP方式二)", 0x0022, GDir.APP2DEV, {
        GData("SSID", 2, GType.STR, true),
        GData("密码", 2, GType.STR, true),
        GData("userData", 1, GType.STR, true),
    }),
    GCmd("配置设备(SoftAP方式二)<ACK>", 0x0023, GDir.DEV2APP),
    GCmd("查询子设备列表", 0x0038, GDir.APP2DEV),
    GCmd("查询子设备列表<ACK>", 0x0039, GDir.DEV2APP, {
        GData("子设备数量", 2, GType.INT),
        GData("子设备数据", 0, GType.HEX),
    }),
    GCmd("重置设备", 0x0030, GDir.APP2DEV),
    GCmd("重置设备<ACK>", 0x0031, GDir.DEV2APP, {
        GData("结果", 1, GType.INT, false, -1, { [0] = "成功", [1] = "失败" }),
    }),
    GCmd("临时切换路由器", 0x0026, GDir.APP2DEV, {
        GData("SSID", 2, GType.STR, true),
        GData("密码", 2, GType.STR, true),
        GData("userData", 1, GType.STR, true),
    }),
    GCmd("临时切换路由器<ACK>", 0x0027, GDir.DEV2APP, {
        GData("结果", 1, GType.INT, false, -1, { [0] = "成功", [1] = "失败" }),
    }),
    GCmd("路由器连接结果通知", 0x0040, GDir.DEV2APP, {
        GData("结果", 1, GType.INT, false, -1, { [0] = "成功", [1] = "失败" }),
    }),
    GCmd("路由器连接结果通知<ACK>", 0x0041, GDir.APP2DEV),
    GCmd("配网协议V2", 0x0100, GDir.APP2DEV, {
        GData("NTP", 4, GType.INT),
        GData("SSID", 1, GType.STR, true),
        GData("DSSID", 1, GType.STR, true),
        GData("Password", 1, GType.STR, true),
    }),
    GCmd("配网协议V2<ACK>", 0x0101, GDir.DEV2APP, {
        GData("状态", 1, GType.INT, false, -1, { [0] = "收到配置包", [128] = "配置包无效" }),
        GData("硬件版本号", 8, GType.STR),
        GData("软件版本号", 8, GType.STR),
    }),
    GCmd("配网状态上报协议V2", 0x000a, GDir.DEV2APP, {
        GData("状态", 1, GType.INT, false, -1, { [1] = "解析配置包失败", [2] = "准备发起连接Wi-Fi推送", [3] = "连接Wi-Fi失败", [4] = "正在进行设备注册", [5] = "设备注册失败", [6] = "正在进行provision", [7] = "provision失败", [8] = "正在连接m2m", [9] = "连接m2m失败", [10] = "连接m2m成功" }),
        GData("日志", 1, GType.STR, true),
    }),
    GCmd("获取配网日志", 0x0110, GDir.APP2DEV, {
        GData("NTP", 4, GType.INT),
        GData("请求SN", 1, GType.INT),
    }),
    GCmd("获取配网日志<ACK>", 0x0111, GDir.DEV2APP, {
        GData("结果", 1, GType.INT, false, -1, { [0] = "成功，且本包后面还有日志，需要再次查询", [1] = "成功，且上次配网无更多日志，不需要再查询", [2] = "参数无效", [3] = "读取日志失败" }),
        GData("NTP", 4, GType.INT),
        GData("请求SN", 1, GType.INT),
        GData("日志长度", 2, GType.INT),
        GData("日志时间", 2, GType.INT),
        GData("日志等级及编号", 2, GType.INT),
        GData("日志", 0, GType.STR),
    }),
}
GatP0.CMDS = GatP0_CMDS

-- 计算剩余长度：返回 剩余长度值, 消耗的字节数。
-- start_index 为 1 基下标，默认 5（跳过 4 字节帧头后的第一个字节）。
function GatP0.remaining_len(data, start_index)
    start_index = start_index or 5
    local multiplier, value, index = 1, 0, 0
    for _ = 1, 4 do
        local byte = data:byte(start_index + index)
        if not byte then error("GatP0协议数据长度不足", 0) end
        value = value + (byte % 0x80) * multiplier
        if byte < 0x80 then break end
        multiplier = multiplier * 128
        index = index + 1
    end
    return value, index + 1
end

-- 解析一整帧 P0 数据（字节串）→ GatP0 实例；协议错误抛 error(msg, 0)。
function GatP0.parse(data)
    if type(data) ~= "string" then error("GatP0协议数据不是字符串", 0) end
    local head = 0
    for i = 1, 4 do
        local b = data:byte(i)
        if not b then error("GatP0协议头错误", 0) end
        head = head * 256 + b
    end
    if head ~= GatP0.HEAD then error("GatP0协议头错误", 0) end
    local rlen, consumed = GatP0.remaining_len(data, 5)
    local index = 5 + consumed
    local flag = data:byte(index)
    if not flag then error("GatP0协议数据长度不足", 0) end
    index = index + 1
    local c1, c2 = data:byte(index), data:byte(index + 1)
    if not c1 or not c2 then error("GatP0协议数据长度不足", 0) end
    local cmd = c1 * 256 + c2
    index = index + 2
    return setmetatable({
        rlen = rlen,
        flag = flag,
        cmd = cmd,
        data = data:sub(index),
    }, GatP0)
end

-- 把解析出的 GatP0 实例格式化成多行文本（对应 Python parse_p0 的输出）。
local function format_p0(p0)
    local out = {}
    out[#out + 1] = string.format(
        "P0协议数据: len=%d flag=0x%02x cmd=0x%04x data=%s\n",
        p0.rlen, p0.flag, p0.cmd, base.to_hex(p0.data))
    for i = 1, #GatP0_CMDS do
        local cmd = GatP0_CMDS[i]
        if cmd.cmd == p0.cmd then
            cmd:parse(out, p0.data, p0.flag)
            break
        end
    end
    local text = table.concat(out)
    return (text:match("^%s*(.-)%s*$"))
end

-- 兼容 Python 的 parse_p0(hex)：hex 为十六进制文本，返回解析文本（出错返回原因文本）。
function GatP0.parse_p0(hex)
    local data, herr = base.from_hex(hex)
    if not data then return herr end
    local ok, res = pcall(function()
        return format_p0(GatP0.parse(data))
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

-- 标注插件入口：菜单「GAgent解析/P0协议解析」。
-- input 是选中的文本，返回 解析文本, 区间数组；失败返回 nil, 原因。
function GatP0.annotate_p0(input, params)
    local text = tostring(input or "")
    if text:gsub("%s+", "") == "" then return nil, "选中的文本是空的" end
    local hb, herr = load_hexbase()
    if not hb then return nil, "无法加载 hexbase 模块：" .. tostring(herr) end
    local raw, ranges, derr = hb.decode(text)
    if not raw then
        return nil, tostring(derr or "选中的文本里没有合法的十六进制数据")
    end
    local ok, res = pcall(function()
        return format_p0(GatP0.parse(raw))
    end)
    if not ok then return nil, tostring(res) end
    return res, ranges
end

return GatP0
