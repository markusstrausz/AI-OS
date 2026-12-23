# MariniOS — Aktueller Entwicklungsstand (Snapshot 2026-12-23)

Stand nach Sicherung des vollständigen Quellcodes, der lauffähigen QEMU-Umgebung (`QEMU 11.1.3`) und der verifizierten Desktop-/Terminal-Ausgabe.

## 1. Kernel & CPU-Basis
- **Architektur:** x86-64 Higher-Half-Kernel (`Limine v9.x`, BIOS + 64-Bit-UEFI `BOOTX64.EFI`)
- **CPU / Speicher:** GDT/TSS, 256-Einträge-IDT, 8259 PIC, FPU/SSE, PMM, VMM (`W^X` + NX, 2-MiB HHDM & isolierte User-PML4s), Kernel-Heap
- **SMP & Power Management:** Multi-Core LAPIC-Initialisierung & Timer-Kalibrierung ([smp.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/cpu/smp.c)), ACPI `PM1a_CNT`, DSDT-`_S5_`-Shutdown und Reset ([acpi.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/cpu/acpi.c), [power.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/cpu/power.c))
- **Scheduling & Ring-3:** Preemptiver Scheduler, Ring-3 ELF64-Loader ([elf.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/proc/elf.c)), `SYSCALL/SYSRET` + `int 0x80` ([syscall.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/proc/syscall.c)), Crash-Isolation & Crash-Manager ([crash.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/dev/crash.c))

## 2. Gerätetreiber
- **Bus:** PCI-Scanner für alle Busse `0..255` (Segment 0), bis zu 256 Funktionen ([pci.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/pci.c))
- **Eingabe:** PS/2 Tastatur/Maus mit umschaltbarem US/DE-Layout ([ps2.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/ps2.c)), xHCI USB 3.0 für Tastatur, `usb-tablet` (absolute Zeigerkoordinaten) und USB Mass Storage BOT/SCSI ([xhci.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/xhci.c))
- **Massenspeicher:** SATA AHCI ([ahci.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/ahci.c)), NVMe PCIe ([nvme.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/nvme.c)), USB-MSC
- **Grafik:** Linear Framebuffer, Backbuffer mit Dirty-Rect- & Cursor-Fast-Path, globales Scissor-Clipping (`fb_set_clip` / `fb_clear_clip`), Bochs VBE Live-Auflösungswechsel + UEFI GOP ([fb.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/fb.c))
- **Audio:** AC'97 PCM-DMA & Intel HDA ([audio.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/audio.c), [hda.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/hda.c))
- **Netzwerk (Ethernet):** Intel `e1000` ([e1000.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/e1000.c)) und Realtek `RTL8139` ([rtl8139.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/rtl8139.c))

## 3. Dateisysteme & Deployment
- **VFS & RAMDisk:** In-Memory VFS (`VFS_MAX_NAME = 64`, inkl. `/tmp`, `/home`, `/bin`, `/disk`), USTAR-RAMDisk `/ramdisk` ([vfs.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/fs/vfs.c), [tar.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/fs/tar.c))
- **FAT32:** MBR/GPT-FAT32 mit LFN & Unterverzeichnissen unter `/disk` ([fat32.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/fs/fat32.c))
- **UEFI-Installer:** Shell-Kommando `install` (nur auf eine von MariniOS eingerichtete Platte, sonst `install format` mit Rückfrage) schreibt `kernel.elf`, `BOOTX64.EFI`, `initrd.tar` und `limine.conf` auf `/disk` ([shell.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/shell/shell.c))

