-- ==LuaPlugin==
-- @name Modbus解析
-- @version 1.0
-- @author Hupo
-- @description 从选中文本中提取十六进制数据，解析 Modbus RTU / TCP 帧的操作命令、寄存器地址与对应值
-- @namespace modbus.plugin
-- @type annotate
-- @menu:annotate "通用协议解析/Modbus解析":"annotate_modbus"
-- ==/LuaPlugin==
-- ============================================================================
--  modbus.lua —— Modbus RTU / TCP 协议解析标注插件
-- ----------------------------------------------------------------------------
--  选中日志/串口里的 Modbus 十六进制帧（可带任意日志前缀、时间戳、空格、换行、
--  逗号、0x 前缀）→ 右键"标注"→「通用协议解析 → Modbus解析」。
--
--  支持的封装
--    · Modbus RTU：从站地址(1) + PDU + CRC16(2，低字节在前，多项式 0xA001)
--      按 CRC16 定位帧边界，选中多帧连续 RTU 数据时会逐帧解析。
--    · Modbus TCP：MBAP(7) + PDU
--      [事务标识 2][协议标识 2=0x0000][长度 2][单元标识 1][PDU...]
--      MBAP 的"长度"= 单元标识 + PDU 的字节数；同样支持连续多帧。
--
--  支持的功能码（请求 / 响应按 PDU 长度与字段自动判断）
--    0x01 读线圈状态          0x02 读离散输入状态
--    0x03 读保持寄存器        0x04 读输入寄存器
--    0x05 写单个线圈          0x06 写单个寄存器
--    0x07 读异常状态          0x08 诊断
--    0x0B 获取通信事件计数器  0x0C 获取通信事件日志
--    0x0F 写多个线圈          0x10 写多个寄存器
--    0x11 报告服务器标识      0x14 读文件记录
--    0x15 写文件记录          0x16 屏蔽写寄存器
--    0x17 读/写多个寄存器     0x18 读 FIFO 队列
--    0x2B 封装接口传输（含 MEI 0x0E 读设备标识）
--    以及功能码最高位置 1 的异常响应（0x81~0xAB，带异常码说明）。
--
--  输出结构
--    帧头（RTU 的从站/CRC 或 TCP 的 MBAP 字段）→ 操作命令（功能码 + 中英文名 +
--    请求/响应/异常）→ 字段明细（起始地址、数量、字节数、寄存器地址与十六进制/
--    十进制/有符号值、线圈位值、异常说明等）。
--
--  模块用法
--        local modbus = require("modbus")
--        print(modbus.parse_hex("01 03 00 00 00 02 C4 0B"))
--        local text, err = modbus.format(raw_bytes)
--        modbus.annotate_modbus(input, params)   -- 标注入口，返回 文本, 区间数组
-- ============================================================================

local modbus = {}

local function fail(fmt, ...)
    error(string.format(fmt, ...), 0)
end

local function u16(s, i)
    local a, b = s:byte(i, i + 1)
    if not a or not b then
        fail("数据长度不足，无法读取 16 位字段（字节偏移 %d）", i - 1)
    end
    return a * 256 + b
end

local function hex_bytes(s)
    local t = {}
    for i = 1, #s do t[#t + 1] = string.format("%02X", s:byte(i)) end
    return table.concat(t, " ")
end

