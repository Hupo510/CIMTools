-- ============================================================================
--  crypto_test.lua —— `crypto` 模块（lua/ext/lua_crypto.c）的自检
-- ----------------------------------------------------------------------------
--  跑法：
--    · 控制台：./build/tests/lua_http_host.exe lua/tests/crypto_test.lua
--    · 程序里：拷到 %LOCALAPPDATA%\CIMTools\script\tests\，串口页「Lua脚本」选中再点 ▶
--
--  三块，期望值全是公开向量（不是用实现自己算的）：
--    A. 摘要：MD5 / SHA-1 / SHA-256 / SHA-512 的官方向量（RFC 1321 / FIPS 180-4）；
--    B. Base64：标准 / URL-safe / 无补位 / 带换行与脏字符；
--    C. AES：FIPS-197 与 NIST SP 800-38A 的已知答案 + 五种模式 × 三种密钥长度的
--       往返 + 错误路径（密钥长度、缺 IV、未对齐、错密钥）。
--
--  注意 crypto 是 C 模块，没有 dofile 的入口，`crypto` 全局本来就在。
-- ============================================================================

local fails = 0
local function chk(cond, name)
    if cond then
        print("ok   " .. name)
    else
        fails = fails + 1
        print("FAIL " .. name)
    end
end

local function eq(got, want, name)
    if got == want then
        print("ok   " .. name)
    else
        fails = fails + 1
        print(string.format("FAIL %s：得到 %s，期望 %s",
                            name, tostring(got), tostring(want)))
    end
end

-- hex → 二进制（测试里造 key / iv 用；bytes.fromhex 是现成的）
local function h(s) return bytes.fromhex(s):str() end
-- 二进制 → hex（比较密文用）
local function hx(s) return bytes.new(s):hex() end

-- ============================================================================
--  A. 摘要
-- ============================================================================

