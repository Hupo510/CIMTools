param(
    [int]$Frames = 300,
    [string]$Exe = "$PSScriptRoot\..\win32\x64\Release\CIMTools.exe"
)

$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $Exe)) {
    throw "找不到可执行文件 $Exe，请先运行 tools/build_app.sh"
}

$results = @{}
$benchCfg = "$PSScriptRoot\..\build\bench_cfg"
Remove-Item -LiteralPath $benchCfg -Recurse -Force -ErrorAction SilentlyContinue
$env:CIM_CONFIG_DIR = $benchCfg
foreach ($renderer in @('opengl', 'd3d12')) {
    Write-Host "=== $renderer ==="
    $env:CUI_RENDERER = $renderer
    $env:CUI_RENDER_BENCH = '1'
    $env:CUI_SCREENSHOT = "$PSScriptRoot\..\build\bench_$renderer.png"
    $env:CUI_SCREENSHOT_FRAMES = [string]$Frames
    $benchFile = "$PSScriptRoot\..\build\bench_$renderer.txt"
    Remove-Item -LiteralPath $benchFile -Force -ErrorAction SilentlyContinue
    $env:CUI_RENDER_BENCH_FILE = $benchFile
    $proc = Start-Process -FilePath $Exe -PassThru -Wait
    if ($proc.ExitCode -ne 0) { Write-Warning "$renderer 进程退出码 $($proc.ExitCode)" }
}

foreach ($renderer in @('opengl', 'd3d12')) {
    $benchFile = "$PSScriptRoot\..\build\bench_$renderer.txt"
    if (-not (Test-Path -LiteralPath $benchFile)) { continue }
    $benchText = [System.IO.File]::ReadAllText((Resolve-Path -LiteralPath $benchFile))
    if ($benchText -match 'renderer=(\S+) frames=(\d+) render_ms=([0-9.]+) frame_ms=([0-9.]+)') {
        $results[$renderer] = [pscustomobject]@{
            Renderer = $Matches[1]
            Frames = [int]$Matches[2]
            RenderMs = [double]$Matches[3]
            FrameMs = [double]$Matches[4]
        }
    }
}

if ($results.ContainsKey('opengl') -and $results.ContainsKey('d3d12')) {
    Write-Host "=== comparison ==="
    $gl = $results['opengl']
    $d3d = $results['d3d12']
    $glFps = 1000.0 / $gl.FrameMs
    $d3dFps = 1000.0 / $d3d.FrameMs
    Write-Host ("OpenGL frame_ms={0:N3}, FPS={1:N1}" -f $gl.FrameMs, $glFps)
    Write-Host ("D3D12  frame_ms={0:N3}, FPS={1:N1}" -f $d3d.FrameMs, $d3dFps)
    Write-Host ("D3D12 相对 OpenGL frame_ms={0:N1}%" -f (($d3d.FrameMs / $gl.FrameMs - 1.0) * 100.0))
}

Remove-Item Env:CIM_CONFIG_DIR -ErrorAction SilentlyContinue
Remove-Item -LiteralPath $benchCfg -Recurse -Force -ErrorAction SilentlyContinue
Remove-Item Env:CUI_RENDERER -ErrorAction SilentlyContinue
Remove-Item Env:CUI_RENDER_BENCH -ErrorAction SilentlyContinue
Remove-Item Env:CUI_SCREENSHOT -ErrorAction SilentlyContinue
Remove-Item Env:CUI_SCREENSHOT_FRAMES -ErrorAction SilentlyContinue
Remove-Item Env:CUI_RENDER_BENCH_FILE -ErrorAction SilentlyContinue
