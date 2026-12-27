#!/bin/sh
# Builds the firmware UI for this computer and runs it against simulated hardware.
# Run `pio run -e x4pro` once first: it downloads ArduinoJson.
set -e
cd "$(dirname "$0")"
OUT="${1:-$(mktemp -d)}"
UI=../vendor/freeink-sdk/libs/ui/FreeInkUI
c++ -std=gnu++20 -g -O2 -fsanitize=address,undefined -Wall -Istubs -I../src -I$UI/include \
  -I../.pio/libdeps/x4pro/ArduinoJson/src \
  sim.cpp ../src/pager.cpp ../src/protocol.cpp ../src/text.cpp $UI/src/FreeInkUI.cpp -pthread -o "$OUT/sim"
"$OUT/sim" "$OUT"
echo "Screens are in $OUT"
