# MariniOS — Nächste Entwicklungsziele (Roadmap)

## Meilenstein 0: Sicherung & Baseline (Abgeschlossen am 2026-12-19)
- Vollständige Archivierung des Quellcodes (`MariniOS-src-2026-12-19.zip`).
- Aufbewahrung einer eigenständig startfähigen QEMU-11.1.3-Umgebung samt verifizierter ISO/USB-Images (`ai-os.iso`, `ai-os-usb.img`, `kernel.elf`).
- Dokumentation von Entwicklungsstand, bekannten Fehlern und nächsten Zielen.

## Meilenstein 1: WLAN- & Konnektivitäts-Grundlagen (Nächster Schritt nach Hardware-Abstimmung)
Da QEMU keine physische 802.11-PCIe-Hardware emuliert und reale WLAN-Karten herstellerspezifische Firmware-Blobs benötigen, gliedert sich der Ausbau in drei klare Bausteine:
1. **802.11-MAC-Schicht & Scan-/Verbindungsmanager:**
   - Verwaltung von SSID-Scans, Kanälen, Auth-/Association-Zuständen, Management-Frames und Netzwerkprofilen (`/disk/wifi.cfg`).
   - Integration in Shell (`wifi scan`, `wifi connect <ssid> <psk>`, `wifi status`) und Desktop-GUI (`Wi-Fi Manager`).
2. **WPA2 / WPA3-Supplicant:**
   - Schlüsselableitung (`PBKDF2-HMAC-SHA1`, `PRF`), EAPOL 4-Way-Handshake und `AES-CCMP` Datenverschlüsselung (sowie Vorbereitung auf SAE/GCMP für WPA3).
   - Verifikation über deterministische Testvektoren und einen virtuellen 802.11-Loopback/Mock-PHY im `selftest`.
3. **Hardware-Anbindung & Firmware-Loader (`/disk/firmware`):**
   - Generischer Firmware-Loader für binäre Hersteller-Blobs von FAT32/VFS.
   - Gezielter PCIe-Treiber für einen definierten Ziel-Chipsatz (entsprechend den konkreten PCI Vendor/Device-IDs der Zielhardware, z. B. Intel `iwlwifi` oder Realtek) **plus** optionaler **USB-Ethernet / Tethering-Treiber (`CDC-ECM` / `RNDIS` / QEMU `usb-net`)** für sofortiges echtes Internet über USB-Adapter oder Smartphones.

## Meilenstein 2: Sicherheit & Systemhärtung
- [x] X.509-Zertifikatsketten- und Signaturprüfung gegen eingebetteten Root-CA-Trust-Store (2026-12-23).
- [x] PCI-Scan über Bus `0..255`, Gerätetabelle auf 256 Funktionen erweitert (2026-12-23).
- [x] Hardware-Entropie: `RDRAND` wird in `csprng_bytes()` genutzt.
- [ ] ACPI-MCFG (PCIe ECAM) für weitere PCI-Segmente und erweiterten Konfigurationsraum.
- [ ] Authentifizierte Zeitquelle und Sperrprüfung (OCSP) für TLS.

## Webbrowser
- [x] Eigene Engine in Ring 3 (HTML, CSS, Layout, Bilder, Formulare, Tabs) und TLS 1.3 (2026-12-23).
- [x] WebP, SVG, Webfonts (WOFF/WOFF2), Verläufe, Schatten, Umlaut-Domains (2026-12-23).
- [x] Suche in der Seite, Markieren und Kopieren, Zoom, Downloads (2026-12-23).
- [x] JavaScript mit QuickJS und eigener DOM-Anbindung (2026-12-23).
- [ ] `<canvas>`, CSS-Animationen und -Transformationen, `<iframe>`.
- [ ] Skripte in Scheiben ausführen, damit das Fenster immer reagiert.
- [ ] Datei-Uploads, dauerhafte Cookies (freiwillig).

## Meilenstein 3: Desktop-, Terminal- & App-Feinschliff
- [x] C-IDE mit Mauszeiger, Auswahl, Rückgängig; Zwischenablage für das ganze System; USB-Sticks im Betrieb (2026-12-23).
- [x] Pulldown-Menüs, freie Fenstergröße, eigene Desktop-Symbole, Systemzustand auf Stick oder im Image (2026-12-23).
- [x] Schreibschutz für fremde eingebaute Platten, Rückfrage vor dem Formatieren (2026-12-23).
- [ ] Test auf echter Hardware, bebilderte Anleitung.
- [ ] USB-Hubs, exFAT, Ordner kopieren.
- Saubere Entkopplung von Terminal-Logikspalten und aktueller Fensterbreite (`TERM_COLS` vs. dynamisches Wrap ohne Einzelzeichen-Umbruch).
- Weitere LAN-Treiber (`e1000e`, `RTL8111/8168`) für moderne Desktop-/Notebook-Hardware.
- Paket-/App-Verwaltung über HTTPS zum Nachladen von Userland-Programmen auf `/disk`.
