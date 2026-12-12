#!/bin/bash
# Baut librade_speech.so (FARGAN-Wrapper + statisches libopus.a, Opus-Symbole versteckt)
# Aufruf:  RADE=/pfad/zu/rade_c bash build_rade_speech.sh   (Standard: ~/rade_c)
# SPDX-License-Identifier: GPL-3.0-or-later
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
RADE="${RADE:-$HOME/rade_c}"
OPUS="$RADE/build/build_opus-prefix/src/build_opus"
OUT="$RADE/build"

for f in "$OPUS/.libs/libopus.a" "$OPUS/dnn/fargan.h" "$RADE/src/rade_api.h" "$HERE/rade_speech.c"; do
  [ -e "$f" ] || { echo "FEHLT: $f"; exit 1; }
done

# Compiler-Defines/Includes aus dem CMake-Build von rade_c uebernehmen (passende Struct-Layouts!)
FM=$(find "$RADE/build/src" -path '*rade_rx_wav.dir/flags.make' | head -1)
DEFS=""; INCS=""
if [ -n "$FM" ]; then
  DEFS=$(sed -n 's/^C_DEFINES = //p' "$FM")
  INCS=$(sed -n 's/^C_INCLUDES = //p' "$FM")
  echo "Flags aus: $FM"
else
  echo "flags.make nicht gefunden, nehme Standard-Includes"
  INCS="-I$RADE/src -I$OPUS/dnn -I$OPUS/include -I$OPUS/celt -I$OPUS"
  DEFS="-DHAVE_CONFIG_H"
fi

echo "== kompiliere rade_speech.c"
gcc -O2 -fPIC -fvisibility=hidden $DEFS $INCS -c "$HERE/rade_speech.c" -o "$OUT/rade_speech.o"

echo "== linke librade_speech.so"
gcc -shared -o "$OUT/librade_speech.so" "$OUT/rade_speech.o" \
    -Wl,--exclude-libs,ALL "$OPUS/.libs/libopus.a" -lm

echo "== Test"
gcc -O2 -o "$OUT/test_rs" "$HERE/test_rs.c" -ldl
"$OUT/test_rs" "$OUT/librade_speech.so"
