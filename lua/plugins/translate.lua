-- ============================================================================
--  translate.lua —— 多服务商翻译插件
-- ----------------------------------------------------------------------------
--  从 D:\Hupo\NoteSerial\script\transopy\lite_translators.py 移植。那份是
--  translators v6.0.2（by UlionTse）里抽出来的 5 家服务商精简版。
--
--  原版依赖 → 这里的实现
--
--    requests        → http（协程里同步写、后台异步跑，见 lua/api/http.lua）
--    json            → json
--    lxml xpath      → regex + 手写标签扫描（只用三四处固定结构，不值得引 XML 解析）
--    base64          → bytes（bytes.new(s):base64() / bytes.frombase64(s)）
--    hashlib.md5     → 本文件第三节的纯 Lua MD5
--    cryptography    → 本文件第三节的纯 Lua AES-128-ECB（含 PKCS7 填充）
--    exejs           → 不需要：那个 fallback 只在 Bing 页面里的 JS 数组不是标准
--                      JSON 时才用；这里先试 json.decode，失败再按 ["key","token"]
--                      抠两个字符串
--    requests.Session → 没有对应物：本工程的 http 是一次性请求，不保 cookie。
--                      实测这 5 家都不校验 cookie（Bing / 阿里 / 彩云 / 爱词霸 /
--                      讯飞逐个抓包确认过），所以不实现 cookie jar。`proxies`
--                      参数保留但不生效（http 没有代理选项），传了会警告一次。
--
--  怎么用
--
--    1) 命令行（终端页里直接跑）：
--
--         lua plugins/translate.lua "Hello world" bing en zh
--         lua plugins/translate.lua "Hello world" iciba auto zh --detail
--         lua plugins/translate.lua "Hello world" --list
--
--       位置参数依次是 文本 / 服务商 / 源语言 / 目标语言，跟 translate_text
--       的形参顺序一致；其余选项用 --名字=值（见"命令行"一节的 usage）。
--
--    2) 当模块用：
--
--         local dir = (os.getenv("LOCALAPPDATA") or "") .. "\\CIMTools\\script"
--         local tr  = dofile(dir .. "\\plugins\\translate.lua")
--         sys.task(function()
--           local s, err = tr.translate_text("Hello world", {
--             translator = "bing", from_language = "en", to_language = "zh",
--             timeout = 10000,
--           })
--           if not s then print("失败：" .. err) else print(s) end
--         end)
--
--       为什么必须包在 sys.task 里：http 靠 coroutine.yield 让出，脚本顶层没有
--       可以暂停的地方（和 sys.wait 一样）。相对路径也不行——dofile 走的是进程
--       工作目录，不是终端的虚拟当前目录。
--
--  对外接口
--
--    translate.translate_text(text [, opts])            → 译文, 错误
--    translate.translate_text(text, translator, from, to [, opts])
--    translate.translators_pool                         → 服务商名字数组
--    translate.instance(name)                           → 复用的实例（可自己改字段）
--
--    opts（全部可省，默认值见 DEFAULTS）：
--
--      translator / from_language / to_language   同原版；默认 iciba / auto / en
--      timeout                  毫秒，默认 20000（**原版是秒**，这里跟 http 统一）
--      sleep_seconds            译文返回后额外等几秒，默认 0
--      is_detail_result         返回服务商原始 JSON（表），默认 false
--      if_ignore_empty_query    空文本直接返回空串，默认 true
--      if_ignore_limit_of_length 超长就截断而不是报错，默认 false
--      limit_of_length          默认 20000 字
--      if_show_time_stat        打印耗时，默认 false
--      if_print_warning         打印告警（语言表拉不到、文本被截断…），默认 true
--      update_session_after_freq    每 N 次查询刷新一次语言表/token，默认 1000
--      update_session_after_seconds 每 N 秒刷新一次，默认 1500
--      if_use_cn_host           只有 bing 用，强制走 cn.bing.com
--      proxies                  **不支持**，给了会提示一次
--
--  和原版不一样的地方（都是有意的）
--
--    · timeout 单位变成毫秒（http 用毫秒），CLI 的 --timeout 也是毫秒。
--    · 实例是懒建的（原版 import 时就 new 了 5 个）。用不到的服务商一次网络
--      请求都不会发，串口页里挂个翻译脚本也不会有额外开销。
--    · 原版 check_query 用 len() 数字符，这里用 utf8.len；非法 UTF-8 退回字节数。
--    · 错误不抛异常：一律 `nil, "中文原因"`。原版是 TranslatorError / 各库异常。
--    · 彩云的 _encrypt 只被原版自己的 __init__ 用来造解密表，没有对外用途，
--      这里只留解密方向。
--    · 没用上 exejs（Bing 的 JS 数组按 JSON 解，失败再正则抠），也没用 multipart
--      以外的 lxml 能力。
-- ============================================================================

local translate = {}

translate.version = '1.0'

-- 顺序跟原版 _api_map 一致，`--list` 和报错提示都按这个顺序
translate.translators_pool = { 'alibaba', 'bing', 'caiyun', 'iciba', 'iflyrec' }

-- ===========================================================================
--  一、小工具
-- ===========================================================================

local UA = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 ' ..
           '(KHTML, like Gecko) Chrome/141.0.0.0 Safari/537.36'

-- 原版 Tse.auto_pool / zh_pool：这两个表决定"auto / 中文的各种写法"怎么归一
local AUTO_POOL = { auto = true, detect = true, ['auto-detect'] = true, all = true }
local ZH_POOL = {
    ['zh'] = true, ['zh-CN'] = true, ['zh-cn'] = true, ['zh-CHS'] = true,
    ['zh-Hans'] = true, ['zh-Hans_CN'] = true, cn = true, chi = true,
    Chinese = true,
}

local function trim(s)
    return (s:gsub('^%s+', ''):gsub('%s+$', ''))
end

-- 字符数（原版是 Python 的 len(str)，数字符不是字节）
local function ulen(s)
    local ok, n = pcall(utf8.len, s)
    if ok and n then return n end
    return #s
end

-- 按字符截取；不是合法 UTF-8 时退回字节截取
local function usub(s, i, j)
    local ok, a = pcall(utf8.offset, s, i)
    if not ok or not a then return s:sub(i, j) end
    local ok2, b = pcall(utf8.offset, s, j + 1)
    if not ok2 or not b then return s:sub(a) end
    return s:sub(a, b - 1)
end

local function now_s()
    return os.time()
end

-- 毫秒时间戳。os.time() 只到秒，毫秒位用 os.clock() 的高三位补——够用来当
-- 13 位时间戳和 cache buster，且保证不会倒退（时钟回拨时也不倒退）。
local last_ms = 0
local function now_ms()
    local ms = os.time() * 1000 + math.floor(os.clock() * 1000) % 1000
    if ms < last_ms then ms = last_ms end
    last_ms = ms
    return ms
end

local function urlencode(s)
    return (tostring(s):gsub('[^%w%-%._~]', function(c)
        return string.format('%%%02X', c:byte())
    end))
end

