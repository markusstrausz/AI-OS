param(
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$Root = Split-Path -Parent $Root
$Clang = "C:\msys64\ucrt64\bin\clang.exe"
if (-not (Test-Path $Clang)) {
    throw "clang not found: $Clang"
}
if ($Clean) {
    Get-ChildItem (Join-Path $Root "build") -Filter "test_*.exe" -File -ErrorAction SilentlyContinue |
        Remove-Item -Force
}

$OutDir = Join-Path $Root "build"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$Python = Get-Command python -ErrorAction SilentlyContinue
if ($null -ne $Python) {
    & $Python.Source (Join-Path $Root "tools/test_revocation.py")
    if ($LASTEXITCODE -ne 0) { throw "Revocation list test failed" }
    & $Python.Source (Join-Path $Root "tools/test_browser.py")
    if ($LASTEXITCODE -ne 0) { throw "Browser feature test failed" }
    & $Python.Source (Join-Path $Root "tools/test_process_management.py")
    if ($LASTEXITCODE -ne 0) { throw "Process management test failed" }
    & $Python.Source (Join-Path $Root "tools/test_native_printf.py")
    if ($LASTEXITCODE -ne 0) { throw "Native printf test failed" }
}

$Common = @("-std=c11", "-I", $Root, "-I", (Join-Path $Root "limine"), "-I", (Join-Path $Root "kernel\src"), "-O2")
$Tests = @(
    @{ Name="heap"; Src="tools/test_heap.c" },
    @{ Name="mouse_queue"; Src="tools/test_mouse_queue.c" },
    @{ Name="ps2_keymap"; Src="tools/test_ps2_keymap.c" },
    @{ Name="elf_loader"; Src="tools/test_elf_loader.c" },
    @{ Name="fileops"; Src="tools/test_fileops.c"; Extra=@((Join-Path $Root "kernel/src/fs/fileops.c"), (Join-Path $Root "kernel/src/lib/kstring.c")) }
)

foreach ($Test in $Tests) {
    $Exe = Join-Path $OutDir "test_$($Test.Name).exe"
    $Src = Join-Path $Root $Test.Src
    $Args = $Common + @($Src)
    if ($Test.ContainsKey("Extra")) { $Args += $Test.Extra }
    $Args += @("-o", $Exe)
    & $Clang @Args
    if ($LASTEXITCODE -ne 0) { throw "Compilation failed: $($Test.Name)" }
    & $Exe
    if ($LASTEXITCODE -ne 0) { throw "Test failed: $($Test.Name)" }
}
