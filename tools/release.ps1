# ============================================================================
#  tools/release.ps1 -- build, package and (optionally) publish a GitHub Release.
# ----------------------------------------------------------------------------
#  Usage (from repo root or anywhere):
#    pwsh tools/release.ps1                  # build + stage assets in build/release/
#    pwsh tools/release.ps1 -Publish         # also run `gh release create v<ver>`
#    pwsh tools/release.ps1 -Publish -Draft  # create the release as a draft
#    pwsh tools/release.ps1 -SkipBuild       # reuse win32/x64/Release/CIMTools.exe
#    pwsh tools/release.ps1 -NotesFile CHANGELOG.md
#
#  Assets produced (names are a contract with src/updater.c):
#    CIMTools-v<ver>-win-x64.zip   (CIMTools.exe + Licenses.txt, for web download)
#    CIMTools.exe                (bare exe; updater downloads THIS asset name)
#    CIMTools.exe.deflate        (raw DEFLATE of the bare exe; updater prefers it,
#                                 decompresses with cui_inflate_raw, then verifies
#                                 the bare exe's sha256 digest)
#    SHA256SUMS.txt              (sha256 of zip, bare exe and .deflate)
#
#  Version comes ONLY from src/version.h; the exe's FileVersion must match it
#  (guards against publishing a stale build). GitHub computes the asset digest
#  (sha256) on upload, which is what the updater verifies before installing.
#
#  Requires: Git Bash + MSVC for the build (see AGENTS.md "build");
#            GitHub CLI `gh` (authenticated) only for -Publish.
# ============================================================================
param(
    [switch]$Publish,
    [switch]$Draft,
    [switch]$SkipBuild,
    [string]$NotesFile
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

# ---- 1. version (single source of truth) ------------------------------------
$vh = Get-Content src/version.h -Raw
$maj = [regex]::Match($vh, 'CIM_VER_MAJOR\s+(\d+)').Groups[1].Value
$min = [regex]::Match($vh, 'CIM_VER_MINOR\s+(\d+)').Groups[1].Value
$pat = [regex]::Match($vh, 'CIM_VER_PATCH\s+(\d+)').Groups[1].Value
if (-not ($maj -and $min -and $pat)) { throw 'cannot parse CIM_VER_* from src/version.h' }
$ver = "$maj.$min.$pat"
$tag = "v$ver"
Write-Host "== CIMTools $tag =="

# ---- 2. build ----------------------------------------------------------------
if (-not $SkipBuild) {
    $bash = 'C:\Program Files\Git\bin\bash.exe'
    if (-not (Test-Path $bash)) { $bash = 'bash' }   # PATH bash may be WSL; see AGENTS.md
    & $bash tools/build_app.sh
    if ($LASTEXITCODE -ne 0) { throw 'build failed' }
}
$exe = 'win32/x64/Release/CIMTools.exe'
if (-not (Test-Path $exe)) { throw "missing $exe (run without -SkipBuild)" }
$fv = (Get-Item $exe).VersionInfo.FileVersion
if ($fv -ne $ver) { throw "exe FileVersion '$fv' != version.h '$ver' (stale build?)" }

# ---- 3. stage assets ----------------------------------------------------------
$stage = 'build/release'
New-Item -ItemType Directory -Force $stage | Out-Null
$zipName = "CIMTools-$tag-win-x64.zip"
Copy-Item $exe "$stage/CIMTools.exe" -Force
Copy-Item Licenses.txt "$stage/Licenses.txt" -Force
Compress-Archive -Path "$stage/CIMTools.exe", "$stage/Licenses.txt" `
    -DestinationPath "$stage/$zipName" -Force
# raw DEFLATE（wbits=-15，无 zlib 头），与 updater 的 cui_inflate_raw 对应
& python -c "import sys, zlib; d = open(sys.argv[1], 'rb').read(); c = zlib.compressobj(9, zlib.DEFLATED, -15); open(sys.argv[2], 'wb').write(c.compress(d) + c.flush())" `
    "$stage/CIMTools.exe" "$stage/CIMTools.exe.deflate"
if ($LASTEXITCODE -ne 0) { throw 'deflate compression failed' }
$hashZip = (Get-FileHash "$stage/$zipName" -Algorithm SHA256).Hash.ToLower()
$hashExe = (Get-FileHash "$stage/CIMTools.exe" -Algorithm SHA256).Hash.ToLower()
$hashDeflate = (Get-FileHash "$stage/CIMTools.exe.deflate" -Algorithm SHA256).Hash.ToLower()
Set-Content -Path "$stage/SHA256SUMS.txt" -Encoding ascii `
    -Value "$hashZip  $zipName`n$hashExe  CIMTools.exe`n$hashDeflate  CIMTools.exe.deflate"
Write-Host "staged: $stage/$zipName"
Write-Host "staged: $stage/CIMTools.exe"
Write-Host "staged: $stage/CIMTools.exe.deflate"
Write-Host "staged: $stage/SHA256SUMS.txt"

# ---- 4. release notes ----------------------------------------------------------
$notes = $NotesFile
if (-not $notes) {
    $notes = "$stage/notes.md"
    if (-not (Test-Path $notes)) {
        Set-Content -Path $notes -Encoding utf8 -Value "## CIMTools $tag`n`n- (fill in the changelog before publishing)`n"
    }
    Write-Host "notes template: $notes (edit it, or pass -NotesFile)"
}

# ---- 5. publish -----------------------------------------------------------------
if ($Publish) {
    if (-not (Get-Command gh -ErrorAction SilentlyContinue)) {
        throw "gh not found; assets are staged in $stage -- upload them manually"
    }
    $ghArgs = @('release', 'create', $tag,
        "$stage/$zipName", "$stage/CIMTools.exe", "$stage/CIMTools.exe.deflate",
        "$stage/SHA256SUMS.txt",
        '--title', "CIMTools $tag", '--notes-file', $notes)
    if ($Draft) { $ghArgs += '--draft' }
    & gh @ghArgs
    if ($LASTEXITCODE -ne 0) { throw 'gh release create failed' }
    Write-Host "published $tag"
} else {
    Write-Host 'done. run with -Publish to create the GitHub release.'
}
