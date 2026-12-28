#!/bin/sh
# Run via ../../tools/native-env ../../tools/private-app sh tests/windows-frame.sh
set -eu
: "${ZX_NAMESPACE_ROOT:?requires private-app}"
x86_64-w64-mingw32-gcc -std=gnu99 -DZX_PORTABLE -I../../src -I../host -Wall -Wextra -Werror \
  -O2 -flto -fwhole-program tests/windows-frame.c -o "$HOME/frame.exe" -lmf -lmfreadwrite -lmfplat -lmfuuid -lole32 -luuid
unset TMPDIR
export WINEPREFIX="$HOME/prefix" WINEARCH=win64 WINEDEBUG=-all WINEDLLOVERRIDES='mscoree,mshtml='
mkdir -m 700 "$WINEPREFIX"
socket=$(mktemp -d /tmp/wine-XXXXXX)
printf %s "${socket##*/}" > "$WINEPREFIX/wineserver"
chmod 400 "$WINEPREFIX/wineserver"
cleanup() {
  wineserver -k || true
  wineserver -w || true
  find "$socket" -depth -delete
}
trap cleanup EXIT
timeout 50 wineboot -i
ln -s "$HOME" "$WINEPREFIX/dosdevices/p:"
timeout 30 wine cmd /c 'P:\frame.exe'
