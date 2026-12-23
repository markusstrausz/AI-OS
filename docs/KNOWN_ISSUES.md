# MariniOS — Bekannte Fehler & Offene Aufgaben (Stand 2026-12-23)

## 1. Netzwerk & WLAN
- **Kein natives WLAN (802.11) auf Bare-Metal:**
  - Es existieren aktuell nur kabelgebundene Ethernet-Treiber (`e1000` und `RTL8139`).
  - Es fehlen chipsatzspezifische PCIe-/USB-WLAN-Hardwaretreiber (z. B. Intel `iwlwifi`, Realtek, Broadcom, Qualcomm), ein Firmware-Loader für binäre Hersteller-Blobs, die 802.11-MAC-Schicht (Scan/Auth/Assoc) sowie ein WPA2/WPA3-Supplicant (EAPOL 4-Way-Handshake, PBKDF2, AES-CCMP).
  - **QEMU-Einschränkung:** QEMU (`11.1.3`) emuliert keine 802.11-PCIe-WLAN-Hardware (nur kabelgebundene/virtuelle NICs wie `e1000`, `rtl8139`, `virtio-net`, `usb-net`). Echtes WLAN auf Host-Seite funktioniert in QEMU aktuell indirekt per NAT über den virtuellen `e1000`-Adapter.
- **Kein USB-Ethernet / Tethering (`usb-net`):** Trotz vorhandenem xHCI-Stack gibt es noch keinen CDC-ECM- oder RNDIS-Netzwerktreiber.
- **Keine modernen Gigabit-LAN-Treiber:** Karten wie Intel `e1000e`/`igb` oder Realtek `RTL8111/RTL8168` werden noch nicht unterstützt.
- **TLS: verbleibende Grenzen der Zertifikatsprüfung (`x509.c`):**
  - Lokale Sperrprüfung unterstützt HEX-Seriennummern in `/disk/revoked_serials.txt` oder `/home/revoked_serials.txt`, getrennt durch Leerzeichen, Doppelpunkte oder Zeilenumbrüche. Keine Netzwerk-Sperrprüfung (CRL/OCSP); keine P-521- oder Ed25519-Zertifikate, keine IPv6-SANs. Server mit P-384-Serverzertifikat können den Handshake ablehnen, weil der Client `secp384r1` nicht anbietet.
  - Die Uhrzeit kommt unauthentifiziert per NTP, ersatzweise aus der CMOS-Uhr. Wer NTP fälscht, kann abgelaufene Zertifikate wieder gültig erscheinen lassen.
  - Die Root-Liste ist einkompiliert und muss mit `tools/gen_ca_roots.py` aktualisiert werden (eigene CA: `--extra`).

- **Webbrowser MariniWeb:**
  - Kein Video/Audio, kein AVIF, kein `<canvas>`, keine `<iframe>`-Inhalte, keine CSS-Animationen; `transform` nur als Verschiebung.
  - SVG ohne Filter, Muster, Masken und Animation. WebP-Animationen zeigen das erste Bild.
  - JavaScript: Interpreter ohne JIT, kein Web Worker, WebSocket, WebGL, IndexedDB, WebAssembly, Shadow DOM und `crypto.subtle`. Große Web-Anwendungen laufen daher oft nicht oder nur langsam. Seiten mit Bot-Prüfung (Cloudflare) lehnen den Browser ab.
  - Ein einzelnes Skript darf 6 Sekunden rechnen; so lange reagiert das Fenster nicht. Nach drei Abbrüchen werden die Skripte der Seite abgeschaltet. Speichergrenze 96 MB je Seite.
  - `confirm()` antwortet immer mit Nein. `localStorage` und Cookies leben nur bis zum Schließen des Browsers.
  - CORS: Anfragen an fremde Server nur ohne Preflight und ohne Cookies.
  - Icon-Schriften mit Ligaturen (Material Icons) werden ausgeblendet; variable Schriften nur in der Grundstärke.
  - Keine arabische, hebräische oder ostasiatische Schrift, keine Datei-Uploads. Downloads bis 30 MB, kein Fortsetzen.

## 2. GUI, Terminal & Display
- **Terminal-Doppelumbruch bei langen Systemmeldungen:**
  - Der interne Terminal-Zeilenpuffer bricht Zeichen ab Spalte 84 (`TERM_COLS`) um, während `draw_terminal_contents()` bei `620 px` Fensterbreite visuell nach `(w->w - 24) / 8 = 74` Spalten umbricht. Dadurch können sehr lange Zeilen wie die Startmeldung ein Restzeichen (z. B. `)`) auf einer eigenen Zeile erzeugen.