-- {{k,v},{k,v}} → "k=v&k=v"，顺序按表里的顺序（表单字段偶尔在意顺序）
local function form_encode(kv)
    local out = {}
    for _, p in ipairs(kv) do
        out[#out + 1] = urlencode(p[1]) .. '=' .. urlencode(p[2] == nil and '' or p[2])
    end
    return table.concat(out, '&')
end

local function b64enc(s)
    return bytes.new(s):base64()
end

local function b64dec(s)
    local ok, v = pcall(bytes.frombase64, s)
    if not ok or not v then return nil end
    return v:str()
end

local function rand_hex(n)
    local t = {}
    for i = 1, n do t[i] = string.format('%x', math.random(0, 15)) end
    return table.concat(t)
end

-- JSON 解不出来就返回 nil（原版靠异常，这里靠返回值）
local function jdec(s, opts)
    if type(s) ~= 'string' or s == '' then return nil end
    local ok, v = pcall(json.decode, s, opts)
    if not ok then return nil end
    return v
end

local function snippet(s, n)
    s = tostring(s or ''):gsub('%s+', ' ')
    n = n or 80
    if #s > n then return s:sub(1, n) .. '…' end
    return s
end

-- ===========================================================================
--  二、HTML 里抠三四处固定结构
-- ---------------------------------------------------------------------------
--  原版用 lxml 的 xpath，一共只用到一个属性（data-iid）、两个 option 列表和
--  一个 textarea 兜底。为这几处引 XML 解析不值当，这里按标签边界扫一遍。
-- ===========================================================================

-- 找 id="xxx" / id='xxx' / id=xxx，返回属性值出现的位置
local function find_id_pos(html, id)
    local best
    for _, c in ipairs({ 'id="' .. id .. '"', "id='" .. id .. "'", 'id=' .. id }) do
        local s = html:find(c, 1, true)
        if s and (not best or s < best) then best = s end
    end
    return best
end

-- 从 pos 往两边扩到 "<…>"，返回 开始标签, 元素内容（到配对的结束标签为止）
local function element_by_id(html, id)
    local at = find_id_pos(html, id)
    if not at then return nil end
    local s = at
    while s > 1 and html:sub(s, s) ~= '<' do s = s - 1 end
    local e = html:find('>', at, true)
    if not e then return nil end
    local open_tag = html:sub(s, e)
    local name = open_tag:match('^<%s*([%w:%-]+)')
    if not name then return nil end
    local close = html:find('</' .. name, e, true)
    return open_tag, (close and html:sub(e + 1, close - 1) or html:sub(e + 1))
end

-- 某个 id 元素里所有 option 的 value，去重排序
local function options_of(html, id)
    local _, inner = element_by_id(html, id)
    if not inner then return {} end
    local list, seen = {}, {}
    for v in inner:gmatch('value%s*=%s*"([^"]*)"') do
        if not seen[v] then seen[v] = true; list[#list + 1] = v end
    end
    if #list == 0 then                       -- 少见：属性没加引号
        for raw in inner:gmatch('value%s*=%s*([^%s>]+)') do
            local v = raw:gsub('["\']$', '')
            if v ~= '' and not seen[v] then seen[v] = true; list[#list + 1] = v end
        end
    end
    table.sort(list)
    return list
end

-- 所有 textarea 的文本（Bing 反爬时整页只有这一处带译文）
local function textarea_texts(html)
    local list = {}
    for body in html:gmatch('<textarea[^>]*>(.-)</textarea>') do
        list[#list + 1] = body
    end
    return list
end

-- ===========================================================================
--  三、加密：MD5 与 AES-128-ECB
-- ---------------------------------------------------------------------------
--  只有爱词霸要用：sign = base64(AES(md5("6key_web_new_fanyi"+KEY+text)[:16]))，
--  响应体还要用另一把钥匙 AES 解回来。本工程的 lua 没有 hashlib / cryptography
--  对应物，所以这两个原语自己实现（都在 Lua 5.4+ 的原生整数与位运算上跑）。
--
--  正确性用两组向量钉住（build/verify/test_translate.lua）：
--    · MD5：RFC 1321 的七个官方向量；
--    · AES：FIPS-197 附录 B/C.1 的已知答案；
--    · 端到端：Python 原版 _get_sign("Hello world") 的输出逐字符相同。
-- ===========================================================================

local MD5_K = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee,
    0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
    0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
    0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
    0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
    0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05,
    0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039,
    0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
    0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
}

local MD5_S = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
}

-- 32 位循环左移
local function rotl32(x, n)
    return ((x << n) | (x >> (32 - n))) & 0xffffffff
end

local function md5_hex(msg)
    local len = #msg
    local bits = len * 8
    -- 补 0x80 + 若干 0，直到长度 ≡ 56 (mod 64)，再补 8 字节小端位长
    local m = msg .. '\x80' .. string.rep('\0', (55 - len) % 64) .. bytes.pack('<j', bits)

    local a0, b0, c0, d0 = 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476

    for off = 0, #m - 1, 64 do
        local M = {}
        for i = 0, 15 do
            local x1, x2, x3, x4 = m:byte(off + i * 4 + 1, off + i * 4 + 4)
            M[i] = x1 | (x2 << 8) | (x3 << 16) | (x4 << 24)
        end

        local A, B, C, D = a0, b0, c0, d0
        for i = 0, 63 do
            local F, g
            if i < 16 then
                F = (B & C) | (~B & D); g = i
            elseif i < 32 then
                F = (D & B) | (~D & C); g = (5 * i + 1) % 16
            elseif i < 48 then
                F = B ~ C ~ D; g = (3 * i + 5) % 16
            else
                F = C ~ (B | ~D); g = (7 * i) % 16
            end
            F = (F + A + MD5_K[i + 1] + M[g]) & 0xffffffff
            A, D, C = D, C, B
            B = (B + rotl32(F, MD5_S[i + 1])) & 0xffffffff
        end

        a0 = (a0 + A) & 0xffffffff
        b0 = (b0 + B) & 0xffffffff
        c0 = (c0 + C) & 0xffffffff
        d0 = (d0 + D) & 0xffffffff
    end

    local out = {}
    for _, v in ipairs({ a0, b0, c0, d0 }) do
        for i = 0, 3 do
            out[#out + 1] = string.format('%02x', (v >> (i * 8)) & 0xff)
        end
    end
    return table.concat(out)
end

-- AES 的 S 盒与逆 S 盒（标准表，压成 512 个十六进制字符，加载时展开）
local AES_SBOX_HEX =
    '637c777bf26b6fc53001672bfed7ab76ca82c97dfa5947f0add4a2af9ca472c0'
    .. 'b7fd9326363ff7cc34a5e5f171d8311504c723c31896059a071280e2eb27b275'
    .. '09832c1a1b6e5aa0523bd6b329e32f8453d100ed20fcb15b6acbbe394a4c58cf'
    .. 'd0efaafb434d338545f9027f503c9fa851a3408f929d38f5bcb6da2110fff3d2'
    .. 'cd0c13ec5f974417c4a77e3d645d197360814fdc222a908846eeb814de5e0bdb'
    .. 'e0323a0a4906245cc2d3ac629195e479e7c8376d8dd54ea96c56f4ea657aae08'
    .. 'ba78252e1ca6b4c6e8dd741f4bbd8b8a703eb5664803f60e613557b986c11d9e'
    .. 'e1f8981169d98e949b1e87e9ce5528df8ca1890dbfe6426841992d0fb054bb16'
local AES_ISBOX_HEX =
    '52096ad53036a538bf40a39e81f3d7fb7ce339829b2fff87348e4344c4dee9cb'
    .. '547b9432a6c2233dee4c950b42fac34e082ea16628d924b2765ba2496d8bd125'
    .. '72f8f66486689816d4a45ccc5d65b6926c704850fdedb9da5e154657a78d9d84'
    .. '90d8ab008cbcd30af7e45805b8b34506d02c1e8fca3f0f02c1afbd0301138a6b'
    .. '3a9111414f67dcea97f2cfcef0b4e67396ac7422e7ad3585e2f937e81c75df6e'
    .. '47f11a711d29c5896fb7620eaa18be1bfc563e4bc6d279209adbc0fe78cd5af4'
    .. '1fdda8338807c731b11210592780ec5f60517fa919b54a0d2de57a9f93c99cef'
    .. 'a0e03b4dae2af5b0c8ebbb3c83539961172b047eba77d626e169146355210c7d'

local SBOX, ISBOX
local function aes_tables()
    if SBOX then return end
    SBOX, ISBOX = {}, {}
    for i = 0, 255 do
        SBOX[i] = tonumber(AES_SBOX_HEX:sub(i * 2 + 1, i * 2 + 2), 16)
        ISBOX[i] = tonumber(AES_ISBOX_HEX:sub(i * 2 + 1, i * 2 + 2), 16)
    end
end

-- GF(2^8) 上乘 2
local function xtime(a)
    a = a << 1
    if a >= 0x100 then a = (a ~ 0x1b) & 0xff end
    return a
end

-- 通用 GF(2^8) 乘（逆列混合要用 9/11/13/14，写死太长）
local function gmul(a, b)
    local p = 0
    for _ = 1, 8 do
        if b & 1 == 1 then p = p ~ a end
        a = xtime(a)
        b = b >> 1
    end
    return p
end

-- 轮密钥：44 个字，每个字 4 字节
local function aes_expand(key)
    aes_tables()
    local w = {}
    for i = 0, 3 do
        local b = i * 4
        w[i] = { key:byte(b + 1), key:byte(b + 2), key:byte(b + 3), key:byte(b + 4) }
    end
    local rcon = 0x01
    for i = 4, 43 do
        local p = w[i - 1]
        local t
        if i % 4 == 0 then
            -- RotWord → SubWord → 首字节异或 Rcon
            t = { SBOX[p[2]] ~ rcon, SBOX[p[3]], SBOX[p[4]], SBOX[p[1]] }
            rcon = xtime(rcon)
        else
            t = { p[1], p[2], p[3], p[4] }
        end
        local q = w[i - 4]
        w[i] = { q[1] ~ t[1], q[2] ~ t[2], q[3] ~ t[3], q[4] ~ t[4] }
    end
    return w
end

-- 状态按列优先摊平：s[r + 4c]
local function add_key(s, w, round)
    for c = 0, 3 do
        local k = w[round * 4 + c]
        for r = 0, 3 do
            local i = r + 4 * c
            s[i] = s[i] ~ k[r + 1]
        end
    end
end

local function shift_rows(s, inv)
    local t = {}
    for r = 0, 3 do
        for c = 0, 3 do
            local from = inv and (c - r) % 4 or (c + r) % 4
            t[r + 4 * c] = s[r + 4 * from]
        end
    end
    for i = 0, 15 do s[i] = t[i] end
end

local function mix_columns(s, inv)
    for c = 0, 3 do
        local a0, a1, a2, a3 = s[4 * c], s[4 * c + 1], s[4 * c + 2], s[4 * c + 3]
        if not inv then
            s[4 * c]     = xtime(a0) ~ (xtime(a1) ~ a1) ~ a2 ~ a3
            s[4 * c + 1] = a0 ~ xtime(a1) ~ (xtime(a2) ~ a2) ~ a3
            s[4 * c + 2] = a0 ~ a1 ~ xtime(a2) ~ (xtime(a3) ~ a3)
            s[4 * c + 3] = (xtime(a0) ~ a0) ~ a1 ~ a2 ~ xtime(a3)
        else
            s[4 * c]     = gmul(a0, 14) ~ gmul(a1, 11) ~ gmul(a2, 13) ~ gmul(a3, 9)
            s[4 * c + 1] = gmul(a0, 9) ~ gmul(a1, 14) ~ gmul(a2, 11) ~ gmul(a3, 13)
            s[4 * c + 2] = gmul(a0, 13) ~ gmul(a1, 9) ~ gmul(a2, 14) ~ gmul(a3, 11)
            s[4 * c + 3] = gmul(a0, 11) ~ gmul(a1, 13) ~ gmul(a2, 9) ~ gmul(a3, 14)
        end
    end
end

-- 一个 16 字节块：加密（inv=false）或解密
local function aes_block(block, w, inv)
    aes_tables()
    local s = {}
    for i = 1, 16 do s[i - 1] = block:byte(i) end

    if not inv then
        add_key(s, w, 0)
        for round = 1, 9 do
            for i = 0, 15 do s[i] = SBOX[s[i]] end
            shift_rows(s, false)
            mix_columns(s, false)
            add_key(s, w, round)
        end
        for i = 0, 15 do s[i] = SBOX[s[i]] end
        shift_rows(s, false)
        add_key(s, w, 10)
    else
        add_key(s, w, 10)
        for round = 9, 1, -1 do
            shift_rows(s, true)
            for i = 0, 15 do s[i] = ISBOX[s[i]] end
            add_key(s, w, round)
            mix_columns(s, true)
        end
        shift_rows(s, true)
        for i = 0, 15 do s[i] = ISBOX[s[i]] end
        add_key(s, w, 0)
    end

    local out = {}
    for i = 0, 15 do out[i + 1] = string.char(s[i]) end
    return table.concat(out)
end

local function aes_encrypt_raw(plain, key)
    local w = aes_expand(key)
    local out = {}
    for i = 1, #plain, 16 do
        out[#out + 1] = aes_block(plain:sub(i, i + 15), w, false)
    end
    return table.concat(out)
end

local function aes_decrypt_raw(cipher, key)
    local w = aes_expand(key)
    local out = {}
    for i = 1, #cipher - (#cipher % 16), 16 do
        out[#out + 1] = aes_block(cipher:sub(i, i + 15), w, true)
    end
    return table.concat(out)
end

-- PKCS7：补到 16 的整数倍；长度正好是倍数时补满一整块（跟原版一致）
local function pkcs7_pad(s)
    local n = 16 - #s % 16
    return s .. string.rep(string.char(n), n)
end

local function pkcs7_unpad(s)
    local n = #s % 16
    if n ~= 0 or #s == 0 then return nil, '密文长度不是 16 的倍数' end
    local last = s:byte(-1)
    if last == 0 or last > 16 or #s < last then return nil, 'PKCS7 填充不合法' end
    if s:sub(-last) ~= string.rep(string.char(last), last) then
        return nil, 'PKCS7 填充不合法'
    end
    return s:sub(1, #s - last)
end

-- AES-128-ECB，跟原版 _aes_ecb(if_padding=True) 等价
local function aes_ecb_encrypt(plain, key)
    return aes_encrypt_raw(pkcs7_pad(plain), key)
end

local function aes_ecb_decrypt(cipher, key)
    local raw = aes_decrypt_raw(cipher, key)
    if raw == '' then return nil, '密文为空' end
    return pkcs7_unpad(raw)
end

-- ===========================================================================
--  四、公共部件（原版 Tse 基类那一坨）
-- ===========================================================================

local DEFAULTS = {
    timeout = 20000,                  -- 毫秒（原版是秒，这里跟 http 统一）
    sleep_seconds = 0,
    is_detail_result = false,
    if_ignore_empty_query = true,
    if_ignore_limit_of_length = false,
    limit_of_length = 20000,
    if_show_time_stat = false,
    show_time_stat_precision = 2,
    if_print_warning = true,
    update_session_after_freq = 1000,
    update_session_after_seconds = 1500,
}

local function warn(o, msg)
    if o.if_print_warning ~= false then
        print('[translate] 警告：' .. msg)
    end
end

-- 原版 check_query：去空白、空文本放过、超长按开关截断
local function check_query(text, o)
    if type(text) ~= 'string' then
        return nil, '待翻译文本必须是字符串'
    end
    text = trim(text)
    local n = ulen(text)
    local limit = (o.limit_of_length or 20000) - 10
    if n == 0 and not o.if_ignore_empty_query then
        return nil, '待翻译文本不能为空'
    end
    if n >= limit and not o.if_ignore_limit_of_length then
        return nil, string.format('文本太长（%d 字，上限 %d）', n, limit)
    end
    if n >= limit then
        warn(o, string.format('文本长度 %d > %d，已截断', n, limit))
        text = usub(text, 1, limit)
    end
    return text
end

-- 原版 check_language：把 auto / 中文的各种写法归一，再查表
local function check_language(from_language, to_language, map, output_auto, output_zh,
                               if_check_reverse)
    output_auto = output_auto or 'auto'
    output_zh = output_zh or 'zh'
    if AUTO_POOL[from_language] then from_language = output_auto end
    if ZH_POOL[from_language] then from_language = output_zh end
    if ZH_POOL[to_language] then to_language = output_zh end

    if from_language ~= output_auto and not map[from_language] then
        return nil, nil, string.format('不支持 from_language[%s]', tostring(from_language))
    end
    if not map[to_language] and if_check_reverse ~= false then
        return nil, nil, string.format('不支持 to_language[%s]', tostring(to_language))
    end
    if from_language ~= output_auto then
        local found = false
        for _, v in ipairs(map[from_language] or {}) do
            if v == to_language then found = true; break end
        end
        if not found then
            return nil, nil, string.format('不支持 %s → %s', from_language, to_language)
        end
    end
    if from_language == to_language then
        return nil, nil, 'from_language 和 to_language 不能相同'
    end
    return from_language, to_language
end

-- 原版 Tse.debug_language_map：语言表拉不到（或结构不认识）时按 from/to 造一张
-- 双向映射兜底，让这一次调用能走下去，而不是直接报"不支持 xx 语言"。
local function temp_map(from_language, to_language, default_from)
    if from_language == to_language or to_language == 'auto' then return nil end
    local m = { [from_language] = { to_language } }
    if from_language ~= 'auto' then
        m[to_language] = { from_language }
    elseif default_from ~= to_language then
        m[default_from] = { to_language }
        m[to_language] = { default_from }
    end
    return m
end

-- 拿语言表：正常的用 p.language_map，没有就临时造一张（造不出来才报错）
local function map_for(p, from_language, to_language)
    local m = p.language_map
    if m and next(m) then return m end
    m = temp_map(from_language, to_language, p.default_from_language)
    if not m then
        return nil, string.format('语言表拉不到，临时映射也造不出来（%s → %s）',
                                  tostring(from_language), tostring(to_language))
    end
    return m
end

-- 原版 _need_refresh：次数没到频次、时间没到、且手上东西都在，才不刷新
local function need_refresh(p, o, ...)
    local within_freq = (p.query_count % (o.update_session_after_freq or 1000)) ~= 0
    local within_time = (now_s() - p.begin_time) < (o.update_session_after_seconds or 1500)
    local all_extra = true
    for i = 1, select('#', ...) do
        if not (select(i, ...)) then all_extra = false; break end
    end
    return not (within_freq and within_time and all_extra)
end

-- 原版 get_headers 的几种组合
local function headers_for(url, kind)
    local h = { ['User-Agent'] = UA }
    local host = url:match('^https?://([^/]+)') or ''
    if kind == 'host' then
        h['Referer'] = url
        return h
    end
    h['Origin'] = 'https://' .. host
    h['Referer'] = url
    if kind ~= 'api-noajax' then
        h['X-Requested-With'] = 'XMLHttpRequest'
    end
    if kind == 'api-json' then
        h['Content-Type'] = 'application/json'
    elseif kind == 'api-multipart' then
        -- 交给调用方按 boundary 自己填
    else
        h['Content-Type'] = 'application/x-www-form-urlencoded; charset=UTF-8'
    end
    return h
end

-- 一次请求；失败统一成 "XX：原因"
local function req(url, method, body, headers, o, what)
    local res, err = http.request({
        url = url, method = method or 'GET', body = body, headers = headers,
        timeout = o.timeout or 20000,
        connect_timeout = math.min(o.timeout or 20000, 10000),
        max_body = 8 * 1024 * 1024,
    })
    if not res then
        return nil, string.format('%s：%s', what or '请求失败', tostring(err))
    end
    if res.status >= 400 then
        return nil, string.format('%s：HTTP %d（%s）', what or '请求失败', res.status,
                                  snippet(res.body, 60))
    end
    return res
end

-- ===========================================================================
--  五、五个服务商
-- ---------------------------------------------------------------------------
--  每张服务商表里放"跟原版类属性一一对应"的常量；prepare 负责刷新语言表与
--  token（原版靠重建 requests.Session 达到同样效果），translate 发真正的翻译
--  请求。实例由 translate.instance(name) 懒建后复用。
-- ===========================================================================

local providers = {}          -- name → { spec, prepare, translate }

-- ── 5.1 阿里（translate.alibaba.com）
local ALIBABA = {
    name = 'alibaba',
    host_url = 'https://translate.alibaba.com',
    api_url = 'https://translate.alibaba.com/api/translate/text',
    csrf_url = 'https://translate.alibaba.com/api/translate/csrftoken',
    output_zh = 'zh',
    input_limit = 5000,
    default_from_language = 'zh',
}

-- 首页里那段语言表地址
local ALIBABA_LANG_PAT =
    '(//lang%.alicdn%.com/mcms/translation%-open%-portal/.-/translation%-open%-portal_interface%.json)'

local function alibaba_language_map(lang_html, o)
    local i = lang_html:find('"en_US":{', 1, true)
    local j = i and lang_html:find('},"zh_CN":{', i, true)
    if not i or not j then
        warn(o, '阿里：语言表结构不认识（找不到 en_US / zh_CN），用临时映射兜底')
        return nil
    end
    local para = lang_html:sub(i, j + 1)
    local keys, seen = {}, {}
    for k, v in para:gmatch('interface%.(.-)":"(.-)"') do
        local words = 0
        for _ in v:gmatch('%S+') do words = words + 1 end
        local ok = #k <= 3 or (#k == 5 and k:find('-', 1, true))
        if ok and words <= 2 and not seen[k] then
            seen[k] = true
            keys[#keys + 1] = k
        end
    end
    table.sort(keys)
    if #keys == 0 then return nil end
    local map = {}
    for _, k in ipairs(keys) do map[k] = keys end   -- 原版 fromkeys(lang_list, lang_list)
    return map
end

local function alibaba_prepare(p, o)
    local res, err = req(p.host_url, 'GET', nil, headers_for(p.host_url, 'host'), o, '阿里：取首页')
    if not res then return nil, err end

    local path = res.body:match(ALIBABA_LANG_PAT)
    if not path then return nil, '阿里：首页里找不到语言表地址（页面结构可能变了）' end

    local lr, lerr = req('https:' .. path, 'GET', nil, headers_for(p.host_url, 'host'), o,
                         '阿里：取语言表')
    if not lr then return nil, lerr end
    p.language_map = alibaba_language_map(lr.body, o)

    local cr, cerr = req(p.csrf_url, 'GET', nil, headers_for(p.host_url, 'host'), o,
                         '阿里：取 csrf')
    if not cr then return nil, cerr end
    local tok = jdec(cr.body)
    if type(tok) ~= 'table' or not tok.token then
        return nil, '阿里：csrf 返回里没有 token（' .. snippet(cr.body, 60) .. '）'
    end
    p.csrf_token = tok.token
    p.csrf_header = tok.headerName or 'X-XSRF-TOKEN'
    p.begin_time = now_s()
    p.ready = true
    return true
end

local function alibaba_translate(p, text, from_language, to_language, o)
    if need_refresh(p, o, p.ready, p.language_map, p.csrf_token) then
        local ok, err = alibaba_prepare(p, o)
        if not ok then return nil, err end
    end

    local map, merr = map_for(p, from_language, to_language)
    if not map then return nil, merr end
    local f, t, err = check_language(from_language, to_language, map, 'auto', p.output_zh)
    if not f then return nil, err end

    -- 原版用 files= 发 multipart（每个字段一段，不带 filename）
    local boundary = '----CIMToolsLua' .. rand_hex(16)
    local body = {}
    for _, kv in ipairs({ { 'query', text }, { 'srcLang', f }, { 'tgtLang', t },
                          { '_csrf', p.csrf_token }, { 'domain', 'general' } }) do
        body[#body + 1] = string.format('--%s\r\nContent-Disposition: form-data; name="%s"%s\r\n\r\n%s\r\n',
                                        boundary, kv[1], '', kv[2])
    end
    body[#body + 1] = '--' .. boundary .. '--\r\n'

    local h = headers_for(p.host_url, 'api-multipart')
    h['Content-Type'] = 'multipart/form-data; boundary=' .. boundary
    h[p.csrf_header] = p.csrf_token

    local res, rerr = req(p.api_url, 'POST', table.concat(body), h, o, '阿里：翻译')
    if not res then return nil, rerr end

    local data = jdec(res.body)
    p.query_count = p.query_count + 1
    if type(data) ~= 'table' then
        return nil, '阿里：响应不是 JSON（' .. snippet(res.body) .. '）'
    end
    if o.is_detail_result then return data end
    if not data.success then
        return nil, string.format('阿里：%s', tostring(data.message ~= '' and data.message or '返回 success=false'))
    end
    local out = data.data and data.data.translateText
    if type(out) ~= 'string' then
        return nil, '阿里：响应里没有 data.translateText（' .. snippet(res.body) .. '）'
    end
    return out
end

providers.alibaba = { spec = ALIBABA, prepare = alibaba_prepare, translate = alibaba_translate }

-- ── 5.2 必应（www.bing.com / cn.bing.com）
local BING = {
    name = 'bing',
    en_host_url = 'https://www.bing.com/Translator',
    cn_host_url = 'https://cn.bing.com/Translator',
    server_region = 'CN',             -- 默认 CN（国内网络环境），可用 opts 或实例字段改
    output_auto = 'auto-detect',
    output_zh = 'zh-Hans',
    input_limit = 1000,
    default_from_language = 'zh-Hans',
}

-- params_AbusePreventionHelper = [时间戳,"token",3600000] —— 标准 JS 数组字面量
local function bing_tk(html)
    local raw = html:match('var params_AbusePreventionHelper%s*=%s*(.-);')
    if not raw then return nil, '必应：页面里没有 params_AbusePreventionHelper' end
    local arr = jdec(raw, { any = true })
    if type(arr) == 'table' and arr[1] ~= nil and arr[2] ~= nil then
        return { key = tostring(arr[1]), token = tostring(arr[2]) }
    end
    -- 不是合法 JSON（比如带单引号）就按前两个元素抠出来——原版这里会起 node
    local k, tok = raw:match('%[%s*"?([^",%s]+)"?%s*,%s*"([^"]*)"')
    if k then return { key = k, token = tok } end
    return nil, '必应：params_AbusePreventionHelper 解不开'
end

local function bing_prepare(p, o)
    -- 原版是 `kwargs.get('if_use_cn_host') or self.server_region == 'CN'`：
    -- 这个开关只能"打开"CN 主机，想强制走国际站点就改实例的 server_region
    local use_cn = o.if_use_cn_host
    if not use_cn then use_cn = (p.server_region == 'CN') end
    p.host_url = use_cn and p.cn_host_url or p.en_host_url
    p.api_url = (p.host_url:gsub('Translator', 'ttranslatev3', 1))
    p.host_headers = headers_for(p.host_url, 'host')

    local res, err = req(p.host_url, 'GET', nil, p.host_headers, o, '必应：取首页')
    if not res then return nil, err end
    local html = res.body

    local tk, terr = bing_tk(html)
    if not tk then return nil, terr end
    p.tk = tk

    local tag = element_by_id(html, 'tta_outGDCont')
    local iid = tag and tag:match('data%-iid%s*=%s*"([^"]*)"')
    iid = iid or html:match('tta_outGDCont[^>]*data%-iid%s*=%s*"([^"]*)"')
    if not iid then return nil, '必应：页面里找不到 data-iid' end

    local ig = html:match('IG%s*:%s*"([^"]*)"')
    if not ig then return nil, '必应：页面里找不到 IG' end
    p.ig_iid = { ig = ig, iid = iid }

    local langs = options_of(html, 'tta_srcsl')
    if #langs == 0 then langs = options_of(html, 't_srcAllLang') end
    if #langs == 0 then
        warn(o, '必应：语言下拉没找到，用临时映射兜底')
        p.language_map = nil
    else
        local map = {}
        for _, v in ipairs(langs) do map[v] = langs end
        p.language_map = map
    end

    p.begin_time = now_s()
    p.ready = true
    return true
end

local function bing_translate(p, text, from_language, to_language, o)
    if need_refresh(p, o, p.ready, p.language_map, p.tk, p.ig_iid) then
        local ok, err = bing_prepare(p, o)
        if not ok then return nil, err end
    end

    local map, merr = map_for(p, from_language, to_language)
    if not map then return nil, merr end
    local f, t, err = check_language(from_language, to_language, map,
                                     p.output_auto, p.output_zh)
    if not f then return nil, err end

    local body = form_encode({
        { 'text', text }, { 'fromLang', f }, { 'to', t },
        { 'tryFetchingGenderDebiasedTranslations', 'true' },
        { 'key', p.tk.key }, { 'token', p.tk.token },
    })
    local url = string.format('%s?isVertical=1&&IG=%s&IID=%s', p.api_url, p.ig_iid.ig, p.ig_iid.iid)

    local res, rerr = req(url, 'POST', body, p.host_headers, o, '必应：翻译')
    if not res then return nil, rerr end
    p.query_count = p.query_count + 1

    local data = jdec(res.body)
    if type(data) == 'table' then
        local first = data[1]
        if type(first) == 'table' then
            if o.is_detail_result then return first end
            local tr = first.translations and first.translations[1]
            if tr and tr.text then return tr.text end
        end
        -- 出错时是个对象：{statusCode:400, message:"..."}
        local msg = data.message or data.Message
        if msg then return nil, '必应：' .. tostring(msg) end
    end

    -- 偶尔整页 HTML（反爬），照原版从 textarea 里取最后一个
    local ss = textarea_texts(res.body)
    if #ss > 0 then
        if o.is_detail_result then return { data = ss } end
        return ss[#ss]
    end
    return nil, '必应：响应解析不了（' .. snippet(res.body) .. '）'
end

providers.bing = { spec = BING, prepare = bing_prepare, translate = bing_translate }

-- ── 5.3 彩云小译
local CAIYUN = {
    name = 'caiyun',
    host_url = 'https://fanyi.caiyunapp.com',
    api_url = 'https://api.interpreter.caiyunai.com/v1/translator',
    lang_url = 'https://fanyi.caiyunapp.com/get_config/xiaoyi_translation_languages.json',
    jwt_url = 'https://api.interpreter.caiyunai.com/v1/user/jwt/generate',
    normal_key = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789=.+-_/',
    cipher_key = 'NOPQRSTUVWXYZABCDEFGHIJKLMnopqrstuvwxyzabcdefghijklm0123456789=.+-_/',
    tk = 'token:qgemv4jr1y38jyq6vhvi',
    output_zh = 'zh',
    input_limit = 5000,
    default_from_language = 'zh',
}

-- 密文字母表 → 标准 base64 字母表
local function caiyun_decrypt_map(p)
    if p.dec_map then return p.dec_map end
    local m = {}
    for i = 1, #p.cipher_key do
        m[p.cipher_key:sub(i, i)] = p.normal_key:sub(i, i)
    end
    p.dec_map = m
    return m
end

local function caiyun_decrypt(p, cipher)
    local map = caiyun_decrypt_map(p)
    local out = {}
    for i = 1, #cipher do
        local c = cipher:sub(i, i)
        local m = map[c]
        if not m then return nil, '彩云：密文里有未知字符 ' .. c end
        out[#out + 1] = m
    end
    local raw = b64dec(table.concat(out))
    if not raw then return nil, '彩云：密文不是合法 base64' end
    return raw
end

local function caiyun_prepare(p, o)
    p.browser_id = p.browser_id or rand_hex(32)   -- uuid4().replace('-','')

    local res, err = req(p.host_url, 'GET', nil, headers_for(p.host_url, 'host'), o, '彩云：取首页')
    if not res then return nil, err end

    local h = headers_for(p.host_url, 'api-json')
    h['app-name'] = 'xiaoyi'
    h['device-id'] = p.browser_id
    h['os-type'] = 'web'
    h['os-version'] = ''
    h['version'] = '4.6.0'
    h['Authorization'] = 'bearer'
    h['X-Authorization'] = p.tk

    local lr, lerr = req(p.lang_url, 'GET', nil, h, o, '彩云：取语言表')
    if not lr then return nil, lerr end
    local lang = jdec(lr.body)
    local items = lang and lang.supported_translation_languages
    if type(items) ~= 'table' then
        return nil, '彩云：语言表结构不认识（' .. snippet(lr.body, 60) .. '）'
    end
    local codes = {}
    for _, it in ipairs(items) do
        if it.code then codes[#codes + 1] = it.code end
    end
    table.sort(codes)
    local map = {}
    for _, c in ipairs(codes) do map[c] = codes end
    p.language_map = map

    local jr, jerr = req(p.jwt_url, 'POST', json.encode({ browser_id = p.browser_id }), h, o,
                         '彩云：取 jwt')
    if not jr then return nil, jerr end
    local jd = jdec(jr.body)
    if not (jd and jd.jwt) then
        return nil, '彩云：jwt 返回里没有 jwt（' .. snippet(jr.body, 60) .. '）'
    end
    p.jwt = jd.jwt
    p.api_headers = h
    p.api_headers['T-Authorization'] = p.jwt

    p.begin_time = now_s()
    p.ready = true
    return true
end

local function caiyun_translate(p, text, from_language, to_language, o)
    if need_refresh(p, o, p.ready, p.language_map, p.tk, p.jwt) then
        local ok, err = caiyun_prepare(p, o)
        if not ok then return nil, err end
    end

    local map, merr = map_for(p, from_language, to_language)
    if not map then return nil, merr end
    local f, t, err = check_language(from_language, to_language, map, 'auto', p.output_zh)
    if not f then return nil, err end

    -- source 是"按行拆开的数组"：Python 的 split('\n') 会保留结尾空行
    local src = {}
    for line in (text .. '\n'):gmatch('(.-)\n') do src[#src + 1] = line end

    local payload = {
        browser_id = p.browser_id,
        source = json.array(src),
        trans_type = f .. '2' .. t,
        dict = 'true', cached = 'true', replaced = 'true',
        media = 'text', os_type = 'web', request_id = 'web_fanyi',
        model = '', style = 'formal',
    }
    if f == 'auto' then payload.detect = 'true' end

    local res, rerr = req(p.api_url, 'POST', json.encode(payload), p.api_headers, o, '彩云：翻译')
    if not res then return nil, rerr end

    local data = jdec(res.body)
    p.query_count = p.query_count + 1
    if type(data) ~= 'table' then
        return nil, '彩云：响应不是 JSON（' .. snippet(res.body) .. '）'
    end
    if o.is_detail_result then return data end
    if type(data.target) ~= 'table' then
        return nil, '彩云：响应里没有 target（' .. snippet(res.body, 80) .. '）'
    end
    local parts = {}
    for i, item in ipairs(data.target) do
        local plain, derr = caiyun_decrypt(p, tostring(item))
        if not plain then return nil, derr end
        parts[i] = plain
    end
    return table.concat(parts, '\n')
end

providers.caiyun = { spec = CAIYUN, prepare = caiyun_prepare, translate = caiyun_translate }

-- ── 5.4 爱词霸（要 MD5 + AES）
local ICIBA = {
    name = 'iciba',
    host_url = 'https://www.iciba.com/fy',
    api_url = 'https://ifanyi.iciba.com/index.php',
    sign_key = '6dVjYLFyzfkFkk',
    encrypt_key = 'L4fBtD5fLC9FQw22',
    decrypt_key = 'aahc3TfyfCEmER33',
    output_zh = 'zh',
    input_limit = 3000,
    default_from_language = 'zh',
}

local function iciba_sign(text, p)
    local md5 = md5_hex('6key_web_new_fanyi' .. p.sign_key .. text)
    local head = md5:sub(1, 16)          -- 16 个 ASCII 字符 = 一个 AES 块
    local ct, err = aes_ecb_encrypt(head, p.encrypt_key)
    if not ct then return nil, err end
    return b64enc(ct)
end

local function iciba_prepare(p, o)
    local res, err = req(p.host_url, 'GET', nil, headers_for(p.host_url, 'host'), o, '爱词霸：取首页')
    if not res then return nil, err end

    local url = p.api_url .. '?c=trans&m=getLanguage&q=0&type=en&str='
    local lr, lerr = req(url, 'GET', nil, headers_for(p.host_url, 'host'), o, '爱词霸：取语言表')
    if not lr then return nil, lerr end
    local dd = jdec(lr.body)
    if type(dd) ~= 'table' then
        return nil, '爱词霸：语言表不是 JSON（' .. snippet(lr.body, 60) .. '）'
    end
    -- 返回形如 {"common":{"zh":"中文","en":"英语",…},"A":{"ar":"阿拉伯语",…},…}：
    -- 两层都是对象，语言代码是**内层表的键**（原版 `for d in dd for lang in dd[d]`）
    local set = {}
    for _, group in pairs(dd) do
        if type(group) == 'table' then
            for code in pairs(group) do
                if type(code) == 'string' then set[code] = true end
            end
        end
    end
    local codes = {}
    for k in pairs(set) do codes[#codes + 1] = k end
    if #codes == 0 then
        warn(o, '爱词霸：语言表是空的，用临时映射兜底')
        p.language_map = nil
    else
        table.sort(codes)
        local map = {}
        for _, c in ipairs(codes) do map[c] = codes end
        p.language_map = map
    end

    p.begin_time = now_s()
    p.ready = true
    return true
end

local function iciba_translate(p, text, from_language, to_language, o)
    if need_refresh(p, o, p.ready, p.language_map) then
        local ok, err = iciba_prepare(p, o)
        if not ok then return nil, err end
    end

    local map, merr = map_for(p, from_language, to_language)
    if not map then return nil, merr end
    local f, t, err = check_language(from_language, to_language, map, 'auto', p.output_zh)
    if not f then return nil, err end

    local sign, serr = iciba_sign(text, p)
    if not sign then return nil, '爱词霸：签名失败（' .. tostring(serr) .. '）' end

    local url = p.api_url .. '?c=trans&m=fyV2&client=6&auth_user=key_web_new_fanyi&sign=' ..
                urlencode(sign)
    local body = form_encode({
        { 'from', f }, { 'to', f == 'auto' and 'auto' or t }, { 'q', text },
    })
    local res, rerr = req(url, 'POST', body, headers_for(p.host_url, 'api'), o, '爱词霸：翻译')
    if not res then return nil, rerr end
    p.query_count = p.query_count + 1

    local wrap = jdec(res.body)
    if type(wrap) ~= 'table' or not wrap.content then
        -- 出错时是 {"error_code":10005,"message":"auth failed"} 这种
        if type(wrap) == 'table' and wrap.message then
            return nil, string.format('爱词霸：%s（error_code %s）',
                                      tostring(wrap.message), tostring(wrap.error_code))
        end
        return nil, '爱词霸：响应里没有 content（' .. snippet(res.body, 80) .. '）'
    end
    local raw = b64dec(wrap.content)
    if not raw then return nil, '爱词霸：content 不是合法 base64' end
    local plain, perr = aes_ecb_decrypt(raw, p.decrypt_key)
    if not plain then return nil, '爱词霸：解密失败（' .. tostring(perr) .. '）' end
    local data = jdec(plain)
    if type(data) ~= 'table' then
        return nil, '爱词霸：解密后不是 JSON（' .. snippet(plain, 80) .. '）'
    end
    if o.is_detail_result then return data end
    return tostring(data.out or '')
end

providers.iciba = { spec = ICIBA, prepare = iciba_prepare, translate = iciba_translate }

-- ── 5.5 讯飞听见
local IFLYREC = {
    name = 'iflyrec',
    host_url = 'https://fanyi.iflyrec.com',
    api_url = 'https://fanyi.iflyrec.com/TranslationService/v1/textAutoTranslation',
    detect_url = 'https://fanyi.iflyrec.com/TranslationService/v1/languageDetection',
    lang_index = {
        zh = 1, en = 2, ja = 3, ko = 4, ru = 5, fr = 6, es = 7,
        vi = 8, yue = 9, ar = 12, de = 13, it = 14,
    },
    output_zh = 'zh',
    input_limit = 2000,
    default_from_language = 'zh',
}

local function iflyrec_prepare(p, o)
    local res, err = req(p.host_url, 'GET', nil, headers_for(p.host_url, 'host'), o, '讯飞：取首页')
    if not res then return nil, err end

    local codes, mirror = {}, {}
    for k, v in pairs(p.lang_index) do
        codes[#codes + 1] = k
        mirror[v] = k
    end
    table.sort(codes)

    local map = { zh = codes }
    for _, c in ipairs(codes) do
        if c ~= 'zh' then map[c] = { 'zh' } end
    end
    p.language_map = map
    p.lang_mirror = mirror
    p.api_headers = headers_for(p.host_url, 'api-json')

    p.begin_time = now_s()
    p.ready = true
    return true
end

local function iflyrec_translate(p, text, from_language, to_language, o)
    if need_refresh(p, o, p.ready, p.language_map) then
        local ok, err = iflyrec_prepare(p, o)
        if not ok then return nil, err end
    end

    if from_language == 'auto' then
        local url = p.detect_url .. '?t=' .. now_ms()
        local res, err = req(url, 'POST', json.encode({ originalText = text }), p.api_headers, o,
                             '讯飞：识别语种')
        if not res then return nil, err end
        local d = jdec(res.body)
        local biz = d and d.biz and d.biz[1]
        local lang = biz and biz.detectionLanguage
        if lang == nil then
            return nil, '讯飞：语种识别失败（' .. snippet(res.body, 80) .. '）'
        end
        from_language = p.lang_mirror[lang] or tostring(lang)
    end

    local map, merr = map_for(p, from_language, to_language)
    if not map then return nil, merr end
    local f, t, err = check_language(from_language, to_language, map, 'auto', p.output_zh)
    if not f then return nil, err end
    if f == 'auto' then
        return nil, '讯飞：语种识别没给出具体语言，请显式指定 from_language'
    end

    -- contents 是按行拆的，空行丢掉（原版就这样）
    local contents = {}
    for line in (text .. '\n'):gmatch('(.-)\n') do
        local s = trim(line)
        if s ~= '' then contents[#contents + 1] = { text = s, frontBlankLine = 0 } end
    end
    if #contents == 0 then
        return nil, '讯飞：去掉空行后没有内容'
    end

    local payload = {
        ['from'] = p.lang_index[f],
        to = p.lang_index[t],
        openTerminology = 'false',
        contents = contents,
    }
    if not payload['from'] or not payload.to then
        return nil, string.format('讯飞：%s → %s 里有一个不在它的语言表里', f, t)
    end

    local url = p.api_url .. '?t=' .. now_ms()
    local res, rerr = req(url, 'POST', json.encode(payload), p.api_headers, o, '讯飞：翻译')
    if not res then return nil, rerr end

    local data = jdec(res.body)
    p.query_count = p.query_count + 1
    if type(data) ~= 'table' then
        return nil, '讯飞：响应不是 JSON（' .. snippet(res.body, 80) .. '）'
    end
    if o.is_detail_result then return data end
    if type(data.biz) ~= 'table' then
        return nil, string.format('讯飞：%s（%s）', tostring(data.desc or '没有 biz'),
                                  snippet(res.body, 60))
    end
    local parts = {}
    for i, item in ipairs(data.biz) do
        parts[i] = tostring(item.translateResult or '')
    end
    return table.concat(parts, '\n')
end

providers.iflyrec = { spec = IFLYREC, prepare = iflyrec_prepare, translate = iflyrec_translate }

-- ── 实例与查找
local instances = {}

function translate.instance(name)
    local r = providers[name]
    if not r then
        return nil, string.format('不支持的服务商 %q（可用：%s）', tostring(name),
                                  table.concat(translate.translators_pool, ' / '))
    end
    local p = instances[name]
    if not p then
        p = {}
        for k, v in pairs(r.spec) do p[k] = v end
        p.query_count = 0
        p.begin_time = now_s()
        p.translate = r.translate
        p.prepare = r.prepare
        instances[name] = p
    end
    return p
end

-- ===========================================================================
--  六、对外接口
-- ===========================================================================

local function normalize_opts(o)
    local r = {}
    for k, v in pairs(DEFAULTS) do r[k] = v end
    for k, v in pairs(o or {}) do
        if v ~= nil then r[k] = v end
    end
    if r.proxies ~= nil then
        r.proxies = nil
        warn(r, 'http 模块没有代理选项，proxies 参数不生效')
    end
    if type(r.timeout) ~= 'number' or r.timeout <= 0 then r.timeout = DEFAULTS.timeout end
    return r
end

-- translate_text(text [, opts]) 或 translate_text(text, translator, from, to [, opts])
--
-- 返回 `译文, 错误信息`；错误时译文为 nil。is_detail_result 打开时第一个返回值
-- 是服务商原始响应的表（跟原版一致）。
function translate.translate_text(query_text, a, b, c, d)
    local o, translator, from_language, to_language
    if type(a) == 'table' then
        o = a
        translator = a.translator
        from_language = a.from_language
        to_language = a.to_language
    else
        translator, from_language, to_language = a, b, c
        o = d
    end
    o = normalize_opts(o)
    translator = translator or 'iciba'
    from_language = from_language or 'auto'
    to_language = to_language or 'en'

    local p, perr = translate.instance(translator)
    if not p then return nil, perr end

    local text, qerr = check_query(query_text, o)
    if not text then return nil, qerr end
    if text == '' then
        if o.is_detail_result then return { data = '' } end
        return ''
    end

    local n = ulen(text)
    if n > p.input_limit then
        return nil, string.format('%s 的输入上限是 %d 字，当前 %d 字', p.name, p.input_limit, n)
    end

    local t0 = now_ms()
    -- 兜住意外异常（比如在 sys.task 外面调用时 http 自己抛的"不能 yield"）。
    -- 不叫"内部错误"：多半是调用姿势不对，保留原文（含 文件:行号）更好排查。
    local ok, value, err = pcall(p.translate, p, text, from_language, to_language, o)
    if not ok then
        return nil, '调用出错：' .. tostring(value)
    end

    if o.sleep_seconds and o.sleep_seconds > 0 then
        sys.wait(math.floor(o.sleep_seconds * 1000))
    end

    if o.if_show_time_stat then
        local cost = (now_ms() - t0) / 1000 - (o.sleep_seconds or 0)
        print(string.format('TimeSpent(translate_text/%s): %.' ..
                            tostring(o.show_time_stat_precision or 2) .. 'fs', p.name, cost))
    end

    return value, err
end

-- 自测用：把加密原语露出来，供 build/verify/test_translate.lua 跑 MD5 / AES 的
-- 官方向量。正常脚本不用碰这几个，签名也可能变。
translate._crypto = {
    md5 = md5_hex,
    aes_encrypt = aes_ecb_encrypt,
    aes_decrypt = aes_ecb_decrypt,
}

-- ===========================================================================
--  七、命令行
-- ===========================================================================

local function usage()
    print('用法：lua plugins/translate.lua <文本> [服务商] [源语言] [目标语言] [选项]')
    print('')
    print('  文本        要翻译的内容（有空格就加引号）')
    print('  服务商      ' .. table.concat(translate.translators_pool, ' / ') .. '（默认 iciba）')
    print('  源语言      语言代码，auto = 自动识别（默认 auto）')
    print('  目标语言    语言代码（默认 en）')
    print('')
    print('选项：')
    print('  --timeout=毫秒   总超时，默认 20000')
    print('  --detail         打印服务商原始 JSON，而不是纯译文')
    print('  --cn-host        必应强制走 cn.bing.com')
    print('  --no-limit       超长时截断而不是报错')
    print('  --limit=字数     长度上限，默认 20000')
    print('  --sleep=秒       译文返回后额外等待')
    print('  --time           打印耗时')
    print('  --silent         不打印告警')
    print('  --from=代码      同第三个位置参数（源语言）')
    print('  --to=代码        同第四个位置参数（目标语言）')
    print('  --translator=名字 同第二个位置参数（服务商）')
    print('  --list           列出服务商')
    print('  --help           这张表')
    print('')
    print('例：')
    print('  lua plugins/translate.lua "Hello world" bing en zh')
    print('  lua plugins/translate.lua "你好世界" alibaba zh en --detail')
end

-- 把 --key=value / --flag 和位置参数分开
local function parse_argv(argv)
    local pos, opt = {}, {}
    for i = 2, #argv do
        local s = argv[i]
        local k, v = s:match('^%-%-([%w%-_]+)=(.*)$')
        if k then
            opt[k] = v
        elseif s:match('^%-%-[%w%-_]+$') then
            opt[s:sub(3)] = true
        else
            pos[#pos + 1] = s
        end
    end
    return pos, opt
end

local function main()
    local argv = sys.argv or {}
    local pos, cli = parse_argv(argv)

    if cli.list then
        print(table.concat(translate.translators_pool, ' '))
        return
    end
    if cli.help or #pos == 0 then
        usage()
        if #pos == 0 and #argv > 1 then sys.exit(1) end
        return
    end

    local text = pos[1]
    local o = {
        translator = cli.translator or pos[2] or 'iciba',
        from_language = cli.from or pos[3] or 'auto',
        to_language = cli.to or pos[4] or 'en',
        timeout = tonumber(cli.timeout) or 20000,
        is_detail_result = cli.detail and true or false,
        if_use_cn_host = cli['cn-host'] and true or nil,
        if_print_warning = not cli.silent,
        if_ignore_limit_of_length = cli['no-limit'] and true or false,
        limit_of_length = tonumber(cli.limit) or 20000,
        sleep_seconds = tonumber(cli.sleep) or 0,
        if_show_time_stat = cli.time and true or false,
    }

    sys.task(function()
        local r, err = translate.translate_text(text, o)
        if r == nil then
            print('翻译失败：' .. tostring(err))
            sys.exit(1)
        end
        if type(r) == 'table' then
            print(json.encode(r, { indent = 2 }))
        else
            print(r)
        end
    end)
end

-- 只有"自己就是被运行的那个脚本"才走命令行；被别的脚本 dofile 时只导出模块
local self = (sys.argv and sys.argv[1]) or ''
if self == 'translate.lua' or self:find('[/\\]translate%.lua$') then main() end

return translate
