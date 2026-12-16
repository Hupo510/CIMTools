-- ==LuaPlugin==
-- @name 时间戳转日期
-- @version 1.0
-- @author Hupo
-- @description 把选中的 Unix 时间戳（9~10 位秒 / 11~13 位毫秒自动判断）按时区格式化为日期时间
-- @namespace timestamp.plugin
-- @type annotate
-- @menu:annotate "字符串格式转换/时间戳转日期":"annotate_timestamp"
-- @param:timezone enum:Asia/Shanghai,Asia/Tokyo,Asia/Singapore,Europe/London,America/New_York,America/Los_Angeles,UTC default=Asia/Shanghai 时区
-- ==/LuaPlugin==
-- ============================================================================
--  timestamp.lua —— 时间戳转日期标注插件
-- ----------------------------------------------------------------------------
--  选中日志里的 Unix 时间戳（可混在其它文字中），右键"标注"→「字符串格式转换 →
--  时间戳转日期」，把每个可识别的整数时间戳替换成
--        %Y-%m-%d %H:%M:%S          （秒单位，例 1797390023 → 2026-12-16 11:00:23）
--        %Y-%m-%d %H:%M:%S.mmm      （毫秒单位，例 1797390023123 → 2026-12-16 11:00:23.123）
--  其余文字原样保留；返回 文本, 区间数组（波浪线标在原时间戳数字下）。
--
--  单位自动判断（按数字位数，纯数字字段才认）
--        9~10 位  → 秒
--        11~13 位 → 毫秒（余数即毫秒位，补三位 .mmm）
--        其它位数 / 含非数字的片段原样保留，不当作时间戳
--
--  时区
--    @param timezone 在"设置 → 插件参数…"里配置（普通参数，存 plugins.json），
--    默认为 Asia/Shanghai（北京时间，UTC+8）。可选：
--        Asia/Shanghai      UTC+8（无夏令时，默认）
--        Asia/Tokyo         UTC+9（无夏令时）
--        Asia/Singapore     UTC+8（无夏令时）
--        Europe/London      UTC+0 / 夏令时 UTC+1
--        America/New_York   UTC-5 / 夏令时 UTC-4
--        America/Los_Angeles UTC-8 / 夏令时 UTC-7
--        UTC                UTC+0
--    伦敦/纽约/洛杉矶按 IANA 规则换算夏令时：欧洲 3 月最后一个周日 01:00 UTC
--    到 10 月最后一个周日 01:00 UTC；美国 3 月第二个周日 02:00 当地标准时间到
--    11 月第一个周日 02:00 当地夏令时。
--
--  模块用法
--        local ts = require("timestamp")
--        ts.format(1797390023, "Asia/Shanghai")          --> "2026-12-16 11:00:23"
--        ts.format(1797390023123, "Asia/Shanghai")       --> "2026-12-16 11:00:23.123"
--        local out, ranges, err = ts.convert_text(text, timezone)
--        ts.annotate_timestamp(text, { timezone = "Asia/Shanghai" })  -- 标注入口
-- ============================================================================

local timestamp = {}

local DEFAULT_TZ = "Asia/Shanghai"
local MAX_RANGES = 256

local MDAY = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }

local function days_in_month(y, m)
    if m == 2 and ((y % 4 == 0 and y % 100 ~= 0) or y % 400 == 0) then return 29 end
    return MDAY[m]
end

-- 公历日期 → 距 1970-01-01 的天数（Howard Hinnant days_from_civil，仅用于算星期）。
local function days_from_civil(y, m, d)
    if m <= 2 then y = y - 1 end
    local era = y // 400
    local yoe = y - era * 400
    local mp = (m + 9) % 12
    local doy = (153 * mp + 2) // 5 + d - 1
    local doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
    return era * 146097 + doe - 719468
end

-- 星期（0 = 周日，…，6 = 周六）。
local function weekday_sun0(y, m, d)
    return (days_from_civil(y, m, d) + 4) % 7
end

local function nth_sunday(y, m, n)
    local first = 1 + (7 - weekday_sun0(y, m, 1)) % 7
    return first + 7 * (n - 1)
end

local function last_sunday(y, m)
    local d = days_in_month(y, m)
    return d - weekday_sun0(y, m, d)
end

local function day_start_utc(y, m, d)
    return days_from_civil(y, m, d) * 86400
end

local ZONES = {
    ["Asia/Shanghai"]      = { kind = "fixed", offset = 8 * 3600 },
    ["Asia/Tokyo"]         = { kind = "fixed", offset = 9 * 3600 },
    ["Asia/Singapore"]     = { kind = "fixed", offset = 8 * 3600 },
    ["Europe/London"]      = { kind = "eu", std = 0, dst = 3600 },
    ["America/New_York"]   = { kind = "us", std = -5 * 3600, dst = -4 * 3600 },
    ["America/Los_Angeles"] = { kind = "us", std = -8 * 3600, dst = -7 * 3600 },
    ["UTC"]                = { kind = "fixed", offset = 0 },
}

