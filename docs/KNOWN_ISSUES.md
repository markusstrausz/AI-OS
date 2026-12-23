# MariniOS — Bekannte Fehler & Offene Aufgaben (Stand 2026-12-19)

## 1. Netzwerk & WLAN
- **Kein natives WLAN (802.11) auf Bare-Metal:**
  - Eine PCI-Klassen-/Vendor-/Device-ID-Erkennung existiert mit `wifi status`; native WLAN-Frames und Treiber fehlen.
  - Für AR9285 ist jetzt ein Diagnosepfad für SREV-Prüfung, RTC-Reset/Wakeup und lesenden 4K-EEPROM-/MAC-Zugriff vorhanden. Er ist nicht auf echter AR9285-Hardware verifiziert und aktiviert weder Bus-Mastering noch TX/RX-DMA.
  - PHY-/RF-Initialisierung, Kanalwahl, RX-DMA und Beacon-Empfang fehlen weiterhin.
  - Es existieren aktuell nur kabelgebundene Ethernet-Treiber (`e1000`, `RTL8139`, VirtIO-Net).
  - Es fehlen chipsatzspezifische PCIe-/USB-WLAN-Hardwaretreiber (z. B. Intel `iwlwifi`, Realtek, Broadcom, Qualcomm), ein Firmware-Loader für binäre Hersteller-Blobs, die 802.11-MAC-Schicht (Scan/Auth/Assoc) sowie ein WPA2/WPA3-Supplicant (EAPOL 4-Way-Handshake, PBKDF2, AES-CCMP).
  - **QEMU-Einschränkung:** QEMU (`11.1.3`) emuliert keine 802.11-PCIe-WLAN-Hardware (nur kabelgebundene/virtuelle NICs wie `e1000`, `rtl8139`, `virtio-net`, `usb-net`). Echtes WLAN auf Host-Seite funktioniert in QEMU aktuell indirekt per NAT über den virtuellen `e1000`-Adapter.
- **Kein USB-Ethernet / Tethering (`usb-net`):** Trotz vorhandenem xHCI-Stack gibt es noch keinen CDC-ECM- oder RNDIS-Netzwerktreiber.
- **Keine modernen Gigabit-LAN-Treiber:** Karten wie Intel `e1000e`/`igb` oder Realtek `RTL8111/RTL8168` werden noch nicht unterstützt.
- **TLS 1.2 ohne X.509-Signatur-/CA-Verifikation (`tls.c`):**
  - `tls.c` extrahiert den Leaf-CN (`extract_cert_cn`), prüft die Server-Zertifikatskette jedoch noch nicht kryptographisch gegen einen Root-CA-Trust-Store (Hostnamen-/Signatur-Prüfung offen).

## 2. GUI, Terminal & Display
- **Terminal-Doppelumbruch bei langen Systemmeldungen:**
  - Der interne Terminal-Zeilenpuffer bricht Zeichen ab Spalte 84 (`TERM_COLS`) um, während `draw_terminal_contents()` bei `620 px` Fensterbreite visuell nach `(w->w - 24) / 8 = 74` Spalten umbricht. Dadurch können sehr lange Zeilen wie die Startmeldung ein Restzeichen (z. B. `)`) auf einer eigenen Zeile erzeugen.
- **UEFI-GOP-Auflösung fix:**
  - Dynamischer Auflösungswechsel zur Laufzeit funktioniert über Bochs VBE (`qemu -vga std`), nicht unter reinem UEFI GOP ohne VBE.

## 3. Hardware & Audio
- **PCI-Scan auf Bus `0..7` begrenzt (`pci.c`):**
  - Systeme mit Geräten auf PCIe-Bussen `> 7` oder mehreren PCIe-Segmenten (MCFG/ECAM) werden aktuell nicht vollständig gescannt.
- **QEMU Audio unter Windows:**
  - Der Standardstart verwendet `ich9-intel-hda` mit `hda-output`; damit wird kein Aufnahme-Endgerät angefordert.
  - `-NoAudio` kann weiterhin für vollständig lautlose Starts verwendet werden.

## 4. Speicher, Sicherheit & Toolchain
- **Kein Multi-User- / Rechtemodell:** Alle Prozesse laufen ohne Benutzer-/Dateirechte-Isolation (`root`), es existiert kein Swap/Demand-Paging bei erschöpftem RAM.
- **Eingebauter C-Compiler (`cc.c`):** Unterstützt ein produktives C-Subset inkl. GUI-Builtins, aber keinen vollständigen C11-Präprozessor/Standardbibliothek und kein Linken mehrerer Übersetzungseinheiten.
- **X.509-/HTTP-Hardening & `RDRAND`:** TLS-PRNG nutzt keinen Hardware-`RDRAND`/`RDSEED`-Check falls gewünscht, und `httpd` dient nur für lokale Test-/Demo-Zwecke ohne Authentifizierung.
