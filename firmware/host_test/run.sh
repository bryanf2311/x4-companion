#!/bin/sh
# Builds the firmware UI for this computer and runs it against simulated hardware.
# Run `pio run -e x4pro` once first: it downloads ArduinoJson.
set -e
cd "$(dirname "$0")"
OUT="${1:-$(mktemp -d)}"
UI=../vendor/freeink-sdk/libs/ui/FreeInkUI
LUA=../lib/lua/src
SAN="${SAN--fsanitize=address,undefined}"
export X4_STORE_DIR="$OUT/store"
rm -rf "$OUT/store" "$OUT/sd"
python3 ../../store/publish.py apps   # needs the signing key
python3 fake_firmware.py
for f in $LUA/*.c; do cc -g -O1 $SAN -c "$f" -o "$OUT/lua_$(basename "$f" .c).o"; done
c++ -std=gnu++20 -g -O1 $SAN -Wall -Istubs -I../src -I$UI/include -I$LUA \
  -I../.pio/libdeps/x4pro/ArduinoJson/src \
  sim.cpp crypto_host.cpp ../src/pager.cpp ../src/protocol.cpp ../src/text.cpp ../src/bundle.cpp ../src/luaapp.cpp ../src/keyboard.cpp ../src/relay.cpp ../src/dashboard.cpp \
  $UI/src/FreeInkUI.cpp "$OUT"/lua_*.o -l:libcrypto.so.3 -pthread -o "$OUT/sim"
"$OUT/sim" "$OUT"
echo "Screens are in $OUT"
