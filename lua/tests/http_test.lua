-- ============================================================================
--  http_test.lua —— `http` 模块自测
-- ----------------------------------------------------------------------------
--  跑法（两种）：
--    1) 有本地测试服务器（推荐，能测全）：
--         起 http_test_host（自带 127.0.0.1 的最小 HTTP 服务），设环境变量
--         LUA_HTTP_BASE 指向它，然后在串口页选中本文件点运行。
--    2) 没有服务器：不设 LUA_HTTP_BASE，脚本自动退到 https://example.com/，
--       只验"真的能发出去、能收到、TLS 通"这几条；没外网就整段 SKIP。
--
--  全部通过时最后一行是 "ALL OK (n)"；有失败逐条打 "FAIL 说明" 并给出失败数。
--
--  为什么整个塞进 sys.task：http.* 只能在任务/订阅回调里调用（脚本顶层没有
--  可暂停的地方）。顶层只留一条"在顶层调用应当报错"的检查。
--
--  不碰串口、不发数据、不改配置。
-- ============================================================================

local fails = 0
local total = 0

local function chk(cond, name)
  total = total + 1
  if cond then print("ok   " .. name)
  else fails = fails + 1; print("FAIL " .. name) end
end

local function fail_of(fn, name)
  total = total + 1
  local ok, err = pcall(fn)
  if ok then fails = fails + 1; print("FAIL " .. name .. "：本应报错却成功了")
  else print("ok   " .. name .. "\n     -> " .. tostring(err)) end
end

-- ---- 0. 顶层不能调 --------------------------------------------------------
-- 这里没有协程，yield 无处可去；实现里要提前拦下并给出能看懂的提示，
-- 而不是让 Lua 抛 "attempt to yield from outside a coroutine"。
fail_of(function() http.get("http://127.0.0.1:1/") end, "顶层调用 http.get 报错")

chk(http.version == "1.1", "http.version")
chk(type(http.pending()) == "number", "http.pending 返回数字")

local base = os.getenv("LUA_HTTP_BASE")

