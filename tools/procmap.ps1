# 进程内存区域勘探：按大小列出 MEM_PRIVATE / MEM_MAPPED 区域，并给出每块头部内容。
# 用来回答"这 6 GB 到底是一块什么内存"——不依赖调试符号，只看 VirtualQueryEx 与字节。
#
#   powershell -File tools\procmap.ps1                 # 按进程名找
#   powershell -File tools\procmap.ps1 -Id 1234        # 指定 pid
#   powershell -File tools\procmap.ps1 -Top 20 -Peek 96
param(
    [string]$Name = 'CIMTools',
    [int]$Id = 0,
    [int]$Top = 12,
    [int]$Peek = 64
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class PM {
    [StructLayout(LayoutKind.Explicit, Size=48)]
    public struct MBI {
        [FieldOffset(0)]  public IntPtr BaseAddress;
        [FieldOffset(8)]  public IntPtr AllocationBase;
        [FieldOffset(16)] public uint AllocationProtect;
        [FieldOffset(24)] public IntPtr RegionSize;
        [FieldOffset(32)] public uint State;
        [FieldOffset(36)] public uint Protect;
        [FieldOffset(40)] public uint Type;
    }
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern int VirtualQueryEx(IntPtr h, IntPtr addr, out MBI mbi, IntPtr len);
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool ReadProcessMemory(IntPtr h, IntPtr addr, byte[] buf, IntPtr size, out IntPtr read);
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool CloseHandle(IntPtr h);
}
'@

if ($Id -le 0) {
    $p = Get-Process -Name $Name -ErrorAction SilentlyContinue | Sort-Object WorkingSet64 -Descending | Select-Object -First 1
    if (-not $p) { Write-Host "没找到进程 $Name"; exit 1 }
    $Id = $p.Id
}

# 0x0410 = QUERY_INFORMATION | VM_READ
$h = [PM]::OpenProcess(0x0410, $false, $Id)
if ($h -eq [IntPtr]::Zero) {
    Write-Host "打开进程失败（可能需要管理员）：$([ComponentModel.Win32Exception]::new([Runtime.InteropServices.Marshal]::GetLastWin32Error()).Message)"
    exit 1
}

$regions = New-Object System.Collections.Generic.List[object]
$addr = [IntPtr]::Zero
$mbi = New-Object PM+MBI
$sz = [Runtime.InteropServices.Marshal]::SizeOf([type][PM+MBI])

while ($true) {
    $r = [PM]::VirtualQueryEx($h, $addr, [ref]$mbi, [IntPtr]$sz)
    if ($r -eq 0) { break }
    $size = [int64]$mbi.RegionSize
    if ($size -gt 0) {
        $regions.Add([pscustomobject]@{
            Base   = [int64]$mbi.BaseAddress
            Size   = $size
            State  = $mbi.State
            Type   = $mbi.Type
            Prot   = $mbi.Protect
        })
    }
    $next = [int64]$mbi.BaseAddress + $size
    if ($next -le [int64]$addr) { break }
    $addr = [IntPtr]$next
}

$stateName = @{ 0x1000 = 'reserve'; 0x2000 = 'commit'; 0x10000 = 'free' }
$typeName  = @{ 0x20000 = 'PRIVATE'; 0x40000 = 'MAPPED'; 0x1000000 = 'IMAGE' }

function Read-Peek([int64]$base, [int]$n) {
    $buf = New-Object byte[] $n
    $read = [IntPtr]::Zero
    if (-not [PM]::ReadProcessMemory($h, [IntPtr]$base, $buf, [IntPtr]$n, [ref]$read)) { return $null }
    $got = [int]$read
    if ($got -le 0) { return $null }
    return $buf[0..($got-1)]
}

function Show-Bytes($bytes) {
    if (-not $bytes) { return '(无法读取)' }
    $hex = ($bytes | ForEach-Object { $_.ToString('x2') }) -join ' '
    $txt = -join ($bytes | ForEach-Object { if ($_ -ge 32 -and $_ -lt 127) { [char]$_ } else { '.' } })
    return "$($hex.Substring(0,[Math]::Min(95,$hex.Length)))  |$txt|"
}

Write-Host "==== pid=$Id ===="
$sum = $regions | Group-Object Type | ForEach-Object {
    $t = [int]$_.Name
    $label = if ($typeName.ContainsKey($t)) { $typeName[$t] } else { "0x$($_.Name)" }
    [pscustomobject]@{
        Type = $label
        N    = $_.Count
        MB   = [math]::Round((($_.Group | Measure-Object Size -Sum).Sum) / 1MB, 1)
    }
}
$sum | Sort-Object MB -Descending | Format-Table -AutoSize | Out-String | Write-Host

$commitPrivate = ($regions | Where-Object { $_.Type -eq 0x20000 -and $_.State -eq 0x2000 } |
                  Measure-Object Size -Sum).Sum / 1MB

Write-Host ("已提交的 MEM_PRIVATE 合计 {0:N1} MB；下面按大小列前 {1} 块（含保留区）" -f $commitPrivate, $Top)
Write-Host ''

$regions | Where-Object { $_.Type -eq 0x20000 -and $_.State -ne 0x10000 } |
    Sort-Object Size -Descending | Select-Object -First $Top | ForEach-Object {
    $mb = [math]::Round($_.Size / 1MB, 1)
    $st = $stateName[[int]$_.State]
    $pr = '0x{0:X}' -f $_.Prot
    $head = Read-Peek $_.Base ([Math]::Min($Peek, 256))
    Write-Host ("0x{0:X12}  {1,9} MB  {2,-7} {3,-6}  {4}" -f $_.Base, $mb, $st, $pr, (Show-Bytes $head))
}

[PM]::CloseHandle($h) | Out-Null
