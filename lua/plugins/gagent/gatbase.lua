-- ============================================================================
--  gatbase.lua —— GAgent 协议解析公共模块（GData / GCmd / GType / GDir）
-- ----------------------------------------------------------------------------
--  从 NoteSerial 的 gagent/gatbase.py 一一对应移植：
--
--    GType  STR(0) / HEX(1) / INT(2)          字段类型（字符串 / 十六进制 / 整数）
--    GDir   DEV2APP / APP2DEV / MCU2MOD / MOD2MCU / BOTHWAY
--                                             命令方向（打印时的方向名）
--    GData  name, dlen, dtype[, extend[, flag[, enum]]]
--      字段描述，可按需带 metatable 方法：
--        :split(data) → content, consumed
--          dlen == 0 的 STR 以 '\0' 结尾（content 不含结束符，消耗含结束符）；
--          dlen == 0 的 HEX / INT 吃掉剩余全部字节；
--          extend == true 先用前 dlen 字节的大端整数表示后面的数据长度；
--          其余情况固定取 dlen 字节。
--        :parse(out, data, flag) → consumed
--          把 "name: value\n" 追加到 out 数组；flag >= 0 时只有命令标志位
--          与之相等才解析（否则返回 0，不消费数据）。
--          STR 用 UTF-8 输出并丢弃非法字节（等价 Python decode(errors="ignore")）；
--          HEX 输出小写十六进制；INT 按无符号大端整数解析，enum 命中字符串时
--          输出 "[值]说明"。
--    GCmd   name, cmd, dir[, datas]
--        :parse(out, data, flag)
--          先输出 "名称(0xXXXX) 方向\n"，再按顺序依次解析 datas 里的字段，
--          每个字段按上一步消耗的字节数向后推进（与 Python 的 index += dlen 一致）。
--
--  错误统一用 error(msg, 0) 抛出（对应 Python 的 ValueError），调用方用 pcall
--  捕获后把消息返回给界面。这样解析中途出错（比如 STR 缺结束符、校验和错误）
--  不会把插件虚拟机带崩。
--
--  模块用法
--        local base = require("gagent.gatbase")
--        local GData, GCmd, GType, GDir = base.GData, base.GCmd, base.GType, base.GDir
--        local bytes, err = base.from_hex("00 00 00 03 0e 00 00 44")
--        local hex = base.to_hex(bytes)
-- ============================================================================

local gatbase = {}

local GType = { STR = 0, HEX = 1, INT = 2 }
local GDir = { DEV2APP = 0, APP2DEV = 1, MCU2MOD = 2, MOD2MCU = 3, BOTHWAY = 4 }
local GDIR_NAME = {
    [GDir.DEV2APP] = "DEV2APP",
    [GDir.APP2DEV] = "APP2DEV",
    [GDir.MCU2MOD] = "MCU2MOD",
    [GDir.MOD2MCU] = "MOD2MCU",
    [GDir.BOTHWAY] = "BOTHWAY",
}

