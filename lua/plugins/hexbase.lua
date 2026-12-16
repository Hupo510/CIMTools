-- ============================================================================
--  hexbase.lua —— 从日志 / 选区文本里提取十六进制字节流 + 标注区间
-- ----------------------------------------------------------------------------
--  为什么单独一份：日志和 GAgent 报文里的 Hex 往往不是"干净的一段字符串"，
--  而是每行前面带各种前缀（例：`[15:26:48.177] 49 53 44 ...`、`[16:01:17.595]`
--  多行续帧、或第一行没前缀后面几行有前缀）。这里不写死某一种前缀格式，而是
--  按"空白/逗号/分号"切字段，只认**整个字段都是合法 Hex** 的字段，其余前缀、
--  说明文字、时间戳等自然被剔除；得到的字节按原顺序拼接，同时记录每段连续
--  合法 Hex 在原文里的坐标，正好就是 annotate 插件第二返回值要的区间数组
--  `[[起始偏移, 长度], ...]`（字节偏移、0 基）。
--
--  认哪些字段（字段 = 空白/`,`/`;` 之间的一段）
--
--    · 49、FF、0a       —— 两位十六进制 → 1 字节
--    · 150a、1c0000...  —— 任意偶数位十六进制（≥2 位）→ 每两位 1 字节
--    · 0x49、0X150a     —— 带 0x/0X 前缀，规则同上
--
--    一个字段里只要混了别的字符（`[15:26:48.177]`、`16:01:17.595`、`2026-12-16`、
--    `INFO`、`RX:` 等）就整个跳过，不会从时间戳的数字里抠出 15/26/48 来当数据；
--    奇数位的字段（`177`、`abc`）也跳过，不做半字节猜测。
--
--  区间怎么合并
--
--    同一行里相邻的合法字段（中间只隔空格/Tab/`,`/`;`）合并成一个区间——波浪线
--    连续画在整段 Hex 数据下（含词间空格），不会每个字节断一下；遇到换行或任何
--    非 Hex 文字/前缀就断开，所以前缀和时间戳不会被波浪线覆盖。超过标注上限
--    256 段时自动把间隔最小的相邻区间合并，保证返回值始终能被宿主接受。
--
--  用法
--
--    local hexbase = dofile("hexbase.lua")      -- 与 datapoint.lua 同目录
--    local raw, ranges, err = hexbase.decode(text)
--    -- raw    : 二进制字节串（一个合法字节都没有时为 nil）
--    -- ranges : { { offset0, length }, ... }，相对原 text 的字节坐标
--    -- err    : 失败原因（仅 raw == nil 时非 nil）
--
--    local raw, err = hexbase.to_bytes(text)    -- 只取字节串的简写
-- ============================================================================

local hexbase = {}

local MAX_RANGES = 256
hexbase.MAX_RANGES = MAX_RANGES

local function is_delim(b)
    return b == 32 or b == 9 or b == 10 or b == 13   -- 空格 Tab LF CR
        or b == 44 or b == 59                         -- , ;
end

local function is_hex_byte(b)
    return (b >= 48 and b <= 57)                      -- 0-9
        or (b >= 65 and b <= 70)                      -- A-F
        or (b >= 97 and b <= 102)                     -- a-f
end

-- 把字段 text[a..b]（1 基闭区间）解成字节表；不是合法 Hex 字段返回 nil。
local function decode_field(s, a, b)
    local len = b - a + 1
    local ds, dl = a, len
    local b0, b1 = s:byte(a), s:byte(a + 1)
    if len >= 4 and b0 == 48 and (b1 == 120 or b1 == 88) then   -- 0x / 0X
        ds, dl = a + 2, len - 2
    end
    if dl < 2 or dl % 2 ~= 0 then return nil end
    for k = 0, dl - 1 do
        if not is_hex_byte(s:byte(ds + k)) then return nil end
    end
    local out = {}
    for k = 0, dl - 2, 2 do
        out[#out + 1] = string.char(tonumber(s:sub(ds + k, ds + k + 1), 16))
    end
    return out
end

-- 区间超过 256 段时，反复合并间隔最小的相邻区间（保留"只标 Hex"的整体效果，
-- 又不会让宿主因"标记区间过多"直接拒绝整张卡片）。
local function squash_ranges(ranges)
    while #ranges > MAX_RANGES do
        local best, best_gap = 1, math.huge
        for k = 1, #ranges - 1 do
            local gap = ranges[k + 1][1] - (ranges[k][1] + ranges[k][2])
            if gap < best_gap then best_gap, best = gap, k end
        end
        local r1, r2 = ranges[best], ranges[best + 1]
        r1[2] = (r2[1] + r2[2]) - r1[1]
        table.remove(ranges, best + 1)
    end
end

-- 解析文本：
--   返回 字节串, 区间数组, 错误信息
--   成功时错误信息为 nil；没找到任何合法 Hex 时返回 nil, {}, 原因。
function hexbase.decode(text)
    if type(text) ~= "string" then
        if text == nil then return nil, {}, "输入是空的" end
        text = tostring(text)
    end
    local n = #text
    if n == 0 then return nil, {}, "输入是空的" end

    local parts = {}
    local ranges = {}
    local last_stop = nil          -- 上一个合法字段的结束位置（1 基，含）
    local i = 1
    while i <= n do
        local b = text:byte(i)
        if is_delim(b) then
            i = i + 1
        else
            local j = i
            while j <= n and not is_delim(text:byte(j)) do j = j + 1 end
            local bytes = decode_field(text, i, j - 1)
            if bytes then
                for k = 1, #bytes do parts[#parts + 1] = bytes[k] end
                local start1, stop1 = i, j - 1
                if last_stop then
                    local gap = text:sub(last_stop + 1, start1 - 1)
                    if gap:match("^[ \t,;]*$") then
                        local r = ranges[#ranges]
                        r[2] = stop1 - r[1]
                    else
                        ranges[#ranges + 1] = { start1 - 1, stop1 - start1 + 1 }
                    end
                else
                    ranges[#ranges + 1] = { start1 - 1, stop1 - start1 + 1 }
                end
                last_stop = stop1
            end
            i = j
        end
    end

    if #parts == 0 then
        return nil, {}, "没有找到合法的十六进制数据"
    end
    squash_ranges(ranges)
    return table.concat(parts), ranges, nil
end

-- 只取字节串的简写（不关心区间时用）。
function hexbase.to_bytes(text)
    local raw, _, err = hexbase.decode(text)
    return raw, err
end

return hexbase
