-- ============================================================================
--  python-log-stats.lua —— 用 Python 标准库做日志统计（python 模块实战示例）
-- ----------------------------------------------------------------------------
--  演示的接口：
--    python.execute(code)    一次性注入一段 Python 实现（正则预编译、Counter）
--    python.asfunc(python.eval("analyze_log"))   把 Python 函数包成 Lua 函数
--    python 返回值（字符串 / 数字 / dict）在 Lua 里的读取方式
--
--  做什么：局域网里的一段请求日志（文本），交给 Python 的 re + collections
--  统计总数、平均耗时、各状态码/级别分布，并列出最慢请求；结果格式化在
--  Python 侧完成，Lua 只负责取数并打印。这就是把 Python 当"文本分析引擎"的
--  典型用法——Lua 采集数据，复杂字符串/统计处理交给现成的 Python 库。
--
--  用法（在「终端」页输入）：
--      lua examples\python-log-stats.lua
-- ============================================================================

local sample_log = table.concat({
    "2026-12-24 10:00:01 INFO  http  GET  /api/v1/devices      200 18ms",
    "2026-12-24 10:00:02 INFO  http  GET  /api/v1/devices      200 21ms",
    "2026-12-24 10:00:03 WARN  http  GET  /api/v1/unknown      404  5ms",
    "2026-12-24 10:00:04 ERROR http  POST /api/v1/firmware     500 812ms",
    "2026-12-24 10:00:05 INFO  http  GET  /api/v1/devices      200 19ms",
    "2026-12-24 10:00:06 DEBUG http  GET  /api/v1/health       200  2ms",
    "2026-12-24 10:00:07 ERROR http  POST /api/v1/firmware     503 1024ms",
    "这一行格式不对，统计时会被跳过",
    "2026-12-24 10:00:08 INFO  mqtt  CONN broker:1883          200 34ms",
    "2026-12-24 10:00:09 INFO  http  GET  /api/v1/devices      200 25ms",
    "2026-12-24 10:00:10 WARN  http  GET  /api/v1/devices      429 620ms",
    "2026-12-24 10:00:11 INFO  http  POST /api/v1/commands     201 41ms",
}, "\n")

python.execute([=[
import re
from collections import Counter

# 在模块级预编译一次，反复调用 analyze_log 时不再重新解析正则
_LOG_RE = re.compile(
    r"^(?P<time>\S+ \S+)\s+(?P<level>\w+)\s+(?P<svc>\w+)\s+"
    r"(?P<method>\w+)\s+(?P<path>\S+)\s+(?P<status>\d{3})\s+(?P<ms>\d+)ms$"
)

def analyze_log(text):
    levels, status = Counter(), Counter()
    latencies, slow = [], []
    skipped = 0
    for line in text.splitlines():
        m = _LOG_RE.match(line.strip())
        if not m:
            skipped += 1
            continue
        d = m.groupdict()
        levels[d["level"]] += 1
        status[d["status"]] += 1
        ms = int(d["ms"])
        latencies.append(ms)
        if ms >= 500:
            slow.append((ms, d["path"], d["status"]))
    slow.sort(reverse=True)
    avg = sum(latencies) / len(latencies) if latencies else 0.0
    out = [
        f"有效日志 {len(latencies)} 行，跳过 {skipped} 行，平均耗时 {avg:.1f} ms",
        "级别分布：" + ", ".join(f"{k}={v}" for k, v in sorted(levels.items())),
        "状态码分布：" + ", ".join(f"{k}={v}" for k, v in sorted(status.items())),
        "最慢请求：",
    ]
    for ms, path, st in slow[:3]:
        out.append(f"  {ms:4d} ms  {st}  {path}")
    return "\n".join(out)
]=])

local analyze = python.asfunc(python.eval("analyze_log"))
print("===== 日志统计（Python 标准库 re + collections）=====")
print(analyze(sample_log))
print("=====================================================")
