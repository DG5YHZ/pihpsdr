<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (C) 2026 DG5YHZ (see LIZENZ_DG5YHZ.md) -->
# piHPSDR-RADE-Fork DG5YHZ - Bauanleitung

Dieser Fork ist der piHPSDR von DL1YCF (Basis: Commit `7060cabd`) mit diesen Ergänzungen:

- RADE (FreeDV V1 und V2) empfangen und senden, inklusive Rufzeichen
- FreeDV Reporter (qso.freedv.org) mit Filtern und QSY-Anfragen
- LimeRFE-Ansteuerung (experimentell)
- Kanalliste (CHIRP-CSV) und Auto-Ablage für FM-Relais

Die Beschreibung steht in `README_DG5YHZ.md`, die Lizenzen in `LIZENZ_DG5YHZ.md`
und `THIRD_PARTY_NOTICES.md`.

## 1. Voraussetzungen

- Raspberry Pi 5 mit Raspberry Pi OS 64 Bit (darauf entwickelt und benutzt).
  Andere Pi-Modelle oder Linux-Systeme: nicht erprobt.
- Internetverbindung beim Bauen (GitHub und media.xiph.org)
- einige GB freier Platz
- ein Benutzer mit sudo-Rechten

Teststand: Das Bauen wurde mit dem gleichen Quellstand auf Ubuntu 24.04
(x86_64) durchlaufen, ohne Funkgerät und ohne die Oberfläche zu bedienen. Dabei
kam Opus aus einer lokalen Kopie statt vom Download. Auf einem frisch
aufgesetzten Raspberry Pi wurde der Bau noch nicht bestätigt, ebenso nicht der
Betrieb auf einem Pi 4 oder mit einem Funkgerät in diesem Stand. Rückmeldungen
sind willkommen.

## 2. Bauen

Als normaler Benutzer (**nicht** mit sudo):

```
git clone -b dg5yhz-rade https://github.com/DG5YHZ/pihpsdr.git
cd pihpsdr
bash tools/build_rade.sh --desktop
```

Das Skript `tools/build_rade.sh`

1. installiert die benötigten Pakete (apt),
2. holt rade_c in einem festen Stand nach `~/rade_c` und baut es (Opus wird dabei
   von rade_c geladen),
3. baut `librade_speech.so` (`rade_speech/`),
4. baut piHPSDR in diesem Verzeichnis,
5. schreibt `start_dg5yhz.sh` und auf Wunsch ein Startsymbol.

| Option | Wirkung |
|---|---|
| `--no-deps` | keine Pakete installieren |
| `--desktop` | Startsymbol anlegen |
| `--jobs 2` | weniger parallele Compiler (bei wenig RAM) |

Das Repository-Verzeichnis darf kein Leerzeichen im Pfad haben. Nach einem Abbruch
das Skript einfach noch einmal starten.

Ist der Opus-Download gesperrt, kann eine eigene Kopie der Opus-Quellen (Stand wie
in `rade_c/cmake/BuildOpus.cmake`) angegeben werden:
`OPUS_URL=file:///pfad/opus.zip bash tools/build_rade.sh`

Ein anderer Ort für rade_c: `RADE_DIR_BASE=/pfad/rade_c bash tools/build_rade.sh`

## 3. Starten

```
./start_dg5yhz.sh
```

(im Repository-Verzeichnis) oder über das Startsymbol. Die Ausgaben stehen in der
Datei `log`.

Ein neuer Quellbaum beginnt mit Standardeinstellungen. Wer seine alten
Einstellungen behalten will, kopiert bei beendetem Programm die `*.props`-Dateien
aus dem alten piHPSDR-Verzeichnis hierher.

## 4. Einrichten

**RADE:** Betriebsart DIGU oder DIGL wählen, dann im Menü RADE einschalten.

**FreeDV Reporter:** RADE-Menü, Knopf "FreeDV Reporter". Eigenes Rufzeichen und
Locator eintragen und einschalten. Dabei werden Rufzeichen, Locator, Frequenz,
Sendezustand und Meldetext öffentlich auf qso.freedv.org angezeigt. Der Reporter
ist standardmäßig aus.

**Rufzeichen:** Jeder trägt sein eigenes ein. Es ist keines voreingestellt.
Senden nur mit gültiger Amateurfunkzulassung.

**Kanalliste:** `beispiele/kanaele.csv` und `beispiele/ablagen.csv` zeigen das
Format. Bei Bedarf in das Repository-Verzeichnis kopieren.

**LimeRFE:** serielle Schnittstelle; der Benutzer braucht Zugriff darauf
(`sudo usermod -aG dialout $USER`, danach neu anmelden).

## 5. Optionen und weitere Hardware

Die Build-Optionen stehen in `make.config.pihpsdr` (Vorgabe:
`SOAPYSDR=ON LIMERFE=ON GPIO=OFF RADE=ON`, je eine pro Zeile). Wer Drehgeber oder
Taster am GPIO hat, entfernt die Zeile `GPIO=OFF`. Nach einer Änderung:

```
make clean && make -j4
```

Das Skript installiert SoapySDR aus der Distribution. Für weitere SDRs oder ein
selbst gebautes SoapySDR gibt es `LINUX/libinstall.sh` von DL1YCF. Dieses Skript
ändert mehr am System, also vorher ansehen.

## 6. Fehlersuche

| Symptom | Abhilfe |
|---|---|
| Abbruch beim Opus-Bau | Internetverbindung prüfen, Skript neu starten |
| RADE meldet fehlende Bibliothek | über `start_dg5yhz.sh` starten, es setzt `RADE_DIR` |
| piHPSDR baut nicht | `build.log` ansehen |
| Skript bricht mit "nicht als root" ab | ohne sudo starten, es fragt selbst nach dem Passwort |

Wenn der Opus-Bau halb fertig hängen bleibt: das Verzeichnis `~/rade_c/build`
löschen und das Skript neu starten.

## 7. Bekannte Einschränkungen

- Das V2-Rufzeichen folgt einem Entwicklungsformat von FreeDV, das sich noch
  ändern kann. Thetis dekodiert es nach unserem Stand nicht.
- Der V2-Rufzeichen-Decoder braucht ein etwas besseres Signal als FreeDV.
- LimeRFE: experimentell, die Befehle stammen aus LimeSuite (Apache-2.0), siehe
  `LIZENZ_DG5YHZ.md`.

## 8. Lizenz

GPL-3.0-or-later für unseren Anteil. Fremde Teile und ihre Herkunft: siehe
`LIZENZ_DG5YHZ.md` und `THIRD_PARTY_NOTICES.md`.
