param(
    [int]$Frames = 300,
    [string]$Exe = "$PSScriptRoot\..\win32\x64\Release\CIMTools.exe",
    [string]$LogFile = "",
    [int]$Warmup = 0,
    [switch]$NoVSync,
    [int]$Runs = 1
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $Exe)) {
    throw "找不到可执行文件 $Exe，请先运行 tools/build_app.sh"
}
if ($Runs -lt 1) { $Runs = 1 }
$logArg = ""
if ($LogFile) {
    if (-not (Test-Path -LiteralPath $LogFile)) { throw "找不到日志文件 $LogFile" }
    $logArg = (Resolve-Path -LiteralPath $LogFile).Path
}

$results = @{}
$benchCfg = "$PSScriptRoot\..\build\bench_cfg"
Remove-Item -LiteralPath $benchCfg -Recurse -Force -ErrorAction SilentlyContinue
$env:CIM_CONFIG_DIR = $benchCfg
try {
    foreach ($renderer in @('opengl', 'd3d12')) {
        $samples = @()
        for ($run = 1; $run -le $Runs; $run++) {
            Write-Host "=== $renderer ($run/$Runs) ==="
            $env:CUI_RENDERER = $renderer
            $env:CUI_RENDER_BENCH = '1'
            $env:CUI_SCREENSHOT = "$PSScriptRoot\..\build\bench_$renderer.png"
            $env:CUI_SCREENSHOT_FRAMES = [string]($Frames + $Warmup)
            $env:CUI_RENDER_BENCH_WARMUP = [string]$Warmup
            if ($NoVSync) { $env:CUI_NO_VSYNC = '1' }
            else { Remove-Item Env:CUI_NO_VSYNC -ErrorAction SilentlyContinue }
            $benchFile = "$PSScriptRoot\..\build\bench_$renderer.txt"
            Remove-Item -LiteralPath $benchFile -Force -ErrorAction SilentlyContinue
            $env:CUI_RENDER_BENCH_FILE = $benchFile
            if ($logArg) {
                $proc = Start-Process -FilePath $Exe -ArgumentList @("`"$logArg`"") -PassThru -Wait
            } else {
                $proc = Start-Process -FilePath $Exe -PassThru -Wait
            }
            if ($proc.ExitCode -ne 0) { Write-Warning "$renderer 进程退出码 $($proc.ExitCode)" }
            if (-not (Test-Path -LiteralPath $benchFile)) { continue }
            $benchText = [System.IO.File]::ReadAllText((Resolve-Path -LiteralPath $benchFile).Path)
            if ($benchText -match 'renderer=(\S+) frames=(\d+) render_ms=([0-9.]+) frame_ms=([0-9.]+)') {
                $sample = [pscustomobject]@{
                    Renderer = $Matches[1]
                    Frames = [int]$Matches[2]
                    RenderMs = [double]$Matches[3]
                    FrameMs = [double]$Matches[4]
                }
                $samples += $sample
                Write-Host ("  frames={0} render_ms={1:N3} frame_ms={2:N3}" -f $sample.Frames, $sample.RenderMs, $sample.FrameMs)
            }
            Remove-Item -LiteralPath $benchFile -Force -ErrorAction SilentlyContinue
        }
        if ($samples.Count -gt 0) {
            $results[$renderer] = [pscustomobject]@{
                RenderMs = ($samples | Measure-Object RenderMs -Average).Average
                FrameMs = ($samples | Measure-Object FrameMs -Average).Average
            }
        }
    }

    if ($results.ContainsKey('opengl') -and $results.ContainsKey('d3d12')) {
        Write-Host "=== comparison (avg) ==="
        $gl = $results['opengl']
        $d3d = $results['d3d12']
        $glFps = 1000.0 / $gl.FrameMs
        $d3dFps = 1000.0 / $d3d.FrameMs
        Write-Host ("OpenGL render_ms={0:N3}, frame_ms={1:N3}, FPS={2:N1}" -f $gl.RenderMs, $gl.FrameMs, $glFps)
        Write-Host ("D3D12  render_ms={0:N3}, frame_ms={1:N3}, FPS={2:N1}" -f $d3d.RenderMs, $d3d.FrameMs, $d3dFps)
        Write-Host ("D3D12 相对 OpenGL: render_ms {0:N1}%, frame_ms {1:N1}%, FPS {2:N1}%" -f (($d3d.RenderMs / $gl.RenderMs - 1.0) * 100.0), (($d3d.FrameMs / $gl.FrameMs - 1.0) * 100.0), (($d3dFps / $glFps - 1.0) * 100.0))
    }
} finally {
    Remove-Item Env:CIM_CONFIG_DIR -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $benchCfg -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item Env:CUI_RENDERER -ErrorAction SilentlyContinue
    Remove-Item Env:CUI_RENDER_BENCH -ErrorAction SilentlyContinue
    Remove-Item Env:CUI_RENDER_BENCH_WARMUP -ErrorAction SilentlyContinue
    Remove-Item Env:CUI_RENDER_BENCH_FILE -ErrorAction SilentlyContinue
    Remove-Item Env:CUI_NO_VSYNC -ErrorAction SilentlyContinue
    Remove-Item Env:CUI_SCREENSHOT -ErrorAction SilentlyContinue
    Remove-Item Env:CUI_SCREENSHOT_FRAMES -ErrorAction SilentlyContinue
}
