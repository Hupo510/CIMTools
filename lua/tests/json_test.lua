-- ============================================================================
--  json_test.lua —— `json` 模块自测
-- ----------------------------------------------------------------------------
--  跑法：串口页「Lua脚本」选中 tests\json_test.lua，点运行。
--  全部通过时最后一行是 "ALL OK"；有失败会逐条打印 "FAIL 说明" 并给出失败数。
--
--  覆盖：类型映射（整数/实数/布尔/json.null）、空表歧义、数组标记、
--  二进制与 NaN 的拒绝、深度与自引用、编解码往返、选项（indent/sort/ascii/
--  precision/any/eof/duplicates/allow_nul）、错误定位。
--  接口说明见 lua/api/json.lua。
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

-- ---- 基本类型 -------------------------------------------------------------
eq(json.encode({a = 1, b = "x"}, {sort = true}), '{"a":1,"b":"x"}', "对象")
eq(json.encode({1, 2, 3}), "[1,2,3]", "数组")
eq(json.encode({}), "{}", "空表默认是对象")
eq(json.encode(json.array({})), "[]", "json.array 标记")
eq(json.encode(json.object({})), "{}", "json.object 标记")
eq(json.encode({1, 2, a = 1}, {sort = true}), '{"1":1,"2":2,"a":1}', "有洞/混用按对象")
eq(json.encode("hi"), '"hi"', "顶层字符串")
eq(json.encode(42), "42", "顶层整数")
eq(json.encode(1.5), "1.5", "实数保留小数点")
eq(json.encode(1.0), "1.0", "浮点 1.0 不变整数")
eq(json.encode(true), "true", "布尔")
eq(json.encode(nil), "null", "nil 编码成 null")
eq(json.encode(json.null), "null", "json.null")
chk(json.isnull(json.null) and not json.isnull(nil), "isnull")

-- 整数精度：int64 两头都要无损
eq(json.encode(9223372036854775807), "9223372036854775807", "int64 上限")
eq(json.encode(-9223372036854775807 - 1), "-9223372036854775808", "int64 下限")
chk(json.decode("9223372036854775807", {any = true}) == 9223372036854775807, "int64 解码")
chk(math.type(json.decode("1", {any = true})) == "integer", "整数解成 integer")
chk(math.type(json.decode("1.0", {any = true})) == "float", "1.0 解成 float")

-- ---- 必须拒绝的东西 -------------------------------------------------------
fail_of(function() return json.encode({a = {1, {b = 1.0 / 0}}}) end, "Inf 被拒（带路径）")
fail_of(function() return json.encode({a = {1, {b = 0.0 / 0}}}) end, "NaN 被拒")
fail_of(function() return json.encode({a = {1, {b = 1}}}, {depth = 2}) end, "超过深度被拒")
local cyc = {}
cyc.self = cyc
fail_of(function() return json.encode(cyc) end, "自引用被深度上限截住")
fail_of(function() return json.encode("\xff\xfe") end, "非法 UTF-8 被拒")
fail_of(function() return json.encode({d = bytes.new("x")}) end, "bytes 对象给出提示")
fail_of(function() local x = {}; x[1] = "a"; x["1"] = "b"; return json.encode(x) end,
        "数字键与字符串键撞车")
fail_of(function() local x = {}; x[{}] = 1; return json.encode(x) end, "表当键报错")

-- ---- 字符串转义 -----------------------------------------------------------
eq(json.encode("中文"), '"中文"', "UTF-8 原样")
eq(json.encode("中文", {ascii = true}), '"\\u4E2D\\u6587"', "ascii 转义")
eq(json.encode('a"b\\c'), '"a\\"b\\\\c"', "引号与反斜杠")
eq(json.encode("\n\t\r"), '"\\n\\t\\r"', "控制字符")
eq(json.encode("a\0b"), '"a\\u0000b"', "字符串里的 \\0")
chk(json.decode('"a\\u0000b"', {allow_nul = true, any = true}) == "a\0b", "\\u0000 解回来")
chk(not json.valid('"a\\u0000b"', {any = true}), "默认不允许 \\u0000")

