param(
    [switch]$Run,
    [switch]$Uefi,
    [switch]$Clean,
    [switch]$NoAudio
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildDir = Join-Path $Root "build"
$UserBuildDir = Join-Path $BuildDir "user"
$ObjDir = Join-Path $BuildDir "obj"
$IsoRoot = Join-Path $BuildDir "iso_root"
$IsoPath = Join-Path $BuildDir "ai-os.iso"
$KernelElf = Join-Path $BuildDir "kernel.elf"

$Clang = "C:\msys64\ucrt64\bin\clang.exe"
$Lld = "C:\msys64\ucrt64\bin\ld.lld.exe"
$Nasm = "C:\msys64\ucrt64\bin\nasm.exe"
$Xorriso = "C:\msys64\usr\bin\xorriso.exe"
$LimineExe = Join-Path $Root "limine\limine.exe"
$Qemu = "C:\msys64\ucrt64\bin\qemu-system-x86_64.exe"

foreach ($Tool in @($Clang, $Lld, $Nasm, $Xorriso, $LimineExe)) {
    if (-not (Test-Path $Tool)) {
        throw "Required build tool not found: $Tool"
    }
}

if ($Clean -and (Test-Path $BuildDir)) {
    Remove-Item -Recurse -Force $BuildDir
}

New-Item -ItemType Directory -Force -Path $ObjDir | Out-Null
New-Item -ItemType Directory -Force -Path $UserBuildDir | Out-Null

$env:PATH = "C:\msys64\ucrt64\bin;C:\msys64\usr\bin;" + $env:PATH

# 1. Build Ring-3 ELF64 Userland binaries first (embedded into VFS)
Write-Host "[AI-OS] Building Ring-3 userland ELF64 apps..."
$UserCFlags = @(
    "--target=x86_64-none-elf",
    "-std=c11",
    "-ffreestanding",
    "-fno-stack-protector",
    "-fno-PIC",
    "-mno-80387",
    "-mno-mmx",
    "-mno-sse",
    "-mno-sse2",
    "-mno-red-zone",
    "-Wall",
    "-Wextra",
    "-O2",
    "-I", (Join-Path $Root "user")
)
foreach ($appName in @("hello", "counter")) {
    $uSrc = Join-Path $Root "user\$appName.c"
    $uObj = Join-Path $UserBuildDir "$appName.o"
    $uElf = Join-Path $UserBuildDir "$appName.elf"
    & $Clang @UserCFlags -c $uSrc -o $uObj
    if ($LASTEXITCODE -ne 0) { throw "Userland compile failed: $uSrc" }
    & $Lld -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 `
        -T (Join-Path $Root "user\user.ld") $uObj -o $uElf
    if ($LASTEXITCODE -ne 0) { throw "Userland link failed: $uElf" }
}

$UserSseFlags = @(
    "--target=x86_64-none-elf",
    "-std=c11",
    "-ffreestanding",
    "-fno-stack-protector",
    "-fno-PIC",
    "-msse2",
    "-mno-red-zone",
    "-Wall",
    "-Wextra",
    "-O2",
    "-I", (Join-Path $Root "user"),
    "-I", (Join-Path $Root "kernel\src\drivers")
)
$LibcSrc = Join-Path $Root "user\libc.c"
$LibcObj = Join-Path $UserBuildDir "libc.o"
& $Clang @UserSseFlags -c $LibcSrc -o $LibcObj
if ($LASTEXITCODE -ne 0) { throw "Userland libc compile failed: $LibcSrc" }

foreach ($appName in @("py", "snake", "tetris", "pong", "breakout", "player", "writer", "htmled", "calc", "paint", "viewer", "ray3d", "studio")) {
    $uSrc = Join-Path $Root "user\$appName.c"
    $uObj = Join-Path $UserBuildDir "$appName.o"
    $uElf = Join-Path $UserBuildDir "$appName.elf"
    & $Clang @UserSseFlags -c $uSrc -o $uObj
    if ($LASTEXITCODE -ne 0) { throw "Userland compile failed: $uSrc" }
    & $Lld -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 `
        -T (Join-Path $Root "user\user.ld") $LibcObj $uObj -o $uElf
    if ($LASTEXITCODE -ne 0) { throw "Userland link failed: $uElf" }
}

# Web browser: several sources plus embedded fonts
Write-Host "[AI-OS] Building web browser..."
$WebDir = Join-Path $Root "user\web"
$TpDir = Join-Path $WebDir "third_party"
$BrotliDir = Join-Path $TpDir "brotli"
$WebObjs = @($LibcObj)
foreach ($src in (Get-ChildItem $WebDir -Filter "*.c")) {
    $uObj = Join-Path $UserBuildDir "web_$($src.BaseName).o"
    & $Clang @UserSseFlags "-I" $WebDir "-I" (Join-Path $WebDir "compat") "-I" (Join-Path $BrotliDir "include") -c $src.FullName -o $uObj
    if ($LASTEXITCODE -ne 0) { throw "Browser compile failed: $($src.FullName)" }
    $WebObjs += $uObj
}
# Bundled libraries of the browser: QuickJS, Brotli decoder, math functions of musl
$TpFlags = @($UserSseFlags | Where-Object { $_ -notmatch "^-W|^-std=" }) + @("-std=gnu11", "-w", "-I", (Join-Path $WebDir "compat"),
    "-I", $BrotliDir, "-I", (Join-Path $BrotliDir "include"))
foreach ($src in (Get-ChildItem $TpDir -Recurse -Filter "*.c")) {
    $uObj = Join-Path $UserBuildDir "tp_$($src.BaseName).o"
    & $Clang @TpFlags "-I" $src.DirectoryName -c $src.FullName -o $uObj
    if ($LASTEXITCODE -ne 0) { throw "Browser library compile failed: $($src.FullName)" }
    $WebObjs += $uObj
}
$FontObj = Join-Path $UserBuildDir "web_fontdata.o"
Push-Location $Root
try {
    & $Nasm -f elf64 (Join-Path $WebDir "fonts.asm") -o $FontObj
    if ($LASTEXITCODE -ne 0) { throw "Browser fonts failed" }
} finally {
    Pop-Location
}
$WebElf = Join-Path $UserBuildDir "browser.elf"
& $Lld -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 `
    -T (Join-Path $Root "user\user.ld") @WebObjs $FontObj -o $WebElf
if ($LASTEXITCODE -ne 0) { throw "Browser link failed" }

$CFlags = @(
    "--target=x86_64-none-elf",
    "-std=c11",
    "-ffreestanding",
    "-fno-stack-protector",
    "-fno-stack-check",
    "-fno-lto",
    "-fno-PIC",
    "-mno-80387",
    "-mno-mmx",
    "-mno-sse",
    "-mno-sse2",
    "-mno-red-zone",
    "-mcmodel=kernel",
    "-Wall",
    "-Wextra",
    "-O2",
    "-DLIMINE_API_REVISION=3",
    "-I", (Join-Path $Root "kernel\src"),
    "-I", (Join-Path $Root "limine")
)

$CSources = Get-ChildItem (Join-Path $Root "kernel\src") -Recurse -Filter "*.c"
$AsmSources = Get-ChildItem (Join-Path $Root "kernel\src") -Recurse -Filter "*.asm"
$Objs = @()

Write-Host "[AI-OS] Compiling C sources..."
foreach ($src in $CSources) {
    $rel = $src.FullName.Substring($Root.Length + 1) -replace "[\\/:]", "_"
    $obj = Join-Path $ObjDir "$rel.o"
    & $Clang @CFlags -c $src.FullName -o $obj
    if ($LASTEXITCODE -ne 0) { throw "Compile failed: $($src.FullName)" }
    $Objs += $obj
}

Write-Host "[AI-OS] Assembling x86-64 NASM sources..."
Push-Location $Root
try {
    foreach ($src in $AsmSources) {
        $rel = $src.FullName.Substring($Root.Length + 1) -replace "[\\/:]", "_"
        $obj = Join-Path $ObjDir "$rel.o"
        & $Nasm -f elf64 $src.FullName -o $obj
        if ($LASTEXITCODE -ne 0) { throw "Assembly failed: $($src.FullName)" }
        $Objs += $obj
    }
} finally {
    Pop-Location
}

Write-Host "[AI-OS] Linking $KernelElf..."
$LdFlags = @(
    "-m", "elf_x86_64",
    "-nostdlib",
    "-static",
    "-z", "max-page-size=0x1000",
    "-T", (Join-Path $Root "kernel\linker.ld")
)
& $Lld @LdFlags @Objs -o $KernelElf
if ($LASTEXITCODE -ne 0) { throw "Linking failed" }

Write-Host "[AI-OS] Preparing Limine BIOS+UEFI USB-hybrid ISO..."
if (Test-Path $IsoRoot) { Remove-Item -Recurse -Force $IsoRoot }
New-Item -ItemType Directory -Force -Path (Join-Path $IsoRoot "boot\limine") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $IsoRoot "EFI\BOOT") | Out-Null

# Build USTAR initrd.tar for pure-RAM boot via Limine module
function Build-UstarTar([string]$SourceDir, [string]$OutTar) {
    $fs = [System.IO.File]::Create($OutTar)
    try {
        function Write-Header([string]$Name, [byte]$TypeFlag, [long]$Size) {
            $hdr = New-Object byte[] 512
            $nb = [System.Text.Encoding]::UTF8.GetBytes($Name)
            [Array]::Copy($nb, 0, $hdr, 0, [Math]::Min($nb.Length, 99))
            $modeStr = if ($TypeFlag -eq [byte][char]'5') { "0000755`0" } else { "0000644`0" }
            [Array]::Copy([System.Text.Encoding]::ASCII.GetBytes($modeStr), 0, $hdr, 100, 8)
            [Array]::Copy([System.Text.Encoding]::ASCII.GetBytes("0000000`0"), 0, $hdr, 108, 8)
            [Array]::Copy([System.Text.Encoding]::ASCII.GetBytes("0000000`0"), 0, $hdr, 116, 8)
            $sizeOct = [Convert]::ToString($Size, 8).PadLeft(11, '0') + "`0"
            [Array]::Copy([System.Text.Encoding]::ASCII.GetBytes($sizeOct), 0, $hdr, 124, 12)
            [Array]::Copy([System.Text.Encoding]::ASCII.GetBytes("00000000000`0"), 0, $hdr, 136, 12)
            for ($k = 148; $k -lt 156; $k++) { $hdr[$k] = 32 }
            $hdr[156] = $TypeFlag
            [Array]::Copy([System.Text.Encoding]::ASCII.GetBytes("ustar`0"), 0, $hdr, 257, 6)
            [Array]::Copy([System.Text.Encoding]::ASCII.GetBytes("00"), 0, $hdr, 263, 2)
            [uint32]$sum = 0
            for ($k = 0; $k -lt 512; $k++) { $sum += $hdr[$k] }
            $chk = [Convert]::ToString($sum, 8).PadLeft(6, '0') + "`0 "
            [Array]::Copy([System.Text.Encoding]::ASCII.GetBytes($chk), 0, $hdr, 148, 8)
            $fs.Write($hdr, 0, 512)
        }
        if (Test-Path $SourceDir) {
            Get-ChildItem $SourceDir -Recurse -File | Sort-Object FullName | ForEach-Object {
                $rel = $_.FullName.Substring($SourceDir.Length + 1).Replace('\', '/')
                $data = [System.IO.File]::ReadAllBytes($_.FullName)
                Write-Header $rel ([byte][char]'0') $data.Length
                $fs.Write($data, 0, $data.Length)
                $rem = $data.Length % 512
                if ($rem -ne 0) {
                    $pad = New-Object byte[] (512 - $rem)
                    $fs.Write($pad, 0, $pad.Length)
                }
            }
        }
        $eof = New-Object byte[] 1024
        $fs.Write($eof, 0, $eof.Length)
    } finally {
        $fs.Dispose()
    }
}

