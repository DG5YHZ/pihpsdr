#!/bin/bash
# Baut diesen piHPSDR-Fork samt RADE-Bibliotheken (rade_c) in-place.
# SPDX-License-Identifier: GPL-3.0-or-later
# Aufruf aus dem Repository-Wurzelverzeichnis:  bash tools/build_rade.sh [--no-deps] [--desktop] [--jobs N]
set -euo pipefail
RADE_URL="https://github.com/freedv/rade_c.git"
RADE_COMMIT="79e3374f1cebd8bbccf037243c7f6d83b1ebac14"
SRC="$(cd "$(dirname "$0")/.." && pwd)"
RADE="${RADE_DIR_BASE:-$HOME/rade_c}"
DEPS=1; DESKTOP=0; JOBS="$(nproc)"
die() { printf '\nFEHLER: %s\n' "$*" >&2; exit 1; }
while [ $# -gt 0 ]; do case "$1" in
  --no-deps) DEPS=0; shift;; --desktop) DESKTOP=1; shift;;
  --jobs) JOBS="$2"; shift 2;; *) die "unbekannte Option $1";; esac; done
[ "$(id -u)" -ne 0 ] || die "nicht als root/sudo starten"
case "$SRC$RADE" in *" "*) die "Pfade ohne Leerzeichen noetig";; esac
if [ "$DEPS" = 1 ]; then
  sudo apt-get update
  PKGS="build-essential git cmake autoconf automake libtool pkg-config wget unzip patch
   libfftw3-dev libgtk-3-dev libasound2-dev libssl-dev libcurl4-openssl-dev libusb-1.0-0-dev
   libpulse-dev libpipewire-0.3-dev libopus-dev libminiupnpc-dev libsqlite3-dev libwebsockets-dev
   zlib1g-dev libi2c-dev libgpiod-dev libzstd-dev fonts-open-sans fonts-freefont-otf fonts-roboto"
  [ -d /usr/local/include/SoapySDR ] || PKGS="$PKGS libsoapysdr-dev"
  # shellcheck disable=SC2086
  sudo apt-get install -y $PKGS
fi
[ -f "$SRC/make.config.pihpsdr" ] || printf 'SOAPYSDR=ON\nLIMERFE=ON\nGPIO=OFF\nRADE=ON\n' > "$SRC/make.config.pihpsdr"
[ -d "$RADE/.git" ] || git clone "$RADE_URL" "$RADE"
[ "$(git -C "$RADE" rev-parse HEAD)" = "$RADE_COMMIT" ] || git -C "$RADE" -c advice.detachedHead=false checkout "$RADE_COMMIT"
ARGS="-DCMAKE_BUILD_TYPE=Release"; [ -z "${OPUS_URL:-}" ] || ARGS="$ARGS -DOPUS_URL=$OPUS_URL"
# shellcheck disable=SC2086
cmake -S "$RADE" -B "$RADE/build" $ARGS
cmake --build "$RADE/build" -j "$JOBS"
RADE="$RADE" bash "$SRC/rade_speech/build_rade_speech.sh"
make -C "$SRC" -j "$JOBS" 2>&1 | tee "$SRC/build.log"
[ -x "$SRC/pihpsdr" ] || die "pihpsdr nicht erzeugt, siehe build.log"
cat > "$SRC/start_dg5yhz.sh" <<EOT
#!/bin/sh
export RADE_DIR="$RADE/build"
cd "$SRC" || exit 1
exec ./pihpsdr >log 2>&1
EOT
chmod +x "$SRC/start_dg5yhz.sh"
if [ "$DESKTOP" = 1 ]; then
  mkdir -p "$HOME/.local/share/applications"
  printf '[Desktop Entry]\nType=Application\nName=piHPSDR DG5YHZ\nExec=%s/start_dg5yhz.sh\nIcon=%s/release/pihpsdr/piHPSDR_logo.png\nTerminal=false\n' "$SRC" "$SRC" > "$HOME/.local/share/applications/pihpsdr-dg5yhz.desktop"
fi
echo "FERTIG: $SRC/start_dg5yhz.sh"
