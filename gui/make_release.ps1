# Assemble a self-contained Windows folder that can be zipped and double-clicked.
#
#   powershell -ExecutionPolicy Bypass -File .\make_release.ps1 [-Out <dir>]
#
# The result contains the launcher, the QEMU runtime, the Python helper
# scripts and an empty firmware\ folder.  It deliberately carries **no
# firmware**: put your own 16 MiB flash0.bin / flash1.bin into firmware\ and
# the launcher finds them on first start.
param(
    [string]$Out = ''
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$root = Split-Path -Parent $here                    # <repo> (gui -> repo)
if (-not $Out) { $Out = Join-Path $root 'release\ninebot-dashboard' }

$guiExe = Join-Path $here 'ninebot-qemu-launcher.exe'
if (-not (Test-Path $guiExe)) {
    Write-Host 'launcher not built yet; building it first...'
    & (Join-Path $here 'build_gui.ps1')
    if ($LASTEXITCODE -and $LASTEXITCODE -ne 0) { throw "launcher build failed: $LASTEXITCODE" }
}
if (-not (Test-Path $guiExe)) { throw "launcher still missing after build: $guiExe" }

# QEMU runtime: next to the launcher, or in a dist folder at or above the repo
# root.  Walking upwards keeps this working both for a published clone (dist\
# beside the sources) and for a checkout nested inside a larger workspace.
function Find-QemuDir([string]$start) {
    $dir = $start
    for ($i = 0; $i -lt 4 -and $dir; $i++) {
        if (Test-Path (Join-Path $dir 'qemu-system-arm.exe')) { return $dir }
        foreach ($sub in 'dist','qemu\dist','qemu\build','build') {
            $c = Join-Path $dir $sub
            if (Test-Path (Join-Path $c 'qemu-system-arm.exe')) { return $c }
        }
        $parent = Split-Path -Parent $dir
        if (-not $parent -or $parent -eq $dir) { break }
        $dir = $parent
    }
    return $null
}

$qemuDir = Find-QemuDir $here
if (-not $qemuDir) {
    throw 'qemu-system-arm.exe not found; build it first (build.ps1) or put a dist folder beside the repo root'
}

# Python helpers: published layout or the development folder.
$toolsDir = Join-Path $root 'contrib\ninebot\tools'
if (-not (Test-Path (Join-Path $toolsDir 'vcu_bridge.py'))) {
    # checkout nested one level deeper, e.g. <workspace>\qemu\src
    $toolsDir = Join-Path $root 'qemu\src\contrib\ninebot\tools'
}
if (-not (Test-Path (Join-Path $toolsDir 'vcu_bridge.py'))) {
    throw 'vcu_bridge.py not found under contrib/ninebot/tools'
}

# Release extras (start.cmd, readme templates, firmware note).
$tplDir = Join-Path $root 'contrib\ninebot\release'
if (-not (Test-Path (Join-Path $tplDir 'start.cmd'))) {
    $tplDir = Join-Path $root 'qemu\src\contrib\ninebot\release'
}

if (Test-Path $Out) { Remove-Item $Out -Recurse -Force }
New-Item -ItemType Directory -Force $Out | Out-Null

Copy-Item $guiExe $Out
Get-ChildItem $qemuDir -File | Where-Object { $_.Name -notmatch '\.(bak|pre-reorg-bak|tmp)$' } | Copy-Item -Destination $Out
if (Test-Path (Join-Path $qemuDir 'share')) { Copy-Item (Join-Path $qemuDir 'share') $Out -Recurse }

$outTools = Join-Path $Out 'tools'
New-Item -ItemType Directory -Force $outTools | Out-Null
foreach ($name in 'vcu_bridge.py','vcu_registers.json','nsh_console.py','tpms_controller.py',
                  'rptun_autostart.py','nor_workspace.py','offline_telemetry.py',
                  'telemetry_topics.json','desktop_cast.py') {
    $src = Join-Path $toolsDir $name
    if (Test-Path $src) { Copy-Item $src $outTools }
}

$outFirmware = Join-Path $Out 'firmware'
New-Item -ItemType Directory -Force $outFirmware | Out-Null
foreach ($name in 'start.cmd','firmware-README.txt','README-zh.txt','README.md') {
    $src = Join-Path $tplDir $name
    if (Test-Path $src) {
        if ($name -eq 'firmware-README.txt') { Copy-Item $src (Join-Path $outFirmware 'README.txt') }
        else { Copy-Item $src $Out }
    }
}

$size = (Get-ChildItem $Out -Recurse -File | Measure-Object Length -Sum).Sum / 1MB
Write-Host ("release folder: {0}" -f $Out)
Write-Host ("  {0:N1} MB, {1} files" -f $size, (Get-ChildItem $Out -Recurse -File).Count)
Write-Host '  double-click start.cmd (or ninebot-qemu-launcher.exe)'
