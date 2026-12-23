# MariniOS — NetSurf-Portierungsstand

## Quelle

Der offiziell veröffentlichte NetSurf-Quellcode liegt unter
`third_party/netsurf`. Verifizierter Commit:
`a8507d0961e7dd2b74ff5397411fc09dccba6aa0`.

Dies ist der reale NetSurf-Quellbaum. Die aktuelle MariniWeb-App verwendet
weiterhin ihre eigene HTML-Anzeige und ist kein NetSurf-Frontend.

## Technische Inventur

| Bereich | MariniOS-Status | Nachweis |
|---|---|---|
| Prozessverwaltung | Vorhanden und getestet | `kernel/src/sched/sched.c`, `kernel/src/proc/elf.c` |
| Ring-3-Ausführung | Vorhanden und getestet | ELF64-Loader plus `SYS_*`-Aufrufe |
| Virtueller Speicher | Vorhanden, nicht vollständig POSIX-kompatibel | `kernel/src/mm/vmm.c`, `kernel/src/mm/pmm.c` |
| Systemaufrufe | Vorhanden und teilweise getestet | `kernel/src/proc/syscall.c`, `kernel/src/proc/syscall.h` |
| VFS/FAT32 | Vorhanden und getestet | `kernel/src/fs/vfs.c`, `kernel/src/fs/fat32.c` |
| Eigenes Fenster-API | Vorhanden und getestet | `kernel/src/gui/uwin.c`, `SYS_WIN_*` |
| Grafik/Framebuffer | Vorhanden und getestet | `kernel/src/drivers/fb.c`, Desktop-Compositor |
| Maus/Tastatur | Vorhanden und getestet | Fensterereigniswarteschlangen |
| Schriftendarstellung | Vorhanden: Bitmap-Fonts | `user/font8x8.h`, Desktop-Rendering |
| C-Heap Ring 3 | Vorhanden und getestet | `user/libc.c` (`sbrk`-basierter Free-List-Heap) |
| ELF-Linker im Build | Vorhanden und getestet | `build.ps1`, `lld` |
| POSIX/POSIX libc | Teilweise vorhanden | Monotone Zeit, FILE, Verzeichnisse und Socket-Basis in `user/libc.c` |
| POSIX Threads | Nicht vorhanden | Kein `pthread`-API und kein MariniOS-Thread-Socket |
| POSIX Zeit/FDS/stdio | Teilweise vorhanden | `clock_gettime`, `gettimeofday`, `FILE` und `DIR` vorhanden; `poll`/`select` fehlen |
| DNS | Vorhanden und getestet in QEMU | `net_dns_resolve` |
| TCP | Vorhanden, Einzelverbindungen und Polling | `net_tcp_connect/send/recv/close` |
| HTTP/HTTPS | Vorhanden und getestet | Kernel-HTTP-Schicht plus TLS 1.2 |
| VirtIO-Netzwerk | Vorhanden, nicht zuverlässig getestet | RX-Completion fehlte in der bisherigen Laufzeitprüfung |
| e1000-Netzwerk | Vorhanden und getestet | DHCP 10.0.2.15 in QEMU |
| libnsfb | Vorhanden, nicht native eingebunden | Statisch als MSYS-Baseline gebaut; kein MariniOS-RAM-Surface |
| NetSurf Core/DOM/CSS | Build bis Linker erreicht | Offizieller Quellbaum kompiliert; native MariniOS-Binary fehlt |
| JavaScript/Duktape | Nicht eingebunden | NetSurf-Abhängigkeit |
| Libcurl/libcurl fetching | Nicht eingebunden | NetSurf kann vorhandenen MariniOS-TCP-Stack nicht direkt verwenden |

## Verifizierter Dependency-Baseline-Build

Die folgenden offiziellen Bibliotheken wurden aus ihren eingebundenen
Commit-Ständen mit MSYS2 GCC statisch gebaut und installiert:

| Bibliothek | Status | Ergebnis |
|---|---|---|
| libwapcaplet | Erfolg | `third_party/prefix/lib/libwapcaplet.a` |
| libparserutils | Erfolg | `third_party/prefix/lib/libparserutils.a` |
| libhubbub | Erfolg | `third_party/prefix/lib/libhubbub.a` |
| libdom | Erfolg | `third_party/prefix/lib/libdom.a` |
| libcss | Erfolg | `third_party/prefix/lib/libcss.a` |
| libnsfb | Erfolg | `third_party/prefix/lib/libnsfb.a` |
| libnsutils | Erfolg | `third_party/prefix/lib/libnsutils.a` |
| NetSurf Framebuffer Core | Build bis Linker | Core/DOM/CSS/Frontend objektiert; Host-Linker bleibt offen |

