# ============================================================================
#  tools/memwatch-report.ps1 —— 读 memwatch 采的 CSV，出趋势 / 拟合 / 判读
# ----------------------------------------------------------------------------
#  用法（在仓库根目录，默认取 build\memwatch 下最新的 samples-*.csv）：
#    powershell -NoProfile -ExecutionPolicy Bypass -File tools\memwatch-report.ps1
#    powershell ... -File tools\memwatch-report.ps1 -Csv build\memwatch\samples-20261203-010000.csv
#    powershell ... -File tools\memwatch-report.ps1 -OutFile build\memwatch\report.txt
#
#  它回答四个问题：
#    1) 到底哪个计数器在长：私有内存（Private）还是工作集（WorkingSet）？
#    2) 长得多快：线性拟合的 MB/小时，以及是否有阶跃（一次性跳变）。
#    3) 与临时文件的关系：工作集是不是只是在映射 %TEMP%\uv*.tmp 的页？
#    4) 有没有句柄 / 线程泄漏伴生。
# ============================================================================
param(
    [string]$Csv = '',
    [string]$Dir = 'build\memwatch',
    [string]$OutFile = ''
)

$ErrorActionPreference = 'Stop'
$inv = [Globalization.CultureInfo]::InvariantCulture
$root = Split-Path -Parent $PSScriptRoot
if (-not $root) { $root = (Get-Location).Path }
Set-Location $root

if (-not $Csv) {
    $d = Join-Path $root $Dir
    $f = Get-ChildItem -Path $d -Filter 'samples-*.csv' -File -ErrorAction SilentlyContinue |
         Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $f) { Write-Host "在 $d 下找不到 samples-*.csv" -ForegroundColor Red; exit 2 }
    $Csv = $f.FullName
}
if (-not (Test-Path -LiteralPath $Csv)) { Write-Host "文件不存在：$Csv" -ForegroundColor Red; exit 2 }

$rows = @(Import-Csv -LiteralPath $Csv)
if ($rows.Count -lt 2) { Write-Host "样本太少（$($rows.Count) 条），至少需要 2 条" -ForegroundColor Red; exit 2 }

function Num($v) { return [double]::Parse($v, $inv) }

$t0 = [datetime]::ParseExact($rows[0].ts, 'yyyy-MM-dd HH:mm:ss', $inv)
$pts = New-Object System.Collections.ArrayList
foreach ($r in $rows) {
    $t = [datetime]::ParseExact($r.ts, 'yyyy-MM-dd HH:mm:ss', $inv)
    $o = [pscustomobject]@{
        h        = ($t - $t0).TotalHours
        ts       = $t
        cpu      = Num $r.cpu_pct
        ws       = Num $r.ws_mb
        priv     = Num $r.private_mb
        commit   = Num $r.commit_mb
        virt     = Num $r.virtual_mb
        handles  = Num $r.handles
        threads  = Num $r.threads
        temp     = Num $r.temp_mb
        tempf    = Num $r.temp_files
    }
    [void]$pts.Add($o)
}

function Slope($sel) {           # 最小二乘，返回 单位/小时
    $n = 0; $sx = 0.0; $sy = 0.0; $sxy = 0.0; $sxx = 0.0
    foreach ($p in $pts) {
        $x = $p.h; $y = & $sel $p
        $n++; $sx += $x; $sy += $y; $sxy += $x * $y; $sxx += $x * $x
    }
    if ($n -lt 2) { return 0.0 }
    $den = $n * $sxx - $sx * $sx
    if ([math]::Abs($den) -lt 1e-9) { return 0.0 }
    return ($n * $sxy - $sx * $sy) / $den
}

$first = $pts[0]
$last  = $pts[$pts.Count - 1]
$spanH = [math]::Max($last.h - $first.h, 1e-6)

$lines = New-Object System.Collections.ArrayList
function Emit([string]$s = '') {
    if ($s -eq '') { [void]$lines.Add(' ') } else { [void]$lines.Add($s) }
}

