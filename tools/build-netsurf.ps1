param(
    [switch]$Dependencies
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot

if ($Dependencies) {
    & (Join-Path $PSScriptRoot "build-netsurf-deps.ps1")
}

$Bash = "C:\msys64\usr\bin\bash.exe"
$RootPosix = "/c/" + $Root.Substring(3).Replace('\', '/')
$Script = @"
set -e
export PATH=/c/msys64/ucrt64/bin:/c/msys64/usr/bin:/c/Program\ Files/Git/cmd:`$PATH
export PKG_CONFIG_PATH=$RootPosix/third_party/prefix/lib/pkgconfig
cd "$RootPosix/third_party/netsurf"
make TARGET=framebuffer
"@

& $Bash -lc $Script
if ($LASTEXITCODE -ne 0) {
    throw "The official NetSurf framebuffer build did not complete"
}