local MD5_CASES = {
    { "", "d41d8cd98f00b204e9800998ecf8427e" },
    { "a", "0cc175b9c0f1b6a831c399e269772661" },
    { "abc", "900150983cd24fb0d6963f7d28e17f72" },
    { "message digest", "f96b697d7cb7938d525a2f31aaf161d0" },
    { "abcdefghijklmnopqrstuvwxyz", "c3fcd3d76192e4007dfb496cca67e13b" },
    { "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789",
      "d174ab98d277d9f5a5611c2c9f419d9f" },
    { "12345678901234567890123456789012345678901234567890123456789012345678901234567890",
      "57edf4a22be3c955ac49da2e2107b67a" },
}
for _, c in ipairs(MD5_CASES) do
    eq(crypto.md5(c[1]), c[2], "MD5(" .. #c[1] .. " 字节)")
end

eq(crypto.sha1("abc"), "a9993e364706816aba3e25717850c26c9cd0d89d", "SHA1(abc)")
eq(crypto.sha1(""), "da39a3ee5e6b4b0d3255bfef95601890afd80709", "SHA1(空)")

eq(crypto.sha256("abc"),
   "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA256(abc)")
eq(crypto.sha256(""),
   "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "SHA256(空)")
eq(crypto.sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
   "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
   "SHA256(56 字节，跨块)")

eq(crypto.sha512("abc"),
   "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a" ..
   "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", "SHA512(abc)")

-- 长输入：100 万个 'a'（FIPS 180-4 的示例），顺便压一压分块
eq(crypto.sha256(string.rep("a", 1000000)),
   "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
   "SHA256(1e6 个 a)")

-- raw 输出：长度对、并且能和 hex 对上
local raw = crypto.md5("abc", { raw = true })
eq(#raw, 16, "MD5 raw 长度")
eq(hx(raw), "900150983cd24fb0d6963f7d28e17f72", "MD5 raw 内容")

-- 统一入口：名字大小写 / 分隔符都认
eq(crypto.hash("MD5", "abc"), crypto.md5("abc"), "hash(MD5) 同 md5")
eq(crypto.hash("sha-256", "abc"), crypto.sha256("abc"), "hash(sha-256) 同 sha256")
eq(crypto.hash("SHA512", "abc"), crypto.sha512("abc"), "hash(SHA512) 同 sha512")
local badname = select(2, pcall(crypto.hash, "sha3", "abc"))
chk(badname ~= nil and tostring(badname):find("不认识的摘要算法") ~= nil,
   "hash 别名写错要抛错")

-- ============================================================================
--  B. Base64
-- ============================================================================

eq(crypto.base64_encode("Hello world"), "SGVsbG8gd29ybGQ=", "b64 编码")
eq(crypto.base64_decode("SGVsbG8gd29ybGQ="), "Hello world", "b64 解码")
eq(crypto.base64_decode("SGVsbG8gd29y\nbGQ="), "Hello world", "b64 解码容忍换行")
eq(crypto.base64_encode(""), "", "b64 空串")
eq(crypto.base64_decode(""), "", "b64 解空串")

-- 0xFB 0xFF → 标准 "+/8="，URL-safe "-_8"，无补位 "-_8"
local bin = string.char(0xFB, 0xFF)
eq(crypto.base64_encode(bin), "+/8=", "b64 标准字母表")
eq(crypto.base64_encode(bin, { urlsafe = true }), "-_8=", "b64 URL-safe 保留补位")
eq(crypto.base64_encode(bin, { urlsafe = true, nopad = true }), "-_8", "b64 无补位")
eq(crypto.base64_decode("-_8"), bin, "b64 解码认 URL-safe 且无补位")

-- 往返：所有 0..255 字节
local all = {}
for i = 0, 255 do all[#all + 1] = string.char(i) end
all = table.concat(all)
eq(crypto.base64_decode(crypto.base64_encode(all)), all, "b64 全字节往返")

local d1, e1 = crypto.base64_decode("SGVsbG8*gd29ybGQ=")
chk(d1 == nil and type(e1) == "string" and e1:find("非法字符"), "b64 脏字符 → nil,err")
local d2, e2 = crypto.base64_decode("SGVsbG8gd29ybGQ")
eq(d2, "Hello world", "b64 缺补位也能解")
local d3, e3 = crypto.base64_decode("AAAAA")
chk(d3 == nil and type(e3) == "string", "b64 长度落单 → nil,err")

-- ============================================================================
--  C. AES
-- ============================================================================

-- FIPS-197 附录 C.1：AES-128 ECB
local k128 = h("000102030405060708090a0b0c0d0e0f")
local p128 = h("00112233445566778899aabbccddeeff")
eq(hx(crypto.aes_encrypt(p128, k128, { padding = "none" })),
   "69c4e0d86a7b0430d8cdb78070b4c55a", "AES-128 ECB（FIPS-197 C.1）")

-- FIPS-197 附录 B：AES-128 ECB，另一组
eq(hx(crypto.aes_encrypt(h("3243f6a8885a308d313198a2e0370734"),
                         h("2b7e151628aed2a6abf7158809cf4f3c"),
                         { padding = "none" })),
   "3925841d02dc09fbdc118597196a0b32", "AES-128 ECB（FIPS-197 附录 B）")

-- NIST SP 800-38A F.2.1：AES-128 CBC，两块的密文
local nkey = h("2b7e151628aed2a6abf7158809cf4f3c")
local niv  = h("000102030405060708090a0b0c0d0e0f")
local npt  = h("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51")
eq(hx(crypto.aes_encrypt(npt, nkey, { mode = "cbc", iv = niv, padding = "none" })),
   "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2",
   "AES-128 CBC（NIST F.2.1）")

-- NIST SP 800-38A F.1.1：AES-256 ECB
eq(hx(crypto.aes_encrypt(h("6bc1bee22e409f96e93d7e117393172a"),
                         h("603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4"),
                         { padding = "none" })),
   "f3eed1bdb5d2a03c064b5a7e3db181f8", "AES-256 ECB（NIST F.1.1）")

-- 往返：五种模式 × 三种密钥长度（PKCS7 只作用于 ecb/cbc）
local iv = h("00112233445566778899aabbccddeeff")
for _, klen in ipairs({ 16, 24, 32 }) do
    local key = string.rep("k", klen)
    for _, mode in ipairs({ "ecb", "cbc", "ctr", "cfb", "ofb" }) do
        for _, len in ipairs({ 1, 15, 16, 17, 64 }) do
            local plain = string.rep("A", len - 1) .. "Z"
            local ct, cerr = crypto.aes_encrypt(plain, key, { mode = mode, iv = iv })
            local back, derr = crypto.aes_decrypt(ct or "", key, { mode = mode, iv = iv })
            eq(back, plain, string.format("AES-%d-%s 往返 %d 字节%s",
                                          klen * 8, mode:upper(), len,
                                          ct and "" or ("（加密失败：" .. tostring(cerr) .. "）")))
        end
    end
end

-- PKCS7：整块时也会多补一整块
local ct16 = crypto.aes_encrypt(string.rep("X", 16), "0123456789abcdef", { padding = "pkcs7" })
eq(#ct16, 32, "PKCS7 满块也补一整块")
eq(crypto.aes_decrypt(ct16, "0123456789abcdef"), string.rep("X", 16), "PKCS7 满块往返")

-- 错误路径
local a1, ae1 = crypto.aes_encrypt("abc", "short", {})
chk(a1 == nil and ae1:find("16 / 24 / 32"), "AES 密钥长度错 → nil,err")
local a2, ae2 = crypto.aes_encrypt("abc", "0123456789abcdef", { mode = "cbc" })
chk(a2 == nil and ae2:find("iv"), "CBC 缺 IV → nil,err")
local a3, ae3 = crypto.aes_encrypt("abc", "0123456789abcdef", { mode = "cbc", iv = "short" })
chk(a3 == nil and ae3:find("16 字节"), "IV 长度错 → nil,err")
local a4, ae4 = crypto.aes_encrypt("abc", "0123456789abcdef",
                                   { mode = "ecb", padding = "none" })
chk(a4 == nil and ae4:find("16 的倍数"), "padding=none 长度不对齐 → nil,err")
local a5, ae5 = crypto.aes_decrypt(string.rep("\0", 16), "fedcba9876543210", {})
chk(a5 == nil and ae5:find("PKCS7"), "错密钥解出坏填充 → nil,err")

-- ============================================================================
print(fails == 0 and "ALL OK" or ("FAILS " .. fails))