Emit "==== memwatch 报告 ===="
Emit ("文件      : {0}" -f $Csv)
Emit ("窗口      : {0} → {1}  （{2:F2} 小时，{3} 个样本，间隔约 {4:F0} 秒）" -f `
    $first.ts.ToString('MM-dd HH:mm:ss'), $last.ts.ToString('MM-dd HH:mm:ss'),
    $spanH, $pts.Count, ($spanH * 3600 / [math]::Max($pts.Count - 1, 1)))
Emit ''

# ---- 1. 总量与斜率 --------------------------------------------------------
Emit "---- 总量与线性拟合 ----"
Emit ("{0,-12} {1,10} {2,10} {3,12} {4,12}" -f '计数器', '起始', '结束', '净增', '拟合斜率/小时')
foreach ($m in @(
        @('私有 Private', 'MB', { param($p) $p.priv }),
        @('工作集 WS',    'MB', { param($p) $p.ws }),
        @('提交 Commit',  'MB', { param($p) $p.commit }),
        @('虚拟 Virtual', 'MB', { param($p) $p.virt }),
        @('临时文件',     'MB', { param($p) $p.temp }),
        @('句柄',         '',   { param($p) $p.handles }),
        @('线程',         '',   { param($p) $p.threads }))) {
    $sel = $m[2]
    $a = & $sel $first; $b = & $sel $last
    $s = Slope $sel
    Emit ("{0,-12} {1,10:F1} {2,10:F1} {3,12:F1} {4,12:F1} {5}" -f $m[0], $a, $b, ($b - $a), $s, $m[1])
}
Emit ''

# ---- 2. CPU --------------------------------------------------------------
$cpuAvg = ($pts | Measure-Object -Property cpu -Average).Average
$cpuMax = ($pts | Measure-Object -Property cpu -Maximum).Maximum
Emit ("---- CPU ---- 平均 {0:F1}%  峰值 {1:F1}%  （按 {2} 逻辑核折算）" -f `
    $cpuAvg, $cpuMax, [Environment]::ProcessorCount)
Emit ''

# ---- 3. 逐小时 ------------------------------------------------------------
Emit "---- 逐小时 ----"
Emit ("{0,4} {1,5} {2,9} {3,9} {4,9} {5,9} {6,9} {7,7} {8,6} {9,6}" -f `
     '时', '样本', '私有均', '私有最大', 'WS均', 'WS最大', '临时均', 'CPU%', '句柄', '线程')
$buckets = $pts | Group-Object { [int][math]::Floor($_.h) } | Sort-Object { [int]$_.Name }
foreach ($b in $buckets) {
    $g = $b.Group
    Emit ("{0,4} {1,5} {2,9:F1} {3,9:F1} {4,9:F1} {5,9:F1} {6,9:F1} {7,7:F1} {8,6:F0} {9,6:F0}" -f `
        $b.Name,
        $g.Count,
        ($g | Measure-Object -Property priv -Average).Average,
        ($g | Measure-Object -Property priv -Maximum).Maximum,
        ($g | Measure-Object -Property ws -Average).Average,
        ($g | Measure-Object -Property ws -Maximum).Maximum,
        ($g | Measure-Object -Property temp -Average).Average,
        ($g | Measure-Object -Property cpu -Average).Average,
        ($g | Measure-Object -Property handles -Average).Average,
        ($g | Measure-Object -Property threads -Average).Average)
}
Emit ''

# ---- 4. 阶跃检测（相邻样本跳变最大的几次）---------------------------------
$jumps = New-Object System.Collections.ArrayList
for ($i = 1; $i -lt $pts.Count; $i++) {
    $d = $pts[$i].priv - $pts[$i - 1].priv
    if ($d -gt 0) {
        [void]$jumps.Add([pscustomobject]@{ d = $d; ts = $pts[$i].ts; at = $pts[$i].h })
    }
}
$topJumps = $jumps | Sort-Object d -Descending | Select-Object -First 5
$sumJump = 0.0
foreach ($j in $jumps) { $sumJump += $j.d }
Emit ("---- 私有内存增量构成 ---- 所有正增量合计 {0:F1} MB；最大 5 次：" -f $sumJump)
foreach ($j in $topJumps) {
    Emit ("   +{0,7:F1} MB  @ {1}" -f $j.d, $j.ts.ToString('MM-dd HH:mm:ss'))
}
Emit ''

