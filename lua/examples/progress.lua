-- ============================================================================
--  progress.lua —— 进度条 + 命令行参数（「lua终端」页的示例）
-- ----------------------------------------------------------------------------
--  演示的接口：
--    sys.argv              [1] 是脚本名、[2..] 是参数，顺序同 Python，下标从 1 起
--    sys.write(...)        原样输出：不补空格、不补换行（画进度条要用它）
--    sys.task / sys.wait   把推进度放进协程，等待期间界面不卡
--    sys.exit(code)        参数不对时报错退出（数字是退出码，字符串当错误）
--
--  用法（在「lua终端」页里敲，提示符后面）：
--      progress.lua                  默认 40 步、标签「构建」、每步 60 ms
--      progress.lua 80               80 步
--      progress.lua 80 下载          80 步，标签「下载」
--      progress.lua 80 下载 30       每步 30 ms（0 = 全速）
--      lua progress.lua 80 下载 30   加 lua 前缀也行，参数一样能拿到
--
--  运行效果：同一行里用 '\r' 回到行首重画，方块从 ░ 长成 █，右边跟着百分比；
--  跑完留下一行「完成」。步数给成 0、负数或非数字会打印用法并 sys.exit(1)。
--
--  为什么不用 print 画：print 每条都要补 '\n'，进度条就成了一步一行的流水账。
--  sys.write 不补换行，才能让 '\r' 把同一行擦了重画。
-- ============================================================================

local USAGE = "用法：progress.lua [步数] [标签] [每步毫秒]"

-- sys.argv[1] 是脚本名，真正的参数从 [2] 开始。
-- "没给"和"给了但不对"要分开：前者取默认值，后者必须报错——`tonumber(x) or 40`
-- 会把 `progress.lua abc` 悄悄当成 40 步，用户以为参数生效了。
local function int_arg(idx, def, min)
    local raw = sys.argv[idx]
    if raw == nil then return def end
    local n = tonumber(raw)
    if not n or n < min or n ~= math.floor(n) then
        print("\27[31m" .. USAGE .. "\27[0m")
        print(string.format("\27[31m第 %d 个参数要 ≥%d 的整数，收到：\27[0m%s",
                            idx - 1, min, tostring(raw)))
        sys.exit(1)                      -- 字符串给 sys.exit = 错误信息（退出码 1）
    end
    return n
end

local steps = int_arg(2, 40, 1)
local delay = int_arg(4, 60, 0)
local label = sys.argv[3] or "构建"

-- 先把"读到了什么"打出来：这是 sys.argv 最直观的样子。
print(string.format("参数：步数 %d，标签 %s，每步 %d ms", steps, label, delay))
print(string.format("sys.argv 共 %d 项：%s", #sys.argv, table.concat(sys.argv, " | ")))

local WIDTH = 24                 -- 进度条占多少格
local FILL, EMPTY = "█", "░"

-- 画一帧：'\r' 回行首，整行重画。百分比与方块都用整数算，避免浮点抖动。
local function draw(i)
    local pct    = math.floor(i * 100 / steps)
    local filled = math.floor(WIDTH * i / steps)
    local bar    = string.rep(FILL, filled) .. string.rep(EMPTY, WIDTH - filled)
    sys.write(string.format("\r\27[32m%s\27[0m %s %3d%%", bar, label, pct))
end

local function run()
    draw(0)
    for i = 1, steps do
        sys.wait(delay)          -- 让出，界面照常刷新；Ctrl+C 能中断在这里
        draw(i)
    end
    -- 收尾单独一行：上面那行是以 '\r' 结尾的"半行"，必须补 '\n' 才能落定。
    sys.write(string.format("\n\27[32m完成\27[0m %s：%d 步\n", label, steps))
end

-- sys.wait 只能在协程里用（脚本顶层没有"暂停"这回事），所以整段塞进 sys.task。
sys.task(run)
