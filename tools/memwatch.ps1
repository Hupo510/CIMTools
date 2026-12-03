# ============================================================================
#  tools/memwatch.ps1 —— 长时间挂机采样：内存 / CPU / 句柄 / 线程 / 临时文件
# ----------------------------------------------------------------------------
#  设计原则：**监控本身不能改变被测对象**。
#    只用 Get-Process 读计数器，不注入、不挂钩、不 attach（除非显式开 -CdbEveryMin）。
#    每 N 分钟可选地让 cdb 短暂挂一下抓 !address -summary / !heap -s：
#    **attach 期间进程是停住的**，稳态约 2 秒（首次会下载 ntdll 符号，可能 30~60 秒）。
#    串口正在收数据时这会丢数据，所以默认 0（不 attach）；要地址级分解再显式开，
#    或者干脆等早上用一次 attach 收尾。
#
#  用法（在仓库根目录）：
#    powershell -NoProfile -ExecutionPolicy Bypass -File tools\memwatch.ps1 -Hours 10
#    powershell ... -File tools\memwatch.ps1 -IntervalSec 15 -CdbEveryMin 30
#
#  先开监控、再开程序也支持：会等进程出现（-WaitSec，默认 600 秒）。
#  输出：build\memwatch\samples-<时间戳>.csv        （主数据，报告脚本读它）
#        build\memwatch\samples-<时间戳>.cdb.txt    （每次 cdb 快照的原文）
#        build\memwatch\samples-<时间戳>.run.txt    （起停与异常记录）
#
#  采完看报告：
#    powershell -NoProfile -ExecutionPolicy Bypass -File tools\memwatch-report.ps1
# ============================================================================
param(
    [string]$Name = 'CIMTools',
    [int]$Id = 0,                  # 非 0 时锁定这个 PID；0 = 按进程名找（多实例取占用最大的）
    [int]$IntervalSec = 30,
    [double]$Hours = 0,            # 0 = 一直采到 Ctrl+C
    [string]$OutDir = 'build\memwatch',
    [int]$CdbEveryMin = 0,         # 0 = 完全不 attach（抓串口数据时建议 0）
    [string]$SymbolDir = 'win32\x64\Release',
    [int]$WaitSec = 600            # 启动时等进程出现的上限
)

$ErrorActionPreference = 'Continue'
$inv = [Globalization.CultureInfo]::InvariantCulture

$root = Split-Path -Parent $PSScriptRoot
if (-not $root) { $root = (Get-Location).Path }
Set-Location $root

$out = Join-Path $root $OutDir
if (-not (Test-Path $out)) { New-Item -ItemType Directory -Path $out -Force | Out-Null }

$stamp  = Get-Date -Format 'yyyyMMdd-HHmmss'
$csv    = Join-Path $out "samples-$stamp.csv"
$cdbLog = Join-Path $out "samples-$stamp.cdb.txt"
$runLog = Join-Path $out "samples-$stamp.run.txt"

function Note([string]$text) {
    $line = "[{0}] {1}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $text
    Add-Content -LiteralPath $runLog -Value $line -Encoding UTF8
    Write-Host $line -ForegroundColor DarkGray
}

function Invoke-Cdb($procId) {
    if (-not $script:cdb) { return }
    $exeDir = Join-Path $root $SymbolDir
    # 符号缓存优先用**系统已有的** C:\ProgramData\dbg\sym：Windbg/cdb 装过就会
    # 有一份，直接复用不必下载；没有才退到 build\memwatch\symbols 现下。
    # 目录必须固定、不按本次运行分：否则每次 attach 都要重新拉 ntdll.pdb，
    # 卡 30~60 秒，采样窗口里会多出几个"假平台"。
    $symCache = 'C:\ProgramData\dbg\sym'
    if (-not (Test-Path -LiteralPath $symCache)) {
        $symCache = Join-Path (Join-Path $root 'build\memwatch') 'symbols'
    }
    if (-not (Test-Path -LiteralPath $symCache)) {
        New-Item -ItemType Directory -Path $symCache -Force | Out-Null
    }
    # 前面放符号服务器：!heap 需要 ntdll 的类型信息，缺了就只剩 !address。
    # 首次会下载 ntdll.pdb（几 MB），之后走本地缓存，断网也能拿到上一次的结果。
    $sym = "srv*$symCache*https://msdl.microsoft.com/download/symbols;$exeDir"
    $cmd = ".echo ==== SNAPSHOT $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') pid=$procId ====;!address -summary;!heap -s;!heap -stat;qd"
    try {
        & $script:cdb -p $procId -y $sym -c $cmd 2>&1 |
            Out-File -LiteralPath $cdbLog -Append -Encoding UTF8
    } catch {
        Note "cdb 快照失败：$($_.Exception.Message)"
    }
}

# ---- 找 cdb（可选能力，找不到就只做计数采样）------------------------------
# 优先用 Windows Kits 里的新版：Debugging Tools 里那套常常是 6.12（2010），
# !heap 会报 "Failed to map Heaps / Invalid type information"。
$script:cdb = $null
foreach ($d in @("${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\x64",
                 "$env:ProgramFiles\Windows Kits\10\Debuggers\x64",
                 "$env:ProgramFiles\Debugging Tools for Windows (x64)",
                 "${env:ProgramFiles(x86)}\Debugging Tools for Windows (x64)")) {
    $c = Join-Path $d 'cdb.exe'
    if (Test-Path -LiteralPath $c) { $script:cdb = $c; break }
}
if ($CdbEveryMin -gt 0 -and -not $script:cdb) {
    Note "未找到 cdb.exe，关闭 !address/!heap 快照，只做计数采样"
}