# ---- 4b. cdb 快照（!address -summary）-------------------------------------
function Mb([string]$num, [string]$unit) {
    $v = [double]::Parse($num, $inv)
    switch ($unit.ToLower()) {
        'kb' { return $v / 1024 }
        'gb' { return $v * 1024 }
        'tb' { return $v * 1024 * 1024 }
        default { return $v }
    }
}

$cdbPath = [IO.Path]::ChangeExtension($Csv, '.cdb.txt')
if (Test-Path -LiteralPath $cdbPath) {
    $txt = Get-Content -LiteralPath $cdbPath -Encoding UTF8
    Emit "---- 调试器快照（!address -summary）----"
    Emit ("{0,20} {1,9} {2,9} {3,9} {4,6} {5,6}" -f '时刻', '提交MB', '私有RW', '映射MB', '私区', '提区')
    # !address 的几段是依次输出的：先 Type Summary（MEM_PRIVATE），
    # 再 State Summary（MEM_COMMIT），最后 Protect Summary（PAGE_READWRITE）。
    # 所以先收集，遇到下一个 SNAPSHOT 头（或文件末尾）再落一行。
    $ts = ''; $privRgn = 0; $mapMb = 0.0; $rwMb = 0.0; $commitMb = 0.0; $commitRgn = 0
    $flush = {
        if ($ts -ne '' -and $commitMb -gt 0) {
            Emit ("{0,20} {1,9:F1} {2,9:F1} {3,9:F1} {4,6} {5,6}" -f `
                $ts, $commitMb, $rwMb, $mapMb, $privRgn, $commitRgn)
        }
    }
    foreach ($ln in $txt) {
        if ($ln -match '==== SNAPSHOT (\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2})') {
            & $flush
            $ts = $matches[1]; $privRgn = 0; $mapMb = 0.0; $rwMb = 0.0; $commitMb = 0.0; $commitRgn = 0
            continue
        }
        if ($ln -match '^MEM_PRIVATE\s+(\d+)\s+\S+\s+\(\s*([\d\.]+)\s*(\w\w)\)') {
            $privRgn = [int]$matches[1]
        }
        if ($ln -match '^MEM_MAPPED\s+(\d+)\s+\S+\s+\(\s*([\d\.]+)\s*(\w\w)\)') {
            $mapMb = Mb $matches[2] $matches[3]
        }
        if ($ln -match '^PAGE_READWRITE\s+\d+\s+\S+\s+\(\s*([\d\.]+)\s*(\w\w)\)') {
            $rwMb = Mb $matches[1] $matches[2]
        }
        if ($ln -match '^MEM_COMMIT\s+(\d+)\s+\S+\s+\(\s*([\d\.]+)\s*(\w\w)\)') {
            $commitRgn = [int]$matches[1]; $commitMb = Mb $matches[2] $matches[3]
        }
    }
    & $flush
    Emit ''
} else {
    Emit "（本次没有 cdb 快照；开 -CdbEveryMin 30 可拿到私有/映射的地址级分解）"
    Emit ''
}

# ---- 5. 判读 --------------------------------------------------------------
$sPriv = Slope { param($p) $p.priv }
$sWs   = Slope { param($p) $p.ws }
$sTemp = Slope { param($p) $p.temp }
$sHnd  = Slope { param($p) $p.handles }
$sThr  = Slope { param($p) $p.threads }
$dPriv = $last.priv - $first.priv
$dWs   = $last.ws - $first.ws

Emit "==== 判读 ===="
$verdict = @()
$shortWin = $spanH -lt 0.5
if ($shortWin) {
    $verdict += ("窗口只有 {0:F0} 分钟：斜率是按小时外推的，只能当趋势；下面的结论要等整夜数据复核。" -f ($spanH * 60))
}

if ([math]::Abs($dPriv) -lt 64) {
    $verdict += ("私有内存基本平稳（净增 {0:F1} MB，拟合 {1:F1} MB/小时）：这段窗口里没有堆泄漏。" -f $dPriv, $sPriv)
} elseif ($sPriv -lt -150) {
    $verdict += ("私有内存在下降（{0:F1} MB/小时）：多半是缓存被回收或工作集被裁剪，正常现象。" -f $sPriv)
} elseif ($sPriv -gt 150) {
    $verdict += ("私有内存在**线性增长**：{0:F1} MB/小时，净增 {1:F1} MB —— 指向分配后未释放（泄漏，或按数据量累积且从不缩容的缓存）。" -f $sPriv, $dPriv)
} else {
    $verdict += ("私有内存**阶跃式**增长（净增 {0:F1} MB，拟合仅 {1:F1} MB/小时）—— 更像某几个一次性动作（打开大文件 / 建索引 / 触发首帧重排）撑上去的，而不是每帧漏。" -f $dPriv, $sPriv)
}

if ($topJumps.Count -gt 0 -and $dPriv -gt 64 -and $topJumps[0].d -gt 0.4 * $dPriv) {
    $verdict += ("最大的一次跳变是 +{0:F1} MB @ {1}，占净增的 {2:P0} —— 优先查这一刻发生了什么（打开串口 / 载入文件 / 切页）。" -f `
        $topJumps[0].d, $topJumps[0].ts.ToString('HH:mm:ss'), ($topJumps[0].d / $dPriv))
}

if ($last.temp -gt 16 -and ($dWs - $dPriv) -gt 64) {
    $verdict += ("工作集比私有内存多涨了 {0:F1} MB，临时文件当前 {1:F1} MB —— 这部分是 MapViewOfFile 的文件页，可被系统回收，不是泄漏。" -f `
        ($dWs - $dPriv), $last.temp)
}
if ($last.temp -gt 256) {
    $verdict += ("临时文件已 {0:F1} MB，建议给每路设上限（滚动裁剪），否则工作集迟早贴着文件大小。" -f $last.temp)
}
if (-not $shortWin -and $sHnd -gt 30) {
    $verdict += ("句柄以 {0:F0} 个/小时增长 —— 有句柄泄漏，常见于文件/串口/GDI 对象没关。" -f $sHnd)
}
if (-not $shortWin -and $sThr -gt 2) {
    $verdict += ("线程数以 {0:F1} 个/小时增长 —— 有线程或线程池任务没退出。" -f $sThr)
}
if ($cpuAvg -gt 8) {
    $verdict += ("长时间占用 {0:F1}% CPU（峰值 {1:F1}%）—— 结合持续重排 + 每帧全量跑规则来解释。" -f $cpuAvg, $cpuMax)
}
if ($verdict.Count -eq 0) { $verdict += "各项都在正常范围。" }

$i = 1
foreach ($v in $verdict) { Emit ("  {0}. {1}" -f $i, $v); $i++ }
Emit ''

# ---- 6. 后续动作 ----------------------------------------------------------
Emit "==== 下一步 ===="
if ($dPriv -gt 128) {
    Emit "  私有内存确认在长 → 用 UMDH 抓分配栈（需管理员 + 重启程序）："
    Emit "    gflags /i win32\x64\Release\CIMTools.exe +ust"
    Emit "    启动程序，跑 20 分钟后：umdh -p:<pid> -f:build\memwatch\umdh1.log"
    Emit "    再跑 20 分钟：          umdh -p:<pid> -f:build\memwatch\umdh2.log"
    Emit "    umdh build\memwatch\umdh1.log build\memwatch\umdh2.log > build\memwatch\umdh-diff.txt"
    Emit "  这条链能看到「哪一行代码分配的、涨了多少」，比只看曲线有用得多。"
} elseif ($last.temp -gt 128) {
    Emit "  私有内存不涨而临时文件在涨 → 数据落到盘上，工作集只是映射页；要做的是给临时文件设上限，不是找泄漏。"
} else {
    Emit "  这段窗口里私有内存没有明显增长：说明该场景不涨。换成复现时的场景（开串口、持续收数据）用同样命令再采一次。"
}

$lines | ForEach-Object { Write-Output $_ }

if ($OutFile) {
    $p = Join-Path $root $OutFile
    $lines -join "`r`n" | Out-File -LiteralPath $p -Encoding UTF8
    Write-Output "`n已写入 $p"
}
