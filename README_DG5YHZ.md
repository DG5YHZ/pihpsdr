# piHPSDR mit RADE (FreeDV), FreeDV Reporter und LimeRFE - Fork von DG5YHZ

Fork von [dl1ycf/pihpsdr](https://github.com/dl1ycf/pihpsdr), Basis: Commit `7060cabd`.
Alles Weitere zu piHPSDR steht im ursprünglichen `README.md`.

**Status: experimentell.** Entwickelt und getestet auf einem Raspberry Pi 5. Ein
Bau auf einem frischen System und der Betrieb auf dem Pi 4 sind noch nicht
bestätigt. Senden nur mit gültiger Amateurfunkzulassung.

## Was ist neu

- RADE (FreeDV V1 und V2) empfangen und senden, mit Rufzeichen
- FreeDV Reporter (qso.freedv.org) mit Filtern und QSY-Anfragen
- LimeRFE-Ansteuerung (seriell, experimentell, nur mit SOAPYSDR=ON)
- Kanalliste (CHIRP-CSV) und Auto-Ablage für FM-Relais (`beispiele/`)

## Bauen (Raspberry Pi OS 64 Bit)

```
git clone <URL dieses Repositories>
cd pihpsdr
bash tools/build_rade.sh --desktop
~/pihpsdr/start_dg5yhz.sh        # bzw. <Repo>/start_dg5yhz.sh
```

Das Skript installiert Pakete, holt und baut rade_c (fester Stand), baut
`librade_speech.so` und piHPSDR. Option `--jobs 2` bei wenig RAM,
`--no-deps` ohne apt. Build-Optionen: `make.config.pihpsdr`
(`SOAPYSDR=ON LIMERFE=ON GPIO=OFF RADE=ON`).

Die RADE-Bibliotheken werden zur Laufzeit geladen; Suchpfad: `$RADE_DIR`,
sonst `~/rade_c/build`.

## Reporter

Der Reporter sendet Rufzeichen, Locator, Frequenz, Sendezustand und Meldetext
öffentlich an qso.freedv.org. Er ist standardmäßig aus; Rufzeichen und Locator
trägt jeder selbst ein.

## Lizenz

GPL-3.0-or-later für unseren Anteil, Details und Herkunft fremder Teile in
`LIZENZ_DG5YHZ.md`. Der Commit-Autor ist ein Platzhalter und vor dem
Veröffentlichen zu ersetzen.
