# AI-OS (x86-64 Self-Hosted Workstation – v1.2)

<p align="center">
  <img src="assets/marinios-logo.png" alt="MariniOS Logo" width="240">
</p>

## Screenshots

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
- **Tastatur:** Über die Anzeige `US`/`DE` in der oberen Leiste das passende Layout wählen. Im deutschen Layout erzeugt die Taste links neben `Y` `<`, mit Umschalt `>`.

## Features & Meilensteine
- **Basis-OS (v0.1–v0.6):** 64-Bit-GDT/TSS/IDT/PIC, PMM, VMM (`W^X` + NX), Kernel-Heap, PIT, PS/2, Preemptives Multitasking, In-Memory-VFS, Ring-3 ELF64-Loader (`int 0x80`), Desktop-GUI (`1280x800`).
- **USB & Live-RAM (v0.7):** BIOS+UEFI Hybrid-ISO + natives FAT32-USB-Disk-Image (`ai-os-usb.img`), USTAR-RAMDisk (`/ramdisk`), PCI-Scanner.
- **Hardware-Treiber (v0.8):** **SMP Multi-Core + LAPIC**, **AHCI SATA Disk (`sync`)**, **USB 3.0 xHCI HID (Tastatur & Maus)**, **Intel AC'97 PCM Audio + PC-Speaker**.
- **Netzwerk (v0.9):** **Intel `e1000` & Realtek `RTL8139`**, **UDP**, **DHCP-Client**, **DNS-Resolver**, **NTP-Uhrzeit** (live in der Taskbar) sowie **TCP + HTTP/1.0 GET/POST**.
- **Arbeiten & Selbstweiterentwicklung (v1.0):**
  - **Eigener nativer x86-64 C-Compiler (`cc`):** Kompiliert C-Quelltext direkt im OS zu ausführbaren **Ring-3-ELF64-Binaries** (inkl. System V ABI, Funktionen, Rekursion, `if`/`else`/`while`/`for`, Pointer, Arrays, Syscall-Runtime `print`/`prints`/`print_int`/`printf`/`sleep_ms`/`getpid`/`uptime`). `printf` unterstützt Literaltext sowie `%d`, `%i`, `%u`, `%x`, `%X`, `%p`, `%s`, `%c` und `%%`.
  - **Menüs statt Knopfleisten:** in allen Fenstern mit Befehlen und oben am Bildschirm (System, Desktop, Sichern); mit der Tastatur über `F10`.
  - **Fenster in jeder Größe:** an allen Rändern und Ecken ziehen, `+` oder Doppelklick auf den Titel füllt den Bildschirm. Programme ohne eigene Anpassung (Rechner, Spiele) werden mitvergrößert.
  - **Symbole auf dem Desktop:** verschieben, umbenennen, entfernen; neue für Programme, Dateien, Ordner und Webadressen (Menü Desktop, Rechtsklick oder aus dem Explorer ziehen).
  - **AI-OS C-IDE:** Syntax-Highlighting, Zeilennummern, Übersetzen, Starten und KI-Fragen im Menü Programm. Cursor und Auswahl mit der Maus, Doppelklick markiert ein Wort, Rückgängig/Wiederholen (`Strg+Z`/`Strg+Y`), Dateien bis 256 KB, Dateiname im Feld änderbar (z. B. `/usb/test.c`). Bei einem Fehler springt der Cursor in die Zeile.
  - **Zwischenablage für das ganze System:** `Strg+C/X/V` und Rechtsklick-Menü in allen Fenstern mit Text, im Terminal (mit der Maus markieren), im Datei-Explorer (ganze Dateien) und im Browser; bis 1 MB.
  - **Datei-Explorer:** Dateien mit `Strg+C`/`Strg+V` oder durch Ziehen auf einen Ordner kopieren; bestehende Dateien bleiben erhalten. Ordner über **Datei > Neuer Ordner** erstellen. **Löschen** entfernt nach Bestätigung auch den Inhalt eines Ordners endgültig; Laufwerkswurzeln sind geschützt. Ziehen auf den Desktop erstellt weiterhin nur ein Symbol.
  - **USB-Sticks (FAT32):** werden beim Anstecken erkannt und liegen unter `/usb`, `/usb2`, `/usb3`. Im Datei-Explorer oder mit `usb eject` auswerfen.
  - **Texteditor:** Dateien im VFS und persistent auf AHCI-SATA bearbeiten/speichern.
  - **Webbrowser MariniWeb:** eigene Engine als Ring-3-Programm mit HTTPS (TLS 1.3), HTML, CSS, Bildern (auch WebP und SVG), Webfonts, JavaScript (QuickJS), Formularen, Tabs, Suche, Zoom, Downloads und Lesezeichen.
  - **Gemini-KI-Anbindung (`Gemini AI` Fenster & `gemini`-Shellbefehl):** HTTP->HTTPS Bridge über [`tools/gemini_bridge.py`](tools/gemini_bridge.py) (erzeugt C-Code direkt für die C-IDE).