$RamdiskSrc = Join-Path $Root "ramdisk"
$InitrdTar  = Join-Path $IsoRoot "boot\initrd.tar"
Build-UstarTar $RamdiskSrc $InitrdTar

Copy-Item $KernelElf (Join-Path $IsoRoot "boot\kernel.elf") -Force
Copy-Item (Join-Path $Root "boot\limine.conf") (Join-Path $IsoRoot "boot\limine\limine.conf") -Force
Copy-Item (Join-Path $Root "limine\limine-bios.sys") (Join-Path $IsoRoot "boot\limine\limine-bios.sys") -Force
Copy-Item (Join-Path $Root "limine\limine-bios-cd.bin") (Join-Path $IsoRoot "boot\limine\limine-bios-cd.bin") -Force
Copy-Item (Join-Path $Root "limine\limine-uefi-cd.bin") (Join-Path $IsoRoot "boot\limine\limine-uefi-cd.bin") -Force
Copy-Item (Join-Path $Root "limine\BOOTX64.EFI") (Join-Path $IsoRoot "EFI\BOOT\BOOTX64.EFI") -Force

if (Test-Path $IsoPath) { Remove-Item -Force $IsoPath -ErrorAction Stop }

Push-Location $BuildDir
try {
    & $Xorriso -as mkisofs `
        -R -r -J `
        -b "boot/limine/limine-bios-cd.bin" `
        -no-emul-boot -boot-load-size 4 -boot-info-table -hfsplus `
        -apm-block-size 2048 `
        --efi-boot "boot/limine/limine-uefi-cd.bin" `
        -efi-boot-part --efi-boot-image --protective-msdos-label `
        "iso_root" -o "ai-os.iso"
    if ($LASTEXITCODE -ne 0) { throw "xorriso failed ($LASTEXITCODE)" }
} finally {
    Pop-Location
}

& $LimineExe bios-install $IsoPath
if ($LASTEXITCODE -ne 0) { throw "limine bios-install failed ($LASTEXITCODE)" }

Write-Host "[AI-OS] Built BIOS+UEFI ISO: $IsoPath ($((Get-Item $IsoPath).Length) bytes)"

# Build native BIOS+UEFI FAT32 USB raw disk image (ai-os-usb.img)
$UsbImgPath = Join-Path $BuildDir "ai-os-usb.img"
$UsbImgPy   = Join-Path $Root "tools\make_usb_img.py"
$PythonExe  = (Get-Command python -ErrorAction SilentlyContinue).Source
if ($PythonExe -and (Test-Path $UsbImgPy)) {
    & $PythonExe $UsbImgPy $IsoRoot $UsbImgPath
    if ($LASTEXITCODE -ne 0) { throw "make_usb_img.py failed ($LASTEXITCODE)" }
    & $LimineExe bios-install $UsbImgPath
    if ($LASTEXITCODE -ne 0) { throw "limine bios-install USB img failed ($LASTEXITCODE)" }
    Write-Host "[AI-OS] Built BIOS+UEFI USB Disk Image: $UsbImgPath ($((Get-Item $UsbImgPath).Length) bytes)"
}

if ($Run) {
    $SataDiskPath = Join-Path $BuildDir "ai-os-disk.img"
    if (-not (Test-Path $SataDiskPath) -and $PythonExe -and (Test-Path $UsbImgPy)) {
        Write-Host "[AI-OS] Creating persistent 40 MiB FAT32 SATA disk: $SataDiskPath"
        & $PythonExe $UsbImgPy $RamdiskSrc $SataDiskPath
    }
    $AudioDev = if ($NoAudio) { "none,id=snd0" } else { "sdl,id=snd0" }
    $QemuArgs = @(
        "-M", "q35", "-m", "512M", "-smp", "2",
        "-serial", "stdio",
        "-device", "qemu-xhci,id=xhci",
        "-device", "usb-kbd,bus=xhci.0",
        "-device", "usb-tablet,bus=xhci.0",
        "-netdev", "user,id=net0",
        "-device", "e1000,netdev=net0",
        "-audiodev", $AudioDev,
        "-device", "AC97,audiodev=snd0"
    )
    if (Test-Path $SataDiskPath) {
        $QemuArgs += @("-drive", "id=sata0,file=$SataDiskPath,if=none,format=raw")
        $QemuArgs += @("-device", "ide-hd,drive=sata0,bus=ide.0")
    }
    if ($Uefi) {
        $Ovmf = "C:\msys64\ucrt64\share\qemu\edk2-x86_64-code.fd"
        $ImgToBoot = if (Test-Path $UsbImgPath) { $UsbImgPath } else { $IsoPath }
        $QemuArgs += @("-drive", "if=pflash,format=raw,readonly=on,file=$Ovmf")
        $QemuArgs += @("-device", "usb-ehci,id=ehci")
        $QemuArgs += @("-drive", "file=$ImgToBoot,if=none,id=usbstick,format=raw")
        $QemuArgs += @("-device", "usb-storage,bus=ehci.0,drive=usbstick,removable=on")
    } else {
        $QemuArgs += @("-cdrom", $IsoPath, "-boot", "d")
    }
    Write-Host "[AI-OS] Booting QEMU..."
    & $Qemu @QemuArgs
}
