-- ============================================================================
--  regex_test.lua —— `regex` 模块自测
-- ----------------------------------------------------------------------------
--  跑法：串口页「Lua脚本」选中 tests\regex_test.lua，点运行。
--  全部通过时最后一行是 "ALL OK"；有失败会逐条打印 "FAIL 说明" 并给出失败数。
--
--  覆盖：find / match / test / gmatch / findall / gsub（字符串、函数、表三种替换）/
--  split / 命名分组 / 选项（caseless、multiline、dotall、literal、utf=false）/
--  UTF-8 与坏字节 / 空匹配 / 回溯上限 / 各种错误提示。
--  接口说明见 lua/api/regex.lua。
-- ============================================================================

local fails = 0
local function chk(cond, name)
  if cond then print("ok   " .. name)
  else fails = fails + 1; print("FAIL " .. name) end
end
local function eq(a, b, name)
  if a == b then print("ok   " .. name .. " = " .. tostring(a))
  else
    fails = fails + 1
    print("FAIL " .. name .. ": got [" .. tostring(a) .. "] want [" .. tostring(b) .. "]")
  end
end
local function fail_of(fn, name)
  local ok, err = pcall(fn)
  if ok then fails = fails + 1; print("FAIL " .. name .. "：本应报错却成功了")
  else print("ok   " .. name .. "\n     -> " .. tostring(err)) end
end

-- 基本：find / match / test
local re = regex.new("(\\d+)-(\\d+)")
local s, e, a, b = re:find("abc 12-34 xyz")
eq(s, 5, "find 起点"); eq(e, 9, "find 终点")
eq(a, "12", "捕获 1"); eq(b, "34", "捕获 2")
eq(re:match("abc 12-34"), "12", "match 有捕获时返回第一个捕获")
chk(re:test("x1-2") and not re:test("x"), "test")
chk(re:find("nothing") == nil, "find 无匹配返回 nil")

-- 无捕获组时 match 返回整个匹配
local re2 = regex.new("\\d+")
eq(re2:match("ab 123 cd"), "123", "match 无捕获返回整体")
eq((re2:find("ab 123 cd")), 4, "find 无捕获只要起点")

-- 命名分组
local re3 = regex.new("(?<year>\\d{4})-(?<mon>\\d{2})")
local y, m = re3:match("2026-12")
eq(y, "2026", "命名 year"); eq(m, "12", "命名 mon")
local g = re3:groups()
eq(g.year, 1, "groups().year"); eq(g.mon, 2, "groups().mon")
eq(re3:groupcount(), 2, "groupcount")
eq(re3:source(), "(?<year>\\d{4})-(?<mon>\\d{2})", "source")

-- 没参与匹配的分组是 nil
local re4 = regex.new("(a)|(b)")
local p1, p2 = re4:match("b")
chk(p1 == nil and p2 == "b", "未参与的分组返回 nil")

-- 选项
chk(regex.new("abc", "i"):test("ABC"), "简写 i")
chk(regex.new("abc", {caseless = true}):test("ABC"), "caseless")
chk(regex.new("^b", {multiline = true}):test("a\nb"), "multiline")
chk(regex.new("a.b", {dotall = true}):test("a\nb"), "dotall")
chk(regex.new("a.b", {literal = true}):test("a.b") and not regex.new("a.b", {literal = true}):test("axb"), "literal 下 . 不是通配")
chk(regex.new("a.b", "L"):test("a.b"), "literal 简写")
chk(regex.new("^\\d+$"):test("42"), "锚点")

-- init 偏移（1 起，负数从尾部数）
local re5 = regex.new("\\d")
eq(re5:find("a1b2c3"), 2, "init 默认从头")
eq(re5:find("a1b2c3", 3), 4, "init=3")
eq(re5:find("a1b2c3", -2), 6, "init=-2")
chk(re5:find("a1b2c3", 7) == nil, "init 越过末尾")
chk(re5:find("a1b2c3", 100) == nil, "init 远越界")

