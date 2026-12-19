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
- X.509-Zertifikatsketten- und Signaturprüfung gegen einen eingebetteten Root-CA-Trust-Store in [tls.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/net/tls.c).
- Erweiterung des PCI-Scanners ([pci.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/pci.c)) auf Bus `0..255` bzw. ACPI-MCFG (PCIe ECAM).
- Hardware-Entropie (`RDRAND`/`RDSEED`) für Krypto-Zufallszahlen.

## Meilenstein 3: Desktop-, Terminal- & App-Feinschliff
- Saubere Entkopplung von Terminal-Logikspalten und aktueller Fensterbreite (`TERM_COLS` vs. dynamisches Wrap ohne Einzelzeichen-Umbruch).
- Weitere LAN-Treiber (`e1000e`, `RTL8111/8168`) für moderne Desktop-/Notebook-Hardware.
- Paket-/App-Verwaltung über HTTPS zum Nachladen von Userland-Programmen auf `/disk`.
