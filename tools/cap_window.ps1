# cap_window.ps1 —— 抓整窗（含标题栏、边框）到 PNG。
#
# 为什么需要它：CUI 内置的 CUI_SCREENSHOT 只截客户区，而窗口的非客户区是 DWM
# 画的——主题联动（深色标题栏）、窗口边框这类改动在客户区截图里根本看不到。
# PrintWindow(..., PW_RENDERFULLCONTENT=2) 会把 DWM 合成后的整窗画进来。
#
# 用法（PowerShell）：
#     $p = Start-Process .\win32\x64\Release\CIMTools.exe -PassThru
#     Start-Sleep -Milliseconds 2000
#     .\tools\cap_window.ps1 -ProcessId $p.Id -Out build\verify\whole.png
# 或者直接给窗口句柄：-Hwnd 1234567
# 也可以用 -Title 匹配窗口标题，省掉拿 pid 的步骤。
#
# 注意：
#   * PNG 尺寸 = 窗口像素尺寸；客户区从 y ≈ 标题栏高度 开始（100% 缩放约 32）。
#   * 目标进程必须是"有窗口且没最小化"的；隐藏窗口抓到的是黑的。
#   * 进程若以管理员身份运行，本脚本也需要同样权限（否则 PrintWindow 返回 False）。

param(
    [int]$Hwnd = 0,
    [int]$ProcessId = 0,
    [string]$Title = "",
    [Parameter(Mandatory = $true)][string]$Out
)

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public class CimCap {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
}
"@
Add-Type -AssemblyName System.Drawing

$h = [IntPtr]$Hwnd
if ($h -eq [IntPtr]::Zero -and $ProcessId -ne 0) {
    $p = Get-Process -Id $ProcessId -ErrorAction Stop
    $p.Refresh()
    $h = $p.MainWindowHandle
}
if ($h -eq [IntPtr]::Zero -and $Title -ne "") {
    $p = Get-Process | Where-Object { $_.MainWindowTitle -like "*$Title*" } | Select-Object -First 1
    if ($p) { $p.Refresh(); $h = $p.MainWindowHandle }
}
if ($h -eq [IntPtr]::Zero) { throw "找不到窗口：给 -Hwnd / -ProcessId / -Title 之一" }
if ([CimCap]::IsIconic($h)) { throw "窗口已最小化，先还原再抓" }

$r = New-Object CimCap+RECT
if (-not [CimCap]::GetWindowRect($h, [ref]$r)) { throw "GetWindowRect 失败" }
$w = $r.Right - $r.Left
$hgt = $r.Bottom - $r.Top
if ($w -le 0 -or $hgt -le 0) { throw "窗口尺寸异常：${w}x${hgt}" }

$bmp = New-Object System.Drawing.Bitmap $w, $hgt
$g = [System.Drawing.Graphics]::FromImage($bmp)
$hdc = $g.GetHdc()
$ok = [CimCap]::PrintWindow($h, $hdc, 2)
$g.ReleaseHdc($hdc)
$g.Dispose()

$dir = Split-Path -Parent $Out
if ($dir -and -not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir | Out-Null }
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()

"ok=$ok size=${w}x${hgt} out=$Out"
if (-not $ok) { exit 1 }