## 4. Netzwerkstack & Protokolle
- Ethernet, ARP, IPv4, ICMP (`ping`), UDP, DHCP-Client, DNS-Resolver, NTP-Zeit, TCP, HTTP-Client (`httpget`) & lokaler HTTP-Server (`httpd`) ([net.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c), [httpd.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/httpd.c))
- Freestanding TLS 1.3 (`X25519`) und TLS 1.2 Client (`ECDHE-RSA` / `ECDHE-ECDSA`, `AES-128-GCM`, `ChaCha20-Poly1305`, `X25519`, `P-256`) mit Prüfung von Zertifikatskette, Hostname, Gültigkeit, ServerKeyExchange-Signatur und Server-Finished gegen 112 eingebettete Root-CAs ([x509.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/x509.c), [pubkey.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/pubkey.c), [ca_roots.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/ca_roots.c), erzeugt mit `tools/gen_ca_roots.py`) ([tls.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/tls.c))
- Gemini-Bridge Integration ([gemini.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/gemini.c), [gemini_bridge.py](file:///C:/Users/marku/Downloads/AI-OS/tools/gemini_bridge.py))

## 5. Desktop-GUI, Shell & Userland-Programme
- **Desktop Compositor & Shell:** Prism-Glass GUI mit Taskleiste, Dock, Zwischenablage, Fenster-Clipping, dynamischem Terminal-Zeilenumbruch ([gui.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/gui/gui.c)), Shell mit Pipes `|`, Umleitung `>`/`>>`, `env`/`export`/`$VAR`, Hintergrundausführung `&` und `.sh`-Skripten ([shell.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/shell/shell.c))
- **Menüs:** ein Baustein für Kernel und Programme (`kernel/src/lib/menubar.h`, `user/umenu.h`), Befehle in `gui/menus.h`.
- **Fenstergröße:** `SYS_WIN_RESIZE` (43) und `EV_RESIZE`; Programme melden sich mit `uwin_resizable()` an, andere werden skaliert (`gui/uwin.c`).
- **Desktop-Symbole:** `gui/deskicons.c`, gespeichert in `/home/desktop.cfg`.
- **Plattenschutz:** `fs/diskguard.c`; SATA- und NVMe-Treiber fragen vor jedem Schreiben nach dem freigegebenen Bereich. Eigene Platten erkennt `fs/fat32.c` an der Kennung `AIOSFAT` im Bootsektor. Den Startstick sucht `main.c` über die Angaben von Limine und `/boot/kernel.elf`.
- **Systemzustand:** `dev/state.c` (tar, geprüft vor dem Laden, Austausch erst nach vollständigem Schreiben); Auswahl, Automatik und Wiederherstellung in `gui/gui.c`. Fremde Stände werden nicht überschrieben.
- **Texte bearbeiten:** C-IDE, Texteditor, Writer und HTML Studio nutzen denselben Baustein `kernel/src/lib/textedit.h` (Cursor, Maus, Auswahl, Rückgängig, Scrollen). Vor dem Verwerfen ungespeicherter Texte wird einmal gefragt.
- **Zwischenablage:** `dev/clip.c`, bis 1 MB, für Desktop, Terminal und Programme gemeinsam. Rechtsklick-Menü in jedem Fenster.
- **USB-Sticks:** An- und Abstecken im Betrieb (`drivers/xhci.c`), bis zu drei Sticks als eigene FAT32-Laufwerke (`fs/usbvol.c`, `fs/fat32.c`), sicheres Auswerfen. Ohne von MariniOS eingerichtete Platte dient ein beim Start steckender Stick zusätzlich als `/disk`, zuerst der Startstick. Vor dem Auswerfen (Menü oder `usb eject`) wird der Zustand gesichert.
- **Eingebaute GUI-Apps:** Terminal, einfacher Fallback-Browser (inkl. PNG/zlib-Decoder [png.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/lib/png.c) & Inline-CSS), C-IDE mit nativem C-Compiler `cc` (inkl. GUI-Builtins `win_open`/`win_rect`/`win_flush`/`win_poll`), Task Manager, Crash Manager, Gemini AI ([apps.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/gui/apps.c), [cc.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/dev/cc.c))
- **Ring-3 Userland-Binaries (`/bin/*.elf`):** `hello`, `counter`, `py` (Python-3-Subset), `writer`, `htmled`, `paint`, `viewer`, `calc`, `player`, `studio` (16-Step Audio Studio 2.0), `ray3d`, `snake`, `tetris`, `pong`, `breakout`

## 5a. Webbrowser MariniWeb (`/bin/browser.elf`, Quellcode `user/web/`)
- **Prozess:** läuft vollständig in Ring 3; der Kernel liefert nur TCP-/TLS-Streams (`SYS_STREAM_*`, `net/stream.c`).
- **Netz:** HTTP/1.1 mit Keep-Alive, gzip, Chunked, Weiterleitungen, Sitzungs-Cookies (nur im RAM); `https` → `http` wird blockiert.
- **Darstellung:** HTML-Parser, CSS (Selektoren, Kaskade, Variablen, `calc()`, Media-Queries), Block/Inline/Float/Tabelle/Flexbox/Grid/Positionierung, Verläufe, Schatten, Masken, JPEG/PNG/GIF/WebP, eigener SVG-Zeichner (`svg.c`), Webfonts TTF/OTF/WOFF/WOFF2 (`woff.c`).
- **JavaScript:** QuickJS (`third_party/quickjs`), DOM-Klassen in `prelude.js` (nach Änderungen `python tools/gen_prelude.py`), Anbindung in `js.c`. Eine Laufzeitumgebung je Seite, Zeit- und Speichergrenzen, CORS, keine lokalen Dateien. Abschaltbar mit dem Knopf „JS“.
- **Bedienung:** Tabs, Verlauf, Lesezeichen (`/disk/lesezeichen.txt`, ohne Datenträger `/home`), Formulare, Suche in der Seite (Strg+F), Markieren/Kopieren (Strg+C), Zoom (Strg +/−/0), Downloads nach `/disk/Downloads` oder `/home/Downloads` (Strg+S).
- **Kernel dafür:** Fensterereignisse 5 (Bewegung) und 6 (Loslassen), Tasten 0x80–0x82, `SYS_TIME` 41, `SYS_DISK_READY` 42, Dateien bis 32 MB.
- **Start:** Dock, Launcher, `browse [url]`.

## 6. Teststand PCI & TLS (2026-12-23, Linux, QEMU 8.2)
- **Signaturen:** 6072 Wycheproof-Testvektoren (RSA PKCS#1/PSS, ECDSA P-256/P-384) ohne Abweichung.
- **TLS:** 50 lokale Fälle (gültige Ketten, gefälschte Ketten, manipulierte Handshakes) sowie `pypi.org`, `files.pythonhosted.org` und `registry.npmjs.org` wie erwartet.
- **QEMU:** Boot BIOS + UEFI, `selftest` pass=10 fail=0, NVMe auf Bus 65 mit 73 PCI-Funktionen erkannt.
- **Weiterleitungen:** `https://` → `http://` wird blockiert (Fehler -21), `https://` → `https://` und `http://` → `https://` funktionieren.
- **Browser:** 130 echte Webseiten (Mozilla-Readability-Sammlung) und zehntausende absichtlich beschädigte Seiten, Bilder und Schriften ohne offene Speicherfehler (ASan/UBSan); `pypi.org` live. JavaScript: 40 eigene DOM-Tests, dazu jQuery 3, React 18, Vue 3, Bootstrap 5, Alpine 3, htmx 2, lodash und cookieconsent auf einer Testseite, auch in QEMU. Wikipedia-Artikel nur als lokaler Nachbau mit dem originalen MediaWiki-CSS geprüft, nicht gegen den echten Server.
- **TLS 1.3:** 45 Fälle inkl. Angriffe, KeyUpdate, Client-Zertifikatsanfrage.
- **Scheduler:** Der Desktop wartete mit `hlt` und blieb dabei lauffähig; Programme bekamen dadurch nur etwa jeden 16. Zeitschlitz. Jetzt schläft er (`gui.c`).
- **Nicht geprüft:** `build.ps1` unter Windows, echte Hardware.

## 7. Verifizierter Teststand vor Backup (2026-12-19)
- **Build (`build.ps1`):** Exit-Code `0`, `ai-os.iso` (`5062656` Bytes), `ai-os-usb.img` (`41943040` Bytes)
- **QEMU Smoketest (`qemu_smoke.py`):** Exit-Code `0`, `[SELFTEST] summary pass=10 fail=0`, `[HWCHECK] pass=5 warn=0` (`ahci=1`, `fat32=1`, `sysret=1`, `acpi=1`, `audio=AC97 DMA`), `httpd`, TLS 1.2 und alle geprüften Userland-Apps (`py`, `snake`, `tetris`, `pong`, `breakout`, `player`, `htmled`, `writer`, `calc`, `paint`, `viewer`, `ray3d`, `studio`) erfolgreich ausgeführt.
- **Visuelle GUI-Prüfung:** Screenshot (`1280x800`) bestätigte sauberen Zeilenumbruch und korrektes Clipping im Terminal-Fenster.
