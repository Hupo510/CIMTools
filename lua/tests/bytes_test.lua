-- ============================================================================
--  bytes_test.lua —— `bytes` 模块自测
-- ----------------------------------------------------------------------------
--  跑法：串口页「Lua脚本」选中 tests\bytes_test.lua，点运行，结果打在日志视图里。
--  全部通过时最后一行是 "ALL OK"；有失败会逐条打印 "FAIL 说明" 并给出失败数。
--
--  不碰串口、不发数据、不改配置，随便在哪个串口页跑都行；跑完停掉即可。
--  接口说明见 lua/api/bytes.lua。
-- ============================================================================

local fails = 0
local function chk(cond, name)
  if cond then print("ok   " .. name)
  else fails = fails + 1; print("FAIL " .. name) end
end

-- ---- 基本读写 --------------------------------------------------------------
local b = bytes.new()
b:write("AT\r\n")
chk(#b == 4, "len 4")
chk(b:len() == 4, "len()")
chk(b:str() == "AT\r\n", "str")
chk(b:hex() == "41540d0a", "hex 小写")
chk(b:hex(true) == "41540D0A", "hex 大写")
chk(b:hex(" ") == "41 54 0d 0a", "hex 分隔符")
chk(b:hex{upper = true, sep = " ", width = 2} == "41 54\n0D 0A", "hex width=2 换行")
chk(bytes.new("abc"):hex{width = 2} == "6162\n63", "hex width 无空格")
chk(bytes.new():hex() == "", "空缓冲 hex")
chk(bytes.new():base64() == "", "空缓冲 base64")
chk(bytes.new():str() == "", "空缓冲 str")

-- ---- fromhex ---------------------------------------------------------------
chk(bytes.new():fromhex("41 54 0d 0a"):str() == "AT\r\n", "fromhex 带空格")
chk(bytes.new():fromhex("0x41,0x54"):str() == "AT", "fromhex 0x + 逗号")
chk(bytes.fromhex("deadBEEF"):hex() == "deadbeef", "fromhex 大小写混写")
chk(bytes.fromhex("AA:55-01_02"):hex() == "aa550102", "fromhex 各种分隔符")
chk(bytes.fromhex("0Xaa"):hex() == "aa", "fromhex 0X 前缀")
local ok, e = pcall(function() return bytes.fromhex("abc") end)
chk(not ok and tostring(e):find("奇数"), "半字节落单报错")
ok, e = pcall(function() return bytes.fromhex("zz") end)
chk(not ok and tostring(e):find("非法字符"), "非法字符报错")

-- ---- base64 ----------------------------------------------------------------
chk(bytes.new("hello"):base64() == "aGVsbG8=", "b64 hello")
chk(bytes.new("hello"):base64(true) == "aGVsbG8", "b64 url 无填充")
chk(bytes.frombase64("aGVsbG8="):str() == "hello", "解 b64 有填充")
chk(bytes.frombase64("aGVsbG8"):str() == "hello", "解 b64 无填充")
chk(bytes.frombase64("aGVs\nbG8=\n"):str() == "hello", "解 b64 带换行")
chk(bytes.new("\0\1\2"):base64() == "AAEC", "b64 二进制")
chk(bytes.frombase64("AAEC"):hex() == "000102", "解 b64 二进制")
chk(bytes.new(string.rep("\255", 3)):base64(true) == "____", "b64 url 62/63")

-- ---- pack -----------------------------------------------------------------
local p = bytes.new()
p:pack(">IIHA7", 0x1234, 0x4567, 0x12, "abcdefg")
chk(p:hex() == "00001234000045670012" .. "61626364656667", "pack >IIHA7")
local a, c, d, s, pos = p:unpack(">IIHA7")
chk(a == 0x1234 and c == 0x4567 and d == 0x12 and s == "abcdefg" and pos == 18, "unpack 结果与位置")

chk(bytes.pack("z", "abc") == "abc\0", "z 结尾零")
chk(bytes.new(bytes.pack(">p", "hi")):hex() == "026869", "p 单字节前缀")
chk(bytes.new(bytes.pack(">P", "hi")):hex() == "00026869", "P 双字节前缀")
chk(bytes.new(bytes.pack(">a", "hi")):hex() == "000000026869", "a 四字节前缀")
chk(bytes.pack("x3"):len() == 3, "x3 填充")
chk(bytes.new(bytes.pack("bx3b", 0xFF, 0xFF)):hex() == "ff000000ff", "x 在中间")
chk(bytes.pack(">A", "abcdefg"):len() == 7, "A 不带数字 = 整段")
chk(bytes.new(bytes.pack(">A7", "ab")):hex() == "61620000000000", "A7 补零（7 字节）")
chk(select(1, pcall(function() return bytes.pack(">A2", "abc") end)) == false, "A2 放不下报错")

-- ---- 整数 -----------------------------------------------------------------
chk(bytes.new(bytes.pack(">i", -1)):hex() == "ffffffff", "i -1")
chk(bytes.new(bytes.pack("<i", 1)):hex() == "01000000", "i 小端")
chk(bytes.pack("<i", 1) == bytes.pack("=i", 1), "= 就是本机序")
chk(bytes.new(bytes.pack(">j", -2)):hex() == "fffffffffffffffe", "j -2")
chk(bytes.new(bytes.pack(">J", -1)):hex() == "ffffffffffffffff", "J 全 1")
chk(select(1, bytes.unpack(bytes.pack("<j", 1234567890123), "<j")) == 1234567890123, "j 往返")
chk(bytes.new(bytes.pack(">b", 255)):hex() == "ff", "b 255")
chk(bytes.new(bytes.pack(">h", -1)):hex() == "ffff", "h -1")
chk(not pcall(function() return bytes.pack("Q", 1) end), "未知格式码报错")

-- ---- 浮点 -----------------------------------------------------------------
chk(bytes.new(bytes.pack("<f", 1.5)):hex() == "0000c03f", "f 小端")
chk(bytes.new(bytes.pack(">d", 1.5)):hex() == "3ff8000000000000", "d 大端")
chk(bytes.pack(">n", 1.5):len() == 8, "n 是 8 字节")
local fv, np = bytes.unpack(bytes.pack(">f", 3.25), ">f")
chk(fv == 3.25 and np == 5, "f 往返")

-- ---- partial / 定位 -------------------------------------------------------
local v1, need = p:unpack(">IIHA20", 1, true)
chk(v1 == nil and need == 20, "partial 返回缺多少字节")
local v2, np2 = p:unpack(">H", 3)
chk(v2 == 0x1234 and np2 == 5, "指定起点解包")
chk(not pcall(function() return bytes.unpack("ab", ">I") end), "数据不够抛错")
local ep, epos = bytes.unpack("", "", 1)
chk(ep == 1 and epos == nil, "空格式返回起点")

-- ---- 拼接 / 比较 / 迭代 ---------------------------------------------------
local x = bytes.new("ab") .. "cd"
chk(bytes.is(x) and x:str() == "abcd", ".. 拼接")
chk(bytes.new("ab") == bytes.new("ab"), "== 相等")
chk(not (bytes.new("ab") == bytes.new("ac")), "== 不等")
chk(tostring(bytes.new("hi")) == "hi", "tostring")
chk(#bytes.new("abc") == 3, "# 取长度")
chk(bytes.is(bytes.new()) and not bytes.is("abc"), "bytes.is")

-- ---- slice / byte / set ---------------------------------------------------
local s2 = bytes.new("hello")
chk(s2:slice(2, 4) == "ell", "slice")
chk(s2:slice(-3) == "llo", "slice 负下标")
chk(s2:slice(4, 2) == "", "slice 反向为空")
chk(s2:byte(1) == 104, "byte")
chk(select("#", s2:byte(1, 3)) == 3, "byte 区间")
s2[1] = 72
chk(s2:str() == "Hello" and s2[1] == 72, "按下标写")
s2:set(1, 104)
chk(s2:str() == "hello", "set")

-- ---- write 表 / 自追加 -----------------------------------------------------
local t = bytes.new():write{0xAA, "BB", {1, 2}}
chk(t:hex() == "aa42420102", "write 嵌套字节表")
local sa = bytes.new("ab")
sa:write(sa)
chk(sa:str() == "abab", "自己追加自己")
local big = bytes.new()
for i = 1, 100 do big:write(string.char(i)) end
big:write(big)
chk(big:len() == 200 and big:slice(101) == big:slice(1, 100), "追加自己触发扩容")
chk(big:cap() >= 200, "cap >= len")

-- ---- drop / clear / reserve ----------------------------------------------
local dr = bytes.new("abcdef")
dr:drop(2)
chk(dr:str() == "cdef", "drop 前缀")
dr:drop(100)
chk(#dr == 0, "drop 超过长度")
chk(not pcall(function() return bytes.new("a"):drop(-1) end), "drop 负数报错")

local cl = bytes.new("abcd")
local cap0 = cl:cap()
cl:clear()
chk(cl:len() == 0 and #cl == 0 and cl:str() == "" and cl:cap() == cap0, "clear 保留容量")
chk(bytes.new(100):cap() >= 100, "new(n) 预留容量")
chk(bytes.new(0):cap() == 0, "new(0) 不分配")

-- ---- 越界与错误 -----------------------------------------------------------
chk(not pcall(function() return bytes.new("ab")[5] end), "下标越界读报错")
chk(not pcall(function() local q = bytes.new("ab"); q[5] = 1 end), "下标越界写报错")
chk(not pcall(function() return bytes.new("ab").nope end), "没有的方法报错")
chk(not pcall(function() local q = bytes.new("ab"); q.len = 0 end), "不许遮蔽方法名")

print(fails == 0 and "ALL OK" or ("FAILS " .. fails))