- **Stabilität & Systemüberwachung (v1.1):**
  - **Task Manager:** Live-Balken für **Physischen RAM** (MiB + `%`), **Kernel-Heap** (KiB + `%`), **Pro-Prozess-Speicherverbrauch (`MEM(KiB)`)**, Zeilenauswahl, `[End Task]` (`kill <pid>`), `[Clear Dead]` (`reap`) und Schnellstart von ELF-Programmen.
  - **Crash Manager & Ring-3-Fault-Isolation:** Hardware-Exceptions im User-Mode (`#PF`, `#DE`, `#UD`, `#GP`) beenden nur den fehlerhaften Ring-3-Prozess statt den Kernel anzuhalten, protokollieren **PID**, **Vektor**, **RIP/RSP/CR2/Error-Code** und bieten `[Test #PF]`, `[Test #DE]`, `[Save Report]` (`/home/crash_report.txt` + SATA `sync`), `[Ask Gemini]` sowie Shell-Kommandos (`crashes`, `crashtest <pf|div0|ud>`).
- **Browser, Sicherheit & Teststand (v1.2):**
  - **MariniWeb:** eigener Ring-3-Browser mit HTML/CSS/Layout, QuickJS-DOM-Runtime, SVG, Bildern, Formularen, Tabs, Verlauf, Lesezeichen, Downloads, CORS-Ansätzen und Session-/Local-Storage.
  - **Härtung:** ELF-Stackkollisionen werden abgewiesen, reservierte PMM-Seiten werden geschützt, Syscalls prüfen Größen und FD-Rechte, PIDs werden nicht aktiv wiederverwendet.
  - **TLS:** Netzwerkzeit wird validiert, eine Plausibilitätsgrenze für die RTC verhindert ungültige Zertifikatsurteile, und lokale Zertifikatssperrlisten können Seriennummern blockieren.
  - **Automatisierung:** Host-Unit-Tests, BIOS-/UEFI-QEMU-Smoke-Tests und ein GitHub-Actions-Workflow prüfen Build und Boot.

## Bauen, Testen & Gemini-Bridge nutzen
Nach dem Klonen zuerst den festgelegten Limine-Bootloader auschecken:
```powershell
git submodule update --init
```

```powershell
# 1. Optional auf dem Host: Gemini HTTP->HTTPS Bridge starten
$env:GEMINI_API_KEY = "AIza..."
python .\tools\gemini_bridge.py

# 2. Bauen + in QEMU (SMP, xHCI USB-HID, e1000, AC97) starten:
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Run

# Oder über emulierten USB-Storage in 64-Bit-UEFI (OVMF):
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Run -Uefi
```

