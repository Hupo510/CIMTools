-- ============================================================================
--  bytes-frame.lua —— 用 bytes 组帧 / 解帧
-- ----------------------------------------------------------------------------
--  演示的接口：
--    bytes.new([n])            造一只可写缓冲（n = 先预留的容量，可省）
--    b:pack(fmt, ...)          按格式追加，返回自己，可以链式写
--    b:write(...)              追加字节 / 字符串 / 字节表
--    b:hex([opt])              看十六进制（可传分隔符或选项表）
--    b:unpack(fmt, pos, ok)    解包；ok = true 时"数据不够"返回 nil 而不是报错
--    b:drop(n)                 丢掉已经消费掉的前缀
--    bytes.pack(fmt, ...)      一次性组帧，直接得字符串
--
--  帧格式（大端）：
--      AA 55 | LEN(u16) | payload(LEN 字节) | SUM(u8)
--  LEN 是 payload 的字节数，SUM 是从帧头到 payload 末尾所有字节之和的低 8 位。
--
--  运行时：每秒发一帧（payload 是 3 个递增字节），并把收到的合法帧打印出来；
--  校验不对的打印"校验错"，帧头对不上的往后挪一个字节重新找。
-- ============================================================================

local MAGIC = 0xAA55
local HEAD  = 4          -- AA 55 + LEN(u16)
local TAIL  = 1          -- SUM(u8)

-- 收包的累积缓冲：只 new 一次，每帧 clear/drop 复用，不反复申请内存
local rx = bytes.new(256)

-- 组帧：先写帧头，再从缓冲里读回来算校验（b[i] 直接取第 i 个字节）
local function build(payload)
    local b = bytes.new(64)
    b:pack(">HH", MAGIC, #payload)
    b:write(payload)
    local sum = 0
    for i = 1, #b do sum = (sum + b[i]) & 0xFF end
    b:write(sum)
    return b
end

-- 解帧：一遍一遍地啃缓冲，啃不动就退出等下一批数据
local function pump()
    while #rx >= HEAD + TAIL do
        local magic, len = rx:unpack(">HH", 1, true)   -- 第三个参数 true = 不够就返回 nil
        if magic == nil then return end                -- 帧头还没收全

        if magic ~= MAGIC then
            rx:drop(1)                                 -- 对不上，往后挪一个字节再找
        else
            local need = HEAD + len + TAIL
            if #rx < need then return end              -- 整帧还没到齐
            local body, sum = rx:unpack(">A" .. len .. "b", HEAD + 1)

            local calc = 0
            for i = 1, HEAD + len do calc = (calc + rx[i]) & 0xFF end
            if calc == sum then
                print(string.format("[frame] len=%d payload=%s 全文=%s", len,
                                    bytes.new(body):hex(" "),
                                    bytes.new(rx:slice(1, need)):hex(" ")))
            else
                print(string.format("[frame] 校验错：算出 %02X，帧里写的是 %02X", calc, sum))
            end
            rx:drop(need)                              -- 这一帧处理完，从缓冲里去掉
        end
    end
end

sys.subscribe("serial/rx", function(_, data)
    rx:write(data)
    pump()
end)

sys.task(function()
    print("bytes-frame 已在", serial.name, "上启动：每秒发一帧 AA 55 …")

    local n = 0
    while true do
        n = (n + 1) & 0xFF
        local f = build(string.char(n, (n + 1) & 0xFF, (n + 2) & 0xFF))
        sys.publish("serial/tx", f:str())
        print(string.format("发出 len=%d  hex=%s", #f, f:hex(" ")))
        sys.wait(1000)
    end
end)