-- 某时刻（UTC 秒）在指定时区相对 UTC 的偏移秒数。
local function zone_offset(zone, t)
    if zone.kind == "fixed" then return zone.offset end
    local y = os.date("!*t", t + zone.std).year
    if zone.kind == "eu" then
        local s = day_start_utc(y, 3, last_sunday(y, 3)) + 3600
        local e = day_start_utc(y, 10, last_sunday(y, 10)) + 3600
        if t >= s and t < e then return zone.dst end
        return zone.std
    end
    -- 美国：3 月第 2 个周日 02:00 当地标准时间 → 夏令时；
    --       11 月第 1 个周日 02:00 当地夏令时 → 标准时间。
    local s = day_start_utc(y, 3, nth_sunday(y, 3, 2)) + 2 * 3600 - zone.std
    local e = day_start_utc(y, 11, nth_sunday(y, 11, 1)) + 2 * 3600 - zone.dst
    if t >= s and t < e then return zone.dst end
    return zone.std
end

local function resolve_zone(name)
    if name == nil or name == "" then
        return ZONES[DEFAULT_TZ], DEFAULT_TZ
    end
    local zone = ZONES[name]
    if not zone then
        return nil, "未知的时区：" .. tostring(name)
    end
    return zone, name
end

local function format_parts(sec, ms, is_ms, zone)
    local off = zone_offset(zone, sec)
    local tm = os.date("!*t", sec + off)
    local s = string.format("%04d-%02d-%02d %02d:%02d:%02d",
        tm.year, tm.month, tm.day, tm.hour, tm.min, tm.sec)
    if is_ms then
        s = string.format("%s.%03d", s, ms)
    end
    return s
end

-- 按位数判断单位：9~10 位秒，11~13 位毫秒；不合法返回 nil, 原因。
local function classify(digits, timezone)
    local len = #digits
    if len < 9 or len > 13 then
        return nil, "不是可识别的时间戳（9~10 位秒 / 11~13 位毫秒）"
    end
    local n = tonumber(digits)
    if not n then return nil, "不是合法的整数时间戳" end
    local zone, zerr = resolve_zone(timezone)
    if not zone then return nil, zerr end
    if len <= 10 then
        return format_parts(n, 0, false, zone)
    end
    return format_parts(n // 1000, n % 1000, true, zone)
end

-- 单个时间戳（数字或纯数字字符串）→ 格式化文本, 错误。
function timestamp.format(value, timezone)
    local s
    if type(value) == "number" then
        if value ~= value or value == math.huge or value == -math.huge or
           value < 0 or value ~= math.floor(value) then
            return nil, "不是合法的整数时间戳"
        end
        s = string.format("%.0f", value)
    else
        s = tostring(value or "")
    end
    s = s:match("^%s*(%d+)%s*$")
    if not s then return nil, "不是合法的整数时间戳" end
    return classify(s, timezone)
end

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

-- 转换文本中所有可识别的时间戳，保留其余文字。
-- 返回 结果文本, 区间数组, 错误；失败时 结果文本为 nil、区间为空表。
function timestamp.convert_text(text, timezone)
    if type(text) ~= "string" then
        if text == nil then text = "" else text = tostring(text) end
    end
    if text:gsub("%s+", "") == "" then
        return nil, {}, "选中的文本是空的"
    end
    local zone, zerr = resolve_zone(timezone)
    if not zone then return nil, {}, zerr end

    local out = {}
    local ranges = {}
    local count = 0
    local last = 1
    local pos = 1
    local n = #text
    while pos <= n do
        local s, e = text:find("%d+", pos)
        if not s then break end
        local digits = text:sub(s, e)
        local len = #digits
        if len >= 9 and len <= 13 then
            local num = tonumber(digits)
            local is_ms = len >= 11
            local sec, ms = num, 0
            if is_ms then sec, ms = num // 1000, num % 1000 end
            if s > last then out[#out + 1] = text:sub(last, s - 1) end
            out[#out + 1] = format_parts(sec, ms, is_ms, zone)
            ranges[#ranges + 1] = { s - 1, e - s + 1 }
            last = e + 1
            count = count + 1
        end
        pos = e + 1
    end
    if count == 0 then
        return nil, {}, "没有找到可转换的时间戳（9~10 位按秒，11~13 位按毫秒）"
    end
    if last <= n then out[#out + 1] = text:sub(last, n) end
    squash_ranges(ranges)
    return table.concat(out), ranges, nil
end

-- 标注插件入口：菜单「字符串格式转换/时间戳转日期」。
function timestamp.annotate_timestamp(input, params)
    local tz = params and params.timezone or DEFAULT_TZ
    return timestamp.convert_text(input, tz)
end

return timestamp
