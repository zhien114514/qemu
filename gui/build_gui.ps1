# Build ninebot-qemu-launcher.exe (Material 3 UI, Dear ImGui, Direct3D 11).
#
#   powershell -ExecutionPolicy Bypass -File .\build_gui.ps1
#
# Requirements:
#   * MSYS2 UCRT64 g++  (set -Msys2Root if it is not the default below)
#   * The third-party sources in .\third_party  (already bundled)
#
# Optional -Msys2Root <path> points at an MSYS2 installation whose
# ucrt64\bin\g++.exe is used; the default is the toolchain this project was
# developed with.  Nothing is installed system-wide.
param(
    [string]$Msys2Root = ''
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot

# Locate an MSYS2 installation unless the caller named one.  Nothing about the
# host drive layout is assumed.
if (-not $Msys2Root) {
    $candidates = @(
        'C:\msys64',
        'D:\msys64',
        (Join-Path $env:ProgramFiles 'msys64'),
        (Join-Path ${env:ProgramFiles(x86)} 'msys64'),
        (Join-Path $env:SystemDrive 'msys64')
    )
    foreach ($c in $candidates) {
        if ($c -and (Test-Path (Join-Path $c 'ucrt64\bin\g++.exe'))) { $Msys2Root = $c; break }
    }
}
$compiler = ''
if ($Msys2Root) {
    $compiler = Join-Path $Msys2Root 'ucrt64\bin\g++.exe'
    if (-not (Test-Path $compiler)) {
        throw "g++ not found: $compiler`nUse -Msys2Root to point at your MSYS2 UCRT64 installation."
    }
} else {
    # Already inside an MSYS2 UCRT64 shell (or any shell with the toolchain on
    # PATH): use that g++ directly.
    $onPath = Get-Command g++ -ErrorAction SilentlyContinue
    if ($onPath) {
        $compiler = $onPath.Source
        $Msys2Root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $compiler))
    } else {
        throw "g++ not found on PATH and no MSYS2 install was detected.`n" +
              "Install MSYS2 (https://www.msys2.org/), then either run this from an" +
              " 'MSYS2 UCRT64' shell or pass -Msys2Root <path>."
    }
}

$imgui = Join-Path $here 'third_party\imgui'
$out = Join-Path $here 'ninebot-qemu-launcher.exe'
$buildTemp = Join-Path $here 'ninebot-qemu-launcher.building.exe'

# The launcher needs 'python.exe' at run time for the helper scripts; pick it
# up from PATH so the build does not depend on any fixed drive layout.
$toolBin = Join-Path $Msys2Root 'ucrt64\bin'
$env:PATH = "$toolBin;$env:PATH"
$buildTmp = Join-Path $here 'build'
New-Item -ItemType Directory -Force -Path $buildTmp | Out-Null
$env:TEMP = $buildTmp
$env:TMP = $buildTmp

$sources = @(
    (Join-Path $here 'launcher_m3.cpp'),
    (Join-Path $imgui 'imgui.cpp'),
    (Join-Path $imgui 'imgui_draw.cpp'),
    (Join-Path $imgui 'imgui_tables.cpp'),
    (Join-Path $imgui 'imgui_widgets.cpp'),
    (Join-Path $imgui 'backends\imgui_impl_win32.cpp'),
    (Join-Path $imgui 'backends\imgui_impl_dx11.cpp'),
    (Join-Path $here 'third_party\d3dcompile_runtime.cpp')
)

$buildArgs = @('-std=c++17', '-O2', '-DUNICODE', '-D_UNICODE', '-municode', '-mwindows',
               '-static', '-static-libgcc', '-static-libstdc++', '-finput-charset=UTF-8',
               "-I$imgui", "-I$here\third_party", "-I$here") + $sources + @(
               '-o', $buildTemp,
               '-ld3d11', '-ldxgi', '-ldwmapi', '-luser32', '-lgdi32', '-lcomdlg32',
               '-lshell32', '-lole32', '-luuid', '-lws2_32')

& $compiler @buildArgs
if ($LASTEXITCODE -ne 0) { throw "g++ exited $LASTEXITCODE" }
Move-Item -Force $buildTemp $out
Write-Host ("Built {0} ({1:N0} bytes)" -f $out, (Get-Item $out).Length)