sys.task(function()
  -- ---- 1. 参数校验（不需要网络） -----------------------------------------
  local res, err = http.get("")
  chk(res == nil and err == "URL 不能为空", "空 URL 立刻返回 nil, err")

  local many = {}
  for i = 1, 40 do many[i] = "X-Pad" .. i .. ": 1" end
  fail_of(function() http.get("http://127.0.0.1:1/", { headers = many }) end,
          "请求头超过 32 条报错")

  fail_of(function() http.get("http://127.0.0.1:1/", { timeout = "3000" }) end,
          "opts 类型写错时报错")

  -- ---- 2. 本地服务器套件 --------------------------------------------------
  if base then
    base = base:gsub("/+$", "")

    res, err = http.get(base .. "/hello")
    chk(res ~= nil and res.status == 200, "GET 200")
    chk(err == nil, "成功时 err 为 nil")
    chk(res and res.body == "hello", "响应体")
    chk(res and res.ok == true, "2xx 时 ok=true")
    chk(res and type(res.headers) == "string"
        and res.headers:find("200 OK", 1, true) ~= nil, "响应头是原始字符串")

    res, err = http.get(base .. "/404")
    chk(res ~= nil and res.status == 404 and res.ok == false, "404 是响应，不是失败")
    chk(res ~= nil and err == nil, "404 不带 err")

    -- 二进制请求体：中途有 \0 也不能被截断
    local bin = "abc\0def"
    res, err = http.post(base .. "/echo", bin)
    chk(res ~= nil and res.body == bin and #res.body == 7, "POST 二进制体原样回显")
    chk(res ~= nil and res.headers:find("200 OK", 1, true) ~= nil, "POST 拿到响应头")

    -- 默认 Content-Type（没写头时补表单类型）
    res, err = http.post(base .. "/dump", "x=1")
    chk(res ~= nil and res.body:lower():find("content%-type: application/x%-www%-form%-urlencoded") ~= nil,
        "POST 默认 Content-Type")

    -- 头：映射写法
    res, err = http.get(base .. "/hdr", { headers = { ["X-Test"] = "map" } })
    chk(res ~= nil and res.body == "map", "headers 映射写法")

    -- 头：数组写法（同一个头名要发多次时只能这样）
    res, err = http.get(base .. "/hdr", { headers = { "X-Test: arr" } })
    chk(res ~= nil and res.body == "arr", "headers 数组写法")

    -- 跳转
    res, err = http.get(base .. "/redir")
    chk(res ~= nil and res.status == 200 and res.body == "hello", "默认跟随 302")
    res, err = http.get(base .. "/redir", { follow = false })
    chk(res ~= nil and res.status == 302, "follow=false 不跟随")

    -- chunked（curl 负责拼回来，脚本看到的是完整正文）
    res, err = http.get(base .. "/chunked")
    chk(res ~= nil and res.body == "hello world", "chunked 响应")

    -- 自定义方法
    res, err = http.request{ url = base .. "/echo", method = "PUT", body = "put-body" }
    chk(res ~= nil and res.body == "put-body", "http.request + PUT")

    -- 上限：响应体被截断时按"响应过大"失败，且不把半截数据当成功
    res, err = http.get(base .. "/big?n=4096", { max_body = 1024 })
    chk(res == nil and err ~= nil and err:find("响应过大", 1, true) ~= nil,
        "超过 max_body → 响应过大")

    -- 超时
    res, err = http.get(base .. "/slow?ms=1500", { timeout = 300 })
    chk(res == nil and err ~= nil and err:find("超时", 1, true) ~= nil, "超时 → nil, err")

    -- 连不上（端口 1 上没有服务）
    res, err = http.get("http://127.0.0.1:1/")
    chk(res == nil and err ~= nil and err:find("连接失败", 1, true) ~= nil,
        "连不上 → 连接失败")

    -- ---- 3. 让出：慢请求在等的时候，别的协程照跑 --------------------------
    local order = {}
    sys.task(function()
      local r = http.get(base .. "/slow?ms=400")
      order[#order + 1] = "slow:" .. tostring(r and r.body)
    end)
    sys.task(function()
      sys.wait(50)
      order[#order + 1] = "fast"
    end)
    sys.wait(900)
    chk(#order == 2 and order[1] == "fast" and order[2] == "slow:late",
        "慢请求挂起时其它协程继续跑（顺序：" .. table.concat(order, ",") .. "）")

    -- ---- 4. 在途计数 ------------------------------------------------------
    sys.task(function() http.get(base .. "/slow?ms=500") end)
    chk(http.pending() >= 1, "提交后 pending >= 1")
    sys.wait(800)
    chk(http.pending() == 0, "全部回来后 pending == 0")

  -- ---- 5. 没有本地服务器：只验公网这一条路 --------------------------------
  else
    local url = "https://example.com/"
    res, err = http.get(url, { timeout = 10000 })
    if res then
      chk(res.status == 200 and res.ok, "公网 GET 200（" .. url .. "）")
      chk(#res.body > 0, "公网响应体非空")
      chk(res.headers:find("HTTP/", 1, true) == 1, "公网响应头以 HTTP/ 开头")
    else
      print("SKIP 公网不可达：" .. tostring(err))
    end

    res, err = http.get("http://no-such-host.invalid/", { timeout = 5000 })
    chk(res == nil and err ~= nil and err:find("连接失败", 1, true) ~= nil,
        "解析不了的域名 → 连接失败")
    print("提示：设 LUA_HTTP_BASE=http://127.0.0.1:端口 可跑本地全套（404/回显/超时/并发）")
  end

  -- ---- 6. 收尾 ------------------------------------------------------------
  if fails == 0 then
    print("ALL OK (" .. total .. ")")
  else
    print("FAILS " .. fails .. " / " .. total)
  end
end)
