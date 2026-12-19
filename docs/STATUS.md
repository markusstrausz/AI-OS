# MariniOS — Aktueller Entwicklungsstand (Snapshot 2026-12-19)

Stand nach Sicherung des vollständigen Quellcodes, der lauffähigen QEMU-Umgebung (`QEMU 11.1.3`) und der verifizierten Desktop-/Terminal-Ausgabe.

## 1. Kernel & CPU-Basis
- **Architektur:** x86-64 Higher-Half-Kernel (`Limine v9.x`, BIOS + 64-Bit-UEFI `BOOTX64.EFI`)
- **CPU / Speicher:** GDT/TSS, 256-Einträge-IDT, 8259 PIC, FPU/SSE, PMM, VMM (`W^X` + NX, 2-MiB HHDM & isolierte User-PML4s), Kernel-Heap
- **SMP & Power Management:** Multi-Core LAPIC-Initialisierung & Timer-Kalibrierung ([smp.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/cpu/smp.c)), ACPI `PM1a_CNT`, DSDT-`_S5_`-Shutdown und Reset ([acpi.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/cpu/acpi.c), [power.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/cpu/power.c))
- **Scheduling & Ring-3:** Preemptiver Scheduler, Ring-3 ELF64-Loader ([elf.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/proc/elf.c)), `SYSCALL/SYSRET` + `int 0x80` ([syscall.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/proc/syscall.c)), Crash-Isolation & Crash-Manager ([crash.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/dev/crash.c))

## 2. Gerätetreiber
- **Bus:** PCI-Scanner für Bus `0..7` ([pci.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/pci.c))
- **Eingabe:** PS/2 Tastatur/Maus mit umschaltbarem US/DE-Layout ([ps2.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/ps2.c)), xHCI USB 3.0 für Tastatur, `usb-tablet` (absolute Zeigerkoordinaten) und USB Mass Storage BOT/SCSI ([xhci.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/xhci.c))
- **Massenspeicher:** SATA AHCI ([ahci.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/ahci.c)), NVMe PCIe ([nvme.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/nvme.c)), USB-MSC
- **Grafik:** Linear Framebuffer, Backbuffer mit Dirty-Rect- & Cursor-Fast-Path, globales Scissor-Clipping (`fb_set_clip` / `fb_clear_clip`), Bochs VBE Live-Auflösungswechsel + UEFI GOP ([fb.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/fb.c))
- **Audio:** AC'97 PCM-DMA & Intel HDA ([audio.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/audio.c), [hda.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/hda.c))
- **Netzwerk (Ethernet):** Intel `e1000` ([e1000.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/e1000.c)) und Realtek `RTL8139` ([rtl8139.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/rtl8139.c))

## 3. Dateisysteme & Deployment
- **VFS & RAMDisk:** In-Memory VFS (`VFS_MAX_NAME = 64`, inkl. `/tmp`, `/home`, `/bin`, `/disk`), USTAR-RAMDisk `/ramdisk` ([vfs.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/fs/vfs.c), [tar.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/fs/tar.c))
- **FAT32:** MBR/GPT-FAT32 mit LFN & Unterverzeichnissen unter `/disk` ([fat32.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/fs/fat32.c))
- **UEFI-Installer:** Shell-Kommando `install` schreibt `kernel.elf`, `BOOTX64.EFI`, `initrd.tar` und `limine.conf` auf `/disk` ([shell.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/shell/shell.c))

## 4. Netzwerkstack & Protokolle
- Ethernet, ARP, IPv4, ICMP (`ping`), UDP, DHCP-Client, DNS-Resolver, NTP-Zeit, TCP, HTTP-Client (`httpget`) & lokaler HTTP-Server (`httpd`) ([net.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c), [httpd.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/httpd.c))
- Freestanding TLS 1.2 Client (`ECDHE-RSA` / `ECDHE-ECDSA`, `AES-128-GCM`, `ChaCha20-Poly1305`, `X25519`, `P-256`) ([tls.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/tls.c))
- Gemini-Bridge Integration ([gemini.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/gemini.c), [gemini_bridge.py](file:///C:/Users/marku/Downloads/AI-OS/tools/gemini_bridge.py))

## 5. Desktop-GUI, Shell & Userland-Programme
- **Desktop Compositor & Shell:** Prism-Glass GUI mit Taskleiste, Dock, Zwischenablage, Fenster-Clipping, dynamischem Terminal-Zeilenumbruch ([gui.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/gui/gui.c)), Shell mit Pipes `|`, Umleitung `>`/`>>`, `env`/`export`/`$VAR`, Hintergrundausführung `&` und `.sh`-Skripten ([shell.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/shell/shell.c))
- **Eingebaute GUI-Apps:** Terminal, Browser (inkl. PNG/zlib-Decoder [png.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/lib/png.c) & Inline-CSS), C-IDE mit nativem C-Compiler `cc` (inkl. GUI-Builtins `win_open`/`win_rect`/`win_flush`/`win_poll`), Task Manager, Crash Manager, Gemini AI ([apps.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/gui/apps.c), [cc.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/dev/cc.c))
- **Ring-3 Userland-Binaries (`/bin/*.elf`):** `hello`, `counter`, `py` (Python-3-Subset), `writer`, `htmled`, `paint`, `viewer`, `calc`, `player`, `studio` (16-Step Audio Studio 2.0), `ray3d`, `snake`, `tetris`, `pong`, `breakout`

## 6. Verifizierter Teststand vor Backup
- **Build (`build.ps1`):** Exit-Code `0`, `ai-os.iso` (`5062656` Bytes), `ai-os-usb.img` (`41943040` Bytes)
- **QEMU Smoketest (`qemu_smoke.py`):** Exit-Code `0`, `[SELFTEST] summary pass=10 fail=0`, `[HWCHECK] pass=5 warn=0` (`ahci=1`, `fat32=1`, `sysret=1`, `acpi=1`, `audio=AC97 DMA`), `httpd`, TLS 1.2 und alle geprüften Userland-Apps (`py`, `snake`, `tetris`, `pong`, `breakout`, `player`, `htmled`, `writer`, `calc`, `paint`, `viewer`, `ray3d`, `studio`) erfolgreich ausgeführt.
- **Visuelle GUI-Prüfung:** Screenshot (`1280x800`) bestätigte sauberen Zeilenumbruch und korrektes Clipping im Terminal-Fenster.