Für flüssigere Bedienung unter Windows kann die bereits gebaute ISO mit
Windows-Hypervisor-Beschleunigung und einem absoluten USB-Zeiger gestartet
werden (WHPX muss auf dem Host verfügbar sein):
```powershell
& C:\msys64\ucrt64\bin\qemu-system-x86_64.exe -accel whpx -M q35 -m 512M -smp 2 `
  -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0 `
  -netdev user,id=net0 -device e1000,netdev=net0 -cdrom .\build\ai-os.iso -boot d
```

### Konsolenstart
Im Limine-Startmenü **MariniOS v1.2 (Konsole)** wählen. Die Shell ist über Bildschirm und PS/2- oder USB-Tastatur sowie gleichzeitig über COM1 mit **38400 Baud, 8N1** erreichbar. Limines Bootmenü unterstützt ebenfalls serielle Ein- und Ausgabe; bei UEFI hängt dessen Baudrate von der Firmware ab. Ohne Framebuffer ist die serielle Konsole nutzbar. Mit `keymap de` beziehungsweise `keymap us` lässt sich die lokale Tastaturbelegung einstellen; `help` zeigt die Befehle. Die Konsoleneingabe unterstützt ASCII; grafische Anwendungen sind in diesem Modus nicht verfügbar.

Der Desktop-Zustand wird im Konsolenmodus weder automatisch geladen noch gespeichert. Änderungen unter `/home` sind ohne Sicherung flüchtig; für dauerhafte Dateien ein beschreibbares Laufwerk wie `/disk` oder `/usb` verwenden.

### Zustand des Systems behalten
Menü **Sichern** oben am Bildschirm: Dateien aus `/home`, eigene Ordner, Symbole, Einstellungen, Fenster und offene Programme landen in `marinios-zustand.tar` auf der Platte, im USB-Image oder auf einem Stick (FAT32). Danach sichert MariniOS von selbst und lädt den neuesten Stand beim Start. Im Image speichern heißt: vom USB-Image starten, nicht von der ISO (die ist nur lesbar):
```powershell
-drive if=none,id=sys,format=raw,file=ai-os-usb.img -device usb-storage,bus=xhci.0,drive=sys,bootindex=0
```

### Eingebaute Festplatten sind geschützt
- Eine Platte, die nicht von MariniOS eingerichtet wurde (z. B. mit Windows), ist nur lesbar. Ihre FAT32-Partition erscheint unter `/intern`.
- Startet MariniOS von einem Stick, ist dieser Stick `/disk` und der erste Ort für **Jetzt sichern**. Eine eigene, von MariniOS eingerichtete Platte bleibt `/disk` und beschreibbar.
- Freigeben: **Sichern > Interne Platte beschreibbar** (zweimal wählen) oder `disk unlock`. Gilt bis zum Ausschalten und nur für diese eine Partition. Die Startpartition des Rechners (EFI) lässt sich nicht freigeben.
- `disk` zeigt Name, Größe und Partitionen der Platte.
- `format fat32` und `install format` löschen die **ganze** Platte. Sie zeigen vorher, was darauf ist, und nennen eine Zahl. Erst derselbe Befehl mit dieser Zahl löscht.

### USB-Stick in QEMU anstecken
```powershell
-drive if=none,id=stick,format=raw,file=usb-stick.img -device usb-storage,bus=xhci.0,drive=stick
```
Voraussetzung ist `-device qemu-xhci,id=xhci`. Für mehr als drei USB-Geräte `qemu-xhci,id=xhci,p2=8,p3=8` nehmen, sonst fügt QEMU einen Hub ein.

### Auf einen echten USB-Stick schreiben
- **`build\ai-os-usb.img`** (natives **BIOS + UEFI FAT32 USB-Disk-Image**) mit **Rufus**, **balenaEtcher** oder `dd` auf den USB-Stick schreiben.
- **`build\ai-os.iso`** (Hybrid-ISO für VMs, CD/DVD oder Rufus *DD-Image-Modus*).
