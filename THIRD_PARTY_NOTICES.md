# Hinweise zu Fremdcode

## LimeSuite (Apache License 2.0)

Quelle: https://github.com/myriadrf/LimeSuite, Dateien `src/limeRFE/limeRFE_cmd.cpp`
und `src/limeRFE/limeRFE_constants.h`. Lizenz: Apache License, Version 2.0, Datei
`COPYING` im genannten Repository (https://www.apache.org/licenses/LICENSE-2.0).

Verwendet in `src/limerfe.c` und `src/limerfe.h`: Befehlscodes (0x00, 0xd1, 0xd2,
0xe1, 0xe2, 0xb1, 0xb2), Puffergrößen (16 und 2 Byte) und Rahmenaufbau des
seriellen Protokolls des LimeRFE. Der Code selbst ist eine eigene
Neuimplementierung. Änderungen gegenüber dem Original: komplett neu in C
geschrieben, nur POSIX-termios, keine LimeSuite-Abhängigkeit.

## RADE / FreeDV

Siehe `LIZENZ_DG5YHZ.md`, Abschnitt 2 (BSD-2-Clause, Mooneer Salem, David Rowe,
Peter B Marks).