local function printable(s)
    local t = {}
    for i = 1, #s do
        local b = s:byte(i)
        if b >= 0x20 and b <= 0x7E then t[#t + 1] = string.char(b)
        else t[#t + 1] = "." end
    end
    return table.concat(t)
end

local function fmt_addr(v)
    return string.format("0x%04X (%d)", v, v)
end

local function fmt_u16(v)
    if v >= 0x8000 then
        return string.format("0x%04X (%d, 有符号 %d)", v, v, v - 65536)
    end
    return string.format("0x%04X (%d)", v, v)
end

local function bit_value(data, idx)
    local b = data:byte(idx // 8 + 1)
    if not b then return 0 end
    return (b >> (idx % 8)) & 1
end

-- 位串：LSB 在前，每个位用空格分隔（按字节顺序展开）。
local function bits_text(data, count)
    local t = {}
    count = count or (#data * 8)
    for i = 0, count - 1 do
        t[#t + 1] = bit_value(data, i) == 1 and "1" or "0"
    end
    return table.concat(t, " ")
end

local function set_bit_list(data, count, base, as_addr)
    local t = {}
    count = count or (#data * 8)
    for i = 0, count - 1 do
        if bit_value(data, i) == 1 then
            local v = base + i
            if as_addr then t[#t + 1] = string.format("0x%04X", v)
            else t[#t + 1] = tostring(v) end
        end
    end
    return #t > 0 and table.concat(t, ", ") or "（无）"
end

-- 功能码名称：{ 中文名, 英文名 }
local FUNC_NAMES = {
    [0x01] = { "读线圈状态", "Read Coils" },
    [0x02] = { "读离散输入状态", "Read Discrete Inputs" },
    [0x03] = { "读保持寄存器", "Read Holding Registers" },
    [0x04] = { "读输入寄存器", "Read Input Registers" },
    [0x05] = { "写单个线圈", "Write Single Coil" },
    [0x06] = { "写单个寄存器", "Write Single Register" },
    [0x07] = { "读异常状态", "Read Exception Status" },
    [0x08] = { "诊断", "Diagnostics" },
    [0x0B] = { "获取通信事件计数器", "Get Comm Event Counter" },
    [0x0C] = { "获取通信事件日志", "Get Comm Event Log" },
    [0x0F] = { "写多个线圈", "Write Multiple Coils" },
    [0x10] = { "写多个寄存器", "Write Multiple Registers" },
    [0x11] = { "报告服务器标识", "Report Server ID" },
    [0x14] = { "读文件记录", "Read File Record" },
    [0x15] = { "写文件记录", "Write File Record" },
    [0x16] = { "屏蔽写寄存器", "Mask Write Register" },
    [0x17] = { "读/写多个寄存器", "Read/Write Multiple Registers" },
    [0x18] = { "读 FIFO 队列", "Read FIFO Queue" },
    [0x2B] = { "封装接口传输", "Encapsulated Interface Transport" },
}

local EXC_NAMES = {
    [0x01] = { "非法功能", "Illegal Function" },
    [0x02] = { "非法数据地址", "Illegal Data Address" },
    [0x03] = { "非法数据值", "Illegal Data Value" },
    [0x04] = { "从站设备故障", "Server Device Failure" },
    [0x05] = { "确认", "Acknowledge" },
    [0x06] = { "从站设备忙", "Server Device Busy" },
    [0x07] = { "否定确认", "Negative Acknowledge" },
    [0x08] = { "内存奇偶校验错误", "Memory Parity Error" },
    [0x0A] = { "网关路径不可用", "Gateway Path Unavailable" },
    [0x0B] = { "网关目标设备响应失败", "Gateway Target Device Failed to Respond" },
}

local DIAG_SUB = {
    [0x0000] = "返回查询数据",
    [0x0001] = "重启通信选项",
    [0x0002] = "返回诊断寄存器",
    [0x0004] = "强制监听模式",
    [0x000A] = "清除计数器与诊断寄存器",
    [0x000B] = "返回总线报文计数",
    [0x000C] = "返回总线通信错误计数",
    [0x000D] = "返回总线异常错误计数",
    [0x000E] = "返回服务器报文计数",
    [0x000F] = "返回服务器无响应计数",
    [0x0010] = "返回服务器 NAK 计数",
    [0x0011] = "返回服务器忙计数",
    [0x0012] = "返回总线字符超限计数",
    [0x0014] = "清除超限计数器与标志",
}

local DEV_ID_NAMES = {
    [0x00] = "厂商名称 (VendorName)",
    [0x01] = "产品代码 (ProductCode)",
    [0x02] = "主版本/副版本 (MajorMinorRevision)",
    [0x03] = "厂商网址 (VendorURL)",
    [0x04] = "产品名称 (ProductName)",
    [0x05] = "型号名称 (ModelName)",
    [0x06] = "用户应用名称 (UserApplicationName)",
}

local READ_DEV_CODE = {
    [0x01] = "基本设备标识（流访问）",
    [0x02] = "常规设备标识（流访问）",
    [0x03] = "扩展设备标识（流访问）",
    [0x04] = "指定对象标识",
}

local CONFORMITY = {
    [0x01] = "基本标识（流）",
    [0x02] = "基本标识（单对象）",
    [0x03] = "常规标识（流）",
    [0x04] = "常规标识（单对象）",
    [0x05] = "扩展标识（流）",
    [0x06] = "扩展标识（单对象）",
}

local function dev_id_name(oid)
    return DEV_ID_NAMES[oid] or string.format("设备标识对象 0x%02X", oid)
end

-- ============================================================================
--  PDU 解析（输入为字节串，1 基下标；出错抛 error）
-- ============================================================================
local function decode_pdu(pdu)
    if type(pdu) ~= "string" or #pdu < 1 then fail("Modbus PDU 为空") end
    local func = pdu:byte(1)
    if func == 0 then fail("功能码 0x00 非法") end
    local lines = {}
    local kind = "请求/响应"

    -- 异常响应：功能码最高位置 1，PDU 固定 2 字节
    if func & 0x80 ~= 0 then
        local orig = func & 0x7F
        local om = FUNC_NAMES[orig]
        if #pdu ~= 2 then
            fail("异常响应帧长度应为 2 字节（功能码+异常码），实际 %d 字节", #pdu)
        end
        local code = pdu:byte(2)
        local em = EXC_NAMES[code]
        local orig_desc = string.format("0x%02X %s", orig, om and (om[1] .. " (" .. om[2] .. ")") or "未知功能")
        lines[#lines + 1] = "  原始功能码: " .. orig_desc
        lines[#lines + 1] = string.format("  异常码: 0x%02X %s (%s)", code,
            em and em[1] or "未知异常码", em and em[2] or "Unknown Exception")
        return { func = func, name = "异常响应", en = nil, kind = "", lines = lines }
    end

    local meta = FUNC_NAMES[func]
    local name = meta and meta[1] or "未知功能码"
    local en = meta and meta[2] or nil

    if func == 0x01 or func == 0x02 then
        local is_coil = func == 0x01
        local noun = is_coil and "线圈" or "离散输入"
        -- 请求固定 5 字节；响应 = 功能码+字节数+数据。5 字节且字节数=3 时按响应处理
        -- （除非起始地址高字节碰巧是 0x03，正常请求地址不会这么高）。
        if #pdu == 5 and pdu:byte(2) ~= 3 then
            kind = "请求"
            local start, qty = u16(pdu, 2), u16(pdu, 4)
            if qty < 1 or qty > 2000 then
                fail("读%s数量必须在 1..2000，实际 %d", noun, qty)
            end
            lines[#lines + 1] = "  起始地址: " .. fmt_addr(start)
            lines[#lines + 1] = string.format("  %s数量: %d", noun, qty)
        else
            kind = "响应"
            if #pdu < 3 then fail("读%s响应长度不足（至少 3 字节），实际 %d 字节", noun, #pdu) end
            local bc = pdu:byte(2)
            if bc < 1 or #pdu ~= 2 + bc then
                fail("读%s响应长度与字节数不符：字节数=%d，PDU 长度=%d", noun, bc, #pdu)
            end
            local data = pdu:sub(3)
            lines[#lines + 1] = string.format("  字节数: %d", bc)
            lines[#lines + 1] = "  位数据: " .. hex_bytes(data)
            lines[#lines + 1] = "  位值 (LSB 在前): " .. bits_text(data)
            lines[#lines + 1] = "  置位偏移: " .. set_bit_list(data, nil, 0, false)
        end

    elseif func == 0x03 or func == 0x04 then
        local noun = func == 0x03 and "保持寄存器" or "输入寄存器"
        if #pdu == 5 then
            kind = "请求"
            local start, qty = u16(pdu, 2), u16(pdu, 4)
            if qty < 1 or qty > 125 then
                fail("读%s数量必须在 1..125，实际 %d", noun, qty)
            end
            lines[#lines + 1] = "  起始地址: " .. fmt_addr(start)
            lines[#lines + 1] = string.format("  %s数量: %d", noun, qty)
        else
            kind = "响应"
            if #pdu < 4 then fail("读%s响应长度不足（至少 4 字节），实际 %d 字节", noun, #pdu) end
            local bc = pdu:byte(2)
            if bc < 2 or bc % 2 ~= 0 or #pdu ~= 2 + bc then
                fail("读%s响应长度与字节数不符：字节数=%d，PDU 长度=%d", noun, bc, #pdu)
            end
            local count = bc // 2
            lines[#lines + 1] = string.format("  字节数: %d", bc)
            lines[#lines + 1] = "  （响应帧不含起始地址，以下按偏移列出寄存器值）"
            lines[#lines + 1] = "  寄存器值:"
            for i = 0, count - 1 do
                local v = u16(pdu, 3 + i * 2)
                lines[#lines + 1] = string.format("    #%d: %s", i, fmt_u16(v))
            end
        end

    elseif func == 0x05 then
        if #pdu ~= 5 then fail("写单个线圈帧长度应为 5 字节，实际 %d 字节", #pdu) end
        kind = "请求/响应（响应为原样回显）"
        local addr, val = u16(pdu, 2), u16(pdu, 4)
        local state
        if val == 0xFF00 then state = "0xFF00 = ON (1/闭合)"
        elseif val == 0x0000 then state = "0x0000 = OFF (0/断开)"
        else fail("写单个线圈的值非法：0x%04X（仅允许 0xFF00 或 0x0000）", val) end
        lines[#lines + 1] = "  线圈地址: " .. fmt_addr(addr)
        lines[#lines + 1] = "  写入值: " .. state
        if addr == 0 then lines[#lines + 1] = "  （地址 0 为广播，从站不应答）" end

    elseif func == 0x06 then
        if #pdu ~= 5 then fail("写单个寄存器帧长度应为 5 字节，实际 %d 字节", #pdu) end
        kind = "请求/响应（响应为原样回显）"
        local addr, val = u16(pdu, 2), u16(pdu, 4)
        lines[#lines + 1] = "  寄存器地址: " .. fmt_addr(addr)
        lines[#lines + 1] = "  写入值: " .. fmt_u16(val)

    elseif func == 0x07 then
        if #pdu == 1 then
            kind = "请求"
            lines[#lines + 1] = "  （无数据字段：读取异常状态）"
        elseif #pdu == 2 then
            kind = "响应"
            local v = pdu:byte(2)
            lines[#lines + 1] = string.format("  输出数据: 0x%02X (%d)", v, v)
            lines[#lines + 1] = "  位值 (LSB 在前): " .. bits_text(pdu:sub(2), 8)
        else
            fail("读异常状态帧长度应为 1（请求）或 2（响应）字节，实际 %d 字节", #pdu)
        end

    elseif func == 0x08 then
        if #pdu < 4 then fail("诊断帧长度不足（至少 4 字节），实际 %d 字节", #pdu) end
        kind = "请求/响应"
        local sub = u16(pdu, 2)
        local data = pdu:sub(4)
        lines[#lines + 1] = string.format("  子功能: 0x%04X %s", sub, DIAG_SUB[sub] or "未知子功能")
        lines[#lines + 1] = string.format("  数据: %s (%d 字节)", #data > 0 and hex_bytes(data) or "（无）", #data)
        if #data >= 2 and #data % 2 == 0 then
            local vals = {}
            for i = 1, #data, 2 do
                local v = data:byte(i) * 256 + data:byte(i + 1)
                vals[#vals + 1] = fmt_u16(v)
            end
            lines[#lines + 1] = "  16 位数据: " .. table.concat(vals, ", ")
        end

    elseif func == 0x0B then
        if #pdu == 1 then
            kind = "请求"
            lines[#lines + 1] = "  （无数据字段：读取通信事件计数器）"
        elseif #pdu == 5 then
            kind = "响应"
            local status, events = u16(pdu, 2), u16(pdu, 4)
            local stext = status == 0xFFFF and "忙 (Busy)" or status == 0 and "就绪 (Ready)" or "未知状态"
            lines[#lines + 1] = string.format("  状态字: 0x%04X (%s)", status, stext)
            lines[#lines + 1] = string.format("  事件计数: %d (0x%04X)", events, events)
        else
            fail("获取通信事件计数器帧长度应为 1（请求）或 5（响应）字节，实际 %d 字节", #pdu)
        end

    elseif func == 0x0C then
        if #pdu == 1 then
            kind = "请求"
            lines[#lines + 1] = "  （无数据字段：读取通信事件日志）"
        else
            kind = "响应"
            if #pdu < 8 then fail("获取通信事件日志响应长度不足（至少 8 字节），实际 %d 字节", #pdu) end
            local bc = pdu:byte(2)
            if bc < 6 or #pdu ~= 2 + bc then
                fail("获取通信事件日志响应长度与字节数不符：字节数=%d，PDU 长度=%d", bc, #pdu)
            end
            local status, events, msgs = u16(pdu, 3), u16(pdu, 5), u16(pdu, 7)
            local log = pdu:sub(9)
            local stext = status == 0xFFFF and "忙 (Busy)" or status == 0 and "就绪 (Ready)" or "未知状态"
            lines[#lines + 1] = string.format("  字节数: %d", bc)
            lines[#lines + 1] = string.format("  状态字: 0x%04X (%s)", status, stext)
            lines[#lines + 1] = string.format("  事件计数: %d (0x%04X)", events, events)
            lines[#lines + 1] = string.format("  消息计数: %d (0x%04X)", msgs, msgs)
            if #log > 0 then
                lines[#lines + 1] = "  事件日志: " .. hex_bytes(log)
                local ev = {}
                for i = 1, #log do ev[#ev + 1] = string.format("0x%02X", log:byte(i)) end
                lines[#lines + 1] = "  事件字节: " .. table.concat(ev, ", ")
            else
                lines[#lines + 1] = "  事件日志: （无）"
            end
        end

    elseif func == 0x0F then
        if #pdu == 5 then
            kind = "响应"
            local start, qty = u16(pdu, 2), u16(pdu, 4)
            if qty < 1 or qty > 1968 then
                fail("写多个线圈响应的线圈数量必须在 1..1968，实际 %d", qty)
            end
            lines[#lines + 1] = "  起始地址: " .. fmt_addr(start)
            lines[#lines + 1] = string.format("  线圈数量: %d", qty)
        else
            kind = "请求"
            if #pdu < 7 then fail("写多个线圈帧长度不足（至少 7 字节），实际 %d 字节", #pdu) end
            local start, qty, bc = u16(pdu, 2), u16(pdu, 4), pdu:byte(6)
            if qty < 1 or qty > 1968 then
                fail("写多个线圈的线圈数量必须在 1..1968，实际 %d", qty)
            end
            local expect = (qty + 7) // 8
            if bc ~= expect then
                fail("写多个线圈的字节数应为 %d，实际 %d", expect, bc)
            end
            if #pdu ~= 6 + bc then
                fail("写多个线圈帧长度与字节数不符：字节数=%d，PDU 长度=%d", bc, #pdu)
            end
            local data = pdu:sub(7)
            lines[#lines + 1] = "  起始地址: " .. fmt_addr(start)
            lines[#lines + 1] = string.format("  线圈数量: %d", qty)
            lines[#lines + 1] = string.format("  字节数: %d", bc)
            lines[#lines + 1] = "  位数据: " .. hex_bytes(data)
            lines[#lines + 1] = "  写入位值 (LSB 在前): " .. bits_text(data, qty)
            lines[#lines + 1] = "  置位地址: " .. set_bit_list(data, qty, start, true)
        end

    elseif func == 0x10 then
        if #pdu == 5 then
            kind = "响应"
            local start, qty = u16(pdu, 2), u16(pdu, 4)
            if qty < 1 or qty > 123 then
                fail("写多个寄存器响应的寄存器数量必须在 1..123，实际 %d", qty)
            end
            lines[#lines + 1] = "  起始地址: " .. fmt_addr(start)
            lines[#lines + 1] = string.format("  寄存器数量: %d", qty)
        else
            kind = "请求"
            if #pdu < 8 then fail("写多个寄存器帧长度不足（至少 8 字节），实际 %d 字节", #pdu) end
            local start, qty, bc = u16(pdu, 2), u16(pdu, 4), pdu:byte(6)
            if qty < 1 or qty > 123 then
                fail("写多个寄存器的寄存器数量必须在 1..123，实际 %d", qty)
            end
            if bc ~= qty * 2 then
                fail("写多个寄存器的字节数应为 %d，实际 %d", qty * 2, bc)
            end
            if #pdu ~= 6 + bc then
                fail("写多个寄存器帧长度与字节数不符：字节数=%d，PDU 长度=%d", bc, #pdu)
            end
            local data = pdu:sub(7)
            lines[#lines + 1] = "  起始地址: " .. fmt_addr(start)
            lines[#lines + 1] = string.format("  寄存器数量: %d", qty)
            lines[#lines + 1] = string.format("  字节数: %d", bc)
            lines[#lines + 1] = "  写入寄存器:"
            for i = 1, qty do
                local v = u16(data, (i - 1) * 2 + 1)
                lines[#lines + 1] = string.format("    +%d 0x%04X: %s", i - 1, start + i - 1, fmt_u16(v))
            end
        end

    elseif func == 0x11 then
        if #pdu == 1 then
            kind = "请求"
            lines[#lines + 1] = "  （无数据字段：报告服务器标识）"
        else
            kind = "响应"
            local bc = pdu:byte(2)
            if not bc or bc < 1 or #pdu ~= 2 + bc then
                fail("报告服务器标识响应长度与字节数不符：字节数=%s，PDU 长度=%d", tostring(bc), #pdu)
            end
            local data = pdu:sub(3)
            lines[#lines + 1] = string.format("  字节数: %d", bc)
            lines[#lines + 1] = string.format("  服务器 ID: 0x%02X (%d)", data:byte(1), data:byte(1))
            lines[#lines + 1] = "  数据: " .. hex_bytes(data)
            lines[#lines + 1] = "  ASCII: " .. printable(data)
        end

    elseif func == 0x14 then
        local is_req = #pdu >= 9 and pdu:byte(2) == #pdu - 2 and ((#pdu - 2) % 7 == 0) and pdu:byte(3) == 0x06
        if is_req then
            kind = "请求"
            local count = (#pdu - 2) // 7
            lines[#lines + 1] = string.format("  请求记录数: %d", count)
            for i = 0, count - 1 do
                local off = 3 + i * 7
                local ref, file, rec, rlen = pdu:byte(off), u16(pdu, off + 1), u16(pdu, off + 3), u16(pdu, off + 5)
                lines[#lines + 1] = string.format("  记录[%d]: 参考类型=0x%02X (%s), 文件号=%s, 记录号=%s, 读取长度=%d 个寄存器",
                    i, ref, ref == 0x06 and "文件记录" or "未知",
                    fmt_addr(file), fmt_addr(rec), rlen)
            end
        else
            kind = "响应"
            if #pdu < 4 then fail("读文件记录响应长度不足，实际 %d 字节", #pdu) end
            local bc = pdu:byte(2)
            if bc < 3 or #pdu ~= 2 + bc then
                fail("读文件记录响应长度与字节数不符：字节数=%d，PDU 长度=%d", bc, #pdu)
            end
            local pos, idx = 3, 0
            lines[#lines + 1] = string.format("  字节数: %d", bc)
            while pos <= #pdu do
                local sublen = pdu:byte(pos)
                if not sublen or sublen < 2 then
                    fail("读文件记录响应第 %d 个子响应长度非法（%s）", idx, tostring(sublen))
                end
                if pos + sublen > #pdu then
                    fail("读文件记录响应第 %d 个子响应超出帧长度", idx)
                end
                local ref = pdu:byte(pos + 1)
                local data = pdu:sub(pos + 2, pos + sublen)
                lines[#lines + 1] = string.format("  子响应[%d]: 长度=%d, 参考类型=0x%02X (%s), 数据=%s",
                    idx, sublen, ref, ref == 0x06 and "文件记录" or "未知",
                    #data > 0 and hex_bytes(data) or "（无）")
                if #data > 0 and #data % 2 == 0 then
                    local regs = {}
                    for i = 1, #data, 2 do
                        local a, b = data:byte(i), data:byte(i + 1)
                        regs[#regs + 1] = fmt_u16(a * 256 + b)
                    end
                    lines[#lines + 1] = "    寄存器值: " .. table.concat(regs, ", ")
                end
                pos = pos + 1 + sublen
                idx = idx + 1
            end
        end

    elseif func == 0x15 then
        if #pdu < 9 then fail("写文件记录帧长度不足（至少 9 字节），实际 %d 字节", #pdu) end
        local bc = pdu:byte(2)
        if bc ~= #pdu - 2 then
            fail("写文件记录帧长度与数据长度不符：长度字段=%d，实际数据=%d", bc, #pdu - 2)
        end
        kind = "请求/响应（响应为原样回显）"
        local pos, idx = 3, 0
        while pos <= #pdu do
            if pos + 6 > #pdu then fail("写文件记录第 %d 个子记录长度不足", idx) end
            local ref = pdu:byte(pos)
            local file, rec, rlen = u16(pdu, pos + 1), u16(pdu, pos + 3), u16(pdu, pos + 5)
            local data_len = rlen * 2
            if pos + 6 + data_len > #pdu then
                fail("写文件记录第 %d 个子记录数据超出帧长度（需要 %d 字节，剩余 %d 字节）",
                    idx, data_len, #pdu - (pos + 6))
            end
            local data = pdu:sub(pos + 7, pos + 6 + data_len)
            lines[#lines + 1] = string.format("  记录[%d]: 参考类型=0x%02X (%s), 文件号=%s, 记录号=%s, 长度=%d 个寄存器",
                idx, ref, ref == 0x06 and "文件记录" or "未知",
                fmt_addr(file), fmt_addr(rec), rlen)
            lines[#lines + 1] = "    数据: " .. (#data > 0 and hex_bytes(data) or "（无）")
            if #data > 0 then
                local regs = {}
                for i = 1, #data, 2 do
                    local v = u16(data, i)
                    regs[#regs + 1] = fmt_u16(v)
                end
                lines[#lines + 1] = "    寄存器值: " .. table.concat(regs, ", ")
            end
            pos = pos + 7 + data_len
            idx = idx + 1
        end

    elseif func == 0x16 then
        if #pdu ~= 7 then fail("屏蔽写寄存器帧长度应为 7 字节，实际 %d 字节", #pdu) end
        kind = "请求/响应（响应为原样回显）"
        local addr, and_m, or_m = u16(pdu, 2), u16(pdu, 4), u16(pdu, 6)
        lines[#lines + 1] = "  寄存器地址: " .. fmt_addr(addr)
        lines[#lines + 1] = string.format("  AND 掩码: 0x%04X (%d)", and_m, and_m)
        lines[#lines + 1] = string.format("  OR 掩码: 0x%04X (%d)", or_m, or_m)
        lines[#lines + 1] = string.format("  结果公式: 新值 = (当前值 AND 0x%04X) OR (0x%04X AND (NOT 0x%04X))",
            and_m, or_m, and_m)

    elseif func == 0x17 then
        local req_ok, r_start, r_qty, w_start, w_qty, req_bc = false, 0, 0, 0, 0, 0
        if #pdu >= 12 then
            r_start, r_qty = u16(pdu, 2), u16(pdu, 4)
            w_start, w_qty = u16(pdu, 6), u16(pdu, 8)
            req_bc = pdu:byte(10)
            if r_qty >= 1 and r_qty <= 125 and w_qty >= 1 and w_qty <= 121 and
               req_bc == w_qty * 2 and #pdu == 10 + req_bc then
                req_ok = true
            end
        end
        local res_bc = pdu:byte(2)
        local res_ok = #pdu >= 4 and res_bc and res_bc >= 2 and res_bc % 2 == 0 and #pdu == 2 + res_bc
        if req_ok then
            kind = "请求"
            local data = pdu:sub(11)
            lines[#lines + 1] = "  读起始地址: " .. fmt_addr(r_start)
            lines[#lines + 1] = string.format("  读寄存器数量: %d", r_qty)
            lines[#lines + 1] = "  写起始地址: " .. fmt_addr(w_start)
            lines[#lines + 1] = string.format("  写寄存器数量: %d", w_qty)
            lines[#lines + 1] = string.format("  字节数: %d", req_bc)
            lines[#lines + 1] = "  写入寄存器:"
            for i = 1, w_qty do
                local v = u16(data, (i - 1) * 2 + 1)
                lines[#lines + 1] = string.format("    +%d 0x%04X: %s", i - 1, w_start + i - 1, fmt_u16(v))
            end
        elseif res_ok then
            kind = "响应"
            local data = pdu:sub(3)
            local count = res_bc // 2
            lines[#lines + 1] = string.format("  字节数: %d", res_bc)
            lines[#lines + 1] = "  读寄存器值:"
            for i = 0, count - 1 do
                local v = u16(data, i * 2 + 1)
                lines[#lines + 1] = string.format("    #%d: %s", i, fmt_u16(v))
            end
        else
            fail("读/写多个寄存器帧长度或字段不合法（PDU 长度=%d）", #pdu)
        end

    elseif func == 0x18 then
        if #pdu == 3 then
            kind = "请求"
            lines[#lines + 1] = "  FIFO 指针地址: " .. fmt_addr(u16(pdu, 2))
        else
            kind = "响应"
            if #pdu < 5 then fail("读 FIFO 队列响应长度不足（至少 5 字节），实际 %d 字节", #pdu) end
            local bc, count = u16(pdu, 2), u16(pdu, 4)
            if count > 31 then fail("FIFO 队列的寄存器数量必须在 0..31，实际 %d", count) end
            if #pdu ~= 5 + count * 2 then
                fail("FIFO 响应长度与队列数量不符：数量=%d，PDU 长度=%d", count, #pdu)
            end
            if bc ~= 2 + count * 2 then
                fail("FIFO 响应的字节数字段应为 %d，实际 %d", 2 + count * 2, bc)
            end
            lines[#lines + 1] = string.format("  字节数: %d", bc)
            lines[#lines + 1] = string.format("  FIFO 寄存器数量: %d", count)
            if count > 0 then
                lines[#lines + 1] = "  寄存器值:"
                for i = 0, count - 1 do
                    local v = u16(pdu, 6 + i * 2)
                    lines[#lines + 1] = string.format("    #%d: %s", i, fmt_u16(v))
                end
            else
                lines[#lines + 1] = "  寄存器值: （队列为空）"
            end
        end

    elseif func == 0x2B then
        if #pdu < 2 then fail("封装接口传输帧长度不足（至少 2 字节），实际 %d 字节", #pdu) end
        local mei = pdu:byte(2)
        if mei == 0x0E then
            if #pdu == 4 then
                kind = "请求"
                local code, obj = pdu:byte(3), pdu:byte(4)
                lines[#lines + 1] = string.format("  MEI 类型: 0x0E 读设备标识 (Read Device Identification)")
                lines[#lines + 1] = string.format("  读取代码: 0x%02X %s", code, READ_DEV_CODE[code] or "未知读取代码")
                lines[#lines + 1] = string.format("  起始对象 ID: 0x%02X %s", obj, dev_id_name(obj))
            else
                kind = "响应"
                if #pdu < 7 then fail("读设备标识响应长度不足（至少 7 字节），实际 %d 字节", #pdu) end
                local code, conf, more, next_id, num = pdu:byte(3), pdu:byte(4), pdu:byte(5), pdu:byte(6), pdu:byte(7)
                if more ~= 0 and more ~= 1 then fail("More Follows 字段非法：0x%02X", more) end
                lines[#lines + 1] = "  MEI 类型: 0x0E 读设备标识 (Read Device Identification)"
                lines[#lines + 1] = string.format("  读取代码: 0x%02X %s", code, READ_DEV_CODE[code] or "未知读取代码")
                lines[#lines + 1] = string.format("  一致性等级: 0x%02X %s", conf, CONFORMITY[conf] or "未知等级")
                lines[#lines + 1] = string.format("  还有后续: %s", more == 1 and "是 (1)" or "否 (0)")
                lines[#lines + 1] = string.format("  下一个对象 ID: 0x%02X %s", next_id, dev_id_name(next_id))
                lines[#lines + 1] = string.format("  对象数量: %d", num)
                local pos = 8
                for i = 0, num - 1 do
                    if pos + 1 > #pdu then fail("设备标识对象数量与数据长度不符（第 %d 个对象缺失）", i) end
                    local oid, olen = pdu:byte(pos), pdu:byte(pos + 1)
                    if pos + 1 + olen > #pdu then
                        fail("设备标识对象 %s 的长度 %d 超出帧范围", dev_id_name(oid), olen)
                    end
                    local val = pdu:sub(pos + 2, pos + 1 + olen)
                    lines[#lines + 1] = string.format("    对象[%d] 0x%02X %s: \"%s\"", i, oid, dev_id_name(oid), printable(val))
                    pos = pos + 2 + olen
                end
                if pos ~= #pdu + 1 then
                    fail("设备标识响应尾部的多余字节数：%d", #pdu - pos + 1)
                end
            end
        else
            kind = "请求/响应"
            lines[#lines + 1] = string.format("  MEI 类型: 0x%02X", mei)
            local data = pdu:sub(3)
            lines[#lines + 1] = string.format("  数据: %s (%d 字节)", #data > 0 and hex_bytes(data) or "（无）", #data)
        end

    else
        -- 未识别的功能码：保留原始数据，仍完整显示帧头和功能码
        kind = "请求/响应"
        local data = pdu:sub(2)
        lines[#lines + 1] = string.format("  数据: %s (%d 字节)", #data > 0 and hex_bytes(data) or "（无）", #data)
    end

    return { func = func, name = name, en = en, kind = kind, lines = lines }
end

-- ============================================================================
--  CRC16 / 帧切分
-- ============================================================================
local function crc_update(crc, b)
    crc = crc ~ b
    for _ = 1, 8 do
        if crc & 1 ~= 0 then
            crc = (crc >> 1) ~ 0xA001
        else
            crc = crc >> 1
        end
    end
    return crc & 0xFFFF
end

local function crc16(data)
    local crc = 0xFFFF
    for i = 1, #data do crc = crc_update(crc, data:byte(i)) end
    return crc
end
modbus.crc16 = crc16

-- 按 CRC16 定位 RTU 帧边界（支持连续多帧）。返回帧数组或 nil, 错误。
local function parse_rtu_frames(raw)
    local frames = {}
    local pos, n = 1, #raw
    while pos <= n do
        if n - pos + 1 < 4 then
            return nil, string.format("Modbus RTU 第 %d 字节起剩余数据不足一帧（至少 4 字节）", pos)
        end
        local found, pdu_err = nil, nil
        -- CRC16 覆盖从站地址 + PDU（不含帧尾 2 字节 CRC）。
        local crc = crc_update(0xFFFF, raw:byte(pos))
        for p = pos + 1, n - 2 do
            crc = crc_update(crc, raw:byte(p))
            local wire = raw:byte(p + 1) + raw:byte(p + 2) * 256
            if wire == crc then
                local pdu = raw:sub(pos + 1, p)
                local ok, info = pcall(decode_pdu, pdu)
                if ok then
                    found = { last = p + 2, slave = raw:byte(pos), crc = crc, info = info, pdu = pdu }
                    break
                elseif not pdu_err then
                    pdu_err = tostring(info)
                end
            end
        end
        if not found then
            if pdu_err then return nil, pdu_err end
            local expected = crc16(raw:sub(pos, n - 2))
            local actual = raw:byte(n - 1) + raw:byte(n) * 256
            return nil, string.format("Modbus RTU CRC16 校验失败（计算值 0x%04X，帧尾 0x%04X）", expected, actual)
        end
        frames[#frames + 1] = found
        pos = found.last + 1
    end
    if #frames == 0 then return nil, "没有可解析的 Modbus 帧" end
    return frames
end

-- 按 MBAP 长度切分 TCP 帧（支持连续多帧）。出错抛 error，由调用方 pcall。
local function parse_tcp_frames(raw)
    local frames = {}
    local pos, n = 1, #raw
    while pos <= n do
        if n - pos + 1 < 8 then
            fail("Modbus TCP 帧长度不足（至少 8 字节），实际剩余 %d 字节", n - pos + 1)
        end
        local txn, proto = u16(raw, pos), u16(raw, pos + 2)
        if proto ~= 0 then fail("MBAP 协议标识不是 0x0000（实际 0x%04X）", proto) end
        local len = u16(raw, pos + 4)
        local unit = raw:byte(pos + 6)
        if len < 2 then fail("MBAP 长度字段非法（%d）", len) end
        local total = 6 + len
        if pos + total - 1 > n then
            fail("Modbus TCP 帧长度不足：MBAP 长度=%d，需要 %d 字节，实际剩余 %d 字节",
                len, total, n - pos + 1)
        end
        local pdu = raw:sub(pos + 7, pos + total - 1)
        frames[#frames + 1] = { txn = txn, proto = proto, len = len, unit = unit, info = decode_pdu(pdu), pdu = pdu }
        pos = pos + total
    end
    if #frames == 0 then return nil, "没有可解析的 Modbus 帧" end
    return frames
end

-- 解析原始字节串：返回 "rtu"/"tcp", 帧数组；失败返回 nil, 错误原因。
function modbus.parse(raw)
    if type(raw) ~= "string" or #raw == 0 then return nil, "Modbus 数据是空的" end
    local rf, rerr = parse_rtu_frames(raw)
    if rf then return "rtu", rf end

    local ok, tf, terr = pcall(parse_tcp_frames, raw)
    if ok and tf then return "tcp", tf end
    if not ok then terr = tostring(tf) end

    -- 两者都失败时，优先返回更贴合输入形态的错误原因。
    local looks_rtu = false
    if #raw >= 4 then
        local addr, fc = raw:byte(1), raw:byte(2)
        if addr >= 1 and addr <= 247 then
            local base = fc & 0x7F
            if FUNC_NAMES[base] or (fc & 0x80 ~= 0 and base ~= 0) then looks_rtu = true end
        end
    end
    if looks_rtu then return nil, rerr end
    local looks_tcp = #raw >= 8 and raw:byte(3) == 0 and raw:byte(4) == 0
    if looks_tcp and terr then return nil, terr end
    return nil, rerr or terr
end

-- ============================================================================
--  文本格式化
-- ============================================================================
local function format_info(info)
    local out = {}
    local desc = string.format("操作: 0x%02X %s", info.func, info.name)
    if info.en then desc = desc .. " (" .. info.en .. ")" end
    if info.kind and info.kind ~= "" then desc = desc .. " [" .. info.kind .. "]" end
    out[#out + 1] = desc
    for i = 1, #info.lines do out[#out + 1] = info.lines[i] end
    return table.concat(out, "\n")
end

local function format_frame(kind, fr)
    local head
    if kind == "rtu" then
        head = string.format("Modbus RTU | 从站地址: %d (0x%02X) | CRC16: 0x%04X (校验正确)",
            fr.slave, fr.slave, fr.crc)
    else
        head = string.format("Modbus TCP | 事务 ID: 0x%04X (%d) | 协议 ID: 0x%04X (Modbus) | 长度: %d | 单元 ID: %d (0x%02X)",
            fr.txn, fr.txn, fr.proto, fr.len, fr.unit, fr.unit)
    end
    return head .. "\n" .. format_info(fr.info)
end

-- 原始字节串 → 解析文本；失败返回 nil, 原因。
function modbus.format(raw)
    local kind, frames = modbus.parse(raw)
    if not kind then return nil, frames end
    local parts = {}
    for i = 1, #frames do
        local ft = format_frame(kind, frames[i])
        if #frames > 1 then
            ft = string.format("--- 第 %d/%d 帧 ---\n%s", i, #frames, ft)
        end
        parts[#parts + 1] = ft
    end
    return table.concat(parts, "\n\n")
end

-- 十六进制文本 → 解析文本（出错返回错误说明字符串），供控制台/脚本直接调用。
function modbus.parse_hex(hex)
    if type(hex) ~= "string" then return "十六进制输入不是字符串" end
    local s = hex:gsub("%s+", "")
    if s == "" then return "十六进制输入是空的" end
    if #s % 2 ~= 0 then return string.format("十六进制位数为奇数（%d 位）", #s) end
    local bad = s:find("[^0-9a-fA-F]")
    if bad then return string.format("第 %d 个字符不是十六进制：%q", bad, s:sub(bad, bad)) end
    local raw = s:gsub("%x%x", function(h) return string.char(tonumber(h, 16)) end)
    local text, err = modbus.format(raw)
    if not text then return err end
    return text
end

local function load_hexbase()
    local ok, hb = pcall(require, "hexbase")
    if ok and type(hb) == "table" and type(hb.decode) == "function" then
        return hb, nil
    end
    return nil, tostring(hb)
end

-- 标注插件入口：菜单「通用协议解析/Modbus解析」。
-- input 是选中文本，返回 解析文本, 区间数组；失败返回 nil, 原因。
function modbus.annotate_modbus(input, params)
    local text = tostring(input or "")
    if text:gsub("%s+", "") == "" then return nil, "选中的文本是空的" end
    local hb, herr = load_hexbase()
    if not hb then return nil, "无法加载 hexbase 模块：" .. tostring(herr) end
    local raw, ranges, derr = hb.decode(text)
    if not raw then
        return nil, tostring(derr or "选中的文本里没有合法的十六进制数据")
    end
    local ok, res = pcall(modbus.format, raw)
    if not ok then return nil, tostring(res) end
    if not res then return nil, "Modbus 解析失败" end
    return res, ranges
end

return modbus
