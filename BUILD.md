# Firmware für das 13,3-Zoll-Panel erstellen und übertragen

Für das 13,3-Zoll-Panel mit ESP32-C6 und dem Spectra-6-Bildschirm EL133UF3 gibt es drei Firmwarevarianten. **PlatformIO, Panel Studio (GUI und CLI) und das Windows-Skript `build.ps1` verwenden standardmäßig `epd13-managed`.** Vor dem ersten Build das öffentliche HTTPS-Vertrauensprofil konfigurieren. Für die Supervisor-App zusätzlich das Freigabeprofil und für den festen Hallenbildserver das Bildserverprofil setzen. [Profilkonfiguration](#firmware-für-den-verwalteten-https-abruf)

| PlatformIO-Umgebung | Einsatz | Anwendungsdatei (Pfad ab Firmwareverzeichnis) |
| --- | --- | --- |
| `epd13` | Reguläre Offline-Firmware | `.pio/build/epd13/firmware.bin` |
| `epd13-managed` | Verwalteter HTTPS-Abruf, optional mit BLE-Notfalldienst und festem Bildserver | `.pio/build/epd13-managed/firmware.bin` |
| `epd13-quarter-trial` | Manuell ausgelöster Werkstattversuch zum segmentweisen Akku-Refresh | `.pio/build/epd13-quarter-trial/firmware.bin` |

Alle drei Umgebungen verwenden die Platinenkennung `esp32-c6-devkitm-1`, Arduino, die Compileroption `-DEPD_TYPE_13INCH` und dieselbe Partitionstabelle. `pio run` erstellt ohne weitere Optionen `epd13-managed`. Für die ältere Offline-Variante ausdrücklich `pio run -e epd13` wählen. Für das kleinere Panel gibt es außerdem `epd7-managed`. [PlatformIO-Konfiguration](platformio.ini) · [Partitionsaufteilung](part.csv)

## Wiederanlauf nach einem USB-Stromausfall

Beim batteriegepufferten 13,3-Zoll-Panel prüft der Low-Power-Kern im normalen Tiefschlaf alle zehn Sekunden den USB-Status des FUSB303. Hat er den Ausfall erfasst, weckt die nächste gültige USB-Versorgung den Hauptprozessor. Das eingerichtete Panel beginnt unmittelbar mit seinem normalen Bildablauf einschließlich der konfigurierten Serverabrufe. Die Verbindung zum WLAN und die Antwort des Servers benötigen zusätzliche Zeit. Ein Ausfall, der vollständig zwischen zwei Abfragen liegt, kann unbemerkt bleiben.

Für den Gerätetest das konfigurierte Panel mit eingesetzten Batterien in den Tiefschlaf gehen lassen, USB für mindestens 30 Sekunden trennen und ohne Tastendruck wieder anschließen. Im seriellen Protokoll den Eintrag `[WAKE] USB power restored` prüfen und den ersten erfolgreichen Abruf im Serverprotokoll mit dem Zeitpunkt des Anschließens vergleichen. Ein Gegenversuch beginnt mit dem Panel im Batteriebetrieb und sichtbarem USB-Hinweis. Dauerhaft angeschlossenes USB darf keine zusätzlichen Abrufe im Zehnsekundentakt auslösen.

## Arbeitsverzeichnis und Voraussetzungen

Wer das Projekt zum ersten Mal herunterlädt, muss das Git-Submodul mit der Firmware einbeziehen. Ist bereits eine vollständige Arbeitskopie vorhanden, genügt der Wechsel nach `paperlesspaper-firmware-offline`.

```sh
git clone --recurse-submodules https://github.com/nugatritter/eYellowBoard.git
cd eYellowBoard/paperlesspaper-firmware-offline
```

PlatformIO speichert die erzeugten Dateien vorübergehend unter `.pio/build/`. Ändert sich die Konfiguration oder die PlatformIO-Version, kann PlatformIO auch die Dateien anderer Umgebungen entfernen. Bereits freigegebene Firmwaredateien deshalb vor dem nächsten Übersetzen mit ihrer Prüfsumme außerhalb von `.pio` aufbewahren.

Alle folgenden Befehlsblöcke beginnen im Firmwareverzeichnis. Git muss über den Suchpfad `PATH` erreichbar sein. Beim ersten Lauf lädt PlatformIO die ESP32-Plattform, die Übersetzungswerkzeuge und die C++-Bibliotheken aus dem Internet. Für die Plattform ist Version `55.03.37` vorgegeben. Bei den Git-Bibliotheken GxEPD2 und SerialFlash ist kein bestimmter Änderungsstand festgelegt. Für den Standardbuild zeigt `pio pkg list -e epd13-managed` die tatsächlich verwendeten Versionen an. [PlatformIO-Konfiguration](platformio.ini)

Für den Firmware-Build benötigt die festgelegte PlatformIO-Plattform Python 3.10 bis 3.14 mit `venv`. Beim ersten 13,3-Zoll-Build lädt PlatformIO zusätzlich ESP-IDF und die Werkzeuge zum Übersetzen des Low-Power-Programms. Die Startskripte richten die virtuelle Python-Umgebung unter `desktop/.venv` ein. Zum Installieren der Pakete sowie zum Erstellen und Prüfen der Firmware denselben Python-Interpreter verwenden. Zu den benötigten Paketen gehören PlatformIO Core (`>=6.1.19,<7`), esptool, pyserial, PySide6-Essentials sowie `littlefs-python` und `fatfs-ng` für die ESP32-Plattform. [Python-Abhängigkeiten](desktop/requirements.txt) · [Panel Studio](desktop/README.md)

## Firmware unter Linux und macOS erstellen und übertragen

### Umgebung einrichten und die Firmware für `epd13-managed` erstellen

Unter Debian und Ubuntu installiert `sudo apt install git python3 python3-venv build-essential` die Voraussetzungen einschließlich eines C++17-Compilers für die optionalen Prüfungen auf dem Entwicklungsrechner. Unter Fedora lautet der Befehl `sudo dnf install git python3 gcc-c++`, unter Arch Linux heißen die Pakete `git python base-devel`. Unter macOS liefern die Xcode Command Line Tools (`xcode-select --install`) Git und den Compiler. Vor dem ersten Start mit `python3 --version` die verwendete Python-Version prüfen.

```bash
bash desktop/start.sh --install-only
(cd desktop && .venv/bin/python -m panel_studio.firmware_cli build)
```

Der Befehl `build` prüft die Projektkonfiguration, erstellt die Firmware für `epd13-managed` und prüft alle vier Dateien für die USB-Übertragung. Der Rückgabewert 0 bestätigt den Erfolg. Die geprüfte Anwendungsdatei liegt unter `.pio/build/epd13-managed/firmware.bin`. Bereits vorhandene Dateien lassen sich erneut prüfen.

```bash
(cd desktop && .venv/bin/python -m panel_studio.firmware_cli verify)
```

Die grafische Oberfläche lässt sich mit `bash desktop/start.sh` öffnen. Die Befehle zum Erstellen und Prüfen der Firmware funktionieren auch ohne grafische Sitzung und ohne angeschlossenes Panel.

### Seriellen Anschluss ermitteln und die Firmware übertragen

Vor dem ersten Firmwarewechsel die [Zertifikate sichern](#speicherbereiche-und-zertifikate). Die Firmware nur bei ausdrücklichem Auftrag und auf das eindeutig identifizierte Gerät übertragen. Alle Programme schließen, die den seriellen Anschluss geöffnet halten.

```bash
desktop/.venv/bin/python -m serial.tools.list_ports -v
```

Die CP2102N-Brücke hat die USB-Kennung `10C4:EA60`. Unter Linux erscheint sie häufig als `/dev/ttyUSB0`, unter macOS als `/dev/cu.usbserial-…`. Im folgenden Befehl den tatsächlich angezeigten Anschluss einsetzen. Der Befehl überträgt die vorhandene geprüfte Firmware sofort, ohne sie neu zu erstellen oder eine weitere Bestätigung anzufordern.

```bash
(cd desktop && .venv/bin/python -m panel_studio.firmware_cli flash --port /dev/ttyUSB0)
```

Das Kommandozeilenprogramm verwendet standardmäßig 921600 Baud und wartet bis zu 120 Sekunden, bis das Startprogramm im ROM (Bootloader) antwortet. Mit `--baud` und `--bootloader-timeout` lassen sich beide Werte ändern. Um die Startmeldungen zu lesen, nach der Übertragung die serielle Konsole öffnen und kurz die große Rücksetztaste drücken. Strg+C beendet die Konsole.

```bash
desktop/.venv/bin/python -m platformio device monitor -p /dev/ttyUSB0 -b 115200
```

## Firmware unter Windows erstellen und übertragen

### Panel Studio und das Python-Kommandozeilenprogramm

Für die grafische Oberfläche `desktop\start.cmd` öffnen. Für die Arbeit auf der Kommandozeile in PowerShell die Python-Umgebung einrichten und die benötigten Pakete auch bei einer vorhandenen Installation aktualisieren.

```powershell
.\desktop\start.ps1 -InstallOnly
.\desktop\.venv\Scripts\python.exe -m pip install -r desktop\requirements.txt
Push-Location desktop
.\.venv\Scripts\python.exe -m panel_studio.firmware_cli build
Pop-Location
```

Zur Prüfung vorhandener Dateien im Python-Aufruf `verify` anstelle von `build` verwenden. Für eine beauftragte Übertragung an derselben Stelle `flash --port COM10` einsetzen und `COM10` durch den ermittelten Anschluss ersetzen. In der grafischen Oberfläche gilt die Bestätigung für die Datei mit der angezeigten SHA-256-Prüfsumme. Vor der Übertragung gibt Panel Studio seine serielle Konsole frei. [Anleitung zu Panel Studio](desktop/README.md)

### Eigenständiges PowerShell-Skript

`build.ps1` benötigt Windows PowerShell ab Version 5.1 oder PowerShell 7 sowie das installierte PlatformIO-Kommandozeilenprogramm. Das Skript sucht dieses Programm unter anderem im `PATH` und in der persönlichen PlatformIO-Umgebung. Ohne Argumente erstellt und prüft es die Anwendungsdatei. Vor einer Übertragung prüft es zusätzlich den Anschluss und die Begleitdateien. [Skript und Parameterhilfe](build.ps1)

```powershell
.\build.ps1
```

| Aufgabe | Befehl im Firmwareverzeichnis |
| --- | --- |
| Vorhandene Anwendungsdatei prüfen | `.\build.ps1 -VerifyOnly` |
| Bisherige Ausgabedateien für `epd13-managed` bereinigen und Firmware neu erstellen | `.\build.ps1 -Clean` |
| Dateien und Anschluss prüfen, Übertragung simulieren | `.\build.ps1 -VerifyOnly -Upload -WhatIf -Port COM10` |
| Dieselben Dateien auf das ausgewählte Gerät schreiben | `.\build.ps1 -VerifyOnly -Upload -Port COM10` |
| Firmware erstellen, übertragen und die serielle Konsole öffnen | `.\build.ps1 -Upload -Monitor -Port COM10` |

Das Skript verwendet standardmäßig `COM10`. Den tatsächlichen Anschluss im Geräte-Manager unter „Anschlüsse (COM & LPT)“ ermitteln. Die Übertragungsrate beträgt standardmäßig **2000000 Baud**, die Wartezeit auf das Startprogramm **60 Sekunden**. Mit `-UploadBaud 921600` und `-BootloaderTimeout 120` lassen sich beide Werte ändern. Bei `-WhatIf` simuliert das Skript den Schreibvorgang, ohne den Anschluss zu öffnen. Ohne `-VerifyOnly` erstellt es auch bei der Simulation die Firmware. Weitere Optionen zeigt `Get-Help .\build.ps1 -Detailed`.

## Firmware für den verwalteten HTTPS-Abruf

Alle Build-Werkzeuge lesen dieselben Profilpfade. Für wiederholte Builds und für Panel Studio lassen sie sich in der lokalen, von Git ignorierten Datei `.env` im Firmwareverzeichnis hinterlegen. Relative Pfade beginnen im Firmwareverzeichnis. Gleichnamige Umgebungsvariablen haben Vorrang. Die folgenden Beispielpfade durch die vorhandenen öffentlichen Header ersetzen.

```dotenv
PANEL_TRUST_CONFIG=/pfad/zum/vertrauensprofil.h
PANEL_EMERGENCY_CONFIG=/pfad/zum/freigabeschluessel.h
PANEL_FIXED_IMAGE_CONFIG=profiles/eyellowboard_image.h
```

Für die aktuelle Pilotwerkstatt am Pi sind alle drei Pfade in der lokalen `.env` gesetzt. Das Profil `profiles/eyellowboard_management.h` verbindet den Zertifikatsnamen `eYellowboard.local:8443` mit der WLAN-Adresse `192.168.50.1`. Zum Nachbauen im Firmwareverzeichnis:

```bash
PANEL_TRUST_CONFIG=profiles/eyellowboard_management.h \
PANEL_EMERGENCY_CONFIG=profiles/eyellowboard_pilot_issuer.h \
PANEL_FIXED_IMAGE_CONFIG=profiles/eyellowboard_image.h \
desktop/.venv/bin/python -m platformio run -e epd13-managed
```

Die letzten beiden Zeilen sind je nach Einsatz optional. Fehlt das erforderliche Vertrauensprofil, meldet der Build den Konfigurationsfehler. [Skript zum Einlesen der Konfiguration](set_env.py)

| Umgebungsvariable | Inhalt und Verwendung |
| --- | --- |
| `PANEL_TRUST_CONFIG` | Für beide verwalteten Umgebungen erforderlich. Die Datei legt den DNS-Namen `panelHost`, die HTTPS-Portnummer `panelPort` und das öffentliche PEM-Zertifikat der Stammzertifizierungsstelle in `panelRoot` fest. |
| `PANEL_EMERGENCY_CONFIG` | Aktiviert bei Bedarf den BLE-Notfalldienst. Die Datei enthält den öffentlichen P-256-Schlüssel der Freigabestelle im DER-kodierten Format `SubjectPublicKeyInfo` als `static constexpr unsigned char emergencyIssuerPublic[]`. |
| `PANEL_FIXED_IMAGE_CONFIG` | Optional für Einzeltests mit dem gemeinsamen BMP. Ein eingerichtetes epd13 verwendet auch bei gesetztem Profil seinen persönlichen Bildpfad. Die QR-Rückkehr zum eingerichteten Pfad funktioniert auch ohne dieses Zusatzprofil. Das mitgelieferte Profil enthält die Bild-URL, das öffentliche Serverzertifikat und dessen SHA-256-Fingerabdruck. [Hallenprofil](profiles/eyellowboard_image.h) |

Die Datei mit dem Vertrauensprofil hat folgenden Aufbau. DNS-Namen, Portnummer und vollständiges PEM-Zertifikat der eingesetzten Stammzertifizierungsstelle eintragen.

```cpp
static constexpr char panelHost[] = "panel.example.org";
static constexpr uint16_t panelPort = 443;
static constexpr char panelRoot[] = R"PEM(-----BEGIN CERTIFICATE-----
...
-----END CERTIFICATE-----
)PEM";
```

Für das **Hallenpanel unter Linux und macOS** in den ersten beiden Zeilen die tatsächlichen Pfade zum Vertrauensprofil und zur Datei mit dem öffentlichen Freigabeschlüssel einsetzen. Die Variablen bleiben für eine spätere Übertragung im selben Terminal gesetzt.

```bash
export PANEL_TRUST_CONFIG="/pfad/zum/vertrauensprofil.h"
export PANEL_EMERGENCY_CONFIG="/pfad/zum/freigabeschluessel.h"
export PANEL_FIXED_IMAGE_CONFIG="$PWD/profiles/eyellowboard_image.h"
desktop/.venv/bin/python -m platformio run -e epd13-managed
```

Für eine Firmware mit reinem Verwaltungsabruf nur `PANEL_TRUST_CONFIG` in Umgebung und `.env` konfigurieren. Unter Windows die benötigten Variablen in PowerShell setzen, beispielsweise mit `$env:PANEL_TRUST_CONFIG = 'C:\Pfad\vertrauensprofil.h'`. Die Pfade zu den optionalen Dateien bei Bedarf genauso angeben. Anschließend die Firmware im selben Fenster erstellen.

```powershell
.\desktop\.venv\Scripts\python.exe -m platformio run -e epd13-managed
```

Für Bild- und Einstellungsabrufe über den Verwaltungsdienst müssen Rechnername und Portnummer mit der vorgegebenen HTTPS-Adresse übereinstimmen. Das Pi-Profil prüft bei jedem Verbindungsaufbau zusätzlich den SHA-256-Fingerabdruck des Serverzertifikats und benötigt für diese Abrufe keine Panelzeit. Profile mit einer allgemeinen Stamm-CA verwenden die Werkstattzeit für die Prüfung der Zertifikatslaufzeiten. Für den festen Bildabruf im Panel-WLAN verwendet das Panel die Adresse `https://192.168.50.1:8443/` und das Zertifikat aus dem Hallenprofil. Bei einem Zertifikatswechsel das Profil aktualisieren und die Firmware neu erstellen. Für die lokale Rückkehr zum Bildserver wird ein neu am Bildschirm angezeigter Code benötigt. [HTTPS-Verbindung der Firmware](src/panel_https.h) · [Werkstatt in Panel Studio](desktop/README.md#werkstatt)

PlatformIO erzeugt die Datei `.pio/build/epd13-managed/firmware.bin`. Die zusätzlichen Prüfungen von Panel Studio entfallen beim direkten Aufruf. Für eine beauftragte USB-Übertragung das Gerät zuerst in den ROM-Bootloader versetzen. Unter Linux im selben Terminal erneut `epd13-managed` angeben, damit auch die Profilpfade weiterhin gesetzt sind. Im Beispiel den tatsächlichen Anschluss einsetzen.

```bash
desktop/.venv/bin/python -m platformio run -e epd13-managed -t upload --upload-port /dev/ttyUSB0
```

Beim Aufruf von `upload` übersetzt PlatformIO geänderte Bestandteile bei Bedarf erneut und verwendet die eingestellte Übertragungsrate `upload_speed = 921600`. Deshalb werden die Profilpfade auch dann benötigt, wenn bereits eine `firmware.bin` vorliegt.

## Vier-Fenster-Versuch in der Werkstatt

Die reguläre Firmware für `epd13` und `epd13-managed` kann ein geändertes und geprüftes HTTP-Bild im Batteriebetrieb automatisch segmentweise aktualisieren. Der erste Ansteuerzyklus erfasst auf jedem Controller ein Fenster von 16 × 2 Pixeln. Danach folgen vier bündig aneinanderstoßende Bildviertel von je 600 × 800 Rasterpixeln. Dafür müssen unter anderem ein Referenzbild und ein zweiter Speicherplatz für das Bild vorhanden sein. [Fenstergeometrie und Wiederaufnahme](IMAGE_UPDATE_BASELINE.md#battery-window-correction)

Für den manuell ausgelösten Vergleich die Firmware in der Versuchsumgebung erstellen.

```bash
desktop/.venv/bin/python -m platformio run -e epd13-quarter-trial
```

Für den Versuch müssen beide Bildspeicher des Panels Bilder im Raster der Variante `epd13` (1200 × 1600 Pixel) enthalten. Bei sichtbarem Referenzbild und angeschlossenem USB-Kabel `TRIAL QUARTERS` senden, die Bestätigung abwarten und das Kabel innerhalb von 90 Sekunden abziehen. Das fertige Schild vor dem Wiederanschließen fotografieren. Den Weißton des ersten Viertels und Haarlinien an den beiden Segmentgrenzen prüfen. Anschließend mit `DIAG` unter `quarterTrial` die Dauer und die niedrigste gemessene Spannung der vier großen Fenster auslesen. Das Renderjournal erfasst auch den Vorlauf in der Gesamtdauer. Mit `RUN` bei angeschlossener USB-Versorgung das Referenzbild wiederherstellen. [Serielle Konsole](USB_CONSOLE.md) · [Versuch und Messergebnisse](IMAGE_UPDATE_BASELINE.md)

## Speicherbereiche und Zertifikate

**Vor einem Wechsel von der Cloud-Firmware die gerätespezifischen Zertifikate sichern.** Dazu in der Weboberfläche USB wählen und unter **Firmware → Weitere Optionen → Zertifikate sichern (SPIFFS)** die Sicherungskopie speichern. Die Zertifikate liegen in `spiffs` ab Adresse `0x3B0000` in einem Bereich von `0x40000` Byte. Wer den gesamten Flashspeicher löscht oder ein Dateisystemabbild in diesen Bereich schreibt, gefährdet die Zertifikate. [Geräteanleitung](README.md#certificates) · [Zertifikatsicherung beim Originalprojekt](https://github.com/paperlesspaper/paperlesspaper-firmware-offline#certificates)

Panel Studio und `build.ps1 -Upload` schreiben mit esptool in vier Speicherbereiche. Für jeden Bereich prüfen sie, ob esptool die Prüfsumme der übertragenen Daten bestätigt.

| Startadresse | Datei | Zweck |
| --- | --- | --- |
| `0x0000` | `bootloader.bin` | Startprogramm des ESP32-C6 |
| `0x8000` | `partitions.bin` | Partitionstabelle |
| `0xE000` | `boot_app0.bin` aus der Arduino-Umgebung | Legt `app0` als Startpartition fest |
| `0x10000` | `firmware.bin` | Anwendung in `app0`, maximal `0x1D0000` Byte |

**Startprogramm aufrufen.** Panel Studio und das PowerShell-Skript senden bei Bedarf den seriellen Befehl `B`, damit das Gerät in den ROM-Bootloader wechselt. Schläft das Panel, nach dem Hinweis einmal die große Rücksetztaste drücken. Für den manuellen Wechsel die kleine Starttaste unter der Holzabdeckung gedrückt halten, die große Rücksetztaste kurz drücken und dann die kleine Taste loslassen. Auf der Python-Kommandozeile anschließend `--manual-bootloader`, im PowerShell-Skript `-NoAutoBootloader` verwenden. Startet die Firmware nach der Übertragung nicht, die große Rücksetztaste kurz drücken. [Tasten am Gerät](README.md#buttons)

**Eigene Firmware über die Weboberfläche übertragen.** Unter **Firmware** den Übertragungsweg USB oder Bluetooth wählen. Für Bluetooth das Panel in den Einrichtungsmodus versetzen und verbinden. Unter **Weitere Optionen → Eigene Firmware → Datei wählen** die `firmware.bin` aus dem Ausgabeverzeichnis der gewünschten Umgebung auswählen. Die Weboberfläche überträgt diese Anwendungsdatei. Für die vollständige USB-Übertragung mit Panel Studio oder dem PowerShell-Skript werden alle vier Dateien aus der Tabelle verwendet. [Weboberfläche](README.md#web-ui)

## Prüfungen, Protokolle und Fehlerbehebung

Bei Panel Studio bestätigt der Rückgabewert 0, dass der gewählte Vorgang erfolgreich war. Der Befehl `verify` prüft unter anderem die Kopfdaten der ESP32-C6-Firmware, die Prüfsummen, die Partitionsaufteilung und die Speichergrenzen. Die SHA-256-Prüfsumme im Protokoll kennzeichnet die genaue Datei. Das PowerShell-Skript prüft die erzeugte Anwendungsdatei und protokolliert zusätzlich die verwendeten Paketversionen. Dateigröße, freier Partitionsplatz und Prüfsumme stehen im Protokoll des jeweiligen Laufs.

| Meldung oder Rückgabewert | Nächster Schritt |
| --- | --- |
| 2 – Voraussetzungen oder Konfiguration prüfen | Die erste Fehlermeldung lesen. Fehlt `littlefs` oder ist `fatfs` inkompatibel, die [benötigten Pakete](desktop/requirements.txt) mit dem Python-Interpreter aus `desktop/.venv` installieren. |
| Beim Erstellen der verwalteten Firmware fehlt eine Deklarationsdatei | Die gesetzten Profilpfade im aufrufenden Terminal prüfen. |
| 3 – Firmware konnte nicht erstellt werden | Die erste PlatformIO-Fehlermeldung im Protokoll lesen. Die Meldung `Warning: .env file not found.` weist auf die fehlende optionale Datei `.env` hin. Bei `Review refresh commands in updated …` die geänderten Befehle zur Bildschirmaktualisierung im GxEPD2-Treiber mit den bereits geprüften Befehlen vergleichen. [Treiberprüfung](tools/guard_display_driver.py) |
| 4 – Prüfung der Firmwaredateien fehlgeschlagen | Gewählte Umgebung und Ausgabepfad prüfen, anschließend die Firmware neu erstellen. Bei `epd13-managed` prüft `firmware_cli verify` auch das Startprogramm, die Partitionstabelle und die Daten zur Auswahl der Startpartition. |
| 5 – Anschluss fehlt oder ist belegt | USB-Datenkabel und Anschlussbelegung prüfen. Erkennt Windows den CP2102N im Geräte-Manager nicht, den CP210x-Treiber installieren. Unter Linux die Gruppe der Gerätedatei prüfen (häufig `dialout`, unter Arch `uucp`). Nach einer Gruppenänderung neu anmelden. |
| 6 – Übertragung fehlgeschlagen | Übertragungsprotokoll, Kabel und Baudrate prüfen. Vor einem neuen Versuch kontrollieren, ob das richtige Gerät angeschlossen und der ROM-Bootloader aktiv ist. |
| 7 – Startprogramm antwortet nicht | Den manuellen Wechsel mit der kleinen Starttaste und der großen Rücksetztaste wie oben beschrieben durchführen. Anschließend die Übertragung erneut starten. |

Die Rückgabewerte 2 bis 7 gelten für das Python-Kommandozeilenprogramm und das PowerShell-Skript. PlatformIO verwendet bei direkten Aufrufen eigene Rückgabewerte. Das Python-Programm schreibt sein Protokoll nach `.pio/logs/panel-studio-*.log` und meldet einen Abbruch durch den Benutzer mit 130. Das PowerShell-Skript schreibt nach `.pio/logs/build-epd13-managed-*.log`, behält standardmäßig 20 Protokolldateien (`-KeepLogs`) und meldet unerwartete Skriptfehler mit dem Wert 1.

Nach dem Erstellen der Standardfirmware für `epd13-managed` lassen sich mit einem C++17-Compiler drei Prüfungen auf dem Entwicklungsrechner ausführen. Sie prüfen die seriellen Befehle, die Darstellung in Teilfenstern und die Reaktion auf Änderungen der Stromversorgung.

```bash
desktop/.venv/bin/python tests/run_serial_console_host.py
desktop/.venv/bin/python tests/run_partial_overlay_host.py
desktop/.venv/bin/python tests/run_refresh_power_host.py
```

Die automatische Projektprüfung erstellt unter Windows, Ubuntu und macOS auf Intel-Rechnern die Firmware für `epd13-managed` mit einem isolierten CI-Vertrauensprofil und dem Kommandozeilenprogramm von Panel Studio und für `epd7` direkt mit PlatformIO. Sie prüft außerdem auf dem Entwicklungsrechner die seriellen Befehle und die Darstellung der Texteinblendungen. USB-Übertragungen und das sichtbare Ergebnis lassen sich am Gerät prüfen. [Ablauf der automatischen Prüfungen](.github/workflows/ci.yml)