Note "开始监控 name=$Name interval=${IntervalSec}s hours=$Hours cdbEvery=${CdbEveryMin}min"
Note "csv=$csv"

# ---- 等进程出现 ------------------------------------------------------------
$waited = 0
while ($true) {
    if ($Id -gt 0) {
        $proc = Get-Process -Id $Id -ErrorAction SilentlyContinue
        if ($proc -and $proc.ProcessName -ne $Name) {
            Note "PID $Id 的进程名是 $($proc.ProcessName)，与 -Name $Name 不符"
            $proc = $null
        }
    } else {
        $all = @(Get-Process -Name $Name -ErrorAction SilentlyContinue)
        if ($all.Count -gt 1) {
            $pick = $all | Sort-Object WorkingSet64 -Descending | Select-Object -First 1
            $pids = ($all | ForEach-Object { "$($_.Id)(priv=$( [math]::Round($_.PrivateMemorySize64 / 1MB) )MB)" }) -join ' '
            Note "发现 $($all.Count) 个 $Name：$pids —— 取占用最大的 $($pick.Id)；要钉住某个实例请用 -Id"
            $proc = $pick
        } else {
            $proc = $all | Select-Object -First 1
        }
    }
    if ($proc) { break }
    if ($waited -ge $WaitSec) {
        Note "等待 $WaitSec 秒仍未发现进程 $Name，退出"
        exit 2
    }
    if ($waited -eq 0) { Note "等待进程 $Name 启动（最多 $WaitSec 秒）…" }
    Start-Sleep -Seconds 5
    $waited += 5
}

$pid0 = $proc.Id
Note "命中进程 pid=$pid0 exe=$($proc.Path)"

$csvHeader = 'ts,pid,uptime_min,cpu_pct,ws_mb,private_mb,commit_mb,virtual_mb,peak_ws_mb,handles,threads,temp_mb,temp_files'
Add-Content -LiteralPath $csv -Value $csvHeader -Encoding UTF8

$t0     = Get-Date
$prevCpu  = $null
$prevWall = $null
$nextCdb  = if ($CdbEveryMin -gt 0) { $t0.AddMinutes($CdbEveryMin) } else { [datetime]::MaxValue }
$n        = 0

while ($true) {
    $proc = Get-Process -Id $pid0 -ErrorAction SilentlyContinue
    if (-not $proc) {
        Note "进程已退出，停止采样（共 $n 个样本）"
        break
    }

    $now = Get-Date
    $cpuPct = 0.0
    if ($prevCpu -and $prevWall) {
        $dt = ($now - $prevWall).TotalSeconds
        if ($dt -gt 0.5) {
            $cpuPct = ($proc.TotalProcessorTime.TotalSeconds - $prevCpu) / $dt /
                      [Environment]::ProcessorCount * 100.0
        }
    }
    $prevCpu  = $proc.TotalProcessorTime.TotalSeconds
    $prevWall = $now

    $tmps = @(Get-ChildItem -Path $env:TEMP -Filter 'uv*.tmp' -File -ErrorAction SilentlyContinue)
    $tempMb = 0.0
    foreach ($t in $tmps) { $tempMb += $t.Length / 1MB }

    $uptimeMin = ($now - $t0).TotalMinutes
    try { $uptimeMin = ($now - $proc.StartTime).TotalMinutes } catch { }

    $line = '{0},{1},{2:F1},{3:F1},{4:F1},{5:F1},{6:F1},{7:F1},{8:F1},{9},{10},{11:F1},{12}' -f `
        $now.ToString('yyyy-MM-dd HH:mm:ss'), $pid0, $uptimeMin, $cpuPct,
        ($proc.WorkingSet64 / 1MB), ($proc.PrivateMemorySize64 / 1MB),
        ($proc.PagedMemorySize64 / 1MB), ($proc.VirtualMemorySize64 / 1MB),
        ($proc.PeakWorkingSet64 / 1MB), $proc.HandleCount, $proc.Threads.Count,
        $tempMb, $tmps.Count
    Add-Content -LiteralPath $csv -Value $line -Encoding UTF8
    $n++

    Write-Host ("{0}  priv={1,7:F1}MB  ws={2,7:F1}MB  cpu={3,5:F1}%  temp={4,6:F1}MB  h={5} t={6}" -f `
        $now.ToString('HH:mm:ss'), ($proc.PrivateMemorySize64 / 1MB), ($proc.WorkingSet64 / 1MB),
        $cpuPct, $tempMb, $proc.HandleCount, $proc.Threads.Count)

    if ($CdbEveryMin -gt 0 -and $now -ge $nextCdb) {
        Note "抓 cdb 快照（进程暂停约 2 秒；首次要下符号会久得多）"
        Invoke-Cdb $pid0
        $nextCdb = $now.AddMinutes($CdbEveryMin)
    }

    if ($Hours -gt 0 -and ($now - $t0).TotalHours -ge $Hours) {
        Note "到达 $Hours 小时，停止采样（共 $n 个样本）"
        break
    }

    Start-Sleep -Seconds $IntervalSec
}

Note "结束。csv=$csv"
