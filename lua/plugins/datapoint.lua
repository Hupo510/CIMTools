-- ==LuaPlugin==
-- @name 数据点解析
-- @version 1.1
-- @author Hupo
-- @description 按接口域名与产品 Key 拉取数据点定义，把选中的十六进制数据解析为 JSON
-- @namespace datapoint.plugin
-- @type annotate
-- @menu:annotate "GAgent解析/解析数据点":"annotate_datapoint"
-- @param:api enum:api.gizwits.com,euapi.gizwits.com,usapi.gizwits.com,api2.iotsdk.com temp 接口域名
-- @param:pk str temp 产品 Key
-- ==/LuaPlugin==

-- ============================================================================
--  datapoint.lua —— 数据点解析插件
-- ----------------------------------------------------------------------------
--  从 Gagent_Debugger 的 app/datapointproess.cpp 移植（dataPointStandardControl
--  / dataPointVar_lenControl 两条解析路径）。原来那两个函数是往 QTableWidget
--  的控件里填值，这里换成往一张 Lua 表里填：**key 是数据点的 name，value 是
--  解析出来的值**，json.encode 一下就是接口要的 JSON 对象。
--
--  怎么用
--
--    1) 命令行（终端页里直接跑）：
--
--         lua plugins/datapoint.lua api.gizwits.com 9cbf01b8ee7d4bfabb743401e17d3453 1c0000...
--
--       三个参数依次是 api / pk / data，跑完打出一段 JSON。定长产品可以直接给
--       "数据段"（不带 attr_flags），比如：
--
--         lua plugins/datapoint.lua api.gizwits.com d8bae5a42f5f49a0ae661a67dfd082b9 150a
--         → {"Power":1,"Mode":"抽湿","WindSpeed":"中速","Temp":27}
--
--    2) 当模块用（自己脚本里解析一帧）：
--
--         local dir = (os.getenv("LOCALAPPDATA") or "") .. "\\CIMTools\\script"
--         local dp  = dofile(dir .. "\\plugins\\datapoint.lua")
--         sys.task(function()
--           local obj, err = dp.query("api.gizwits.com", pk, hex)
--           if not obj then print(err); return end
--           print(json.encode(obj))
--         end)
--
--       为什么不用相对路径：`dofile` 走的是**进程的工作目录**，不是终端里的当前
--       目录（那个是虚拟的，只有 `lua <文件>` 这类命令走它）。从桌面图标启动时
--       进程 cwd 是安装目录，`dofile("plugins/datapoint.lua")` 会报
--       "No such file or directory"。
--
--       已经拿到定义表的话可以省掉网络：dp.decode(defs, 原始字节)。
--
--  data 从哪开始
--
--    协议帧是 `action | attr_flags | 数据`。这里要的是**从 attr_flags 开始**的
--    那一段（GAgent 报文里 action 在第 8 字节，取数据点时通常已经切掉了）。
--    带上 action 也能用：变长认 0x11~0x14、定长认 0x01~0x04，判据是"切掉这
--    1 字节之后长度正好对得上"，见 choose_base。
--
--  两种协议
--
--    var_len（变长，本插件的主力）：attr_flags 覆盖**全部**数据点，只有置位的
--      点才出现在数据区里；位类型点先按定义顺序连续排，字节类型点接在后面。
--      位域长度 = 置位的位类型点的 len 之和，向上取整到字节。
--
--    standard（定长）：attr_flags 只覆盖**可写**点（status_writable），位域长度
--      由全部可写位类型点的 len 之和固定决定（跟这一帧带了哪些无关），
--      byte_offset 是相对 attr_flags 之后的绝对偏移。
--      定长协议里只读/报警/故障三组没有单独的 flags，C++ 那边也只在写操作里
--      解析可写点，这里保持一致：**只解析 status_writable**。
--
--      因为布局是固定的，定长帧有三种切法（见 pick_standard）：
--        · action | attr_flags | 数据   —— GAgent 报文原样（0x01~0x04 开头）
--        · attr_flags | 数据           —— 已经切掉 action
--        · 数据                        —— 连 attr_flags 都切掉了，**可写点全在**
--      第三种是这次补的：`150a` 这种两字节的短帧就是"位域 1 字节 + Temp 1 字节"，
--      前面既没有 action 也没有 flags。定长协议本来就不需要 flags 判断带没带点
--      （固定布局，一个不缺），所以没有 flags 时按"全部可写点都在"解析。
--
--  值的形状（跟调试器界面上看到的一致）
--
--    bool    → 1 / 0（不是 true/false：原实现就是个开关，JSON 里 1 更直观）
--    enum    → 枚举字符串（索引越界时退回数字）
--    uintN   → ratio * 原始值 + addition（小数按 ratio/addition 的位数收尾）
--    binary  → 小写十六进制字符串
--
--  没做的（原实现也没做，先留着）
--
--    · 定长协议里只读 / 报警 / 故障三组点的解析（它们没有各自的 flags，
--      要按 upload 的拼装顺序反推，没有真实样本不敢猜）；
--    · int8 / int16 / int32（只有 uint 那条路；要加就照 uint 的读法再做一次
--      二进制补码符号扩展）；
--    · 透传（protocolType = custom）——没有数据点结构，直接返回错误。
--
--  失败怎么返回
--
--    所有函数都是 `值, 错误信息` 两个返回值，不抛异常（json / http 自己的
--    异常只在 fetch 里被 pcall 接住）。错误信息是给人看的中文，可以直接 print。
-- ============================================================================

