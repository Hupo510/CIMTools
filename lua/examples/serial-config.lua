-- ============================================================================
--  serial-config.lua —— 看配置、枚举端口、按需重配
-- ----------------------------------------------------------------------------
--  演示的接口：
--    serial.name / serial.is_open() / serial.info()
--    serial.ports([sort])                  枚举本机串口（不需要打开串口）
--    serial.baud([rate])                   读 / 写波特率
--    serial.parity([p]) / serial.data_bits([n]) / serial.stop_bits([n])
--    serial.timeout{ read = 100 }          只改读超时，其余不动
--    serial.flow{ rts_cts = true }         开硬件流控
--    serial.in_waiting() / serial.out_waiting()
--    serial.cts() / dsr() / ri() / cd()
--    json.encode(t)                        配置快照直接转文本
--
--  运行效果：先打本机串口清单，再打当前这一路的完整配置（JSON 缩进 2 格），
--  然后每秒打一行队列长度与四条状态线。**默认不改任何参数**；想验证写入，
--  把 CONFIGURE 改成 true（它会把波特率临时改成 9600 再改回来）。
-- ============================================================================

local CONFIGURE = false       -- true = 真的改一次波特率（会打断正在收的数据）

-- ---- 1. 端口枚举：不需要串口打开，脚本启动时就能用来"找设备" ---------------
local list = serial.ports()
print(string.format("本机 %d 个串口（按最近接入时间降序）：", #list))
for i, p in ipairs(list) do
    print(string.format("  %d) %-6s %s", i, p.name, p.description))
    print("     id   = " .. p.id)
    print("     time = " .. (p.time > 0 and os.date("%Y-%m-%d %H:%M:%S", p.time) or "未知"))
end

-- ---- 2. 当前这一路的配置 ---------------------------------------------------
print("当前口：" .. serial.name)
if serial.is_open() then
    print("配置快照（serial.info + json）：")
    print(json.encode(serial.info(), 2))
else
    print("串口未打开：配置项要等状态栏打开串口后再看（此时 info() 只有 name/open）")
end

-- ---- 3. 写参数（默认只把当前值写回去，等于验证写路径通）--------------------
if CONFIGURE and serial.is_open() then
    local old = serial.baud()
    print("波特率 " .. old .. " → 9600")
    local now = serial.baud(9600)
    print("驱动接受的是 " .. tostring(now))

    -- 校验方式用单词，读回来也是单词
    print("校验：" .. tostring(serial.parity()) .. " → even")
    print("改回：" .. tostring(serial.parity(serial.parity())))

    -- 只给 read，write / inter 保持原值
    local t = serial.timeout{ read = 100 }
    print(string.format("超时：read=%d write=%d inter=%d", t.read, t.write, t.inter))

    print("波特率改回 " .. old .. "：" .. tostring(serial.baud(old)))
end

-- ---- 4. 每秒看一次队列与状态线 ---------------------------------------------
sys.task(function()
    while true do
        if serial.is_open() then
            print(string.format("in=%d out=%d  CTS=%s DSR=%s RI=%s CD=%s",
                serial.in_waiting() or -1,
                serial.out_waiting() or -1,
                tostring(serial.cts()),
                tostring(serial.dsr()),
                tostring(serial.ri()),
                tostring(serial.cd())))
        else
            print("串口未打开（状态栏打开后这里会自动接着打）")
        end
        sys.wait(1000)
    end
end)
