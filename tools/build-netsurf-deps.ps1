param(
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$Prefix = Join-Path $Root "third_party\prefix"
$Deps = Join-Path $Root "third_party\deps"
$Bash = "C:\msys64\usr\bin\bash.exe"

$PrefixPosix = "/c/" + $Prefix.Substring(3).Replace('\', '/')
$DepsPosix = "/c/" + $Deps.Substring(3).Replace('\', '/')
$CleanShell = if ($Clean) { "True" } else { "False" }
$Common = "PREFIX=$PrefixPosix NSSHARED=$PrefixPosix/share/netsurf-buildsystem CC=gcc AR=ar BUILD=x86_64-pc-msys HOST=x86_64-pc-msys PKGCONFIG=pkgconf"

$SetupScript = @"
set -e
export PATH=/c/msys64/ucrt64/bin:/c/msys64/usr/bin:`$PATH
export PREFIX=$PrefixPosix
export NSSHARED=`$PREFIX/share/netsurf-buildsystem
export PKG_CONFIG_PATH=`$PREFIX/lib/pkgconfig
if [ "$CleanShell" = "True" ]; then rm -rf "$PrefixPosix"; fi
mkdir -p "$PrefixPosix"
cd "$DepsPosix/buildsystem"
make install PREFIX=`$PREFIX
"@
& $Bash -lc $SetupScript
if ($LASTEXITCODE -ne 0) { throw "NetSurf buildsystem installation failed" }

$Libraries = @(
    @{Name="libwapcaplet"; Extra=""},
    @{Name="libparserutils"; Extra=""},
    @{Name="libhubbub"; Extra=""},
    @{Name="libdom"; Extra="WITH_HUBBUB_BINDING=yes"},
    @{Name="libcss"; Extra=""},
    @{Name="libnsfb"; Extra=""},
    @{Name="libnsutils"; Extra=""}
)

foreach ($Library in $Libraries) {
    $Script = @"
set -e
export PATH=/c/msys64/ucrt64/bin:/c/msys64/usr/bin:`$PATH
export PKG_CONFIG_PATH=$PrefixPosix/lib/pkgconfig
cd "$DepsPosix/$($Library.Name)"
make clean $Common >/dev/null 2>&1 || true
make $($Library.Extra) $Common
make install $($Library.Extra) $Common
"@
    & $Bash -lc $Script
    if ($LASTEXITCODE -ne 0) { throw "Failed to build $($Library.Name)" }
}
