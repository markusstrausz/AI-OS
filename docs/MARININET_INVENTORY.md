# MariniNet - Technische Bestandsaufnahme

Stand: 2026-12-21

## Bewertungslegende

- **Vollstaendig:** Implementiert und im Quellcode integriert
- **Teilweise:** Grundfunktionen vorhanden, wichtige Faehigkeiten fehlen
- **Fehlerhaft:** Bekannter oder nachgewiesener Fehler
- **Nicht vorhanden:** Kein entsprechender Quellcode gefunden
- **Nicht getestet:** Vorhanden, aber keine dokumentierte Hardware-/End-to-End-Pruefung

## 1. Architektur und Komponenten

| Komponente | Status | Beleg | Anmerkung |
|---|---|---|---|
| PCI-/PCIe-Erkennung | Teilweise | [pci.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/pci.c:13) | Vollständige PCI-Konfiguration eines Busses, Scan über 256 Busse, 32 Steckplätze und bis zu acht Funktionen; nur BAR0..BAR5 werden unterstützt, MCFG/PCIe-Bridge-Routing fehlt. Die Liste ist auf 48 Geräte begrenzt. |
| E1000 Ethernet | Teilweise | [e1000.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/e1000.c:97) | Intel-QEMU-Geräte unterstützt; Reset, MAC, RX/TX-DMA-Ringe und Polling vorhanden. Keine IRQ-/Interrupt-Integration. |
| RTL8139 Ethernet | Teilweise | [rtl8139.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/rtl8139.c:15) | Echtzeit-/QEMU-Polling-Treiber für Vendor 0x10EC/Device 0x8139; RX-Ring, TX-Puffer und Reset vorhanden. Keine IRQ-Integration. |
| VirtIO-Net | Fehlerhaft | [virtio_net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/virtio_net.c:1) | Keine RX-/TX-Used-Ring-Completion in wiederholten QEMU-Laufzeitprüfungen. Der Treiber ist sicherheitsbedingt deaktiviert und darf nicht als Standard verwendet werden. |
| USB als Netzwerkgerät | Nicht vorhanden | [xhci.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/xhci.c) | xHCI unterstützt HID und USB-Massenspeicher, aber keine USB-NCM/CDC-Ethernet/RNDIS-Klasse. |
| Ethernet II | Vollstaendig | [net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c:18) | Ethernet-II-Framing vorhanden. |
| ARP | Vollstaendig | [net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c:300) | Anfrage, Antwort und Cache vorhanden. |
| IPv4 | Teilweise | [net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c:800) | Headerprüfung, Routing, Prüfsumme und ICMP vorhanden. IPv4-Fragmentierung und Reassembly fehlen. |
| ICMP | Teilweise | [net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c:820) | Echo-Anfragen und Ping-Antworten vorhanden. ICMP-Datenpakete sind nicht als öffentliche API verfügbar. |
| UDP | Teilweise | [net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c:399) | Interne UDP-Sendeunterstützung für DHCP, DNS und NTP. Keine öffentliche UDP-Socket-/Empfangs-API. |
| TCP | Teilweise | [net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c:280) | 16-Socket-Tabelle, Listen/Connect/Send/Receive/Close, SYN, ACK, FIN, RST, Empfangspuffer und Retransmission vorhanden. Kein zuverlässiges Sliding-Window-/SACK-/Out-of-Order-/Fast-Retransmit-System. |
| DHCP-Client | Teilweise | [net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c:888) | DISCOVER/REQUEST/ACK-Ablauf, IP, Maske, Gateway und DNS vorhanden. Kein vollständiger Lease-Timer, keine automatische Erneuerung oder NAK-Abhandlung. |
| DNS-Resolver | Teilweise | [net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c:1130) | IPv4-literal oder UDP-Name-zu-A-Record-Aufloesung. Keine generische Record-/CNAME-/DNSSEC-/Parallelitätsverwaltung. |
| HTTP/HTTPS | Vollstaendig | [net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c:1500) | HTTP 1.1 GET/POST, Umleitungen und HTTPS über TLS 1.2. |
| TLS | Teilweise | [tls.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/tls.c:1091) | TLS-Handshake mit ausgewählten ECDHE-/AES-GCM-/ChaCha20-Suiten. Die Zertifikatsketten-/CABundle-Verifikation ist nicht als vollständiger Trust-Store nachgewiesen. |
| Lokaler HTTP-Server | Vollstaendig | [httpd.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/httpd.c:1) | TCP-Listener, GET und statische VFS-Dateien. |
| Firewall | Teilweise | [net.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/net/net.c:208) | Bis zu 16 statische eingehende Regeln; keine persistente Konfiguration oder Public-Ring-3-Administration. |
| Socket-Ring-3-API | Teilweise | [syscall.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/proc/syscall.c:700) | DNS, TCP-Connect, Send, Receive und Close sind als Syscalls vorhanden. Kein Listen/Accept, kein UDP und keine POSIX-socket()-ähnliche allgemeine API. |
| WLAN / IEEE 802.11 | Erkennung + AR9285-Diagnose | [wlan_ident.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/wlan_ident.c), [ath9k.c](file:///C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/ath9k.c) | PCI-Erkennung, SREV-Prüfung, RTC-Reset/Wakeup und lesender 4K-EEPROM-/MAC-Pfad vorhanden; nur Quellenabgleich, noch kein echter Hardwaretest. Kein PHY/RF-Setup, RX-DMA, Beacon-Empfang oder WPA2-/WPA3-Pfad. |
| Network Manager GUI | Nicht vorhanden | [gui.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/gui/gui.c:1198) | Keine dedizierte Netzwerkverwaltung. |

## 2. Treiberstatus

### Intel E1000

- Im Quellcode vorhanden und in QEMU als `-device e1000` eingebunden.
- Unterstützte Erkennung: 8086:100E, 8086:10D3, 8086:100F und Intel-Klasse 02/00 als Fallback.
- Physische 32-RX-/32-TX-Descriptor-Ringe und 64-KiB-Puffer.
- Polling-Modus; Interrupt-Masken werden deaktiviert.
- Status unter [e1000.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/e1000.c:97): **In QEMU getestet**, echte Hardware **nicht getestet**.

### RTL8139

- Erkennung: 10EC:8139.
- I/O-BAR, Software-Reset, MAC-Auslesen, RX-Ring und vier TX-Slots vorhanden.
- Polling-Modus; Interrupt-Masken werden deaktiviert.
- Status unter [rtl8139.c](/C:/Users/marku/Downloads/AI-OS/kernel/src/drivers/rtl8139.c:15): **Implementiert, nicht als reale Hardware getestet**.

### VirtIO-Net

- Mehrere Diagnoseläufe mit Legacy-Queue, Split-Deskriptoren und RX-Polling ohne Interruptabhängigkeit.
- QEMU-Gerät wurde erkannt und TX-Notify ausgegeben, aber kein TX-/RX-Used-Ring-Completion beobachtet.
- Status: **Fehlerhaft und sicherheitsbedingt deaktiviert**. Für den Standard-Start wird E1000 verwendet.

## 3. TCP/IP-Qualitätsbewertung

TCP ist für HTTP-, Test- und kleine bidirektionale Anwendungen teilweise geeignet. Es fehlen unter anderem:

- korrekte Herausgabe eines empfangenen Fensters mit gezähltem Datenfortschritt;
- Out-of-Order-Speicherung;
- selektive Wiederholung, Fast Recovery und begrenzte Congestion Control;
- vollständige FIN-Zustandsautomatik;
- Zeitgeber für inaktive/verlorene Verbindungen;
- Fragmentierung und Reassembly;
- UDP-Sockets;
- Robustere TCP-Checksummen- und Sequenzvalidierung;
- Multi-CPU-Sicherheitsprüfung außerhalb der vorhandenen TCP-/Firewall-Spinlocks.

Die Paketgrößen sind in mehreren Pfaden begrenzt und Firewall-Prüfungen existieren, aber keine konsistente allgemeine Socket-/Paketgrenzenarchitektur.

## 4. Sicherheitsstatus

| Thema | Status | Bemerkung |
|---|---|---|
| IPv4-Headerprüfung | Teilweise | Längen, IHL und optionale Headerprüfsumme werden geprüft. Gesamtlängenlogik ist an mehreren Stellen unvollständig; UDP/TCP-Checksummen werden nicht konsistent geprüft. |
| IPv4-Destination | Teilweise | Keine vollständige Routing-/Source-Address-Validierung. |
| Firewall | Teilweise | 16 lokale Regeln für eingehende Pakete vorhanden. Standardmäßig werden unbekannte eingehende Dienste nur ohne Listen-Socket nicht bedient. |
| TCP-Socket-Ressourcen | Teilweise | 16 globale Sockets, pro-Socket 32-KiB-RX-Puffer. Keine vollständige Prozess-/Besitzerisolation oder Beziehungsprüfung für alle Syscalls. |
| DNS | Teilweise | Hostnamenlängen, Transaktions-ID und CNAME-/A-Record-Verarbeitung sind begrenzt. Kein DNSSEC. |
| TLS | Teilweise | Verschlüsselung vorhanden, Zertifikatsvalidierung muss vor als sicher bezeichneten HTTPS-Verbindungen separat geprüft werden. |
| Ring-3-Zeiger | Teilweise | DNS, Clip und Socket-Puffer prüfen Benutzerbereiche teilweise. Eine einheitliche Socket-PID-/FD-Berechtigung fehlt. |
| WLAN-Zugangsdaten | Nicht vorhanden | Keine WLAN- oder WPA-Zugangsdatenverwaltung. |

## 5. WLAN

Die PCI-WLAN-Geräteerkennung ist als erste Infrastrukturstufe vorhanden: PCI-Geräte der Klasse 0x02/0x80 werden erfasst, bekannte Atheros-ATH5K-/ATH9K-, Realtek- und Intel-Geräte werden klassifiziert und über `wifi status` angezeigt.
Für Atheros AR9285 existiert ein Diagnosepfad mit PCI-BAR0-MMIO-Mapping, Revisionserkennung, RTC-Reset/Wakeup und lesendem Zugriff auf die 4K-EEPROM-MAC-Adresse. Bus-Mastering bleibt deaktiviert, da DMA noch nicht eingerichtet ist. Reset- und EEPROM-Zugriffe wurden noch nicht auf echter AR9285-Hardware verifiziert; PHY/RF, DMA und Beacon-RX sind weiterhin offen.

Eine konkrete WLAN-Unterstützung darf erst nach Identifikation eines tatsächlichen PCI-/USB-Chipsatzes und der verfügbaren offiziellen Dokumentation zugesagt werden.

## 6. Erster Implementierungsplan

1. QEMU-VirtIO-Net als dritte, einheitliche Ethernet-Backend-Option implementieren.
2. Den Treiberzugriff hinter einen bestehenden NIC-Dispatch in `net.c` setzen und keine Anwendungen direkt an Hardware binden.
3. Ring-/Poller-Semantik absichern und Deskriptorgrenzen prüfen.
4. Öffentliche UDP-Socket-Funktionen mit Besitz-, Timeout- und Größenbegrenzung ergänzen.
5. TCP-Zustandsautomatik und Empfangsfolge systematisch testen.
6. DHCP-Lease, DHCP-Abbruch, erneute Konfiguration und Link-Unterbrechungen ergänzen.
7. Netzwerk-Self-Test direkt in die bestehende Hardware-/Boot-Teststrategie integrieren.
8. Danach echte LAN-Hardware anhand nachweisbarer IDs und Datenblätter erweitern.
9. Erst danach WLAN-Unterstützung anhand eines konkret identifizierten Chipsatzes beginnen.

## 7. Erste Meilensteinbewertung

| Ziel | Status |
|---|---|
| Virtuelle LAN-Karte unter QEMU erkennen | **Erfüllt**: E1000; RTL8139 zusätzlich implementiert |
| Automatische IP per DHCP | **Teilweise**: QEMU-Test erfolgreich, Lease-Erneuerung nicht vollständig |
| ARP | **Erfüllt** |
| UDP-Pakete | **Teilweise**: Intern für DHCP/DNS/NTP; keine öffentliche Socket-API |
| TCP-Verbindungen | **Teilweise**: Grundfunktionen vorhanden |
| DNS | **Teilweise**: A-Record-Auflösung vorhanden |
| HTTP-Daten übertragen | **Erfüllt**: HTTP/HTTPS-Client vorhanden |