-- gmatch
local nums = {}
for n in regex.new("\\d+"):gmatch("a1 b22 c333") do nums[#nums + 1] = n end
eq(table.concat(nums, ","), "1,22,333", "gmatch")

-- findall
local all = regex.new("(\\w+)=(\\d+)")
local rows = all:findall("a=1 b=22 c=333")
eq(#rows, 3, "findall 行数")
eq(rows[1][1] .. "=" .. rows[1][2], "a=1", "findall 第一行")
local flat = regex.new("\\d+"):findall("1 2 3")
eq(table.concat(flat, "|"), "1|2|3", "findall 无捕获是一维")

-- gsub：字符串替换
eq((regex.new("(\\d+)-(\\d+)"):gsub("12-34", "$2-$1")), "34-12", "gsub $1/$2")
eq((regex.new("(\\d+)"):gsub("a1b22", "[$0]")), "a[1]b[22]", "gsub $0")
eq((regex.new("(\\d+)"):gsub("a1", "$$$1")), "a$1", "gsub $$ 字面")
eq((regex.new("(?<n>\\d+)"):gsub("a1b2", "<${n}>")), "a<1>b<2>", "gsub ${name}")
eq((regex.new("(a)|(b)"):gsub("ab", "[$1|$2]")), "[a|][|b]", "gsub 未参与的组当空串")
eq(select(2, regex.new("\\d"):gsub("a1b2c3", "X")), 3, "gsub 返回替换次数")
eq((regex.new("\\d"):gsub("a1b2c3", "X", 2)), "aXbXc3", "gsub 限制次数")

-- gsub：函数替换
local out = regex.new("(\\d+)"):gsub("a1b22", function(n) return tostring(tonumber(n) * 2) end)
eq(out, "a2b44", "gsub 函数")
out = regex.new("\\d"):gsub("a1b2", function() return nil end)
eq(out, "a1b2", "函数返回 nil 保留原文")
out = regex.new("\\d"):gsub("a1b2", function() return false end)
eq(out, "a1b2", "函数返回 false 保留原文")

-- gsub：表替换
out = regex.new("\\w+"):gsub("a b c", {a = "A", c = "C"})
eq(out, "A b C", "gsub 表（查不到保留原文）")
out = regex.new("(\\w+)"):gsub("ab cd", {ab = "X"})
eq(out, "X cd", "gsub 表按第一个捕获查")

-- 空匹配不吞字符、不死循环
eq((regex.new("x*"):gsub("abc", "-")), "-a-b-c-", "空匹配 gsub")
local cnt = 0
for _ in regex.new("x*"):gmatch("abc") do cnt = cnt + 1 end
eq(cnt, 4, "空匹配 gmatch 次数")

-- split
local parts = regex.new("[,;]"):split("a,b;c")
eq(table.concat(parts, "|"), "a|b|c", "split")
parts = regex.new("\\s+"):split("  a  b  ")
eq(#parts, 4, "split 首尾空段保留")
eq(parts[1] .. "|" .. parts[2] .. "|" .. parts[3] .. "|" .. parts[4], "|a|b|", "split 首尾确实为空")
parts = regex.new("x*"):split("abc")
eq(table.concat(parts, "|"), "abc", "split 空匹配不切")

-- UTF-8
local zh = regex.new("(\\p{Han}+)")
local w = zh:match("v=温度传感器 ok")
eq(w, "温度传感器", "UTF-8 中文匹配")
local st, en = zh:find("v=温度传感器 ok")
eq(st, 3, "UTF-8 起点是字节偏移")
eq(en, 17, "UTF-8 终点是字节偏移（15 字节）")
chk(regex.new("^.$"):test("中"), "一个汉字是一个字符")

-- 坏 UTF-8 主题（串口来的二进制）不能报错
local bin = "ab" .. string.char(0xFF, 0xFE) .. "cd"
chk(regex.new("cd"):test(bin), "坏字节不影响后面的匹配")
chk(regex.new("a+b"):test(bin), "坏字节前面的匹配")
chk(regex.new("\\x{FF}"):test(bin) == false, "UTF 模式下 \\xFF 不是合法码点")

-- 按字节模式
local rb = regex.new("\\xFF\\xFE", {utf = false})
chk(rb:test(bin), "utf=false 按字节匹配")
chk(rb:find(bin) == 3, "字节模式起点")

-- 一次性接口（模块函数，内部编译、用完交给 GC）
-- 这一段是回归用：re_compile 会把对象压到栈顶，正好占住第 3 个参数的位置，
-- 所以"编译之后再回头读 init"会读到那只 userdata —— 症状是 regex.find(s, pat)
-- 报 "number expected, got regex"。不带 init 的调用必须逐个过一遍。
eq(select(1, regex.find("v=1.2.3", "(\\d+)\\.(\\d+)")), 3, "regex.find 不带 init 起点")
eq(select(2, regex.find("v=1.2.3", "(\\d+)\\.(\\d+)")), 5, "regex.find 不带 init 终点")
eq(select(3, regex.find("v=1.2.3", "(\\d+)\\.(\\d+)")), "1", "regex.find 不带 init 捕获")
eq((regex.find("a1b2c3", "\\d", 3)), 4, "regex.find 带 init")
eq((regex.find("ABC", "abc", "i")), 1, "regex.find 第 3 个参数是简写串")
eq((regex.find("ABC", "abc", {caseless = true})), 1, "regex.find 第 3 个参数是选项表")
eq(regex.match("v=1.2.3", "(\\d+)"), "1", "regex.match 不带 init")
eq(regex.test("abc", "^a"), true, "regex.test 不带 init")
local gm = {}
for v in regex.gmatch("a1b2", "\\d") do gm[#gm + 1] = v end
eq(table.concat(gm, ","), "1,2", "regex.gmatch 不带 init")
eq(table.concat(regex.split("a,b;c", "[,;]"), "|"), "a|b|c", "regex.split 不带 init")
eq(table.concat(regex.split("a,b;c", "[,;]", 3), "|"), "b|c", "regex.split 带 init")
eq((regex.gsub("12-34", "(\\d+)-(\\d+)", "$2-$1")), "34-12", "regex.gsub 一次性")
eq(select(2, regex.gsub("a1b2c3", "\\d", "X")), 3, "regex.gsub 一次性返回次数")
eq((regex.gsub("a1b2c3", "\\d", "X", 2)), "aXbXc3", "regex.gsub 一次性限次数")
eq((regex.gsub("ABC", "abc", "x", "i")), "x", "regex.gsub 一次性带简写选项")
eq((regex.gsub("a1", "(\\d)", "<$1>", {})), "a<1>", "regex.gsub 一次性带选项表")
chk(regex.is(regex.new("a")) and not regex.is("a"), "regex.is")
chk(regex.compile("a"):test("a"), "regex.compile 是 new 的别名")

-- 字节模式的第一个字节也要能匹配上
-- 0xAA 长得就像 UTF-8 续字节（10xxxxxx），"把起点挪到字符边界"那段逻辑如果
-- 无条件执行，就会把开头整个跳过 —— 症状是只找到第二个 0xAA55 帧头。
local frame = "\xAA\x55\x01\x02\xAA\x55"
local fh = regex.new("\\xAA\\x55", "b")
eq(fh:find(frame), 1, "字节模式：第一个帧头在 1")
eq(#fh:findall(frame), 2, "字节模式：两个帧头都找到")
eq((regex.find(frame, "\\xAA\\x55", "b")), 1, "字节模式一次性接口同样从 1 开始")
eq((regex.new("\\x55", "b"):find(frame, 2)), 2, "字节模式 init 从 2 开始")

-- 转义
eq(regex.escape("a.b*c"), "a\\.b\\*c", "escape")
chk(regex.new(regex.escape("1+1=2")):test("1+1=2"), "escape 后能匹配自己")
chk(not regex.new(regex.escape("1+1=2")):test("1+1=3"), "escape 后不匹配别的")

-- 错误
fail_of(function() return regex.new("(abc") end, "模式语法错误（指出位置）")
fail_of(function() return regex.new("") end, "空模式被拒")
fail_of(function() return regex.new(string.rep("a", 9000)) end, "超长模式被拒")
fail_of(function() return regex.new("(a)"):gsub("a", "$9") end, "替换串引用不存在的组")
fail_of(function() return regex.new("(a)"):gsub("a", "${x}") end, "替换串引用不存在的命名组")
fail_of(function() return regex.new("a"):gsub("a", function() return {} end) end, "替换值类型不对报错")

-- 灾难性回溯要被上限挡住（不能把界面卡死）
local t0 = os.clock()
fail_of(function()
  return regex.new("(a+)+$", {match_limit = 20000}):test(string.rep("a", 40) .. "b")
end, "灾难性回溯被上限挡住")
chk(os.clock() - t0 < 2, string.format("挡住得够快（%.3f 秒）", os.clock() - t0))

-- 大量输入
local big = string.rep("word123 ", 20000)
local n = 0
for _ in regex.new("\\d+"):gmatch(big) do n = n + 1 end
eq(n, 20000, "2 万个匹配")
local bigout = regex.new("(\\w+)(\\d+)"):gsub(big, "$2$1")
chk(#bigout == #big, "大输入 gsub 长度不变")

-- 对象复用与 GC
for i = 1, 2000 do local r = regex.new("(?<x>\\d+)"); r:match(tostring(i)) end
collectgarbage("collect")
print("ok   2000 个对象回收后仍然正常")

print(fails == 0 and "ALL OK" or ("FAILS " .. fails))