-- 字节串 → 小写十六进制（对应 Python bytes.hex()）
function gatbase.to_hex(bytes)
    if type(bytes) ~= "string" then return "" end
    local out = {}
    for i = 1, #bytes do
        out[#out + 1] = string.format("%02x", bytes:byte(i))
    end
    return table.concat(out)
end

-- 十六进制文本 → 字节串（对应 Python bytes.fromhex，忽略空白）。
-- 失败返回 nil, 错误信息。
function gatbase.from_hex(text)
    if type(text) ~= "string" then return nil, "十六进制输入不是字符串" end
    local s = text:gsub("%s+", "")
    if s == "" then return "", nil end
    if #s % 2 ~= 0 then
        return nil, "非法的十六进制字符串：长度必须为偶数"
    end
    if s:find("[^0-9a-fA-F]") then
        return nil, "非法的十六进制字符串：包含非十六进制字符"
    end
    local out = {}
    for i = 1, #s, 2 do
        out[#out + 1] = string.char(tonumber(s:sub(i, i + 1), 16))
    end
    return table.concat(out), nil
end

-- 丢弃非法 UTF-8 字节，等价 Python bytes.decode("utf-8", errors="ignore")。
local function utf8_clean(s)
    if s == "" then return s end
    if not utf8 or not utf8.len then return s end
    if utf8.len(s) then return s end
    local out = {}
    local i, n = 1, #s
    while i <= n do
        local len, bad = utf8.len(s, i)
        if len then
            out[#out + 1] = s:sub(i)
            break
        end
        if bad and bad > i then out[#out + 1] = s:sub(i, bad - 1) end
        i = (bad or i) + 1
    end
    return table.concat(out)
end
gatbase.utf8_clean = utf8_clean

-- 大端无符号整数（对应 Python int.from_bytes(content, "big")）
local function be_uint(bytes)
    local value = 0
    for i = 1, #bytes do
        value = value * 256 + bytes:byte(i)
    end
    return value
end

-- 字节串里第一个 '\0' 的下标（1 基）；没有返回 nil。
local function find_nul(s)
    return s:find("\0", 1, true)
end

-- ============================================================================
--  GData
-- ============================================================================
local GData = {}
GData.__index = GData

function GData.new(name, dlen, dtype, extend, flag, enum)
    local self = setmetatable({}, GData)
    self.name = name or ""
    self.dlen = dlen or 0
    self.dtype = dtype or GType.STR
    self.extend = extend == true
    if flag == nil then self.flag = -1 else self.flag = flag end
    self.enum = enum
    return self
end

setmetatable(GData, { __call = function(_, ...) return GData.new(...) end })

-- 根据数据长度分割数据，返回 content, 消耗字节数。
function GData:split(data)
    data = data or ""
    if #data == 0 then return "", 0 end
    if self.dlen == 0 then
        if self.dtype == GType.STR then
            local pos = find_nul(data)
            if pos then return data:sub(1, pos - 1), pos end
            error("字节串中找不到字符串结束符", 0)
        end
        return data, #data
    end
    if self.extend then
        local prefix = data:sub(1, self.dlen)
        local dlen = be_uint(prefix)
        local einx = self.dlen + dlen
        return data:sub(self.dlen + 1, einx), einx
    end
    return data:sub(1, self.dlen), self.dlen
end

-- 解析一个字段，把 "name: value\n" 追加到 out 数组，返回消耗字节数。
function GData:parse(out, data, flag)
    if flag == nil then flag = -1 end
    if self.flag >= 0 and self.flag ~= flag then return 0 end
    local content, dlen = self:split(data or "")
    if dlen == 0 then return 0 end
    if self.dtype == GType.STR then
        out[#out + 1] = self.name .. ": " .. utf8_clean(content) .. "\n"
    elseif self.dtype == GType.HEX then
        out[#out + 1] = self.name .. ": " .. gatbase.to_hex(content) .. "\n"
    elseif self.dtype == GType.INT then
        local value = be_uint(content)
        local text
        if type(self.enum) == "table" and self.enum[value] ~= nil then
            local explain = self.enum[value]
            if type(explain) == "string" then
                text = "[" .. tostring(value) .. "]" .. explain
            else
                text = tostring(explain)
            end
        else
            text = tostring(value)
        end
        out[#out + 1] = self.name .. ": " .. text .. "\n"
    end
    return dlen
end

-- ============================================================================
--  GCmd
-- ============================================================================
local GCmd = {}
GCmd.__index = GCmd

function GCmd.new(name, cmd, dir, datas)
    local self = setmetatable({}, GCmd)
    self.name = name or ""
    self.cmd = cmd or 0
    self.dir = dir or GDir.BOTHWAY
    self.datas = datas or {}
    return self
end

setmetatable(GCmd, { __call = function(_, ...) return GCmd.new(...) end })

-- 输出一行 "名称(0xXXXX) 方向\n"，再依次解析 datas。
function GCmd:parse(out, data, flag)
    if flag == nil then flag = -1 end
    out[#out + 1] = string.format("%s(0x%04x) %s\n", self.name, self.cmd,
                                  GDIR_NAME[self.dir] or tostring(self.dir))
    data = data or ""
    local index = 1
    for i = 1, #self.datas do
        local dat = self.datas[i]
        local consumed = dat:parse(out, data:sub(index), flag)
        index = index + consumed
    end
end

gatbase.GType = GType
gatbase.GDir = GDir
gatbase.GDIR_NAME = GDIR_NAME
gatbase.GData = GData
gatbase.GCmd = GCmd

return gatbase