- **Gesicherter Zustand:** kein Ruhezustand. Programme starten neu; nicht gespeicherter Text bleibt nur in C-IDE und Texteditor erhalten, nicht in Writer, HTML Studio und Paint. Offene Browser-Seiten und Terminal-Inhalt gehören nicht dazu. Beim harten Abschalten fehlen höchstens die letzten Sekunden. Der ganze Stand muss in den Arbeitsspeicher und zweimal auf das Laufwerk passen.
- **Fenstergröße:** Rechner, Player, Audio Studio und Spiele werden nur skaliert und wirken groß gezogen grob.
- **Zwischenablage:** nur Text und einzelne Dateien, keine Bilder; kein Austausch mit dem Wirtssystem (Windows).
- **Editoren:** kein Zeilenumbruch, lange Zeilen werden seitlich gescrollt. Der Texteditor-Schriftsatz kennt ASCII und deutsche Umlaute, andere Zeichen erscheinen als `?`, bleiben in der Datei aber erhalten.
- **UEFI-GOP-Auflösung fix:**
  - Dynamischer Auflösungswechsel zur Laufzeit funktioniert über Bochs VBE (`qemu -vga std`), nicht unter reinem UEFI GOP ohne VBE.

## 3. Hardware & Audio
- **Eingebaute Platten:** Es wird nur eine Platte verwendet (SATA vor NVMe) und davon eine FAT32-Partition; NTFS ist nicht lesbar. Die Freigabe zum Schreiben wird nicht gemerkt. Stecken zwei gleiche MariniOS-Sticks, kann der falsche als Startstick gelten. Der Schutz wurde nur in QEMU geprüft.
- **USB-Sticks:** Nur FAT32 mit 512-Byte-Sektoren (kein exFAT, NTFS, FAT16). Geräte hinter einem USB-Hub werden nicht erkannt. Während einer Übertragung steht die Oberfläche. Wird ein Stick beim Schreiben abgezogen, bleiben alte Dateien heil, es kann aber belegter Platz ohne Datei zurückbleiben (Windows: `chkdsk /f`). Ordner lassen sich nicht als Ganzes kopieren. Dateien haben kein Datum.
- **PCI nur über Segment 0 (`pci.c`):**
  - Alle Busse `0..255` werden über die Ports `0xCF8/0xCFC` gescannt. Weitere PCIe-Segmente und der erweiterte Konfigurationsraum (MCFG/ECAM) fehlen.
- **QEMU Audio unter Windows ohne Mikrofon:**
  - `-device AC97,audiodev=snd0` mit `-audiodev sdl` kann auf Windows-Hosts ohne aktives Aufnahme-Endgerät WASAPI-Recording-Fehlermeldungen auslösen (Abhilfe: `-NoAudio` beim Start oder Deaktivieren von Recording-Voices).

## 4. Speicher, Sicherheit & Toolchain
- **Boot und Interrupts:** Die Timer-Selbstprüfung wartet derzeit selbst auf Timer-Interrupts und kann bei einem ausgefallenen PIT hängen bleiben. Für Double Faults ist kein separater Interrupt-Stack eingerichtet.
- **Speicherisolation:** Die Kernel-Abschnitte sind in ihrer normalen Abbildung geschützt; dieselben physischen Seiten sind über die schreibbare Direct Map erreichbar. Die PMM-Bitmap unterscheidet reservierte Seiten nicht von regulär belegten Seiten; fehlerhafte interne Freigaben können deshalb reservierten Speicher freigeben.
- **Kein Multi-User- / Rechtemodell:** Alle Prozesse laufen ohne Benutzer-/Dateirechte-Isolation (`root`), es existiert kein Swap/Demand-Paging bei erschöpftem RAM.
- **Eingebauter C-Compiler (`cc.c`):** Unterstützt ein produktives C-Subset inkl. GUI-Builtins, aber keinen vollständigen C11-Präprozessor/Standardbibliothek und kein Linken mehrerer Übersetzungseinheiten.
- **HTTP-Server:** `httpd` dient nur für lokale Test-/Demo-Zwecke ohne Authentifizierung.