-- ---- 选项 -----------------------------------------------------------------
eq(json.encode({b = 1, a = {2, 3}}, {indent = 2, sort = true}),
   '{\n  "a": [\n    2,\n    3\n  ],\n  "b": 1\n}', "缩进 2")
eq(json.encode({b = 1, a = 2}, {sort = true}), '{"a":2,"b":1}', "键排序")
eq(json.encode({x = "/"}, {escape_slash = true}), '{"x":"\\/"}', "转义斜杠")
eq(json.encode({x = 0.1}, {precision = 3}), '{"x":0.1}', "precision 3")
eq(json.encode({x = 1 / 3}), '{"x":0.33333333333333331}', "默认 17 位有效数字")
eq(json.encode({x = 1 / 3}, {precision = 6}), '{"x":0.333333}', "precision 6")
chk(json.encode({a = 1}, 2):find("\n") ~= nil, "第二个参数直接给缩进")

-- ---- 解码 -----------------------------------------------------------------
local v = json.decode('{"a":[1,2.5,"x",true,null],"b":{"c":-1}}')
chk(v.a[1] == 1 and v.a[2] == 2.5 and v.a[3] == "x" and v.a[4] == true, "解码数组")
chk(json.isnull(v.a[5]), "null 解成 json.null")
chk(v.b.c == -1, "解码嵌套")
eq(json.encode(json.decode('{"a":null}')), '{"a":null}', "null 往返不变键消失")
eq(json.encode(json.decode("{}")), "{}", "空对象")
eq(json.encode(json.decode("[]")), "[]", "空数组")

-- 顶层标量
chk(not json.valid("42"), "默认顶层必须是对象/数组")
chk(json.valid("42", {any = true}), "any 允许顶层标量")
eq(json.decode("42", {any = true}), 42, "解码顶层整数")
chk(not json.valid('{"a":}'), "语法错误 valid=false")
fail_of(function() return json.decode('{"a": }') end, "语法错误抛错（带行号列号）")

-- 尾随垃圾 / 重复键 / 注释
chk(not json.valid('{"a":1} x'), "尾随垃圾默认报错")
chk(json.valid('{"a":1} x', {eof = false}), "eof=false 允许尾随")
chk(json.valid('{"a":1,"a":2}'), "默认允许重复键")
chk(not json.valid('{"a":1,"a":2}', {duplicates = false}), "duplicates=false 拒绝")
chk(not json.valid('// 注释\n{"a":1}'), "不支持注释")

-- 深度
fail_of(function() return json.decode(string.rep("[", 120) .. string.rep("]", 120)) end,
        "解码深度上限")
chk(type(json.decode(string.rep("[", 80) .. string.rep("]", 80))) == "table", "80 层能解")

-- ---- 往返 -----------------------------------------------------------------
local src = {name = "温度", value = 23.5, list = {1, 2, 3}, flag = false, none = json.null}
local rt = json.decode(json.encode(src))
chk(rt.name == "温度" and rt.value == 23.5 and rt.flag == false and json.isnull(rt.none),
    "往返一致")
eq(json.encode(rt, {sort = true}), json.encode(src, {sort = true}), "二次编码字节一致")

-- 大量键 / 长数组
local many = {}
for i = 1, 2000 do many["k" .. i] = i end
local s = json.encode(many)
chk(#s > 10000 and json.valid(s), "2000 个键")
local back = json.decode(s)
chk(back.k1 == 1 and back.k2000 == 2000, "2000 个键往返")
local arr = json.array({})
for i = 1, 5000 do arr[i] = i end
chk(json.valid(json.encode(arr)), "5000 元素数组")

print(fails == 0 and "ALL OK" or ("FAILS " .. fails))
