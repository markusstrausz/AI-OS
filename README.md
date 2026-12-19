# AI-OS (x86-64 Self-Hosted Workstation – v1.1)

<p align="center">
  <img src="assets/marinios-logo.png" alt="MariniOS Logo" width="240">
</p>

## Screenshots

<p align="center">
  <img src="docs/screenshots/marinios-logo.png" alt="MariniOS branding" width="480">
</p>

<p align="center">
  <img src="docs/screenshots/marinios-desktop.png" alt="MariniOS Desktop" width="960">
</p>

Eigenentwicklung eines 64-Bit-Betriebssystems (x86-64) in **C** und **Assembler (NASM)** auf Basis des **Limine**-Bootloaders — **USB-bootfähig (BIOS + 64-Bit-UEFI)**, **Live-RAM- & SATA-fähig**, mit **eigenem C-Compiler**, **C-IDE**, **Texteditor**, **HTML-Webbrowser**, **Task Manager**, **Crash Manager**, **Netzwerkstack** und **Gemini-KI-Anbindung**.

## Herkunft des Namens „Marini“

**Marini** setzt sich aus **Markus** und **Gemini** zusammen. Der Name verbindet den Entwicklernamen mit der Gemini-KI, die als KI-Assistent direkt in AI-OS integriert ist.

## Lizenz und Drittanbieter

MariniOS steht unter der **GNU General Public License v3.0 oder später** (`GPL-3.0-or-later`). Die vollständige Lizenz befindet sich in [LICENSE](LICENSE).

Enthaltene oder eingebundene Drittanbieter-Komponenten werden in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) dokumentiert. Insbesondere behält der Limine-Bootloader seine eigene BSD-2-Clause-Lizenz; seine Lizenzdatei liegt in [limine/LICENSE](limine/LICENSE).

## Architektur & Stack
- **Architektur:** x86-64 (Higher-Half Kernel ab `0xffffffff80000000`, `-mcmodel=kernel`, 2 MiB HHDM Large Pages + isolierte User-PML4s)
- **Bootloader:** Limine (`v9.x`, Hybrid-ISO + natives FAT32-USB-Image `EFI\BOOT\BOOTX64.EFI`)
- **Toolchain (Windows / MSYS2 UCRT64):** `clang`, `ld.lld`, `nasm`, `xorriso`, `qemu-system-x86_64`

## Features & Meilensteine
- **Basis-OS (v0.1–v0.6):** 64-Bit-GDT/TSS/IDT/PIC, PMM, VMM (`W^X` + NX), Kernel-Heap, PIT, PS/2, Preemptives Multitasking, In-Memory-VFS, Ring-3 ELF64-Loader (`int 0x80`), Desktop-GUI (`1280x800`).
- **USB & Live-RAM (v0.7):** BIOS+UEFI Hybrid-ISO + natives FAT32-USB-Disk-Image (`ai-os-usb.img`), USTAR-RAMDisk (`/ramdisk`), PCI-Scanner.
- **Hardware-Treiber (v0.8):** **SMP Multi-Core + LAPIC**, **AHCI SATA Disk (`sync`)**, **USB 3.0 xHCI HID (Tastatur & Maus)**, **Intel AC'97 PCM Audio + PC-Speaker**.
- **Netzwerk (v0.9):** **Intel `e1000` & Realtek `RTL8139`**, **UDP**, **DHCP-Client**, **DNS-Resolver**, **NTP-Uhrzeit** (live in der Taskbar) sowie **TCP + HTTP/1.0 GET/POST**.
- **Arbeiten & Selbstweiterentwicklung (v1.0):**
  - **Eigener nativer x86-64 C-Compiler (`cc`):** Kompiliert C-Quelltext direkt im OS zu ausführbaren **Ring-3-ELF64-Binaries** (inkl. System V ABI, Funktionen, Rekursion, `if`/`else`/`while`/`for`, Pointer, Arrays, Syscall-Runtime `print`/`print_int`/`sleep_ms`/`getpid`/`uptime`).
  - **AI-OS C-IDE:** Syntax-Highlighting, Zeilennummern, `[Build CC]`, `[Run ELF]`, `[Save+SATA]` und **`[Ask AI]`** (direkt mit Gemini gekoppelt).
  - **Texteditor:** Dateien im VFS und persistent auf AHCI-SATA bearbeiten/speichern.
  - **Webbrowser:** HTTP/1.0 & lokale VFS-Dateien mit HTML-Rendering (`<h1>`, `<p>`, `<li>`, `<b>`, klickbare `<a href>`-Links).
  - **Gemini-KI-Anbindung (`Gemini AI` Fenster & `gemini`-Shellbefehl):** HTTP->HTTPS Bridge über [`tools/gemini_bridge.py`](tools/gemini_bridge.py) (erzeugt C-Code direkt für die C-IDE).
- **Stabilität & Systemüberwachung (v1.1):**
  - **Task Manager:** Live-Balken für **Physischen RAM** (MiB + `%`), **Kernel-Heap** (KiB + `%`), **Pro-Prozess-Speicherverbrauch (`MEM(KiB)`)**, Zeilenauswahl, `[End Task]` (`kill <pid>`), `[Clear Dead]` (`reap`) und Schnellstart von ELF-Programmen.
  - **Crash Manager & Ring-3-Fault-Isolation:** Hardware-Exceptions im User-Mode (`#PF`, `#DE`, `#UD`, `#GP`) beenden nur den fehlerhaften Ring-3-Prozess statt den Kernel anzuhalten, protokollieren **PID**, **Vektor**, **RIP/RSP/CR2/Error-Code** und bieten `[Test #PF]`, `[Test #DE]`, `[Save Report]` (`/home/crash_report.txt` + SATA `sync`), `[Ask Gemini]` sowie Shell-Kommandos (`crashes`, `crashtest <pf|div0|ud>`).

## Bauen, Testen & Gemini-Bridge nutzen
```powershell
# 1. Optional auf dem Host: Gemini HTTP->HTTPS Bridge starten
$env:GEMINI_API_KEY = "AIza..."
python .\tools\gemini_bridge.py

# 2. Bauen + in QEMU (SMP, xHCI USB-HID, e1000, AC97) starten:
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Run

# Oder über emulierten USB-Storage in 64-Bit-UEFI (OVMF):
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Run -Uefi
```

### Auf einen echten USB-Stick schreiben
- **`build\ai-os-usb.img`** (natives **BIOS + UEFI FAT32 USB-Disk-Image**) mit **Rufus**, **balenaEtcher** oder `dd` auf den USB-Stick schreiben.
- **`build\ai-os.iso`** (Hybrid-ISO für VMs, CD/DVD oder Rufus *DD-Image-Modus*).