local datapoint = {}

-- ===========================================================================
--  一、字节工具（对应 giztool 里的那几个静态方法）
-- ===========================================================================

-- 向上取整到字节
local function ceil8(bits) return (bits + 7) // 8 end

-- 反转一段字节：等价于 C++ 的 ByteArrayInverted，作用是把大端字节序翻成小端。
-- pos 是 1 基，调用前都已经算过长度，这里不再判越界。
local function rev(s, pos, len)
    if len <= 0 then return "" end
    return s:sub(pos, pos + len - 1):reverse()
end

-- 取某字节的某一位。越界按 0：短帧不该炸，缺的部分本来就没数据。
local function bit_at(s, byte1, bit)
    local b = s:byte(byte1)
    if not b then return 0 end
    return (b >> bit) & 1
end

-- 从 firstByte1 的第 bitoff 位开始读 len 位，低位在前（协议就是这么排的）。
-- 等价于 C++ 的 `(ValueByte & bitToInt(bitoff%8, len)) >> (bitoff%8)`，
-- 但能跨任意字节边界，不受 mask 只有 32 位的影响。
local function bit_field(s, firstByte1, bitoff, len)
    local v = 0
    for i = 0, len - 1 do
        local p = bitoff + i
        if bit_at(s, firstByte1 + p // 8, p % 8) == 1 then
            v = v | (1 << i)
        end
    end
    return v
end

-- 大端无符号整数（网络序，和 QByteArray::toHex().toInt(0,16) 一个意思）
local function be_uint(s, pos, len)
    local v = 0
    for i = 0, len - 1 do
        v = (v << 8) | (s:byte(pos + i) or 0)
    end
    return v
end

-- 一段字节的小写 hex
local function hex_at(s, pos, len)
    local t = {}
    for i = 0, len - 1 do
        t[i + 1] = string.format("%02x", s:byte(pos + i) or 0)
    end
    return table.concat(t)
end

-- attr_flags 的第 i 位（i 从 0 起）。flags 已经翻转过，所以第 i 个数据点就在
-- 第 i//8 个字节的第 i%8 位——和 C++ 的 `attr_flagsArray.at(bitCnt/8) & (1<<(bitCnt%8))` 一致。
local function flag_set(flags, i)
    local b = flags:byte(i // 8 + 1)
    return b ~= nil and (b >> (i % 8)) & 1 == 1
end

-- 把 "1C 00 09 A5" / "0x1c,0x00" 这类文本解成字节串。比 bytes.fromhex 宽松一点，
-- 但同样不猜：位数是奇数、或者混进非十六进制字符都报错并指出位置。
local function from_hex(text)
    local s = tostring(text):gsub("[%s:,%-_]", ""):gsub("0[xX]", "")
    if #s % 2 ~= 0 then
        return nil, string.format("十六进制位数是奇数（%d 位）", #s)
    end
    local bad = s:find("[^%x]")
    if bad then
        return nil, string.format("第 %d 个字符不是十六进制：%q", bad, s:sub(bad, bad))
    end
    return (s:gsub("%x%x", function(h) return string.char(tonumber(h, 16)) end))
end

-- ===========================================================================
--  二、定义表
-- ===========================================================================

-- 把接口返回的 entities[].attrs[] 摊平成一张按原顺序排列的点表。
-- **顺序不能动**：变长协议里位/字节偏移就是按这个顺序累加出来的。
local function normalize(doc)
    local defs = { protocol = doc.protocolType or "", points = {} }
    for _, ent in ipairs(doc.entities or {}) do
        for _, a in ipairs(ent.attrs or {}) do
            local pos = a.position or {}
            local us = a.uint_spec or {}
            defs.points[#defs.points + 1] = {
                name        = a.name or a.display_name or "",
                display     = a.display_name or a.name or "",
                data_type   = a.data_type or "",
                type        = a.type or "",
                unit        = pos.unit or "byte",
                len         = pos.len or 1,
                bit_offset  = pos.bit_offset or 0,
                byte_offset = pos.byte_offset or 0,
                ratio       = us.ratio or 1,
                addition    = us.addition or 0,
                enum        = a.enum,
            }
        end
    end
    return defs
end

-- 小数位数：用来把 0.1*23=2.3000000000000003 这种二进制毛刺收成 2.3。
-- 先按 6 位格式化再去掉尾随 0，免得 0.1 在 double 里那一长串尾数被算成 17 位。
local function decimals(x)
    if math.type(x) ~= "float" or x == math.floor(x) then return 0 end
    local s = string.format("%.6f", x):gsub("0+$", "")
    local dot = s:find(".", 1, true)
    return dot and (#s - dot) or 0
end

-- uint 换算：y = ratio * x + addition。整数就保持整数（JSON 里不会变成 53599.0），
-- 小数按定义里的位数四舍五入。
local function scaled(raw, p)
    local v = raw * p.ratio + p.addition
    if math.type(v) ~= "float" then return v end
    local d = p.decimals
    if d == nil then
        d = math.max(decimals(p.ratio), decimals(p.addition))
        p.decimals = d
    end
    if d > 0 then
        local m = 10 ^ d
        v = math.floor(v * m + 0.5) / m
    end
    if v == math.floor(v) and math.abs(v) < 2 ^ 53 then
        v = math.tointeger(v) or v
    end
    return v
end

-- 枚举值 → 字符串。越界（云端加了值但固件还没同步）就退回数字，不返回 nil，
-- 否则这个点在 JSON 里会整个消失，看起来像"没解析出来"。
local function enum_value(p, idx)
    local list = p.enum
    if list and list[idx + 1] ~= nil then return list[idx + 1] end
    return idx
end

-- ===========================================================================
--  三、变长协议
-- ===========================================================================

-- 各协议的 action 码。判"帧里带没带 action 字节"时先看首字节是不是这些值——
-- 那是固件有意打的标记，比"长度碰巧对上"可信（两种切法同时成立的情况很常见）。
local VARLEN_ACTIONS   = { [0x11] = true, [0x12] = true, [0x13] = true, [0x14] = true }
local STANDARD_ACTIONS = { [0x01] = true, [0x02] = true, [0x03] = true, [0x04] = true }

-- 算这一帧需要多少字节，顺便把 flags 和位域长度带出来。
-- 位域长度只算「置位的位类型点」，这是变长协议的关键：没带的点不占位置。
local function var_len_need(defs, data, base)
    local npts = #defs.points
    local nflag = ceil8(npts)
    if base + nflag > #data then return nil end
    local flags = rev(data, base + 1, nflag)
    local bits, bytes = 0, 0
    for i = 1, npts do
        if flag_set(flags, i - 1) then
            local p = defs.points[i]
            if p.unit == "bit" then bits = bits + p.len else bytes = bytes + p.len end
        end
    end
    return base + nflag + ceil8(bits) + bytes, flags, ceil8(bits)
end

local function parse_var_len(defs, data, base)
    local need, flags, bitbytes = var_len_need(defs, data, base)
    if not need then
        return nil, string.format("数据太短：attr_flags 就要 %d 字节", ceil8(#defs.points))
    end
    if #data < need then
        return nil, string.format("数据长度不足：按定义需要 %d 字节，实际 %d 字节", need, #data)
    end

    local body = base + ceil8(#defs.points) + 1   -- 数据区起点（1 基）
    local bitoff, byteoff = 0, bitbytes
    local out = {}

    for i = 1, #defs.points do
        if flag_set(flags, i - 1) then
            local p = defs.points[i]
            local v
            if p.data_type == "bool" then
                v = bit_at(data, body + bitoff // 8, bitoff % 8)
                bitoff = bitoff + p.len
            elseif p.data_type == "enum" then
                v = enum_value(p, bit_field(data, body, bitoff, p.len))
                bitoff = bitoff + p.len
            elseif p.unit == "byte" and p.data_type:find("uint", 1, true) then
                v = scaled(be_uint(data, body + byteoff, p.len), p)
                byteoff = byteoff + p.len
            elseif p.data_type == "binary" then
                v = hex_at(data, body + byteoff, p.len)
                byteoff = byteoff + p.len
            end
            if v ~= nil then out[p.name] = v end
        end
    end
    return out, nil, need
end

-- ===========================================================================
--  四、定长协议
-- ===========================================================================

-- 可写点个数 + 位域字节数（按全部可写位类型点算，不看这一帧带了哪些）
local function standard_stats(defs)
    local nwrite, bitlen = 0, 0
    for _, p in ipairs(defs.points) do
        if p.type == "status_writable" then
            nwrite = nwrite + 1
            if p.unit == "bit" then bitlen = bitlen + p.len end
        end
    end
    return nwrite, ceil8(bitlen)
end

-- 数据段（attr_flags 之后那一段）的长度。位域在上、字节点按 byte_offset 绝对
-- 定位，所以是"位域字节数"和"最靠后的字节点末尾"**取大**，不是相加。
local function standard_payload_len(defs)
    local _, bitbytes = standard_stats(defs)
    local need = bitbytes
    for _, p in ipairs(defs.points) do
        if p.type == "status_writable" and p.unit == "byte" then
            local e = p.byte_offset + p.len
            if e > need then need = e end
        end
    end
    return need
end

-- 带 attr_flags 的切法：base 是 flags 的起点（0 = 紧贴开头，1 = 前面还有 action）。
-- 返回 总长度, flags(已翻转), 位域字节数, flags 字节数。
local function standard_need(defs, data, base)
    local nwrite, bitbytes = standard_stats(defs)
    local nflag = ceil8(nwrite)
    if base + nflag > #data then return nil end
    local flags = rev(data, base + 1, nflag)
    local need = bitbytes
    local k = 0
    for _, p in ipairs(defs.points) do
        if p.type == "status_writable" then
            local on = flag_set(flags, k)
            k = k + 1
            -- 字节点的 byte_offset 是相对 attr_flags 之后的绝对偏移，
            -- 所以要跟位域长度取最大值，不能相加（原实现就是这样）
            if on and p.unit == "byte" then
                local e = p.byte_offset + p.len
                if e > need then need = e end
            end
        end
    end
    return base + nflag + need, flags, bitbytes, nflag
end

-- 数一下 flags 里置了几位，顺便检查越界位。attr_flags 只覆盖 status_writable
-- 那几个点，第 n 位往上的位必须为 0——置上了说明"这一字节压根不是 flags"
-- （典型就是它其实是位域的第一个字节）。这个检查是区分"纯数据段"和
-- "flags + 数据"的关键：`150a` 的 0x15 有 bit4，而可写点只有 4 个（bit0~3）。
local function flags_info(flags, n)
    local cnt, bad = 0, false
    for i = 0, ceil8(n) * 8 - 1 do
        if flag_set(flags, i) then
            if i < n then cnt = cnt + 1 else bad = true end
        end
    end
    return cnt, not bad
end

-- 定长帧到底怎么切。三种布局都试，**先要"长度正好对上"**，都对不上才退回
-- "够长就行"（尾部多几个填充字节不至于解析错位）：
--
--   ① action | attr_flags | 数据      → base = 1
--   ② attr_flags | 数据              → base = 0
--   ③ 数据（没有 flags，可写点全在）  → flags = nil
--
-- ①② 是 GAgent 报文的真实布局，优先；③ 是调用方把 flags 也切掉的情形。
-- 但两种切法可能**同时**对上（短帧特别容易），这时靠两条判据挑：
--
--   · flags 越界位必须为 0（见 flags_info）——`150a` 的 0x15 有 bit4，直接出局；
--   · flags 一位都没置等于"这一帧什么都没带"，这种空帧没有意义，让给 ③。
--
-- ③ 还必须排在 ①② 的"够长就行"之前，否则纯数据段的短帧会被当成
-- "flags + 更短的数据"错位解析。
local function pick_standard(defs, data)
    local n = #data
    local nwrite = standard_stats(defs)
    local is_action = STANDARD_ACTIONS[data:byte(1) or 0] or false

    local need1, flags1 = standard_need(defs, data, 1)
    local cnt1, ok1 = 0, false
    if flags1 then cnt1, ok1 = flags_info(flags1, nwrite) end

    local need0, flags0 = standard_need(defs, data, 0)
    local cnt0, ok0 = 0, false
    if flags0 then cnt0, ok0 = flags_info(flags0, nwrite) end

    if is_action and need1 == n and ok1 and cnt1 > 0 then
        return { base = 1, need = need1, flags = flags1 }
    end
    if need0 == n and ok0 and cnt0 > 0 then
        return { base = 0, need = need0, flags = flags0 }
    end

    local plen = standard_payload_len(defs)
    if plen == n then
        return { base = 0, need = plen, flags = nil }
    end

    -- 精确匹配都不成立（或者 flags 一位没置）：退回带 flags 的"够长就行"
    if need1 == n and ok1 then return { base = 1, need = need1, flags = flags1 } end
    if need0 == n and ok0 then return { base = 0, need = need0, flags = flags0 } end
    if is_action and ok1 and need1 and need1 <= n then
        return { base = 1, need = need1, flags = flags1 }
    end
    if ok0 and need0 and need0 <= n then
        return { base = 0, need = need0, flags = flags0 }
    end
    return nil
end

-- flags 为 nil 表示"整段就是数据段，没有 attr_flags"：定长布局固定，可写点全在，
-- 于是不做置位判断，位域和字节域都按定义原样读。
local function parse_standard(defs, data, sel)
    local nwrite, bitbytes = standard_stats(defs)
    local nflag = sel.flags and ceil8(nwrite) or 0
    if #data < sel.need then
        return nil, string.format("数据长度不足：按定义需要 %d 字节，实际 %d 字节",
                                  sel.need, #data)
    end

    local body = sel.base + nflag
    -- 位域整段翻转（原实现 bitDataPointArray = ByteArrayInverted(dataPointArray, 0, …)）
    local bits = rev(data, body + 1, bitbytes)
    local k = 0
    local out = {}

    for _, p in ipairs(defs.points) do
        if p.type == "status_writable" then
            local on = (sel.flags == nil) or flag_set(sel.flags, k)
            if on then
                if p.unit == "bit" then
                    if p.data_type == "bool" then
                        out[p.name] = bit_at(bits, p.bit_offset // 8 + 1, p.bit_offset % 8)
                    elseif p.data_type == "enum" then
                        out[p.name] = enum_value(p, bit_field(bits, 1, p.bit_offset, p.len))
                    end
                elseif p.data_type:find("uint", 1, true) then
                    out[p.name] = scaled(be_uint(data, body + p.byte_offset + 1, p.len), p)
                elseif p.data_type == "binary" then
                    out[p.name] = hex_at(data, body + p.byte_offset + 1, p.len)
                end
            end
            k = k + 1
        end
    end
    return out, nil, sel.need
end

-- ===========================================================================
--  五、入口
-- ===========================================================================

-- 帧里到底带没带 action 字节。判据是"长度正好对得上"，而不是猜首字节：
--   · 带 action 的帧，切掉 1 字节之后长度正好等于 need(1)；
--   · 不带的帧，need(0) 正好等于全长。
-- 两种切法都可能"正好对上"（差一个字节的窗口很常见），所以首字节是已知
-- action 时优先按"带了"算（见上面的 VARLEN_ACTIONS）。
-- 都对不上时退回"够长就行"，尾部多几个填充字节不至于解析错位。
local function choose_base(need_fn, defs, data, actions)
    local n = #data
    local is_action = actions[data:byte(1) or 0] or false
    local n1 = need_fn(defs, data, 1)
    if is_action and n1 == n then return 1 end
    local n0 = need_fn(defs, data, 0)
    if n0 == n then return 0 end
    if n1 == n then return 1 end
    if is_action and n1 and n1 <= n then return 1 end
    if n0 and n0 <= n then return 0 end
    return nil
end

-- 原始字节 → 表。defs 是 datapoint.defs() 的返回值。
function datapoint.decode(defs, data)
    if type(defs) ~= "table" or type(defs.points) ~= "table" then
        return nil, "定义表不对（应该用 datapoint.defs / query 拿到的表）"
    end
    if type(data) ~= "string" or #data == 0 then
        return nil, "数据是空的"
    end

    local is_var = defs.protocol == "var_len"
    if not is_var and defs.protocol ~= "standard" then
        -- custom（透传）没有数据点结构，云端只给了个壳
        return nil, string.format("协议类型 %q 没有数据点结构（透传数据自己解）",
                                  tostring(defs.protocol))
    end
    if #defs.points == 0 then
        return nil, "定义里没有数据点"
    end

    if is_var then
        local base = choose_base(var_len_need, defs, data, VARLEN_ACTIONS)
        if not base then
            return nil, string.format("数据太短：%d 字节不够一帧（attr_flags 就要 %d 字节）",
                                      #data, ceil8(#defs.points))
        end
        return parse_var_len(defs, data, base)
    end

    local sel = pick_standard(defs, data)
    if not sel then
        local nwrite, bitbytes = standard_stats(defs)
        return nil, string.format(
            "数据长度对不上：%d 字节。这个产品的定长布局是数据段 %d 字节（位域 %d），" ..
            "加 attr_flags 再 +%d，加 action 再 +1",
            #data, standard_payload_len(defs), bitbytes, ceil8(nwrite))
    end
    return parse_standard(defs, data, sel)
end

-- hex 文本 → 表
function datapoint.decode_hex(defs, hex)
    local raw, err = from_hex(hex)
    if not raw then return nil, err end
    return datapoint.decode(defs, raw)
end

-- ===========================================================================
--  六、取定义（HTTP）
-- ===========================================================================

local cache = {}

local function api_base(api)
    local s = tostring(api or ""):gsub("%s+", "")
    if s == "" then return nil end
    if not s:find("^https?://") then s = "https://" .. s end
    return (s:gsub("/+$", ""))
end

-- 拉产品定义。同一个 api+pk 在一次运行里只请求一次（缓存），
-- 批量解帧时不会每帧都发一遍 70 KB 的 JSON。
function datapoint.defs(api, pk)
    local base = api_base(api)
    if not base then return nil, "api 是空的（例：api.gizwits.com）" end
    if not pk or pk == "" then return nil, "pk 是空的（产品 Key）" end

    local key = base .. "\0" .. pk
    local hit = cache[key]
    if hit then return hit end

    local url = base .. "/app/datapoint?product_key=" .. pk
    local res, err = http.get(url, { timeout = 15000 })
    if not res then
        return nil, "请求数据点定义失败：" .. tostring(err)
    end
    if res.status ~= 200 then
        return nil, string.format("数据点定义接口返回 %d（检查 api 和 pk）", res.status)
    end

    local ok, doc = pcall(json.decode, res.body)
    if not ok then
        return nil, "数据点定义不是合法 JSON：" .. tostring(doc)
    end
    if type(doc) ~= "table" then return nil, "数据点定义不是 JSON 对象" end

    local defs = normalize(doc)
    if #defs.points == 0 then
        return nil, "这个产品没有数据点（entities/attrs 都是空的）"
    end
    cache[key] = defs
    return defs
end

-- 一步到位：api + pk + hex → 表。**必须在 sys.task 里调用**（http.get 要挂起）。
function datapoint.query(api, pk, hex)
    local defs, err = datapoint.defs(api, pk)
    if not defs then return nil, err end
    return datapoint.decode_hex(defs, hex)
end

-- ===========================================================================
--  六·补、标注插件入口
-- ===========================================================================
-- 同目录的 hexbase.lua 负责从"带日志前缀的 Hex 流"里挑合法 Hex 并给区间：
-- 每次扫描插件目录后文件部署在 script\plugins\，这里按配置目录/安装目录找，
-- 找到后缓存（插件 VM / 终端脚本各自一份，不重复 dofile）。
local hexbase_mod, hexbase_err = nil, nil

local function load_hexbase()
    if hexbase_mod then return hexbase_mod end
    if hexbase_err then return nil, hexbase_err end
    local paths = {}
    local function add_dir(dir)
        if not dir or dir == "" then return end
        dir = dir:gsub("[/\\]+$", "")
        paths[#paths + 1] = dir .. "\\hexbase.lua"
        paths[#paths + 1] = dir .. "/hexbase.lua"
    end
    local cfg = os.getenv("CIM_CONFIG_DIR")
    if cfg and cfg ~= "" then add_dir(cfg .. "\\script\\plugins") end
    local la = os.getenv("LOCALAPPDATA")
    if la and la ~= "" then add_dir(la .. "\\CIMTools\\script\\plugins") end
    add_dir("lua/plugins")
    add_dir("plugins")
    paths[#paths + 1] = "hexbase.lua"
    local last = nil
    for _, p in ipairs(paths) do
        local ok, mod = pcall(dofile, p)
        if ok and type(mod) == "table" and type(mod.decode) == "function" then
            hexbase_mod = mod
            return mod
        end
        if not ok then last = mod end
    end
    hexbase_err = "找不到 hexbase.lua（应与 datapoint.lua 同目录）：" .. tostring(last or "文件不存在")
    return nil, hexbase_err
end

-- 选中一段十六进制数据点文本：允许带日志/时间戳前缀（每行前缀格式可以不同，
-- 例如 `[16:01:17.595] 20 38 ...`、多行续帧，或第一行直接以 Hex 开头），
-- 也允许空格/换行/逗号分隔、0x 前缀。hexbase 剔除前缀与非 Hex 文本，只解合法
-- Hex 字节，并把合法 Hex 在原选区里的区间作为第二个返回值（标注波浪线只画在
-- Hex 数据上，不覆盖前缀）。api 与 pk 都声明为 temp 临时参数：宿主在当前 Lua
-- 虚拟机首次调用时弹框询问并记在 VM 里，同一 VM 内后续调用不再询问。
function datapoint.annotate_datapoint(input, params)
    local api = params and params.api or ""
    local pk = params and params.pk or ""
    local text = tostring(input or "")
    if text:gsub("%s+", "") == "" then return nil, "选中的文本是空的" end
    local hx, herr = load_hexbase()
    if not hx then return nil, tostring(herr) end
    local raw, ranges, perr = hx.decode(text)
    if not raw then return nil, tostring(perr or "选中的文本里没有合法的十六进制数据") end
    local defs, derr = datapoint.defs(api, pk)
    if not defs then return nil, derr end
    local obj, err = datapoint.decode(defs, raw)
    if not obj then return nil, tostring(err) end
    return json.encode(obj, { indent = 2 }), ranges
end

-- ===========================================================================
--  七、命令行
-- ===========================================================================

local function usage()
    print("用法：lua plugins/datapoint.lua <api> <pk> <data>")
    print("  api   接口域名，例：api.gizwits.com（也可以带 https://）")
    print("  pk    产品 Key，例：9cbf01b8ee7d4bfabb743401e17d3453")
    print("  data  数据点数据（Hex，从 attr_flags 开始；带 action 字节也能识别）")
    print("例：lua plugins/datapoint.lua api.gizwits.com 9cbf01b8ee7d4bfabb743401e17d3453 1c00…09a5")
end

local function main()
    local a = sys.argv
    if #a < 4 then
        usage()
        if #a > 1 then sys.exit(1) end
        return
    end

    local api, pk, hex = a[2], a[3], a[4]
    sys.task(function()
        local obj, err = datapoint.query(api, pk, hex)
        if not obj then
            print("解析失败：" .. tostring(err))
            sys.exit(1)
        end
        print(json.encode(obj, { indent = 2 }))
    end)
end

-- 只有"自己就是被运行的那个脚本"才走命令行；被别的脚本 dofile 时 argv[1] 是
-- 调用者的文件名，不匹配，于是只导出模块。文件名要整个对上，否则
-- `test_datapoint.lua` 这种也会被当成自己。
local self = sys.argv[1] or ""
if self == "datapoint.lua" or self:find("[/\\]datapoint%.lua$") then main() end

return datapoint
