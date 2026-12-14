-- ============================================================================
--  crypto-sign.lua —— 算一帧数据的摘要 / 签名，再把它解回来
-- ----------------------------------------------------------------------------
--  演示的接口（完整说明见 script\api\crypto.lua）：
--    crypto.md5(s) / crypto.sha256(s)      摘要 → 小写 hex（opts.raw 出原始字节）
--    crypto.hash(name, s)                  名字在运行期才知道时用
--    crypto.base64_encode(s [, opts])      标准 / urlsafe / nopad
--    crypto.base64_decode(t)               → 原始字节 | nil, 原因
--    crypto.aes_encrypt(s, key [, opts])   AES-128/192/256，默认 ECB + PKCS7
--    crypto.aes_decrypt(s, key [, opts])   → 明文 | nil, 原因（会校验 PKCS7）
--
--  点 ▶ 运行后看日志即可（不碰串口）：
--    1. 一条设备报文算 MD5 / SHA-256，跟 openssl 对得上；
--    2. 按"爱词霸那类接口"的做法做一次签名：md5 → 取前 16 字节 → AES-ECB → base64；
--    3. 反过来把密文解回明文，顺带演示"密钥写错"长什么样（返回 nil, 原因）。
--
--  真实用法一般是：签名拼进 HTTP 头 / 上报报文，解密在收到应答之后做；这两步
--  跟下面第 2、3 段一模一样，只是数据换成 http / serial 里拿到的。
-- ============================================================================

local payload = "dev=sensor-1&temp=23.5&seq=42"

-- 1) 摘要：32 / 64 个小写 hex 字符
print("MD5    " .. crypto.md5(payload))
print("SHA256 " .. crypto.sha256(payload))

-- 2) 签名：MD5 的 hex 取前 16 个字符当"密钥材料"，再用 AES-128-ECB + PKCS7 加密，
--    最后 base64 —— 这就是很多云平台接口的 sign 字段
local sign_key = "6dVjYLFyzfkFkk"        -- 服务端给的 secret
local aes_key  = "L4fBtD5fLC9FQw22"      -- 服务端给的 16 字节 key

local md5hex = crypto.md5("6key_web_new_fanyi" .. sign_key .. payload)
local head   = md5hex:sub(1, 16)                      -- 16 个 ASCII 字符 = 一个 AES 块
local cipher = crypto.aes_encrypt(head, aes_key)      -- 默认就是 ecb + pkcs7
print("sign   " .. crypto.base64_encode(cipher))

-- 3) 解密：拿同一把 key 解回来（换成 p.decrypt_key 就是"另一把钥匙解响应"）
local plain, err = crypto.aes_decrypt(cipher, aes_key)
print("解密   " .. tostring(plain))                   -- 与 head 相同

-- 4) 错误路径：密钥长度不对 / 密钥不对，都返回 nil + 中文原因，不抛异常
local bad, why = crypto.aes_encrypt(head, "short-key")
print("短密钥 " .. tostring(bad) .. " / " .. tostring(why))

local junk, why2 = crypto.aes_decrypt(cipher, "fedcba9876543210")
print("错密钥 " .. tostring(junk) .. " / " .. tostring(why2))

-- 5) 顺手看一眼 base64 的三种形状：标准带补位 / URL-safe / 无补位
local blob = "\251\255"
print("b64    " .. crypto.base64_encode(blob))
print("b64url " .. crypto.base64_encode(blob, { urlsafe = true }))
print("b64raw " .. crypto.base64_encode(blob, { nopad = true }))
