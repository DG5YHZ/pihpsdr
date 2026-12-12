# Lizenz des Anteils DG5YHZ am piHPSDR-RADE-Fork

Stand: 11.12.2026

## 1. Unser Anteil

Copyright (C) 2026 DG5YHZ
SPDX-License-Identifier: GPL-3.0-or-later

Die unten aufgeführten Dateien und Änderungen sind freie Software. Du darfst sie
unter den Bedingungen der GNU General Public License, wie von der Free Software
Foundation veröffentlicht, weitergeben und/oder verändern, entweder gemäß
Version 3 der Lizenz oder (nach deiner Wahl) jeder späteren Version.

Die Weitergabe erfolgt in der Hoffnung, dass die Software nützlich ist, aber
OHNE JEDE GEWÄHRLEISTUNG, auch ohne die implizite Gewährleistung der
MARKTGÄNGIGKEIT oder der EIGNUNG FÜR EINEN BESTIMMTEN ZWECK. Verbindlich ist
der englische Lizenztext: Datei `COPYING` im piHPSDR-Quellbaum bzw.
https://www.gnu.org/licenses/gpl-3.0.html

Der Betrieb eines Senders mit dieser Software geschieht auf eigene
Verantwortung und setzt die entsprechende Amateurfunkzulassung voraus.

Teile des Codes sind mit Unterstützung eines KI-Assistenten (Claude) entstanden.

### Neue Dateien

| Datei | Inhalt |
|---|---|
| `src/rade_rx.c/.h`, `src/rade_tx.c/.h` | RADE-Empfang und -Senden (FreeDV V1/V2) |
| `src/rade_menu.c/.h` | RADE-Menü |
| `src/rade_eoo.h` | eigenes Rufzeichen senden (siehe Abschnitt 2) |
| `src/rade_text_rx.h` | Rufzeichen der Gegenstation dekodieren |
| `src/fdv_reporter.c/.h`, `src/fdv_reporter_ui.c/.h` | FreeDV-Reporter-Client und Fenster |
| `src/limerfe.c/.h` | LimeRFE-Ansteuerung (siehe Abschnitt 2) |
| `src/channels.c/.h`, `src/channels_menu.c` | Kanalliste (CHIRP-CSV) und Auto-Ablage |
| `rade_speech/rade_speech.c`, `test_rs.c` | Hilfsbibliothek `librade_speech.so` |
| `tools/build_rade.sh`, `rade_speech/build_rade_speech.sh` | Build-Skripte |

### Geänderte Dateien aus piHPSDR

`Makefile`, `src/actions.c`, `src/main.c`, `src/new_menu.c/.h`,
`src/new_protocol.c`, `src/old_protocol.c`, `src/pa_menu.c`, `src/radio.c`,
`src/receiver.c/.h`, `src/soapy_protocol.c`, `src/transmitter.c/.h`,
`src/tx_menu.c`, `src/vfo.c`

Die genauen Änderungen zeigt `git diff 7060cabd` (Branch `dg5yhz-rade`). Bei diesen
Dateien gilt die Lizenz oben nur für unsere Änderungen. Der übrige Inhalt bleibt
bei den jeweiligen Autoren von piHPSDR (GPL).

Wo eine Datei keinen eigenen Lizenzkopf hat, gilt diese Datei.

## 2. Enthaltene Teile fremder Herkunft

### Rufzeichen-Format (`src/rade_eoo.h`, `src/rade_text_rx.h`)

`rade_eoo.h` ist eine C-Fassung des Encoders aus freedv-backend
(`rade_text.cpp`, `ldpc_encode.cpp`, `HRA_56_56.h`) einschließlich der
LDPC-Matrix. `rade_text_rx.h` ist ein eigener Decoder für dasselbe Format und
benutzt diese Tabellen. Für die übernommenen Teile gilt:

Copyright (c) 2021-2026 Mooneer Salem. BSD-2-Clause.

### `rade_speech/rade_speech.c`

Die Behandlung des FARGAN-Vocoders folgt `rade_rx_wav.c` aus rade_c:

Copyright (C) 2024 David Rowe; Copyright (c) 2026 Peter B Marks. BSD-2-Clause.

### BSD-2-Clause-Text (gilt für beide Abschnitte oben)

```
Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### LimeRFE-Ansteuerung (`src/limerfe.c/.h`)

Eigene Implementierung ohne LimeSuite-Bibliothek. Befehlscodes, Puffergrößen
und Rahmenaufbau des seriellen Protokolls folgen dem Quellcode von LimeSuite
(`src/limeRFE/limeRFE_cmd.cpp`, `limeRFE_constants.h`, Apache-2.0, siehe
`THIRD_PARTY_NOTICES.md`). Die beiden Dateien tragen selbst keinen Lizenzkopf; die
Lizenz steht in der Datei `COPYING` des Repositories myriadrf/LimeSuite.
Apache-2.0-Code darf in ein GPL-3-Werk übernommen werden. Die Dateien
`limerfe.c/.h` wurden im Auftrag von DG5YHZ mit KI-Unterstützung erstellt; Rechteinhaber ist DG5YHZ.

## 3. Nicht Teil dieses Pakets (wird beim Bauen geladen oder installiert)

| Komponente | Lizenz |
|---|---|
| piHPSDR (dl1ycf), Commit 7060cabd | GPL-3.0-or-later |
| WDSP (im piHPSDR-Baum) | GPL-2.0-or-later |
| libspecbleach (im piHPSDR-Baum) | LGPL-2.1 |
| rade_c, Commit 79e3374f | BSD-2-Clause |
| Opus/FARGAN (lädt rade_c beim Bauen) | BSD |
| Systembibliotheken (GTK, FFTW, SoapySDR, OpenSSL u. a.) | jeweils eigene Lizenz |

## 4. Weitergabe

Das fertige Programm ist als Ganzes ein GPL-Werk. Wer ein Binary oder ein
SD-Karten-Image weitergibt, muss den vollständigen passenden Quellcode
mitliefern oder anbieten und die Copyright-Hinweise erhalten. Ein Verweis nur
auf dieses Paket genügt dafür nicht sicher, weil die fremden Quellen erst beim
Bauen geladen werden.
