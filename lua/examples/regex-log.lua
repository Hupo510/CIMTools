-- ============================================================================
--  regex-log.lua —— 用正则解析设备日志 / 应答
-- ----------------------------------------------------------------------------
--  演示的接口：
--    regex.new(pat [, opts])      编译一次，反复用（opts 可用简写串 "imsxUALb"）
--    re:match(s) / re:find(s)     取值 / 取位置
--    re:gmatch(s) / re:findall(s) 迭代 / 一次拿全
--    re:gsub(s, repl)             字符串、函数、表三种替换
--    re:groups()                  命名分组 → 组号
--    regex.split(s, pat)          按匹配切段（空匹配不切）
--
--  点 ▶ 运行后看日志即可。要处理的文本都写死在脚本里，不依赖串口。
--
--  为什么不用 string.match：下面这些 `\d`、`(?<name>…)`、`\p{Han}`、环视，
--  Lua 模式一个都没有；真要用 Lua 模式写，得绕出两三倍的代码还容易错。
-- ============================================================================

local log = table.concat({
    "# boot v1.2.3",
    "2026-05-01 10:00:01 INFO  temp=23.5 humi=60",
    "2026-05-01 10:00:02 WARN  temp=31.0 humi=58 超限",
    "2026-05-01 10:00:03 ERROR 串口超时（重试 3 次）",
}, "\n")

-- 1) 命名分组：把一行里的字段一次抓全
local line = regex.new("(?<date>\\d{4}-\\d{2}-\\d{2}) (?<time>[\\d:]+) (?<lvl>[A-Z]+)\\s+(?<msg>.*)")
local g = line:groups()          -- 名字 → 组号（1 起，和 $1 的下标一致）
print(string.format("命名分组：date=%d time=%d lvl=%d msg=%d", g.date, g.time, g.lvl, g.msg))

local lvl, msg = line:match("2026-05-01 10:00:02 WARN  temp=31.0 humi=58 超限")
print("级别：" .. tostring(lvl) .. " / 内容：" .. tostring(msg))

-- 2) 遍历：抓所有 key=value，跳过 # 开头的注释行
local kv = regex.new("(\\w+)=(\\d+(?:\\.\\d+)?)")
for k, v in kv:gmatch(log) do
    -- 注释行里的 "v1.2.3" 不含 '='，自然不会进来
    print("  抓到 " .. k .. " = " .. v)
end

-- 3) 一次拿全：二维表，每行是一组捕获
local rows = kv:findall(log)
print("共 " .. #rows .. " 组，第一组是 " .. rows[1][1] .. "=" .. rows[1][2])

-- 4) 只筛超限的行：test 比 find 少压返回值
local over = regex.new("temp=(\\d+(?:\\.\\d+)?)", "i")
for _, l in ipairs(regex.split(log, "\n")) do
    if over:test(l) then
        local t = tonumber(over:match(l))
        if t and t > 30 then print("  超限：" .. l) end
    end
end

-- 5) 替换的三种写法
print(kv:gsub(log, "$1:$2"))                                        -- 字符串模板
-- 函数：回调拿到的是**所有捕获**（这里是 k 和 v），返回新文本；返回 nil 保留原文
print(kv:gsub("temp=23.5", function(k, v) return k .. "=" .. tostring(tonumber(v) + 0.5) end))
-- 表：用第一个捕获当键查，查不到保留原文
print(kv:gsub("temp=23.5 humi=60", {temp = "T", humi = "H"}))

-- 6) 中文：UTF-8 模式下 \p{Han} 能直接匹配汉字（Lua 模式没有这个概念）
local han = regex.new("\\p{Han}+")
print("汉字：" .. table.concat(han:findall(log), " / "))

-- 7) 按字节匹配：二进制协议/GBK 日志不是 UTF-8，用 utf = false（简写 "b"）
--    注意 UTF 模式下的 \xAA 表示"码点 U+00AA"（UTF-8 是 C2 AA），匹配不到裸字节
--    0xAA；要按字节找就必须关掉 UTF。
local raw = "\xAA\x55\x01\x02\xAA\x55"
local head = regex.new("\\xAA\\x55", "b")
print("帧头出现 " .. #head:findall(raw) .. " 次，第一个在 " .. (head:find(raw) or -1))

-- 8) 字面量匹配：把用户输入当纯文本比对（先 escape 再编译也等价）
local lit = regex.new("a.b", "L")
print("a.b 匹配 axb？" .. tostring(lit:test("axb")) .. "；匹配 a.b？" .. tostring(lit:test("a.b")))

-- 9) 写坏的模式会被上限挡住：抛错而不是把界面卡死几十秒
local bad = regex.new("(a+)+$", {match_limit = 20000})
local t0 = os.clock()
local ok, err = pcall(function() return bad:test(string.rep("a", 60) .. "b") end)
if ok then print("灾难性回溯：居然匹配完了（返回 " .. tostring(err) .. "），该调小 match_limit")
else print("灾难性回溯：被挡住了 → " .. err) end
print(string.format("  耗时 %.3f 秒", os.clock() - t0))