Die Commit-IDs sind in
`third_party/NETSURF_DEPENDENCY_COMMITS.txt` festgehalten.

Die Windows-Checkouts von libnsbmp und libnsgif enthalten Testdateinamen,
die unter Windows `:` enthalten und deshalb nicht ausgecheckt werden können.
Der Core-HTML/CSS-Build wird deshalb zunächst ohne optionalen GIF/BMP-Decoder
verifiziert. Das ist keine NetSurf-Blockade; die Quellbäume bleiben in
`third_party/deps/` eingebunden.

ParserUtils und Hubbub benötigten auf dem Windows-Checkout eine kleine
CRLF-/Leerfeld-Kompatibilitätskorrektur in ihren Generatorskripten.

Der reale Framebuffer-Build erreicht den Linker mit dem eingebundenen
Commit. Die verbleibenden Host-Unsymbols sind konkret:

- Windows-Socket-Symbole (`socket`, `closesocket`) aus Socket-Fetchpfaden
- POSIX-Regex-Symbole (`regcomp`, `regexec`, `regfree`, `regerror`)
- libiconv-Symbole (`libiconv_open`, `libiconv`, `libiconv_close`)

Diese Bibliotheken sind keine MariniOS-Syscalls und dürfen nicht als
Platzhalter eingebunden werden. Für den MariniOS-Target-Build werden stattdessen
ein native libnsfb-RAM-Surface, MariniOS-Fetcher, Dateizugriff und
MariniOS-Zeit-/Ereignisschnittstellen benötigt.

## NetSurf-Abhängigkeiten

Das offizielle Framebuffer-Frontend benötigt mindestens:

- libnsfb für Surface, Plotting und Eingabe
- NetSurf-Common/Core
- libcss für CSS
- libdom für das DOM
- libwapcaplet für String-Internierung
- libparserutils
- Hubbub oder die aktuell in NetSurf verwendete HTML-Schnittstelle
- libnsutils
- libnsbmp, libnsgif und libpng/libjpeg je nach aktivierten Bilddecodern
- libcurl oder eine MariniOS-spezifische Fetcher-Implementierung
- eine MariniOS-POSIX-Laufzeit für Zeit, Dateien, Speicher, Stdio und TCP

Das Framebuffer-Frontend in
`third_party/netsurf/frontends/framebuffer` ist der technische Ausgangspunkt.
Es ist kein eigenständiger Browserersatz; Browser-Core, DOM, CSS, Layout,
Netzwerkfetch und Rendering stammen aus dem NetSurf-Quellbaum.

## Aktuelle technische Lücke

Ein Direktlink des aktuellen Quellbaums ist nicht möglich, weil MariniOS
keine POSIX-/NetSurf-Abhängigkeiten bereitstellt. Insbesondere fehlen:

1. `FILE*`, Verzeichnis-, Zeit- und POSIX-Socket-Schnittstellen.
2. libnsfb-Surface-/Plotter-/Ereignis-Backend.
3. Build-Support für die NetSurf-Laufzeitbibliotheken.
4. Asynchroner Fetcher für NetSurf statt des bisherigen 32/64-KiB-Gesamtabrufs.
5. Resource-Loader für NetSurf-Nachrichten, CSS und Icons.

## Implementierungspfade

### Schritt 1: native POSIX-Brücke

Erweitern Sie `user/libc.c` um die tatsächlichen Symbole, die der Cross-Build
aus dem Linkerreport anfordert. Dazu gehören keine simulierten APIs; nur
Schnittstellen, die gegen MariniOS-Syscalls implementiert werden.

### Schritt 2: NetSurf-MariniOS-Frontend

Portieren Sie die Framebuffer-Frontend-Schnittstelle auf MariniOS-Fenster:

- `netsurf_init`
- Browserfenster-Create/Destroy
- libnsfb-kompatible Surface- und Plotterfunktionen
- Maus-, Tastatur- und Wheel-Ereignisse
- Scheduler-/Timer-Callbacks
- Resource-/Dateizugriff

### Schritt 3: Fetch-Backend

Implementieren Sie einen MariniOS-NetSurf-Fetcher auf Basis des bestehenden
TCP/DNS/TLS-Stacks. Er muss inkrementell liefern und HTTP-Status, Redirect,
Chunking und TLS-Verbindungen verwalten.

### Schritt 4: Integration

Ersetzen Sie erst nach dem erfolgreichen Cross-Build die bestehende
Demo-HTML-App in `kernel/src/gui/apps.c` durch das echte NetSurf-Frontend
unter dem Namen MariniWeb.
